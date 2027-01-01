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
enum class TempUnit : uint8_t { C, F, Count };
enum class WindUnit : uint8_t { Kmh, Mph, Knots, Ms, MatchAircraft, Count };
enum class DistUnit : uint8_t { Km, Mi, Nm, Count };
enum class PrecipUnit : uint8_t { Mm, In, Count };
enum class AltUnit : uint8_t { Ft, M, Fl, Count };
enum class SpeedUnit : uint8_t { Kt, Kmh, Mph, Count };
enum class Lang : uint8_t { PtBr, En, Es, Count };

// Weather card visibility bitmask (all on by default).
enum WxBit : uint16_t {
  WX_ICON = 1 << 0, WX_TEMP = 1 << 1, WX_FEELS = 1 << 2, WX_PRECIP = 1 << 3,
  WX_HUMIDITY = 1 << 4, WX_CLOUD = 1 << 5, WX_WIND = 1 << 6, WX_GUSTS = 1 << 7,
  WX_PRESSURE = 1 << 8, WX_VISIBILITY = 1 << 9, WX_SUN = 1 << 10, WX_FORECAST = 1 << 11,
  WX_ALL = 0x0FFF
};
// Alert category bitmask (matching official radar360 event groups).
enum AlertBit : uint8_t {
  ALERT_JUMBO = 1 << 0, ALERT_HELI = 1 << 1, ALERT_RARE_MIL = 1 << 2, ALERT_EMERG = 1 << 3,
  ALERT_HEAVY = 1 << 4, ALERT_MILESTONE = 1 << 5, ALERT_ARRIVALS = 1 << 6,
  ALERT_DEFAULT = ALERT_JUMBO | ALERT_RARE_MIL | ALERT_EMERG
};

const char *langCode(Lang l);   // "pt-BR", "en", "es"

constexpr int CLOCK_PAGES = 4;  // 0 radar, 1 weather, 2 board, 3 log
struct ClockCfg {
  bool enabled = true;
  uint8_t size = 16;            // text height in px (10..40); legacy 1/2/3 map to 10/16/24
  int16_t x = 180;              // horizontal centre pixel (0..359)
  int16_t y = 312;              // top pixel y (0..359)
  uint8_t style = 0;            // 0 backing box, 1 transparent, 2 text outline
  uint32_t color = 0x8CFFBE;    // RGB24 text colour (matches COL_SWEEP)
  uint32_t bg_color = 0x000E08; // RGB24 backing or outline colour (matches COL_CARD)
};

// Distances are in miles for Units::Imperial (or dist_unit == Mi when units_split) and km otherwise. Heights and speeds
// are a switch of their own (Settings::metric), because flight levels and knots are what aircraft use whatever the country.
inline bool imperialUnits(Units u) { return u == Units::Imperial; }
inline TempUnit effTempUnit(Units u, bool split, TempUnit t) { return split ? t : (u == Units::Imperial ? TempUnit::F : TempUnit::C); }
inline WindUnit effWindUnit(Units u, bool split, WindUnit w) {
  return split ? w : (u == Units::MetricKmh ? WindUnit::Kmh : u == Units::MetricKnots ? WindUnit::Knots : WindUnit::Mph);
}
inline DistUnit effDistUnit(Units u, bool split, DistUnit d) { return split ? d : (u == Units::Imperial ? DistUnit::Mi : DistUnit::Km); }
inline int altitudeMeters(int altitude_ft) { return (int)lroundf(altitude_ft * 0.3048f); }
inline int speedKmh(float speed_kt) { return (int)lroundf(speed_kt * 1.852f); }
inline int speedMph(float speed_kt) { return (int)lroundf(speed_kt * 1.150779f); }
inline float windMs(float kmh) { return kmh / 3.6f; }
inline int distanceMiles(float distance_km) { return (int)lroundf(distance_km * 0.621371192f); }
inline float milesOf(float distance_km) { return distance_km * 0.621371192f; }
inline int distanceNm(float distance_km) { return (int)lroundf(distance_km * 0.539956803f); }
inline float nmOf(float distance_km) { return distance_km * 0.539956803f; }
inline float inchesOf(float mm) { return mm * 0.0393701f; }

constexpr int TRAIL_POINTS = 16;

