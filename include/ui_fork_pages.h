// SquachWatch-CYD — the fork's extra pages (TRIAL-43):
//   FORK EXTRAS  (Settings) the switches of fork_extras.h and the doors below
//   RECAP        the last 24 hours by kind; a tap on a kind opens its LOG list
//   SQUAD MAP    the squad's pins (fork_squad.h) around this board's fix
//   SNAKE        the ARCADE's own game, when the card has none
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "state.h"

class DetectionEngine;

enum class ExtrasRow : uint8_t {
    FOLLOW, HOME_QUIET, RECAP_HOUR, RECAP_NOW, CLOSER, SHUFFLE, SQUAD_MAP, EXPORT_MAP, SNAKE, COUNT,
    BACK = 254, NONE = 255
};
void      uiExtrasInit(TFT_eSPI& t);
void      uiExtrasTick(TFT_eSPI& t, uint32_t now);
ExtrasRow uiExtrasHit(TFT_eSPI& t, int x, int y);
void      uiExtrasScroll(int delta);

// RECAP: counted when it opens.
void uiRecapInit(TFT_eSPI& t, const DetectionEngine& eng, uint32_t now);
void uiRecapTick(TFT_eSPI& t, uint32_t now);
// BACK, a kind (its LOG list), or NONE.
enum class RecapHit : uint8_t { NONE, BACK, KIND };
RecapHit uiRecapHit(TFT_eSPI& t, int x, int y, DetectionType& kind);

void uiSquadMapInit(TFT_eSPI& t);
void uiSquadMapTick(TFT_eSPI& t, uint32_t now);
enum class MapHit : uint8_t { NONE, BACK, SHARE };
MapHit uiSquadMapHit(TFT_eSPI& t, int x, int y);

void uiSnakeInit(TFT_eSPI& t, uint32_t now);
void uiSnakeTick(TFT_eSPI& t, uint32_t now);
// A tap steers (toward the side of the head it lands on) or, once over,
// starts again. True for BACK.
bool uiSnakeTap(TFT_eSPI& t, int x, int y, uint32_t now);
