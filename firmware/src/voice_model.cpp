#include "voice_model.h"
#include <ArduinoJson.h>
#include <string.h>

#define ANSWER_MIN_MS      20000
#define ANSWER_MAX_MS      180000
#define ANSWER_MS_PER_CHAR 130

void voice_copy(char* out, size_t cap, const char* in) {
    if (!cap) return;
    size_t n = strlen(in);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((uint8_t)in[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

VoiceLine voice_line_parse(const char* line, char* text, size_t cap) {
    JsonDocument doc;
    if (deserializeJson(doc, line)) return VOICE_LINE_NONE;
    static const struct { const char* key; VoiceLine line; } KEYS[] = {
        { "heard", VOICE_LINE_HEARD }, { "answer", VOICE_LINE_ANSWER }, { "error", VOICE_LINE_ERROR },
    };
    for (const auto& k : KEYS) {
        const char* v = doc[k.key].as<const char*>();
        if (!v) continue;
        voice_copy(text, cap, v);
        return k.line;
    }
    return VOICE_LINE_NONE;
}

uint32_t voice_answer_ms(const char* text) {
    uint32_t chars = 0;
    for (; *text; text++) chars += ((uint8_t)*text & 0xC0) != 0x80;
    const uint32_t ms = ANSWER_MIN_MS + chars * ANSWER_MS_PER_CHAR;
    return ms > ANSWER_MAX_MS ? ANSWER_MAX_MS : ms;
}

bool voice_ask_url(const char* usage_url, char* out, size_t cap) {
    const char* host = strstr(usage_url, "://");
    if (!host) return false;
    host += 3;
    const char* query = strchr(host, '?');
    const char* end = query ? query : usage_url + strlen(usage_url);
    const char* slash = nullptr;
    for (const char* p = host; p < end; p++)
        if (*p == '/') slash = p;
    const size_t base = (size_t)((slash ? slash : end) - usage_url);
    if (base + 4 + strlen(end) >= cap) return false;
    memcpy(out, usage_url, base);
    memcpy(out + base, "/ask", 4);
    strcpy(out + base + 4, end);
    return true;
}
