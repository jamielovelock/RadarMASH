// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/radar.h"
#include "test.h"
#include <math.h>
#include <stdlib.h>
#include <memory>
#include <stdio.h>
#include <string.h>
#include <vector>

using namespace rm;

namespace {
const double KM_PER_DEG_LAT = 110.57;
double kmPerDegLon(const Radar &r) { return 111.32 * cos(r.home_lat * 3.14159265358979 / 180.0); }

// A radar with home at a round-number spot and nothing switched on that moves by itself.
std::unique_ptr<Radar> blankRadar() {
  std::unique_ptr<Radar> r(new Radar());
  r->home_lat = 50; r->home_lon = 0; r->range_km = 40;
  r->set.auto_cycle = false;
  return r;
}
void place(Radar &r, int i, const char *callsign, double east_km, double north_km) {
  Aircraft &a = r.ac[i];
  snprintf(a.callsign, sizeof a.callsign, "%s", callsign);
  a.lat = r.home_lat + north_km / KM_PER_DEG_LAT;
  a.lon = r.home_lon + east_km / kmPerDegLon(r);
  if (i >= r.count) r.count = i + 1;
}

typedef std::vector<uint16_t> Pixels;
Pixels renderWhole(const Radar &r) {
  Pixels px((size_t)SCREEN_W * SCREEN_H, 0xDEAD);
  Canvas c(px.data(), 0, SCREEN_H);
  r.draw(c);
  return px;
}
// Draw the way the device does: one strip at a time into a small buffer.
Pixels renderInBands(const Radar &r, int band) {
  Pixels px((size_t)SCREEN_W * SCREEN_H, 0xDEAD), strip((size_t)SCREEN_W * band);
  for (int y0 = 0; y0 < SCREEN_H; y0 += band) {
    int rows = y0 + band > SCREEN_H ? SCREEN_H - y0 : band;
    Canvas c(strip.data(), y0, rows);
    r.draw(c);
    memcpy(px.data() + (size_t)y0 * SCREEN_W, strip.data(), (size_t)SCREEN_W * rows * 2);
  }
  return px;
}
}  // namespace

// ---- projection ----
TEST(home_is_the_centre_of_the_screen) {
  auto r = blankRadar();
  float x, y;
  r->toScreen(r->home_lat, r->home_lon, x, y);
  CHECK_NEAR(x, CENTRE, 0.01); CHECK_NEAR(y, CENTRE, 0.01);
}

TEST(north_is_up_and_east_is_right) {
  auto r = blankRadar();
  float x, y;
  place(*r, 0, "N", 0, 20);
  CHECK(r->project(r->ac[0], x, y));
  CHECK_NEAR(x, CENTRE, 0.5); CHECK_NEAR(y, CENTRE - RADAR_RADIUS / 2, 0.5);     // 20 km of a 40 km range
  place(*r, 0, "E", 20, 0);
  CHECK(r->project(r->ac[0], x, y));
  CHECK_NEAR(x, CENTRE + RADAR_RADIUS / 2, 0.5); CHECK_NEAR(y, CENTRE, 0.5);
}

TEST(range_scales_the_picture) {
  auto r = blankRadar();
  float x40, x80, y;
  place(*r, 0, "E", 20, 0);
  r->project(r->ac[0], x40, y);
  r->range_km = 80;
  r->project(r->ac[0], x80, y);
  CHECK_NEAR(x80 - CENTRE, (x40 - CENTRE) / 2, 0.5);
}

TEST(aircraft_beyond_range_are_not_in_view) {
  auto r = blankRadar();
  float x, y;
  place(*r, 0, "FAR", 45, 0);
  CHECK(!r->project(r->ac[0], x, y));
  place(*r, 0, "NEAR", 30, 0);
  CHECK(r->project(r->ac[0], x, y));
}

// ---- the button ----
TEST(long_press_cycles_range) {
  auto r = blankRadar();
  r->selected = 0;
  r->longPress(); CHECK_NEAR(r->range_km, 80, 0.01); CHECK(r->selected == -1);
  r->longPress(); CHECK_NEAR(r->range_km, 160, 0.01);
  r->longPress(); CHECK_NEAR(r->range_km, 10, 0.01);    // wraps round to the closest view
  r->longPress(); CHECK_NEAR(r->range_km, 20, 0.01);
  r->longPress(); CHECK_NEAR(r->range_km, 40, 0.01);
  r->range_km = 33;                                     // an odd value from saved settings still steps sensibly
  r->longPress(); CHECK_NEAR(r->range_km, 40, 0.01);
}

TEST(short_press_steps_through_aircraft_in_view_then_none) {
  auto r = blankRadar();
  place(*r, 0, "A", 5, 5); place(*r, 1, "FAR", 500, 0); place(*r, 2, "C", -5, 5);
  r->shortPress(); CHECK(r->selected == 0);
  r->shortPress(); CHECK(r->selected == 2);       // skips the one out of view
  r->shortPress(); CHECK(r->selected == -1);
  r->shortPress(); CHECK(r->selected == 0);
}

TEST(short_press_wraps_when_auto_cycling) {
  auto r = blankRadar();
  r->set.auto_cycle = true;
  place(*r, 0, "A", 5, 5); place(*r, 1, "B", -5, 5);
  r->tick(0); CHECK(r->selected == 0);
  r->shortPress(); CHECK(r->selected == 1);
  r->shortPress(); CHECK(r->selected == 0);
}

