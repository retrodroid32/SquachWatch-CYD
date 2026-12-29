// SquachWatch-CYD — the fork's extra pages. See ui_fork_pages.h.
#include "ui_fork_pages.h"
#include "fork_extras.h"
#include "fork_squad.h"
#include "detection.h"
#include "trail.h"
#include "theme.h"
#include "privacy.h"
#include <Arduino.h>
#include <esp_system.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#if defined(CYD_GPS)
#include "gnss.h"
#endif

// ---- shared bits ----------------------------------------------------------------
static void page(TFT_eSPI& t, const char* title, const char* strip) {
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
    Theme::drawTitleBar(t, title);
    Theme::titleStrip(t, strip);
    t.setTextWrap(false);
}
// The bottom bar: one to three buttons, left to right.
static void bar(TFT_eSPI& t, const char* a, const char* b = nullptr, const char* c = nullptr) {
    const Theme::ButtonBarGeom g = Theme::computeButtonBar(t.width(), t.height());
    const char* L[3] = { a, b, c };
    for (int k = 0; k < 3; k++) if (L[k]) Theme::drawButton(t, g.x[k], g.y, g.w[k], g.h, L[k], false);
}
static int barHit(TFT_eSPI& t, int x, int y) {
    const Theme::ButtonBarGeom g = Theme::computeButtonBar(t.width(), t.height());
    if (y < g.y) return -1;
    for (int k = 0; k < 3; k++) if (x >= g.x[k] && x < g.x[k] + g.w[k]) return k;
    return -1;
}
static int barTop(TFT_eSPI& t) { return Theme::computeButtonBar(t.width(), t.height()).y; }

// ---- FORK EXTRAS ----------------------------------------------------------------
static uint8_t s_exScroll = 0;
static const int EX_TOP = 26;
// The label at size 2, its hint line under it at size 1: the
// row is as tall as both (the hint ran into the label on the 3.5").
static int exLabelSize(TFT_eSPI& t) { (void)t; return 2; }   // the size SETTINGS' rows read at
static int exLabelH(TFT_eSPI& t) { t.setTextSize(exLabelSize(t)); const int h = t.fontHeight(); t.setTextSize(1); return h; }
static int exRowH(TFT_eSPI& t) { t.setTextSize(1); return exLabelH(t) + t.fontHeight() + 8; }
static bool rowShown(ExtrasRow r) {
#if !SQUACH_MESH
    if (r == ExtrasRow::SQUAD_MAP) return false;
#endif
    (void)r;
    return true;
}
static uint8_t s_exRows[(int)ExtrasRow::COUNT];
static uint8_t s_exN = 0;
void uiExtrasInit(TFT_eSPI& t) {
    s_exScroll = 0;
    s_exN = 0;
    for (uint8_t r = 0; r < (uint8_t)ExtrasRow::COUNT; r++) if (rowShown((ExtrasRow)r)) s_exRows[s_exN++] = r;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}
