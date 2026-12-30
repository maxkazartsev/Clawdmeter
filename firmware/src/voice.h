#pragma once
#include <stdint.h>

// Asking Claude out loud: hold the primary button, talk, let go; the question
// goes to the usage server and the answer comes up as text (docs/voice.md).
// Its screen lies over everything on the top layer, like the firmware-update
// one, and has no Clawd. Only with Bluetooth off, when that button has no
// keyboard to press.
//
// Compiled in with -DBOARD_HAS_VOICE=1 (platformio.ini), on a board that
// implements hal/mic_hal.h and voice_net.h; without it these do nothing.

bool voice_press(void);      // the primary button went down; true: it is a talk button now
void voice_release(void);    // ... and up again
void voice_tick(void);       // loop(), before drawing
bool voice_visible(void);
void voice_relayout(void);   // the panel turned: closes it
// Serial `voice [start|stop|close]`, `mic [seconds]`. False: not one of them.
bool voice_debug(const char* cmd);
