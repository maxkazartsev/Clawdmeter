#include "wifi_source.h"
#include <Arduino.h>

// Weak defaults: boards without the Wi-Fi source (wifi_source.h).
__attribute__((weak)) bool wifi_source_only(void) { return false; }
__attribute__((weak)) void wifi_source_setup_toggle(void) {}
__attribute__((weak)) uint32_t wifi_source_setup(WifiSetup*) { return 0; }
__attribute__((weak)) uint32_t wifi_source_setup_uses(void) { return 0; }
__attribute__((weak)) long wifi_source_clock(void) { return 0; }
__attribute__((weak)) void wifi_source_init(void) {}
__attribute__((weak)) void wifi_source_tick(void) {}
__attribute__((weak)) bool wifi_source_take(UsageData*, uint32_t) { return false; }
__attribute__((weak)) bool wifi_source_has_fed(void) { return false; }
__attribute__((weak)) void wifi_source_print_status(void) { Serial.println("{\"wifi\":\"unsupported\"}"); }