static void exLabel(ExtrasRow r, const char*& label, const char*& value) {
    static char v[24];
    switch (r) {
        case ExtrasRow::FOLLOW:     label = "IT'S FOLLOWING YOU"; value = ForkExtras::followAlert() ? "ALERT" : "OFF"; break;
        case ExtrasRow::HOME_QUIET:
            label = "HOME QUIET";
            snprintf(v, sizeof v, "%s%s", ForkExtras::homeQuiet() ? "ON" : "OFF",
                     ForkExtras::homeQuiet() && ForkExtras::atHome() ? " (HOME)" : "");
            value = v; break;
        case ExtrasRow::RECAP_HOUR: label = "DAILY RECAP"; value = ForkExtras::recapLabel(); break;
        case ExtrasRow::RECAP_NOW:  label = "SHOW RECAP NOW"; value = ">"; break;
        case ExtrasRow::CLOSER:     label = "CLOSER BUZZ"; value = ForkExtras::closerBuzz() ? "ON" : "OFF"; break;
        case ExtrasRow::SHUFFLE:    label = "BACKGROUND SHUFFLE"; value = ForkExtras::shuffleLabel(); break;
        case ExtrasRow::SQUAD_MAP:  label = "SQUAD MAP"; value = ">"; break;
        case ExtrasRow::EXPORT_MAP: label = "EXPORT MAP TO SD"; value = ">"; break;
        case ExtrasRow::SNAKE:      label = "PLAY SNAKE"; value = ">"; break;
        default: label = ""; value = ""; break;
    }
}
static const char* exHelp(ExtrasRow r) {
    switch (r) {
        case ExtrasRow::FOLLOW:     return "A card when a device was at 3 of your stops";
        case ExtrasRow::HOME_QUIET: return "Devices met at home stay quiet at home";
        case ExtrasRow::RECAP_HOUR: return "The last 24 hours, by kind, once a day";
        case ExtrasRow::CLOSER:     return "Buzz when a watched device comes closer";
        case ExtrasRow::SHUFFLE:    return "A different background now and then";
        case ExtrasRow::SQUAD_MAP:  return "Where the squad has seen things";
        case ExtrasRow::EXPORT_MAP: return "Sightings with places, for Google Earth";
        default: return "";
    }
}
void uiExtrasScroll(int d) {
    int n = (int)s_exScroll + d;
    if (n < 0) n = 0;
    if (n > s_exN - 1) n = s_exN - 1;
    s_exScroll = (uint8_t)n;
}
void uiExtrasTick(TFT_eSPI& t, uint32_t now) {
    (void)now;
    page(t, ">> FORK EXTRAS <<", "FORK EXTRAS");
    const int w = t.width(), rh = exRowH(t), bottom = barTop(t) - 2;
    const int vis = (bottom - EX_TOP) / rh;
    if (s_exScroll > 0 && s_exScroll + vis > s_exN) s_exScroll = (uint8_t)(s_exN > vis ? s_exN - vis : 0);
    for (int k = 0; k < vis; k++) {
        const int i = s_exScroll + k;
        if (i >= s_exN) break;
        const ExtrasRow r = (ExtrasRow)s_exRows[i];
        const char *label, *value; exLabel(r, label, value);
        const int y = EX_TOP + k * rh;
        t.drawFastHLine(6, y + rh - 1, w - 12, Theme::PURPLE);
        const int lh = exLabelH(t);
        t.setTextSize(exLabelSize(t));
        t.setTextColor(Theme::WHITE, Theme::BG);
        t.setCursor(8, y + 3); t.print(label);
        const int vw = t.textWidth(value);
        t.setTextColor(Theme::CYAN, Theme::BG);
        t.setCursor(w - vw - 10, y + 3); t.print(value);
        t.setTextSize(1);
        t.setTextColor(Theme::VAPOR_PURPLE, Theme::BG);
        t.setCursor(8, y + 3 + lh + 2); t.print(exHelp(r));
    }
    if (s_exScroll > 0) t.fillTriangle(w - 12, EX_TOP + 6, w - 4, EX_TOP + 6, w - 8, EX_TOP, Theme::CYAN);
    if (s_exScroll + vis < s_exN) t.fillTriangle(w - 12, bottom - 8, w - 4, bottom - 8, w - 8, bottom - 2, Theme::CYAN);
    bar(t, "BACK");
}
ExtrasRow uiExtrasHit(TFT_eSPI& t, int x, int y) {
    const int b = barHit(t, x, y);
    if (b == 0) return ExtrasRow::BACK;
    if (b >= 0 || y >= barTop(t)) return ExtrasRow::NONE;
    if (y < EX_TOP) return ExtrasRow::NONE;
    const int i = s_exScroll + (y - EX_TOP) / exRowH(t);
    if (i >= s_exN) return ExtrasRow::NONE;
    return (ExtrasRow)s_exRows[i];
}

// ---- RECAP ---------------------------------------------------------------------------
struct RecapLine { DetectionType type; uint16_t n; };
static RecapLine s_rc[16];
static uint8_t  s_rcN = 0;
static uint8_t  s_follow = 0;
static char     s_longName[24] = "";
static uint16_t s_longMin = 0;
static const int RC_TOP = 50;
static int rcRowH(TFT_eSPI& t) { t.setTextSize(2); const int h = t.fontHeight() + 12; t.setTextSize(1); return h; }

