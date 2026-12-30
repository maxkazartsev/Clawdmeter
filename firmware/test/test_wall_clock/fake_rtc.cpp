// In a file of its own, over wall_clock.cpp's weak defaults.
#include "fake_rtc.h"
#include "../../src/hal/rtc_hal.h"
#include "../../src/wifi_source.h"
#include <Arduino.h>

long     fake_rtc = 0, fake_network = 0;
uint32_t fake_rtc_ms = 0, fake_network_ms = 0;
int      fake_rtc_reads = 0, fake_rtc_writes = 0;

long rtc_hal_read(void) {
    fake_rtc_reads++;
    return fake_rtc ? fake_rtc + (long)((millis() - fake_rtc_ms) / 1000) : 0;
}

void rtc_hal_write(long local_epoch) {
    fake_rtc_writes++;
    fake_rtc = local_epoch;
    fake_rtc_ms = millis();
}

long wifi_source_clock(void) {
    return fake_network ? fake_network + (long)((millis() - fake_network_ms) / 1000) : 0;
}
