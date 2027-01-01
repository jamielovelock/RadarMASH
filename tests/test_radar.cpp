// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/radar.h"
#include "../core/pages.h"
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
      r->prepare();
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
  CHECK(cache->key != before);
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
  for (int f = 0; f < FONT_COUNT; f++) { r->set.font = (uint8_t)f; r->clock_min = (int16_t)(600 + f); r->set.clocks[0].size = (uint8_t)(10 + f * 7); r->set.clocks[0].style = (uint8_t)(f % 3); run(8, 47); }
  setFont(0); r->set.font = 0; r->set.clocks[0].size = 16; r->set.clocks[0].style = 0;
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

TEST(tag_always_stays_inside_scope) {
  std::unique_ptr<Logo> logo(new Logo());
  for (int i = 0; i < LOGO_SIZE * LOGO_SIZE; i++) { logo->px[i] = rgb(200, 40, 40); logo->alpha[i] = 255; }
  struct OneLogo : LogoSource { const Logo *l; const Logo *logo(const char *) override { return l; } } logos;
  logos.l = logo.get();
  const Color sel_col = rgb(255, 240, 80);
  const float kx = 111.32f * cosf(51.0f * 3.14159265f / 180.0f);
  // 8 rim positions including bottom-center-right (east=12km, north=-33km at range=40km)
  const float pts[8][2] = {{12, -33}, {-12, -33}, {34, -10}, {-34, -10}, {34, 10}, {-34, 10}, {12, 33}, {-12, 33}};
  for (int with_logo = 0; with_logo < 2; with_logo++) {
    for (int i = 0; i < 8; i++) {
      auto r = blankRadar();
      r->set.sweep = false; r->set.rings = false; r->set.labels = false; r->set.trails = false;
      r->set.clocks[0].enabled = false; r->set.tag = true; r->set.tag_route = true; r->set.tag_type = true;
      r->set.tag_level = true; r->set.tag_speed = true; r->set.logos = with_logo != 0;
      if (with_logo) r->logos = &logos;
      r->range_km = 40;
      r->count = 1; r->selected = 0;
      Aircraft &a = r->ac[0];
      snprintf(a.hex, sizeof a.hex, "E48ABC");
      snprintf(a.callsign, sizeof a.callsign, "TAM3456X");
      snprintf(a.airline_icao, sizeof a.airline_icao, "TAM");
      snprintf(a.origin, sizeof a.origin, "SBSP");
      snprintf(a.dest, sizeof a.dest, "SBRJ");
      snprintf(a.type, sizeof a.type, "A320");
      a.alt_ft = 35000; a.speed_kt = 450; a.track_deg = 120;
      a.lat = r->home_lat + pts[i][1] / 110.57;
      a.lon = r->home_lon + pts[i][0] / kx;
      Pixels px = renderWhole(*r);
      int outside_sel = 0, inside_sel = 0;
      for (int y = 0; y < SCREEN_H; y++) {
        for (int x = 0; x < SCREEN_W; x++) {
          if (px[(size_t)y * SCREEN_W + x] != sel_col) continue;
          const float d = hypotf((float)x - CENTRE, (float)y - CENTRE);
          if (d > RADAR_RADIUS - 2.0f) outside_sel++;
          else inside_sel++;
        }
      }
      CHECK(inside_sel > 40);
      CHECK(outside_sel == 0);
    }
  }
}

TEST(tag_dodges_clock_when_card_avoid_clock_is_on) {
  auto r = blankRadar();
  r->set.sweep = false; r->set.rings = false; r->set.labels = false; r->set.trails = false;
  r->set.tag = true; r->set.tag_route = true; r->set.tag_type = true; r->set.tag_level = true;
  r->set.card_avoid_clock = true;
  r->clock_min = 12 * 60 + 30;
  r->set.clocks[0] = ClockCfg{true, 20, 230, 170, 0, 0x00FF88, 0x112233};
  r->count = 1; r->selected = 0;
  Aircraft &a = r->ac[0];
  snprintf(a.hex, sizeof a.hex, "E48DEF");
  snprintf(a.callsign, sizeof a.callsign, "GLO1234");
  snprintf(a.origin, sizeof a.origin, "SBGR");
  snprintf(a.dest, sizeof a.dest, "SBRJ");
  snprintf(a.type, sizeof a.type, "B738");
  a.alt_ft = 28000; a.track_deg = 90;
  a.lat = r->home_lat; a.lon = r->home_lon;
  Pixels px = renderWhole(*r);
  const Color clk_fg = rgb(0x00, 0xFF, 0x88), sel_col = rgb(255, 240, 80);
  // Clock text around (230, 170) stays visible and no tag border overlaps the clock region.
  int clk_px = 0, tag_px = 0, overlap_px = 0;
  for (int y = 0; y < SCREEN_H; y++)
    for (int x = 0; x < SCREEN_W; x++) {
      const Color col = px[(size_t)y * SCREEN_W + x];
      if (col == clk_fg) clk_px++;
      if (col == sel_col) {
        tag_px++;
        if (x >= 200 && x <= 260 && y >= 170 && y <= 194) overlap_px++;
      }
    }
  CHECK(clk_px > 20 && tag_px > 40 && overlap_px == 0);
}

