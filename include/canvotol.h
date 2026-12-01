// VOTOL over CAN (EM-150/2, EM-200/2, EM-260 "SP" ... programmed through the USBTOCAN dongle).
// Same messages as the serial link, carried on two standard ids:
//   host -> controller 0x3FF, controller -> host 0x3FE
// A serial frame "C9 14 02 <cmd> ... xor 0D" travels as "09 55 AA AA" + serial bytes 11..22
// (live-data request: 16 bytes = 2 CAN frames). The controller answers "09 55 AA AA" + serial
// bytes 2..21 (24 bytes = 3 CAN frames). Found by others with a logic analyser on the dongle
// (endless-sphere "Votol em100 Canbus Protocols", github virgilm/votol_bt_interface).
// Pure logic, unit-tested on the PC (test/canvotol_test.cpp).
#pragma once
#include <stdint.h>
#include <string.h>
#include "votol_proto.h"

namespace canvotol {
static const uint32_t ID_TO = 0x3FF, ID_FROM = 0x3FE;
static const uint8_t HEAD[4] = {0x09, 0x55, 0xAA, 0xAA};

// live-data request as 16 bytes (two 8-byte CAN frames)
inline void buildShow(uint8_t *out16, uint8_t chk3, uint16_t chkA, uint16_t chkB) {
  uint8_t f[votol::FRAME_LEN];
  votol::buildShow(f, chkA, chkB, chk3);
  memcpy(out16, HEAD, 4);
  memcpy(out16 + 4, f + 11, 12);
}
// the check values inside a request someone else (the dongle) sent: frame 2 of the request
inline bool learnFromRequest(const uint8_t *f1, const uint8_t *f2, uint8_t &chk3, uint16_t &chkA, uint16_t &chkB) {
  if (memcmp(f1, HEAD, 4) || f1[5] != 0xAA || f2[2] != 0xAA) return false;
  chk3 = f2[1];
  chkA = (uint16_t)(f2[3] << 8 | f2[4]);
  chkB = (uint16_t)(f2[5] << 8 | f2[6]);
  return true;
}
// Collects the controller's 3-frame answer.
struct Reply {
  uint8_t b[24];
  int n = 0;
  void reset() { n = 0; }
  // true when 24 bytes are complete (b holds them)
  bool feed(const uint8_t *d, int len) {
    if (len >= 4 && !memcmp(d, HEAD, 4)) n = 0;    // a new answer starts
    else if (n == 0) return false;                   // middle of something else
    for (int i = 0; i < len && n < 24; i++) b[n++] = d[i];
    if (n >= 24) { n = 0; return true; }
    return false;
  }
};
// answer -> the 24-byte serial live frame (votol::parseLive reads it)
inline void toSerial(const uint8_t *c24, uint8_t *s24) {
  s24[0] = 0xC0; s24[1] = 0x14;
  memcpy(s24 + 2, c24 + 4, 20);
  s24[22] = votol::xorSum(s24, 22);
  s24[23] = 0x0D;
}
// check-value sets tried in turn while the controller does not answer
struct Chk { uint8_t c3; uint16_t a, b; };
static const Chk TRY[] = {{0, 0, 0}, {0x18, 0x05D2, 0x0020}, {0x1E, 0x0467, 0x00F3}};
static const int TRY_N = sizeof TRY / sizeof TRY[0];
}  // namespace canvotol
