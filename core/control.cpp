// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace rm {

static const uint32_t DEBOUNCE_MS = 30, LONG_MS = 700, TAP_GAP_MS = 350;

Press Button::feed(bool pressed, uint32_t now) {
  if (pressed != raw_) { raw_ = pressed; change_ms_ = now; }
  if (raw_ != down_ && now - change_ms_ > DEBOUNCE_MS) {
    down_ = raw_;
    if (down_) { down_ms_ = now; long_done_ = false; }
    else if (!long_done_) { if (taps_ < 250) taps_++; up_ms_ = now; }
  }
  if (down_ && !long_done_ && now - down_ms_ > LONG_MS) { long_done_ = true; taps_ = 0; return Press::Long; }
  if (!down_ && taps_ && now - up_ms_ > TAP_GAP_MS) {
    const uint8_t n = taps_;
    taps_ = 0;
    return n == 1 ? Press::Short : n == 2 ? Press::Double : n >= 5 ? Press::Reset : Press::None;
  }
  return Press::None;
}

void setPage(Radar &r, Page p, uint32_t now) {
  r.page = (uint8_t)((int)p < (int)Page::Count ? p : Page::Radar);
  r.page_since_ms = now;
  r.page_sec_ms = now;
  r.page_elapsed_s = 0;
}

void doPress(Press p, Radar &r, Watch &w, uint32_t now) {
  const uint8_t prev_page = r.page;
  switch (p) {
    case Press::Short:
      if (w.press(r, now)) setPage(r, Page::Radar, now);              // going to look at an emergency, or coming home
      else if (r.page != (uint8_t)Page::Radar) setPage(r, Page::Radar, now);
      else r.shortPress();
      break;
    case Press::Double: setPage(r, nextPage(r.set, (Page)r.page), now); break;
    case Press::Long:
      if (r.page == (uint8_t)Page::Radar && !w.away) r.longPress();
      break;
    default: break;
  }
  if (p == Press::Short || p == Press::Double || p == Press::Long) {
    if (r.page == (uint8_t)Page::Radar && prev_page != (uint8_t)Page::Radar) {
      // Returning to Radar restarts the automatic rotation loop cleanly.
      r.rot_btn_paused = false;
      r.page_since_ms = now;
      r.page_sec_ms = now;
      r.page_elapsed_s = 0;
    } else {
      r.rot_btn_paused = true;
      r.last_btn_ms = now;
    }
  }
}

static int nextRotPage(const Settings &s, int cur) {
  for (int step = 1; step <= CLOCK_PAGES; step++) {
    int p = (cur + step) % CLOCK_PAGES;
    if (((s.page_rot_mask >> p) & 1) && s.page_dwell_s[p] > 0) return p;
  }
  return -1;
}

void pageTick(Radar &r, const Watch &w, int cycle_s, uint32_t now) {
  if (w.away || w.alerting()) { r.page_sec_ms = now; r.page_since_ms = now; return; }
  if (r.rot_btn_paused) {
    if ((int32_t)(now - r.last_btn_ms) >= 60000) {
      // 1 minute without pressing any button: resume loop cleanly.
      r.rot_btn_paused = false;
      r.page_sec_ms = now;
      r.page_since_ms = now;
      r.page_elapsed_s = 0;
    } else {
      r.page_sec_ms = now;
      r.page_since_ms = now;
      return;
    }
  }
  if (r.set.page_rot_enabled) {
    const int cur = r.page < CLOCK_PAGES ? r.page : 0;
    const bool cur_ok = (((r.set.page_rot_mask >> cur) & 1) != 0) && r.set.page_dwell_s[cur] > 0;
    if (!cur_ok) {
      int np = nextRotPage(r.set, cur);
      if (np >= 0) setPage(r, (Page)np, now);
      return;
    }
    if (!r.page_sec_ms) r.page_sec_ms = now;
    uint32_t diff = now - r.page_sec_ms;
    if (diff > 5000UL) { r.page_sec_ms = now; r.page_elapsed_s++; }
    else while (diff >= 1000UL) { r.page_sec_ms += 1000UL; r.page_elapsed_s++; diff -= 1000UL; }
    if (r.page_elapsed_s >= r.set.page_dwell_s[cur]) {
      int np = nextRotPage(r.set, cur);
      if (np >= 0) setPage(r, (Page)np, now);
      else { r.page_elapsed_s = 0; r.page_sec_ms = now; }
    }
    return;
  }
  if (cycle_s <= 0) { r.page_since_ms = now; return; }
  if (now - r.page_since_ms >= (uint32_t)cycle_s * 1000UL) setPage(r, nextPage(r.set, (Page)r.page), now);
}

bool keyOk(const char *configured, const char *given) {
  if (!configured || !configured[0]) return true;
  if (!given) return false;
  size_t a = strlen(configured), b = strlen(given);
  unsigned char diff = (unsigned char)(a != b);
  for (size_t i = 0; i < a; i++) diff |= (unsigned char)(configured[i] ^ given[i < b ? i : b]);   // no early exit: time says nothing
  return diff == 0;
}

