#include "../../hal/speech_hal.h"
#include "../../chime.h"
#include "../../voice_audio.h"
#include "board.h"

#include <Arduino.h>

// Answers through the chime's codec, amp and volume. They come at half its
// sample rate.
static_assert(SND_SAMPLE_RATE == 44100, "speech is 22.05 kHz, doubled");

#define TASK_STACK     4096
#define TASK_PRIORITY  9           // above the loop: the DMA holds ~33 ms
#define BLOCK_BYTES    128         // 256 samples, 12 ms
#define HEAD_START     8000        // bytes before it starts: 0.7 s, against a slow stretch of the network
#define REFILL         4000        // ... and before it goes on after running dry

static const VoiceSpeech* speech = nullptr;
static volatile bool running = false, stop_asked = false;

static void speech_task(void*) {
    static int16_t half[BLOCK_BYTES * 2], full[BLOCK_BYTES * 4], stereo[BLOCK_BYTES * 8];
    AdpcmDecoder decoder = {};
    Doubler doubler = {};
    uint32_t at = 0, wanted = HEAD_START;
    bool claimed = false;
    while (!stop_asked) {
        const bool complete = speech->complete;   // before `have`: then that is all of it
        const uint32_t left = speech->have - at;
        if (complete && !left) break;
        if (!complete && left < wanted) {
            if (!claimed || at == 0) delay(10);
            else {
                memset(stereo, 0, sizeof(stereo));
                chime_write(stereo, BLOCK_BYTES * 4);
            }
            continue;
        }
        wanted = BLOCK_BYTES;
        if (!claimed && !(claimed = chime_claim())) {   // a ding is still ringing
            delay(20);
            continue;
        }
        const uint32_t n = left < BLOCK_BYTES ? left : BLOCK_BYTES;
        adpcm_decode(&decoder, speech->data + at, n, half);
        double_rate(&doubler, half, n * 2, full);
        for (uint32_t i = 0; i < n * 4; i++) stereo[2 * i] = stereo[2 * i + 1] = full[i];
        chime_write(stereo, n * 4);
        at += n;
        if (!speech->complete && speech->have - at < BLOCK_BYTES) wanted = REFILL;
    }
    if (claimed) chime_release();
    running = false;
    vTaskDelete(nullptr);
}

bool speech_hal_start(const VoiceSpeech* s) {
    if (running || !s || !s->data) return false;
    speech = s;
    stop_asked = false;
    running = true;
    if (xTaskCreatePinnedToCore(speech_task, "speech", TASK_STACK, nullptr, TASK_PRIORITY, nullptr, 1) != pdPASS)
        running = false;
    return running;
}

bool speech_hal_playing(void) { return running; }

void speech_hal_stop(void) {
    stop_asked = true;
    while (running) delay(2);   // under 0.1 s: the queue plays out
}
