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

#include <rfb/NvJpegBackend.h>

#ifndef HAVE_NVJPEG

// nvJPEG was not compiled in. Provide a factory that always reports the
// backend as unavailable so callers fall back to the CPU encoders.
namespace rfb {
  std::unique_ptr<JpegGpuBackend> createNvJpegBackend()
  {
    return nullptr;
  }
}

#else // HAVE_NVJPEG

#include <string.h>

#include <vector>

#include <cuda_runtime_api.h>
#include <nvjpeg.h>

#include <core/LogWriter.h>

#include <rfb/PixelFormat.h>
#include <rfb/ClientParams.h> // subsample* constants

using namespace rfb;

static core::LogWriter vlog("NvJpegBackend");

namespace {

class NvJpegBackend : public JpegGpuBackend {
public:
  NvJpegBackend();
  ~NvJpegBackend() override;

  const char* name() const override { return "nvJPEG"; }
  bool available() const override { return initialised; }

  void setQuality(int quality, int subsampling) override;

  bool encodeBatch(const std::vector<JpegBatchItem>& items,
                   const PixelFormat& pf,
                   std::vector<JpegBatchResult>& out) override;

private:
  bool initialised;

  nvjpegHandle_t handle;
  nvjpegEncoderState_t encState;
  nvjpegEncoderParams_t encParams;
  cudaStream_t stream;

  int quality;
  nvjpegChromaSubsampling_t subsampling;

  // Reusable device scratch buffer for the interleaved RGB upload.
  uint8_t* devBuf;
  size_t devBufSize;

