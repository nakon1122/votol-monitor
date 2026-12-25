// See include/canspy.h. Built only for the Waveshare ESP32-S3-RS485-CAN board (VOTOL_WSCAN).
#include "config.h"
#ifdef VOTOL_WSCAN
#include "canspy.h"
#include "canlog.h"
#include <driver/twai.h>
#include <Preferences.h>
#include "canvotol.h"

namespace canspy {
using namespace canlog;

static const int RATES[] = {250, 500, 125, 1000};   // search order (kbit/s)
static Ring ring;
static Table<160> table;
static SemaphoreHandle_t mux;
static volatile int wantRate = 0;        // 0 = auto
static volatile bool wantAck = false, wantRestart = true, wantClear = false;
static volatile int rate = 0;            // kbit/s in use, 0 = none yet
static volatile bool locked = false, ack = false;
static volatile uint32_t searchRound = 0, busErr = 0, rxErr = 0, lastFrameMs = 0, markN = 0;
static char state[24] = "starting";
// live data from the controller (VOTOL over CAN, see canvotol.h)
static LiveFn onLive = nullptr;
static volatile bool wantPoll = true;          // ask the controller for live data
static volatile uint32_t replies = 0, hzCount = 0, hzAt = 0;
static volatile float hzVal = 0;
static canvotol::Bus bus;                      // what the controller broadcasts by itself
static canvotol::Poller poller;
static canvotol::ParamRx prx;
static ParamsFn onParams = nullptr;
static votol::ParamImage pimg;
static votol::Live lastLive; static uint32_t faultMs = 0;  // last live-data answer (fault codes, status)
static volatile bool wantRead = true;          // read the parameters (start, or asked for)
static volatile bool haveParams = false;
static volatile uint32_t lastLiveMs = 0;
static canvotol::Reply reply;
static uint8_t pendReq[8]; static bool havePend = false;   // dongle request, frame 1

static bool curNormal = false;   // driver in normal mode (acknowledges, can send)
static bool install(int kbps, bool withAck) {
  curNormal = withAck;
  twai_stop();
  twai_driver_uninstall();
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN,
                                                        withAck ? TWAI_MODE_NORMAL : TWAI_MODE_LISTEN_ONLY);
  g.rx_queue_len = 64;
  g.tx_queue_len = withAck ? 8 : 0;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_250KBITS();
  if (kbps == 125) { twai_timing_config_t x = TWAI_TIMING_CONFIG_125KBITS(); t = x; }
  if (kbps == 500) { twai_timing_config_t x = TWAI_TIMING_CONFIG_500KBITS(); t = x; }
  if (kbps == 1000) { twai_timing_config_t x = TWAI_TIMING_CONFIG_1MBITS(); t = x; }
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
  return twai_start() == ESP_OK;
}
static void store(const twai_message_t &m) {
  Frame f{};
  f.ms = millis();
  f.id = m.identifier;
  f.flags = (m.extd ? F_EXT : 0) | (m.rtr ? F_RTR : 0);
  f.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
  memcpy(f.d, m.data, f.dlc);
  xSemaphoreTake(mux, portMAX_DELAY);
  ring.push(f);
  table.add(f);
  xSemaphoreGive(mux);
  lastFrameMs = f.ms;
  if (m.rtr) return;
  if (m.extd) {
    if (!bus.feed(m.identifier, m.data, f.dlc, f.ms)) return;
    poller.voltage(bus.volt, f.ms);
    votol::Live d;
    bus.toLive(d, faultMs && f.ms - faultMs < 2000 ? &lastLive : nullptr);
    hzCount = hzCount + 1;
    lastLiveMs = f.ms;
    if (onLive) onLive(d, f.ms);
    return;
  }
  if (m.identifier == canvotol::ID_FROM) {
    prx.feed(m.data, f.dlc);
    canvotol::Chk c;
    if (wantRead && prx.n >= votol::PARAM_BYTES + 6 && prx.done(pimg.b, c)) {   // all parameters in, CRC right
      prx.reset();
      pimg.havePages = 0x7F;
      poller.setChk(c);
      poller.reads = 0;
      wantRead = false; haveParams = true;
      if (onParams) onParams(pimg, true);
    }
    if (!reply.feed(m.data, f.dlc)) return;     // live-data answer complete
    uint8_t s24[votol::FRAME_LEN];
    canvotol::toSerial(reply.b, s24);
    votol::parseLive(s24, lastLive);
    replies = replies + 1;
    faultMs = f.ms;
    if (bus.alive(f.ms)) return;                // the broadcast has the measured values
    poller.voltage(lastLive.volt, f.ms);
    hzCount = hzCount + 1;
    lastLiveMs = f.ms;
    if (onLive) onLive(lastLive, f.ms);
  } else if (m.identifier == canvotol::ID_TO && f.dlc == 8) {   // the PC dongle asks: keep quiet, learn its calibration values
    poller.otherAsks(f.ms);
    if (!memcmp(m.data, canvotol::HEAD, 4)) { memcpy(pendReq, m.data, 8); havePend = true; }
    else if (havePend) {
      havePend = false;
      canvotol::Chk c;
      if (canvotol::learnFromRequest(pendReq, m.data, c.c3, c.a, c.b)) poller.setChk(c);
    }
  }
}
static void send(const uint8_t *d, int frames) {
  for (int k = 0; k < frames; k++) {
    twai_message_t t = {};
    t.identifier = canvotol::ID_TO;
    t.data_length_code = 8;
    memcpy(t.data, d + k * 8, 8);
    twai_transmit(&t, pdMS_TO_TICKS(10));
  }
}
static void sendRead() { prx.reset(); send(canvotol::READ_REQ, 1); }
static void sendShow() {
  uint8_t r[16];
  canvotol::buildShow(r, poller.chk.c3, poller.chk.a, poller.chk.b);
  send(r, 2);
}
static void setState(const char *s) { strlcpy(state, s, sizeof state); }