TEST(trail_bounds_fade_and_clears_cleanly) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->home_lat = 51.50722; r->home_lon = -0.12750; r->range_km = 160;
  r->set.rings = false; r->set.sweep = true; r->set.sweep_glow = 50;
  r->set.trails = true; r->set.fade = true; r->set.tag = true; r->set.labels = true;
  r->set.clocks[0] = ClockCfg{true, 40, 180, 301, 2, 0x8CFFBE, 0x000E08};
  r->clock_min = 12 * 60 + 30;
  r->cache = cache.get();
  Screen screen;
  const double kx = kmPerDegLon(*r);
  // Simulate 160 s of SSE 1 s updates for an airliner flying due east at ~0.215 km/s, 25 km north of centre.
  int bad = 0;
  for (int sec = 0; sec <= 160; sec++) {
    Aircraft f;
    snprintf(f.hex, sizeof f.hex, "0c4356");
    snprintf(f.callsign, sizeof f.callsign, "DWI6086");
    f.lat = r->home_lat + 25.0 / KM_PER_DEG_LAT;
    f.lon = r->home_lon + (-30.0 + sec * 0.215) / kx;
    f.track_deg = 90; f.speed_kt = 418; f.alt_ft = 34000;
    r->update(&f, 1, 1000u + (uint32_t)sec * 1000u);
    r->selected = 0;
    r->tick(1000u + (uint32_t)sec * 1000u);
    screen.frame(*r);
    if (screen.shown != renderWhole(*r)) bad++;
  }
  CHECK(bad == 0);
  CHECK(r->ac[0].trail_len >= 8 && r->ac[0].trail_len <= TRAIL_POINTS);
  // Trail spacing must be >= ~1.8 km at 160 km range (no solid stacked 3-px blob).
  if (r->ac[0].trail_len >= 3) {
    double step_km = hypot((r->ac[0].trail_lon[1] - r->ac[0].trail_lon[2]) * kx, (r->ac[0].trail_lat[1] - r->ac[0].trail_lat[2]) * KM_PER_DEG_LAT);
    CHECK(step_km >= 1.8 && step_km <= 3.0);
  }
  // Measure fading brightness along the trail (with sweep off so only trail alpha contributes).
  r->set.sweep = false; r->set.tag = false; r->set.labels = false; r->set.clocks[0].enabled = false;
  r->tick(161000u);
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  float ax, ay, t0x, t0y, tox, toy;
  // Compare unobstructed trail pixels outside the 17-px selection ring (trail[9] vs oldest trail[15]).
  r->project(r->ac[0], ax, ay);
  r->toScreen(r->ac[0].trail_lat[9], r->ac[0].trail_lon[9], t0x, t0y);
  const int last = r->ac[0].trail_len - 1;
  r->toScreen(r->ac[0].trail_lat[last], r->ac[0].trail_lon[last], tox, toy);
  auto maxLuma = [&](int cx, int cy) {
    int best = 0;
    for (int dy = -1; dy <= 1; dy++)
      for (int dx = -1; dx <= 1; dx++) {
        Color col = screen.shown[(size_t)(cy + dy) * SCREEN_W + (cx + dx)];
        int l = ((col >> 11) << 3) + (((col >> 5) & 63) << 2) + ((col & 31) << 3);
        if (l > best) best = l;
      }
    return best;
  };
  CHECK(maxLuma((int)t0x, (int)t0y) > maxLuma((int)tox, (int)toy));
  // Turning trails off must clear every trail pixel immediately on the next CellPlan frame.
  r->set.trails = false;
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  int leftover = 0;
  for (int x = (int)tox - 2; x <= (int)ax - 21; x++) {
    Color col = screen.shown[(size_t)((int)ay) * SCREEN_W + x];
    if ((col >> 11) > 10) leftover++;
  }
  CHECK(leftover == 0);
}

