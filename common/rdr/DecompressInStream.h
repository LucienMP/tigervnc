/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Common interface for streaming decompressors (zlib, zstd) so a
// decoder can hold its per-stream decompression contexts through one
// pointer type. The surface matches what TightDecoder historically
// used on ZlibInStream directly.

#ifndef __RDR_DECOMPRESSINSTREAM_H__
#define __RDR_DECOMPRESSINSTREAM_H__

#include <rdr/BufferedInStream.h>

namespace rdr {

  class DecompressInStream : public BufferedInStream {
  public:
    virtual ~DecompressInStream() {}

    // Attach the compressed source; up to bytesIn bytes belong to this
    // stream.
    virtual void setUnderlying(InStream* is, size_t bytesIn) = 0;
    // Consume any not-yet-decompressed remainder of the attached bytes.
    virtual void flushUnderlying() = 0;
    // Drop all decompressor state (fresh dictionary).
    virtual void reset() = 0;
  };

}

#endif
