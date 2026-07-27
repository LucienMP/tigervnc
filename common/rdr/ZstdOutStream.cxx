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

#include <rdr/ZstdOutStream.h>

#include <zstd.h>

using namespace rdr;

ZstdOutStream::ZstdOutStream(OutStream* os, int level_)
  : underlying(os), level(level_), newLevel(level_), frameOpen(false)
{
  cctx = ZSTD_createCCtx();
  if (cctx == nullptr)
    throw std::runtime_error("Failed to initialize zstd");
  ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, level);
}

ZstdOutStream::~ZstdOutStream()
{
  try {
    flush();
  } catch (std::exception&) {
  }
  ZSTD_freeCCtx(cctx);
}

void ZstdOutStream::setUnderlying(OutStream* os)
{
  underlying = os;
  if (underlying)
    underlying->cork(corked);
}

void ZstdOutStream::setCompressionLevel(int level_)
{
  newLevel = level_;
}

void ZstdOutStream::flush()
{
  BufferedOutStream::flush();
  if (underlying != nullptr)
    underlying->flush();
}

void ZstdOutStream::cork(bool enable)
{
  BufferedOutStream::cork(enable);
  if (underlying != nullptr)
    underlying->cork(enable);
}

bool ZstdOutStream::flushBuffer()
{
  // Level changes only take effect at a frame boundary; end the frame
  // here (history resets, the decoder follows transparently) before
  // switching.
  if (newLevel != level && frameOpen) {
    compress(true);
    ZSTD_EndDirective dir = ZSTD_e_end;
    ZSTD_inBuffer in = { nullptr, 0, 0 };
    for (;;) {
      if (!underlying)
        throw std::logic_error("ZstdOutStream: no underlying stream");
      size_t chunk = underlying->avail();
      ZSTD_outBuffer out = { underlying->getptr(1), chunk, 0 };
      size_t rc = ZSTD_compressStream2(cctx, &out, &in, dir);
      underlying->setptr(out.pos);
      if (ZSTD_isError(rc))
        throw std::runtime_error("Failed to compress data");
      if (rc == 0)
        break;
    }
    frameOpen = false;
  }
  if (newLevel != level) {
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, newLevel);
    level = newLevel;
  }

  compress(!corked);
  return true;
}

void ZstdOutStream::compress(bool endBlock)
{
  ZSTD_inBuffer in = { sentUpTo, (size_t)(ptr - sentUpTo), 0 };
  ZSTD_EndDirective dir = endBlock ? ZSTD_e_flush : ZSTD_e_continue;

  if (!endBlock && in.size == 0)
    return;

  if (!underlying)
    throw std::logic_error("ZstdOutStream: no underlying stream");

  for (;;) {
    size_t chunk = underlying->avail();
    ZSTD_outBuffer out = { underlying->getptr(1), chunk, 0 };

    size_t rc = ZSTD_compressStream2(cctx, &out, &in, dir);
    underlying->setptr(out.pos);
    if (ZSTD_isError(rc))
      throw std::runtime_error("Failed to compress data");

    if (in.size > 0)
      frameOpen = true;

    if (in.pos == in.size && (dir == ZSTD_e_continue || rc == 0))
      break;
  }

  sentUpTo = ptr - (in.size - in.pos);
}
