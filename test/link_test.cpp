// Runs the REAL link task (src/link.cpp) in virtual time against a simulated VOTOL controller that behaves
// like the real one: it measures with the calibration values it finds in the live-data request, so a request
// with 0 makes it see 0 V (undervoltage). g++ -std=c++17 -Itest/mock_rt -Iinclude -o link_test test/link_test.cpp
#include "Arduino.h"
Sim sim; HardwareSerial Serial2; std::function<void(const void *)> onQueue;
#include "../src/link.cpp"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
struct Ctl {
  uint8_t mem[votol::PARAM_BYTES]; bool on = true, swapped = false; double gap = 0; int lose = 0;   // gap ms between pages
  int shows = 0, badShows = 0, reads = 0, junk = 0; double firstShow = -1, lastPoll = 0, maxQuiet = 0;
  void put(const uint8_t *f, double at) { for (int i = 0; i < 24; i++) Serial2.in.push_back({at + (i + 1) * 10000.0 / Serial2.baud, f[i]}); }
  void rx(const uint8_t *d, size_t n, uint32_t baud, int tx) {
    if (n != 24) { if (on) junk++; return; }
    if (!on || (tx != VOTOL_TX_PIN) != swapped) return;
    double t = sim.t + 24 * 10000.0 / baud + 4;
    if (lastPoll) maxQuiet = std::max(maxQuiet, sim.t - lastPoll);
    lastPoll = sim.t;
    if (d[3] == 'L') {
      reads++;
      for (int p = 1; p <= 7; p++) {
        if (p == lose) { continue; }
        uint8_t r[24] = {0xC0, 0x14, 0x05, 'R', (uint8_t)p}; memcpy(r + 5, mem + (p - 1) * 17, 17); r[22] = votol::xorSum(r, 22); r[23] = 0x0D;
        put(r, t); t += 24 * 10000.0 / baud + gap;
      }
      lose = 0;
    } else if (d[3] == 'S') {
      shows++; if (firstShow < 0) firstShow = sim.t;
      bool good = !memcmp(d + 18, mem + 13, 4);
      if (!good) badShows++;
      uint8_t r[24] = {0xC0, 0x14, 0x0D, 'Y', 'B'}; int v = good ? 838 : 0; r[5] = v >> 8; r[6] = v; if (!good) r[13] = 4;
      r[22] = votol::xorSum(r, 22); r[23] = 0x0D; put(r, t);
    }
  }
} ctl;
static int lives, zeros, paramsOk, paramsBad; static double firstLive;
static std::vector<std::pair<double, std::function<void()>>> plan; static size_t pi_;
static void run(const char *name, double ms, std::vector<std::pair<double, std::function<void()>>> pl = {}) {
  using namespace vlink;
  double t0 = sim.t; sim.end = t0 + ms; plan = pl; pi_ = 0;
  fr = Framer(); img = ParamImage(); haveParams = chkReady = given = false; uartOpen = false; lastLive = lastAny = 0; sw = UartSwap(); lastRpm = 0; gpsCfgHz = 0; wantRead = false;
  lives = zeros = paramsOk = paramsBad = 0; firstLive = -1; Serial2.in.clear();
  Ctl fresh; fresh.on = ctl.on; fresh.gap = ctl.gap; fresh.swapped = ctl.swapped; fresh.lose = ctl.lose;
  for (int i = 0; i < votol::PARAM_BYTES; i++) fresh.mem[i] = 3 + i % 50;
  fresh.mem[13] = 5; fresh.mem[14] = 0xD2; fresh.mem[15] = 0; fresh.mem[16] = 0x51; ctl = fresh;
  sim.tick = [=] { while (pi_ < plan.size() && sim.t >= t0 + plan[pi_].first) plan[pi_++].second(); };
  onQueue = [=](const void *p) { auto *it = (const LiveItem *)p; lives++; if (firstLive < 0) firstLive = sim.t - t0; if (it->d.volt < 1) zeros++; };
  Serial2.out = [](const uint8_t *d, size_t n, uint32_t b, int tx) { ctl.rx(d, n, b, tx); };
  onParams = [](const votol::ParamImage &p, bool ok) { ok ? paramsOk++ : paramsBad++; if (ok) CHECK(!memcmp(p.b, ctl.mem, sizeof p.b), "wrong parameter bytes"); };
  onWrite = [](bool, const char *) {};
  try { task(nullptr); } catch (Stop &) {}
  printf("%-46s live %4d (first %5.0f ms, 0 V: %d)  reads %d  requests with wrong calibration %d  params ok/no %d/%d\n", name, lives, firstLive, zeros, ctl.reads, ctl.badShows, paramsOk, paramsBad);
  CHECK(!ctl.badShows && !zeros, "asked with wrong calibration values");
}
int main() {
  ctl.gap = 5; run("normal", 20000); CHECK(lives > 180 && paramsOk == 1 && firstLive < 1500, "live");
  ctl.gap = 0; run("pages back to back", 20000); CHECK(lives > 180 && paramsOk == 1, "live");
  ctl.gap = 5; ctl.lose = 3; run("page 3 lost once", 20000); CHECK(lives > 150 && paramsOk == 1, "filled in later");
  ctl.lose = 1; run("page 1 lost once", 20000); CHECK(lives > 150 && paramsOk == 1, "read again");
  ctl.lose = 0; ctl.on = false; run("controller switched on after 30 s", 60000, {{30000, [] { ctl.on = true; }}});
  CHECK(lives > 200 && firstLive < 33000 && paramsOk == 1 && paramsBad == 1, "starts by itself");
  ctl.on = true; run("key off 20 s, other calibration after", 80000, {{20000, [] { ctl.on = false; }}, {40000, [] { ctl.on = true; ctl.mem[14] = 0xE0; vlink::given = false; }}});
  CHECK(lives > 400 && paramsOk == 2, "read again after key-on");
  ctl.swapped = true; run("TX/RX wires swapped", 20000); CHECK(lives > 100 && firstLive < 5000, "swap found"); ctl.swapped = false;
  run("user presses read", 20000, {{10000, [] { vlink::requestRead(); }}}); CHECK(paramsOk == 2, "reads on request");
  printf(fails ? "%d FAILED\n" : "link_test: all passed\n", fails);
  return fails != 0;
}
