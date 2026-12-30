// The Wi-Fi usage source (wifi_source.h). In the board folder, not the shared
// code, so PlatformIO links the Wi-Fi libraries for this board only.
#include "../../wifi_source.h"
#include "../../wifi_payload.h"
#include "../../sleep_model.h"
#include "wifi_url.h"
#include <Arduino.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_sntp.h>
#include <atomic>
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
#ifndef CLAWD_TIMEZONE
#define CLAWD_TIMEZONE ""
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

#define SEEDED_NETWORKS 3   // from secrets.h
#define ADDED_NETWORKS  3   // picked on the setup page, newest first
#define MAX_NETWORKS    (SEEDED_NETWORKS + ADDED_NETWORKS)
struct WifiNetwork {
    char ssid[33];
    char pass[65];
};
struct WifiConfig {
    WifiNetwork seeded[SEEDED_NETWORKS], added[ADDED_NETWORKS];
    WifiNetwork net[MAX_NETWORKS];   // both without gaps, `added` first: the order to try them in
    int  nets;
    char url[256];
    char tz[48];   // POSIX form, "" = the network doesn't set the clock
    bool ble_off;
};
static WifiConfig cfg = {};   // config_load() fills it before the network task starts, then only that task uses the networks
static int net_now = 0;       // the network being joined or in use; the network task's

enum NetState : uint8_t { NET_OFF, NET_JOINING, NET_ONLINE };
static const char* const NET_NAMES[] = { "off", "joining", "online" };