  bool ensureDevBuf(size_t needed);
  void teardown();
};

NvJpegBackend::NvJpegBackend()
  : initialised(false), handle(nullptr), encState(nullptr),
    encParams(nullptr), stream(nullptr), quality(92),
    subsampling(NVJPEG_CSS_444), devBuf(nullptr), devBufSize(0)
{
  int devCount = 0;
  if (cudaGetDeviceCount(&devCount) != cudaSuccess || devCount < 1) {
    vlog.info("No CUDA-capable GPU found");
    return;
  }

  if (cudaStreamCreate(&stream) != cudaSuccess) {
    vlog.error("Failed to create CUDA stream");
    return;
  }

  if (nvjpegCreateSimple(&handle) != NVJPEG_STATUS_SUCCESS) {
    vlog.error("nvjpegCreateSimple() failed");
    teardown();
    return;
  }
  if (nvjpegEncoderStateCreate(handle, &encState, stream)
        != NVJPEG_STATUS_SUCCESS) {
    vlog.error("nvjpegEncoderStateCreate() failed");
    teardown();
    return;
  }
  if (nvjpegEncoderParamsCreate(handle, &encParams, stream)
        != NVJPEG_STATUS_SUCCESS) {
    vlog.error("nvjpegEncoderParamsCreate() failed");
    teardown();
    return;
  }

  nvjpegEncoderParamsSetQuality(encParams, quality, stream);
  nvjpegEncoderParamsSetSamplingFactors(encParams, subsampling, stream);
  nvjpegEncoderParamsSetOptimizedHuffman(encParams, 1, stream);

  initialised = true;
  vlog.info("nvJPEG backend initialised on CUDA device 0");
}

NvJpegBackend::~NvJpegBackend()
{
  teardown();
}

void NvJpegBackend::teardown()
{
  if (devBuf) { cudaFree(devBuf); devBuf = nullptr; devBufSize = 0; }
  if (encParams) { nvjpegEncoderParamsDestroy(encParams); encParams = nullptr; }
  if (encState) { nvjpegEncoderStateDestroy(encState); encState = nullptr; }
  if (handle) { nvjpegDestroy(handle); handle = nullptr; }
  if (stream) { cudaStreamDestroy(stream); stream = nullptr; }
  initialised = false;
}

bool NvJpegBackend::ensureDevBuf(size_t needed)
{
  if (needed <= devBufSize)
    return true;
  if (devBuf)
    cudaFree(devBuf);
  if (cudaMalloc((void**)&devBuf, needed) != cudaSuccess) {
    devBuf = nullptr;
    devBufSize = 0;
    return false;
  }
  devBufSize = needed;
  return true;
}

void NvJpegBackend::setQuality(int quality_, int subsampling_)
{
  if (!initialised)
    return;

  if (quality_ < 1) quality_ = 1;
  if (quality_ > 100) quality_ = 100;
  quality = quality_;

  switch (subsampling_) {
  case subsample2X: subsampling = NVJPEG_CSS_422; break;
  case subsample4X: subsampling = NVJPEG_CSS_420; break;
  case subsampleGray: subsampling = NVJPEG_CSS_GRAY; break;
  default:          subsampling = NVJPEG_CSS_444; break;
  }

  nvjpegEncoderParamsSetQuality(encParams, quality, stream);
  nvjpegEncoderParamsSetSamplingFactors(encParams, subsampling, stream);
}

bool NvJpegBackend::encodeBatch(const std::vector<JpegBatchItem>& items,
                                const PixelFormat& pf,
                                std::vector<JpegBatchResult>& out)
{
  if (!initialised)
    return false;

  out.clear();
  out.resize(items.size());

  // Pack each item into interleaved RGB on the host (cheap relative to
  // the JPEG DCT/Huffman stage, which is what we offload), upload to the
  // GPU, then queue the encode on our CUDA stream. nvJPEG processes the
  // queued encodes and we retrieve each bitstream afterwards. Issuing
  // all encodes on one stream lets the driver overlap transfer and
  // compute across the batch.
  std::vector<uint8_t> hostRgb;

  for (size_t i = 0; i < items.size(); i++) {
    const JpegBatchItem& it = items[i];
    out[i].ok = false;

    size_t pixels = (size_t)it.width * it.height;
    size_t rgbBytes = pixels * 3;

    hostRgb.resize(rgbBytes);
    // PixelFormat::rgbFromBuffer converts the native pixels to packed
    // 24-bit RGB, exactly as JpegCompressor does for the CPU path.
    pf.rgbFromBuffer(hostRgb.data(), it.data, it.width, it.stride, it.height);

    if (!ensureDevBuf(rgbBytes))
      return false; // out of device memory -> whole-batch CPU fallback

    if (cudaMemcpyAsync(devBuf, hostRgb.data(), rgbBytes,
                        cudaMemcpyHostToDevice, stream) != cudaSuccess)
      return false;

    nvjpegImage_t src;
    memset(&src, 0, sizeof(src));
    src.channel[0] = devBuf;
    src.pitch[0] = (size_t)it.width * 3;

    nvjpegStatus_t st =
      nvjpegEncodeImage(handle, encState, encParams, &src,
                        NVJPEG_INPUT_RGBI, it.width, it.height, stream);
    if (st != NVJPEG_STATUS_SUCCESS) {
      vlog.debug("nvjpegEncodeImage failed for item %zu (status %d)",
                 i, (int)st);
      continue; // leave item not-ok -> per-item CPU fallback
    }

    // Retrieve the compressed size, then the bitstream.
    size_t length = 0;
    if (nvjpegEncodeRetrieveBitstream(handle, encState, nullptr, &length,
                                      stream) != NVJPEG_STATUS_SUCCESS)
      continue;

    cudaStreamSynchronize(stream);

    out[i].jpeg.resize(length);
    if (nvjpegEncodeRetrieveBitstream(handle, encState, out[i].jpeg.data(),
                                      &length, stream)
          != NVJPEG_STATUS_SUCCESS) {
      out[i].jpeg.clear();
      continue;
    }
    cudaStreamSynchronize(stream);
    out[i].jpeg.resize(length);
    out[i].ok = true;
  }

  return true;
}

} // anonymous namespace

namespace rfb {
  std::unique_ptr<JpegGpuBackend> createNvJpegBackend()
  {
    std::unique_ptr<NvJpegBackend> backend(new NvJpegBackend());
    if (!backend->available())
      return nullptr;
    return backend;
  }
}

#endif // HAVE_NVJPEG
