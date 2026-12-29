#include "sleep_model.h"
#include <math.h>
#include <stdio.h>

// Smoothstep of t in 0..1000, as permille.
static int ease(int t) {
    if (t <= 0) return 0;
    if (t >= 1000) return 1000;
    return (int)((int64_t)t * t * (3000 - 2 * t) / 1000000);
}

int sleep_breath_permille(uint32_t ms) {
    // Two fifths in, three fifths out.
    const int t = (int)(ms % SLEEP_BREATH_MS);
    const int in = SLEEP_BREATH_MS * 2 / 5;
    if (t < in) return ease(t * 1000 / in);
    return 1000 - ease((t - in) * 1000 / (SLEEP_BREATH_MS - in));
}

SleepZ sleep_z(int i, uint32_t ms) {
    const int STEP = 1000, IN = 700, OUT = SLEEP_Z_MS - 1700, FADE = 1000;
    const int t = (int)(ms % SLEEP_Z_MS), born = i * STEP;
    SleepZ z = { 0, 0 };
    if (t < born || t >= OUT + FADE) return z;
    int opa = ease((t - born) * 1000 / IN);
    if (t > OUT) opa = 1000 - ease((t - OUT) * 1000 / FADE);
    z.opa = (uint8_t)(opa * 255 / 1000);
    z.rise = (int16_t)((t - born) * 1000 / (OUT + FADE - born));
    return z;
}

long sleep_civil_epoch(int year, int month, int day, int hour, int minute, int second) {
    // Days from 1970-01-01, counting years from March so a leap day comes last.
    const int y = month <= 2 ? year - 1 : year;
    const int era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const long days = era * 146097L + yoe * 365L + yoe / 4 - yoe / 100 + doy - 719468L;
    return days * 86400L + hour * 3600L + minute * 60L + second;
}

void sleep_clock_text(long local_epoch, int fmt, SleepClockText* out) {
    out->time[0] = out->date[0] = '\0';
    if (local_epoch <= 0) return;
    static const char* const DAYS[]   = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char* const MONTHS[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const time_t t = (time_t)local_epoch;
    struct tm c;
    gmtime_r(&t, &c);   // the epoch is local already
    const bool h12 = fmt == 12;
    const int hour = h12 ? (c.tm_hour % 12 ? c.tm_hour % 12 : 12) : c.tm_hour;
    snprintf(out->time, sizeof(out->time), h12 ? "%d:%02d" : "%02d:%02d", hour % 24, c.tm_min % 60);
    snprintf(out->date, sizeof(out->date), "%s, %s %d%s", DAYS[c.tm_wday % 7], MONTHS[c.tm_mon % 12], c.tm_mday,
             !h12 ? "" : c.tm_hour < 12 ? ", AM" : ", PM");
}

void sleep_shift(uint32_t minute, int* x, int* y) {
    // Back and forth on both axes at different rates: every place gets its turn.
    static const int8_t WAVE[8] = { 0, 1, 2, 1, 0, -1, -2, -1 };
    *x = WAVE[minute % 8];
    *y = WAVE[(minute / 8 + 2) % 8];
}

bool motion_detect(MotionDetector* m, float x, float y, float z) {
    if (!m->primed) {
        *m = MotionDetector{ x, y, z, true, 0 };
        return false;
    }
    const float dx = x - m->x, dy = y - m->y, dz = z - m->z;
    m->last = sqrtf(dx * dx + dy * dy + dz * dz);
    m->x += dx * 0.1f;
    m->y += dy * 0.1f;
    m->z += dz * 0.1f;
    return m->last >= MOTION_THRESHOLD_G;
}
