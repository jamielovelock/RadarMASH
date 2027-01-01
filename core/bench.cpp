// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "bench.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace rm {

const BenchScene BENCH_SCENES[] = {
  {"empty",    0, true,  false, false},
  {"usual",    8, true,  true,  false},
  {"busy",    25, true,  true,  false},
  {"worst",   MAX_AIRCRAFT, true, true, true},
};
const int BENCH_SCENE_COUNT = (int)(sizeof BENCH_SCENES / sizeof BENCH_SCENES[0]);

static const float PI_F = 3.14159265f;
static const uint32_t START_MS = 1000000, REPORT_MS = 5000;

static uint32_t scramble(uint32_t v) {
  v ^= v >> 16; v *= 0x7FEB352Du; v ^= v >> 15; v *= 0x846CA68Bu; return v ^ v >> 16;
}
static float part(uint32_t id, uint32_t what) { return (scramble(id * 16 + what + 1) & 0xFFFF) / 65536.0f; }   // 0 to 1

// Aircraft number `id`, t_s seconds into the test. One in three is near an airport, where labels get in each other's way.
static void plane(const Radar &r, uint32_t id, float t_s, Aircraft &a) {
  static const struct { const char *type; Shape shape; int kt; } KIND[] = {
    {"A320", Shape::Narrow, 420}, {"B738", Shape::Narrow, 430}, {"B77W", Shape::Wide, 480}, {"A359", Shape::Wide, 470},
    {"C172", Shape::Light, 105}, {"EC35", Shape::Heli, 130}, {"C17", Shape::Military, 400}, {"", Shape::Unknown, 300}};
  static const char *const AIRLINE[] = {"RDR", "HWK", "KLG", "MSH", "TPR"};
  static const char *const AIRPORT[] = {"LHR", "JFK", "SIN", "AMS", "EDI", "ICN"};
  a = Aircraft();
  const auto &k = KIND[scramble(id) % 8];
  snprintf(a.hex, sizeof a.hex, "b%04x", (unsigned)(id & 0xFFFF));
  snprintf(a.callsign, sizeof a.callsign, "%s%u", AIRLINE[id % 5], (unsigned)(100 + scramble(id + 7) % 900));
  snprintf(a.airline, sizeof a.airline, "Bench Airways");
  airlineFromCallsign(a.callsign, a.airline_icao);
  snprintf(a.type, sizeof a.type, "%s", k.type);
  snprintf(a.origin, sizeof a.origin, "%s", AIRPORT[id % 6]);
  snprintf(a.dest, sizeof a.dest, "%s", AIRPORT[(id + 1 + id / 6 % 5) % 6]);
  a.shape = k.shape;
  a.speed_kt = (float)k.kt;
  a.track_deg = floorf(part(id, 1) * 360);
  a.alt_ft = 1000 + (int)(part(id, 2) * 380) * 100;
  a.climb_fpm = (int16_t)((int)(part(id, 3) * 5) * 600 - 1200);
  const bool near_airport = id % 3 == 0;
  const float way = part(id, 4) * 2 * PI_F, out = sqrtf(part(id, 5)) * (near_airport ? 9.0f : 35.0f);
  const float km = a.speed_kt * 1.852f * t_s / 3600.0f, tr = a.track_deg * PI_F / 180.0f;
  const float e = (near_airport ? 14.0f : 0.0f) + sinf(way) * out + sinf(tr) * km;
  const float n = (near_airport ? -10.0f : 0.0f) + cosf(way) * out + cosf(tr) * km;
  a.lat = r.home_lat + n / 110.57;
  a.lon = r.home_lon + e / (111.32 * cos(r.home_lat * 3.14159265358979 / 180.0));
}

// Report number k arrives. The first is 0; from then on each has one aircraft gone and a new one in its place.
static void report(Radar &r, const BenchScene &s, BenchData &d, int k) {
  const uint32_t first = k > 0 ? (uint32_t)k : 0;
  for (int i = 0; i < s.planes; i++) plane(r, first + (uint32_t)i, k * (REPORT_MS / 1000.0f), d.fresh[i]);
  r.update(d.fresh, s.planes, START_MS + (uint32_t)(k * (int)REPORT_MS));
}

// Something with as much going on as a street map: blocks of land, water, and roads across them.
static void drawMap(MapImage &m) {
  for (int y = 0; y < SCREEN_H; y++)
    for (int x = 0; x < SCREEN_W; x++) {
      const bool water = (x - 60) * (x - 60) + (y - 290) * (y - 290) < 110 * 110;
      const bool road = (x * 3 + y) % 97 < 3 || (y * 2 - x + 720) % 131 < 3 || x % 71 == 0;
      const int v = road ? 150 : water ? 25 : 50 + (int)(scramble((uint32_t)(y / 24 * 16 + x / 24)) & 15);
      m.px[y * SCREEN_W + x] = rgb(v, v, v);
    }
  m.ready = true; m.zoom = 9; m.version = 1;
}

void benchStart(Radar &r, const BenchScene &s, BenchData &d) {
  r.home_lat = 50; r.home_lon = 0; r.range_km = 40; r.clock_min = 754;
  r.set.max_aircraft = MAX_AIRCRAFT;
  if (s.map) { drawMap(d.map); r.map = &d.map; }
  if (s.logos) {
    for (int y = 0; y < LOGO_SIZE; y++)
      for (int x = 0; x < LOGO_SIZE; x++) {                // a disc with a soft edge
        const float edge = LOGO_SIZE / 2.0f - hypotf(x - LOGO_SIZE / 2.0f, y - LOGO_SIZE / 2.0f);
        d.pic.px[y * LOGO_SIZE + x] = rgb(200, x * 6, y * 6);
        d.pic.alpha[y * LOGO_SIZE + x] = (uint8_t)(edge <= 0 ? 0 : edge >= 2 ? 255 : edge * 127);
      }
    uint32_t h = mixBytes(mixBytes(23, d.pic.px, sizeof d.pic.px), d.pic.alpha, sizeof d.pic.alpha);
    d.pic.hash = h ? h : 1;
    r.logos = &d;
  }
  if (s.extras) {
    r.set.card = true; r.set.tag_speed = true; r.set.type_names = true;
    snprintf(r.alert, sizeof r.alert, "7700 RDR123");
    snprintf(r.alert2, sizeof r.alert2, "12 km away");
  }
  for (int k = -TRAIL_POINTS; k < 0; k++) report(r, s, d, k);              // so that the trails are already there
}

void benchFrame(Radar &r, const BenchScene &s, BenchData &d, int frame) {
  const uint32_t t = (uint32_t)frame * BENCH_STEP_MS, before = frame ? t - BENCH_STEP_MS : 0;
  if (frame == 0 || t / REPORT_MS != before / REPORT_MS) report(r, s, d, (int)(t / REPORT_MS));
  if (s.extras && frame == BENCH_FRAMES / 2) { r.range_km = 80; d.map.version++; }   // and the map for it arrives
  r.clock_min = (int16_t)(754 + t / 8000);
  r.tick(START_MS + t);
}

}  // namespace rm
