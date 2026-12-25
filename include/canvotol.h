// VOTOL over CAN (EM-150/2, EM-200/2, EM-260 "SP" ... programmed through the USBTOCAN dongle).
// Same messages as the serial link, carried on two standard ids:
//   host -> controller 0x3FF, controller -> host 0x3FE
// A serial frame "C9 14 02 <cmd> ... xor 0D" travels as "09 55 AA AA" + serial bytes 11..22
// (live-data request: 16 bytes = 2 CAN frames). The controller answers "09 55 AA AA" + serial
// bytes 2..21 (24 bytes = 3 CAN frames). Found by others with a logic analyser on the dongle
// (endless-sphere "Votol em100 Canbus Protocols", github virgilm/votol_bt_interface).
// v2.0.0 - what the controller broadcasts by itself (seen in a real capture, 250 kbit/s, every 60 ms):
//   100955A0  u16 volt 0.1 V | s16 amp 0.1 A | u16 rpm | ctrl C + 40 | motor C + 40   (little endian)
//   10261022  -- | gear/brake | u16 rpm | -- -- | s16 amp 0.1 A
//   10261023  ctrl C | motor C | -- | -- | throttle %
// The two check values in the live-data request (0x3FF "09 ...") are the controller's VOLTAGE and CURRENT
// CALIBRATION and it uses them at once: a request with 0 makes it measure 0 V and stop with "Undervoltage".
// So a request is only ever built from values read from this controller (read request "0A 55 AA AA 00 00 00 00",
// answer = the 119 parameter bytes, 16-bit values low byte first, + CRC16).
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
// ---- calibration values of the live-data request --------------------------------------
struct Chk { uint8_t c3; uint16_t a, b; };   // a = voltage calibration, b = current calibration
inline bool chkOk(const Chk &c) { return c.a >= 300 && c.a <= 6000 && c.b >= 5 && c.b <= 3000; }

// ---- broadcast frames ------------------------------------------------------------------
static const uint32_t BC_POWER = 0x100955A0, BC_MODE = 0x10261022, BC_TEMP = 0x10261023;
inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
struct Bus {
  float volt = 0, amp = 0;
  uint16_t rpm = 0;
  int16_t tCtrl = 0, tMotor = 0;
  uint8_t gearBits = 0x08, throttle = 0;   // throttle 0..100 %
  uint32_t powerMs = 0; bool any = false;
  // true = a new set of live values is complete (the power frame, ~16 per second)
  bool feed(uint32_t id, const uint8_t *d, int len, uint32_t ms) {
    if (len < 8) return false;
    if (id == BC_MODE) {
      uint8_t g = d[1] >> 6;
      if (!(d[1] & 0x30)) g |= 0x08;   // P
      if (d[1] & 0x02) g |= 0x10;      // brake
      gearBits = g;
      return false;
    }
    if (id == BC_TEMP) { throttle = d[4] > 100 ? 100 : d[4]; return false; }
    if (id != BC_POWER) return false;
    volt = le16(d) / 10.0f;
    amp = (int16_t)le16(d + 2) / 10.0f;
    rpm = le16(d + 4);
    tCtrl = (int)d[6] - 40; tMotor = (int)d[7] - 40;
    powerMs = ms; any = true;
    return true;
  }
  bool alive(uint32_t now) const { return any && now - powerMs < 1500; }
  // fault mask, status and full gear byte come from the last answer of the controller, when there is one
  void toLive(votol::Live &d, const votol::Live *reply) const {
    d = reply ? *reply : votol::Live();
    d.volt = volt; d.amp = amp; d.rpm = (int16_t)rpm; d.tCtrl = tCtrl; d.tMotor = tMotor;
    if (!reply) { d.gearBits = gearBits; d.status = rpm ? votol::ST_RUN : votol::ST_IDLE; }
    d.raw[0] = (uint8_t)(throttle * 255 / 100); d.raw[1] = d.raw[2] = 0;
  }
};

