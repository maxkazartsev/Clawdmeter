#pragma once
#include <stddef.h>
#include "data.h"

// The usage server's JSON (docs/wifi-source.md) → the UsageData the BLE path
// fills. Pure: no Arduino, so it runs in the native unit tests.
//
//   {"session_pct":42,"weekly_pct":63,"session_reset_min":95,
//    "weekly_reset_hours":51,"updated":"2026-01-31T12:00:00Z"}
//
// Both percentages are required: a missing or unusable one is "no data",
// never 0 %. A missing or negative reset time is unknown (-1), as over BLE.
// Every other field reads as absent, so nothing the app configured (theme,
// buttons, sleep) changes.
//
// `updated` (may be null) gets the timestamp as sent, "" when absent.
// Returns false with `*err` (if non-null) pointing at a static description;
// `out` is untouched then.
bool wifi_payload_parse(const char* json, UsageData* out, char* updated, size_t updated_cap, const char** err);

// `d` was fetched `age_ms` ago and is only shown now: its resets are that much
// nearer (never below 0; unknown stays -1), and ui_update() counts its
// freshness from the fetch.
void wifi_payload_age(UsageData* d, uint32_t age_ms);
