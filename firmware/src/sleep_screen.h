#pragma once
#include <stdint.h>

// The sleep screen: Clawd asleep under a large dim clock, on black, once
// nobody has touched, pressed or moved the board for a while
// (SLEEP_SCREEN_AFTER_MS). A touch, a button, motion, a prompt or an alert
// brings the meters back; the touch or press does nothing else. It is a screen
// of its own, so the meters aren't touched, and it shows no usage.
//
// Compiled in with -DBOARD_HAS_SLEEP_SCREEN=1 (platformio.ini); without it
// these do nothing. Laid out for panels of 400 px and up.
// docs/sleep-screen.md

void sleep_screen_init(void);          // after director_init()
void sleep_screen_tick(void);          // loop(), before lv_timer_handler()
bool sleep_screen_visible(void);
void sleep_screen_close(void);         // back to the meters at once (a relayout)

void     sleep_screen_set_after(uint32_t ms);   // 0 = never; until restart
uint32_t sleep_screen_after(void);
