#include "../../hal/mic_hal.h"
#include "../../chime.h"
#include "../../voice_audio.h"
#include "board.h"

#include <Arduino.h>
#include <Wire.h>
#include <esp_heap_caps.h>

// The ES7210 microphone converter. It runs as an I2S slave on the clocks the
// chime engine keeps going for the ES8311 (44.1 kHz, MCLK 256x) and answers on
// that bus's data-in pin, so the speaker's setup stays as it is. It is powered
// only while something records.

#define MIC_GAIN       10      // 3 dB steps: 30 dB
#define TASK_STACK     4096
#define TASK_PRIORITY  9       // above the loop, below the ding; the DMA holds only ~33 ms
#define BLOCK_FRAMES   441     // 10 ms
#define SETTLE_BLOCKS  12      // the converter's start-up click and old DMA contents
#define LEVEL_SAMPLES  800     // 50 ms

static int16_t* coeff = nullptr;     // the resampler's table, kept once made
static Resampler rs;
static int16_t* dest = nullptr;
static uint32_t dest_cap = 0;
static volatile uint32_t recorded = 0;
static volatile bool stop_asked = false, running = false;

static bool reg(uint8_t r, uint8_t v) {
    Wire.beginTransmission(MIC_ES7210_ADDR);
    Wire.write(r);
    Wire.write(v);
    return Wire.endTransmission() == 0;
}

struct RegValue { uint8_t reg, value; };

static bool write_all(const RegValue* v, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!reg(v[i].reg, v[i].value)) return false;
    return true;
}

// The order and values of Espressif's es7210 component for 44.1 kHz with a
// 256x MCLK, 16-bit I2S without TDM: microphones 1 and 2 are left and right.
static bool converter_on(void) {
    static const RegValue SETUP[] = {
        { 0x00, 0xFF }, { 0x00, 0x32 },                                   // reset
        { 0x09, 0x30 }, { 0x0A, 0x30 },                                   // power-up times
        { 0x23, 0x2A }, { 0x22, 0x0A }, { 0x21, 0x2A }, { 0x20, 0x0A },   // high-pass, all four
        { 0x11, 0x60 }, { 0x12, 0x00 },                                   // I2S, 16-bit, no TDM
        { 0x40, 0xC3 },                                                   // analog power
        { 0x41, 0x70 }, { 0x42, 0x70 },                                   // microphone bias 2.87 V
        { 0x43, 0x10 | MIC_GAIN }, { 0x44, 0x10 | MIC_GAIN },
        { 0x45, 0x10 | MIC_GAIN }, { 0x46, 0x10 | MIC_GAIN },
        { 0x47, 0x08 }, { 0x48, 0x08 }, { 0x49, 0x08 }, { 0x4A, 0x08 },   // microphones on
        { 0x07, 0x20 }, { 0x02, 0xC1 }, { 0x04, 0x01 }, { 0x05, 0x00 },   // 44.1 kHz from 256x
        { 0x06, 0x04 },                                                   // DLL off
        { 0x4B, 0x0F }, { 0x4C, 0x0F },                                   // bias, ADC and amplifiers on
        { 0x00, 0x71 }, { 0x00, 0x41 },                                   // go
    };
    return write_all(SETUP, sizeof(SETUP) / sizeof(SETUP[0]));
}

static void converter_off(void) {
    static const RegValue OFF[] = {
        { 0x4B, 0xFF }, { 0x4C, 0xFF },                                   // bias, ADC and amplifiers off
        { 0x47, 0xFF }, { 0x48, 0xFF }, { 0x49, 0xFF }, { 0x4A, 0xFF },
        { 0x40, 0x00 },
        { 0x01, 0x7F }, { 0x06, 0x07 },                                   // clocks off
    };
    write_all(OFF, sizeof(OFF) / sizeof(OFF[0]));
}

static void record_task(void*) {
    static int16_t stereo[BLOCK_FRAMES * 2], mono[BLOCK_FRAMES];
    for (int i = 0; i < SETTLE_BLOCKS && !stop_asked; i++) chime_read(stereo, sizeof(stereo));
    while (!stop_asked && recorded < dest_cap) {
        const size_t frames = chime_read(stereo, sizeof(stereo)) / 4;
        if (!frames) break;
        for (size_t i = 0; i < frames; i++)
            mono[i] = (int16_t)(((int32_t)stereo[2 * i] + stereo[2 * i + 1]) / 2);
        recorded = recorded + resample_feed(&rs, mono, frames, dest + recorded, dest_cap - recorded);
    }
    running = false;
    vTaskDelete(nullptr);
}

bool mic_hal_present(void) { return true; }

bool mic_hal_start(int16_t* buf, uint32_t cap) {
    if (running || !buf || !cap) return false;
    if (!coeff) {
        coeff = (int16_t*)heap_caps_malloc(RESAMPLE_COEFF_COUNT * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        if (!coeff) return false;
        resample_table(coeff);
    }
    if (!converter_on()) {
        Serial.println("mic: the ES7210 doesn't answer");
        converter_off();
        return false;
    }
    resample_reset(&rs, coeff);
    dest = buf;
    dest_cap = cap;
    recorded = 0;
    stop_asked = false;
    running = true;
    if (xTaskCreatePinnedToCore(record_task, "mic", TASK_STACK, nullptr, TASK_PRIORITY, nullptr, 1) != pdPASS) {
        running = false;
        converter_off();
        return false;
    }
    return true;
}

uint32_t mic_hal_samples(void) { return recorded; }

uint8_t mic_hal_level(void) {
    const uint32_t n = recorded, k = n < LEVEL_SAMPLES ? n : LEVEL_SAMPLES;
    return k ? voice_level(dest + n - k, k) : 0;
}

uint32_t mic_hal_stop(void) {
    stop_asked = true;
    while (running) delay(1);   // at most one block, or the I2S read's timeout
    converter_off();
    return recorded;
}
