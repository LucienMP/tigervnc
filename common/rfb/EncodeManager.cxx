/* Copyright (C) 2000-2003 Constantin Kaplinsky.  All Rights Reserved.
 * Copyright (C) 2011 D. R. Commander.  All Rights Reserved.
 * Copyright 2014-2025 Pierre Ossman for Cendio AB
 * Copyright 2018 Peter Astrand for Cendio AB
 * 
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * 
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdlib.h>
#include <sys/time.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>

#include <core/Configuration.h>
#include <core/LogWriter.h>
#include <core/i18n.h>
#include <core/string.h>

#include <rdr/MemOutStream.h>

#include <rfb/Cursor.h>
#include <rfb/EncodeManager.h>
#include <rfb/Encoder.h>
#include <rfb/Palette.h>
#include <rfb/SConnection.h>
#include <rfb/ServerCore.h>
#include <rfb/SMsgWriter.h>
#include <rfb/UpdateTracker.h>
#include <rfb/encodings.h>

#include <rfb/RawEncoder.h>
#include <rfb/RREEncoder.h>
#include <rfb/HextileEncoder.h>
#include <rfb/JPEGEncoder.h>
#include <rfb/ZRLEEncoder.h>
#include <rfb/TightEncoder.h>
#include <rfb/TightJPEGEncoder.h>
#ifdef HAVE_ZSTD
#include <rfb/TightZstdEncoder.h>
#endif
#include <rfb/VaapiJpegBackend.h>
#include <rfb/EncodeManagerSIMD.h>
#include <rfb/ResourceStats.h>
#include <rfb/EncodeManagerAVX512.h>
#include <rfb/opt/RLEHeuristic.h>
#include <rfb/opt/SolidRegion.h>
#ifdef HAVE_LIBAV
#include <rfb/H264Encoder.h>
#endif

using namespace rfb;

static core::LogWriter vlog("EncodeManager");

// Number of threads to use when encoding a frame buffer update. A value
// of 0 means "auto", which uses roughly a quarter of the available CPU
// cores. A value of 1 disables threading entirely (serial encoding).
static core::IntParameter encodeThreads("EncodeThreads",
  "Number of threads to use for encoding frame buffer updates. "
  "0 means automatic (a quarter of the available CPU cores), "
  "1 disables threaded encoding.",
  0, 0, 1024);

// Split each rectangle into smaller ones no larger than this area,
// and no wider than this width.
static const int SubRectMaxArea = 65536;
static const int SubRectMaxWidth = 2048;

// Minimum number of sub-rectangles per thread before an update is worth
// encoding in parallel; below this the update stays serial.
static const size_t MinParallelRectsPerThread = 2;

// Experimental larger split cap used when the full-colour encoder is
// JPEG: each JPEG rect pays fixed costs (header/tables, rect framing,
// payload copy), so fewer, larger rects can be cheaper. 0 keeps the
// standard SubRectMaxArea. TurboVNC uses considerably larger blocks.
static core::IntParameter jpegSubRectMaxArea("JpegSubRectMaxArea",
  "Maximum sub-rectangle area when the full-colour encoder is JPEG "
  "(0 = use the standard split size)",
  0, 0, 1 << 22);

// The size in pixels of either side of each block tested when looking
// for solid blocks.
static const int SolidSearchBlock = 16;
// Don't bother with blocks smaller than this
static const int SolidBlockMinArea = 2048;

// How long we consider a region recently changed (in ms)
static const int RecentChangeTimeout = 50;
// Same, while the H.264 video path is carrying the session: a brief
// pause in a video stream should not trigger a full-screen lossless
// Tight refresh (the whole frame is lossy every frame), so the
// sharpening waits for a genuinely idle screen.
static const int H264RecentChangeTimeout = 1000;

namespace rfb {

enum EncoderClass {
  encoderRaw,
  encoderRRE,
  encoderHextile,
  encoderTight,
  encoderTightJPEG,
  encoderZRLE,
  encoderJPEG,
  encoderTightZstd,
  encoderClassMax,
};

enum EncoderType {
  encoderSolid,
  encoderBitmap,
  encoderBitmapRLE,
  encoderIndexed,
  encoderIndexedRLE,
  encoderFullColour,
  encoderTypeMax,
};

struct RectInfo {
  int rleRuns;
  Palette palette;
};

};

static const char *encoderClassName(EncoderClass klass)
{
  switch (klass) {
  case encoderRaw:
    return "Raw";
  case encoderRRE:
    return "RRE";
  case encoderHextile:
    return "Hextile";
  case encoderTight:
    return "Tight";
  case encoderTightJPEG:
    return "Tight (JPEG)";
  case encoderTightZstd:
    return "Tight (Zstd)";
  case encoderZRLE:
    return "ZRLE";
  case encoderJPEG:
    return "JPEG";
  case encoderClassMax:
    break;
  }

  return _("Unknown encoder class");
}

static const char *encoderTypeName(EncoderType type)
{
  switch (type) {
  case encoderSolid:
    return _("Solid");
  case encoderBitmap:
    return _("Bitmap");
  case encoderBitmapRLE:
    return _("Bitmap RLE");
  case encoderIndexed:
    return _("Indexed");
  case encoderIndexedRLE:
    return _("Indexed RLE");
  case encoderFullColour:
    return _("Full color");
  case encoderTypeMax:
    break;
  }

  return _("Unknown encoder type");
}

// A WorkerContext gives a worker thread a private set of encoders and
// scratch pixel buffers, so that sub-rectangles can be encoded fully
// independently and in parallel.
struct EncodeManager::WorkerContext {
  std::vector<Encoder*> encoders;
  EncodeManager::OffsetPixelBuffer offsetPixelBuffer;
  ManagedPixelBuffer convertedPixelBuffer;

  ~WorkerContext() {
    for (Encoder* encoder : encoders)
      delete encoder;
  }
};

static void createEncoderSet(std::vector<Encoder*>& encs, SConnection* conn)
{
  encs.resize(encoderClassMax, nullptr);
  encs[encoderRaw] = new RawEncoder(conn);
  encs[encoderRRE] = new RREEncoder(conn);
  encs[encoderHextile] = new HextileEncoder(conn);
  encs[encoderTight] = new TightEncoder(conn);
  encs[encoderTightJPEG] = new TightJPEGEncoder(conn);
  encs[encoderZRLE] = new ZRLEEncoder(conn);
  encs[encoderJPEG] = new JPEGEncoder(conn);
#ifdef HAVE_ZSTD
  encs[encoderTightZstd] = new TightZstdEncoder(conn);
#else
  encs[encoderTightZstd] = new RawEncoder(conn);
#endif
}

EncodeManager::EncodeManager(SConnection* conn_)
  : conn(conn_), recentChangeTimer(this)
{
  StatsVector::iterator iter;
  unsigned int hwThreads;

  activeEncoders.resize(encoderTypeMax, encoderRaw);

  createEncoderSet(encoders, conn);

  // Resolve the number of encoder threads to use.
  hwThreads = std::thread::hardware_concurrency();
  if (encodeThreads == 0) {
    // Automatic: use roughly a quarter of the available cores.
    if (hwThreads == 0)
      nThreads = 1;
    else
      nThreads = std::max(1u, hwThreads / 4);
  } else {
    nThreads = encodeThreads;
  }
  if (nThreads < 1)
    nThreads = 1;

  // Capability probing happens once at startup (see
  // rfb::logCapabilities), not per connection.

  poolGeneration = 0;
  poolParticipants = 0;
  poolPending = 0;
  poolShutdown = false;
  poolRects = nullptr;
  poolPb = nullptr;
  poolNextIdx.store(0);

  if (nThreads > 1) {
    vlog.info("Using %d threads for encoding", nThreads);
    // The main thread uses the primary encoders[] set, so we only need
    // one extra worker context per additional thread.
    for (int i = 1; i < nThreads; i++) {
      std::unique_ptr<WorkerContext> ctx(new WorkerContext);
      createEncoderSet(ctx->encoders, conn);
      workers.push_back(std::move(ctx));
    }

    // Bind each Tight encoder instance to a fixed wire stream for the
    // lifetime of the connection: the primary set (used by the serial
    // path and by the main thread's share of parallel updates) always
    // uses stream 0, and worker i uses stream i+1. The stream ID is
    // declared per rect, so serial and parallel updates can mix freely
    // on one connection without two deflate contexts ever feeding the
    // same client-side inflate stream. Tight has only 4 streams, so
    // only workers 0-2 get one; writeRectsParallel() never lets later
    // workers encode when Tight is active.
    static_cast<TightEncoder*>(encoders[encoderTight])->setStreamId(0);
    for (size_t i = 0; i < workers.size() && i < 3; i++) {
      TightEncoder* te =
        static_cast<TightEncoder*>(workers[i]->encoders[encoderTight]);
      te->setStreamId((int)i + 1);
    }
#ifdef HAVE_ZSTD
    // Same ownership scheme for the zstd variant's four streams.
    static_cast<TightEncoder*>(encoders[encoderTightZstd])->setStreamId(0);
    for (size_t i = 0; i < workers.size() && i < 3; i++) {
      TightEncoder* te =
        static_cast<TightEncoder*>(workers[i]->encoders[encoderTightZstd]);
      te->setStreamId((int)i + 1);
    }
#endif
  }

  h264Encoder = nullptr;
  h264Active = false;
#ifdef HAVE_LIBAV
  h264Encoder = new H264Encoder();
#endif

  updates = 0;
  statsUpdates = 0;
  statsPixels = statsBytes = statsEquivalent = 0;
  statsEncodeMs = statsEncodeMaxMs = 0;
  statsCpuSeconds = processCpuSeconds();
  statsParallelUpdates = 0;
  statsSubRects = 0;
  gettimeofday(&statsLastReport, nullptr);
  memset(&copyStats, 0, sizeof(copyStats));
  memset(&h264Stats, 0, sizeof(h264Stats));
  stats.resize(encoderClassMax);
  for (iter = stats.begin();iter != stats.end();++iter) {
    StatsVector::value_type::iterator iter2;
    iter->resize(encoderTypeMax);
    for (iter2 = iter->begin();iter2 != iter->end();++iter2)
      memset(&*iter2, 0, sizeof(EncoderStats));
  }
}

EncodeManager::~EncodeManager()
{
  // Shut down the persistent pool before tearing anything else down;
  // the workers reference the worker contexts and encoder sets.
  {
    std::lock_guard<std::mutex> lock(poolMutex);
    poolShutdown = true;
  }
  poolWakeCV.notify_all();
  for (std::thread& t : poolThreads)
    t.join();

  logStats();

  delete h264Encoder;

  for (Encoder* encoder : encoders)
    delete encoder;

  // workers (and their encoders) are cleaned up automatically via
  // unique_ptr / WorkerContext destructor.
}

// Throughput since the previous report. Totals are read from the same
// counters logStats() uses, so the periodic and end-of-session numbers
// can never disagree.
void EncodeManager::reportPeriodicStats(double encodeMs)
{
  struct timeval now;
  double elapsed;

  unsigned long long pixels, bytes, equivalent;

  statsUpdates++;
  statsEncodeMs += encodeMs;
  if (encodeMs > statsEncodeMaxMs)
    statsEncodeMaxMs = encodeMs;

  gettimeofday(&now, nullptr);
  elapsed = (now.tv_sec - statsLastReport.tv_sec) +
            (now.tv_usec - statsLastReport.tv_usec) / 1000000.0;
  if (elapsed < (double)statsIntervalSecs())
    return;

  pixels = bytes = equivalent = 0;
  for (const std::vector<EncoderStats>& cls : stats) {
    for (const EncoderStats& st : cls) {
      pixels += st.pixels;
      bytes += st.bytes;
      equivalent += st.equivalent;
    }
  }
  pixels += copyStats.pixels + h264Stats.pixels;
  bytes += copyStats.bytes + h264Stats.bytes;
  equivalent += copyStats.equivalent + h264Stats.equivalent;

  unsigned long long dPixels = pixels - statsPixels;
  unsigned long long dBytes = bytes - statsBytes;
  unsigned long long dEquiv = equivalent - statsEquivalent;

  double cpuNow = processCpuSeconds();
  double dCpu = cpuNow - statsCpuSeconds;

  vlog.info("stats: %.1f updates/s, %.1f Mpixel/s, %.2f Mbit/s wire, "
            "1:%.1f ratio, encode %.1f ms/update (max %.1f)",
            statsUpdates / elapsed,
            dPixels / elapsed / 1e6,
            dBytes * 8.0 / elapsed / 1e6,
            dBytes ? (double)dEquiv / dBytes : 0.0,
            statsUpdates ? statsEncodeMs / statsUpdates : 0.0,
            statsEncodeMaxMs);

  // Totals let a long session be judged without summing log lines, and
  // make the saving explicit rather than implied by a ratio.
  vlog.info("stats: totals %s sent vs %s raw (1:%.1f), %u updates, "
            "%s pixels",
            core::iecPrefix(bytes, "B").c_str(),
            core::iecPrefix(equivalent, "B").c_str(),
            bytes ? (double)equivalent / bytes : 0.0,
            updates,
            core::siPrefix(pixels, "").c_str());

  // dCpu/elapsed is cores-worth-of-CPU for the whole process. Note it
  // is NOT an encode-parallelism figure: it includes capture, compare,
  // X traffic and every other thread, so dividing it by encode wall
  // time would silently overstate threading. What can be stated
  // honestly per interval is how much of the wall clock was spent
  // inside the encoder, and how many updates took the parallel path.
  double encodeWallSec = statsEncodeMs / 1000.0;
  int gpu = gpuBusyPercent();
  char gpuBuf[32];
  if (gpu >= 0)
    snprintf(gpuBuf, sizeof(gpuBuf), ", GPU %d%% busy", gpu);
  else
    gpuBuf[0] = '\0';

  vlog.info("stats: CPU %.2f cores (process, all threads), %.0f%% of wall "
            "in encode, %u/%u updates went parallel, %.1f subrects/update, "
            "RSS %s%s",
            dCpu / elapsed,
            elapsed > 0 ? encodeWallSec / elapsed * 100.0 : 0.0,
            statsParallelUpdates, statsUpdates,
            statsUpdates ? (double)statsSubRects / statsUpdates : 0.0,
            core::iecPrefix(processRssBytes(), "B").c_str(),
            gpuBuf);

  statsPixels = pixels;
  statsBytes = bytes;
  statsEquivalent = equivalent;
  statsUpdates = 0;
  statsEncodeMs = statsEncodeMaxMs = 0;
  statsCpuSeconds = cpuNow;
  statsParallelUpdates = 0;
  statsSubRects = 0;
  statsLastReport = now;
}

void EncodeManager::logStats()
{
  size_t i, j;

  unsigned rects;
  unsigned long long pixels, bytes, equivalent;

  double ratio;

  rects = 0;
  pixels = bytes = equivalent = 0;

  vlog.info(_("Framebuffer updates: %u"), updates);

  if (copyStats.rects != 0) {
    vlog.info("  %s:", "CopyRect");

    rects += copyStats.rects;
    pixels += copyStats.pixels;
    bytes += copyStats.bytes;
    equivalent += copyStats.equivalent;

    ratio = (double)copyStats.equivalent / copyStats.bytes;

    vlog.info("    %s: %s, %s", _("Copies"),
              // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
              core::siPrefix(copyStats.rects, _("rects")).c_str(),
              // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
              core::siPrefix(copyStats.pixels, _("pixels")).c_str());
    vlog.info("    %*s  %s (1:%g %s)",
              (int)strlen(_("Copies")), "",
              // TRANSLATORS: Short form of bytes
              core::iecPrefix(copyStats.bytes, _("B")).c_str(),
              ratio, _("ratio"));
  }

  if (h264Stats.rects != 0) {
    vlog.info("  %s:", "H.264");

    rects += h264Stats.rects;
    pixels += h264Stats.pixels;
    bytes += h264Stats.bytes;
    equivalent += h264Stats.equivalent;

    ratio = (double)h264Stats.equivalent / h264Stats.bytes;

    vlog.info("    %s: %s, %s", "Frames",
              core::siPrefix(h264Stats.rects, "rects").c_str(),
              core::siPrefix(h264Stats.pixels, "pixels").c_str());
    vlog.info("    %*s  %s (1:%g ratio)",
              (int)strlen("Frames"), "",
              core::iecPrefix(h264Stats.bytes, "B").c_str(), ratio);
  }

  for (i = 0;i < stats.size();i++) {
    // Did this class do anything at all?
    for (j = 0;j < stats[i].size();j++) {
      if (stats[i][j].rects != 0)
        break;
    }
    if (j == stats[i].size())
      continue;

    vlog.info("  %s:", encoderClassName((EncoderClass)i));

    for (j = 0;j < stats[i].size();j++) {
      if (stats[i][j].rects == 0)
        continue;

      rects += stats[i][j].rects;
      pixels += stats[i][j].pixels;
      bytes += stats[i][j].bytes;
      equivalent += stats[i][j].equivalent;

      ratio = (double)stats[i][j].equivalent / stats[i][j].bytes;

      vlog.info("    %s: %s, %s", encoderTypeName((EncoderType)j),
                // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
                core::siPrefix(stats[i][j].rects, _("rects")).c_str(),
                // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
                core::siPrefix(stats[i][j].pixels, _("pixels")).c_str());
      vlog.info("    %*s  %s (1:%g %s)",
                (int)strlen(encoderTypeName((EncoderType)j)), "",
                // TRANSLATORS: Short form of bytes
                core::iecPrefix(stats[i][j].bytes, _("B")).c_str(),
                ratio, _("ratio"));
    }
  }

  ratio = (double)equivalent / bytes;

  vlog.info("  %s: %s, %s", _("Total:"),
            // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
            core::siPrefix(rects, _("rects")).c_str(),
            // TRANSLATORS: Will get a SI prefix before (k/M/G/...)
            core::siPrefix(pixels, _("pixels")).c_str());
  vlog.info("  %*s %s (1:%g %s)",
            (int)strlen(_("Total:")), "",
            // TRANSLATORS: Short form of bytes
            core::iecPrefix(bytes, _("B")).c_str(),
            ratio, _("ratio"));
}

bool EncodeManager::supported(int encoding)
{
  switch (encoding) {
  case encodingRaw:
  case encodingRRE:
  case encodingHextile:
  case encodingJPEG:
  case encodingZRLE:
  case encodingTight:
    return true;
#ifdef HAVE_ZSTD
  case encodingTightZstd:
    return true;
#endif
#ifdef HAVE_LIBAV
  case encodingH264:
    return H264Encoder::isAvailable();
#endif
  default:
    return false;
  }
}

bool EncodeManager::needsLosslessRefresh(const core::Region& req)
{
  return !lossyRegion.intersect(req).is_empty();
}

int EncodeManager::getNextLosslessRefresh(const core::Region& req)
{
  // Do we have something we can send right away?
  if (!pendingRefreshRegion.intersect(req).is_empty())
    return 0;

  assert(needsLosslessRefresh(req));
  assert(recentChangeTimer.isStarted());

  return recentChangeTimer.getNextTimeout();
}

void EncodeManager::pruneLosslessRefresh(const core::Region& limits)
{
  lossyRegion.assign_intersect(limits);
  pendingRefreshRegion.assign_intersect(limits);
}

void EncodeManager::forceRefresh(const core::Region& req)
{
  lossyRegion.assign_union(req);
  if (!recentChangeTimer.isStarted())
    pendingRefreshRegion.assign_union(req);
}

void EncodeManager::writeUpdate(const UpdateInfo& ui, const PixelBuffer* pb,
                                const RenderedCursor* renderedCursor)
{
  struct timeval encStart;

  if (statsIntervalSecs() > 0)
    gettimeofday(&encStart, nullptr);

  doUpdate(true, ui.changed, ui.copied, ui.copy_delta, pb, renderedCursor);

  if (statsIntervalSecs() > 0) {
    struct timeval encEnd;
    gettimeofday(&encEnd, nullptr);
    reportPeriodicStats((encEnd.tv_sec - encStart.tv_sec) * 1000.0 +
                        (encEnd.tv_usec - encStart.tv_usec) / 1000.0);
  }

  recentlyChangedRegion.assign_union(ui.changed);
  recentlyChangedRegion.assign_union(ui.copied);
  if (!recentChangeTimer.isStarted())
    recentChangeTimer.start(h264Active ? H264RecentChangeTimeout
                                       : RecentChangeTimeout);
}

void EncodeManager::writeLosslessRefresh(const core::Region& req,
                                         const PixelBuffer* pb,
                                         const RenderedCursor* renderedCursor,
                                         size_t maxUpdateSize)
{
  doUpdate(false, getLosslessRefresh(req, maxUpdateSize),
           {}, {}, pb, renderedCursor);
}

void EncodeManager::handleTimeout(core::Timer* t)
{
  if (t == &recentChangeTimer) {
    // Any lossy region that wasn't recently updated can
    // now be scheduled for a refresh
    pendingRefreshRegion.assign_union(lossyRegion.subtract(recentlyChangedRegion));
    recentlyChangedRegion.clear();

    // Will there be more to do? (i.e. do we need another round)
    if (!lossyRegion.subtract(pendingRefreshRegion).is_empty())
      t->repeat();
  }
}

void EncodeManager::doUpdate(bool allowLossy, const
                             core::Region& changed_,
                             const core::Region& copied,
                             const core::Point& copyDelta,
                             const PixelBuffer* pb,
                             const RenderedCursor* renderedCursor)
{
    int nRects;
    core::Region changed, cursorRegion;

    updates++;

    prepareEncoders(allowLossy);

    changed = changed_;

    if (!conn->client.supportsEncoding(encodingCopyRect))
      changed.assign_union(copied);

    /*
     * We need to render the cursor seperately as it has its own
     * magical pixel buffer, so split it out from the changed region.
     */
    if (renderedCursor != nullptr) {
      cursorRegion = changed.intersect(renderedCursor->getEffectiveRect());
      changed.assign_subtract(renderedCursor->getEffectiveRect());
    }

