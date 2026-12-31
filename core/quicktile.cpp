// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "quicktile.h"
#include <stdlib.h>
#include <string.h>

namespace rm {

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint8_t paeth(int a, int b, int c) {
  const int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
  return (uint8_t)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

// Undo a row's filter. One byte a pixel, so "left" is the byte before. `up` is null for the first row.
static bool unfilter(int kind, uint8_t *row, const uint8_t *up) {
  if (kind == 0) return true;
  if (kind > 4) return false;
  for (int x = 0; x < TILE_SIZE; x++) {
    const int a = x ? row[x - 1] : 0, b = up ? up[x] : 0, c = x && up ? up[x - 1] : 0;
    row[x] = (uint8_t)(row[x] + (kind == 1 ? a : kind == 2 ? b : kind == 3 ? (a + b) / 2 : paeth(a, b, c)));
  }
  return true;
}

bool quickTile(const uint8_t *png, size_t len, Inflater &inflater, uint8_t *raw, uint16_t *out) {
  static const uint8_t SIGN[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
  if (len < 8 || memcmp(png, SIGN, 8) != 0) return false;
  uint16_t colours[256] = {};
  bool head = false, palette = false;
  size_t got = 0;
  for (size_t at = 8; len - at >= 12;) {
    const uint32_t n = be32(png + at);
    const uint8_t *kind = png + at + 4, *d = png + at + 8;
    if (n > len - at - 12) return false;
    at += 12 + (size_t)n;
    if (!memcmp(kind, "IHDR", 4)) {
      // width, height, bits, kind (3: colours from a list), packing, filters, interlacing
      if (n != 13 || be32(d) != (uint32_t)TILE_SIZE || be32(d + 4) != (uint32_t)TILE_SIZE) return false;
      if (d[8] != 8 || d[9] != 3 || d[10] || d[11] || d[12]) return false;
      head = true;
    } else if (!memcmp(kind, "PLTE", 4)) {
      if (n > 768 || n % 3) return false;
      for (uint32_t i = 0; i < n / 3; i++) colours[i] = (uint16_t)((d[i * 3] >> 3) << 11 | (d[i * 3 + 1] >> 2) << 5 | d[i * 3 + 2] >> 3);
      palette = true;
    } else if (!memcmp(kind, "tRNS", 4)) {
      return false;
    } else if (!memcmp(kind, "IDAT", 4)) {
      if (!head || !palette) return false;
      const bool more = len - at >= 12 && !memcmp(png + at + 4, "IDAT", 4);
      if (!inflater.feed(d, n, more, raw, QUICK_RAW_BYTES, got)) return false;
      if (!more) break;
    } else if (!memcmp(kind, "IEND", 4)) {
      break;
    }
  }
  if (got != QUICK_RAW_BYTES) return false;
  for (int y = 0; y < TILE_SIZE; y++) {
    uint8_t *row = raw + (size_t)y * (TILE_SIZE + 1) + 1;
    if (!unfilter(row[-1], row, y ? row - (TILE_SIZE + 1) : nullptr)) return false;
    uint16_t *to = out + (size_t)y * TILE_SIZE;
    for (int x = 0; x < TILE_SIZE; x++) to[x] = colours[row[x]];
  }
  return true;
}

}  // namespace rm
