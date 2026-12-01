// SquachWatch-CYD — the WATCH list: up to eight devices being watched at
// once (a fork extra; upstream watches one). Each keeps its own signal
// history and alert cooldown. One may be "active": the one whose WATCH card
// is up, which is what watchLabel()/watchRssiAt() describe.
//
// A hit on a watched device is "pending" until a card shows it, then
// "unacknowledged" until ACK (or UNWATCH): a card minimised without ACK
// leaves a marker on the WATCH pill rather than popping up again every
// cooldown.
//
// Pure: no Arduino. The engine owns one and feeds it sightings and the
// time; the emulator's engine uses the same one, and so do the tests.
#pragma once
#include <stdint.h>
#include <string.h>
#include "state.h"   // RssiTrend, classifyRssiTrend

enum class TargetKind : uint8_t { NONE, BLE, WIFI };

class WatchTargets {
public:
    static constexpr uint8_t  CAP         = 8;
    static constexpr uint8_t  RSSI_CAP    = 40;     // ~80 s at one sample per 2 s
    static constexpr uint32_t SAMPLE_MS   = 2000;
    static constexpr uint32_t COOLDOWN_MS = 30000;

    struct Info {
        TargetKind kind = TargetKind::NONE;
        uint8_t    mac[6] = {0};
        char       label[24] = "";
        int8_t     rssi = -127;
        int8_t     previousRssi = -127;
        uint8_t    samples = 0;
        RssiTrend  trend = RssiTrend::UNKNOWN;
        uint32_t   lastSeenMs = 0;
        bool       seen = false;
        bool       needsAcknowledgement = false;
    };
    enum class Toggle : uint8_t { ADDED, REMOVED, FULL };
    // Whether a device is snoozed (and not ALWAYS ALERT): its hits are
    // dropped and its old notices cleared. Null: nothing is.
    using QuietFn = bool (*)(const uint8_t* mac);

    Toggle toggle(const uint8_t* mac, const char* label, TargetKind kind) {
        const int8_t f = find(mac, kind);
        if (f >= 0) {
            const bool wasActive = _kind == kind && memcmp(_mac, mac, 6) == 0;
            removeAt((uint8_t)f);
            if (wasActive) deactivate();
            return Toggle::REMOVED;
        }
        if (_n >= CAP) return Toggle::FULL;
        Entry& e = _e[_n++];
        e = Entry();
        e.kind = kind;
        memcpy(e.mac, mac, 6);
        const char* fallback = kind == TargetKind::BLE ? "Unnamed device" : "(hidden)";
        strncpy(e.label, (label && label[0]) ? label : fallback, sizeof e.label - 1);
        e.label[sizeof e.label - 1] = 0;
        return Toggle::ADDED;
    }
    // Make sure it is on the list and make it the active one (the shape
    // upstream's watchBle()/watchWifi() callers expect). False when full.
    bool select(const uint8_t* mac, const char* label, TargetKind kind) {
        int8_t i = find(mac, kind);
        if (i < 0) {
            if (toggle(mac, label, kind) != Toggle::ADDED) return false;
            i = find(mac, kind);
        }
        return i >= 0 && activate((uint8_t)i);
    }
    bool contains(const uint8_t* mac, TargetKind kind) const { return find(mac, kind) >= 0; }
    uint8_t count() const { return _n; }

    bool info(uint8_t idx, Info& out) const {
        if (idx >= _n) return false;
        const Entry& e = _e[idx];
        out = Info();
        out.kind = e.kind;
        memcpy(out.mac, e.mac, 6);
        memcpy(out.label, e.label, sizeof out.label);
        out.samples = e.count;
        out.lastSeenMs = e.lastSeenMs;
        out.seen = e.count > 0;
        out.needsAcknowledgement = e.unack;
        if (e.count) {
            out.rssi = rssiAt(e, (uint8_t)(e.count - 1));
            out.previousRssi = e.count >= 2 ? rssiAt(e, (uint8_t)(e.count - 2)) : out.rssi;
            out.trend = classifyRssiTrend(rssiAt(e, 0), out.rssi, e.count);
        }
        return true;
    }

    bool activate(uint8_t idx) {
        if (idx >= _n) return false;
        _kind = _e[idx].kind;
        memcpy(_mac, _e[idx].mac, 6);
        memcpy(_label, _e[idx].label, sizeof _label);
        return true;
    }
    void deactivate() { _kind = TargetKind::NONE; memset(_mac, 0, 6); _label[0] = 0; }
    // ACK on the card: the notice is cleared; the device stays watched.
    void acknowledge() {
        const int8_t i = find(_mac, _kind);
        if (i >= 0) { _e[(uint8_t)i].unack = false; _e[(uint8_t)i].pending = false; }
        deactivate();
    }
    uint8_t unacknowledged(QuietFn quiet) const {
        uint8_t c = 0;
        for (uint8_t i = 0; i < _n; i++)
            if (_e[i].unack && !(quiet && quiet(_e[i].mac))) c++;
        return c;
    }
    // UNWATCH on the card: the active device leaves the list.
    void removeActive() {
        if (_kind == TargetKind::NONE) return;
        const int8_t i = find(_mac, _kind);
        if (i >= 0) removeAt((uint8_t)i);
        deactivate();
    }
    void clear() { for (auto& e : _e) e = Entry(); _n = 0; deactivate(); }

