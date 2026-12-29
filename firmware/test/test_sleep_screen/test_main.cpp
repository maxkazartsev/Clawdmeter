// The sleep screen's pure rules: the breath, the "z z Z", the clock's text, the
// burn-in shift and the motion detector.
//   pio test -d firmware -e native -f test_sleep_screen
#include <unity.h>
#include <stdlib.h>
#include <string.h>
#include "sleep_model.h"

void setUp(void) {}
void tearDown(void) {}

static void test_breath_is_slow_and_smooth(void) {
    int lo = 1000, hi = 0, last = sleep_breath_permille(0);
    for (uint32_t t = 0; t <= 3 * SLEEP_BREATH_MS; t += 60) {
        const int b = sleep_breath_permille(t);
        if (b < lo) lo = b;
        if (b > hi) hi = b;
        TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(60, abs(b - last), "a jump between two frames");
        last = b;
    }
    TEST_ASSERT_LESS_THAN(10, lo);
    TEST_ASSERT_GREATER_THAN(990, hi);
}

static void test_zs_come_in_turn_and_leave_together(void) {
    TEST_ASSERT_EQUAL(0, sleep_z(1, 900).opa);         // one at a time
    TEST_ASSERT_GREATER_THAN(200, sleep_z(0, 900).opa);
    TEST_ASSERT_EQUAL(0, sleep_z(2, 1900).opa);
    for (int i = 0; i < SLEEP_Z_COUNT; i++) {
        TEST_ASSERT_EQUAL_MESSAGE(255, sleep_z(i, 4000).opa, "all three are up");
        TEST_ASSERT_EQUAL_MESSAGE(0, sleep_z(i, SLEEP_Z_MS - 1).opa, "gone before the next round");
        int last = 0;
        for (uint32_t t = 0; t < SLEEP_Z_MS; t += 60) {
            const SleepZ z = sleep_z(i, t);
            TEST_ASSERT_TRUE(z.rise >= 0 && z.rise <= 1000);
            if (z.opa) { TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(last, z.rise, "only ever up"); last = z.rise; }
        }
    }
}

static void test_civil_epoch(void) {
    TEST_ASSERT_EQUAL(0, sleep_civil_epoch(1970, 1, 1, 0, 0, 0));
    TEST_ASSERT_EQUAL(951782400L, sleep_civil_epoch(2000, 2, 29, 0, 0, 0));
    TEST_ASSERT_EQUAL(1798501260L, sleep_civil_epoch(2026, 12, 28, 23, 41, 0));
    for (long t = 1735689600L; t < 1900000000L; t += 86400L * 13 + 4321) {   // the inverse of gmtime
        const time_t tt = (time_t)t;
        struct tm c;
        gmtime_r(&tt, &c);
        TEST_ASSERT_EQUAL(t, sleep_civil_epoch(c.tm_year + 1900, c.tm_mon + 1, c.tm_mday, c.tm_hour, c.tm_min, c.tm_sec));
    }
}

static void expect_text(int hour, int minute, int fmt, const char* time, const char* date) {
    SleepClockText t;
    sleep_clock_text(sleep_civil_epoch(2026, 12, 28, hour, minute, 30), fmt, &t);
    TEST_ASSERT_EQUAL_STRING(time, t.time);
    TEST_ASSERT_EQUAL_STRING(date, t.date);
}

static void test_clock_text(void) {
    expect_text(23, 41, 24, "23:41", "Mon, Dec 28");
    expect_text(0, 5, 24, "00:05", "Mon, Dec 28");
    expect_text(0, 5, 12, "12:05", "Mon, Dec 28, AM");
    expect_text(12, 0, 12, "12:00", "Mon, Dec 28, PM");
    expect_text(23, 41, 12, "11:41", "Mon, Dec 28, PM");
}

static void test_unknown_time_is_blank(void) {
    SleepClockText t;
    sleep_clock_text(0, 24, &t);
    TEST_ASSERT_EQUAL_STRING("", t.time);
    TEST_ASSERT_EQUAL_STRING("", t.date);
}

static void test_shift_moves_every_minute_by_one_step(void) {
    int px, py;
    sleep_shift(0, &px, &py);
    bool seen_x[5] = {}, seen_y[5] = {};
    for (uint32_t m = 1; m <= 200; m++) {
        int x, y;
        sleep_shift(m, &x, &y);
        TEST_ASSERT_TRUE(abs(x) <= 2 && abs(y) <= 2);
        TEST_ASSERT_TRUE(abs(x - px) <= 1 && abs(y - py) <= 1);
        TEST_ASSERT_TRUE_MESSAGE(x != px || y != py, "stood still");
        seen_x[x + 2] = seen_y[y + 2] = true;
        px = x; py = y;
    }
    for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE(seen_x[i] && seen_y[i]);
}

static void test_motion(void) {
    MotionDetector m = {};
    // At rest at an angle, with the sensor's noise.
    for (int i = 0; i < 600; i++) {
        const float n = (i % 3 - 1) * 0.01f;
        TEST_ASSERT_FALSE(motion_detect(&m, 0.5f + n, 0.1f - n, 0.86f + n));
    }
    // Turned by some ten degrees: moved; left there: still again.
    TEST_ASSERT_TRUE(motion_detect(&m, 0.65f, 0.1f, 0.75f));
    bool still = false;
    for (int i = 0; i < 50; i++) still = !motion_detect(&m, 0.65f, 0.1f, 0.75f);
    TEST_ASSERT_TRUE(still);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_breath_is_slow_and_smooth);
    RUN_TEST(test_zs_come_in_turn_and_leave_together);
    RUN_TEST(test_civil_epoch);
    RUN_TEST(test_clock_text);
    RUN_TEST(test_unknown_time_is_blank);
    RUN_TEST(test_shift_moves_every_minute_by_one_step);
    RUN_TEST(test_motion);
    return UNITY_END();
}
