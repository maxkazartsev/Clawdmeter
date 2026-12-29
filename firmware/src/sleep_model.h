#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>

// The sleep screen's rules as pure functions: no LVGL, no Arduino, so they run
// in the native tests (test/test_sleep_screen). sleep_screen.cpp draws them.

// ---- Clawd asleep ----

// A slow breath: 0 (out) .. 1000 (in) .. 0, easing at both ends.
#define SLEEP_BREATH_MS 4800
int sleep_breath_permille(uint32_t ms);

// "z z Z": three letters that come one after another, drift up a little and
// fade together before the next round. `opa` is 0..255, `rise` in permille of
// the whole drift.
#define SLEEP_Z_COUNT 3
#define SLEEP_Z_MS    6400
struct SleepZ {
    uint8_t opa;
    int16_t rise;
};
SleepZ sleep_z(int i, uint32_t ms);

// ---- Clock ----

// A local wall-clock moment, in seconds since 1970 as if the local time were
// UTC, the form the app sends as `t`. 0 = unknown everywhere.
long sleep_civil_epoch(int year, int month, int day, int hour, int minute, int second);

struct SleepClockText {
    char time[6];     // "23:41", or "11:41" on a 12-hour clock
    char date[24];    // "Mon, Dec 28", or "Mon, Dec 28, PM" on a 12-hour clock
};
void sleep_clock_text(long local_epoch, int fmt, SleepClockText* out);

// Where the picture sits this minute, in steps of -2..2 on each axis: an AMOLED
// keeps a ghost of what stays put, so it moves a step a minute.
void sleep_shift(uint32_t minute, int* x, int* y);

// ---- Motion ----

// Whether the board is being moved, from accelerometer samples in g. Each is
// compared with a slowly following average, so resting at any angle is still.
struct MotionDetector {
    float x, y, z;
    bool  primed;
    float last;       // how far the last sample was from the average
};
#define MOTION_THRESHOLD_G 0.05f   // picking it up or tilting it by 3 degrees; a QMI8658 at rest stays under 0.003
bool motion_detect(MotionDetector* m, float x, float y, float z);
