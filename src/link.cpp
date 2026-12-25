// VOTOL UART link: same request sequence as the official PC tool.
//  - LDGET (parameter read) is repeated every 500 ms until the controller answers
//  - SHOW is then polled back-to-back (next request as soon as the answer
//    arrives, 150 ms timeout). It carries the controller's own voltage / current calibration
//    and the controller measures with these values at once: v2.0.0 never sends SHOW before they
//    are read (zeros made it see 0 V = "Undervoltage" for the first moments after key-on)
//  - writes: P1..P7 100 ms apart, wait for "PN", read back and compare
// Baud rate is auto-detected (9600 default, 115200, 256000).
// Realtime: the UART hands bytes over 1 character after a frame ends (not
// after the default ~10 idle characters), and live frames go through a queue
// to their own task, so this loop never waits for the screen or the web page.
#include <Arduino.h>
#include <driver/uart.h>
#include "config.h"
#include "link.h"
#include "gps.h"
#include "uart_swap.h"
#include <Preferences.h>

namespace vlink {
using namespace votol;

static HardwareSerial &U = Serial2;
static const uint32_t BAUDS[3] = {9600, 115200, 256000};
static int baudIx = VOTOL_LINK_BAUD_IX;
static LiveFn onLive;
static ParamsFn onParams;
static WriteFn onWrite;
static Framer fr;
static ParamImage img;
static bool haveParams = false;
static bool chkReady = false;      // calibration values for SHOW were read from this controller
static volatile bool wantRead = false, wantWrite = false, wantClear = false, isBusy = false;
static uint8_t writeImg[PARAM_BYTES];
static uint32_t lastLive = 0, lastAny = 0, hzCount = 0, hzAt = 0;
static float hzVal = 0;
static int16_t lastRpm = 0;
static volatile bool ackPN = false;
static volatile int gpsCfgHz = 0;  // >0: send the u-blox setup on our TX line
static UartSwap sw;                 // automatic TX/RX swap of the VOTOL wires
static volatile bool swappedNow = false, gpsBlocked = false;
static bool uartOpen = false;
static void openUart(bool swap) {
  int rx = swap ? VOTOL_TX_PIN : VOTOL_RX_PIN, tx = swap ? VOTOL_RX_PIN : VOTOL_TX_PIN;
  if (uartOpen) U.end();
  uartOpen = true;
  pinMode(rx, INPUT);  // the old TX pin stops driving before it becomes our RX
  U.setRxBufferSize(1024);  // must be set before begin()
  U.begin(BAUDS[baudIx], SERIAL_8N1, rx, tx);
  uart_set_rx_timeout(UART_NUM_2, 1);  // deliver received bytes 1 character after the line goes quiet
  swappedNow = swap;
}
struct LiveItem { Live d; uint32_t ms; };
static QueueHandle_t liveQ;
static void liveTask(void *) {  // runs onLive (which waits for the shared lock) away from the UART loop
  LiveItem it;
  for (;;) if (xQueueReceive(liveQ, &it, portMAX_DELAY) == pdTRUE && onLive) onLive(it.d, it.ms);
}

// The GPS module's RX shares our TX wire with the controller's RX. The
// controller ignores UBX bytes (wrong header / baud) and the GPS ignores the
// controller frames, so the GPS can be set up through the same pin.
static void sendGpsConfig(int hz) {
  static uint8_t buf[640];
  if (!sw.gpsSetupPossible()) return;     // wires confirmed swapped: our TX does not reach the GPS
  bool back = swappedNow;
  if (back) openUart(false);              // an unconfirmed guess: send it the way the guide wires it
  const uint32_t tryBauds[3] = {9600, 38400, 115200};
  for (uint32_t b : tryBauds) {
    U.updateBaudRate(b);
    int n = gps::ubxBaudCmd(buf);
    U.write(buf, n); U.flush();
    delay(60);
  }
  U.updateBaudRate(115200);
  delay(150);
  int n = gps::ubxSetupCmd(buf, hz);
  for (int i = 0; i < 2; i++) { U.write(buf, n); U.flush(); delay(80); }
  U.updateBaudRate(BAUDS[baudIx]);
  if (back) openUart(true);
  while (U.available()) U.read();
}

#ifdef VOTOL_RAW_CAPTURE
// The first bytes after start-up, both ways, for checking an unknown controller:
// records [dir 'T'/'R'][len][ms u32][data...], read as text through rawText().
#if defined(VOTOL_HEADLESS) || defined(VOTOL_S340) || defined(VOTOL_P4C5)
static const size_t RAW_CAP = 16384;
#else
static const size_t RAW_CAP = 6144;
#endif
static uint8_t *rawBuf = nullptr;
static volatile size_t rawN = 0;
static void rawAdd(char dir, const uint8_t *d, size_t n) {
  if (!rawBuf) rawBuf = (uint8_t *)malloc(RAW_CAP);
  if (!rawBuf) return;
  while (n) {
    size_t k = n > 200 ? 200 : n;
    if (rawN + 6 + k > RAW_CAP) return;
    uint8_t *p = rawBuf + rawN;
    uint32_t ms = millis();
    p[0] = dir; p[1] = k; memcpy(p + 2, &ms, 4); memcpy(p + 6, d, k);
    rawN += 6 + k; d += k; n -= k;
  }
}
static volatile bool rawRestart = false;
void rawClear() { rawRestart = true; }
String rawText() {
  String o = "VOTOL Monitor " VOTOL_FW VOTOL_EDITION " raw capture, baud ";
  o += BAUDS[baudIx]; o += ", "; o += (unsigned)rawN; o += " / "; o += (unsigned)RAW_CAP; o += " bytes\n";
  size_t n = rawN, i = 0;
  while (rawBuf && i + 6 <= n) {
    uint8_t len = rawBuf[i + 1]; uint32_t ms; memcpy(&ms, rawBuf + i + 2, 4);
    if (i + 6 + len > n) break;
    char h[16]; snprintf(h, sizeof h, "%9lu %c", (unsigned long)ms, rawBuf[i] == 'T' ? 'T' : 'R');
    o += h;
    for (int k = 0; k < len; k++) { char b[4]; snprintf(b, sizeof b, " %02X", rawBuf[i + 6 + k]); o += b; }
    o += '\n';
    i += 6 + len;
  }
  return o;
}
static void sendFrame(const uint8_t *f) { rawAdd('T', f, FRAME_LEN); U.write(f, FRAME_LEN); U.flush(); }
#else
static void sendFrame(const uint8_t *f) { U.write(f, FRAME_LEN); U.flush(); }
static inline void rawAdd(char, const uint8_t *, size_t) {}
#endif

// Read bytes for up to `ms`; returns the kind of the last frame handled when
// stopAt matched, else K_NONE.
static Kind pump(uint32_t ms, Kind stopAt) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
#ifdef VOTOL_RAW_CAPTURE
    if (rawRestart) { rawRestart = false; rawN = 0; }
#endif
    uint8_t seen[64]; int sn = 0;   // copy for the raw capture (RS485 edition)
    while (U.available()) {
      uint8_t b = (uint8_t)U.read();
      seen[sn++] = b;
      if (sn == (int)sizeof seen) { rawAdd('R', seen, sn); sn = 0; }
      if (!fr.push(b)) continue;
      lastAny = millis();
      Kind k = kindOf(fr.buf);
      if (k == K_LIVE) {
        Live d;
        parseLive(fr.buf, d);
        lastRpm = d.rpm;
        lastLive = millis();
        hzCount++;
        LiveItem it{d, lastLive};
        if (xQueueSend(liveQ, &it, 0) != pdTRUE) {  // consumer behind: keep the newest frame
          LiveItem old;
          xQueueReceive(liveQ, &old, 0);
          xQueueSend(liveQ, &it, 0);
        }
      } else if (k == K_PARAM) {
        img.storePage(fr.buf);
      } else if (k == K_WRITE_ACK) {
        ackPN = true;
      }
      if (k == stopAt || (stopAt == K_PARAM && img.complete())) { if (sn) rawAdd('R', seen, sn); return k; }
    }
    if (sn) rawAdd('R', seen, sn);
    vTaskDelay(1);
  }
  return K_NONE;
}

