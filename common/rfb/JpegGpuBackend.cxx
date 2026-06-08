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

#include <stdexcept>

#include <core/Configuration.h>
#include <core/LogWriter.h>

#include <rfb/JpegGpuBackend.h>

using namespace rfb;

static core::LogWriter vlog("JpegGpuBackend");

// Selects whether and how to offload full-colour JPEG encoding to a GPU.
// Default is "off"; the GPU path only helps high-resolution full-colour
// workloads where the CPU encoders are the bottleneck (see the
// tests/perf JPEG baseline), so it must be opted into explicitly.
static core::EnumParameter
  jpegGpuModeParam("JpegGpuMode",
                   "GPU offload for full-colour JPEG encoding: "
                   "off, auto, nvjpeg or vaapi",
                   {"off", "auto", "nvjpeg", "vaapi"}, "off");

// When set, a failure to obtain the explicitly requested GPU backend is
// fatal rather than silently falling back to the CPU encoders. This
// mirrors the strict behaviour of the H.264 accel mode.
static core::BoolParameter
  jpegGpuStrict("JpegGpuStrict",
                "Treat an unavailable requested GPU JPEG backend as a "
                "fatal error instead of falling back to the CPU encoder",
                false);

JpegGpuMode rfb::getJpegGpuMode()
{
  if (jpegGpuModeParam == "auto")
    return jpegGpuAuto;
  if (jpegGpuModeParam == "nvjpeg")
    return jpegGpuNvjpeg;
  if (jpegGpuModeParam == "vaapi")
    return jpegGpuVaapi;
  return jpegGpuOff;
}

std::unique_ptr<JpegGpuBackend> rfb::createJpegGpuBackend()
{
  JpegGpuMode mode = getJpegGpuMode();

  if (mode == jpegGpuOff)
    return nullptr;

  std::unique_ptr<JpegGpuBackend> backend;

  switch (mode) {
  case jpegGpuNvjpeg:
    backend = createNvJpegBackend();
    if (!backend || !backend->available()) {
      vlog.error("nvJPEG backend was requested but is not available "
                 "(no NVIDIA GPU, or not built with ENABLE_NVJPEG)");
      if (jpegGpuStrict)
        throw std::runtime_error("Requested nvJPEG backend unavailable");
      vlog.info("Falling back to CPU JPEG encoding");
      return nullptr;
    }
    break;
  case jpegGpuVaapi:
    backend = createVaapiJpegBackend();
    if (!backend || !backend->available()) {
      vlog.error("VA-API JPEG backend was requested but is not available "
                 "(no JPEG-encode-capable GPU, or not built with "
                 "ENABLE_VAAPI)");
      if (jpegGpuStrict)
        throw std::runtime_error("Requested VA-API backend unavailable");
      vlog.info("Falling back to CPU JPEG encoding");
      return nullptr;
    }
    break;
  case jpegGpuAuto:
    // Try NVIDIA nvJPEG first, then the vendor-neutral VA-API backend
    // (Intel / AMD).
    backend = createNvJpegBackend();
    if (backend && backend->available())
      break;
    backend = createVaapiJpegBackend();
    if (backend && backend->available())
      break;
    backend.reset();
    vlog.info("No GPU JPEG backend available; using CPU JPEG encoding");
    return nullptr;
  default:
    return nullptr;
  }

  if (backend && backend->available()) {
    vlog.info("Using GPU JPEG backend: %s", backend->name());
    return backend;
  }

  return nullptr;
}
