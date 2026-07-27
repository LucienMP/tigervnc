/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Streaming zstd compressor with the same surface ZlibOutStream offers
// (setUnderlying / setCompressionLevel / cork / flush). An uncorked
// flush ends the current zstd block (ZSTD_e_flush), so everything
// written so far becomes decodable while the window/history persists
// across rects. A compression-level change ends the current frame and
// starts a new one at the new level (the decoder side follows frame
// boundaries transparently).

#ifndef __RDR_ZSTDOUTSTREAM_H__
#define __RDR_ZSTDOUTSTREAM_H__

#include <rdr/BufferedOutStream.h>

typedef struct ZSTD_CCtx_s ZSTD_CCtx;

namespace rdr {

  class ZstdOutStream : public BufferedOutStream {
  public:
    ZstdOutStream(OutStream* os = nullptr, int level = 3);
    virtual ~ZstdOutStream();

    void setUnderlying(OutStream* os);
    void setCompressionLevel(int level);
    void flush() override;
    void cork(bool enable) override;

  private:
    bool flushBuffer() override;
    void compress(bool endBlock);

    OutStream* underlying;
    ZSTD_CCtx* cctx;
    int level;
    int newLevel;
    bool frameOpen;
  };

}

#endif
