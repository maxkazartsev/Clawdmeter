// Voice questions over Wi-Fi (voice_net.h). In the board folder for the same
// reason as wifi_source.cpp.
#include "../../voice_net.h"
#include "../../voice_audio.h"
#include "../../voice_model.h"
#include "../../wifi_source.h"
#include "wifi_url.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <esp_heap_caps.h>
#include <memory>

#define TASK_STACK        10240   // a TLS handshake runs on it
#define CONNECT_MS        8000
#define SEND_MS           20000
#define SILENT_MS         15000   // the server writes every 4 s, if only a blank line
#define TOTAL_MS          150000
#define LINE_CAP          6144    // JSON may escape what VOICE_TEXT_CAP holds

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static VoiceNetState state = VOICE_NET_IDLE;
static volatile bool task_running = false, cancelled = false, pcm_in_use = false;
static char* heard = nullptr;     // VOICE_TEXT_CAP each, in PSRAM, kept once made
static char* text = nullptr;
static char* line = nullptr;      // LINE_CAP
static int16_t* question = nullptr;
static uint32_t question_samples = 0;

static void set_state(VoiceNetState s) {
    portENTER_CRITICAL(&lock);
    if (!cancelled) state = s;
    portEXIT_CRITICAL(&lock);
}

static void fail(const char* why) {
    if (cancelled) return;
    voice_copy(text, VOICE_TEXT_CAP, why);
    set_state(VOICE_NET_FAILED);
}

// `text` and `heard` are written only before the state that announces them.
static void take_line(void) {
    static char* value = nullptr;
    if (!value) value = (char*)heap_caps_malloc(VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!value || cancelled) return;
    switch (voice_line_parse(line, value, VOICE_TEXT_CAP)) {
    case VOICE_LINE_HEARD:
        voice_copy(heard, VOICE_TEXT_CAP, value);
        set_state(VOICE_NET_THINKING);
        break;
    case VOICE_LINE_ANSWER:
        voice_copy(text, VOICE_TEXT_CAP, value);
        set_state(VOICE_NET_ANSWERED);
        break;
    case VOICE_LINE_ERROR:
        fail(value);
        break;
    case VOICE_LINE_NONE:
        break;
    }
}

static bool finished(void) { return cancelled || state == VOICE_NET_ANSWERED || state == VOICE_NET_FAILED; }

static void ask(void) {
    char url[280];
    if (!voice_ask_url(wifi_source_url(), url, sizeof(url))) return fail("The server's address is wrong");
    std::unique_ptr<NetworkClient> client(wifi_client_for(url));
    if (!client) return fail("The server's address is wrong");

    HTTPClient http;   // declared after `client`: it goes first
    http.setConnectTimeout(CONNECT_MS);
    http.setTimeout(SEND_MS);
    http.setReuse(false);
    http.useHTTP10(true);   // no chunked reply: the stream is the lines
    http.setUserAgent("clawdmeter");
    if (!http.begin(*client, url)) return fail("The server's address is wrong");
    http.addHeader("Content-Type", "audio/x-ima-adpcm");
    uint8_t* packed = (uint8_t*)question;
    const size_t bytes = adpcm_encode(question, question_samples, packed);
    const uint32_t started = millis();
    const int code = http.POST(packed, bytes);
    pcm_in_use = false;
    Serial.printf("voice: %lu bytes sent in %lu ms, HTTP %d\n", (unsigned long)bytes,
                  (unsigned long)(millis() - started), code);
    if (code != HTTP_CODE_OK) {
        http.end();
        return fail(code == HTTP_CODE_NOT_FOUND ? "The server doesn't take voice questions"
                    : code < 0 ? "The server can't be reached" : "The server refused the question");
    }

    NetworkClient& in = http.getStream();
    size_t n = 0;
    uint32_t last = millis();
    while (!finished() && millis() - started < TOTAL_MS && millis() - last < SILENT_MS) {
        if (in.available() <= 0) {
            if (!in.connected()) break;
            delay(20);
            continue;
        }
        const int c = in.read();
        if (c < 0) continue;
        last = millis();
        if (c != '\n') {
            if (n < LINE_CAP - 1) line[n++] = (char)c;
            continue;
        }
        line[n] = '\0';
        if (n) take_line();
        n = 0;
    }
    http.end();
    if (!finished()) fail("The connection was lost");
}

static void ask_task(void*) {
    ask();
    pcm_in_use = false;
    Serial.printf("voice: done, stack %u free, internal heap low %u\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    task_running = false;
    vTaskDelete(nullptr);
}

static bool buffers(void) {
    if (!heard) heard = (char*)heap_caps_calloc(1, VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!text) text = (char*)heap_caps_calloc(1, VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!line) line = (char*)heap_caps_malloc(LINE_CAP, MALLOC_CAP_SPIRAM);
    return heard && text && line;
}

bool voice_net_wanted(void) { return wifi_source_only(); }
bool voice_net_online(void) { return wifi_source_online(); }

bool voice_net_ask(int16_t* pcm, uint32_t samples) {
    if (task_running || !buffers()) return false;
    heard[0] = text[0] = '\0';
    question = pcm;
    question_samples = samples;
    cancelled = false;
    pcm_in_use = true;
    state = VOICE_NET_SENDING;
    task_running = true;
    if (xTaskCreatePinnedToCore(ask_task, "voice", TASK_STACK, nullptr, 1, nullptr, 0) != pdPASS) {
        task_running = pcm_in_use = false;
        fail("Out of memory");
    }
    return true;
}

VoiceNetState voice_net_state(void) { return state; }
void voice_net_heard(char* out, size_t cap) { voice_copy(out, cap, heard ? heard : ""); }
void voice_net_text(char* out, size_t cap) { voice_copy(out, cap, text ? text : ""); }

void voice_net_cancel(void) {
    portENTER_CRITICAL(&lock);
    cancelled = true;
    state = VOICE_NET_IDLE;
    portEXIT_CRITICAL(&lock);
}

bool voice_net_uses_pcm(void) { return pcm_in_use; }
