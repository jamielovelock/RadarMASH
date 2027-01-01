// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "qr.h"
#include <string.h>

namespace rm {

namespace {

struct QrVer {
  uint8_t ver;
  uint8_t size;
  uint8_t data_cw;
  uint8_t ecc_cw;
  uint8_t align;   // 0 for v1, else center coord of the single alignment pattern
};

// ISO/IEC 18004 Table 7 & Table 9, Error Correction Level L, single block for Versions 1..3.
static const QrVer VERSIONS[3] = {
  {1, 21, 19, 7, 0},
  {2, 25, 34, 10, 18},
  {3, 29, 55, 15, 22},
};

static uint8_t gfMul(uint8_t a, uint8_t b) {
  uint8_t p = 0;
  for (int i = 0; i < 8; i++) {
    if (b & 1) p ^= a;
    uint8_t hi = (uint8_t)(a & 0x80);
    a = (uint8_t)(a << 1);
    if (hi) a ^= 0x1D;   // x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
    b >>= 1;
  }
  return p;
}

static void rsEncode(const uint8_t *data, int data_len, uint8_t *ecc, int ecc_len) {
  // Build generator polynomial (x - alpha^0)(x - alpha^1)...(x - alpha^(ecc_len-1)).
  uint8_t gen[16] = {};
  gen[0] = 1;
  uint8_t root = 1;
  for (int i = 0; i < ecc_len; i++) {
    for (int j = i + 1; j >= 1; j--) gen[j] = (uint8_t)(gen[j] ^ gfMul(gen[j - 1], root));
    root = gfMul(root, 2);
  }
  memset(ecc, 0, (size_t)ecc_len);
  for (int i = 0; i < data_len; i++) {
    uint8_t factor = (uint8_t)(data[i] ^ ecc[0]);
    memmove(ecc, ecc + 1, (size_t)(ecc_len - 1));
    ecc[ecc_len - 1] = 0;
    for (int j = 0; j < ecc_len; j++) ecc[j] = (uint8_t)(ecc[j] ^ gfMul(gen[j + 1], factor));
  }
}

static void setMod(uint8_t *grid, uint8_t *fn, int size, int x, int y, bool dark) {
  if (x < 0 || y < 0 || x >= size || y >= size) return;
  grid[y * size + x] = dark ? 1 : 0;
  fn[y * size + x] = 1;
}

static void placeFinder(uint8_t *grid, uint8_t *fn, int size, int ox, int oy) {
  for (int dy = -1; dy <= 7; dy++) {
    for (int dx = -1; dx <= 7; dx++) {
      int x = ox + dx, y = oy + dy;
      if (x < 0 || y < 0 || x >= size || y >= size) continue;
      bool in_pat = (dx >= 0 && dx <= 6 && dy >= 0 && dy <= 6);
      bool dark = in_pat && (dx == 0 || dx == 6 || dy == 0 || dy == 6 || (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4));
      setMod(grid, fn, size, x, y, dark);
    }
  }
}

static void placeAlign(uint8_t *grid, uint8_t *fn, int size, int cx, int cy) {
  for (int dy = -2; dy <= 2; dy++) {
    for (int dx = -2; dx <= 2; dx++) {
      bool dark = (dx == -2 || dx == 2 || dy == -2 || dy == 2 || (dx == 0 && dy == 0));
      setMod(grid, fn, size, cx + dx, cy + dy, dark);
    }
  }
}

// ISO/IEC 18004 format information (15 bits, masked with 0x5412), Level L = 01.
static uint16_t formatBitsL(int mask) {
  uint32_t data = (uint32_t)((1 << 3) | (mask & 7));   // 01 (L) + 3-bit mask
  uint32_t d = data << 10;
  const uint32_t poly = 0x537;
  for (int i = 14; i >= 10; i--)
    if (d & (1u << i)) d ^= poly << (i - 10);
  return (uint16_t)(((data << 10) | d) ^ 0x5412u);
}

static void placeFormat(uint8_t *grid, uint8_t *fn, int size, int mask) {
  uint16_t bits = formatBitsL(mask);
  for (int i = 0; i <= 5; i++) setMod(grid, fn, size, 8, i, (bits >> i) & 1);
  setMod(grid, fn, size, 8, 7, (bits >> 6) & 1);
  setMod(grid, fn, size, 8, 8, (bits >> 7) & 1);
  setMod(grid, fn, size, 7, 8, (bits >> 8) & 1);
  for (int i = 9; i < 15; i++) setMod(grid, fn, size, 14 - i, 8, (bits >> i) & 1);

  for (int i = 0; i <= 7; i++) setMod(grid, fn, size, size - 1 - i, 8, (bits >> i) & 1);
  for (int i = 8; i < 15; i++) setMod(grid, fn, size, 8, size - 15 + i, (bits >> i) & 1);
  setMod(grid, fn, size, 8, size - 8, true);   // dark module
}

static bool maskBit(int mask, int x, int y) {
  switch (mask) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return (((y / 2) + (x / 3)) % 2) == 0;
    case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
    case 6: return ((((x * y) % 2) + (x * y) % 3) % 2) == 0;
    default: return ((((x + y) % 2) + (x * y) % 3) % 2) == 0;
  }
}

static int penaltyScore(const uint8_t *g, int sz) {
  int pen = 0;
  // Rule 1: runs of 5+ same color in rows and columns.
  for (int y = 0; y < sz; y++) {
    int run = 1;
    for (int x = 1; x < sz; x++) {
      if (g[y * sz + x] == g[y * sz + x - 1]) { run++; if (run == 5) pen += 3; else if (run > 5) pen++; }
      else run = 1;
    }
  }
  for (int x = 0; x < sz; x++) {
    int run = 1;
    for (int y = 1; y < sz; y++) {
      if (g[y * sz + x] == g[(y - 1) * sz + x]) { run++; if (run == 5) pen += 3; else if (run > 5) pen++; }
      else run = 1;
    }
  }
  // Rule 2: 2x2 same-color blocks.
  for (int y = 0; y < sz - 1; y++)
    for (int x = 0; x < sz - 1; x++) {
      uint8_t c = g[y * sz + x];
      if (g[y * sz + x + 1] == c && g[(y + 1) * sz + x] == c && g[(y + 1) * sz + x + 1] == c) pen += 3;
    }
  return pen;
}

}  // namespace

