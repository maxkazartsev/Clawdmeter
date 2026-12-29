#pragma once

// Optional battery-backed clock. It keeps local wall-clock time, as seconds
// since 1970 as if local time were UTC (the app's `t`). Boards without one use
// the weak defaults in wall_clock.cpp: nothing to read, nothing kept.

long rtc_hal_read(void);              // 0 = no clock, or it lost the time
void rtc_hal_write(long local_epoch);
