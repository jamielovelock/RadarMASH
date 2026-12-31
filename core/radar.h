// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The radar screen and the small amount of app behaviour around it (sweep, one-button selection, range).
// Portable: shared by the device firmware and the desktop simulator.
#pragma once
#include "canvas.h"
#include "font.h"
#include "logo.h"
#include "map.h"
#include <math.h>
#include <stdint.h>

namespace rm {

// Which silhouette to draw. Chosen from what the data feed says about the aircraft.
enum class Shape : uint8_t { Unknown, Light, Narrow, Wide, Heli, Military };
enum class Units : uint8_t { MetricKmh, MetricMph, MetricKnots, Imperial, Count };   // C km/h, C mph, C knots, F mph


// Distances are in miles for Units::Imperial and km otherwise. Heights and speeds are a switch of their own
// (Settings::metric), because flight levels and knots are what aircraft use whatever the country.
inline bool imperialUnits(Units u) { return u == Units::Imperial; }
inline int altitudeMeters(int altitude_ft) { return (int)lroundf(altitude_ft * 0.3048f); }
inline int speedKmh(float speed_kt) { return (int)lroundf(speed_kt * 1.852f); }
inline int distanceMiles(float distance_km) { return (int)lroundf(distance_km * 0.621371192f); }
inline float milesOf(float distance_km) { return distance_km * 0.621371192f; }

constexpr int TRAIL_POINTS = 16;

struct Aircraft {
  char hex[7] = "";            // ICAO 24-bit address: what identifies an aircraft from one update to the next
  char callsign[9] = "";
  char airline[26] = "";      // operator name, empty if unknown
  char airline_icao[4] = "";  // operator code, e.g. RYR; from the callsign or the route lookup
  char type[5] = "";          // ICAO type, e.g. B77W
  char origin[5] = "";        // airport code, empty if unknown
  char dest[5] = "";
  char squawk[5] = "";        // transponder code as sent, e.g. 7700; empty if not reported
  Shape shape = Shape::Unknown;
  double lat = 0, lon = 0;
  int alt_ft = 0;
  float track_deg = 0;        // 0 = north, clockwise
  float speed_kt = 0;
  int16_t climb_fpm = 0;      // feet per minute, negative when descending; 0 if not reported
  float trail_lat[TRAIL_POINTS], trail_lon[TRAIL_POINTS];   // past positions, newest first
  int trail_len = 0;
  bool on_ground = false;
  // Live aircraft only: the last reported position and when it arrived. The drawn position runs on from it between updates.
  bool live = false;
  double fix_lat = 0, fix_lon = 0;
  uint32_t fix_ms = 0;
  // Where this aircraft's label was last put (worked out when drawing; kept so labels do not hop about).
  mutable uint8_t label_slot = 0;
  mutable int16_t label_x = 0, label_y = 0;
};

// Everything a user can switch on or off. The web settings page will read and write this.
struct Settings {
  Units units = Units::MetricKmh;   // the weather page's units; here they decide km or miles (a copy of Config::units)
  bool sweep = true;          // rotating sweep and its trail
  bool rings = true;          // range rings and axes
  bool labels = true;         // callsign next to each aircraft
  bool altitude = true;       // flight level under the callsign
  bool trails = true;         // where each aircraft has been
  bool fade = true;           // aircraft flash bright as the sweep passes, then fade until it comes round again
  bool shapes = true;         // silhouettes by aircraft kind (off: plain arrowheads)
  bool tag = true;            // small box beside the highlighted aircraft; the tag_ switches choose what it shows
  bool tag_route = true;
  bool tag_type = true;
  bool type_names = false;    // the type in words where it is known: A380-800 for A388
  bool tag_level = true;
  bool tag_speed = false;
  bool metric = false;        // heights in metres and speeds in km/h, instead of flight levels and knots
  bool auto_cycle = true;     // highlight each aircraft in view in turn
  bool card = false;          // large detail card for the highlighted aircraft
  bool declutter = true;      // move labels so they do not sit on each other, on aircraft or on the tag box
  bool logos = true;          // airline logo in the tag box, when a logo source has been set
  bool map = true;            // map underlay, when one has been loaded
  bool clock = true;          // the time of day at the bottom of the scope, once the time is known
  bool alerts = true;         // watch the whole world for an aircraft in distress (squawking 7700) and offer to go and look
  bool visitors = true;       // a notice when a military aircraft, or a type on the user's list, comes into view
  bool visitor_heli = false;  // ... and for helicopters too
  bool auto_range = false;    // the range follows the nearest aircraft
  bool page_weather = true;   // which pages a double press (or the page timer) goes round; the radar is always one
  bool page_board = true;
  bool page_log = true;
  MapStyle map_style = MapStyle::Dark;
  uint8_t map_brightness = 55;                // percent
  uint8_t max_aircraft = 10;                  // show at most this many, nearest home first (up to MAX_AIRCRAFT)
  uint8_t font = 0;                           // index into FONTS
  uint8_t map_detail = 0;                     // extra map zoom levels: 0 normal, 1 sharper (smaller labels, more to download)
  uint8_t sweep_seconds = 4;                  // time for the sweep to go once round
  uint8_t sweep_glow = 100;                   // length of the green behind the sweep, per cent of the full one (shorter is faster)
};

// The on/off switches by name, for settings pages. The simulator and the device both serve these.
struct Toggle { const char *name, *label; bool Settings::*field; };
extern const Toggle TOGGLES[];
extern const int TOGGLE_COUNT;
bool *toggleByName(Settings &s, const char *name);      // nullptr if there is no such switch

// Optional speed-up, costing about 520 KB of memory. The parts of the scope that do not move (rings, axes, map) and the
// bearing of every pixel are worked out once and kept, so each frame only has to add the sweep. Without it every frame
// redoes the lot, which is correct but several times slower on the device.
constexpr int MAX_AIRCRAFT = 64;
extern uint32_t scope_copy_cy, scope_trail_cy, scope_trail_px;   // speed test: cycles spent on the kept background
extern uint32_t plan_layout_cy, plan_work_cy;                     // and on placing labels and working out each aircraft
extern uint32_t draw_trail_cy, draw_icon_cy, draw_label_cy;      // and in the strips on aircraft trails, icons, and labels or the tag
extern int scope_turns;                                              // 0: the faint end of the sweep trail is drawn every frame too
extern bool scope_smooth;
extern int scope_line;                                               // how bright the sweep line is, per cent; 0: a thin line, to compare
extern bool scope_fuse;                                              // /bench?fuse=0 draws the background in two passes, as before

// The light on a shape: one colour, or two while the sweep line is over it (see Split).
struct Ink { Color col, dark; bool split; };

// What is worked out about an aircraft for a frame, whichever strip is being drawn.
struct Blip {
  float x, y;                              // where it is on the screen
  bool shown;                              // false if it is outside the outer ring
  Ink col, label, level, trail;            // icon, callsign, altitude and trail, faded as the sweep has it
  bool trail_apart;                        // the trail goes round the centre: each piece of it has its own light
  uint8_t trail_n;                         // points of its trail on the screen, the aircraft itself not counted
  float trail_x[TRAIL_POINTS], trail_y[TRAIL_POINTS];
  int16_t tx0, ty0, tx1, ty1;              // the trail stays within these corners (inclusive)
  int16_t x0, y0, x1, y1;                  // and the icon, rings, label and tag box within these
};

struct ScopeCache {
  uint16_t pictures[2][SCREEN_W * SCREEN_H];
  uint16_t *bg = pictures[0];              // the still background, ready to copy; the other is where the next one is drawn
  uint16_t bearing[SCREEN_W * SCREEN_H];   // 0..65535 for 0..360 degrees clockwise from up
  uint32_t key = 0;                        // what bg was drawn for
  uint32_t next_key = 0;                   // and what the next one is being drawn for, a few rows a frame; 0: none
  int next_rows = 0;                       // how many it has
  bool valid = false, bearings_done = false;
  Blip blips[MAX_AIRCRAFT];                // filled in by a frame's first pass (see CellPlan) and used by every strip after it
};

// Optional: memory for the aircraft silhouettes already drawn, ICON_BYTES each. With fewer kept than there are aircraft
// on the screen, the rest are drawn from scratch every frame, which is slow. Without this a few are kept.
constexpr int ICON_BYTES = 32 * 32, ICONS_KEPT = MAX_AIRCRAFT + 32;
void keepIconsIn(uint8_t *mem, int icons);

constexpr float RADAR_RADIUS = 172.0f;    // outer range ring, in pixels
constexpr float RANGES_KM[] = {10, 20, 40, 80, 160};   // the zoom levels a long press steps through
constexpr float AUTO_RANGE_MAX_KM = 80;   // how far out "the range follows the nearest aircraft" looks

struct PageData;                          // see pages.h

struct Sweep;

struct Radar {
  Settings set;
  double home_lat = 0, home_lon = 0;
  float range_km = 40;
  Aircraft ac[MAX_AIRCRAFT];
  int count = 0;
  int selected = -1;          // index into ac, or -1
  const MapImage *map = nullptr;                // underlay to draw, owned by the caller
  ScopeCache *cache = nullptr;                  // optional, owned by the caller; see ScopeCache
  LogoSource *logos = nullptr;                  // optional, owned by the caller; see logo.h
  char map_credit[28] = "";                     // attribution the map source asks for, shown at the bottom
  int16_t clock_min = -1;                       // minutes since midnight to show as the time, or -1 if not known; set by the caller
  bool clock_utc = false;                       // the time is UTC, not local: shown with a Z
  char alert[24] = "", alert2[40] = "";         // two lines of notice at the top; empty for none (see alert.h)
  uint8_t alert_style = 0;                      // 0: an emergency, red and flashing. 1: a visitor, amber and steady
  uint8_t page = 0;                             // which page is showing (a Page; 0 is the radar)
  uint32_t page_since_ms = 0;
  const PageData *pages = nullptr;              // what the other pages draw from, owned by the caller; see pages.h
  char pin_hex[7] = "";                         // when set, the highlight stays on this aircraft instead of cycling
  float sweep_deg = 0;        // current sweep bearing
  float sweep_step = 0;       // how far it has come since the last frame, in degrees
  uint32_t now_ms = 0, last_cycle_ms = 0;

