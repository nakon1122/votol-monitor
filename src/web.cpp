// Wi-Fi hotspot "VOTOL-xxxx" (password in config.h) with a small web page:
//   live values, download/delete of every log CSV and parameter backup,
//   clock sync from the phone, and firmware update (.bin upload).
// Realtime: port 81 /live is a Server-Sent-Events stream. Every new controller
// frame is pushed to the open pages at once (no request per update), from its
// own task so it never waits for the screen or the port-80 page server.
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#if !defined(VOTOL_P4C5)  // P4 build: library not linked
#include <DNSServer.h>
#define VOTOL_CAPTIVE 1
#endif
#include <Update.h>
#include <lwip/sockets.h>
#include "config.h"
#include "logger.h"
#include "web.h"
#include "ota.h"
#include "i18n.h"
#include "net.h"

namespace web {
#include "pool_server.h"
static PoolServer srv(80);
// Hotspot "sign-in page": every name a phone looks up on the hotspot answers with the board,
// so the phone opens the dashboard by itself after joining VOTOL-XXXX (like hotel Wi-Fi),
// and any address typed (votol.net, a wrong IP...) lands on it too.
#ifdef VOTOL_CAPTIVE
static DNSServer dns;
#endif
static bool dnsOn = false;
static bool on = false;
static ApiFn apiFn;
static TimeFn setTime;
static char ssidBuf[24];
static bool srvStarted = false;
static String uploadErr;

// ---- realtime stream (SSE, port 81) ----
static WiFiServer sse(81);
static const int SSE_MAX = 4;
static WiFiClient sseCl[SSE_MAX];
static uint32_t sseOk[SSE_MAX];
static LiveFn liveFn;
static FrameFn frameFn;
static volatile int sseCount = 0;
static void sseTask(void *) {
  uint32_t lastSend = 0, lastFrames = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(5));
    if (!srvStarted) continue;
    WiFiClient c = sse.available();
    if (c) {
      // read the request head (GET /live ...) then answer with the stream headers
      uint32_t t0 = millis(); String head;
      while (c.connected() && millis() - t0 < 300 && head.indexOf("\r\n\r\n") < 0) { while (c.available()) head += (char)c.read(); delay(1); }
      int slot = -1;
      for (int i = 0; i < SSE_MAX; i++) if (!sseCl[i] || !sseCl[i].connected()) { slot = i; break; }
      if (slot < 0) { c.stop(); }
      else {
        c.setNoDelay(true);
        c.print("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                "Access-Control-Allow-Origin: *\r\nConnection: keep-alive\r\n\r\nretry: 1000\n\n");
        sseCl[slot] = c;
        sseOk[slot] = millis();
      }
    }
    int n = 0;
    for (int i = 0; i < SSE_MAX; i++) if (sseCl[i] && sseCl[i].connected()) n++;
    sseCount = n;
    if (!n || !liveFn) continue;
    uint32_t now = millis(), fr = frameFn ? frameFn() : 0;
    // a new controller frame (at most every 30 ms), else 10 Hz for GPS / drag timer
    if (!((fr != lastFrames && now - lastSend >= 30) || now - lastSend >= 100)) continue;
    lastFrames = fr; lastSend = now;
    String msg = "data: " + liveFn() + "\n\n";
    for (int i = 0; i < SSE_MAX; i++) {
      if (!sseCl[i] || !sseCl[i].connected()) continue;
      // never wait for a slow or sleeping computer: it would freeze the live values of every other page
      int r = ::send(sseCl[i].fd(), msg.c_str(), msg.length(), MSG_DONTWAIT);
      if (r == (int)msg.length()) sseOk[i] = now;
      else if (r > 0 || now - sseOk[i] > 5000 || (errno != EAGAIN && errno != EWOULDBLOCK)) sseCl[i].stop();
    }
  }
}
void setLive(LiveFn live, FrameFn frames) { liveFn = live; frameFn = frames; }
int liveClients() { return sseCount; }

#include "web_page.h"  // gzip of assets/web/index.html (tools/embed_web.py)

static void listDir(fs::FS &F, const char *dir, String &out) {
  File d = F.open(dir);
  if (!d) return;
  for (File e = d.openNextFile(); e; e = d.openNextFile()) {
    String n = String(dir) + (strcmp(dir, "/") ? "/" : "") + e.name();
    if (e.isDirectory()) { listDir(F, n.c_str(), out); continue; }
    if (out.length() > 1) out += ",";
    out += "{\"n\":\"" + n + "\",\"s\":" + String((unsigned)e.size()) + "}";
  }
}

