// SquachWatch-CYD — the fork's two rosters, on top of upstream's watch list and
// HUNT (fork extra, TRIAL-42).
//
// WATCH TARGETS: every device on upstream's watch list (watch_list.h) ranked by
// live signal, with which way it is going, how long since it was heard, and a
// "!" for a card that went by without a tap. The list, its names and its rules
// stay upstream's; this only keeps what the roster draws.
//
// HUNT TARGETS: up to eight devices to hunt. Upstream's HUNT holds one; this
// holds the rest, ranked the same way, and a tap sends one to its gauge.
//
// Plain code with no radio in it, so the host tests can hold it
// (test/target_roster_test.cpp). heard() runs on the radio tasks; the rest is
// loop()'s. A reading torn across the two is one frame of one row, not state.
#pragma once
#include <stdint.h>
#include <string.h>

namespace TargetRoster {

static const uint8_t  CAP       = 8;
static const uint8_t  SAMPLES   = 6;        // one every SAMPLE_MS: ten seconds of trend
static const uint32_t SAMPLE_MS = 2000;
static const uint32_t FRESH_MS  = 10000;    // heard this recently: ranked by its signal
static const int8_t   TREND_DB  = 4;        // the wobble a still device makes

enum class Trend : int8_t { UNKNOWN = 2, CLOSER = 1, STEADY = 0, AWAY = -1 };

// One device's signal: the last reading, and a short ring for its trend.
struct Sig {
    uint8_t  mac[6] = {0};
    bool     ble = true;
    bool     used = false;
    bool     unread = false;     // WATCH: its card went by without a tap
    int8_t   lastTrend = 2;      // CLOSER BUZZ (fork_extras.h): the arrow last time it was asked
    uint32_t buzzMs = 0;         // ...and when it last buzzed
    int8_t   rssi = 0;
    uint32_t lastMs = 0;         // 0: not heard since it was added
    uint32_t sampleMs = 0;
    int8_t   ring[SAMPLES] = {0};
    uint8_t  head = 0, n = 0;

    bool same(const uint8_t* m, bool b) const { return used && ble == b && memcmp(mac, m, 6) == 0; }
    void reset(const uint8_t* m, bool b) {
        *this = Sig();
        memcpy(mac, m, 6); ble = b; used = true;
    }
    void hear(int8_t r, uint32_t now) {
        rssi = r;
        lastMs = now ? now : 1;
        if (n && now - sampleMs < SAMPLE_MS) return;
        sampleMs = now;
        ring[head] = r;
        head = (uint8_t)((head + 1) % SAMPLES);
        if (n < SAMPLES) n++;
    }
    bool fresh(uint32_t now) const { return lastMs && now - lastMs <= FRESH_MS; }
    // The newest two readings against the oldest two: CLOSER, AWAY or STEADY
    // past a few dB of wobble; UNKNOWN until there are four.
    Trend trend() const {
        if (n < 4) return Trend::UNKNOWN;
        const uint8_t start = n < SAMPLES ? 0 : head;
        auto at = [&](uint8_t k) { return (int)ring[(start + k) % SAMPLES]; };
        const int oldA = at(0) + at(1), newA = at(n - 1) + at(n - 2);
        const int d = (newA - oldA) / 2;
        return d >= TREND_DB ? Trend::CLOSER : d <= -TREND_DB ? Trend::AWAY : Trend::STEADY;
    }
    // Ranking key: live ones by signal, then the rest.
    int score(uint32_t now) const { return fresh(now) ? (int)rssi : -200; }
};

// A fixed set of Sigs keyed by address. Full: the one heard longest ago goes.
struct SigSet {
    Sig s[CAP];
    int find(const uint8_t* m, bool b) const {
        for (uint8_t i = 0; i < CAP; i++) if (s[i].same(m, b)) return i;
        return -1;
    }
    Sig& at(const uint8_t* m, bool b) {
        int i = find(m, b);
        if (i >= 0) return s[i];
        int pick = 0;
        for (uint8_t k = 0; k < CAP; k++) {
            if (!s[k].used) { pick = k; break; }
            if (s[k].lastMs < s[pick].lastMs) pick = k;
        }
        s[pick].reset(m, b);
        return s[pick];
    }
    const Sig* get(const uint8_t* m, bool b) const { const int i = find(m, b); return i < 0 ? nullptr : &s[i]; }
    void drop(const uint8_t* m, bool b) { const int i = find(m, b); if (i >= 0) s[i] = Sig(); }
    void clear() { for (auto& x : s) x = Sig(); }
};

// ---- WATCH TARGETS -----------------------------------------------------------
// The signal of every watched device, and which have an unread card. The
// caller says what is on the watch list; anything else is let go (prune).
struct Watch {
    SigSet sig;
    void heard(const uint8_t* m, bool b, int8_t r, uint32_t now) { sig.at(m, b).hear(r, now); }
    void markUnread(const uint8_t* m, bool b) { sig.at(m, b).unread = true; }
    void read(const uint8_t* m, bool b) { const int i = sig.find(m, b); if (i >= 0) sig.s[i].unread = false; }
    bool unread(const uint8_t* m, bool b) const { const Sig* x = sig.get(m, b); return x && x->unread; }
    template <class OnList> uint8_t unreadCount(OnList onList) const {
        uint8_t k = 0;
        for (const auto& x : sig.s) if (x.used && x.unread && onList(x.mac, x.ble)) k++;
        return k;
    }
    template <class OnList> void prune(OnList onList) {
        for (auto& x : sig.s) if (x.used && !onList(x.mac, x.ble)) x = Sig();
    }
};

// ---- HUNT TARGETS ------------------------------------------------------------
struct Hunt {
    static const uint8_t LABEL = 24;
    struct Target {
        Sig     sig;
        char    label[LABEL] = "";
        uint8_t rawKind = 0;      // what the raw scan took it for (a phone's follows its new address)
    };
    Target t[CAP];
    uint8_t n = 0;
    bool dirty = false;          // the list changed: ForkExtras saves it

