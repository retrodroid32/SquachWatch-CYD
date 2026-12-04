// SquachWatch-CYD -- how long the SCAN button listens.
//
// SCAN -> Bluetooth listens this long before the list is shown (devices keep
// arriving after); SCAN -> WiFi stays this long on each of the 13 channels,
// with Bluetooth stopped for the sweep. The fork's R16 values, on every board
// (2026-12-04: back from the T-Deck-only 15 s / 300 ms test, which did not
// close the gap).
#pragma once
#include <stdint.h>

static const uint32_t RAW_BLE_SCAN_MS   = 8000;
static const uint16_t RAW_WIFI_CH_MS    = 180;