#ifdef HAVE_LIBAV
    // If the client prefers H.264, send the whole framebuffer as one
    // persistent H.264 video stream instead of the per-rect analysis. Only
    // for normal (lossy-allowed) updates, and only when the encoder is
    // available and the pixel format is one it understands.
    if (allowLossy && h264Encoder != nullptr && h264Encoder->isReady() &&
        (conn->getPreferredEncoding() == encodingH264) &&
        conn->client.supportsEncoding(encodingH264) &&
        h264Encoder->supportsPixelFormat(pb->getPF())) {
      // Track the client's quality wish (no-op unless it changed).
      h264Encoder->setQualityLevel(conn->client.qualityLevel);
      if (writeH264Update(changed, copied, cursorRegion, pb, renderedCursor)) {
        h264Active = true;
        return;
      }
    }
    if (allowLossy)
      h264Active = false;
#endif

    if (conn->client.supportsEncoding(pseudoEncodingLastRect))
      nRects = 0xFFFF;
    else {
      nRects = 0;
      if (conn->client.supportsEncoding(encodingCopyRect))
        nRects += copied.numRects();
      nRects += computeNumRects(changed);
      nRects += computeNumRects(cursorRegion);
    }

    conn->writer()->writeFramebufferUpdateStart(nRects);

    if (conn->client.supportsEncoding(encodingCopyRect))
      writeCopyRects(copied, copyDelta);

    /*
     * We start by searching for solid rects, which are then removed
     * from the changed region.
     */
    if (conn->client.supportsEncoding(pseudoEncodingLastRect))
      writeSolidRects(&changed, pb);

    writeRects(changed, pb);
    writeRects(cursorRegion, renderedCursor);

    flushRegionBatches();

    conn->writer()->writeFramebufferUpdateEnd();
}