// What the network task reports. The loop does the printing: a line from
// another task could land inside a `screenshot` dump.
struct NetReport {
    NetState state;
    uint8_t  drop_reason;    // wifi_err_reason_t of the last failed join or drop, 0 = none
    char     ip[16];
    char     ssid[33];       // the network being joined or in use
    uint32_t setup_rev;      // wifi_source_setup()
    WifiSetup setup;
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
static volatile bool setup_toggled = false;   // wifi_source_setup_toggle()
static std::atomic<uint32_t> setup_uses{0};   // wifi_source_setup_uses()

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

// The first network's keys are the ones boards seeded before there were several have.
static const char* const SSID_KEYS[SEEDED_NETWORKS] = { "ssid", "ssid2", "ssid3" };
static const char* const PASS_KEYS[SEEDED_NETWORKS] = { "pass", "pass2", "pass3" };
static const char* const ADDED_SSID_KEYS[ADDED_NETWORKS] = { "a_ssid1", "a_ssid2", "a_ssid3" };
static const char* const ADDED_PASS_KEYS[ADDED_NETWORKS] = { "a_pass1", "a_pass2", "a_pass3" };

static WifiNetwork network_load(Preferences& prefs, const char* ssid_key, const char* pass_key) {
    WifiNetwork n = {};
    if (prefs.isKey(ssid_key)) prefs.getString(ssid_key, n.ssid, sizeof(n.ssid));
    if (prefs.isKey(pass_key)) prefs.getString(pass_key, n.pass, sizeof(n.pass));
    return n;
}

// cfg.net from the two lists. The same name with another password stays: either
// one may be the wrong or the old one.
static void networks_merge(void) {
    cfg.nets = 0;
    auto take = [](const WifiNetwork& n) {
        if (!n.ssid[0]) return;
        for (int i = 0; i < cfg.nets; i++)
            if (strcmp(cfg.net[i].ssid, n.ssid) == 0 && strcmp(cfg.net[i].pass, n.pass) == 0) return;
        cfg.net[cfg.nets++] = n;
    };
    for (const WifiNetwork& n : cfg.added) take(n);
    for (const WifiNetwork& n : cfg.seeded) take(n);
}

// A network from the setup page, first from now on.
static void network_add(const WifiNetwork& n) {
    int at = 0;
    while (at < ADDED_NETWORKS - 1 && strcmp(cfg.added[at].ssid, n.ssid) != 0) at++;
    for (; at > 0; at--) cfg.added[at] = cfg.added[at - 1];
    cfg.added[0] = n;
    networks_merge();
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) return;
    for (int i = 0; i < ADDED_NETWORKS; i++) {
        prefs.putString(ADDED_SSID_KEYS[i], cfg.added[i].ssid);
        prefs.putString(ADDED_PASS_KEYS[i], cfg.added[i].pass);
    }
    prefs.end();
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
    static const char* const SSIDS[SEEDED_NETWORKS]  = { CLAWD_WIFI_SSID, CLAWD_WIFI_SSID_2, CLAWD_WIFI_SSID_3 };
    static const char* const PASSES[SEEDED_NETWORKS] = { CLAWD_WIFI_PASS, CLAWD_WIFI_PASS_2, CLAWD_WIFI_PASS_3 };
    if (CLAWD_WIFI_SSID[0]) {
        uint32_t seed = fnv1a(fnv1a(fnv1a(2166136261u, CLAWD_WIFI_SSID), CLAWD_WIFI_PASS), CLAWD_USAGE_URL);
        if (!CLAWD_BLUETOOTH) seed = fnv1a(seed, "ble_off");
        if (CLAWD_TIMEZONE[0]) seed = fnv1a(fnv1a(seed, "tz"), CLAWD_TIMEZONE);
        for (int i = 1; i < SEEDED_NETWORKS; i++)
            if (SSIDS[i][0]) seed = fnv1a(fnv1a(fnv1a(seed, SSID_KEYS[i]), SSIDS[i]), PASSES[i]);
        if (!prefs.isKey("seed") || prefs.getUInt("seed") != seed) {
            for (int i = 0; i < SEEDED_NETWORKS; i++) {
                prefs.putString(SSID_KEYS[i], SSIDS[i]);
                prefs.putString(PASS_KEYS[i], PASSES[i]);
            }
            prefs.putString("url", CLAWD_USAGE_URL);
            prefs.putString("tz", CLAWD_TIMEZONE);
            prefs.putBool("ble_off", !CLAWD_BLUETOOTH);
            prefs.putUInt("seed", seed);
            Serial.println("Wi-Fi: settings from secrets.h saved to NVS");
        }
    } else if (HAVE_SECRETS && prefs.isKey("ssid")) {
        prefs.clear();
        Serial.println("Wi-Fi: secrets.h names no network, saved settings cleared");
    }
    for (int i = 0; i < SEEDED_NETWORKS; i++) cfg.seeded[i] = network_load(prefs, SSID_KEYS[i], PASS_KEYS[i]);
    for (int i = 0; i < ADDED_NETWORKS; i++) cfg.added[i] = network_load(prefs, ADDED_SSID_KEYS[i], ADDED_PASS_KEYS[i]);
    networks_merge();
    if (prefs.isKey("url"))  prefs.getString("url", cfg.url, sizeof(cfg.url));
    if (prefs.isKey("tz"))   prefs.getString("tz", cfg.tz, sizeof(cfg.tz));
    if (prefs.isKey("ble_off")) cfg.ble_off = prefs.getBool("ble_off");
    // getString() leaves a value that doesn't fit empty.
    if (!cfg.url[0] && prefs.isKey("url") && prefs.getString("url").length() >= sizeof(cfg.url))
        Serial.printf("Wi-Fi: the URL is longer than %u characters\n", (unsigned)sizeof(cfg.url) - 1);
    prefs.end();
}

// ---- Network task ----

static void begin(const WifiNetwork& n) {
    WiFi.disconnect();
    drop_reason = 0;   // the last network's
    WiFi.begin(n.ssid, n.pass[0] ? n.pass : nullptr);
}

static void join(void) {
    NetReport r = report_get();
    r.state = NET_JOINING;
    r.drop_reason = 0;
    r.ip[0] = '\0';
    strlcpy(r.ssid, cfg.net[net_now].ssid, sizeof(r.ssid));
    report_set(r);
    begin(cfg.net[net_now]);
}

