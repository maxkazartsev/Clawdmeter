#pragma once
#include <stdint.h>

// Optional microphone: 16 kHz mono speech into a caller's buffer. Only boards
// with -DBOARD_HAS_VOICE=1 implement it (voice.h).
//
// Recording runs on its own task, so the loop keeps drawing. Everything here
// is called from the loop (starting and stopping talk I2C).

#define MIC_RATE 16000

bool     mic_hal_present(void);
// Record into `buf` until mic_hal_stop() or `cap` samples. False: no
// microphone, or it didn't answer. `buf` belongs to the recorder until stop.
bool     mic_hal_start(int16_t* buf, uint32_t cap);
uint32_t mic_hal_samples(void);   // recorded so far
uint8_t  mic_hal_level(void);     // loudness of the last ~50 ms, 0..100
uint32_t mic_hal_stop(void);      // ends it, powers the converter down; samples recorded