#ifdef HAVE_LIBAV
bool EncodeManager::writeH264Update(const core::Region& changed,
                                    const core::Region& copied,
                                    const core::Region& cursorRegion,
                                    const PixelBuffer* pb,
                                    const RenderedCursor* renderedCursor)
{
  int nRects;
  bool fbChanged;

  // Encode a fresh H.264 frame whenever anything in the framebuffer moved.
  // If only the cursor moved we send no framebuffer rect (the persistent
  // video stream is unchanged), just the cursor.
  fbChanged = !changed.is_empty() || !copied.is_empty();

  if (conn->client.supportsEncoding(pseudoEncodingLastRect))
    nRects = 0xFFFF;
  else
    nRects = (fbChanged ? 1 : 0) + computeNumRects(cursorRegion);

  conn->writer()->writeFramebufferUpdateStart(nRects);

  if (fbChanged) {
    core::Rect fullRect = pb->getRect();

    beforeLength = conn->getOutStream()->length();

    // One full-screen H.264 rect. The encoder keeps its context across
    // frames, so this is a P-frame referencing the previous one (or an IDR
    // on the first frame / a resize).
    conn->writer()->startRect(fullRect, encodingH264);
    h264Encoder->writeRect(pb, conn->getOutStream());
    conn->writer()->endRect();

    // The whole frame is lossy; let the idle-refresh logic sharpen it once
    // updates stop, exactly as it does for JPEG.
    lossyRegion.assign_union(fullRect);
    pendingRefreshRegion.assign_subtract(fullRect);

    h264Stats.rects++;
    h264Stats.pixels += fullRect.area();
    h264Stats.equivalent += 12 + fullRect.area() * (conn->client.pf().bpp/8);
    h264Stats.bytes += conn->getOutStream()->length() - beforeLength;
  }

  writeRects(cursorRegion, renderedCursor);

  flushRegionBatches();

  conn->writer()->writeFramebufferUpdateEnd();

  return true;
}
#endif