TEST(short_press_with_no_aircraft_is_harmless) {
  auto r = blankRadar();
  r->shortPress(); CHECK(r->selected == -1);
  r->set.auto_cycle = true;
  r->tick(0); r->shortPress(); CHECK(r->selected == -1);
}

// ---- time ----
TEST(sweep_turns_once_every_four_seconds) {
  auto r = blankRadar();
  r->tick(0); CHECK_NEAR(r->sweep_deg, 0, 0.01);
  r->tick(1000); CHECK_NEAR(r->sweep_deg, 90, 0.01);
  r->tick(7000); CHECK_NEAR(r->sweep_deg, 270, 0.01);
}

TEST(sweep_speed_can_be_set) {
  auto r = blankRadar();
  r->set.sweep_seconds = 10;
  r->tick(2500); CHECK_NEAR(r->sweep_deg, 90, 0.01);
  r->tick(12500); CHECK_NEAR(r->sweep_deg, 90, 0.01);
  r->set.sweep_seconds = 2;
  r->tick(500); CHECK_NEAR(r->sweep_deg, 90, 0.01);
  r->set.sweep_seconds = 0;                         // nonsense from a damaged settings file must not divide by zero
  r->tick(250); CHECK(r->sweep_deg >= 0 && r->sweep_deg < 360);
  r->set.sweep_seconds = 30;
  r->tick(4000000000u); CHECK(r->sweep_deg >= 0 && r->sweep_deg < 360);   // late in the 49-day millisecond clock
}

TEST(auto_cycle_dwells_then_moves_on) {
  auto r = blankRadar();
  r->set.auto_cycle = true;
  place(*r, 0, "A", 5, 5); place(*r, 1, "B", -5, 5);
  r->tick(100); CHECK(r->selected == 0);
  r->tick(5099); CHECK(r->selected == 0);
  r->tick(5100); CHECK(r->selected == 1);
  r->tick(10100); CHECK(r->selected == 0);
}

TEST(a_press_restarts_the_dwell) {
  auto r = blankRadar();
  r->set.auto_cycle = true;
  place(*r, 0, "A", 5, 5); place(*r, 1, "B", -5, 5);
  r->tick(0);
  r->tick(4000); r->shortPress(); CHECK(r->selected == 1);
  r->tick(8999); CHECK(r->selected == 1);          // would have moved at 5000 without the press
  r->tick(9000); CHECK(r->selected == 0);
}

TEST(highlight_drops_when_the_aircraft_leaves) {
  auto r = blankRadar();
  place(*r, 0, "A", 5, 5);
  r->shortPress(); CHECK(r->selected == 0);
  place(*r, 0, "A", 500, 5);                       // flew away
  r->tick(1); CHECK(r->selected == -1);
  place(*r, 0, "A", 5, 5); r->shortPress();
  r->count = 0;                                    // feed came back empty
  r->tick(2); CHECK(r->selected == -1);
}

// ---- demo traffic ----
TEST(demo_traffic_is_well_formed) {
  auto r = blankRadar();
  for (uint32_t t = 0; t < 120000; t += 733) {
    demoTraffic(*r, t);
    CHECK(r->count > 0 && r->count <= MAX_AIRCRAFT);
    for (int i = 0; i < r->count; i++) {
      const Aircraft &a = r->ac[i];
      CHECK(a.callsign[0] != 0 && strlen(a.callsign) < sizeof a.callsign);
      CHECK(a.track_deg >= 0 && a.track_deg < 360);
      CHECK(a.trail_len >= 0 && a.trail_len <= TRAIL_POINTS);
      CHECK(a.shape != Shape::Unknown);
    }
  }
}

TEST(demo_trails_follow_the_path_without_jumps) {
  // Each trail point should be one step back along the path, even through a turn.
  auto r = blankRadar();
  for (uint32_t t = 500; t < 90000; t += 977) {
    demoTraffic(*r, t);
    const double kx = kmPerDegLon(*r);
    for (int i = 0; i < r->count; i++) {
      const Aircraft &a = r->ac[i];
      double px = a.lon, py = a.lat;
      for (int k = 0; k < a.trail_len; k++) {
        double d = hypot((a.trail_lon[k] - px) * kx, (a.trail_lat[k] - py) * KM_PER_DEG_LAT);
        CHECK(d > 0.5 && d < 1.3);                 // 1.2 km along the path; a chord across a turn is a little shorter
        px = a.trail_lon[k]; py = a.trail_lat[k];
      }
    }
  }
}

TEST(demo_aircraft_point_the_way_they_move) {
  auto r = blankRadar();
  auto later = blankRadar();
  for (uint32_t t = 1000; t < 60000; t += 1300) {
    demoTraffic(*r, t); demoTraffic(*later, t + 40);
    const double kx = kmPerDegLon(*r);
    for (int i = 0; i < r->count; i++) {
      double de = (later->ac[i].lon - r->ac[i].lon) * kx, dn = (later->ac[i].lat - r->ac[i].lat) * KM_PER_DEG_LAT;
      if (hypot(de, dn) > 5 || hypot(de, dn) < 1e-4) continue;      // wrapped round to its start, or float noise
      double moving = fmod(atan2(de, dn) * 180 / 3.14159265358979 + 360, 360);
      double diff = fabs(moving - r->ac[i].track_deg);
      if (diff > 180) diff = 360 - diff;
      CHECK(diff < 12);
    }
  }
}

