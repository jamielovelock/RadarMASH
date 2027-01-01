// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "radar.h"
#include "alert.h"
#include "pages.h"
#include "qr.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include <esp_cpu.h>
#define CYCLES() esp_cpu_get_cycle_count()
#else
#define CYCLES() 0u
#endif

namespace rm {

static const float PI_F = 3.14159265f;
static float TRAIL_DEG = 100.0f;                    // set from sweep_glow by trailTable()
static float sweep_glow = 1.0f;                     // set from Settings::sweep_glow by prepare()
static const uint32_t CYCLE_MS = 5000;

static const Color COL_RING = rgb(0, 120, 60), COL_TEXT_DIM = rgb(0, 150, 80), COL_SWEEP = rgb(140, 255, 190);
static const Color COL_BLIP = rgb(255, 190, 60), COL_MIL = rgb(255, 110, 90), COL_LABEL = rgb(230, 230, 230), COL_SEL = rgb(255, 240, 80);
static const Color COL_CARD = rgb(0, 14, 8), COL_ROUTE = rgb(120, 220, 255), COL_EMERG = rgb(255, 50, 40);
static const int LOGO_PANE_W = LOGO_SIZE + 6;                        // left soft-light emblem compartment inside tag card

// atan2 accurate to about 0.01 rad; plenty for a sweep trail and much cheaper than the library call per pixel
static inline float fastAtan2(float y, float x) {
  float ax = fabsf(x), ay = fabsf(y);
  float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
  if (mx < 1e-9f) return 0;
  float a = mn / mx, s = a * a;
  float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
  if (ay > ax) r = 1.57079637f - r;
  if (x < 0) r = PI_F - r;
  return y < 0 ? -r : r;
}

const char *langCode(Lang l) {
  return l == Lang::En ? "en" : l == Lang::Es ? "es" : "pt-BR";
}

const Toggle TOGGLES[] = {
  {"sweep", "Sweep", &Settings::sweep}, {"rings", "Range rings", &Settings::rings}, {"labels", "Callsigns", &Settings::labels},
  {"altitude", "Altitude", &Settings::altitude}, {"trails", "Trails", &Settings::trails}, {"fade", "Fade after sweep", &Settings::fade},
  {"shapes", "Aircraft shapes", &Settings::shapes}, {"auto_cycle", "Auto-cycle", &Settings::auto_cycle},
  {"tag", "Tag box", &Settings::tag}, {"tag_route", "Tag: route", &Settings::tag_route}, {"tag_type", "Tag: type", &Settings::tag_type}, {"type_names", "Type in words", &Settings::type_names},
  {"tag_level", "Tag: level", &Settings::tag_level}, {"tag_speed", "Tag: speed", &Settings::tag_speed},
  {"metric", "Metres and km/h", &Settings::metric},
  {"card", "Large card", &Settings::card}, {"card_avoid_clock", "Card avoids clock", &Settings::card_avoid_clock},
  {"map", "Map", &Settings::map}, {"declutter", "Avoid overlapping labels", &Settings::declutter},
  {"logos", "Airline logos", &Settings::logos}, {"alerts", "Emergency alerts", &Settings::alerts},
  {"visitors", "Unusual visitor notice", &Settings::visitors}, {"visitor_heli", "Notice helicopters too", &Settings::visitor_heli},
  {"auto_range", "Range follows nearest", &Settings::auto_range}, {"page_weather", "Weather page", &Settings::page_weather},
  {"page_board", "Airport board page", &Settings::page_board}, {"page_log", "Overhead log page", &Settings::page_log},
  {"time_12h", "12-hour clock", &Settings::time_12h}, {"show_vectors", "Heading vectors", &Settings::show_vectors},
  {"compact_card", "Compact card", &Settings::compact_card}, {"card_auto", "Auto-show card", &Settings::card_auto},
  {"alt_geom", "Geometric altitude", &Settings::alt_geom}, {"page_rot_enabled", "Page auto-rotation", &Settings::page_rot_enabled},
};
const int TOGGLE_COUNT = (int)(sizeof TOGGLES / sizeof TOGGLES[0]);

bool *toggleByName(Settings &s, const char *name) {
  for (int i = 0; i < TOGGLE_COUNT; i++)
    if (strcmp(TOGGLES[i].name, name) == 0) return &(s.*TOGGLES[i].field);
  return nullptr;
}

// Next aircraft in view after `from`. With wrap, goes round for ever; without, ends on -1 (nothing highlighted).
static int nextInView(const Radar &r, int from, bool wrap) {
  float x, y;
  for (int i = from + 1; i < r.count; i++)
    if (r.project(r.ac[i], x, y)) return i;
  if (wrap)
    for (int i = 0; i <= from && i < r.count; i++)
      if (r.project(r.ac[i], x, y)) return i;
  return -1;
}

void Radar::update(Aircraft *fresh, int n, uint32_t t) {
  if (n > MAX_AIRCRAFT) n = MAX_AIRCRAFT;
  char sel_hex[sizeof ac[0].hex] = "";
  if (selected >= 0 && selected < count) memcpy(sel_hex, ac[selected].hex, sizeof sel_hex);
  const double kx = 111.32 * cos(home_lat * 3.14159265358979 / 180.0);
  int out_n = 0;
  const bool alt_filter = set.min_alt_ft > 0 || set.max_alt_ft < 60000;
  for (int i = 0; i < n; i++) {
    Aircraft &f = fresh[i];
    if (alt_filter && !f.on_ground && !isEmergencySquawk(f.squawk) &&
        ((uint32_t)f.alt_ft < set.min_alt_ft || (uint32_t)f.alt_ft > set.max_alt_ft)) continue;
    f.live = true; f.fix_lat = f.lat; f.fix_lon = f.lon; f.fix_ms = t;
    f.trail_len = 0;
    const Aircraft *old = nullptr;
    for (int k = 0; k < count && f.hex[0]; k++)
      if (strcmp(ac[k].hex, f.hex) == 0) { old = &ac[k]; break; }
    if (!old) { fresh[out_n++] = f; continue; }
    f.label_slot = old->label_slot;                                  // its label stays where it was
    if (!f.reg[0]) memcpy(f.reg, old->reg, sizeof f.reg);
    if (!f.airline_icao[0]) memcpy(f.airline_icao, old->airline_icao, sizeof f.airline_icao);
    if (!f.airline[0]) memcpy(f.airline, old->airline, sizeof f.airline);
    if (!f.origin[0]) { memcpy(f.origin, old->origin, sizeof f.origin); memcpy(f.dest, old->dest, sizeof f.dest); }
    // Record trail points spaced proportionally to scope range so fast SSE 1s streams produce smooth fading tails
    // instead of 16 overlapping points piled into a few bright pixels, and slow aircraft still leave a trail.
    const float min_step = fmaxf(0.4f, range_km / 80.0f);
    double e = (f.lon - old->fix_lon) * kx, nn = (f.lat - old->fix_lat) * 110.57;
    double d_fix2 = e * e + nn * nn;
    bool moved = false;
    if (old->live && d_fix2 > 0.02 * 0.02) {
      if (old->trail_len == 0) {
        moved = true;
      } else {
        double te = (f.lon - old->trail_lon[0]) * kx, tn = (f.lat - old->trail_lat[0]) * 110.57;
        moved = te * te + tn * tn >= (double)min_step * (double)min_step;
      }
    }
    int keep = old->trail_len;
    if (moved) {
      f.trail_lat[0] = (float)old->fix_lat; f.trail_lon[0] = (float)old->fix_lon;
      if (keep > TRAIL_POINTS - 1) keep = TRAIL_POINTS - 1;
    }
    for (int k = 0; k < keep; k++) { f.trail_lat[k + (moved ? 1 : 0)] = old->trail_lat[k]; f.trail_lon[k + (moved ? 1 : 0)] = old->trail_lon[k]; }
    f.trail_len = keep + (moved ? 1 : 0);
    fresh[out_n++] = f;
  }
  n = out_n;
  for (int i = 0; i < n; i++) ac[i] = fresh[i];
  count = n;
  selected = -1;
  for (int i = 0; i < n && sel_hex[0]; i++)
    if (strcmp(ac[i].hex, sel_hex) == 0) { selected = i; break; }

  // The range follows the nearest aircraft: out when it is beyond the edge, in when it would sit well inside the next
  // range down. Not more often than every fifteen seconds, so the map is not for ever being redrawn.
  if (set.auto_range && !pin_hex[0] && n > 0 && (!range_auto_ms_ || t - range_auto_ms_ > 15000)) {
    double nearest = 1e12;
    for (int i = 0; i < n; i++) {
      if (ac[i].on_ground) continue;
      double e = (ac[i].lon - home_lon) * kx, nn = (ac[i].lat - home_lat) * 110.57, d = sqrt(e * e + nn * nn);
      if (d < nearest) nearest = d;
    }
    float want = range_km;
    if (nearest < 1e11) {
      const int steps = (int)(sizeof RANGES_KM / sizeof RANGES_KM[0]);
      if (nearest > range_km * 0.95f || range_km > AUTO_RANGE_MAX_KM) {
        want = AUTO_RANGE_MAX_KM;
        for (int i = steps - 1; i >= 0; i--) if (RANGES_KM[i] <= AUTO_RANGE_MAX_KM && nearest <= RANGES_KM[i] * 0.85f) want = RANGES_KM[i];
      } else {
        for (int i = steps - 1; i >= 0; i--) if (RANGES_KM[i] < range_km && nearest <= RANGES_KM[i] * 0.7f) want = RANGES_KM[i];
      }
    }
    if (want != range_km) { range_km = want; range_auto_ms_ = t | 1; }
  }
}

float Radar::feedRangeKm() const {
  return set.auto_range && !pin_hex[0] && range_km < AUTO_RANGE_MAX_KM ? AUTO_RANGE_MAX_KM : range_km;
}

void Radar::tick(uint32_t t) {
  now_ms = t;
  // Between updates, carry each live aircraft on along its track so it glides instead of jumping. Capped, so an
  // aircraft whose reports stop does not sail away for ever.
  const double kx = 111.32 * cos(home_lat * 3.14159265358979 / 180.0);
  for (int i = 0; i < count; i++) {
    Aircraft &a = ac[i];
    if (!a.live) continue;
    uint32_t age = t - a.fix_ms;
    if (age > 30000) age = 30000;
    double km = a.on_ground || a.speed_kt < 30 ? 0 : a.speed_kt * 1.852 * age / 3600000.0;
    double tr = a.track_deg * PI_F / 180.0;
    a.lat = a.fix_lat + cos(tr) * km / 110.57;
    a.lon = a.fix_lon + sin(tr) * km / kx;
  }
  const uint32_t period = (uint32_t)(set.sweep_seconds < 1 ? 1 : set.sweep_seconds) * 1000u;
  sweep_deg = (float)(t % period) * 360.0f / (float)period;
  float x, y;
  if (pin_hex[0]) {                                                  // held on one aircraft: no cycling
    selected = -1;
    for (int i = 0; i < count; i++)
      if (strcmp(ac[i].hex, pin_hex) == 0 && project(ac[i], x, y)) { selected = i; break; }
    return;
  }
  bool gone = selected >= 0 && (selected >= count || !project(ac[selected], x, y));   // flew out of view
  if (set.auto_cycle && (selected < 0 || gone || t - last_cycle_ms >= CYCLE_MS)) {
    selected = nextInView(*this, selected, true);
    last_cycle_ms = t;
  } else if (gone) selected = -1;
}

void Radar::toScreen(double lat, double lon, float &x, float &y) const {
  // flat-earth approximation around home; fine at radar ranges
  if (home_lat != kx_for_lat_) { kx_ = (float)(111.32 * cos(home_lat * 3.14159265358979 / 180.0)); kx_for_lat_ = home_lat; }
  float east_km = (float)(lon - home_lon) * kx_;                  // subtract at full precision, then the rest in fast float
  float north_km = (float)(lat - home_lat) * 110.57f;
  float k = RADAR_RADIUS / range_km;
  x = CENTRE + east_km * k;
  y = CENTRE - north_km * k;
}

static inline bool inScope(float x, float y, float margin) {
  float dx = x - CENTRE, dy = y - CENTRE, r = RADAR_RADIUS - margin;
  return dx * dx + dy * dy <= r * r;
}

bool Radar::project(const Aircraft &a, float &x, float &y) const {
  toScreen(a.lat, a.lon, x, y);
  return inScope(x, y, 4);
}

void Radar::shortPress() {
  selected = nextInView(*this, selected, set.auto_cycle);
  last_cycle_ms = now_ms;                       // a press restarts the dwell on the new aircraft
}

void Radar::longPress() {
  const int n = (int)(sizeof RANGES_KM / sizeof RANGES_KM[0]);
  int next = 0;
  for (int i = 0; i < n; i++)
    if (RANGES_KM[i] > range_km + 0.5f) { next = i; break; }      // first range bigger than now, else back to the smallest
  range_km = RANGES_KM[next];
  selected = -1;
}

// Background: rings, axes and the sweep trail, computed per pixel so the rings and the trail are smooth.
// This runs for every pixel of every frame, and the device has no fast square root or division, so it only does the
// expensive sums where they are needed: the square root near a ring, the angle on the half of the scope behind the sweep.
static void drawScope(Canvas &c, const Settings &set, float sweep_deg, const MapImage *map) {
  if (c.record) { c.record->all = true; return; }                  // no attempt to tell what changed: draw it all
  const int bright = set.map_brightness > 100 ? 100 : set.map_brightness;
  const float outer2 = (RADAR_RADIUS + 1.0f) * (RADAR_RADIUS + 1.0f);
  float ring_r[3], ring_lo2[3], ring_hi2[3];
  int rings = 0;
  for (int k = set.rings ? 1 : 3; k <= 3; k++) {                   // with rings off, the outer edge is still drawn
    float rr = RADAR_RADIUS * k / 3.0f;
    ring_r[rings] = rr; ring_lo2[rings] = (rr - 1.0f) * (rr - 1.0f); ring_hi2[rings] = (rr + 1.0f) * (rr + 1.0f);
    rings++;
  }
  const float sweep_rad = sweep_deg * PI_F / 180.0f, sx = sinf(sweep_rad), sy = -cosf(sweep_rad);   // unit vector along the sweep
  const float to_deg = 180.0f / PI_F;

  for (int y = c.y0; y < c.y0 + c.rows; y++) {
    uint16_t *row = c.row(y);
    const uint16_t *map_row = map ? map->px + y * SCREEN_W : nullptr;
    float dy = y - CENTRE;
    for (int x = 0; x < SCREEN_W; x++) {
      float dx = x - CENTRE;
      float r2 = dx * dx + dy * dy;
      if (r2 > outer2) { row[x] = 0; continue; }
      float g = 10.0f;                                             // faint scope glow
      for (int k = 0; k < rings; k++)
        if (r2 > ring_lo2[k] && r2 < ring_hi2[k]) g += (1.0f - fabsf(sqrtf(r2) - ring_r[k])) * 110.0f;
      if (set.rings && (fabsf(dx) < 0.6f || fabsf(dy) < 0.6f)) g += 35.0f;
      if (set.sweep && r2 > 4.0f) {
        float cross = sy * dx - sx * dy;                           // positive on the side the sweep has just left
        if (cross > 0) {
          float behind = fastAtan2(cross, dx * sx + dy * sy) * to_deg;   // degrees since the sweep passed this pixel
          if (behind < TRAIL_DEG) { float t = 1.0f - behind / TRAIL_DEG; g += t * t * 120.0f; }
        }
      }
      if (g > 255.0f) g = 255.0f;
      int r8 = (int)(g * 0.10f), g8 = (int)g, b8 = (int)(g * 0.45f);
      if (map_row) {                                               // scope glow is added on top of the dimmed map
        uint16_t m = map_row[x];
        r8 += ((m >> 11) << 3) * bright / 100; g8 += (((m >> 5) & 63) << 2) * bright / 100; b8 += ((m & 31) << 3) * bright / 100;
      }
      row[x] = rgb(r8 > 255 ? 255 : r8, g8 > 255 ? 255 : g8, b8 > 255 ? 255 : b8);
    }
  }
}

// ---- cached scope ----
static uint32_t scopeKey(const Radar &r, const MapImage *underlay) {
  uint32_t k = 0x9E3779B9u;
  k = k * 31 + (r.set.rings ? 1 : 2);
  k = k * 31 + (underlay ? 1000 + r.set.map_brightness : 7);
  k = k * 31 + (underlay ? underlay->version : 0);
  k = k * 31 + (uint32_t)(uintptr_t)underlay;
  return k ? k : 1;
}

static const uint32_t *trailTable();
void Radar::prepare() {
  sweep_glow = set.sweep_glow / 100.0f;
  trailTable();                                                     // the trail length may have changed
  if (!cache) return;
  if (!cache->bearings_done) {
    for (int y = 0; y < SCREEN_H; y++)
      for (int x = 0; x < SCREEN_W; x++) {
        float b = fastAtan2(x - CENTRE, -(y - CENTRE)) * (32768.0f / PI_F);       // -32768..32768
        cache->bearing[y * SCREEN_W + x] = (uint16_t)(int)(b < 0 ? b + 65536.0f : b);
      }
    cache->bearings_done = true;
  }
  const MapImage *underlay = set.map && map && map->ready ? map : nullptr;
  uint32_t k = scopeKey(*this, underlay);
  if (cache->valid && cache->key == k) return;
  Settings still = set;
  still.sweep = false;
  Canvas whole(cache->bg, 0, SCREEN_H);
  drawScope(whole, still, 0, underlay);
  cache->key = k; cache->valid = true;
}

// What the sweep trail adds to a pixel, by how far behind the sweep it is in 1024ths of a circle. The last part of the
// trail is too faint to change a pixel at all, so the table, and the work, stops where it stops showing.
// The three colours are spread out over 32 bits with a spare bit above each, so one addition does all three and any that
// went over the top can be seen at a glance.
static const uint32_t SPREAD = 0x07E0F81F;
static const int TRAIL_STEPS_MAX = 233;
static int TRAIL_STEPS = TRAIL_STEPS_MAX;
static float TRAIL_SHOWS_DEG = 83.0f;                      // a little over TRAIL_STEPS, as the kept bearings are not exact
static const uint32_t *trailTable() {
  static uint32_t table[TRAIL_STEPS_MAX + 1];         // the last used adds nothing
  static float done_for = -1;
  if (done_for != sweep_glow) {                       // its length: sweep_glow of the full one
    const float g = sweep_glow < 0 ? 0 : sweep_glow > 1 ? 1 : sweep_glow;
    TRAIL_DEG = 100.0f * g;
    TRAIL_STEPS = (int)lroundf(TRAIL_STEPS_MAX * g);
    TRAIL_SHOWS_DEG = g >= 1 ? 83.0f : 83.0f * g + 1.0f;
    for (int i = 0; i <= TRAIL_STEPS_MAX; i++) table[i] = 0;
    for (int i = 0; i < TRAIL_STEPS; i++) {
      float t = 1.0f - i * 360.0f / 1024.0f / TRAIL_DEG;
      uint32_t v = (uint8_t)(t * t * 120.0f);
      table[i] = (v / 80) << 11 | (v / 4) << 21 | v * 9 / 160;        // the scope's green tint
    }
    done_for = sweep_glow;
  }
  return table;
}

// Which columns of row y the sweep trail may touch: the part inside the glass and inside the trail's wedge. The wedge is
// where two straight edges both hold, and along one row each edge is a single cut-off in x.
struct Wedge {
  float b_x, b_y, a_x, a_y;                                // unit vectors along the sweep (b) and the far end of its trail (a)
  explicit Wedge(float sweep_deg) {
    const float b = sweep_deg * PI_F / 180.0f, a = (sweep_deg - TRAIL_SHOWS_DEG) * PI_F / 180.0f;
    b_x = sinf(b); b_y = -cosf(b); a_x = sinf(a); a_y = -cosf(a);
  }
  bool span(int y, int &x0, int &x1) const {
    const float outer2 = (RADAR_RADIUS + 1.0f) * (RADAR_RADIUS + 1.0f);
    float dy = y - CENTRE, half2 = outer2 - dy * dy;
    if (half2 <= 0) return false;
    float half = sqrtf(half2), lo = -half, hi = half;
    for (int e = 0; e < 2; e++) {
      float k = e ? -a_y : b_y, m = e ? -a_x * dy : b_x * dy;      // the edge is k * dx >= m
      if (k > 1e-4f) { float v = m / k; if (v > lo) lo = v; }
      else if (k < -1e-4f) { float v = m / k; if (v < hi) hi = v; }
      else if (m > 0) return false;
    }
    if (lo > hi) return false;
    x0 = (int)(CENTRE + lo) - 1; x1 = (int)(CENTRE + hi) + 2;      // a pixel of slack; the table has the last word
    if (x0 < 0) x0 = 0;
    if (x1 > SCREEN_W - 1) x1 = SCREEN_W - 1;
    return true;
  }
};

static void recordScope(CellPlan &p, const ScopeCache &cache, bool sweep, float sweep_deg) {
  p.touch(0, 0, SCREEN_W - 1, SCREEN_H - 1, mixIn(20, cache.key));
  trailTable();
  if (!sweep || !TRAIL_STEPS) return;
  const Wedge wedge(sweep_deg);
  const uint32_t h = mixFloat(21, sweep_deg);
  for (int top = 0; top < SCREEN_H; top += CELL_H) {
    int lo = SCREEN_W, hi = -1, x0, x1;
    for (int y = top; y < top + CELL_H; y++)
      if (wedge.span(y, x0, x1)) { if (x0 < lo) lo = x0; if (x1 > hi) hi = x1; }
    if (lo <= hi) p.touch(lo, top, hi, top, h);
  }
}

// The trail's sum for one pixel: the three colours spread apart, added at once, and any that went over held at full.
// Black stays black, as it is outside the glass.
HOT static inline uint32_t trailed(uint32_t p, uint32_t add) {
  if (!p) return 0;
  p = ((p | p << 16) & SPREAD) + add;
  if (__builtin_expect(p & 0x08010020u, 0)) {                     // a colour went over the top: hold it at full
    uint32_t over = p & 0x08010020u, g = over & 0x08000000u, rb = over & 0x00010020u;
    p |= (g - (g >> 6)) | (rb - (rb >> 5));
  }
  p &= SPREAD;
  return (p | p >> 16) & 0xFFFF;
}

uint32_t scope_copy_cy = 0, scope_trail_cy = 0, scope_trail_px = 0, plan_layout_cy = 0, plan_work_cy = 0;
bool scope_fuse = true;                                             // /bench?fuse=0: copy first, then add the trail
uint32_t draw_trail_cy = 0, draw_icon_cy = 0, draw_label_cy = 0;

// The fast way to draw the background: copy the kept picture and add the sweep trail with whole-number sums only.
HOT static void drawScopeCached(Canvas &c, const ScopeCache &cache, bool sweep, float sweep_deg) {
  if (c.record) { recordScope(*c.record, cache, sweep, sweep_deg); return; }
  const uint32_t *trail = trailTable();
  const uint16_t sweep16 = (uint16_t)(int)(sweep_deg * (65536.0f / 360.0f));
  const Wedge wedge(sweep_deg);
  for (int y = c.y0; y < c.y0 + c.rows; y++) {
    uint16_t *row = c.row(y);
    const uint16_t *bg = cache.bg + y * SCREEN_W;
    const uint32_t need = c.plan ? c.plan->dirty[y / CELL_H] : (1u << CELLS_X) - 1;
    int x0 = 0, x1 = -1;                                           // the trail's columns: drawn from the kept picture in one go
    const bool trail_row = sweep && TRAIL_STEPS && need && wedge.span(y, x0, x1);
    const bool fuse = trail_row && scope_fuse;
    const uint32_t t0 = CYCLES();
    for (int cx = 0; cx < CELLS_X;) {                              // copy each run of cells that need drawing, less the trail
      if (!(need >> cx & 1)) { cx++; continue; }
      int end = cx + 1;
      while (end < CELLS_X && (need >> end & 1)) end++;
      int a = cx * CELL_W, b = end * CELL_W;                       // columns a..b-1
      if (fuse && x0 < b && x1 >= a) {
        if (x0 > a) memcpy(row + a, bg + a, (size_t)(x0 - a) * sizeof(uint16_t));
        if (x1 + 1 < b) memcpy(row + x1 + 1, bg + x1 + 1, (size_t)(b - x1 - 1) * sizeof(uint16_t));
      } else memcpy(row + a, bg + a, (size_t)(b - a) * sizeof(uint16_t));
      cx = end;
    }
    const uint32_t t1 = CYCLES();
    scope_copy_cy += t1 - t0;
    if (!trail_row) continue;
    const uint16_t *bearing = cache.bearing + y * SCREEN_W;
    scope_trail_px += x1 - x0 + 1;
    for (int x = x0; x <= x1; x++) {                                // no tests: past the trail the table adds nothing
      unsigned behind = (uint16_t)(sweep16 - bearing[x]) >> 6;
      if (behind > (unsigned)TRAIL_STEPS) behind = TRAIL_STEPS;
      row[x] = (uint16_t)trailed(fuse ? bg[x] : row[x], trail[behind]);
    }
    scope_trail_cy += CYCLES() - t1;
  }
}

// ---- silhouettes ----
// Each is a list of triangles in a unit square: nose at (0,-1), x to the right, y towards the tail.
struct Tri { float ax, ay, bx, by, cx, cy; };

static const Tri SHAPE_NARROW[] = {                     // single-aisle airliner: slim body, swept wings
  {0, -1.0f, -0.13f, -0.7f, 0.13f, -0.7f},
  {-0.13f, -0.7f, 0.13f, -0.7f, 0.13f, 0.85f}, {-0.13f, -0.7f, 0.13f, 0.85f, -0.13f, 0.85f},
  {0, -0.35f, -1.0f, 0.3f, 0, 0.12f}, {0, -0.35f, 1.0f, 0.3f, 0, 0.12f},
  {0, 0.55f, -0.42f, 0.98f, 0, 0.9f}, {0, 0.55f, 0.42f, 0.98f, 0, 0.9f},
};
static const Tri SHAPE_WIDE[] = {                       // twin-aisle / heavy: fat body, broad wings, engines
  {0, -1.0f, -0.2f, -0.68f, 0.2f, -0.68f},
  {-0.2f, -0.68f, 0.2f, -0.68f, 0.2f, 0.85f}, {-0.2f, -0.68f, 0.2f, 0.85f, -0.2f, 0.85f},
  {0, -0.45f, -1.0f, 0.38f, 0, 0.2f}, {0, -0.45f, 1.0f, 0.38f, 0, 0.2f},
  {0, 0.5f, -0.5f, 1.0f, 0, 0.9f}, {0, 0.5f, 0.5f, 1.0f, 0, 0.9f},
  {-0.5f, -0.28f, -0.36f, -0.28f, -0.43f, 0.08f}, {0.5f, -0.28f, 0.36f, -0.28f, 0.43f, 0.08f},
};
static const Tri SHAPE_LIGHT[] = {                      // light aircraft: straight high wing, small tail
  {-0.1f, -0.9f, 0.1f, -0.9f, 0.1f, 0.9f}, {-0.1f, -0.9f, 0.1f, 0.9f, -0.1f, 0.9f},
  {-1.0f, -0.42f, 1.0f, -0.42f, 1.0f, -0.12f}, {-1.0f, -0.42f, 1.0f, -0.12f, -1.0f, -0.12f},
  {-0.4f, 0.68f, 0.4f, 0.68f, 0.4f, 0.9f}, {-0.4f, 0.68f, 0.4f, 0.9f, -0.4f, 0.9f},
};
static const Tri SHAPE_MIL[] = {                        // military: delta with a notched tail
  {0, -1.0f, -0.85f, 0.85f, 0, 0.4f}, {0, -1.0f, 0.85f, 0.85f, 0, 0.4f},
};
static const Tri SHAPE_ARROW[] = {                      // plain arrowhead, when the kind is unknown or shapes are off
  {0, -1.0f, -0.62f, 0.62f, 0.62f, 0.62f},
};

// Silhouettes are drawn once into small coverage masks and reused, because filling triangles with soft edges for every
// aircraft on every frame is slow on the device. A mask is kept per shape, size and heading (in 2 degree steps).
static const int ICON = 32;                               // masks are ICON x ICON, centred on the aircraft
static_assert(ICON_BYTES == ICON * ICON, "one byte of coverage per pixel");
struct IconMask { const Tri *tris; uint8_t size, heading; uint32_t used; };   // the coverage itself is in icon_px
static IconMask icon_masks[ICONS_KEPT];
static uint8_t *icon_px = nullptr;
static int icons_kept = 0;
static uint32_t icon_clock = 0;

void keepIconsIn(uint8_t *mem, int icons) {
  icon_px = mem;
  icons_kept = icons < ICONS_KEPT ? icons : ICONS_KEPT;
  memset(icon_masks, 0, sizeof icon_masks);
}

static void fillMask(uint8_t *out, const Tri *t, int n, float size, float track_deg) {
  memset(out, 0, ICON_BYTES);
  const float ang = track_deg * PI_F / 180.0f, co = cosf(ang) * size, si = sinf(ang) * size, mid = ICON / 2;
  static const float off[2] = {0.25f, 0.75f};
  for (int i = 0; i < n; i++) {
    float ax = mid + t[i].ax * co - t[i].ay * si, ay = mid + t[i].ax * si + t[i].ay * co;
    float bx = mid + t[i].bx * co - t[i].by * si, by = mid + t[i].bx * si + t[i].by * co;
    float cx = mid + t[i].cx * co - t[i].cy * si, cy = mid + t[i].cx * si + t[i].cy * co;
    float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (fabsf(area) < 1e-6f) continue;
    float s = area < 0 ? -1.0f : 1.0f;
    int x0 = (int)floorf(fminf(ax, fminf(bx, cx))), x1 = (int)ceilf(fmaxf(ax, fmaxf(bx, cx)));
    int y0 = (int)floorf(fminf(ay, fminf(by, cy))), y1 = (int)ceilf(fmaxf(ay, fmaxf(by, cy)));
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > ICON - 1) x1 = ICON - 1;
    if (y1 > ICON - 1) y1 = ICON - 1;
    for (int y = y0; y <= y1; y++)
      for (int x = x0; x <= x1; x++) {
        int hit = 0;                                      // 2x2 samples per pixel give the soft edge
        for (int j = 0; j < 2; j++)
          for (int k = 0; k < 2; k++) {
            float qx = x + off[k] - 0.5f, qy = y + off[j] - 0.5f;
            if (s * ((bx - ax) * (qy - ay) - (by - ay) * (qx - ax)) >= 0 && s * ((cx - bx) * (qy - by) - (cy - by) * (qx - bx)) >= 0 &&
                s * ((ax - cx) * (qy - cy) - (ay - cy) * (qx - cx)) >= 0) hit++;
          }
        int a = hit * 255 / 4;
        if (a > out[y * ICON + x]) out[y * ICON + x] = (uint8_t)a;   // triangles overlap: keep the most covered
      }
  }
}

