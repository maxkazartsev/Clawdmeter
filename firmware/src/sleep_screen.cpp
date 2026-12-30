#include "sleep_screen.h"

#if defined(BOARD_HAS_SLEEP_SCREEN) && BOARD_HAS_SLEEP_SCREEN

#include "clawd_anim.h"
#include "clawd_director.h"
#include "display_geometry.h"
#include "idle.h"
#include "idle_cfg.h"
#include "minimal_mode.h"
#include "ota_ui.h"
#include "sleep_model.h"
#include "wall_clock.h"
#include <Arduino.h>
#include <lvgl.h>

LV_FONT_DECLARE(font_tiempos_136);
LV_FONT_DECLARE(font_styrene_28);

// Clawd asleep is an official frame, untouched: the blink in "pointing", where
// he has sunk onto his legs with his eyes shut. Its cells are drawn as
// rectangles, so a breath can stretch him by single pixels and stay crisp.
#define SLEEP_ANIM   "pointing"
#define SLEEP_FRAME  12

// Laid out on a 480 px square, scaled by the shorter side.
#define CLOCK_Y      62
#define DATE_Y       178
#define CLAWD_CELL   8
#define CLAWD_FEET_Y 408
#define BREATH_PX    6      // how much taller a full breath makes him
#define TICK_MS      60     // slow movements: no need for more
#define MIN_SIDE     400

// The clock, the date and the z's: light whatever the meters' palette, whose
// text can be near-black, as the background here is always black.
#define LIGHT        lv_color_hex(0xFAF9F5)

// Shares of these colours; the panel is dimmed on top (idle_cfg.h).
#define CLOCK_OPA    LV_OPA_50
#define DATE_OPA     LV_OPA_40
#define CLAWD_OPA    LV_OPA_60
#define Z_OPA        LV_OPA_50

enum Phase { AWAKE, LEAVING, ASLEEP };
static Phase     phase = AWAKE;
static uint32_t  after_ms = SLEEP_SCREEN_AFTER_MS;
static lv_obj_t* meters = nullptr;    // the screen to go back to
static lv_obj_t* screen = nullptr;    // exists only while it is shown
static lv_obj_t* clock_label = nullptr;
static lv_obj_t* date_label = nullptr;
static lv_obj_t* clawd = nullptr;
static lv_obj_t* zs[SLEEP_Z_COUNT] = {};
static uint32_t  since = 0, ticked = 0;
static long      shown_minute = -1;
static int       breath_px = 0;
static int       cell = CLAWD_CELL, side = 480;

static int S(int v) { return v * side / 480; }
static lv_color_t dimmed(lv_color_t c, lv_opa_t share) { return lv_color_mix(c, lv_color_black(), share); }

// The part of the frame that holds him, in cells.
struct Crop { int x1, y1, x2, y2; };
static const ClawdAnim* anim = nullptr;
static Crop crop;

static bool load_frame(void) {
    anim = clawd_anim(SLEEP_ANIM);
    if (!anim || anim->frame_count <= SLEEP_FRAME) return false;
    const uint8_t* f = clawd_frame(anim, SLEEP_FRAME);
    crop = { anim->w, anim->h, -1, -1 };
    for (int y = 0; y < anim->h; y++)
        for (int x = 0; x < anim->w; x++) {
            if (!f[y * anim->w + x]) continue;
            crop.x1 = LV_MIN(crop.x1, x); crop.x2 = LV_MAX(crop.x2, x);
            crop.y1 = LV_MIN(crop.y1, y); crop.y2 = LV_MAX(crop.y2, y);
        }
    return crop.x2 >= 0;
}

static void fill(lv_layer_t* layer, lv_color_t c, lv_opa_t opa, int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.bg_opa = opa;
    const lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_rect(layer, &d, &a);
}

