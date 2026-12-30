#include "voice_audio.h"
#include <math.h>
#include <string.h>

// Low-pass corner as a share of the input rate: 7.2 kHz at 44.1 kHz, which
// leaves the filter's slope room below the 8 kHz Nyquist of the output.
#define CUTOFF (7200.0 / 44100.0)

void resample_table(int16_t* coeff) {
    const double pi = 3.14159265358979323846;
    for (int p = 0; p < RESAMPLE_PHASES; p++) {
        double h[RESAMPLE_TAPS], sum = 0;
        for (int t = 0; t < RESAMPLE_TAPS; t++) {
            // Tap t weighs the input t samples before the newest one, and the
            // output lies half a filter back, plus p/160 of an input.
            const double x = RESAMPLE_TAPS / 2 - t - (double)p / RESAMPLE_PHASES;
            const double w = 0.5 + 0.5 * cos(2.0 * pi * x / RESAMPLE_TAPS);   // Hann
            const double a = 2.0 * CUTOFF * x;
            h[t] = (fabs(a) < 1e-9 ? 1.0 : sin(pi * a) / (pi * a)) * (w > 0 ? w : 0);
            sum += h[t];
        }
        for (int t = 0; t < RESAMPLE_TAPS; t++)
            coeff[p * RESAMPLE_TAPS + t] = (int16_t)lround(h[t] / sum * 32767.0);
    }
}

void resample_reset(Resampler* r, int16_t* coeff) {
    memset(r, 0, sizeof(*r));
    r->coeff = coeff;
}

size_t resample_feed(Resampler* r, const int16_t* in, size_t n, int16_t* out, size_t cap) {
    size_t made = 0;
    for (size_t i = 0; i < n; i++) {
        r->hist[r->head] = in[i];
        r->head = (uint16_t)((r->head + 1) % RESAMPLE_TAPS);
        // At most one output per input: the step is longer than an input.
        if (r->pos < RESAMPLE_PHASES) {
            const int16_t* c = r->coeff + r->pos * RESAMPLE_TAPS;
            int idx = r->head;
            int32_t acc = 0;
            for (int t = 0; t < RESAMPLE_TAPS; t++) {
                idx = idx ? idx - 1 : RESAMPLE_TAPS - 1;
                acc += ((int32_t)c[t] * r->hist[idx]) >> 2;   // room for the sum
            }
            acc = (acc + (1 << 12)) >> 13;
            if (acc > 32767) acc = 32767;
            if (acc < -32768) acc = -32768;
            if (made < cap) out[made++] = (int16_t)acc;
            r->pos += RESAMPLE_STEP;
        }
        r->pos -= RESAMPLE_PHASES;
    }
    return made;
}

uint8_t voice_level(const int16_t* pcm, size_t n) {
    if (!n) return 0;
    double sum = 0;
    for (size_t i = 0; i < n; i++) sum += (double)pcm[i] * pcm[i];
    const double rms = sqrt(sum / (double)n) / 32768.0;
    if (rms <= 0.001) return 0;
    const double v = (20.0 * log10(rms) + 60.0) * 2.0;
    return v >= 100.0 ? 100 : (uint8_t)v;
}

static const int16_t ADPCM_STEPS[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767,
};
static const int8_t ADPCM_MOVES[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

size_t adpcm_encode(const int16_t* pcm, size_t n, uint8_t* out) {
    int32_t guess = 0;
    int index = 0;
    for (size_t i = 0; i < n / 2; i++) {
        const int16_t pair[2] = { pcm[2 * i], pcm[2 * i + 1] };   // before out[i] lands on them
        uint8_t byte = 0;
        for (int k = 0; k < 2; k++) {
            const int32_t step = ADPCM_STEPS[index];
            int32_t diff = pair[k] - guess, change = step >> 3;
            uint8_t code = 0;
            if (diff < 0) { code = 8; diff = -diff; }
            if (diff >= step)        { code |= 4; diff -= step;      change += step; }
            if (diff >= (step >> 1)) { code |= 2; diff -= step >> 1; change += step >> 1; }
            if (diff >= (step >> 2)) { code |= 1;                    change += step >> 2; }
            guess += code & 8 ? -change : change;
            if (guess > 32767) guess = 32767;
            if (guess < -32768) guess = -32768;
            index += ADPCM_MOVES[code & 7];
            if (index < 0) index = 0;
            if (index > 88) index = 88;
            byte |= (uint8_t)(code << (4 * k));
        }
        out[i] = byte;
    }
    return n / 2;
}

void adpcm_decode(AdpcmDecoder* d, const uint8_t* in, size_t bytes, int16_t* out) {
    for (size_t i = 0; i < 2 * bytes; i++) {
        const uint8_t code = (in[i / 2] >> (i & 1 ? 4 : 0)) & 15;
        const int32_t step = ADPCM_STEPS[d->index];
        int32_t change = step >> 3;
        if (code & 4) change += step;
        if (code & 2) change += step >> 1;
        if (code & 1) change += step >> 2;
        d->guess += code & 8 ? -change : change;
        if (d->guess > 32767) d->guess = 32767;
        if (d->guess < -32768) d->guess = -32768;
        d->index += ADPCM_MOVES[code & 7];
        if (d->index < 0) d->index = 0;
        if (d->index > 88) d->index = 88;
        out[i] = (int16_t)d->guess;
    }
}

void double_rate(Doubler* d, const int16_t* in, size_t n, int16_t* out) {
    int16_t* p = d->last;
    for (size_t i = 0; i < n; i++) {
        int32_t mid = (9 * ((int32_t)p[1] + p[2]) - p[0] - in[i] + 8) >> 4;
        if (mid > 32767) mid = 32767;
        if (mid < -32768) mid = -32768;
        out[2 * i] = p[1];
        out[2 * i + 1] = (int16_t)mid;
        p[0] = p[1];
        p[1] = p[2];
        p[2] = in[i];
    }
}