TEST(slow_aircraft_sse_still_builds_fading_trail) {
  auto r = blankRadar();
  r->home_lat = 51.50722; r->home_lon = -0.12750; r->range_km = 160;
  for (int sec = 0; sec <= 120; sec++) {
    Aircraft f;
    snprintf(f.hex, sizeof f.hex, "e4a163");
    snprintf(f.callsign, sizeof f.callsign, "PPJPS");
    f.lat = r->home_lat + (-5.0 + sec * 0.052) / KM_PER_DEG_LAT;
    f.lon = r->home_lon;
    f.track_deg = 0; f.speed_kt = 102; f.alt_ft = 2800;
    r->update(&f, 1, 1000u + (uint32_t)sec * 1000u);
  }
  CHECK(r->ac[0].trail_len >= 3 && r->ac[0].trail_len <= TRAIL_POINTS);
  // Still aircraft must not add extra trail points.
  int before = r->ac[0].trail_len;
  Aircraft still = r->ac[0];
  r->update(&still, 1, 130000u);
  CHECK(r->ac[0].trail_len == before);
}

TEST(large_card_avoids_clock) {
  auto r = blankRadar();
  r->set.sweep = false; r->set.rings = false; r->set.labels = false; r->set.trails = false;
  r->set.tag = false; r->set.card = true; r->set.card_avoid_clock = true;
  r->clock_min = 14 * 60 + 20;
  r->count = 1; r->selected = 0;
  place(*r, 0, "TST1", 0, -10);                                     // aircraft in lower half -> card normally goes top
  r->set.clocks[0] = ClockCfg{true, 20, 180, 30, 0, 0x00FF88, 0x112233};   // clock sits at top -> card must flip to bottom
  Pixels px = renderWhole(*r);
  const Color fg = rgb(0x00, 0xFF, 0x88);
  int top_clk = 0;
  for (int y = 25; y < 60; y++)
    for (int x = 140; x < 220; x++) if (px[(size_t)y * SCREEN_W + x] == fg) top_clk++;
  CHECK(top_clk > 15);
  // Route cyan text must appear in the bottom half (y > 208), not top half (y < 152).
  const Color route_col = rgb(120, 220, 255);
  int top_route = 0, bot_route = 0;
  for (int y = 0; y < SCREEN_H; y++)
    for (int x = 0; x < SCREEN_W; x++)
      if (px[(size_t)y * SCREEN_W + x] == route_col) { if (y < 152) top_route++; else if (y > 208) bot_route++; }
  CHECK(bot_route > 20 && top_route == 0);
}

TEST(per_page_clocks_and_scaled_sizes_match_strips) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->cache = cache.get();
  r->clock_min = 9 * 60 + 45;
  r->set.clocks[0] = ClockCfg{true, 10, 180, 300, 0, 0xFF0000, 0x000000};
  r->set.clocks[1] = ClockCfg{true, 22, 180, 20, 1, 0x00FF00, 0x000000};
  r->set.clocks[2] = ClockCfg{true, 31, 180, 160, 2, 0x0000FF, 0x111111};
  r->set.clocks[3] = ClockCfg{false, 40, 180, 312, 0, 0xFFFF00, 0x000000};
  PageData pd;
  r->pages = &pd;
  Screen screen;
  const Color expect_fg[3] = {rgb(0xFF, 0, 0), rgb(0, 0xFF, 0), rgb(0, 0, 0xFF)};
  for (int pg = 0; pg < 4; pg++) {
    r->page = (uint8_t)pg;
    r->tick(1000u + (uint32_t)pg * 100u);
    r->prepare();
    Pixels whole = renderWhole(*r);
    CHECK(whole == renderInBands(*r, 40));
    CHECK(whole == renderInBands(*r, 7));
    screen.frame(*r);
    CHECK(screen.shown == whole);
    if (pg < 3) {
      int hits = 0;
      for (Color p : whole) if (p == expect_fg[pg]) hits++;
      CHECK(hits > 10);
    } else {
      int hits = 0;
      for (Color p : whole) if (p == rgb(0xFF, 0xFF, 0)) hits++;
      CHECK(hits == 0);                                             // page 3 clock disabled
    }
  }
  const int sizes[] = {10, 11, 13, 16, 19, 20, 24, 31, 40};
  r->page = 0;
  for (int f = 0; f < FONT_COUNT; f++) {
    r->set.font = (uint8_t)f;
    for (int sz : sizes) {
      r->set.clocks[0] = ClockCfg{true, (uint8_t)sz, 180, 280, (uint8_t)(sz % 3), 0x8CFFBE, 0x000E08};
      Pixels w = renderWhole(*r);
      CHECK(w == renderInBands(*r, 40));
      CHECK(w == renderInBands(*r, 7));
    }
  }
  setFont(0);
}

