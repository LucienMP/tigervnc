/* roundtrip_test.cxx — encode→decode→compare validation of EncodeManager.
 *
 * encperf only measures; its output goes to a discarding stream, so nothing
 * in the tree validates that what EncodeManager emits actually decodes back
 * to the source pixels. This harness closes that gap:
 *
 *   - synthetic framebuffer updates (solid / mono text / palette /
 *     gradient / noise / mixed) are encoded by the real EncodeManager
 *     through a real SConnection into a byte log,
 *   - the byte log is decoded by the real CConnection + DecodeManager
 *     (including its threaded Tight decode) into a shadow framebuffer,
 *   - after every update the shadow framebuffer's hash must equal the
 *     hash the encoder side recorded for the source framebuffer.
 *
 * The scenario deliberately crosses the serial/parallel encoder gate
 * (small updates stay serial, full-screen updates go parallel), changes
 * the compress level mid-run, and is repeated for EncodeThreads=1 and
 * EncodeThreads=4 and for lossless and JPEG modes. In JPEG mode hashes
 * are not compared (lossy); the stream must simply decode cleanly.
 *
 * This is the safety net for any change to wire behaviour — in
 * particular the parallel Tight stream-ownership scheme, whose failure
 * mode (zlib desync) is precisely what a decode of the full byte log
 * detects.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <string>
#include <vector>

#include <core/Configuration.h>
#include <core/Region.h>

#include <rdr/MemInStream.h>
#include <rdr/MemOutStream.h>

#include <rfb/AccessRights.h>
#include <rfb/CConnection.h>
#include <rfb/CMsgReader.h>
#include <rfb/CMsgWriter.h>
#include <rfb/EncodeManager.h>
#include <rfb/PixelBuffer.h>
#include <rfb/PixelFormat.h>
#include <rfb/SConnection.h>
#include <rfb/SMsgWriter.h>
#include <rfb/UpdateTracker.h>
#include <rfb/encodings.h>

static const int W = 1024;
static const int H = 768;

// Same layout encperf uses for its framebuffer
static const rfb::PixelFormat fbPF(32, 24, false, true, 255, 255, 255, 0, 8, 16);

static uint64_t hashPixelBuffer(const rfb::PixelBuffer* pb)
{
  const uint8_t* buffer;
  int stride;
  uint64_t h = 1469598103934665603ull; // FNV-1a 64

  buffer = pb->getBuffer(pb->getRect(), &stride);
  for (int y = 0; y < pb->height(); y++) {
    const uint8_t* row = buffer + (size_t)y * stride * 4;
    for (int i = 0; i < pb->width() * 4; i++) {
      h ^= row[i];
      h *= 1099511628211ull;
    }
  }
  return h;
}

/* ---------------- content generators ---------------- */

static void fillSolid(rfb::ManagedPixelBuffer& fb, const core::Rect& r,
                      uint32_t colour)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      row[x] = colour;
  }
}

static void fillText(rfb::ManagedPixelBuffer& fb, const core::Rect& r,
                     uint32_t bg, uint32_t fg, int phase)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      row[x] = ((((x + phase) / 3) ^ (y / 5)) & 1) ? fg : bg;
  }
}

static void fillPalette(rfb::ManagedPixelBuffer& fb, const core::Rect& r,
                        int phase)
{
  static const uint32_t pal[8] = {
    0x00000000, 0x00ff0000, 0x0000ff00, 0x000000ff,
    0x00ffff00, 0x0000ffff, 0x00ff00ff, 0x00c0c0c0,
  };
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      row[x] = pal[(((x + phase) / 16) + (y / 16)) & 7];
  }
}

static void fillGradient(rfb::ManagedPixelBuffer& fb, const core::Rect& r,
                         int phase)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++) {
      uint8_t rc = (uint8_t)(x + phase);
      uint8_t gc = (uint8_t)(y + phase);
      uint8_t bc = (uint8_t)(x + y);
      row[x] = ((uint32_t)rc << 16) | ((uint32_t)gc << 8) | bc;
    }
  }
}

