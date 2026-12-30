// wall_clock.cpp and the battery-backed clock behind it, which keeps the time
// for a restart with no app and no network.
//   pio test -d firmware -e native -f test_wall_clock
#include <unity.h>
#include "../../src/wall_clock.cpp"
#include "fake_rtc.h"

uint32_t   fake_now_ms = 1000;
bool       fake_serial_echo = false;
FakeSerial Serial;

static const long NOON = 1798459200L;

static void run_for(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 1000) {
        fake_now_ms += 1000;
        wall_clock_tick();
    }
}

static void boot(long rtc, long network) {
    fake_rtc = rtc;
    fake_network = network;
    fake_rtc_ms = fake_network_ms = fake_now_ms;
    fake_rtc_reads = fake_rtc_writes = 0;
    base_epoch = 0;
    app_told = rtc_checked = false;
    wall_clock_init();
}

void setUp(void) {}
void tearDown(void) {}

static void test_the_network_sets_both(void) {
    boot(0, NOON);
    TEST_ASSERT_EQUAL_INT32(0, wall_clock_now());
    run_for(20000);
    TEST_ASSERT_INT32_WITHIN(1, NOON + 20, wall_clock_now());
    TEST_ASSERT_INT32_WITHIN(1, NOON + 20, rtc_hal_read());
}

// The time on screen stays right all along; only the RTC wanders off.
static void test_a_drifting_rtc_is_corrected(void) {
    boot(NOON, NOON);
    run_for(60000);
    TEST_ASSERT_EQUAL_INT(0, fake_rtc_writes);
    fake_rtc -= 30;
    run_for(RTC_CHECK_MS + 60000);
    TEST_ASSERT_EQUAL_INT(1, fake_rtc_writes);
    TEST_ASSERT_INT32_WITHIN(1, wall_clock_now(), rtc_hal_read());
}

static void test_the_app_corrects_it_too(void) {
    boot(NOON, 0);
    wall_clock_from_app(NOON, 24);
    fake_rtc += 5;
    fake_now_ms += RTC_CHECK_MS;
    wall_clock_from_app(NOON + RTC_CHECK_MS / 1000, 24);
    TEST_ASSERT_EQUAL_INT(1, fake_rtc_writes);
    TEST_ASSERT_INT32_WITHIN(1, wall_clock_now(), rtc_hal_read());
}

// Each reading is a transaction on the bus the touch controller shares.
static void test_a_right_rtc_is_read_once_an_hour_and_never_written(void) {
    boot(NOON, NOON);
    fake_rtc_reads = 0;
    run_for(5 * RTC_CHECK_MS);
    TEST_ASSERT_INT_WITHIN(1, 5, fake_rtc_reads);
    TEST_ASSERT_EQUAL_INT(0, fake_rtc_writes);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_the_network_sets_both);
    RUN_TEST(test_a_drifting_rtc_is_corrected);
    RUN_TEST(test_the_app_corrects_it_too);
    RUN_TEST(test_a_right_rtc_is_read_once_an_hour_and_never_written);
    return UNITY_END();
}
