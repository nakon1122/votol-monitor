#pragma once
struct Preferences { void begin(const char *, bool) {} void end() {} uint8_t getUChar(const char *, uint8_t d) { return d; } void putUChar(const char *, uint8_t) {} };