HOT static void drawTris(Canvas &c, const Tri *t, int n, float x, float y, float track_deg, float size, Color col) {
  int ix = (int)lroundf(x) - ICON / 2, iy = (int)lroundf(y) - ICON / 2;
  if (iy >= c.y0 + c.rows || iy + ICON <= c.y0) return;   // not in this strip
  uint8_t heading = (uint8_t)(((int)lroundf(track_deg / 2.0f) % 180 + 180) % 180);
  uint32_t sum = mixIn(mixIn(mixIn(22, (uint32_t)(uintptr_t)t), (uint32_t)size << 24 | (uint32_t)heading << 16 | col), (uint32_t)iy << 16 ^ (uint32_t)ix);
  if (c.skip(ix, iy, ix + ICON - 1, iy + ICON - 1, sum)) return;
  if (!icon_px) {                                         // nobody gave us memory for them: keep a few in our own
    static uint8_t own[8 * ICON_BYTES];
    keepIconsIn(own, 8);
  }
  IconMask *m = nullptr, *oldest = &icon_masks[0];
  for (int i = 0; i < icons_kept; i++) {
    IconMask &e = icon_masks[i];
    if (e.tris == t && e.size == (uint8_t)size && e.heading == heading) { m = &e; break; }
    if (e.used < oldest->used) oldest = &e;
  }
  if (!m) {
    m = oldest;
    m->tris = t; m->size = (uint8_t)size; m->heading = heading;
    fillMask(icon_px + (m - icon_masks) * ICON_BYTES, t, n, size, heading * 2.0f);
  }
  m->used = ++icon_clock;
  const uint8_t *px = icon_px + (m - icon_masks) * ICON_BYTES;
  int reach = (int)(size * 1.25f) + 2;                    // no silhouette has a point further out than this
  if (reach > ICON / 2) reach = ICON / 2;
  const int lo = ICON / 2 - reach, hi = ICON / 2 + reach;
  const int my0 = (iy + lo < c.y0) ? (c.y0 - iy) : lo;
  const int my1 = (iy + hi > c.y0 + c.rows) ? (c.y0 + c.rows - iy) : hi;
  const int mx0 = (ix + lo < 0) ? -ix : lo;
  const int mx1 = (ix + hi > SCREEN_W) ? (SCREEN_W - ix) : hi;
  for (int my = my0; my < my1; my++) {
    uint16_t *out = c.row(iy + my) + ix;
    const uint8_t *a = px + my * ICON;
    for (int mx = mx0; mx < mx1; mx++) {
      const int av = a[mx];
      if (!av) continue;
      out[mx] = av >= 255 ? col : mix(out[mx], col, av);
    }
  }
}
#define TRIS(s) s, (int)(sizeof(s) / sizeof(s[0]))

