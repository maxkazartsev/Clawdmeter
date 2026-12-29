#pragma once
// Wi-Fi usage source: copy this file to secrets.h (gitignored) and fill it in.
//
// The values are saved to the board's NVS on the first boot after a flash that
// changed them, and read from there afterwards, so a later build without
// secrets.h keeps working. They are also inside that build's firmware.bin:
// don't share the binary.
//
// The ESP32-S3 joins 2.4 GHz networks only.
#define CLAWD_WIFI_SSID  ""
#define CLAWD_WIFI_PASS  ""   // "" for an open network
// Up to two more networks, e.g. a phone's hotspot; the board tries them in turn.
#define CLAWD_WIFI_SSID_2  ""
#define CLAWD_WIFI_PASS_2  ""
#define CLAWD_WIFI_SSID_3  ""
#define CLAWD_WIFI_PASS_3  ""
#define CLAWD_USAGE_URL  ""   // http:// or https://, see docs/wifi-source.md
#define CLAWD_BLUETOOTH  1    // 0: Wi-Fi only, Bluetooth never starts
