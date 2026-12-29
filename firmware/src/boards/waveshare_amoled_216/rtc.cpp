// PCF85063 on the shared I2C bus, kept running by the AXP2101 while there is
// any power. It holds local wall-clock time (hal/rtc_hal.h).
#include "../../hal/rtc_hal.h"
#include "../../sleep_model.h"
#include <Arduino.h>
#include <Wire.h>
#include <RtcDrv.hpp>

static SensorPCF85063 rtc;

static bool ready(void) {
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        ok = rtc.begin(Wire);   // no pins: board_init() started the bus
        if (!ok) Serial.println("PCF85063 init failed");
    }
    return ok;
}

long rtc_hal_read(void) {
    // The oscillator-stop flag means it lost power since it was last set.
    if (!ready() || !rtc.isClockIntegrityGuaranteed()) return 0;
    RTC_DateTime t = rtc.getDateTime();
    if (t.getYear() < 2025 || t.getMonth() < 1 || t.getMonth() > 12 || t.getDay() < 1) return 0;
    return sleep_civil_epoch(t.getYear(), t.getMonth(), t.getDay(), t.getHour(), t.getMinute(), t.getSecond());
}

void rtc_hal_write(long local_epoch) {
    if (!ready()) return;
    const time_t t = (time_t)local_epoch;
    struct tm c;
    gmtime_r(&t, &c);
    rtc.setDateTime(RTC_DateTime(c.tm_year + 1900, c.tm_mon + 1, c.tm_mday, c.tm_hour, c.tm_min, c.tm_sec));
}
