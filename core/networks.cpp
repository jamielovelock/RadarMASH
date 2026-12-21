// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "networks.h"
#include "config.h"
#include "json.h"
#include <stdio.h>
#include <string.h>

namespace rm {

int SavedNetworks::find(const char *ssid) const {
  for (int i = 0; i < count; i++)
    if (strcmp(net[i].ssid, ssid) == 0) return i;
  return -1;
}

Kept SavedNetworks::keep(const char *ssid, const char *pass, bool proven) {
  size_t nl = strlen(ssid), wl = strlen(pass);
  if (nl < 1 || nl >= sizeof net[0].ssid || wl >= sizeof net[0].pass) return Kept::Bad;
  int i = find(ssid);
  if (i >= 0 && net[i].proven && !proven) return Kept::Proven;
  if (i >= 0 && net[i].proven == proven && strcmp(net[i].pass, pass) == 0) return Kept::Already;
  if (i < 0) {
    if (count >= NETWORKS_MAX) return Kept::Full;
    i = count++;
  }
  net[i] = SavedNetwork();
  memcpy(net[i].ssid, ssid, nl); memcpy(net[i].pass, pass, wl);
  net[i].proven = proven;
  return Kept::Yes;
}

bool SavedNetworks::remove(int i) {
  if (i < 0 || i >= count) return false;
  for (count--; i < count; i++) net[i] = net[i + 1];
  net[count] = SavedNetwork();                               // no password left behind in the spare place
  return true;
}

int joinOrder(const SavedNetworks &list, const int *rssi, uint8_t order[NETWORKS_MAX]) {
  int n = 0;
  for (int i = 0; i < list.count; i++) {                // those in sight, each put in ahead of the weaker ones
    if (!rssi || rssi[i] <= NOT_SEEN) continue;
    int at = n++;
    for (; at > 0 && rssi[order[at - 1]] < rssi[i]; at--) order[at] = order[at - 1];
    order[at] = (uint8_t)i;
  }
  for (int i = 0; i < list.count; i++)
    if (!rssi || rssi[i] <= NOT_SEEN) order[n++] = (uint8_t)i;
  return n;
}

// One byte for the format (1), one for how many, then for each network: a byte of flags (1: proven), the length of the
// name and the name, the length of the password and the password.
size_t networksToBytes(const SavedNetworks &list, uint8_t *out, size_t n) {
  size_t o = 0;
  if (!out || n < 2) return 0;
  out[o++] = 1; out[o++] = (uint8_t)list.count;
  for (int i = 0; i < list.count; i++) {
    const SavedNetwork &k = list.net[i];
    size_t nl = strlen(k.ssid), wl = strlen(k.pass);
    if (o + 3 + nl + wl > n) return 0;
    out[o++] = k.proven ? 1 : 0;
    out[o++] = (uint8_t)nl; memcpy(out + o, k.ssid, nl); o += nl;
    out[o++] = (uint8_t)wl; memcpy(out + o, k.pass, wl); o += wl;
  }
  return o;
}

bool networksFromBytes(const uint8_t *in, size_t len, SavedNetworks &list) {
  list = SavedNetworks();
  if (!in || len < 2 || in[0] != 1 || in[1] > NETWORKS_MAX) return false;
  SavedNetworks got;
  size_t o = 2;
  for (int i = 0; i < in[1]; i++) {
    SavedNetwork &k = got.net[i];
    if (o + 2 > len) return false;
    k.proven = (in[o++] & 1) != 0;
    size_t nl = in[o++];
    if (nl < 1 || nl >= sizeof k.ssid || o + nl + 1 > len) return false;
    memcpy(k.ssid, in + o, nl); o += nl;
    size_t wl = in[o++];
    if (wl >= sizeof k.pass || o + wl > len) return false;
    memcpy(k.pass, in + o, wl); o += wl;
    if (strlen(k.ssid) != nl || strlen(k.pass) != wl || got.find(k.ssid) >= 0) return false;   // a zero byte inside, or the same name twice
    got.count++;
  }
  list = got;
  return true;
}

// A name as the page is given it: UTF-8 text as it is, any other byte a question mark.
static void pageName(const char *ssid, char out[33]) {
  const unsigned char *s = (const unsigned char *)ssid;
  size_t o = 0;
  while (*s) {
    int more = *s < 0x80 ? 0 : *s >= 0xC2 && *s <= 0xDF ? 1 : *s >= 0xE0 && *s <= 0xEF ? 2 : *s >= 0xF0 && *s <= 0xF4 ? 3 : -1;
    // The byte after some lead bytes has a narrower range: otherwise a longer spelling of a short code, or no character.
    unsigned char lo = *s == 0xE0 ? 0xA0 : *s == 0xF0 ? 0x90 : 0x80, hi = *s == 0xED ? 0x9F : *s == 0xF4 ? 0x8F : 0xBF;
    bool good = more >= 0;
    for (int k = 1; good && k <= more; k++) good = s[k] >= (k == 1 ? lo : 0x80) && s[k] <= (k == 1 ? hi : 0xBF);   // (stops at the end: zero is out of range)
    if (!good) { out[o++] = '?'; s++; continue; }
    for (int k = 0; k <= more; k++) out[o++] = (char)*s++;
  }
  out[o] = 0;
}

size_t networksToJson(const SavedNetworks &list, int joined, char *out, size_t n) {
  if (!out || !n) return 0;
  int w = snprintf(out, n, "{\"max\":%d,\"networks\":[", NETWORKS_MAX);
  size_t o = w < 0 ? n : (size_t)w;
  for (int i = 0; i < list.count && o < n; i++) {
    char name[33], esc[80];
    pageName(list.net[i].ssid, name);
    jsonEscape(name, esc, sizeof esc);
    w = snprintf(out + o, n - o, "%s{\"ssid\":\"%s\",\"proven\":%s,\"joined\":%s}", i ? "," : "", esc, list.net[i].proven ? "true" : "false", i == joined ? "true" : "false");
    o = w < 0 ? n : o + (size_t)w;
  }
  if (o + 3 > n) { out[0] = 0; return 0; }
  memcpy(out + o, "]}", 3);
  return o + 2;
}

int networkToRemove(const char *text, size_t len, const SavedNetworks &list) {
  json::Span root = json::parse(text, len), v;
  double d;
  char name[80], shown[33], listed[80], quoted[84];
  if (!json::isObject(root) || !json::member(root, "n", v) || !json::number(v, d) || d < 0 || d >= list.count || d != (int)d) return -1;
  if (!json::member(root, "ssid", v) || !json::string(v, name, sizeof name)) return -1;
  // Compare with the name as the page was given it and as it comes back from there: escaped, then read like any JSON
  // sent to the radar, which makes plain letters of accented ones.
  pageName(list.net[(int)d].ssid, shown);
  jsonEscape(shown, listed, sizeof listed);
  int w = snprintf(quoted, sizeof quoted, "\"%s\"", listed);
  if (!json::string(json::parse(quoted, (size_t)w), listed, sizeof listed) || strcmp(name, listed) != 0) return -1;
  return (int)d;
}

}  // namespace rm