// His feet stay put; a breath spreads its pixels over his rows.
static void draw_clawd(lv_event_t* e) {
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t box;
    lv_obj_get_coords(clawd, &box);
    const uint8_t* f = clawd_frame(anim, SLEEP_FRAME);
    const int rows = crop.y2 - crop.y1 + 1, height = rows * cell + breath_px;
    for (int r = 0; r < rows; r++) {
        const int32_t y1 = box.y2 + 1 - (rows - r) * height / rows;
        const int32_t y2 = box.y2 - (rows - r - 1) * height / rows;
        const uint8_t* row = &f[(crop.y1 + r) * anim->w];
        for (int x = crop.x1; x <= crop.x2;) {
            const uint8_t v = row[x];
            int end = x + 1;
            while (end <= crop.x2 && row[end] == v) end++;
            const uint16_t p = v ? anim->palette[v] : 0;
            if (p) {   // his eyes are black, as the screen is
                const lv_color_t c = lv_color_make((p >> 11) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3);
                fill(layer, dimmed(c, CLAWD_OPA), LV_OPA_COVER, box.x1 + (x - crop.x1) * cell, y1,
                     box.x1 + (end - crop.x1) * cell - 1, y2);
            }
            x = end;
        }
    }
}

// A "z" in his own pixels: a bar, the diagonal, a bar.
static const int Z_CELLS = 5;
static void draw_z(lv_event_t* e) {
    lv_obj_t* o = (lv_obj_t*)lv_event_get_target(e);
    lv_area_t b;
    lv_obj_get_coords(o, &b);
    const int u = lv_area_get_width(&b) / Z_CELLS;
    const lv_opa_t opa = (lv_opa_t)(uintptr_t)lv_obj_get_user_data(o);
    if (!opa) return;
    lv_layer_t* layer = lv_event_get_layer(e);
    const lv_color_t c = lv_color_mix(dimmed(LIGHT, Z_OPA), lv_color_black(), opa);
    fill(layer, c, LV_OPA_COVER, b.x1, b.y1, b.x1 + Z_CELLS * u - 1, b.y1 + u - 1);
    for (int i = 1; i < Z_CELLS - 1; i++)
        fill(layer, c, LV_OPA_COVER, b.x1 + (Z_CELLS - 1 - i) * u, b.y1 + i * u,
             b.x1 + (Z_CELLS - i) * u - 1, b.y1 + (i + 1) * u - 1);
    fill(layer, c, LV_OPA_COVER, b.x1, b.y1 + (Z_CELLS - 1) * u, b.x1 + Z_CELLS * u - 1, b.y1 + Z_CELLS * u - 1);
}

static lv_obj_t* plain(lv_obj_t* parent, int w, int h, lv_event_cb_t draw) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    if (draw) lv_obj_add_event_cb(o, draw, LV_EVENT_DRAW_MAIN, nullptr);
    return o;
}

static lv_obj_t* label(const lv_font_t* font, lv_opa_t share) {
    lv_obj_t* l = lv_label_create(screen);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, dimmed(LIGHT, share), 0);
    lv_label_set_text(l, "");
    return l;
}

static void place(uint32_t ms) {
    // The clock, and with it a step of the whole picture, once a minute.
    // Without a time only Clawd shows: never a made-up one.
    const long now = wall_clock_now();
    const long minute = now ? now / 60 : (long)(ms / 60000);
    static int sx = 0, sy = 0;
    if (minute != shown_minute) {
        shown_minute = minute;
        sleep_shift((uint32_t)minute, &sx, &sy);
        sx = S(sx * 4);
        sy = S(sy * 4);
        SleepClockText t;
        sleep_clock_text(now, wall_clock_format(), &t);
        lv_label_set_text(clock_label, t.time);
        lv_label_set_text(date_label, t.date);
        lv_obj_align(clock_label, LV_ALIGN_TOP_MID, sx, S(CLOCK_Y) + sy);
        lv_obj_align(date_label, LV_ALIGN_TOP_MID, sx, S(DATE_Y) + sy);
        lv_obj_align(clawd, LV_ALIGN_TOP_MID, sx, S(CLAWD_FEET_Y) + sy - lv_obj_get_style_height(clawd, LV_PART_MAIN));
    }

    const int breath = sleep_breath_permille(ms) * S(BREATH_PX) / 1000;
    if (breath != breath_px) {
        breath_px = breath;
        lv_obj_invalidate(clawd);
    }

    // They leave from beside his head and climb away to the right.
    static const int ZX[SLEEP_Z_COUNT] = { 78, 106, 142 }, ZY[SLEEP_Z_COUNT] = { 276, 250, 212 };
    for (int i = 0; i < SLEEP_Z_COUNT; i++) {
        const SleepZ z = sleep_z(i, ms);
        if ((lv_opa_t)(uintptr_t)lv_obj_get_user_data(zs[i]) != z.opa) {
            lv_obj_set_user_data(zs[i], (void*)(uintptr_t)z.opa);
            lv_obj_invalidate(zs[i]);
        }
        const int w = lv_obj_get_style_width(zs[i], LV_PART_MAIN);
        lv_obj_align(zs[i], LV_ALIGN_TOP_MID, sx + S(ZX[i]) + w / 2, S(ZY[i]) + sy - z.rise * S(14) / 1000);
    }
}

