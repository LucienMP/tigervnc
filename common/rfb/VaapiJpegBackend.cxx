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

#include <rfb/VaapiJpegBackend.h>

#ifndef HAVE_VAAPI

// VA-API was not compiled in.
namespace rfb {
  std::unique_ptr<JpegGpuBackend> createVaapiJpegBackend() { return nullptr; }
  void vaapiLogCapabilities() {}
  void vaapiReportNodes() {}
}

#else // HAVE_VAAPI

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#include <vector>

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_enc_jpeg.h>

#include <core/LogWriter.h>

#include <rfb/PixelFormat.h>
#include <rfb/ClientParams.h> // subsample* constants

using namespace rfb;

static core::LogWriter vlog("VaapiJpegBackend");

namespace {

// ---------------------------------------------------------------------------
// Standard baseline JPEG tables (ITU-T T.81 Annex K). Quantisation tables are
// kept in natural (row-major) order and converted to zig-zag order where the
// hardware / bitstream requires it.
// ---------------------------------------------------------------------------

static const int zigzag[64] = {
   0,  1,  8, 16,  9,  2,  3, 10,
  17, 24, 32, 25, 18, 11,  4,  5,
  12, 19, 26, 33, 40, 48, 41, 34,
  27, 20, 13,  6,  7, 14, 21, 28,
  35, 42, 49, 56, 57, 50, 43, 36,
  29, 22, 15, 23, 30, 37, 44, 51,
  58, 59, 52, 45, 38, 31, 39, 46,
  53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t stdLumQuant[64] = {
  16, 11, 10, 16, 24, 40, 51, 61,
  12, 12, 14, 19, 26, 58, 60, 55,
  14, 13, 16, 24, 40, 57, 69, 56,
  14, 17, 22, 29, 51, 87, 80, 62,
  18, 22, 37, 56, 68,109,103, 77,
  24, 35, 55, 64, 81,104,113, 92,
  49, 64, 78, 87,103,121,120,101,
  72, 92, 95, 98,112,100,103, 99
};

static const uint8_t stdChromQuant[64] = {
  17, 18, 24, 47, 99, 99, 99, 99,
  18, 21, 26, 66, 99, 99, 99, 99,
  24, 26, 56, 99, 99, 99, 99, 99,
  47, 66, 99, 99, 99, 99, 99, 99,
  99, 99, 99, 99, 99, 99, 99, 99,
  99, 99, 99, 99, 99, 99, 99, 99,
  99, 99, 99, 99, 99, 99, 99, 99,
  99, 99, 99, 99, 99, 99, 99, 99
};

// Standard Huffman tables (Annex K.3).
static const uint8_t bitsDcLum[16] = {0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
static const uint8_t valDcLum[12]  = {0,1,2,3,4,5,6,7,8,9,10,11};
static const uint8_t bitsDcChrom[16] = {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
static const uint8_t valDcChrom[12]  = {0,1,2,3,4,5,6,7,8,9,10,11};

static const uint8_t bitsAcLum[16] = {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d};
static const uint8_t valAcLum[162] = {
  0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
  0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
  0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
  0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
  0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
  0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
  0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
  0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
  0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
  0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
  0xf9,0xfa
};

static const uint8_t bitsAcChrom[16] = {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77};
static const uint8_t valAcChrom[162] = {
  0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
  0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
  0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
  0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
  0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
  0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
  0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
  0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
  0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
  0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
  0xf9,0xfa
};

// Scale the standard quantisation table for a given quality (1..100), as per
// the IJG algorithm, returning the result in zig-zag order.
static void scaleQuant(const uint8_t base[64], int quality, uint8_t outZig[64])
{
  int scale;
  if (quality < 1) quality = 1;
  if (quality > 100) quality = 100;
  if (quality < 50) scale = 5000 / quality;
  else scale = 200 - quality * 2;

  uint8_t nat[64];
  for (int i = 0; i < 64; i++) {
    int v = (base[i] * scale + 50) / 100;
    if (v < 1) v = 1;
    if (v > 255) v = 255;
    nat[i] = (uint8_t)v;
  }
  for (int i = 0; i < 64; i++)
    outZig[i] = nat[zigzag[i]];
}

// A simple big-endian byte buffer for building the JPEG header.
struct ByteBuf {
  std::vector<uint8_t> b;
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) { b.push_back(v >> 8); b.push_back(v & 0xff); }
  void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};

// Component sampling for the selected chroma subsampling.
struct Sampling {
  unsigned fourcc;
  unsigned rtFormat;
  int hY, vY; // luma sampling factors (chroma always 1x1)
};

static Sampling samplingFor(int subsampling)
{
  switch (subsampling) {
  case subsample2X: return { VA_FOURCC_422H, VA_RT_FORMAT_YUV422, 2, 1 };
  case subsample4X: return { VA_FOURCC_I420, VA_RT_FORMAT_YUV420, 2, 2 };
  default:          return { VA_FOURCC_444P, VA_RT_FORMAT_YUV444, 1, 1 };
  }
}

// Build the JPEG header (SOI .. SOS) that is fed to the encoder as a packed
// raw header. The hardware appends the entropy-coded scan and EOI, so the
// coded buffer ends up holding a complete baseline JFIF image.
static void buildJpegHeader(ByteBuf& out, int w, int h,
                            const uint8_t lumQuantZig[64],
                            const uint8_t chromQuantZig[64],
                            const Sampling& s)
{
  // SOI
  out.u16(0xFFD8);

  // APP0 / JFIF
  out.u16(0xFFE0); out.u16(16);
  out.u8('J'); out.u8('F'); out.u8('I'); out.u8('F'); out.u8(0);
  out.u8(1); out.u8(1);     // version 1.1
  out.u8(0);                // aspect ratio units
  out.u16(1); out.u16(1);   // X/Y density
  out.u8(0); out.u8(0);     // thumbnail 0x0

  // DQT (two tables, zig-zag order)
  out.u16(0xFFDB); out.u16(2 + 2 * 65);
  out.u8(0x00); out.bytes(lumQuantZig, 64);    // table 0 (luma)
  out.u8(0x01); out.bytes(chromQuantZig, 64);  // table 1 (chroma)

  // SOF0 (baseline), 3 components
  out.u16(0xFFC0); out.u16(8 + 3 * 3);
  out.u8(8);                // precision
  out.u16(h); out.u16(w);
  out.u8(3);                // components
  out.u8(1); out.u8((s.hY << 4) | s.vY); out.u8(0); // Y
  out.u8(2); out.u8(0x11);  out.u8(1);              // Cb
  out.u8(3); out.u8(0x11);  out.u8(1);              // Cr

  // DHT (4 tables)
  auto dht = [&](uint8_t tc_th, const uint8_t bits[16],
                 const uint8_t* vals, int nvals) {
    out.u16(0xFFC4); out.u16(2 + 1 + 16 + nvals);
    out.u8(tc_th);
    out.bytes(bits, 16);
    out.bytes(vals, nvals);
  };
  dht(0x00, bitsDcLum,   valDcLum,   12);  // DC luma
  dht(0x10, bitsAcLum,   valAcLum,  162);  // AC luma
  dht(0x01, bitsDcChrom, valDcChrom, 12);  // DC chroma
  dht(0x11, bitsAcChrom, valAcChrom,162);  // AC chroma

  // SOS
  out.u16(0xFFDA); out.u16(6 + 2 * 3);
  out.u8(3);                // components in scan
  out.u8(1); out.u8(0x00);  // Y:  DC0 AC0
  out.u8(2); out.u8(0x11);  // Cb: DC1 AC1
  out.u8(3); out.u8(0x11);  // Cr: DC1 AC1
  out.u8(0); out.u8(63); out.u8(0); // Ss, Se, Ah/Al
}

// ---------------------------------------------------------------------------
// RGB -> planar YUV (full-range BT.601, as used by JFIF) with the requested
// chroma subsampling. Output planes are tightly packed.
// ---------------------------------------------------------------------------

static void rgbToPlanarYUV(const uint8_t* rgb, int w, int h,
                           int subsampling,
                           std::vector<uint8_t>& Y,
                           std::vector<uint8_t>& U,
                           std::vector<uint8_t>& V)
{
  int cw, ch;
  if (subsampling == subsample4X) { cw = (w + 1) / 2; ch = (h + 1) / 2; }
  else if (subsampling == subsample2X) { cw = (w + 1) / 2; ch = h; }
  else { cw = w; ch = h; }

  Y.assign((size_t)w * h, 0);
  U.assign((size_t)cw * ch, 128);
  V.assign((size_t)cw * ch, 128);

  // Accumulators for chroma averaging.
  std::vector<int> uSum((size_t)cw * ch, 0), vSum((size_t)cw * ch, 0),
                   cnt((size_t)cw * ch, 0);

  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const uint8_t* p = rgb + ((size_t)y * w + x) * 3;
      int r = p[0], g = p[1], b = p[2];
      int yv = (19595 * r + 38470 * g + 7471 * b + 32768) >> 16;
      int cb = ((-11059 * r - 21709 * g + 32768 * b + (128 << 16) + 32768) >> 16);
      int cr = ((32768 * r - 27439 * g - 5329 * b + (128 << 16) + 32768) >> 16);
      if (yv < 0) yv = 0;
      if (yv > 255) yv = 255;
      if (cb < 0) cb = 0;
      if (cb > 255) cb = 255;
      if (cr < 0) cr = 0;
      if (cr > 255) cr = 255;
      Y[(size_t)y * w + x] = (uint8_t)yv;

      int cx, cy;
      if (subsampling == subsample4X) { cx = x / 2; cy = y / 2; }
      else if (subsampling == subsample2X) { cx = x / 2; cy = y; }
      else { cx = x; cy = y; }
      size_t ci = (size_t)cy * cw + cx;
      uSum[ci] += cb; vSum[ci] += cr; cnt[ci]++;
    }
  }
  for (size_t i = 0; i < U.size(); i++) {
    if (cnt[i]) { U[i] = (uint8_t)(uSum[i] / cnt[i]); V[i] = (uint8_t)(vSum[i] / cnt[i]); }
  }
}

// ---------------------------------------------------------------------------

class VaapiJpegBackend : public JpegGpuBackend {
public:
  VaapiJpegBackend();
  ~VaapiJpegBackend() override;

