/* h264enc_test.cxx — H.264 encoder path: correctness smoke + perf.
 *
 * Drives rfb::H264Encoder::writeRect() with synthetic 1920x1080 frames
 * (scrolling gradient + moving box + text band — forces real P-frame
 * motion), measures ms/frame, then decodes the emitted rect payloads
 * with libavcodec and verifies every frame comes back at the right
 * geometry. Runs each available backend:
 *
 *   - software (libx264)         — always
 *   - vaapi (h264_vaapi)         — when the H264Backend parameter
 *                                  exists (Phase E+) and hardware works
 *
 * Used for the Phase E before/after: the pre-E encoder does
 * rgbFromBuffer -> RGB24 -> sws BICUBIC -> YUV420P (two full-frame
 * passes) on the main thread; Phase E collapses conversion to a single
 * swscale pass and adds the VAAPI hardware leg.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef HAVE_LIBAV
int main() { printf("SKIP: built without libav\n"); return 0; }
#else

#include <chrono>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <core/Configuration.h>
#include <rdr/MemOutStream.h>
#include <rfb/H264Encoder.h>
#include <rfb/PixelBuffer.h>
#include <rfb/PixelFormat.h>

static const int W = 1920, H = 1080, FRAMES = 60;

static const rfb::PixelFormat fbPF(32, 24, false, true, 255, 255, 255, 0, 8, 16);

static void paintFrame(rfb::ManagedPixelBuffer& fb, int t)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(fb.getRect(), &stride);

  for (int y = 0; y < H; y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < W; x++) {
      uint8_t r = (uint8_t)(x + t * 3);
      uint8_t g = (uint8_t)(y + t);
      uint8_t b = (uint8_t)(x + y);
      row[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    }
  }
  // moving box
  int bx = (t * 17) % (W - 200);
  int by = (t * 11) % (H - 160);
  for (int y = by; y < by + 160; y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = bx; x < bx + 200; x++)
      row[x] = 0x00ff8000;
  }
  // text-ish band
  for (int y = 40; y < 120; y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < W; x++)
      row[x] = (((x / 3) ^ (y / 5)) & 1) ? 0x00e0e0e0 : 0x00101010;
  }
}

static uint32_t rdU32(const uint8_t* p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

// Decode every rect payload in the byte log; return frames decoded.
static int decodeSmoke(const uint8_t* data, size_t len)
{
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  if (!codec) return -1;
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  AVCodecParserContext* parser = av_parser_init(codec->id);
  if (!ctx || !parser || avcodec_open2(ctx, codec, nullptr) < 0)
    return -1;

  AVPacket* pkt = av_packet_alloc();
  AVFrame* frm = av_frame_alloc();
  int decoded = 0;

  std::vector<uint8_t> all;
  size_t off = 0;
  while (off + 8 <= len) {
    uint32_t nalLen = rdU32(data + off);
    off += 8;                        // len + flags
    if (off + nalLen > len) break;
    all.insert(all.end(), data + off, data + off + nalLen);
    off += nalLen;
  }

  if (const char* dump = getenv("H264_DUMP")) {
    FILE* f = fopen(dump, "wb");
    if (f) { fwrite(all.data(), 1, all.size(), f); fclose(f); }
  }

  const uint8_t* p = all.data();
  size_t remain = all.size();
  while (remain > 0) {
    uint8_t* outData; int outSize;
    int used = av_parser_parse2(parser, ctx, &outData, &outSize,
                                p, (int)remain, AV_NOPTS_VALUE,
                                AV_NOPTS_VALUE, 0);
    if (used < 0) break;
    p += used; remain -= used;
    if (outSize > 0) {
      pkt->data = outData; pkt->size = outSize;
      if (avcodec_send_packet(ctx, pkt) == 0) {
        while (avcodec_receive_frame(ctx, frm) == 0) {
          if (frm->width == W && frm->height == H)
            decoded++;
        }
      }
    }
  }
  // Signal EOF to the parser so it flushes its last buffered frame
  {
    uint8_t* outData; int outSize;
    av_parser_parse2(parser, ctx, &outData, &outSize, nullptr, 0,
                     AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (outSize > 0) {
      pkt->data = outData; pkt->size = outSize;
      if (avcodec_send_packet(ctx, pkt) == 0) {
        while (avcodec_receive_frame(ctx, frm) == 0) {
          if (frm->width == W && frm->height == H)
            decoded++;
        }
      }
    }
  }

  // flush
  avcodec_send_packet(ctx, nullptr);
  while (avcodec_receive_frame(ctx, frm) == 0)
    if (frm->width == W && frm->height == H)
      decoded++;

  av_frame_free(&frm);
  av_packet_free(&pkt);
  av_parser_close(parser);
  avcodec_free_context(&ctx);
  return decoded;
}

static bool runBackend(const char* name, bool required, int* failures)
{
  // Pre-Phase-E builds have no H264Backend parameter; setParam then
  // fails and we just run whatever the default path is.
  bool haveParam = core::Configuration::setParam("H264Backend", name);
  if (!haveParam && strcmp(name, "software") != 0) {
    printf("%-10s SKIP (no H264Backend parameter in this build)\n", name);
    return false;
  }

  rfb::ManagedPixelBuffer fb(fbPF, W, H);
  rfb::H264Encoder enc;
  rdr::MemOutStream out(8 * 1024 * 1024);

  if (!enc.isReady()) {
    printf("%-10s SKIP (no encoder available)\n", name);
    return false;
  }

  std::vector<double> perFrame;
  auto tStart = std::chrono::steady_clock::now();
  for (int t = 0; t < FRAMES; t++) {
    paintFrame(fb, t);
    auto t0 = std::chrono::steady_clock::now();
    enc.writeRect(&fb, &out);
    auto t1 = std::chrono::steady_clock::now();
    perFrame.push_back(
      std::chrono::duration<double, std::milli>(t1 - t0).count());
  }
  auto tEnd = std::chrono::steady_clock::now();

  // median
  std::vector<double> s = perFrame;
  for (size_t i = 1; i < s.size(); i++)
    for (size_t j = i; j > 0 && s[j-1] > s[j]; j--)
      std::swap(s[j-1], s[j]);
  double median = s[s.size()/2];
  double total = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

  int decoded = decodeSmoke(out.data(), out.length());
  bool ok = decoded == FRAMES;
  if (!ok) {
    fprintf(stderr, "FAIL %s: decoded %d of %d frames\n", name, decoded,
            FRAMES);
    if (required)
      (*failures)++;
  }

  printf("%-10s %s  median %6.2f ms/frame  (%d frames in %.0f ms, %zu KB)\n",
         name, ok ? "PASS" : "FAIL", median, FRAMES, total,
         out.length() / 1024);
  return ok;
}

int main(int argc, char** argv)
{
  int failures = 0;

  // Optional argv[1] runs a single backend (for external CPU accounting)
  if (argc > 1) {
    runBackend(argv[1], true, &failures);
    return failures ? 1 : 0;
  }

  runBackend("software", true, &failures);
  runBackend("vaapi", false, &failures);

  if (failures) {
    printf("%d FAILURES\n", failures);
    return 1;
  }
  printf("ALL PASS\n");
  return 0;
}

#endif
