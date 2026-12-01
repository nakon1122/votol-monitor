// CAN listener for the Waveshare ESP32-S3-RS485-CAN board (VOTOL CAN edition, step 1):
// listens on the bus (never sends unless "ACK" is switched on), finds the bit rate by itself,
// keeps every frame in PSRAM and a table of the ids for the web page.
#pragma once
#include <Arduino.h>
#include <functional>
namespace canspy {
void begin();
String json();                 // status + id table (web page, /api/can)
String brief();                // small status for /api/live
void clear();
void mark(const char *text);   // marker line in the capture ("throttle", "PC read" ...)
void setRate(int kbps);        // 0 = automatic search
void setAck(bool on);          // false = listen only (default)
// the capture as CSV, oldest first, handed out in pieces
void csv(const std::function<void(const char *, size_t)> &out);
}  // namespace canspy
