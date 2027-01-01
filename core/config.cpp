// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"
#include "json.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace rm {

Config::Config() {
  snprintf(feed_url, sizeof feed_url, "%s", FEED_ADSB_FI);
  snprintf(feed_proto, sizeof feed_proto, "auto");
  snprintf(feed_auth, sizeof feed_auth, "none");
  snprintf(map_url, sizeof map_url, "%s", MAP_OSM);
  snprintf(map_credit, sizeof map_credit, "%s", "(c) OpenStreetMap");
  snprintf(weather_url, sizeof weather_url, "%s", WEATHER_OPEN_METEO);
  snprintf(weather_format, sizeof weather_format, "open-meteo");
  snprintf(weather_auth, sizeof weather_auth, "none");
  snprintf(ntp_primary, sizeof ntp_primary, "pool.ntp.org");
  snprintf(ntp_secondary, sizeof ntp_secondary, "time.cloudflare.com");
  snprintf(hostname, sizeof hostname, "radarmash");
  feed_key[0] = 0; map_key[0] = 0; weather_key[0] = 0; board_airport[0] = 0; api_key[0] = 0; watchlist[0] = 0;
  snprintf(logo_url, sizeof logo_url, "%s", LOGO_DEFAULT_GITHUB);
  snprintf(visitor_types, sizeof visitor_types, "%s", VISITOR_TYPES);
}

// ---- writing ----
struct Out {
  char *p; size_t n, used = 0; bool ok = true;
  void add(const char *fmt, ...) {
    if (!ok) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(p + used, n - used, fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)w >= n - used) ok = false; else used += (size_t)w;
  }
  void str(const char *key, const char *value) {        // quotes and backslashes escaped, control characters dropped
    add("\"%s\":\"", key);
    for (const char *s = value; *s && ok; s++) {
      if ((unsigned char)*s < 32) continue;
      if (*s == '"' || *s == '\\') add("\\%c", *s); else add("%c", *s);
    }
    add("\",");
  }
};

