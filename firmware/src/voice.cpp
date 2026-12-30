#include "voice.h"
#include <Arduino.h>

#if defined(BOARD_HAS_VOICE) && BOARD_HAS_VOICE

#include "display_geometry.h"
#include "hal/mic_hal.h"
#include "hal/speech_hal.h"
#include "idle.h"
#include "ota_ui.h"
#include "theme.h"
#include "voice_model.h"
#include "voice_net.h"
#include <esp_heap_caps.h>
#include <lvgl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

LV_FONT_DECLARE(font_inter_28);   // Latin and Cyrillic; Styrene has ASCII only
LV_FONT_DECLARE(font_inter_20);
LV_FONT_DECLARE(font_styrene_28);
LV_FONT_DECLARE(font_styrene_20);

#define MAX_SECONDS     30
#define TAIL_MS         250     // a word's end often comes after the thumb
#define SHORTEST_MS     400     // a tap of the button, not a question
#define WARN_SECONDS    5       // counted down at the end
#define PROBLEM_MS      6000
#define SEND_WAIT_MS    5000    // for a cancelled question to wind up
#define FRAME_MS        50

// Laid out on a 480 px square, scaled by the shorter side.
#define PAD             32
#define BARS            15
#define BAR_W           10
#define BAR_GAP         10
#define BAR_MAX_H       150
#define DOTS            3

enum Phase { OFF, LISTENING, SENDING, THINKING, ANSWER, PROBLEM };
static const char* const PHASE_NAMES[] = { "off", "listening", "sending", "thinking", "answer", "problem" };
static Phase    phase = OFF;
static uint32_t phase_at = 0;
static uint32_t let_go_at = 0;       // 0 = the button is still down
static uint32_t held_ms = 0;
static uint32_t frame_at = 0;
static uint32_t stays_ms = 0;        // an answer's or a problem's time on screen
static bool     sent = false;
static bool     speaks = false;      // this answer's speech was started, or there is none
static bool     tapped = false;

static int16_t* pcm = nullptr;       // MAX_SECONDS of speech in PSRAM, kept once made
static uint32_t pcm_samples = 0;
static char*    words = nullptr;     // VOICE_TEXT_CAP: label text on its way

static lv_obj_t* panel = nullptr;    // exists only while it is shown
static lv_obj_t* body = nullptr;     // what the phase draws, rebuilt with it
static lv_obj_t* bars[BARS] = {};
static uint8_t   levels[BARS] = {};
static lv_obj_t* dots[DOTS] = {};
static lv_obj_t* note = nullptr;
static int side = 480;

static int S(int v) { return v * side / 480; }

// ---- Drawing ----

static void on_click(lv_event_t*) { tapped = true; }
static void on_scroll(lv_event_t*) { phase_at = millis(); }   // reading: keep it up

static lv_obj_t* plain(lv_obj_t* parent, int w, int h) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t* label(lv_obj_t* parent, const lv_font_t* font, lv_color_t color, const char* text) {
    lv_obj_t* l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

static void open_panel(void) {
    if (panel) return;
    const DisplayGeometry g = display_geometry();
    side = LV_MIN(g.width, g.height);
    panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, g.width, g.height);
    lv_obj_set_style_bg_color(panel, THEME_BG, 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    // Taps end here; Clawd's director skips them too (clawd_director.cpp, indev_cb).
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, on_click, LV_EVENT_CLICKED, nullptr);
}

static void close_panel(void) {
    if (panel) lv_obj_delete(panel);
    panel = body = note = nullptr;
}

static lv_obj_t* new_body(void) {
    if (body) lv_obj_delete(body);
    const DisplayGeometry g = display_geometry();
    note = nullptr;
    body = plain(panel, g.width, g.height);
    return body;
}

