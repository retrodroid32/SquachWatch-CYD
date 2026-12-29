// SquachWatch-CYD — WATCH TARGETS and HUNT TARGETS (fork extra). See ui_targets.h.
#include "ui_targets.h"
#include "target_roster.h"
#include "watch_list.h"
#include "theme.h"
#include "privacy.h"
#include "ui_fit.h"
#include <Arduino.h>
#include <string.h>

static bool    s_hunt = false;
static uint8_t s_order[TargetRoster::CAP];
static uint8_t s_n = 0;
static uint8_t s_scroll = 0;
// The pick, by address: the rows move as the signals do.
static uint8_t s_pickMac[6];
static bool    s_pickBle = true;
static bool    s_picked = false;

void uiTargetsInit(TFT_eSPI& t, bool hunt) {
    s_hunt = hunt;
    s_scroll = 0;
    s_picked = false;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}
bool uiTargetsHunt() { return s_hunt; }

// One row's facts, from whichever list is up.
struct Row {
    const uint8_t* mac = nullptr;
    bool ble = true;
    const char* name = "";
    const TargetRoster::Sig* sig = nullptr;
    bool unread = false;
    bool onGauge = false;
};
static uint8_t listCount() {
    return s_hunt ? TargetRoster::hunt().n : WatchList::count();
}
static Row rowAt(uint8_t i, const DetectionEngine& eng) {
    Row r;
    if (s_hunt) {
        const auto& x = TargetRoster::hunt().t[i];
        r.mac = x.sig.mac; r.ble = x.sig.ble; r.name = x.label[0] ? x.label : "Unnamed device";
        r.sig = &x.sig;
        r.onGauge = eng.huntKind() != DetectionEngine::WatchKind::NONE &&
                    (eng.huntKind() == DetectionEngine::WatchKind::BLE) == r.ble &&
                    memcmp(eng.huntMac(), r.mac, 6) == 0;
    } else {
        r.mac = WatchList::mac(i); r.ble = WatchList::ble(i); r.name = WatchList::name(i);
        r.sig = r.mac ? TargetRoster::watch().sig.get(r.mac, r.ble) : nullptr;
        r.unread = r.sig && r.sig->unread;
    }
    return r;
}
static int indexOf(const uint8_t* mac, bool ble) {
    if (s_hunt) return TargetRoster::hunt().find(mac, ble);
    return WatchList::find(mac, ble);
}
int uiTargetsPicked() { return s_picked ? indexOf(s_pickMac, s_pickBle) : -1; }

static void geom(TFT_eSPI& t, int& top, int& bottom, int& rowH, int& visible) {
    const Theme::ButtonBarGeom bar = Theme::computeButtonBar(t.width(), t.height());
    top = 24;
    bottom = bar.y - 4;
    t.setTextSize(2); const int nameH = t.fontHeight();
    t.setTextSize(1); const int detailH = t.fontHeight();
    rowH = nameH + detailH + 6;
    visible = (bottom - top) / rowH;
    if (visible < 1) visible = 1;
}

static const char* const LABELS_WATCH[3] = { "BACK", "OPEN", "LIST" };
static const char* const LABELS_HUNT[3]  = { "BACK", "HUNT", "REMOVE" };

static void drawTrend(TFT_eSPI& t, int x, int y, TargetRoster::Trend tr) {
    if (tr == TargetRoster::Trend::CLOSER)      t.fillTriangle(x, y + 7, x + 8, y + 7, x + 4, y, Theme::GREEN);
    else if (tr == TargetRoster::Trend::AWAY)   t.fillTriangle(x, y, x + 8, y, x + 4, y + 7, Theme::RED);
    else if (tr == TargetRoster::Trend::STEADY) t.drawFastHLine(x, y + 4, 8, Theme::CYAN);
}

void uiTargetsTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng) {
    const int w = t.width(), h = t.height();
    t.fillRect(0, 0, w, h, Theme::BG);
    const char* title = s_hunt ? ">> HUNT TARGETS <<" : ">> WATCH TARGETS <<";
    Theme::drawTitleBar(t, title);
    Theme::titleStrip(t, s_hunt ? "HUNT TARGETS" : "WATCH TARGETS");
    int top, bottom, rowH, visible; geom(t, top, bottom, rowH, visible);

    s_n = listCount();
    TargetRoster::rank(s_order, s_n, [&](uint8_t i) {
        const Row r = rowAt(i, eng);
        return r.sig ? r.sig->score(now) : -300;
    });
    if (s_picked && uiTargetsPicked() < 0) s_picked = false;
    const int maxScroll = s_n > visible ? s_n - visible : 0;
    if (s_scroll > maxScroll) s_scroll = (uint8_t)maxScroll;

    t.setTextWrap(false);
    if (!s_n) {
        t.setTextSize(1);
        t.setTextColor(Theme::VAPOR_PURPLE, Theme::BG);
        const char* a = s_hunt ? "Nothing to hunt yet." : "Nothing on the watch list yet.";
        const char* b = s_hunt ? "HUNT on an alert card or a SCAN row adds one."
                               : "WATCH on an alert card or a SCAN row adds one.";
        t.setCursor((w - t.textWidth(a)) / 2, top + 20); t.print(a);
        t.setCursor((w - t.textWidth(b)) / 2, top + 36); t.print(b);
    }
    for (int row = 0; row < visible; row++) {
        const int pos = s_scroll + row;
        if (pos >= s_n) break;
        const Row r = rowAt(s_order[pos], eng);
        if (!r.mac) continue;
        const int y = top + row * rowH;
        const bool picked = s_picked && r.ble == s_pickBle && memcmp(r.mac, s_pickMac, 6) == 0;
        if (picked) t.fillRect(4, y, w - 8, rowH - 2, Theme::PURPLE);
        const uint16_t bg = picked ? Theme::PURPLE : Theme::BG;
        t.drawFastHLine(6, y + rowH - 1, w - 12, Theme::PURPLE);
        const bool fresh = r.sig && r.sig->fresh(now);
        const bool heard = r.sig && r.sig->lastMs;
        // Right side first, so the name knows its room.
        char rb[16];
        if (fresh)      snprintf(rb, sizeof rb, "%d dBm", (int)r.sig->rssi);
        else if (heard) snprintf(rb, sizeof rb, "OUT");
        else            snprintf(rb, sizeof rb, "WAIT");
        t.setTextSize(2);
        const int rw = t.textWidth(rb);
        t.setTextColor(fresh ? Theme::CYAN : Theme::AMBER, bg);
        t.setCursor(w - rw - 24, y + 2); t.print(rb);
        if (fresh) drawTrend(t, w - 17, y + 6, r.sig->trend());
        char pv[40], fitted[28];
        UiFit::fitMid(fitted, sizeof fitted, Privacy::name(r.name, pv, sizeof pv), UiFit::chars(w - rw - 40, 2));
        t.setTextColor(Theme::WHITE, bg);
        t.setCursor(8, y + 2); t.print(fitted);
        t.setTextSize(1);
        t.setTextColor(Theme::VAPOR_PURPLE, bg);
        t.setCursor(8, y + 20);
        t.print(r.ble ? "BLE" : "WIFI");
        if (heard) t.printf("   heard %lus ago", (unsigned long)((now - r.sig->lastMs) / 1000));
        else       t.print("   waiting for signal");
        if (r.onGauge) { t.setTextColor(Theme::GREEN, bg); t.print("   ON THE GAUGE"); }
        if (r.unread)  { t.setTextColor(Theme::AMBER, bg); t.setCursor(w - 15, y + 20); t.print("!"); }
    }
    // More below or above: a small arrow at the edge.
    if (s_scroll > 0) t.fillTriangle(w - 10, top + 2, w - 4, top + 2, w - 7, top - 3, Theme::CYAN);
    if (s_scroll < maxScroll) t.fillTriangle(w - 10, bottom - 6, w - 4, bottom - 6, w - 7, bottom - 1, Theme::CYAN);

    const Theme::ButtonBarGeom bar = Theme::computeButtonBar(w, h);
    const char* const* L = s_hunt ? LABELS_HUNT : LABELS_WATCH;
    for (int k = 0; k < 3; k++) {
        const char* lab = L[k];
#if SQUACH_MESH
        if (!s_hunt && k == 2 && s_picked) lab = "SHARE";   // fork: to the squad, when a row is picked
#endif
        Theme::drawButton(t, bar.x[k], bar.y, bar.w[k], bar.h, lab, false);
    }
}

TargetsHit uiTargetsHit(TFT_eSPI& t, int x, int y) {
    const Theme::ButtonBarGeom bar = Theme::computeButtonBar(t.width(), t.height());
    if (y >= bar.y) {
        for (int k = 0; k < 3; k++)
            if (x >= bar.x[k] && x < bar.x[k] + bar.w[k])
                return k == 0 ? TargetsHit::BACK : k == 1 ? TargetsHit::ACT : TargetsHit::SIDE;
        return TargetsHit::NONE;
    }
    int top, bottom, rowH, visible; geom(t, top, bottom, rowH, visible);
    if (y < top || y >= bottom) return TargetsHit::NONE;
    const int pos = s_scroll + (y - top) / rowH;
    if ((y - top) / rowH >= visible || pos >= s_n) return TargetsHit::NONE;
    const uint8_t i = s_order[pos];
    const uint8_t* m = s_hunt ? TargetRoster::hunt().t[i].sig.mac : WatchList::mac(i);
    if (!m) return TargetsHit::NONE;
    const bool ble = s_hunt ? TargetRoster::hunt().t[i].sig.ble : WatchList::ble(i);
    if (s_picked && ble == s_pickBle && !memcmp(m, s_pickMac, 6)) { s_picked = false; return TargetsHit::ROW; }   // again: let go
    memcpy(s_pickMac, m, 6);
    s_pickBle = s_hunt ? TargetRoster::hunt().t[i].sig.ble : WatchList::ble(i);
    s_picked = true;
    return TargetsHit::ROW;
}

void uiTargetsScroll(int delta) {
    int n = (int)s_scroll + delta;
    if (n < 0) n = 0;
    if (n > TargetRoster::CAP) n = TargetRoster::CAP;
    s_scroll = (uint8_t)n;
}