static void fillNoise(rfb::ManagedPixelBuffer& fb, const core::Rect& r)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      // Depth is 24: only the low three bytes are transmitted, so the
      // top byte must stay clear for a byte-exact round trip.
      row[x] = (((uint32_t)rand() << 16) ^ (uint32_t)rand()) & 0x00ffffff;
  }
}

/* ---------------- server side ---------------- */

class SConn : public rfb::SConnection {
public:
  SConn(bool jpeg, bool zstd) : SConnection(rfb::AccessDefault)
  {
    out = new rdr::MemOutStream(4 * 1024 * 1024);
    setStreams(nullptr, out);
    setWriter(new rfb::SMsgWriter(&client, out));

    manager = new rfb::EncodeManager(this);

    client.setPF(fbPF);
    useZstd = zstd;
    setEncodings(jpeg, 2);
  }

  ~SConn() override
  {
    delete manager;
    delete out;
  }

  // (Re-)negotiate the encoding list; used for the mid-run compress
  // level change.
  void setEncodings(bool jpeg, int compressLevel)
  {
    std::vector<int32_t> encs;
    if (useZstd)
      encs.push_back(rfb::encodingTightZstd);
    encs.push_back(rfb::encodingTight);
    encs.push_back(rfb::encodingCopyRect);
    encs.push_back(rfb::pseudoEncodingLastRect);
    encs.push_back(rfb::pseudoEncodingCompressLevel0 + compressLevel);
    if (jpeg)
      encs.push_back(rfb::pseudoEncodingQualityLevel0 + 8);
    ((rfb::SMsgHandler*)this)->setEncodings(encs.size(), encs.data());
  }

  void writeUpdate(const core::Region& changed, const rfb::PixelBuffer* pb)
  {
    rfb::SimpleUpdateTracker ut;
    rfb::UpdateInfo ui;

    ut.add_changed(changed);
    ut.getUpdateInfo(&ui, core::Region(pb->getRect()));
    manager->writeUpdate(ui, pb, nullptr);
  }

  rdr::MemOutStream* stream() { return out; }

  void setAccessRights(rfb::AccessRights) override {}
  void setDesktopSize(int, int, const rfb::ScreenSet&) override {}
  void keyEvent(uint32_t, uint32_t, bool) override {}
  void pointerEvent(const core::Point&, uint16_t) override {}

private:
  rdr::MemOutStream* out;
  rfb::EncodeManager* manager;
  bool useZstd;
};

/* ---------------- client side ---------------- */

class CConn : public rfb::CConnection {
public:
  CConn(const uint8_t* data, size_t len,
        const std::vector<uint64_t>* expected, bool compare)
    : expectedHashes(expected), compareHashes(compare),
      updatesSeen(0), hashFailures(0)
  {
    in = new rdr::MemInStream(data, len);
    sink = new rdr::MemOutStream();
    setStreams(in, sink);

    setState(RFBSTATE_NORMAL);
    setReader(new rfb::CMsgReader(this, in));
    setWriter(new rfb::CMsgWriter(&server, sink));
    server.setPF(fbPF);
    setDesktopSize(W, H);
  }

  ~CConn() override
  {
    delete in;
    delete sink;
  }

  void runToEnd()
  {
    try {
      while (true)
        processMsg();
    } catch (rdr::end_of_stream&) {
    }
  }

  void initDone() override {}

  void resizeFramebuffer() override
  {
    setFramebuffer(new rfb::ManagedPixelBuffer(fbPF, server.width(),
                                               server.height()));
  }

  void framebufferUpdateEnd() override
  {
    CConnection::framebufferUpdateEnd();

    if (compareHashes) {
      uint64_t got = hashPixelBuffer(getFramebuffer());
      if (updatesSeen >= expectedHashes->size() ||
          got != (*expectedHashes)[updatesSeen]) {
        fprintf(stderr, "FAIL update=%zu decoded hash %016llx != expected\n",
                updatesSeen, (unsigned long long)got);
        hashFailures++;
      }
    }
    updatesSeen++;
  }

  bool dataRect(const core::Rect& r, int encoding) override
  {
    return CConnection::dataRect(r, encoding);
  }

