// The Wi-Fi usage source (wifi_source.h). In the board folder, not the shared
// code, so PlatformIO links the Wi-Fi libraries for this board only.
#include "../../wifi_source.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#if __has_include("../../secrets.h")
#include "../../secrets.h"
#endif
#ifndef CLAWD_WIFI_SSID
#define CLAWD_WIFI_SSID ""
#endif
#ifndef CLAWD_WIFI_PASS
#define CLAWD_WIFI_PASS ""
#endif
#ifndef CLAWD_USAGE_URL
#define CLAWD_USAGE_URL ""
#endif

#define NVS_NAMESPACE   "wifi_src"
#define JOIN_RETRY_MS   30000   // not joined after this long: start over
#define TASK_STACK      8192
#define TASK_TICK_MS    250

struct WifiConfig {
    char ssid[33];
    char pass[65];
    char url[256];
};
static WifiConfig cfg = {};   // written once in init, before the task starts

enum NetState : uint8_t { NET_OFF, NET_JOINING, NET_ONLINE };
static const char* const NET_NAMES[] = { "off", "joining", "online" };

// What the network task reports. The loop does the printing: a line from
// another task could land inside a `screenshot` dump.
struct NetReport {
    NetState state;
    uint8_t  drop_reason;    // wifi_err_reason_t of the last failed join or drop, 0 = none
    char     ip[16];
};
static NetReport report = {};
static portMUX_TYPE report_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t drop_reason = 0;   // set by the Wi-Fi event task

static NetReport report_get(void) {
    portENTER_CRITICAL(&report_lock);
    const NetReport r = report;
    portEXIT_CRITICAL(&report_lock);
    return r;
}

static void report_set(const NetReport& r) {
    portENTER_CRITICAL(&report_lock);
    report = r;
    portEXIT_CRITICAL(&report_lock);
}

static void print_heap(const char* when) {
    Serial.printf("Heap %s: internal %u free (largest block %u, lowest %u), PSRAM %u free\n", when,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

// ---- Credentials ----

static uint32_t fnv1a(uint32_t h, const char* s) {
    do { h = (h ^ (uint8_t)*s) * 16777619u; } while (*s++);   // the NUL too: "ab","c" != "a","bc"
    return h;
}

// secrets.h seeds NVS when it differs from the one that seeded it last; NVS is
// what the firmware reads.
static void config_load(void) {
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) {
        Serial.println("Wi-Fi: NVS unavailable");
        return;
    }
    if (CLAWD_WIFI_SSID[0]) {
        const uint32_t seed = fnv1a(fnv1a(fnv1a(2166136261u, CLAWD_WIFI_SSID), CLAWD_WIFI_PASS), CLAWD_USAGE_URL);
        if (!prefs.isKey("seed") || prefs.getUInt("seed") != seed) {
            prefs.putString("ssid", CLAWD_WIFI_SSID);
            prefs.putString("pass", CLAWD_WIFI_PASS);
            prefs.putString("url", CLAWD_USAGE_URL);
            prefs.putUInt("seed", seed);
            Serial.println("Wi-Fi: settings from secrets.h saved to NVS");
        }
    }
    if (prefs.isKey("ssid")) prefs.getString("ssid", cfg.ssid, sizeof(cfg.ssid));
    if (prefs.isKey("pass")) prefs.getString("pass", cfg.pass, sizeof(cfg.pass));
    if (prefs.isKey("url"))  prefs.getString("url", cfg.url, sizeof(cfg.url));
    prefs.end();
}

// ---- Network task ----

static void join(void) {
    WiFi.disconnect();
    WiFi.begin(cfg.ssid, cfg.pass[0] ? cfg.pass : nullptr);
}

static void net_task(void*) {
    WiFi.persistent(false);   // the credentials live in NVS_NAMESPACE only
    WiFi.setHostname("clawdmeter");
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
        drop_reason = info.wifi_sta_disconnected.reason;
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.mode(WIFI_STA);
    // Modem sleep stays on (the default): the radio is shared with BLE, and
    // turning it off with Bluetooth running aborts.
    WiFi.setAutoReconnect(true);
    join();

    uint32_t join_started = millis();
    for (;;) {
        NetReport r = report_get();
        if (WiFi.status() == WL_CONNECTED) {
            if (r.state != NET_ONLINE) {
                r.state = NET_ONLINE;
                r.drop_reason = 0;
                drop_reason = 0;
                strlcpy(r.ip, WiFi.localIP().toString().c_str(), sizeof(r.ip));
                report_set(r);
            }
        } else {
            const uint8_t why = drop_reason;
            if (r.state != NET_JOINING || r.drop_reason != why) {
                if (r.state == NET_ONLINE) join_started = millis();
                r.state = NET_JOINING;
                r.drop_reason = why;
                r.ip[0] = '\0';
                report_set(r);
            }
            // Auto-reconnect gives up on some failures (a wrong password, an
            // access point that is switched off).
            if (millis() - join_started >= JOIN_RETRY_MS) {
                join_started = millis();
                join();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TASK_TICK_MS));
    }
}

// ---- Loop side ----

void wifi_source_init(void) {
    config_load();
    if (!cfg.ssid[0]) {
        Serial.println("Wi-Fi: not set up (firmware/src/secrets.example.h), BLE only");
        return;
    }
    print_heap("before Wi-Fi");
    NetReport r = {};
    r.state = NET_JOINING;
    report_set(r);
    // Core 0, with the radio stacks; the loop draws on core 1.
    if (xTaskCreatePinnedToCore(net_task, "wifi_src", TASK_STACK, nullptr, 1, nullptr, 0) != pdPASS) {
        Serial.println("Wi-Fi: no memory for its task, BLE only");
        report_set(NetReport{});
        return;
    }
    Serial.printf("Wi-Fi: joining \"%s\"\n", cfg.ssid);
}

void wifi_source_tick(void) {
    static NetReport seen = {};
    static bool heap_reported = false;
    const NetReport r = report_get();
    if (r.state == NET_ONLINE && seen.state != NET_ONLINE) {
        Serial.printf("Wi-Fi: online, %s, %d dBm\n", r.ip, (int)WiFi.RSSI());
        if (!heap_reported) print_heap("with BLE + Wi-Fi");
        heap_reported = true;
    } else if (r.state == NET_JOINING && r.drop_reason && r.drop_reason != seen.drop_reason) {
        Serial.printf("Wi-Fi: not connected (%s), retrying\n",
                      WiFi.disconnectReasonName((wifi_err_reason_t)r.drop_reason));
    }
    seen = r;
}

void wifi_source_print_status(void) {
    const NetReport r = report_get();
    Serial.printf("{\"wifi\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"reason\":%u,"
                  "\"internal_free\":%u,\"internal_largest\":%u,\"internal_min\":%u,\"psram_free\":%u}\n",
                  NET_NAMES[r.state], cfg.ssid, r.ip, r.state == NET_ONLINE ? (int)WiFi.RSSI() : 0,
                  (unsigned)r.drop_reason,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
