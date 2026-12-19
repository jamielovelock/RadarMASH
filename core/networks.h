// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Wi-Fi networks the radar knows: a short list, so one radar can live in two houses, or at home and at work, and
// join whichever it finds itself in. This is the list and its rules only; the radio is the firmware's business.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rm {

constexpr int NETWORKS_MAX = 5;
constexpr int NOT_SEEN = -1000;       // a signal strength for a network the last look round did not find

struct SavedNetwork {
  char ssid[33] = "";                 // 1-32 bytes; anything but a zero byte may be in a name
  char pass[65] = "";                 // empty (an open network), or up to 64 bytes
  bool proven = false;                // has the radar ever joined it with these details? One typed in ahead of time has not.
};

enum class Kept { Yes, Already, Full, Proven, Bad };

struct SavedNetworks {
  SavedNetwork net[NETWORKS_MAX];
  int count = 0;

  int find(const char *ssid) const;   // its place in the list, or -1
  // Add a network, or change the details of one already listed. Details that have just worked (`proven`) always go in.
  // Ones that have not can be added, or corrected while still unproven, but never replace details that have worked:
  // that answers Proven and changes nothing. Full: no room for another. Already: these exact details were there.
  Kept keep(const char *ssid, const char *pass, bool proven);
  bool remove(int i);
};

// The order to try the networks in: those in sight first, the strongest leading, then the rest in the order they are
// listed, because a network that hides its name is never in sight and must still get a turn. rssi[i] is how strongly
// net[i] was last seen, or NOT_SEEN; pass nullptr if nobody has looked. Returns how many places of `order` were filled.
int joinOrder(const SavedNetworks &list, const int *rssi, uint8_t order[NETWORKS_MAX]);

// The list as it is saved: bytes, not JSON, so that names and passwords come back exactly as they went in. Writing
// returns the length, or 0 if `out` is too small. Reading returns false, leaving the list empty, unless every byte
// makes sense.
constexpr size_t NETWORKS_BYTES_MAX = 2 + NETWORKS_MAX * (3 + 32 + 64);
size_t networksToBytes(const SavedNetworks &list, uint8_t *out, size_t out_size);
bool networksFromBytes(const uint8_t *in, size_t len, SavedNetworks &list);

// The list for the Wi-Fi page: names and whether each is proven, never a password. `joined` is the one the radar is on
// now, or -1. Bytes of a name that are not UTF-8 text go as question marks: a browser would make something else of
// them, and could not send the name back. Returns the length, or 0 if `out` is too small.
constexpr size_t NETWORKS_JSON_MAX = 32 + NETWORKS_MAX * 112;
size_t networksToJson(const SavedNetworks &list, int joined, char *out, size_t out_size);

// A request to remove one: {"n":1,"ssid":"..."}, the place and name the page was given. Both must still agree, so a
// page showing a stale list cannot remove the wrong network. Returns the place, or -1.
int networkToRemove(const char *text, size_t len, const SavedNetworks &list);

// Have `ms` milliseconds passed since `since`? Right across the millisecond counter's wrap, and for a `since` that is
// a little ahead of `now` (noted by something that read the clock later): that is not yet, not 49 days ago.
inline bool waited(uint32_t now, uint32_t since, uint32_t ms) { return (int32_t)(now - since) > (int32_t)ms; }

}  // namespace rm