  void setColourMapEntries(int, int, uint16_t*) override {}
  void bell() override {}
  void serverCutText(const char*) override {}
  void getUserPasswd(bool, std::string*, std::string*) override {}
  bool verifyCertificate(unsigned int, const uint8_t*, size_t) override
  { return true; }
  bool verifyHostKey(const uint8_t*, size_t, const char*) override
  { return true; }

  size_t updatesSeen_() const { return updatesSeen; }
  size_t failures() const { return hashFailures; }

private:
  rdr::MemInStream* in;
  rdr::MemOutStream* sink;
  const std::vector<uint64_t>* expectedHashes;
  bool compareHashes;
  size_t updatesSeen;
  size_t hashFailures;
};

/* ---------------- scenario ---------------- */

// Runs the update scenario through a fresh SConn; returns the encoded
// byte log and per-update source hashes. Content is deterministic
// (fixed seed) so every configuration encodes identical source pixels.
static void runScenario(bool jpeg, bool zstd, std::vector<uint8_t>* log,
                        std::vector<uint64_t>* hashes,
                        size_t* bytesOut, double* encodeSecs)
{
  SConn sc(jpeg, zstd);

  rfb::ManagedPixelBuffer fb2(fbPF, W, H);
  srand(42);
  fillSolid(fb2, fb2.getRect(), 0x00204060);

  auto encodeStep = [&](const core::Region& reg) {
    sc.writeUpdate(reg, &fb2);
    hashes->push_back(hashPixelBuffer(&fb2));
  };

  auto t0 = std::chrono::steady_clock::now();

  // 1: full-screen gradient (parallel path)

  fillGradient(fb2, fb2.getRect(), 0);
  encodeStep(core::Region(fb2.getRect()));

  // 2: small solid rect (serial path)
  {
    core::Rect r(100, 100, 260, 180);
    fillSolid(fb2, r, 0x00ff8000);
    encodeStep(core::Region(r));
  }

  // 3: full-screen 2-colour text (mono filter, parallel)
  fillText(fb2, fb2.getRect(), 0x00101010, 0x00e0e0e0, 1);
  encodeStep(core::Region(fb2.getRect()));

  // 4: scattered palette blocks (multi-rect region, parallel)
  {
    core::Region reg;
    for (int i = 0; i < 10; i++) {
      int x = (i % 5) * 200 + 8;
      int y = (i / 5) * 350 + 16;
      core::Rect r(x, y, x + 128, y + 128);
      fillPalette(fb2, r, i);
      reg.assign_union(core::Region(r));
    }
    encodeStep(reg);
  }

  // 5: full-screen palette (indexed filter, parallel)
  fillPalette(fb2, fb2.getRect(), 3);
  encodeStep(core::Region(fb2.getRect()));

  // 6: small noise rect (serial, incompressible)
  {
    core::Rect r(300, 300, 428, 400);
    fillNoise(fb2, r);
    encodeStep(core::Region(r));
  }

  // 7: full-screen mixed quadrants (all filters in one update)
  fillGradient(fb2, {0, 0, W / 2, H / 2}, 7);
  fillText(fb2, {W / 2, 0, W, H / 2}, 0x00000000, 0x00ffffff, 2);
  fillPalette(fb2, {0, H / 2, W / 2, H}, 5);
  fillNoise(fb2, {W / 2, H / 2, W / 2 + 96, H / 2 + 96});
  encodeStep(core::Region(fb2.getRect()));

  // Mid-run compress level change: the encoder must switch levels with
  // a valid in-stream transition (Z_SYNC_FLUSH + deflateParams).
  sc.setEncodings(jpeg, 6);

  fillGradient(fb2, fb2.getRect(), 100);
  encodeStep(core::Region(fb2.getRect()));

  fillText(fb2, fb2.getRect(), 0x00202020, 0x00c0ffc0, 9);
  encodeStep(core::Region(fb2.getRect()));

  auto t1 = std::chrono::steady_clock::now();
  *encodeSecs = std::chrono::duration<double>(t1 - t0).count();

  log->assign(sc.stream()->data(),
              sc.stream()->data() + sc.stream()->length());
  *bytesOut = sc.stream()->length();
}