size_t configToJson(const Config &c, char *out, size_t n, bool for_saving) {
  if (!out || n < 2) return 0;
  Out o{out, n};
  o.add("{\"v\":1,");
  for (int i = 0; i < TOGGLE_COUNT; i++) o.add("\"%s\":%s,", TOGGLES[i].name, c.set.*TOGGLES[i].field ? "true" : "false");
  o.add("\"map_style\":%d,\"map_brightness\":%d,\"max_aircraft\":%d,", (int)c.set.map_style, (int)c.set.map_brightness, (int)c.set.max_aircraft);
  o.add("\"map_detail\":%d,\"sweep_seconds\":%d,\"sweep_glow\":%d,", (int)c.set.map_detail, (int)c.set.sweep_seconds, (int)c.set.sweep_glow);
  o.add("\"credit_opacity\":%d,\"hud_opacity\":%d,\"label_limit\":%d,", (int)c.set.credit_opacity, (int)c.set.hud_opacity, (int)c.set.label_limit);
  o.add("\"logo_bg_style\":%d,\"logo_bg_color\":\"#%06x\",", (int)c.set.logo_bg_style, (unsigned)(c.set.logo_bg_color & 0xFFFFFFu));
  o.add("\"page_rot_mask\":%u,\"page_dwell_s\":[%u,%u,%u,%u],",
        (unsigned)c.set.page_rot_mask, (unsigned)c.set.page_dwell_s[0], (unsigned)c.set.page_dwell_s[1],
        (unsigned)c.set.page_dwell_s[2], (unsigned)c.set.page_dwell_s[3]);
  o.add("\"card_opacity\":%d,\"card_seconds\":%d,\"card_pause_s\":%d,", (int)c.set.card_opacity, (int)c.set.card_seconds, (int)c.set.card_pause_s);
  o.str("card_fields", c.set.card_fields);
  o.add("\"wx_mask\":%u,\"alert_mask\":%u,\"alert_seconds\":%d,\"start_page\":%d,",
        (unsigned)c.set.wx_mask, (unsigned)c.set.alert_mask, (int)c.set.alert_seconds, (int)c.set.start_page);
  o.add("\"map_zoom_manual\":%d,\"map_schedule\":%d,\"map_bright_min\":%d,\"map_dark_min\":%d,",
        (int)c.set.map_zoom_manual, (int)c.set.map_schedule, (int)c.set.map_bright_min, (int)c.set.map_dark_min);
  o.add("\"min_alt_ft\":%u,\"max_alt_ft\":%u,", (unsigned)c.set.min_alt_ft, (unsigned)c.set.max_alt_ft);
  o.add("\"home_set\":%s,\"home_lat\":%.5f,\"home_lon\":%.5f,", c.home_set ? "true" : "false", c.home_lat, c.home_lon);
  o.add("\"range_km\":%d,\"live\":%s,\"refresh_s\":%d,\"include_ground\":%s,\"brightness\":%d,", (int)lroundf(c.range_km), c.live ? "true" : "false",
        (int)c.refresh_s, c.include_ground ? "true" : "false", (int)c.brightness);
  o.add("\"verify_certs\":%s,\"utc_auto\":%s,\"utc_offset_min\":%d,\"dst_offset\":%s,",
        c.verify_certs ? "true" : "false", c.utc_auto ? "true" : "false", (int)c.utc_offset_min, c.dst_offset ? "true" : "false");
  o.str("ntp_primary", c.ntp_primary);
  o.str("ntp_secondary", c.ntp_secondary);
  o.str("hostname", c.hostname);
  o.add("\"ota_auto_check\":%s,", c.ota_auto_check ? "true" : "false");
  o.add("\"wx_follow_home\":%s,\"wx_lat\":%.5f,\"wx_lon\":%.5f,\"rain_layer\":%s,\"rain_opacity\":%d,",
        c.wx_follow_home ? "true" : "false", c.wx_lat, c.wx_lon, c.rain_layer ? "true" : "false", (int)c.rain_opacity);
  const ClockCfg &rck = c.set.clocks[0];
  o.add("\"clock\":%s,\"clock_size\":%d,\"clock_x\":%d,\"clock_y\":%d,\"clock_style\":%d,\"clock_color\":\"#%06x\",\"clock_bg_color\":\"#%06x\",",
        rck.enabled ? "true" : "false", (int)rck.size, (int)rck.x, (int)rck.y, (int)rck.style,
        (unsigned)(rck.color & 0xFFFFFFu), (unsigned)(rck.bg_color & 0xFFFFFFu));
  o.add("\"clocks\":[");
  for (int i = 0; i < CLOCK_PAGES; i++) {
    const ClockCfg &ck = c.set.clocks[i];
    o.add("%s{\"enabled\":%s,\"size\":%d,\"x\":%d,\"y\":%d,\"style\":%d,\"color\":\"#%06x\",\"bg_color\":\"#%06x\"}",
          i ? "," : "", ck.enabled ? "true" : "false", (int)ck.size, (int)ck.x, (int)ck.y, (int)ck.style,
          (unsigned)(ck.color & 0xFFFFFFu), (unsigned)(ck.bg_color & 0xFFFFFFu));
  }
  o.add("],");
  o.str("lang", langCode(c.set.lang));
  o.str("font", FONTS[c.set.font < FONT_COUNT ? c.set.font : 0].id);
  o.str("feed_url", c.feed_url);
  o.str("feed_proto", c.feed_proto);
  o.str("feed_auth", c.feed_auth);
  o.str("map_url", c.map_url);
  o.str("map_credit", c.map_credit);
  o.str("logo_url", c.logo_url);
  o.str("weather_url", c.weather_url);
  o.str("weather_format", c.weather_format);
  o.str("weather_auth", c.weather_auth);
  o.add("\"night\":%d,\"night_brightness\":%d,\"night_start_min\":%d,\"night_end_min\":%d,", (int)c.night, (int)c.night_brightness, (int)c.night_start_min, (int)c.night_end_min);
  o.add("\"units\":%d,\"units_split\":%s,\"temp_unit\":%d,\"wind_unit\":%d,\"dist_unit\":%d,\"precip_unit\":%d,\"alt_unit\":%d,\"speed_unit\":%d,",
        (int)c.units, c.set.units_split ? "true" : "false",
        (int)effTempUnit(c.units, c.set.units_split, c.set.temp_unit),
        (int)effWindUnit(c.units, c.set.units_split, c.set.wind_unit),
        (int)effDistUnit(c.units, c.set.units_split, c.set.dist_unit),
        (int)c.set.precip_unit, (int)c.set.alt_unit, (int)c.set.speed_unit);
  o.add("\"page_cycle_s\":%d,\"overhead_km\":%.1f,", (int)c.page_cycle_s, (double)c.overhead_km);
  o.str("board_airport", c.board_airport);
  o.str("visitor_types", c.visitor_types);
  o.str("watchlist", c.watchlist);
  if (for_saving) {
    o.str("api_key", c.api_key);
    o.str("feed_key", c.feed_key);
    o.str("map_key", c.map_key);
    o.str("weather_key", c.weather_key);
  } else {
    o.add("\"api_key_set\":%s,\"feed_key_set\":%s,\"map_key_set\":%s,\"weather_key_set\":%s,",
          c.api_key[0] ? "true" : "false", c.feed_key[0] ? "true" : "false", c.map_key[0] ? "true" : "false", c.weather_key[0] ? "true" : "false");
  }
  if (!o.ok || o.used + 1 >= n) { out[0] = 0; return 0; }
  out[o.used - 1] = '}';                                // replace the last comma
  out[o.used] = 0;
  return o.used;
}

