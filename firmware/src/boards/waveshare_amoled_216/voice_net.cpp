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
#define ASK_WAIT_MS       35000   // connected, the button still down
#define SPEECH_CAP        1000000 // 90 s; the server stops short of it
#define LINE_CAP          6144    // JSON may escape what VOICE_TEXT_CAP holds

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static VoiceNetState state = VOICE_NET_IDLE;
static volatile bool task_running = false, cancelled = false, pcm_in_use = false;
static char* heard = nullptr;     // VOICE_TEXT_CAP each, in PSRAM, kept once made
static char* text = nullptr;
static char* line = nullptr;      // LINE_CAP
static int16_t* question = nullptr;
static uint32_t question_samples = 0;
static volatile bool question_ready = false;   // the two above are set
static uint8_t* speech_data = nullptr;         // SPEECH_CAP
static VoiceSpeech speech = {};

// For voice_net_tick(): only the loop prints, as in wifi_source.cpp.
static volatile bool sent_new = false, ended_new = false;
static uint32_t sent_bytes = 0, sent_ms = 0, ended_bytes = 0, ended_stack = 0;
static int sent_code = 0;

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
static void take_line(uint32_t* bytes, bool* done) {
    static char* value = nullptr;
    if (!value) value = (char*)heap_caps_malloc(VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!value || cancelled) return;
    switch (voice_line_parse(line, value, VOICE_TEXT_CAP, bytes)) {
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
    case VOICE_LINE_DONE:
        *done = true;
        break;
    case VOICE_LINE_SPEECH:
    case VOICE_LINE_NONE:
        break;
    }
}

static bool finished(void) { return cancelled || state == VOICE_NET_FAILED; }

// Speech for the end of `speech`; what doesn't fit is read and dropped.
static bool take_speech(NetworkClient& in, uint32_t bytes, uint32_t started) {
    if (bytes > SPEECH_CAP) return false;
    static uint8_t spare[256];
    uint32_t last = millis();
    while (bytes && !cancelled) {
        const uint32_t room = speech_data ? SPEECH_CAP - speech.have : 0;
        const int got = in.available() > 0 ? in.read(room ? speech_data + speech.have : spare,
                                                     min(bytes, room ? min(room, (uint32_t)2048) : (uint32_t)sizeof(spare)))
                                           : 0;
        if (got > 0) {
            if (room) speech.have = speech.have + got;
            bytes -= got;
            last = millis();
        } else if (!in.connected() || millis() - last >= SILENT_MS || millis() - started >= TOTAL_MS) {
            return false;
        } else {
            delay(5);
        }
    }
    return true;
}

static void ask(void) {
    char url[280];
    VoiceUrl to;
    if (!voice_ask_url(wifi_source_url(), url, sizeof(url)) || !voice_url_split(url, &to))
        return fail("The server's address is wrong");
    std::unique_ptr<NetworkClient> client(wifi_client_for(url));
    if (!client) return fail("The server's address is wrong");

    HTTPClient http;   // declared after `client`: it goes first
    http.setConnectTimeout(CONNECT_MS);
    http.setTimeout(SEND_MS);
    http.setReuse(false);
    http.useHTTP10(true);   // no chunked reply: the stream is the lines
    http.setUserAgent("clawdmeter");
    http.begin(*client, to.host, to.port, to.path, to.https);
    http.addHeader("Content-Type", "audio/x-ima-adpcm");
    http.addHeader("Accept", "audio/x-ima-adpcm");
    // Connect while the button is still down. A failure shows below: POST()
    // connects by itself when this didn't.
    client->connect(to.host, to.port, CONNECT_MS);
    const uint32_t connected_at = millis();
    while (!question_ready && !cancelled && millis() - connected_at < ASK_WAIT_MS) delay(10);
    if (!question_ready || cancelled) return;
    uint8_t* packed = (uint8_t*)question;
    const size_t bytes = adpcm_encode(question, question_samples, packed);
    const uint32_t started = millis();
    const int code = http.POST(packed, bytes);
    pcm_in_use = false;
    sent_bytes = bytes;
    sent_ms = millis() - started;
    sent_code = code;
    sent_new = true;
    if (code != HTTP_CODE_OK) {
        http.end();
        return fail(code == HTTP_CODE_NOT_FOUND ? "The server doesn't take voice questions"
                    : code < 0 ? "The server can't be reached" : "The server refused the question");
    }

    NetworkClient& in = http.getStream();
    size_t n = 0;
    uint32_t last = millis();
    bool done = false;
    while (!done && !finished() && millis() - started < TOTAL_MS && millis() - last < SILENT_MS) {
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
        uint32_t bytes = 0;
        if (n) take_line(&bytes, &done);
        n = 0;
        if (bytes && !take_speech(in, bytes, started)) break;
        last = millis();
    }
    http.end();
    // After the answer only its speech can be cut short.
    if (!finished() && state != VOICE_NET_ANSWERED) fail("The connection was lost");
}

static void ask_task(void*) {
    ask();
    pcm_in_use = false;
    speech.complete = true;
    ended_bytes = speech.have;
    ended_stack = uxTaskGetStackHighWaterMark(nullptr);
    ended_new = true;
    task_running = false;
    vTaskDelete(nullptr);
}

static bool buffers(void) {
    if (!heard) heard = (char*)heap_caps_calloc(1, VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!text) text = (char*)heap_caps_calloc(1, VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    if (!line) line = (char*)heap_caps_malloc(LINE_CAP, MALLOC_CAP_SPIRAM);
    if (!speech_data) speech_data = (uint8_t*)heap_caps_malloc(SPEECH_CAP, MALLOC_CAP_SPIRAM);   // text only without
    return heard && text && line;
}

void voice_net_tick(void) {
    if (sent_new) {
        sent_new = false;
        Serial.printf("voice: %lu bytes sent in %lu ms, HTTP %d\n", (unsigned long)sent_bytes, (unsigned long)sent_ms,
                      sent_code);
    }
    if (ended_new) {
        ended_new = false;
        Serial.printf("voice: done, %lu bytes of speech, stack %lu free, internal heap low %u\n",
                      (unsigned long)ended_bytes, (unsigned long)ended_stack,
                      (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    }
}

bool voice_net_wanted(void) { return wifi_source_only(); }
bool voice_net_online(void) { return wifi_source_online(); }

void voice_net_prepare(void) {
    if (task_running || !buffers()) return;
    heard[0] = text[0] = '\0';
    speech.data = speech_data;
    speech.have = 0;
    speech.complete = false;
    cancelled = question_ready = false;
    state = VOICE_NET_IDLE;
    task_running = true;
    if (xTaskCreatePinnedToCore(ask_task, "voice", TASK_STACK, nullptr, 1, nullptr, 0) != pdPASS) task_running = false;
}

bool voice_net_ask(int16_t* pcm, uint32_t samples) {
    if (task_running && (cancelled || question_ready)) return false;
    if (state == VOICE_NET_FAILED) return true;   // already while connecting
    voice_net_prepare();
    if (!task_running) return false;
    question = pcm;
    question_samples = samples;
    pcm_in_use = true;
    set_state(VOICE_NET_SENDING);
    question_ready = true;
    return true;
}

const VoiceSpeech* voice_net_speech(void) { return &speech; }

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