static void sendPage() {
  srv.sendHeader("Content-Encoding", "gzip");
  srv.sendHeader("Cache-Control", "no-cache");
  srv.send_P(200, "text/html", (const char *)WEB_PAGE_GZ, sizeof WEB_PAGE_GZ);
}
static void apiRoute() {
  int code = 200;
  String out = apiFn(srv.uri(), [](const char *k) { return srv.arg(k); }, code);
  srv.send(code, "application/json", out);
}
void addStream(const char *path, const char *type, const char *fileName,
               void (*fill)(const std::function<void(const char *, size_t)> &out)) {
  srv.on(path, [type, fileName, fill] {
    srv.sendHeader("Content-Disposition", String("attachment; filename=\"") + fileName + "\"");
    srv.setContentLength(CONTENT_LENGTH_UNKNOWN);
    srv.send(200, type, "");
    fill([](const char *d, size_t n) { srv.sendContent(d, n); });
    srv.sendContent("");
  });
}
void begin(ApiFn api, TimeFn time) {
  apiFn = api;
  setTime = time;
  srv.on("/", sendPage);
  srv.onNotFound([] {
    if (srv.uri().startsWith("/api/")) { apiRoute(); return; }
    // a phone's "is there internet?" check (captive.apple.com, connectivitycheck.gstatic.com,
    // msftconnecttest.com ...) or any other site: send it to the dashboard -> sign-in popup
    String h = srv.hostHeader();
    int c = h.indexOf(':');
    if (c >= 0) h = h.substring(0, c);
    IPAddress me = srv.client().localIP();
    bool mine = !h.length() || h == me.toString() || h == WiFi.softAPIP().toString() || h == WiFi.localIP().toString() ||
                h.equalsIgnoreCase(String(net::host()) + ".local");
    if (!mine) {
      srv.sendHeader("Location", "http://" + me.toString() + "/", true);
      srv.sendHeader("Cache-Control", "no-cache");
      srv.send(302, "text/plain", "");
      return;
    }
    sendPage();
  });
  srv.on("/api/time", [] {
    if (setTime) setTime(strtoull(srv.arg("t").c_str(), nullptr, 10), srv.arg("tz").toInt());
    srv.send(200, "text/plain", "ok");
  });
  srv.on("/api/files", [] {
    String out = "[";
    listDir(logger::fs(), "/", out);
    srv.send(200, "application/json", out + "]");
  });
  srv.on("/dl", [] {
    String n = srv.arg("f");
    File f = logger::fs().open(n, FILE_READ);
    if (!f || n.indexOf("..") >= 0) { srv.send(404, "text/plain", "not found"); return; }
    String base = n.substring(n.lastIndexOf('/') + 1);
    srv.sendHeader("Content-Disposition", "attachment; filename=\"" + base + "\"");
    srv.streamFile(f, base.endsWith(".csv") ? "text/csv" : "application/octet-stream");
    f.close();
  });
  srv.on("/del", [] {
    String n = srv.arg("f");
    bool ok = n.indexOf("..") < 0 && logger::fs().remove(n);
    srv.send(ok ? 200 : 404, "text/plain", ok ? "deleted" : "not found");
  });
  srv.on(
      "/update", HTTP_POST,
      [] {
        const char *st = "<meta name=viewport content='width=device-width'><body style='background:#05070A;color:#E8EDF2;font-family:sans-serif;padding:20px'>";
        if (uploadErr.length()) {
          srv.send(200, "text/html; charset=utf-8", String(st) + "<h2 style='color:#FF3B30'>" + String(i18n::lang ? "Update refused" : "ไม่ได้อัปเดต") + "</h2><p>" + uploadErr + "</p><a href='/' style='color:#4FC3FF'>Back</a>");
          return;
        }
        bool ok = !Update.hasError();
        srv.send(200, "text/html", String(st) + (ok ? "<h2>Update OK - restarting</h2><p>Reconnect in 20 s.</p>" : "<h2 style='color:#FF3B30'>Update FAILED</h2><a href='/' style='color:#4FC3FF'>Back</a>"));
        if (ok) { ota::markPending(); delay(800); ESP.restart(); }
      },
      [] {
        HTTPUpload &u = srv.upload();
        if (u.status == UPLOAD_FILE_START) {
          const char *why = ota::uploadBlocked();
          uploadErr = why ? i18n::tr(why) : "";
          ota::fileBegin();
          if (!why) Update.begin(UPDATE_SIZE_UNKNOWN);
        } else if (uploadErr.length()) return;
        else if (u.status == UPLOAD_FILE_WRITE) {
          const char *why = ota::fileCheck(u.buf, u.currentSize);
          if (why) { uploadErr = i18n::tr(why); Update.abort(); return; }
          Update.write(u.buf, u.currentSize);
        }
        else if (u.status == UPLOAD_FILE_END) Update.end(true);
        else if (u.status == UPLOAD_FILE_ABORTED) Update.abort();
      });
}
// Hotspot on/off. The internet Wi-Fi (net.cpp) runs at the same time; the
// web page is then also reachable from the home network.
void enable(bool en) {
  if (net::isDisabled()) return;  // safe mode: no network stack this start
  if (en == on && srvStarted) return;
  on = en;
  net::hotspot(en);  // net.cpp keeps hotspot + internet Wi-Fi working together
  strlcpy(ssidBuf, net::apSsid(), sizeof ssidBuf);
  if (!srvStarted) {
    srv.begin();
    sse.begin();
    xTaskCreatePinnedToCore(sseTask, "sse", 6144, nullptr, 2, nullptr, 1);
    srvStarted = true;
  }
}
void loop() {
  if (!srvStarted) return;
#ifdef VOTOL_CAPTIVE
  bool ap = on && net::hotspotOn();
  if (ap && !dnsOn) {
    dns.setErrorReplyCode(DNSReplyCode::NoError);
    dnsOn = dns.start(53, "*", WiFi.softAPIP());
  } else if (!ap && dnsOn) {
    dns.stop();
    dnsOn = false;
  }
  if (dnsOn) dns.processNextRequest();
#endif
  srv.poll();
}
const char *ssid() { return on ? ssidBuf : "off"; }
}  // namespace web
