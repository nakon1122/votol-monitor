// CAN listener for the Waveshare ESP32-S3-RS485-CAN board (VOTOL CAN edition, step 1):
// listens on the bus (never sends unless "ACK" is switched on), finds the bit rate by itself,
// keeps every frame in PSRAM and a table of the ids for the web page.
#pragma once
#include <Arduino.h>
#include <functional>
#include "votol_proto.h"
namespace canspy {
typedef void (*LiveFn)(const votol::Live &d, uint32_t ms);
void begin(LiveFn live);      // live = called with every live-data answer of the controller
String json();                 // status + id table (web page, /api/can)
String brief();                // small status for /api/live
void clear();
void mark(const char *text);   // marker line in the capture ("throttle", "PC read" ...)
void setRate(int kbps);        // 0 = automatic search
void setAck(bool on);          // false = listen only (when not asking for live data)
void setPoll(bool on);         // ask the controller for live data (default on)
bool alive();                  // a live-data answer came in the last 1.5 s
float hz();                    // answers per second
int rateKbps();                // bit rate in use, 0 = not found yet
// the capture as CSV, oldest first, handed out in pieces
void csv(const std::function<void(const char *, size_t)> &out);
}  // namespace canspy
