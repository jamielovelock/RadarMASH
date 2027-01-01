// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/config.h"
#include "../core/control.h"
#include "../core/json.h"
#include "test.h"
#include <stdio.h>
#include <string.h>
#include <string>

using namespace rm;

namespace {
bool load(Config &c, const char *json) { return configFromJson(json, strlen(json), c); }
std::string dump(const Config &c) { char buf[CONFIG_JSON_MAX]; size_t n = configToJson(c, buf, sizeof buf); return std::string(buf, n); }
}  // namespace

TEST(config_defaults_are_safe) {
  Config c;
  CHECK(!c.home_set && !c.live && !c.wantsLive());
  CHECK(strcmp(c.feed_url, FEED_ADSB_FI) == 0 && strcmp(c.map_url, MAP_OSM) == 0);
  CHECK(c.brightness == 100 && c.refresh_s == 5 && c.set.max_aircraft == 10);
}

TEST(config_survives_a_round_trip) {
  Config a;
  a.set.sweep = false; a.set.card = true; a.set.map_style = MapStyle::Green; a.set.map_brightness = 80; a.set.max_aircraft = 25;
  a.home_set = true; a.home_lat = -33.94611; a.home_lon = 151.17722; a.range_km = 80; a.live = true; a.refresh_s = 12;
  a.include_ground = true; a.brightness = 40;
  snprintf(a.feed_url, sizeof a.feed_url, "%s", FEED_ADSB_LOL);
  snprintf(a.map_url, sizeof a.map_url, "https://tiles.example.org/dark/{z}/{x}/{y}.png?key=abc");
  snprintf(a.map_credit, sizeof a.map_credit, "(c) Example \"Maps\"");
  std::string text = dump(a);
  CHECK(!text.empty());
  CHECK(json::isObject(json::parse(text.data(), text.size())));   // it is valid JSON, quotes and all
  Config b;
  CHECK(configFromJson(text.data(), text.size(), b));
  CHECK(dump(b) == text);
  CHECK(b.set.sweep == false && b.set.card == true && b.set.map_style == MapStyle::Green && b.set.max_aircraft == 25);
  CHECK(b.home_set && b.wantsLive());
  CHECK_NEAR(b.home_lat, -33.94611, 1e-5); CHECK_NEAR(b.home_lon, 151.17722, 1e-5);
  CHECK(strcmp(b.map_credit, "(c) Example \"Maps\"") == 0 && strcmp(b.map_url, a.map_url) == 0);
}

TEST(config_changes_only_what_is_sent) {
  Config c;
  c.set.trails = false; c.range_km = 80; c.brightness = 30;
  CHECK(load(c, "{\"sweep\":false}"));
  CHECK(c.set.sweep == false && c.set.trails == false && c.range_km == 80 && c.brightness == 30);
  CHECK(load(c, "{\"brightness\":75,\"an_unknown_setting\":123,\"tag_speed\":true}"));
  CHECK(c.brightness == 75 && c.set.tag_speed && c.set.sweep == false);
  CHECK(load(c, "{}"));
  CHECK(c.brightness == 75);
}

TEST(config_clamps_and_ignores_nonsense) {
  Config c;
  CHECK(load(c, "{\"brightness\":0,\"refresh_s\":0,\"max_aircraft\":9999,\"map_brightness\":-5,\"map_style\":7,\"range_km\":1e9}"));
  CHECK(c.brightness == 0 && c.refresh_s == 1 && c.set.max_aircraft == MAX_AIRCRAFT && c.set.map_brightness == 0);
  CHECK(load(c, "{\"brightness\":-5}") && c.brightness == 0);
  CHECK((int)c.set.map_style == (int)MapStyle::Count - 1 && c.range_km == 400);
  Config d;
  CHECK(load(d, "{\"brightness\":\"bright\",\"sweep\":1,\"refresh_s\":null,\"live\":\"yes\",\"range_km\":[40]}"));   // wrong types: left alone
  CHECK(d.brightness == 100 && d.set.sweep == true && d.refresh_s == 5 && !d.live && d.range_km == 40);
  CHECK(!load(d, "") && !load(d, "[1,2]") && !load(d, "not json") && !load(d, "{\"sweep\":fal"));
  CHECK(d.set.sweep == true);
}

