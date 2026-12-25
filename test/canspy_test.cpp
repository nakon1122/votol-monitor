// Runs the REAL CAN task (src/canspy.cpp) in virtual time against simulated controllers.
// g++ -std=c++17 -DVOTOL_WSCAN -Itest/mock_rt -Iinclude -o canspy_test test/canspy_test.cpp
#include "Arduino.h"
#include "driver/twai.h"
Sim sim; HardwareSerial Serial2; std::function<void(const void *)> onQueue; Can can;
typedef int SemaphoreHandle_t;
#define xSemaphoreTake(a, b) (void)0
#define xSemaphoreGive(a) (void)0
#define xSemaphoreCreateMutex() 1
#define OUTPUT 1
#define LOW 0
inline void digitalWrite(int, int) {}
inline bool psramFound() { return false; }
inline void *ps_malloc(size_t n) { return malloc(n); }
#include "../src/canspy.cpp"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
struct Ctl {   // the controller: its own bit rate, broadcast or not, measures with the calibration of the request
  int rate = 250; bool bc = true, answers = true, p7cal = false; uint16_t a = 1490, b = 81;
  double nextBc = 0; float volt = 93, shown = 93; bool good = true; uint8_t f1[8]; int shows = 0, badShows = 0, reads = 0; double lastShow = -1; int rpm = 0;
  uint8_t img[119];
  void push(uint32_t id, std::vector<uint8_t> d) {
    if (can.rate != rate) { can.err += 5; return; }
    if ((int)can.q.size() >= can.qlen) { can.lost++; return; }
    twai_message_t m; m.identifier = id; m.extd = id > 0x7FF; m.data_length_code = d.size(); memcpy(m.data, d.data(), d.size()); can.q.push_back(m);
  }
  void tick() {
    if (sim.t < nextBc) return;
    nextBc = sim.t + 60;
    if (!good) shown = std::max(0.0f, shown - 12); else shown = std::min(volt, shown + 12);
    if (!bc) return;
    int v = shown * 10;
    push(0x10261022, {0, 0xB0, (uint8_t)rpm, (uint8_t)(rpm >> 8), 0, 0, 0, 0});
    push(0x100955A0, {(uint8_t)v, (uint8_t)(v >> 8), 100, 0, (uint8_t)rpm, (uint8_t)(rpm >> 8), 72, 65});
    push(0x10261023, {32, 25, 0, 1, 40, 0, 4, 0});
    push(0x100855A0, {0xC0, 0x1B, 8, 0x64, 80, 0, 0, 0});
  }
  void rx(const twai_message_t &m) {
    if (can.rate != rate || m.identifier != 0x3FF) { can.txErr += 8; can.err += 8; return; }
    if (m.data[0] == 0x0A && m.data[1] == 0x55) {
      reads++;
      if (!answers) return;
      uint8_t w[136] = {0x0A, 0x55, 0xAA, 0xAA, 0, 0, 0, 0, 0x37, 0x5A}; uint8_t im[119]; memcpy(im, img, 119);
      canvotol::swapWords(im); memcpy(w + 12, im, 119); uint16_t c = canvotol::crc16(w + 12, 119); w[131] = c; w[132] = c >> 8;
      for (int i = 0; i < 136; i += 8) push(0x3FE, std::vector<uint8_t>(w + i, w + i + 8));
    } else if (!memcmp(m.data, canvotol::HEAD, 4)) memcpy(f1, m.data, 8);
    else {
      shows++; if (lastShow < 0) lastShow = sim.t;
      good = m.data[3] == a >> 8 && m.data[4] == (a & 255) && m.data[5] == b >> 8 && m.data[6] == (b & 255);
      if (!good) badShows++;
      if (!answers) return;
      int v = shown * 10; uint8_t r[24] = {0x09, 0x55, 0xAA, 0xAA, 0, 0, 0, (uint8_t)(v >> 8), (uint8_t)v, 0, 100, 0, 0, 0, 0, (uint8_t)(good ? 0x02 : 0x04), (uint8_t)(rpm >> 8), (uint8_t)rpm, 82, 75, 0, 0, 2, 3};
      for (int i = 0; i < 24; i += 8) push(0x3FE, std::vector<uint8_t>(r + i, r + i + 8));
    }
  }
} ctl;
static int lives, zeros, okP, badP, faults; static double firstLive;
static void run(const char *name, Ctl c, double ms, std::function<void()> at10s = nullptr) {
  using namespace canspy;
  ctl = c; for (int i = 0; i < 119; i++) ctl.img[i] = 5 + i % 60;
  int off = c.p7cal ? 102 + 10 : 13;
  if (c.p7cal) { memset(ctl.img + 13, 0, 4); ctl.img[off] = c.b >> 8; ctl.img[off + 1] = c.b; ctl.img[off + 2] = c.a >> 8; ctl.img[off + 3] = c.a; }
  else { ctl.img[13] = c.a >> 8; ctl.img[14] = c.a; ctl.img[15] = c.b >> 8; ctl.img[16] = c.b; }
  double t0 = sim.t; sim.end = t0 + ms; ctl.nextBc = t0;
  bus = canvotol::Bus(); poller = canvotol::Poller(); poller.nextRead = millis(); prx.reset(); reply.reset(); wantRead = true; haveParams = false; lastLiveMs = 0; faultMs = 0; wantRestart = true; wantPoll = true; searchRound = 0; curNormal = false; replies = 0;
  lives = zeros = okP = badP = faults = 0; firstLive = -1; bool did = false;
  sim.tick = [=]() mutable { static double last = 0; if (sim.t - last < 0.4) return; last = sim.t; ctl.tick(); if (at10s && !did && sim.t > t0 + 10000) { did = true; at10s(); } };
  can.sent = [](const twai_message_t &m) { ctl.rx(m); };
  onLive = [](const votol::Live &d, uint32_t) { lives++; if (firstLive < 0) firstLive = sim.t; if (d.volt < 60) zeros++; if (d.faults) faults++; };
  onParams = [](const votol::ParamImage &p, bool ok) { ok ? okP++ : badP++; if (ok && !ctl.p7cal) CHECK(!memcmp(p.b, ctl.img, 119), "parameter bytes"); };
  ring.init((Frame *)malloc(3000 * sizeof(Frame)), 3000); table = Table<160>(); mux = 1;
  try { task(nullptr); } catch (Stop &) {} sim.end = 1e15; sim.tick = nullptr;
  printf("%-52s live %4d (first %5.0f ms, low V %d)  reads %2d  fault requests %3d (wrong %d)  fault codes seen %d  params %d/%d  %s\n", name, lives, firstLive < 0 ? -1 : firstLive - t0, zeros, ctl.reads, ctl.shows, ctl.badShows, faults, okP, badP, state);
}
int main() {
  Ctl c;
  run("broadcasting controller, 250k (like the recording)", c, 30000); CHECK(lives > 400 && !zeros && okP == 1 && !ctl.badShows && faults > 300 && ctl.reads <= 2, "x");
  c.rate = 1000; run("1 Mbit/s", c, 30000); CHECK(lives > 300 && !zeros && okP == 1 && !ctl.badShows, "x"); c.rate = 250;
  c.answers = false; run("broadcasts but never answers", c, 60000); CHECK(lives > 900 && !zeros && okP == 0 && badP == 1 && ctl.shows == 0, "x"); c.answers = true;
  c.bc = false; run("silent until asked", c, 40000); CHECK(lives > 300 && !zeros && okP == 1 && !ctl.badShows, "x"); c.bc = true;
  c.p7cal = true; run("calibration at the end of page 7", c, 30000); CHECK(!zeros && okP == 1 && !ctl.badShows && ctl.shows > 20, "x"); c.p7cal = false;
  run("user presses read", c, 30000, [] { canspy::requestRead(); }); CHECK(okP == 2 && !zeros, "x");
  std::string j = canspy::json(); CHECK(j.find("\"d\":\"C0 1B 08 64 50 00 00 00\"") != std::string::npos, "all 8 bytes in the table"); 
  printf(fails ? "%d FAILED\n" : "canspy_test: all passed\n", fails);
  return fails != 0;
}