// the pages with the calibration values (P1, P5) are in: sent back exactly as the controller gave them
static bool chkPages() { return (img.havePages & 0x11) == 0x11; }
static uint8_t givenImg[PARAM_BYTES]; static bool given = false;   // last read handed to the screen
static void giveParams() {
  haveParams = true;
  chkReady = chkPages();
  if (given && !memcmp(givenImg, img.b, PARAM_BYTES)) return;      // read again after key-on, nothing changed
  memcpy(givenImg, img.b, PARAM_BYTES); given = true;
  if (onParams) onParams(img, true);
}

static volatile uint8_t wStage = W_IDLE, wTry = 0;
static bool readParams() {
  uint8_t f[FRAME_LEN];
  buildRead(f);
  ParamImage before = img;
  img.havePages = 0;
  for (int i = 0; i < 9 && !img.complete(); i++) {
    sendFrame(f);
    uint32_t t0 = millis();
    while (millis() - t0 < 500 && !img.complete()) pump(500 - (millis() - t0), K_PARAM);
  }
  if (img.complete()) return true;
  if (before.complete()) img = before;      // no (full) answer: the values read earlier stay
  return false;
}

// Write as the PC tool does it: live polling pauses, 7 pages 100 ms apart, and the
// whole set once more when the controller did not acknowledge. The read-back decides.
static void doWrite() {
  if (!haveParams) { onWrite(false, "Read the parameters first"); return; }
  if (millis() - lastLive > 1000) { onWrite(false, "No live data from controller"); return; }
  if (lastRpm != 0) { onWrite(false, "Motor turning: stop the bike (0 RPM)"); return; }
  uint8_t f[FRAME_LEN];
  ackPN = false;
  for (int attempt = 1; attempt <= 3 && !ackPN; attempt++) {
    wStage = W_SENDING; wTry = attempt;
    pump(100, K_NONE);   // let the answer to the last live request pass
    for (int p = 1; p <= PAGES; p++) {
      buildWrite(f, p, writeImg);
      sendFrame(f);
      pump(100, K_NONE); // always the full gap, also when an acknowledge comes early
    }
    wStage = W_WAIT_ACK;
    uint32_t t0 = millis();
    while (!ackPN && millis() - t0 < 700) pump(50, K_WRITE_ACK);
  }
  bool acked = ackPN;
  pump(300, K_NONE);     // the controller is storing the values
  wStage = W_READ_BACK;
  if (!readParams()) {
    wStage = W_IDLE;
    onWrite(false, acked ? "Written, but read-back failed" : "No answer from controller");
    return;
  }
  haveParams = true; chkReady = chkPages();
  memcpy(givenImg, img.b, PARAM_BYTES); given = true;
  bool same = paramDiff(img.b, writeImg, nullptr, 0) == 0;
  onParams(img, true);   // writing() is still true: the editor keeps the wanted values
  wStage = W_IDLE;
  if (same) onWrite(true, "Written and verified OK");
  else onWrite(false, acked ? "Read-back differs: not all values accepted" : "Controller did not accept the write");
}