// ---- parameters ------------------------------------------------------------------------
static const uint8_t READ_REQ[8] = {0x0A, 0x55, 0xAA, 0xAA, 0, 0, 0, 0};
inline uint16_t crc16(const uint8_t *d, int n) {   // CRC16 / XMODEM
  uint16_t c = 0;
  for (int i = 0; i < n; i++) {
    c ^= (uint16_t)(d[i] << 8);
    for (int k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
  }
  return c;
}
// 16-bit values inside each page (offsets 0..16): low byte first on CAN, high byte first on the serial link
inline void swapWords(uint8_t *img) {
  static const int8_t W[votol::PAGES][9] = {{2, 4, 7, 9, 11, 13, 15, -1}, {0, 5, 7, 9, -1}, {0, 5, 7, 9, -1}, {1, 3, 5, 10, 12, 14, -1},
                                            {0, 2, 4, 6, 8, 10, 12, 14, -1}, {0, 2, 4, 6, 8, 10, 12, 14, -1}, {6, 8, 10, 12, 14, -1}};
  for (int p = 0; p < votol::PAGES; p++)
    for (int k = 0; k < 9 && W[p][k] >= 0; k++) {
      uint8_t *q = img + p * votol::PAGE_BYTES + W[p][k], t = q[0];
      q[0] = q[1]; q[1] = t;
    }
}
// Collects the long answer to READ_REQ; the CRC says where the 119 bytes start and that nothing is missing.
struct ParamRx {
  uint8_t b[160];
  int n = 0, skip = 0;
  void reset() { n = skip = 0; }
  void feed(const uint8_t *d, int len) {
    if (len >= 4 && d[1] == 0x55 && d[2] == 0xAA && d[3] == 0xAA) {
      if (d[0] != 0x0A && d[0] != 0x07) { skip = 2; return; }   // a live-data answer (3 frames) in between
      n = skip = 0;
    } else if (skip) { skip--; return; }
    for (int i = 0; i < len && n < (int)sizeof b; i++) b[n++] = d[i];
  }
  // true: img = the 7 pages as on the serial link, chk = the calibration values (chkOk() says whether usable)
  bool done(uint8_t *img, Chk &chk) const {
    const int N = votol::PARAM_BYTES;
    for (int st = 4; st + N + 2 <= n; st++) {
      if (crc16(b + st, N) != le16(b + st + N)) continue;
      bool any = false;
      for (int i = 0; i < N; i++) any |= b[st + i] != 0;
      if (!any) continue;                          // all zero passes the CRC too
      memcpy(img, b + st, N);
      swapWords(img);
      chk.a = votol::be16(img + 13); chk.b = votol::be16(img + 15);
      if (!chkOk(chk)) {                           // kept at the end of page 7 instead (seen on an EM-200/2SP)
        const uint8_t *p7 = img + 6 * votol::PAGE_BYTES;
        chk.b = votol::be16(p7 + 10); chk.a = votol::be16(p7 + 12);
        if (chkOk(chk)) { img[13] = chk.a >> 8; img[14] = chk.a & 0xFF; img[15] = chk.b >> 8; img[16] = chk.b & 0xFF; }
      }
      chk.c3 = img[votol::pIndex(5, 21)];
      return true;
    }
    return false;
  }
};

// ---- when to send what (called every loop) ---------------------------------------------
// Nothing is sent except the read request until the calibration is known; live-data requests stop for good
// when the controller's own voltage drops right after they start.
struct Poller {
  enum Act { NONE, READ, SHOW };
  bool haveChk = false, bad = false;
  Chk chk{};
  uint32_t nextRead = 0, nextShow = 0, showSince = 0, otherMs = 0, lowSince = 0;
  int reads = 0;
  float vRef = 0;
  bool other = false;
  void setChk(const Chk &c) { if (chkOk(c)) { chk = c; haveChk = true; } }
  void otherAsks(uint32_t now) { other = true; otherMs = now; }   // the PC dongle uses the same id: stay quiet
  void voltage(float v, uint32_t now) {
    if (!showSince) { if (v > 20) vRef = v; return; }
    bool low = vRef > 20 && v < vRef * 0.6f;
    if (!low) lowSince = 0;
    else if (!lowSince) lowSince = now ? now : 1;
    else if (now - lowSince > 200 && now - showSince < 5000) bad = true;
  }
  Act next(uint32_t now, bool busAlive, bool wantRead) {
    if (other && now - otherMs < 3000) return NONE;
    if (wantRead && (int32_t)(now - nextRead) >= 0) {
      reads++;
      nextRead = now + (reads < 8 ? 1000 : 15000);
      nextShow = now + 400;                       // let the long answer pass
      return READ;
    }
    if (!haveChk || bad || (int32_t)(now - nextShow) < 0) return NONE;
    if (busAlive && !showSince && vRef < 20) return NONE;       // first see the voltage it reports by itself
    if (!showSince) showSince = now ? now : 1;
    nextShow = now + (busAlive ? 500 : 60);      // broadcast there: only fault codes are missing
    return SHOW;
  }
};
}  // namespace canvotol
