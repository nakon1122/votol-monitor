// Board wiring for the ESP32-3248S035 ("CYD 3.5", ST7796 + XPT2046).
#pragma once
#define VOTOL_FW "1.9.8"
// Smart BMS over Bluetooth is left out of the builds since 1.9.1 (the radio sharing made
// Wi-Fi unstable); the code stays in the project (bms*.h/.cpp, ui_bms.inc) for later.
#define VOTOL_NO_BMS 1

#if defined(VOTOL_P4C5)
// ---- KSDIY ESP32-P4C5 4.3" MIPI board (ST7102 480x800 + ST7123 touch, C5 Wi-Fi, ML307C 4G) ----
// 2x10 header (looking at the board, header at the top):
//   top row:    DAC  GND  IO50 IO48 IO46 IO45 IO27 IO29 GND  RS485-B
//   bottom row: 5V   3V3  IO49 IO47 GND  IO26 IO28 IO30 GND  RS485-A
// VOTOL TX -> IO48, VOTOL RX <- IO47 (+ GPS RX), GND; GPS TX -> IO46, GPS VCC 3V3
// RS485 edition: an external auto-direction module on IO48/IO47 (the on-board RS485-A/B
// transceiver's GPIOs are not known yet)
#define VOTOL_BOARD "p4c5"
#define VOTOL_RX_PIN 48
#define VOTOL_TX_PIN 47
#define GPS_RX_PIN 46
#define GPS_TX_PIN -1
#define HAS_SD 2  // TF card on SDMMC slot 0 (IO_MUX pins)
#define SDMMC_CLK 43
#define SDMMC_CMD 44
#define SDMMC_D0 39
#define SDMMC_D1 40
#define SDMMC_D2 41
#define SDMMC_D3 42
#elif defined(VOTOL_S340)
// ---- ESP32-S3 4.0" 480x320 IPS (LCDwiki ES3C40P: ST7796 SPI + FT6336 touch) ----
// VOTOL programming plug -> the 4-pin "UART" connector on the back (3.3 V logic):
//   VOTOL TX -> RXD (GPIO44)   VOTOL RX <- TXD (GPIO43)   GND - GND
//   (USB-C is the board's own USB port, so the UART connector is free for VOTOL)
// Optional GPS on the IO connector: GPS TX -> IO2, GPS RX <- TXD (same wire as VOTOL RX)
#define VOTOL_BOARD "s340"
#define VOTOL_RX_PIN 44
#define VOTOL_TX_PIN 43
#define GPS_RX_PIN 2
#define GPS_TX_PIN -1
#define HAS_SD 2  // microSD on SDMMC 4-bit
#define SDMMC_CLK 38
#define SDMMC_CMD 40
#define SDMMC_D0 39
#define SDMMC_D1 41
#define SDMMC_D2 48
#define SDMMC_D3 47
#elif defined(VOTOL_WSCAN) && defined(VOTOL_S3CAN)
// ---- ESP32-S3 DevKitC-1 N16R8 + CAN transceiver module (TJA1050 at 5 V, or SN65HVD230 at 3.3 V) ----
// Same CAN firmware as the Waveshare board (VOTOL_WSCAN code), own board key.
//   module TX/CTX <- GPIO15 (direct)
//   module RX/CRX -> GPIO16: TJA1050 (5 V) through 1k in series + 2k to GND; SN65HVD230 direct
//   CANH / CANL -> the controller's two CAN wires; TJA1050 VCC 5V, SN65HVD230 VCC 3V3
// The serial (TTL) link stays on GPIO18/17 like the normal S3 build.
#define VOTOL_BOARD "s3can"
#define VOTOL_HEADLESS 1
#define VOTOL_RX_PIN 18
#define VOTOL_TX_PIN 17
#define RS485_DE_PIN -1
#define CAN_TX_PIN 15
#define CAN_RX_PIN 16
#define GPS_RX_PIN 4       // optional GPS TX -> GPIO4 (GPIO16 is CAN here)
#define GPS_TX_PIN -1
#define HAS_SD 0
#elif defined(VOTOL_WSCAN)
// ---- Waveshare ESP32-S3-RS485-CAN (no screen, isolated CAN + RS485, 7-36 V input, 16 MB, 8 MB PSRAM) ----
// VOTOL EM-260 and up talk CAN: screw terminal CAN H / L -> the controller's two CAN wires.
// Power: VCC/GND terminal 7-36 V (bike 12 V after the key, 1-2 A fuse) OR the USB-C port, never both.
// Step 1 (1.9.6): listens to the bus and records it (canspy.cpp); the UART link stays on the
// unused RS485 port (GPIO17/18, driver held off with GPIO21 low).
#define VOTOL_BOARD "wscan"
#define VOTOL_HEADLESS 1
#define VOTOL_RX_PIN 18
#define VOTOL_TX_PIN 17
#define RS485_DE_PIN 21
#define CAN_TX_PIN 15
#define CAN_RX_PIN 16
#define GPS_RX_PIN 2       // SH1.0 connector GPIO2 (optional GPS)
#define GPS_TX_PIN -1
#define HAS_SD 0
#elif defined(VOTOL_HEADLESS)
// ---- ESP32-S3 DevKitC-1 (no screen, everything on the web page) ----
//   VOTOL TX -> GPIO18   VOTOL RX <- GPIO17   GND - GND
//   GPS TX   -> GPIO16   GPS RX   <- GPIO17 (same wire as VOTOL RX)
#define VOTOL_BOARD "s3"
#define VOTOL_RX_PIN 18
#define VOTOL_TX_PIN 17
#define GPS_RX_PIN 16
#define GPS_TX_PIN -1
#define HAS_SD 0
#else
// ---- ESP32-3248S035 "CYD 3.5" ----
// VOTOL programming plug (UART, 3.3 V logic) -> CYD extension connector.
//   VOTOL TX -> IO35 (input only)   VOTOL RX <- IO22   GND - GND
// Optional GPS: GPS TX -> IO21, GPS RX <- IO22 (same wire as VOTOL RX: the
// firmware sends the u-blox setup on it), 3.3 V + GND.
#define VOTOL_BOARD "cyd35"
#define VOTOL_RX_PIN 35
#define VOTOL_TX_PIN 22
#define GPS_RX_PIN 21
#define GPS_TX_PIN -1
#define HAS_SD 1
// microSD slot on the board (VSPI)
#define SD_CS 5
#define SD_SCK 18
#define SD_MISO 19
#define SD_MOSI 23
#endif

