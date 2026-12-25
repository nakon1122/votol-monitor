#include <new>
// VOTOL Monitor - dashboard, logger, 402 m timer and parameter tuner for
// VOTOL EM-series controllers on the ESP32-3248S035 (CYD 3.5").
#include <Arduino.h>
#include <ArduinoJson.h>  // before i18n.h: its T() macro clashes with template names
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <sys/time.h>
#include <cmath>
#include <functional>
#include "config.h"
#include "display.h"
#include "gps.h"
#include "link.h"
#include "gps_sched.h"
#include "logger.h"
#ifdef VOTOL_WSCAN
#include "canspy.h"
#endif
#include "ota.h"
#include "ride.h"
#include "ui.h"
#include "web.h"
#include "net.h"
#include "cloud.h"
#include "blesetup.h"
#include "bmslink.h"
#include "crashinfo.h"

static UiState S;
static Settings cfg;
static ride::DragTimer drag;
static SemaphoreHandle_t lock;
static volatile bool needFull = true;
static uint32_t wifiScanAt = 0;
static int wifiListed = -1;  // scan results copied to the Wi-Fi page
#define LOCK() xSemaphoreTake(lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(lock)

// ------------------------------------------------------------------ time ----
static bool timeKnown = false;
static int64_t epochAtBootMs = 0;  // local time (tz applied) at millis() == 0
static int clockTzMin = 0;
static void setClock(uint64_t epochMs, int tzMin) {
  clockTzMin = tzMin;
  epochAtBootMs = (int64_t)epochMs + (int64_t)tzMin * 60000 - (int64_t)millis();
  timeKnown = true;
}
// "2026-11-03 18:42:01.250" or "+123.250" (seconds since power-on)
static void stamp(char *out, int n, uint32_t ms) {
  if (!timeKnown) { snprintf(out, n, "+%lu.%03lu", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000)); return; }
  int64_t t = epochAtBootMs + ms;
  time_t sec = (time_t)(t / 1000);
  struct tm tm;
  gmtime_r(&sec, &tm);
  snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d.%03d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
           tm.tm_min, tm.tm_sec, (int)(t % 1000));
}
static void shortWhen(char *out, int n) {  // "03 Nov 18:42"
  if (!timeKnown) { snprintf(out, n, "boot+%lus", (unsigned long)(millis() / 1000)); return; }
  static const char *M[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  time_t sec = (time_t)((epochAtBootMs + millis()) / 1000);
  struct tm tm;
  gmtime_r(&sec, &tm);
  snprintf(out, n, "%02d %s %02d:%02d", tm.tm_mday, M[tm.tm_mon], tm.tm_hour, tm.tm_min);
}

// -------------------------------------------------------------- settings ----
static const uint8_t CFG_VER = 5;
static int tzAtBoot = 7;
static void loadSettings() {
  Preferences p;
  p.begin("votol", true);
  if (p.getUChar("cfgv", 0) == CFG_VER) p.getBytes("cfg", &cfg, sizeof cfg);
  p.end();
  if (cfg.dragTarget > 2) cfg.dragTarget = 1;  // field added in v1.8.0 (older settings: 402 m)
  if (cfg.cloudTune > 1) cfg.cloudTune = 0;     // field added in v1.8.4 (default OFF)
  tzAtBoot = cfg.tzHours;
}
static uint32_t cfgDirtyAt = 0;
static void saveSettings() {
  Preferences p;
  p.begin("votol", false);
  p.putUChar("cfgv", CFG_VER);
  p.putBytes("cfg", &cfg, sizeof cfg);
  p.end();
}

// ------------------------------------------------------------------ trip ----
struct TripSnap {
  uint16_t id;
  char when[16];
  double distM, wh, ah, movingS, odoKm;
  float maxKmh, maxA;
  uint32_t secs;
};
static uint16_t tripId = 0;
static char tripWhen[16];
static double odoBase = 0;
static uint32_t tripStartMs = 0;
static TripRow snapRow(const TripSnap &t) {
  TripRow r;
  r.id = t.id; strlcpy(r.when, t.when, sizeof r.when);
  r.km = t.distM / 1000; r.maxKmh = t.maxKmh; r.avgKmh = t.movingS > 1 ? t.distM / t.movingS * 3.6 : 0;
  r.maxA = t.maxA; r.wh = t.wh; r.whKm = t.distM > 50 ? t.wh / (t.distM / 1000) : 0; r.secs = t.secs;
  return r;
}
static void saveTrip() {
  TripSnap t;
  t.id = tripId; strlcpy(t.when, tripWhen, sizeof t.when);
  t.distM = S.trip.distM; t.wh = S.trip.wh; t.ah = S.trip.ah; t.movingS = S.trip.movingS;
  t.maxKmh = S.trip.maxKmh; t.maxA = S.trip.maxA; t.secs = (millis() - tripStartMs) / 1000;
  t.odoKm = odoBase + S.trip.distM / 1000;
  Preferences p;
  p.begin("votol", false);
  p.putBytes("trip", &t, sizeof t);
  p.end();
}
// A trip is one key-on: it opens when the controller starts talking and closes when the
// controller has been silent for KEYOFF_MS (key off), or on "NEW TRIP". Every trip is kept,
// also short ones. "tripc" = 1 when the stored trip is already in /trips.csv.
static const uint32_t KEYOFF_MS = 10000;
static bool tripOpen = false;
static void closeTrip() {
  if (!tripOpen) return;
  saveTrip();
  Preferences p;
  p.begin("votol", false);
  TripSnap t;
  if (p.getBytes("trip", &t, sizeof t) == sizeof t) logger::tripRow(snapRow(t));
  p.putUChar("tripc", 1);
  p.end();
  odoBase += S.trip.distM / 1000;
  tripOpen = false;
  logger::flush();
  S.tripN = logger::loadTrips(S.trips, 8);
}
static void openTrip() {
  Preferences p;
  p.begin("votol", false);
  tripId = p.getUShort("tripid", 0) + 1;
  p.putUShort("tripid", tripId);
  p.putUChar("tripc", 0);
  p.end();
  S.trip = ride::Trip();
  S.gN = 0;
  tripStartMs = millis();
  shortWhen(tripWhen, sizeof tripWhen);
  logger::startTrip(tripId);
  tripOpen = true;
  saveTrip();
}
// fromBoot: the trip of the last power-on is listed if the board lost power before it closed.
// Otherwise ("NEW TRIP"): close this trip and, with the key on, start the next one.
static void newTrip(bool fromBoot) {
  if (fromBoot) {
    Preferences p;
    p.begin("votol", false);
    TripSnap t;
    if (p.getBytes("trip", &t, sizeof t) == sizeof t) {
      odoBase = t.odoKm;
      if (!p.getUChar("tripc", 0)) logger::tripRow(snapRow(t));
      p.putUChar("tripc", 1);
    }
    tripId = p.getUShort("tripid", 0);
    p.end();
    tripOpen = false;
  } else {
    closeTrip();
    if (S.linked) openTrip();
  }
  S.tripN = logger::loadTrips(S.trips, 8);
}
// key on / key off from the controller link (called every loop)
static void keyWatch(uint32_t now) {
  static uint32_t silentSince = 0;
  if (S.linked) {
    silentSince = 0;
    if (!tripOpen) { LOCK(); openTrip(); UNLOCK(); }
  } else if (tripOpen) {
    if (!silentSince) silentSince = now ? now : 1;
    else if (now - silentSince >= KEYOFF_MS) { LOCK(); closeTrip(); UNLOCK(); silentSince = 0; }
  }
}

// ------------------------------------------------------------------- GPS ----
// u-blox NAV-PVT preferred (speed accuracy + satellite time of each fix);
// any NMEA receiver works as a fallback.
static gps::Nmea nmea;
static gps::Ubx ubx;
static uint32_t gpsLast = 0, gpsCount = 0, gpsHzAt = 0;
static GpsSched gpsSched;
static double gpsOffset = 1e18;  // millis-clock seconds minus GPS seconds (smallest seen)
static uint32_t lastItow = 0;
// the controller talks to us, over the serial link or over CAN
static bool ctlAlive() {
#ifdef VOTOL_WSCAN
  if (canspy::alive()) return true;
#endif
  return vlink::alive();
}
static bool gpsUsable() { return S.gpsFix && millis() - gpsLast < 1500; }
static bool useGps() { return cfg.speedSrc != 0 && gpsUsable(); }
// Good enough to time a drag run from GPS.
static bool gpsDragOk() { return gpsUsable() && S.gpsSats >= 6 && (!S.gpsUbx || S.gpsSAcc <= 1.0f); }
static bool dragOnGps() { return cfg.speedSrc == 1 || (cfg.speedSrc == 2 && (gpsUsable() || !ctlAlive())); }
// Hybrid launch: first two moving RPM samples, extrapolated back to 0 km/h.
static double hyT0 = -1, hyT1 = -1, hyV1 = 0, hyStill = -1;
// ---- best run per distance (Preferences "bst0..2"; v1.7.x kept one 402 m best in "best")
struct OldDragResult {  // v1.7.x layout (4 splits)
  ride::Split s[4];
  float peakA, peakKw, minV;
  bool wheelspin, spinCorrected;
  float maxSlip;
};
static void loadBest() {  // S.best = best run of the chosen distance
  int ti = cfg.dragTarget <= 2 ? cfg.dragTarget : 1;
  char k[8], kw[8];
  snprintf(k, sizeof k, "bst%d", ti); snprintf(kw, sizeof kw, "bsw%d", ti);
  Preferences p;
  p.begin("votol", false);
  if (!p.isKey("bstm")) {  // one-time move of the old 402 m best
    OldDragResult o;
    if (p.getBytes("best", &o, sizeof o) == sizeof o && o.s[3].done) {
      ride::DragResult r;
      for (int i = 0; i < 4; i++) r.s[i] = o.s[i];
      r.n = 4; r.peakA = o.peakA; r.peakKw = o.peakKw; r.minV = o.minV;
      r.wheelspin = o.wheelspin; r.spinCorrected = o.spinCorrected; r.maxSlip = o.maxSlip;
      p.putBytes("bst1", &r, sizeof r);
      char w[16] = ""; p.getString("bestw", w, sizeof w); p.putString("bsw1", w);
    }
    p.putBool("bstm", true);
  }
  S.haveBest = false; S.bestWhen[0] = 0; S.best = ride::DragResult();
  // v2.0.0: records written before 1.9.8 have no "glitches" at the end (184 instead of 192 bytes); they were
  // taken for damaged and the best time was gone after the update
  size_t got = p.getBytes(k, &S.best, sizeof S.best);
  if (got >= offsetof(ride::DragResult, glitches) && got < sizeof S.best) S.best.glitches = 0;
  if (got >= offsetof(ride::DragResult, glitches) && S.best.finished()) {
    S.haveBest = true;
    p.getString(kw, S.bestWhen, sizeof S.bestWhen);
  } else S.best = ride::DragResult();
  p.end();
  S.best.n = ride::TARGET_SPLITS[ti];
}
static void saveBest(const ride::DragResult &r, const char *when) {
  char k[8], kw[8];
  int ti = ride::targetIx(r.n);
  snprintf(k, sizeof k, "bst%d", ti); snprintf(kw, sizeof kw, "bsw%d", ti);
  Preferences p;
  p.begin("votol", false);
  p.putBytes(k, &r, sizeof r);
  p.putString(kw, when);
  p.end();
}
static uint8_t appliedTarget = 255;
static void applyTarget() {  // distance setting changed: show that distance's best, re-arm if waiting
  if (cfg.dragTarget == appliedTarget) return;
  appliedTarget = cfg.dragTarget;
  loadBest();
  using ride::DragTimer;
  if (drag.state == DragTimer::ARMED || drag.state == DragTimer::READY) {
    drag.target = ride::TARGET_SPLITS[cfg.dragTarget];
    drag.arm();
  }
}
static uint32_t dragRunId = 0;   // uptime ms at the start of the current/last run
static int lastDragState = -1;
// ---- a run in progress is remembered in flash (v1.9.8): if the board restarts
// during the run (power cut, brownout under load, crash) the next start writes
// it to the history as "reset" with the reason and the splits it reached.
struct RunMark { uint32_t magic, rid; uint8_t n; float t[5], trap[5], peakA; char when[16]; };
static const uint32_t RUN_MAGIC = 0x52554E31;  // "RUN1"
static void runMarkSave(bool on) {
  Preferences p;
  p.begin("drun", false);
  if (!on) { if (p.isKey("m")) p.remove("m"); p.end(); return; }
  RunMark m{};
  m.magic = RUN_MAGIC; m.rid = dragRunId; m.n = drag.r.n; m.peakA = drag.r.peakA;
  for (int i = 0; i < ride::SPLITS; i++) if (drag.r.s[i].done) { m.t[i] = drag.r.s[i].t; m.trap[i] = drag.r.s[i].trapKmh; }
  shortWhen(m.when, sizeof m.when);
  p.putBytes("m", &m, sizeof m);
  p.end();
}
static void runMarkBoot(const char *why) {  // setup(), after the logger has started
  Preferences p;
  p.begin("drun", false);
  RunMark m{};
  bool have = p.getBytesLength("m") == sizeof m && p.getBytes("m", &m, sizeof m) == sizeof m && m.magic == RUN_MAGIC;
  if (p.isKey("m")) p.remove("m");
  p.end();
  if (!have) return;
  DragRow r;
  strlcpy(r.when, m.when, sizeof r.when);
  r.n = m.n >= 3 && m.n <= 5 ? m.n : 4; r.done = false; r.peakA = m.peakA; r.rid = m.rid;
  for (int i = 0; i < 5; i++) { r.t[i] = m.t[i]; r.trap[i] = m.trap[i]; }
  strlcpy(r.why, why, sizeof r.why);
  logger::dragRow(r);
}
static void armDrag() {
  double g = cfg.maxG10 / 10.0;
  drag.cfg = dragOnGps() ? ride::DragCfg::gps(cfg.rollout, g) : ride::DragCfg::rpm(cfg.rollout, g);
  drag.target = ride::TARGET_SPLITS[cfg.dragTarget <= 2 ? cfg.dragTarget : 1];
  drag.arm();
  S.dragWaitGps = drag.cfg.onGps && !gpsDragOk();
  hyT0 = hyT1 = hyStill = -1;
}
static void hybridRpm(double t, float kmh) {
  using ride::DragTimer;
  if (!drag.cfg.onGps || (drag.state != DragTimer::READY && drag.state != DragTimer::RUN)) return;
  if (kmh <= 0.05f) { if (hyT0 < 0) hyStill = t; return; }
  if (hyT0 < 0) { hyT0 = t; hyV1 = kmh; return; }
  if (hyT1 < 0) {
    hyT1 = t;
    double est = kmh > hyV1 ? hyT0 - hyV1 * (t - hyT0) / (kmh - hyV1) : hyT0;
    if (hyStill >= 0 && est < hyStill) est = hyStill;
    if (est > hyT0) est = hyT0;
    drag.launchHint(est);
  }
}
// One GPS speed sample (t = seconds on the millis clock).
// v1.9.8: a sample without a fix is not fed to a run (it reads 0 km/h: the run
// lost distance and stopped after 2 s); the controller RPM fills the gap.
static uint32_t gpsValidMs = 0;
static void gpsSample(double t, float kmh, bool fix) {
  gpsLast = millis();
  gpsCount++;
  S.gpsSeen = true;
  S.gpsKmh = kmh < 0 ? 0 : kmh;
  if (fix) gpsValidMs = millis();
  bool onGps = drag.cfg.onGps;  // armed in GPS mode
  S.dragWaitGps = onGps && drag.state == ride::DragTimer::ARMED && !gpsDragOk();
  if (onGps && fix && (gpsDragOk() || drag.state == ride::DragTimer::RUN)) drag.feed(t, S.gpsKmh, S.live.amp, S.live.volt);
  // no controller: the GPS drives the dashboard and the trip
  if (useGps() || !ctlAlive()) {
    S.src = useGps();
    if (!ctlAlive() && S.gpsFix) {
      S.kmh = S.gpsKmh;
      S.speedOk = true;
      S.trip.add(t, S.kmh, 0, 0);
      S.odoKm = odoBase + S.trip.distM / 1000;
    }
  }
}
static void gpsClock(uint16_t y, uint8_t mo, uint8_t d, uint8_t h, uint8_t mi, uint8_t se) {
  if (timeKnown || y < 2024) return;
  struct tm tm = {};
  tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d; tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = se;
  setenv("TZ", "UTC0", 1); tzset();
  setClock((uint64_t)mktime(&tm) * 1000, cfg.tzHours * 60);
}
static void gpsPoll() {
  while (Serial1.available()) {
    uint8_t b = (uint8_t)Serial1.read();
    if (ubx.push(b)) {
      const gps::Pvt &p = ubx.pvt;
      LOCK();
      S.gpsUbx = true;
      S.gpsFix = p.fixOk;
      S.gpsSats = p.numSV;
      S.gpsSAcc = p.sAccKmh;
      // GPS time of the fix mapped onto the millis clock: exact spacing
      // between samples, independent of serial / loop delays.
      double tg = p.iTOW / 1000.0, tm = millis() / 1000.0;
      if (p.iTOW < lastItow || tm - tg < gpsOffset - 5) gpsOffset = tm - tg;  // new week / first fix
      // the board clock drifts (up to ~50 ppm): let the offset creep up, else it only ever shrinks and the
      // GPS samples end up 0.1 s late after an hour
      if (lastItow && p.iTOW > lastItow && p.iTOW - lastItow < 5000) gpsOffset += (p.iTOW - lastItow) * 1e-7;
      if (tm - tg < gpsOffset) gpsOffset = tm - tg;
      lastItow = p.iTOW;
      gpsSample(tg + gpsOffset, p.kmh, p.fixOk);
      if (p.timeValid) gpsClock(p.year, p.mon, p.day, p.hour, p.min, p.sec);
      UNLOCK();
    }
    if (nmea.push((char)b) && !S.gpsUbx) {
      LOCK();
      S.gpsFix = nmea.fix.valid;
      S.gpsSats = nmea.fix.sats;
      S.gpsSAcc = 99;
      gpsSample(millis() / 1000.0, nmea.fix.kmh, nmea.fix.valid);
      uint32_t d = nmea.fix.dateDdmmyy, h = nmea.fix.utcHhmmss;
      if (nmea.fix.valid && d) gpsClock(2000 + d % 100, (d / 100) % 100, d / 10000, h / 10000, (h / 100) % 100, h % 100);
      UNLOCK();
    }
  }
  uint32_t now = millis();
  if (now - gpsHzAt >= 2000) {
    S.gpsHz = gpsCount * 1000.0f / (now - gpsHzAt);
    gpsCount = 0; gpsHzAt = now;
    if (now - gpsLast > 3000) { S.gpsFix = false; S.dragWaitGps = drag.cfg.onGps && drag.state == ride::DragTimer::ARMED; }
    // nothing heard: try the other baud rates; slow or no u-blox output: re-send the setup
    bool sendCfg;
    if (gpsSched.tick(now, gpsLast, S.gpsUbx, S.gpsHz, cfg.gpsRate ? 15 : 7, vlink::gpsSetupBlocked(),
                      (ctlAlive() && S.live.rpm != 0) || S.kmh > 3 || drag.state == ride::DragTimer::READY || drag.state == ride::DragTimer::RUN, sendCfg))
      Serial1.updateBaudRate(GpsSched::BAUDS[gpsSched.baudIx]);
    if (sendCfg) vlink::requestGpsConfig(cfg.gpsRate ? 25 : 10);
  }
}

// ----------------------------------------------------------- live frames ----
static ride::SecAgg sec;
static uint32_t secAt = 0, lastDetailMs = 0;
static logger::Row pre[50];
static int preN = 0, preHead = 0;
static uint32_t lastFaults = 0;
static int dragSaved = -1;  // 1 = current DONE result already saved

static void pushFaultRow(bool set, uint32_t code, const logger::Row &r) {
  memmove(&S.faults[1], &S.faults[0], sizeof(FaultRow) * 9);
  FaultRow &f = S.faults[0];
  char t[32];
  stamp(t, sizeof t, millis());
  const char *sp = strchr(t, ' ');
  strlcpy(f.when, sp ? sp + 1 : t, 9);
  f.set = set; f.code = code; f.kmh = r.kmh; f.amp = r.d.amp; f.volt = r.d.volt; f.rpm = r.d.rpm;
  if (S.faultN < 10) S.faultN++;
}

static const uint32_t PRE_MS_STEP = 480;  // rows before a fault: about every 0.5 s
static uint32_t preMs[50];
static volatile uint32_t liveSeq = 0;     // counts live values from either link
static void onLive(const votol::Live &in, uint32_t ms) {
  votol::Live d = in;
  if (d.faults & 1) { d.faults &= ~1u; d.gearBits |= 0x10; }   // "Brake" is the brake lever, not a fault
  LOCK();
  liveSeq = liveSeq + 1;
  S.live = d;
  double t = ms / 1000.0;
  float rpmKmh = ride::rpmToKmh(abs(d.rpm), cfg.circMm(), cfg.ratioX100 / 100.0f);
  bool g = useGps();
  S.src = g;
  S.kmh = g ? S.gpsKmh : rpmKmh;
  S.speedOk = true;
  S.kw = d.volt * d.amp / 1000;
  if (!(S.bms.link == bms::L_ONLINE && S.bms.have))  // the BMS knows the charge better than the voltage does
    S.soc = ride::socFromVolt(d.volt, cfg.cells, cfg.cellEmptyMv / 1000.0f, cfg.cellFullMv / 1000.0f);
  S.trip.add(t, S.kmh, d.amp, d.volt);
  S.odoKm = odoBase + S.trip.distM / 1000;
  if (!drag.cfg.onGps) drag.feed(t, rpmKmh, d.amp, d.volt);  // armed in RPM mode
  else {
    hybridRpm(t, rpmKmh);                                         // GPS run: launch moment from RPM
    if (drag.state == ride::DragTimer::RUN && millis() - gpsValidMs > 400)
      drag.feed(t, rpmKmh, d.amp, d.volt);                        // GPS lost its fix: RPM carries the run (v1.9.8)
  }
  // wheel slip: wheel speed (RPM) vs ground speed (GPS)
  S.slipOk = gpsUsable() && S.gpsKmh > 10;
  if (S.slipOk) {
    S.slipPct = (rpmKmh - S.gpsKmh) / S.gpsKmh * 100;
    drag.slip(S.slipPct);
  }
  logger::Row row = {d, S.kmh, S.trip.distM};
  char ts[32];
  stamp(ts, sizeof ts, ms);
  // detail log at the chosen rate (0 = every frame)
  uint8_t rate = LOG_RATES[cfg.logRate < 5 ? cfg.logRate : 0];
  if (!rate || ms - lastDetailMs >= 1000u / rate) { logger::detail(ts, row); lastDetailMs = ms; }
  // 1-second summary + graph
  sec.add(S.kmh, d.rpm, d.amp, d.volt, d.tCtrl, d.tMotor, d.faults);
  if (ms - secAt >= 1000) {
    logger::second(ts, sec, S.trip.wh, S.trip.distM);
    if (S.gN == 240) { memmove(S.gKmh, S.gKmh + 1, 239 * 4); memmove(S.gAmp, S.gAmp + 1, 239 * 4); S.gN--; }
    S.gKmh[S.gN] = sec.avgKmh(); S.gAmp[S.gN] = sec.avgA(); S.gN++;
    sec = ride::SecAgg();
    secAt = ms;
  }
  // faults: log the change plus the last 5 s before it
  if (d.faults != lastFaults) {
    if (d.faults & ~lastFaults) {
      char pt[32];
      uint32_t lastPre = 0;
      for (int i = 0; i < preN; i++) {
        int k = (preHead + 50 - preN + i) % 50;
        if (ms - preMs[k] > 8000 || (lastPre && preMs[k] - lastPre < PRE_MS_STEP)) continue;
        lastPre = preMs[k];
        stamp(pt, sizeof pt, preMs[k]);       // its own time (all rows used to carry the time of the fault)
        logger::fault(pt, "PRE", pre[k]);
      }
      logger::fault(ts, "SET", row);
      pushFaultRow(true, d.faults, row);
    } else {
      logger::fault(ts, "CLEAR", row);
      pushFaultRow(false, lastFaults, row);
    }
    lastFaults = d.faults;
  }
  pre[preHead] = row; preMs[preHead] = ms;
  preHead = (preHead + 1) % 50;
  if (preN < 50) preN++;
  UNLOCK();
}

// ------------------------------------------------------------ parameters ----
static bool cloudParamsWanted = false;  // the cloud page asked for a snapshot
static uint32_t cloudParamsSum = 0;     // checksum of the last snapshot sent
static void pushParamsLocked(bool force);
static void onParams(const votol::ParamImage &p, bool ok) {
  LOCK();
  bool writing = vlink::writeStage() != vlink::W_IDLE;  // read-back of a write: onWrite() has the last word
  S.busy = writing;
  if (ok) {
    S.params = p;
    if (!writing) memcpy(S.edit, p.b, votol::PARAM_BYTES);
    shortWhen(S.paramsWhen, sizeof S.paramsWhen);
    uint32_t sum = p.checkSum();
    if (!S.backupN || S.backups[0].sum != sum) {
      char w[16]; shortWhen(w, sizeof w);
      logger::saveBackup(p.b, sum, w, S.backupN ? S.backups[0].id : 0);
      S.backupN = logger::loadBackups(S.backups, 10);
    }
    if (!writing) { snprintf(S.msg, sizeof S.msg, "Read OK"); S.msgKind = 1; }
  } else {
    snprintf(S.msg, sizeof S.msg, "No answer from controller");
    S.msgKind = 2;
  }
  // a failed read in the background (controller off) must not repaint the whole screen
  if (ok || ui::page == PG_TUNE || ui::page == PG_EDIT || ui::page == PG_BACKUPS || ui::page == PG_CONFIRM) needFull = true;
  pushParamsLocked(false);
  UNLOCK();
}
#ifdef VOTOL_WSCAN
static void onSerialParams(const votol::ParamImage &p, bool ok) {   // nothing on the serial pins is normal on this board
  if (ok || !canspy::rateKbps()) onParams(p, ok);
}
#endif
static void onWrite(bool ok, const char *msg) {
  LOCK();
  S.busy = false;
  strlcpy(S.msg, msg, sizeof S.msg);
  S.msgKind = ok ? 1 : 2;
  // refused values stay in the editor, so they are listed and can be tried again
  if (ok) { memcpy(S.edit, S.params.b, votol::PARAM_BYTES); ui::go(PG_TUNE); }
  needFull = true;
  pushParamsLocked(true);
  UNLOCK();
}

// ------------------------------------------------------------------- web ----
// JSON API used by the web dashboard (src/web.cpp, assets/web/index.html).
struct J {
  String s;
  bool first = true;
  J &k(const char *key) { s += first ? "" : ","; first = false; s += "\""; s += key; s += "\":"; return *this; }
  J &n(const char *key, double v, int dec = 1) { k(key); char b[24]; snprintf(b, 24, "%.*f", dec, std::isfinite(v) ? v : 0.0); s += b; return *this; }
  J &i(const char *key, long v) { k(key); s += String(v); return *this; }
  J &b(const char *key, bool v) { k(key); s += v ? "true" : "false"; return *this; }
  J &t(const char *key, const char *v) {
    k(key); s += "\"";
    for (const char *p = v; *p; p++) { if (*p == '"' || *p == '\\') s += '\\'; s += *p; }
    s += "\""; return *this;
  }
  J &raw(const char *key, const String &v) { k(key); s += v; return *this; }
  String obj() { return "{" + s + "}"; }
};
static String splitsJson(const ride::DragResult &r) {
  String o = "[";
  for (int i = 0; i < ride::SPLITS; i++) {
    J j;
    j.b("done", r.s[i].done).n("t", r.s[i].t, 3).n("v", r.s[i].trapKmh, 1).n("a", r.s[i].peakA, 0);
    o += (i ? "," : "") + j.obj();
  }
  return o + "]";
}
static const char *const DRAG_STATE[6] = {"IDLE", "ARMED", "READY", "RUN", "DONE", "ABORTED"};
static String liveJsonLocked() {
  char f[96];
  votol::faultText(S.live.faults, f, sizeof f);
  J g; g.b("seen", S.gpsSeen).b("fix", S.gpsFix).b("ubx", S.gpsUbx).i("sats", S.gpsSats).n("hz", S.gpsHz).n("acc", S.gpsSAcc, 2);
  J tr; tr.n("km", S.trip.distM / 1000, 2).n("max", S.trip.maxKmh).n("avg", S.trip.avgKmh()).n("maxA", S.trip.maxA)
         .n("wh", S.trip.wh, 0).n("whkm", S.trip.whPerKm());
  J d; d.t("state", DRAG_STATE[drag.state]).n("el", drag.elapsed(millis() / 1000.0), 2).n("dist", drag.distance())
        .n("spd", drag.speedKmh()).b("gps", drag.cfg.onGps).b("wait", S.dragWaitGps).b("roll", cfg.rollout)
        .i("n", drag.r.n).i("target", cfg.dragTarget).raw("sp", splitsJson(drag.r)).n("peakA", drag.r.peakA, 0).n("peakKw", drag.r.peakKw).b("spin", drag.r.wheelspin)
        .b("spinCorr", drag.r.spinCorrected).i("glitch", drag.r.glitches).n("maxSlip", drag.r.maxSlip, 0).b("slipOk", S.slipOk).n("slip", S.slipPct, 0)
        .b("hybrid", drag.cfg.onGps && S.linked)
        .raw("rid", String(dragRunId)).b("haveBest", S.haveBest).i("bestN", S.best.n).raw("best", splitsJson(S.best)).t("bestWhen", S.bestWhen);
  char gs[2] = {S.linked ? "LMHS"[S.live.gear()] : '-', 0};
  J j;
  j.b("linked", S.linked).b("speedOk", S.speedOk).n("kmh", S.kmh).i("rpm", S.live.rpm).n("volt", S.live.volt)
   .n("amp", S.live.amp).n("kw", S.kw, 2).i("soc", S.soc).i("tc", S.live.tCtrl).i("tm", S.live.tMotor)
   .t("gear", gs)
   .t("status", votol::STATUS_NAMES[S.live.status < 8 ? S.live.status : 0]).i("faults", S.live.faults).t("fault", f)
   .n("hz", S.hz).i("baud", S.baud).i("src", S.src).raw("gps", g.obj()).raw("trip", tr.obj()).n("odo", S.odoKm, 1)
   .t("fw", S.fw).b("sd", S.sd).i("freeKB", S.fsFreeKB).i("maxKmh", cfg.maxKmh).i("maxAmp", cfg.maxAmp)
   .i("dash", cfg.dash).raw("drag", d.obj())
#ifdef VOTOL_WSCAN
   .raw("can", canspy::brief())
#endif
   
   .raw("raw", String("[") + S.live.raw[0] + "," + S.live.raw[1] + "," + S.live.raw[2] + "]");  // unknown bytes 9/18/19
  return j.obj();
}
static String listsJson() {
  String t = "[", f = "[", r = "[", b = "[";
  for (int i = 0; i < S.tripN; i++) {
    J j; const TripRow &x = S.trips[i];
    j.i("id", x.id).t("when", x.when).n("km", x.km, 2).n("max", x.maxKmh).n("maxA", x.maxA).n("whkm", x.whKm);
    t += (i ? "," : "") + j.obj();
  }
  for (int i = 0; i < S.faultN; i++) {
    J j; const FaultRow &x = S.faults[i]; char n[80]; votol::faultText(x.code, n, sizeof n);
    j.t("when", x.when).b("set", x.set).t("name", n).n("kmh", x.kmh).n("amp", x.amp).n("volt", x.volt);
    f += (i ? "," : "") + j.obj();
  }
  for (int i = 0; i < S.runN; i++) {
    J j; const DragRow &x = S.runs[i];
    String ts = "[", vs = "[";
    for (int k = 0; k < x.n && k < 5; k++) { ts += String(k ? "," : "") + String(x.t[k], 3); vs += String(k ? "," : "") + String(x.trap[k], 1); }
    j.t("when", x.when).i("n", x.n).b("done", x.done).t("why", x.why).raw("rid", String(x.rid)).raw("t", ts + "]").raw("v", vs + "]").n("peakA", x.peakA, 0);
    r += (i ? "," : "") + j.obj();
  }
  for (int i = 0; i < S.backupN; i++) {
    J j; j.i("id", S.backups[i].id).t("when", S.backups[i].when).i("sum", S.backups[i].sum);
    b += (i ? "," : "") + j.obj();
  }
  String g = "{\"kmh\":[", a = "\"amp\":[";
  for (int i = 0; i < S.gN; i++) { g += String(i ? "," : "") + String(S.gKmh[i], 1); a += String(i ? "," : "") + String(S.gAmp[i], 1); }
  J j; j.raw("trips", t + "]").raw("faults", f + "]").raw("runs", r + "]").raw("backups", b + "]")
       .raw("graph", g + "]," + a + "]}");
  return j.obj();
}
static String paramsJson() {
  String fl = "[";
  bool have = S.params.complete();
  for (int i = 0; i < votol::PARAM_COUNT && have; i++) {
    const votol::ParamDef &d = votol::PARAMS[i];
    J j;
    j.i("i", i).t("g", d.group).t("n", d.name).t("u", d.unit).i("d", d.dec)
     .n("v", votol::shown(S.edit, d), d.dec).n("o", votol::shown(S.params.b, d), d.dec)
     .i("r", votol::getRaw(S.edit, d)).i("ro", votol::getRaw(S.params.b, d)).i("st", d.step).i("mn", d.min).i("mx", d.max).b("adv", d.adv);
    fl += (i ? "," : "") + j.obj();
  }
  J j;
  j.b("have", have).b("busy", S.busy).t("when", S.paramsWhen).i("sum", have ? S.params.checkSum() : 0)
   .t("msg", S.msg).i("kind", S.msgKind).b("stopped", S.linked && S.live.rpm == 0).b("linked", S.linked)
   .i("stage", vlink::writeStage()).i("try", vlink::writeTry())
   .i("lastBackup", S.backupN ? S.backups[0].id : 0).raw("fields", fl + "]")
#ifdef VOTOL_WRITE_LOCK
   .b("wlock", true)
#endif
   ;
  return j.obj();
}
// Parameter snapshot for the cloud tune page (sent as a "params" event). Compact arrays keep it small:
// defs [i,group,name,unit,dec,step,min,max,adv,type], fields [i,raw now,raw on controller].
static String profJson();
static void jstr(String &o, const char *s);
static String paramsCloudJson() {
  bool have = S.params.complete();
  String defs = "[", fl = "[";
  for (int i = 0; i < votol::PARAM_COUNT && have; i++) {
    const votol::ParamDef &d = votol::PARAMS[i];
    String e = "[" + String(i) + ",";
    jstr(e, d.group); e += ","; jstr(e, d.name); e += ","; jstr(e, d.unit);
    e += "," + String(d.dec) + "," + String((long)d.step) + "," + String((long)d.min) + "," + String((long)d.max) + "," + (d.adv ? "1" : "0") + "," + String((int)d.type) + "]";
    defs += (i ? "," : "") + e;
    fl += String(i ? "," : "") + "[" + String(i) + "," + String((long)votol::getRaw(S.edit, d)) + "," + String((long)votol::getRaw(S.params.b, d)) + "]";
  }
  String bk = "[";
  for (int k = 0; k < S.backupN; k++) {
    String e = "[" + String(S.backups[k].id) + ",";
    jstr(e, S.backups[k].when);
    e += "," + String((unsigned long)S.backups[k].sum) + "]";
    bk += (k ? "," : "") + e;
  }
  J j;
  j.b("have", have).b("busy", S.busy).t("when", S.paramsWhen).i("sum", have ? S.params.checkSum() : 0)
   .t("msg", S.msg).i("kind", S.msgKind).b("stopped", S.linked && S.live.rpm == 0).b("linked", S.linked)
   .b("cloudTune", cfg.cloudTune).t("fw", VOTOL_FW).raw("defs", defs + "]").raw("fields", fl + "]").raw("backups", bk + "]")
   .raw("prof", profJson());
  return j.obj();
}
static void pushParamsLocked(bool force) {
  if (!cloud::configured()) return;
  uint32_t sum = S.params.complete() ? S.params.checkSum() : 0;
  if (!force && !cloudParamsWanted && sum == cloudParamsSum) return;  // background re-reads: only send changes
  cloudParamsWanted = false;
  cloudParamsSum = sum;
  cloud::event("params", paramsCloudJson());
}
// Settings exposed to the web page: key, pointer, min, max.
struct SetDef { const char *k; int lo, hi; };
static const SetDef SETS[] = {{"dash", 0, 2}, {"speedSrc", 0, 2}, {"logRate", 0, 4}, {"cells", 6, 40},
  {"cellEmptyMv", 2000, 4000}, {"cellFullMv", 3000, 4400}, {"maxKmh", 40, 400}, {"maxAmp", 50, 1500},
  {"backlight", 1, 5}, {"wifi", 0, 1}, {"tzHours", -12, 14}, {"rollout", 0, 1}, {"gpsRate", 0, 1},
  {"tyreW", 50, 300}, {"tyreA", 30, 100}, {"tyreR", 8, 21}, {"wheelCorr", -100, 100}, {"ratioX100", 50, 2000}, {"maxG10", 5, 25}, {"advanced", 0, 1}, {"dragTarget", 0, 2}, {"cloudTune", 0, 1}};
static int setGet(int i) {
  switch (i) {
  case 0: return cfg.dash; case 1: return cfg.speedSrc; case 2: return cfg.logRate; case 3: return cfg.cells;
  case 4: return cfg.cellEmptyMv; case 5: return cfg.cellFullMv; case 6: return cfg.maxKmh; case 7: return cfg.maxAmp;
  case 8: return cfg.backlight; case 9: return cfg.wifi; case 10: return cfg.tzHours; case 11: return cfg.rollout;
  case 12: return cfg.gpsRate; case 13: return cfg.tyreW; case 14: return cfg.tyreA; case 15: return cfg.tyreR;
  case 16: return cfg.wheelCorr; case 17: return cfg.ratioX100; case 18: return cfg.maxG10; case 19: return cfg.advanced; case 20: return cfg.dragTarget; default: return cfg.cloudTune;
  }
}
static void setPut(int i, int v) {
  v = v < SETS[i].lo ? SETS[i].lo : v > SETS[i].hi ? SETS[i].hi : v;
  switch (i) {
  case 0: cfg.dash = v; break; case 1: cfg.speedSrc = v; break; case 2: cfg.logRate = v; break; case 3: cfg.cells = v; break;
  case 4: cfg.cellEmptyMv = v; break; case 5: cfg.cellFullMv = v; break; case 6: cfg.maxKmh = v; break;
  case 7: cfg.maxAmp = v; break; case 8: cfg.backlight = v; break;
#ifdef VOTOL_HEADLESS
  case 9: cfg.wifi = 1; break;  // the web page is the only screen
#else
  case 9: cfg.wifi = v; break;
#endif
  case 10: cfg.tzHours = v; break; case 11: cfg.rollout = v; break;
  case 12: cfg.gpsRate = v; vlink::requestGpsConfig(v ? 25 : 10); break; case 13: cfg.tyreW = v; break;
  case 14: cfg.tyreA = v; break; case 15: cfg.tyreR = v; break; case 16: cfg.wheelCorr = v; break;
  case 17: cfg.ratioX100 = v; break;
  case 18: cfg.maxG10 = v; break;
  case 19: cfg.advanced = v; break;
  case 20: cfg.dragTarget = v; applyTarget(); break;
  default: cfg.cloudTune = v; break;
  }
}
// ---- launch profiles (Street / Launch) ----
static void saveProf() {
  Preferences p;
  p.begin("votol", false);
  p.putBytes("prof", &S.prof, sizeof S.prof);
  p.end();
}
static int profParam(int f) {
  for (int i = 0; i < votol::PARAM_COUNT; i++) if (!strcmp(votol::PARAMS[i].name, PROF_FIELDS[f])) return i;
  return 0;
}
static String profJson() {
  String o = "[";
  for (int q = 0; q < 2; q++) {
    J j; j.b("have", S.prof.have[q]);
    String v = "[";
    for (int f = 0; f < 3; f++) v += String(f ? "," : "") + String((long)S.prof.v[q][f]);
    j.raw("v", v + "]");
    o += (q ? "," : "") + j.obj();
  }
  String n = "[", now = "[";
  for (int f = 0; f < 3; f++) {
    n += String(f ? "," : "") + "\"" + PROF_FIELDS[f] + "\"";
    now += String(f ? "," : "") + String((long)(S.params.complete() ? votol::getRaw(S.params.b, votol::PARAMS[profParam(f)]) : 0));
  }
  J j; j.raw("p", o + "]").raw("names", n + "]").raw("now", now + "]").b("have", S.params.complete());
  return j.obj();
}
static String otaJson() {
  const ota::Status &o = ota::status();
  J j;
  j.t("version", VOTOL_FW).b("netOn", ota::staConfigured()).t("ssid", ota::staSsid()).b("connected", o.connected)
   .t("ip", o.ip).b("available", o.available).t("latest", o.latest).i("state", o.state).i("progress", o.progress)
   .t("msg", o.msg).b("rolledBack", o.rolledBack);
  return j.obj();
}
static String settingsJson() {
  J j;
  for (int i = 0; i < (int)(sizeof SETS / sizeof SETS[0]); i++) j.i(SETS[i].k, setGet(i));
  j.n("circMm", cfg.circMm(), 0).n("kmhAt1000", ride::rpmToKmh(1000, cfg.circMm(), cfg.ratioX100 / 100.0f));
#ifdef VOTOL_HEADLESS
  j.b("headless", true);
#else
  j.b("headless", false);
#endif
  return j.obj();
}
static void doActions(UiActions &a);
static const char *updateGuard();
// ------------------------------------------------------------------ cloud ----
static volatile uint32_t restartAt = 0;
static void jstr(String &o, const char *s) {
  o += '"';
  for (const char *p = s; *p; p++) { if (*p == '"' || *p == '\\') o += '\\'; if ((uint8_t)*p >= 0x20) o += *p; }
  o += '"';
}
// Samples for the cloud page: [uptime_ms, rpm, km/h, V, A, drag m, b9, b18, b19], sent in
// batches with every upload. 0.2 s apart, 0.05 s during a drag run (the cloud draws the
// run's speed / current / throttle trace from them). b9/b18/b19 = controller bytes whose
// meaning is not known yet (throttle search); the first 5 fields are as in v1.6.x.
static uint32_t cloudScanAt = 0;  // Wi-Fi scan asked from the cloud page: results go up for 2 minutes
// v1.8.3: samples stay in the ring until the cloud accepted them (a failed upload or a Wi-Fi
// drop-out no longer loses part of a drag trace); 60 s of a run on S3 boards, 15 s on the CYD.
#if defined(VOTOL_CYD35) || (!defined(VOTOL_HEADLESS) && !defined(VOTOL_S340) && !defined(VOTOL_P4C5))
static const int FR_N = 300;
#else
static const int FR_N = 600;    // 30 s of a run (uploads go out every 0.5 s; this only covers drop-outs)
#endif
static const int FR_PER_POST = 150;
// The cloud stores at most 8192 bytes per upload, counted with a space after every ',' and ':'. An upload over
// that is refused, and the same samples used to be sent again for ever: after 30 s without internet while
// riding the bike stayed "offline" (v2.0.0).
static const size_t POST_MAX = 7600;
static size_t storedSize(const char *p) { size_t n = 0; for (; *p; p++) n += (*p == ',' || *p == ':') ? 2 : 1; return n; }
static float frBuf[FR_N][9];
static uint32_t frT[FR_N];  // uptime kept as integer (a float loses ms after 4.6 h)
static int frHead = 0, frCount = 0;
static uint32_t frLast = 0;
static uint32_t frSeq = 0;      // samples produced so far
static uint32_t frSentTo = 0;   // sequence number after the last sample of the upload in flight
// RPM / A / V at the moment each drag split is crossed (cloud split table)
static float spRpm[ride::SPLITS], spAmp[ride::SPLITS], spVolt[ride::SPLITS];
static bool spSeen[ride::SPLITS];
static void splitSample() {  // under LOCK
  // a new run clears the result: forget the captured values too
  if (!drag.r.s[0].done) for (int i = 0; i < ride::SPLITS; i++) spSeen[i] = false;
  bool ctl = S.linked;
  for (int i = 0; i < ride::SPLITS; i++) {
    if (!drag.r.s[i].done || spSeen[i]) continue;
    spSeen[i] = true;
    spRpm[i] = ctl ? S.live.rpm : NAN;
    spAmp[i] = ctl ? S.live.amp : NAN;
    spVolt[i] = ctl ? S.live.volt : NAN;
  }
}
static void frameSample(uint32_t now) {  // under LOCK
  bool running = drag.state == ride::DragTimer::RUN;
  if (drag.state != lastDragState) {  // a run starts: new id (uptime ms, the time base of the samples) and trace
    if (running) { dragRunId = now; logger::traceStart(); }
    lastDragState = drag.state;
  }
  if (now - frLast < (running ? 50u : 200u)) return;
  frLast = now;
  bool ctl = S.linked;
  float *f = frBuf[frHead];
  frT[frHead] = now; f[0] = 0; f[1] = ctl ? S.live.rpm : 0; f[2] = S.speedOk ? S.kmh : 0; f[3] = ctl ? S.live.volt : 0; f[4] = ctl ? S.live.amp : 0;
  f[5] = running || drag.state == ride::DragTimer::DONE ? drag.distance() : -1;
  for (int i = 0; i < 3; i++) f[6 + i] = ctl ? S.live.raw[i] : -1;
  if (running) {
    logger::TraceSample t{};
    t.ms = now; t.d = f[5]; t.kmh10 = (uint16_t)(f[2] * 10); t.a10 = (int16_t)(f[4] * 10); t.rpm = (uint16_t)f[1]; t.v10 = (uint16_t)(f[3] * 10);
    for (int i = 0; i < 3; i++) t.raw[i] = ctl ? S.live.raw[i] : 0;
    logger::traceAdd(t);
  }
  frHead = (frHead + 1) % FR_N;
  if (frCount < FR_N) frCount++;
  frSeq++;
}
// upload accepted: drop the samples it carried; true = more are waiting
static bool frAck() {
  LOCK();
  uint32_t oldest = frSeq - frCount;
  if (frSentTo > oldest) {
    uint32_t drop = frSentTo - oldest;
    frCount = drop >= (uint32_t)frCount ? 0 : frCount - drop;
  }
  bool more = frCount > 20;
  UNLOCK();
  return more;
}

// ------------------------------------------------------------- smart BMS ----
// Live values every 0.3 s go to the cloud in batches (normally every 3 s, 10 samples);
// settings snapshots and write results go up as events (bms_params / bms_change).
static const int BM_N = 200;                 // 60 s of samples if the internet drops out
static uint32_t bmT[BM_N];
static float bmV[BM_N][4];                   // pack V, current A, SOC %, cell difference mV
static int bmHead = 0, bmCount = 0;
static uint32_t bmSeq = 0, bmSentTo = 0, bmNext = 0, bmPostAt = 0;
static void bmsSample(uint32_t now) {        // under LOCK
  if (S.bms.link != bms::L_ONLINE || !S.bms.have || S.bms.age > 5) { bmNext = 0; return; }
  if (bmNext && (int32_t)(now - bmNext) < 0) return;
  bmNext = (bmNext && now - bmNext < 300) ? bmNext + 300 : now + 300;  // steady 0.3 s steps
  const bms::Live &L = S.bms.live;
  bmT[bmHead] = now;
  bmV[bmHead][0] = L.volt; bmV[bmHead][1] = L.amp; bmV[bmHead][2] = L.soc; bmV[bmHead][3] = (L.cellMax() - L.cellMin()) * 1000;
  bmHead = (bmHead + 1) % BM_N;
  if (bmCount < BM_N) bmCount++;
  bmSeq++;
}
static bool bmAck() {
  LOCK();
  uint32_t oldest = bmSeq - bmCount;
  if (bmSentTo > oldest) {
    uint32_t drop = bmSentTo - oldest;
    bmCount = drop >= (uint32_t)bmCount ? 0 : bmCount - drop;
  }
  bool more = bmCount >= 30;
  UNLOCK();
  return more;
}
static void bmsPayload(String &o, uint32_t now) {  // under LOCK
  const BmsUi &b = S.bms;
  if ((b.link == bms::L_OFF && !b.mac[0]) || b.link == bms::L_NOBLE) return;
  static const char *const ST[] = {"off", "scan", "connect", "online", "lost", "noble"};
  o += ",\"bms\":{\"st\":\""; o += ST[b.link < 6 ? b.link : 0]; o += "\",\"br\":\""; o += bms::BRAND[b.brand < bms::BR_COUNT ? b.brand : 0];
  o += "\",\"nm\":"; jstr(o, b.name);
  o += ",\"rssi\":" + String(b.rssi);
  if (b.have) {
    const bms::Live &L = b.live;
    char t[320];
    snprintf(t, sizeof t, ",\"v\":%.2f,\"a\":%.1f,\"soc\":%.0f,\"rem\":%.1f,\"full\":%.1f,\"cyc\":%lu,\"t\":[%.0f,%.0f],\"mos\":%.0f,\"chg\":%s,\"dsg\":%s,\"bal\":%s,\"al\":%lu,\"balm\":%lu,\"age\":%.0f",
             L.volt, L.amp, L.soc, L.remainAh, L.fullAh, (unsigned long)L.cycles, L.temp[0], L.temp[1], L.mos, L.chg ? "true" : "false",
             L.dsg ? "true" : "false", L.bal ? "true" : "false", (unsigned long)L.alarms, (unsigned long)L.balMask, b.age);
    o += t;
    o += ",\"cells\":[";
    for (int i = 0; i < L.nCells; i++) { if (i) o += ","; o += String((int)lroundf(L.cell[i] * 1000)); }
    o += "]";
  }
  o += "}";
  // log batch: every 3 s (or right away when samples piled up after a drop-out)
  bool due = bmCount >= 10 || (bmCount && now - bmPostAt >= 3000);
  if (!due) { bmSentTo = bmSeq - bmCount; return; }
  bmPostAt = now;
  int n = bmCount < 40 ? bmCount : 40;  // oldest first
  int first = (bmHead - bmCount + BM_N) % BM_N;
  bmSentTo = bmSeq - bmCount + n;
  o += ",\"bms_log\":{\"ago\":" + String((unsigned long)(now - bmT[first])) + ",\"o\":[";
  for (int i = 0; i < n; i++) { int k = (first + i) % BM_N; if (i) o += ","; o += String((unsigned long)(bmT[k] - bmT[first])); }
  static const char *const KEY[4] = {"v", "a", "soc", "d"};
  static const int NDEC[4] = {2, 1, 0, 0};
  for (int f = 0; f < 4; f++) {
    o += "],\""; o += KEY[f]; o += "\":[";
    for (int i = 0; i < n; i++) { int k = (first + i) % BM_N; char t[16]; snprintf(t, sizeof t, "%s%.*f", i ? "," : "", NDEC[f], bmV[k][f]); o += t; }
  }
  o += "]}";
}
static String bmsParamsJson() {  // under LOCK
  const BmsUi &b = S.bms;
  int n = b.pHave ? bms::paramCount(b.brand) : 0;
  String defs = "[", v = "[";
  for (int i = 0; i < n; i++) {
    bms::ParamDef d = bms::param(b.brand, i);
    char t[160];
    snprintf(t, sizeof t, "%s[%d,", i ? "," : "", i);
    defs += t; jstr(defs, i18n::th(d.name)); defs += ","; jstr(defs, bms::isSwitch(d) ? "sw" : d.unit);
    snprintf(t, sizeof t, ",%g,%g,%g,%d,%d,%d,%d]", d.min, d.max, d.step, d.dec, bms::isSwitch(d) ? 1 : 0, d.below, d.above);
    defs += t;
    snprintf(t, sizeof t, "%s%.*f", i ? "," : "", d.dec, b.pv[i]);
    v += t;
  }
  J j;
  j.b("have", b.pHave).t("when", b.pWhen).t("brand", bms::BRAND[b.brand < bms::BR_COUNT ? b.brand : 0]).b("busy", b.busy)
   .t("msg", i18n::th(b.msg)).i("kind", b.msgKind).b("stopped", !S.speedOk || S.kmh < 1).raw("defs", defs + "]").raw("v", v + "]");
  return j.obj();
}
static void bmsPushParams() { if (cloud::configured()) cloud::event("bms_params", bmsParamsJson()); }
// write from the screen or the cloud: n changes (unified index, value)
static const char *bmsWrite(const int *idx, const float *val, int n, const char *by) {
  if (S.speedOk && S.kmh >= 1) return "Stop the bike first (0 km/h)";
  const char *why = bmslink::write(idx, val, n, by);
  if (!why) { strlcpy(S.bms.msg, "Writing...", sizeof S.bms.msg); S.bms.msgKind = 0; S.bms.busy = true; }
  return why;
}
static void bmsLoop(uint32_t now) {  // under LOCK
  if (bmslink::poll(S.bms)) {
    if (S.bms.pHave) shortWhen(S.bms.pWhen, sizeof S.bms.pWhen);
    bmsPushParams();
  }
  bmslink::WriteResult r;
  if (bmslink::takeWrite(r)) {
    memcpy(S.bms.pe, S.bms.pv, sizeof S.bms.pe);  // editor back to what the BMS holds now
    if (ui::page == PG_BMS_CONFIRM) ui::go(PG_BMS_SET);
    needFull = true;
    String set = "[";
    for (int k = 0; k < r.n; k++) {
      bms::ParamDef d = bms::param(S.bms.brand, r.idx[k]);
      char a[24], z[24];
      bms::format(d, r.before[k], a, sizeof a); bms::format(d, r.after[k], z, sizeof z);
      if (bms::isSwitch(d)) { strlcpy(a, i18n::th(a), sizeof a); strlcpy(z, i18n::th(z), sizeof z); }
      set += k ? ",[" : "[";
      jstr(set, i18n::th(d.name)); set += ","; jstr(set, bms::isSwitch(d) ? "sw" : d.unit); set += ","; jstr(set, a); set += ","; jstr(set, z);
      set += "]";
    }
    J j;
    j.t("by", r.by).b("ok", r.ok).t("msg", i18n::th(r.msg)).raw("set", set + "]");
    if (cloud::configured()) cloud::event("bms_change", j.obj());
    if (!strcmp(r.by, "cloud") && r.n) {  // tell the rider on the screen
      bms::ParamDef d = bms::param(S.bms.brand, r.idx[0]);
      char a[24], z[40];
      bms::format(d, r.before[0], a, sizeof a); bms::format(d, r.after[0], z, sizeof z);
      if (!bms::isSwitch(d)) { strlcat(z, " ", sizeof z); strlcat(z, d.unit, sizeof z); }
      i18n::lang = cfg.lang;
      snprintf(S.bms.cloudNote, sizeof S.bms.cloudNote, T("Cloud changed %s: %s > %s"), T(d.name), bms::isSwitch(d) ? T(a) : a, bms::isSwitch(d) ? T(z) : z);
    }
    bmsPushParams();
  }
  if (S.bms.link == bms::L_ONLINE && S.bms.have) S.soc = (int)lroundf(S.bms.live.soc);
  bmsSample(now);
#ifdef VOTOL_HEADLESS
  // no screen to pick a BMS: look for one now and then; exactly one found is taken automatically
  static uint32_t autoScanAt = 20000;
  if (!S.bms.mac[0] && S.bms.link == bms::L_OFF && (int32_t)(now - autoScanAt) > 0) { autoScanAt = now + 300000; bmslink::scan(); }
#endif
}
// Same fields as v1.6.x (the web dashboard reads them) + Wi-Fi list for remote control.
static void cloudPayload(String &o, int &rpm, bool &moving) {
  LOCK();
  bool ctl = S.linked;
  rpm = ctl ? S.live.rpm : 0;
  moving = rpm != 0 || drag.state == ride::DragTimer::RUN;
  char b[640];
  snprintf(b, sizeof b,
           "{\"firmware\":\"" VOTOL_FW VOTOL_EDITION "\",\"board\":\"%s\",\"controller_online\":%s,\"wifi_online\":true,\"wifi_rssi\":%d,"
           "\"uart_baud\":%lu,\"uart_hz\":%.1f,\"valid_frames\":%lu,\"bad_frames\":%lu,"
           "\"speed_kmh\":%.1f,\"voltage\":%.1f,\"current\":%.1f,\"power_kw\":%.2f,\"soc\":%d,"
           "\"controller_temp_c\":%d,\"motor_temp_c\":%d,\"fault_mask\":%lu,\"gear\":\"%c\","
           "\"gps\":{\"fix\":%s,\"sats\":%d},\"hotspot_clients\":%d,\"uptime_s\":%lu,",
           VOTOL_BOARD_KEY,
           ctl ? "true" : "false", net::rssi(), (unsigned long)S.baud, S.hz, (unsigned long)S.frames, (unsigned long)S.errors,
           S.speedOk ? S.kmh : 0.0f, ctl ? S.live.volt : 0.0f, ctl ? S.live.amp : 0.0f, ctl ? S.kw : 0.0f, S.soc,
           ctl ? S.live.tCtrl : 0, ctl ? S.live.tMotor : 0, (unsigned long)(ctl ? S.live.faults : 0),
           ctl ? "LMHS"[S.live.gear()] : '-', S.gpsFix ? "true" : "false", S.gpsSats, net::apClients(),
           (unsigned long)(millis() / 1000));
  o = b;
  o += "\"wifi_ssid\":"; jstr(o, net::ssid());
  o += ",\"wifi_saved\":[";
  for (int i = 0; i < net::count(); i++) { if (i) o += ","; jstr(o, net::saved(i).ssid); }
  o += "],\"hotspot\":"; jstr(o, net::apSsid());
  o += ",\"ip\":"; jstr(o, net::ip());
  o += ",\"host\":"; jstr(o, net::host());
  {  // firmware update status, so a failed install from the cloud page shows why
    const ota::Status &os = ota::status();
    o += ",\"ota_state\":" + String(os.state) + ",\"ota_progress\":" + String(os.progress) + ",\"ota_msg\":"; jstr(o, os.msg);
  }
  char d[200];
  snprintf(d, sizeof d, ",\"drag\":{\"state\":\"%s\",\"elapsed_s\":%.3f,\"distance_m\":%.1f,\"run_id\":\"%lu\",\"target_m\":%d,\"splits\":",
           DRAG_STATE[drag.state], drag.elapsed(millis() / 1000.0),
           drag.state == ride::DragTimer::DONE ? drag.r.targetM() : drag.distance(), (unsigned long)dragRunId, (int)(drag.r.targetM() + 0.5));
  o += d;
  o += "[";
  for (int i = 0; i < ride::SPLITS; i++) {
    const ride::Split &x = drag.r.s[i];
    char sp[180];
    int n = snprintf(sp, sizeof sp, "%s{\"done\":%s,\"t\":%.3f,\"v\":%.1f,\"a\":%.0f,\"peak_a\":%.0f", i ? "," : "", x.done ? "true" : "false", x.t, x.trapKmh, x.peakA, x.peakA);
    if (x.done && spSeen[i] && !isnan(spRpm[i]))
      snprintf(sp + n, sizeof sp - n, ",\"rpm\":%.0f,\"amp\":%.1f,\"voltage\":%.1f}", spRpm[i], spAmp[i], spVolt[i]);
    else
      snprintf(sp + n, sizeof sp - n, "}");
    o += sp;
  }
  o += "]}";
  o += ",\"wifi_drops\":" + String(net::dropCount());
  if (cloudScanAt && millis() - cloudScanAt < 120000) {
    bool busy = net::scanBusy();
    o += String(",\"wifi_scan_busy\":") + (busy ? "true" : "false");
    if (!busy) o += ",\"wifi_scan\":" + net::scanJson();
  }
  bmsPayload(o, millis());
  o += ",\"frames\":[";
  size_t used = storedSize(o.c_str()) + 40;   // + hardware id
  int frMax = frCount < FR_PER_POST ? frCount : FR_PER_POST, frSend = 0;  // oldest first
  for (; frSend < frMax; frSend++) {
    int k = (frHead - frCount + frSend + FR_N) % FR_N;
    const float *f = frBuf[k];
    char fr[110];
    snprintf(fr, sizeof fr, "%s[%lu,%d,%.1f,%.1f,%.1f,%.1f,%d,%d,%d]", frSend ? "," : "", (unsigned long)frT[k], (int)f[1], f[2], f[3], f[4], f[5],
             (int)f[6], (int)f[7], (int)f[8]);
    size_t n = storedSize(fr);
    if (used + n > POST_MAX) break;
    used += n;
    o += fr;
  }
  o += "]";
  frSentTo = frSeq - frCount + frSend;
  if (frCount > frSend) moving = true;
  o += "}";
  UNLOCK();
}
static String cloudCmd(const String &cmd, const String &args, bool &ok) {
  DynamicJsonDocument a(3072);
  deserializeJson(a, args);
  String out;
  LOCK();
  UiActions act;
  if (cmd == "wifi_add") {
    const char *ss = a["ssid"] | "";
    const char *pw = a["pass"] | "";
    ok = net::add(ss, pw);
    out = ok ? String("saved ") + ss : "bad network name or password";
  } else if (cmd == "wifi_remove") {
    const char *ss = a["ssid"] | "";
    ok = net::remove(ss);
    out = ok ? String("removed ") + ss : "not saved on the module";
  } else if (cmd == "wifi_scan") {
    if (!net::scanBusy()) net::scanStart();
    cloudScanAt = millis();
    out = "scanning";
  } else if (cmd == "ota_check") { ota::check(); out = "checking"; }
  else if (cmd == "ota_install") {
    const char *why = updateGuard();
    if (why) { ok = false; out = why; } else { ota::install(); out = "installing"; }
  } else if (cmd == "restart") {
    const char *why = updateGuard();
    if (why) { ok = false; out = why; } else { restartAt = millis() + 1500; out = "restarting"; }
  } else if (cmd == "drag_arm") { act.armDrag = true; doActions(act); out = "armed"; }
  else if (cmd == "drag_cancel") { act.cancelDrag = true; doActions(act); out = "cancelled"; }
  else if (cmd == "params_get") { pushParamsLocked(true); out = "sent"; }
  else if (cmd == "params_read") {
    if (!S.linked) { ok = false; out = "controller not connected"; }
    else if (S.busy) { ok = false; out = "busy"; }
    else { cloudParamsWanted = true; act.readParams = true; doActions(act); out = "reading"; }
  } else if (cmd == "params_restore") {  // load a backup into the editor (not written yet)
    act.restoreBackup = a["id"] | -1;
    if (act.restoreBackup < 0) { ok = false; out = "no backup id"; }
    else { doActions(act); pushParamsLocked(true); out = S.msg; }
  } else if (cmd == "params_write") {
    // args {sum: checksum the page edited from, set: [[index, raw], ...]}
    uint32_t sum = a["sum"] | 0UL;
    JsonArray set = a["set"].as<JsonArray>();
    if (!cfg.cloudTune) { ok = false; out = "Cloud tuning is OFF on the module (Settings)"; }
    else if (!S.params.complete()) { ok = false; out = "read the controller first"; }
    else if (sum != S.params.checkSum()) { ok = false; out = "values changed on the controller: read again"; pushParamsLocked(true); }
    else if (!S.linked || S.live.rpm != 0) { ok = false; out = "Stop the bike first (0 RPM)"; }
    else if (S.busy) { ok = false; out = "busy"; }
    else if (drag.state == ride::DragTimer::RUN) { ok = false; out = "drag run in progress"; }
    else if (set.isNull() || set.size() == 0) { ok = false; out = "nothing to write"; }
    else {
      memcpy(S.edit, S.params.b, votol::PARAM_BYTES);
      int n = 0;
      for (JsonVariant v : set) {
        int i = v[0] | -1;
        if (i < 0 || i >= votol::PARAM_COUNT) continue;
        votol::setRaw(S.edit, votol::PARAMS[i], v[1] | 0L);  // clamped to the allowed range
        n++;
      }
      if (!n) { ok = false; out = "nothing to write"; }
      else { act.writeParams = true; doActions(act); out = "writing " + String(n) + " value(s)"; }
    }
  }
  else if (cmd == "bms_get") { bmsPushParams(); out = "sent"; }
  else if (cmd == "bms_read") {
    if (S.bms.link != bms::L_ONLINE) { ok = false; out = "BMS not connected"; }
    else { bmslink::readSettings(); out = "reading"; }
  } else if (cmd == "bms_write") {
    // args {set: [[index, value], ...]} (index into the list of the bms_params snapshot)
    JsonArray set = a["set"].as<JsonArray>();
    int idx[16], n = 0;
    float val[16];
    if (!set.isNull())
      for (JsonVariant v : set) {
        if (n >= 16) break;
        int i = v[0] | -1;
        if (i < 0 || i >= bms::paramCount(S.bms.brand) || !v[1].is<float>()) continue;
        idx[n] = i; val[n] = v[1].as<float>(); n++;
      }
    const char *why = n ? bmsWrite(idx, val, n, "cloud") : "nothing to write";
    if (why) { ok = false; out = why; } else out = "writing " + String(n) + " value(s)";
  }
  else { ok = false; out = "unknown command"; }
  UNLOCK();
  return out;
}
static String wifiJson() {
  String o = "{\"saved\":" + net::listJson() + ",\"online\":" + String(net::online() ? "true" : "false");
  o += ",\"ssid\":"; jstr(o, net::ssid());
  o += ",\"ip\":"; jstr(o, net::ip());
  o += ",\"host\":"; jstr(o, net::host());
  o += ",\"rssi\":" + String(net::rssi()) + ",\"channel\":" + String(net::channel());
  o += ",\"hotspot\":"; jstr(o, net::apSsid());
  o += ",\"clients\":" + String(net::apClients()) + ",\"scanBusy\":" + String(net::scanBusy() ? "true" : "false");
  o += ",\"scan\":" + net::scanJson() + "}";
  return o;
}
static String cloudJson() {
  String o = "{\"cloud\":" + cloud::statusJson() + ",\"ble\":";
  jstr(o, blesetup::state());
  o += ",\"bleLeft\":" + String(blesetup::secondsLeft());
  o += String(",\"bleOn\":") + (blesetup::enabled() ? "true" : "false") + "}";
  return o;
}
static void onBleSetup(const char *ssid, const char *pass, const char *token) {
  net::add(ssid, pass);
  cloud::setToken(token);
}
static String api(const String &path, const std::function<String(const char *)> &arg, int &code) {
  code = 200;
  LOCK();
  String out;
  UiActions a;
  if (path == "/api/live") out = liveJsonLocked();
  else if (path == "/api/lists") out = listsJson();
  else if (path == "/api/runs") {  // drag history, newest first (up to 50)
    DragRow *rows = new (std::nothrow) DragRow[logger::DRAG_ROWS_MAX];  // only while answering
    int n = rows ? logger::loadDrag(rows, logger::DRAG_ROWS_MAX) : 0;
    out = "[";
    for (int i = 0; i < n; i++) {
      const DragRow &x = rows[i];
      J j; String ts = "[", vs = "[";
      for (int k = 0; k < x.n && k < 5; k++) { ts += String(k ? "," : "") + String(x.t[k], 3); vs += String(k ? "," : "") + String(x.trap[k], 1); }
      j.t("when", x.when).i("n", x.n).b("done", x.done).t("why", x.why).raw("rid", String(x.rid)).raw("t", ts + "]").raw("v", vs + "]").n("peakA", x.peakA, 0);
      out += (i ? "," : "") + j.obj();
    }
    out += "]";
    delete[] rows;
  }
  else if (path == "/api/params") out = paramsJson();
  else if (path == "/api/settings") out = settingsJson();
  else if (path == "/api/drag") {
    String c = arg("cmd");
    if (c == "arm") a.armDrag = true; else a.cancelDrag = true;
    doActions(a);
    out = liveJsonLocked();
  } else if (path == "/api/params/read") { if (!S.busy) a.readParams = true; doActions(a); out = paramsJson(); }
  else if (path == "/api/params/set") {
    int i = arg("i").toInt();
    if (S.params.complete() && i >= 0 && i < votol::PARAM_COUNT) {
      const votol::ParamDef &d = votol::PARAMS[i];
      votol::setRaw(S.edit, d, arg("raw").toInt());
    }
    out = paramsJson();
  } else if (path == "/api/params/setmany") {   // "i:raw,i:raw,..." from a saved parameter file
    String q = arg("s");
    if (S.params.complete()) {
      int st = 0;
      while (st < (int)q.length()) {
        int c = q.indexOf(',', st); if (c < 0) c = q.length();
        String it = q.substring(st, c);
        int k = it.indexOf(':');
        int i = k > 0 ? it.substring(0, k).toInt() : -1;
        if (i >= 0 && i < votol::PARAM_COUNT) votol::setRaw(S.edit, votol::PARAMS[i], it.substring(k + 1).toInt());
        st = c + 1;
      }
    }
    out = paramsJson();
  } else if (path == "/api/params/undo") { memcpy(S.edit, S.params.b, votol::PARAM_BYTES); out = paramsJson(); }
  else if (path == "/api/params/restore") { a.restoreBackup = arg("id").toInt(); doActions(a); out = paramsJson(); }
  else if (path == "/api/params/write") {
    if (arg("confirm") != "yes") { code = 400; out = "{\"error\":\"confirm=yes required\"}"; }
    else if (!S.linked || S.live.rpm != 0) { code = 409; out = "{\"error\":\"Stop the bike first (0 RPM)\"}"; }
    else if (S.busy) { code = 409; out = "{\"error\":\"busy\"}"; }
    else { a.writeParams = true; doActions(a); out = paramsJson(); }
  } else if (path == "/api/set") {
    String k = arg("k");
    for (int i = 0; i < (int)(sizeof SETS / sizeof SETS[0]); i++)
      if (k == SETS[i].k) { setPut(i, arg("v").toInt()); a.settingsChanged = true; }
    doActions(a);
    needFull = true;
    out = settingsJson();
  } else if (path == "/api/clearfaults") { a.clearFaults = true; doActions(a); out = "{}"; }
  else if (path == "/api/newtrip") { a.newTrip = true; doActions(a); out = "{}"; }
  else if (path == "/api/trips") out = logger::tripsJson(60);
#ifdef VOTOL_WSCAN
  else if (path == "/api/can") out = canspy::json();
  else if (path == "/api/can/set") {
    if (arg("rate").length()) canspy::setRate(arg("rate").toInt());
    if (arg("ack").length()) canspy::setAck(arg("ack") == "1");
    if (arg("clear") == "yes") canspy::clear();
    if (arg("mark").length()) canspy::mark(arg("mark").c_str());
    if (arg("poll").length()) canspy::setPoll(arg("poll") == "1");
    out = canspy::json();
  }
#endif
#ifdef VOTOL_RAW_CAPTURE
  else if (path == "/api/raw") { if (arg("clear") == "yes") vlink::rawClear(); out = vlink::rawText(); }
#endif
  else if (path == "/api/faultlog") out = logger::faultsJson(60);
  else if (path == "/api/trip/del") {
    if (arg("all") == "yes") logger::clearTrips(tripOpen ? tripId : 0);
    else logger::delTrip(arg("id").toInt(), tripOpen ? tripId : 0);
    S.tripN = logger::loadTrips(S.trips, 8);
    out = logger::tripsJson(60);
  } else if (path == "/api/fault/del") {
    if (arg("all") == "yes") logger::clearFaults();
    else logger::delFault(arg("t").c_str(), arg("e").c_str());
    S.faultN = logger::loadFaults(S.faults, 10);
    out = logger::faultsJson(60);
  }
  else if (path == "/api/ota") out = otaJson();
  else if (path == "/api/ota/check") { ota::check(); out = otaJson(); }
  else if (path == "/api/ota/install") {
    const char *why = ota::uploadBlocked();
    if (why) { code = 409; J j; j.t("error", why); out = j.obj(); } else { ota::install(); out = otaJson(); }
  } else if (path == "/api/wifi") {
    String ss = arg("ssid");
    if (ss.length()) net::add(ss.c_str(), arg("pass").c_str());
    out = wifiJson();
  } else if (path == "/api/wifi/list") out = wifiJson();
  else if (path == "/api/wifi/remove") { net::remove(arg("ssid").c_str()); out = wifiJson(); }
  else if (path == "/api/wifi/scan") { if (!net::scanBusy()) net::scanStart(); out = wifiJson(); }
  else if (path == "/api/pair/start") {
    String code = blesetup::startGrant();
    out = "{\"code\":\"" + code + "\",\"url\":\"https://votol.battlab.net/#pair=" + code + "\",\"left\":180}";
  } else if (path == "/api/cloud") out = cloudJson();
  else if (path == "/api/ble") { blesetup::setEnabled(arg("on") == "1"); out = cloudJson(); }
  else if (path == "/api/cloud/token") {
    bool ok = cloud::setToken(arg("t").c_str());
    if (!ok) code = 400;
    out = cloudJson();
  } else if (path == "/api/cloud/forget") { cloud::forget(); out = cloudJson(); }
  else if (path == "/api/profile") out = profJson();
  else if (path == "/api/profile/set") {
    int q = arg("p").toInt() & 1, f = arg("f").toInt();
    if (f >= 0 && f < 3) {
      const votol::ParamDef &d = votol::PARAMS[profParam(f)];
      int32_t v = arg("raw").toInt();
      S.prof.v[q][f] = v < d.min ? d.min : v > d.max ? d.max : v;
      if (!S.prof.have[q] && S.params.complete())
        for (int k = 0; k < 3; k++) if (k != f) S.prof.v[q][k] = votol::getRaw(S.params.b, votol::PARAMS[profParam(k)]);
      S.prof.have[q] = 1;
      saveProf();
    }
    out = profJson();
  } else if (path == "/api/profile/capture") {
    int q = arg("p").toInt() & 1;
    if (S.params.complete()) {
      for (int k = 0; k < 3; k++) S.prof.v[q][k] = votol::getRaw(S.params.b, votol::PARAMS[profParam(k)]);
      S.prof.have[q] = 1; saveProf();
    }
    out = profJson();
  } else if (path == "/api/profile/apply") {
    int q = arg("p").toInt() & 1;
    if (S.prof.have[q] && S.params.complete())
      for (int k = 0; k < 3; k++) votol::setRaw(S.edit, votol::PARAMS[profParam(k)], S.prof.v[q][k]);
    out = paramsJson();
  }
  else { code = 404; out = "{\"error\":\"unknown\"}"; }
  UNLOCK();
  return out;
}

// ------------------------------------------------------------------ setup ----
// Updating is refused while riding or timing a run.
static const char *updateGuard() {
  if (ctlAlive() && S.live.rpm != 0) return "Motor turning: stop the bike (0 RPM) to update";
  if (drag.state == ride::DragTimer::RUN) return "Drag run in progress";
  return nullptr;
}

// ------------------------------------------------------- name change ----
// v1.8.6 renamed the project VOLTOL -> VOTOL, including the settings storage. Copy every saved value
// (Wi-Fi, cloud code, wheel, settings, display, update state) from the old names once, so nothing is lost.
// The old entries stay as they were (an older firmware still finds its settings after a rollback).
#include <esp_idf_version.h>
#include <nvs.h>
#include <nvs_flash.h>
static void copyNs(const char *from, const char *to) {
  nvs_handle_t src, dst;
  if (nvs_open(from, NVS_READONLY, &src) != ESP_OK) return;
  if (nvs_open(to, NVS_READWRITE, &dst) != ESP_OK) { nvs_close(src); return; }
#if ESP_IDF_VERSION_MAJOR >= 5
  nvs_iterator_t it = nullptr;
  esp_err_t e = nvs_entry_find("nvs", from, NVS_TYPE_ANY, &it);
  while (e == ESP_OK && it) {
#else
  nvs_iterator_t it = nvs_entry_find("nvs", from, NVS_TYPE_ANY);
  while (it) {
#endif
    nvs_entry_info_t in;
    nvs_entry_info(it, &in);
    const char *k = in.key;
    switch (in.type) {
    case NVS_TYPE_U8: { uint8_t v; if (nvs_get_u8(src, k, &v) == ESP_OK) nvs_set_u8(dst, k, v); break; }
    case NVS_TYPE_I8: { int8_t v; if (nvs_get_i8(src, k, &v) == ESP_OK) nvs_set_i8(dst, k, v); break; }
    case NVS_TYPE_U16: { uint16_t v; if (nvs_get_u16(src, k, &v) == ESP_OK) nvs_set_u16(dst, k, v); break; }
    case NVS_TYPE_I16: { int16_t v; if (nvs_get_i16(src, k, &v) == ESP_OK) nvs_set_i16(dst, k, v); break; }
    case NVS_TYPE_U32: { uint32_t v; if (nvs_get_u32(src, k, &v) == ESP_OK) nvs_set_u32(dst, k, v); break; }
    case NVS_TYPE_I32: { int32_t v; if (nvs_get_i32(src, k, &v) == ESP_OK) nvs_set_i32(dst, k, v); break; }
    case NVS_TYPE_U64: { uint64_t v; if (nvs_get_u64(src, k, &v) == ESP_OK) nvs_set_u64(dst, k, v); break; }
    case NVS_TYPE_I64: { int64_t v; if (nvs_get_i64(src, k, &v) == ESP_OK) nvs_set_i64(dst, k, v); break; }
    case NVS_TYPE_STR: {
      size_t n = 0;
      if (nvs_get_str(src, k, nullptr, &n) == ESP_OK && n) { char *b = (char *)malloc(n); if (b) { if (nvs_get_str(src, k, b, &n) == ESP_OK) nvs_set_str(dst, k, b); free(b); } }
      break;
    }
    case NVS_TYPE_BLOB: {
      size_t n = 0;
      if (nvs_get_blob(src, k, nullptr, &n) == ESP_OK && n) { void *b = malloc(n); if (b) { if (nvs_get_blob(src, k, b, &n) == ESP_OK) nvs_set_blob(dst, k, b, n); free(b); } }
      break;
    }
    default: break;
    }
#if ESP_IDF_VERSION_MAJOR >= 5
    e = nvs_entry_next(&it);
  }
  nvs_release_iterator(it);
#else
    it = nvs_entry_next(it);
  }
#endif
  nvs_commit(dst);
  nvs_close(dst);
  nvs_close(src);
}
static void migrateOldName() {
  nvs_flash_init();
  Preferences p;
  p.begin("votol", true);
  bool done = p.getUChar("renamed", 0) == 1;
  p.end();
  if (done) return;
  static const char *const OLD[6][2] = {{"vol" "tol", "votol"}, {"vol" "tol-ble", "votol-ble"}, {"vol" "tol-cloud", "votol-cloud"},
                                        {"vol" "tol-disp", "votol-disp"}, {"vol" "tol-net", "votol-net"}, {"vol" "tol-ota", "votol-ota"}};
  for (auto &m : OLD) copyNs(m[0], m[1]);
  p.begin("votol", false);
  p.putUChar("renamed", 1);
  p.end();
}

// start-up trace on the USB serial port (tools/serial_log.py records it), and the last
// step kept in memory that survives a reset: the next start shows where it stopped.
RTC_NOINIT_ATTR static uint32_t rtcMagic;
RTC_NOINIT_ATTR static char rtcStage[28];
static const uint32_t RTC_MAGIC = 0x564F5431;
static void stage(const char *s) { strlcpy(rtcStage, s, sizeof rtcStage); rtcMagic = RTC_MAGIC; }
void net::bootStage(const char *s) { stage(s); Serial.printf("[boot %6lu ms] %s\n", (unsigned long)millis(), s); }
static void bootLog(const char *step) {
  stage(step);
  Serial.printf("[boot %6lu ms] %-18s heap %u KB, psram %u KB\n", (unsigned long)millis(), step,
                (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getFreePsram() / 1024));
}
void setup() {
  char prevStage[28];  // where the previous start got to (before this start overwrites it)
  bool prevOk = rtcMagic == RTC_MAGIC;
  strlcpy(prevStage, prevOk ? rtcStage : "", sizeof prevStage);
  migrateOldName();  // before anything reads its settings
  ota::bootCheck();  // boot-loop protection after an update
  Serial.begin(115200);
  bootLog("start " VOTOL_FW);
  lock = xSemaphoreCreateMutex();
  loadSettings();
  i18n::lang = cfg.lang;
  {
    int why = (int)esp_reset_reason();
    Serial.printf("[boot] last reset reason %d (4 panic, 5 int wdt, 6 task wdt, 7 wdt, 9 brownout)\n", why);
    static const char *const R[] = {"?", "power", "ext", "sw", "crash", "int wdt", "task wdt", "wdt", "sleep", "brownout", "sdio"};
    const char *rs = why >= 0 && why <= 10 ? R[why] : "?";
    if (prevOk && strcmp(prevStage, "running") && strcmp(prevStage, "start " VOTOL_FW))  // stopped during start-up
      snprintf(S.bootNote, sizeof S.bootNote, T("Last start stopped at: %s (reset: %s)"), prevStage, rs);
    else if (prevOk && (why == 4 || why == 5 || why == 6 || why == 7 || why == 9))
      snprintf(S.bootNote, sizeof S.bootNote, T("Last run stopped: %s (%s)"), rs, prevStage);
    if (crashInfo(S.bootWhy, sizeof S.bootWhy, S.bootWhere, sizeof S.bootWhere))
      Serial.printf("[boot] crash: %s | %s\n", S.bootWhy, S.bootWhere);
    if (S.bootNote[0]) Serial.printf("[boot] %s\n", S.bootNote);
    // the Wi-Fi start crashed last time: leave the Wi-Fi chip alone this start so the screen works
    bool crashed = why == 4 || why == 5 || why == 6 || why == 7;
    if (prevOk && crashed && (!strcmp(prevStage, "web") || !strncmp(prevStage, "wifi", 4))) {
      net::disable();
      Serial.println("[boot] Wi-Fi safe mode for this start");
    }
  }
  displayBegin();
  bootLog("display");
  displayBacklight(cfg.backlight);
  S.fw = "VOTOL Monitor " VOTOL_FW VOTOL_EDITION;
  S.drag = &drag;
  ui::go(PG_BOOT);
  ui::draw(displayGfx(), S, cfg);
  displayCalibrate(false);
  displayFlush(true);
  bootLog("boot screen shown");
#ifndef VOTOL_HEADLESS   // no screen, nothing to read
  if (S.bootWhy[0] || S.bootWhere[0]) delay(12000);  // time to read / photograph it
  else if (S.bootNote[0]) delay(3000);
#endif
  S.sd = logger::begin();
  {
    int why = (int)esp_reset_reason();
    runMarkBoot(why == 9 ? "brownout" : why == 1 ? "power" : (why >= 4 && why <= 7) ? "crash" : why == 3 ? "restart" : "reset");
  }
  bootLog("storage");
  newTrip(true);
  S.runN = logger::loadDrag(S.runs, 10);
  S.faultN = logger::loadFaults(S.faults, 10);
  S.backupN = logger::loadBackups(S.backups, 10);
  applyTarget();
  bootLog("logs loaded");
  {
    Preferences p;
    p.begin("votol", true);
    p.getBytes("prof", &S.prof, sizeof S.prof);
    p.end();
  }
  Serial1.setRxBufferSize(2048);
  Serial1.begin(GpsSched::BAUDS[0], SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  web::begin(api, setClock);
  S.busy = true;             // the first parameter read is on its way (before the CAN task can finish it)
#ifdef VOTOL_WSCAN
  canspy::begin(onLive, onParams);
  web::addStream("/can.csv", "text/csv", "votol_can.csv", canspy::csv);
#endif
  web::setLive([] { LOCK(); String o = liveJsonLocked(); UNLOCK(); return o; }, [] { return (uint32_t)liveSeq; });
  bootLog("web");
#ifdef VOTOL_HEADLESS
  cfg.wifi = 1;
#endif
  net::begin(cfg.wifi);
  bootLog("wifi");
  ota::begin(VOTOL_BOARD_KEY, updateGuard);
  bootLog("ota");
  web::enable(cfg.wifi);
  cloud::begin(cloudPayload, cloudCmd);
  bootLog("cloud");
  cloud::setAck([] { bool a = frAck(); bool b = bmAck(); return a || b; });
  bmslink::begin();
  bootLog("bms");
  blesetup::begin(!cloud::configured(), onBleSetup);  // Bluetooth on all the time (setting) / 3-minute window for a new module
  bootLog("ble setup");
#ifdef VOTOL_WSCAN
  vlink::begin(onLive, onSerialParams, onWrite);
#else
  vlink::begin(onLive, onParams, onWrite);
#endif
  bootLog("votol link");
  vlink::requestGpsConfig(cfg.gpsRate ? 25 : 10);
  gpsSched.cfgAt = millis();
  delay(1200);
  // a new module waiting for its first Bluetooth setup: open the step-by-step setup page
  ui::go(strcmp(blesetup::state(), "boot-ready") ? PG_DASH : PG_PAIR);
  needFull = true;
  bootLog("setup done");
}

// ------------------------------------------------------------------- loop ----
static uint32_t lastUpd = 0, lastFlush = 0, lastSnap = 0, lastTouch = 0, lastDrawFrames = 0;
static bool touchDown = false;

static void doActions(UiActions &a) {
  if (a.readParams) {
    S.busy = true; S.msg[0] = 0;
#ifdef VOTOL_WSCAN
    if (canspy::rateKbps()) canspy::requestRead(); else
#endif
    vlink::requestRead();
  }
#ifdef VOTOL_WRITE_LOCK
  if (a.writeParams) { snprintf(S.msg, sizeof S.msg, VOTOL_WRITE_LOCK_MSG); S.msgKind = 2; }
#else
  if (a.writeParams) { S.busy = true; snprintf(S.msg, sizeof S.msg, "Writing..."); S.msgKind = 0; vlink::requestWrite(S.edit); }
#endif
  if (a.clearFaults) vlink::requestClearFaults();
  if (a.restoreBackup >= 0) {
    if (logger::loadBackup(a.restoreBackup, S.edit)) snprintf(S.msg, sizeof S.msg, "Backup #%d loaded", a.restoreBackup);
    else snprintf(S.msg, sizeof S.msg, "Backup #%d not found", a.restoreBackup);
    S.msgKind = 0;
  }
  if (a.armDrag) { armDrag(); dragSaved = -1; }
  if (a.cancelDrag) { drag.cancel(); S.dragWaitGps = false; }
  if (a.settingsChanged) {
#ifdef VOTOL_HEADLESS
    cfg.wifi = 1;
#endif
    {  // another time zone: shift the running clock (it used to need a restart)
      static int tzSet = 99;
      if (tzSet == 99) tzSet = tzAtBoot;
      if (cfg.tzHours != tzSet) {
        tzSet = cfg.tzHours;
        if (timeKnown) { epochAtBootMs += (int64_t)(cfg.tzHours * 60 - clockTzMin) * 60000; clockTzMin = cfg.tzHours * 60; }
      }
    }
    cfgDirtyAt = millis(); displayBacklight(cfg.backlight); web::enable(cfg.wifi);
    applyTarget();
  }
  if (a.newTrip) newTrip(false);
  if (a.checkUpdate) ota::check();
  if (a.installUpdate) {
    const char *why = updateGuard();
    if (why) { strlcpy(S.updMsg, why, sizeof S.updMsg); S.updFmt = why; S.updArg[0] = 0; } else ota::install();
  }
  if (a.profChanged) saveProf();
  if (a.blePair) blesetup::startScreen();
  if (a.bmsScan) bmslink::scan();
  if (a.bmsConnect >= 0 && a.bmsConnect < S.bms.foundN) bmslink::connect(S.bms.found[a.bmsConnect]);
  if (a.bmsForget) bmslink::forget();
  if (a.bmsRead) { bmslink::readSettings(); S.bms.busy = true; S.bms.msg[0] = 0; }
  if (a.bmsWrite) {
    int idx[16], n = 0;
    float val[16];
    for (int i = 0; i < bms::paramCount(S.bms.brand) && n < 16; i++)
      if (fabsf(S.bms.pe[i] - S.bms.pv[i]) > 1e-4f) { idx[n] = i; val[n] = S.bms.pe[i]; n++; }
    const char *why = n ? bmsWrite(idx, val, n, "screen") : "nothing to write";
    if (why) { strlcpy(S.bms.msg, why, sizeof S.bms.msg); S.bms.msgKind = 2; }
  }
  if (a.wifiScan && !net::scanBusy()) { net::scanStart(); wifiScanAt = millis(); wifiListed = -1; }
  if (a.wifiJoin && a.wifiSsid[0]) { net::add(a.wifiSsid, a.wifiPass); memset(a.wifiPass, 0, sizeof a.wifiPass); wifiListed = -1; }
  if (a.wifiForget && a.wifiSsid[0]) { net::remove(a.wifiSsid); wifiListed = -1; }
}

void loop() {
  uint32_t now = millis();
  web::loop();
  LOCK();
  net::loop();
  blesetup::loop();
  splitSample();
  frameSample(now);
  bmsLoop(now);
  UNLOCK();
  static uint32_t beatAt = 0;
  if (now - beatAt > 5000) {
    beatAt = now;
    Serial.printf("[run %6lu ms] page %d heap %u KB (min %u) psram %u KB wifi %d bms %d stack %u\n", (unsigned long)now, (int)ui::page,
                  (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMinFreeHeap() / 1024), (unsigned)(ESP.getFreePsram() / 1024),
                  (int)net::online(), (int)S.bms.link, bmslink::stackFree());
  }
  cloud::serialLoop();
  if (restartAt && (int32_t)(now - restartAt) > 0 && !updateGuard()) { logger::flush(); ESP.restart(); }
  ota::loop();
  {
    const ota::Status &o = ota::status();
    S.netOn = ota::staConfigured();
    strlcpy(S.netSsid, ota::staSsid(), sizeof S.netSsid);
    S.netConnected = o.connected;
    strlcpy(S.netIp, o.ip, sizeof S.netIp);
    S.updAvailable = o.available;
    strlcpy(S.updLatest, o.latest, sizeof S.updLatest);
    if (o.msg[0]) { strlcpy(S.updMsg, o.msg, sizeof S.updMsg); S.updFmt = o.fmt; strlcpy(S.updArg, o.arg, sizeof S.updArg); }
    S.updState = o.state;
    S.updProgress = o.progress;
    strlcpy(S.bleSt, blesetup::state(), sizeof S.bleSt);
    S.bleLeft = blesetup::secondsLeft();
    S.blePhone = blesetup::phone();
    S.cloudCfg = cloud::configured();
    S.cloudOk = cloud::online();
    S.rolledBack = o.rolledBack;
    bmslink::pause(o.state == ota::S_CHECKING || o.state == ota::S_DOWNLOADING);  // the download needs the memory
  }
  if (ui::page == PG_WIFI) {  // scan results for the on-screen Wi-Fi picker
    bool busy = net::scanBusy();
    if (!busy && now - wifiScanAt > 20000) { net::scanStart(); wifiScanAt = now; busy = true; }
    S.wifiScanning = busy;
    if (!busy && net::scanCount() != wifiListed) {
      wifiListed = net::scanCount();
      WifiNet tmp[10];
      int n = 0;
      for (int i = 0; i < net::scanCount(); i++) {
        String ss; int r; bool lk;
        if (!net::scanItem(i, ss, r, lk)) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) if (!strcmp(tmp[k].ssid, ss.c_str())) { dup = true; if (r > tmp[k].rssi) tmp[k].rssi = r; }
        if (dup) continue;
        WifiNet w{};
        strlcpy(w.ssid, ss.c_str(), sizeof w.ssid);
        w.rssi = (int8_t)(r < -127 ? -127 : r); w.lock = lk; w.saved = false;
        for (int k = 0; k < net::count(); k++) if (!strcmp(net::saved(k).ssid, w.ssid)) w.saved = true;
        if (n < 10) tmp[n++] = w;
        else {  // keep the 10 strongest
          int lo = 0;
          for (int k = 1; k < 10; k++) if (tmp[k].rssi < tmp[lo].rssi) lo = k;
          if (w.rssi > tmp[lo].rssi) tmp[lo] = w;
        }
      }
      for (int i = 1; i < n; i++) for (int k = i; k > 0 && tmp[k].rssi > tmp[k - 1].rssi; k--) { WifiNet t = tmp[k]; tmp[k] = tmp[k - 1]; tmp[k - 1] = t; }
      LOCK();
      memcpy(S.wifiNets, tmp, sizeof tmp);
      S.wifiN = n;
      UNLOCK();
    }
  } else wifiListed = -1;
  if (!timeKnown) {  // internet time (NTP, started by the cloud link) for the log and history dates
    time_t ut = time(nullptr);
    if (ut > 1700000000) setClock((uint64_t)ut * 1000, cfg.tzHours * 60);
  }
  gpsPoll();
  // link status
  S.linked = ctlAlive();
  keyWatch(now);
  S.uartSwap = vlink::swapped();
  if (!S.linked && !gpsUsable()) S.speedOk = false;
  S.hz = vlink::hz();
  S.baud = vlink::baud();
#ifdef VOTOL_WSCAN
  if (canspy::alive()) { S.hz = canspy::hz(); S.baud = canspy::rateKbps() * 1000; }
#endif
  S.frames = vlink::goodFrames();
  S.errors = vlink::badFrames();
  S.sd = logger::sd();
  S.heapKB = ESP.getFreeHeap() / 1024;
  strlcpy(S.ssid, web::ssid(), sizeof S.ssid);
  strlcpy(S.ip, cfg.wifi ? "http://192.168.4.1" : "-", sizeof S.ip);
  S.now = now / 1000.0;
  // finished run: save it. The best time shown on screen is replaced
  // only after the rider leaves the result screen, so it can show "NEW BEST".
  static bool pendingBest = false;
  static ride::DragResult pending;
  static char pendingWhen[16];
  // every run is saved to the history: finished at the chosen distance, or stopped
  // early after at least the first split (60 ft)
  bool ended = drag.state == ride::DragTimer::DONE || (drag.state == ride::DragTimer::ABORTED && drag.r.s[0].done);
  {
    static int marked = -1;  // splits stored in the flash mark, -1 = no mark
    if (drag.state == ride::DragTimer::RUN) {
      int k = drag.r.reached();
      if (k != marked && lastDragState == ride::DragTimer::RUN) { LOCK(); runMarkSave(true); UNLOCK(); marked = k; }  // id set by frameSample
    } else if (marked >= 0) { runMarkSave(false); marked = -1; }
  }
  // auto speed source: an armed timer follows what is there now (armed before the
  // controller answered = waited for a GPS that is not fitted; v1.9.8)
  if (cfg.speedSrc == 2 && (drag.state == ride::DragTimer::ARMED || drag.state == ride::DragTimer::READY) &&
      drag.cfg.onGps != dragOnGps()) { LOCK(); armDrag(); UNLOCK(); }
  if (ended && dragSaved != 1) {
    dragSaved = 1;
    bool done = drag.state == ride::DragTimer::DONE;
    DragRow r;
    shortWhen(r.when, sizeof r.when);
    r.n = drag.r.n; r.done = done;
    for (int i = 0; i < ride::SPLITS; i++) if (drag.r.s[i].done) { r.t[i] = drag.r.s[i].t; r.trap[i] = drag.r.s[i].trapKmh; }
    r.peakA = drag.r.peakA;
    r.rid = dragRunId;
    LOCK();
    logger::dragRow(r);              // the result first, then the graph
    logger::traceSave(dragRunId);
    S.runN = logger::loadDrag(S.runs, 10);
    UNLOCK();
    if (done && !drag.r.spinCorrected && drag.r.n == S.best.n && (!S.haveBest || drag.r.last().t < S.best.last().t)) {
      pending = drag.r; strlcpy(pendingWhen, r.when, sizeof pendingWhen); pendingBest = true;
      saveBest(pending, pendingWhen);
    }
  }
  if (drag.state != ride::DragTimer::DONE && drag.state != ride::DragTimer::ABORTED) {
    dragSaved = -1;
    if (pendingBest) {
      LOCK();
      if (pending.n == S.best.n) { S.best = pending; strlcpy(S.bestWhen, pendingWhen, sizeof S.bestWhen); S.haveBest = true; }
      UNLOCK();
      pendingBest = false;
    }
  }
  // touch
  int tx, ty;
  bool down = displayTouch(tx, ty);
  if (down && !touchDown && now - lastTouch > 180) {
    lastTouch = now;
    UiActions a;
    LOCK();
    bool redraw = ui::touch(tx, ty, S, cfg, a);
    doActions(a);
    UNLOCK();
    if (a.touchCal) { displayCalibrate(true); redraw = true; }
    if (redraw) needFull = true;
  }
  touchDown = down;
  S.wStage = (uint8_t)vlink::writeStage(); S.wTry = (uint8_t)vlink::writeTry();
  if (ui::tick(now)) needFull = true;
  // draw
  if (needFull) {
    needFull = false;
    static bool firstDraw = true;
    if (firstDraw) stage("first screen draw");
    LOCK();
    ui::draw(displayGfx(), S, cfg);
    UNLOCK();
    if (firstDraw) stage("first screen flush");
    displayFlush(true);
    if (firstDraw) { stage("running"); firstDraw = false; Serial.println("[boot] first screen shown"); }
    lastUpd = now;
  } else if (now - lastUpd >= 100 || (now - lastUpd >= 40 && liveSeq != lastDrawFrames)) {
    // redraw as soon as a new controller frame arrived (up to 25 Hz), else 10 Hz
    lastUpd = now;
    lastDrawFrames = liveSeq;
    LOCK();
    ui::update(displayGfx(), S, cfg);
    UNLOCK();
    displayFlush(false);
  }
  // housekeeping
  if (now - lastFlush >= 2000) {
    lastFlush = now;
    logger::flush();
    S.fsFreeKB = logger::freeKB();
    S.fsTotalKB = logger::totalKB();
  }
  {  // the board often loses power together with the key: keep the trip and odometer up to date
    // (every 10 s while moving and as soon as the bike stands; every 30 s it used to lose the last kilometre)
    static double savedM = 0; static uint16_t savedId = 0; static uint32_t stillAt = 0;
    bool moving = S.speedOk && S.kmh >= 1;
    if (moving) stillAt = now;
    bool more = tripOpen && (savedId != tripId || S.trip.distM > savedM + 1);
    if (more && (moving ? now - lastSnap >= 10000 : now - stillAt >= 700 && now - lastSnap >= 1000)) {
      lastSnap = now; savedM = S.trip.distM; savedId = tripId;
      LOCK(); saveTrip(); UNLOCK();
    } else if (tripOpen && now - lastSnap >= 60000) { lastSnap = now; LOCK(); saveTrip(); UNLOCK(); }
  }
  if (cfgDirtyAt && now - cfgDirtyAt > 2000) { cfgDirtyAt = 0; saveSettings(); }
  delay(5);
}