static void drawIcon(Canvas &c, Shape shape, float x, float y, float track_deg, Color col) {
  switch (shape) {
    case Shape::Narrow: drawTris(c, TRIS(SHAPE_NARROW), x, y, track_deg, 10, col); break;
    case Shape::Wide: drawTris(c, TRIS(SHAPE_WIDE), x, y, track_deg, 13, col); break;
    case Shape::Light: drawTris(c, TRIS(SHAPE_LIGHT), x, y, track_deg, 7, col); break;
    case Shape::Military: drawTris(c, TRIS(SHAPE_MIL), x, y, track_deg, 10, col); break;
    case Shape::Heli: {                                 // body, tail boom and a rotor cross
      float a = track_deg * PI_F / 180.0f, sx = sinf(a), sy = -cosf(a);
      c.line(x, y, x - sx * 10, y - sy * 10, col);
      c.disc(x + sx * 1.5f, y + sy * 1.5f, 3.6f, col);
      c.line(x - 8, y - 8, x + 8, y + 8, col); c.line(x - 8, y + 8, x + 8, y - 8, col);
      break;
    }
    default: drawTris(c, TRIS(SHAPE_ARROW), x, y, track_deg, 8, col); break;
  }
}

static void drawTrail(Canvas &c, const Blip &b) {
  float px = b.x, py = b.y;
  const bool check_y = !c.record;
  const float y_lo_lim = (float)(c.y0 - 2), y_hi_lim = (float)(c.y0 + c.rows + 1);
  for (int i = 0; i < b.trail_n; i++) {
    const float tx = b.trail_x[i], ty = b.trail_y[i];
    if (!check_y || !((py < ty ? ty : py) < y_lo_lim || (py < ty ? py : ty) > y_hi_lim))
      c.line(px, py, tx, ty, b.col, 200 - i * 190 / TRAIL_POINTS);   // fades with age
    px = tx; py = ty;
  }
}

