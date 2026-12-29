// The Wi-Fi usage source (wifi_source.h). In the board folder, not the shared
// code, so PlatformIO links the Wi-Fi libraries for this board only.
#include "../../wifi_source.h"
#include "../../wifi_payload.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <memory>

#if __has_include("../../secrets.h")
#include "../../secrets.h"
#define HAVE_SECRETS true
#else
#define HAVE_SECRETS false
#endif
#ifndef CLAWD_WIFI_SSID
#define CLAWD_WIFI_SSID ""
#endif
#ifndef CLAWD_WIFI_PASS
#define CLAWD_WIFI_PASS ""
#endif
#ifndef CLAWD_WIFI_SSID_2
#define CLAWD_WIFI_SSID_2 ""
#endif
#ifndef CLAWD_WIFI_PASS_2
#define CLAWD_WIFI_PASS_2 ""
#endif
#ifndef CLAWD_WIFI_SSID_3
#define CLAWD_WIFI_SSID_3 ""
#endif
#ifndef CLAWD_WIFI_PASS_3
#define CLAWD_WIFI_PASS_3 ""
#endif
#ifndef CLAWD_USAGE_URL
#define CLAWD_USAGE_URL ""
#endif
#ifndef CLAWD_BLUETOOTH
#define CLAWD_BLUETOOTH 1
#endif

#define NVS_NAMESPACE   "wifi_src"
#define JOIN_RETRY_MS   30000   // not joined after this long: start over
#define JOIN_NEXT_MS    15000   // ... or, with several networks, try the next one
#define JOIN_ABSENT_MS  3000    // ... sooner when the network isn't in range
#define TASK_STACK      10240   // a TLS handshake runs on it
#define TASK_TICK_MS    250

#define POLL_MS         60000
#define RETRY_MS        10000   // after a failed poll, so one failure doesn't turn the meters stale (90 s)
#define RETRY_FAST_MAX  3       // then back to POLL_MS
#define HTTP_TIMEOUT_MS 5000
#define TLS_TIMEOUT_S   10
#define BODY_CAP        2048

#define MAX_NETWORKS 3
struct WifiNetwork {
    char ssid[33];
    char pass[65];
};
struct WifiConfig {
    WifiNetwork net[MAX_NETWORKS];   // the first `nets` are set
    int  nets;
    char url[256];
    bool ble_off;
};
static WifiConfig cfg = {};   // written once by config_load(), before the task starts
static volatile uint8_t net_now = 0;   // the network being joined or in use; set by the network task

enum NetState : uint8_t { NET_OFF, NET_JOINING, NET_ONLINE };
static const char* const NET_NAMES[] = { "off", "joining", "online" };

