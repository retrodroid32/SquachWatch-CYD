// SquachWatch-CYD — log (list) screen
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "detection.h"

// DEVICES: one row per device (the list LOG always had). EVENTS: every
// first sighting and return the black box kept, newest first, view only.
enum class LogView : uint8_t { DEVICES = 0, EVENTS = 1 };
enum class LogViewTap : uint8_t { NONE = 0, DEVICES, EVENTS };
LogView    uiLogView();
void       uiLogSetView(LogView view);
// The two tabs under the corner icons (not shown in a category list).
LogViewTap uiLogHitView(int x, int y, int screenW, int screenH);

void uiLogInit(TFT_eSPI& t);
void uiLogLeave();                   // from loop() whenever the LOG is not up: lets its index go
void uiLogTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng);
void uiLogScroll(int delta);          // positive = scroll down (older)

// One row of the list, newest first, and how many rows there are. The first
// LOG_CAP of them are the engine's ring; past that they come from the black
// box, which is where the board's older sightings live now. A row read from
// flash is carried in a buffer of this screen's, so the pointer is good until
// the next call -- draw it or copy it, do not keep it.
const Detection* uiLogRow(const DetectionEngine& eng, int idx);
uint16_t         uiLogRowCount(const DetectionEngine& eng);

// Row index (0 = topmost visible, already adjusted for scroll) a tap
// at (x,y) falls within, or -1 if outside the list entirely -- used by
// main.cpp to open an entry's card. Needs a live
// TFT_eSPI& since row height depends on actual font metrics.
int uiLogRowAt(TFT_eSPI& t, int x, int y, int screenW, int screenH);

// The category list: LOG narrowed to one of CLEAR's counter columns (the
// same columns, through uiClearColumnHolds), live devices first, then the
// ones that have gone quiet this session. UNKNOWN turns it off. Opened from
// a counter tile; uiLogLeave() turns it off again when the LOG closes.
void          uiLogSetCategory(DetectionType column);
DetectionType uiLogCategory();
// What the category's title reads: "TRACKERS", "CAMERAS"...
const char*   uiLogCategoryLabel(DetectionType column);
// A category list holds every device of its column seen since power on,
// live or gone quiet: the RAM ring's rows, then this boot's black box
// records, one row per device (fork extra). Its CLR starts the column
// afresh: what it had seen until then is hidden, and the CLEAR pill's
// numbers restart from zero. RAM only -- a restart is a fresh list anyway.
void     uiLogClearCategory(DetectionType column, const DetectionEngine& eng);
uint32_t uiLogClearedAt(DetectionType type);     // millis() of the column's CLR; 0 = never
uint16_t uiLogClearedBoot(DetectionType type);   // bootTypeCount() at that CLR