// Scale a colour's brightness, 0..1.
static inline Color dim(Color c, float f) {
  return (Color)(((int)((c >> 11) * f) << 11) | ((int)(((c >> 5) & 63) * f) << 5) | (int)((c & 31) * f));
}

// How bright an aircraft is: full as the sweep crosses it, falling away until the sweep comes round again.
static float sweepFade(float x, float y, float sweep_deg) {
  float bearing = fastAtan2(x - CENTRE, -(y - CENTRE)) * 180.0f / PI_F;
  float behind = fmodf(sweep_deg - bearing + 720.0f, 360.0f);
  return 1.0f - 0.7f * behind / 360.0f;
}

// ---- labels and the tag box ----
// What the tag box says about an aircraft: its route line and its small data line, either of which may be empty.
static void tagText(const Settings &set, const Aircraft &a, char *route, size_t rn, char *data, size_t dn) {
  route[0] = 0; data[0] = 0;
  if (set.tag_route && a.origin[0] && a.dest[0]) snprintf(route, rn, "%s>%s", a.origin, a.dest);
  int n = 0;
  if (isEmergencySquawk(a.squawk)) n += snprintf(data + n, dn - n, "%s ", a.squawk);
  if (set.tag_type && a.type[0]) n += snprintf(data + n, dn - n, "%s ", typeShown(set, a.type));
  char part[16];
  if (set.tag_level) { levelText(set, a.alt_ft, part, sizeof part); n += snprintf(data + n, dn - n, "%s ", part); }
  if (set.tag_speed) { speedText(set, a.speed_kt, part, sizeof part); n += snprintf(data + n, dn - n, "%s ", part); }
  if (n) data[n - 1] = 0;                                            // drop the trailing space
}

