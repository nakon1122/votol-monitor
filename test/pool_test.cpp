// Several browser connections at once: idle ones must not hold up a page (v1.9.9)
// g++ -std=c++17 -Iinclude -o pool_test test/pool_test.cpp && ./pool_test
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
static uint32_t T = 0;
static uint32_t millis() { return T; }
struct Conn { int req = 0, served = 0; bool open = true; uint32_t at = 0; };
struct WiFiClient {
  std::shared_ptr<Conn> p;
  int available() { return p ? p->req : 0; }
  bool connected() { return p && p->open; }
  void stop() { if (p) p->open = false; }
  explicit operator bool() { return (bool)p; }
};
struct WiFiServer { std::deque<WiFiClient> q; WiFiClient available() { if (q.empty()) return {}; WiFiClient c = q.front(); q.pop_front(); return c; } };
enum HTTPClientStatus { HC_NONE, HC_WAIT_READ, HC_WAIT_CLOSE };
class WebServer {   // same behaviour as arduino-esp32 WebServer::handleClient()
 public:
  explicit WebServer(int) {}
  WiFiServer &server() { return _server; }
  void handleClient() {
    if (_currentStatus == HC_NONE) { WiFiClient c = _server.available(); if (!c) return; _currentClient = c; _currentStatus = HC_WAIT_READ; _statusChange = millis(); }
    bool keep = false;
    if (_currentClient.connected()) {
      if (_currentStatus == HC_WAIT_READ) {
        if (_currentClient.available()) { _currentClient.p->req--; _currentClient.p->served++; _currentClient.p->at = T; _currentStatus = HC_WAIT_CLOSE; _statusChange = millis(); keep = true; }
        else if (millis() - _statusChange <= 5000) keep = true;
      } else if (millis() - _statusChange <= 2000) keep = true;
    }
    if (!keep) { _currentClient = WiFiClient(); _currentStatus = HC_NONE; }
  }
 protected:
  WiFiServer _server; WiFiClient _currentClient; HTTPClientStatus _currentStatus = HC_NONE; unsigned long _statusChange = 0;
};
#include "pool_server.h"
template <class S, class F> static uint32_t run(S &srv, F step) {
  T = 0;
  std::shared_ptr<Conn> idle1(new Conn), idle2(new Conn), a(new Conn), b(new Conn);
  a->req = b->req = 1;
  for (auto &c : {idle1, idle2, a, b}) { WiFiClient w; w.p = c; srv.server().q.push_back(w); }
  while (T < 30000 && !(a->served && b->served)) { step(srv); T += 5; }
  uint32_t t = T;
  idle1->req = 1;                       // the spare connection is used later: must still work
  uint32_t t1 = T; while (T < t1 + 1000 && !idle1->served) { step(srv); T += 5; }
  printf("both pages served after %u ms, spare connection later: %s\n", t, idle1->served ? "ok" : "lost");
  return idle1->served ? t : 99999;
}
int main() {
  WebServer stock(80); PoolServer pool(80);
  uint32_t s = run(stock, [](WebServer &x) { x.handleClient(); });
  uint32_t p = run(pool, [](PoolServer &x) { x.poll(); });
  bool ok = s > 5000 && p < 50;
  printf(ok ? "pool_test: all passed\n" : "pool_test: FAILED\n");
  return ok ? 0 : 1;
}
