/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#ifndef WIN32
#include <glob.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <zlib.h>

#ifdef HAVE_ZSTD
#include <zstd.h>
#endif

#ifdef HAVE_LIBAV
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}
#endif

#include <core/LogWriter.h>

#include <rfb/CapabilityReport.h>
#include <rfb/VaapiJpegBackend.h>

using namespace rfb;

static core::LogWriter vlog("Capabilities");

/* ---------------- CPU ---------------- */

static std::string cpuBrand()
{
#if defined(__x86_64__) || defined(__i386__)
  unsigned int regs[4];
  char brand[49];
  memset(brand, 0, sizeof(brand));

  if (!__builtin_cpu_supports("sse"))   // forces cpuid init
    return "";

  for (unsigned int leaf = 0x80000002u; leaf <= 0x80000004u; leaf++) {
    __asm__ __volatile__("cpuid"
                         : "=a"(regs[0]), "=b"(regs[1]),
                           "=c"(regs[2]), "=d"(regs[3])
                         : "a"(leaf), "c"(0));
    memcpy(brand + (leaf - 0x80000002u) * 16, regs, 16);
  }

  // Collapse the padding the brand string is full of
  std::string s(brand);
  size_t start = s.find_first_not_of(' ');
  if (start == std::string::npos)
    return "";
  return s.substr(start);
#else
  return "";
#endif
}

static void reportCpu(CapabilityRole role)
{
  std::string brand = cpuBrand();
  if (!brand.empty())
    vlog.info("CPU: %s", brand.c_str());

#if defined(__x86_64__) || defined(__i386__)
  struct Feature {
    const char* name;
    bool have;
    const char* usedFor;
  };

  bool sse41 = __builtin_cpu_supports("sse4.1");
  bool avx2 = __builtin_cpu_supports("avx2");
  bool avx512 = __builtin_cpu_supports("avx512bw");

  const Feature serverFeatures[] = {
    { "SSE4.1",     sse41,  "pixel format conversion" },
    { "AVX2",       avx2,   "solid/run scan, mono+indexed Tight encode, "
                            "pixel conversion" },
    { "AVX-512BW",  avx512, "solid/run scan, mono Tight encode "
                            "(k-mask bitmap)" },
  };
  const Feature clientFeatures[] = {
    { "SSE4.1",     sse41,  "pixel format conversion" },
    { "AVX2",       avx2,   "Tight palette decode filters, pixel conversion" },
    { "AVX-512BW",  avx512, "not used on the decode path" },
  };

  const Feature* feats = (role == capabilityServer) ? serverFeatures
                                                    : clientFeatures;
  for (int i = 0; i < 3; i++) {
    if (feats[i].have)
      vlog.info("  %-10s yes  (%s)", feats[i].name, feats[i].usedFor);
    else
      vlog.info("  %-10s no   (not supported by this CPU; "
                "falling back to the next tier)", feats[i].name);
  }

  if (avx512)
    vlog.info("  active SIMD tier: AVX-512");
  else if (avx2)
    vlog.info("  active SIMD tier: AVX2");
  else if (sse41)
    vlog.info("  active SIMD tier: SSE4.1");
  else
    vlog.info("  active SIMD tier: scalar (no SIMD acceleration)");
#else
  vlog.info("  SIMD: none (this build targets a non-x86 architecture)");
#endif
}

/* ---------------- compression ---------------- */

static void reportCompression(CapabilityRole role)
{
  const char* dir = (role == capabilityServer) ? "encode" : "decode";

  vlog.info("zlib %s (Tight/ZRLE %s)", zlibVersion(), dir);
#ifdef HAVE_ZLIBNG
  vlog.info("  zlib-ng detected at build time");
#endif

#ifdef HAVE_ZSTD
  vlog.info("zstd %s: TightZstd encoding available "
            "(private encoding, in-tree peers only)", ZSTD_versionString());
#else
  vlog.info("zstd: TightZstd unavailable "
            "(built without libzstd; install libzstd-devel and rebuild)");
#endif
}

/* ---------------- DRM / VA-API ---------------- */

