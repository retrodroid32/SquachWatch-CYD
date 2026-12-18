#pragma once
#include <SD.h>
#if defined(FREENOVE35_N) || defined(FREENOVE_S3) || defined(FREENOVE_S3_35) || defined(MEOWKIT)
#include <SD_MMC.h>
#define SQW_CARD SD_MMC
#define SQW_SDMMC_BACKEND 1
#else
#define SQW_CARD SD
#define SQW_SDMMC_BACKEND 0
#endif

namespace SdCardBackend {
#if defined(CONFIG_IDF_TARGET_ESP32) && defined(CYD) && !defined(AWOK) && !defined(CYD35) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(NM_CYD_C5)
#define SQW_SD_RETAIN_CLASSIC 1
#else
#define SQW_SD_RETAIN_CLASSIC 0
#endif
#if defined(AWOK)
constexpr uint8_t CS = 14;
#elif defined(WAVESHARE_C5)
constexpr uint8_t CS = 23;
#elif defined(WS_C5_35)
constexpr uint8_t CS = 9;
#elif defined(NM_CYD_C5)
constexpr uint8_t CS = 10;
#elif defined(CARDPUTER_ADV)
constexpr uint8_t CS = 12;
#elif defined(TDECK_PLUS)
constexpr uint8_t CS = 39;
#else
constexpr uint8_t CS = 5;
#endif

// Dedicated SPI and SDMMC can run independently of display transfers.
// Shared display SPI remains on the loop task until the board has a
// validated inter-task bus arbiter (do not apply a different pin map).
#if defined(AWOK) || defined(CYD35) || defined(NM_CYD_C5) || defined(TDECK_PLUS) || defined(CARDPUTER_ADV) || defined(WAVESHARE_C5) || defined(WS_C5_35)
constexpr bool SHARED_BUS = true;
#else
constexpr bool SHARED_BUS = false;
#endif
bool mount(uint8_t files);
void end();
void prepareDedicatedBus(bool reset);
uint8_t probeDedicated();
}
