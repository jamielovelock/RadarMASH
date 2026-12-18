// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The original bootloader starts the flash in two-wire (DIO) reads. The chip is quad and already has its quad-enable bit
// set, so the app switches the cache to four-wire reads itself. Nothing is ever written to the flash chip.
#pragma once

namespace flash_mode {
bool set(bool quad);   // false if the chip is not already quad-enabled (that bit is never written here)
bool fourWire();       // what the cache reads with now
}  // namespace flash_mode