struct Aircraft {
  char hex[7] = "";            // ICAO 24-bit address: what identifies an aircraft from one update to the next
  char callsign[9] = "";
  char reg[10] = "";          // registration, e.g. PR-MYK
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
  Units units = Units::MetricKmh;   // legacy combined weather units; kept for backward compatibility
  bool units_split = false;         // true when temp_unit, wind_unit, or dist_unit are selected independently
  TempUnit temp_unit = TempUnit::C;
  WindUnit wind_unit = WindUnit::Kmh;
  DistUnit dist_unit = DistUnit::Km;
  PrecipUnit precip_unit = PrecipUnit::Mm;
  AltUnit alt_unit = AltUnit::Ft;
  SpeedUnit speed_unit = SpeedUnit::Kt;
  bool time_12h = false;            // false: 24h clock; true: 12h clock with a/p indicator
  bool show_vectors = false;        // short heading vector ahead of each aircraft
  bool compact_card = false;        // tighter large detail card leaving more of the scope visible
  bool card_auto = false;           // pop the large card up briefly for the highlighted aircraft, then hide it
  bool alt_geom = false;            // prefer geometric (WGS84) altitude when reported by the feed
  uint8_t credit_opacity = 65;      // 0..100 (0 hides map credit)
  uint8_t hud_opacity = 100;        // 0..100 (range label and N marker)
  uint8_t label_limit = 0;          // 0 = all, 1 = selected only, else max callsign labels shown
  uint8_t card_opacity = 88;        // 30..100
  uint8_t card_seconds = 8;         // 5..30 (when card_auto)
  uint16_t card_pause_s = 30;       // 10..300 (pause between auto cards)
  char card_fields[9] = "1347";     // digits 1..9 chosen/ordered for large card (max 6 drawn so screen stays clean)
  uint16_t wx_mask = WX_ALL;        // weather card field visibility mask
  uint8_t alert_mask = ALERT_DEFAULT;
  uint8_t alert_seconds = 15;       // 5..30
  uint8_t start_page = 0;           // 0 radar, 1 weather, 2 board, 3 log
  int8_t map_zoom_manual = 0;       // 0 = auto, 1..17 = manual tile zoom override
  uint8_t map_schedule = 0;         // 0 = manual map_style, 1 = local time, 2 = sunrise/sunset
  int16_t map_bright_min = 7 * 60;  // local minutes for bright map start (when map_schedule == 1)
  int16_t map_dark_min = 19 * 60;   // local minutes for dark map start (when map_schedule == 1)
  uint32_t min_alt_ft = 0;          // airborne altitude filter min (ft)
  uint32_t max_alt_ft = 60000;      // airborne altitude filter max (ft)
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
  bool card_avoid_clock = true;   // keep tag box and large card away from the radar clock when possible
  Lang lang = Lang::PtBr;     // language for on-screen pages, cards, and notices (ASCII-safe for embedded fonts)
  ClockCfg clocks[CLOCK_PAGES];   // independent clock settings for radar, weather, board, and log screens
  bool alerts = true;         // watch the whole world for an aircraft in distress (squawking 7700) and offer to go and look
  bool visitors = true;       // a notice when a military aircraft, or a type on the user's list, comes into view
  bool visitor_heli = false;  // ... and for helicopters too
  bool auto_range = false;    // the range follows the nearest aircraft
  bool page_weather = true;   // which pages a double press (or the page timer) goes round; the radar is always one
  bool page_board = true;
  bool page_log = true;
  uint8_t logo_bg_style = 0;          // 0: solid logo_bg_color, 1: transparent (card/scope background)
  uint32_t logo_bg_color = 0xF0F4F2;  // RGB24 logo backing colour (default soft-light)
  bool page_rot_enabled = false;      // per-page automatic rotation loop
  uint8_t page_rot_mask = 0x0F;       // bits 0..3: Radar, Weather, Board, Log
  uint32_t page_dwell_s[CLOCK_PAGES] = {60, 10, 10, 10};   // seconds per page (uint32_t: no practical limit)
  MapStyle map_style = MapStyle::Dark;
  uint8_t map_brightness = 55;                // percent
  uint8_t max_aircraft = 10;                  // show at most this many, nearest home first (up to MAX_AIRCRAFT)
  uint8_t font = 0;                           // index into FONTS
  uint8_t map_detail = 0;                     // extra map zoom levels: 0 normal, 1 sharper (smaller labels, more to download)
  uint8_t sweep_seconds = 4;                  // time for the sweep to go once round
  uint8_t sweep_glow = 100;                   // length of the green behind the sweep, per cent of the full one (shorter is faster)
};

inline const ClockCfg &clockFor(const Settings &s, int page) { return s.clocks[page >= 0 && page < CLOCK_PAGES ? page : 0]; }
inline ClockCfg &clockFor(Settings &s, int page) { return s.clocks[page >= 0 && page < CLOCK_PAGES ? page : 0]; }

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
extern bool scope_fuse;                                              // /bench?fuse=0 draws the background in two passes, as before