bool encodeQr(const char *text, QrCode &out) {
  out = QrCode();
  if (!text) return false;
  const size_t len = strlen(text);
  if (len == 0 || len > 53) return false;

  // Byte mode: 4-bit indicator (0100) + 8-bit length + data bytes + terminator fits in data_cw bytes.
  const QrVer *v = nullptr;
  for (int i = 0; i < 3; i++) {
    if ((int)len + 2 <= (int)VERSIONS[i].data_cw) { v = &VERSIONS[i]; break; }
  }
  if (!v) return false;

  uint8_t cw[70] = {};
  int bit_pos = 0;
  auto pushBits = [&](uint32_t val, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
      if (val & (1u << i)) cw[bit_pos >> 3] |= (uint8_t)(1u << (7 - (bit_pos & 7)));
      bit_pos++;
    }
  };
  pushBits(0x4, 4);                  // Byte mode
  pushBits((uint32_t)len, 8);        // Character count indicator (Versions 1..9)
  for (size_t i = 0; i < len; i++) pushBits((uint8_t)text[i], 8);
  const int max_bits = v->data_cw * 8;
  for (int i = 0; i < 4 && bit_pos < max_bits; i++) pushBits(0, 1);
  while (bit_pos & 7) pushBits(0, 1);
  int used_bytes = bit_pos >> 3;
  static const uint8_t PAD[2] = {0xEC, 0x11};
  for (int i = 0; used_bytes < v->data_cw; i++) cw[used_bytes++] = PAD[i & 1];

  rsEncode(cw, v->data_cw, cw + v->data_cw, v->ecc_cw);
  const int total_cw = v->data_cw + v->ecc_cw;
  const int sz = v->size;

  uint8_t base[29 * 29] = {}, fn[29 * 29] = {};
  placeFinder(base, fn, sz, 0, 0);
  placeFinder(base, fn, sz, sz - 7, 0);
  placeFinder(base, fn, sz, 0, sz - 7);
  for (int i = 8; i < sz - 8; i++) {
    setMod(base, fn, sz, i, 6, (i % 2) == 0);
    setMod(base, fn, sz, 6, i, (i % 2) == 0);
  }
  if (v->align) placeAlign(base, fn, sz, v->align, v->align);
  // Reserve format info cells before placing data modules.
  placeFormat(base, fn, sz, 0);

  // Place data+ECC bits in upward/downward 2-column zigzag.
  int bi = 0;
  bool up = true;
  for (int x = sz - 1; x >= 1; x -= 2) {
    if (x == 6) x = 5;   // skip timing column
    for (int step = 0; step < sz; step++) {
      int y = up ? (sz - 1 - step) : step;
      for (int dx = 0; dx < 2; dx++) {
        int xx = x - dx;
        if (fn[y * sz + xx]) continue;
        bool dark = false;
        if (bi < total_cw * 8) dark = ((cw[bi >> 3] >> (7 - (bi & 7))) & 1) != 0;
        base[y * sz + xx] = dark ? 1 : 0;
        bi++;
      }
    }
    up = !up;
  }

  // Pick the lowest-penalty mask among 0..7.
  int best_pen = 1 << 30;
  uint8_t cand[29 * 29];
  for (int m = 0; m < 8; m++) {
    memcpy(cand, base, (size_t)(sz * sz));
    for (int y = 0; y < sz; y++)
      for (int x = 0; x < sz; x++)
        if (!fn[y * sz + x] && maskBit(m, x, y)) cand[y * sz + x] ^= 1;
    placeFormat(cand, fn, sz, m);
    int pen = penaltyScore(cand, sz);
    if (pen < best_pen) {
      best_pen = pen;
      out.size = sz;
      memcpy(out.modules, cand, (size_t)(sz * sz));
    }
  }
  return out.size > 0;
}

}  // namespace rm
