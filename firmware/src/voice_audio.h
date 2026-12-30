#pragma once
#include <stdint.h>
#include <stddef.h>

// Pure audio helpers for the microphone (native test_voice).

// 44.1 kHz -> 16 kHz, mono, 16-bit. The chime keeps the I2S clock at 44.1 kHz
// and speech recognition wants 16 kHz. A windowed-sinc low-pass evaluated at
// each output sample's exact position (ratio 160/441), so nothing above 8 kHz
// folds back into the speech.
#define RESAMPLE_PHASES 160
#define RESAMPLE_STEP   441
#define RESAMPLE_TAPS   48

struct Resampler {
    int16_t* coeff;                 // RESAMPLE_PHASES * RESAMPLE_TAPS, the caller's
    int16_t  hist[RESAMPLE_TAPS];   // the last inputs, a ring
    uint16_t head;                  // where the next input goes
    uint32_t pos;                   // the next output, counted from the newest input in 1/160 inputs
};
#define RESAMPLE_COEFF_COUNT (RESAMPLE_PHASES * RESAMPLE_TAPS)

void   resample_table(int16_t* coeff);              // fill the filter table once
void   resample_reset(Resampler* r, int16_t* coeff);
// Feed `n` inputs; at most `cap` outputs are written (the rest are dropped).
size_t resample_feed(Resampler* r, const int16_t* in, size_t n, int16_t* out, size_t cap);

// Loudness of a block as 0..100: -60 dBFS and below is 0, -10 dBFS is 100.
uint8_t voice_level(const int16_t* pcm, size_t n);

// IMA ADPCM, 4 bits a sample, the first one in the low half; it starts from
// predictor 0 and step 0, with no header. A quarter of the bytes: a server an
// ocean away takes only some 20 KB/s from the board's small TCP window.
// `out` may be `pcm` itself. Returns the bytes; an odd last sample is dropped.
size_t adpcm_encode(const int16_t* pcm, size_t n, uint8_t* out);

struct AdpcmDecoder { int32_t guess; int index; };   // starts as {}
void adpcm_decode(AdpcmDecoder* d, const uint8_t* in, size_t bytes, int16_t* out);   // two samples a byte

// 22.05 -> 44.1 kHz: each sample and one between it and the next, two samples late.
struct Doubler { int16_t last[3]; };                 // starts as {}
void double_rate(Doubler* d, const int16_t* in, size_t n, int16_t* out);             // 2 * n samples
