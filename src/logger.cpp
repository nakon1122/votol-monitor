// CSV logging to the microSD card when present, otherwise to internal flash
// (LittleFS). Files (all open directly in Excel / Google Sheets):
//   /log/T0042_detail.csv  every live frame (or the chosen rate)
//   /log/T0042_sec.csv     one row per second: avg / min / max
//   /faults.csv            fault set/clear events + 5 s of data before each fault
//   /trips.csv             one summary row per trip
//   /drag2.csv             every drag run (201 / 402 / 1000 m; also runs stopped early)
//   /drag.csv              402 m runs of v1.7.x and older (kept, read when drag2 is empty)
// Rows are buffered in RAM and written every 2 s from the main loop, so the
// controller link never waits for the flash.
// Space (v2.0.0): results, trips, faults and backups always come before the raw logs. On the board's own
// flash the open trip's logs roll over (<name>.csv -> <name>_old.csv), older trips' logs go first when space
// is short, and when there is still not enough the raw logs pause. Before, a CYD without a card was full
// after 2-3 minutes of riding and later drag results were lost.
#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>
#include <SD.h>
#include "config.h"
#if HAS_SD == 2
#include <SD_MMC.h>
#define SDC SD_MMC
#else
#define SDC SD
#endif
#include <SPI.h>
#include "config.h"
#include "logger.h"

