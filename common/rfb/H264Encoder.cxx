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

#include <string.h>

#include <algorithm>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}

#include <core/Configuration.h>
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

static core::EnumParameter h264BackendParam("H264Backend",
  "H.264 encode backend: auto tries VAAPI hardware encode first and "
  "falls back to software (libx264/libopenh264)",
  {"auto", "vaapi", "software"}, "auto");

static core::StringParameter h264DeviceParam("H264Device",
  "DRM render node for VAAPI H.264 encoding (e.g. /dev/dri/renderD129); "
  "empty probes all render nodes",
  "");

// Map a 32bpp 888 PixelFormat onto the equivalent packed libav format so
// the framebuffer can be fed to swscale directly, with no intermediate
// RGB24 conversion pass.
static AVPixelFormat mapAvFormat(const PixelFormat& pf)
{
  if (pf.bpp != 32 || !pf.is888())
    return AV_PIX_FMT_NONE;

  // Probe the channel byte order by encoding pure colours and looking
  // at where the bytes land in memory — this respects endianness
  // without needing PixelFormat internals.
  uint32_t rp = pf.pixelFromRGB((uint8_t)0xff, (uint8_t)0, (uint8_t)0);
  uint32_t gp = pf.pixelFromRGB((uint8_t)0, (uint8_t)0xff, (uint8_t)0);
  uint32_t bp = pf.pixelFromRGB((uint8_t)0, (uint8_t)0, (uint8_t)0xff);

  uint8_t rb[4], gb[4], bb[4];
  memcpy(rb, &rp, 4);
  memcpy(gb, &gp, 4);
  memcpy(bb, &bp, 4);

  int r = -1, g = -1, b = -1;
  for (int i = 0; i < 4; i++) {
    if (rb[i] == 0xff) r = i;
    if (gb[i] == 0xff) g = i;
    if (bb[i] == 0xff) b = i;
  }

  if (b == 0 && g == 1 && r == 2)
    return AV_PIX_FMT_BGR0;
  if (r == 0 && g == 1 && b == 2)
    return AV_PIX_FMT_RGB0;
  if (r == 1 && g == 2 && b == 3)
    return AV_PIX_FMT_0RGB;
  if (b == 1 && g == 2 && r == 3)
    return AV_PIX_FMT_0BGR;

  return AV_PIX_FMT_NONE;
}

bool H264Encoder::isAvailable()
{
  return avcodec_find_encoder_by_name("libx264") != nullptr ||
         avcodec_find_encoder_by_name("libopenh264") != nullptr ||
         avcodec_find_encoder(AV_CODEC_ID_H264) != nullptr;
}

H264Encoder::H264Encoder()
  : avctx(nullptr), frame(nullptr), hwFrame(nullptr), pkt(nullptr),
    hwDevice(nullptr), hwFrames(nullptr), sws(nullptr),
    backend(BackendNone), vaapiBroken(false),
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
  if (hwFrame) av_frame_free(&hwFrame);
  if (pkt) av_packet_free(&pkt);
  if (avctx) avcodec_free_context(&avctx);
  if (hwFrames) av_buffer_unref(&hwFrames);
  if (hwDevice) av_buffer_unref(&hwDevice);
  backend = BackendNone;
  width = height = 0;
}

void H264Encoder::setQualityLevel(int level)
{
  int newCrf;

  // RFB quality 0 (worst) .. 9 (best) -> CRF/QP 34 .. 16. -1 keeps the
  // default.
  if (level < 0)
    newCrf = 25;
  else {
    if (level > 9) level = 9;
    newCrf = 34 - 2 * level;
  }

  if (newCrf == crf)
    return;

  crf = newCrf;
  // Takes effect on the next (re)configure.
  if (avctx) {
    release();
    needReset = true;
  }
}

bool H264Encoder::supportsPixelFormat(const PixelFormat& /*pf*/) const
{
  // Directly-mappable 888 formats feed swscale as-is; anything else goes
  // through the packed-RGB24 fallback, so every format works as long as
  // an encoder exists.
  return ready;
}