void EncodeManager::prepareEncoders(bool allowLossy)
{
  enum EncoderClass solid, bitmap, bitmapRLE;
  enum EncoderClass indexed, indexedRLE, fullColour;

  int32_t preferred;

  solid = bitmap = bitmapRLE = encoderRaw;
  indexed = indexedRLE = fullColour = encoderRaw;

  // Try to respect the client's wishes
  preferred = conn->getPreferredEncoding();
  switch (preferred) {
  case encodingRRE:
    // Horrible for anything high frequency and/or lots of colours
    bitmapRLE = indexedRLE = encoderRRE;
    break;
  case encodingHextile:
    // Slightly less horrible
    bitmapRLE = indexedRLE = fullColour = encoderHextile;
    break;
  case encodingTight:
    // Prefer the plain JPEG encoder as it compresses better
    if (encoders[encoderJPEG]->isSupported())
      fullColour = encoderJPEG;
    else if (encoders[encoderTightJPEG]->isSupported())
      fullColour = encoderTightJPEG;
    else
      fullColour = encoderTight;
    indexed = indexedRLE = encoderTight;
    bitmap = bitmapRLE = encoderTight;
    break;
  case encodingZRLE:
    fullColour = encoderZRLE;
    bitmapRLE = indexedRLE = encoderZRLE;
    bitmap = indexed = encoderZRLE;
    break;
#ifdef HAVE_ZSTD
  case encodingTightZstd:
    // Mirror the Tight preference, with zstd carrying the palette and
    // lossless full-colour payloads.
    if (encoders[encoderJPEG]->isSupported())
      fullColour = encoderJPEG;
    else if (encoders[encoderTightJPEG]->isSupported())
      fullColour = encoderTightJPEG;
    else
      fullColour = encoderTightZstd;
    indexed = indexedRLE = encoderTightZstd;
    bitmap = bitmapRLE = encoderTightZstd;
    break;
#endif
  case encodingJPEG:
    fullColour = encoderJPEG;
    break;
#ifdef HAVE_LIBAV
  case encodingH264:
    // The whole-frame H.264 video path is handled specially in doUpdate.
    // These fall-back encoders are only used for rects still sent the normal
    // way under an H.264 session — chiefly the cursor — and as a safety net
    // if the H.264 path is ever skipped.
    if (encoders[encoderJPEG]->isSupported())
      fullColour = encoderJPEG;
    else if (encoders[encoderTightJPEG]->isSupported())
      fullColour = encoderTightJPEG;
    else
      fullColour = encoderTight;
    indexed = indexedRLE = encoderTight;
    bitmap = bitmapRLE = encoderTight;
    break;
#endif
  }

  // JPEG is the only encoder that can reduce things to grayscale
  if ((conn->client.subsampling == subsampleGray) && allowLossy) {
    if (encoders[encoderJPEG]->isSupported()) {
      solid = bitmap = bitmapRLE = encoderJPEG;
      indexed = indexedRLE = fullColour = encoderJPEG;
    } else if (encoders[encoderTightJPEG]->isSupported()) {
      solid = bitmap = bitmapRLE = encoderTightJPEG;
      indexed = indexedRLE = fullColour = encoderTightJPEG;
    }
  }

  // Can't use lossy encoders for lossless refresh
  if (!allowLossy) {
    if ((fullColour != encoderRaw) &&
        (encoders[fullColour]->flags & EncoderLossy) &&
        (encoders[fullColour]->losslessQuality == -1))
      fullColour = encoderRaw;
    if ((indexed != encoderRaw) &&
        (encoders[indexed]->flags & EncoderLossy) &&
        (encoders[indexed]->losslessQuality == -1))
      indexed = encoderRaw;
    if ((indexedRLE != encoderRaw) &&
        (encoders[indexedRLE]->flags & EncoderLossy) &&
        (encoders[indexedRLE]->losslessQuality == -1))
      indexedRLE = encoderRaw;
    if ((bitmap != encoderRaw) &&
        (encoders[bitmap]->flags & EncoderLossy) &&
        (encoders[bitmap]->losslessQuality == -1))
      bitmap = encoderRaw;
    if ((bitmapRLE != encoderRaw) &&
        (encoders[bitmapRLE]->flags & EncoderLossy) &&
        (encoders[bitmapRLE]->losslessQuality == -1))
      bitmapRLE = encoderRaw;
  }

  // Any encoders still unassigned?

  if (fullColour == encoderRaw) {
    if (encoders[encoderJPEG]->isSupported() &&
        (allowLossy || encoders[encoderJPEG]->losslessQuality != -1))
      fullColour = encoderJPEG;
    else if (encoders[encoderTightJPEG]->isSupported() &&
             (allowLossy ||
              encoders[encoderTightJPEG]->losslessQuality != -1))
      fullColour = encoderTightJPEG;
    else if (encoders[encoderZRLE]->isSupported())
      fullColour = encoderZRLE;
    else if (encoders[encoderTight]->isSupported())
      fullColour = encoderTight;
    else if (encoders[encoderHextile]->isSupported())
      fullColour = encoderHextile;
  }

  if (indexed == encoderRaw) {
    if (encoders[encoderZRLE]->isSupported())
      indexed = encoderZRLE;
    else if (encoders[encoderTight]->isSupported())
      indexed = encoderTight;
    else if (encoders[encoderHextile]->isSupported())
      indexed = encoderHextile;
  }

  if (indexedRLE == encoderRaw)
    indexedRLE = indexed;

  if (bitmap == encoderRaw)
    bitmap = indexed;
  if (bitmapRLE == encoderRaw)
    bitmapRLE = bitmap;

  if (solid == encoderRaw) {
    if (encoders[encoderTight]->isSupported())
      solid = encoderTight;
    else if (encoders[encoderRRE]->isSupported())
      solid = encoderRRE;
    else if (encoders[encoderZRLE]->isSupported())
      solid = encoderZRLE;
    else if (encoders[encoderHextile]->isSupported())
      solid = encoderHextile;
  }

  activeEncoders[encoderSolid] = solid;
  activeEncoders[encoderBitmap] = bitmap;
  activeEncoders[encoderBitmapRLE] = bitmapRLE;
  activeEncoders[encoderIndexed] = indexed;
  activeEncoders[encoderIndexedRLE] = indexedRLE;
  activeEncoders[encoderFullColour] = fullColour;

  // Apply the client's compression/quality settings to the primary
  // encoder set as well as every worker context's encoder set, so that
  // a sub-rectangle encodes identically regardless of which thread
  // handles it.
  configureEncoders(encoders, allowLossy);
  for (std::unique_ptr<WorkerContext>& w : workers)
    configureEncoders(w->encoders, allowLossy);
}

