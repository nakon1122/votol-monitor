// CAN capture for finding out an unknown controller's CAN messages (VOTOL EM-260 and up talk
// CAN; their PC tool goes through a USB-CAN dongle). Pure logic, unit-tested on the PC
// (test/canlog_test.cpp); the TWAI driver side is src/canspy.cpp.
//  - CanRing: every frame (or a marker typed on the web page) in a big ring in PSRAM
//  - CanTable: one row per CAN id: count, rate, last data, which bytes change
//  - rateVerdict: picks the bit rate during the automatic search
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>

namespace canlog {

enum : uint8_t { F_EXT = 1, F_RTR = 2, F_MARK = 4 };

struct Frame {        // 20 bytes
  uint32_t ms;        // millis() when received
  uint32_t id;        // 11 or 29 bit id; marker number for F_MARK
  uint8_t flags, dlc;
  uint8_t d[8];       // data; marker text (8 chars) for F_MARK
  uint8_t pad[2];
};

// Ring of the newest `cap` frames. One writer (the CAN task); readers copy with snapshot().
struct Ring {
  Frame *buf = nullptr;
  uint32_t cap = 0;
  volatile uint32_t total = 0;   // frames ever written since the last clear
  void init(Frame *b, uint32_t c) { buf = b; cap = c; total = 0; }
  void clear() { total = 0; }
  void push(const Frame &f) {
    if (!cap) return;
    buf[total % cap] = f;
    total = total + 1;
  }
  uint32_t first() const { return total > cap ? total - cap : 0; }   // oldest index kept
  const Frame &at(uint32_t i) const { return buf[i % cap]; }
};

struct IdStat {
  uint32_t id;
  uint8_t flags, dlc;
  uint8_t last[8];
  uint8_t changedEver;       // bit per byte: has changed at least once
  uint32_t changeMs[8];      // when each byte last changed
  uint32_t count, firstMs, lastMs;
  uint32_t winStart, winCount;
  float hz;
};

template <int MAXID = 160> struct Table {
  IdStat s[MAXID];
  int n = 0;
  uint32_t dropped = 0;      // frames of ids that did not fit
  void clear() { n = 0; dropped = 0; }
  int find(uint32_t id, uint8_t flags) const {
    for (int i = 0; i < n; i++)
      if (s[i].id == id && (s[i].flags & F_EXT) == (flags & F_EXT)) return i;
    return -1;
  }
  void add(const Frame &f) {
    if (f.flags & F_MARK) return;
    int i = find(f.id, f.flags);
    if (i < 0) {
      if (n >= MAXID) { dropped++; return; }
      i = n++;
      IdStat &x = s[i];
      memset(&x, 0, sizeof x);
      x.id = f.id; x.flags = f.flags; x.dlc = f.dlc;
      memcpy(x.last, f.d, 8);
      x.firstMs = x.winStart = f.ms;
    } else {
      IdStat &x = s[i];
      for (int b = 0; b < 8; b++)
        if (b < f.dlc && f.d[b] != x.last[b]) { x.changedEver |= 1 << b; x.changeMs[b] = f.ms; }
      memcpy(x.last, f.d, 8);
      x.dlc = f.dlc;
    }
    IdStat &x = s[i];
    x.count++;
    x.lastMs = f.ms;
    if (x.count == 1) return;
    x.winCount++;            // frames after the one that opened the window
    uint32_t w = f.ms - x.winStart;
    if (w >= 2000) { x.hz = x.winCount * 1000.0f / w; x.winCount = 0; x.winStart = f.ms; }
    else if (x.count <= 2 && w > 0) x.hz = 1000.0f / w;
  }
  // bytes that changed during the last `ms` (bit per byte)
  static uint8_t recent(const IdStat &x, uint32_t now, uint32_t ms) {
    uint8_t m = 0;
    for (int b = 0; b < 8; b++)
      if ((x.changedEver >> b & 1) && now - x.changeMs[b] < ms) m |= 1 << b;
    return m;
  }
};

// Automatic bit-rate search: listen ~1.2 s at one rate, then judge it.
// good  = frames arrived and errors stay small next to them
// quiet = nothing at all (bus silent: keep searching, slower)
enum Verdict { V_WRONG, V_QUIET, V_GOOD };
inline Verdict rateVerdict(uint32_t frames, uint32_t busErrors) {
  if (frames >= 2 && busErrors <= frames) return V_GOOD;
  if (frames == 0 && busErrors == 0) return V_QUIET;
  return V_WRONG;
}

// One CSV line (no newline). Markers: "time,MARK,n,text".
inline int csvLine(const Frame &f, char *o, int n) {
  if (f.flags & F_MARK) {
    char t[9];
    memcpy(t, f.d, 8); t[8] = 0;
    for (char *p = t; *p; p++) if (*p == ',' || *p == '"') *p = ' ';
    return snprintf(o, n, "%lu,MARK,%lu,%s", (unsigned long)f.ms, (unsigned long)f.id, t);
  }
  int k = snprintf(o, n, (f.flags & F_EXT) ? "%lu,%08lX,1,%d,%d" : "%lu,%03lX,0,%d,%d", (unsigned long)f.ms,
                   (unsigned long)f.id, (f.flags & F_RTR) ? 1 : 0, f.dlc);
  for (int b = 0; b < 8 && k < n; b++) k += b < f.dlc ? snprintf(o + k, n - k, ",%02X", f.d[b]) : snprintf(o + k, n - k, ",");
  return k;
}
static const char *CSV_HEAD = "time_ms,id,ext,rtr,dlc,b0,b1,b2,b3,b4,b5,b6,b7\n";

}  // namespace canlog