TEST(config_home_needs_a_real_pair) {
  Config c;
  CHECK(load(c, "{\"home_lat\":53.5}"));               // half a position is not a position
  CHECK(!c.home_set && c.home_lat == 51.0);
  CHECK(load(c, "{\"home_lat\":95,\"home_lon\":10}"));  // out of range is refused, not clamped to somewhere else
  CHECK(!c.home_set);
  CHECK(load(c, "{\"home_lat\":-45.5,\"home_lon\":170.25,\"live\":true}"));
  CHECK(c.home_set && c.wantsLive() && c.home_lat == -45.5 && c.home_lon == 170.25);
  CHECK(load(c, "{\"home_set\":false}"));               // forget it again
  CHECK(!c.home_set && !c.wantsLive() && c.live);
}

TEST(config_only_accepts_real_web_addresses) {
  Config c;
  const char *bad[] = {"{\"map_url\":\"javascript:alert(1)\"}", "{\"map_url\":\"ftp://x/{z}\"}", "{\"map_url\":\"\"}", "{\"map_url\":\"https://a b/{z}\"}",
                       "{\"feed_url\":\"file:///etc/passwd\"}", "{\"feed_url\":42}"};
  for (const char *t : bad) CHECK(load(c, t));
  CHECK(strcmp(c.map_url, MAP_OSM) == 0 && strcmp(c.feed_url, FEED_ADSB_FI) == 0);
  std::string too_long = "{\"map_url\":\"https://example.org/" + std::string(200, 'a') + "\"}";
  CHECK(load(c, too_long.c_str()));
  CHECK(strcmp(c.map_url, MAP_OSM) == 0);               // too long to store: keep the old one rather than half of the new
  CHECK(load(c, "{\"map_url\":\"http://tiles.local/{z}/{x}/{y}.png\",\"map_credit\":\"A very long credit line that will not fit\"}"));
  CHECK(strcmp(c.map_url, "http://tiles.local/{z}/{x}/{y}.png") == 0);
  CHECK(strlen(c.map_credit) == sizeof c.map_credit - 1);
  CHECK(load(c, "{\"feed_url\":\"http://192.0.2.10:8080/v2/stream/{lat}/{lon}/{nm}\",\"refresh_s\":1}"));
  CHECK(strcmp(c.feed_url, "http://192.0.2.10:8080/v2/stream/{lat}/{lon}/{nm}") == 0 && c.refresh_s == 1);
  CHECK(load(c, "{\"feed_url\":\"http://192.0.2.10:8080/v2/point/{lat}/{lon}/{nm}\"}"));
  CHECK(strcmp(c.feed_url, "http://192.0.2.10:8080/v2/point/{lat}/{lon}/{nm}") == 0);
  CHECK(strcmp(c.feed_proto, "auto") == 0);
  CHECK(load(c, "{\"feed_proto\":\"sse\"}") && strcmp(c.feed_proto, "sse") == 0);
  CHECK(load(c, "{\"feed_proto\":\"ws\"}") && strcmp(c.feed_proto, "sse") == 0);   // unsupported protocol ignored
  CHECK(load(c, "{\"feed_proto\":\"http\"}") && strcmp(c.feed_proto, "http") == 0);
  // Feed/map API tokens: saved to disk JSON, never leaked to web-page JSON, spaces/newlines rejected.
  CHECK(load(c, "{\"feed_auth\":\"x-api-key\",\"feed_key\":\"abc-123_XYZ\",\"map_key\":\"tok.999\"}"));
  CHECK(strcmp(c.feed_auth, "x-api-key") == 0 && strcmp(c.feed_key, "abc-123_XYZ") == 0 && strcmp(c.map_key, "tok.999") == 0);
  CHECK(load(c, "{\"feed_auth\":\"bad\",\"feed_key\":\"has space\",\"map_key\":\"bad\\nkey\"}"));
  CHECK(strcmp(c.feed_auth, "x-api-key") == 0 && strcmp(c.feed_key, "abc-123_XYZ") == 0 && strcmp(c.map_key, "tok.999") == 0);
  char web[CONFIG_JSON_MAX], disk[CONFIG_JSON_MAX];
  CHECK(configToJson(c, web, sizeof web, false) > 0 && configToJson(c, disk, sizeof disk, true) > 0);
  CHECK(strstr(web, "abc-123_XYZ") == nullptr && strstr(web, "tok.999") == nullptr);
  CHECK(strstr(web, "\"feed_key_set\":true") != nullptr && strstr(web, "\"map_key_set\":true") != nullptr);
  CHECK(strstr(disk, "\"feed_key\":\"abc-123_XYZ\"") != nullptr && strstr(disk, "\"map_key\":\"tok.999\"") != nullptr);
  CHECK(load(c, "{\"clock_size\":3,\"clock_x\":90,\"clock_y\":24,\"clock_style\":2,\"clock_color\":\"#ffaa00\",\"clock_bg_color\":\"#112233\"}"));
  CHECK(c.set.clocks[0].size == 24 && c.set.clocks[0].x == 90 && c.set.clocks[0].y == 24 && c.set.clocks[0].style == 2);
  CHECK(c.set.clocks[0].color == 0xFFAA00u && c.set.clocks[0].bg_color == 0x112233u);
  CHECK(load(c, "{\"clock_size\":1}") && c.set.clocks[0].size == 10);
  CHECK(load(c, "{\"clock_size\":2}") && c.set.clocks[0].size == 16);
  CHECK(load(c, "{\"clock_size\":28}") && c.set.clocks[0].size == 28);
  CHECK(load(c, "{\"clock_size\":99,\"clock_x\":999,\"clock_y\":-5,\"clock_style\":7,\"clock_color\":\"nothex\"}"));
  CHECK(c.set.clocks[0].size == 40 && c.set.clocks[0].x == 359 && c.set.clocks[0].y == 0 && c.set.clocks[0].style == 2 && c.set.clocks[0].color == 0xFFAA00u);
  CHECK(load(c, "{\"clock_size\":0}") && c.set.clocks[0].size == 10);
  CHECK(dump(c).find("\"clock_color\":\"#ffaa00\"") != std::string::npos);
  // Independent per-page clocks (radar, weather, board, log) + lang + card_avoid_clock.
  Config p;
  CHECK(p.set.lang == Lang::PtBr && p.set.card_avoid_clock);
  CHECK(load(p, "{\"lang\":\"es\",\"card_avoid_clock\":false,\"clocks\":[{\"enabled\":true,\"size\":18,\"x\":180,\"y\":310,\"style\":0,\"color\":\"#8cffbe\",\"bg_color\":\"#000e08\"},{\"enabled\":false,\"size\":22,\"x\":120,\"y\":40,\"style\":1,\"color\":\"#ffffff\",\"bg_color\":\"#000000\"},{\"enabled\":true,\"size\":14,\"x\":220,\"y\":300,\"style\":2,\"color\":\"#ffaa00\",\"bg_color\":\"#111111\"},{\"enabled\":true,\"size\":30,\"x\":180,\"y\":180,\"style\":0,\"color\":\"#00ff00\",\"bg_color\":\"#002200\"}]}"));
  CHECK(p.set.lang == Lang::Es && !p.set.card_avoid_clock);
  CHECK(p.set.clocks[0].size == 18 && !p.set.clocks[1].enabled && p.set.clocks[1].size == 22 && p.set.clocks[2].style == 2 && p.set.clocks[3].size == 30);
  std::string pj = dump(p);
  Config p2;
  CHECK(configFromJson(pj.data(), pj.size(), p2));
  CHECK(p2.set.lang == Lang::Es && !p2.set.card_avoid_clock && !p2.set.clocks[1].enabled && p2.set.clocks[3].size == 30);
  // Legacy v1 saved file (no "clocks" array) migrates flat clock settings across all 4 pages.
  Config leg;
  CHECK(load(leg, "{\"v\":1,\"clock\":true,\"clock_size\":3,\"clock_x\":150,\"clock_y\":50,\"clock_style\":2,\"clock_color\":\"#ff00ff\",\"clock_bg_color\":\"#010203\"}"));
  for (int i = 0; i < CLOCK_PAGES; i++)
    CHECK(leg.set.clocks[i].size == 24 && leg.set.clocks[i].x == 150 && leg.set.clocks[i].y == 50 && leg.set.clocks[i].style == 2 && leg.set.clocks[i].color == 0xFF00FFu);
  // Language aliases and invalid values.
  CHECK(load(leg, "{\"lang\":\"en-US\"}") && leg.set.lang == Lang::En);
  CHECK(load(leg, "{\"lang\":\"pt_BR\"}") && leg.set.lang == Lang::PtBr);
  CHECK(load(leg, "{\"lang\":\"xx-YY\"}") && leg.set.lang == Lang::PtBr);
  CHECK(load(c, "{\"feed_key\":\"\",\"map_key\":\"\"}") && c.feed_key[0] == 0 && c.map_key[0] == 0);
  // Independent units survive round-trip and override legacy preset cleanly.
  Config u;
  CHECK(load(u, "{\"temp_unit\":0,\"wind_unit\":2,\"dist_unit\":1}"));
  CHECK(u.set.units_split && u.set.temp_unit == TempUnit::C && u.set.wind_unit == WindUnit::Knots && u.set.dist_unit == DistUnit::Mi);
  CHECK(useMiles(u.set));
  std::string uj = dump(u);
  Config u2;
  CHECK(configFromJson(uj.data(), uj.size(), u2));
  CHECK(u2.set.units_split && u2.set.temp_unit == TempUnit::C && u2.set.wind_unit == WindUnit::Knots && u2.set.dist_unit == DistUnit::Mi);
}

