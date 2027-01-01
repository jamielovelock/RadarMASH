// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pages.h"
#include "alert.h"
#include "json.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace rm {

static const float PI_F = 3.14159265f;
static const Color COL_RING = rgb(0, 120, 60), COL_DIM = rgb(0, 150, 80), COL_TEXT = rgb(230, 230, 230), COL_HI = rgb(255, 240, 80);
static const Color COL_BLUE = rgb(120, 220, 255), COL_AMBER = rgb(255, 190, 60), COL_GREY = rgb(150, 150, 150), COL_CLOUD = rgb(190, 196, 204);

// ---- which page ----
static const char *const PAGE_NAMES[] = {"radar", "weather", "board", "log"};
const char *pageName(Page p) { return (int)p < (int)Page::Count ? PAGE_NAMES[(int)p] : "radar"; }
bool pageByName(const char *name, Page &out) {
  for (int i = 0; i < (int)Page::Count; i++)
    if (strcmp(name, PAGE_NAMES[i]) == 0) { out = (Page)i; return true; }
  return false;
}
static bool pageOn(const Settings &s, Page p) {
  return p == Page::Radar || (p == Page::Weather && s.page_weather) || (p == Page::Board && s.page_board) || (p == Page::Log && s.page_log);
}
Page nextPage(const Settings &s, Page cur) {
  for (int step = 1; step <= (int)Page::Count; step++) {
    Page p = (Page)(((int)cur + step) % (int)Page::Count);
    if (pageOn(s, p)) return p;
  }
  return Page::Radar;
}

// ---- weather ----
static bool num(json::Span obj, const char *key, double &out) {
  json::Span v;
  return json::member(obj, key, v) && json::number(v, out) && isfinite(out);
}
static bool nth(json::Span obj, const char *key, int index, json::Span &out) {       // obj[key][index]
  json::Span arr;
  if (!json::member(obj, key, arr) || !json::isArray(arr)) return false;
  const char *it = nullptr;
  for (int i = 0; json::element(arr, it, out); i++)
    if (i == index) return true;
  return false;
}
static bool nthNum(json::Span obj, const char *key, int index, double &out) {
  json::Span v;
  return nth(obj, key, index, v) && json::number(v, out) && isfinite(out);
}
static inline bool digit(char ch) { return ch >= '0' && ch <= '9'; }
static int clockOf(json::Span v) {                     // "2026-11-18T07:25" -> 445
  char s[24];
  if (!json::string(v, s, sizeof s)) return -1;
  const char *t = strchr(s, 'T');
  if (!t || strlen(t) < 6 || !digit(t[1]) || !digit(t[2]) || t[3] != ':' || !digit(t[4]) || !digit(t[5])) return -1;
  int h = (t[1] - '0') * 10 + (t[2] - '0'), m = (t[4] - '0') * 10 + (t[5] - '0');
  return h < 24 && m < 60 ? h * 60 + m : -1;
}
static int weekdayOf(json::Span v) {                   // "2026-11-18" -> 3 (Wednesday)
  char s[16];
  if (!json::string(v, s, sizeof s) || strlen(s) < 10 || s[4] != '-' || s[7] != '-') return -1;
  for (int i = 0; i < 10; i++) if (i != 4 && i != 7 && !digit(s[i])) return -1;
  int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
  int m = (s[5] - '0') * 10 + (s[6] - '0'), d = (s[8] - '0') * 10 + (s[9] - '0');
  if (m < 1 || m > 12 || d < 1 || d > 31) return -1;
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y--;
  return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}