static bool runConfig(int threads, bool jpeg, bool zstd,
                      double* encodeSecs, size_t* bytes)
{
  char tbuf[16];
  snprintf(tbuf, sizeof(tbuf), "%d", threads);
  core::Configuration::setParam("EncodeThreads", tbuf);

  std::vector<uint8_t> log;
  std::vector<uint64_t> hashes;

  runScenario(jpeg, zstd, &log, &hashes, bytes, encodeSecs);

  CConn cc(log.data(), log.size(), &hashes, !jpeg);
  try {
    cc.runToEnd();
  } catch (std::exception& e) {
    fprintf(stderr, "FAIL threads=%d jpeg=%d: decode exception: %s\n",
            threads, jpeg, e.what());
    return false;
  }

  if (cc.updatesSeen_() != hashes.size()) {
    fprintf(stderr, "FAIL threads=%d jpeg=%d: decoded %zu of %zu updates\n",
            threads, jpeg, cc.updatesSeen_(), hashes.size());
    return false;
  }
  if (cc.failures() != 0) {
    fprintf(stderr, "FAIL threads=%d jpeg=%d: %zu hash mismatches\n",
            threads, jpeg, cc.failures());
    return false;
  }
  return true;
}

int main(int, char**)
{
  int failures = 0;
  double t1secs = 0, t4secs = 0;
  size_t t1bytes = 0, t4bytes = 0;

  struct Cfg { int threads; bool jpeg; bool zstd; const char* name; };
  const Cfg cfgs[] = {
    { 1, false, false, "threads=1 lossless" },
    { 4, false, false, "threads=4 lossless" },
    // 8 threads > 4 Tight streams: exercises the participation cap in
    // writeRectsParallel (workers 3+ must skip Tight generations).
    { 8, false, false, "threads=8 lossless" },
    { 1, true,  false, "threads=1 jpeg" },
    { 4, true,  false, "threads=4 jpeg" },
#ifdef HAVE_ZSTD
    { 1, false, true,  "threads=1 zstd" },
    { 4, false, true,  "threads=4 zstd" },
#endif
  };

  double z1secs = 0; size_t z1bytes = 0;
  for (const Cfg& c : cfgs) {
    double secs;
    size_t bytes;
    bool ok = runConfig(c.threads, c.jpeg, c.zstd, &secs, &bytes);
    printf("%-20s %s  %8.1f ms  %9zu bytes\n", c.name,
           ok ? "PASS" : "FAIL", secs * 1000.0, bytes);
    if (!ok)
      failures++;
    if (!c.jpeg && !c.zstd && c.threads == 1) { t1secs = secs; t1bytes = bytes; }
    if (!c.jpeg && !c.zstd && c.threads == 4) { t4secs = secs; t4bytes = bytes; }
    if (c.zstd && c.threads == 1) { z1secs = secs; z1bytes = bytes; }
  }

  if (z1secs > 0 && t1secs > 0) {
    printf("zstd vs zlib (1T lossless): %.1f vs %.1f ms (%.2fx), "
           "bytes %zu vs %zu (%+.1f%%)\n",
           z1secs * 1000.0, t1secs * 1000.0, t1secs / z1secs,
           z1bytes, t1bytes,
           100.0 * ((double)z1bytes - (double)t1bytes) / t1bytes);
  }

  if (t1secs > 0 && t4secs > 0) {
    printf("lossless encode: 1T %.1f ms, 4T %.1f ms (%.2fx), "
           "bytes 1T %zu vs 4T %zu (%+.2f%%)\n",
           t1secs * 1000.0, t4secs * 1000.0, t1secs / t4secs,
           t1bytes, t4bytes,
           100.0 * ((double)t4bytes - (double)t1bytes) / t1bytes);
  }

  if (failures) {
    printf("%d configuration(s) FAILED\n", failures);
    return 1;
  }
  printf("ALL PASS (4 configs, 9 updates each, %dx%d)\n", W, H);
  return 0;
}