  void tick(uint32_t now_ms, uint32_t ahead_us = 0);   // ahead_us: how long after now_ms the frame is seen, for the sweep
                  // advance the sweep, the auto-cycle and live aircraft between updates
  // Take a fresh list from the feed (it is modified). Trails, routes and the highlight carry over by hex address.
  void update(Aircraft *fresh, int n, uint32_t now_ms);
  void shortPress();                            // highlight the next aircraft in view
  void longPress();                             // step to the next range (zoom level)
  float feedRangeKm() const;                    // how far out to ask the feed for aircraft
  void prepare();                               // once per frame before draw(): brings the cache up to date, if there is one
  void draw(Canvas &c) const;                   // draw this canvas's band of the screen

  void toScreen(double lat, double lon, float &x, float &y) const;
  bool project(const Aircraft &a, float &x, float &y) const;   // false if outside the outer ring

private:
  void workOut(const Aircraft &a, bool sel, const Sweep &sweep, Blip &b) const;
  void layoutLabels() const;                    // decides where every label and the tag box go, once per frame
  uint32_t range_auto_ms_ = 0;
  mutable uint32_t layout_key_ = 0;
  mutable int16_t tag_x_ = 0, tag_y_ = 0, tag_w_ = 0, tag_h_ = 0;
  mutable const Logo *tag_logo_ = nullptr;
  // kilometres per degree of longitude at home, remembered so the cosine is not recomputed for every point drawn
  mutable double kx_for_lat_ = 1e9;
  mutable float kx_ = 0;
};

// Moving made-up traffic around wherever home is, for the simulator and for a demo mode on the device.
void demoTraffic(Radar &r, uint32_t now_ms);

// Aircraft types in words. typeName: "A380-800" for "A388", or nullptr for a code not in the list. typeShown: what to
// put on the screen, which is the name when the setting asks for names and there is one, and the code otherwise.
constexpr int TYPE_NAME_MAX = 14;                     // no name is longer than this
extern const int TYPE_NAME_COUNT;
const char *typeCodeAt(int i);
const char *typeName(const char *code);
const char *typeShown(const Settings &s, const char *code);

// An aircraft's height and speed as the settings ask for them: "FL350" and "450kt", or "10668m" and "833km/h".
void levelText(const Settings &s, int alt_ft, char *out, size_t n);
void speedText(const Settings &s, float speed_kt, char *out, size_t n);

}  // namespace rm
