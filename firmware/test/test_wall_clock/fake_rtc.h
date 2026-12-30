#pragma once
#include <stdint.h>

// A battery-backed clock that runs with the test's own, and can drift.
extern long     fake_rtc;            // what it says at fake_rtc_ms, 0 = it lost the time
extern uint32_t fake_rtc_ms;
extern int      fake_rtc_reads, fake_rtc_writes;
extern long     fake_network;        // wifi_source_clock() at fake_network_ms, 0 = unknown
extern uint32_t fake_network_ms;
