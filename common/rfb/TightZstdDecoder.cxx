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

#include <rdr/ZstdInStream.h>
#include <rfb/TightZstdDecoder.h>

using namespace rfb;

rdr::DecompressInStream* TightZstdDecoder::createStream()
{
  return new rdr::ZstdInStream();
}
