// SquachWatch-CYD — the HUNT list: up to eight devices picked for the fox
// hunt (a fork extra; upstream hunts one). HUNT TARGETS ranks them by live
// signal; one at a time is "active" on the gauge. Each keeps eight
// cadence-limited readings -- enough for the trend and the ranking -- and the
// Wi-Fi channel it was last heard on.
//
// A reading after the target has been lost (hunt_signal.h's loss window)
// starts its history again, so a strong reading from before it went away is
// never compared with the first one after it comes back.
//
// Pure: no Arduino. The engine wraps it in a lock (the radio tasks write it).
#pragma once
#include <stdint.h>
#include <string.h>
#include "watch_targets.h"   // TargetKind
#include "hunt_signal.h"
#include "state.h"           // RssiTrend

class HuntTargets {
public:
    static constexpr uint8_t  CAP       = 8;
    static constexpr uint8_t  RSSI_CAP  = 8;
    static constexpr uint32_t SAMPLE_MS = 2000;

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
    };
    // The active target's readings at one instant, oldest first.
    struct Snapshot {
        TargetKind kind = TargetKind::NONE;
        uint8_t  channel = 0;
        uint8_t  samples = 0;
        uint32_t lastSeenMs = 0;
        int8_t   rssi[RSSI_CAP] = {0};
    };
    enum class Toggle : uint8_t { ADDED, REMOVED, FULL };

    Toggle toggle(const uint8_t* mac, const char* label, TargetKind kind) {
        if (!mac) return Toggle::FULL;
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
        setLabel(e, label);
        return Toggle::ADDED;
    }
    // On the list (renamed if it is already there) and active. False when full.
    bool select(const uint8_t* mac, const char* label, TargetKind kind) {
        int8_t i = find(mac, kind);
        if (i < 0) {
            if (toggle(mac, label, kind) != Toggle::ADDED) return false;
            i = find(mac, kind);
        } else if (label && label[0]) {
            setLabel(_e[(uint8_t)i], label);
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
        out.seen = e.everSeen;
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
    void removeActive() {
        if (_kind == TargetKind::NONE) return;
        const int8_t i = find(_mac, _kind);
        if (i >= 0) removeAt((uint8_t)i);
        deactivate();
    }
    void clear() { for (auto& e : _e) e = Entry(); _n = 0; deactivate(); }
    // The active target answers to a new address (a phone that changed its
    // Bluetooth ID, accepted by the user): same entry, same readings.
    void retargetActive(const uint8_t* newMac) {
        const int8_t i = find(_mac, _kind);
        if (i < 0 || !newMac) return;
        memcpy(_e[(uint8_t)i].mac, newMac, 6);
        memcpy(_mac, newMac, 6);
    }

    // A sighting of any device; channel 0 when it is not Wi-Fi.
    bool hear(const uint8_t* mac, TargetKind kind, int8_t rssi, uint8_t channel, uint32_t now) {
        const int8_t i = find(mac, kind);
        if (i < 0) return false;
        Entry& e = _e[(uint8_t)i];
        if (channel >= 1 && channel <= 13) e.channel = channel;
        // Back after being lost: a fresh history, not one that spans the gap.
        if (HuntSignal::restartHistory(e.count, e.lastSeenMs, now, kind == TargetKind::WIFI)) {
            e.head = e.count = 0;
            e.sampleMs = 0;
        }
        e.lastSeenMs = now;
        e.everSeen = true;
        if (e.count && now - e.sampleMs < SAMPLE_MS) return true;
        e.sampleMs = now;
        e.hist[e.head] = rssi;
        e.head = (uint8_t)((e.head + 1) % RSSI_CAP);
        if (e.count < RSSI_CAP) e.count++;
        return true;
    }

    bool snapshot(Snapshot& out) const {
        out = Snapshot();
        const int8_t i = find(_mac, _kind);
        if (i < 0) return false;
        const Entry& e = _e[(uint8_t)i];
        out.kind = e.kind;
        out.channel = e.channel;
        out.samples = e.count;
        out.lastSeenMs = e.lastSeenMs;
        for (uint8_t n = 0; n < e.count; n++) out.rssi[n] = rssiAt(e, n);
        return true;
    }

    TargetKind     activeKind() const  { return _kind; }
    const char*    activeLabel() const { return _label; }
    const uint8_t* activeMac() const   { return _mac; }

private:
    struct Entry {
        TargetKind kind = TargetKind::NONE;
        uint8_t  mac[6] = {0};
        char     label[24] = "";
        int8_t   hist[RSSI_CAP] = {0};
        uint8_t  head = 0, count = 0, channel = 0;
        uint32_t sampleMs = 0, lastSeenMs = 0;
        bool     everSeen = false;
    };
    Entry      _e[CAP];
    uint8_t    _n = 0;
    TargetKind _kind = TargetKind::NONE;
    uint8_t    _mac[6] = {0};
    char       _label[24] = "";

    static void setLabel(Entry& e, const char* label) {
        const char* fallback = e.kind == TargetKind::BLE ? "Unnamed device" : "(hidden)";
        strncpy(e.label, (label && label[0]) ? label : fallback, sizeof e.label - 1);
        e.label[sizeof e.label - 1] = 0;
    }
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
    static int8_t rssiAt(const Entry& e, uint8_t idx) {
        if (idx >= e.count) return 0;
        const uint8_t start = e.count < RSSI_CAP ? 0 : e.head;
        return e.hist[(uint8_t)((start + idx) % RSSI_CAP)];
    }
};
