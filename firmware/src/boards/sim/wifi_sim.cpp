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
    const uint32_t age = millis() - sample_ms;
    if (age >= max_age_ms) return false;
    *out = sample;
    wifi_payload_age(out, age);
    return true;
}

bool wifi_source_only(void) {
    static const bool only = getenv("SIM_WIFI_ONLY") != nullptr;
    return only;
}

// SIM_WIFI_SETUP=<note>: the setup screen, with that note ("" for none).
static bool setup_open = getenv("SIM_WIFI_SETUP") != nullptr;
void wifi_source_setup_toggle(void) { setup_open = !setup_open; }
uint32_t wifi_source_setup(WifiSetup* out) {
    if (!setup_open) return 0;
    const char* note = getenv("SIM_WIFI_SETUP");
    snprintf(out->ap, sizeof(out->ap), "Clawdmeter-1A2B");
    snprintf(out->pass, sizeof(out->pass), "k7mwq2xh9dtr");
    snprintf(out->note, sizeof(out->note), "%s", note ? note : "");
    out->wake = true;
    return 1;
}

bool wifi_source_has_fed(void) { return fed; }
