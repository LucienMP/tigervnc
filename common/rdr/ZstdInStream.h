/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Streaming zstd decompressor mirroring ZlibInStream's surface; frame
// boundaries in the input (the encoder emits one on compression-level
// changes) are followed transparently.

#ifndef __RDR_ZSTDINSTREAM_H__
#define __RDR_ZSTDINSTREAM_H__

#include <rdr/DecompressInStream.h>

typedef struct ZSTD_DCtx_s ZSTD_DCtx;

namespace rdr {

  class ZstdInStream : public DecompressInStream {
  public:
    ZstdInStream();
    virtual ~ZstdInStream();

    void setUnderlying(InStream* is, size_t bytesIn) override;
    void flushUnderlying() override;
    void reset() override;

  private:
    bool fillBuffer() override;

    InStream* underlying;
    ZSTD_DCtx* dctx;
    size_t bytesIn;
  };

}

#endif