struct Box { int x0, y0, x1, y1; };                                  // x1 and y1 are one past the last pixel
// Where the alert notice sits (centred, high). The clock position and style come from Settings.
static const int ALERT_Y = 30, ALERT_X0 = 82, ALERT_H = 38;
static inline Color rgb24(uint32_t c) { return rgb((int)((c >> 16) & 0xFF), (int)((c >> 8) & 0xFF), (int)(c & 0xFF)); }
static inline int clockSizeOf(const ClockCfg &ck) { return ck.size < 10 ? 10 : ck.size > 40 ? 40 : (int)ck.size; }
static inline int clampInt(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static Box clockBox(const ClockCfg &ck, bool utc, bool time_12h = false) {
  const int sz = clockSizeOf(ck), cx = clampInt(ck.x, 0, SCREEN_W - 1), cy = clampInt(ck.y, 0, SCREEN_H - 1);
  (void)time_12h;
  const char *sample = utc ? "00:00Z" : "00:00";
  const int w = Canvas::textScaledWidth(sample, sz), h = sz;
  const int pad = ck.style == 0 ? 4 : ck.style == 2 ? 1 : 0;
  return Box{cx - w / 2 - pad, cy, cx + (w + 1) / 2 + pad, cy + h + (ck.style == 0 ? 4 : ck.style == 2 ? 2 : 0)};
}
static void tagMetrics(const Settings &set, const Aircraft &a, const Logo *logo, int &w, int &h, int &text_h, char *route, size_t rn, char *data, size_t dn) {
  tagText(set, a, route, rn, data, dn);
  const int line = lineHeight(2) + 3, small = lineHeight(1) + 3;
  int tw = Canvas::textWidth(a.callsign, 2);
  text_h = line - 3;
  if (route[0]) { int rw = Canvas::textWidth(route, 2); if (rw > tw) tw = rw; text_h += line; }
  if (data[0]) { int dw = Canvas::textWidth(data, 1); if (dw > tw) tw = dw; text_h += small; }
  h = text_h + 10;
  if (logo) {
    w = 1 + LOGO_PANE_W + 1 + 6 + tw + 6 + 1;
    if (h < LOGO_SIZE + 10) h = LOGO_SIZE + 10;
  } else {
    w = tw + 14;
  }
}
static inline int overlap(const Box &a, const Box &b) {
  int w = (a.x1 < b.x1 ? a.x1 : b.x1) - (a.x0 > b.x0 ? a.x0 : b.x0), h = (a.y1 < b.y1 ? a.y1 : b.y1) - (a.y0 > b.y0 ? a.y0 : b.y0);
  return w > 0 && h > 0 ? w * h : 0;
}
static inline bool boxInScope(const Box &b, float margin) {
  const float ax = fabsf(b.x0 - CENTRE), bx = fabsf(b.x1 - CENTRE);
  const float ay = fabsf(b.y0 - CENTRE), by = fabsf(b.y1 - CENTRE);
  const float dx = ax > bx ? ax : bx, dy = ay > by ? ay : by;
  const float r = RADAR_RADIUS - margin;
  return dx * dx + dy * dy <= r * r;
}
static inline uint16_t bandMask(int y0, int y1) {
  int b0 = y0 < 0 ? 0 : y0 / CELL_H;
  int b1 = y1 < 0 ? 0 : y1 / CELL_H;
  if (b0 >= CELLS_Y) return 0;
  if (b1 >= CELLS_Y) b1 = CELLS_Y - 1;
  return (uint16_t)(((2u << b1) - (1u << b0)) & 0xFFFFu);
}

// Decide where the tag box and every label go. Done once per frame, however many strips the frame is drawn in.
//  - Every aircraft's icon is somewhere a label may not sit; so is the tag box, placed first.
//  - Each label then tries six places round its aircraft, starting with where it was last frame so labels stay put
//    while they can, and takes the first that is on the scope and clear. If none is clear it takes the least bad.
void Radar::layoutLabels() const {
  uint32_t key = 2166136261u;
  auto mixin = [&key](uint32_t v) { key = (key ^ v) * 16777619u; };
  mixin(now_ms); mixin((uint32_t)count); mixin((uint32_t)selected); mixin((uint32_t)(range_km * 16)); mixin(set.font);
  mixin((uint32_t)set.units ^ ((uint32_t)set.units_split << 4) ^ ((uint32_t)set.temp_unit << 5) ^ ((uint32_t)set.wind_unit << 6) ^ ((uint32_t)set.dist_unit << 8) ^ ((uint32_t)set.alt_unit << 10) ^ ((uint32_t)set.speed_unit << 12) ^ ((uint32_t)set.label_limit << 14) ^ ((uint32_t)set.time_12h << 22) ^ ((uint32_t)set.logo_bg_style << 23));
  mixin(set.logo_bg_color);
  const ClockCfg &rck = clockFor(set, 0);
  mixin((set.labels ? 1u : 0) | (set.altitude ? 2u : 0) | (set.tag ? 4u : 0) | (set.tag_route ? 8u : 0) | (set.tag_type ? 16u : 0) |
        (set.tag_level ? 32u : 0) | (set.tag_speed ? 64u : 0) | (set.declutter ? 128u : 0) | (set.logos ? 256u : 0) | (set.card ? 512u : 0) |
        (rck.enabled && clock_min >= 0 ? 1024u : 0) | (alert[0] ? 2048u : 0) | (set.type_names ? 4096u : 0) | (set.metric ? 8192u : 0) |
        (set.card_avoid_clock ? 16384u : 0) | ((uint32_t)set.lang << 15) | (set.show_vectors ? 131072u : 0));
  if (rck.enabled && clock_min >= 0) {
    mixin(((uint32_t)rck.size) ^ ((uint32_t)rck.style << 6) ^ ((uint32_t)(uint16_t)rck.x << 8) ^ ((uint32_t)(uint16_t)rck.y << 20));
    mixin(rck.color); mixin(rck.bg_color);
  }
  // the highlighted aircraft's logo may arrive at any moment; when it does the box grows to hold it
  const Logo *logo = set.logos && logos && (set.tag || set.card) && selected >= 0 && selected < count && ac[selected].airline_icao[0] ? logos->logo(ac[selected].airline_icao) : nullptr;
  mixin((uint32_t)(uintptr_t)logo);
  for (int i = 0; i < count; i++) { key = mixBytes(key, &ac[i].lat, sizeof ac[i].lat); key = mixBytes(key, &ac[i].lon, sizeof ac[i].lon); mixin((uint8_t)ac[i].callsign[0]); }
  if (key == layout_key_) return;                                    // same frame: already done
  layout_key_ = key;

  setFont(set.font);
  static Box taken[MAX_AIRCRAFT * 2 + 3];                            // icons and labels, the clock, the notice and the tag box
  static uint16_t taken_band[MAX_AIRCRAFT * 2 + 3];                  // 9-bit row-band mask (1 bit per 40 px strip)
  static float sx[MAX_AIRCRAFT], sy[MAX_AIRCRAFT];
  static int16_t icon_idx[MAX_AIRCRAFT];
  static bool seen[MAX_AIRCRAFT];
  int n_taken = 0;
  auto pushTaken = [&](const Box &b) { taken[n_taken] = b; taken_band[n_taken] = bandMask(b.y0, b.y1); n_taken++; };
  for (int i = 0; i < count; i++) {
    seen[i] = project(ac[i], sx[i], sy[i]);
    if (seen[i]) { icon_idx[i] = (int16_t)n_taken; pushTaken(Box{(int)sx[i] - 12, (int)sy[i] - 12, (int)sx[i] + 13, (int)sy[i] + 13}); }
    else icon_idx[i] = -1;
  }
  if (rck.enabled && clock_min >= 0) pushTaken(clockBox(rck, clock_utc, set.time_12h));
  if (alert[0]) pushTaken(Box{ALERT_X0, ALERT_Y, SCREEN_W - ALERT_X0, ALERT_Y + ALERT_H});

  tag_w_ = 0;
  tag_logo_ = logo;
  if (selected >= 0 && selected < count && seen[selected] && set.tag) {
    const Aircraft &a = ac[selected];
    char route[16], data[48];
    int w = 0, h = 0, text_h = 0;
    tagMetrics(set, a, logo, w, h, text_h, route, sizeof route, data, sizeof data);
    tag_text_h_ = (int16_t)text_h;
    memcpy(tag_route_, route, sizeof route);
    memcpy(tag_data_, data, sizeof data);
    const int x = (int)sx[selected], y = (int)sy[selected], gap = 20, dg = 15;
    const int cand[8][2] = {
      {x + gap, y - h / 2}, {x - gap - w, y - h / 2},
      {x - w / 2, y - gap - h}, {x - w / 2, y + gap},
      {x - dg - w, y - dg - h}, {x + dg, y - dg - h},
      {x - dg - w, y + dg}, {x + dg, y + dg}
    };
    const Box notice{ALERT_X0, ALERT_Y, SCREEN_W - ALERT_X0, ALERT_Y + ALERT_H};
    const bool has_clock = rck.enabled && clock_min >= 0;
    const bool avoid_clk = set.card_avoid_clock && has_clock;
    const Box cbox = has_clock ? clockBox(rck, clock_utc, set.time_12h) : Box{0, 0, 0, 0};
    int bx = 0, by = 0;
    bool placed = false;
    // Pass 1: inside the circle, clear of notice and (when enabled) clear of the clock.
    for (int k = 0; k < 8 && !placed; k++) {
      Box b{cand[k][0], cand[k][1], cand[k][0] + w, cand[k][1] + h};
      if (boxInScope(b, 4) && !(alert[0] && overlap(b, notice)) && !(avoid_clk && overlap(b, cbox))) { bx = cand[k][0]; by = cand[k][1]; placed = true; }
    }
    // Pass 2: if not dodging the clock, accept any candidate inside the circle and clear of notice.
    if (!placed && !avoid_clk) {
      for (int k = 0; k < 8 && !placed; k++) {
        Box b{cand[k][0], cand[k][1], cand[k][0] + w, cand[k][1] + h};
        if (boxInScope(b, 4) && !(alert[0] && overlap(b, notice))) { bx = cand[k][0]; by = cand[k][1]; placed = true; }
      }
      for (int k = 0; k < 8 && !placed; k++) {
        Box b{cand[k][0], cand[k][1], cand[k][0] + w, cand[k][1] + h};
        if (boxInScope(b, 4)) { bx = cand[k][0]; by = cand[k][1]; placed = true; }
      }
    }
    // Pass 3: pull radially inward toward CENTRE (and dodge the clock when requested) keeping all 4 corners inside the circle.
    if (!placed) {
      const Box own_icon{x - 14, y - 14, x + 14, y + 14};
      const float start_cx = (x > CENTRE ? (float)(x - dg - w / 2) : (float)(x + dg + w / 2));
      const float start_cy = (y > CENTRE ? (float)(y - dg - h / 2) : (float)(y + dg + h / 2));
      int fb_icon_x = 0, fb_icon_y = 0; bool have_fb_icon = false;
      int fb_any_x = (int)lroundf(CENTRE - w * 0.5f), fb_any_y = (int)lroundf(CENTRE - h * 0.5f); bool have_fb_any = false;
      for (int s = 0; s <= 100; s++) {
        const float t = (float)s * 0.01f;
        const int cx = (int)lroundf(start_cx + (CENTRE - start_cx) * t);
        const int cy = (int)lroundf(start_cy + (CENTRE - start_cy) * t);
        const int tx = clampInt(cx - w / 2, 4, SCREEN_W - 4 - w);
        const int ty = clampInt(cy - h / 2, 4, SCREEN_H - 4 - h);
        const Box b{tx, ty, tx + w, ty + h};
        if (!boxInScope(b, 4)) continue;
        if (!have_fb_any) { fb_any_x = tx; fb_any_y = ty; have_fb_any = true; }
        if (overlap(b, own_icon)) continue;
        if (!have_fb_icon) { fb_icon_x = tx; fb_icon_y = ty; have_fb_icon = true; }
        if (!(alert[0] && overlap(b, notice)) && !(avoid_clk && overlap(b, cbox))) { bx = tx; by = ty; placed = true; break; }
      }
      // If radial pull still grazed the clock, try the 4 anchor sides around the clock box and take the closest clear one.
      if (!placed && avoid_clk) {
        const int mid_x = (cbox.x0 + cbox.x1) / 2 - w / 2;
        const int mid_y = (cbox.y0 + cbox.y1) / 2 - h / 2;
        const int dodge[4][2] = {{mid_x, cbox.y0 - 4 - h}, {mid_x, cbox.y1 + 4}, {cbox.x0 - 4 - w, mid_y}, {cbox.x1 + 4, mid_y}};
        int best_d2 = 0;
        for (int k = 0; k < 4; k++) {
          const int tx = clampInt(dodge[k][0], 4, SCREEN_W - 4 - w);
          const int ty = clampInt(dodge[k][1], 4, SCREEN_H - 4 - h);
          const Box b{tx, ty, tx + w, ty + h};
          if (!boxInScope(b, 4) || overlap(b, cbox) || overlap(b, own_icon) || (alert[0] && overlap(b, notice))) continue;
          const int dx = tx + w / 2 - x, dy = ty + h / 2 - y, d2 = dx * dx + dy * dy;
          if (!placed || d2 < best_d2) { bx = tx; by = ty; best_d2 = d2; placed = true; }
        }
      }
      // Last resort: any in-circle candidate clearing notice, then clearing own_icon, then any in-circle spot.
      if (!placed && avoid_clk) {
        for (int k = 0; k < 8 && !placed; k++) {
          Box b{cand[k][0], cand[k][1], cand[k][0] + w, cand[k][1] + h};
          if (boxInScope(b, 4) && !(alert[0] && overlap(b, notice))) { bx = cand[k][0]; by = cand[k][1]; placed = true; }
        }
      }
      if (!placed) {
        if (have_fb_icon) { bx = fb_icon_x; by = fb_icon_y; }
        else { bx = fb_any_x; by = fb_any_y; }
      }
    }
    tag_x_ = (int16_t)bx; tag_y_ = (int16_t)by; tag_w_ = (int16_t)w; tag_h_ = (int16_t)h;
    pushTaken(Box{bx - 2, by - 2, bx + w + 2, by + h + 2});
  }

  const int h2 = lineHeight(2), h = h2 + (set.altitude ? 2 + lineHeight(1) : 0);
  for (int i = 0; i < count; i++) {
    const Aircraft &a = ac[i];
    if (!seen[i] || (i == selected && set.tag)) continue;
    const int x = (int)sx[i], y = (int)sy[i], w = Canvas::textWidth(a.callsign, 2);
    // right, left, the four diagonals, then centred below and above (the only places a long label fits at the very
    // top or bottom of the round screen)
    const int cand[8][2] = {{x + 16, y - h2}, {x - 16 - w, y - h2}, {x + 6, y - 15 - h}, {x + 6, y + 15}, {x - 6 - w, y - 15 - h}, {x - 6 - w, y + 15},
                            {x - w / 2, y + 15}, {x - w / 2, y - 15 - h}};
    // Only boxes within reach of all eight places can add to a cost: list those once, not for every place.
    static uint8_t near[MAX_AIRCRAFT * 2 + 3];
    int n_near = 0;
    if (set.declutter) {
      const Box reach{x - 18 - w, y - 17 - h, x + 18 + w, y + 17 + h};
      const uint16_t rmask = bandMask(reach.y0, reach.y1);
      const int own = icon_idx[i];
      for (int q = 0; q < n_taken; q++) {
        if (q == own || !(taken_band[q] & rmask)) continue;
        if (overlap(reach, taken[q])) near[n_near++] = (uint8_t)q;
      }
    }
    int best = -1, best_cost = 0;
    for (int t = 0; t < 9; t++) {
      int k = t == 0 ? (a.label_slot < 8 ? a.label_slot : 0) : t - 1;   // first where it was, then each in turn
      if (t > 0 && k == a.label_slot) continue;
      Box b{cand[k][0] - 1, cand[k][1] - 1, cand[k][0] + w + 1, cand[k][1] + h + 1};
      int cost = boxInScope(b, 4) ? 0 : 1000000;                     // off the glass is worse than any overlap
      for (int q = 0; q < n_near && !(best >= 0 && cost >= best_cost); q++) cost += overlap(b, taken[near[q]]);   // stop once it cannot win
      if (best < 0 || cost < best_cost) { best = k; best_cost = cost; }
      if (cost == 0) break;
      if (!set.declutter && t >= 2 && best_cost < 1000000) break;    // without tidying: right, else left, unless neither is on the glass
    }
    a.label_slot = (uint8_t)best; a.label_x = (int16_t)cand[best][0]; a.label_y = (int16_t)cand[best][1];
    if (set.labels) pushTaken(Box{a.label_x, a.label_y, a.label_x + w, a.label_y + h});
  }
}

// Small box beside the highlighted aircraft: callsign, then whichever extra lines the settings ask for.
static void drawLogo(Canvas &c, const Logo &l, int x, int y) {
  uint32_t h = 0;
  if (c.record) {
    const uint32_t lh = l.hash ? l.hash : mixBytes(mixBytes(23, l.px, sizeof l.px), l.alpha, sizeof l.alpha);
    h = mixIn(mixIn(mixIn(23, (uint32_t)x), (uint32_t)y), lh);
  }
  if (c.skip(x, y, x + LOGO_SIZE - 1, y + LOGO_SIZE - 1, h)) return;
  const int ly0 = y < c.y0 ? c.y0 - y : 0;
  const int ly1 = y + LOGO_SIZE > c.y0 + c.rows ? c.y0 + c.rows - y : LOGO_SIZE;
  const int lx0 = x < 0 ? -x : 0;
  const int lx1 = x + LOGO_SIZE > SCREEN_W ? SCREEN_W - x : LOGO_SIZE;
  for (int ly = ly0; ly < ly1; ly++) {
    uint16_t *out = c.row(y + ly) + x;
    const uint16_t *px = l.px + ly * LOGO_SIZE;
    const uint8_t *a = l.alpha + ly * LOGO_SIZE;
    for (int lx = lx0; lx < lx1; lx++) {
      const int av = a[lx];
      if (!av) continue;
      out[lx] = av >= 255 ? px[lx] : mix(out[lx], px[lx], av);
    }
  }
}

static void drawRoundedBorder(Canvas &c, int x, int y, int w, int h, Color edge, int alpha = 255) {
  if (w < 3 || h < 3) return;
  c.blendRect(x + 1, y, w - 2, 1, edge, alpha);
  c.blendRect(x + 1, y + h - 1, w - 2, 1, edge, alpha);
  c.blendRect(x, y + 1, 1, h - 2, edge, alpha);
  c.blendRect(x + w - 1, y + 1, 1, h - 2, edge, alpha);
}

static void drawLogoBadge(Canvas &c, const Settings &set, const Logo &l, int x, int y, int pad) {
  if (set.logo_bg_style == 0) {
    const int bw = LOGO_SIZE + pad * 2;
    const Color bg = rgb24(set.logo_bg_color);
    c.blendRect(x + 1, y + 1, bw - 2, bw - 2, bg, 255);
    drawRoundedBorder(c, x, y, bw, bw, dim(bg, 0.72f), 255);
  }
  drawLogo(c, l, x + pad, y + pad);
}

static void drawTag(Canvas &c, const Settings &set, const Aircraft &a, int bx, int by, int w, int h, int text_h, const char *route, const char *data, const Logo *logo) {
  const int line = lineHeight(2) + 3;
  drawRoundedBorder(c, bx, by, w, h, COL_SEL, 255);
  int tx = bx + 7;
  const int ty_start = by + (h - text_h) / 2;
  if (logo) {
    if (set.logo_bg_style == 0) {
      c.blendRect(bx + 1, by + 1, LOGO_PANE_W, h - 2, rgb24(set.logo_bg_color), 255);
      c.blendRect(bx + 1 + LOGO_PANE_W, by + 1, 1, h - 2, COL_SEL, 210);
      c.blendRect(bx + 2 + LOGO_PANE_W, by + 1, w - 3 - LOGO_PANE_W, h - 2, COL_CARD, 232);
    } else {
      c.blendRect(bx + 1, by + 1, w - 2, h - 2, COL_CARD, 232);
      c.blendRect(bx + 1 + LOGO_PANE_W, by + 3, 1, h - 6, COL_RING, 160);
    }
    drawLogo(c, *logo, bx + 1 + (LOGO_PANE_W - LOGO_SIZE) / 2, by + (h - LOGO_SIZE) / 2);
    tx = bx + 2 + LOGO_PANE_W + 6;
  } else {
    c.blendRect(bx + 1, by + 1, w - 2, h - 2, COL_CARD, 232);
  }
  int ty = ty_start;
  c.text(tx, ty, a.callsign, 2, COL_SEL); ty += line;
  if (route[0]) { c.text(tx, ty, route, 2, COL_ROUTE); ty += line; }
  if (data[0]) c.text(tx, ty, data, 1, COL_LABEL);
}

// Everything about an aircraft that is the same for every strip of a frame. The labels must have been placed.
void Radar::workOut(const Aircraft &a, bool sel, Blip &b) const {
  b.shown = project(a, b.x, b.y);
  if (!b.shown) return;
  const bool emerg = isEmergencySquawk(a.squawk);                    // in distress: red, never faded, with a pulsing ring
  b.col = emerg ? COL_EMERG : sel ? COL_SEL : a.shape == Shape::Military ? COL_MIL : COL_BLIP;
  b.label = COL_LABEL; b.level = COL_TEXT_DIM;
  if (set.fade && set.sweep && !sel && !emerg) {                     // the highlighted aircraft always stays bright
    const float f = sweepFade(b.x, b.y, sweep_deg);
    b.col = dim(b.col, f); b.label = dim(b.label, f); b.level = dim(b.level, f);
  }
  const int x = (int)b.x, y = (int)b.y;
  int x0 = x, y0 = y, x1 = x, y1 = y;
  auto hold = [&](int ax, int ay, int bx, int by) {
    if (ax < x0) x0 = ax;
    if (ay < y0) y0 = ay;
    if (bx > x1) x1 = bx;
    if (by > y1) y1 = by;
  };
  b.trail_n = 0;
  // Trail points are floats: take home off as a float and then the small rest, with no double maths (slow here) per point.
  const float hla = (float)home_lat, hlo = (float)home_lon, rla = (float)(home_lat - hla), rlo = (float)(home_lon - hlo);
  const float k = RADAR_RADIUS / range_km;
  for (int i = 0; set.trails && i < a.trail_len; i++) {
    const float tx = CENTRE + ((a.trail_lon[i] - hlo) - rlo) * kx_ * k, ty = CENTRE - ((a.trail_lat[i] - hla) - rla) * 110.57f * k;
    if (!inScope(tx, ty, 2)) break;
    b.trail_x[b.trail_n] = tx; b.trail_y[b.trail_n++] = ty;
    hold((int)tx, (int)ty, (int)tx, (int)ty);
  }
  b.tx0 = (int16_t)(x0 - 4); b.ty0 = (int16_t)(y0 - 4); b.tx1 = (int16_t)(x1 + 5); b.ty1 = (int16_t)(y1 + 5);   // room for soft edges
  b.label_w = (uint16_t)Canvas::textWidth(a.callsign, 2);
  x0 = x - 32; y0 = y - 32; x1 = x + 33; y1 = y + 33;                // the widest thing round an aircraft is the distress ring
  if (sel && set.tag && tag_w_ > 0) hold(tag_x_, tag_y_, tag_x_ + tag_w_, tag_y_ + tag_h_);
  else if (set.labels || sel) {                                      // a letter may lean out a little
    const int w = b.label_w, w2 = set.altitude ? 80 : 0;
    hold(a.label_x - 8, a.label_y - 2, a.label_x + (w > w2 ? w : w2) + 8, a.label_y + lineHeight(2) + 2 + lineHeight(1) + 2);
  }
  b.x0 = (int16_t)x0; b.y0 = (int16_t)y0; b.x1 = (int16_t)x1; b.y1 = (int16_t)y1;
}

// As snprintf "%03d" (checked against it), without its cost: it ran for every strip an aircraft is in.
static void fmt03(char *out, int v) {
  char tmp[12];
  unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
  int n = 0;
  do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
  if (v < 0) *out++ = '-';
  for (int w = n + (v < 0); w < 3; w++) *out++ = '0';
  while (n) *out++ = tmp[--n];
  *out = 0;
}

HOT static void drawAircraft(Canvas &c, const Radar &r, const Aircraft &a, const Blip &b, bool sel, const int16_t *tag, int tag_text_h, const char *tag_route, const char *tag_data, const Logo *logo, bool allow_label = true) {
  // Drawing only what changed: pass over an aircraft that has nothing in the cells this strip needs.
  uint32_t t = CYCLES();                                             // speed test: where strip time goes
  auto lap = [&](uint32_t &acc) { const uint32_t n = CYCLES(); if (!c.record) acc += n - t; t = n; };
  if (b.trail_n && !(c.plan && (b.ty1 < c.y0 || b.ty0 >= c.y0 + c.rows || c.skip(b.tx0, b.ty0, b.tx1, b.ty1, 0)))) drawTrail(c, b);
  lap(draw_trail_cy);
  if (b.y1 < c.y0 || b.y0 >= c.y0 + c.rows || (c.plan && c.skip(b.x0, b.y0, b.x1, b.y1, 0))) return;
  const Settings &set = r.set;
  const bool emerg = isEmergencySquawk(a.squawk);
  const float x = b.x, y = b.y;
  const Color col = b.col, label = b.label, level = b.level;
  if (set.show_vectors && !a.on_ground && a.speed_kt >= 30.0f) {
    const float vlen = fminf(28.0f, fmaxf(8.0f, a.speed_kt * 0.04f));
    const float a_rad = a.track_deg * PI_F / 180.0f;
    c.line(x, y, x + sinf(a_rad) * vlen, y - cosf(a_rad) * vlen, col, 150);
  }
  drawIcon(c, set.shapes ? a.shape : Shape::Unknown, x, y, a.track_deg, col);
  if (sel) c.ring(x, y, 17, COL_SEL);
  if (emerg) c.ring(x, y, 20.0f + (float)(r.now_ms % 1000) * 0.008f, COL_EMERG);
  lap(draw_icon_cy);
  struct Lap { decltype(lap) &f; ~Lap() { f(draw_label_cy); } } label_lap{lap};   // the rest, whichever way it returns
  if (sel && set.tag && tag[2] > 0) {
    const float x1 = (float)(tag[0] + tag[2]), y1 = (float)(tag[1] + tag[3]);
    const float lx = x < tag[0] ? (float)tag[0] : x > x1 ? x1 : x;
    const float ly = y < tag[1] ? (float)tag[1] : y > y1 ? y1 : y;
    const float dx = lx - x, dy = ly - y, dist = sqrtf(dx * dx + dy * dy);
    if (dist > 28.0f) c.line(x + dx * (17.0f / dist), y + dy * (17.0f / dist), lx, ly, COL_SEL, 80);
    drawTag(c, set, a, tag[0], tag[1], tag[2], tag[3], tag_text_h, tag_route, tag_data, logo);
    return;
  }
  if ((!set.labels || !allow_label) && !sel) return;
  if (!sel && set.label_limit == 1) return;
  const int h2 = lineHeight(2);
  if (a.label_slot >= 2) {                                           // moved away from its aircraft: a short tick ties them together
    float x1 = a.label_x + b.label_w, y1 = a.label_y + h2 + (set.altitude ? 2 + lineHeight(1) : 0);
    float lx = x < a.label_x ? a.label_x : x > x1 ? x1 : x, ly = y < a.label_y ? a.label_y : y > y1 ? y1 : y;   // nearest point of the label
    c.line(x, y, lx, ly, label, 110);
  }
  c.text(a.label_x, a.label_y, a.callsign, 2, sel ? COL_SEL : label);
  if (set.altitude) {
    char fl[12];                                                     // room for any int, however odd the data
    AltUnit au = effAltUnit(set);
    if (au == AltUnit::M) snprintf(fl, sizeof fl, "%dm", altitudeMeters(a.alt_ft));
    else if (au == AltUnit::Ft && !set.metric && set.units_split) snprintf(fl, sizeof fl, "%dft", a.alt_ft);
    else fmt03(fl, a.alt_ft / 100);
    c.text(a.label_x, a.label_y + h2 + 2, emerg ? a.squawk : fl, 1, emerg ? COL_EMERG : level);
  }
}

static bool cardVisibleNow(const Settings &set, uint32_t now_ms) {
  if (set.card) return true;
  if (!set.card_auto) return false;
  const uint32_t show_ms = (uint32_t)(set.card_seconds < 5 ? 5 : set.card_seconds > 30 ? 30 : set.card_seconds) * 1000UL;
  const uint32_t pause_ms = (uint32_t)(set.card_pause_s < 10 ? 10 : set.card_pause_s > 300 ? 300 : set.card_pause_s) * 1000UL;
  const uint32_t period = show_ms + pause_ms;
  return period > 0 && (now_ms % period) < show_ms;
}

static void cardFieldText(const Radar &r, const Aircraft &a, char code, char *out, size_t n) {
  const Settings &set = r.set;
  switch (code) {
    case '1': snprintf(out, n, "%s", a.callsign[0] ? a.callsign : a.hex); break;
    case '2': snprintf(out, n, "%s", a.reg[0] ? a.reg : "--"); break;
    case '3': snprintf(out, n, "%s", a.type[0] ? typeShown(set, a.type) : "--"); break;
    case '4': levelText(set, a.alt_ft, out, n); break;
    case '5': speedText(set, a.speed_kt, out, n); break;
    case '6': snprintf(out, n, "%s", a.squawk[0] ? a.squawk : "--"); break;
    case '7': snprintf(out, n, "%03d\xF8", (int)a.track_deg); break;
    case '8': {
      float km = (float)distanceKm(r.home_lat, r.home_lon, a.lat, a.lon);
      if (useMiles(set)) snprintf(out, n, "%.1fmi", (double)milesOf(km));
      else if (useNm(set)) snprintf(out, n, "%.1fnm", (double)nmOf(km));
      else snprintf(out, n, "%.1fkm", (double)km);
      break;
    }
    case '9': snprintf(out, n, "%s", a.hex); break;
    default: out[0] = 0; break;
  }
}

// The card takes the half of the screen the selected aircraft is not in, so it never hides its own aircraft.
// Honours compact_card, card_opacity, and card_fields (capped at 6 fields so the screen never gets cluttered).
static void drawCard(Canvas &c, const Radar &r, const Aircraft &a, bool at_top, const Logo *logo) {
  const Settings &set = r.set;
  const int card_h = set.compact_card ? 120 : 152;
  const int top = at_top ? 0 : SCREEN_H - card_h, bottom = at_top ? card_h : SCREEN_H;
  const int y = at_top ? (set.compact_card ? 20 : 34) : top + (set.compact_card ? 7 : 9);
  const int alpha = clampInt((int)set.card_opacity, 30, 100) * 255 / 100;
  c.blendRect(0, top, SCREEN_W, bottom - top, COL_CARD, alpha);
  c.blendRect(30, at_top ? bottom - 1 : top, SCREEN_W - 60, 1, COL_RING, 255);
  char line[64];
  const char *priv = set.lang == Lang::PtBr ? "Privado / desconhecido" : set.lang == Lang::Es ? "Privado / desconocido" : "Private / unknown";
  const char *noroute = set.lang == Lang::PtBr ? "sem rota" : set.lang == Lang::Es ? "sin ruta" : "no route";
  c.textCentred(180, y, a.airline[0] ? a.airline : priv, set.compact_card ? 1 : 2, COL_SEL);
  if (a.origin[0] && a.dest[0]) snprintf(line, sizeof line, "%s > %s", a.origin, a.dest);
  else snprintf(line, sizeof line, "%s", noroute);
  const int route_sz = set.compact_card ? 2 : 3;
  const int medium = lineHeight(set.compact_card ? 1 : 2) + (set.compact_card ? 4 : 7);
  const int large = lineHeight(route_sz) + (set.compact_card ? 5 : 8);
  if (logo && !set.compact_card) {                                   // the logo sits in a soft-light badge beside the route, the pair centred
    const int badge = LOGO_SIZE + 4;
    const int w = Canvas::textWidth(line, route_sz), x0 = 180 - (badge + 10 + w) / 2;
    drawLogoBadge(c, set, *logo, x0, y + medium + lineHeight(route_sz) / 2 - badge / 2, 2);
    c.text(x0 + badge + 10, y + medium, line, route_sz, COL_ROUTE);
  } else c.textCentred(180, y + medium, line, route_sz, COL_ROUTE);
  // Render chosen fields cleanly in up to 2 concise lines (max 6 items).
  const char *fields = set.card_fields[0] ? set.card_fields : "1347";
  char row1[64] = "", row2[64] = "", part[24];
  int k1 = 0, k2 = 0, cnt = 0;
  for (const char *p = fields; *p && cnt < 6; p++) {
    cardFieldText(r, a, *p, part, sizeof part);
    if (!part[0]) continue;
    if (cnt < 3) k1 += snprintf(row1 + k1, sizeof row1 - k1, "%s%s", k1 ? "  " : "", part);
    else k2 += snprintf(row2 + k2, sizeof row2 - k2, "%s%s", k2 ? "  " : "", part);
    cnt++;
  }
  const int fsz = set.compact_card ? 1 : 2;
  const int fstep = lineHeight(fsz) + (set.compact_card ? 4 : 7);
  if (row1[0]) c.textCentred(180, y + medium + large, row1, fsz, COL_LABEL);
  if (row2[0]) c.textCentred(180, y + medium + large + fstep, row2, fsz, COL_LABEL);
}

static bool ensureClockCache(ClockCache &cc, const char *hm, uint8_t font, int sz, bool outline) {
  if (cc.valid && cc.font == font && cc.size == (uint8_t)sz && cc.outline == outline && strcmp(cc.text, hm) == 0)
    return true;
  int ox = 0, oy = 0, w = 0, h = 0;
  if (!rasterizeTextScaledAlpha(hm, sz, cc.fg, CLOCK_CACHE_W, CLOCK_CACHE_H, ox, oy, w, h, outline ? 1 : 0)) {
    cc.valid = false;
    return false;
  }
  if (outline) {
    for (int y = 0; y < h; y++) {
      uint8_t *bdst = cc.bg + y * w;
      for (int x = 0; x < w; x++) {
        uint8_t m = 0;
        for (int dy = -1; dy <= 1; dy++) {
          const int sy = y + dy;
          if (sy < 0 || sy >= h) continue;
          const uint8_t *frow = cc.fg + sy * w;
          for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int sx = x + dx;
            if (sx < 0 || sx >= w) continue;
            if (frow[sx] > m) m = frow[sx];
          }
        }
        bdst[x] = m ? (uint8_t)div255((int)m * CLOCK_OUTLINE_ALPHA) : 0;
      }
    }
  }
  cc.valid = true;
  cc.font = font;
  cc.size = (uint8_t)sz;
  cc.outline = outline;
  size_t len = strlen(hm);
  if (len >= sizeof cc.text) len = sizeof cc.text - 1;
  memcpy(cc.text, hm, len);
  cc.text[len] = 0;
  cc.ox = (int16_t)ox;
  cc.oy = (int16_t)oy;
  cc.tw = (int16_t)Canvas::textScaledWidth(hm, sz);
  cc.w = (uint16_t)w;
  cc.h = (uint16_t)h;
  return true;
}