    int find(const uint8_t* m, bool b) const {
        for (uint8_t i = 0; i < n; i++) if (t[i].sig.same(m, b)) return i;
        return -1;
    }
    // Already on it: its place, label refreshed. Full: -1.
    int add(const uint8_t* m, bool b, const char* label, uint8_t rawKind) {
        int i = find(m, b);
        if (i < 0) {
            if (n >= CAP) return -1;
            i = n++;
            t[i] = Target();
            t[i].sig.reset(m, b);
        }
        if (label && label[0]) { strncpy(t[i].label, label, LABEL - 1); t[i].label[LABEL - 1] = 0; }
        if (rawKind) t[i].rawKind = rawKind;
        dirty = true;
        return i;
    }
    bool remove(const uint8_t* m, bool b) {
        const int i = find(m, b);
        if (i < 0) return false;
        for (uint8_t k = (uint8_t)i; k + 1 < n; k++) t[k] = t[k + 1];
        t[--n] = Target();
        dirty = true;
        return true;
    }
    // Full: the one heard longest ago (never heard counts as oldest) goes.
    void dropOldest() {
        if (!n) return;
        uint8_t pick = 0;
        for (uint8_t i = 1; i < n; i++) if (t[i].sig.lastMs < t[pick].sig.lastMs) pick = i;
        uint8_t m[6]; memcpy(m, t[pick].sig.mac, 6);
        remove(m, t[pick].sig.ble);
    }
    // The tag changed its address and the gauge followed it: so does its row.
    void retarget(const uint8_t* from, const uint8_t* to, bool b) {
        const int i = find(from, b);
        if (i >= 0 && find(to, b) < 0) { memcpy(t[i].sig.mac, to, 6); t[i].sig.n = 0; dirty = true; }
    }
    void heard(const uint8_t* m, bool b, int8_t r, uint32_t now) {
        const int i = find(m, b);
        if (i >= 0) t[i].sig.hear(r, now);
    }
    void clear() { for (auto& x : t) x = Target(); n = 0; dirty = true; }
};

// Rank indexes 0..n-1 by score, live first, strongest first; ties keep order.
template <class Score>
inline void rank(uint8_t* order, uint8_t n, Score score) {
    for (uint8_t i = 0; i < n; i++) order[i] = i;
    for (uint8_t i = 1; i < n; i++) {
        const uint8_t key = order[i];
        const int ks = score(key);
        uint8_t j = i;
        while (j > 0 && score(order[j - 1]) < ks) { order[j] = order[j - 1]; j--; }
        order[j] = key;
    }
}

Watch& watch();   // the board's two rosters (detection_watch.cpp)
Hunt&  hunt();

}  // namespace TargetRoster