// RS485 edition (VOTOL EM-260 and up: programming port is RS485 at 115200 baud).
// Same wiring pins as above, through a 3.3 V TTL<->RS485 module with automatic
// direction (MAX3485 / SP3485 "auto flow": VCC GND TXD RXD A B, no DE/RE pin):
//   module TXD -> VOTOL_RX_PIN, module RXD <- VOTOL_TX_PIN, VCC 3V3, GND, A/B -> controller A/B.
// Its own update channel (board key + "_485"), so the two editions never install over each other.
#ifdef VOTOL_RS485
#define VOTOL_EDITION " RS485"
#define VOTOL_BOARD_KEY VOTOL_BOARD "_485"
#define VOTOL_LINK_BAUD_IX 1   // 115200
#define VOTOL_WRITE_LOCK 1     // read-only until the EM-260 parameter map is checked
#define VOTOL_WRITE_LOCK_MSG "RS485 edition: writing locked for now"
#define VOTOL_RAW_CAPTURE 1    // keeps the first bytes from the controller for /api/raw
#elif defined(VOTOL_WSCAN)
#define VOTOL_EDITION " CAN"
#define VOTOL_BOARD_KEY VOTOL_BOARD
#define VOTOL_LINK_BAUD_IX 0
#define VOTOL_WRITE_LOCK 1     // parameters over CAN: not yet (read/write map still unknown)
#define VOTOL_WRITE_LOCK_MSG "CAN controller: tuning not supported yet"
#else
#define VOTOL_EDITION ""
#define VOTOL_BOARD_KEY VOTOL_BOARD
#define VOTOL_LINK_BAUD_IX 0   // 9600
#endif

// Web page / CSV download over the board's own Wi-Fi hotspot.
#define AP_PASSWORD "votol1234"
