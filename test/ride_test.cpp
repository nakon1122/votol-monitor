// g++ -std=c++17 -Iinclude -o ride_test test/ride_test.cpp && ./ride_test
#include "ride.h"
#include "gps.h"
#include <cstdio>
#include <cmath>
#include <cstring>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
using namespace ride;

// Ideal run: constant acceleration a until vmax, sampled every dt starting at phase.
static double worst = 0;
static void run(double a, double vmaxKmh, double dt, double phase, double launch, int target = 4) {
  DragTimer d;
  d.target = target;
  d.arm();
  double vmax = vmaxKmh / 3.6;
  for (double t = phase; t < launch + 90; t += dt) {
    double tau = t - launch, v = tau <= 0 ? 0 : std::min(a * tau, vmax);
    d.feed(t, v * 3.6, 100, 72);
    if (d.state == DragTimer::DONE) break;
  }
  CHECK(d.state == DragTimer::DONE);
  double tAcc = vmax / a, dAcc = 0.5 * a * tAcc * tAcc;
  CHECK(d.r.n == target);
  for (int i = 0; i < SPLITS; i++) {
    if (i >= target) { CHECK(!d.r.s[i].done); continue; }
    double D = SPLIT_M[i];
    double want = D <= dAcc ? sqrt(2 * D / a) : tAcc + (D - dAcc) / vmax;
    double vWant = (D <= dAcc ? a * want : vmax) * 3.6;
    double err = fabs(d.r.s[i].t - want);
    if (err > worst) worst = err;
    CHECK(err < 0.02);
    CHECK(fabs(d.r.s[i].trapKmh - vWant) < 1.0);
  }
}
int main() {
  CHECK(fabs(rpmToKmh(1000, 1884.96f, 1) - 113.1f) < 0.1);
  CHECK(fabs(tyreCircMm(130, 70, 17) - 1928.4f) < 1);
  for (double ph = 0; ph < 0.1; ph += 0.013) {
    run(3.0, 200, 0.1, ph, 1.537);   // 10 Hz UART
    run(5.5, 110, 0.1, ph, 2.011);   // hits top speed before 402 m
    run(4.0, 150, 0.04, ph, 0.777);  // 25 Hz GPS
    run(3.0, 200, 0.1, ph, 1.537, 3);  // 201 m run
    run(3.0, 200, 0.1, ph, 1.537, 5);  // 1000 m run
    run(2.0, 90, 0.1, ph, 0.9, 5);     // slow bike, 1000 m in ~44 s
  }
  printf("drag worst split error: %.4f s\n", worst);
  // Not armed -> nothing happens; stop before the end -> aborted.
  DragTimer d;
  d.feed(0, 0); d.feed(1, 50);
  CHECK(d.state == DragTimer::IDLE);
  d.arm();
  d.feed(0, 0); d.feed(0.1, 5); d.feed(0.2, 10);
  for (double t = 0.3; t < 4; t += 0.1) d.feed(t, 0);
  CHECK(d.state == DragTimer::READY && !d.r.s[0].done);   // stopped before 60 ft: staging, not a run (v1.9.8)
  // stopped after 60 ft -> aborted (saved as "stopped")
  d.arm(); d.feed(0, 0);
  for (double t = 0.1; t < 3; t += 0.1) d.feed(t, fmin(5 * 9.81 * 0 + 1.2 * 9.81 * t, 20) * 3.6);
  CHECK(d.r.s[0].done);
  for (double t = 3; t < 8; t += 0.1) d.feed(t, 0);
  CHECK(d.state == DragTimer::ABORTED);
  // Wheelspin flag on an impossible jump.
  d.arm(); d.feed(0, 0); d.feed(0.1, 20); d.feed(0.2, 80);
  CHECK(d.r.wheelspin);
  // Trip energy: 100 A at 72 V for 36 s = 72 Wh, 1 Ah.
  Trip tr;
  for (int i = 0; i <= 360; i++) tr.add(i * 0.1, 36, 100, 72);
  CHECK(fabs(tr.wh - 72) < 0.01 && fabs(tr.ah - 1) < 0.001 && fabs(tr.distM - 360) < 0.01);
  CHECK(socFromVolt(84.0f, 20, 3.0f, 4.2f) == 100 && socFromVolt(72.0f, 20, 3.0f, 4.2f) == 50);
  // GPS NMEA.
  gps::Nmea g;
  auto feed = [&](const char *body) {
    unsigned char x = 0; for (const char *p = body; *p; p++) x ^= *p;
    char s[128]; snprintf(s, sizeof s, "$%s*%02X\r\n", body, x);
    bool r = false; for (char *p = s; *p; p++) r |= g.push(*p);
    return r;
  };
  CHECK(feed("GNRMC,123519.00,A,1345.123,N,10030.456,E,54.0,84.4,031126,,,A"));
  CHECK(g.fix.valid && fabs(g.fix.kmh - 100.008f) < 0.01 && g.fix.dateDdmmyy == 31126);
  feed("GPGGA,123519.00,1345.123,N,10030.456,E,1,12,0.8,10.0,M,0.0,M,,");
  CHECK(g.fix.sats == 12 && fabs(g.fix.hdop - 0.8f) < 0.01);
  CHECK(!g.push('$') && !g.push('X'));
  // ---- GPS mode: parked jitter must not start the clock; launch found by extrapolation
  {
    unsigned seed = 1;
    auto noise = [&](double amp) { seed = seed * 1103515245 + 12345; return ((seed >> 16) % 2001 / 1000.0 - 1) * amp; };
    double worstG = 0;
    for (int roll = 0; roll < 2; roll++)
      for (double ph = 0; ph < 0.04; ph += 0.007) {
        DragTimer d; d.cfg = DragCfg::gps(roll); d.arm();
        double a = 3.4, launch = 3.0 + ph;
        for (double t = ph; t < launch + 30; t += 0.04) {  // 25 Hz
          double tau = t - launch, v = tau <= 0 ? fabs(noise(0.8)) : a * tau * 3.6 + noise(0.15);
          d.feed(t, v < 0 ? 0 : v, 100, 72);
          if (tau < -0.2) CHECK(d.state != DragTimer::RUN);  // jitter while parked
          if (d.state == DragTimer::DONE) break;
        }
        CHECK(d.state == DragTimer::DONE);
        double tr = roll ? sqrt(2 * ROLLOUT_M / a) : 0;
        for (int i = 0; i < d.r.n; i++) {
          double err = fabs(d.r.s[i].t - (sqrt(2 * SPLIT_M[i] / a) - tr));
          if (err > worstG) worstG = err;
          CHECK(err < 0.05);
        }
      }
    printf("GPS 25 Hz worst split error (with speed noise): %.4f s\n", worstG);
  }
  // ---- UBX: known CFG-RATE 10 Hz frame, and a NAV-PVT round trip
  {
    uint8_t o[64];
    uint8_t rate[6] = {100, 0, 1, 0, 1, 0};
    int n = gps::ubxMsg(o, 0x06, 0x08, rate, 6);
    const uint8_t want[14] = {0xB5, 0x62, 0x06, 0x08, 0x06, 0x00, 0x64, 0x00, 0x01, 0x00, 0x01, 0x00, 0x7A, 0x12};
    CHECK(n == 14 && !memcmp(o, want, 14));
    uint8_t pl[92] = {0};
    uint32_t itow = 123456789; memcpy(pl, &itow, 4);
    pl[4] = 0xEA; pl[5] = 0x07; pl[6] = 11; pl[7] = 3; pl[8] = 11; pl[9] = 42; pl[10] = 7; pl[11] = 3;
    pl[20] = 3; pl[21] = 1; pl[23] = 14;
    int32_t gs = 27778; memcpy(pl + 60, &gs, 4);  // 100.0 km/h
    uint32_t sacc = 80; memcpy(pl + 68, &sacc, 4);
    uint8_t f[100];
    int m = gps::ubxMsg(f, 0x01, 0x07, pl, 92);
    gps::Ubx u;
    int got = 0;
    for (int i = 0; i < m; i++) got += u.push(f[i]);
    CHECK(got == 1 && u.pvt.fixOk && u.pvt.numSV == 14 && u.pvt.iTOW == itow);
    CHECK(fabs(u.pvt.kmh - 100.0f) < 0.01 && fabs(u.pvt.sAccKmh - 0.288f) < 0.001 && u.pvt.year == 2026 && u.pvt.timeValid);
    uint8_t big[600];
    CHECK(gps::ubxBaudCmd(big) > 0 && gps::ubxSetupCmd(big, 25) < 600);
  }
  // ---- 8 s class bike: 1.5 g launch must NOT be flagged with max traction 1.6 g
  {
    DragTimer d; d.cfg = DragCfg::rpm(false, 1.6); d.arm();
    for (double t = 0; t < 20; t += 0.1) { double tau = t - 0.5, v = tau <= 0 ? 0 : fmin(1.5 * 9.81 * tau, 70); d.feed(t, v * 3.6); if (d.state == DragTimer::DONE) break; }
    CHECK(d.state == DragTimer::DONE && !d.r.wheelspin && !d.r.spinCorrected);
  }
  // ---- wheel spin, RPM only: wheel speed overshoots for 0.8 s; clamping keeps the error small
  {
    double errRaw = 0, errClamp = 0;
    for (int clamp = 0; clamp < 2; clamp++) {
      DragTimer d; d.cfg = DragCfg::rpm(false, 1.6); d.cfg.clampG = clamp; d.arm();
      double a = 1.3 * 9.81;
      for (double t = 0; t < 20; t += 0.1) {
        double tau = t - 0.5, real = tau <= 0 ? 0 : fmin(a * tau, 70);
        double wheel = real + (tau > 0.2 && tau < 1.0 ? 25 * sin((tau - 0.2) / 0.8 * M_PI) : 0);  // +90 km/h spike
        d.feed(t, wheel * 3.6);
        if (d.state == DragTimer::DONE) break;
      }
      CHECK(d.r.wheelspin);
      double tAcc = 70 / a, dAcc = 0.5 * a * tAcc * tAcc, want = tAcc + (402.336 - dAcc) / 70;
      (clamp ? errClamp : errRaw) = fabs(d.r.s[3].t - want);
      if (clamp) CHECK(d.r.spinCorrected);
    }
    printf("wheel spin 402 m error: raw %.3f s, max-traction limited %.3f s\n", errRaw, errClamp);
    CHECK(errClamp < errRaw);
  }
  // ---- v1.9.8 field cases (customer table, Dec 2026), RPM at 17 Hz, 0-180 km/h run
  {
    auto real = [](double tau) { return tau <= 0 ? 0.0 : 50.0 * (1 - exp(-tau / 4.6)); };  // m/s
    auto go = [&](int mode, double &t402, double &t60, double &trap402) {
      DragTimer d; d.cfg = DragCfg::rpm(false, 1.6); d.target = 4; d.arm();
      double launch = 3.0;
      for (int i = 0; i < 17 * 40; i++) {
        double t = i / 17.0, tau = t - launch, kmh = real(tau) * 3.6;
        if (mode == 1 && fabs(tau - 6.0) < 0.03) kmh = 0;                       // one 0-rpm frame
        if (mode == 2 && (fabs(tau - 4.0) < 0.03 || fabs(tau - 7.0) < 0.03 || fabs(tau - 9.0) < 0.03)) kmh = 0;
        if (mode == 3 && t >= 0.5 && t < 1.8) kmh = 0.6;                         // rolled to the line, paused
        if (mode == 4 && t >= 0.5 && t < 1.8) kmh = 2.5;                         // pushed a bit faster, paused
        if (mode == 5 && tau > 5 && tau < 5.4) kmh = 0;                          // 0.4 s of zero frames
        d.feed(t, kmh, 400, 90);
        if (d.state == DragTimer::DONE || d.state == DragTimer::ABORTED) break;
      }
      CHECK(d.state == DragTimer::DONE);
      t402 = d.r.s[3].t; t60 = d.r.s[0].t; trap402 = d.r.s[3].trapKmh;
    };
    double c402, c60, cTrap;
    go(0, c402, c60, cTrap);
    for (int m = 1; m <= 5; m++) {
      double a, b, tr; go(m, a, b, tr);
      printf("field case %d: 402 m %.3f s (clean %.3f), 60 ft %.3f s (clean %.3f), trap %.1f\n", m, a, c402, b, c60, tr);
      CHECK(fabs(a - c402) < 0.05 && fabs(b - c60) < 0.05 && fabs(tr - cTrap) < 2);
    }
  }
  // ---- a real hard stop is still seen (glitch filter gives up after 0.6 s)
  {
    DragTimer d; d.cfg = DragCfg::rpm(false, 1.6); d.arm();
    for (double t = 0; t < 30; t += 0.06) {
      double tau = t - 1, v = tau <= 0 ? 0 : fmin(1.2 * 9.81 * tau, 30);
      if (tau > 6) v = 0;    // crashed / cut out at ~150 m
      d.feed(t, v * 3.6);
      if (d.state == DragTimer::ABORTED || d.state == DragTimer::DONE) break;
    }
    CHECK(d.state == DragTimer::ABORTED && d.r.s[1].done && !d.r.s[2].done);
  }
  // ---- hybrid: GPS distance, launch from RPM hint
  {
    DragTimer d; d.cfg = DragCfg::gps(false); d.arm();
    double a = 1.3 * 9.81, launch = 2.013;
    for (double t = 0; t < 20; t += 0.04) {
      double tau = t - launch, v = tau <= 0 ? 0.2 : fmin(a * tau, 70);
      if (fabs(t - 2.04) < 0.001) d.launchHint(launch + 0.004);  // RPM saw the wheel move
      d.feed(t, v * 3.6);
      if (d.state == DragTimer::DONE) break;
    }
    double tAcc = 70 / a, dAcc = 0.5 * a * tAcc * tAcc, want = tAcc + (402.336 - dAcc) / 70;
    printf("hybrid 402 m: %.3f s (true %.3f)\n", d.r.s[3].t, want);
    CHECK(fabs(d.r.s[3].t - want) < 0.02);
  }
  printf(fails ? "ride_test: %d FAILED\n" : "ride_test: all passed\n", fails);
  return fails ? 1 : 0;
}
