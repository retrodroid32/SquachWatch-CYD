// SquachWatch-CYD -- how long the SCAN button listens.
//
// SCAN -> Bluetooth listens this long before the list is shown (devices keep
// arriving after); SCAN -> WiFi stays this long on each of the 13 channels.
// The T-Deck Plus gets about twice as long: side by side with a Freenove it
// listed 3 devices to the other's 12, the same with upstream's firmware, LoRa
// on or off -- its antenna hears less, so it gets more time (2026-12-03).
#pragma once
#include <stdint.h>

#if defined(TDECK_PLUS)
static const uint32_t RAW_BLE_SCAN_MS   = 15000;
static const uint16_t RAW_WIFI_CH_MS    = 300;
#else
static const uint32_t RAW_BLE_SCAN_MS   = 8000;
static const uint16_t RAW_WIFI_CH_MS    = 150;
#endif
