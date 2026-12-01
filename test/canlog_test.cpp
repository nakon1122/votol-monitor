// g++ -std=c++17 -Iinclude -o canlog_test test/canlog_test.cpp && ./canlog_test
#include "canlog.h"
#include <cstdio>
#include <cstring>
#include <string>
using namespace canlog;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static Frame fr(uint32_t ms, uint32_t id, bool ext, std::initializer_list<int> d) {
  Frame f{}; f.ms = ms; f.id = id; f.flags = ext ? F_EXT : 0; f.dlc = d.size(); int i = 0; for (int v : d) f.d[i++] = v; return f;
}
int main() {
  // ring keeps the newest frames
  static Frame buf[5]; Ring r; r.init(buf, 5);
  for (int i = 0; i < 12; i++) r.push(fr(i, 0x100 + i, false, {i}));
  CHECK(r.total == 12 && r.first() == 7 && r.at(7).id == 0x107 && r.at(11).id == 0x10B);
  r.clear(); CHECK(r.total == 0 && r.first() == 0);
  // table: rate, changing bytes, separate 11/29-bit ids
  static Table<4> t;
  for (int i = 0; i <= 100; i++) t.add(fr(i * 20, 0x18FF50E5, true, {0x11, i & 0xFF, 0x33}));   // 50 Hz, byte 1 changes
  for (int i = 0; i <= 10; i++) t.add(fr(i * 200, 0x0E5, false, {1, 2}));                   // 5 Hz, nothing changes
  CHECK(t.n == 2);
  const IdStat &a = t.s[t.find(0x18FF50E5, F_EXT)];
  CHECK(a.count == 101 && a.changedEver == 0x02 && a.hz > 49 && a.hz < 51);
  CHECK(Table<4>::recent(a, 2000, 500) == 0x02 && Table<4>::recent(a, 9000, 500) == 0);
  const IdStat &b = t.s[t.find(0x0E5, 0)];
  CHECK(b.count == 11 && b.changedEver == 0 && b.hz > 4.9 && b.hz < 5.1);
  CHECK(t.find(0x0E5, F_EXT) < 0);
  t.add(fr(1, 0x1, false, {})); t.add(fr(1, 0x2, false, {})); t.add(fr(1, 0x3, false, {}));
  CHECK(t.n == 4 && t.dropped == 1);
  Frame m{}; m.ms = 5; m.id = 3; m.flags = F_MARK; memcpy(m.d, "THROTTLE", 8); t.add(m); CHECK(t.n == 4);
  // rate search
  CHECK(rateVerdict(30, 0) == V_GOOD && rateVerdict(30, 5) == V_GOOD && rateVerdict(0, 0) == V_QUIET);
  CHECK(rateVerdict(0, 40) == V_WRONG && rateVerdict(1, 0) == V_WRONG && rateVerdict(3, 50) == V_WRONG);
  // csv
  char o[96];
  csvLine(fr(1234, 0x18FF50E5, true, {0x11, 0x22, 0x33}), o, sizeof o);
  CHECK(std::string(o) == "1234,18FF50E5,1,0,3,11,22,33,,,,,");
  csvLine(fr(7, 0x0E5, false, {1, 2, 3, 4, 5, 6, 7, 8}), o, sizeof o);
  CHECK(std::string(o) == "7,0E5,0,0,8,01,02,03,04,05,06,07,08");
  csvLine(m, o, sizeof o);
  CHECK(std::string(o) == "5,MARK,3,THROTTLE");
  printf(fails ? "%d FAILED\n" : "canlog_test: all passed\n", fails);
  return fails != 0;
}
