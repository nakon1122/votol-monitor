// CAN driver stand-in for test/canspy_test.cpp
#pragma once
#include "../Arduino.h"
typedef int gpio_num_t; typedef int esp_err_t;
#define ESP_OK 0
enum twai_mode_t { TWAI_MODE_NORMAL, TWAI_MODE_NO_ACK, TWAI_MODE_LISTEN_ONLY };
enum { TWAI_STATE_STOPPED, TWAI_STATE_RUNNING, TWAI_STATE_BUS_OFF, TWAI_STATE_RECOVERING };
struct twai_message_t { uint32_t extd = 0, rtr = 0; uint32_t identifier = 0; uint8_t data_length_code = 0; uint8_t data[8] = {0}; };
struct twai_general_config_t { twai_mode_t mode; int rx_queue_len, tx_queue_len; };
struct twai_timing_config_t { int kbps; };
struct twai_filter_config_t { int x; };
struct twai_status_info_t { int state; uint32_t msgs_to_tx, msgs_to_rx, tx_error_counter, rx_error_counter, tx_failed_count, rx_missed_count, rx_overrun_count, arb_lost_count, bus_error_count; };
#define TWAI_GENERAL_CONFIG_DEFAULT(tx, rx, m) twai_general_config_t{m, 5, 5}
#define TWAI_TIMING_CONFIG_125KBITS() twai_timing_config_t{125}
#define TWAI_TIMING_CONFIG_250KBITS() twai_timing_config_t{250}
#define TWAI_TIMING_CONFIG_500KBITS() twai_timing_config_t{500}
#define TWAI_TIMING_CONFIG_1MBITS() twai_timing_config_t{1000}
#define TWAI_FILTER_CONFIG_ACCEPT_ALL() twai_filter_config_t{0}
struct Can {
  int rate = 0, qlen = 5; bool normal = false; uint32_t err = 0, txErr = 0, lost = 0;
  std::deque<twai_message_t> q;
  std::function<void(const twai_message_t &)> sent;
};
extern Can can;
inline int twai_stop() { return 0; }
inline int twai_driver_uninstall() { return 0; }
inline int twai_driver_install(twai_general_config_t *g, twai_timing_config_t *t, twai_filter_config_t *) { can.rate = t->kbps; can.normal = g->mode == TWAI_MODE_NORMAL; can.qlen = g->rx_queue_len; can.q.clear(); can.err = can.txErr = 0; return 0; }
inline int twai_start() { return 0; }
inline int twai_initiate_recovery() { return 0; }
inline int twai_receive(twai_message_t *m, uint32_t ms) { double e = sim.t + ms; while (can.q.empty()) { if (sim.t >= e) return 1; sim.run(0.5); } *m = can.q.front(); can.q.pop_front(); sim.run(0.05); return 0; }
inline int twai_transmit(twai_message_t *m, uint32_t) { if (can.sent) can.sent(*m); sim.run(0.5); return 0; }
inline int twai_get_status_info(twai_status_info_t *s) { *s = {TWAI_STATE_RUNNING, 0, 0, can.txErr, 0, 0, 0, 0, 0, can.err}; return 0; }