bool H264Encoder::setupVaapi(int w, int h)
{
  const AVCodec* codec = avcodec_find_encoder_by_name("h264_vaapi");
  if (!codec)
    return false;

  std::vector<std::string> nodes;
  const char* pinned = h264DeviceParam;
  if (pinned != nullptr && pinned[0] != '\0') {
    nodes.push_back(pinned);
  } else {
    for (int i = 128; i < 132; i++)
      nodes.push_back("/dev/dri/renderD" + std::to_string(i));
  }

  for (const std::string& node : nodes) {
    if (av_hwdevice_ctx_create(&hwDevice, AV_HWDEVICE_TYPE_VAAPI,
                               node.c_str(), nullptr, 0) < 0)
      continue;

    hwFrames = av_hwframe_ctx_alloc(hwDevice);
    if (!hwFrames) {
      av_buffer_unref(&hwDevice);
      continue;
    }

    AVHWFramesContext* fctx = (AVHWFramesContext*)hwFrames->data;
    fctx->format = AV_PIX_FMT_VAAPI;
    fctx->sw_format = AV_PIX_FMT_NV12;
    fctx->width = w;
    fctx->height = h;
    fctx->initial_pool_size = 4;

    if (av_hwframe_ctx_init(hwFrames) < 0)
      goto next;

    avctx = avcodec_alloc_context3(codec);
    if (!avctx)
      goto next;

    avctx->width = w;
    avctx->height = h;
    avctx->time_base = AVRational{1, 1000};
    avctx->framerate = AVRational{60, 1};
    avctx->pix_fmt = AV_PIX_FMT_VAAPI;
    avctx->hw_frames_ctx = av_buffer_ref(hwFrames);
    avctx->max_b_frames = 0;
    avctx->gop_size = INT_MAX;
    // Constant-QP keeps latency flat and maps naturally from the RFB
    // quality level; the CRF scale is close enough to use directly.
    avctx->global_quality = crf;
    av_opt_set(avctx->priv_data, "rc_mode", "CQP", 0);
    // Synchronous operation: with the default async_depth the encoder
    // holds a frame in flight, so every rect would carry the *previous*
    // frame (a permanent one-frame lag) and the final frame of a burst
    // would never be delivered. Depth 1 makes receive_packet sync on
    // the frame just submitted.
    av_opt_set_int(avctx->priv_data, "async_depth", 1, 0);

    // The encode-capable node is only known for sure once the encoder
    // opens (e.g. a display-only GPU passes device creation but has no
    // EncSlice entrypoint).
    if (avcodec_open2(avctx, codec, nullptr) < 0)
      goto next;

    vlog.info("VAAPI H.264 encoder on %s (%dx%d, QP %d)",
              node.c_str(), w, h, crf);
    return true;

  next:
    if (avctx) avcodec_free_context(&avctx);
    if (hwFrames) av_buffer_unref(&hwFrames);
    if (hwDevice) av_buffer_unref(&hwDevice);
  }

  return false;
}

bool H264Encoder::setupSoftware(int w, int h)
{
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

  unsigned int hw = std::thread::hardware_concurrency();

  avctx->width = w;
  avctx->height = h;
  avctx->time_base = AVRational{1, 1000};
  avctx->framerate = AVRational{60, 1};
  avctx->pix_fmt = AV_PIX_FMT_YUV420P;
  avctx->max_b_frames = 0;             // no reordering -> low latency
  avctx->gop_size = INT_MAX;           // we drive key frames ourselves
  avctx->slices = kSlices;
  // Sliced threading adds no frame delay under tune=zerolatency, so a
  // few threads are pure win; frame threading would add latency and
  // stays off.
  avctx->thread_count = std::min(4u, std::max(1u, hw / 2));
  avctx->thread_type = FF_THREAD_SLICE;

  // x264/openh264-specific tuning (ignored by encoders that don't have it).
  av_opt_set(avctx->priv_data, "preset", "ultrafast", 0);
  av_opt_set(avctx->priv_data, "tune", "zerolatency", 0);
  av_opt_set_int(avctx->priv_data, "slices", kSlices, 0);
  av_opt_set_int(avctx->priv_data, "crf", crf, 0);

  if (avcodec_open2(avctx, codec, nullptr) < 0) {
    avcodec_free_context(&avctx);
    return false;
  }

  return true;
}