TEST(config_sweep_speed_and_map_detail) {
  Config c;
  CHECK(c.set.sweep_seconds == 4 && c.set.map_detail == 0);
  CHECK(load(c, "{\"sweep_seconds\":12,\"map_detail\":1}"));
  CHECK(c.set.sweep_seconds == 12 && c.set.map_detail == 1);
  Config d;
  std::string text = dump(c);
  CHECK(configFromJson(text.data(), text.size(), d) && d.set.sweep_seconds == 12 && d.set.map_detail == 1);
  CHECK(load(c, "{\"sweep_seconds\":0,\"map_detail\":9}"));
  CHECK(c.set.sweep_seconds == 2 && c.set.map_detail == 1);     // clamped to what the radar can do
  CHECK(c.set.sweep_glow == 100);
  CHECK(load(c, "{\"sweep_glow\":25}") && c.set.sweep_glow == 25);
  CHECK(load(c, "{\"sweep_glow\":400}") && c.set.sweep_glow == 100);
}

TEST(config_certificate_checking_is_on_unless_turned_off) {
  Config c;
  CHECK(c.verify_certs);
  CHECK(dump(c).find("\"verify_certs\":true") != std::string::npos);
  CHECK(load(c, "{\"verify_certs\":\"no\"}") && c.verify_certs);     // only a real false turns it off
  CHECK(load(c, "{\"verify_certs\":false}") && !c.verify_certs);
  Config d;
  std::string text = dump(c);
  CHECK(configFromJson(text.data(), text.size(), d) && !d.verify_certs);
}

