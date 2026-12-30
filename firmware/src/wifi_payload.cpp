#include "wifi_payload.h"
#include "payload.h"
#include <ArduinoJson.h>
#include <string.h>

// The document is `root` here, not `doc`: the app's keys_match_firmware_parser
// test takes every key read from a `doc` in this folder for a BLE payload key.

// A percentage, or -1 when it isn't a usable one.
static float pct_field(JsonVariant v) {
    if (!v.is<float>()) return -1;
    const float p = v.as<float>();
    if (!(p >= 0)) return -1;
    return p > 999 ? 999 : p;
}

// A time until a reset in whole minutes; -1 = unknown.
static int minutes_field(JsonVariant v, float minutes_per_unit) {
    if (!v.is<float>()) return -1;
    const float m = v.as<float>() * minutes_per_unit;
    if (!(m >= 0)) return -1;
    const float max = 60.0f * 24 * 60;   // 60 days: past any limit's window
    return (int)((m > max ? max : m) + 0.5f);
}

bool wifi_payload_parse(const char* json, UsageData* out, char* updated, size_t updated_cap, const char** err) {
    const char* why = nullptr;
    JsonDocument root;
    const DeserializationError e = deserializeJson(root, json);
    const float session = e ? -1 : pct_field(root["session_pct"]);
    const float weekly = e ? -1 : pct_field(root["weekly_pct"]);
    if (e) why = e.c_str();
    else if (session < 0) why = "no usable session_pct";
    else if (weekly < 0) why = "no usable weekly_pct";
    if (why) {
        if (err) *err = why;
        return false;
    }

    // Every field this server doesn't send keeps the BLE parser's "absent".
    UsageData d;
    if (!payload_parse("{}", &d, err)) return false;
    d.session_pct = session;
    d.weekly_pct = weekly;
    d.session_reset_mins = minutes_field(root["session_reset_min"], 1);
    d.weekly_reset_mins = minutes_field(root["weekly_reset_hours"], 60);
    d.from_wifi = true;
    d.ok = true;
    if (updated && updated_cap) {
        strncpy(updated, root["updated"] | "", updated_cap - 1);
        updated[updated_cap - 1] = '\0';
    }
    *out = d;
    return true;
}

void wifi_payload_age(UsageData* d, uint32_t age_ms) {
    d->age_ms = age_ms;
    const int mins = (int)((age_ms + 30000) / 60000);
    for (int* left : { &d->session_reset_mins, &d->weekly_reset_mins })
        if (*left >= 0) *left = *left > mins ? *left - mins : 0;
}