static void draw_listening(void) {
    new_body();
    lv_obj_align(label(body, &font_styrene_28, THEME_TEXT, "Listening"), LV_ALIGN_TOP_MID, 0, S(72));
    const int step = S(BAR_W + BAR_GAP);
    for (int i = 0; i < BARS; i++) {
        levels[i] = 0;
        bars[i] = plain(body, S(BAR_W), S(BAR_W));
        lv_obj_set_style_bg_color(bars[i], THEME_ACCENT, 0);
        lv_obj_set_style_bg_opa(bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(bars[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_align(bars[i], LV_ALIGN_CENTER, (i - BARS / 2) * step, 0);
    }
    note = label(body, &font_styrene_20, THEME_DIM, "Let go to send");
    lv_obj_align(note, LV_ALIGN_BOTTOM_MID, 0, -S(72));
}

static void draw_waiting(const char* title, const char* question) {
    new_body();
    lv_obj_align(label(body, &font_styrene_28, THEME_TEXT, title), LV_ALIGN_TOP_MID, 0, S(72));
    for (int i = 0; i < DOTS; i++) {
        dots[i] = plain(body, S(18), S(18));
        lv_obj_set_style_bg_color(dots[i], THEME_ACCENT, 0);
        lv_obj_set_style_bg_opa(dots[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_align(dots[i], LV_ALIGN_TOP_MID, (i - DOTS / 2) * S(40), S(140));
    }
    if (!question[0]) return;
    lv_obj_t* q = label(body, &font_inter_28, THEME_DIM, question);
    lv_obj_set_width(q, lv_obj_get_style_width(body, LV_PART_MAIN) - 2 * S(PAD));
    lv_obj_set_style_text_align(q, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_max_height(q, 6 * font_inter_28.line_height, 0);
    lv_label_set_long_mode(q, LV_LABEL_LONG_DOT);
    lv_obj_align(q, LV_ALIGN_TOP_MID, 0, S(200));
}

static void draw_answer(const char* question, const char* answer) {
    new_body();
    const int w = lv_obj_get_style_width(body, LV_PART_MAIN), h = lv_obj_get_style_height(body, LV_PART_MAIN);
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(body, on_click, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(body, on_scroll, LV_EVENT_SCROLL, nullptr);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(body, THEME_DIM, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(body, LV_OPA_50, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(body, S(4), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_all(body, S(PAD), 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, S(18), 0);

    lv_obj_t* q = label(body, &font_inter_20, THEME_DIM, question);
    lv_obj_set_width(q, w - 2 * S(PAD));
    lv_obj_set_style_max_height(q, 2 * font_inter_20.line_height, 0);
    lv_label_set_long_mode(q, LV_LABEL_LONG_DOT);
    lv_obj_t* a = label(body, &font_inter_28, THEME_TEXT, answer);
    lv_obj_set_width(a, w - 2 * S(PAD));
    lv_label_set_long_mode(a, LV_LABEL_LONG_WRAP);
    // A short answer sits in the middle of what the question leaves.
    lv_obj_update_layout(body);
    const int spare = h - 2 * S(PAD) - lv_obj_get_height(q) - S(18) - lv_obj_get_height(a);
    if (spare > 0) lv_obj_set_style_margin_top(a, spare / 2, 0);
}

static void draw_problem(const char* text) {
    new_body();
    lv_obj_t* l = label(body, &font_inter_28, THEME_TEXT, text);
    lv_obj_set_width(l, lv_obj_get_style_width(body, LV_PART_MAIN) - 2 * S(PAD));
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_center(l);
}

// ---- Phases ----

static void enter(Phase p) {
    if (p != phase) Serial.printf("voice: %s\n", PHASE_NAMES[p]);
    phase = p;
    phase_at = millis();
    tapped = false;
    if (p == OFF) close_panel();
    else open_panel();
}

static void close_voice(void) {
    voice_net_cancel();
    speech_hal_stop();
    enter(OFF);
}

static void problem(const char* why) {
    Serial.printf("voice: problem, %s\n", why);
    enter(PROBLEM);
    stays_ms = PROBLEM_MS;
    draw_problem(why);
}

static bool buffers(void) {
    if (!pcm) pcm = (int16_t*)heap_caps_malloc(MAX_SECONDS * MIC_RATE * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!words) words = (char*)heap_caps_malloc(VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
    return pcm && words;
}

static void listen(void) {
    voice_net_cancel();   // a new question replaces the one still open
    speech_hal_stop();
    if (!voice_net_online()) return problem("No Wi-Fi");
    if (voice_net_uses_pcm()) return problem("Still sending the last question");
    if (!buffers()) return problem("Out of memory");
    if (!mic_hal_start(pcm, MAX_SECONDS * MIC_RATE)) return problem("The microphone doesn't answer");
    voice_net_prepare();
    let_go_at = 0;
    enter(LISTENING);
    draw_listening();
}

bool voice_press(void) {
    if (!voice_net_wanted() || !mic_hal_present() || ota_ui_visible()) return false;
    if (phase != LISTENING) listen();
    let_go_at = 0;   // let go for a moment only: it goes on
    return true;
}

void voice_release(void) {
    if (phase != LISTENING || let_go_at) return;
    held_ms = millis() - phase_at;
    let_go_at = millis() | 1;
}

static void tick_listening(uint32_t now) {
    const bool full = mic_hal_samples() >= MAX_SECONDS * MIC_RATE;
    if (full || (let_go_at && now - let_go_at >= TAIL_MS)) {
        pcm_samples = mic_hal_stop();
        if (!full && held_ms < SHORTEST_MS) {
            voice_net_cancel();
            return problem("Hold the button while you talk");
        }
        sent = false;
        enter(SENDING);
        draw_waiting("Sending", "");
        return;
    }
    // Loudness runs in from the right.
    memmove(levels, levels + 1, BARS - 1);
    levels[BARS - 1] = mic_hal_level();
    for (int i = 0; i < BARS; i++)
        lv_obj_set_height(bars[i], S(BAR_W) + levels[i] * S(BAR_MAX_H - BAR_W) / 100);
    const uint32_t left = MAX_SECONDS - mic_hal_samples() / MIC_RATE;
    if (left <= WARN_SECONDS) lv_label_set_text_fmt(note, "%lu s left", (unsigned long)left);
}

static void pulse_dots(uint32_t now) {
    for (int i = 0; i < DOTS; i++) {
        const float t = (float)((now - phase_at) % 1200) / 1200.0f - i * 0.18f;
        lv_obj_set_style_bg_opa(dots[i], (lv_opa_t)(150.0f + 105.0f * sinf(t * 6.2832f)), 0);
    }
}

static void tick_waiting(uint32_t now) {
    if (!sent) {
        sent = voice_net_ask(pcm, pcm_samples);
        if (!sent && now - phase_at > SEND_WAIT_MS) return problem("Still busy with the last question");
        return;
    }
    switch (voice_net_state()) {
    case VOICE_NET_THINKING:
        if (phase == THINKING) break;
        enter(THINKING);
        voice_net_heard(words, VOICE_TEXT_CAP);
        draw_waiting("Thinking", words);
        break;
    case VOICE_NET_ANSWERED: {
        char* question = (char*)heap_caps_malloc(VOICE_TEXT_CAP, MALLOC_CAP_SPIRAM);
        if (question) voice_net_heard(question, VOICE_TEXT_CAP);
        voice_net_text(words, VOICE_TEXT_CAP);
        speaks = false;
        enter(ANSWER);
        stays_ms = voice_answer_ms(words);
        draw_answer(question ? question : "", words);
        heap_caps_free(question);
        return;
    }
    case VOICE_NET_FAILED:
        voice_net_text(words, VOICE_TEXT_CAP);
        voice_net_cancel();
        return problem(words);
    default:
        break;
    }
    pulse_dots(now);
}

static void tick_answer(uint32_t now) {
    const VoiceSpeech* s = voice_net_speech();
    if (!speaks && (s->have || s->complete)) {
        speaks = true;
        if (s->have) speech_hal_start(s);
    }
    if (speech_hal_playing() || !s->complete) phase_at = now;   // stays while it is read aloud
    if (now - phase_at >= stays_ms) close_voice();
}

void voice_tick(void) {
    voice_net_tick();
    if (phase == OFF) return;
    const uint32_t now = millis();
    // Someone is talking or reading: no sleep screen, no dark panel.
    if (phase != ANSWER || now - phase_at < stays_ms) idle_note_activity();
    // Back over anything raised since (the screensaver face), but under an update.
    lv_obj_t* top = lv_obj_get_parent(panel);
    if (!ota_ui_visible() && lv_obj_get_index(panel) != (int32_t)lv_obj_get_child_count(top) - 1)
        lv_obj_move_foreground(panel);
    if (tapped) {
        tapped = false;
        if (phase != LISTENING) {   // the thumb is busy: a brush of the screen isn't meant
            return close_voice();
        }
    }
    if (now - frame_at < FRAME_MS) return;
    frame_at = now;
    switch (phase) {
    case LISTENING: tick_listening(now); break;
    case SENDING:
    case THINKING:  tick_waiting(now); break;
    case ANSWER:    tick_answer(now); break;
    case PROBLEM:
        if (now - phase_at >= stays_ms) enter(OFF);
        break;
    case OFF: break;
    }
}

bool voice_visible(void) { return phase != OFF; }

void voice_relayout(void) {
    if (phase == OFF) return;
    if (phase == LISTENING) mic_hal_stop();
    close_voice();
}

// ---- QA ----

// `mic [seconds]` records and sends the raw 16 kHz mono samples (1..10 s; the
// screen stands still meanwhile).
static void send_mic(int seconds) {
    seconds = seconds < 1 ? 1 : seconds > 10 ? 10 : seconds;
    const uint32_t want = (uint32_t)seconds * MIC_RATE;
    if (phase != OFF || voice_net_uses_pcm() || !buffers() || !mic_hal_start(pcm, want)) {
        Serial.println("MIC_ERR");
        return;
    }
    const uint32_t t0 = millis();
    while (mic_hal_samples() < want && millis() - t0 < seconds * 1000u + 1000u) delay(10);
    const uint32_t n = mic_hal_stop();
    Serial.printf("MIC_START %d %lu\n", MIC_RATE, (unsigned long)(n * 2));
    Serial.flush();
    Serial.write((const uint8_t*)pcm, n * 2);
    Serial.flush();
    Serial.println("\nMIC_END");
}

bool voice_debug(const char* cmd) {
    if (strcmp(cmd, "mic") == 0 || strncmp(cmd, "mic ", 4) == 0) {
        send_mic(cmd[3] ? atoi(cmd + 4) : 3);
        return true;
    }
    if (strncmp(cmd, "voice", 5) != 0 || (cmd[5] && cmd[5] != ' ')) return false;
    const char* arg = cmd[5] ? cmd + 6 : "";
    if (strcmp(arg, "start") == 0) {
        idle_consume_wake_press();
        voice_press();
    } else if (strcmp(arg, "stop") == 0) {
        voice_release();
    } else if (strcmp(arg, "close") == 0) {
        voice_relayout();
    }
    Serial.printf("{\"voice\":\"%s\",\"wanted\":%s,\"online\":%s,\"speaking\":%s}\n", PHASE_NAMES[phase],
                  voice_net_wanted() ? "true" : "false", voice_net_online() ? "true" : "false",
                  speech_hal_playing() ? "true" : "false");
    return true;
}

#else

bool voice_press(void) { return false; }
void voice_release(void) {}
void voice_tick(void) {}
bool voice_visible(void) { return false; }
void voice_relayout(void) {}
bool voice_debug(const char*) { return false; }

#endif
