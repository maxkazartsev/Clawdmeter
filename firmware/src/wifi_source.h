#pragma once
// Wi-Fi as a second usage source next to BLE (docs/wifi-source.md).
//
// Optional per board: wifi_source_default.cpp holds weak no-ops, and a board
// that has the memory for BLE and Wi-Fi together implements these in its own
// folder, so only that board links the Wi-Fi libraries.
//
// The network runs on its own task: joining and requests block for seconds,
// and the loop has to keep drawing. Everything here is called from the loop.

void wifi_source_init(void);          // setup(), after ble_init(); does nothing without saved credentials
void wifi_source_tick(void);          // loop(): logs what the network task reports
void wifi_source_print_status(void);  // serial `wifi`: one JSON line, never the password or the full URL
