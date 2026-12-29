#pragma once
#include <stdint.h>
#include "data.h"

// Wi-Fi as a second usage source next to BLE (docs/wifi-source.md).
//
// Optional per board: wifi_source_default.cpp holds weak no-ops, and a board
// that has the memory for BLE and Wi-Fi together implements these in its own
// folder, so only that board links the Wi-Fi libraries.
//
// The network runs on its own task: joining and requests block for seconds,
// and the loop has to keep drawing. Everything here is called from the loop.

// setup(), before the radios: secrets.h turned Bluetooth off (CLAWD_BLUETOOTH 0)
// and there is a network and a URL to use instead. Constant after that.
bool wifi_source_only(void);
void wifi_source_init(void);          // setup(), after ble_init(); does nothing without saved credentials
void wifi_source_tick(void);          // loop(): logs what the network task reports
// loop(): a sample not taken yet and fetched less than `max_age_ms` ago, the age
// of whatever it would replace. An older one is dropped; `out` untouched then.
#define WIFI_SAMPLE_FRESH_MS 90000   // ui.cpp's DATA_FRESH_MS: never show an older one as live
bool wifi_source_take(UsageData* out, uint32_t max_age_ms);
bool wifi_source_has_fed(void);       // the server has delivered usage since boot
void wifi_source_print_status(void);  // serial `wifi`: one JSON line, never the password or the URL