static void task(void *) {
  uint8_t f[FRAME_LEN];
  {
    Preferences p;
    p.begin("votol", true);
    bool saved = p.getUChar("uswap", 0) == 1;
    p.end();
    sw.begin(saved, millis());
  }
  openUart(sw.swapped);
  uint32_t silentSince = millis(), seenGood = fr.good, fillAt = 0;
  int tries = 0;
  for (;;) {
    if (gpsCfgHz) { int hz = gpsCfgHz; gpsCfgHz = 0; sendGpsConfig(hz); }
    if (wantRead) {
      wantRead = false;
      isBusy = true;
      bool ok = readParams();
      if (ok) { haveParams = true; chkReady = chkPages(); memcpy(givenImg, img.b, PARAM_BYTES); given = true; }
      if (onParams) onParams(img, ok);
      isBusy = false;
    }
    if (wantWrite) {
      wantWrite = false;
      isBusy = true;
      doWrite();
      isBusy = false;
    }
    if (wantClear) {
      wantClear = false;
      buildClearFaults(f);
      sendFrame(f);
      pump(100, K_NONE);
    }
    if (!chkReady) {                       // start, or the controller was off: read it first
      buildRead(f);
      sendFrame(f);
      uint32_t t0 = millis();
      while (millis() - t0 < 500 && !img.complete()) pump(500 - (millis() - t0), K_PARAM);
      if (img.complete()) giveParams();
      else if (chkPages()) chkReady = true;               // enough for live data; the rest follows below
      if (!haveParams && ++tries == 9 && onParams) onParams(img, false);
    } else {                               // live poll
      buildShow(f, img.chkA(), img.chkB(), img.chk3());
      sendFrame(f);
      pump(150, K_LIVE);
      if (!img.complete() && lastRpm == 0 && millis() - fillAt > 5000) {   // pages still missing: ask again while standing
        fillAt = millis();
        buildRead(f);
        sendFrame(f);
        uint32_t t0 = millis();
        while (millis() - t0 < 500 && !img.complete()) pump(500 - (millis() - t0), K_PARAM);
        if (img.complete()) giveParams();
      }
    }
    {  // wrong way round? try the pins the other way
      bool got = fr.good != seenGood;
      seenGood = fr.good;
      UartSwap::Act act = sw.update(millis(), got);
      if (act == UartSwap::SWITCH) openUart(sw.swapped);
      if (act == UartSwap::SAVE) {
        Preferences p;
        p.begin("votol", false);
        if (p.getUChar("uswap", 0) != (sw.swapped ? 1 : 0)) p.putUChar("uswap", sw.swapped ? 1 : 0);
        p.end();
      }
      gpsBlocked = !sw.gpsSetupPossible();
    }
    if (millis() - hzAt >= 2000) {
      hzVal = hzCount * 1000.0f / (millis() - hzAt);
      hzCount = 0;
      hzAt = millis();
    }
    // VOTOL EM talks 9600 baud only (v1.8.2: no more baud hopping, which made
    // the screen redraw every few seconds while the controller was off).
    // Nothing valid for 6 s (key off): start again with the parameter read, it may be another
    // controller or have other values now.
    if (millis() - lastAny < 3000) silentSince = millis();
    else if (chkReady && millis() - silentSince > 6000) { chkReady = false; img.havePages = 0; }
  }
}

void begin(LiveFn live, ParamsFn params, WriteFn write) {
  onLive = live; onParams = params; onWrite = write;
  liveQ = xQueueCreate(8, sizeof(LiveItem));
  xTaskCreatePinnedToCore(liveTask, "votolLive", 6144, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(task, "votol", 6144, nullptr, 3, nullptr, 0);
}
void requestRead() { wantRead = true; }
void requestWrite(const uint8_t *im) { memcpy(writeImg, im, PARAM_BYTES); wantWrite = true; }
void requestGpsConfig(int hz) { gpsCfgHz = hz; }
void requestClearFaults() { if (lastRpm == 0) wantClear = true; }
bool busy() { return isBusy || wantRead || wantWrite; }
int writeStage() { return wStage; }
int writeTry() { return wTry; }
uint32_t baud() { return BAUDS[baudIx]; }
float hz() { return hzVal; }
uint32_t goodFrames() { return fr.good; }
uint32_t badFrames() { return fr.bad; }
bool alive() { return millis() - lastLive < 1000; }
bool swapped() { return swappedNow && sw.confirmed; }
bool gpsSetupBlocked() { return gpsBlocked; }
}  // namespace vlink
