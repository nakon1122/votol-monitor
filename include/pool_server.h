// Computers open spare connections that send nothing yet. The stock server handles one connection
// at a time and waits up to 5 s for each of those, so the page hung for seconds (v1.9.9): waiting
// connections are parked here and only one that has sent a request is handed to the server.
#pragma once
class PoolServer : public WebServer {
 public:
  explicit PoolServer(int port) : WebServer(port) {}
  void poll() {
    uint32_t now = millis();
    if (_currentStatus != HC_NONE && !(_currentStatus == HC_WAIT_READ && _currentClient.available())) {
      put(_currentClient, _currentStatus == HC_WAIT_CLOSE);
      _currentClient = Client(); _currentStatus = HC_NONE;
    }
    if (_currentStatus == HC_NONE) {
      for (int k = 0; k < N; k++) { Client c = _server.available(); if (!c) break; put(c, false); }
      for (int i = 0; i < N; i++) {
        Slot &s = sl[(turn + i) % N];
        if (!s.used) continue;
        if (!s.closing && s.c.available()) {      // a request is here: serve it now
          _currentClient = s.c; _currentStatus = HC_WAIT_READ; _statusChange = now;
          s.c = Client(); s.used = false;
          turn = (turn + i + 1) % N;
          break;
        }
        if (!s.c.connected() || now - s.t > (s.closing ? 2000UL : 15000UL)) { s.c.stop(); s.c = Client(); s.used = false; }
      }
      if (_currentStatus == HC_NONE) return;
    }
    handleClient();
  }
 private:
  typedef decltype(_currentClient) Client;
  static const int N = 6;
  struct Slot { Client c; uint32_t t = 0; bool used = false, closing = false; };
  Slot sl[N];
  int turn = 0;
  void put(Client &c, bool closing) {
    int at = -1;
    for (int i = 0; i < N && at < 0; i++) if (!sl[i].used) at = i;
    for (int i = 0; i < N && at < 0; i++) if (sl[i].closing) at = i;
    if (at < 0) { at = 0; for (int i = 1; i < N; i++) if (sl[i].t < sl[at].t) at = i; }   // full: the oldest idle one goes
    if (sl[at].used) sl[at].c.stop();
    sl[at].c = c; sl[at].t = millis(); sl[at].used = true; sl[at].closing = closing;
  }
};