// What the network task reports. The loop does the printing: a line from
// another task could land inside a `screenshot` dump.
struct NetReport {
    NetState state;
    uint8_t  drop_reason;    // wifi_err_reason_t of the last failed join or drop, 0 = none
    char     ip[16];
    uint32_t polls_ok, polls_failed;
    uint32_t last_ok_ms;     // millis() of the last good poll
    uint32_t took_ms;        // the last poll's duration
    int      http;           // its HTTP status; negative: HTTPClient's error; 0 = none
    char     err[48];        // why it failed, "" when it didn't
    uint32_t stack_free;     // the task's lowest free stack, bytes
};
static NetReport report = {};
static UsageData sample = {};         // the last good poll, under report_lock
static bool      sample_new = false;  // not taken by the loop yet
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
// what the firmware reads. A secrets.h without a network clears it.
static void config_load(void) {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) {
        Serial.println("Wi-Fi: NVS unavailable");
        return;
    }
    static const char* const SSIDS[MAX_NETWORKS]  = { CLAWD_WIFI_SSID, CLAWD_WIFI_SSID_2, CLAWD_WIFI_SSID_3 };
    static const char* const PASSES[MAX_NETWORKS] = { CLAWD_WIFI_PASS, CLAWD_WIFI_PASS_2, CLAWD_WIFI_PASS_3 };
    // The first network's keys are the ones boards seeded before there were several have.
    static const char* const SSID_KEYS[MAX_NETWORKS] = { "ssid", "ssid2", "ssid3" };
    static const char* const PASS_KEYS[MAX_NETWORKS] = { "pass", "pass2", "pass3" };
    if (CLAWD_WIFI_SSID[0]) {
        uint32_t seed = fnv1a(fnv1a(fnv1a(2166136261u, CLAWD_WIFI_SSID), CLAWD_WIFI_PASS), CLAWD_USAGE_URL);
        if (!CLAWD_BLUETOOTH) seed = fnv1a(seed, "ble_off");
        for (int i = 1; i < MAX_NETWORKS; i++)
            if (SSIDS[i][0]) seed = fnv1a(fnv1a(fnv1a(seed, SSID_KEYS[i]), SSIDS[i]), PASSES[i]);
        if (!prefs.isKey("seed") || prefs.getUInt("seed") != seed) {
            for (int i = 0; i < MAX_NETWORKS; i++) {
                prefs.putString(SSID_KEYS[i], SSIDS[i]);
                prefs.putString(PASS_KEYS[i], PASSES[i]);
            }
            prefs.putString("url", CLAWD_USAGE_URL);
            prefs.putBool("ble_off", !CLAWD_BLUETOOTH);
            prefs.putUInt("seed", seed);
            Serial.println("Wi-Fi: settings from secrets.h saved to NVS");
        }
    } else if (HAVE_SECRETS && prefs.isKey("ssid")) {
        prefs.clear();
        Serial.println("Wi-Fi: secrets.h names no network, saved settings cleared");
    }
    for (int i = 0; i < MAX_NETWORKS; i++) {
        WifiNetwork n = {};
        if (prefs.isKey(SSID_KEYS[i])) prefs.getString(SSID_KEYS[i], n.ssid, sizeof(n.ssid));
        if (prefs.isKey(PASS_KEYS[i])) prefs.getString(PASS_KEYS[i], n.pass, sizeof(n.pass));
        if (n.ssid[0]) cfg.net[cfg.nets++] = n;
    }
    if (prefs.isKey("url"))  prefs.getString("url", cfg.url, sizeof(cfg.url));
    if (prefs.isKey("ble_off")) cfg.ble_off = prefs.getBool("ble_off");
    // getString() leaves a value that doesn't fit empty.
    if (!cfg.url[0] && prefs.isKey("url") && prefs.getString("url").length() >= sizeof(cfg.url))
        Serial.printf("Wi-Fi: the URL is longer than %u characters\n", (unsigned)sizeof(cfg.url) - 1);
    prefs.end();
}

// ---- Network task ----

static void join(void) {
    WiFi.disconnect();
    const WifiNetwork& n = cfg.net[net_now];
    WiFi.begin(n.ssid, n.pass[0] ? n.pass : nullptr);
}

// The body of a GET, NUL-terminated in `body`; false with r->err set.
static bool fetch(char* body, NetReport* r) {
    std::unique_ptr<NetworkClient> client;
    if (strncasecmp(cfg.url, "https://", 8) == 0) {
        // The core's CA bundle: public certificates verify, self-signed ones fail.
        extern const uint8_t ca_start[] asm("_binary_x509_crt_bundle_start");
        extern const uint8_t ca_end[] asm("_binary_x509_crt_bundle_end");
        NetworkClientSecure* tls = new NetworkClientSecure();
        tls->setCACertBundle(ca_start, ca_end - ca_start);
        tls->setHandshakeTimeout(TLS_TIMEOUT_S);
        client.reset(tls);
    } else if (strncasecmp(cfg.url, "http://", 7) == 0) {
        client.reset(new NetworkClient());
    } else {
        strlcpy(r->err, "the URL needs http:// or https://", sizeof(r->err));
        return false;
    }

    HTTPClient http;   // declared after `client`: it goes first
    http.setConnectTimeout(HTTP_TIMEOUT_MS);
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setReuse(false);
    http.useHTTP10(true);   // no chunked replies: the stream is the body
    http.setUserAgent("clawdmeter");
    if (!http.begin(*client, cfg.url)) {
        strlcpy(r->err, "bad URL", sizeof(r->err));
        return false;
    }
    http.addHeader("Accept", "application/json");
    r->http = http.GET();
    if (r->http != HTTP_CODE_OK) {
        if (r->http < 0) strlcpy(r->err, HTTPClient::errorToString(r->http).c_str(), sizeof(r->err));
        else snprintf(r->err, sizeof(r->err), "HTTP %d", r->http);
        http.end();
        return false;
    }

    // Read by hand: getString() would take a reply of any size.
    const int size = http.getSize();   // -1 = until the server closes
    NetworkClient& in = http.getStream();
    size_t n = 0;
    const uint32_t started = millis();
    bool timed_out = false;
    while (n < BODY_CAP - 1 && (size < 0 || n < (size_t)size)) {
        const int avail = in.available();
        if (avail > 0) {
            const int got = in.read((uint8_t*)body + n, min((size_t)avail, (size_t)(BODY_CAP - 1 - n)));
            if (got > 0) n += got;
        } else if (!in.connected()) {
            break;
        } else {
            delay(5);
        }
        if (millis() - started >= HTTP_TIMEOUT_MS) {
            timed_out = true;
            break;
        }
    }
    body[n] = '\0';
    http.end();
    if (timed_out || (size >= 0 && n < (size_t)size && n < BODY_CAP - 1)) {
        strlcpy(r->err, "reply cut short", sizeof(r->err));
        return false;
    }
    if (n >= BODY_CAP - 1) {
        strlcpy(r->err, "reply too large", sizeof(r->err));
        return false;
    }
    return true;
}

