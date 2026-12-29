// The Wi-Fi usage source (wifi_source.h) without a network: the controller's
// `wifi <json>` request stands in for the server's reply.
#include "sim_platform.h"
#include "../../wifi_payload.h"
#include "../../wifi_source.h"
#include <Arduino.h>
#include <stdlib.h>

static UsageData sample = {};
static uint32_t sample_ms = 0;
static bool sample_new = false, fed = false;

bool sim_wifi_push(const char* json) {
    if (!wifi_payload_parse(json, &sample, nullptr, 0, nullptr)) return false;
    sample_ms = millis();
    sample_new = fed = true;
    return true;
}

bool wifi_source_take(UsageData* out, uint32_t max_age_ms) {
    if (!sample_new) return false;
    sample_new = false;
    if (millis() - sample_ms >= max_age_ms) return false;
    *out = sample;
    return true;
}

bool wifi_source_only(void) {
    static const bool only = getenv("SIM_WIFI_ONLY") != nullptr;
    return only;
}

bool wifi_source_has_fed(void) { return fed; }