TEST(config_font_is_stored_by_name) {
  Config c;
  CHECK(dump(c).find("\"font\":\"classic\"") != std::string::npos);
  CHECK(load(c, "{\"font\":\"b612mono\"}"));
  CHECK(c.set.font == fontIndex("b612mono") && c.set.font > 0);
  CHECK(dump(c).find("\"font\":\"b612mono\"") != std::string::npos);
  CHECK(load(c, "{\"font\":\"a-font-from-a-newer-version\"}") && load(c, "{\"font\":3}"));
  CHECK(c.set.font == fontIndex("b612mono"));               // unknown: keep what we have
  c.set.font = 200;                                         // a corrupt index never escapes into the JSON
  CHECK(dump(c).find("\"font\":\"classic\"") != std::string::npos);
}

TEST(config_json_fits_its_buffer) {
  Config c;
  memset(c.feed_url, 'x', sizeof c.feed_url - 1); c.feed_url[sizeof c.feed_url - 1] = 0;
  memset(c.map_url, '"', sizeof c.map_url - 1); c.map_url[sizeof c.map_url - 1] = 0;         // every character needs escaping
  memset(c.map_credit, '\\', sizeof c.map_credit - 1); c.map_credit[sizeof c.map_credit - 1] = 0;
  c.home_lat = -89.99999; c.home_lon = -179.99999; c.range_km = 400; c.refresh_s = 300;
  char buf[CONFIG_JSON_MAX];
  size_t n = configToJson(c, buf, sizeof buf);
  CHECK(n > 0 && n < sizeof buf && buf[n] == 0);
  CHECK(json::isObject(json::parse(buf, n)));
  char tiny[40];
  CHECK(configToJson(c, tiny, sizeof tiny) == 0 && tiny[0] == 0);   // too small: says so, writes nothing misleading
  CHECK(configToJson(c, nullptr, 0) == 0);
}

