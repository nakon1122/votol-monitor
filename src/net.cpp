#include "net.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include "config.h"
#if __has_include(<ESPmDNS.h>) && !defined(VOTOL_P4C5)  // P4 build: library not linked
#include <ESPmDNS.h>
#define VOTOL_MDNS 1
#endif

namespace net {
static Saved nets[MAX_NETS];
static int n = 0;
static bool apOn = false;
static bool btOn = false;          // Bluetooth setup running (Wi-Fi/BLE share the radio)
static volatile int scanN = -1;     // scan results ready (-1 none yet)
static volatile bool scanRun = false;
static char apName[24] = "";
static int tryIdx = -1;            // network being tried (-1 none)
static uint32_t lastTry = 0, tryStart = 0;
static bool wasOnline = false;
static char curSsid[33] = "", curIp[16] = "";
static int curRssi = 0, curCh = 0;
static uint32_t drops = 0;
static uint8_t homeCh = 1;        // channel of the internet Wi-Fi last time: the hotspot starts there
static char hostName[24] = "";    // votol-xxxx: http://votol-xxxx.local on the home Wi-Fi
static bool mdnsOn = false;        // internet Wi-Fi losses since boot (sent to the cloud page)
static const uint32_t RETRY_MS = 10000, TRY_MS = 15000;

static void persist() {
  Preferences p;
  p.begin("votol-net", false);
  p.putUChar("count", n);
  for (int i = 0; i < MAX_NETS; i++) {
    char ks[6], kp[6];
    snprintf(ks, sizeof ks, "s%d", i);
    snprintf(kp, sizeof kp, "p%d", i);
    if (i < n) { p.putString(ks, nets[i].ssid); p.putString(kp, nets[i].pass); }
    else { p.remove(ks); p.remove(kp); }
  }
  p.remove("ssid");  // v1.3 single-network keys, migrated
  p.remove("pass");
  p.end();
}
static void load() {
  Preferences p;
  p.begin("votol-net", true);
  // v1.6.x saved s0..s7 without a count: read every slot when "count" is missing
  int c = p.isKey("count") ? p.getUChar("count", 0) : MAX_NETS;
  if (c > MAX_NETS) c = MAX_NETS;
  n = 0;
  for (int i = 0; i < c; i++) {
    char ks[6], kp[6];
    snprintf(ks, sizeof ks, "s%d", i);
    snprintf(kp, sizeof kp, "p%d", i);
    String s = p.getString(ks, ""), pw = p.getString(kp, "");
    if (!s.length()) continue;
    strlcpy(nets[n].ssid, s.c_str(), sizeof nets[n].ssid);
    strlcpy(nets[n].pass, pw.c_str(), sizeof nets[n].pass);
    n++;
  }
  homeCh = p.getUChar("ch", 1);
  if (homeCh < 1 || homeCh > 13) homeCh = 1;
  String old = p.getString("ssid", "");  // v1.3.0 / v1.6.x single network
  String oldp = p.getString("pass", "");
  p.end();
  if (old.length()) {
    bool have = false;
    for (int i = 0; i < n; i++) have |= old == nets[i].ssid;
    if (!have && n < MAX_NETS) {
      for (int i = n; i > 0; i--) nets[i] = nets[i - 1];
      strlcpy(nets[0].ssid, old.c_str(), sizeof nets[0].ssid);
      strlcpy(nets[0].pass, oldp.c_str(), sizeof nets[0].pass);
      n++;
    }
    persist();
  }
}

static bool disabled = false;  // start-up safe mode: the Wi-Fi chip is left alone
static void applyMode() {
  if (disabled) return;
  wifi_mode_t m = apOn ? (n ? WIFI_AP_STA : WIFI_AP) : (n ? WIFI_STA : WIFI_OFF);
  if (scanRun && m == WIFI_AP) m = WIFI_AP_STA;
  if (WiFi.getMode() != m) WiFi.mode(m);
  // power save drops hotspot clients in AP+STA, so it is off - EXCEPT while
  // Bluetooth runs: Wi-Fi + BLE coexistence needs modem sleep, with it off the
  // radio driver aborts ("Should enable WiFi modem sleep when both WiFi and
  // Bluetooth are enabled") and the board reboots (1.7.0/1.7.1 BLE pairing bug)
  if (m != WIFI_OFF) { WiFi.setSleep(btOn); WiFi.setTxPower(WIFI_POWER_19_5dBm); }  // full power: range over current draw
}

void hotspot(bool on) {
  if (disabled) return;
  if (on == apOn && (!on || WiFi.getMode() & WIFI_AP)) return;
  apOn = on;
  applyMode();
  if (on) {
    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(apName, sizeof apName, "VOTOL-%02X%02X", mac[4], mac[5]);
    // start on the home Wi-Fi's channel from last time: when the internet Wi-Fi joins, the radio
    // (and the hotspot) move to its channel, which drops a phone on the hotspot - same channel, no drop
    WiFi.softAP(apName, AP_PASSWORD, homeCh, 0, 8);  // up to 8 phones (was 4)
    WiFi.setTxPower(WIFI_POWER_19_5dBm);
  } else {
    WiFi.softAPdisconnect(true);
  }
}

static void makeHost() {
  if (hostName[0]) return;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(hostName, sizeof hostName, "votol-%02x%02x", mac[4], mac[5]);  // same 4 letters as the hotspot VOTOL-XXXX
}
static void startMdns() {
#ifdef VOTOL_MDNS
  if (mdnsOn) return;
  makeHost();
  if (MDNS.begin(hostName)) {
    MDNS.addService("http", "tcp", 80);
    mdnsOn = true;
  }
#endif
}
static void startTry(int i) {
  if (disabled) return;
  if (i < 0 || i >= n) return;
  tryIdx = i;
  tryStart = lastTry = millis();
  applyMode();
  WiFi.disconnect(false, false);
  WiFi.begin(nets[i].ssid, nets[i].pass);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
}

void disable() { disabled = true; }
bool isDisabled() { return disabled; }
void begin(bool hs) {
  if (disabled) return;
  bootStage("wifi config");
  WiFi.persistent(false);       // we keep the networks ourselves
  WiFi.setAutoReconnect(false); // no background reconnect storms
  load();
  bootStage(hs ? "wifi hotspot on" : "wifi mode");
  hotspot(hs);
  applyMode();
  bootStage("wifi join");
  if (n) startTry(0);
}

void loop() {
  if (disabled) return;
  uint32_t now = millis();
  bool on = WiFi.status() == WL_CONNECTED;
  if (on) {
    if (!wasOnline) {
      // the driver falls back to its default power on every (re)connect: back to full power
      WiFi.setTxPower(WIFI_POWER_19_5dBm);
      if (!btOn) WiFi.setSleep(false);
      strlcpy(curSsid, WiFi.SSID().c_str(), sizeof curSsid);
      strlcpy(curIp, WiFi.localIP().toString().c_str(), sizeof curIp);
      startMdns();  // http://votol-xxxx.local on the home Wi-Fi
      uint8_t ch = (uint8_t)WiFi.channel();
      if (ch >= 1 && ch <= 13 && ch != homeCh) {  // remember the channel for the hotspot next start
        homeCh = ch;
        Preferences p;
        p.begin("votol-net", false);
        p.putUChar("ch", ch);
        p.end();
      }
      // remember the network that worked: tried first next time
      for (int i = 1; i < n; i++) if (!strcmp(nets[i].ssid, curSsid)) {
        Saved s = nets[i];
        for (int k = i; k > 0; k--) nets[k] = nets[k - 1];
        nets[0] = s;
        persist();
        break;
      }
    }
    static uint32_t lastR = 0;
    if (now - lastR > 2000) { lastR = now; curRssi = WiFi.RSSI(); curCh = WiFi.channel(); }
    tryIdx = -1;
  } else {
    if (wasOnline) { lastTry = now - RETRY_MS + 1500; curSsid[0] = 0; curIp[0] = 0; curRssi = 0; drops++; }  // lost: try again within 1.5 s
    if (tryIdx >= 0 && now - tryStart > TRY_MS) {  // this one did not work: stop trying, rest
      WiFi.disconnect(false, false);
      tryIdx = -1;
      lastTry = now;
    }
    // keep the cloud link up: retry every 10 s; with a phone on the module's hotspot every
    // 90 s (a connect attempt scans every channel and stalls that phone for a few seconds,
    // so the dashboard on 192.168.4.1 kept freezing) - 1.9.1, was 30 s
    if (n && tryIdx < 0 && !scanRun && now - lastTry > RETRY_MS && (apClients() == 0 || now - lastTry > 90000)) {
      static int next = 0;
      startTry(next % n);
      next++;
    }
  }
  wasOnline = on;
}

bool hotspotOn() { return apOn; }
uint32_t dropCount() { return drops; }
const char *apSsid() { return apOn ? apName : "off"; }
const char *host() { if (disabled) return ""; makeHost(); return hostName; }
int apClients() { return apOn && !disabled ? WiFi.softAPgetStationNum() : 0; }
int count() { return n; }
const Saved &saved(int i) { return nets[i]; }

bool add(const char *s, const char *pw) {
  if (!s || !s[0] || strlen(s) > 32 || (pw && strlen(pw) > 64)) return false;
  int found = -1;
  for (int i = 0; i < n; i++) if (!strcmp(nets[i].ssid, s)) found = i;
  if (found < 0) { if (n < MAX_NETS) n++; found = n - 1; }   // full: the oldest (last) is replaced
  for (int k = found; k > 0; k--) nets[k] = nets[k - 1];
  strlcpy(nets[0].ssid, s, sizeof nets[0].ssid);
  strlcpy(nets[0].pass, pw ? pw : "", sizeof nets[0].pass);
  persist();
  startTry(0);
  return true;
}
bool remove(const char *s) {
  int found = -1;
  for (int i = 0; i < n; i++) if (!strcmp(nets[i].ssid, s)) found = i;
  if (found < 0) return false;
  for (int k = found; k < n - 1; k++) nets[k] = nets[k + 1];
  n--;
  persist();
  if (tryIdx >= 0) { WiFi.disconnect(false, false); tryIdx = -1; lastTry = millis(); }   // do not join it any more
  if (!strcmp(curSsid, s)) { WiFi.disconnect(false, false); wasOnline = false; curSsid[0] = 0; }
  applyMode();
  return true;
}
void btCoex(bool on) {
  btOn = on;
  if (disabled) return;
  if (WiFi.getMode() != WIFI_OFF) WiFi.setSleep(on);
}
void reconnectNow() { if (n) startTry(0); }

bool online() { return !disabled && WiFi.status() == WL_CONNECTED; }
const char *ssid() { return online() ? curSsid : ""; }
const char *ip() { return online() ? curIp : ""; }
int rssi() { return online() ? curRssi : 0; }
int channel() { return curCh; }

// ---------------------------------------------------------------- scan ----
// Arduino-ESP32 2.0.x scanComplete() gives up after max_ms_per_chan*20 ms and
// then reports FAILED for ever - with the hotspot on, the radio keeps going back
// to the hotspot channel so a scan takes longer than that and the list stayed
// empty (1.7.0 bug). We follow the SCAN_DONE event ourselves instead and only
// read the results Arduino stored (WiFi.SSID(i) ...).
static uint32_t scanT0 = 0;
static bool evHooked = false;
static void onScanDone(arduino_event_id_t, arduino_event_info_t info) {
  scanN = info.wifi_scan_done.status == 0 ? info.wifi_scan_done.number : 0;
  scanRun = false;
}
void scanStart() {
  if (disabled) return;
  if (scanBusy()) return;
  if (!evHooked) { WiFi.onEvent(onScanDone, ARDUINO_EVENT_WIFI_SCAN_DONE); evHooked = true; }
  // a scan needs the station interface, and the driver refuses to scan while
  // the station is in the middle of joining a network: stop that try first
  if (!(WiFi.getMode() & WIFI_STA)) WiFi.enableSTA(true);
  if (tryIdx >= 0 && WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(false, false);
    tryIdx = -1;
    lastTry = millis();
  }
  scanRun = true;
  scanT0 = millis();
  int r = WiFi.scanNetworks(true, false, false, 150);
  if (r == WIFI_SCAN_FAILED) {  // driver busy: one retry after a short pause
    delay(200);
    r = WiFi.scanNetworks(true, false, false, 150);
    if (r == WIFI_SCAN_FAILED) scanRun = false;
  }
}
bool scanBusy() {
  if (scanRun && millis() - scanT0 > 12000) scanRun = false;  // event lost
  return scanRun;
}
int scanCount() { return scanN < 0 ? 0 : scanN; }
bool scanItem(int i, String &s, int &r, bool &lock) {
  if (i < 0 || i >= scanCount() || scanRun) return false;
  s = WiFi.SSID(i);
  r = WiFi.RSSI(i);
  lock = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
  return s.length() > 0;
}
static void jsonStr(String &o, const char *s) {
  o += '"';
  for (const char *p = s; *p; p++) {
    if (*p == '"' || *p == '\\') o += '\\';
    if ((uint8_t)*p >= 0x20) o += *p;
  }
  o += '"';
}
String scanJson() {
  String o = "[";
  int c = scanCount();
  for (int i = 0, k = 0; i < c && k < 20; i++) {
    String s; int r; bool l;
    if (!scanItem(i, s, r, l)) continue;
    if (k++) o += ",";
    o += "{\"s\":"; jsonStr(o, s.c_str()); o += ",\"r\":" + String(r) + ",\"l\":" + String(l ? 1 : 0) + "}";
  }
  return o + "]";
}
String listJson() {
  String o = "[";
  for (int i = 0; i < n; i++) {
    if (i) o += ",";
    o += "{\"s\":"; jsonStr(o, nets[i].ssid);
    o += ",\"on\":" + String(online() && !strcmp(curSsid, nets[i].ssid) ? "true" : "false") + "}";
  }
  return o + "]";
}
}  // namespace net
