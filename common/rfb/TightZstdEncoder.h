/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Tight wire format with the zlib streams replaced by zstd streams.
// Private encoding (see encodingTightZstd) negotiated only between the
// in-tree server and viewer; zstd level 1-3 compresses several times
// faster than zlib at equal-or-better ratio, and its block flush is
// far cheaper than Z_SYNC_FLUSH.

#ifndef __RFB_TIGHTZSTDENCODER_H__
#define __RFB_TIGHTZSTDENCODER_H__

#include <rdr/ZstdOutStream.h>
#include <rfb/TightEncoder.h>

namespace rfb {

  class TightZstdEncoder : public TightEncoder {
  public:
    TightZstdEncoder(SConnection* conn);
    virtual ~TightZstdEncoder();

    bool isSupported() override;
    void setCompressLevel(int level) override;

  protected:
    rdr::OutStream* getZlibOutStream(int streamId, int level,
                                     size_t length) override;
    void flushZlibOutStream(rdr::OutStream* os) override;

    rdr::ZstdOutStream zstdStreams[4];
    int zstdLevel;
  };

}

#endif