    // A sighting of any device: true when it is one being watched. A quiet
    // (snoozed) device's sighting still feeds its history but is not a hit,
    // so it does not use up the cooldown for when the snooze ends.
    bool hear(const uint8_t* mac, TargetKind kind, int8_t rssi, uint32_t now, QuietFn quiet = nullptr) {
        const int8_t i = find(mac, kind);
        if (i < 0) return false;
        Entry& e = _e[(uint8_t)i];
        sample(e, rssi, now);
        if (quiet && quiet(e.mac)) return true;
        if (e.lastHitMs && now - e.lastHitMs < COOLDOWN_MS) return true;
        e.lastHitMs = now;
        if (!e.unack) e.pending = true;   // a minimised notice is already showing
        return true;
    }
    // The console's WATCHTEST: a hit on the active device now.
    void forceHit(int8_t rssi, uint32_t now) {
        const int8_t i = find(_mac, _kind);
        if (i < 0) return;
        Entry& e = _e[(uint8_t)i];
        sample(e, rssi, now);
        e.lastHitMs = now;
        e.pending = true;
        e.unack = false;
    }
    // Takes the newest pending hit, makes its device active and marks it
    // unacknowledged. False when there is none.
    bool takeHit(QuietFn quiet) {
        int8_t best = -1;
        uint32_t newest = 0;
        for (uint8_t i = 0; i < _n; i++) {
            Entry& e = _e[i];
            // A snooze drops old notices too, or one minimised yesterday
            // pops up the moment a timed snooze runs out.
            if (quiet && quiet(e.mac)) { e.pending = false; e.unack = false; continue; }
            if (!e.pending || e.unack) continue;
            if (best < 0 || (int32_t)(e.lastSeenMs - newest) > 0) { best = (int8_t)i; newest = e.lastSeenMs; }
        }
        if (best < 0) return false;
        _e[(uint8_t)best].pending = false;
        _e[(uint8_t)best].unack = true;
        return activate((uint8_t)best);
    }

    TargetKind  activeKind() const  { return _kind; }
    const char* activeLabel() const { return _label; }
    const uint8_t* activeMac() const { return _mac; }
    uint8_t activeRssiCount() const { const int8_t i = find(_mac, _kind); return i >= 0 ? _e[(uint8_t)i].count : 0; }
    int8_t  activeRssiAt(uint8_t idx) const { const int8_t i = find(_mac, _kind); return i >= 0 ? rssiAt(_e[(uint8_t)i], idx) : 0; }

private:
    struct Entry {
        TargetKind kind = TargetKind::NONE;
        uint8_t  mac[6] = {0};
        char     label[24] = "";
        int8_t   hist[RSSI_CAP] = {0};
        uint8_t  head = 0, count = 0;
        uint32_t sampleMs = 0, lastSeenMs = 0, lastHitMs = 0;
        bool     pending = false, unack = false;
    };
    Entry      _e[CAP];
    uint8_t    _n = 0;
    TargetKind _kind = TargetKind::NONE;
    uint8_t    _mac[6] = {0};
    char       _label[24] = "";

    int8_t find(const uint8_t* mac, TargetKind kind) const {
        if (!mac || kind == TargetKind::NONE) return -1;
        for (uint8_t i = 0; i < _n; i++)
            if (_e[i].kind == kind && memcmp(_e[i].mac, mac, 6) == 0) return (int8_t)i;
        return -1;
    }
    void removeAt(uint8_t i) {
        for (; i + 1 < _n; i++) _e[i] = _e[i + 1];
        if (_n) { _n--; _e[_n] = Entry(); }
    }
    // Oldest first, as a sparkline reads.
    static int8_t rssiAt(const Entry& e, uint8_t idx) {
        if (idx >= e.count) return 0;
        const uint8_t start = e.count < RSSI_CAP ? 0 : e.head;
        return e.hist[(uint8_t)((start + idx) % RSSI_CAP)];
    }
    // Every sighting moves lastSeen; the history takes one sample per
    // SAMPLE_MS, so it fills at a steady pace whatever the advert rate.
    static void sample(Entry& e, int8_t rssi, uint32_t now) {
        e.lastSeenMs = now;
        if (e.count && now - e.sampleMs < SAMPLE_MS) return;
        e.sampleMs = now;
        e.hist[e.head] = rssi;
        e.head = (uint8_t)((e.head + 1) % RSSI_CAP);
        if (e.count < RSSI_CAP) e.count++;
    }
};