static void open(void) {
    const DisplayGeometry g = display_geometry();
    side = LV_MIN(g.width, g.height);
    cell = S(CLAWD_CELL);
    meters = lv_screen_active();
    screen = lv_obj_create(nullptr);
    lv_obj_remove_style_all(screen);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    clock_label = label(&font_tiempos_136, CLOCK_OPA);
    date_label = label(&font_styrene_28, DATE_OPA);
    clawd = plain(screen, (crop.x2 - crop.x1 + 1) * cell, (crop.y2 - crop.y1 + 1) * cell + S(BREATH_PX), draw_clawd);
    static const int Z_PX[SLEEP_Z_COUNT] = { 3, 4, 6 };
    for (int i = 0; i < SLEEP_Z_COUNT; i++) {
        zs[i] = plain(screen, Z_CELLS * S(Z_PX[i]), Z_CELLS * S(Z_PX[i]), draw_z);
        lv_obj_set_user_data(zs[i], nullptr);
    }
    since = ticked = millis();
    shown_minute = -1;
    breath_px = 0;
    place(0);
    lv_screen_load(screen);
    phase = ASLEEP;
    Serial.println("sleep screen: on");
}

void sleep_screen_close(void) {
    if (phase == AWAKE) return;
    if (phase == ASLEEP) {
        lv_screen_load(meters);
        lv_obj_delete(screen);
        screen = nullptr;
        Serial.printf("sleep screen: off (%s)\n", idle_disturbed_by());
    }
    phase = AWAKE;
    idle_set_blank(false);
    idle_set_resting(false);
    director_sleep(false);
}

void sleep_screen_init(void) {
    const DisplayGeometry g = display_geometry();
    if (minimal_mode() || LV_MIN(g.width, g.height) < MIN_SIDE || !load_frame()) after_ms = 0;
}

void sleep_screen_tick(void) {
    const bool wanted = after_ms && idle_undisturbed_ms() >= after_ms && !ota_ui_visible();
    switch (phase) {
    case AWAKE:
        // Whatever Clawd is doing ends first, then the panel fades to black.
        if (!wanted) { director_sleep(false); break; }
        if (!director_sleep(true)) break;
        idle_set_blank(true);
        phase = LEAVING;
        break;
    case LEAVING:
        if (!wanted) { sleep_screen_close(); break; }
        if (!idle_is_dark()) break;
        open();
        idle_set_resting(true);
        idle_set_blank(false);
        break;
    case ASLEEP:
        if (!wanted) { sleep_screen_close(); break; }
        if (millis() - ticked < TICK_MS || idle_is_dark()) break;
        ticked = millis();
        place(ticked - since);
        break;
    }
}

bool     sleep_screen_visible(void) { return phase == ASLEEP; }
uint32_t sleep_screen_after(void) { return after_ms; }
void     sleep_screen_set_after(uint32_t ms) {
    after_ms = ms;
    if (ms) sleep_screen_init();   // still never where it doesn't fit
}

#else

void     sleep_screen_init(void) {}
void     sleep_screen_tick(void) {}
bool     sleep_screen_visible(void) { return false; }
void     sleep_screen_close(void) {}
void     sleep_screen_set_after(uint32_t) {}
uint32_t sleep_screen_after(void) { return 0; }

#endif