TEST(aircraft_fade_until_the_sweep_returns) {
  // Just after the sweep has passed an aircraft it is at its brightest; just before the sweep arrives, its dimmest.
  auto r = blankRadar();
  place(*r, 0, "E", 20, 0);                        // due east: bearing 90
  r->ac[0].shape = Shape::Narrow;
  r->set.trails = false; r->set.labels = false;
  auto brightest = [&](uint32_t t) {
    r->tick(t);
    Pixels px = renderWhole(*r);
    float x, y; r->project(r->ac[0], x, y);
    int best = 0;
    for (int dy = -3; dy <= 3; dy++)
      for (int dx = -3; dx <= 3; dx++) { int red = px[(size_t)((int)y + dy) * SCREEN_W + (int)x + dx] >> 11; if (red > best) best = red; }
    return best;
  };
  int just_passed = brightest(1100), half_way = brightest(3000), about_to_arrive = brightest(4900);   // sweep at 99, 270, 81 degrees
  CHECK(just_passed > half_way);
  CHECK(half_way > about_to_arrive);
  r->set.fade = false;
  CHECK(brightest(4900) == brightest(1100));
}

// ---- drawing ----
TEST(drawing_in_strips_matches_drawing_whole) {
  // The device has no room for a full frame and draws 40 rows at a time. The result must be identical.
  auto r = blankRadar();
  const uint32_t times[] = {0, 2600, 6500, 9000, 13000, 21000};
  for (uint32_t t : times)
    for (int mode = 0; mode < 4; mode++) {
      demoTraffic(*r, t); r->tick(t);
      r->selected = mode == 0 ? -1 : (int)(t / 1000 + mode) % r->count;
      r->set.tag = mode != 2; r->set.card = mode >= 2;
      Pixels whole = renderWhole(*r);
      CHECK(whole == renderInBands(*r, 40));
      CHECK(whole == renderInBands(*r, 7));        // an awkward size that does not divide 360
    }
}

TEST(draw_writes_every_pixel) {
  auto r = blankRadar();
  demoTraffic(*r, 3000); r->tick(3000);
  Pixels px = renderWhole(*r);                     // buffer starts as 0xDEAD
  int untouched = 0;
  for (uint16_t p : px) untouched += p == 0xDEAD;
  CHECK(untouched == 0);
}

TEST(nothing_is_drawn_outside_the_glass) {
  auto r = blankRadar();
  demoTraffic(*r, 3000); r->tick(3000);            // nothing highlighted, so no tag or card
  Pixels px = renderWhole(*r);
  int stray = 0, lit = 0;
  for (int y = 0; y < SCREEN_H; y++)
    for (int x = 0; x < SCREEN_W; x++) {
      uint16_t p = px[(size_t)y * SCREEN_W + x];
      if (hypot(x - CENTRE, y - CENTRE) > RADAR_RADIUS + 2) stray += p != 0; else lit += p != 0;
    }
  CHECK(stray == 0);
  CHECK(lit > 50000);
}

TEST(every_switch_changes_the_picture) {
  auto r = blankRadar();
  demoTraffic(*r, 9000); r->tick(9000);
  r->selected = 0;
  r->set.card = true;                              // so the card switch has something to remove
  // Labels stay where they were last put when they can, so start each picture from the same remembered places.
  auto fresh = [&]() { for (int i = 0; i < r->count; i++) r->ac[i].label_slot = 0; return renderWhole(*r); };
  const Pixels base = fresh();
  bool Settings::*const switches[] = {&Settings::sweep, &Settings::rings, &Settings::labels, &Settings::altitude, &Settings::trails, &Settings::fade,
                                      &Settings::shapes, &Settings::tag, &Settings::tag_route, &Settings::tag_type,
                                      &Settings::tag_level, &Settings::tag_speed, &Settings::card, &Settings::declutter, &Settings::type_names};
  for (auto sw : switches) {
    r->set.*sw = !(r->set.*sw);
    CHECK(fresh() != base);
    r->set.*sw = !(r->set.*sw);
  }
  CHECK(fresh() == base);
}

TEST(radar_draws_the_same_in_strips_with_every_font) {
  auto r = blankRadar();
  demoTraffic(*r, 9000); r->tick(9000);
  r->set.card = true;
  Pixels classic;
  for (int f = 0; f < FONT_COUNT; f++)
    for (int sel = -1; sel < 2; sel++) {
      r->set.font = (uint8_t)f; r->selected = sel;
      Pixels whole = renderWhole(*r);
      CHECK(whole == renderInBands(*r, 40));
      CHECK(whole == renderInBands(*r, 7));
      if (f == 0 && sel == 0) classic = whole;
      if (f > 0 && sel == 0) CHECK(whole != classic);          // the font really changed the picture
    }
  setFont(0);
}