static void drawClock(Canvas &c, const Radar &r) {
  const ClockCfg &ck = clockFor(r.set, r.page);
  if (!ck.enabled || r.clock_min < 0) return;
  setFont(r.set.font);
  char hm[32];                                                       // room for any int, however odd the clock
  formatClockTime(hm, sizeof hm, r.clock_min, r.clock_utc, r.set.time_12h);
  const int sz = clockSizeOf(ck);
  const int cx = clampInt(ck.x, 0, SCREEN_W - 1), cy = clampInt(ck.y, 0, SCREEN_H - 1);
  const Color fg = rgb24(ck.color), bg = rgb24(ck.bg_color);
  const bool outline = (ck.style == 2);
  if (r.cache && ensureClockCache(r.cache->clock, hm, r.set.font, sz, outline)) {
    const ClockCache &cc = r.cache->clock;
    if (ck.style == 0) c.blendRect(cx - cc.tw / 2 - 4, cy, cc.tw + 8, sz + 4, bg, 200);
    const int x0 = cx - cc.tw / 2 + cc.ox;
    const int y0 = cy + 2 + cc.oy;
    const int w = cc.w, h = cc.h;
    uint32_t sum = 0;
    if (c.record) {
      sum = mixIn(mixIn(mixIn(mixIn(15, fg), outline ? bg : 0u), (uint32_t)x0), (uint32_t)y0);
      sum = mixIn(sum, (uint32_t)((sz << 16) | (r.set.font << 8) | ck.style));
      sum = mixBytes(sum, hm, strlen(hm));
    }
    if (c.skip(x0, y0, x0 + w - 1, y0 + h - 1, sum)) return;
    if (y0 + h <= c.y0 || y0 >= c.y0 + c.rows || x0 + w <= 0 || x0 >= SCREEN_W) return;
    const int ly0 = y0 < c.y0 ? c.y0 - y0 : 0;
    const int ly1 = y0 + h > c.y0 + c.rows ? c.y0 + c.rows - y0 : h;
    const int lx0 = x0 < 0 ? -x0 : 0;
    const int lx1 = x0 + w > SCREEN_W ? SCREEN_W - x0 : w;
    if (outline) {
      for (int ly = ly0; ly < ly1; ly++) {
        uint16_t *out = c.row(y0 + ly) + x0;
        const uint8_t *fa_row = cc.fg + ly * w;
        const uint8_t *ba_row = cc.bg + ly * w;
        for (int lx = lx0; lx < lx1; lx++) {
          const int ba = ba_row[lx];
          const int fa = fa_row[lx];
          if (!ba && !fa) continue;
          Color p = out[lx];
          if (ba) p = mix(p, bg, ba);
          if (fa) p = fa >= 255 ? fg : mix(p, fg, fa);
          out[lx] = p;
        }
      }
    } else {
      for (int ly = ly0; ly < ly1; ly++) {
        uint16_t *out = c.row(y0 + ly) + x0;
        const uint8_t *fa_row = cc.fg + ly * w;
        for (int lx = lx0; lx < lx1; lx++) {
          const int fa = fa_row[lx];
          if (!fa) continue;
          out[lx] = fa >= 255 ? fg : mix(out[lx], fg, fa);
        }
      }
    }
    return;
  }
  const int w = Canvas::textScaledWidth(hm, sz), h = sz;
  if (ck.style == 0) {
    c.blendRect(cx - w / 2 - 4, cy, w + 8, h + 4, bg, 200);
    c.textScaledCentred(cx, cy + 2, hm, sz, fg);
  } else if (outline) {
    static const int8_t OFF[8][2] = {{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1}};
    for (int i = 0; i < 8; i++) c.textScaledCentred(cx + OFF[i][0], cy + 2 + OFF[i][1], hm, sz, bg);
    c.textScaledCentred(cx, cy + 2, hm, sz, fg);
  } else {
    c.textScaledCentred(cx, cy + 2, hm, sz, fg);
  }
}

