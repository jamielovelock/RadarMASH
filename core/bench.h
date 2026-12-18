// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Made-up skies for the speed test. They go through the same steps as live traffic (reports every five seconds, gliding
// in between, aircraft coming and going) but are the same every time, so two builds draw exactly the same frames.
#pragma once
#include "radar.h"

namespace rm {

struct BenchScene {
  const char *name;
  int planes;
  bool map, logos;
  bool extras;                // the large card, a longer tag, an emergency notice and a change of range half way through
};
extern const BenchScene BENCH_SCENES[];
extern const int BENCH_SCENE_COUNT;

constexpr int BENCH_FRAMES = 360;             // three turns of the sweep, so every direction counts the same
constexpr uint32_t BENCH_STEP_MS = 33;        // pretend time between frames, however fast they are drawn

// What a scene draws from. Large (about 300 KB): belongs in PSRAM.
struct BenchData : LogoSource {
  MapImage map;
  Logo pic;
  Aircraft fresh[MAX_AIRCRAFT];
  const Logo *logo(const char *) override { return &pic; }
};

void benchStart(Radar &r, const BenchScene &s, BenchData &d);              // r must be newly made
void benchFrame(Radar &r, const BenchScene &s, BenchData &d, int frame);   // call for 0, 1, 2 ... then draw

}  // namespace rm