  const char* name() const override { return "VA-API"; }
  bool available() const override { return initialised; }

  void setQuality(int quality, int subsampling) override;

  bool encodeBatch(const std::vector<JpegBatchItem>& items,
                   const PixelFormat& pf,
                   std::vector<JpegBatchResult>& out) override;

private:
  bool initialised;
  int drmFd;
  VADisplay dpy;

  int quality;
  int subsampling;

  bool encodeOne(const JpegBatchItem& it, const PixelFormat& pf,
                 std::vector<uint8_t>& jpeg);
  void teardown();
};

VaapiJpegBackend::VaapiJpegBackend()
  : initialised(false), drmFd(-1), dpy(nullptr),
    quality(92), subsampling(subsampleNone)
{
  // Enumerate all DRI render nodes and pick the first that supports
  // VA-API JPEG encode.  Render nodes are preferred over card nodes
  // (headless-friendly, no display manager required).
  glob_t gl = {};
  glob("/dev/dri/renderD*", 0, nullptr, &gl);
  glob("/dev/dri/card*",    GLOB_APPEND, nullptr, &gl);

  for (size_t i = 0; i < gl.gl_pathc; i++) {
    const char* node = gl.gl_pathv[i];
    int fd = open(node, O_RDWR | O_CLOEXEC);
    if (fd < 0)
      continue;

    VADisplay d = vaGetDisplayDRM(fd);
    if (!d) { close(fd); continue; }

    int major = 0, minor = 0;
    if (vaInitialize(d, &major, &minor) != VA_STATUS_SUCCESS) {
      vaTerminate(d); close(fd); continue;
    }

    // Check for JPEG baseline encode entrypoint on this device.
    int maxEp = vaMaxNumEntrypoints(d);
    std::vector<VAEntrypoint> eps(maxEp);
    int nEp = 0;
    bool haveJpegEnc = false;
    if (vaQueryConfigEntrypoints(d, VAProfileJPEGBaseline, eps.data(), &nEp)
          == VA_STATUS_SUCCESS) {
      for (int j = 0; j < nEp; j++)
        if (eps[j] == VAEntrypointEncPicture)
          haveJpegEnc = true;
    }

    if (!haveJpegEnc) {
      vlog.debug("%s: no JPEG encode entrypoint, skipping", node);
      vaTerminate(d); close(fd); continue;
    }

    // This node works — keep it.
    drmFd = fd;
    dpy = d;
    initialised = true;
    vlog.info("VA-API JPEG backend initialised on %s (%s, libva %d.%d)",
              node, vaQueryVendorString(d), major, minor);
    break;
  }

  globfree(&gl);

  if (!initialised)
    vlog.info("No VA-API device found with JPEG encode support");
}

VaapiJpegBackend::~VaapiJpegBackend()
{
  teardown();
}

void VaapiJpegBackend::teardown()
{
  if (dpy) { vaTerminate(dpy); dpy = nullptr; }
  if (drmFd >= 0) { close(drmFd); drmFd = -1; }
  initialised = false;
}

void VaapiJpegBackend::setQuality(int quality_, int subsampling_)
{
  if (quality_ < 1) quality_ = 1;
  if (quality_ > 100) quality_ = 100;
  quality = quality_;
  subsampling = subsampling_;
}

bool VaapiJpegBackend::encodeBatch(const std::vector<JpegBatchItem>& items,
                                   const PixelFormat& pf,
                                   std::vector<JpegBatchResult>& out)
{
  if (!initialised)
    return false;

  out.clear();
  out.resize(items.size());

  for (size_t i = 0; i < items.size(); i++) {
    out[i].ok = false;
    if (encodeOne(items[i], pf, out[i].jpeg))
      out[i].ok = true;
    else
      out[i].jpeg.clear();
  }
  return true;
}

bool VaapiJpegBackend::encodeOne(const JpegBatchItem& it,
                                 const PixelFormat& pf,
                                 std::vector<uint8_t>& jpeg)
{
  int w = it.width, h = it.height;
  Sampling s = samplingFor(subsampling);

  VAStatus st;
  VAConfigID config = VA_INVALID_ID;
  VAContextID context = VA_INVALID_ID;
  VASurfaceID surface = VA_INVALID_ID;
  VABufferID codedBuf = VA_INVALID_ID;
  std::vector<VABufferID> params;
  VAImage image;
  image.image_id = VA_INVALID_ID;
  bool ok = false;

  auto cleanup = [&]() {
    for (VABufferID b : params)
      if (b != VA_INVALID_ID) vaDestroyBuffer(dpy, b);
    if (image.image_id != VA_INVALID_ID) vaDestroyImage(dpy, image.image_id);
    if (codedBuf != VA_INVALID_ID) vaDestroyBuffer(dpy, codedBuf);
    if (context != VA_INVALID_ID) vaDestroyContext(dpy, context);
    if (surface != VA_INVALID_ID) vaDestroySurfaces(dpy, &surface, 1);
    if (config != VA_INVALID_ID) vaDestroyConfig(dpy, config);
  };

  // Config with the chroma RT format.
  VAConfigAttrib rtAttr;
  rtAttr.type = VAConfigAttribRTFormat;
  rtAttr.value = s.rtFormat;
  st = vaCreateConfig(dpy, VAProfileJPEGBaseline, VAEntrypointEncPicture,
                      &rtAttr, 1, &config);
  if (st != VA_STATUS_SUCCESS) { cleanup(); return false; }

  // Surface + context.
  VASurfaceAttrib fourccAttr;
  fourccAttr.type = VASurfaceAttribPixelFormat;
  fourccAttr.flags = VA_SURFACE_ATTRIB_SETTABLE;
  fourccAttr.value.type = VAGenericValueTypeInteger;
  fourccAttr.value.value.i = (int)s.fourcc;
  st = vaCreateSurfaces(dpy, s.rtFormat, w, h, &surface, 1, &fourccAttr, 1);
  if (st != VA_STATUS_SUCCESS) { cleanup(); return false; }

  st = vaCreateContext(dpy, config, w, h, VA_PROGRESSIVE, &surface, 1,
                       &context);
  if (st != VA_STATUS_SUCCESS) { cleanup(); return false; }

  // Convert the native pixels to packed RGB (as the CPU path does), then to
  // planar YUV for the surface upload.
  std::vector<uint8_t> rgb((size_t)w * h * 3);
  pf.rgbFromBuffer(rgb.data(), it.data, w, it.stride, h);

  std::vector<uint8_t> Y, U, V;
  rgbToPlanarYUV(rgb.data(), w, h, subsampling, Y, U, V);

  // Upload via a VAImage matching the surface fourcc.
  VAImageFormat fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.fourcc = s.fourcc;
  fmt.byte_order = VA_LSB_FIRST;
  fmt.bits_per_pixel = 12; // nominal; driver fills the real layout
  st = vaCreateImage(dpy, &fmt, w, h, &image);
  if (st != VA_STATUS_SUCCESS) { cleanup(); return false; }

  uint8_t* imgBuf = nullptr;
  if (vaMapBuffer(dpy, image.buf, (void**)&imgBuf) != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }
  // image.num_planes / pitches / offsets describe the destination layout.
  // VA fourccs I420/422H/444P are planar Y,U,V (note: I420 order is Y,U,V).
  auto copyPlane = [&](int plane, const std::vector<uint8_t>& src,
                       int sw, int sh) {
    uint8_t* dst = imgBuf + image.offsets[plane];
    int pitch = image.pitches[plane];
    for (int y = 0; y < sh; y++)
      memcpy(dst + (size_t)y * pitch, src.data() + (size_t)y * sw, sw);
  };
  int cw, ch;
  if (subsampling == subsample4X) { cw = (w + 1) / 2; ch = (h + 1) / 2; }
  else if (subsampling == subsample2X) { cw = (w + 1) / 2; ch = h; }
  else { cw = w; ch = h; }
  if (image.num_planes >= 3) {
    copyPlane(0, Y, w, h);
    copyPlane(1, U, cw, ch);
    copyPlane(2, V, cw, ch);
  }
  vaUnmapBuffer(dpy, image.buf);
  if (vaPutImage(dpy, surface, image.image_id, 0, 0, w, h, 0, 0, w, h)
        != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }

  // Coded output buffer.
  unsigned codedSize = (unsigned)w * h * 3 / 2 + 8192;
  st = vaCreateBuffer(dpy, context, VAEncCodedBufferType, codedSize, 1,
                      nullptr, &codedBuf);
  if (st != VA_STATUS_SUCCESS) { cleanup(); return false; }

  // Quantisation tables (zig-zag order).
  uint8_t lumZig[64], chromZig[64];
  scaleQuant(stdLumQuant, quality, lumZig);
  scaleQuant(stdChromQuant, quality, chromZig);

  auto addBuf = [&](VABufferType type, unsigned size, void* data) -> bool {
    VABufferID b = VA_INVALID_ID;
    if (vaCreateBuffer(dpy, context, type, size, 1, data, &b)
          != VA_STATUS_SUCCESS)
      return false;
    params.push_back(b);
    return true;
  };

  // Picture parameter.
  VAEncPictureParameterBufferJPEG pic;
  memset(&pic, 0, sizeof(pic));
  pic.reconstructed_picture = VA_INVALID_ID;
  pic.picture_width = w;
  pic.picture_height = h;
  pic.coded_buf = codedBuf;
  pic.pic_flags.bits.profile = 0;      // baseline
  pic.pic_flags.bits.progressive = 0;
  pic.pic_flags.bits.huffman = 1;
  pic.pic_flags.bits.interleaved = 1;
  pic.pic_flags.bits.differential = 0;
  pic.sample_bit_depth = 8;
  pic.num_scan = 1;
  pic.num_components = 3;
  pic.component_id[0] = 1; pic.component_id[1] = 2; pic.component_id[2] = 3;
  pic.quantiser_table_selector[0] = 0;
  pic.quantiser_table_selector[1] = 1;
  pic.quantiser_table_selector[2] = 1;
  pic.quality = quality;
  if (!addBuf(VAEncPictureParameterBufferType, sizeof(pic), &pic)) {
    cleanup(); return false;
  }

  // Quantisation matrices.
  VAQMatrixBufferJPEG qm;
  memset(&qm, 0, sizeof(qm));
  qm.load_lum_quantiser_matrix = 1;
  qm.load_chroma_quantiser_matrix = 1;
  memcpy(qm.lum_quantiser_matrix, lumZig, 64);
  memcpy(qm.chroma_quantiser_matrix, chromZig, 64);
  if (!addBuf(VAQMatrixBufferType, sizeof(qm), &qm)) { cleanup(); return false; }

  // Huffman tables.
  VAHuffmanTableBufferJPEGBaseline huff;
  memset(&huff, 0, sizeof(huff));
  huff.load_huffman_table[0] = 1;
  huff.load_huffman_table[1] = 1;
  memcpy(huff.huffman_table[0].num_dc_codes, bitsDcLum, 16);
  memcpy(huff.huffman_table[0].dc_values, valDcLum, 12);
  memcpy(huff.huffman_table[0].num_ac_codes, bitsAcLum, 16);
  memcpy(huff.huffman_table[0].ac_values, valAcLum, 162);
  memcpy(huff.huffman_table[1].num_dc_codes, bitsDcChrom, 16);
  memcpy(huff.huffman_table[1].dc_values, valDcChrom, 12);
  memcpy(huff.huffman_table[1].num_ac_codes, bitsAcChrom, 16);
  memcpy(huff.huffman_table[1].ac_values, valAcChrom, 162);
  if (!addBuf(VAHuffmanTableBufferType, sizeof(huff), &huff)) {
    cleanup(); return false;
  }

  // Slice parameter.
  VAEncSliceParameterBufferJPEG slice;
  memset(&slice, 0, sizeof(slice));
  slice.restart_interval = 0;
  slice.num_components = 3;
  slice.components[0].component_selector = 1;
  slice.components[0].dc_table_selector = 0;
  slice.components[0].ac_table_selector = 0;
  slice.components[1].component_selector = 2;
  slice.components[1].dc_table_selector = 1;
  slice.components[1].ac_table_selector = 1;
  slice.components[2].component_selector = 3;
  slice.components[2].dc_table_selector = 1;
  slice.components[2].ac_table_selector = 1;
  if (!addBuf(VAEncSliceParameterBufferType, sizeof(slice), &slice)) {
    cleanup(); return false;
  }

  // Packed JPEG header (the driver appends the entropy-coded scan + EOI).
  ByteBuf hdr;
  buildJpegHeader(hdr, w, h, lumZig, chromZig, s);

  VAEncPackedHeaderParameterBuffer phP;
  memset(&phP, 0, sizeof(phP));
  phP.type = VAEncPackedHeaderRawData;
  phP.bit_length = (unsigned)hdr.b.size() * 8;
  phP.has_emulation_bytes = 0;
  if (!addBuf(VAEncPackedHeaderParameterBufferType, sizeof(phP), &phP)) {
    cleanup(); return false;
  }
  if (!addBuf(VAEncPackedHeaderDataBufferType,
              (unsigned)hdr.b.size(), hdr.b.data())) {
    cleanup(); return false;
  }

  // Submit.
  if (vaBeginPicture(dpy, context, surface) != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }
  if (vaRenderPicture(dpy, context, params.data(), (int)params.size())
        != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }
  if (vaEndPicture(dpy, context) != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }
  if (vaSyncSurface(dpy, surface) != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }

  // Retrieve the coded JPEG.
  VACodedBufferSegment* seg = nullptr;
  if (vaMapBuffer(dpy, codedBuf, (void**)&seg) != VA_STATUS_SUCCESS) {
    cleanup(); return false;
  }
  for (VACodedBufferSegment* p = seg; p != nullptr; p = (VACodedBufferSegment*)p->next) {
    const uint8_t* src = (const uint8_t*)p->buf;
    jpeg.insert(jpeg.end(), src, src + p->size);
  }
  vaUnmapBuffer(dpy, codedBuf);

  ok = !jpeg.empty();
  cleanup();
  return ok;
}

} // anonymous namespace

