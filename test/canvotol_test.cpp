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
  printf(fails ? "%d FAILED\n" : "canvotol_test: all passed\n", fails);
  return fails != 0;
}
