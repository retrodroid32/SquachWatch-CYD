// SquachWatch-CYD — Remote ID for up to eight aircraft at once (fork extra).
//
// A drone sends its Basic ID, Location and Operator messages in separate
// adverts. Upstream kept ONE record and reset it whenever a different
// address was heard, so two drones in range kept wiping each other's half-
// built records and neither ever showed whole. This keeps one record per
// aircraft, by address and by transport (a Bluetooth advert and a Wi-Fi
// beacon from the same address are not proof of the same aircraft).
//
// No allocation, no locking: the engine copies a record out, merges into the
// copy, and stores it back, holding its own lock only for the copies.
#pragma once
#include "remote_id.h"
#include <stdint.h>
#include <string.h>

namespace RemoteId {

class Tracker {
public:
    static constexpr uint8_t  kCapacity = 8;
    static constexpr uint32_t kExpiryMs = 30000;   // quiet this long and the slot is free
    enum Transport : uint8_t { BLE_LEGACY = 1, WIFI_BEACON = 2 };

    struct Contact {
        uint8_t   mac[6] = {};
        Info      info;
        uint32_t  firstSeen = 0;
        uint32_t  lastSeen = 0;
        uint16_t  observations = 0;
        Transport transport = BLE_LEGACY;
        bool      occupied = false;
    };

    // The aircraft's record so far, or false (and `out` reset) for a new one.
    bool get(const uint8_t* mac, Transport source, uint32_t now, Info& out) const {
        const Contact* c = lookup(mac, source, now);
        if (c) { out = c->info; return true; }
        out = Info();
        return false;
    }
    // Either transport, newest first: what MORE INFO wants for an address.
    bool getAny(const uint8_t* mac, uint32_t now, Info& out) const {
        const Contact* best = nullptr;
        for (uint8_t i = 0; i < kCapacity; ++i) {
            const Contact& c = _contacts[i];
            if (isFresh(c, now) && memcmp(c.mac, mac, 6) == 0 &&
                (!best || (int32_t)(c.lastSeen - best->lastSeen) > 0)) best = &c;
        }
        if (best) { out = best->info; return true; }
        return false;
    }

    // Keeps `info` as this aircraft's record. A full table gives up the one
    // heard least recently.
    void store(const uint8_t* mac, Transport source, const Info& info, uint32_t now) {
        if (!mac) return;
        uint8_t slot = kCapacity, reclaim = kCapacity, oldest = 0;
        uint32_t oldestAge = 0;
        for (uint8_t i = 0; i < kCapacity; ++i) {
            const Contact& c = _contacts[i];
            const bool fresh = isFresh(c, now);
            if (fresh && c.transport == source && memcmp(c.mac, mac, 6) == 0) { slot = i; break; }
            if (!fresh && reclaim == kCapacity) reclaim = i;
            if (fresh && (uint32_t)(now - c.lastSeen) >= oldestAge) {
                oldestAge = (uint32_t)(now - c.lastSeen);
                oldest = i;
            }
        }
        if (slot == kCapacity) slot = reclaim != kCapacity ? reclaim : oldest;
        Contact& c = _contacts[slot];
        const bool same = isFresh(c, now) && c.transport == source && memcmp(c.mac, mac, 6) == 0;
        if (!same) { c = Contact(); c.firstSeen = now; }
        memcpy(c.mac, mac, 6);
        c.transport = source;
        c.info = info;
        c.lastSeen = now;
        if (c.observations != 0xFFFF) ++c.observations;
        c.occupied = true;
    }

    uint8_t liveCount(uint32_t now) const {
        uint8_t n = 0;
        for (uint8_t i = 0; i < kCapacity; ++i) if (isFresh(_contacts[i], now)) ++n;
        return n;
    }
    // Live aircraft numbered 0..liveCount()-1, holes skipped.
    bool contactAt(uint8_t index, uint32_t now, Contact& out) const {
        uint8_t seen = 0;
        for (uint8_t i = 0; i < kCapacity; ++i) {
            if (!isFresh(_contacts[i], now)) continue;
            if (seen++ == index) { out = _contacts[i]; return true; }
        }
        return false;
    }

private:
    Contact _contacts[kCapacity] = {};

    static bool isFresh(const Contact& c, uint32_t now) {
        return c.occupied && (uint32_t)(now - c.lastSeen) <= kExpiryMs;
    }
    const Contact* lookup(const uint8_t* mac, Transport source, uint32_t now) const {
        if (!mac) return nullptr;
        for (uint8_t i = 0; i < kCapacity; ++i) {
            const Contact& c = _contacts[i];
            if (isFresh(c, now) && c.transport == source && memcmp(c.mac, mac, 6) == 0) return &c;
        }
        return nullptr;
    }
};

}  // namespace RemoteId
