#include "wall_clock.h"
#include "wifi_source.h"
#include "hal/rtc_hal.h"
#include <Arduino.h>

__attribute__((weak)) long rtc_hal_read(void) { return 0; }
__attribute__((weak)) void rtc_hal_write(long) {}

#define NETWORK_LOOK_MS 10000UL
#define RTC_CHECK_MS    (60UL * 60UL * 1000UL)
#define APP_KNOWS_MS    (10UL * 60UL * 1000UL)   // the app's time stands this long after it last sent it

static long     base_epoch = 0;   // 0 = unknown
static uint32_t base_ms = 0;
static int      format = 24;
static bool     app_told = false;
static uint32_t app_told_ms = 0;
static uint32_t looked_ms = 0;
static bool     rtc_checked = false;   // against the app's or the network's time, since boot
static uint32_t rtc_checked_ms = 0;

long wall_clock_now(void) {
    return base_epoch ? base_epoch + (long)((millis() - base_ms) / 1000) : 0;
}

int wall_clock_format(void) { return format; }

static bool agrees(long a, long b) { return a - b > -2 && a - b < 2; }

static void set(long local_epoch, const char* from) {
    const bool right = base_epoch && agrees(local_epoch, wall_clock_now());
    if (!right) {
        base_epoch = local_epoch;
        base_ms = millis();
        Serial.printf("Clock: set from %s\n", from);
    }
    // The RTC runs on a crystal of its own and drifts by itself, so it is
    // compared on its own schedule, however right the time above is.
    if (right && rtc_checked && millis() - rtc_checked_ms < RTC_CHECK_MS) return;
    rtc_checked = true;
    rtc_checked_ms = millis();
    if (!agrees(local_epoch, rtc_hal_read())) rtc_hal_write(local_epoch);
}

void wall_clock_init(void) {
    base_epoch = rtc_hal_read();
    base_ms = millis();
    Serial.println(base_epoch ? "Clock: the RTC has the time" : "Clock: no time yet");
}

void wall_clock_from_app(long local_epoch, int fmt) {
    if (local_epoch <= 0) return;
    app_told = true;
    app_told_ms = millis();
    format = fmt == 12 ? 12 : 24;
    set(local_epoch, "the app");
}

void wall_clock_tick(void) {
    const uint32_t now = millis();
    // Move the base along, so millis() wrapping never reaches it.
    if (base_epoch && now - base_ms >= 86400000UL) {
        base_ms += 86400000UL;
        base_epoch += 86400L;
    }
    if (app_told && now - app_told_ms >= APP_KNOWS_MS) app_told = false;
    if (now - looked_ms < NETWORK_LOOK_MS) return;
    looked_ms = now;
    const long net = app_told ? 0 : wifi_source_clock();
    if (net > 0) set(net, "the network");
}
