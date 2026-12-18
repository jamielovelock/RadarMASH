// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/bench.h"
#include "test.h"
#include <memory>
#include <string.h>
#include <vector>

using namespace rm;

// Every thirtieth frame of a scene, as one number.
static uint32_t sceneSum(const BenchScene &s) {
  std::unique_ptr<BenchData> d(new BenchData());
  std::unique_ptr<Radar> r(new Radar());
  std::vector<uint16_t> px((size_t)SCREEN_W * SCREEN_H);
  uint32_t h = 2166136261u;
  benchStart(*r, s, *d);
  for (int f = 0; f < BENCH_FRAMES; f++) {
    benchFrame(*r, s, *d, f);
    if (f % 30) continue;
    Canvas c(px.data(), 0, SCREEN_H);
    r->draw(c);
    for (uint16_t p : px) h = (h ^ p) * 16777619u;
  }
  return h;
}

TEST(bench_scenes_are_the_same_every_time_and_unlike_each_other) {
  std::vector<uint32_t> sums;
  for (int i = 0; i < BENCH_SCENE_COUNT; i++) {
    sums.push_back(sceneSum(BENCH_SCENES[i]));
    CHECK(sums[i] == sceneSum(BENCH_SCENES[i]));
    for (int k = 0; k < i; k++) CHECK(sums[k] != sums[i]);
  }
}

TEST(bench_aircraft_come_and_go_and_have_trails) {
  for (int i = 0; i < BENCH_SCENE_COUNT; i++) {
    const BenchScene &s = BENCH_SCENES[i];
    std::unique_ptr<BenchData> d(new BenchData());
    std::unique_ptr<Radar> r(new Radar());
    benchStart(*r, s, *d);
    benchFrame(*r, s, *d, 0);
    CHECK(r->count == s.planes);
    if (!s.planes) continue;
    char first[7]; memcpy(first, r->ac[0].hex, sizeof first);
    int in_view = 0, trails = 0; float x, y;
    for (int k = 0; k < r->count; k++) { in_view += r->project(r->ac[k], x, y); trails += r->ac[k].trail_len > 3; }
    CHECK(in_view >= s.planes * 3 / 4);
    CHECK(trails >= s.planes * 3 / 4);
    for (int f = 1; f < BENCH_FRAMES; f++) benchFrame(*r, s, *d, f);
    CHECK(r->count == s.planes);
    for (int k = 0; k < r->count; k++) CHECK(strcmp(r->ac[k].hex, first) != 0);
  }
}