void EncodeManager::configureEncoders(std::vector<Encoder*>& encs,
                                      bool allowLossy)
{
  for (int active : activeEncoders) {
    Encoder *encoder;

    encoder = encs[active];

    encoder->setCompressLevel(conn->client.compressLevel);

    if (allowLossy) {
      encoder->setQualityLevel(conn->client.qualityLevel);
      encoder->setFineQualityLevel(conn->client.fineQualityLevel,
                                   conn->client.subsampling);
    } else {
      if (conn->client.qualityLevel < encoder->losslessQuality)
        encoder->setQualityLevel(encoder->losslessQuality);
      else
        encoder->setQualityLevel(conn->client.qualityLevel);
      encoder->setFineQualityLevel(-1, subsampleUndefined);
    }
  }
}

core::Region EncodeManager::getLosslessRefresh(const core::Region& req,
                                               size_t maxUpdateSize)
{
  std::vector<core::Rect> rects;
  core::Region refresh;
  size_t area;

  // We make a conservative guess at the compression ratio at 2:1
  maxUpdateSize *= 2;

  // We will measure pixels, not bytes (assume 32 bpp)
  maxUpdateSize /= 4;

  area = 0;
  pendingRefreshRegion.intersect(req).get_rects(&rects);
  while (!rects.empty()) {
    size_t idx;
    core::Rect rect;

    // Grab a random rect so we don't keep damaging and restoring the
    // same rect over and over
    idx = rand() % rects.size();

    rect = rects[idx];

    // Add rects until we exceed the threshold, then include as much as
    // possible of the final rect
    if ((area + rect.area()) > maxUpdateSize) {
      // Use the narrowest axis to avoid getting to thin rects
      if (rect.width() > rect.height()) {
        int width = (maxUpdateSize - area) / rect.height();
        if (width < 1)
          width = 1;
        rect.br.x = rect.tl.x + width;
      } else {
        int height = (maxUpdateSize - area) / rect.width();
        if (height < 1)
          height = 1;
        rect.br.y = rect.tl.y + height;
      }
      refresh.assign_union(rect);
      break;
    }

    area += rect.area();
    refresh.assign_union(rect);

    rects.erase(rects.begin() + idx);
  }

  return refresh;
}

int EncodeManager::computeNumRects(const core::Region& changed)
{
  int numRects;
  std::vector<core::Rect> rects;
  std::vector<core::Rect>::const_iterator rect;

  numRects = 0;
  changed.get_rects(&rects);
  for (rect = rects.begin(); rect != rects.end(); ++rect) {
    int w, h, sw, sh;

    w = rect->width();
    h = rect->height();

    // No split necessary?
    if (((w*h) < SubRectMaxArea) && (w < SubRectMaxWidth)) {
      numRects += 1;
      continue;
    }

    if (w <= SubRectMaxWidth)
      sw = w;
    else
      sw = SubRectMaxWidth;

    sh = SubRectMaxArea / sw;

    // ceil(w/sw) * ceil(h/sh)
    numRects += (((w - 1)/sw) + 1) * (((h - 1)/sh) + 1);
  }

  return numRects;
}

Encoder* EncodeManager::startRect(const core::Rect& rect, int type)
{
  Encoder *encoder;
  int klass, equiv;

  activeType = type;
  klass = activeEncoders[activeType];

  beforeLength = conn->getOutStream()->length();

  stats[klass][activeType].rects++;
  stats[klass][activeType].pixels += rect.area();
  equiv = 12 + rect.area() * (conn->client.pf().bpp/8);
  stats[klass][activeType].equivalent += equiv;

  encoder = encoders[klass];
  conn->writer()->startRect(rect, encoder->encoding);

  if ((encoder->flags & EncoderLossy) &&
      ((encoder->losslessQuality == -1) ||
       (encoder->getQualityLevel() < encoder->losslessQuality)))
    updLossyRects.push_back(rect);
  else
    updLosslessRects.push_back(rect);

  // This was either a rect getting refreshed, or a rect that just got
  // new content. Either way we should not try to refresh it anymore.
  updRefreshedRects.push_back(rect);

  return encoder;
}

void EncodeManager::endRect()
{
  int klass;
  int length;

  conn->writer()->endRect();

  length = conn->getOutStream()->length() - beforeLength;

  klass = activeEncoders[activeType];
  stats[klass][activeType].bytes += length;
}

void EncodeManager::flushRegionBatches()
{
  // Apply the lossy/refresh bookkeeping collected during this update in
  // three bulk region operations instead of 2-3 pixman ops (each with a
  // heap-allocated temporary) per sub-rectangle. A sub-rect is encoded
  // exactly once per update, so the lossy and lossless sets are
  // disjoint and the union/subtract order does not matter.
  if (!updLossyRects.empty()) {
    lossyRegion.assign_union(core::Region(updLossyRects));
    updLossyRects.clear();
  }
  if (!updLosslessRects.empty()) {
    lossyRegion.assign_subtract(core::Region(updLosslessRects));
    updLosslessRects.clear();
  }
  if (!updRefreshedRects.empty()) {
    pendingRefreshRegion.assign_subtract(core::Region(updRefreshedRects));
    updRefreshedRects.clear();
  }
}

void EncodeManager::writeCopyRects(const core::Region& copied,
                                   const core::Point& delta)
{
  std::vector<core::Rect> rects;
  std::vector<core::Rect>::const_iterator rect;

  core::Region lossyCopy;

  beforeLength = conn->getOutStream()->length();

  copied.get_rects(&rects, delta.x <= 0, delta.y <= 0);
  for (rect = rects.begin(); rect != rects.end(); ++rect) {
    int equiv;

    copyStats.rects++;
    copyStats.pixels += rect->area();
    equiv = 12 + rect->area() * (conn->client.pf().bpp/8);
    copyStats.equivalent += equiv;

    conn->writer()->writeCopyRect(*rect, rect->tl.x - delta.x,
                                   rect->tl.y - delta.y);
  }

  copyStats.bytes += conn->getOutStream()->length() - beforeLength;

  lossyCopy = lossyRegion;
  lossyCopy.translate(delta);
  lossyCopy.assign_intersect(copied);
  lossyRegion.assign_union(lossyCopy);

  // Stop any pending refresh as a copy is enough that we consider
  // this region to be recently changed
  pendingRefreshRegion.assign_subtract(copied);
}

void EncodeManager::writeSolidRects(core::Region* changed,
                                    const PixelBuffer* pb)
{
  std::vector<core::Rect> rects;
  std::vector<core::Rect>::const_iterator rect;

  changed->get_rects(&rects);
  for (rect = rects.begin(); rect != rects.end(); ++rect)
    findSolidRect(*rect, changed, pb);
}

