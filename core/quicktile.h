// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A quick reader for the one kind of PNG that map tiles nearly always are: 256x256, up to 256 colours, one byte a
// pixel, not interlaced. The whole tile is unpacked in one go. Anything else is turned down, for a full PNG decoder.
#pragma once
#include "map.h"
#include <stddef.h>
#include <stdint.h>

namespace rm {

constexpr size_t QUICK_RAW_BYTES = (TILE_SIZE + 1) * TILE_SIZE;   // each row has a filter byte in front

struct Inflater {
  virtual ~Inflater() {}
  // The next `n` bytes of a zlib stream, unpacked to out + pos; `pos` moves on. False if it is broken or does not fit.
  virtual bool feed(const uint8_t *in, size_t n, bool more, uint8_t *out, size_t size, size_t &pos) = 0;
};

// `raw` is working memory of QUICK_RAW_BYTES; `out` gets TILE_SIZE * TILE_SIZE pixels.
bool quickTile(const uint8_t *png, size_t len, Inflater &inflater, uint8_t *raw, uint16_t *out);

}  // namespace rm
