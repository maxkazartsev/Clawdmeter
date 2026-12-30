#pragma once
#include <stdint.h>

// The local wall-clock time, for the sleep screen: from the board's RTC at
// boot (hal/rtc_hal.h), then from whoever knows better, the app (`t` / `lt`)
// or, while it says nothing, the network (wifi_source_clock). What they say is
// written back to the RTC, and compared with it every hour, so the right time
// survives a restart without either.
// The meters' title clock is the app's own setting and doesn't read this.

void wall_clock_init(void);                        // after board_init()
void wall_clock_tick(void);                        // loop()
void wall_clock_from_app(long local_epoch, int fmt);   // fmt: 12 or 24
long wall_clock_now(void);                         // local epoch, 0 = unknown
int  wall_clock_format(void);