// What is worked out about an aircraft for a frame, whichever strip is being drawn.
struct Blip {
  float x, y;                              // where it is on the screen
  bool shown;                              // false if it is outside the outer ring
  Color col, label, level;                 // icon, callsign and altitude, faded as the sweep has it
  uint8_t trail_n;                         // points of its trail on the screen, the aircraft itself not counted
  float trail_x[TRAIL_POINTS], trail_y[TRAIL_POINTS];
  int16_t tx0, ty0, tx1, ty1;              // the trail stays within these corners (inclusive)
  int16_t x0, y0, x1, y1;                  // and the icon, rings, label and tag box within these
  uint16_t label_w;                        // Canvas::textWidth(callsign, 2), computed once in workOut
};

constexpr int CLOCK_CACHE_W = 240, CLOCK_CACHE_H = 44;  // fits "00:00Z" up to 40 px + 1 px outline pad
constexpr uint8_t CLOCK_OUTLINE_ALPHA = 128;            // ~50% translucent halo so sweep line stays visible
struct ClockCache {
  bool valid = false, outline = false;
  uint8_t font = 0, size = 0;
  char text[32] = "";
  int16_t ox = 0, oy = 0, tw = 0;                       // mask offset from text origin, plus textScaledWidth
  uint16_t w = 0, h = 0;
  uint8_t fg[CLOCK_CACHE_W * CLOCK_CACHE_H];
  uint8_t bg[CLOCK_CACHE_W * CLOCK_CACHE_H];            // 8-neighbour max alpha pre-scaled by CLOCK_OUTLINE_ALPHA
};

struct ScopeCache {
  uint16_t bg[SCREEN_W * SCREEN_H];        // the still background, ready to copy
  uint16_t bearing[SCREEN_W * SCREEN_H];   // 0..65535 for 0..360 degrees clockwise from up
  uint32_t key = 0;                        // what bg was drawn for
  bool valid = false, bearings_done = false;
  Blip blips[MAX_AIRCRAFT];                // filled in by a frame's first pass (see CellPlan) and used by every strip after it
  ClockCache clock;                        // pre-rendered clock mask + translucent outline (PSRAM on device)
};

// Optional: memory for the aircraft silhouettes already drawn, ICON_BYTES each. With fewer kept than there are aircraft
// on the screen, the rest are drawn from scratch every frame, which is slow. Without this a few are kept.
constexpr int ICON_BYTES = 32 * 32, ICONS_KEPT = MAX_AIRCRAFT + 32;
void keepIconsIn(uint8_t *mem, int icons);

constexpr float RADAR_RADIUS = 172.0f;    // outer range ring, in pixels
constexpr float RANGES_KM[] = {10, 20, 40, 80, 160};   // the zoom levels a long press steps through
constexpr float AUTO_RANGE_MAX_KM = 80;   // how far out "the range follows the nearest aircraft" looks

struct PageData;                          // see pages.h

inline bool useMiles(const Settings &s) { return effDistUnit(s.units, s.units_split, s.dist_unit) == DistUnit::Mi; }
inline bool useNm(const Settings &s) { return effDistUnit(s.units, s.units_split, s.dist_unit) == DistUnit::Nm; }
inline AltUnit effAltUnit(const Settings &s) { return s.units_split ? s.alt_unit : (s.metric ? AltUnit::M : AltUnit::Fl); }
inline SpeedUnit effSpeedUnit(const Settings &s) { return s.units_split ? s.speed_unit : (s.metric ? SpeedUnit::Kmh : SpeedUnit::Kt); }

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
  char qr_url[64] = "";                         // when non-empty, draws a scannable QR code card centred on screen
  uint8_t page = 0;                             // which page is showing (a Page; 0 is the radar)
  uint32_t page_since_ms = 0;
  uint32_t page_sec_ms = 0;                     // last 1s boundary for per-page rotation (avoids millis wrap)
  uint32_t page_elapsed_s = 0;                  // whole seconds spent on current page
  uint32_t last_btn_ms = 0;                     // last physical/API button press (pauses rotation for 1 min)
  bool rot_btn_paused = false;                  // cleared after 1 min idle or returning to Radar
  const PageData *pages = nullptr;              // what the other pages draw from, owned by the caller; see pages.h
  char pin_hex[7] = "";                         // when set, the highlight stays on this aircraft instead of cycling
  float sweep_deg = 0;        // current sweep bearing
  uint32_t now_ms = 0, last_cycle_ms = 0;

  void tick(uint32_t now_ms);                   // advance the sweep, the auto-cycle and live aircraft between updates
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
  void workOut(const Aircraft &a, bool sel, Blip &b) const;
  void layoutLabels() const;                    // decides where every label and the tag box go, once per frame
  uint32_t range_auto_ms_ = 0;
  mutable uint32_t layout_key_ = 0;
  mutable int16_t tag_x_ = 0, tag_y_ = 0, tag_w_ = 0, tag_h_ = 0, tag_text_h_ = 0;
  mutable char tag_route_[16] = "", tag_data_[48] = "";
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
