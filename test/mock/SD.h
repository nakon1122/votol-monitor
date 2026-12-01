#pragma once
#include "FS.h"
#include "SPI.h"
#define CARD_NONE 0
struct SDFS : fs::FS { bool begin(int, SPIClass &, int) { return false; } int cardType() { return CARD_NONE; } };
extern SDFS SD;