// ---- label placement ----
namespace {
struct Rect { int x0, y0, x1, y1; };
Rect labelRect(const Radar &r, int i) {
  setFont(r.set.font);
  int w = Canvas::textWidth(r.ac[i].callsign, 2), h = lineHeight(2) + (r.set.altitude ? 2 + lineHeight(1) : 0);
  return Rect{r.ac[i].label_x, r.ac[i].label_y, r.ac[i].label_x + w, r.ac[i].label_y + h};
}
bool touching(const Rect &a, const Rect &b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
int overlappingPairs(const Radar &r) {
  int n = 0;
  for (int i = 0; i < r.count; i++)
    for (int k = i + 1; k < r.count; k++) n += touching(labelRect(r, i), labelRect(r, k));
  return n;
}
// Four aircraft bunched within a few kilometres: with labels all to the right they pile up.
void bunch(Radar &r) {
  place(r, 0, "RDR4077", 2, 2); place(r, 1, "HWK12", 4, 3); place(r, 2, "KLG5", 3, 0.5); place(r, 3, "MSH432", 5.5, 1.5);
  for (int i = 0; i < r.count; i++) r.ac[i].shape = Shape::Narrow;
}
}  // namespace

TEST(labels_are_moved_apart_when_aircraft_bunch_up) {
  auto r = blankRadar();
  bunch(*r);
  r->set.declutter = false;
  renderWhole(*r);
  int untidy = overlappingPairs(*r);
  CHECK(untidy >= 2);                                  // the problem being solved
  for (int i = 0; i < r->count; i++) r->ac[i].label_slot = 0;
  r->set.declutter = true;
  r->tick(1);
  renderWhole(*r);
  CHECK(overlappingPairs(*r) == 0);
  for (int i = 0; i < r->count; i++) {                 // and no label sits on another aircraft's icon
    Rect lab = labelRect(*r, i);
    for (int k = 0; k < r->count; k++) {
      if (k == i) continue;
      float x, y; r->project(r->ac[k], x, y);
      CHECK(!touching(lab, Rect{(int)x - 10, (int)y - 10, (int)x + 10, (int)y + 10}));
    }
  }
}

TEST(labels_stay_on_the_glass) {
  auto r = blankRadar();
  const double edge[][2] = {{38, 0}, {-38, 0}, {0, 38}, {0, -38}, {27, 27}, {-27, -27}, {27, -27}, {-27, 27}};
  int i = 0;
  for (auto &e : edge) { place(*r, i, "EDGE1234", e[0], e[1]); i++; }
  renderWhole(*r);
  for (i = 0; i < r->count; i++) {
    Rect lab = labelRect(*r, i);
    const int corners[4][2] = {{lab.x0, lab.y0}, {lab.x1, lab.y0}, {lab.x0, lab.y1}, {lab.x1, lab.y1}};
    for (auto &c : corners) CHECK(hypot(c[0] - CENTRE, c[1] - CENTRE) <= RADAR_RADIUS);
  }
}

TEST(labels_do_not_hop_about) {
  // A label that had to move stays in its new place while that place is still clear, even if its first choice frees up.
  auto r = blankRadar();
  bunch(*r);
  r->tick(1); renderWhole(*r);
  uint8_t before[4];
  bool any_moved = false;
  for (int i = 0; i < 4; i++) { before[i] = r->ac[i].label_slot; any_moved = any_moved || before[i] != 0; }
  CHECK(any_moved);
  for (int step = 2; step < 40; step++) {              // everyone drifts east a little each frame
    for (int i = 0; i < 4; i++) r->ac[i].lon += 0.0002;
    r->tick((uint32_t)step); renderWhole(*r);
    for (int i = 0; i < 4; i++) CHECK(r->ac[i].label_slot == before[i]);
  }
  // an update from the feed keeps the places too
  std::vector<Aircraft> next(r->ac, r->ac + r->count);
  for (int i = 0; i < 4; i++) snprintf(next[i].hex, sizeof next[i].hex, "h%u", (unsigned)i & 7u);
  for (int i = 0; i < 4; i++) snprintf(r->ac[i].hex, sizeof r->ac[i].hex, "h%u", (unsigned)i & 7u);
  r->update(next.data(), 4, 100);
  for (int i = 0; i < 4; i++) CHECK(r->ac[i].label_slot == before[i]);
}

TEST(labels_keep_clear_of_the_tag_box) {
  auto r = blankRadar();
  bunch(*r);
  snprintf(r->ac[0].origin, sizeof r->ac[0].origin, "LHR"); snprintf(r->ac[0].dest, sizeof r->ac[0].dest, "JFK");
  snprintf(r->ac[0].type, sizeof r->ac[0].type, "B77W");
  r->selected = 0;
  r->tick(1);
  Pixels whole = renderWhole(*r);
  CHECK(overlappingPairs(*r) <= 1);                    // (the highlighted aircraft's own plain label is not drawn)
  CHECK(whole == renderInBands(*r, 40));
  CHECK(whole == renderInBands(*r, 7));
  // with a full sky in a small space something has to give, but it must still draw the same in strips
  for (int i = 4; i < 30; i++) { char cs[9]; snprintf(cs, sizeof cs, "PACK%u", (unsigned)i % 100u); place(*r, i, cs, (i % 6) * 1.2 - 3, (i / 6) * 1.2 - 3); }
  r->tick(2);
  whole = renderWhole(*r);
  CHECK(whole == renderInBands(*r, 40));
}

// A new still background is drawn over several frames.
static void prepareAll(Radar &r) { do r.prepare(); while (r.cache->next_key); }

TEST(cached_scope_matches_the_slow_way) {
  // The cache is a speed-up, not a different picture: every pixel must be within a shade of the uncached result.
  auto r = blankRadar();
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  const uint32_t times[] = {0, 900, 2600, 3999};
  for (uint32_t t : times)
    for (int rings = 0; rings < 2; rings++) {
      r->set.rings = rings == 1;
      demoTraffic(*r, t); r->tick(t);
      r->cache = nullptr;
      Pixels slow = renderWhole(*r);
      r->cache = cache.get();
      prepareAll(*r);
      Pixels fast = renderWhole(*r);
      int worst = 0;
      for (size_t i = 0; i < slow.size(); i++) {
        int dr = abs((slow[i] >> 11) - (fast[i] >> 11)), dg = abs(((slow[i] >> 5) & 63) - ((fast[i] >> 5) & 63)), db = abs((slow[i] & 31) - (fast[i] & 31));
        int x = (int)(i % SCREEN_W), y = (int)(i / SCREEN_W);
        if (hypot(x - CENTRE, y - CENTRE) < 6) continue;
        double bearing = fmod(atan2(x - CENTRE, -(y - CENTRE)) * 180 / 3.14159265358979 + 360, 360);
        double off = fabs(bearing - r->sweep_deg); if (off > 180) off = 360 - off;
        if (off < 1.5) continue;                          // the bright leading edge lands within a degree either way
        int d = dr > db ? dr : db; d = d > (dg + 1) / 2 ? d : (dg + 1) / 2;
        if (d > worst) worst = d;
      }
      CHECK(worst <= 3);
      CHECK(fast == renderInBands(*r, 40));             // and strips still match whole
      CHECK(fast == renderInBands(*r, 7));
    }
}

TEST(cache_is_rebuilt_when_the_background_changes) {
  auto r = blankRadar();
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  r->cache = cache.get();
  demoTraffic(*r, 3000); r->tick(3000);
  r->prepare();
  CHECK(cache->valid);
  Pixels with_rings = renderWhole(*r);
  r->set.rings = false;                               // changed, but prepare() not yet called: must not show a stale background
  Pixels stale_guard = renderWhole(*r);
  r->cache = nullptr;
  CHECK(stale_guard == renderWhole(*r));              // it fell back to the slow way
  r->cache = cache.get();
  uint32_t before = cache->key;
  r->prepare();
  CHECK(cache->key == before && cache->next_key);     // begun: the one before shows until the new one is whole
  CHECK(renderWhole(*r) == with_rings);
  prepareAll(*r);
  CHECK(cache->key != before);
  ScopeCache *at_once = new ScopeCache();
  r->cache = at_once;
  r->prepare();
  CHECK(memcmp(at_once->bg, cache->bg, sizeof cache->pictures[0]) == 0);
  r->cache = cache.get();
  delete at_once;
  CHECK(renderWhole(*r) != with_rings);
  r->prepare();                                       // nothing changed: key stays
  uint32_t same = cache->key;
  r->set.sweep = false; r->set.labels = false;        // things that are not part of the background do not rebuild it
  r->prepare();
  CHECK(cache->key == same);
  auto none = blankRadar();
  none->prepare();                                    // no cache at all: harmless
}

TEST(switches_can_be_found_by_name) {
  Settings s;
  CHECK(TOGGLE_COUNT >= 15);
  for (int i = 0; i < TOGGLE_COUNT; i++) {
    bool *f = toggleByName(s, TOGGLES[i].name);
    CHECK(f == &(s.*TOGGLES[i].field));
    for (int k = 0; k < i; k++) CHECK(strcmp(TOGGLES[i].name, TOGGLES[k].name) != 0);   // names are unique
  }
  CHECK(toggleByName(s, "no_such_switch") == nullptr && toggleByName(s, "") == nullptr);
}

TEST(awkward_aircraft_data_does_not_break_drawing) {
  auto r = blankRadar();
  place(*r, 0, "EDGE", 39.2, 0); place(*r, 1, "TOP", 0, 39.2); place(*r, 2, "BOT", 0, -39.2); place(*r, 3, "LEFT", -39.2, 0);
  place(*r, 4, "CENTRE", 0, 0);
  for (int i = 0; i < r->count; i++) {
    Aircraft &a = r->ac[i];
    memset(a.airline, 'W', sizeof a.airline - 1); a.airline[sizeof a.airline - 1] = 0;   // the longest and widest name that fits
    a.alt_ft = i == 0 ? -500 : 99900; a.track_deg = 359.9f; a.speed_kt = 9999;
    a.shape = (Shape)(i % 6);
    a.trail_len = TRAIL_POINTS;
    for (int k = 0; k < TRAIL_POINTS; k++) { a.trail_lat[k] = (float)a.lat + k * 5.0f; a.trail_lon[k] = (float)a.lon - k * 9.0f; }
  }
  r->set.card = true;
  for (int sel = -1; sel < r->count; sel++) {
    r->selected = sel;
    CHECK(renderWhole(*r) == renderInBands(*r, 40));
  }
  r->count = MAX_AIRCRAFT;                         // a full list of blank entries
  r->selected = MAX_AIRCRAFT - 1;
  CHECK(renderWhole(*r).size() == (size_t)SCREEN_W * SCREEN_H);
}

TEST(type_names_are_short_unique_and_fall_back_to_the_code) {
  CHECK(TYPE_NAME_COUNT > 150);
  for (int i = 0; i < TYPE_NAME_COUNT; i++) {
    const char *code = typeCodeAt(i), *name = typeName(code);
    CHECK(code && name);
    CHECK(strlen(code) >= 2 && strlen(code) <= 4);           // what an Aircraft's type field can hold
    CHECK(strlen(name) >= 1 && (int)strlen(name) <= TYPE_NAME_MAX);
    for (int k = 0; k < i; k++) CHECK(strcmp(typeCodeAt(k), code) != 0);
  }
  CHECK(typeCodeAt(-1) == nullptr && typeCodeAt(TYPE_NAME_COUNT) == nullptr);
  CHECK(strcmp(typeName("A388"), "A380-800") == 0);
  CHECK(strcmp(typeName("B77W"), "777-300ER") == 0);
  CHECK(typeName("ZZZZ") == nullptr && typeName("") == nullptr && typeName(nullptr) == nullptr);
  Settings s;
  CHECK(!s.type_names);                                      // codes unless asked
  CHECK(strcmp(typeShown(s, "A388"), "A388") == 0);
  s.type_names = true;
  CHECK(strcmp(typeShown(s, "A388"), "A380-800") == 0);
  CHECK(strcmp(typeShown(s, "ZZZZ"), "ZZZZ") == 0);          // not in the list: the code, as before
  CHECK(strcmp(typeShown(s, ""), "") == 0);
}

// ---- drawing only what changed ----
namespace {
// Draws frames the way the device does: into two strips used in turn, sending on only the cells the plan asks for.
struct Screen {
  Pixels shown = Pixels((size_t)SCREEN_W * SCREEN_H, 0xDEAD), strip[2];
  std::unique_ptr<CellPlan> plan{new CellPlan()};
  uint32_t sums[CELLS_Y][SLICES_X] = {};
  bool first = true;
  int turn = 0, drawn = 0;
  void frame(Radar &r) {
    r.prepare();
    plan->begin();
    Canvas notes(*plan);
    r.draw(notes);
    plan->finish();
    drawn = 0;
    for (int cy = 0; cy < CELLS_Y; cy++) {
      Pixels &s = strip[turn ^= 1];
      if (s.empty()) s.assign((size_t)SCREEN_W * CELL_H, 0xBEEF);
      Canvas c(s.data(), cy * CELL_H, CELL_H);
      c.plan = plan.get();
      if (plan->dirty[cy]) r.draw(c);
      for (int cx = 0; cx < CELLS_X; cx++) drawn += plan->dirty[cy] >> cx & 1;
      Span spans[CELLS_X * 2];                             // only what changed is sent, as on the device
      const int n = changedSpans(s.data(), plan->dirty[cy], sums[cy], first, spans);
      CHECK(n <= CELLS_X * 2);
      for (int i = 0; i < n; i++)
        for (int y = 0; y < CELL_H; y++)
          memcpy(&shown[(size_t)(cy * CELL_H + y) * SCREEN_W + spans[i].x0], &s[(size_t)y * SCREEN_W + spans[i].x0], (size_t)(spans[i].x1 - spans[i].x0 + 1) * 2);
    }
    first = false;
  }
};
}  // namespace

TEST(changes_to_high_bits_do_not_cancel_out) {
  Pixels s((size_t)SCREEN_W * CELL_H, 0x3242);
  const uint32_t before = sliceSum(s.data(), 15);
  for (int a = 1; a < CELL_H; a++) {                      // two pixels a shade or the top bit different
    Pixels p = s;
    p[3 * CELL_W + 1] ^= 0x8000; p[(size_t)a * SCREEN_W + 3 * CELL_W + 1] ^= 0x8000;
    CHECK(sliceSum(p.data(), 15) != before);
  }
}

TEST(only_the_columns_that_changed_are_sent) {
  Pixels s((size_t)SCREEN_W * CELL_H, 0x3242);
  uint32_t sums[SLICES_X] = {};
  Span out[CELLS_X * 2];
  const uint32_t every = (1u << CELLS_X) - 1;
  CHECK(changedSpans(s.data(), every, sums, true, out) == 1 && out[0].x0 == 0 && out[0].x1 == SCREEN_W - 1);
  CHECK(changedSpans(s.data(), every, sums, false, out) == 0);
  s[5 * SCREEN_W + 30] ^= 1; s[9 * SCREEN_W + 45] ^= 1;    // close together: one span, trimmed at both ends
  CHECK(changedSpans(s.data(), every, sums, false, out) == 1 && out[0].x0 == 28 && out[0].x1 == 47);
  s[30] ^= 1; s[200] ^= 1;                                 // far apart: two
  CHECK(changedSpans(s.data(), every, sums, false, out) == 2 && out[0].x0 == 28 && out[0].x1 == 31 && out[1].x0 == 200 && out[1].x1 == 203);
  s[59] ^= 1; s[65] ^= 1; s[80] ^= 1;                      // the cell in between was not drawn: not sent, nor crossed
  CHECK(changedSpans(s.data(), every & ~(1u << 3), sums, false, out) == 2 && out[0].x0 == 56 && out[0].x1 == 59 && out[1].x0 == 80 && out[1].x1 == 83);
}

TEST(drawing_only_what_changed_gives_the_same_picture) {
  struct EveryFrame { EveryFrame() { scope_turns = 0; } ~EveryFrame() { scope_turns = 1; } } whole_trail;
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  std::unique_ptr<Logo> logo(new Logo());
  for (int i = 0; i < LOGO_SIZE * LOGO_SIZE; i++) { logo->px[i] = (uint16_t)(i * 37); logo->alpha[i] = (uint8_t)(i * 5); }
  struct OneLogo : LogoSource { const Logo *l; const Logo *logo(const char *) override { return l; } } logos;
  logos.l = logo.get();
  auto r = blankRadar();
  r->cache = cache.get();
  Screen screen;
  int bad = 0, frames = 0;
  long drawn = 0;
  auto run = [&](int n, uint32_t step) {
    for (int i = 0; i < n; i++, frames++) {
      uint32_t t = 100000 + (uint32_t)frames * step;
      if (i % 30 == 0) {                                  // a report now and then, gliding in between
        demoTraffic(*r, 100000 + frames * 40);
        for (int k = 0; k < r->count; k++) { Aircraft &a = r->ac[k]; a.live = true; a.fix_lat = a.lat; a.fix_lon = a.lon; a.fix_ms = t; }
      }
      r->tick(t);
      screen.frame(*r);
      drawn += screen.drawn;
      if (screen.shown != renderWhole(*r)) bad++;
    }
  };
  run(150, 33);
  CHECK(bad == 0);
  CHECK(drawn < 150 * CELLS_X * CELLS_Y * 6 / 10);        // and it was worth doing
  for (int i = 0; i < TOGGLE_COUNT; i++) {                // every switch, thrown both ways on a running screen
    bool &on = r->set.*TOGGLES[i].field, was = on;
    on = !was; run(6, 33);
    on = was; run(4, 33);
  }
  CHECK(bad == 0);
  for (int f = 0; f < FONT_COUNT; f++) { r->set.font = (uint8_t)f; r->clock_min = (int16_t)(600 + f); run(8, 47); }
  setFont(0); r->set.font = 0;
  CHECK(bad == 0);
  r->logos = &logos; r->set.card = true; run(40, 33);
  for (int i = 0; i < LOGO_SIZE * LOGO_SIZE; i++) logo->px[i] ^= 0xFFFF;   // another logo in the same memory
  run(10, 33);
  r->set.card = false; run(10, 33);
  CHECK(bad == 0);
  snprintf(r->alert, sizeof r->alert, "7700 MAYDAY1"); snprintf(r->alert2, sizeof r->alert2, "12 km away");
  snprintf(r->ac[0].squawk, sizeof r->ac[0].squawk, "7700"); r->ac[1].shape = Shape::Heli;
  for (int i = 0; i < 40; i++, frames++) { r->tick(100000 + (uint32_t)frames * 33); screen.frame(*r); if (screen.shown != renderWhole(*r)) bad++; }
  r->alert[0] = 0;
  for (int i = 0; i < 5; i++) { r->longPress(); run(6, 33); }
  CHECK(bad == 0);
  r->cache = nullptr; run(5, 33);                         // the slow way, then back to the quick one
  r->cache = cache.get(); run(5, 33);
  CHECK(bad == 0);
  r->set.sweep = false; run(3, 33);
  r->set.sweep = true;
  screen.frame(*r); screen.frame(*r);
  CHECK(screen.drawn == 0);                               // nothing moved: nothing drawn
}

// The light on aircraft and their labels has its edge on the sweep line itself.
TEST(sweep_lights_exactly_what_it_has_passed) {
  auto r = blankRadar();
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  r->cache = cache.get();
  r->set.auto_cycle = false; r->set.trails = false; r->set.rings = false; r->set.sweep = true; r->set.fade = true;
  demoTraffic(*r, 0);
  int parted = 0;
  for (uint32_t t = 0; t < 4000; t += 17) {
    r->tick(t); r->selected = -1; r->prepare();
    Pixels whole = renderWhole(*r);
    CHECK(whole == renderInBands(*r, 40));
    for (int i = 0; i < r->count; i++) {
      const Blip &b = cache->blips[i];
      if (!b.shown || !b.label.split) continue;
      parted++;
      const double s = r->sweep_deg * 3.14159265358979 / 180, sx = sin(s), sy = -cos(s);
      const Aircraft &a = r->ac[i];
      for (int y = a.label_y; y < a.label_y + 12; y++)
        for (int x = a.label_x; x < a.label_x + Canvas::textWidth(a.callsign, 2); x++) {
          if (whole[y * SCREEN_W + x] != b.label.dark) continue;
          CHECK(sx * (y - CENTRE) - sy * (x - CENTRE) > -0.01);      // dark only where the line has yet to come
        }
    }
  }
  CHECK(parted > 20);
}

TEST(light_runs_on_evenly_as_the_line_comes_and_goes) {
  auto r = blankRadar();
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  r->cache = cache.get(); r->set.auto_cycle = false;
  demoTraffic(*r, 0);
  std::vector<int> lit(r->count, -1), dark(r->count, -1);
  std::vector<bool> was(r->count, false);
  auto green = [](Color c) { return (int)(c >> 5 & 63); };
  int crossings = 0;
  for (uint32_t t = 0; t < 8000; t += 4) {
    r->tick(t); r->selected = -1; r->prepare(); renderWhole(*r);
    for (int i = 0; i < r->count; i++) {
      const Blip &b = cache->blips[i];
      if (!b.shown) continue;
      const int l = green(b.label.col), d = b.label.split ? green(b.label.dark) : l;
      if (lit[i] >= 0) {
        if (b.label.split && !was[i]) { crossings++; CHECK(abs(d - dark[i]) <= 1); }   // the line arrives: what it has yet to reach stays
        else CHECK(abs(l - lit[i]) <= 1 );                                             // it leaves: what it has passed stays
      }
      lit[i] = l; dark[i] = d; was[i] = b.label.split;
    }
  }
  CHECK(crossings > 5);
}
TEST(taking_turns_leaves_the_faint_end_of_the_trail_a_shade_out_at_most) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->cache = cache.get();
  Screen screen;
  int most = 0, near = 0;
  long drawn[2] = {};
  for (int turns = 1; turns >= 0; turns--) {
    scope_turns = turns;
    for (int i = 0; i < 240; i++) {
      r->tick(100000 + (uint32_t)i * 17);
      screen.frame(*r);
      drawn[turns] += screen.drawn;
      const Pixels whole = renderWhole(*r);
      for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
          const uint16_t a = screen.shown[(size_t)y * SCREEN_W + x], b = whole[(size_t)y * SCREEN_W + x];
          if (a == b) continue;
          const int off = std::max(std::max(abs((a >> 11) - (b >> 11)), abs((a >> 5 & 63) - (b >> 5 & 63))), abs((a & 31) - (b & 31)));
          most = std::max(most, off);
          float behind = r->sweep_deg - atan2f(x - CENTRE, CENTRE - y) * 57.29578f;
          behind -= 360.0f * floorf(behind / 360.0f);
          if (behind < 29) near++;
        }
    }
  }
  if (getenv("SHOW")) printf("most %d near %d drawn %ld of %ld\n", most, near, drawn[1], drawn[0]);
  CHECK(most <= 2);                                       // of the 64 shades of green
  CHECK(near == 0);
  CHECK(drawn[1] < drawn[0] * 85 / 100);
}

