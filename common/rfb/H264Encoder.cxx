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

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <core/LogWriter.h>
#include <rdr/OutStream.h>
#include <rfb/PixelBuffer.h>
#include <rfb/PixelFormat.h>
#include <rfb/H264Encoder.h>

using namespace rfb;

static core::LogWriter vlog("H264Encoder");

// Wire flags, mirroring H264Decoder.
static const uint32_t resetContext     = 0x1;
static const uint32_t resetAllContexts = 0x2;

// Number of slices per frame. Multiple slices let the viewer decode a frame
// across several threads (see H264LibavDecoderContext slice threading) with
// no added latency.
static const int kSlices = 8;

bool H264Encoder::isAvailable()
{
  return avcodec_find_encoder_by_name("libx264") != nullptr ||
         avcodec_find_encoder_by_name("libopenh264") != nullptr ||
         avcodec_find_encoder(AV_CODEC_ID_H264) != nullptr;
}

H264Encoder::H264Encoder()
  : avctx(nullptr), frame(nullptr), pkt(nullptr), sws(nullptr),
    width(0), height(0), needReset(true),
    ready(false), crf(25), pts(0)
{
  ready = isAvailable();
  if (!ready)
    vlog.info("No libav H.264 encoder available; H.264 encoding disabled");
}

H264Encoder::~H264Encoder()
{
  release();
}

void H264Encoder::release()
{
  if (sws) { sws_freeContext(sws); sws = nullptr; }
  if (frame) av_frame_free(&frame);
  if (pkt) av_packet_free(&pkt);
  if (avctx) avcodec_free_context(&avctx);
  width = height = 0;
}

void H264Encoder::setQualityLevel(int level)
{
  // RFB quality 0 (worst) .. 9 (best) -> CRF 34 .. 16. -1 keeps the default.
  if (level < 0)
    crf = 25;
  else {
    if (level > 9) level = 9;
    crf = 34 - 2 * level;
  }
  // Takes effect on the next (re)configure.
  if (avctx) {
    release();
    needReset = true;
  }
}

bool H264Encoder::supportsPixelFormat(const PixelFormat& /*pf*/) const
{
  // We convert any native format to packed RGB24 via PixelFormat, so every
  // format is fine as long as a libav H.264 encoder exists.
  return ready;
}

bool H264Encoder::setup(int w, int h)
{
  release();

  const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
  if (!codec)
    codec = avcodec_find_encoder_by_name("libopenh264");
  if (!codec)
    codec = avcodec_find_encoder(AV_CODEC_ID_H264);
  if (!codec)
    return false;

  avctx = avcodec_alloc_context3(codec);
  if (!avctx)
    return false;

  avctx->width = w;
  avctx->height = h;
  avctx->time_base = AVRational{1, 1000};
  avctx->framerate = AVRational{60, 1};
  avctx->pix_fmt = AV_PIX_FMT_YUV420P;
  avctx->max_b_frames = 0;             // no reordering -> low latency
  avctx->gop_size = INT_MAX;           // we drive key frames ourselves
  avctx->slices = kSlices;
  avctx->thread_count = 1;             // encode latency over throughput

  // x264/openh264-specific tuning (ignored by encoders that don't have it).
  av_opt_set(avctx->priv_data, "preset", "ultrafast", 0);
  av_opt_set(avctx->priv_data, "tune", "zerolatency", 0);
  av_opt_set_int(avctx->priv_data, "slices", kSlices, 0);
  av_opt_set_int(avctx->priv_data, "crf", crf, 0);

  if (avcodec_open2(avctx, codec, nullptr) < 0) {
    release();
    return false;
  }

  frame = av_frame_alloc();
  if (!frame) { release(); return false; }
  frame->format = AV_PIX_FMT_YUV420P;
  frame->width = w;
  frame->height = h;
  if (av_frame_get_buffer(frame, 0) < 0) { release(); return false; }

  pkt = av_packet_alloc();
  if (!pkt) { release(); return false; }

  width = w;
  height = h;
  needReset = true;     // first frame of a fresh context is an IDR + reset
  return true;
}

void H264Encoder::writeRect(const PixelBuffer* pb, rdr::OutStream* os)
{
  core::Rect r = pb->getRect();
  int w = r.width(), h = r.height();
  std::vector<uint8_t> nal;
  bool ok = false;

  if (ready && w > 0 && h > 0) {
    if (!avctx || w != width || h != height) {
      if (!setup(w, h))
        goto emit;
    }

    {
      int stride;
      const uint8_t* data = pb->getBuffer(r, &stride);

      // Convert the native framebuffer to packed RGB24 (SIMD-accelerated in
      // PixelFormat), then let swscale do RGB24 -> YUV420P. This keeps us
      // independent of the native byte order.
      rgbBuf.resize((size_t)w * h * 3);
      pb->getPF().rgbFromBuffer(rgbBuf.data(), data, w, stride, h);

      sws = sws_getCachedContext(sws, w, h, AV_PIX_FMT_RGB24,
                                 w, h, AV_PIX_FMT_YUV420P,
                                 SWS_BICUBIC, nullptr, nullptr, nullptr);
      if (!sws)
        goto emit;

      if (av_frame_make_writable(frame) < 0)
        goto emit;

      const uint8_t* srcSlice[1] = { rgbBuf.data() };
      int srcStride[1] = { w * 3 };
      sws_scale(sws, srcSlice, srcStride, 0, h, frame->data, frame->linesize);

      frame->pts = pts++;
      if (needReset)
        frame->pict_type = AV_PICTURE_TYPE_I;    // force IDR
      else
        frame->pict_type = AV_PICTURE_TYPE_NONE;

      if (avcodec_send_frame(avctx, frame) < 0)
        goto emit;

      while (true) {
        int ret = avcodec_receive_packet(avctx, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
          break;
        if (ret < 0) {
          nal.clear();
          goto emit;
        }
        nal.insert(nal.end(), pkt->data, pkt->data + pkt->size);
        av_packet_unref(pkt);
      }
      ok = true;
    }
  }

emit:
  // Emit the RFB H.264 rect payload. On the first frame of a context (or any
  // failure) flag a full reset so the decoder (re)creates its context; the
  // accompanying data is then an IDR, or empty on failure.
  uint32_t reset = needReset ? resetAllContexts : 0;
  if (!ok) {
    nal.clear();
    reset = resetAllContexts;   // tell the decoder to drop state
  }

  os->writeU32((uint32_t)nal.size());
  os->writeU32(reset);
  if (!nal.empty())
    os->writeBytes(nal.data(), nal.size());

  // A successful frame clears the reset flag; a failure leaves needReset set
  // so the next frame is an IDR the decoder can resync on.
  if (ok)
    needReset = false;
  else
    needReset = true;

  (void)resetContext;
}