void uiRecapInit(TFT_eSPI& t, const DetectionEngine& eng, uint32_t now) {
    s_rcN = 0; s_follow = 0; s_longMin = 0; s_longName[0] = 0;
    uint16_t by[(int)DetectionType::COUNT] = {0};
    for (uint8_t i = 0; i < eng.logCount(); i++) {
        const Detection* d = eng.logAt(i);
        if (!d || d->restored) continue;
        if (now - d->lastSeen > 86400000u) continue;
        if ((uint8_t)d->type < (uint8_t)DetectionType::COUNT) by[(uint8_t)d->type]++;
        if (Trail::following(*d)) s_follow++;
        const uint16_t sp = Trail::spanMin(*d);
        if (sp > s_longMin) {
            s_longMin = sp;
            char pv[40];
            snprintf(s_longName, sizeof s_longName, "%s", Privacy::name(d->name[0] ? d->name : detectionTypeName(d->type), pv, sizeof pv));
        }
    }
    for (uint8_t k = 1; k < (uint8_t)DetectionType::COUNT && s_rcN < 16; k++)
        if (by[k]) s_rc[s_rcN++] = { (DetectionType)k, by[k] };
    // most first
    for (uint8_t a = 1; a < s_rcN; a++) {
        RecapLine x = s_rc[a]; int b = a;
        while (b > 0 && s_rc[b - 1].n < x.n) { s_rc[b] = s_rc[b - 1]; b--; }
        s_rc[b] = x;
    }
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}
void uiRecapTick(TFT_eSPI& t, uint32_t now) {
    (void)now;
    page(t, ">> DAILY RECAP <<", "RECAP");
    const int w = t.width();
    t.setTextSize(1);
    t.setTextColor(Theme::VAPOR_PURPLE, Theme::BG);
    t.setCursor(8, 28); t.print("THE LAST 24 HOURS. TAP A KIND FOR ITS LOG.");
    t.setTextColor(s_follow ? Theme::RED : Theme::GREEN, Theme::BG);
    t.setCursor(8, 39);
    if (s_follow) t.printf("FOLLOWING YOU: %u", (unsigned)s_follow); else t.print("NOTHING FOLLOWED YOU");
    if (s_longMin) { t.setTextColor(Theme::AMBER, Theme::BG); t.printf("   LONGEST WITH YOU: %s, %u MIN", s_longName, (unsigned)s_longMin); }
    const int rh = rcRowH(t), bottom = barTop(t) - 2;
    const int perCol = (bottom - RC_TOP) / rh;
    const int cols = s_rcN > perCol ? 2 : 1;
    const int cw = (w - 8) / cols;
    if (!s_rcN) {
        t.setTextColor(Theme::WHITE, Theme::BG); t.setTextSize(2);
        t.setCursor(8, RC_TOP + 8); t.print("A QUIET DAY");
        t.setTextSize(1);
    }
    for (uint8_t i = 0; i < s_rcN && i < perCol * cols; i++) {
        const int col = i / perCol, row = i % perCol;
        const int x = 4 + col * cw, y = RC_TOP + row * rh;
        t.drawRect(x + 2, y, cw - 6, rh - 3, Theme::PURPLE);
        t.setTextSize(2);
        t.setTextColor(Theme::WHITE, Theme::BG);
        t.setCursor(x + 7, y + 4); t.print(detectionTypeName(s_rc[i].type));
        char n[8]; snprintf(n, sizeof n, "%u", (unsigned)s_rc[i].n);
        t.setTextColor(Theme::CYAN, Theme::BG);
        t.setCursor(x + cw - 10 - t.textWidth(n), y + 4); t.print(n);
        t.setTextSize(1);
    }
    bar(t, "BACK");
}
RecapHit uiRecapHit(TFT_eSPI& t, int x, int y, DetectionType& kind) {
    if (barHit(t, x, y) == 0) return RecapHit::BACK;
    if (y < RC_TOP || y >= barTop(t)) return RecapHit::NONE;
    const int rh = rcRowH(t), perCol = (barTop(t) - 2 - RC_TOP) / rh;
    const int cols = s_rcN > perCol ? 2 : 1, cw = (t.width() - 8) / cols;
    const int col = (x - 4) / cw, row = (y - RC_TOP) / rh;
    if (row >= perCol || col >= cols) return RecapHit::NONE;
    const int i = col * perCol + row;
    if (i >= s_rcN) return RecapHit::NONE;
    kind = s_rc[i].type;
    return RecapHit::KIND;
}