const char* wifi_source_url(void) { return cfg.url; }
bool wifi_source_online(void) { return report_get().state == NET_ONLINE; }

NetworkClient* wifi_client_for(const char* url) {
    if (strncasecmp(url, "https://", 8) == 0) {
        // The core's CA bundle: public certificates verify, self-signed ones fail.
        extern const uint8_t ca_start[] asm("_binary_x509_crt_bundle_start");
        extern const uint8_t ca_end[] asm("_binary_x509_crt_bundle_end");
        NetworkClientSecure* tls = new NetworkClientSecure();
        tls->setCACertBundle(ca_start, ca_end - ca_start);
        tls->setHandshakeTimeout(TLS_TIMEOUT_S);
        return tls;
    }
    return strncasecmp(url, "http://", 7) == 0 ? new NetworkClient() : nullptr;
}

// The body of a GET, NUL-terminated in `body`; false with r->err set.
static bool fetch(char* body, NetReport* r) {
    std::unique_ptr<NetworkClient> client(wifi_client_for(cfg.url));
    if (!client) {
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

// ---- Setup page ----

#define SETUP_AFTER_MS       45000    // no saved network joined since boot: open it
#define SETUP_AFTER_LOST_MS  180000   // ... since the last one dropped (a router restarting)
#define SETUP_AGAIN_MS       30000    // ... after it closed without a pick
#define SETUP_CLOSED_MS      600000   // ... after someone closed it
#define SETUP_IDLE_MS        300000   // nobody joined it: close it and try the saved networks
#define SETUP_LOOK_MS        60000    // how often it looks for a saved network meanwhile
#define SETUP_USE_MS         180000   // a phone counts as using the page this long after joining or loading it
#define SETUP_TRY_MS         20000    // how long a picked network gets

static bool setup_wakes = true;   // light the panel for the next setup; the network task's

static void setup_show(const char* note) {
    static char ap[sizeof(WifiSetup::ap)] = "", pass[sizeof(WifiSetup::pass)];
    static uint32_t rev = 0;
    if (!ap[0]) {
        snprintf(ap, sizeof(ap), "Clawdmeter-%04X", (unsigned)(uint16_t)(ESP.getEfuseMac() >> 32));
        // 60 bits: a recorded join mustn't be guessable, as the page carries the
        // home network's password over this network. No 0/o, 1/l.
        static const char set[] = "abcdefghijkmnpqrstuvwxyz23456789";
        static_assert(sizeof(set) == 33, "5 random bits pick a character");
        for (size_t i = 0; i < sizeof(pass) - 1; i++) pass[i] = set[esp_random() & 31];
    }
    NetReport r = report_get();
    if (r.setup_rev && strcmp(r.setup.note, note) == 0) return;
    strlcpy(r.setup.ap, ap, sizeof(r.setup.ap));
    strlcpy(r.setup.pass, pass, sizeof(r.setup.pass));
    strlcpy(r.setup.note, note, sizeof(r.setup.note));
    r.setup.wake = setup_wakes;
    r.setup_rev = ++rev;
    r.state = NET_JOINING;
    r.ip[0] = '\0';
    report_set(r);
}

static void setup_hide(void) {
    NetReport r = report_get();
    r.setup_rev = 0;
    report_set(r);
}

static String html_escaped(const String& s) {
    String out;
    for (const char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

static const char PAGE_HEAD[] =
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Clawdmeter</title><style>body{font:18px system-ui;max-width:24em;margin:2em auto;padding:0 1em}"
    "label{display:block;margin:1em 0}select,input,button{font:inherit;width:100%;box-sizing:border-box;padding:.6em;"
    "margin-top:.3em}</style>";

// The page, with the networks of the last scan, strongest first. `token` comes
// back with the form.
static String setup_page(int found, const char* token) {
    String page = PAGE_HEAD;
    page += "<h2>Choose a Wi-Fi network</h2><form method=post action=/save><input type=hidden name=t value=";
    page += token;
    page += "><label>Network<select name=s>";
    String names = "\n";
    for (int i = 0; i < found; i++) {
        const String ssid = WiFi.SSID(i);
        if (!ssid.length() || names.indexOf("\n" + ssid + "\n") >= 0) continue;
        names += ssid + "\n";
        page += "<option value=\"" + html_escaped(ssid) + "\">" + html_escaped(ssid) + "</option>";
    }
    page += "<option value=''>Another one (name below)</option></select></label>"
            "<label>Another network's name<input name=o maxlength=32 autocapitalize=off autocorrect=off></label>"
            "<label>Password<input name=p maxlength=63 autocapitalize=off autocorrect=off></label>"
            "<button>Connect</button></form><p>2.4 GHz networks only. For an iPhone's hotspot, type its name, "
            "press Connect, then turn on Personal Hotspot with Maximize Compatibility.</p>";
    return page;
}

enum SetupEnd { SETUP_PICKED, SETUP_CLOSED, SETUP_LEFT };

// Serve the page until a network is picked, someone closes it, or (LEFT) a
// saved network is back in range or nobody came. The board's own network
// stays up during a scan, so a phone that is about to join isn't turned away.
static SetupEnd setup_serve(bool by_hand, const char* note, WifiNetwork* picked) {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
    setup_show(note);
    WiFi.mode(WIFI_AP_STA);
    // Another site open on the phone can post to this page too: only a form
    // this page served, at the board's own address, may pick a network.
    char token[17];
    snprintf(token, sizeof(token), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    const String page = setup_page(WiFi.scanNetworks(), token);
    WiFi.scanDelete();
    const NetReport r = report_get();
    auto radio_back = [] {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
    };
    if (!WiFi.softAP(r.setup.ap, r.setup.pass)) {
        radio_back();
        return SETUP_LEFT;
    }
    const String address = WiFi.softAPIP().toString(), home = "http://" + address + "/";
    DNSServer dns;
    dns.start(53, "*", WiFi.softAPIP());   // every name leads here: phones then open the page by themselves
    WebServer web(80);
    bool done = false;
    uint32_t used = millis();
    auto go_home = [&] {
        web.sendHeader("Location", home);
        web.send(302, "text/plain", "");
    };
    // The DNS above gives every site's name this address, so the name counts.
    web.on("/", [&] {
        if (web.hostHeader() != address) return go_home();
        used = millis();
        setup_uses++;
        web.send(200, "text/html", page);
    });
    web.on("/save", HTTP_POST, [&] {
        if (web.hostHeader() != address || web.arg("t") != token) return go_home();
        used = millis();
        setup_uses++;
        const String ssid = web.arg("o").length() ? web.arg("o") : web.arg("s"), pass = web.arg("p");
        const bool ok = ssid.length() && ssid.length() < sizeof(picked->ssid) &&
                        (!pass.length() || (pass.length() >= 8 && pass.length() < sizeof(picked->pass) - 1));
        String answer = PAGE_HEAD;
        if (ok) {
            strlcpy(picked->ssid, ssid.c_str(), sizeof(picked->ssid));
            strlcpy(picked->pass, pass.c_str(), sizeof(picked->pass));
            answer += "<h2>Connecting to " + html_escaped(ssid) + "</h2><p>See the Clawdmeter's screen.</p>";
        } else {
            answer += "<h2>That can't be right</h2><p>A network needs a name, and a password has 8 to 63 "
                      "characters.</p><p><a href=/>Back</a></p>";
        }
        web.send(ok ? 200 : 400, "text/html", answer);
        done = ok;
    });
    web.onNotFound(go_home);
    web.begin();

    SetupEnd end = SETUP_PICKED;
    uint32_t idle_since = millis(), looked = millis();
    int phones = 0;
    while (!done) {
        dns.processNextRequest();
        web.handleClient();
        if (setup_toggled) {
            setup_toggled = false;
            end = SETUP_CLOSED;
            break;
        }
        const int joined = WiFi.softAPgetStationNum();
        if (joined > phones) used = millis();
        phones = joined;
        setup_show(phones ? "Now open 192.168.4.1" : note);
        // A phone may join by itself and stay: being joined isn't using it.
        if (phones && millis() - used < SETUP_USE_MS) {
            idle_since = looked = millis();
        } else {
            if (millis() - idle_since >= SETUP_IDLE_MS) {
                end = SETUP_LEFT;
                break;
            }
            if (!by_hand && millis() - looked >= SETUP_LOOK_MS) {
                bool near = false;
                for (int i = WiFi.scanNetworks() - 1; i >= 0; i--)
                    for (int k = 0; k < cfg.nets; k++) near |= WiFi.SSID(i) == cfg.net[k].ssid;
                WiFi.scanDelete();
                looked = millis();
                if (near) {
                    end = SETUP_LEFT;
                    break;
                }
            }
        }
        delay(5);
    }
    if (done) delay(500);   // let the answer reach the phone
    web.stop();
    dns.stop();
    radio_back();
    return end;
}

// The whole setup; returns how long to wait for a network before the next one.
static char note[sizeof(WifiSetup::note)] = "";   // what became of the last pick; cleared once online
static uint32_t setup_run(bool by_hand) {
    // Reopening again and again without a network mustn't keep the panel lit.
    if (by_hand) setup_wakes = true;
    for (;;) {
        WifiNetwork n = {};
        const SetupEnd end = setup_serve(by_hand, note, &n);
        setup_wakes = false;
        if (end != SETUP_PICKED) {
            setup_hide();
            return end == SETUP_CLOSED ? SETUP_CLOSED_MS : SETUP_AGAIN_MS;
        }
        char trying[sizeof(note)];
        snprintf(trying, sizeof(trying), "Joining %.32s", n.ssid);
        setup_show(trying);
        begin(n);
        const uint32_t started = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - started < SETUP_TRY_MS && !setup_toggled) delay(100);
        const bool cancelled = setup_toggled;
        setup_toggled = false;
        if (cancelled && WiFi.status() != WL_CONNECTED) {
            setup_hide();
            return SETUP_CLOSED_MS;
        }
        const uint8_t why = drop_reason;
        const bool refused = WiFi.status() != WL_CONNECTED &&
                             (why == WIFI_REASON_AUTH_FAIL || why == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                              why == WIFI_REASON_HANDSHAKE_TIMEOUT);
        if (refused) {
            snprintf(note, sizeof(note), "Wrong password? %.30s", n.ssid);
            by_hand = true;
            continue;
        }
        // Kept even when it isn't there: a phone can't be on this page and
        // share its own network at the same time.
        network_add(n);
        net_now = 0;
        note[0] = '\0';
        if (WiFi.status() != WL_CONNECTED) snprintf(note, sizeof(note), "Not found: %.32s", n.ssid);
        setup_hide();
        return SETUP_AFTER_MS;
    }
}

// ---- Clock ----

static std::atomic<bool> clock_synced{false};   // set by SNTP's callback, read by the loop on the other core

// Once online: SNTP then keeps the system time right by itself, every hour.
static void clock_start(void) {
    static bool started = false;
    if (started || !cfg.tz[0]) return;
    started = true;
    sntp_set_time_sync_notification_cb([](struct timeval*) { clock_synced = true; });
    configTzTime(cfg.tz, "pool.ntp.org", "time.google.com");
}

long wifi_source_clock(void) {
    if (!clock_synced) return 0;
    const time_t t = time(nullptr);
    struct tm c;
    localtime_r(&t, &c);
    return sleep_civil_epoch(c.tm_year + 1900, c.tm_mon + 1, c.tm_mday, c.tm_hour, c.tm_min, c.tm_sec);
}

static void net_task(void*) {
    WiFi.persistent(false);   // the credentials live in NVS_NAMESPACE only
    WiFi.setHostname("clawdmeter");
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
        const uint8_t why = info.wifi_sta_disconnected.reason;
        // Those two are us (or auto-reconnect) starting over, not why it failed.
        if (why != WIFI_REASON_ASSOC_LEAVE && why != WIFI_REASON_STA_LEAVING) drop_reason = why;
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t) { setup_uses++; }, ARDUINO_EVENT_WIFI_AP_STACONNECTED);
    WiFi.mode(WIFI_STA);
    // Modem sleep stays on (the default): the radio is shared with BLE, and
    // turning it off with Bluetooth running aborts.
    WiFi.setAutoReconnect(true);
    join();

    char* body = (char*)heap_caps_malloc_prefer(BODY_CAP, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
    uint32_t join_started = millis();
    uint32_t last_poll = 0, poll_wait = 0;
    int failures = 0;
    uint32_t offline_since = millis(), setup_after = SETUP_AFTER_MS;
    for (;;) {
        if (setup_toggled || (wifi_source_only() && WiFi.status() != WL_CONNECTED &&
                              millis() - offline_since >= setup_after)) {
            const bool by_hand = setup_toggled;
            setup_toggled = false;
            setup_after = setup_run(by_hand);
            if (WiFi.status() != WL_CONNECTED) join();
            NetReport after = report_get();
            after.state = NET_JOINING;   // even when it is joined already: the loop below reports that
            strlcpy(after.ssid, cfg.net[net_now].ssid, sizeof(after.ssid));
            report_set(after);
            join_started = offline_since = millis();
        }
        NetReport r = report_get();
        if (WiFi.status() == WL_CONNECTED) {
            if (r.state != NET_ONLINE) {
                r.state = NET_ONLINE;
                r.drop_reason = 0;
                drop_reason = 0;
                strlcpy(r.ip, WiFi.localIP().toString().c_str(), sizeof(r.ip));
                report_set(r);
                poll_wait = 0;   // joined: poll now
                clock_start();
                setup_after = SETUP_AFTER_LOST_MS;
                setup_wakes = true;
                note[0] = '\0';
                failures = 0;
            }
            offline_since = millis();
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
                join_started = millis();
                join();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TASK_TICK_MS));
    }
}

// ---- Loop side ----

void wifi_source_setup_toggle(void) { setup_toggled = report_get().state != NET_OFF; }

uint32_t wifi_source_setup(WifiSetup* out) {
    portENTER_CRITICAL(&report_lock);
    const uint32_t rev = report.setup_rev;
    if (rev) *out = report.setup;
    portEXIT_CRITICAL(&report_lock);
    return rev;
}

uint32_t wifi_source_setup_uses(void) { return setup_uses; }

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
    strlcpy(r.ssid, cfg.net[0].ssid, sizeof(r.ssid));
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
        Serial.printf("Wi-Fi: online on \"%s\", %s, %d dBm\n", r.ssid, r.ip, (int)WiFi.RSSI());
        if (!heap_reported) print_heap(wifi_source_only() ? "with Wi-Fi" : "with BLE + Wi-Fi");
        heap_reported = true;
    } else if (r.state == NET_JOINING && r.drop_reason && r.drop_reason != seen.drop_reason) {
        Serial.printf("Wi-Fi: not connected to \"%s\" (%s), retrying\n", r.ssid,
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
    uint32_t age = 0;
    portENTER_CRITICAL(&report_lock);
    if (sample_new) {
        sample_new = false;
        age = millis() - report.last_ok_ms;
        if (age < max_age_ms) {
            *out = sample;
            ok = true;
        }
    }
    portEXIT_CRITICAL(&report_lock);
    if (ok) wifi_payload_age(out, age);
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
    strlcpy(ssid, r.ssid, sizeof(ssid));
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
