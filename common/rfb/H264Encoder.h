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

#ifndef __RFB_H264ENCODER_H__
#define __RFB_H264ENCODER_H__

#include <stdint.h>

#include <vector>

// Opaque libav forward declarations (defined in the .cxx).
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct AVBufferRef;
struct SwsContext;

namespace rdr { class OutStream; }

namespace rfb {
  class PixelBuffer;
  class PixelFormat;

  // Encodes a whole framebuffer as a persistent H.264 video stream and
  // writes the TigerVNC H.264 rect payload ([U32 len][U32 reset][NAL...]),
  // matching what H264Decoder expects. One instance per connection: the
  // libavcodec encoder context persists across frames so updates become
  // P-frames referencing the previous frame.
  //
  // Backend is selected by the H264Backend parameter (auto|vaapi|
  // software) with the VAAPI device pinned via H264Device; hardware
  // failures fall back to the software (libx264) leg.
  class H264Encoder {
  public:
    H264Encoder();
    ~H264Encoder();

    // True if libav exposes any usable H.264 encoder. Safe to call without
    // an instance (used to decide whether to advertise H.264 at all).
    static bool isAvailable();

    // True if a libav H.264 encoder is available at all.
    bool isReady() const { return ready; }

    // True if this pixel format can be fed to the encoder.
    bool supportsPixelFormat(const PixelFormat& pf) const;

    // Encode pb (full rect) and write one H.264 rect payload to os. Always
    // writes a valid payload: on any internal failure it emits an empty
    // context-reset frame (len 0), so the protocol stream stays consistent.
    void writeRect(const PixelBuffer* pb, rdr::OutStream* os);

    // Map an RFB quality level (0..9, -1 = default) to an encoder QP/CRF.
    // Cheap to call per update: no-op unless the level actually changed.
    void setQualityLevel(int level);

  private:
    enum Backend { BackendNone, BackendSoftware, BackendVaapi };

    bool setup(int width, int height);
    bool setupSoftware(int width, int height);
    bool setupVaapi(int width, int height);
    bool convertFrame(const PixelBuffer* pb, AVFrame* dst);
    void release();

    AVCodecContext* avctx;
    AVFrame* frame;      // software target / VAAPI staging (sw_format)
    AVFrame* hwFrame;    // VAAPI surface frame
    AVPacket* pkt;
    AVBufferRef* hwDevice;
    AVBufferRef* hwFrames;
    SwsContext* sws;

    std::vector<uint8_t> rgbBuf;   // fallback packed RGB24 for exotic formats

    Backend backend;
    bool vaapiBroken;    // hardware failed at runtime; stay on software

    int width, height;
    bool needReset;      // next frame must be an IDR + resetAllContexts
    bool ready;          // a libav H.264 encoder was found
    int crf;
    int64_t pts;
  };
}

#endif