// ---- SQUAD MAP ---------------------------------------------------------------------------
void uiSquadMapInit(TFT_eSPI& t) { t.fillRect(0, 0, t.width(), t.height(), Theme::BG); }
void uiSquadMapTick(TFT_eSPI& t, uint32_t now) {
    page(t, ">> SQUAD MAP <<", "SQUAD MAP");
    const int w = t.width(), top = 26, bottom = barTop(t) - 4;
    const int cx = w / 2, cy = (top + bottom) / 2, rad = (bottom - top) / 2 - 4;
    uint8_t pn = 0;
    const ForkSquad::Pin* pins = ForkSquad::pins(pn);
    bool haveMe = false; int32_t la0 = 0, lo0 = 0;
#if defined(CYD_GPS)
    if (Gnss::fix().valid) { haveMe = true; la0 = Gnss::fix().lat7; lo0 = Gnss::fix().lon7; }
#endif
    uint8_t used = 0;
    for (uint8_t i = 0; i < pn; i++) if (pins[i].used) {
        if (!haveMe && !used) { la0 = pins[i].lat7; lo0 = pins[i].lon7; }
        used++;
    }
    // Metres from the centre, and the farthest, for the scale.
    const double kLat = 0.0111132, kLon = kLat * cos((double)la0 / 1e7 * M_PI / 180.0);   // m per 1e-7 degree
    double far = 50;
    for (uint8_t i = 0; i < pn; i++) if (pins[i].used) {
        const double dx = (pins[i].lon7 - lo0) * kLon, dy = (pins[i].lat7 - la0) * kLat;
        const double d = sqrt(dx * dx + dy * dy);
        if (d > far) far = d;
    }
    const double scale = rad / (far * 1.1);
    for (int r = 1; r <= 3; r++) t.drawCircle(cx, cy, rad * r / 3, Theme::PURPLE);
    char sc[24]; const double ringM = far * 1.1 / 3;
    if (ringM >= 1000) snprintf(sc, sizeof sc, "RING %.1f KM", ringM / 1000); else snprintf(sc, sizeof sc, "RING %d M", (int)ringM);
    t.setTextSize(1); t.setTextColor(Theme::VAPOR_PURPLE, Theme::BG);
    t.setCursor(6, top + 2); t.print(sc);
    if (haveMe) { t.fillCircle(cx, cy, 4, Theme::GREEN); t.setTextColor(Theme::GREEN, Theme::BG); t.setCursor(cx + 6, cy - 3); t.print("YOU"); }
    if (!used) {
        t.setTextColor(Theme::WHITE, Theme::BG);
        const char* a = "No pins yet.";
        const char* b = "SHARE SPOT sends yours; squad SEEN reports add theirs.";
        t.setCursor((w - t.textWidth(a)) / 2, bottom - 30); t.print(a);
        t.setCursor((w - t.textWidth(b)) / 2, bottom - 18); t.print(b);
    }
    for (uint8_t i = 0; i < pn; i++) if (pins[i].used) {
        const int px = cx + (int)((pins[i].lon7 - lo0) * kLon * scale);
        const int py = cy - (int)((pins[i].lat7 - la0) * kLat * scale);
        const uint16_t c = pins[i].mine ? Theme::RED : !strcmp(pins[i].what, "HERE") ? Theme::CYAN : Theme::AMBER;
        t.fillCircle(px, py, 3, c);
        char lab[40]; const uint32_t ago = (now - pins[i].at) / 60000;
        snprintf(lab, sizeof lab, "%s %s %lum", pins[i].who, strcmp(pins[i].what, "HERE") ? pins[i].what : "", (unsigned long)ago);
        t.setTextColor(c, Theme::BG);
        int lx = px + 5; if (lx + t.textWidth(lab) > w - 2) lx = px - 5 - t.textWidth(lab);
        t.setCursor(lx, py - 3); t.print(lab);
    }
#if defined(CYD_GPS)
    bar(t, "BACK", "SHARE SPOT");
#else
    bar(t, "BACK");
#endif
}
MapHit uiSquadMapHit(TFT_eSPI& t, int x, int y) {
    const int b = barHit(t, x, y);
    if (b == 0) return MapHit::BACK;
#if defined(CYD_GPS)
    if (b == 1) return MapHit::SHARE;
#endif
    return MapHit::NONE;
}

// ---- SNAKE -----------------------------------------------------------------------------------
static const int SN_MAX = 160;
static int8_t  s_sx[SN_MAX], s_sy[SN_MAX];
static int     s_len = 0, s_dir = 0, s_nextDir = 0;   // 0 right, 1 down, 2 left, 3 up
static int8_t  s_fx = 0, s_fy = 0;
static int     s_gw = 0, s_gh = 0, s_cell = 0, s_ox = 0, s_oy = 0;
static uint32_t s_step = 0;
static bool    s_over = false;
static uint16_t s_score = 0, s_best = 0;