void EncodeManager::findSolidRect(const core::Rect& rect,
                                  core::Region* changed,
                                  const PixelBuffer* pb)
{
  core::Rect sr;
  int dx, dy, dw, dh;

  // We start by finding a solid 16x16 block
  for (dy = rect.tl.y; dy < rect.br.y; dy += SolidSearchBlock) {

    dh = SolidSearchBlock;
    if (dy + dh > rect.br.y)
      dh = rect.br.y - dy;

    for (dx = rect.tl.x; dx < rect.br.x; dx += SolidSearchBlock) {
      // We define it like this to guarantee alignment
      uint32_t _buffer;
      uint8_t* colourValue = (uint8_t*)&_buffer;

      dw = SolidSearchBlock;
      if (dx + dw > rect.br.x)
        dw = rect.br.x - dx;

      pb->getImage(colourValue, {dx, dy, dx+1, dy+1});

      sr.setXYWH(dx, dy, dw, dh);
      if (checkSolidTile(sr, colourValue, pb)) {
        core::Rect erp;

        Encoder *encoder;

        // Grow the largest solid area around the seed: a single-pass,
        // decision-identical replacement for the old block+pixel extend
        // pair, with the SolidBlockMinArea bail folded in.
        if (!findMaxSolidRect(rect, dx, dy, colourValue, pb,
                              SolidSearchBlock, SolidBlockMinArea, &erp))
          continue;

        // FIXME: This should ideally be done whilst scanning to avoid
        //        scanning the same area twice.
        if (erp.width() > SubRectMaxWidth)
          erp.br.x = erp.tl.x + SubRectMaxWidth;
        if (erp.area() > SubRectMaxArea)
          erp.br.y = erp.tl.y + SubRectMaxArea/erp.width();

        // Send solid-color rectangle.
        encoder = startRect(erp, encoderSolid);
        if (encoder->flags & EncoderUseNativePF) {
          encoder->writeSolidRect(erp.width(), erp.height(),
                                  pb->getPF(), colourValue);
        } else {
          uint32_t _buffer2;
          uint8_t* converted = (uint8_t*)&_buffer2;

          conn->client.pf().bufferFromBuffer(converted, pb->getPF(),
                                         colourValue, 1);

          encoder->writeSolidRect(erp.width(), erp.height(),
                                  conn->client.pf(), converted);
        }
        endRect();

        changed->assign_subtract(erp);

        // Search remaining areas by recursion
        // FIXME: Is this the best way to divide things up?

        // Left? (Note that we've already searched a SolidSearchBlock
        //        pixels high strip here)
        if ((erp.tl.x != rect.tl.x) && (erp.height() > SolidSearchBlock)) {
          sr.setXYWH(rect.tl.x, erp.tl.y + SolidSearchBlock,
                     erp.tl.x - rect.tl.x, erp.height() - SolidSearchBlock);
          findSolidRect(sr, changed, pb);
        }

        // Right?
        if (erp.br.x != rect.br.x) {
          sr.setXYWH(erp.br.x, erp.tl.y, rect.br.x - erp.br.x, erp.height());
          findSolidRect(sr, changed, pb);
        }

        // Below?
        if (erp.br.y != rect.br.y) {
          sr.setXYWH(rect.tl.x, erp.br.y, rect.width(), rect.br.y - erp.br.y);
          findSolidRect(sr, changed, pb);
        }

        return;
      }
    }
  }
}

void EncodeManager::writeRects(const core::Region& changed,
                               const PixelBuffer* pb)
{
  std::vector<core::Rect> rects;
  std::vector<core::Rect>::const_iterator rect;
  std::vector<core::Rect> subRects;

  // With a JPEG full-colour encoder, optionally split into larger
  // rects (see jpegSubRectMaxArea above).
  int maxArea = SubRectMaxArea;
  if ((jpegSubRectMaxArea > 0) &&
      ((activeEncoders[encoderFullColour] == encoderJPEG) ||
       (activeEncoders[encoderFullColour] == encoderTightJPEG)))
    maxArea = jpegSubRectMaxArea;

  changed.get_rects(&rects);
  for (rect = rects.begin(); rect != rects.end(); ++rect) {
    int w, h, sw, sh;
    core::Rect sr;

    w = rect->width();
    h = rect->height();

    // No split necessary?
    if (((w*h) < maxArea) && (w < SubRectMaxWidth)) {
      subRects.push_back(*rect);
      continue;
    }

    if (w <= SubRectMaxWidth)
      sw = w;
    else
      sw = SubRectMaxWidth;

    sh = maxArea / sw;

    for (sr.tl.y = rect->tl.y; sr.tl.y < rect->br.y; sr.tl.y += sh) {
      sr.br.y = sr.tl.y + sh;
      if (sr.br.y > rect->br.y)
        sr.br.y = rect->br.y;

      for (sr.tl.x = rect->tl.x; sr.tl.x < rect->br.x; sr.tl.x += sw) {
        sr.br.x = sr.tl.x + sw;
        if (sr.br.x > rect->br.x)
          sr.br.x = rect->br.x;

        subRects.push_back(sr);
      }
    }
  }

  // ZRLE maintains a single continuous zlib stream with no stream IDs
  // or reset flags on the wire, so its output can only ever come from
  // one compressor context — it must stay serial. Tight used to be
  // serialised for the same reason, but each Tight encoder instance is
  // now bound to its own wire stream for the connection's lifetime (see
  // the constructor), which makes parallel Tight encoding produce valid
  // streams. Small updates stay serial: threading overhead isn't worth
  // it below a couple of sub-rects per thread.
  bool zrleActive = false;
  bool tightActive = false;
  for (int enc : activeEncoders) {
    if (enc == encoderZRLE)
      zrleActive = true;
    if (enc == encoderTight || enc == encoderTightZstd)
      tightActive = true;
  }

  // Effective parallelism: with Tight active at most 4 encoders can run
  // (one per wire stream), however many threads are configured — the
  // work gate must reflect that or mid-size updates go serial for no
  // reason on high thread counts.
  size_t effThreads = (size_t)nThreads;
  if (tightActive && effThreads > 4)
    effThreads = 4;

  statsSubRects += subRects.size();

  if (nThreads <= 1 || zrleActive ||
      subRects.size() < effThreads * MinParallelRectsPerThread) {
    for (rect = subRects.begin(); rect != subRects.end(); ++rect)
      writeSubRect(*rect, pb);
  } else {
    statsParallelUpdates++;
    writeRectsParallel(subRects, pb);
  }
}

void EncodeManager::writeSubRect(const core::Rect& rect,
                                 const PixelBuffer* pb)
{
  PixelBuffer *ppb;

  Encoder *encoder;

  struct RectInfo info;
  unsigned int divisor, maxColours;

  bool useRLE;
  EncoderType type;

  // FIXME: This is roughly the algorithm previously used by the Tight
  //        encoder. It seems a bit backwards though, that higher
  //        compression setting means spending less effort in building
  //        a palette. It might be that they figured the increase in
  //        zlib setting compensated for the loss.
  if (conn->client.compressLevel == -1)
    divisor = 2 * 8;
  else
    divisor = conn->client.compressLevel * 8;
  if (divisor < 4)
    divisor = 4;

  maxColours = rect.area()/divisor;

  // Special exception inherited from the Tight encoder
  if ((activeEncoders[encoderFullColour] == encoderTightJPEG) ||
      (activeEncoders[encoderFullColour] == encoderJPEG)) {
    if ((conn->client.compressLevel != -1) && (conn->client.compressLevel < 2))
      maxColours = 24;
    else
      maxColours = 96;
  }

  if (maxColours < 2)
    maxColours = 2;

  encoder = encoders[activeEncoders[encoderIndexedRLE]];
  if (maxColours > encoder->maxPaletteSize)
    maxColours = encoder->maxPaletteSize;
  encoder = encoders[activeEncoders[encoderIndexed]];
  if (maxColours > encoder->maxPaletteSize)
    maxColours = encoder->maxPaletteSize;

  ppb = preparePixelBuffer(rect, pb, true);

  if (!analyseRect(ppb, &info, maxColours))
    info.palette.clear();

  // Cost-based RLE choice; see opt/RLEHeuristic.h (the historical
  // check here was unconditionally true).
  useRLE = shouldUseRLE(info.rleRuns, rect.area());

  switch (info.palette.size()) {
  case 0:
    type = encoderFullColour;
    break;
  case 1:
    type = encoderSolid;
    break;
  case 2:
    if (useRLE)
      type = encoderBitmapRLE;
    else
      type = encoderBitmap;
    break;
  default:
    if (useRLE)
      type = encoderIndexedRLE;
    else
      type = encoderIndexed;
  }

  encoder = startRect(rect, type);

  if (encoder->flags & EncoderUseNativePF)
    ppb = preparePixelBuffer(rect, pb, false);

  encoder->writeRect(ppb, info.palette);

  endRect();
}