static bool word(const char *v, const char *const *list) {
  for (; *list; list++) if (strcmp(v, *list) == 0) return true;
  return false;
}
static bool isNumber(const char *v) {
  if (!*v) return false;
  char *end = nullptr;
  strtod(v, &end);
  if (!end || *end) return false;
  for (const char *p = v; *p; p++)                      // digits only: no "inf", "nan" or hex, which JSON does not have
    if (!((*p >= '0' && *p <= '9') || *p == '-' || *p == '.')) return false;
  return true;
}

// Settings a one-line request may change: what is on the screen, not where data comes from or where the radar is.
static const char *const NUMBERS[] = {"brightness", "map_style", "map_brightness", "max_aircraft", "map_detail", "sweep_seconds", "sweep_glow", "refresh_s",
                                      "range_km", "night", "night_brightness", "night_start_min", "night_end_min", "units", "temp_unit", "wind_unit", "dist_unit",
                                      "precip_unit", "alt_unit", "speed_unit", "hud_opacity", "credit_opacity", "label_limit", "card_opacity",
                                      "card_seconds", "card_pause_s", "map_zoom_manual", "map_schedule", "start_page", "alert_seconds",
                                      "min_alt_ft", "max_alt_ft", "rain_opacity", "page_cycle_s",
                                      "overhead_km", "clock_size", "clock_x", "clock_y", "clock_style", nullptr};
static const char *const WORDS[] = {"font", "board_airport", "lang", "card_fields", nullptr};

Cmd command(const char *name, const char *value, Radar &r, Watch &w, uint32_t now, char *json, size_t n) {
  static const char *const ON[] = {"on", "true", "1", "yes", nullptr}, *const OFF[] = {"off", "false", "0", "no", nullptr};
  if (json && n) json[0] = 0;
  if (strcmp(name, "page") == 0) {
    Page p;
    if (strcmp(value, "next") == 0) p = nextPage(r.set, (Page)r.page);
    else if (!pageByName(value, p)) return Cmd::Bad;
    setPage(r, p, now);
    return Cmd::Done;
  }
  if (strcmp(name, "press") == 0) {
    Press p = strcmp(value, "short") == 0 || !value[0] ? Press::Short : strcmp(value, "double") == 0 ? Press::Double
              : strcmp(value, "long") == 0 ? Press::Long : Press::None;
    if (p == Press::None) return Cmd::Bad;
    doPress(p, r, w, now);
    return Cmd::Done;
  }
  if (strcmp(name, "range") == 0) {
    if (strcmp(value, "next") == 0) { if (!w.away) r.longPress(); return Cmd::Done; }   // whatever page is showing
    name = "range_km";
  }
  if (strcmp(name, "alert") == 0) {                     // look: go to the emergency on offer. home: come back.
    if (strcmp(value, "look") == 0) { if (w.alerting() && w.press(r, now)) setPage(r, Page::Radar, now); return Cmd::Done; }
    if (strcmp(value, "home") == 0) { if (w.away) w.press(r, now); return Cmd::Done; }
    return Cmd::Bad;
  }
  if (strcmp(name, "select") == 0) {                    // highlight an aircraft by callsign
    for (int i = 0; i < r.count; i++)
      if (strcmp(r.ac[i].callsign, value) == 0) { r.selected = i; r.last_cycle_ms = now; setPage(r, Page::Radar, now); return Cmd::Done; }
    return Cmd::Bad;
  }
  if (strcmp(name, "clock") == 0) {
    bool to;
    if (word(value, ON)) to = true; else if (word(value, OFF)) to = false; else if (strcmp(value, "toggle") == 0) to = !r.set.clocks[0].enabled; else return Cmd::Bad;
    snprintf(json, n, "{\"clock\":%s}", to ? "true" : "false");
    return Cmd::Settings;
  }
  if (bool *t = toggleByName(r.set, name)) {
    bool to;
    if (word(value, ON)) to = true; else if (word(value, OFF)) to = false; else if (strcmp(value, "toggle") == 0) to = !*t; else return Cmd::Bad;
    snprintf(json, n, "{\"%s\":%s}", name, to ? "true" : "false");
    return Cmd::Settings;
  }
  if (word(name, NUMBERS)) {
    if (!isNumber(value) || strlen(value) > 12) return Cmd::Bad;
    snprintf(json, n, "{\"%s\":%s}", name, value);
    return Cmd::Settings;
  }
  if (word(name, WORDS)) {
    if (strlen(value) > 15) return Cmd::Bad;
    for (const char *p = value; *p; p++)
      if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-')) return Cmd::Bad;
    snprintf(json, n, "{\"%s\":\"%s\"}", name, value);
    return Cmd::Settings;
  }
  return Cmd::Unknown;
}

}  // namespace rm
