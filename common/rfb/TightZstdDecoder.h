/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Decoder for encodingTightZstd: the Tight wire format with zstd
// streams instead of zlib (see TightZstdEncoder).

#ifndef __RFB_TIGHTZSTDDECODER_H__
#define __RFB_TIGHTZSTDDECODER_H__

#include <rfb/TightDecoder.h>

namespace rfb {

  class TightZstdDecoder : public TightDecoder {
  protected:
    rdr::DecompressInStream* createStream() override;
  };

}

#endif
