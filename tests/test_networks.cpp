// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/json.h"
#include "../core/networks.h"
#include "test.h"
#include <stdio.h>
#include <string.h>
#include <string>

using namespace rm;

namespace {
const char NAME32[] = "abcdefghijklmnopqrstuvwxyz012345";                                    // the longest name there can be
const char PASS64[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";    // and the longest password
std::string listJson(const SavedNetworks &l, int joined = -1) { char buf[NETWORKS_JSON_MAX]; size_t n = networksToJson(l, joined, buf, sizeof buf); return std::string(buf, n); }
}  // namespace

TEST(networks_are_kept_and_removed) {
  SavedNetworks l;
  CHECK(l.count == 0 && l.find("Home") == -1);
  CHECK(l.keep("Home", "correct horse", true) == Kept::Yes);
  CHECK(l.keep("Cabin", "", false) == Kept::Yes);                        // an open network, typed in ahead of time
  CHECK(l.count == 2 && l.find("Home") == 0 && l.find("Cabin") == 1 && l.find("home") == -1);
  CHECK(l.net[0].proven && !l.net[1].proven);
  CHECK(l.keep("Home", "correct horse", true) == Kept::Already && l.count == 2);
  CHECK(l.keep("Home", "battery staple", true) == Kept::Yes && l.count == 2);   // a new password that has just worked
  CHECK(strcmp(l.net[0].pass, "battery staple") == 0);
  CHECK(l.remove(0) && l.count == 1 && l.find("Cabin") == 0 && l.find("Home") == -1);
  CHECK(l.net[1].ssid[0] == 0 && l.net[1].pass[0] == 0);
  CHECK(!l.remove(1) && !l.remove(-1) && l.count == 1);
  CHECK(l.remove(0) && l.count == 0 && !l.remove(0));
}

TEST(unproven_details_never_replace_proven_ones) {
  SavedNetworks l;
  l.keep("Home", "correct horse", true);
  CHECK(l.keep("Home", "a wrong guess", false) == Kept::Proven);
  CHECK(l.keep("Home", "correct horse", false) == Kept::Proven);         // and it does not say whether the guess was right
  CHECK(l.count == 1 && l.net[0].proven && strcmp(l.net[0].pass, "correct horse") == 0);
  CHECK(l.keep("Cabin", "first try!", false) == Kept::Yes);
  CHECK(l.keep("Cabin", "first try!", false) == Kept::Already);
  CHECK(l.keep("Cabin", "second try", false) == Kept::Yes);              // one not yet proven can be corrected
  CHECK(l.count == 2 && !l.net[1].proven && strcmp(l.net[1].pass, "second try") == 0);
  CHECK(l.keep("Cabin", "second try", true) == Kept::Yes && l.net[1].proven);   // joined: now it is proven
}

TEST(network_list_has_bounds) {
  SavedNetworks l;
  char name[] = "net0";
  for (int i = 0; i < NETWORKS_MAX; i++) {
    name[3] = (char)('0' + i);
    CHECK(l.keep(name, "password", i % 2 == 0) == Kept::Yes);
  }
  CHECK(l.count == NETWORKS_MAX);
  CHECK(l.keep("one more", "password", true) == Kept::Full && l.keep("one more", "password", false) == Kept::Full);
  CHECK(l.count == NETWORKS_MAX && l.find("one more") == -1);
  CHECK(l.keep("net1", "changed!", true) == Kept::Yes);                  // one already listed can still change
  CHECK(l.remove(2) && l.keep("one more", "password", true) == Kept::Yes && l.find("one more") == NETWORKS_MAX - 1);

  SavedNetworks m;
  CHECK(m.keep(NAME32, PASS64, true) == Kept::Yes);
  CHECK(strlen(m.net[0].ssid) == 32 && strlen(m.net[0].pass) == 64);
  CHECK(m.keep("", "password", true) == Kept::Bad);
  CHECK(m.keep("abcdefghijklmnopqrstuvwxyz0123456", "password", true) == Kept::Bad);
  CHECK(m.keep("x", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0", true) == Kept::Bad);
  CHECK(m.count == 1);
}

TEST(strongest_network_in_sight_is_tried_first) {
  SavedNetworks l;
  uint8_t order[NETWORKS_MAX];
  CHECK(joinOrder(l, nullptr, order) == 0);
  l.keep("Home", "password", true); l.keep("Hidden", "password", true); l.keep("Work", "password", true); l.keep("Cabin", "password", false);
  CHECK(joinOrder(l, nullptr, order) == 4);                              // nobody has looked: as listed
  CHECK(order[0] == 0 && order[1] == 1 && order[2] == 2 && order[3] == 3);
  int seen[NETWORKS_MAX] = {-80, NOT_SEEN, -52, -80, -10};               // (the last place is not in use)
  CHECK(joinOrder(l, seen, order) == 4);
  CHECK(order[0] == 2 && order[1] == 0 && order[2] == 3 && order[3] == 1);   // equally strong: as listed; out of sight: last
  int none[NETWORKS_MAX] = {NOT_SEEN, NOT_SEEN, NOT_SEEN, NOT_SEEN, NOT_SEEN};
  CHECK(joinOrder(l, none, order) == 4 && order[0] == 0 && order[3] == 3);   // every one still gets a turn
  while (l.count < NETWORKS_MAX) l.keep("Fifth", "password", true);
  int all[NETWORKS_MAX] = {-90, -80, -70, -60, -50};
  CHECK(joinOrder(l, all, order) == NETWORKS_MAX && order[0] == 4 && order[4] == 0);
}

TEST(network_list_survives_being_saved) {
  SavedNetworks a, b;
  uint8_t buf[NETWORKS_BYTES_MAX];
  size_t n = networksToBytes(a, buf, sizeof buf);
  CHECK(n == 2 && networksFromBytes(buf, n, b) && b.count == 0);         // an empty list is a list too
  a.keep("Home \"quoted\" \\ caf\xc3\xa9 \xff", "p\xc3\xa4ss \"word\" \x01", true);      // any bytes at all, kept exactly
  a.keep("Cabin", "", false);
  a.keep(NAME32, PASS64, true);
  n = networksToBytes(a, buf, sizeof buf);
  CHECK(n > 0 && networksFromBytes(buf, n, b) && b.count == 3);
  for (int i = 0; i < 3; i++) CHECK(strcmp(a.net[i].ssid, b.net[i].ssid) == 0 && strcmp(a.net[i].pass, b.net[i].pass) == 0 && a.net[i].proven == b.net[i].proven);
  uint8_t tiny[40];
  CHECK(networksToBytes(a, tiny, sizeof tiny) == 0 && networksToBytes(a, nullptr, 0) == 0);

  SavedNetworks full;
  char name[33];
  for (int i = 0; i < NETWORKS_MAX; i++) { memcpy(name, NAME32, sizeof name); name[0] = (char)('0' + i); full.keep(name, PASS64, true); }
  CHECK(networksToBytes(full, buf, sizeof buf) == NETWORKS_BYTES_MAX);   // the fullest list there can be fits exactly
  CHECK(networksToBytes(full, buf, sizeof buf - 1) == 0);
  CHECK(networksFromBytes(buf, sizeof buf, b) && b.count == NETWORKS_MAX && strcmp(b.net[4].pass, PASS64) == 0);
}

TEST(damaged_network_list_is_refused) {
  SavedNetworks a, b;
  a.keep("Home", "correct horse", true); a.keep("Cabin", "", false);
  uint8_t good[NETWORKS_BYTES_MAX], buf[NETWORKS_BYTES_MAX];
  size_t n = networksToBytes(a, good, sizeof good);
  for (size_t cut = 0; cut < n; cut++) {                                 // cut short anywhere
    b.keep("stale", "", true);
    CHECK(!networksFromBytes(good, cut, b) && b.count == 0);
  }
  CHECK(!networksFromBytes(nullptr, 0, b));
  auto broken = [&](size_t at, uint8_t value) { memcpy(buf, good, n); buf[at] = value; return !networksFromBytes(buf, n, b) && b.count == 0; };
  CHECK(broken(0, 2));                                                   // a format from the future
  CHECK(broken(1, NETWORKS_MAX + 1) && broken(1, 255) && broken(1, 3));  // more networks than there is room for, or than are there
  CHECK(broken(3, 0) && broken(3, 33) && broken(3, 255));                // a name of no length, or too long
  CHECK(broken(8, 65) && broken(8, 255));                                // a password too long
  CHECK(broken(5, 0));                                                   // a zero byte inside a name
  memcpy(buf, good, n); memcpy(buf + n, good + 2, 20);                   // the first network again on the end
  buf[1] = 3;
  CHECK(!networksFromBytes(buf, n + 20, b) && b.count == 0);
  buf[n + 2] = 'N';                                                      // (under another name it would be welcome)
  CHECK(networksFromBytes(buf, n + 20, b) && b.count == 3 && b.find("Nome") == 2);
  CHECK(networksFromBytes(good, n, b) && b.count == 2);                  // (and the undamaged one still reads)
}

TEST(network_list_for_the_page_has_no_passwords) {
  SavedNetworks l;
  CHECK(listJson(l) == "{\"max\":5,\"networks\":[]}");
  l.keep("Home", "correct horse", true); l.keep("Bob\"s \\ net", "battery staple", false);
  std::string text = listJson(l, 0);
  CHECK(text == "{\"max\":5,\"networks\":[{\"ssid\":\"Home\",\"proven\":true,\"joined\":true},{\"ssid\":\"Bob\\\"s \\\\ net\",\"proven\":false,\"joined\":false}]}");
  CHECK(text.find("horse") == std::string::npos && text.find("staple") == std::string::npos && text.find("pass") == std::string::npos);
  SavedNetworks full;                                                         // the longest text there can be: every character escaped
  char name[33];
  for (int i = 0; i < NETWORKS_MAX; i++) { memset(name, '"', 32); name[0] = (char)('a' + i); name[32] = 0; CHECK(full.keep(name, PASS64, false) == Kept::Yes); }
  text = listJson(full);
  CHECK(!text.empty() && text.size() < NETWORKS_JSON_MAX);
  json::Span root = json::parse(text.data(), text.size()), nets, one;
  CHECK(json::isObject(root) && json::member(root, "networks", nets) && json::isArray(nets));
  const char *it = nullptr;
  int n = 0;
  while (json::element(nets, it, one)) n++;
  CHECK(n == NETWORKS_MAX);
  char tiny[60];
  CHECK(networksToJson(full, -1, tiny, sizeof tiny) == 0 && tiny[0] == 0 && networksToJson(full, -1, nullptr, 0) == 0);
}

TEST(network_removal_needs_place_and_name_to_agree) {
  SavedNetworks l;
  l.keep("Home", "correct horse", true); l.keep("Bob\"s \\ net", "", false); l.keep("Caf\xc3\xa9 \x01wifi", "password", true);
  auto ask = [&](const char *text) { return networkToRemove(text, strlen(text), l); };
  CHECK(ask("{\"n\":0,\"ssid\":\"Home\"}") == 0);
  CHECK(ask("{\"n\":1,\"ssid\":\"Bob\\\"s \\\\ net\"}") == 1);
  CHECK(ask("{\"n\":2,\"ssid\":\"Caf\xc3\xa9 wifi\"}") == 2);             // as the page shows it and sends it back
  CHECK(ask("{\"n\":1,\"ssid\":\"Home\"}") == -1);                        // the list has moved on since the page read it
  const char *bad[] = {"", "[]", "{}", "{\"n\":0}", "{\"ssid\":\"Home\"}", "{\"n\":-1,\"ssid\":\"Home\"}", "{\"n\":3,\"ssid\":\"Home\"}", "{\"n\":0.5,\"ssid\":\"Home\"}",
                       "{\"n\":\"0\",\"ssid\":\"Home\"}", "{\"n\":0,\"ssid\":5}", "{\"n\":1e99,\"ssid\":\"Home\"}", "{\"n\":0,\"ssid\":\"home\"}"};
  for (const char *b : bad) CHECK(ask(b) == -1);
  // Names that are not UTF-8 text (they can come from the driver's store) are shown with question marks, and found by them.
  SavedNetworks odd;
  odd.keep("Caf\xe9", "password", true); odd.keep("cut \xe2\x82", "password", true); odd.keep("\xc0\xaf \xed\xa0\x80 \xf5 \xe2\x82\xac", "password", true);
  std::string shown = listJson(odd);
  CHECK(shown.find("\"Caf?\"") != std::string::npos && shown.find("\"cut ??\"") != std::string::npos && shown.find("\"?? ??? ? \xe2\x82\xac\"") != std::string::npos);
  auto ask_odd = [&](const char *text) { return networkToRemove(text, strlen(text), odd); };
  CHECK(ask_odd("{\"n\":0,\"ssid\":\"Caf?\"}") == 0 && ask_odd("{\"n\":1,\"ssid\":\"cut ??\"}") == 1 && ask_odd("{\"n\":1,\"ssid\":\"cut ?\"}") == -1);
  CHECK(ask_odd("{\"n\":2,\"ssid\":\"?? ??? ? \xe2\x82\xac\"}") == 2);
  SavedNetworks none;
  const char *first = "{\"n\":0,\"ssid\":\"Home\"}";
  CHECK(networkToRemove(first, strlen(first), none) == -1);                // nothing there to remove
  // Round the houses: every name the page can be given comes back as a request that finds it.
  char text[160];
  for (int i = 0; i < l.count; i++) {
    std::string listed = listJson(l);
    json::Span nets, one, name;
    const char *it = nullptr;
    json::member(json::parse(listed.data(), listed.size()), "networks", nets);
    for (int k = 0; k <= i; k++) json::element(nets, it, one);
    CHECK(json::member(one, "ssid", name));
    snprintf(text, sizeof text, "{\"n\":%d,\"ssid\":%.*s}", i, (int)(name.end - name.p), name.p);
    CHECK(ask(text) == i);
  }
}

TEST(waits_are_not_over_before_they_start) {
  CHECK(!waited(1000, 1000, 0) && waited(1001, 1000, 0));
  CHECK(!waited(31000, 1000, 30000) && waited(31001, 1000, 30000));
  CHECK(!waited(5000, 5001, 60000));                                     // noted with its lowest bit set, a millisecond ahead
  CHECK(!waited(5000, 5040, 30000));                                     // noted by a handler that read the clock after this tick did
  CHECK(waited(5000, 0u - 30000u, 30000) && !waited(5000, 0u - 20000u, 30000));   // across the counter's wrap
  CHECK(5000u - 5001u > 60000u);                                         // (what the plain subtraction makes of it)
}
