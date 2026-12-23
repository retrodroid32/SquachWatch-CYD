// SquachWatch-CYD -- which boards get which LoRa pages (fork).
//
// SQW_LORA_ADDON: a board with no radio of its own that takes a wired-on
// SX1262 (the Freenove ESP32-S3 2.8" and 3.5", with a Seeed Wio-SX1262 on
// their spare connector pins -- docs/LORA-ADDON.md). Its build carries the
// whole LoRa stack, and everything LoRa stays hidden unless the chip
// answered at boot (loraFitted() below).
//
// SQW_LORA_PAGES: the LORA page, its settings and the chats, as the T-Deck
// Plus has them. SQW_LORA_TOUCH: their touch editor (LORA_TEXT), for the
// boards with no keyboard -- the Wio Tracker L2 Pro and the add-on boards.
#pragma once

#if SQUACH_LORA && (defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO) || defined(SQW_LORA_ADDON))
#define SQW_LORA_PAGES 1
#else
#define SQW_LORA_PAGES 0
#endif

#if SQUACH_LORA && (defined(WIO_TRACKER_L2_PRO) || defined(SQW_LORA_ADDON))
#define SQW_LORA_TOUCH 1
#else
#define SQW_LORA_TOUCH 0
#endif

#if SQUACH_LORA && defined(SQW_LORA_ADDON)
namespace Lora { bool present(); }
// True once the add-on's SX1262 answered at boot; the LoRa rows, pages,
// pill and console commands are hidden on a board without one.
inline bool loraFitted() { return Lora::present(); }
#else
inline bool loraFitted() { return true; }
#endif
