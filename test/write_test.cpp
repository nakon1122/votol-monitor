#include "votol_proto.h"
#include <cstdio>
#include <deque>
#include <string>
#include <cstring>
#include <algorithm>
using namespace votol;
static uint32_t T = 1000;
static uint32_t millis() { return T; }
#define vTaskDelay(x) (T += (x))
enum { pdTRUE = 1, W_IDLE = 0, W_SENDING, W_WAIT_ACK, W_READ_BACK };
struct LiveItem { Live d; uint32_t ms; };
typedef int QueueHandle_t; static QueueHandle_t liveQ;
static int xQueueSend(int, void *, int) { return 1; }
static int xQueueReceive(int, void *, int) { return 1; }
// ---- simulated controller
struct Ctl {
  uint8_t mem[PARAM_BYTES]; int failSets = 0, maxBus = 9999; bool ownBytes = false, mute = false, noAck = false;
  int pages = 0, sets = 0; uint32_t lastPage = 0, minGap = 99999, busyTill = 0;
  std::deque<std::pair<uint32_t, uint8_t>> out;
  void put(uint8_t *r, uint32_t at) { r[22] = xorSum(r, 22); r[23] = 0x0D; for (int i = 0; i < 24; i++) out.push_back({at + i, r[i]}); }
  void rx(const uint8_t *f) {
    if (mute) return;
    if (f[3] == 'L') {
      if (T < busyTill) return;   // storing: does not answer
      for (int p = 1; p <= 7; p++) { uint8_t r[24] = {0xC0, 0x14, 0x02, 'R', (uint8_t)p}; memcpy(r + 5, mem + (p - 1) * PAGE_BYTES, PAGE_BYTES); put(r, T + p * 30); }
    } else if (f[3] == 'P') {
      if (lastPage && f[4] != 1) minGap = std::min(minGap, T - lastPage);
      lastPage = T;
      if (sets >= failSets) {
        uint8_t keep[PARAM_BYTES]; memcpy(keep, mem, sizeof keep);
        memcpy(mem + (f[4] - 1) * PAGE_BYTES, f + 5, PAGE_BYTES);
        if (ownBytes) for (int k : {pIndex(5, 21), pIndex(6, 21), pIndex(7, 17), pIndex(3, 17)}) mem[k] = keep[k];
      }
      if (f[4] == 7) {
        if (sets++ >= failSets) {
          for (auto &d : PARAMS) if (!strcmp(d.name, "Busbar current") && getRaw(mem, d) > maxBus) setRaw(mem, d, maxBus);
          busyTill = T + 600;
          if (!noAck) { uint8_t r[24] = {0xC0, 0x14, 0x02, 'P', 'N'}; put(r, T + 40); }
        }
      }
    }
  }
} ctl;
struct Uart { int available() { return !ctl.out.empty() && ctl.out.front().first <= T; } int read() { int b = ctl.out.front().second; ctl.out.pop_front(); return b; } } U;
static void sendFrame(const uint8_t *f) { T += 25; ctl.rx(f); }
static void rawAdd(char, const uint8_t *, size_t) {}
static Framer fr; static ParamImage img; static bool haveParams, chkReady; static uint8_t writeImg[PARAM_BYTES];
static uint32_t lastLive, lastAny, hzCount; static int16_t lastRpm; static volatile bool ackPN;
static int resOk; static std::string res; static uint8_t readBack[PARAM_BYTES]; static int stages;
static void onParams(const ParamImage &p, bool) { memcpy(readBack, p.b, sizeof readBack); }
static void onWrite(bool ok, const char *m) { resOk = ok; res = m; }
#include "link_part.inc"
static int fails = 0;
static void go(const char *name, Ctl c, bool wantOk, const char *wantMsg, int wantTry) {
  for (int i = 0; i < PARAM_BYTES; i++) c.mem[i] = 7 + i % 40;
  const ParamDef *bus = nullptr; for (auto &d : PARAMS) if (!strcmp(d.name, "Busbar current")) bus = &d;
  setRaw(c.mem, *bus, 300); c.mem[pIndex(5, 21)] = 0x1E; c.mem[pIndex(7, 17)] = 0x33;
  ctl = c; fr = Framer(); lastRpm = 0; bool mute = ctl.mute; ctl.mute = false;
  haveParams = readParams(); ctl.mute = mute;
  memcpy(writeImg, img.b, sizeof writeImg); setRaw(writeImg, *bus, 340);
  lastLive = T; wTry = 0; res = ""; doWrite();
  bool ok = haveParams && resOk == wantOk && res == wantMsg && wTry == wantTry && wStage == W_IDLE && (mute || ctl.minGap >= 100);
  if (wantOk && getRaw(ctl.mem, *bus) != 340) ok = false;
  printf("%-46s %-48s sets %d gap %u ms %s\n", name, res.c_str(), ctl.sets, ctl.minGap, ok ? "ok" : "FAILED");
  fails += !ok;
}
int main() {
  Ctl a; go("normal controller", a, true, "Written and verified OK", 1);
  Ctl b; b.ownBytes = true; go("controller keeps its own bytes", b, true, "Written and verified OK", 1);
  Ctl c; c.failSets = 1; c.ownBytes = true; go("first set missed, second accepted", c, true, "Written and verified OK", 2);
  Ctl d; d.noAck = true; go("saved but never acknowledged", d, true, "Written and verified OK", 3);
  Ctl e; e.maxBus = 300; go("current limited to 300 A by the controller", e, false, "Read-back differs: not all values accepted", 1);
  Ctl f; f.failSets = 9; go("write refused", f, false, "Controller did not accept the write", 3);
  Ctl g; g.mute = true; go("cable out during the write", g, false, "No answer from controller", 3);
  printf(fails ? "write_test: FAILED\n" : "write_test: all passed\n"); return fails != 0;
}
