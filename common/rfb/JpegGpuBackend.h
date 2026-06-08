/* Copyright 2026 TigerVNC contributors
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

//
// JpegGpuBackend is an abstraction over a hardware-accelerated, batched
// JPEG encoder (e.g. NVIDIA nvJPEG, or VA-API). It is deliberately
// batch-oriented: a single call encodes many rectangles at once, which
// is the only regime in which a discrete GPU can beat a multi-threaded
// libjpeg-turbo (per-tile dispatch is dominated by launch + PCIe
// transfer latency, see tests/perf baseline).
//
// The produced output is ordinary baseline JFIF, so the resulting RFB
// stream remains compatible with all standard clients; this is a
// server-side acceleration only and introduces no new wire encoding.
//

#ifndef __RFB_JPEGGPUBACKEND_H__
#define __RFB_JPEGGPUBACKEND_H__

#include <stdint.h>

#include <memory>
#include <vector>

namespace rfb {

  class PixelFormat;

  // A single rectangle to be encoded. The pixel data is in the pixel
  // format passed to encodeBatch(); stride is given in pixels.
  struct JpegBatchItem {
    const uint8_t* data;
    int stride;
    int width;
    int height;
  };

  // The encoded JFIF bytes for one batch item. ok is false if that
  // particular item could not be encoded on the GPU (the caller should
  // then fall back to the CPU encoder for it).
  struct JpegBatchResult {
    bool ok;
    std::vector<uint8_t> jpeg;
  };

  class JpegGpuBackend {
  public:
    virtual ~JpegGpuBackend() {}

    // Human-readable backend name, for logging.
    virtual const char* name() const = 0;

    // True if the backend successfully initialised and a GPU encoder is
    // usable. A backend that constructs but reports false here must be
    // treated as unavailable (caller falls back to CPU).
    virtual bool available() const = 0;

    // Set the JPEG quality (1..100) and chroma subsampling (one of the
    // rfb::subsample* constants) for subsequent encodeBatch() calls.
    virtual void setQuality(int quality, int subsampling) = 0;

    // Encode every item into out (resized to items.size()). Returns
    // false on a fatal backend error (caller falls back to CPU for the
    // whole batch); individual items may still be marked not-ok.
    virtual bool encodeBatch(const std::vector<JpegBatchItem>& items,
                             const PixelFormat& pf,
                             std::vector<JpegBatchResult>& out) = 0;
  };

  // Backend selection policy, mirroring the H264AccelMode approach.
  enum JpegGpuMode {
    jpegGpuOff,    // never use the GPU (default)
    jpegGpuAuto,   // use the GPU if any backend is available, else CPU
    jpegGpuNvjpeg, // require NVIDIA nvJPEG
    jpegGpuVaapi,  // require VA-API
  };

  // Resolve the configured JpegGpuMode parameter.
  JpegGpuMode getJpegGpuMode();

  // Create a GPU JPEG backend according to the JpegGpuMode parameter.
  // Returns nullptr if the GPU path is disabled or no suitable backend
  // is available. When a specific backend was requested but is missing,
  // a warning is logged (and, if the strict flag is set, this aborts).
  std::unique_ptr<JpegGpuBackend> createJpegGpuBackend();

  // Backend factories. Each returns nullptr when its backend was not
  // compiled in or could not initialise on this host.
  std::unique_ptr<JpegGpuBackend> createNvJpegBackend();
  std::unique_ptr<JpegGpuBackend> createVaapiJpegBackend();

} // namespace rfb

#endif
