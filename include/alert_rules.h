// SquachWatch-CYD — ALERT RULES: per-type choices about which sightings may
// take the screen. A fork extra on top of upstream's one global ALERT FILTER.
//
// Each type has:
//   ALERT        on, or LOG ONLY: still counted, logged and on the tiles,
//                never a card
//   MIN CONF     SAME AS FILTER (the global ALERT FILTER), or its own ALL /
//                MED+ / HIGH ONLY, which replaces the global one for this type
//   COOLDOWN     OFF, 30 s, 1 m, 5 m, 15 m: after a card for a device, the
//                same device of the same type does not raise another until
//                this has passed
//   WAKE SCREEN  whether this type's card lights a dimmed screen
//
// A device on WATCH, and ALWAYS ALERT, skip the rules: asking for one device
// beats a rule about its whole kind. A type switched off in DETECTION FILTER
// is not seen at all, so nothing here can bring it back.
//
// Pure: no Arduino, no NVS. settings.cpp stores the table; main.cpp asks.
#pragma once
#include <stdint.h>
#include <string.h>

namespace AlertRules {

// The fork's stored layout ("alrules", four bytes per type), so rules set on
// a fork build carry over unchanged.
struct Rule {
    uint8_t flags;       // bit0 ALERT on, bit1 WAKE SCREEN
    uint8_t minConf;     // INHERIT, or a Confidence value
    uint8_t minRepeats;  // 1, 2, 3 or 5 sightings before a card
    uint8_t cooldownIx;  // index into COOLDOWN_SEC
};
static_assert(sizeof(Rule) == 4, "alrules stores four bytes per type");
constexpr uint8_t F_ALERT = 0x01, F_WAKE = 0x02;
constexpr uint8_t INHERIT = 0xFF;
constexpr Rule DEFAULT_RULE = { F_ALERT | F_WAKE, INHERIT, 1, 0 };
inline bool validRepeats(uint8_t r) { return r == 1 || r == 2 || r == 3 || r == 5; }
inline uint8_t nextRepeats(uint8_t r) { return r == 1 ? 2 : r == 2 ? 3 : r == 3 ? 5 : 1; }

constexpr uint8_t  COOLDOWN_N = 5;
constexpr uint16_t COOLDOWN_SEC[COOLDOWN_N] = { 0, 30, 60, 300, 900 };

// A stored rule read back; anything out of range becomes the default, so a
// torn NVS write cannot silence a type.
inline Rule sanitize(Rule r) {
    if (r.flags & ~(F_ALERT | F_WAKE)) return DEFAULT_RULE;
    if (r.minConf != INHERIT && r.minConf > 2) return DEFAULT_RULE;
    if (r.cooldownIx >= COOLDOWN_N) return DEFAULT_RULE;
    if (!validRepeats(r.minRepeats)) r.minRepeats = 1;
    return r;
}

// The last card per device and type, newest kept, oldest replaced. Sixteen
// is a busy street's worth of distinct devices raising cards inside fifteen
// minutes; one pushed out early just loses its cooldown, it is never lost.
class Cooldown {
public:
    static constexpr uint8_t N = 16;
    // May a card for (mac, type) go up now, with a cooldown of `sec`?
    bool ready(const uint8_t mac[6], uint8_t type, uint16_t sec, uint32_t nowMs) const {
        if (!sec) return true;
        const E* e = find(mac, type);
        return !e || (uint32_t)(nowMs - e->at) >= (uint32_t)sec * 1000u;
    }
    // A card went up for it.
    void note(const uint8_t mac[6], uint8_t type, uint32_t nowMs) {
        E* e = const_cast<E*>(find(mac, type));
        if (!e) {
            e = &_e[0];
            for (uint8_t i = 0; i < N; i++) {
                if (!_e[i].used) { e = &_e[i]; break; }
                if ((int32_t)(_e[i].at - e->at) < 0) e = &_e[i];
            }
            memcpy(e->mac, mac, 6);
            e->type = type;
            e->used = true;
        }
        e->at = nowMs;
    }
    void clear() { memset(_e, 0, sizeof _e); }
private:
    struct E { uint8_t mac[6]; uint8_t type; bool used; uint32_t at; };
    E _e[N] = {};
    const E* find(const uint8_t mac[6], uint8_t type) const {
        for (uint8_t i = 0; i < N; i++)
            if (_e[i].used && _e[i].type == type && memcmp(_e[i].mac, mac, 6) == 0) return &_e[i];
        return nullptr;
    }
};

} // namespace AlertRules