void EncodeManager::encodeSubRect(WorkerContext* ctx,
                                  const core::Rect& rect,
                                  const PixelBuffer* pb,
                                  rdr::MemOutStream* out,
                                  SubRectResult* res)
{
  // The main thread passes a null context and uses the primary encoder
  // set and scratch buffers; worker threads use their own private set.
  std::vector<Encoder*>& encs = ctx ? ctx->encoders : encoders;
  OffsetPixelBuffer& offBuf = ctx ? ctx->offsetPixelBuffer
                                  : offsetPixelBuffer;
  ManagedPixelBuffer& convBuf = ctx ? ctx->convertedPixelBuffer
                                    : convertedPixelBuffer;

  PixelBuffer *ppb;

  Encoder *encoder;

  struct RectInfo info;
  unsigned int divisor, maxColours;

  bool useRLE;
  EncoderType type;

  // This mirrors the analysis performed by writeSubRect(), but operates
  // entirely on caller-provided state so it is safe to run concurrently.
  if (conn->client.compressLevel == -1)
    divisor = 2 * 8;
  else
    divisor = conn->client.compressLevel * 8;
  if (divisor < 4)
    divisor = 4;

  maxColours = rect.area()/divisor;

  if ((activeEncoders[encoderFullColour] == encoderTightJPEG) ||
      (activeEncoders[encoderFullColour] == encoderJPEG)) {
    if ((conn->client.compressLevel != -1) && (conn->client.compressLevel < 2))
      maxColours = 24;
    else
      maxColours = 96;
  }

  if (maxColours < 2)
    maxColours = 2;

  encoder = encs[activeEncoders[encoderIndexedRLE]];
  if (maxColours > encoder->maxPaletteSize)
    maxColours = encoder->maxPaletteSize;
  encoder = encs[activeEncoders[encoderIndexed]];
  if (maxColours > encoder->maxPaletteSize)
    maxColours = encoder->maxPaletteSize;

  ppb = preparePixelBuffer(offBuf, convBuf, rect, pb, true);

  if (!analyseRect(ppb, &info, maxColours))
    info.palette.clear();

  // Must stay identical to writeSubRect()'s choice; see opt/RLEHeuristic.h.
  useRLE = shouldUseRLE(info.rleRuns, rect.area());

  switch (info.palette.size()) {
  case 0:
    type = encoderFullColour;
    break;
  case 1:
    type = encoderSolid;
    break;
  case 2:
    if (useRLE)
      type = encoderBitmapRLE;
    else
      type = encoderBitmap;
    break;
  default:
    if (useRLE)
      type = encoderIndexedRLE;
    else
      type = encoderIndexed;
  }

  encoder = encs[activeEncoders[type]];

  if (encoder->flags & EncoderUseNativePF)
    ppb = preparePixelBuffer(offBuf, convBuf, rect, pb, false);

  // Redirect the encoder's output into the worker's private buffer.
  encoder->setOutStream(out);
  encoder->writeRect(ppb, info.palette);
  encoder->setOutStream(nullptr);

  res->klass = activeEncoders[type];
  res->type = type;
  res->encoding = encoder->encoding;
  res->rect = rect;
}

void EncodeManager::commitSubRect(const SubRectResult& res,
                                  rdr::MemOutStream* out)
{
  Encoder *encoder;
  int equiv;

  // Replicate the bookkeeping normally performed by startRect()/endRect(),
  // but emit the pre-encoded payload instead of running the encoder. The
  // resulting byte stream is identical to the serial path.
  encoder = encoders[res.klass];

  beforeLength = conn->getOutStream()->length();

  stats[res.klass][res.type].rects++;
  stats[res.klass][res.type].pixels += res.rect.area();
  equiv = 12 + res.rect.area() * (conn->client.pf().bpp/8);
  stats[res.klass][res.type].equivalent += equiv;

  conn->writer()->startRect(res.rect, res.encoding);
  conn->getOutStream()->writeBytes(out->data(), out->length());
  conn->writer()->endRect();

  if ((encoder->flags & EncoderLossy) &&
      ((encoder->losslessQuality == -1) ||
       (encoder->getQualityLevel() < encoder->losslessQuality)))
    updLossyRects.push_back(res.rect);
  else
    updLosslessRects.push_back(res.rect);

  updRefreshedRects.push_back(res.rect);

  stats[res.klass][res.type].bytes +=
    conn->getOutStream()->length() - beforeLength;
}

// Claim loop shared by the main thread (ctx == nullptr, primary encoder
// set) and the pool workers. ORDERING INVARIANT — load-bearing for Tight:
// fetch_add hands each thread a monotonically increasing sequence of
// indices which it processes in claim order, and commitSubRect() below
// runs in index order, so every Tight zlib stream's bytes reach the wire
// in exactly the order its encoder produced them. Replacing this scheme
// with anything that can give a thread an index lower than one it has
// already encoded (work stealing from deques, LIFO queues, ...) would
// silently corrupt the client's zlib state.
void EncodeManager::workerRun(WorkerContext* ctx)
{
  try {
    size_t i, n;

    n = poolRects->size();
    while ((i = poolNextIdx.fetch_add(1)) < n)
      encodeSubRect(ctx, (*poolRects)[i], poolPb,
                    parallelBuffers[i].get(), &parallelResults[i]);
  } catch (...) {
    std::lock_guard<std::mutex> lock(poolExcMutex);
    if (!poolExc)
      poolExc = std::current_exception();
  }
}

void EncodeManager::poolWorkerMain(size_t workerIdx)
{
  uint64_t lastGen = 0;

  for (;;) {
    {
      std::unique_lock<std::mutex> lock(poolMutex);
      poolWakeCV.wait(lock, [&]{ return poolShutdown ||
                                        poolGeneration != lastGen; });
      if (poolShutdown)
        return;
      lastGen = poolGeneration;
      // Workers past the participation cap (e.g. beyond the four Tight
      // streams) skip this generation entirely; they were not counted
      // in poolPending.
      if (workerIdx >= poolParticipants)
        continue;
    }

    workerRun(workers[workerIdx].get());

    {
      std::lock_guard<std::mutex> lock(poolMutex);
      if (--poolPending == 0)
        poolDoneCV.notify_one();
    }
  }
}