// One poll into `sample`; true when it brought usage.
static bool poll(char* body) {
    static char last_updated[40] = "";
    NetReport r = report_get();
    r.http = 0;
    r.err[0] = '\0';
    const uint32_t started = millis();
    UsageData d;
    char updated[sizeof(last_updated)];
    bool ok = fetch(body, &r);
    if (ok) {
        const char* why = nullptr;
        ok = wifi_payload_parse(body, &d, updated, sizeof(updated), &why);
        if (!ok) strlcpy(r.err, why ? why : "bad JSON", sizeof(r.err));
    }
    r.took_ms = millis() - started;
    r.stack_free = uxTaskGetStackHighWaterMark(nullptr);
    if (ok) {
        // The same timestamp again: the server repeats its last reading, which
        // the rate math must not take for a new one (as `rp` over BLE).
        d.replay = updated[0] && strcmp(updated, last_updated) == 0;
        memcpy(last_updated, updated, sizeof(last_updated));
        r.polls_ok++;
        r.last_ok_ms = millis();
    } else {
        r.polls_failed++;
    }
    portENTER_CRITICAL(&report_lock);
    report = r;
    if (ok) {
        // An untaken new reading stays one when a repeat replaces it.
        if (sample_new && !sample.replay) d.replay = false;
        sample = d;
        sample_new = true;
    }
    portEXIT_CRITICAL(&report_lock);
    return ok;
}