// ---- reading ----
static bool getNum(json::Span obj, const char *key, double lo, double hi, double &out) {
  json::Span v;
  double d;
  if (!json::member(obj, key, v) || !json::number(v, d) || !isfinite(d)) return false;
  out = d < lo ? lo : d > hi ? hi : d;
  return true;
}
static void getBool(json::Span obj, const char *key, bool &out) {
  json::Span v;
  bool b;
  if (json::member(obj, key, v) && json::boolean(v, b)) out = b;
}
// A web address is only accepted if it is plainly one, and fits.
static void getUrl(json::Span obj, const char *key, char *out, size_t n) {
  json::Span v;
  char buf[448];
  if (!json::member(obj, key, v) || !json::string(v, buf, sizeof buf)) return;
  size_t len = strlen(buf);
  if (len >= n || (strncmp(buf, "https://", 8) != 0 && strncmp(buf, "http://", 7) != 0) || strchr(buf, ' ')) return;
  memcpy(out, buf, len + 1);
}

static void getHost(json::Span obj, const char *key, char *out, size_t n, bool allow_empty) {
  json::Span v;
  char buf[80];
  if (!json::member(obj, key, v) || !json::string(v, buf, sizeof buf)) return;
  size_t len = strlen(buf);
  if (len == 0) { if (allow_empty) out[0] = 0; return; }
  if (len >= n) return;
  for (size_t i = 0; i < len; i++) {
    char ch = buf[i];
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-')) return;
  }
  memcpy(out, buf, len + 1);
}

static void getSecret(json::Span obj, const char *key, char *out, size_t n) {
  json::Span v;
  char buf[128];
  if (!json::member(obj, key, v) || !json::string(v, buf, sizeof buf)) return;
  size_t len = strlen(buf);
  if (len >= n) return;
  for (size_t i = 0; i < len; i++) {
    unsigned char ch = (unsigned char)buf[i];
    if (ch < 0x21 || ch > 0x7E) return;                // no spaces, CR/LF, or control chars in HTTP headers/tokens
  }
  memcpy(out, buf, len + 1);
}

