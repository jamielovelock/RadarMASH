// The panel's refreshes, kept by a clock of our own: its sync signal only sets that clock right. Signals get lost, and other wires set the pin off. GPL-3.0-or-later
#pragma once
#include <stdint.h>

struct RefreshClock {                                // all times in us, and may wrap
  static constexpr int KEEP = 32, SPAN = 12, NEED = 5;
  uint32_t period = 17090, base = 0, count = 0;      // base: the start of refresh number count
  uint32_t strays = 0, jumps = 0;
  bool locked = false;
  uint32_t kept[KEEP] = {}, lastHit = 0;
  int n = 0, at = 0;

  __attribute__((always_inline)) void run(uint32_t now) { while (int32_t(now - base) >= int32_t(period)) { base += period; count++; } }
  // Does it stand whole refreshes away from enough of those before?
  __attribute__((always_inline)) bool regular(uint32_t t, uint32_t period) const {
    int same = 0;
    uint32_t seen = 0;                               // each refresh counts once
    for (int i = 0; i < n; i++) {
      const uint32_t d = t - kept[i], k = (d + period / 2) / period;
      if (k < 1 || k > SPAN || seen >> k & 1) continue;
      const int32_t off = int32_t(d - k * period);
      if ((off < 0 ? -off : off) < int32_t(60 + 20 * k)) { same++; seen |= 1u << k; }
    }
    return same >= NEED;
  }
  __attribute__((always_inline)) void edge(uint32_t t) {
    bool fits = regular(t, period);
    if (!fits && !good(t))                           // its period is not known well enough yet
      for (uint32_t p = 16850; p <= 17350 && !fits; p += 25) if (regular(t, p)) { period = p; fits = true; }
    kept[at] = t; at = (at + 1) % KEEP; if (n < KEEP) n++;
    if (locked && t - lastHit > 2000000) locked = false;
    if (!locked) {
      if (!fits) { strays++; return; }
      base = t; count++; lastHit = t; locked = true; return;
    }
    run(t);
    int32_t off = int32_t(t - base);
    if (off > int32_t(period / 2)) off -= int32_t(period);
    if (off > -250 && off < 250) {
      base += off / 4;
      if (fits) period += off > 24 ? 1 : off < -24 ? -1 : 0;
      lastHit = t;
    } else if (fits && t - lastHit > 200000) { base = t; count++; lastHit = t; jumps++; }
    else strays++;
  }
  __attribute__((always_inline)) bool good(uint32_t now) const { return locked && now - lastHit < 2000000; }
};
