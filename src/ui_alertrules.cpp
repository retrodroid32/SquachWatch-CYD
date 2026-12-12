// SquachWatch-CYD — ALERT RULES screen. See ui_alertrules.h.
#include "ui_alertrules.h"
#include "ui_scroll.h"
#include "theme.h"
#include "settings.h"
#include <Arduino.h>

static const int TOP_MARGIN = 16;
static int           g_scroll   = 0;
static bool          g_detail   = false;
static DetectionType g_selected = DetectionType::FLOCK;

static void geom(TFT_eSPI& t, int screenH, int& top, int& bottom, int& rowH) {
    top    = TOP_MARGIN + Theme::listHeadingH();
    bottom = screenH - Theme::pinnedBackH(t.width()) - 2;
    t.setTextSize(Theme::uiMenuTextSize(t));
    rowH   = t.fontHeight() + Theme::listRowPad();
}

void uiAlertRulesInit(TFT_eSPI& t) {
    g_scroll = 0;
    g_detail = false;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}
void uiAlertRulesScroll(int delta) {
    if (g_detail) return;
    g_scroll += delta;
    if (g_scroll < 0) g_scroll = 0;
}
bool          uiAlertRulesInDetail()   { return g_detail; }
DetectionType uiAlertRulesSelected()   { return g_selected; }
void          uiAlertRulesBackToList() { g_detail = false; }

static void row(TFT_eSPI& t, int w, int y, int hgt, const char* label, uint16_t labelCol,
                const char* value, uint16_t valueCol) {
    Theme::drawListRowPanel(t, w, y, hgt);
    Theme::menuFontOn(t, false);
    t.setTextColor(labelCol, Theme::BG);
    t.setCursor(8, y + (hgt - t.fontHeight()) / 2);
    t.print(label);
    t.setTextColor(valueCol, Theme::BG);
    t.setCursor(w - 18 - t.textWidth(value), y + (hgt - t.fontHeight()) / 2);
    t.print(value);
    t.setTextFont(1);
}

void uiAlertRulesTick(TFT_eSPI& t, uint32_t now) {
    (void)now;
    const int w = t.width(), h = t.height();
    int top, bottom, rowH;
    geom(t, h, top, bottom, rowH);
    t.fillRect(0, 0, w, h, Theme::BG);
    Theme::drawTitleBar(t, ">> ALERT RULES <<");

    if (!g_detail) {
        Theme::drawListHeading(t, "ALERT RULES", Theme::AMBER);
        const int n = CATALOGUE_N;
        uiClampScroll(g_scroll, n, bottom - top, rowH);
        int y = top, shown = 0;
        for (int i = g_scroll; i < n && y + rowH <= bottom; i++, y += rowH, shown++) {
            const DetectionType ty = catalogueAt((uint8_t)i);
            const bool on = Settings::alertEnabled(ty);
            row(t, w, y, rowH, detectionTypeName(ty), Theme::AMBER,
                Settings::alertRuleSummary(ty), on ? Theme::WHITE : Theme::RED);
        }
        Theme::drawScrollbar(t, w - 4, top, bottom - top, n, shown, g_scroll);
        Theme::drawPinnedBack(t, "[ BACK ]");
        return;
    }

    Theme::drawListHeading(t, detectionTypeName(g_selected), Theme::colorFor(g_selected));
    int y = top;
    const bool on = Settings::alertEnabled(g_selected);
    row(t, w, y, rowH, "ALERT", Theme::AMBER, on ? "ON" : "LOG ONLY", on ? Theme::WHITE : Theme::RED); y += rowH;
    row(t, w, y, rowH, "MIN CONF", Theme::CYAN, Settings::alertRuleConfidenceLabel(g_selected), Theme::WHITE); y += rowH;
    char rep[12];
    snprintf(rep, sizeof rep, Settings::alertMinRepeats(g_selected) == 1 ? "FIRST" : "%u SEEN",
             (unsigned)Settings::alertMinRepeats(g_selected));
    row(t, w, y, rowH, "MIN REPEATS", Theme::CYAN, rep, Theme::WHITE); y += rowH;
    row(t, w, y, rowH, "COOLDOWN", Theme::CYAN, Settings::alertRuleCooldownLabel(g_selected), Theme::WHITE); y += rowH;
    const bool wake = Settings::alertWakeScreen(g_selected);
    row(t, w, y, rowH, "WAKE SCREEN", Theme::GREEN, wake ? "ON" : "OFF", wake ? Theme::WHITE : Theme::RED); y += rowH;

    // What the rule means, under the rows, while there is room for it.
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    const char* hint = on ? "WATCHed devices skip these rules." : "Still counted and logged: no card.";
    if (y + 12 <= bottom) { t.setCursor(8, y + 6); t.print(hint); }
    Theme::drawPinnedBack(t, "[ BACK ]");
}

AlertRuleHit uiAlertRulesHitTest(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    (void)x;
    if (Theme::pinnedBackHit(x, y, screenW, screenH)) return AlertRuleHit::BACK;
    int top, bottom, rowH;
    geom(t, screenH, top, bottom, rowH);
    if (y < top || y >= bottom || rowH <= 0) return AlertRuleHit::NONE;
    const int k = (y - top) / rowH;
    if (!g_detail) {
        const int n = CATALOGUE_N;
        uiClampScroll(g_scroll, n, bottom - top, rowH);
        const int i = g_scroll + k;
        if (i < 0 || i >= n) return AlertRuleHit::NONE;
        g_selected = catalogueAt((uint8_t)i);
        g_detail = true;
        return AlertRuleHit::TYPE;
    }
    switch (k) {
        case 0:  return AlertRuleHit::ENABLED;
        case 1:  return AlertRuleHit::CONFIDENCE;
        case 2:  return AlertRuleHit::REPEATS;
        case 3:  return AlertRuleHit::COOLDOWN;
        case 4:  return AlertRuleHit::WAKE;
        default: return AlertRuleHit::NONE;
    }
}