static void drawQrOverlay(Canvas &c, const Radar &r) {
  if (!r.qr_url[0]) return;
  QrCode qr;
  if (!encodeQr(r.qr_url, qr)) return;
  const int quiet = 2, scale = qr.size <= 25 ? 5 : 4;
  const int box = (qr.size + quiet * 2) * scale;
  const int x0 = (SCREEN_W - box) / 2, y0 = (SCREEN_H - box) / 2 - 14;
  c.blendRect(0, 0, SCREEN_W, SCREEN_H, rgb(0, 0, 0), 215);
  c.blendRect(x0, y0, box, box, rgb(255, 255, 255), 255);
  const Color blk = rgb(0, 0, 0);
  for (int y = 0; y < qr.size; y++)
    for (int x = 0; x < qr.size; x++)
      if (qr.at(x, y)) c.rect(x0 + (x + quiet) * scale, y0 + (y + quiet) * scale, scale, scale, blk);
  c.textCentred(180, y0 + box + 12, r.qr_url, 1, COL_SWEEP);
}

// The notice at the top, on top of everything: an emergency flashes red, a visitor is steady amber.
static void drawNotice(Canvas &c, const Radar &r) {
  if (!r.alert[0]) return;
  const bool visitor = r.alert_style == 1, lit = visitor || r.now_ms % 1000 < 500;
  const Color fill = visitor ? rgb(70, 45, 0) : lit ? rgb(150, 0, 0) : rgb(60, 0, 0), edge = visitor ? COL_BLIP : COL_EMERG;
  c.blendRect(ALERT_X0, ALERT_Y, SCREEN_W - 2 * ALERT_X0, ALERT_H, fill, 235);
  c.blendRect(ALERT_X0, ALERT_Y, SCREEN_W - 2 * ALERT_X0, 1, edge, 255); c.blendRect(ALERT_X0, ALERT_Y + ALERT_H - 1, SCREEN_W - 2 * ALERT_X0, 1, edge, 255);
  c.textCentred(180, ALERT_Y + 4, r.alert, 2, rgb(255, 255, 255));
  c.textCentred(180, ALERT_Y + 6 + lineHeight(2), r.alert2, 1, visitor ? rgb(255, 225, 170) : rgb(255, 200, 190));
}

