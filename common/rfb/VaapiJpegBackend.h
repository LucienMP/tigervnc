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
// VaapiJpegBackend implements JpegGpuBackend on top of VA-API
// (VAProfileJPEGBaseline / VAEntrypointEncPicture). This is the
// vendor-neutral GPU JPEG path and works on Intel GPUs (Gen9+) and AMD
// GPUs whose VCN block exposes a JPEG encode entrypoint.
//
// It is only compiled when ENABLE_VAAPI is configured and the libva
// development packages are found (HAVE_VAAPI). On any other build,
// createVaapiJpegBackend() returns nullptr so that callers transparently
// fall back to the CPU JPEG encoders.
//

#ifndef __RFB_VAAPIJPEGBACKEND_H__
#define __RFB_VAAPIJPEGBACKEND_H__

#include <rfb/JpegGpuBackend.h>

// The factory createVaapiJpegBackend() is declared in JpegGpuBackend.h.

namespace rfb {
  // Enumerate all DRI render nodes, probe VA-API on each, and log every
  // encode-capable profile found.  Safe to call at any time; performs no
  // persistent allocation.  No-op when built without ENABLE_VAAPI.
  void vaapiLogCapabilities();

  // Detailed startup report: per render node permissions, driver and
  // encode entrypoints, each with a reason when unavailable.
  void vaapiReportNodes();
}

#endif