bool H264Encoder::setup(int w, int h)
{
  release();

  bool wantVaapi = (h264BackendParam != "software") && !vaapiBroken;
  bool requireVaapi = (h264BackendParam == "vaapi");

  if (wantVaapi && setupVaapi(w, h)) {
    backend = BackendVaapi;
  } else if (!requireVaapi && setupSoftware(w, h)) {
    backend = BackendSoftware;
    vlog.info("Software H.264 encoder (%dx%d, %d threads, CRF %d)",
              w, h, avctx->thread_count, crf);
  } else {
    release();
    return false;
  }

  // The staging frame: encoder input for software, upload source for
  // VAAPI (NV12 sw_format).
  frame = av_frame_alloc();
  if (!frame) { release(); return false; }
  frame->format = (backend == BackendVaapi) ? AV_PIX_FMT_NV12
                                            : AV_PIX_FMT_YUV420P;
  frame->width = w;
  frame->height = h;
  if (av_frame_get_buffer(frame, 0) < 0) { release(); return false; }

  if (backend == BackendVaapi) {
    hwFrame = av_frame_alloc();
    if (!hwFrame) { release(); return false; }
  }

  pkt = av_packet_alloc();
  if (!pkt) { release(); return false; }

  width = w;
  height = h;
  needReset = true;     // first frame of a fresh context is an IDR + reset
  return true;
}

// Convert the framebuffer into dst (YUV420P or NV12) in one swscale
// pass. Directly-mappable 32bpp 888 formats feed swscale as-is;
// anything else falls back to a packed-RGB24 intermediate.
bool H264Encoder::convertFrame(const PixelBuffer* pb, AVFrame* dst)
{
  core::Rect r = pb->getRect();
  int w = r.width(), h = r.height();
  int stride;
  const uint8_t* data = pb->getBuffer(r, &stride);

  AVPixelFormat srcFmt = mapAvFormat(pb->getPF());
  const uint8_t* srcPtr;
  int srcStride;

  if (srcFmt != AV_PIX_FMT_NONE) {
    srcPtr = data;
    srcStride = stride * 4;
  } else {
    rgbBuf.resize((size_t)w * h * 3);
    pb->getPF().rgbFromBuffer(rgbBuf.data(), data, w, stride, h);
    srcFmt = AV_PIX_FMT_RGB24;
    srcPtr = rgbBuf.data();
    srcStride = w * 3;
  }

  // No scaling happens (same geometry in and out), so the cheap
  // point filter is the right choice — the decoder side does the same.
  sws = sws_getCachedContext(sws, w, h, srcFmt,
                             w, h, (AVPixelFormat)dst->format,
                             SWS_POINT, nullptr, nullptr, nullptr);
  if (!sws)
    return false;

  if (av_frame_make_writable(dst) < 0)
    return false;

  const uint8_t* srcSlice[1] = { srcPtr };
  int srcStrides[1] = { srcStride };
  sws_scale(sws, srcSlice, srcStrides, 0, h, dst->data, dst->linesize);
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
      if (!convertFrame(pb, frame))
        goto emit;

      AVFrame* sendFrame = frame;

      if (backend == BackendVaapi) {
        av_frame_unref(hwFrame);
        if (av_hwframe_get_buffer(avctx->hw_frames_ctx, hwFrame, 0) < 0)
          goto emit;
        if (av_hwframe_transfer_data(hwFrame, frame, 0) < 0)
          goto emit;
        sendFrame = hwFrame;
      }

      sendFrame->pts = pts++;
      if (needReset)
        sendFrame->pict_type = AV_PICTURE_TYPE_I;    // force IDR
      else
        sendFrame->pict_type = AV_PICTURE_TYPE_NONE;

      if (avcodec_send_frame(avctx, sendFrame) < 0)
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

    // A hardware failure mid-stream shouldn't wedge the session: drop
    // the VAAPI context so the next frame reconfigures (and, marked
    // broken, lands on the software encoder).
    if (backend == BackendVaapi) {
      vlog.error("VAAPI H.264 encode failed; falling back to software");
      vaapiBroken = true;
      release();
    }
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
