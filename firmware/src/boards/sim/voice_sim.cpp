// A pretend microphone and server for the voice screen (voice.h). The button
// talks only with SIM_WIFI_ONLY set, as on a board with Bluetooth off;
// SIM_VOICE_ERROR=<text> makes the server fail with it.
#include "../../hal/mic_hal.h"
#include "../../hal/speech_hal.h"
#include "../../voice_model.h"
#include "../../voice_net.h"
#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HEARD_AFTER_MS    1500
#define ANSWERED_AFTER_MS 4500

static uint32_t mic_at = 0, mic_cap = 0;

bool     mic_hal_present(void) { return true; }
bool     mic_hal_start(int16_t* buf, uint32_t cap) {
    memset(buf, 0, cap * sizeof(int16_t));
    mic_at = millis();
    mic_cap = cap;
    return true;
}
uint32_t mic_hal_samples(void) {
    const uint32_t n = (millis() - mic_at) * (MIC_RATE / 1000);
    return n < mic_cap ? n : mic_cap;
}
uint8_t mic_hal_level(void) {
    const float t = (millis() - mic_at) / 1000.0f;
    return (uint8_t)(50.0f + 25.0f * sinf(t * 9.0f) + 24.0f * sinf(t * 23.0f));
}
uint32_t mic_hal_stop(void) { return mic_hal_samples(); }

static uint32_t asked_at = 0;
static bool     asked = false;

bool voice_net_wanted(void) { return getenv("SIM_WIFI_ONLY") != nullptr; }
void voice_net_tick(void) {}
bool voice_net_online(void) { return true; }
void voice_net_prepare(void) {}
bool voice_net_ask(int16_t*, uint32_t) {
    asked = true;
    asked_at = millis();
    return true;
}
VoiceNetState voice_net_state(void) {
    if (!asked) return VOICE_NET_IDLE;
    const uint32_t t = millis() - asked_at;
    if (t < HEARD_AFTER_MS) return VOICE_NET_SENDING;
    if (t < ANSWERED_AFTER_MS) return VOICE_NET_THINKING;
    return getenv("SIM_VOICE_ERROR") ? VOICE_NET_FAILED : VOICE_NET_ANSWERED;
}
void voice_net_heard(char* out, size_t cap) {
    voice_copy(out, cap, "Какая сегодня погода в Сан-Диего и что мне надеть на вечернюю прогулку?");
}
void voice_net_text(char* out, size_t cap) {
    const char* error = getenv("SIM_VOICE_ERROR");
    const char* answer = getenv("SIM_VOICE_ANSWER");
    voice_copy(out, cap, error ? error : answer ? answer :
               "Сегодня вечером в Сан-Диего прохладно и облачно, 13–15 °C, возможен дождь. "
               "Наденьте свитер, непромокаемую куртку и закрытую обувь.");
}
const VoiceSpeech* voice_net_speech(void) {
    static const VoiceSpeech silent = { nullptr, 0, true };
    return &silent;
}
bool speech_hal_start(const VoiceSpeech*) { return false; }
bool speech_hal_playing(void) { return false; }
void speech_hal_stop(void) {}
void voice_net_cancel(void) { asked = false; }
bool voice_net_uses_pcm(void) { return false; }