TEST(clock_cache_and_translucent_outline) {
  std::unique_ptr<ScopeCache> cache(new ScopeCache());
  auto r = blankRadar();
  r->cache = cache.get();
  r->set.rings = false; r->set.sweep = true; r->set.sweep_glow = 0;
  r->set.labels = false; r->set.trails = false;
  r->clock_min = 0; r->clock_utc = true;                         // "00:00Z" (widest 6-char clock)
  // Every font must fit inside CLOCK_CACHE_W x CLOCK_CACHE_H at max size 40 with outline enabled.
  for (int f = 0; f < FONT_COUNT; f++) {
    r->set.font = (uint8_t)f;
    r->set.clocks[0] = ClockCfg{true, 40, 180, 290, 2, 0x8CFFBE, 0x000E08};
    Pixels w = renderWhole(*r);
    CHECK(r->cache->clock.valid);
    CHECK(r->cache->clock.outline);
    CHECK(strcmp(r->cache->clock.text, "00:00Z") == 0);
    CHECK(w == renderInBands(*r, 40));
    CHECK(w == renderInBands(*r, 7));
  }
  // Verify translucent outline preserves part of the vertical sweep line instead of punching a black hole.
  r->set.font = 0;
  r->clock_min = 12 * 60 + 34; r->clock_utc = false;
  r->set.clocks[0] = ClockCfg{true, 40, 180, 280, 2, 0xFFFFFF, 0x000000};
  r->sweep_deg = 180.0f;                                          // straight down x = 179..180
  Pixels with_clk = renderWhole(*r);
  r->set.clocks[0].enabled = false;
  Pixels no_clk = renderWhole(*r);
  int softened_sweep_px = 0;
  for (int y = 280; y < 324; y++) {
    for (int x = 178; x <= 181; x++) {
      const Color before = no_clk[(size_t)y * SCREEN_W + x];
      const Color after = with_clk[(size_t)y * SCREEN_W + x];
      const int r_before = (before >> 11) & 31;
      const int g_before = (before >> 5) & 63;
      const int r_after = (after >> 11) & 31;
      const int g_after = (after >> 5) & 63;
      // Straight-down AA sweep from CENTRE=179.5 splits ~50/50 across x=179..180 (g_before ~33).
      // Translucent outline (~50% black) should leave ~half of g_before instead of crushing to 0.
      if (g_before >= 20 && r_after <= r_before && g_after >= (g_before * 35) / 100 && g_after <= (g_before * 65) / 100)
        softened_sweep_px++;
    }
  }
  CHECK(softened_sweep_px > 0);
  // Moving clock and changing colour/style must keep exact CellPlan parity across frames.
  Screen screen;
  r->set.clocks[0] = ClockCfg{true, 36, 180, 280, 2, 0x8CFFBE, 0x000E08};
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  r->set.clocks[0] = ClockCfg{true, 36, 165, 270, 2, 0xFFCC44, 0x102030};
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  r->set.clocks[0] = ClockCfg{true, 36, 165, 270, 0, 0x8CFFBE, 0x000E08};
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  r->set.clocks[0] = ClockCfg{true, 36, 165, 270, 1, 0x8CFFBE, 0x000E08};
  screen.frame(*r);
  CHECK(screen.shown == renderWhole(*r));
  // Fallback without ScopeCache must still match band rendering.
  r->cache = nullptr;
  r->set.clocks[0] = ClockCfg{true, 28, 180, 280, 2, 0x8CFFBE, 0x000E08};
  CHECK(renderWhole(*r) == renderInBands(*r, 40));
  setFont(0);
}
