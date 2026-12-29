#include "wifi_source.h"
#include <Arduino.h>

// Weak defaults: boards without the Wi-Fi source (wifi_source.h).
__attribute__((weak)) void wifi_source_init(void) {}
__attribute__((weak)) void wifi_source_tick(void) {}
__attribute__((weak)) void wifi_source_print_status(void) { Serial.println("{\"wifi\":\"unsupported\"}"); }