static void net_task(void*) {
    WiFi.persistent(false);   // the credentials live in NVS_NAMESPACE only
    WiFi.setHostname("clawdmeter");
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
        const uint8_t why = info.wifi_sta_disconnected.reason;
        if (why != WIFI_REASON_ASSOC_LEAVE) drop_reason = why;   // that one is join() starting over
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.mode(WIFI_STA);
    // Modem sleep stays on (the default): the radio is shared with BLE, and
    // turning it off with Bluetooth running aborts.
    WiFi.setAutoReconnect(true);
    join();

    char* body = (char*)heap_caps_malloc_prefer(BODY_CAP, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
    uint32_t join_started = millis();
    uint32_t last_poll = 0, poll_wait = 0;
    int failures = 0;
    for (;;) {
        NetReport r = report_get();
        if (WiFi.status() == WL_CONNECTED) {
            if (r.state != NET_ONLINE) {
                r.state = NET_ONLINE;
                r.drop_reason = 0;
                drop_reason = 0;
                strlcpy(r.ip, WiFi.localIP().toString().c_str(), sizeof(r.ip));
                report_set(r);
                poll_wait = 0;   // joined: poll now
                failures = 0;
            }
            if (body && cfg.url[0] && millis() - last_poll >= poll_wait) {
                failures = poll(body) ? 0 : failures + 1;
                last_poll = millis();
                poll_wait = failures && failures <= RETRY_FAST_MAX ? RETRY_MS : POLL_MS;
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
            const uint32_t patience = cfg.nets == 1 ? JOIN_RETRY_MS
                                    : why == WIFI_REASON_NO_AP_FOUND ? JOIN_ABSENT_MS : JOIN_NEXT_MS;
            if (millis() - join_started >= patience) {
                net_now = (net_now + 1) % cfg.nets;
                drop_reason = 0;   // the last network's
                join_started = millis();
                join();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TASK_TICK_MS));
    }
}

// ---- Loop side ----

bool wifi_source_only(void) {
    config_load();
    return cfg.ble_off && cfg.nets && cfg.url[0];   // never without any source
}

void wifi_source_init(void) {
    config_load();
    if (!cfg.nets) {
        Serial.println("Wi-Fi: not set up (firmware/src/secrets.example.h), BLE only");
        return;
    }
    print_heap("before Wi-Fi");
    NetReport r = {};
    r.state = NET_JOINING;
    report_set(r);
    // Core 0, with the radio stacks; the loop draws on core 1.
    if (xTaskCreatePinnedToCore(net_task, "wifi_src", TASK_STACK, nullptr, 1, nullptr, 0) != pdPASS) {
        Serial.println("Wi-Fi: no memory for its task");
        report_set(NetReport{});
        return;
    }
    Serial.printf("Wi-Fi: joining \"%s\"%s\n", cfg.net[0].ssid, cfg.nets > 1 ? " or another saved network" : "");
    if (!cfg.url[0]) Serial.println("Wi-Fi: no server URL (CLAWD_USAGE_URL), nothing to poll");
}

void wifi_source_tick(void) {
    static NetReport seen = {};
    static bool heap_reported = false;
    const NetReport r = report_get();
    if (r.state == NET_ONLINE && seen.state != NET_ONLINE) {
        Serial.printf("Wi-Fi: online on \"%s\", %s, %d dBm\n", cfg.net[net_now].ssid, r.ip, (int)WiFi.RSSI());
        if (!heap_reported) print_heap(wifi_source_only() ? "with Wi-Fi" : "with BLE + Wi-Fi");
        heap_reported = true;
    } else if (r.state == NET_JOINING && r.drop_reason && r.drop_reason != seen.drop_reason) {
        Serial.printf("Wi-Fi: not connected to \"%s\" (%s), retrying\n", cfg.net[net_now].ssid,
                      WiFi.disconnectReasonName((wifi_err_reason_t)r.drop_reason));
    }
    if (r.polls_ok != seen.polls_ok) {
        portENTER_CRITICAL(&report_lock);
        const UsageData d = sample;
        portEXIT_CRITICAL(&report_lock);
        Serial.printf("Wi-Fi: usage %.0f%% / %.0f%%, resets in %d / %d min%s (%lu ms)\n", d.session_pct, d.weekly_pct,
                      d.session_reset_mins, d.weekly_reset_mins, d.replay ? ", unchanged" : "", (unsigned long)r.took_ms);
        if (r.polls_ok == 1) print_heap("after the first poll");
    }
    if (r.polls_failed != seen.polls_failed) Serial.printf("Wi-Fi: poll failed: %s\n", r.err);
    seen = r;
}

bool wifi_source_take(UsageData* out, uint32_t max_age_ms) {
    bool ok = false;
    portENTER_CRITICAL(&report_lock);
    if (sample_new) {
        sample_new = false;
        if (millis() - report.last_ok_ms < max_age_ms) {
            *out = sample;
            ok = true;
        }
    }
    portEXIT_CRITICAL(&report_lock);
    return ok;
}

bool wifi_source_has_fed(void) {
    static bool fed = false;
    if (!fed) fed = report_get().polls_ok > 0;
    return fed;
}

void wifi_source_print_status(void) {
    const NetReport r = report_get();
    char ssid[sizeof(WifiNetwork::ssid)];
    strlcpy(ssid, cfg.net[net_now].ssid, sizeof(ssid));
    for (char* c = ssid; *c; c++)
        if (*c == '"' || *c == '\\' || (uint8_t)*c < 0x20) *c = '?';   // keep the JSON valid
    Serial.printf("{\"wifi\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"reason\":%u,"
                  "\"url\":%s,\"ok\":%lu,\"failed\":%lu,\"http\":%d,\"err\":\"%s\",\"age_s\":%ld,\"stack_free\":%lu,"
                  "\"internal_free\":%u,\"internal_largest\":%u,\"internal_min\":%u,\"psram_free\":%u}\n",
                  NET_NAMES[r.state], ssid, r.ip, r.state == NET_ONLINE ? (int)WiFi.RSSI() : 0,
                  (unsigned)r.drop_reason,
                  cfg.url[0] ? "true" : "false", (unsigned long)r.polls_ok, (unsigned long)r.polls_failed, r.http, r.err,
                  r.polls_ok ? (long)((millis() - r.last_ok_ms) / 1000) : -1L, (unsigned long)r.stack_free,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
