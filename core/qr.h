// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Minimal QR Code encoder (ISO/IEC 18004, Byte mode, ECC Level L, Versions 1..3, up to 53 bytes).
// Zero heap allocation, zero dependencies — fits comfortably in stack or static memory.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rm {

struct QrCode {
  int size = 0;                       // 21 (v1), 25 (v2), or 29 (v3); 0 on failure
  uint8_t modules[29 * 29] = {};      // 1 = dark, 0 = light (row-major)

  bool at(int x, int y) const { return x >= 0 && y >= 0 && x < size && y < size && modules[y * size + x] != 0; }
};

// Encodes `text` (1..53 ASCII/UTF-8 bytes) into `out`. Returns false if empty or too long.
bool encodeQr(const char *text, QrCode &out);

}  // namespace rm
