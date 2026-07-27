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

#include <stdexcept>

#include <rdr/ZstdInStream.h>

#include <zstd.h>

using namespace rdr;

ZstdInStream::ZstdInStream()
  : underlying(nullptr), dctx(nullptr), bytesIn(0)
{
  dctx = ZSTD_createDCtx();
  if (dctx == nullptr)
    throw std::runtime_error("Failed to initialize zstd");
}

ZstdInStream::~ZstdInStream()
{
  ZSTD_freeDCtx(dctx);
}

void ZstdInStream::setUnderlying(InStream* is, size_t bytesIn_)
{
  underlying = is;
  bytesIn = bytesIn_;
  skip(avail());
}

void ZstdInStream::flushUnderlying()
{
  while (bytesIn > 0) {
    if (!hasData(1))
      throw std::runtime_error("Failed to flush remaining stream data");
    skip(avail());
  }

  setUnderlying(nullptr, 0);
}

void ZstdInStream::reset()
{
  setUnderlying(nullptr, 0);
  ZSTD_DCtx_reset(dctx, ZSTD_reset_session_and_parameters);
}

bool ZstdInStream::fillBuffer()
{
  if (!underlying)
    throw std::logic_error("ZstdInStream overrun: No underlying stream");

  if (!underlying->hasData(1))
    return false;

  size_t length = underlying->avail();
  if (length > bytesIn)
    length = bytesIn;

  ZSTD_inBuffer in = { underlying->getptr(length), length, 0 };
  ZSTD_outBuffer out = { (uint8_t*)end, availSpace(), 0 };

  size_t rc = ZSTD_decompressStream(dctx, &out, &in);
  if (ZSTD_isError(rc))
    throw std::runtime_error("Failed to decompress data");

  bytesIn -= in.pos;
  end = (uint8_t*)out.dst + out.pos;
  underlying->setptr(in.pos);
  return true;
}
