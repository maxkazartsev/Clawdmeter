// The host's clock as the board's RTC; SIM_RTC=<local epoch> fixes the time it
// starts at, 0 plays an RTC that lost it.
#include "../../hal/rtc_hal.h"
#include "../../sleep_model.h"
#include <stdlib.h>

long rtc_hal_read(void) {
    const char* fixed = getenv("SIM_RTC");
    if (fixed) return atol(fixed);
    const time_t t = time(nullptr);
    struct tm c;
    localtime_r(&t, &c);
    return sleep_civil_epoch(c.tm_year + 1900, c.tm_mon + 1, c.tm_mday, c.tm_hour, c.tm_min, c.tm_sec);
}

void rtc_hal_write(long) {}
