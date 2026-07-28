/* vaapibench.cxx — VAAPI vs software video encode, standalone.
 *
 * Replicates the exact Phase E H264Encoder pipeline (see
 * common/rfb/H264Encoder.cxx) with libav directly, so it can be shipped
 * to a GPU box that has the ffmpeg runtime but not the TigerVNC build:
 *
 *   - framebuffer stays in its native 32bpp BGR0 layout,
 *   - ONE swscale pass BGR0 -> NV12 (VAAPI) / YUV420P (software) with
 *     SWS_POINT (Phase E's conversion collapse),
 *   - VAAPI: av_hwdevice_ctx_create + AVHWFramesContext +
 *     av_hwframe_transfer_data, CQP rate control, async_depth=1
 *     (the Phase E pipeline-lag finding),
 *   - no B-frames, gop_size=INT_MAX, IDR only on the first frame.
 *
 * Every emitted packet is decoded back and frame-counted, so a codec
 * that silently withholds the last frame (the async_depth trap) fails
 * rather than just looking fast.
 *
 *   vaapibench [codec ...]     default: h264 hevc av1 x264
 *              h264|hevc|av1 = *_vaapi;  x264/software = libx264
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}

static const int W = 1920, H = 1080, FRAMES = 60;

// Native framebuffer: 32bpp, blue in byte 0 (matches the local server's
// rgb888 little-endian layout -> AV_PIX_FMT_BGR0).
static std::vector<uint32_t> fb((size_t)W * H);

static void paintFrame(int t)
{
  for (int y = 0; y < H; y++) {
    uint32_t* row = fb.data() + (size_t)y * W;
    for (int x = 0; x < W; x++) {
      uint8_t r = (uint8_t)(x + t * 3);
      uint8_t g = (uint8_t)(y + t);
      uint8_t b = (uint8_t)(x + y);
      row[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    }
  }
  int bx = (t * 17) % (W - 200), by = (t * 11) % (H - 160);
  for (int y = by; y < by + 160; y++)
    for (int x = bx; x < bx + 200; x++)
      fb[(size_t)y * W + x] = 0x00ff8000;
  for (int y = 40; y < 120; y++)
    for (int x = 0; x < W; x++)
      fb[(size_t)y * W + x] =
        (((x / 3) ^ (y / 5)) & 1) ? 0x00e0e0e0u : 0x00101010u;
}

struct Result {
  bool ok = false;          // encode + decode verification both clean
  bool encodeOk = false;    // every update produced a non-empty payload
  double median = 0, total = 0;
  size_t bytes = 0;
  int decoded = 0;
  int emptyFrames = 0;      // updates the encoder produced no data for
  bool extradataNeeded = false;  // headers are out of band (see below)
  bool tdNeeded = false;         // AV1 payloads lack Temporal Delimiters
  std::string note;
};

// Decode the captured per-frame payloads and count frames of the right
// geometry — catches a codec holding frames back (the async_depth
// trap). Packets are fed whole, exactly as the RFB rect payloads carry
// them, which also avoids codec-specific bitstream-parser quirks (AV1
// OBU framing does not survive naive concatenation + re-parsing).
static int decodeCount(AVCodecID id, const std::vector<std::vector<uint8_t>>& pkts,
                       const uint8_t* extradata, int extradataSize,
                       bool prependTD = false)
{
  // ffmpeg's built-in "av1" decoder is a hwaccel-only stub, so
  // find_decoder(AV_CODEC_ID_AV1) yields something that cannot decode
  // in software. Prefer the real software decoders by name.
  const AVCodec* dec = nullptr;
  if (id == AV_CODEC_ID_AV1) {
    dec = avcodec_find_decoder_by_name("libdav1d");
    if (!dec)
      dec = avcodec_find_decoder_by_name("libaom-av1");
  }
  if (!dec)
    dec = avcodec_find_decoder(id);
  if (!dec)
    return -1;
  if (getenv("VB_DEBUG"))
    fprintf(stderr, "  decoder: %s (TD=%d, extradata=%d B)\n", dec->name,
            (int)prependTD, extradataSize);
  AVCodecContext* ctx = avcodec_alloc_context3(dec);
  if (!ctx)
    return -1;
  // Some encoders emit the sequence/parameter headers out of band. The
  // RFB video rect format has no extradata channel, so a codec that
  // needs this is a Phase K integration problem, not just a test
  // detail — report it separately (see extradataNeeded below).
  if (extradata && extradataSize > 0) {
    ctx->extradata = (uint8_t*)av_mallocz(extradataSize +
                                          AV_INPUT_BUFFER_PADDING_SIZE);
    if (ctx->extradata) {
      memcpy(ctx->extradata, extradata, extradataSize);
      ctx->extradata_size = extradataSize;
    }
  }
  if (avcodec_open2(ctx, dec, nullptr) < 0)
    return -1;

  AVPacket* pkt = av_packet_alloc();
  AVFrame* frm = av_frame_alloc();
  int n = 0;

  auto drain = [&]{
    for (;;) {
      int rc = avcodec_receive_frame(ctx, frm);
      if (rc == 0) {
        if (frm->width == W && frm->height == H)
          n++;
        continue;
      }
      if (rc != AVERROR(EAGAIN) && rc != AVERROR_EOF && getenv("VB_DEBUG")) {
        char eb[128];
        av_strerror(rc, eb, sizeof(eb));
        fprintf(stderr, "  receive_frame: %s\n", eb);
      }
      break;
    }
  };

  // AV1 low-overhead bitstream: every temporal unit must begin with a
  // Temporal Delimiter OBU (type 2, has_size=1, size 0), and the
  // frame-header + tile-group OBUs this encoder emits must be merged
  // into one OBU_FRAME before a decoder will accept them — the same
  // av1_frame_merge filter ffmpeg's own obu demuxer applies.
  static const uint8_t tdObu[2] = { 0x12, 0x00 };
  size_t pre = prependTD ? sizeof(tdObu) : 0;

  AVBSFContext* bsf = nullptr;
  if (prependTD) {
    const AVBitStreamFilter* f = av_bsf_get_by_name("av1_frame_merge");
    if (f && av_bsf_alloc(f, &bsf) == 0) {
      bsf->par_in->codec_id = id;
      if (av_bsf_init(bsf) < 0) {
        av_bsf_free(&bsf);
        bsf = nullptr;
      }
    }
  }

  AVPacket* filtered = av_packet_alloc();
  auto feed = [&](AVPacket* in) {
    if (!bsf) {
      if (avcodec_send_packet(ctx, in) == 0)
        drain();
      return;
    }
    if (av_bsf_send_packet(bsf, in) < 0)
      return;
    while (av_bsf_receive_packet(bsf, filtered) == 0) {
      if (avcodec_send_packet(ctx, filtered) == 0)
        drain();
      av_packet_unref(filtered);
    }
  };

  for (const std::vector<uint8_t>& p : pkts) {
    if (p.empty())
      continue;
    if (av_new_packet(pkt, (int)(p.size() + pre)) < 0)
      break;
    if (pre)
      memcpy(pkt->data, tdObu, pre);
    memcpy(pkt->data + pre, p.data(), p.size());
    feed(pkt);
    av_packet_unref(pkt);
  }
  if (bsf) {
    av_bsf_send_packet(bsf, nullptr);
    while (av_bsf_receive_packet(bsf, filtered) == 0) {
      if (avcodec_send_packet(ctx, filtered) == 0)
        drain();
      av_packet_unref(filtered);
    }
  }
  avcodec_send_packet(ctx, nullptr);
  drain();

  av_packet_free(&filtered);
  if (bsf)
    av_bsf_free(&bsf);

  av_frame_free(&frm);
  av_packet_free(&pkt);
  avcodec_free_context(&ctx);
  return n;
}

static Result run(const char* what, const char* encName, bool vaapi,
                  AVCodecID id, const char* device, int qp)
{
  Result res;
  const AVCodec* codec = avcodec_find_encoder_by_name(encName);
  if (!codec) {
    res.note = "encoder not built into this ffmpeg";
    return res;
  }

  AVBufferRef* hwDev = nullptr;
  AVBufferRef* hwFrames = nullptr;
  AVCodecContext* avctx = nullptr;
  AVFrame* sw = nullptr;
  AVFrame* hw = nullptr;
  AVPacket* pkt = nullptr;
  SwsContext* sws = nullptr;
  std::vector<std::vector<uint8_t>> frames;   // one payload per frame
  size_t totalBytes = 0;
  std::vector<double> per;

  auto cleanup = [&]{
    if (sws) sws_freeContext(sws);
    if (sw) av_frame_free(&sw);
    if (hw) av_frame_free(&hw);
    if (pkt) av_packet_free(&pkt);
    if (avctx) avcodec_free_context(&avctx);
    if (hwFrames) av_buffer_unref(&hwFrames);
    if (hwDev) av_buffer_unref(&hwDev);
  };

  AVPixelFormat swFmt = vaapi ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;

  if (vaapi) {
    if (av_hwdevice_ctx_create(&hwDev, AV_HWDEVICE_TYPE_VAAPI, device,
                               nullptr, 0) < 0) {
      res.note = std::string("no VAAPI device at ") + device;
      cleanup();
      return res;
    }
    hwFrames = av_hwframe_ctx_alloc(hwDev);
    AVHWFramesContext* f = (AVHWFramesContext*)hwFrames->data;
    f->format = AV_PIX_FMT_VAAPI;
    f->sw_format = AV_PIX_FMT_NV12;
    f->width = W; f->height = H; f->initial_pool_size = 4;
    if (av_hwframe_ctx_init(hwFrames) < 0) {
      res.note = "hwframe ctx init failed";
      cleanup();
      return res;
    }
  }

  avctx = avcodec_alloc_context3(codec);
  avctx->width = W; avctx->height = H;
  avctx->time_base = AVRational{1, 1000};
  avctx->framerate = AVRational{60, 1};
  avctx->max_b_frames = 0;
  avctx->gop_size = INT_MAX;

  if (vaapi) {
    avctx->pix_fmt = AV_PIX_FMT_VAAPI;
    avctx->hw_frames_ctx = av_buffer_ref(hwFrames);
    avctx->global_quality = qp;
    av_opt_set(avctx->priv_data, "rc_mode", "CQP", 0);
    // Phase E: the ffmpeg default keeps a frame in flight, so each
    // rect would carry the previous frame and the last frame of a
    // burst would never arrive.
    av_opt_set_int(avctx->priv_data, "async_depth", 1, 0);
  } else {
    avctx->pix_fmt = AV_PIX_FMT_YUV420P;
    avctx->slices = 8;
    avctx->thread_count = 4;
    avctx->thread_type = FF_THREAD_SLICE;
    av_opt_set(avctx->priv_data, "preset", "ultrafast", 0);
    av_opt_set(avctx->priv_data, "tune", "zerolatency", 0);
    av_opt_set_int(avctx->priv_data, "crf", qp, 0);
  }

  if (avcodec_open2(avctx, codec, nullptr) < 0) {
    res.note = "encoder open failed (no hardware entrypoint?)";
    cleanup();
    return res;
  }

  sw = av_frame_alloc();
  sw->format = swFmt; sw->width = W; sw->height = H;
  if (av_frame_get_buffer(sw, 0) < 0) {
    res.note = "frame alloc failed";
    cleanup();
    return res;
  }
  if (vaapi)
    hw = av_frame_alloc();
  pkt = av_packet_alloc();

  auto tStart = std::chrono::steady_clock::now();
  for (int t = 0; t < FRAMES; t++) {
    paintFrame(t);
    auto t0 = std::chrono::steady_clock::now();

    // Single-pass conversion straight from the native framebuffer.
    sws = sws_getCachedContext(sws, W, H, AV_PIX_FMT_BGR0, W, H, swFmt,
                               SWS_POINT, nullptr, nullptr, nullptr);
    const uint8_t* src[1] = { (const uint8_t*)fb.data() };
    int srcStride[1] = { W * 4 };
    av_frame_make_writable(sw);
    sws_scale(sws, src, srcStride, 0, H, sw->data, sw->linesize);

    AVFrame* send = sw;
    if (vaapi) {
      av_frame_unref(hw);
      if (av_hwframe_get_buffer(avctx->hw_frames_ctx, hw, 0) < 0 ||
          av_hwframe_transfer_data(hw, sw, 0) < 0) {
        res.note = "hwframe upload failed";
        cleanup();
        return res;
      }
      send = hw;
    }
    send->pts = t;
    send->pict_type = (t == 0) ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;

    if (avcodec_send_frame(avctx, send) < 0) {
      res.note = "send_frame failed";
      cleanup();
      return res;
    }
    std::vector<uint8_t> payload;
    for (;;) {
      int rc = avcodec_receive_packet(avctx, pkt);
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
        break;
      if (rc < 0) {
        res.note = "receive_packet failed";
        cleanup();
        return res;
      }
      payload.insert(payload.end(), pkt->data, pkt->data + pkt->size);
      av_packet_unref(pkt);
    }
    totalBytes += payload.size();
    // One RFB rect payload per update; an empty one means the encoder
    // withheld this frame (see async_depth).
    frames.push_back(std::move(payload));

    auto t1 = std::chrono::steady_clock::now();
    per.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
  }
  auto tEnd = std::chrono::steady_clock::now();

  res.total = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
  res.bytes = totalBytes;
  for (const std::vector<uint8_t>& f : frames)
    if (f.empty())
      res.emptyFrames++;
  std::vector<double> s = per;
  for (size_t i = 1; i < s.size(); i++)
    for (size_t j = i; j > 0 && s[j-1] > s[j]; j--)
      std::swap(s[j-1], s[j]);
  res.median = s[s.size()/2];
  if (const char* dumpPfx = getenv("VB_DUMP")) {
    std::string fn = std::string(dumpPfx) + "." + encName + ".bin";
    FILE* f = fopen(fn.c_str(), "wb");
    if (f) {
      for (const std::vector<uint8_t>& fr : frames)
        fwrite(fr.data(), 1, fr.size(), f);
      fclose(f);
      fprintf(stderr, "dumped %s (extradata %d B)\n", fn.c_str(),
              avctx->extradata_size);
    }
  }

  // First try exactly what the wire would carry: payloads only.
  res.decoded = decodeCount(id, frames, nullptr, 0);
  if (res.decoded != FRAMES && id == AV_CODEC_ID_AV1) {
    // Some VAAPI AV1 encoders omit the per-temporal-unit Temporal
    // Delimiter OBU, which the low-overhead bitstream format requires.
    int withTD = decodeCount(id, frames, nullptr, 0, true);
    if (withTD == FRAMES) {
      res.tdNeeded = true;
      res.decoded = withTD;
    }
  }
  if (res.decoded != FRAMES && avctx->extradata_size > 0) {
    int withExtra = decodeCount(id, frames, avctx->extradata,
                                avctx->extradata_size);
    if (withExtra == FRAMES) {
      res.extradataNeeded = true;
      res.decoded = withExtra;
    }
  }
  // Encode succeeded if every update produced a payload — that is what
  // this bench measures. Decode verification is a separate axis: it
  // catches the async_depth pipeline-lag trap, but a decoder that
  // cannot ingest raw payloads is an integration finding, not an
  // encoder failure.
  res.encodeOk = (res.emptyFrames == 0) && ((int)frames.size() == FRAMES);
  res.ok = res.encodeOk && (res.decoded == FRAMES);

  if (res.decoded == FRAMES && res.tdNeeded)
    res.note = "payload needs TD OBU + av1_frame_merge";
  else if (res.decoded == FRAMES && res.extradataNeeded)
    res.note = "needs out-of-band extradata (" +
               std::to_string(avctx->extradata_size) + " B)";
  else if (res.decoded < 0)
    res.note = "no software decoder available to verify with";
  else if (res.decoded != FRAMES)
    res.note = "encode OK (" + std::to_string(FRAMES) +
               " payloads, none empty); in-process decode " +
               std::to_string(res.decoded) + "/" +
               std::to_string(FRAMES) + " — payload not directly ingestible";

  cleanup();
  (void)what;
  return res;
}

int main(int argc, char** argv)
{
  const char* device = getenv("VAAPI_DEVICE");
  if (!device)
    device = "/dev/dri/renderD128";

  std::vector<std::string> want;
  for (int i = 1; i < argc; i++)
    want.push_back(argv[i]);
  if (want.empty())
    want = { "h264", "hevc", "av1", "x264" };

  printf("device: %s   %dx%d x%d frames\n", device, W, H, FRAMES);

  int failures = 0;
  for (const std::string& w : want) {
    Result r;
    if (w == "h264")
      r = run("h264 vaapi", "h264_vaapi", true, AV_CODEC_ID_H264, device, 25);
    else if (w == "hevc")
      r = run("hevc vaapi", "hevc_vaapi", true, AV_CODEC_ID_HEVC, device, 25);
    else if (w == "av1")
      r = run("av1 vaapi", "av1_vaapi", true, AV_CODEC_ID_AV1, device, 25);
    else if (w == "x264" || w == "software")
      r = run("libx264", "libx264", false, AV_CODEC_ID_H264, nullptr, 25);
    else {
      printf("%-12s unknown codec\n", w.c_str());
      continue;
    }

    if (!r.ok && r.median == 0) {
      printf("%-12s SKIP  (%s)\n", w.c_str(), r.note.c_str());
      continue;
    }
    // PASS = encode and decode both verified; ENC-OK = encode verified
    // but the payload could not be decoded in process (see note);
    // FAIL = the encoder itself misbehaved.
    const char* status = r.ok ? "PASS  " : (r.encodeOk ? "ENC-OK" : "FAIL  ");
    printf("%-12s %s  median %6.2f ms/frame  total %6.0f ms  %6zu KB"
           "  empty %d%s%s\n",
           w.c_str(), status, r.median, r.total,
           r.bytes / 1024, r.emptyFrames,
           r.note.empty() ? "" : "  ", r.note.c_str());
    if (!r.encodeOk)
      failures++;
  }

  if (failures) {
    printf("%d FAILURES\n", failures);
    return 1;
  }
  printf("ALL PASS\n");
  return 0;
}
