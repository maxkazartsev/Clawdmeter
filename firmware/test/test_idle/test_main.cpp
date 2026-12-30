// idle.cpp's wake-only presses around the sleep screen, on a clock the test owns.
//   pio test -d firmware -e native -f test_idle
#include <unity.h>
#include "../../src/idle.cpp"

uint32_t   fake_now_ms = 1000;
bool       fake_serial_echo = false;
FakeSerial Serial;

static uint8_t panel = 0;
void display_hal_set_brightness(uint8_t level) { panel = level; }
bool power_hal_is_vbus_in(void) { return true; }
bool ota_ui_visible(void) { return false; }

static void run_for(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
        fake_now_ms += 10;
        idle_tick();
    }
}

void setUp(void) {
    fake_now_ms += 1000;
    blank = resting = false;
    idle_init();
}
void tearDown(void) {}

static void test_a_press_while_awake_acts(void) {
    run_for(500);
    TEST_ASSERT_FALSE(idle_consume_wake_press());
}

// sleep_screen_tick() asks for black after idle_tick() has run: a press later
// in that same loop finds the panel still fully lit.
static void test_a_press_in_the_loop_that_asks_for_black_only_wakes(void) {
    run_for(500);
    idle_set_blank(true);
    TEST_ASSERT_TRUE(idle_consume_wake_press());
    for (int i = 0; i < 100; i++) {
        run_for(10);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(DISPLAY_DEFAULT_BRIGHTNESS, panel, "the fade went ahead");
    }
    TEST_ASSERT_FALSE(idle_consume_wake_press());   // the next one acts
}

static void test_a_press_during_the_fade_only_wakes(void) {
    static const uint32_t INTO[] = { 10, 200, IDLE_FADE_OUT_MS + 100 };
    for (uint32_t into : INTO) {
        idle_set_blank(true);
        run_for(into);
        TEST_ASSERT_TRUE(idle_consume_wake_press());
        run_for(IDLE_FADE_IN_MS + 50);
        TEST_ASSERT_EQUAL_UINT8(DISPLAY_DEFAULT_BRIGHTNESS, panel);
        TEST_ASSERT_FALSE(idle_consume_wake_press());
    }
}

static void test_a_press_on_the_sleep_screen_only_wakes(void) {
    idle_set_resting(true);
    run_for(500);
    TEST_ASSERT_EQUAL_UINT8(SLEEP_SCREEN_BRIGHTNESS, panel);
    TEST_ASSERT_TRUE(idle_consume_wake_press());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_a_press_while_awake_acts);
    RUN_TEST(test_a_press_in_the_loop_that_asks_for_black_only_wakes);
    RUN_TEST(test_a_press_during_the_fade_only_wakes);
    RUN_TEST(test_a_press_on_the_sleep_screen_only_wakes);
    return UNITY_END();
}
