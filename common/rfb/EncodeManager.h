/* Copyright (C) 2000-2003 Constantin Kaplinsky.  All Rights Reserved.
 * Copyright (C) 2011 D. R. Commander.  All Rights Reserved.
 * Copyright 2014-2022 Pierre Ossman for Cendio AB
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
#ifndef __RFB_ENCODEMANAGER_H__
#define __RFB_ENCODEMANAGER_H__

#include <vector>
#include <memory>

#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

#include <stdint.h>
#include <sys/time.h>

#include <core/Region.h>
#include <core/Timer.h>

#include <rfb/PixelBuffer.h>

namespace rdr { class MemOutStream; }

namespace rfb {

  class SConnection;
  class Encoder;
  class UpdateInfo;
  class PixelBuffer;
  class RenderedCursor;

  struct RectInfo;

  class EncodeManager : public core::Timer::Callback {
  public:
    EncodeManager(SConnection* conn);
    ~EncodeManager();

    void logStats();

    // Periodic throughput report (see the StatsInterval parameter).
    // Called at the end of each update; logs and resets when the
    // interval has elapsed.
    void reportPeriodicStats(double encodeMs);

    // Hack to let ConnParams calculate the client's preferred encoding
    static bool supported(int encoding);

    bool needsLosslessRefresh(const core::Region& req);
    int getNextLosslessRefresh(const core::Region& req);

    void pruneLosslessRefresh(const core::Region& limits);

    void forceRefresh(const core::Region& req);

    void writeUpdate(const UpdateInfo& ui, const PixelBuffer* pb,
                     const RenderedCursor* renderedCursor);

    void writeLosslessRefresh(const core::Region& req,
                              const PixelBuffer* pb,
                              const RenderedCursor* renderedCursor,
                              size_t maxUpdateSize);

  protected:
    void handleTimeout(core::Timer* t) override;

    void doUpdate(bool allowLossy, const core::Region& changed,
                  const core::Region& copied,
                  const core::Point& copy_delta,
                  const PixelBuffer* pb,
                  const RenderedCursor* renderedCursor);
    void prepareEncoders(bool allowLossy);

    core::Region getLosslessRefresh(const core::Region& req,
                                    size_t maxUpdateSize);

    int computeNumRects(const core::Region& changed);

    Encoder* startRect(const core::Rect& rect, int type);
    void endRect();
    void flushRegionBatches();

    void writeCopyRects(const core::Region& copied,
                        const core::Point& delta);
    void writeSolidRects(core::Region* changed, const PixelBuffer* pb);
    void findSolidRect(const core::Rect& rect, core::Region* changed,
                       const PixelBuffer* pb);
    void writeRects(const core::Region& changed, const PixelBuffer* pb);

    void writeSubRect(const core::Rect& rect, const PixelBuffer* pb);

    // Whole-framebuffer H.264 video path, used when the client prefers
    // H.264. Returns true if it handled the update (so the normal per-rect
    // path should be skipped).
    bool writeH264Update(const core::Region& changed,
                         const core::Region& copied,
                         const core::Region& cursorRegion,
                         const PixelBuffer* pb,
                         const RenderedCursor* renderedCursor);

    // Parallel encoding support. A WorkerContext holds a private set of
    // encoders and scratch pixel buffers so that a worker thread can
    // encode a sub-rectangle completely independently of other threads.
    class OffsetPixelBuffer;
    struct WorkerContext;
    struct SubRectResult {
      int klass;
      int type;
      int encoding;
      core::Rect rect;
    };

    void writeRectsParallel(const std::vector<core::Rect>& rects,
                            const PixelBuffer* pb);
    void poolWorkerMain(size_t workerIdx);
    void workerRun(WorkerContext* ctx);
    void encodeSubRect(WorkerContext* ctx, const core::Rect& rect,
                       const PixelBuffer* pb, rdr::MemOutStream* out,
                       SubRectResult* res);
    void commitSubRect(const SubRectResult& res, rdr::MemOutStream* out);
    void configureEncoders(std::vector<Encoder*>& encs, bool allowLossy);

    bool checkSolidTile(const core::Rect& r, const uint8_t* colourValue,
                        const PixelBuffer *pb);

    PixelBuffer* preparePixelBuffer(const core::Rect& rect,
                                    const PixelBuffer* pb, bool convert);

    // Reentrant variant that uses caller-provided scratch buffers so it
    // can be used safely from worker threads.
    PixelBuffer* preparePixelBuffer(OffsetPixelBuffer& offBuf,
                                    ManagedPixelBuffer& convBuf,
                                    const core::Rect& rect,
                                    const PixelBuffer* pb, bool convert);

    bool analyseRect(const PixelBuffer *pb,
                     struct RectInfo *info, int maxColours);

  protected:
    // Templated, optimised methods
    template<class T>
    inline bool checkSolidTile(int width, int height,
                               const T* buffer, int stride,
                               const T colourValue);
    template<class T>
    inline bool analyseRect(int width, int height,
                            const T* buffer, int stride,
                            struct RectInfo *info, int maxColours);

  protected:
    SConnection *conn;

    std::vector<Encoder*> encoders;
    std::vector<int> activeEncoders;

    // Persistent per-connection H.264 video encoder (null unless built with
    // libav). Holds state across frames so updates become P-frames.
    class H264Encoder* h264Encoder;
    // True while H.264 carried the last normal update; throttles the
    // idle lossless refresh (see H264RecentChangeTimeout).
    bool h264Active;

    core::Region lossyRegion;
    core::Region recentlyChangedRegion;
    core::Region pendingRefreshRegion;

    // Per-update batches of the lossy/refresh bookkeeping normally done
    // per sub-rect; applied in bulk by flushRegionBatches() at the end
    // of each update.
    std::vector<core::Rect> updLossyRects;
    std::vector<core::Rect> updLosslessRects;
    std::vector<core::Rect> updRefreshedRects;

    core::Timer recentChangeTimer;

    struct EncoderStats {
      unsigned rects;
      unsigned long long bytes;
      unsigned long long pixels;
      unsigned long long equivalent;
    };
    typedef std::vector< std::vector<struct EncoderStats> > StatsVector;

    unsigned updates;
    // Periodic-report accumulators; deltas since the last report.
    unsigned statsUpdates;
    unsigned long long statsPixels, statsBytes, statsEquivalent;
    double statsEncodeMs, statsEncodeMaxMs;
    double statsCpuSeconds;
    unsigned statsParallelUpdates;
    unsigned long long statsSubRects;
    struct timeval statsLastReport;
    EncoderStats copyStats;
    EncoderStats h264Stats;
    StatsVector stats;
    int activeType;
    int beforeLength;

    class OffsetPixelBuffer : public FullFramePixelBuffer {
    public:
      OffsetPixelBuffer() {}
      virtual ~OffsetPixelBuffer() {}

      void update(const PixelFormat& pf, int width, int height,
                  const uint8_t* data_, int stride);

    private:
      uint8_t* getBufferRW(const core::Rect& r, int* stride) override;
    };

    OffsetPixelBuffer offsetPixelBuffer;
    ManagedPixelBuffer convertedPixelBuffer;

    // Number of encoder threads to use (1 == serial, no threading).
    int nThreads;
    // Extra worker contexts (one per additional thread). Index 0 here
    // corresponds to the second thread; the main thread uses the
    // primary encoders[]/offsetPixelBuffer/convertedPixelBuffer members.
    std::vector<std::unique_ptr<WorkerContext>> workers;

    // Persistent encode-thread pool, started lazily on the first
    // parallel update. Workers sleep until poolGeneration is bumped,
    // drain the shared claim counter, then report completion; see
    // writeRectsParallel() and poolWorkerMain().
    std::vector<std::thread> poolThreads;
    std::mutex poolMutex;
    std::condition_variable poolWakeCV;
    std::condition_variable poolDoneCV;
    uint64_t poolGeneration;
    size_t poolParticipants;
    int poolPending;
    bool poolShutdown;

    // Per-generation shared work state: written by the main thread
    // before the generation bump, read-only while workers run.
    const std::vector<core::Rect>* poolRects;
    const PixelBuffer* poolPb;
    std::atomic<size_t> poolNextIdx;
    std::exception_ptr poolExc;
    std::mutex poolExcMutex;

    // Grow-only, reused across updates to avoid per-update allocation.
    std::vector<SubRectResult> parallelResults;
    std::vector<std::unique_ptr<rdr::MemOutStream>> parallelBuffers;
  };

}

#endif