static inline double clampD(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

bool parseWeather(const char *text, size_t len, Weather &out) {
  json::Span root = json::parse(text, len), cur, daily;
  double t, code, d;
  if (!json::isObject(root) || !json::member(root, "current", cur) || !json::isObject(cur)) return false;
  if (!num(cur, "temperature_2m", t) || !num(cur, "weather_code", code) || t < -90 || t > 70 || code < 0 || code > 99) return false;
  Weather w;
  w.have = true;
  w.temp_c = (float)t; w.code = (uint8_t)code;
  w.feels_c = num(cur, "apparent_temperature", d) ? (float)clampD(d, -99, 99) : w.temp_c;
  if (num(cur, "relative_humidity_2m", d)) w.humidity = (uint8_t)clampD(d, 0, 100);
  if (num(cur, "cloud_cover", d)) w.cloud = (uint8_t)clampD(d, 0, 100);
  if (num(cur, "precipitation", d)) w.rain_mm = (float)clampD(d, 0, 999);
  if (num(cur, "wind_speed_10m", d)) w.wind_kmh = (float)clampD(d, 0, 500);
  if (num(cur, "wind_gusts_10m", d)) w.gust_kmh = (float)clampD(d, 0, 500);
  if (num(cur, "wind_direction_10m", d)) w.wind_deg = (int16_t)(((int)clampD(d, 0, 360)) % 360);
  if (num(cur, "pressure_msl", d)) w.pressure_hpa = (float)clampD(d, 0, 1200);
  if (num(cur, "visibility", d)) w.visibility_m = (float)clampD(d, 0, 200000);
  if (num(cur, "is_day", d)) w.is_day = d != 0;
  if (num(root, "utc_offset_seconds", d) && d >= -12 * 3600 && d <= 14 * 3600) w.utc_offset_min = (int16_t)lround(d / 60.0);
  if (json::member(root, "daily", daily) && json::isObject(daily)) {
    json::Span v;
    if (nth(daily, "sunrise", 0, v)) w.sunrise_min = (int16_t)clockOf(v);
    if (nth(daily, "sunset", 0, v)) w.sunset_min = (int16_t)clockOf(v);
    for (int i = 0; i < 3; i++) {
      double hi, lo, c;
      if (!nthNum(daily, "temperature_2m_max", i, hi) || !nthNum(daily, "temperature_2m_min", i, lo) || !nthNum(daily, "weather_code", i, c)) break;
      WeatherDay &day = w.day[i];
      day.hi_c = (int8_t)lround(clampD(hi, -99, 99)); day.lo_c = (int8_t)lround(clampD(lo, -99, 99)); day.code = (uint8_t)clampD(c, 0, 99);
      if (nthNum(daily, "precipitation_probability_max", i, d)) day.rain_pct = (int8_t)clampD(d, 0, 100);
      if (nth(daily, "time", i, v)) day.weekday = (int8_t)weekdayOf(v);
      w.days = i + 1;
    }
  }
  out = w;
  return true;
}

static uint8_t owmToWmo(int id) {
  if (id >= 200 && id < 230) return 95;
  if (id >= 230 && id < 300) return 96;
  if (id >= 300 && id < 400) return 51;
  if (id == 500) return 61;
  if (id == 501) return 63;
  if (id >= 502 && id <= 504) return 65;
  if (id == 511) return 66;
  if (id >= 520 && id <= 521) return 80;
  if (id >= 522 && id <= 531) return 82;
  if (id == 600) return 71;
  if (id == 601) return 73;
  if (id == 602) return 75;
  if (id >= 611 && id < 620) return 77;
  if (id >= 620 && id < 700) return 85;
  if (id >= 700 && id < 800) return 45;
  if (id == 800) return 0;
  if (id == 801) return 1;
  if (id == 802) return 2;
  return 3;
}

bool parseWeatherOpenWeather(const char *text, size_t len, Weather &out) {
  json::Span root = json::parse(text, len), main_o, wind_o, clouds_o, rain_o, snow_o, sys_o, w_arr, w0;
  double t, d;
  if (!json::isObject(root) || !json::member(root, "main", main_o) || !json::isObject(main_o)) return false;
  if (!num(main_o, "temp", t) || t < -90 || t > 70) return false;
  Weather w;
  w.have = true;
  w.temp_c = (float)t;
  w.feels_c = num(main_o, "feels_like", d) ? (float)clampD(d, -99, 99) : w.temp_c;
  if (num(main_o, "humidity", d)) w.humidity = (uint8_t)clampD(d, 0, 100);
  if (num(main_o, "pressure", d)) w.pressure_hpa = (float)clampD(d, 0, 1200);
  if (num(root, "visibility", d)) w.visibility_m = (float)clampD(d, 0, 200000);
  if (json::member(root, "wind", wind_o) && json::isObject(wind_o)) {
    if (num(wind_o, "speed", d)) w.wind_kmh = (float)clampD(d * 3.6, 0, 500);
    if (num(wind_o, "gust", d)) w.gust_kmh = (float)clampD(d * 3.6, 0, 500);
    if (num(wind_o, "deg", d)) w.wind_deg = (int16_t)(((int)clampD(d, 0, 360)) % 360);
  }
  if (json::member(root, "clouds", clouds_o) && json::isObject(clouds_o) && num(clouds_o, "all", d))
    w.cloud = (uint8_t)clampD(d, 0, 100);
  if (json::member(root, "rain", rain_o) && json::isObject(rain_o) && num(rain_o, "1h", d))
    w.rain_mm = (float)clampD(d, 0, 999);
  else if (json::member(root, "snow", snow_o) && json::isObject(snow_o) && num(snow_o, "1h", d))
    w.rain_mm = (float)clampD(d, 0, 999);
  if (num(root, "timezone", d) && d >= -12 * 3600 && d <= 14 * 3600) w.utc_offset_min = (int16_t)lround(d / 60.0);
  if (json::member(root, "weather", w_arr) && json::isArray(w_arr)) {
    const char *it = nullptr;
    if (json::element(w_arr, it, w0) && json::isObject(w0)) {
      if (num(w0, "id", d)) w.code = owmToWmo((int)d);
      char icon[8];
      json::Span iv;
      if (json::member(w0, "icon", iv) && json::string(iv, icon, sizeof icon)) w.is_day = strchr(icon, 'n') == nullptr;
    }
  }
  if (json::member(root, "sys", sys_o) && json::isObject(sys_o)) {
    double sr, ss;
    if (num(sys_o, "sunrise", sr)) w.sunrise_min = (int16_t)clockMinutes((long long)sr, w.utc_offset_min);
    if (num(sys_o, "sunset", ss)) w.sunset_min = (int16_t)clockMinutes((long long)ss, w.utc_offset_min);
  }
  out = w;
  return true;
}

bool parseWeatherAuto(const char *format, const char *text, size_t len, Weather &out) {
  if (format && strcmp(format, "openweather") == 0) return parseWeatherOpenWeather(text, len, out);
  if (parseWeather(text, len, out)) return true;
  return parseWeatherOpenWeather(text, len, out);
}

bool parseRainViewerLatest(const char *text, size_t len, char host[64], char path[96], long long &ts) {
  host[0] = 0; path[0] = 0; ts = 0;
  json::Span root = json::parse(text, len), hv, radar_o, past, elem, pv, tv;
  if (!json::isObject(root) || !json::member(root, "host", hv) || !json::string(hv, host, 64)) return false;
  if (strncmp(host, "https://", 8) != 0) { host[0] = 0; return false; }
  if (!json::member(root, "radar", radar_o) || !json::isObject(radar_o)) { host[0] = 0; return false; }
  if (!json::member(radar_o, "past", past) || !json::isArray(past)) { host[0] = 0; return false; }
  const char *it = nullptr;
  bool found = false;
  while (json::element(past, it, elem)) {
    if (!json::isObject(elem)) continue;
    char pbuf[96];
    double td = 0;
    if (json::member(elem, "path", pv) && json::string(pv, pbuf, sizeof pbuf) && pbuf[0] == '/') {
      memcpy(path, pbuf, sizeof pbuf);
      if (json::member(elem, "time", tv) && json::number(tv, td) && isfinite(td)) ts = (long long)td;
      found = true;
    }
  }
  if (!found) host[0] = 0;
  return found;
}

void formatClockTime(char *out, size_t n, int clock_min, bool utc, bool time_12h) {
  if (clock_min < 0) { snprintf(out, n, "--:--"); return; }
  int h = (clock_min / 60) % 24, m = clock_min % 60;
  if (time_12h) {
    int h12 = h % 12;
    if (h12 == 0) h12 = 12;
    snprintf(out, n, "%02d:%02d%s", h12, m, utc ? "Z" : "");
  } else {
    snprintf(out, n, "%02d:%02d%s", h, m, utc ? "Z" : "");
  }
}

MapStyle effectiveMapStyle(const Settings &s, int clock_min, const Weather &wx) {
  if (s.map_schedule == 1) return isNight(2, clock_min, wx, s.map_dark_min, s.map_bright_min) ? MapStyle::Dark : MapStyle::AsIs;
  if (s.map_schedule == 2) return isNight(1, clock_min, wx, 0, 0) ? MapStyle::Dark : MapStyle::AsIs;
  return s.map_style;
}

const char *weatherText(int code, Lang lang) {
  auto pick = [lang](const char *pt, const char *en, const char *es) {
    return lang == Lang::PtBr ? pt : lang == Lang::Es ? es : en;
  };
  switch (code) {
    case 0: return pick("Ceu limpo", "Clear", "Despejado");
    case 1: return pick("Quase limpo", "Mainly clear", "Poco nuboso");
    case 2: return pick("Parcialm. nublado", "Partly cloudy", "Parc. nublado");
    case 3: return pick("Nublado", "Overcast", "Nublado");
    case 45: case 48: return pick("Neblina", "Fog", "Niebla");
    case 51: case 53: case 55: return pick("Chuvisco", "Drizzle", "Llovizna");
    case 56: case 57: return pick("Chuvisco gelado", "Freezing drizzle", "Llovizna helada");
    case 61: return pick("Chuva fraca", "Light rain", "Lluvia debil");
    case 63: return pick("Chuva", "Rain", "Lluvia");
    case 65: return pick("Chuva forte", "Heavy rain", "Lluvia fuerte");
    case 66: case 67: return pick("Chuva gelada", "Freezing rain", "Lluvia helada");
    case 71: return pick("Neve fraca", "Light snow", "Nieve debil");
    case 73: return pick("Neve", "Snow", "Nieve");
    case 75: return pick("Neve forte", "Heavy snow", "Nieve fuerte");
    case 77: return pick("Graos de neve", "Snow grains", "Nieve granular");
    case 80: return pick("Pancadas fracas", "Light showers", "Chubascos deb.");
    case 81: return pick("Pancadas chuva", "Showers", "Chubascos");
    case 82: return pick("Pancadas fortes", "Heavy showers", "Chubascos fte.");
    case 85: case 86: return pick("Pancadas neve", "Snow showers", "Chubascos nieve");
    case 95: return pick("Tempestade", "Thunderstorm", "Tormenta");
    case 96: case 99: return pick("Trovoada/granizo", "Thunder and hail", "Tormenta/granizo");
    default: return "";
  }
}

bool isNight(int mode, int clock_min, const Weather &wx, int start_min, int end_min) {
  if (clock_min < 0) return false;
  if (mode == 1) {
    if (!wx.have || wx.sunrise_min < 0 || wx.sunset_min < 0) return false;
    return clock_min < wx.sunrise_min || clock_min >= wx.sunset_min;
  }
  if (mode == 2) {
    if (start_min == end_min) return false;
    return start_min < end_min ? (clock_min >= start_min && clock_min < end_min) : (clock_min >= start_min || clock_min < end_min);
  }
  return false;
}

// ---- weather pictures, from circles and lines ----
enum class Sky : uint8_t { Sun, Moon, PartSun, PartMoon, Cloud, Fog, Rain, Snow, Storm };
static Sky skyFor(int code, bool day) {
  if (code <= 1) return day ? Sky::Sun : Sky::Moon;
  if (code == 2) return day ? Sky::PartSun : Sky::PartMoon;
  if (code == 3) return Sky::Cloud;
  if (code == 45 || code == 48) return Sky::Fog;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return Sky::Snow;
  if (code >= 95) return Sky::Storm;
  return Sky::Rain;
}
static void drawSun(Canvas &c, float x, float y, float s) {
  c.disc(x, y, 9 * s, COL_HI);
  for (int i = 0; i < 8; i++) {
    float a = i * PI_F / 4, dx = sinf(a), dy = cosf(a);
    c.line(x + dx * 13 * s, y + dy * 13 * s, x + dx * 18 * s, y + dy * 18 * s, COL_HI);
  }
}
static void drawMoon(Canvas &c, float x, float y, float s) {
  c.disc(x, y, 11 * s, rgb(225, 225, 200));
  c.disc(x + 6 * s, y - 4 * s, 10 * s, rgb(0, 0, 0));
}
static void drawCloud(Canvas &c, float x, float y, float s, Color col) {
  c.disc(x - 10 * s, y + 4 * s, 8 * s, col); c.disc(x + 1 * s, y - 3 * s, 11 * s, col); c.disc(x + 12 * s, y + 5 * s, 7 * s, col);
  c.rect((int)(x - 10 * s), (int)(y + 4 * s), (int)(22 * s), (int)(8 * s) + 1, col);
}
static void drawSky(Canvas &c, Sky k, float x, float y, float s) {
  switch (k) {
    case Sky::Sun: drawSun(c, x, y, s); break;
    case Sky::Moon: drawMoon(c, x, y, s); break;
    case Sky::PartSun: drawSun(c, x - 8 * s, y - 7 * s, s * 0.75f); drawCloud(c, x + 3 * s, y + 4 * s, s, COL_CLOUD); break;
    case Sky::PartMoon: drawMoon(c, x - 8 * s, y - 7 * s, s * 0.75f); drawCloud(c, x + 3 * s, y + 4 * s, s, COL_CLOUD); break;
    case Sky::Cloud: drawCloud(c, x, y, s, COL_CLOUD); break;
    case Sky::Fog:
      for (int i = 0; i < 4; i++) { float w = (i % 2 ? 16 : 20) * s, yy = y - 9 * s + i * 6 * s; c.line(x - w, yy, x + w, yy, COL_GREY); }
      break;
    case Sky::Rain:
      drawCloud(c, x, y - 5 * s, s, COL_CLOUD);
      for (int i = -1; i <= 1; i++) c.line(x + i * 9 * s + 2 * s, y + 10 * s, x + i * 9 * s - 2 * s, y + 19 * s, COL_BLUE);
      break;
    case Sky::Snow:
      drawCloud(c, x, y - 5 * s, s, COL_CLOUD);
      for (int i = -1; i <= 1; i++) c.disc(x + i * 9 * s, y + (i ? 13 : 17) * s, 1.8f * s + 0.4f, rgb(255, 255, 255));
      break;
    case Sky::Storm:
      drawCloud(c, x, y - 5 * s, s, COL_GREY);
      c.line(x + 3 * s, y + 8 * s, x - 3 * s, y + 14 * s, COL_HI); c.line(x - 3 * s, y + 14 * s, x + 3 * s, y + 14 * s, COL_HI);
      c.line(x + 3 * s, y + 14 * s, x - 2 * s, y + 21 * s, COL_HI);
      break;
  }
}

static int showTemp(float c, const PageData &d) {
  return (int)lroundf(effTempUnit(d.units, d.units_split, d.temp_unit) == TempUnit::F ? c * 9.0f / 5.0f + 32.0f : c);
}
static float showWindF(float kmh, const PageData &d) {
  WindUnit w = effWindUnit(d.units, d.units_split, d.wind_unit);
  if (w == WindUnit::MatchAircraft) {
    SpeedUnit su = d.units_split ? d.speed_unit : SpeedUnit::Kt;
    w = su == SpeedUnit::Kmh ? WindUnit::Kmh : su == SpeedUnit::Mph ? WindUnit::Mph : WindUnit::Knots;
  }
  return w == WindUnit::Ms ? windMs(kmh) : w == WindUnit::Kmh ? kmh : w == WindUnit::Knots ? kmh * 0.539957f : kmh * 0.621371f;
}
static const char *windUnit(const PageData &d) {
  WindUnit w = effWindUnit(d.units, d.units_split, d.wind_unit);
  if (w == WindUnit::MatchAircraft) {
    SpeedUnit su = d.units_split ? d.speed_unit : SpeedUnit::Kt;
    w = su == SpeedUnit::Kmh ? WindUnit::Kmh : su == SpeedUnit::Mph ? WindUnit::Mph : WindUnit::Knots;
  }
  return w == WindUnit::Ms ? "m/s" : w == WindUnit::Kmh ? "km/h" : w == WindUnit::Knots ? "kt" : "mph";
}
static DistUnit effPageDist(const PageData &d) { return effDistUnit(d.units, d.units_split, d.dist_unit); }
static bool pageMiles(const PageData &d) { return effPageDist(d) == DistUnit::Mi; }
static bool pageNm(const PageData &d) { return effPageDist(d) == DistUnit::Nm; }
static void fmtWindVal(char *out, size_t n, float kmh, const PageData &d) {
  WindUnit w = effWindUnit(d.units, d.units_split, d.wind_unit);
  if (w == WindUnit::Ms) snprintf(out, n, "%.1f %s", (double)showWindF(kmh, d), windUnit(d));
  else snprintf(out, n, "%d %s", (int)lroundf(showWindF(kmh, d)), windUnit(d));
}
static const char *compass(float deg, Lang lang = Lang::En) {
  static const char *const N_EN[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  static const char *const N_PT[] = {"N", "NE", "L", "SE", "S", "SO", "O", "NO"};
  static const char *const N_ES[] = {"N", "NE", "E", "SE", "S", "SO", "O", "NO"};
  const char *const *N = lang == Lang::PtBr ? N_PT : lang == Lang::Es ? N_ES : N_EN;
  int i = (int)floorf((deg + 22.5f) / 45.0f);
  return N[((i % 8) + 8) % 8];
}

static void pageFrame(Canvas &c) {
  c.fill(rgb(0, 0, 0));
  c.ring(CENTRE, CENTRE, RADAR_RADIUS, COL_RING);
}

static void drawWeather(Canvas &c, const PageData &d, Lang lang) {
  auto pick = [lang](const char *pt, const char *en, const char *es) {
    return lang == Lang::PtBr ? pt : lang == Lang::Es ? es : en;
  };
  pageFrame(c);
  const Weather &w = d.wx;
  if (!w.have) {
    c.textCentred(180, 140, pick("Clima", "Weather", "Clima"), 3, COL_TEXT);
    c.textCentred(180, 184,
                  d.wx_wanted ? pick("aguardando previsao", "waiting for the forecast", "esperando el pronostico")
                              : pick("defina sua posicao antes", "set your position first", "define tu posicion antes"),
                  1, COL_DIM);
    return;
  }
  // the wind, as an arrow at the rim flying in from where it blows
  static const char *const NESW_EN[] = {"N", "E", "S", "W"};
  static const char *const NESW_PT[] = {"N", "L", "S", "O"};
  static const char *const NESW_ES[] = {"N", "E", "S", "O"};
  const char *const *NESW = lang == Lang::PtBr ? NESW_PT : lang == Lang::Es ? NESW_ES : NESW_EN;
  for (int i = 0; i < 4; i++) {
    float a = i * PI_F / 2, r = RADAR_RADIUS - 12;
    c.textCentred((int)(CENTRE + sinf(a) * r), (int)(CENTRE - cosf(a) * r) - lineHeight(1) / 2, NESW[i], 1, COL_DIM);
  }
  if (w.wind_kmh >= 1) {
    float a = w.wind_deg * PI_F / 180.0f, sx = sinf(a), sy = -cosf(a), px = -sy, py = sx;
    float tip = RADAR_RADIUS - 44, base = RADAR_RADIUS - 22, tail = RADAR_RADIUS - 6;
    c.triangle(CENTRE + sx * tip, CENTRE + sy * tip, CENTRE + sx * base + px * 9, CENTRE + sy * base + py * 9,
               CENTRE + sx * base - px * 9, CENTRE + sy * base - py * 9, COL_HI);
    c.line(CENTRE + sx * base, CENTRE + sy * base, CENTRE + sx * tail, CENTRE + sy * tail, COL_HI);
  }
  const uint16_t m = d.wx_mask;
  char line[64], wval[24];
  c.textCentred(180, 52, weatherText(w.code, lang), 2, COL_TEXT);
  // the picture and the temperature, side by side and centred as a pair
  const bool want_icon = (m & WX_ICON) != 0, want_temp = (m & WX_TEMP) != 0;
  snprintf(line, sizeof line, "%d\xF8", showTemp(w.temp_c, d));
  const int tw = want_temp ? Canvas::textWidth(line, 3) : 0;
  const int iw = want_icon ? 44 : 0, gap = (want_icon && want_temp) ? 12 : 0;
  const int x0 = 180 - (iw + gap + tw) / 2;
  if (want_icon) drawSky(c, skyFor(w.code, w.is_day), (float)(x0 + 22), 104, 1.0f);
  if (want_temp) c.text(x0 + iw + gap, 84, line, 3, COL_TEXT);
  if (m & WX_FEELS) {
    snprintf(line, sizeof line, "%s %d\xF8", pick("sens.", "feels", "sens."), showTemp(w.feels_c, d));
    c.text(want_temp ? x0 + iw + gap : 180 - Canvas::textWidth(line, 1) / 2, 86 + lineHeight(3), line, 1, COL_GREY);
  }
  if (m & WX_WIND) {
    fmtWindVal(wval, sizeof wval, w.wind_kmh, d);
    snprintf(line, sizeof line, "%s %s", compass(w.wind_deg, lang), wval);
    c.textCentred(180, 142, line, 2, COL_HI);
  }
  if ((m & WX_GUSTS) && w.gust_kmh > w.wind_kmh + 8) {
    fmtWindVal(wval, sizeof wval, w.gust_kmh, d);
    snprintf(line, sizeof line, "%s %s", pick("raj.", "gusts", "rach."), wval);
    c.textCentred(180, 144 + lineHeight(2), line, 1, COL_AMBER);
  }
  int ry = 176;
  if ((m & (WX_CLOUD | WX_HUMIDITY)) != 0) {
    int k = 0; line[0] = 0;
    if (m & WX_CLOUD) k += snprintf(line + k, sizeof line - k, "%s %d%%", pick("Nuvens", "Cloud", "Nubes"), (int)w.cloud);
    if ((m & WX_CLOUD) && (m & WX_HUMIDITY)) k += snprintf(line + k, sizeof line - k, "  ");
    if (m & WX_HUMIDITY) snprintf(line + k, sizeof line - k, "%s %d%%", pick("Umid.", "Humidity", "Humed."), (int)w.humidity);
    c.textCentred(180, ry, line, 1, COL_TEXT);
    ry += 13;
  }
  if ((m & (WX_PRECIP | WX_PRESSURE)) != 0) {
    int k = 0; line[0] = 0;
    if (m & WX_PRECIP) {
      if (d.precip_unit == PrecipUnit::In) k += snprintf(line + k, sizeof line - k, "%s %.2f in", pick("Chuva", "Rain", "Lluvia"), (double)inchesOf(w.rain_mm));
      else k += snprintf(line + k, sizeof line - k, "%s %.1f mm", pick("Chuva", "Rain", "Lluvia"), (double)w.rain_mm);
    }
    if ((m & WX_PRECIP) && (m & WX_PRESSURE)) k += snprintf(line + k, sizeof line - k, "   ");
    if (m & WX_PRESSURE) snprintf(line + k, sizeof line - k, "%d hPa", (int)lroundf(w.pressure_hpa));
    c.textCentred(180, ry, line, 1, COL_TEXT);
    ry += 13;
  }
  if ((m & WX_VISIBILITY) && w.visibility_m >= 0) {
    const float vkm = w.visibility_m / 1000.0f;
    if (pageMiles(d)) snprintf(line, sizeof line, "%s %.1f mi", pick("Visib.", "Vis.", "Vis."), (double)milesOf(vkm));
    else if (pageNm(d)) snprintf(line, sizeof line, "%s %.1f nm", pick("Visib.", "Vis.", "Vis."), (double)nmOf(vkm));
    else snprintf(line, sizeof line, "%s %.1f km", pick("Visib.", "Vis.", "Vis."), (double)vkm);
    c.textCentred(180, ry, line, 1, COL_TEXT);
    ry += 13;
  }
  if ((m & WX_SUN) && w.sunrise_min >= 0 && w.sunset_min >= 0) {
    char sr[12], ss[12];
    formatClockTime(sr, sizeof sr, w.sunrise_min, false, d.time_12h);
    formatClockTime(ss, sizeof ss, w.sunset_min, false, d.time_12h);
    if (lang == Lang::PtBr) snprintf(line, sizeof line, "Nascer %s  Por %s", sr, ss);
    else if (lang == Lang::Es) snprintf(line, sizeof line, "Orto %s  Ocaso %s", sr, ss);
    else snprintf(line, sizeof line, "Sunrise %s   Sunset %s", sr, ss);
    c.textCentred(180, ry, line, 1, COL_BLUE);
  }
  if (m & WX_FORECAST) {
    c.blendRect(84, 229, 192, 1, COL_RING, 255);
    static const char *const DAYS_EN[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const DAYS_PT[] = {"Dom", "Seg", "Ter", "Qua", "Qui", "Sex", "Sab"};
    static const char *const DAYS_ES[] = {"Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"};
    const char *const *DAYS = lang == Lang::PtBr ? DAYS_PT : lang == Lang::Es ? DAYS_ES : DAYS_EN;
    for (int i = 0; i < w.days; i++) {
      const WeatherDay &day = w.day[i];
      const int x = 180 + (i - 1) * 66 + (w.days == 2 ? 33 : 0);
      c.textCentred(x, 236, i == 0 ? pick("Hoje", "Today", "Hoy") : day.weekday >= 0 ? DAYS[day.weekday] : "", 1, COL_DIM);
      drawSky(c, skyFor(day.code, true), (float)x, 262, 0.5f);
      snprintf(line, sizeof line, "%d / %d\xF8", showTemp(day.hi_c, d), showTemp(day.lo_c, d));
      c.textCentred(x, 277, line, 1, COL_TEXT);
      if (day.rain_pct >= 0) { snprintf(line, sizeof line, "%d%%", (int)day.rain_pct); c.textCentred(x, 290, line, 1, COL_BLUE); }
    }
  }
}

// ---- aircraft seen lately ----
void Sightings::note(const Radar &r, long long unix_now, uint32_t now_ms) {
  for (int i = 0; i < r.count; i++) {
    const Aircraft &a = r.ac[i];
    if (!a.hex[0] || a.on_ground) continue;
    const float km = (float)distanceKm(r.home_lat, r.home_lon, a.lat, a.lon);
    Sighting *s = nullptr;
    for (int k = 0; k < n; k++)
      if (strcmp(e[k].hex, a.hex) == 0 && now_ms - e[k].last_ms < 30UL * 60UL * 1000UL) { s = &e[k]; break; }   // back after half an hour is a new visit
    if (!s) {
      if (n < SIGHTINGS) s = &e[n++];
      else { s = &e[0]; for (int k = 1; k < n; k++) if ((int32_t)(e[k].last_ms - s->last_ms) < 0) s = &e[k]; }
      *s = Sighting();
      memcpy(s->hex, a.hex, sizeof s->hex);
      s->min_km = 1e9f;
    }
    s->last = unix_now; s->last_ms = now_ms;
    if (a.callsign[0]) memcpy(s->callsign, a.callsign, sizeof s->callsign);
    if (a.type[0]) memcpy(s->type, a.type, sizeof s->type);
    if (a.origin[0] && a.dest[0]) { memcpy(s->origin, a.origin, sizeof s->origin); memcpy(s->dest, a.dest, sizeof s->dest); }
    if (km < s->min_km) { s->min_km = km; s->alt_ft = a.alt_ft; s->closest_at = unix_now; }
  }
}

void boardAirport(const PageData &d, char out[5]) {
  out[0] = 0;
  if (d.airport[0]) { snprintf(out, 5, "%s", d.airport); return; }
  int best = 0;                                         // nothing chosen: the airport most of the traffic uses
  const Sightings &s = d.seen;
  for (int i = 0; i < s.n * 2; i++) {
    const char *code = i % 2 ? s.e[i / 2].dest : s.e[i / 2].origin;
    if (!code[0]) continue;
    int count = 0;
    for (int k = 0; k < s.n; k++) count += (strcmp(s.e[k].origin, code) == 0) + (strcmp(s.e[k].dest, code) == 0);
    if (count > best) { best = count; snprintf(out, 5, "%s", code); }
  }
}

static void timeText(long long unix_s, int offset_min, bool time_12h, char out[12]) {
  int m = clockMinutes(unix_s, offset_min);
  formatClockTime(out, 12, m, false, time_12h);
}
// The entries that pass `want`, newest first by `when`. Returns how many, up to max.
template <typename Want, typename When>
static int newest(const Sightings &s, const Sighting **out, int max, Want want, When when) {
  int n = 0;
  bool used[SIGHTINGS] = {};
  while (n < max) {
    int best = -1;
    for (int i = 0; i < s.n; i++)
      if (!used[i] && want(s.e[i]) && (best < 0 || when(s.e[i]) > when(s.e[best]))) best = i;
    if (best < 0) break;
    used[best] = true; out[n++] = &s.e[best];
  }
  return n;
}

static void drawBoard(Canvas &c, const PageData &d, Lang lang) {
  auto pick = [lang](const char *pt, const char *en, const char *es) {
    return lang == Lang::PtBr ? pt : lang == Lang::Es ? es : en;
  };
  pageFrame(c);
  char ap[5], line[64], hm[12];
  boardAirport(d, ap);
  if (!ap[0]) {
    c.textCentred(180, 140, pick("Painel do aeroporto", "Airport board", "Panel aeropuerto"), 2, COL_TEXT);
    c.textCentred(180, 172, pick("sem voos com rota conhecida", "no flights with a known route yet", "sin vuelos con ruta conocida"), 1, COL_DIM);
    return;
  }
  snprintf(line, sizeof line, "%s", ap);
  c.textCentred(180, 40, line, 3, COL_HI);
  c.textCentred(180, 42 + lineHeight(3), pick("chegadas e partidas vistas", "arrivals and departures seen", "llegadas y salidas vistas"), 1, COL_DIM);
  const Sighting *rows[7];
  int n = newest(d.seen, rows, 7, [&](const Sighting &s) { return strcmp(s.origin, ap) == 0 || strcmp(s.dest, ap) == 0; },
                 [](const Sighting &s) { return (int32_t)s.last_ms; });
  if (!n) c.textCentred(180, 160, pick("nenhum recente", "none lately", "ninguno reciente"), 1, COL_DIM);
  for (int i = 0; i < n; i++) {
    const Sighting &s = *rows[i];
    const bool arriving = strcmp(s.dest, ap) == 0;
    timeText(s.last, d.utc_offset_min, d.time_12h, hm);
    snprintf(line, sizeof line, "%s %s %s %s", hm, s.callsign[0] ? s.callsign : s.hex,
             arriving ? pick("de", "from", "de") : pick("para", "to", "a"), arriving ? s.origin : s.dest);
    c.textCentred(180, 92 + i * 26, line, 2, arriving ? COL_BLUE : COL_AMBER);
  }
}

static void drawLog(Canvas &c, const Settings &set, const PageData &d) {
  const Lang lang = set.lang;
  auto pick = [lang](const char *pt, const char *en, const char *es) {
    return lang == Lang::PtBr ? pt : lang == Lang::Es ? es : en;
  };
  pageFrame(c);
  char line[64], hm[12];
  c.textCentred(180, 40, pick("Sobrevoo", "Overhead", "Sobrevuelo"), 3, COL_HI);
  if (pageMiles(d)) {
    if (lang == Lang::PtBr) snprintf(line, sizeof line, "passaram a ate %.1f mi", (double)milesOf(d.overhead_km));
    else if (lang == Lang::Es) snprintf(line, sizeof line, "pasaron a %.1f mi", (double)milesOf(d.overhead_km));
    else snprintf(line, sizeof line, "passed within %.1f mi", (double)milesOf(d.overhead_km));
  } else if (pageNm(d)) {
    if (lang == Lang::PtBr) snprintf(line, sizeof line, "passaram a ate %.1f nm", (double)nmOf(d.overhead_km));
    else if (lang == Lang::Es) snprintf(line, sizeof line, "pasaron a %.1f nm", (double)nmOf(d.overhead_km));
    else snprintf(line, sizeof line, "passed within %.1f nm", (double)nmOf(d.overhead_km));
  } else {
    if (lang == Lang::PtBr) snprintf(line, sizeof line, "passaram a ate %g km", (double)d.overhead_km);
    else if (lang == Lang::Es) snprintf(line, sizeof line, "pasaron a %g km", (double)d.overhead_km);
    else snprintf(line, sizeof line, "passed within %g km", (double)d.overhead_km);
  }
  c.textCentred(180, 42 + lineHeight(3), line, 1, COL_DIM);
  const Sighting *rows[5];
  int n = newest(d.seen, rows, 5, [&](const Sighting &s) { return s.min_km <= d.overhead_km; }, [](const Sighting &s) { return (int32_t)s.last_ms; });
  if (!n) c.textCentred(180, 160, pick("nada ainda", "nothing yet", "nada aun"), 1, COL_DIM);
  for (int i = 0; i < n; i++) {
    const Sighting &s = *rows[i];
    const int y = 90 + i * 40;
    timeText(s.closest_at, d.utc_offset_min, d.time_12h, hm);
    snprintf(line, sizeof line, "%s %s %s", hm, s.callsign[0] ? s.callsign : s.hex, typeShown(set, s.type));
    c.textCentred(180, y, line, 2, COL_TEXT);
    char level[16];
    levelText(set, s.alt_ft, level, sizeof level);
    int k = pageMiles(d) ? snprintf(line, sizeof line, "%s  %.1f mi", level, (double)milesOf(s.min_km))
            : pageNm(d) ? snprintf(line, sizeof line, "%s  %.1f nm", level, (double)nmOf(s.min_km))
                        : snprintf(line, sizeof line, "%s  %.1f km", level, (double)s.min_km);
    if (s.origin[0] && s.dest[0]) snprintf(line + k, sizeof line - k, "  %s > %s", s.origin, s.dest);
    c.textCentred(180, y + lineHeight(2) + 2, line, 1, COL_BLUE);
  }
}

void drawPage(Canvas &c, const Radar &r, const PageData &d) {
  switch ((Page)r.page) {
    case Page::Weather: drawWeather(c, d, r.set.lang); break;
    case Page::Board: drawBoard(c, d, r.set.lang); break;
    case Page::Log: drawLog(c, r.set, d); break;
    default: break;
  }
}

// ---- unusual visitors ----
bool typeListed(const char *list, const char *type) {
  size_t n = strlen(type);
  if (!n) return false;
  for (const char *p = list; *p;) {
    const char *end = strchr(p, ',');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len == n && strncmp(p, type, n) == 0) return true;
    if (!end) break;
    p = end + 1;
  }
  return false;
}

bool watchlistMatch(const char *watchlist, const char *callsign, const char *hex) {
  if (!watchlist || !watchlist[0]) return false;
  auto eqCI = [](const char *a, const char *b, size_t len) {
    if (strlen(b) != len) return false;
    for (size_t i = 0; i < len; i++) {
      char ca = (a[i] >= 'a' && a[i] <= 'z') ? (char)(a[i] - 32) : a[i];
      char cb = (b[i] >= 'a' && b[i] <= 'z') ? (char)(b[i] - 32) : b[i];
      if (ca != cb) return false;
    }
    return true;
  };
  for (const char *p = watchlist; *p;) {
    const char *end = strchr(p, ',');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len > 0 && ((callsign && callsign[0] && eqCI(p, callsign, len)) || (hex && hex[0] && eqCI(p, hex, len)))) return true;
    if (!end) break;
    p = end + 1;
  }
  return false;
}

static bool isJumboType(const char *t) {
  return strcmp(t, "A388") == 0 || strcmp(t, "B744") == 0 || strcmp(t, "B748") == 0 ||
         strcmp(t, "B742") == 0 || strcmp(t, "A124") == 0 || strcmp(t, "A225") == 0;
}

void Visitors::check(Radar &r, const char *types, bool helicopters, uint32_t now, const char *watchlist, uint8_t alert_mask, uint8_t alert_seconds) {
  bool busy = until && (int32_t)(now - until) < 0;
  for (int i = 0; i < r.count; i++) {
    const Aircraft &a = r.ac[i];
    float x, y;
    if (!a.hex[0] || a.on_ground || !r.project(a, x, y)) continue;
    const bool watched = watchlistMatch(watchlist, a.callsign, a.hex);
    const bool jumbo = (alert_mask & ALERT_JUMBO) && isJumboType(a.type);
    const bool mil = (alert_mask & ALERT_RARE_MIL) && a.shape == Shape::Military;
    const bool heli = (helicopters || (alert_mask & ALERT_HELI)) && a.shape == Shape::Heli;
    const bool heavy = (alert_mask & ALERT_HEAVY) && a.shape == Shape::Wide;
    const bool listed = (alert_mask & ALERT_RARE_MIL) && typeListed(types, a.type);
    const bool arrival = (alert_mask & ALERT_ARRIVALS) != 0;
    if (!watched && !jumbo && !mil && !heli && !heavy && !listed && !arrival) continue;
    bool known = false;
    for (int k = 0; k < 16; k++)
      if (strcmp(seen[k], a.hex) == 0 && now - seen_ms[k] < 60UL * 60UL * 1000UL) { seen_ms[k] = now; known = true; }   // still about: not news
    if (known) continue;
    memcpy(seen[next], a.hex, sizeof seen[next]); seen_ms[next] = now; next = (next + 1) % 16;
    if (busy) continue;                                 // one notice at a time; the others are simply marked as seen
    const char *name = a.callsign[0] ? a.callsign : a.hex;
    const char *type = typeShown(r.set, a.type);
    if (strlen(type) + strlen(name) > 17) type = a.type;   // the heading is one line of the notice: a long name gives way to the code
    if (watched) snprintf(line1, sizeof line1, "%s %.10s", r.set.lang == Lang::En ? "WATCH" : "ALERTA", name);
    else if (listed) snprintf(line1, sizeof line1, "%.14s %.8s", type, name);
    else if (jumbo) snprintf(line1, sizeof line1, "JUMBO %.10s", name);
    else if (mil) snprintf(line1, sizeof line1, "%s %.8s", r.set.lang == Lang::En ? "MILITARY" : "MILITAR", name);
    else if (heli) snprintf(line1, sizeof line1, "%s %.8s", r.set.lang == Lang::En ? "HELICOPTER" : "HELICOPTERO", name);
    else if (heavy) snprintf(line1, sizeof line1, "%s %.8s", r.set.lang == Lang::En ? "HEAVY" : "PESADO", name);
    else snprintf(line1, sizeof line1, "%.14s %.8s", type[0] ? type : (r.set.lang == Lang::En ? "ARRIVAL" : "CHEGADA"), name);
    const double kx = 111.32 * cos(r.home_lat * 3.14159265358979 / 180.0);
    float east = (float)((a.lon - r.home_lon) * kx), north = (float)((a.lat - r.home_lat) * 110.57);
    float bearing = atan2f(east, north) * 180.0f / PI_F;
    int km = (int)lroundf(sqrtf(east * east + north * north));
    int k = 0;
    if (!listed && a.type[0]) k = snprintf(line2, sizeof line2, "%.14s  ", typeShown(r.set, a.type));
    char level[16];
    levelText(r.set, a.alt_ft, level, sizeof level);
    const bool miles = useMiles(r.set), nm = useNm(r.set);
    const int far = miles ? distanceMiles((float)km) : nm ? distanceNm((float)km) : km;
    const char *du = miles ? "mi" : nm ? "nm" : "km";
    snprintf(line2 + k, sizeof line2 - k, "%d %s %s  %s", far > 999 ? 999 : far, du, compass(bearing, r.set.lang), level);
    uint32_t dur = (uint32_t)(alert_seconds < 5 ? 5 : alert_seconds > 60 ? 60 : alert_seconds) * 1000UL;
    until = (now + dur) | 1; forced = false;
    busy = true;
    r.selected = i; r.last_cycle_ms = now;              // and the highlight goes to it
  }
}

void Visitors::tick(Radar &r, uint32_t now, bool enabled) {
  if (!until) return;
  if ((!enabled && !forced) || (int32_t)(now - until) >= 0) { until = 0; forced = false; return; }
  if (r.alert[0]) return;                               // an emergency has the space
  snprintf(r.alert, sizeof r.alert, "%s", line1);
  snprintf(r.alert2, sizeof r.alert2, "%s", line2);
  r.alert_style = 1;
}

void Visitors::say(const char *first, const char *second, uint32_t now, uint32_t for_ms) {
  snprintf(line1, sizeof line1, "%s", first);
  snprintf(line2, sizeof line2, "%s", second);
  until = (now + for_ms) | 1; forced = true;
}

}  // namespace rm