static bool onSnake(int x, int y, int from) {
    for (int i = from; i < s_len; i++) if (s_sx[i] == x && s_sy[i] == y) return true;
    return false;
}
static void food() {
    for (int k = 0; k < 200; k++) {
        const int x = (int)(esp_random() % (uint32_t)s_gw), y = (int)(esp_random() % (uint32_t)s_gh);
        if (!onSnake(x, y, 0)) { s_fx = (int8_t)x; s_fy = (int8_t)y; return; }
    }
}
void uiSnakeInit(TFT_eSPI& t, uint32_t now) {
    const int top = 26, bottom = barTop(t) - 4;
    s_cell = t.width() >= 400 ? 14 : 10;
    s_gw = (t.width() - 8) / s_cell; s_gh = (bottom - top) / s_cell;
    s_ox = (t.width() - s_gw * s_cell) / 2; s_oy = top;
    s_len = 4; s_dir = s_nextDir = 0; s_over = false; s_score = 0;
    for (int i = 0; i < s_len; i++) { s_sx[i] = (int8_t)(s_gw / 2 - i); s_sy[i] = (int8_t)(s_gh / 2); }
    food();
    s_step = now;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}
void uiSnakeTick(TFT_eSPI& t, uint32_t now) {
    if (!s_over && now - s_step >= 140) {
        s_step = now;
        s_dir = s_nextDir;
        int nx = s_sx[0] + (s_dir == 0) - (s_dir == 2), ny = s_sy[0] + (s_dir == 1) - (s_dir == 3);
        if (nx < 0 || ny < 0 || nx >= s_gw || ny >= s_gh || onSnake(nx, ny, 0)) {
            s_over = true;
            if (s_score > s_best) s_best = s_score;
        } else {
            const bool eat = nx == s_fx && ny == s_fy;
            if (eat && s_len < SN_MAX) s_len++;
            for (int i = s_len - 1; i > 0; i--) { s_sx[i] = s_sx[i - 1]; s_sy[i] = s_sy[i - 1]; }
            s_sx[0] = (int8_t)nx; s_sy[0] = (int8_t)ny;
            if (eat) { s_score++; food(); }
        }
    }
    char title[32]; snprintf(title, sizeof title, ">> SNAKE  %u <<", (unsigned)s_score);
    page(t, title, "ARCADE");
    t.drawRect(s_ox - 1, s_oy - 1, s_gw * s_cell + 2, s_gh * s_cell + 2, Theme::PURPLE);
    t.fillRect(s_ox + s_fx * s_cell + 1, s_oy + s_fy * s_cell + 1, s_cell - 2, s_cell - 2, Theme::RED);
    for (int i = 0; i < s_len; i++)
        t.fillRect(s_ox + s_sx[i] * s_cell + 1, s_oy + s_sy[i] * s_cell + 1, s_cell - 2, s_cell - 2, i ? Theme::GREEN : Theme::CYAN);
    if (s_over) {
        t.setTextSize(2); t.setTextColor(Theme::AMBER, Theme::BG);
        const char* a = "GAME OVER";
        t.setCursor((t.width() - t.textWidth(a)) / 2, s_oy + s_gh * s_cell / 2 - 16); t.print(a);
        t.setTextSize(1); t.setTextColor(Theme::WHITE, Theme::BG);
        char b[40]; snprintf(b, sizeof b, "SCORE %u   BEST %u   TAP TO PLAY", (unsigned)s_score, (unsigned)s_best);
        t.setCursor((t.width() - t.textWidth(b)) / 2, s_oy + s_gh * s_cell / 2 + 6); t.print(b);
    }
    bar(t, "BACK");
}
bool uiSnakeTap(TFT_eSPI& t, int x, int y, uint32_t now) {
    if (barHit(t, x, y) == 0) return true;
    if (y >= barTop(t)) return false;
    if (s_over) { uiSnakeInit(t, now); return false; }
    // Toward the side of the head the tap is on, across the way it is going.
    const int hx = s_ox + s_sx[0] * s_cell + s_cell / 2, hy = s_oy + s_sy[0] * s_cell + s_cell / 2;
    const int dx = x - hx, dy = y - hy;
    int want;
    if (s_dir == 0 || s_dir == 2) want = dy > 0 ? 1 : 3;
    else                          want = dx > 0 ? 0 : 2;
    if ((want + 2) % 4 != s_dir) s_nextDir = want;
    return false;
}
