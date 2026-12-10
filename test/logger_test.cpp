// Host test of the trip / fault log lists and deleting rows (src/logger.cpp on a RAM file system).
// g++ -std=c++17 -Itest/mock -Iinclude -o logger_test test/logger_test.cpp src/logger.cpp && ./logger_test
#include "logger.h"
#include "LittleFS.h"
#include "SD.h"
#include <cstdio>
fs::FS LittleFS;
SDFS SD;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static bool has(const String &s, const char *x) { return s.indexOf(x) >= 0; }
static TripRow trip(uint16_t id, float km) { TripRow t{}; t.id = id; snprintf(t.when, sizeof t.when, "0%u Dec 10:00", id); t.km = km; t.maxKmh = 80; t.avgKmh = 40; t.maxA = 150; t.wh = km * 45; t.whKm = 45; t.secs = 600; return t; }
int main() {
  logger::begin();
  // ---- trips: every key-on is a row, also 0 km ones
  for (int i = 1; i <= 5; i++) {
    logger::startTrip(i);
    logger::Row r{}; r.kmh = 10;
    logger::detail("2026-12-01 10:00:00", r);
    logger::flush();
    logger::tripRow(trip(i, i == 4 ? 0 : i * 1.5f));
  }
  auto &st = LittleFS.st.files;
  CHECK(st.count("/log/T0003_detail.csv"));
  String j = logger::tripsJson(60);
  printf("trips: %s\n", j.c_str());
  CHECK(j.indexOf("\"id\":5") < j.indexOf("\"id\":1"));   // newest first
  CHECK(has(j, "\"id\":4,") && has(j, "\"km\":0.00"));
  CHECK(logger::delTrip(3, 5));
  j = logger::tripsJson(60);
  CHECK(!has(j, "\"id\":3,") && has(j, "\"id\":2,") && has(j, "\"id\":4,"));
  CHECK(!st.count("/log/T0003_detail.csv") && st.count("/log/T0002_detail.csv"));
  CHECK(!logger::delTrip(33, 5));                         // unknown id: nothing changes
  CHECK(logger::delTrip(5, 5) && st.count("/log/T0005_detail.csv"));  // open trip keeps its log file
  logger::clearTrips(5);
  CHECK(logger::tripsJson(60) == "[]");
  CHECK(st.count("/log/T0005_detail.csv") && !st.count("/log/T0001_detail.csv") && !st.count("/log/T0004_detail.csv"));
  TripRow rows[8];
  CHECK(logger::loadTrips(rows, 8) == 0);
  logger::tripRow(trip(6, 2));
  CHECK(logger::loadTrips(rows, 8) == 1 && rows[0].id == 6);
  // ---- fault log
  logger::Row r{}; r.kmh = 30;
  r.d.faults = 0x2;
  logger::fault("2026-12-01 10:01:00", "PRE", r);
  logger::fault("2026-12-01 10:01:01", "PRE", r);
  logger::fault("2026-12-01 10:01:02", "SET", r);
  logger::fault("2026-12-01 10:01:09", "CLEAR", r);
  logger::fault("2026-12-01 10:05:00", "PRE", r);
  logger::fault("2026-12-01 10:05:01", "SET", r);
  logger::flush();
  j = logger::faultsJson(60);
  printf("faults: %s\n", j.c_str());
  CHECK(!has(j, "PRE") && has(j, "\"e\":\"CLEAR\"") && j.indexOf("10:05:01") < j.indexOf("10:01:02"));
  CHECK(logger::delFault("2026-12-01 10:01:02", "SET"));
  String f = st["/faults.csv"];
  printf("faults.csv after delete:\n%s", f.c_str());
  CHECK(!has(f, "10:01:00") && !has(f, "10:01:01") && !has(f, "10:01:02"));   // its PRE rows went with it
  CHECK(has(f, "10:01:09,") && has(f, "10:05:00,") && has(f, "10:05:01,"));      // others stay
  CHECK(f.startsWith("time,trip,event"));
  CHECK(!logger::delFault("2026-12-01 10:01:09", "SET"));                         // wrong event: kept
  CHECK(logger::delFault("2026-12-01 10:01:09", "CLEAR"));
  FaultRow fr[10];
  CHECK(logger::loadFaults(fr, 10) == 1);
  logger::clearFaults();
  CHECK(logger::faultsJson(60) == "[]" && logger::loadFaults(fr, 10) == 0);
  logger::fault("2026-12-01 11:00:00", "SET", r);   // new faults after clearing still log, with the header
  logger::flush();
  CHECK(String(st["/faults.csv"]).startsWith("time,trip,event") && logger::loadFaults(fr, 10) == 1);
  CHECK(!st.count("/faults.csv.tmp") && !st.count("/trips.csv.tmp"));
  // ---- drag traces keep the newest runs even after a restart (run id = uptime, v1.9.8)
  st["/tr/123.bin"] = "x";                        // a trace saved by an older firmware
  for (unsigned long id : {500000UL, 700000UL, 900000UL, 20000UL, 30000UL}) {   // restart after 900000
    logger::traceStart();
    logger::TraceSample ts{}; logger::traceAdd(ts); logger::traceAdd(ts);
    logger::traceSave(id);
  }
  CHECK(!st.count("/tr/123.bin") && !st.count("/tr/500000.bin"));
  CHECK(st.count("/tr/700000.bin") && st.count("/tr/900000.bin") && st.count("/tr/20000.bin") && st.count("/tr/30000.bin"));
  // ---- a run cut short by a board restart is listed with the reason
  DragRow dr; strcpy(dr.when, "09 Dec 02:17"); dr.n = 4; dr.done = false; dr.t[0] = 2.1f; dr.trap[0] = 60; dr.rid = 650000; strcpy(dr.why, "brownout");
  logger::dragRow(dr);
  DragRow back[10];
  CHECK(logger::loadDrag(back, 10) >= 1 && !back[0].done && !strcmp(back[0].why, "brownout") && back[0].rid == 650000);
  CHECK(has(String(st["/drag2.csv"]), ",reset:brownout,"));
  DragRow ok = dr; ok.done = true; ok.why[0] = 0; logger::dragRow(ok);
  CHECK(logger::loadDrag(back, 10) >= 2 && back[0].done && !back[0].why[0]);
  printf(fails ? "%d FAILED\n" : "logger_test: all passed\n", fails);
  return fails != 0;
}
