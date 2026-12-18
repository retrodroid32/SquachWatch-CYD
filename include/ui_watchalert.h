// SquachWatch-CYD — dedicated alert screen for a watched target
// ("stalker tracker") coming back into range. Deliberately different
// from the normal ALERT screen: LOCKED ON, a radar scope with the target
// closing in, and Squachy beside it on the headphones.
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "detection.h"

// resetRosterScroll: false when the card was opened from WATCH TARGETS, so
// coming back lands on the row just inspected.
void uiWatchAlertInit(TFT_eSPI& t, bool resetRosterScroll = true);
// advance: see Squachy::tick()'s header comment -- gates state
// mutation for boards that render in multiple physical bands per
// logical frame. Defaults to true (unchanged behavior for single-pass
// boards).
void uiWatchAlertTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, bool advance = true);

// True when (x,y) falls on the REMOVE FROM WATCH LIST button along the bottom
// of this screen. Until this existed a watch could only be ended by a reboot
// or the security wipe -- clearWatch() had no caller in any screen. The alert
// is the one place the target is ever named on screen, so it is the one place
// you can act on it without finding it in a scan again.
bool uiWatchAlertHitRemove(TFT_eSPI& t, int x, int y);

// ---- WATCH TARGETS (fork extra): every watched device, ranked live-first by
// signal, with its trend, how long since it was heard, and "!" when its card
// went unacknowledged. Long-press a row for OPEN ALERT / REMOVE / CANCEL.
void uiWatchListTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng);
bool uiWatchAlertListHitBack(int x, int y, int screenW, int screenH);
bool uiWatchAlertListTargetAt(TFT_eSPI& t, int x, int y, const DetectionEngine& eng,
                              DetectionEngine::WatchTargetInfo& target);
void uiWatchAlertListScroll(int delta);
enum class WatchListAction : uint8_t { NONE, OPEN_ALERT, REMOVE, CANCEL };
void uiWatchAlertListActionMenu(TFT_eSPI& t, const char* label);
WatchListAction uiWatchAlertListActionHit(int x, int y, int w, int h);
