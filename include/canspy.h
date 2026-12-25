// CAN listener for the Waveshare ESP32-S3-RS485-CAN board (VOTOL CAN edition, step 1):
// finds the bit rate by listening, then acknowledges, shows what the controller broadcasts, reads its
// parameters and - only with the calibration values from that read - asks for its fault codes,
// keeps every frame in PSRAM and a table of the ids for the web page.
#pragma once
#include <Arduino.h>
#include <functional>
#include "votol_proto.h"
namespace canspy {
typedef void (*LiveFn)(const votol::Live &d, uint32_t ms);
typedef void (*ParamsFn)(const votol::ParamImage &img, bool ok);
void begin(LiveFn live, ParamsFn params);  // live = every set of live values, params = parameter read finished
void requestRead();            // read the parameters again
bool faultsKnown();            // fault codes are being read (else only the broadcast values)
String json();                 // status + id table (web page, /api/can)
String brief();                // small status for /api/live
void clear();
void mark(const char *text);   // marker line in the capture ("throttle", "PC read" ...)
void setRate(int kbps);        // 0 = automatic search
void setAck(bool on);          // false = listen only (when not asking for live data)
void setPoll(bool on);         // may send at all: parameter read + fault codes (default on)
bool alive();                  // live values came in the last 1.5 s
float hz();                    // answers per second
int rateKbps();                // bit rate in use, 0 = not found yet
// the capture as CSV, oldest first, handed out in pieces
void csv(const std::function<void(const char *, size_t)> &out);
}  // namespace canspy