namespace rfb {

// File scope on purpose: LogWriter registers itself with the logging
// subsystem at construction, and setLogParams() assigns levels by
// walking that list once at startup. A function-local static
// constructed on first use is therefore never given a level and stays
// silent — which is why the previous probe produced no output.
static core::LogWriter vaapiProbeLog("VaapiProbe");

std::unique_ptr<JpegGpuBackend> createVaapiJpegBackend()
{
  std::unique_ptr<VaapiJpegBackend> backend(new VaapiJpegBackend());
  if (!backend->available())
    return nullptr;
  return backend;
}

// Detailed per-node report: permissions, driver, and which codecs the
// driver actually exposes for encode - with a reason whenever something
// expected is missing. Called once at startup by rfb::logCapabilities().
void vaapiReportNodes()
{
  struct ProfileInfo { VAProfile profile; const char* name; };
  static const ProfileInfo probeProfiles[] = {
    { VAProfileJPEGBaseline, "JPEG"       },
    { VAProfileH264Main,     "H.264/AVC"  },
    { VAProfileH264High,     "H.264/AVC"  },
    { VAProfileHEVCMain,     "HEVC/H.265" },
    { VAProfileHEVCMain10,   "HEVC/H.265" },
    { VAProfileVP9Profile0,  "VP9"        },
    { VAProfileAV1Profile0,  "AV1"        },
    { VAProfileAV1Profile1,  "AV1"        },
  };

  glob_t gl = {};
  glob("/dev/dri/renderD*", 0, nullptr, &gl);

  if (gl.gl_pathc == 0) {
    vaapiProbeLog.info("VA-API: no DRM render nodes in /dev/dri "
              "(no GPU present, or its driver is not loaded)");
    globfree(&gl);
    return;
  }

  for (size_t i = 0; i < gl.gl_pathc; i++) {
    const char* node = gl.gl_pathv[i];
    struct stat st;

    if (stat(node, &st) != 0)
      continue;

    // libva reports a permission failure as "No VA display found",
    // which is indistinguishable from absent hardware - name it.
    if (access(node, R_OK | W_OK) != 0) {
      const struct group* gr = getgrgid(st.st_gid);
      vaapiProbeLog.info("%s: NOT usable - no read/write permission "
                "(node is group '%s', mode %04o); add this server's user "
                "to that group", node, gr ? gr->gr_name : "?",
                (unsigned)(st.st_mode & 07777));
      continue;
    }

    int fd = open(node, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      vaapiProbeLog.info("%s: NOT usable - open failed: %s", node, strerror(errno));
      continue;
    }

    VADisplay d = vaGetDisplayDRM(fd);
    if (!d) {
      vaapiProbeLog.info("%s: NOT usable - no VA display for this node", node);
      close(fd);
      continue;
    }

    int major = 0, minor = 0;
    if (vaInitialize(d, &major, &minor) != VA_STATUS_SUCCESS) {
      vaapiProbeLog.info("%s: NOT usable - vaInitialize failed (no VA-API driver "
                "for this device; on Mesa systems check that the "
                "mesa-va-drivers package is installed)", node);
      vaTerminate(d);
      close(fd);
      continue;
    }

    int maxEp = vaMaxNumEntrypoints(d);
    std::vector<VAEntrypoint> eps(maxEp);

    std::string codecs;
    const char* lastAdded = nullptr;
    bool haveJpeg = false, haveH264 = false, haveHevc = false;
    bool haveRoyaltyFree = false;   // VP9 / AV1

    for (const auto& pi : probeProfiles) {
      int nEp = 0;
      if (vaQueryConfigEntrypoints(d, pi.profile, eps.data(), &nEp)
            != VA_STATUS_SUCCESS)
        continue;
      for (int j = 0; j < nEp; j++) {
        if (eps[j] == VAEntrypointEncSlice   ||
            eps[j] == VAEntrypointEncSliceLP ||
            eps[j] == VAEntrypointEncPicture) {
          if (pi.profile == VAProfileJPEGBaseline)
            haveJpeg = true;
          else if (strncmp(pi.name, "H.264", 5) == 0)
            haveH264 = true;
          else if (strncmp(pi.name, "HEVC", 4) == 0)
            haveHevc = true;
          else
            haveRoyaltyFree = true;

          if (!lastAdded || strcmp(pi.name, lastAdded) != 0) {
            if (!codecs.empty()) codecs += ", ";
            codecs += pi.name;
            lastAdded = pi.name;
          }
          break;
        }
      }
    }

    const char* vendor = vaQueryVendorString(d);
    vaapiProbeLog.info("%s: VA-API %d.%d, driver: %s", node, major, minor,
              vendor ? vendor : "?");

    if (codecs.empty())
      vaapiProbeLog.info("  encode: none - this GPU exposes no encode entrypoint "
                "(display-only device, or an ASIC with no encode engine)");
    else
      vaapiProbeLog.info("  encode: %s", codecs.c_str());

    // Royalty-free codecs present while the patented ones are absent is
    // the signature of a distribution driver built without the
    // encumbered codecs, not a hardware limit.
    if (!haveH264 && !haveHevc && haveRoyaltyFree)
      vaapiProbeLog.info("  note: H.264/HEVC encode missing while a royalty-free "
                "codec is present - typical of a Mesa build with "
                "patent-encumbered codecs removed (on Fedora, install "
                "mesa-va-drivers-freeworld to enable them)");

    if (!haveJpeg)
      vaapiProbeLog.info("  JPEG encode: no (GPU JPEG offload unavailable here)");

    vaTerminate(d);
    close(fd);
  }

  globfree(&gl);
}

// Kept for existing callers.
void vaapiLogCapabilities()
{
  vaapiReportNodes();
}

}

#endif // HAVE_VAAPI
