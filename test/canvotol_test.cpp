// g++ -std=c++17 -Iinclude -o canvotol_test test/canvotol_test.cpp && ./canvotol_test
#include "canvotol.h"
#include <cstdio>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
int main() {
  // request seen on the dongle (endless-sphere): 09 55 AA AA 00 AA 00 00 / 00 18 AA 05 D2 00 20 33
  uint8_t r[16];
  canvotol::buildShow(r, 0x18, 0x05D2, 0x0020);
  const uint8_t want[16] = {0x09, 0x55, 0xAA, 0xAA, 0x00, 0xAA, 0x00, 0x00, 0x00, 0x18, 0xAA, 0x05, 0xD2, 0x00, 0x20, 0x33};
  CHECK(!memcmp(r, want, 16));
  uint8_t c3; uint16_t a, b;
  CHECK(canvotol::learnFromRequest(want, want + 8, c3, a, b) && c3 == 0x18 && a == 0x05D2 && b == 0x0020);
  // answer from github bananu7/votol (30 V bench, hall + undervoltage faults 0x84, 24 C / 190 C)
  const uint8_t f1[8] = {0x09, 0x55, 0xaa, 0xaa, 0x00, 0x00, 0x00, 0x01}, f2[8] = {0x27, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x84},
                f3[8] = {0x00, 0x00, 0x4a, 0xf0, 0x00, 0x00, 0x01, 0x07};
  canvotol::Reply rep;
  CHECK(!rep.feed(f2, 8));             // no header yet: ignored
  CHECK(!rep.feed(f1, 8) && !rep.feed(f2, 8) && rep.feed(f3, 8));
  uint8_t s[24];
  canvotol::toSerial(rep.b, s);
  votol::Live d;
  votol::parseLive(s, d);
  printf("volt %.1f amp %.1f faults %08X rpm %d ctrl %d ext %d gear %02X status %d\n", d.volt, d.amp, (unsigned)d.faults, d.rpm, d.tCtrl, d.tMotor, d.gearBits, d.status);
  CHECK(d.volt > 29.4f && d.volt < 29.6f && d.faults == 0x84 && d.rpm == 0 && d.tCtrl == 24 && d.tMotor == 190 && d.status == 7);
  CHECK(s[0] == 0xC0 && s[23] == 0x0D && s[22] == votol::xorSum(s, 22));
  // the forum's numbers (53.2 V, 1.5 A, 696 rpm, 43 C / 25 C): serial bytes 5.. shifted by 2 on CAN
  uint8_t c[24] = {0x09, 0x55, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x02, 0x14, 0x00, 0x0f, 0x01, 0, 0, 0, 0, 0x02, 0xb8, 0x5d, 0x4b, 0x22, 0xd6, 0x80, 0x03};
  canvotol::toSerial(c, s);
  votol::parseLive(s, d);
  CHECK(d.volt > 53.1f && d.volt < 53.3f && d.amp > 1.4f && d.amp < 1.6f && d.rpm == 696 && d.tCtrl == 43 && d.tMotor == 25 && d.status == 3);
  // an answer interrupted by a new one restarts cleanly
  rep.reset(); rep.feed(f1, 8); CHECK(!rep.feed(f1, 8) && !rep.feed(f2, 8) && rep.feed(f3, 8));
  // ---- a real recording: the broadcast frames carry everything, the requests with calibration 0 broke the voltage
  {
    struct Rec { uint32_t ms, id; uint8_t d[8]; };
    static const Rec R[] = {
#include "can_capture.inc"
    };
    canvotol::Bus bus; float before = 0, lowest = 999; int maxThr = 0, maxRpm = 0, sets = 0;
    for (auto &x : R) {
      if (!bus.feed(x.id, x.d, 8, x.ms)) { if (bus.throttle > maxThr) maxThr = bus.throttle; continue; }
      sets++;
      if (x.ms <= 1505) before = bus.volt; else if (bus.volt < lowest) lowest = bus.volt;
      if (bus.rpm > maxRpm) maxRpm = bus.rpm;
      if (x.ms > 1600) CHECK(bus.tCtrl >= 30 && bus.tCtrl <= 38 && bus.tMotor == 25);
    }
    printf("recording: %d sets, %.1f V before the requests, %.1f V after, throttle up to %d %%, rpm up to %d\n", sets, before, lowest, maxThr, maxRpm);
    CHECK(before > 92.9f && before < 93.1f && lowest == 0 && maxThr == 100 && maxRpm == 73);
    votol::Live l; bus.toLive(l, nullptr);
    CHECK(l.gear() == 0 && !l.faults);
  }
  // ---- parameters over CAN: a real 136-byte set of an EM-200/2SP (github virgilm/votol_bt_interface) against the serial pages of the same model
  {
    static const uint8_t W[136] = {
      0x07,0x55,0xAA,0xAA,0x00,0xAA,0x00,0x00,0x37,0x5A,0x00,0x00,0x2E,0x02,0x5C,0x03,0x3A,0x02,0x0A,0x78,0x00,0x60,0x22,0x26,0x02,0x00,0x00,0x00,0x00,0xDC,0x00,0x50,0x4b,0x64,
      0xb8,0x0b,0xe0,0x2e,0x70,0x17,0x02,0x25,0x08,0x78,0x1E,0x0A,0x78,0x00,0x8C,0xaf,0xb4,0x69,0x00,0x54,0x24,0xd4,0x24,0x0A,0x30,0x10,0x1E,0x00,0x00,0x04,0xcc,0x0c,0xe8,0x03,
      0xb0,0x04,0x51,0x44,0x14,0x2c,0x01,0x88,0x13,0x28,0x00,0x0a,0x00,0xc0,0x00,0xc0,0x80,0xc8,0x0b,0xc0,0x25,0xC0,0x11,0xC3,0x00,0xC0,0x00,0x58,0x00,0x00,0xc0,0x0f,0xc0,0x8a,
      0xc0,0x09,0xc2,0x10,0xc1,0x07,0xc2,0x00,0xc0,0x92,0xcb,0x00,0x3a,0xc7,0x0f,0xdf,0x52,0xff,0x00,0x00,0x00,0x00,0x51,0x00,0xd2,0x05,0x00,0x00,0x00,0xc3,0xcd,0x00,0x00,0x00};
    canvotol::ParamRx rx; votol::ParamImage im; canvotol::Chk c{};
    auto feedAll = [&](const uint8_t *w) { rx.reset(); for (int i = 0; i < 136; i += 8) { if (i == 48) { rx.feed(f1, 8); rx.feed(f2, 8); rx.feed(f3, 8); } rx.feed(w + i, 8); } };   // a live answer in between
    feedAll(W);
    CHECK(rx.done(im.b, c) && c.a == 0x05D2 && c.b == 0x0051 && canvotol::chkOk(c));
    im.havePages = 0x7F;
    auto val = [&](const char *n) { for (auto &d : votol::PARAMS) if (!strcmp(d.name, n)) return votol::shown(im.b, d); return -1.0f; };
    printf("CAN parameters: over %.1f under %.1f soft %.1f bus %.0f A low %.0f mid %.0f high %.0f poles %.0f\n", val("Overvoltage"), val("Undervoltage"), val("Soft undervoltage"), val("Busbar current"), val("Low speed"), val("Mid speed"), val("High speed"), val("Pole pairs"));
    CHECK(val("Overvoltage") > 85.9f && val("Overvoltage") < 86.1f && val("Undervoltage") > 54.9f && val("Undervoltage") < 55.1f && val("Busbar current") == 120 && val("Low speed") == 80 && val("Mid speed") == 75 && val("Pole pairs") == 16);
    // pages as documented for the serial link (metacyclopedia, same model): 16-bit values high byte first
    const uint8_t P4[17] = {0x04,0x0c,0xcc,0x03,0xe8,0x04,0xb0,0x51,0x44,0x14,0x01,0x2c,0x13,0x88,0x00,0x28,0x0a}, P5[16] = {0xc0,0,0xc0,0,0xc8,0x80,0xc0,0x0b,0xc0,0x25,0xc3,0x11,0xc0,0,0x58,0};
    CHECK(!memcmp(im.b + 51, P4, 17) && !memcmp(im.b + 68, P5, 16));
    uint8_t w2[136];
    for (int k = 12; k < 133; k++) { memcpy(w2, W, 136); w2[k] ^= 0x10; feedAll(w2); canvotol::Chk c2{}; CHECK(!rx.done(im.b, c2)); }   // any damaged byte is noticed
    rx.reset(); for (int i = 0; i < 136; i += 8) if (i != 64) rx.feed(W + i, 8);                                                          // a missing frame too
    CHECK(!rx.done(im.b, c));
    uint8_t z[8] = {0x0A, 0x55, 0xAA, 0xAA}, z0[8] = {0}; rx.reset(); rx.feed(z, 8); for (int i = 0; i < 18; i++) rx.feed(z0, 8);
    CHECK(!rx.done(im.b, c));                                                                                                             // all zero is not a parameter set
  }
  // ---- what is sent when
  {
    using P = canvotol::Poller;
    { P p; int shows = 0, reads = 0; for (uint32_t t = 1; t < 60000; t += 5) { auto a = p.next(t, true, true); shows += a == P::SHOW; reads += a == P::READ; } CHECK(shows == 0 && reads >= 8 && reads < 20); }  // no calibration: never a live request
    { P p; p.setChk({0, 0, 0}); CHECK(!p.haveChk); p.setChk({0x0A, 0x05D2, 0x51}); CHECK(p.haveChk); }
    // right values: the voltage stays, fault codes are asked twice a second
    { P p; p.setChk({0, 0x05D2, 0x51}); int shows = 0; for (uint32_t t = 1; t < 10000; t += 5) { if (t % 60 == 1) p.voltage(84, t); shows += p.next(t, true, false) == P::SHOW; } CHECK(!p.bad && shows >= 18 && shows <= 21); }
    // values that make the controller measure wrong: stops within half a second, for good
    { P p; p.setChk({0, 0x0400, 0x51}); int shows = 0; uint32_t first = 0; float v = 84;
      for (uint32_t t = 1; t < 20000; t += 5) { if (first && t > first + 50) v = v > 20 ? v - 1 : 20; if (t % 60 == 1) p.voltage(v, t); if (p.next(t, true, false) == P::SHOW) { shows++; if (!first) first = t; } }
      printf("wrong calibration: %d requests, then stopped\n", shows); CHECK(p.bad && shows <= 6); }
    // a big voltage sag later on is no reason to stop
    { P p; p.setChk({0, 0x05D2, 0x51}); for (uint32_t t = 1; t < 30000; t += 5) { if (t % 60 == 1) p.voltage(t > 20000 ? 45 : 84, t); p.next(t, true, false); } CHECK(!p.bad); }
    // the PC dongle talks: stay quiet
    { P p; p.setChk({0, 0x05D2, 0x51}); p.voltage(84, 1); int n = 0; for (uint32_t t = 2; t < 5000; t += 5) { if (t % 100 == 2) p.otherAsks(t); n += p.next(t, true, true) != P::NONE; } CHECK(n == 0); }
  }
  printf(fails ? "%d FAILED\n" : "canvotol_test: all passed\n", fails);
  return fails != 0;
}
