// SquachWatch-CYD (fork, TRIAL-42) -- WATCH TARGETS and HUNT TARGETS on top of
// upstream's watch list and HUNT: the signal, the trend, the unread marks, the
// hunt list's adds and removes, and the ranking.
#include "test_util.h"
#include "target_roster.h"
#include <cstring>

using namespace TargetRoster;

static const uint8_t A[6] = {1, 2, 3, 4, 5, 6}, B[6] = {1, 2, 3, 4, 5, 7}, C[6] = {9, 9, 9, 9, 9, 9};

int main() {
    suite("Target rosters (fork)");
    {
        Sig s; s.reset(A, true);
        ck("a new device: not heard, no trend", !s.lastMs && s.trend() == Trend::UNKNOWN);
        for (int k = 0; k < 6; k++) s.hear((int8_t)(-80 + k * 4), 1000 + k * 2000);
        ck("climbing readings: CLOSER", s.trend() == Trend::CLOSER);
        ck("fresh just after", s.fresh(11000) && !s.fresh(30000));
        Sig q; q.reset(B, true);
        for (int k = 0; k < 6; k++) q.hear((int8_t)(-60 - (k & 1)), 1000 + k * 2000);
        ck("a still device: STEADY", q.trend() == Trend::STEADY);
        Sig r; r.reset(C, true);
        for (int k = 0; k < 6; k++) r.hear((int8_t)(-50 - k * 5), 1000 + k * 2000);
        ck("falling readings: AWAY", r.trend() == Trend::AWAY);
        Sig f; f.reset(C, true);
        for (int k = 0; k < 10; k++) f.hear(-40, 1000 + k * 100);
        ck("readings closer than two seconds make one sample", f.n == 1);
    }
    {
        Watch w;
        w.heard(A, true, -60, 1000);
        w.markUnread(A, true);
        w.markUnread(B, true);
        auto onlyA = [](const uint8_t* m, bool) { return m[5] == 6; };
        ck("unread counted only for devices still on the list", w.unreadCount(onlyA) == 1);
        w.read(A, true);
        ck("a tap reads it", !w.unread(A, true));
        w.prune(onlyA);
        ck("prune lets go of devices off the list", w.sig.get(B, true) == nullptr && w.sig.get(A, true));
        ck("BLE and WiFi are separate", w.sig.get(A, false) == nullptr);
    }
    {
        Hunt h;
        ck("adds", h.add(A, true, "KEYS", 0) == 0 && h.add(B, false, "CAM", 0) == 1);
        ck("adding again finds it", h.add(A, true, "", 3) == 0 && h.n == 2 && h.t[0].rawKind == 3 && !strcmp(h.t[0].label, "KEYS"));
        uint8_t m[6] = {7, 7, 7, 7, 7, 0};
        for (uint8_t i = 0; i < 6; i++) { m[5] = i; h.add(m, true, "X", 0); }
        ck("eight is the most", h.n == CAP && h.add(C, true, "Y", 0) == -1);
        ck("remove closes the gap", h.remove(A, true) && h.n == 7 && h.find(B, false) == 0);
        h.heard(B, false, -55, 5000);
        ck("only listed devices are heard", h.t[0].sig.rssi == -55 && h.find(C, true) < 0);
        h.retarget(B, C, false);
        ck("a new address keeps its row", h.find(C, false) == 0 && h.find(B, false) < 0);
    }
    {
        int score[4] = {-70, -200, -50, -60};
        uint8_t o[4];
        rank(o, 4, [&](uint8_t i) { return score[i]; });
        ck("ranked strongest first, unheard last", o[0] == 2 && o[1] == 3 && o[2] == 0 && o[3] == 1);
    }
    return report();
}
