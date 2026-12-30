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

// Picking a network on the spot: the board opens its own network with a page to
// choose one from. By itself when no saved network can be joined and Bluetooth
// is off, or on request.
struct WifiSetup {
    char ap[24];     // the board's network
    char pass[13];   // its password: random letters and digits, new on every boot
    char note[48];   // what to do or what went wrong, "" for nothing special
    bool wake;       // light the panel: someone asked for it, or it is the first since the last network
};
void wifi_source_setup_toggle(void);
uint32_t wifi_source_setup(WifiSetup* out);   // 0 = closed, else changes whenever `out` does
// Counts what phones do with it: one joins the board's network, opens the page
// or sends it. Not the requests phones make by themselves to test a network.
uint32_t wifi_source_setup_uses(void);

// Local wall-clock time from the network (hal/rtc_hal.h's form); 0 until it is
// known, or without a time zone (CLAWD_TIMEZONE).
long wifi_source_clock(void);

void wifi_source_init(void);          // setup(), after ble_init(); does nothing without saved credentials
void wifi_source_tick(void);          // loop(): logs what the network task reports
// loop(): a sample not taken yet and fetched less than `max_age_ms` ago, the age
// of whatever it would replace. An older one is dropped; `out` untouched then.
// `out` carries its age (wifi_payload_age).
#define WIFI_SAMPLE_FRESH_MS 90000   // ui.cpp's DATA_FRESH_MS: never show an older one as live
bool wifi_source_take(UsageData* out, uint32_t max_age_ms);
bool wifi_source_has_fed(void);       // the server has delivered usage since boot
void wifi_source_print_status(void);  // serial `wifi`: one JSON line, never the password or the URL