static void task(void *) {
  int idx = 0;
  for (;;) {
    if (wantClear) { wantClear = false; xSemaphoreTake(mux, portMAX_DELAY); ring.clear(); table.clear(); xSemaphoreGive(mux); }
    if (wantRestart) {
      wantRestart = false;
      locked = false;
      ack = wantAck;
      if (wantRate) {   // fixed rate chosen on the web page
        rate = install(wantRate, ack) ? wantRate : 0;
        locked = rate != 0;
        setState(rate ? "listening" : "driver error");
      } else { rate = 0; idx = 0; setState("searching"); }
    }
    if (!locked) {      // automatic search: ~1.2 s per rate
      int r = RATES[idx];
      if (!install(r, false)) { setState("driver error"); vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
      rate = r;
      uint32_t n = 0, t0 = millis();
      twai_message_t m;
      while (millis() - t0 < 1200 && !wantRestart) {
        if (twai_receive(&m, pdMS_TO_TICKS(50)) == ESP_OK) { n++; store(m); }
      }
      twai_status_info_t st;
      twai_get_status_info(&st);
      busErr = st.bus_error_count; rxErr = st.rx_error_counter;
      Verdict v = rateVerdict(n, st.bus_error_count);
      // the controller may stay silent until asked: once a whole round heard nothing,
      // ask at each rate (normal mode); an acknowledged request or an answer = right rate
      static bool roundQuiet = true;
      if (v == V_QUIET && wantPoll && searchRound > 0 && install(r, true)) {
        uint32_t before = lastFrameMs;
        sendRead();   // a read request only: harmless for the controller
        uint32_t t1 = millis();
        while (millis() - t1 < 300) if (twai_receive(&m, pdMS_TO_TICKS(20)) == ESP_OK) store(m);
        twai_status_info_t s2;
        twai_get_status_info(&s2);
        if (lastFrameMs != before || (s2.tx_error_counter == 0 && s2.msgs_to_tx == 0 && s2.bus_error_count == 0)) v = V_GOOD;
        else install(r, false);
      }
      if (v != V_QUIET) roundQuiet = false;
      if (v == V_GOOD) {
        locked = true;
        setState("listening");
      } else {
        idx = (idx + 1) % (int)(sizeof RATES / sizeof RATES[0]);
        if (!idx) { searchRound++; roundQuiet = true; }
        setState(v == V_QUIET ? "bus silent" : "searching");
        rate = 0;
      }
      continue;
    }
    // ask the controller for live data (needs normal mode: the board acknowledges and sends)
    bool wantNormal = wantPoll || wantAck;
    if (wantNormal != curNormal) install(rate, wantNormal);
    ack = curNormal;
    uint32_t now = millis();
    if (wantPoll) {
      canvotol::Poller::Act a = poller.next(now, bus.alive(now), wantRead && !(bus.alive(now) && bus.rpm));   // no parameter read while riding
      if (a == canvotol::Poller::READ) {
        if (poller.reads == 8 && !haveParams && onParams) onParams(pimg, false);   // tell the page; keeps trying slowly
        sendRead();
      } else if (a == canvotol::Poller::SHOW) sendShow();
    }
    twai_message_t m;
    if (twai_receive(&m, pdMS_TO_TICKS(20)) == ESP_OK) store(m);
    if (millis() - hzAt >= 2000) { hzVal = hzCount * 1000.0f / (millis() - hzAt); hzCount = 0; hzAt = millis(); }
    static uint32_t lastSt = 0;
    if (millis() - lastSt > 1000) {
      lastSt = millis();
      twai_status_info_t st;
      twai_get_status_info(&st);
      busErr = st.bus_error_count; rxErr = st.rx_error_counter;
      if (st.state == TWAI_STATE_BUS_OFF) { twai_initiate_recovery(); setState("bus off - recovering"); }
      else if (st.state == TWAI_STATE_STOPPED) twai_start();
      // automatic rate: nothing for 20 s while errors pile up -> search again
      static uint32_t errAt = 0;
      if (!wantRate && millis() - lastFrameMs > 20000 && st.bus_error_count > errAt + 50) wantRestart = true;
      errAt = st.bus_error_count;
    }
  }
}

void begin(LiveFn live, ParamsFn params) {
  onLive = live; onParams = params;
  if (RS485_DE_PIN >= 0) {               // the RS485 port is not used: keep its driver off
    pinMode(RS485_DE_PIN, OUTPUT);
    digitalWrite(RS485_DE_PIN, LOW);
  }
  mux = xSemaphoreCreateMutex();
  uint32_t cap = psramFound() ? 150000 : 3000;   // 150000 x 20 B = 3 MB of PSRAM (~25 min at 100 frames/s)
  Frame *b = (Frame *)(psramFound() ? ps_malloc(cap * sizeof(Frame)) : malloc(cap * sizeof(Frame)));
  if (!b) { cap = 1000; b = (Frame *)malloc(cap * sizeof(Frame)); }
  ring.init(b, cap);
  xTaskCreatePinnedToCore(task, "canspy", 8192, nullptr, 3, nullptr, 0);
}
void clear() { wantClear = true; }
void setPoll(bool on) { wantPoll = on; }
bool alive() { return lastLiveMs && millis() - lastLiveMs < 1500; }
void requestRead() { poller.reads = 0; poller.nextRead = millis(); wantRead = true; }
bool faultsKnown() { return faultMs && millis() - faultMs < 2000; }
float hz() { return alive() ? hzVal : 0; }
int rateKbps() { return locked ? rate : 0; }
void setRate(int kbps) { wantRate = (kbps == 125 || kbps == 250 || kbps == 500 || kbps == 1000) ? kbps : 0; wantRestart = true; }
void setAck(bool on) { wantAck = on; wantRestart = true; }
void mark(const char *text) {
  Frame f{};
  f.ms = millis();
  f.id = ++markN;
  f.flags = F_MARK;
  strncpy((char *)f.d, text, 8);
  xSemaphoreTake(mux, portMAX_DELAY);
  ring.push(f);
  xSemaphoreGive(mux);
}

String brief() {
  char b[120];
  snprintf(b, sizeof b, "{\"rate\":%d,\"locked\":%s,\"state\":\"%s\",\"frames\":%lu,\"ids\":%d,\"live\":%s}", rate,
           locked ? "true" : "false", state, (unsigned long)ring.total, table.n, alive() ? "true" : "false");
  return b;
}
String json() {
  uint32_t now = millis();
  String o;
  o.reserve(160 * 110 + 300);
  char b[600];
  snprintf(b, sizeof b, "{\"rate\":%d,\"want\":%d,\"locked\":%s,\"ack\":%s,\"state\":\"%s\",\"frames\":%lu,\"kept\":%lu,\"cap\":%lu,"
           "\"busErr\":%lu,\"rxErr\":%lu,\"rounds\":%lu,\"dropped\":%lu,\"marks\":%lu,\"poll\":%s,\"live\":%s,\"replies\":%lu,\"hz\":%.1f,"
           "\"chk\":\"%02X %04X %04X\",\"params\":%s,\"bus\":%s,\"faults\":%s,\"stopped\":%s,\"thr\":%d,\"ids\":[",
           rate, wantRate, locked ? "true" : "false", ack ? "true" : "false", state, (unsigned long)ring.total,
           (unsigned long)(ring.total - ring.first()), (unsigned long)ring.cap, (unsigned long)busErr, (unsigned long)rxErr,
           (unsigned long)searchRound, (unsigned long)table.dropped, (unsigned long)markN, wantPoll ? "true" : "false",
           alive() ? "true" : "false", (unsigned long)replies, hz(), poller.chk.c3, poller.chk.a, poller.chk.b, haveParams ? "true" : "false",
           bus.alive(now) ? "true" : "false", faultsKnown() ? "true" : "false", poller.bad ? "true" : "false", bus.alive(now) ? bus.throttle : -1);
  o += b;
  xSemaphoreTake(mux, portMAX_DELAY);
  for (int i = 0; i < table.n; i++) {
    const IdStat &x = table.s[i];
    char d[25] = "";
    for (int k = 0, at = 0; k < x.dlc && k < 8; k++) at += snprintf(d + at, sizeof d - at, k ? " %02X" : "%02X", x.last[k]);
    snprintf(b, sizeof b, "%s{\"id\":\"%0*lX\",\"ext\":%d,\"n\":%lu,\"hz\":%.1f,\"dlc\":%d,\"d\":\"%s\",\"ch\":%d,\"ever\":%d,\"age\":%lu}",
             i ? "," : "", (x.flags & F_EXT) ? 8 : 3, (unsigned long)x.id, (x.flags & F_EXT) ? 1 : 0, (unsigned long)x.count, x.hz,
             x.dlc, d, Table<160>::recent(x, now, 1500), x.changedEver, (unsigned long)(now - x.lastMs));
    o += b;
  }
  xSemaphoreGive(mux);
  return o + "]}";
}
void csv(const std::function<void(const char *, size_t)> &out) {
  out(CSV_HEAD, strlen(CSV_HEAD));
  uint32_t end = ring.total, i = ring.first();
  static char chunk[1400];
  int k = 0;
  for (; i < end; i++) {
    Frame f;
    xSemaphoreTake(mux, portMAX_DELAY);
    if (i < ring.first()) { xSemaphoreGive(mux); continue; }   // overwritten while sending
    f = ring.at(i);
    xSemaphoreGive(mux);
    char line[96];
    int n = csvLine(f, line, sizeof line);
    line[n++] = '\n';
    if (k + n > (int)sizeof chunk) { out(chunk, k); k = 0; }
    memcpy(chunk + k, line, n);
    k += n;
  }
  if (k) out(chunk, k);
}
}  // namespace canspy
#endif
