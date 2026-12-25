// SquachWatch-CYD — see fork_layout.h.
#include "fork_layout.h"
#include "state.h"
#include <string.h>

#if !defined(UNIT_TEST_NO_NVS)
#include <Arduino.h>
#include <Preferences.h>
#endif

namespace ForkLayout {

uint32_t remapMask(uint32_t m, uint8_t listener, uint8_t lorawan, uint8_t mine) {
    const bool listenerOn = m & (1u << FORK_LISTENER);
    m &= ~(1u << FORK_LISTENER);
    m |= (1u << lorawan) | (1u << mine);
    if (listenerOn) m |= (1u << listener); else m &= ~(1u << listener);
    return m;
}

void remapTable(const uint8_t* in, uint8_t oldCount, uint8_t* out, uint8_t newCount,
                size_t width, uint8_t oldListener, uint8_t newListener, const uint8_t* fill) {
    for (uint8_t i = 0; i < newCount; i++) {
        if (fill) memcpy(out + i * width, fill, width);
        else      memset(out + i * width, 0, width);
    }
    for (uint8_t i = 0; i < oldCount && i < oldListener && i < newCount; i++)
        memcpy(out + i * width, in + i * width, width);
    if (oldListener < oldCount && newListener < newCount)
        memcpy(out + newListener * width, in + oldListener * width, width);
}

#if !defined(UNIT_TEST_NO_NVS)
static bool s_remap = false;
bool listenerRemap() { return s_remap; }

static const uint8_t LISTENER = (uint8_t)DetectionType::LISTENER;
static const uint8_t COUNT    = (uint8_t)DetectionType::COUNT;

// Rewrite one blob of per-type cells, if it is the fork's size.
static void table(Preferences& p, const char* key, size_t width, uint8_t oldCount, uint8_t newCount,
                  uint8_t oldListener, uint8_t newListener, const uint8_t* fill) {
    uint8_t in[32 * 16], out[32 * 16];
    const size_t len = p.getBytesLength(key);
    if (len != oldCount * width || newCount * width > sizeof out) return;
    if (p.getBytes(key, in, len) != len) return;
    remapTable(in, oldCount, out, newCount, width, oldListener, newListener, fill);
    p.putBytes(key, out, newCount * width);
}

// Rewrite the type byte at `offset` in each `width`-byte record.
static void typeBytes(Preferences& p, const char* key, size_t width, size_t offset) {
    uint8_t buf[2048];
    const size_t len = p.getBytesLength(key);
    if (!len || len > sizeof buf || len % width) return;
    if (p.getBytes(key, buf, len) != len) return;
    bool changed = false;
    for (size_t i = 0; i + width <= len; i += width)
        if (buf[i + offset] == FORK_LISTENER) { buf[i + offset] = LISTENER; changed = true; }
    if (changed) p.putBytes(key, buf, len);
}

bool migrateIfNeeded() {
#if defined(SQUACH_LORA) && !defined(SQW_LORA_ADDON)
    return false;   // a board with LoRa had a real LORAWAN at 18; never a fork full build
#else
    Preferences s;
    if (!s.begin("settings", false)) return false;
    const bool done = s.getBool("fklay", false);
    if (done) { s_remap = s.getBool("fk18", false); s.end(); return false; }
    if (s.getUInt("typecount", 0) != FORK_COUNT) { s.putBool("fklay", true); s.end(); s_remap = false; return false; }

    Serial.println("[migrate] fork layout: LISTENER 18 -> 20");
    s.putUInt("typemask", remapMask(s.getUInt("typemask", 0xFFFFFFFFu), LISTENER,
                                    (uint8_t)DetectionType::LORAWAN, (uint8_t)DetectionType::MINE));
    const uint8_t ruleDefault[4] = { 0x03, 0xFF, 1, 0 };   // alert + wake, inherit, 1 repeat, no cooldown
    table(s, "alrules", 4, FORK_COUNT, COUNT, FORK_LISTENER, LISTENER, ruleDefault);
    s.putUInt("typecount", COUNT);

    Preferences d;
    if (d.begin("squachwatch", false)) {
        table(d, "typetot", 4, FORK_COUNT, COUNT, FORK_LISTENER, LISTENER, nullptr);
        d.end();
    }
    if (d.begin("dex", false)) {
        // Twelve bytes a record; slot = type - 1 in the fork, catalogue
        // order here (LISTENER after LORAWAN).
        const uint8_t empty[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 0 };
        table(d, "rec", 12, FORK_COUNT - 1, CATALOGUE_N, FORK_LISTENER - 1,
              catalogueIndex(DetectionType::LISTENER), empty);
        d.end();
    }
    if (d.begin("bingo", false))    { typeBytes(d, "card", 1, 0);  d.end(); }
    if (d.begin("regulars", false)) { typeBytes(d, "tab", 14, 6);  d.end(); }
    if (d.begin("ignore", false))   { typeBytes(d, "dev2", 8, 6); typeBytes(d, "dev", 7, 6); d.end(); }

    s.putBool("fk18", true);
    s.putBool("fklay", true);
    s.end();
    s_remap = true;
    return true;
#endif
}
#endif

}  // namespace ForkLayout