TEST(wifi_request_is_checked) {
  char ssid[33], pass[65];
  const char *good = "{\"ssid\":\"Home Network\",\"pass\":\"correct horse\"}";
  CHECK(parseWifiRequest(good, strlen(good), ssid, pass));
  CHECK(strcmp(ssid, "Home Network") == 0 && strcmp(pass, "correct horse") == 0);
  const char *open = "{\"ssid\":\"Cafe\"}";
  CHECK(parseWifiRequest(open, strlen(open), ssid, pass) && pass[0] == 0);
  const char *quoted = "{\"ssid\":\"Bob\\\"s \\\\ net\",\"pass\":\"\"}";
  CHECK(parseWifiRequest(quoted, strlen(quoted), ssid, pass) && strcmp(ssid, "Bob\"s \\ net") == 0);
  const char *bad[] = {"", "[]", "{\"pass\":\"12345678\"}", "{\"ssid\":\"\"}", "{\"ssid\":\"x\",\"pass\":\"short\"}",
                       "{\"ssid\":\"this network name is far too long to be real\"}", "{\"ssid\":5}", "{\"ssid\":\"x\",\"pass\":12345678}",
                       "{\"ssid\":\"x\",\"pass\":\"0123456789012345678901234567890123456789012345678901234567890123\"}"};
  for (const char *b : bad) {
    snprintf(ssid, sizeof ssid, "stale"); snprintf(pass, sizeof pass, "stale");
    CHECK(!parseWifiRequest(b, strlen(b), ssid, pass));
    CHECK(ssid[0] == 0 && pass[0] == 0);                 // a refused request leaves nothing behind
  }
}

TEST(network_names_are_escaped_for_json) {
  char out[64];
  CHECK(jsonEscape("plain", out, sizeof out) == 5 && strcmp(out, "plain") == 0);
  jsonEscape("a\"b\\c\nd", out, sizeof out);
  CHECK(strcmp(out, "a\\\"b\\\\cd") == 0);
  char tiny[5];
  jsonEscape("\"\"\"\"\"\"", tiny, sizeof tiny);
  CHECK(strlen(tiny) < sizeof tiny && strlen(tiny) % 2 == 0);    // never cut in the middle of an escape
  CHECK(jsonEscape("x", out, 0) == 0);
}

