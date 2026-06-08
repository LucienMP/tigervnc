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
// NvJpegBackend implements JpegGpuBackend on top of NVIDIA's nvJPEG
// library. It is only compiled when ENABLE_NVJPEG is configured and the
// CUDA / nvJPEG development packages are found (HAVE_NVJPEG). On any
// other build, createNvJpegBackend() returns nullptr so that callers
// transparently fall back to the CPU JPEG encoders.
//

#ifndef __RFB_NVJPEGBACKEND_H__
#define __RFB_NVJPEGBACKEND_H__

#include <rfb/JpegGpuBackend.h>

// The factory createNvJpegBackend() is declared in JpegGpuBackend.h.

#endif
