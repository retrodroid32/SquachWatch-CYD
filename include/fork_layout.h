// SquachWatch-CYD — moving a board's saved data from this fork's own builds
// (R16 LAB and the v1.2x releases) to the upstream-based numbering.
//
// The fork numbered DetectionType without upstream's LORAWAN (18) and MINE
// (19): its LISTENER was 18 and COUNT 19. Upstream's LISTENER is 20. Every
// store that keeps a type by number would otherwise read the fork's smart
// speakers as LoRaWAN networks:
//
//   settings  typemask (bit per type), alrules (4 bytes per type)
//   squachwatch typetot (lifetime count per type)
//   dex       rec (one record per catalogue slot)
//   bingo     card (a type per square)
//   regulars  tab (a type per entry)
//   ignore    dev2 / dev (a type per device)
//   black box rows: rewritten at read time, never in flash (see listenerRemap)
//
// Recognised by settings "typecount" == 19 on a board without a LoRa radio:
// that is what every fork build wrote. (An upstream v1.46-v1.48 board also
// wrote 19, with a real LORAWAN at 18, but those only raise LORAWAN with a
// LoRa radio -- so on a board without one, an 18 can only be a LISTENER.)
// Done once; settings "fklay" records that it ran.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace ForkLayout {

// The fork's numbers.
constexpr uint8_t FORK_LISTENER = 18;
constexpr uint8_t FORK_COUNT    = 19;

// Run before anything opens the stores listed above. Returns true when it
// converted a fork board's data this boot.
bool migrateIfNeeded();

// True on a board whose black box may hold fork rows: type 18 there is a
// LISTENER. BlackBox::forEachDetection asks this for every row it hands out.
bool listenerRemap();

// ---- pure helpers, host-tested -------------------------------------------
// The type mask: bit 18 (fork LISTENER) moves to bit LISTENER; LORAWAN and
// MINE take their defaults (on).
uint32_t remapMask(uint32_t forkMask, uint8_t listener, uint8_t lorawan, uint8_t mine);
// A table of `width`-byte cells, one per type (or per catalogue slot), from
// the fork's order to upstream's: cells before the fork's LISTENER keep their
// place, the fork's LISTENER cell moves to `newListener`, and every other new
// cell (LORAWAN, MINE) is filled from `fill` (width bytes; zeros when null).
// `in` holds oldCount cells, `out` newCount.
void remapTable(const uint8_t* in, uint8_t oldCount, uint8_t* out, uint8_t newCount,
                size_t width, uint8_t oldListener, uint8_t newListener, const uint8_t* fill);
// One stored type byte.
inline uint8_t remapType(uint8_t t, uint8_t listener) {
    return t == FORK_LISTENER ? listener : t;
}

}  // namespace ForkLayout