static void getColor24(json::Span obj, const char *key, uint32_t &out) {
  json::Span v;
  if (!json::member(obj, key, v)) return;
  double d;
  if (json::number(v, d) && isfinite(d) && d >= 0 && d <= 0xFFFFFF) { out = (uint32_t)d; return; }
  char buf[16];
  if (!json::string(v, buf, sizeof buf)) return;
  const char *p = buf[0] == '#' ? buf + 1 : buf;
  if (strlen(p) != 6) return;
  uint32_t val = 0;
  for (int i = 0; i < 6; i++) {
    char ch = p[i];
    int nib = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
    if (nib < 0) return;
    val = (val << 4) | (uint32_t)nib;
  }
  out = val;
}

static int mapClockSize(double d) {
  int sz = (int)d;
  if (sz == 1) return 10;
  if (sz == 2) return 16;
  if (sz == 3) return 24;
  return sz < 10 ? 10 : sz > 40 ? 40 : sz;
}

static void parseClockObj(json::Span obj, ClockCfg &ck, bool legacy_names) {
  double d;
  getBool(obj, legacy_names ? "clock" : "enabled", ck.enabled);
  if (getNum(obj, legacy_names ? "clock_size" : "size", 1, 40, d)) ck.size = (uint8_t)mapClockSize(d);
  if (getNum(obj, legacy_names ? "clock_x" : "x", 0, 359, d)) ck.x = (int16_t)d;
  if (getNum(obj, legacy_names ? "clock_y" : "y", 0, 359, d)) ck.y = (int16_t)d;
  if (getNum(obj, legacy_names ? "clock_style" : "style", 0, 2, d)) ck.style = (uint8_t)d;
  getColor24(obj, legacy_names ? "clock_color" : "color", ck.color);
  getColor24(obj, legacy_names ? "clock_bg_color" : "bg_color", ck.bg_color);
}

static bool parseLang(const char *s, Lang &out) {
  char low[16];
  size_t k = 0;
  for (; s[k] && k + 1 < sizeof low; k++) {
    char ch = s[k];
    low[k] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : (ch == '_' ? '-' : ch);
  }
  low[k] = 0;
  if (strcmp(low, "pt-br") == 0 || strcmp(low, "pt") == 0) { out = Lang::PtBr; return true; }
  if (strcmp(low, "en") == 0 || strcmp(low, "en-us") == 0 || strcmp(low, "en-gb") == 0) { out = Lang::En; return true; }
  if (strcmp(low, "es") == 0 || strcmp(low, "es-es") == 0 || strcmp(low, "es-mx") == 0) { out = Lang::Es; return true; }
  return false;
}