namespace logger {
static fs::FS *F = &LittleFS;
static bool onSd = false, ok = false;
#if HAS_SD == 1
static SPIClass sdSpi(VSPI);
#endif
static SemaphoreHandle_t mux = nullptr;
static String bufDetail, bufSec, bufFault;
static char pathDetail[32], pathSec[32];
static uint16_t trip = 0;

bool begin() {
  if (!mux) mux = xSemaphoreCreateMutex();
#if HAS_SD == 2
  SD_MMC.setPins(SDMMC_CLK, SDMMC_CMD, SDMMC_D0, SDMMC_D1, SDMMC_D2, SDMMC_D3);
  if (SD_MMC.begin("/sdcard", false) && SD_MMC.cardType() != CARD_NONE) {
    F = &SD_MMC; onSd = true;
  } else
#elif HAS_SD
  sdSpi.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (SD.begin(SD_CS, sdSpi, 20000000) && SD.cardType() != CARD_NONE) {
    F = &SD; onSd = true;
  } else
#endif
  {
    LittleFS.begin(true);
    F = &LittleFS; onSd = false;
  }
  ok = true;
  if (!F->exists("/log")) F->mkdir("/log");
  if (!F->exists("/bk")) F->mkdir("/bk");
  return onSd;
}
bool sd() { return onSd; }
fs::FS &fs() { return *F; }
uint32_t totalKB() { return onSd ? SDC.totalBytes() / 1024 : LittleFS.totalBytes() / 1024; }
uint32_t freeKB() {
  return onSd ? (SDC.totalBytes() - SDC.usedBytes()) / 1024 : (LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024;
}

static int failN = 0;
static bool smallFs() { return !onSd && LittleFS.totalBytes() < 1024 * 1024; }   // CYD: 192 KB
static size_t sizeOf(const char *path) {
  if (!F->exists(path)) return 0;
  File f = F->open(path, FILE_READ);
  if (!f) return 0;
  size_t n = f.size();
  f.close();
  return n;
}
// The microSD card was pulled out or died: go on with the board's own flash.
static void cardLost() {
  if (!onSd || ++failN < 3) return;
  failN = 0;
  LittleFS.begin(true);
  F = &LittleFS; onSd = false;
  if (!F->exists("/log")) F->mkdir("/log");
  if (!F->exists("/bk")) F->mkdir("/bk");
}
static bool append(const char *path, const String &s, const char *headerIfNew) {
  size_t before = sizeOf(path);
  File f = F->open(path, FILE_APPEND);
  if (!f) { cardLost(); return false; }
  size_t want = s.length();
  if (!before && headerIfNew) { want += strlen(headerIfNew); f.print(headerIfNew); }
  f.print(s);
  f.close();
  bool good = sizeOf(path) >= before + want;
  if (good) failN = 0; else cardLost();
  return good;
}
// "/log/T0042_sec.csv" -> "/log/T0042_sec_old.csv"
static String oldName(const char *p) { String o(p); o = o.substring(0, o.length() - 4) + "_old.csv"; return o; }
// Free space for the next write: older trips' logs first, then the rolled part of the open trip.
static bool makeRoom(uint32_t need) {
  if (freeKB() >= need) return true;
  char cur[12];
  snprintf(cur, sizeof cur, "T%04u_", trip);
  for (int guard = 0; guard < 40 && freeKB() < need; guard++) {
    File d = F->open("/log");
    String oldest;
    if (d) {
      for (File e = d.openNextFile(); e; e = d.openNextFile()) {
        String n = String("/log/") + e.name();
        e.close();
        if ((!trip || n.indexOf(cur) < 0) && (oldest == "" || n < oldest)) oldest = n;
      }
      d.close();
    }
    if (oldest == "") break;
    F->remove(oldest);
  }
  if (freeKB() < need && trip) { F->remove(oldName(pathDetail)); }
  if (freeKB() < need && trip) { F->remove(oldName(pathSec)); }
  return freeKB() >= need;
}
static uint32_t roomLogs() { return onSd ? 10240 : smallFs() ? 32 : 256; }   // KB kept free of raw logs
// A row that must not get lost (drag result, trip, backup): make room and try again when it did not fit.
static bool appendSure(const char *path, const String &s, const char *headerIfNew) {
  if (freeKB() < 12) makeRoom(12);
  size_t before = sizeOf(path);
  if (append(path, s, headerIfNew)) return true;
  makeRoom(24);
  if (freeKB() < 24 && trip) { F->remove(pathDetail); F->remove(pathSec); }   // last resort: the raw logs of this trip
  if (sizeOf(path) > before) return true;
  return append(path, s, headerIfNew);
}
// Raw logs of the open trip roll over on the internal flash.
static void roll(const char *path, size_t cap) {
  if (onSd || sizeOf(path) < cap) return;
  String o = oldName(path);
  F->remove(o);
  F->rename(path, o);
}
// Keep the newer half of a CSV that grew past cap (whole lines, header first).
static void trimFile(const char *path, size_t cap, const char *header) {
  size_t sz = sizeOf(path);
  if (sz <= cap) return;
  String tmp = String(path) + ".tmp";
  File in = F->open(path, FILE_READ), out = F->open(tmp, FILE_WRITE);
  if (!in || !out) { if (in) in.close(); if (out) out.close(); F->remove(tmp); return; }
  in.seek(sz - cap / 2);
  in.readStringUntil('\n');               // the cut line
  size_t n = out.print(header), want = strlen(header);
  uint8_t b[256];
  while (in.available()) { size_t k = in.read(b, sizeof b); if (!k || k > sizeof b) break; n += out.write(b, k); want += k; }
  in.close(); out.close();
  if (n != want || sizeOf(tmp.c_str()) != want) { F->remove(tmp); return; }
  F->remove(path);
  F->rename(tmp, path);
}

static const char *H_DETAIL = "time,km_h,rpm,amp,volt,watt,ctrl_c,motor_c,gear,status,fault_hex,fault,dist_m\n";
static const char *H_SEC = "time,km_h_avg,km_h_max,rpm_avg,rpm_max,amp_avg,amp_min,amp_max,volt_avg,volt_min,ctrl_c_max,motor_c_max,fault_hex,wh_trip,dist_m\n";
static const char *H_FAULT = "time,trip,event,fault_hex,fault,km_h,rpm,amp,volt,ctrl_c,motor_c\n";

void startTrip(uint16_t id) {
  flush();
  trip = id;
  snprintf(pathDetail, sizeof pathDetail, "/log/T%04u_detail.csv", id);
  snprintf(pathSec, sizeof pathSec, "/log/T%04u_sec.csv", id);
}
static void add(String &b, const char *line) {
  if (!mux) return;
  xSemaphoreTake(mux, portMAX_DELAY);
  if (b.length() < 24000) b += line;
  xSemaphoreGive(mux);
}
void detail(const char *t, const Row &r) {
  char f[64], l[200];
  votol::faultText(r.d.faults, f, sizeof f);
  for (char *p = f; *p; p++) if (*p == ',') *p = ';';
  snprintf(l, sizeof l, "%s,%.1f,%d,%.1f,%.1f,%.0f,%d,%d,%c,%s,%08X,%s,%.1f\n", t, r.kmh, r.d.rpm, r.d.amp, r.d.volt,
           r.d.amp * r.d.volt, r.d.tCtrl, r.d.tMotor, "LMHS"[r.d.gear()],
           votol::STATUS_NAMES[r.d.status < 8 ? r.d.status : 0], (unsigned)r.d.faults, f, r.distM);
  add(bufDetail, l);
}
void second(const char *t, const ride::SecAgg &a, double whTrip, double distM) {
  char l[220];
  snprintf(l, sizeof l, "%s,%.1f,%.1f,%.0f,%d,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%d,%08X,%.2f,%.0f\n", t, a.avgKmh(), a.maxKmh,
           a.avgRpm(), a.maxRpm, a.avgA(), a.minA, a.maxA, a.avgV(), a.minV, a.maxTc, a.maxTm, (unsigned)a.faults,
           whTrip, distM);
  add(bufSec, l);
}
void fault(const char *t, const char *event, const Row &r) {
  char f[64], l[220];
  votol::faultText(r.d.faults, f, sizeof f);
  for (char *p = f; *p; p++) if (*p == ',') *p = ';';
  snprintf(l, sizeof l, "%s,%u,%s,%08X,%s,%.1f,%d,%.1f,%.1f,%d,%d\n", t, trip, event, (unsigned)r.d.faults, f, r.kmh,
           r.d.rpm, r.d.amp, r.d.volt, r.d.tCtrl, r.d.tMotor);
  add(bufFault, l);
}
void flush() {
  if (!ok || !mux) return;
  String d, s, f;
  xSemaphoreTake(mux, portMAX_DELAY);
  d = bufDetail; s = bufSec; f = bufFault;
  bufDetail = ""; bufSec = ""; bufFault = "";
  xSemaphoreGive(mux);
  if (!d.length() && !s.length() && !f.length()) return;
  bool sm = smallFs();
  if (f.length()) {
    trimFile("/faults.csv", sm ? 16000 : 200000, H_FAULT);
    makeRoom(12);
    append("/faults.csv", f, H_FAULT);
  }
  if (!trip || (!d.length() && !s.length())) return;
  roll(pathDetail, sm ? 14000 : 600000);
  roll(pathSec, sm ? 10000 : 200000);
  if (!makeRoom(roomLogs())) return;       // no room: the raw logs pause, results still fit
  if (s.length()) append(pathSec, s, H_SEC);
  if (d.length()) append(pathDetail, d, H_DETAIL);
}
void tripRow(const TripRow &t) {
  char l[200];
  snprintf(l, sizeof l, "%u,%s,%.2f,%.1f,%.1f,%.1f,%.0f,%.1f,%u\n", t.id, t.when, t.km, t.maxKmh, t.avgKmh, t.maxA, t.wh,
           t.whKm, (unsigned)t.secs);
  appendSure("/trips.csv", l, "trip,start,km,max_km_h,avg_km_h,max_amp,wh,wh_per_km,seconds\n");
}
static const int DRAG_M[6] = {0, 0, 0, 201, 402, 1000};
void dragRow(const DragRow &r) {
  char l[240];
  char res[20];
  if (r.done) strcpy(res, "finished"); else if (r.why[0]) snprintf(res, sizeof res, "reset:%s", r.why); else strcpy(res, "stopped");
  int k = snprintf(l, sizeof l, "%s,%d,%s", r.when, DRAG_M[r.n <= 5 ? r.n : 4], res);
  for (int i = 0; i < 5; i++) k += snprintf(l + k, sizeof l - k, r.t[i] > 0 ? ",%.3f" : ",", r.t[i]);
  for (int i = 0; i < 5; i++) k += snprintf(l + k, sizeof l - k, r.trap[i] > 0 ? ",%.1f" : ",", r.trap[i]);
  snprintf(l + k, sizeof l - k, ",%.0f,%lu\n", r.peakA, (unsigned long)r.rid);
  appendSure("/drag2.csv", l, "time,distance_m,result,t_60ft,t_100m,t_201m,t_402m,t_1000m,trap_60ft,trap_100m,trap_201m,trap_402m,trap_1000m,peak_amp,run_id\n");
}

// ---- drag run traces
#if !defined(VOTOL_HEADLESS) && !defined(VOTOL_S340) && !defined(VOTOL_P4C5)
static const int TR_MAX = 700;   // 35 s at 20 Hz
#else
static const int TR_MAX = 1400;  // 70 s
#endif
static TraceSample *tr = nullptr;
static int trN = 0;
void traceStart() {
  if (!tr) tr = (TraceSample *)malloc(sizeof(TraceSample) * TR_MAX);
  trN = 0;
}
void traceAdd(const TraceSample &s) {
  if (tr && trN < TR_MAX) tr[trN++] = s;
}
void traceSave(uint32_t runId) {
  if (!tr || trN < 2) return;
  F->mkdir("/tr");
  char p[32];
  snprintf(p, sizeof p, "/tr/%lu.bin", (unsigned long)runId);
  const size_t bytes = sizeof(TraceSample) * trN;
  makeRoom(bytes / 1024 + 16);
  File f = F->open(p, FILE_WRITE);
  if (!f) return;
  f.write((const uint8_t *)tr, bytes);
  f.close();
  if (sizeOf(p) != bytes) { F->remove(p); return; }   // did not fit: no half graph
  // keep the newest traces only: internal flash 4 runs, microSD / big flash 30 runs
  int keep = onSd ? 30 :
#if !defined(VOTOL_HEADLESS) && !defined(VOTOL_S340) && !defined(VOTOL_P4C5)
      4;
#else
      30;
#endif
  // Which trace is oldest: the order they were saved in (/tr/order.txt, v1.9.8).
  // A run id is the uptime at the run start, so it says nothing after a restart,
  // and the file time is only right when the clock was set (internet / GPS);
  // without them the newest run was the one deleted.
  {
    File o = F->open("/tr/order.txt", FILE_APPEND);
    if (o) { o.printf("%lu\n", (unsigned long)runId); o.close(); }
  }
  static const int MAXF = 64;
  unsigned long have[MAXF]; int n = 0;
  {
    File d = F->open("/tr");
    if (!d) return;
    for (File e = d.openNextFile(); e; e = d.openNextFile()) {
      String nm = e.name();
      nm = nm.substring(nm.lastIndexOf('/') + 1);
      e.close();
      if (!nm.endsWith(".bin")) continue;
      if (n < MAXF) have[n++] = strtoul(nm.c_str(), nullptr, 10);
    }
    d.close();
  }
  if (n <= keep) return;
  // saved order, oldest first; a run id saved twice counts at its last place
  unsigned long ord[MAXF * 2]; int on = 0;
  {
    File o = F->open("/tr/order.txt", FILE_READ);
    if (o) {
      while (o.available() && on < MAXF * 2) {
        unsigned long id = strtoul(o.readStringUntil('\n').c_str(), nullptr, 10);
        for (int k = 0; k < on; k++) if (ord[k] == id) { memmove(ord + k, ord + k + 1, (on - k - 1) * sizeof ord[0]); on--; break; }
        ord[on++] = id;
      }
      o.close();
    }
  }
  auto inOrd = [&](unsigned long id) { for (int k = 0; k < on; k++) if (ord[k] == id) return true; return false; };
  auto del = [&](unsigned long id) {
    char q[32]; snprintf(q, sizeof q, "/tr/%lu.bin", id); F->remove(q);
    for (int k = 0; k < n; k++) if (have[k] == id) { have[k] = have[--n]; break; }
  };
  for (int k = 0; k < n && n > keep;)            // traces from before v1.9.8 (not listed) go first
    if (!inOrd(have[k])) del(have[k]); else k++;
  for (int k = 0; k < on && n > keep; k++) {      // then the oldest saved
    bool exists = false;
    for (int m = 0; m < n; m++) if (have[m] == ord[k]) exists = true;
    if (exists) del(ord[k]);
  }
  File o = F->open("/tr/order.txt", FILE_WRITE);   // rewrite: the traces still there, oldest first
  if (o) { for (int k = 0; k < on; k++) for (int m = 0; m < n; m++) if (have[m] == ord[k]) { o.printf("%lu\n", ord[k]); break; } o.close(); }
}

// Last rows of a CSV, newest first (small files: trips, drag, faults).
static int tail(const char *path, String *out, int max, size_t win = 6000) {
  File f = F->open(path, FILE_READ);
  if (!f) return 0;
  size_t sz = f.size();
  if (sz > win) f.seek(sz - win);
  String all = f.readString();
  f.close();
  int n = 0, end = all.length();
  while (n < max && end > 0) {
    int st = all.lastIndexOf('\n', end - 2);
    String ln = all.substring(st + 1, end);
    ln.trim();
    end = st + 1;
    if (st < 0) end = 0;
    // skip the header line only: rows may start with a letter ("boot+12s" before the clock is known)
    if (ln.length() && !ln.startsWith("time,") && !ln.startsWith("trip,") && !ln.startsWith("id,")) out[n++] = ln;
    if (st < 0) break;
  }
  return n;
}
// Lines of a file from the end to the start, read in 1 KB pieces; fn returns false to stop.
template <typename Fn> static void eachBack(const char *path, size_t maxBytes, Fn fn) {
  if (!F->exists(path)) return;
  File f = F->open(path, FILE_READ);
  if (!f) return;
  size_t pos = f.size(), done = 0;
  String rest;                               // start of the line cut by the piece border
  char b[1025];
  while (pos > 0 && done < maxBytes) {
    size_t k = pos < 1024 ? pos : 1024;
    pos -= k;
    f.seek(pos);
    k = f.read((uint8_t *)b, k);
    if (!k || k > 1024) break;
    b[k] = 0;
    done += k;
    int end = (int)k;
    for (int i = (int)k - 1; i >= 0; i--) {
      if (b[i] != '\n') continue;
      String ln = String(b + i + 1).substring(0, end - i - 1) + rest;
      rest = "";
      end = i;
      b[i] = 0;
      ln.trim();
      if (ln.length() && !fn(ln)) { f.close(); return; }
    }
    b[end] = 0;
    rest = String(b) + rest;
    if (rest.length() > 600) rest = "";      // damaged file
  }
  f.close();
  rest.trim();
  if (pos == 0 && rest.length()) fn(rest);
}
static int fields(const String &s, String *f, int max) {
  int n = 0, st = 0;
  while (n < max) {
    int c = s.indexOf(',', st);
    f[n++] = c < 0 ? s.substring(st) : s.substring(st, c);
    if (c < 0) break;
    st = c + 1;
  }
  return n;
}
int loadTrips(TripRow *rows, int max) {
  String l[8], f[9];
  int n = tail("/trips.csv", l, max < 8 ? max : 8);
  for (int i = 0; i < n; i++) {
    fields(l[i], f, 9);
    TripRow &t = rows[i];
    t.id = f[0].toInt(); strlcpy(t.when, f[1].c_str(), sizeof t.when);
    t.km = f[2].toFloat(); t.maxKmh = f[3].toFloat(); t.avgKmh = f[4].toFloat(); t.maxA = f[5].toFloat();
    t.wh = f[6].toFloat(); t.whKm = f[7].toFloat(); t.secs = f[8].toInt();
  }
  return n;
}
// ---- web lists and deleting rows
static String jsonStr(const String &v) {
  String o = "\"";
  for (unsigned i = 0; i < v.length(); i++) { char c = v[i]; if (c == '"' || c == '\\') o += '\\'; if ((uint8_t)c >= 32) o += c; }
  return o + "\"";
}
String tripsJson(int max) {
  if (max > 60) max = 60;
  String *l = new String[max], f[9];
  int n = tail("/trips.csv", l, max, 8000);
  String o = "[";
  for (int i = 0; i < n; i++) {
    fields(l[i], f, 9);
    char b[200];
    snprintf(b, sizeof b, "%s{\"id\":%ld,\"when\":%s,\"km\":%.2f,\"max\":%.1f,\"avg\":%.1f,\"maxA\":%.0f,\"wh\":%.0f,\"whkm\":%.1f,\"secs\":%ld}",
             i ? "," : "", f[0].toInt(), jsonStr(f[1]).c_str(), f[2].toFloat(), f[3].toFloat(), f[4].toFloat(), f[5].toFloat(),
             f[6].toFloat(), f[7].toFloat(), f[8].toInt());
    o += b;
  }
  delete[] l;
  return o + "]";
}
String faultsJson(int max) {
  if (max > 60) max = 60;
  int k = 0;
  String o = "[", f[11];
  eachBack("/faults.csv", 65536, [&](const String &l) {
    if (l.startsWith("time,") || l.indexOf(",PRE,") > 0) return true;
    fields(l, f, 11);
    char nm[80], b[320];
    votol::faultText(strtoul(f[3].c_str(), nullptr, 16), nm, sizeof nm);
    snprintf(b, sizeof b, "%s{\"t\":%s,\"e\":%s,\"trip\":%ld,\"name\":%s,\"kmh\":%.0f,\"amp\":%.0f,\"volt\":%.1f}", k ? "," : "",
             jsonStr(f[0]).c_str(), jsonStr(f[2]).c_str(), f[1].toInt(), jsonStr(nm).c_str(), f[5].toFloat(), f[7].toFloat(),
             f[8].toFloat());
    o += b;
    return ++k < max;
  });
  return o + "]";
}
// Copy a CSV line by line to a temp file, leaving out the lines drop() picks; then swap.
// pre: lines starting a group that belongs to the next kept/dropped line (fault PRE rows).
template <typename D> static bool rewrite(const char *path, D drop, bool groupPre) {
  flush();
  File in = F->open(path, FILE_READ);
  if (!in) return false;
  String tmp = String(path) + ".tmp";
  File out = F->open(tmp, FILE_WRITE);
  if (!out) { in.close(); return false; }
  bool hit = false;
  String pre;   // PRE rows waiting for their SET row
  char buf[256];
  while (in.available()) {
    size_t n = in.readBytesUntil('\n', buf, sizeof buf - 1);
    buf[n] = 0;
    if (!n) continue;
    String ln(buf);
    if (groupPre && ln.indexOf(",PRE,") > 0) { pre += ln; pre += '\n'; continue; }
    bool d = !hit && drop(ln);
    if (d) { hit = true; pre = ""; continue; }
    if (pre.length()) { out.print(pre); pre = ""; }
    out.print(ln); out.print('\n');
  }
  if (pre.length()) out.print(pre);
  in.close(); out.close();
  if (!hit) { F->remove(tmp); return false; }
  F->remove(path);
  F->rename(tmp, path);
  return true;
}
static void removeTripFiles(uint16_t id) {
  char a[32];
  snprintf(a, sizeof a, "/log/T%04u_detail.csv", id); F->remove(a);
  snprintf(a, sizeof a, "/log/T%04u_sec.csv", id); F->remove(a);
  snprintf(a, sizeof a, "/log/T%04u_detail_old.csv", id); F->remove(a);
  snprintf(a, sizeof a, "/log/T%04u_sec_old.csv", id); F->remove(a);
}
bool delTrip(uint16_t id, uint16_t openId) {
  String key = String(id) + ",";
  bool ok = rewrite("/trips.csv", [&](const String &l) { return l.startsWith(key); }, false);
  if (id != openId) removeTripFiles(id);
  return ok;
}
void clearTrips(uint16_t keepId) {
  flush();
  F->remove("/trips.csv");
  File d = F->open("/log");
  if (!d) return;
  d.close();
  char keep[8]; snprintf(keep, sizeof keep, "T%04u_", keepId);
  for (int round = 0; round < 20; round++) {   // 32 names per round: little RAM
    String names[32]; int n = 0;
    File dir = F->open("/log");
    if (!dir) return;
    for (File e = dir.openNextFile(); e && n < 32; e = dir.openNextFile()) {
      String nm = String("/log/") + e.name();
      e.close();
      if (!keepId || nm.indexOf(keep) < 0) names[n++] = nm;
    }
    dir.close();
    if (!n) return;
    for (int i = 0; i < n; i++) F->remove(names[i]);
  }
}
bool delFault(const char *time, const char *event) {
  return rewrite("/faults.csv", [&](const String &l) {
    String f[3];
    fields(l, f, 3);
    return f[0] == time && f[2] == event;
  }, true);
}
void clearFaults() { flush(); F->remove("/faults.csv"); }

int loadDrag(DragRow *rows, int max) {
  static String l[DRAG_ROWS_MAX];
  String f[15];
  if (max > DRAG_ROWS_MAX) max = DRAG_ROWS_MAX;
  int n = tail("/drag2.csv", l, max, (size_t)max * 112 + 400);
  for (int i = 0; i < n; i++) {
    int nf = fields(l[i], f, 15);
    DragRow &r = rows[i];
    r = DragRow();
    strlcpy(r.when, f[0].c_str(), sizeof r.when);
    int m = f[1].toInt();
    r.n = m >= 1000 ? 5 : m >= 402 ? 4 : 3;
    r.done = f[2] == "finished";
    if (f[2].startsWith("reset:")) strlcpy(r.why, f[2].c_str() + 6, sizeof r.why);
    for (int k = 0; k < 5; k++) { r.t[k] = f[3 + k].toFloat(); r.trap[k] = f[8 + k].toFloat(); }
    r.peakA = f[13].toFloat();
    r.rid = nf > 14 ? strtoul(f[14].c_str(), nullptr, 10) : 0;
  }
  if (n < max) {  // older 402 m runs (v1.7.x file)
    static String o[DRAG_ROWS_MAX];
    int m = tail("/drag.csv", o, max - n, 6000);
    for (int i = 0; i < m; i++) {
      fields(o[i], f, 10);
      DragRow &r = rows[n + i];
      r = DragRow();
      strlcpy(r.when, f[0].c_str(), sizeof r.when);
      for (int k = 0; k < 4; k++) { r.t[k] = f[1 + k].toFloat(); r.trap[k] = f[5 + k].toFloat(); }
      r.peakA = f[9].toFloat();
    }
    n += m;
  }
  for (int i = 0; i < DRAG_ROWS_MAX; i++) l[i] = String();  // give the text back to the heap
  return n;
}
int loadFaults(FaultRow *rows, int max) {
  int k = 0;
  String f[11];
  eachBack("/faults.csv", 65536, [&](const String &l) {
    if (l.startsWith("time,") || l.indexOf(",PRE,") > 0) return true;
    fields(l, f, 11);
    FaultRow &r = rows[k++];
    String t = f[0];
    int sp = t.indexOf(' ');
    strlcpy(r.when, (sp > 0 ? t.substring(sp + 1, sp + 9) : t).c_str(), sizeof r.when);
    r.set = f[2] == "SET";
    r.code = strtoul(f[3].c_str(), nullptr, 16);
    r.kmh = f[5].toFloat(); r.rpm = f[6].toInt(); r.amp = f[7].toFloat(); r.volt = f[8].toFloat();
    return k < max;
  });
  return k;
}

// ---- parameter backups: /bk/NNN.bin (119 bytes) + /bk/index.csv ----
int loadBackups(BackupRow *rows, int max) {
  String l[10], f[3];
  int n = tail("/bk/index.csv", l, max < 10 ? max : 10);
  for (int i = 0; i < n; i++) {
    fields(l[i], f, 3);
    rows[i].id = f[0].toInt();
    strlcpy(rows[i].when, f[1].c_str(), sizeof rows[i].when);
    rows[i].sum = strtoul(f[2].c_str(), nullptr, 16);
  }
  return n;
}
int saveBackup(const uint8_t *img, uint32_t sum, const char *when, int lastId) {
  int id = lastId + 1;
  char p[24];
  snprintf(p, sizeof p, "/bk/%03d.bin", id);
  if (freeKB() < 16) makeRoom(16);
  File f = F->open(p, FILE_WRITE);
  if (!f) return lastId;
  f.write(img, votol::PARAM_BYTES);
  f.close();
  if (sizeOf(p) != votol::PARAM_BYTES) { F->remove(p); return lastId; }
  char l[64];
  snprintf(l, sizeof l, "%d,%s,%05X\n", id, when, (unsigned)sum);
  appendSure("/bk/index.csv", l, "id,time,check\n");
  return id;
}
bool loadBackup(int id, uint8_t *img) {
  char p[24];
  snprintf(p, sizeof p, "/bk/%03d.bin", id);
  File f = F->open(p, FILE_READ);
  if (!f) return false;
  bool ok = f.read(img, votol::PARAM_BYTES) == votol::PARAM_BYTES;
  f.close();
  return ok;
}
}  // namespace logger