// In whole shades the trail falls in steps that look like dark lines from the centre.
// The eye adds up the last few frames. The line must not leave dark spokes between one frame and the next.
TEST(the_line_leaves_no_gaps_between_frames) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->cache = cache.get();
  r->set.rings = false;
  r->set.sweep_glow = 0;                                     // the line by itself
  const int line = scope_line;
  float swing[2] = {};
  for (int wide = 0; wide < 2; wide++) {
    scope_line = wide ? line : 0;
    r->tick(100000 + 1000);
    for (int i = 0; i < 20; i++) r->prepare();
    double sum[40] = {}; int n[40] = {};
    for (int k = 0; k < 12; k++) {
      r->tick(100000 + 1000 + k * 17);                        // 1.53 degrees a frame
      const Pixels p = renderWhole(*r);
      for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
          const float dx = x - CENTRE, dy = y - CENTRE, far = sqrtf(dx * dx + dy * dy);
          const float at = atan2f(dx, -dy) * 57.29578f - 94;   // 94 to 104 degrees: the line has crossed all of it
          if (at < 0 || at >= 10 || far < 140 || far > 170) continue;
          sum[(int)(at * 4)] += p[(size_t)y * SCREEN_W + x] >> 5 & 63; n[(int)(at * 4)]++;
        }
    }
    for (int i = 0; i + 6 < 40; i++) {                        // within any one step of the line
      double lo = 1e9, hi = 0;
      for (int j = i; j < i + 6; j++) { lo = std::min(lo, sum[j] / n[j]); hi = std::max(hi, sum[j] / n[j]); }
      swing[wide] = std::max(swing[wide], (float)(hi - lo));
    }
  }
  scope_line = line;
  if (getenv("SHOW")) printf("swing %.1f thin, %.1f\n", swing[0], swing[1]);
  CHECK(swing[1] < swing[0] * 0.3f);
}