void EncodeManager::writeRectsParallel(const std::vector<core::Rect>& rects,
                                       const PixelBuffer* pb)
{
  size_t n = rects.size();
  size_t participants;

  if (n == 0)
    return;

  // Tight has only four zlib streams on the wire: the main thread owns
  // stream 0 and workers 0-2 own streams 1-3 (bound in the constructor),
  // so at most three workers may take part when Tight is active.
  participants = workers.size();
  for (int enc : activeEncoders) {
    if (enc == encoderTight || enc == encoderTightZstd) {
      if (participants > 3)
        participants = 3;
      break;
    }
  }

  // Grow-only result/buffer storage, reused across updates.
  if (parallelResults.size() < n)
    parallelResults.resize(n);
  while (parallelBuffers.size() < n)
    parallelBuffers.emplace_back(new rdr::MemOutStream());
  for (size_t i = 0; i < n; i++)
    parallelBuffers[i]->clear();

  // Start the persistent pool threads on first use.
  if (poolThreads.empty()) {
    poolThreads.reserve(workers.size());
    for (size_t i = 0; i < workers.size(); i++)
      poolThreads.emplace_back(&EncodeManager::poolWorkerMain, this, i);
  }

  poolRects = &rects;
  poolPb = pb;
  poolNextIdx.store(0);
  poolExc = nullptr;

  {
    std::lock_guard<std::mutex> lock(poolMutex);
    poolParticipants = participants;
    poolPending = (int)participants;
    poolGeneration++;
  }
  poolWakeCV.notify_all();

  // The main thread takes part with the primary encoder set (Tight
  // stream 0).
  workerRun(nullptr);

  {
    std::unique_lock<std::mutex> lock(poolMutex);
    poolDoneCV.wait(lock, [&]{ return poolPending == 0; });
  }

  // A worker exception means some deflate context may have advanced past
  // data that will never reach the wire, so the connection must go down
  // with the rethrow — do not catch and carry on.
  if (poolExc)
    std::rethrow_exception(poolExc);

  // Emit the encoded sub-rectangles in their original order so the
  // protocol stream matches the serial encoder exactly.
  for (size_t i = 0; i < n; i++)
    commitSubRect(parallelResults[i], parallelBuffers[i].get());
}

bool EncodeManager::checkSolidTile(const core::Rect& r,
                                   const uint8_t* colourValue,
                                   const PixelBuffer *pb)
{
  const uint8_t* buffer;
  int stride;

  buffer = pb->getBuffer(r, &stride);

  switch (pb->getPF().bpp) {
  case 32:
    return checkSolidTile(r.width(), r.height(),
                          (const uint32_t*)buffer, stride,
                          *(const uint32_t*)colourValue);
  case 16:
    return checkSolidTile(r.width(), r.height(),
                          (const uint16_t*)buffer, stride,
                          *(const uint16_t*)colourValue);
  default:
    return checkSolidTile(r.width(), r.height(),
                          (const uint8_t*)buffer, stride,
                          *(const uint8_t*)colourValue);
  }
}

PixelBuffer* EncodeManager::preparePixelBuffer(const core::Rect& rect,
                                               const PixelBuffer *pb,
                                               bool convert)
{
  return preparePixelBuffer(offsetPixelBuffer, convertedPixelBuffer,
                            rect, pb, convert);
}

PixelBuffer* EncodeManager::preparePixelBuffer(OffsetPixelBuffer& offBuf,
                                               ManagedPixelBuffer& convBuf,
                                               const core::Rect& rect,
                                               const PixelBuffer *pb,
                                               bool convert)
{
  const uint8_t* buffer;
  int stride;

  // Do wo need to convert the data?
  if (convert && conn->client.pf() != pb->getPF()) {
    convBuf.setPF(conn->client.pf());
    convBuf.setSize(rect.width(), rect.height());

    buffer = pb->getBuffer(rect, &stride);
    convBuf.imageRect(pb->getPF(),
                      convBuf.getRect(),
                      buffer, stride);

    return &convBuf;
  }

  // Otherwise we still need to shift the coordinates. We have our own
  // abusive subclass of FullFramePixelBuffer for this.

  buffer = pb->getBuffer(rect, &stride);

  offBuf.update(pb->getPF(), rect.width(), rect.height(),
                buffer, stride);

  return &offBuf;
}

bool EncodeManager::analyseRect(const PixelBuffer *pb,
                                struct RectInfo *info, int maxColours)
{
  const uint8_t* buffer;
  int stride;

  buffer = pb->getBuffer(pb->getRect(), &stride);

  switch (pb->getPF().bpp) {
  case 32:
    return analyseRect(pb->width(), pb->height(),
                       (const uint32_t*)buffer, stride,
                       info, maxColours);
  case 16:
    return analyseRect(pb->width(), pb->height(),
                       (const uint16_t*)buffer, stride,
                       info, maxColours);
  default:
    return analyseRect(pb->width(), pb->height(),
                       (const uint8_t*)buffer, stride,
                       info, maxColours);
  }
}

void EncodeManager::OffsetPixelBuffer::update(const PixelFormat& pf,
                                              int width, int height,
                                              const uint8_t* data_,
                                              int stride_)
{
  format = pf;
  // Forced cast. We never write anything though, so it should be safe.
  setBuffer(width, height, (uint8_t*)data_, stride_);
}

uint8_t* EncodeManager::OffsetPixelBuffer::getBufferRW(const core::Rect& /*r*/, int* /*stride*/)
{
  throw std::logic_error("Invalid write attempt to OffsetPixelBuffer");
}

template<class T>
inline bool EncodeManager::checkSolidTile(int width, int height,
                                          const T* buffer, int stride,
                                          const T colourValue)
{
  // 32bpp is by far the common case (depth-24 desktops); accelerate it.
  static const bool have_avx512 = __builtin_cpu_supports("avx512bw");
  if (sizeof(T) == 4 && have_avx512)
    return avx512_checkSolid32((const uint32_t*)buffer, width, height,
                               stride, (uint32_t)colourValue);
  static const bool have_avx2 = __builtin_cpu_supports("avx2");
  if (sizeof(T) == 4 && have_avx2)
    return avx2_checkSolid32((const uint32_t*)buffer, width, height,
                             stride, (uint32_t)colourValue);

  int pad;

  pad = stride - width;

  while (height--) {
    int width_ = width;
    while (width_--) {
      if (*buffer != colourValue)
        return false;
      buffer++;
    }
    buffer += pad;
  }

  return true;
}

template<class T>
inline bool EncodeManager::analyseRect(int width, int height,
                                       const T* buffer, int stride,
                                       struct RectInfo *info, int maxColours)
{
  // 32bpp is the common case; use AVX2 to skip through runs of one colour,
  // which is exactly where this loop spends its time (large solid / few-
  // colour regions). The scalar path below is the fallback for other depths
  // and non-AVX2 CPUs. Both produce byte-identical palette and run counts.
  static const bool have_avx2 = __builtin_cpu_supports("avx2");
  static const bool have_avx512 = __builtin_cpu_supports("avx512bw");
  const bool useSimd = (sizeof(T) == 4) && have_avx2;
  const bool useSimd512 = (sizeof(T) == 4) && have_avx512;

  T colour;
  int count;

  info->rleRuns = 0;
  info->palette.clear();

  // For efficiency, we only update the palette on changes in colour
  colour = buffer[0];
  count = 0;
  while (height--) {
    const T* rowEnd = buffer + width;
    while (buffer < rowEnd) {
      int avail = (int)(rowEnd - buffer);
      int run;

      if (useSimd512) {
        run = avx512_runLength32((const uint32_t*)buffer, avail,
                                 (uint32_t)colour);
      } else if (useSimd) {
        run = avx2_runLength32((const uint32_t*)buffer, avail, (uint32_t)colour);
      } else {
        run = 0;
        while (run < avail && buffer[run] == colour)
          run++;
      }

      buffer += run;
      count += run;

      if (buffer < rowEnd) {
        // The next pixel differs from the current run colour: close the run
        // and start a new one (counted on the following iteration).
        if (!info->palette.insert(colour, count))
          return false;
        if (info->palette.size() > maxColours)
          return false;

        // FIXME: This doesn't account for switching lines
        info->rleRuns++;

        colour = *buffer;
        count = 0;
      }
    }
    buffer += stride - width;
  }

  // Make sure the final pixels also get counted
  if (!info->palette.insert(colour, count))
    return false;
  if (info->palette.size() > maxColours)
    return false;

  return true;
}