bool configFromJson(const char *text, size_t len, Config &c) {
  json::Span root = json::parse(text, len), v;
  if (!json::isObject(root)) return false;
  double d;
  for (int i = 0; i < TOGGLE_COUNT; i++) getBool(root, TOGGLES[i].name, c.set.*TOGGLES[i].field);
  if (getNum(root, "map_style", 0, (int)MapStyle::Count - 1, d)) c.set.map_style = (MapStyle)(int)d;
  if (getNum(root, "map_brightness", 0, 100, d)) c.set.map_brightness = (uint8_t)d;
  if (getNum(root, "max_aircraft", 1, MAX_AIRCRAFT, d)) c.set.max_aircraft = (uint8_t)d;
  if (getNum(root, "map_detail", 0, 1, d)) c.set.map_detail = (uint8_t)d;
  if (getNum(root, "sweep_seconds", 2, 30, d)) c.set.sweep_seconds = (uint8_t)d;
  if (getNum(root, "sweep_glow", 0, 100, d)) c.set.sweep_glow = (uint8_t)d;
  if (getNum(root, "credit_opacity", 0, 100, d)) c.set.credit_opacity = (uint8_t)d;
  if (getNum(root, "logo_bg_style", 0, 1, d)) c.set.logo_bg_style = (uint8_t)d;
  getColor24(root, "logo_bg_color", c.set.logo_bg_color);
  if (getNum(root, "page_rot_mask", 0, 15, d)) c.set.page_rot_mask = (uint8_t)d;
  json::Span pds;
  if (json::member(root, "page_dwell_s", pds) && json::isArray(pds)) {
    const char *it = nullptr;
    json::Span elem;
    for (int i = 0; i < CLOCK_PAGES && json::element(pds, it, elem); i++) {
      double dv;
      if (json::number(elem, dv) && isfinite(dv)) {
        c.set.page_dwell_s[i] = dv <= 0 ? 0u : dv >= 4294967295.0 ? 4294967295u : (uint32_t)dv;
      }
    }
  }
  if (getNum(root, "hud_opacity", 0, 100, d)) c.set.hud_opacity = (uint8_t)d;
  if (getNum(root, "label_limit", 0, MAX_AIRCRAFT, d)) c.set.label_limit = (uint8_t)d;
  if (getNum(root, "card_opacity", 30, 100, d)) c.set.card_opacity = (uint8_t)d;
  if (getNum(root, "card_seconds", 5, 30, d)) c.set.card_seconds = (uint8_t)d;
  if (getNum(root, "card_pause_s", 10, 300, d)) c.set.card_pause_s = (uint16_t)d;
  if (json::member(root, "card_fields", v)) {
    char fbuf[16], clean[9];
    if (json::string(v, fbuf, sizeof fbuf)) {
      int k = 0;
      for (const char *p = fbuf; *p && k < 6; p++) {
        if (*p < '1' || *p > '9') continue;
        bool dup = false;
        for (int j = 0; j < k; j++) if (clean[j] == *p) dup = true;
        if (!dup) clean[k++] = *p;
      }
      clean[k] = 0;
      if (k > 0) memcpy(c.set.card_fields, clean, (size_t)k + 1);
    }
  }
  if (getNum(root, "wx_mask", 0, 0x0FFF, d)) c.set.wx_mask = (uint16_t)d;
  if (getNum(root, "alert_mask", 0, 0x7F, d)) c.set.alert_mask = (uint8_t)d;
  if (getNum(root, "alert_seconds", 5, 60, d)) c.set.alert_seconds = (uint8_t)d;
  if (getNum(root, "start_page", 0, (int)Page::Count - 1, d)) c.set.start_page = (uint8_t)d;
  if (getNum(root, "map_zoom_manual", 0, 17, d)) c.set.map_zoom_manual = (int8_t)d;
  if (getNum(root, "map_schedule", 0, 2, d)) c.set.map_schedule = (uint8_t)d;
  if (getNum(root, "map_bright_min", 0, 1439, d)) c.set.map_bright_min = (int16_t)d;
  if (getNum(root, "map_dark_min", 0, 1439, d)) c.set.map_dark_min = (int16_t)d;
  if (getNum(root, "min_alt_ft", 0, 60000, d)) c.set.min_alt_ft = (uint32_t)d;
  if (getNum(root, "max_alt_ft", 1000, 60000, d)) c.set.max_alt_ft = (uint32_t)d;
  if (c.set.min_alt_ft > c.set.max_alt_ft) c.set.min_alt_ft = c.set.max_alt_ft;

  // Home is only taken as a pair, and only if both halves are real coordinates (no clamping: a wrong place is worse
  // than no place).
  double lat, lon;
  json::Span la, lo;
  if (json::member(root, "home_lat", la) && json::member(root, "home_lon", lo) && json::number(la, lat) && json::number(lo, lon) &&
      isfinite(lat) && isfinite(lon) && lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180) {
    c.home_lat = lat; c.home_lon = lon; c.home_set = true;
    getBool(root, "home_set", c.home_set);              // a saved file may say the pair is only the demo default
  } else if (json::member(root, "home_set", v)) {
    bool b;
    if (json::boolean(v, b) && !b) c.home_set = false;  // "forget where I am"
  }

  if (getNum(root, "range_km", 5, 400, d)) c.range_km = (float)d;
  getBool(root, "live", c.live);
  if (getNum(root, "refresh_s", 1, 300, d)) c.refresh_s = (uint16_t)d;
  getBool(root, "include_ground", c.include_ground);
  getBool(root, "verify_certs", c.verify_certs);
  getBool(root, "utc_auto", c.utc_auto);
  getBool(root, "dst_offset", c.dst_offset);
  if (getNum(root, "utc_offset_min", -720, 840, d)) c.utc_offset_min = (int16_t)d;
  getHost(root, "ntp_primary", c.ntp_primary, sizeof c.ntp_primary, false);
  getHost(root, "ntp_secondary", c.ntp_secondary, sizeof c.ntp_secondary, true);
  if (json::member(root, "hostname", v)) {
    char hbuf[40], clean[32];
    if (json::string(v, hbuf, sizeof hbuf)) {
      size_t k = 0;
      for (const char *s = hbuf; *s && k + 1 < sizeof clean; s++) {
        char ch = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || (ch == '-' && k > 0)) clean[k++] = ch;
      }
      while (k > 0 && clean[k - 1] == '-') k--;
      clean[k] = 0;
      if (k >= 1) memcpy(c.hostname, clean, k + 1);
    }
  }
  getBool(root, "ota_auto_check", c.ota_auto_check);
  getBool(root, "wx_follow_home", c.wx_follow_home);
  json::Span wla, wlo;
  double wlat, wlon;
  if (json::member(root, "wx_lat", wla) && json::member(root, "wx_lon", wlo) && json::number(wla, wlat) && json::number(wlo, wlon) &&
      isfinite(wlat) && isfinite(wlon) && wlat >= -90 && wlat <= 90 && wlon >= -180 && wlon <= 180) {
    c.wx_lat = wlat; c.wx_lon = wlon;
  }
  getBool(root, "rain_layer", c.rain_layer);
  if (getNum(root, "rain_opacity", 10, 100, d)) c.rain_opacity = (uint8_t)d;
  if (json::member(root, "lang", v)) {
    char lbuf[16];
    if (json::string(v, lbuf, sizeof lbuf)) parseLang(lbuf, c.set.lang);
  }
  bool had_clocks_arr = false;
  json::Span clks;
  if (json::member(root, "clocks", clks) && json::isArray(clks)) {
    had_clocks_arr = true;
    const char *it = nullptr;
    json::Span elem;
    for (int i = 0; i < CLOCK_PAGES && json::element(clks, it, elem); i++) {
      if (json::isObject(elem)) parseClockObj(elem, c.set.clocks[i], false);
    }
  } else {
    parseClockObj(root, c.set.clocks[0], true);
    // Migrate older saved v1 files (no "clocks" array) smoothly across all 4 pages.
    if (!had_clocks_arr && json::member(root, "v", v)) {
      for (int i = 1; i < CLOCK_PAGES; i++) c.set.clocks[i] = c.set.clocks[0];
    }
  }
  if (getNum(root, "brightness", 0, 100, d)) c.brightness = (uint8_t)d;   // 0% turns display off & pauses feeds (Web/NTP/OTA stay alive)
  if (json::member(root, "font", v)) {
    char id[16];
    int i = json::string(v, id, sizeof id) ? fontIndex(id) : -1;
    if (i >= 0) c.set.font = (uint8_t)i;                    // a font this build does not have: keep the current one
  }
  getUrl(root, "feed_url", c.feed_url, sizeof c.feed_url);
  if (json::member(root, "feed_proto", v)) {
    char pbuf[sizeof c.feed_proto];
    if (json::string(v, pbuf, sizeof pbuf) &&
        (strcmp(pbuf, "auto") == 0 || strcmp(pbuf, "http") == 0 || strcmp(pbuf, "sse") == 0))
      memcpy(c.feed_proto, pbuf, strlen(pbuf) + 1);
  }
  if (json::member(root, "feed_auth", v)) {
    char abuf[sizeof c.feed_auth];
    if (json::string(v, abuf, sizeof abuf) &&
        (strcmp(abuf, "none") == 0 || strcmp(abuf, "x-api-key") == 0 || strcmp(abuf, "bearer") == 0 ||
         strcmp(abuf, "api-auth") == 0 || strcmp(abuf, "rapidapi") == 0 || strcmp(abuf, "query") == 0))
      memcpy(c.feed_auth, abuf, strlen(abuf) + 1);
  }
  getSecret(root, "feed_key", c.feed_key, sizeof c.feed_key);
  getUrl(root, "map_url", c.map_url, sizeof c.map_url);
  getSecret(root, "map_key", c.map_key, sizeof c.map_key);
  getUrl(root, "weather_url", c.weather_url, sizeof c.weather_url);
  if (json::member(root, "weather_format", v)) {
    char fbuf[sizeof c.weather_format];
    if (json::string(v, fbuf, sizeof fbuf) && (strcmp(fbuf, "open-meteo") == 0 || strcmp(fbuf, "openweather") == 0))
      memcpy(c.weather_format, fbuf, strlen(fbuf) + 1);
  }
  if (json::member(root, "weather_auth", v)) {
    char abuf[sizeof c.weather_auth];
    if (json::string(v, abuf, sizeof abuf) &&
        (strcmp(abuf, "none") == 0 || strcmp(abuf, "x-api-key") == 0 || strcmp(abuf, "bearer") == 0 || strcmp(abuf, "query") == 0))
      memcpy(c.weather_auth, abuf, strlen(abuf) + 1);
  }
  getSecret(root, "weather_key", c.weather_key, sizeof c.weather_key);
  if (json::member(root, "logo_url", v)) {
    char buf[8];
    if (json::string(v, buf, sizeof buf) && !buf[0]) c.logo_url[0] = 0;          // an empty string turns logos off
    else getUrl(root, "logo_url", c.logo_url, sizeof c.logo_url);
  }
  if (getNum(root, "night", 0, 2, d)) c.night = (uint8_t)d;
  if (getNum(root, "night_brightness", 1, 100, d)) c.night_brightness = (uint8_t)d;
  if (getNum(root, "night_start_min", 0, 1439, d)) c.night_start_min = (int16_t)d;
  if (getNum(root, "night_end_min", 0, 1439, d)) c.night_end_min = (int16_t)d;
  if (getNum(root, "units", 0, (int)Units::Count - 1, d)) {
    c.units = (Units)(int)d;
    c.set.units = c.units;
    c.set.temp_unit = c.units == Units::Imperial ? TempUnit::F : TempUnit::C;
    c.set.wind_unit = c.units == Units::MetricKmh ? WindUnit::Kmh : c.units == Units::MetricKnots ? WindUnit::Knots : WindUnit::Mph;
    c.set.dist_unit = c.units == Units::Imperial ? DistUnit::Mi : DistUnit::Km;
    c.set.units_split = false;
  }
  bool split_any = false;
  getBool(root, "units_split", split_any);
  bool has_t = getNum(root, "temp_unit", 0, (int)TempUnit::Count - 1, d);
  if (has_t) c.set.temp_unit = (TempUnit)(int)d;
  bool has_w = false;
  {
    double dw;
    if (getNum(root, "wind_unit", 0, (int)WindUnit::Count - 1, dw)) { c.set.wind_unit = (WindUnit)(int)dw; has_w = true; }
  }
  bool has_d = false;
  {
    double dd;
    if (getNum(root, "dist_unit", 0, (int)DistUnit::Count - 1, dd)) { c.set.dist_unit = (DistUnit)(int)dd; has_d = true; }
  }
  bool has_p = false, has_a = false, has_s = false;
  { double dp; if (getNum(root, "precip_unit", 0, (int)PrecipUnit::Count - 1, dp)) { c.set.precip_unit = (PrecipUnit)(int)dp; has_p = true; } }
  { double da; if (getNum(root, "alt_unit", 0, (int)AltUnit::Count - 1, da)) { c.set.alt_unit = (AltUnit)(int)da; has_a = true; } }
  { double ds; if (getNum(root, "speed_unit", 0, (int)SpeedUnit::Count - 1, ds)) { c.set.speed_unit = (SpeedUnit)(int)ds; has_s = true; } }
  if (split_any || has_t || has_w || has_d || has_p || has_a || has_s) {
    // Only mark split if the caller sent an individual unit key without legacy "units", or explicitly set units_split=true.
    if (split_any || !json::member(root, "units", v)) {
      c.set.units_split = true;
      if (c.set.temp_unit == TempUnit::F && c.set.wind_unit == WindUnit::Mph && c.set.dist_unit == DistUnit::Mi) c.units = Units::Imperial;
      else if (c.set.temp_unit == TempUnit::C && c.set.wind_unit == WindUnit::Kmh && c.set.dist_unit == DistUnit::Km) c.units = Units::MetricKmh;
      else if (c.set.temp_unit == TempUnit::C && c.set.wind_unit == WindUnit::Mph && c.set.dist_unit == DistUnit::Km) c.units = Units::MetricMph;
      else if (c.set.temp_unit == TempUnit::C && c.set.wind_unit == WindUnit::Knots && c.set.dist_unit == DistUnit::Km) c.units = Units::MetricKnots;
      c.set.units = c.units;
    }
  }
  if (getNum(root, "page_cycle_s", 0, 3600, d)) c.page_cycle_s = (uint16_t)(d > 0 && d < 5 ? 5 : d);   // faster than that is a strobe
  if (getNum(root, "overhead_km", 0.5, 50, d)) c.overhead_km = (float)d;
  // Short codes: letters and digits, made capitals; anything else in them and the whole value is ignored.
  auto codes = [&](const char *key, char *out, size_t n, bool commas) {
    char buf[128];
    if (!json::member(root, key, v) || !json::string(v, buf, sizeof buf)) return;
    char clean[128];
    size_t k = 0;
    for (const char *s = buf; *s; s++) {
      char ch = *s;
      if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
      if (ch == ' ') continue;
      if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || (commas && ch == ','))) return;
      clean[k++] = ch;
    }
    clean[k] = 0;
    if (k < n) memcpy(out, clean, k + 1);
  };
  codes("board_airport", c.board_airport, sizeof c.board_airport, false);
  codes("visitor_types", c.visitor_types, sizeof c.visitor_types, true);
  codes("watchlist", c.watchlist, sizeof c.watchlist, true);
  if (json::member(root, "api_key", v)) {             // plain characters that are safe in a web address; empty removes it
    char buf[64];
    if (json::string(v, buf, sizeof buf) && strlen(buf) < sizeof c.api_key) {
      bool good = true;
      for (const char *s = buf; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_' || *s == '.')) good = false;
      if (good) memcpy(c.api_key, buf, strlen(buf) + 1);
    }
  }
  if (json::member(root, "map_credit", v)) {
    char buf[sizeof c.map_credit];
    if (json::string(v, buf, sizeof buf)) memcpy(c.map_credit, buf, sizeof buf);
  }
  return true;
}

bool parseWifiRequest(const char *text, size_t len, char ssid[33], char pass[65]) {
  ssid[0] = 0; pass[0] = 0;
  json::Span root = json::parse(text, len), s, p;
  if (!json::isObject(root) || !json::member(root, "ssid", s)) return false;
  char name[80], word[140];
  if (!json::string(s, name, sizeof name)) return false;
  word[0] = 0;
  if (json::member(root, "pass", p) && !json::string(p, word, sizeof word)) return false;
  size_t nl = strlen(name), wl = strlen(word);
  if (nl < 1 || nl > 32 || !(wl == 0 || (wl >= 8 && wl <= 63))) return false;
  memcpy(ssid, name, nl + 1); memcpy(pass, word, wl + 1);
  return true;
}

size_t jsonEscape(const char *in, char *out, size_t n) {
  size_t o = 0;
  if (!n) return 0;
  for (; *in && o + 2 < n; in++) {
    unsigned char ch = (unsigned char)*in;
    if (ch < 32) continue;
    if (ch == '"' || ch == '\\') out[o++] = '\\';
    out[o++] = (char)ch;
  }
  out[o] = 0;
  return o;
}

}  // namespace rm
