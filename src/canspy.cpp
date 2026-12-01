// See include/canspy.h. Built only for the Waveshare ESP32-S3-RS485-CAN board (VOTOL_WSCAN).
#include "config.h"
#ifdef VOTOL_WSCAN
#include "canspy.h"
#include "canlog.h"
#include <driver/twai.h>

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

static bool install(int kbps, bool withAck) {
  twai_stop();
  twai_driver_uninstall();
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN,
                                                        withAck ? TWAI_MODE_NORMAL : TWAI_MODE_LISTEN_ONLY);
  g.rx_queue_len = 64;
  g.tx_queue_len = 0;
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
      if (v == V_GOOD) {
        locked = true;
        if (wantAck) install(r, true);
        ack = wantAck;
        setState("listening");
      } else {
        idx = (idx + 1) % (int)(sizeof RATES / sizeof RATES[0]);
        if (!idx) searchRound++;
        setState(v == V_QUIET ? "bus silent" : "searching");
        rate = 0;
      }
      continue;
    }
    twai_message_t m;
    if (twai_receive(&m, pdMS_TO_TICKS(100)) == ESP_OK) store(m);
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

void begin() {
  pinMode(RS485_DE_PIN, OUTPUT);       // the RS485 port is not used: keep its driver off
  digitalWrite(RS485_DE_PIN, LOW);
  mux = xSemaphoreCreateMutex();
  uint32_t cap = psramFound() ? 150000 : 3000;   // 150000 x 20 B = 3 MB of PSRAM (~25 min at 100 frames/s)
  Frame *b = (Frame *)(psramFound() ? ps_malloc(cap * sizeof(Frame)) : malloc(cap * sizeof(Frame)));
  if (!b) { cap = 1000; b = (Frame *)malloc(cap * sizeof(Frame)); }
  ring.init(b, cap);
  xTaskCreatePinnedToCore(task, "canspy", 4096, nullptr, 3, nullptr, 0);
}
void clear() { wantClear = true; }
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
  snprintf(b, sizeof b, "{\"rate\":%d,\"locked\":%s,\"state\":\"%s\",\"frames\":%lu,\"ids\":%d}", rate, locked ? "true" : "false",
           state, (unsigned long)ring.total, table.n);
  return b;
}
String json() {
  uint32_t now = millis();
  String o;
  o.reserve(160 * 110 + 300);
  char b[200];
  snprintf(b, sizeof b, "{\"rate\":%d,\"want\":%d,\"locked\":%s,\"ack\":%s,\"state\":\"%s\",\"frames\":%lu,\"kept\":%lu,\"cap\":%lu,"
           "\"busErr\":%lu,\"rxErr\":%lu,\"rounds\":%lu,\"dropped\":%lu,\"marks\":%lu,\"ids\":[",
           rate, wantRate, locked ? "true" : "false", ack ? "true" : "false", state, (unsigned long)ring.total,
           (unsigned long)(ring.total - ring.first()), (unsigned long)ring.cap, (unsigned long)busErr, (unsigned long)rxErr,
           (unsigned long)searchRound, (unsigned long)table.dropped, (unsigned long)markN);
  o += b;
  xSemaphoreTake(mux, portMAX_DELAY);
  for (int i = 0; i < table.n; i++) {
    const IdStat &x = table.s[i];
    char d[25] = "";
    for (int k = 0; k < x.dlc && k < 8; k++) snprintf(d + k * 3, sizeof d - k * 3, k ? " %02X" : "%02X", x.last[k]);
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
