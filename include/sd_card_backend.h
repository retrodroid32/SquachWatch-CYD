// SquachWatch-CYD — which Arduino filesystem object the SD card is on this
// board: SD_MMC on the boards whose slot is wired for SDMMC, SD (SPI)
// everywhere else. Shared by sd_log.cpp and the SD FILES browser.
#pragma once
#include <SD.h>
#if defined(FREENOVE_S3) || defined(FREENOVE_S3_35) || defined(MEOWKIT)
#include <SD_MMC.h>
#define SQW_CARD SD_MMC
#else
#define SQW_CARD SD
#endif