TEST(the_trail_fades_evenly) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->cache = cache.get();
  r->set.rings = false;
  float worst[2] = {};
  for (int smooth = 0; smooth < 2; smooth++) {
    scope_smooth = smooth;
    r->tick(100000 + 1375);                               // the line at 123.75 degrees, off the axes
    for (int i = 0; i < 20; i++) r->prepare();             // until the kept background is there
    const Pixels p = renderWhole(*r);
    double sum[160] = {}; int n[160] = {};                // green light by half degrees behind the line
    for (int y = 0; y < SCREEN_H; y++)
      for (int x = 0; x < SCREEN_W; x++) {
        const float dx = x - CENTRE, dy = y - CENTRE, far = sqrtf(dx * dx + dy * dy);
        float behind = r->sweep_deg - atan2f(dx, -dy) * 57.29578f;
        if (behind < 2 || behind >= 75 || far < 60 || far > 160 || fabsf(dx) < 4 || fabsf(dy) < 4) continue;
        sum[(int)(behind * 2)] += p[(size_t)y * SCREEN_W + x] >> 5 & 63; n[(int)(behind * 2)]++;
      }
    for (int i = 5; i < 160; i++)
      if (n[i] > 40 && n[i - 1] > 40) worst[smooth] = std::max(worst[smooth], (float)fabs(sum[i] / n[i] - sum[i - 1] / n[i - 1]));
  }
  if (getenv("SHOW")) printf("steps %.2f, %.2f smooth\n", worst[0], worst[1]);
  CHECK(worst[0] > 0.6f);
  CHECK(worst[1] < 0.5f);
}