#if !defined(HAVE_VAAPI) && !defined(WIN32)
// Without VA-API there is no driver probe, but device permissions are
// still the most common reason hardware "isn't detected" — report them.
static void reportDrmNodesNoVaapi()
{
  glob_t gl = {};
  glob("/dev/dri/renderD*", 0, nullptr, &gl);

  if (gl.gl_pathc == 0) {
    vlog.info("DRM: no render nodes in /dev/dri "
              "(no GPU, or the driver is not loaded)");
    globfree(&gl);
    return;
  }

  for (size_t i = 0; i < gl.gl_pathc; i++) {
    const char* node = gl.gl_pathv[i];
    struct stat st;
    if (stat(node, &st) != 0)
      continue;
    if (access(node, R_OK | W_OK) == 0) {
      vlog.info("DRM %s: accessible (but this build has no VA-API "
                "support, so it cannot be used)", node);
    } else {
      const struct group* gr = getgrgid(st.st_gid);
      vlog.info("DRM %s: no read/write permission (group '%s', mode %04o)",
                node, gr ? gr->gr_name : "?",
                (unsigned)(st.st_mode & 07777));
    }
  }

  globfree(&gl);
}
#endif


/* ---------------- video codecs ---------------- */

static void reportVideo(CapabilityRole role)
{
#ifndef HAVE_LIBAV
  vlog.info("H.264: unavailable (built without libav; "
            "install ffmpeg/libav development packages and rebuild)");
  (void)role;
  return;
#else
  vlog.info("libav: libavcodec %d.%d.%d",
            LIBAVCODEC_VERSION_MAJOR, LIBAVCODEC_VERSION_MINOR,
            LIBAVCODEC_VERSION_MICRO);

  if (role == capabilityClient) {
    struct Dec { AVCodecID id; const char* name; };
    const Dec decs[] = {
      { AV_CODEC_ID_H264, "H.264" },
    };
    for (const Dec& d : decs) {
      const AVCodec* c = avcodec_find_decoder(d.id);
      if (c)
        vlog.info("  %s decode: yes (%s)", d.name, c->name);
      else
        vlog.info("  %s decode: no (this libav build has no decoder)",
                  d.name);
    }
    return;
  }

  // Server: which encoders exist, hardware first.
  struct Enc { const char* codec; const char* hw; const char* sw; };
  const Enc encs[] = {
    { "H.264", "h264_vaapi", "libx264" },
  };

  for (const Enc& e : encs) {
    const AVCodec* hw = avcodec_find_encoder_by_name(e.hw);
    const AVCodec* sw = avcodec_find_encoder_by_name(e.sw);

    if (hw)
      vlog.info("  %s hardware encoder: %s present "
                "(usable only if a render node below offers the "
                "matching encode entrypoint)", e.codec, e.hw);
    else
      vlog.info("  %s hardware encoder: %s missing from this libav build",
                e.codec, e.hw);

    if (sw)
      vlog.info("  %s software encoder: %s", e.codec, e.sw);
    else
      vlog.info("  %s software encoder: none "
                "(no libx264/libopenh264 in this libav build)", e.codec);
  }
#endif
}

/* ---------------- entry point ---------------- */

void rfb::logCapabilities(CapabilityRole role)
{
  static bool done = false;
  if (done)
    return;
  done = true;

  vlog.info("--- acceleration capabilities (%s) ---",
            (role == capabilityServer) ? "server/encode" : "viewer/decode");

  reportCpu(role);
  reportCompression(role);
  reportVideo(role);

#if defined(HAVE_VAAPI) && !defined(WIN32)
  vaapiReportNodes();
#elif !defined(WIN32)
  vlog.info("VA-API: unavailable (built without libva; "
            "GPU JPEG and hardware video encode are disabled)");
  reportDrmNodesNoVaapi();
#endif

#ifdef HAVE_NVJPEG
  vlog.info("nvJPEG: built in (requires an NVIDIA GPU and CUDA runtime)");
#else
  vlog.info("nvJPEG: unavailable (built without CUDA/nvJPEG)");
#endif

  vlog.info("--- end capabilities ---");
}
