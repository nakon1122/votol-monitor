// Virtual-time Arduino/FreeRTOS stand-in for test/link_test.cpp (runs the real task of src/link.cpp on the PC).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
struct Stop {};
struct Sim { double t = 0, end = 0; std::function<void()> tick; void run(double ms) { t += ms; if (tick) tick(); if (t > end) throw Stop(); } };
extern Sim sim;
inline uint32_t millis() { sim.run(0.02); return (uint32_t)sim.t; }
inline void delay(uint32_t ms) { sim.run(ms); }
#define pdMS_TO_TICKS(x) (x)
#define vTaskDelay(x) sim.run(x)
#define pdTRUE 1
#define portMAX_DELAY 0xffffffff
typedef int QueueHandle_t; typedef int UBaseType_t;
inline int xQueueCreate(int, size_t) { return 1; }
extern std::function<void(const void *)> onQueue;
inline int xQueueSend(int, const void *p, int) { onQueue(p); return pdTRUE; }
inline int xQueueReceive(int, void *, uint32_t) { return 0; }
inline void xTaskCreatePinnedToCore(void (*)(void *), const char *, int, void *, int, void *, int) {}
#define SERIAL_8N1 0
#define INPUT 0
inline void pinMode(int, int) {}
struct String : std::string { using std::string::string; String() {} String(const char *s) : std::string(s) {} String(const std::string &s) : std::string(s) {} String &operator+=(const char *s) { append(s); return *this; } String &operator+=(char c) { push_back(c); return *this; } String &operator+=(unsigned v) { append(std::to_string(v)); return *this; } };
struct HardwareSerial {
  uint32_t baud = 0; int rx = -1, tx = -1;
  std::deque<std::pair<double, uint8_t>> in;                       // (arrives at, byte)
  std::function<void(const uint8_t *, size_t, uint32_t, int)> out;  // data, n, baud, tx pin
  void setRxBufferSize(int) {}
  void begin(uint32_t b, int, int r, int t) { baud = b; rx = r; tx = t; in.clear(); }
  void end() { in.clear(); }
  void updateBaudRate(uint32_t b) { baud = b; }
  size_t write(const uint8_t *d, size_t n) { if (out) out(d, n, baud, tx); sim.run(n * 10000.0 / baud); return n; }
  void flush() {}
  int available() { sim.run(0.005); int k = 0; for (auto &x : in) { if (x.first > sim.t) break; k++; } return k; }
  int read() { int b = in.front().second; in.pop_front(); return b; }
};
extern HardwareSerial Serial2;