TEST(v060_config_defaults_and_roundtrip) {
  Config c;
  // Critical safety defaults: pool.ntp.org default, Open-Meteo default, auto-update OFF by default.
  CHECK(strcmp(c.ntp_primary, "pool.ntp.org") == 0);
  CHECK(strcmp(c.ntp_secondary, "time.cloudflare.com") == 0);
  CHECK(strcmp(c.weather_format, "open-meteo") == 0);
  CHECK(strstr(c.weather_url, "open-meteo.com") != nullptr);
  CHECK(c.ota_auto_check == false);
  CHECK(strcmp(c.hostname, "radarmash") == 0);
  CHECK(strcmp(c.set.card_fields, "1347") == 0);

  const char *j =
      "{\"brightness\":0,\"time_12h\":true,\"dst_offset\":true,\"show_vectors\":true,"
      "\"compact_card\":true,\"card_auto\":true,\"card_opacity\":60,\"card_seconds\":12,\"card_pause_s\":45,"
      "\"card_fields\":\"12299984756\",\"wx_mask\":1023,\"alert_mask\":71,\"alert_seconds\":20,"
      "\"start_page\":1,\"map_zoom_manual\":10,\"map_schedule\":2,\"map_bright_min\":420,\"map_dark_min\":1140,"
      "\"credit_opacity\":40,\"hud_opacity\":80,\"label_limit\":5,"
      "\"min_alt_ft\":2000,\"max_alt_ft\":35000,\"alt_geom\":true,"
      "\"ntp_primary\":\"time1.google.com\",\"ntp_secondary\":\"time2.google.com\","
      "\"hostname\":\"My_Radar-01!\",\"ota_auto_check\":false,"
      "\"weather_format\":\"openweather\",\"weather_auth\":\"query\",\"weather_key\":\"secretwx123\","
      "\"wx_follow_home\":false,\"wx_lat\":51.5,\"wx_lon\":-0.1,\"rain_layer\":true,\"rain_opacity\":70,"
      "\"wind_unit\":3,\"dist_unit\":2,\"precip_unit\":1,\"alt_unit\":2,\"speed_unit\":2,"
      "\"watchlist\":\"baw123, 4ca123\"}";
  CHECK(configFromJson(j, strlen(j), c));
  CHECK(c.brightness == 0 && c.set.time_12h && c.dst_offset && c.set.show_vectors);
  CHECK(c.set.compact_card && c.set.card_auto && c.set.card_opacity == 60 && c.set.card_seconds == 12 && c.set.card_pause_s == 45);
  CHECK(strcmp(c.set.card_fields, "129847") == 0);   // deduplicated, capped at 6
  CHECK(c.set.wx_mask == 1023 && c.set.alert_mask == 71 && c.set.alert_seconds == 20 && c.set.start_page == 1);
  CHECK(c.set.map_zoom_manual == 10 && c.set.map_schedule == 2 && c.set.map_bright_min == 420 && c.set.map_dark_min == 1140);
  CHECK(c.set.credit_opacity == 40 && c.set.hud_opacity == 80 && c.set.label_limit == 5);
  CHECK(c.set.min_alt_ft == 2000 && c.set.max_alt_ft == 35000 && c.set.alt_geom);
  CHECK(strcmp(c.ntp_primary, "time1.google.com") == 0 && strcmp(c.ntp_secondary, "time2.google.com") == 0);
  CHECK(strcmp(c.hostname, "myradar-01") == 0);
  CHECK(strcmp(c.weather_format, "openweather") == 0 && strcmp(c.weather_auth, "query") == 0 && strcmp(c.weather_key, "secretwx123") == 0);
  CHECK(!c.wx_follow_home && c.rain_layer && c.rain_opacity == 70);
  CHECK(c.set.wind_unit == WindUnit::Ms && c.set.dist_unit == DistUnit::Nm && c.set.precip_unit == PrecipUnit::In);
  CHECK(c.set.alt_unit == AltUnit::Fl && c.set.speed_unit == SpeedUnit::Mph);
  CHECK(strcmp(c.watchlist, "BAW123,4CA123") == 0);

  // Reject bad NTP hosts containing schemes/ports/spaces.
  const char *bad_ntp = "{\"ntp_primary\":\"https://evil.com:123\",\"ntp_secondary\":\"bad host\"}";
  CHECK(configFromJson(bad_ntp, strlen(bad_ntp), c));
  CHECK(strcmp(c.ntp_primary, "time1.google.com") == 0 && strcmp(c.ntp_secondary, "time2.google.com") == 0);

  // Weather key must NEVER appear in web JSON, only weather_key_set:true.
  char web_buf[CONFIG_JSON_MAX], save_buf[CONFIG_JSON_MAX];
  CHECK(configToJson(c, web_buf, sizeof web_buf, false) > 0);
  CHECK(strstr(web_buf, "secretwx123") == nullptr && strstr(web_buf, "\"weather_key_set\":true") != nullptr);
  CHECK(configToJson(c, save_buf, sizeof save_buf, true) > 0);
  CHECK(strstr(save_buf, "\"weather_key\":\"secretwx123\"") != nullptr);
}