HOT void Radar::draw(Canvas &c) const {
  setFont(set.font);
  if (page != 0 && pages) {                                          // one of the other pages: see pages.cpp
    drawPage(c, *this, *pages);
    drawClock(c, *this);
    drawNotice(c, *this);
    drawQrOverlay(c, *this);
    return;
  }
  const MapImage *underlay = set.map && map && map->ready ? map : nullptr;
  if (cache && cache->valid && cache->key == scopeKey(*this, underlay)) drawScopeCached(c, *cache, set.sweep, sweep_deg);
  else drawScope(c, set, sweep_deg, underlay);
  if (underlay && map_credit[0] && set.credit_opacity > 0) {
    const int op = clampInt((int)set.credit_opacity, 0, 100);
    const int tw = Canvas::textWidth(map_credit, 1);
    const int th = lineHeight(1);
    const int cy = 326;
    c.blendRect(180 - tw / 2 - 4, cy - 2, tw + 8, th + 3, rgb(0, 0, 0), 140 * op / 100);
    const int cv = 235 * op / 100;
    c.textCentred(180, cy, map_credit, 1, rgb(cv, cv, cv));
  }

  if (set.sweep) {
    float t = sweep_deg * PI_F / 180.0f;
    c.line(CENTRE, CENTRE, CENTRE + sinf(t) * RADAR_RADIUS, CENTRE - cosf(t) * RADAR_RADIUS, COL_SWEEP);
  }
  if (set.hud_opacity > 0) {
    char label[20];
    if (useMiles(set)) snprintf(label, sizeof label, "%d mi", distanceMiles(range_km));
    else if (useNm(set)) snprintf(label, sizeof label, "%d nm", distanceNm(range_km));
    else snprintf(label, sizeof label, "%d km", (int)range_km);
    const Color hcol = dim(COL_TEXT_DIM, clampInt((int)set.hud_opacity, 0, 100) / 100.0f);
    c.text((int)CENTRE + 5, (int)(CENTRE - RADAR_RADIUS) + 6, label, 1, hcol);
    c.text((int)CENTRE - 11, (int)(CENTRE - RADAR_RADIUS) + 6, "N", 1, hcol);
  }

  // A strip drawn to a plan comes after a first pass over the very same frame, which has worked all this out already.
  const bool worked_out = c.plan && cache;
  if (!worked_out) { const uint32_t t = CYCLES(); layoutLabels(); plan_layout_cy += CYCLES() - t; }
  Blip own;                                                          // without the cache there is nowhere to keep them
  auto blip = [&](int i) -> const Blip & {
    Blip &b = cache ? cache->blips[i] : own;
    if (!worked_out) { const uint32_t t = CYCLES(); workOut(ac[i], i == selected, b); plan_work_cy += CYCLES() - t; }
    return b;
  };
  const int16_t tag[4] = {tag_x_, tag_y_, tag_w_, tag_h_};
  int labels_drawn = 0;
  for (int i = 0; i < count; i++) {
    if (i == selected) continue;
    const Blip &b = blip(i);
    if (!b.shown) continue;
    const bool allow_lbl = !(set.label_limit > 1 && labels_drawn >= (int)set.label_limit);
    drawAircraft(c, *this, ac[i], b, false, tag, tag_text_h_, tag_route_, tag_data_, nullptr, allow_lbl);
    if (allow_lbl && set.labels && set.label_limit != 1) labels_drawn++;
  }
  c.disc(CENTRE, CENTRE, 2.5f, COL_SWEEP);
  drawClock(c, *this);
  if (selected >= 0 && selected < count) {
    const Blip &b = blip(selected);
    if (b.shown) {
      if (cardVisibleNow(set, now_ms)) {
        const int card_h = set.compact_card ? 120 : 152;
        bool at_top = b.y > CENTRE;
        const ClockCfg &rck = clockFor(set, 0);
        if (set.card_avoid_clock && rck.enabled && clock_min >= 0) {
          const Box cb = clockBox(rck, clock_utc, set.time_12h);
          const Box top_card{0, 0, SCREEN_W, card_h}, bot_card{0, SCREEN_H - card_h, SCREEN_W, SCREEN_H};
          if (at_top && overlap(top_card, cb) && !overlap(bot_card, cb)) at_top = false;
          else if (!at_top && overlap(bot_card, cb) && !overlap(top_card, cb)) at_top = true;
        }
        drawCard(c, *this, ac[selected], at_top, tag_logo_);
      }
      drawAircraft(c, *this, ac[selected], b, true, tag, tag_text_h_, tag_route_, tag_data_, tag_logo_);
    }
  }
  drawNotice(c, *this);
  drawQrOverlay(c, *this);
}

// ---- demo traffic (all names made up) ----
// Each flight flies straight, optionally makes one turn of a given radius, then flies straight again.
struct DemoFlight {
  const char *callsign, *airline, *type, *origin, *dest; Shape shape;
  float start_e_km, start_n_km, track, speed_kt; int alt_ft;
  float turn_at_km, turn_deg, turn_radius_km;        // turn_deg > 0 is a right turn; 0 means no turn
};
static const DemoFlight DEMO[] = {
  {"RDR4077", "Radar Air",          "B77W", "LHR", "JFK", Shape::Wide,     30, -18, 285, 470, 34000, 26, 85, 7},
  {"HWK12",   "Hawkeye Airways",    "A320", "EDI", "LGW", Shape::Narrow,   -8, 34, 170, 410, 28000, 30, -60, 9},
  {"KLG5",    "Klinger Regional",   "E190", "AMS", "BRS", Shape::Narrow,   36, 10, 260, 380, 22000, 0, 0, 0},
  {"MSH432",  "Mash Pacific",       "A359", "SIN", "LHR", Shape::Wide,     -30, -26, 40, 300, 9000, 0, 0, 0},
  {"POTTR1",  "",                   "A400", "",    "",    Shape::Military, 12, -32, 350, 280, 14000, 20, 180, 5},
  {"TPR7",    "",                   "C172", "",    "",    Shape::Light,    -14, 6, 95, 105, 2400, 0, 0, 0},
  {"CHOPR1",  "Swamp Air Medical",  "EC35", "",    "",    Shape::Heli,     -24, 20, 135, 120, 1200, 8, 1080, 3},
};

// Position (km east/north of home) and track after flying s km along the flight's path.
static void demoAt(const DemoFlight &d, float s, float &e, float &n, float &track) {
  float t = d.track * PI_F / 180.0f;
  float pre = (d.turn_deg == 0 || s < d.turn_at_km) ? s : d.turn_at_km;
  e = d.start_e_km + sinf(t) * pre; n = d.start_n_km + cosf(t) * pre; track = d.track;
  if (pre == s) return;
  float sign = d.turn_deg > 0 ? 1.0f : -1.0f, total = fabsf(d.turn_deg) * PI_F / 180.0f, R = d.turn_radius_km;
  float along = s - d.turn_at_km, phi = along / R;                // angle turned so far
  if (phi > total) phi = total;
  float ce = e + sign * R * cosf(t), cn = n - sign * R * sinf(t);  // centre of the turn, off the wing
  float t2 = t + sign * phi;
  e = ce - sign * R * cosf(t2); n = cn + sign * R * sinf(t2);
  float after = along - total * R;                                // distance flown since rolling out
  if (after > 0) { e += sinf(t2) * after; n += cosf(t2) * after; }
  track = fmodf(t2 * 180.0f / PI_F + 720.0f, 360.0f);
}

void demoTraffic(Radar &r, uint32_t now_ms) {
  const float loop_km = 110.0f;                                  // each flight repeats after this distance
  const float trail_step_km = 1.2f;
  const double km_per_deg_lon = 111.32 * cos(r.home_lat * 3.14159265358979 / 180.0);
  r.count = (int)(sizeof DEMO / sizeof DEMO[0]);
  for (int i = 0; i < r.count; i++) {
    const DemoFlight &d = DEMO[i];
    Aircraft &a = r.ac[i];
    snprintf(a.callsign, sizeof a.callsign, "%s", d.callsign);
    snprintf(a.airline, sizeof a.airline, "%s", d.airline);
    airlineFromCallsign(d.callsign, a.airline_icao);
    snprintf(a.type, sizeof a.type, "%s", d.type);
    snprintf(a.origin, sizeof a.origin, "%s", d.origin);
    snprintf(a.dest, sizeof a.dest, "%s", d.dest);
    a.shape = d.shape;
    float km = fmodf(d.speed_kt * 1.852f * (now_ms / 3600000.0f) * 20.0f, loop_km);   // 20x faster than life
    float e, n, trk;
    demoAt(d, km, e, n, trk);
    a.lat = r.home_lat + n / 110.57; a.lon = r.home_lon + e / km_per_deg_lon;
    a.alt_ft = d.alt_ft; a.track_deg = trk; a.speed_kt = d.speed_kt;
    a.live = false; a.on_ground = false;
    snprintf(a.hex, sizeof a.hex, "d%04x", (unsigned)i & 0xffffu);   // made-up address, unique per demo flight
    a.trail_len = 0;
    for (int k = 1; k <= TRAIL_POINTS; k++) {
      float back = km - k * trail_step_km;
      if (back < 0) break;                                        // no trail from before the flight (re)appeared
      demoAt(d, back, e, n, trk);
      a.trail_lat[a.trail_len] = (float)(r.home_lat + n / 110.57);
      a.trail_lon[a.trail_len] = (float)(r.home_lon + e / km_per_deg_lon);
      a.trail_len++;
    }
  }
  if (r.selected >= r.count) r.selected = -1;
}

}  // namespace rm
