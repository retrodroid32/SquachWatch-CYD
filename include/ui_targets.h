// SquachWatch-CYD — WATCH TARGETS and HUNT TARGETS (fork extra, TRIAL-42):
// the rosters of target_roster.h, drawn.
//
// WATCH TARGETS: every device on the watch list, live ones first by signal,
// with its trend arrow, how long since it was heard and a "!" for a card that
// went by without a tap. OPEN shows its card, HUNT puts it on the gauge, LIST
// is upstream's WATCH LIST page (names, when to alert, the two weeks of days).
//
// HUNT TARGETS: the devices picked for HUNT, ranked the same way, the one on
// the gauge marked. HUNT sends the picked one to the gauge, REMOVE takes it
// off the list.
//
// A tap on a row picks it; the buttons act on the pick.
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "detection.h"

enum class TargetsHit : uint8_t { NONE, BACK, ROW, ACT, SIDE };

void uiTargetsInit(TFT_eSPI& t, bool hunt);
bool uiTargetsHunt();                         // which of the two is up
void uiTargetsTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng);
TargetsHit uiTargetsHit(TFT_eSPI& t, int x, int y);   // ROW picks it
void uiTargetsScroll(int delta);
// The picked row's device, as an index into its list (WatchList, or
// TargetRoster::hunt()): -1 for none, or gone since it was picked.
int  uiTargetsPicked();
