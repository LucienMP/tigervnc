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

#include <assert.h>

#include <rfb/SConnection.h>
#include <rfb/TightZstdEncoder.h>
#include <rfb/encodings.h>

using namespace rfb;

// RFB compress levels 0-9 mapped onto zstd levels. The fast zone (1-3)
// covers the interactive defaults; the top of the RFB scale buys real
// ratio at still-reasonable cost.
static const int zstdLevels[10] = { 1, 1, 2, 3, 3, 5, 7, 9, 12, 17 };

TightZstdEncoder::TightZstdEncoder(SConnection* conn_) :
  TightEncoder(conn_, encodingTightZstd), zstdLevel(3)
{
}

TightZstdEncoder::~TightZstdEncoder()
{
}

bool TightZstdEncoder::isSupported()
{
  return conn->client.supportsEncoding(encodingTightZstd);
}

void TightZstdEncoder::setCompressLevel(int level)
{
  // Keep the base class consistent (it resolves the default level).
  TightEncoder::setCompressLevel(level);

  if (level < 0 || level > 9)
    level = 2;
  zstdLevel = zstdLevels[level];
}

rdr::OutStream* TightZstdEncoder::getZlibOutStream(int streamId,
                                                   int /*level*/,
                                                   size_t length)
{
  // Same raw-passthrough threshold as Tight-zlib (protocol constant).
  if (length < 12)
    return getOutStream();

  assert(streamId >= 0);
  assert(streamId < 4);

  zstdStreams[streamId].setUnderlying(&memStream);
  zstdStreams[streamId].setCompressionLevel(zstdLevel);
  zstdStreams[streamId].cork(true);

  return &zstdStreams[streamId];
}

void TightZstdEncoder::flushZlibOutStream(rdr::OutStream* os_)
{
  rdr::OutStream* os;
  rdr::ZstdOutStream* zos;

  zos = dynamic_cast<rdr::ZstdOutStream*>(os_);
  if (zos == nullptr)
    return;

  zos->cork(false);
  zos->flush();
  zos->setUnderlying(nullptr);

  os = getOutStream();

  writeCompact(os, memStream.length());
  os->writeBytes(memStream.data(), memStream.length());
  memStream.clear();
}
