// GPS serial housekeeping, called every 2 s (pure logic, unit-tested on the PC in test/swap_test.cpp):
// nothing heard for 4 s -> try the next baud rate; no fast u-blox output -> re-send the u-blox setup
// (115200 baud, NAV-PVT at the chosen rate). While the setup cannot reach the GPS (VOTOL wires swapped)
// it only hunts the baud rate and keeps whatever the receiver sends (factory: NMEA once per second).
// v2.0.0: the setup goes out on the controller's wire and silences it for 0.6 s, so it is never sent while
// riding or timing (busy) and only 4 times: without a u-blox it used to be repeated every 15 s for ever.
#pragma once
#include <stdint.h>

struct GpsSched {
  static constexpr uint32_t BAUDS[3] = {115200, 9600, 38400};
  int baudIx = 0;
  uint32_t baudAt = 0, cfgAt = 0;
  int tries = 0;
  bool heard = false;
  // returns true when the baud rate changed (use BAUDS[baudIx]); cfg = send the u-blox setup now
  bool tick(uint32_t now, uint32_t last, bool ubx, float hz, float wantHz, bool blocked, bool busy, bool &cfg) {
    bool changed = false;
    cfg = false;
    bool here = last != 0 && now - last <= 4000;
    if (here && !heard) tries = 0;            // a receiver just came to life: try again
    heard = here;
    if (here && ubx && hz >= wantHz) tries = 0;
    if (blocked && last == 0 && baudIx == 0) {  // setup impossible and nothing heard yet: factory rate first
      baudIx = 1;
      baudAt = now;
      return true;
    }
    if (now - last > 4000 && now - baudAt > 4000) {
      baudIx = (baudIx + 1) % 3;
      baudAt = now;
      changed = true;
    }
    if (!blocked && !busy && tries < 4 && now - cfgAt > 15000 && (!ubx || now - last > 4000 || hz < wantHz)) {
      cfgAt = now;
      cfg = true;
      tries++;
      if (baudIx != 0) changed = true;
      baudIx = 0;
    }
    return changed;
  }
};