TEST(v070_logo_bg_default_github_and_per_page_rotation) {
  Config c;
  // Default logo URL is empty (user chooses a provider such as sexym0nk3y/airline-logos).
  CHECK(strcmp(c.logo_url, "") == 0);
  CHECK(c.set.logo_bg_style == 0 && c.set.logo_bg_color == 0xF0F4F2);
  CHECK(!c.set.page_rot_enabled && c.set.page_rot_mask == 0x0F);
  CHECK(c.set.page_dwell_s[0] == 60 && c.set.page_dwell_s[1] == 10 && c.set.page_dwell_s[2] == 10 && c.set.page_dwell_s[3] == 10);

  const char *j = "{\"logo_bg_style\":1,\"logo_bg_color\":\"#112233\",\"page_rot_enabled\":true,\"page_rot_mask\":3,\"page_dwell_s\":[60,5,0,360000]}";
  CHECK(configFromJson(j, strlen(j), c));
  CHECK(c.set.logo_bg_style == 1 && c.set.logo_bg_color == 0x112233);
  CHECK(c.set.page_rot_enabled && c.set.page_rot_mask == 3);
  CHECK(c.set.page_dwell_s[0] == 60 && c.set.page_dwell_s[1] == 5 && c.set.page_dwell_s[2] == 0 && c.set.page_dwell_s[3] == 360000);

  // Per-page rotation: Radar 60s -> Weather 5s -> Radar 60s; button pauses for 1 min; returning to Radar resumes cleanly.
  Radar r; Watch w;
  r.set = c.set; r.page = 0; r.page_sec_ms = 1000; r.page_elapsed_s = 0;
  pageTick(r, w, 0, 60000);
  CHECK(r.page == 0 && r.page_elapsed_s == 1);      // diff > 5000ms advances safely by 1s without stalling
  for (int i = 1; i < 60; i++) pageTick(r, w, 0, 60000 + (uint32_t)i * 1000u);
  CHECK(r.page == (uint8_t)Page::Weather && r.page_elapsed_s == 0);
  for (int i = 1; i <= 5; i++) pageTick(r, w, 0, 119000 + (uint32_t)i * 1000u);
  CHECK(r.page == (uint8_t)Page::Radar && r.page_elapsed_s == 0);

  // Double-press to Weather pauses rotation for 60s.
  doPress(Press::Double, r, w, 200000);
  CHECK(r.page == (uint8_t)Page::Weather && r.rot_btn_paused);
  pageTick(r, w, 0, 230000);
  CHECK(r.page == (uint8_t)Page::Weather && r.rot_btn_paused);
  // Short-press on Weather returns to Radar and immediately clears the pause and resets loop.
  doPress(Press::Short, r, w, 235000);
  CHECK(r.page == (uint8_t)Page::Radar && !r.rot_btn_paused && r.page_elapsed_s == 0);
  // Button press on Radar pauses rotation until 1 minute idle.
  doPress(Press::Short, r, w, 240000);
  CHECK(r.rot_btn_paused);
  pageTick(r, w, 0, 299999);
  CHECK(r.rot_btn_paused);
  pageTick(r, w, 0, 300000);
  CHECK(!r.rot_btn_paused && r.page_elapsed_s == 0);
}
