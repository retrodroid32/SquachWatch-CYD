// SquachWatch-CYD — HUNT MODE: live signal-strength gauge for the
// watched target (see DetectionEngine::watchBle/watchWifi and its
// watchRssiCount()/watchRssiAt() history). No magnetometer on this
// hardware, so this deliberately isn't a self-orienting compass -- it's
// a strength meter you sweep by hand/body the way real fox-hunting
// works with a plain omnidirectional receiver: rotate to find where
// the signal fades, walk toward where it doesn't.
#pragma once
#include <TFT_eSPI.h>
#include "detection.h"

void uiHuntInit(TFT_eSPI& t);
// `advance` is false on the second of the 3.5"'s two band passes -- the
// same frame drawn again -- so anything that steps by the call rather
// than by the clock must sit still for it. Other boards draw once.
void uiHuntTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, bool advance = true);
bool uiHuntHitBack(int x, int y, int screenW, int screenH);
// STOP: ends the hunt outright (DetectionEngine::clearHunt) and returns to
// CLEAR. BACK leaves the target set, so the two are not the same exit.
bool uiHuntHitStop(int x, int y, int screenW, int screenH);
// True while the gauge is showing CAUGHT: the signal has sat at
// arm's-length strength for two samples running. The status light reads
// it so the catch shows from the back of the board too.
bool uiHuntCaught();

// GRAPH swaps the gauge for the session's signal history (fork extra).
bool uiHuntHitGraph(int x, int y, int screenW, int screenH);
void uiHuntToggleGraph();

// HUNT TARGETS (fork extra): every target on the HUNT list, live first.
void uiHuntListTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, int screenW = 0, int screenH = 0);
int  uiHuntListHitTarget(TFT_eSPI& t, int x, int y, int screenW, int screenH);   // list index, or -1
bool uiHuntListHitBack(int x, int y, int screenW, int screenH);
void uiHuntListScroll(int delta);
