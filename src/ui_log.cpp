// SquachWatch-CYD — log screen implementation
#include "fork_backgrounds.h"   // fork: SPECTRUM, SERVER ROOM, ARCADE, PIPES
#include "ui_log.h"
#include "ui_scroll.h"
#include "clock.h"
#include "theme.h"
#include "privacy.h"
#include "settings.h"
#include "blackbox.h"
#include "detection.h"
#include "log_index.h"
#include "regulars.h"
#include "trail.h"
#include "ignore_list.h"
#include "ui_clear.h"   // uiClearColumnHolds: one definition of what a column holds
#include <Arduino.h>
#include <ctype.h>
#include <string.h>

static int g_scroll = 0;

// ---- where a row comes from ---------------------------------------------
// The first rows are the engine's ring in RAM -- what the board can see, or
// saw a moment ago. Past those, the list carries straight on into the black
// box's sightings in flash, which is the history the ring used to hold
// before it was cut from two hundred rows to sixty-four.
//
// Flash is read a page at a time and held until the page changes, because
// the list is redrawn every frame and a read per row per frame would put the
// cache off for both cores twenty times a second. PAGE is a screenful of
// rows plus room to scroll before it has to read again.
static const uint8_t PAGE = 12;
static BlackBox::DetRecord s_page[PAGE];
static uint16_t s_pageFrom = 0;
static uint8_t  s_pageGot  = 0;
static bool     s_pageOk   = false;

// The page buffer is shared by both views: DEVICES fills it through the
// index (one row per device), EVENTS straight from the black box.
enum class PageKind : uint8_t { NONE = 0, DEVICES, EVENTS, CATEGORY };
static PageKind s_pageKind = PageKind::NONE;
static LogView  g_view     = LogView::DEVICES;
static uint16_t s_eventSig = 0;

static void invalidatePage() { s_pageOk = false; s_pageKind = PageKind::NONE; }

// ---- one row per device -----------------------------------------------------
// The flash keeps a record every time a device is first seen or comes back,
// today's included, so the same device used to appear as its live row AND a
// grey KEPT copy, and once more per visit on other days. LogIndex keeps the
// newest of each (MAC + type) that the ring does not already show; see
// log_index.h. Rebuilt when the LOG opens and when the ring changes -- a
// device from yesterday seen again today moves to the live rows, and its grey
// copy has to go -- but at most once a second, since a rebuild reads the
// whole flash history and a busy room adds rows several times a second.
// Three seconds, not one: each rebuild is a run of allocations up to 16 KB
// with the radios running, and a grey copy lingering two more seconds costs
// nothing. The index is let go when the LOG closes (uiLogLeave).
static bool     s_indexWanted = true;
static uint8_t  s_sigCount    = 0xFF;
static uint32_t s_sigNewest   = 0;
static uint16_t s_sigKept     = 0;
static uint32_t s_indexAt     = 0;

static void ensureIndex(const DetectionEngine& eng) {
    const uint8_t n = eng.logCount() > 64 ? 64 : eng.logCount();
    const Detection* newest = n ? eng.logAt(0) : nullptr;
    const uint32_t newestKey = newest ? LogIndex::key(newest->mac, (uint8_t)newest->type) : 0;
    const uint16_t kept = BlackBox::detectionsKept();
    const bool cleared = kept < s_sigKept;   // a CLR: positions mean nothing now
    const bool changed = n != s_sigCount || newestKey != s_sigNewest;
    if (!s_indexWanted && !cleared && !changed) return;
    if (!s_indexWanted && !cleared && millis() - s_indexAt < 3000) return;

    uint32_t keys[64];   // the ring's LOG_CAP; logCount() never exceeds it
    for (uint8_t i = 0; i < n; i++) {
        const Detection* d = eng.logAt(i);
        keys[i] = d ? LogIndex::key(d->mac, (uint8_t)d->type) : 0;
    }
    LogIndex::rebuild(keys, n);
    s_indexWanted = false;
    s_sigCount = n;
    s_sigNewest = newestKey;
    s_sigKept = kept;
    s_indexAt = millis();
    invalidatePage();
}

// ---- the category list (fork extra) -------------------------------------------
// Every device of the column seen since power on: the RAM ring's rows this
// boot (live first, then gone quiet), then the black box's records from this
// boot that are not in the ring, newest first, one row per device. The ring
// part is indexed afresh on each call (64 compares); the black box part only
// when the ring or the box changes, at most every 1.5 s, by one walk that
// stops at the first record from an earlier boot.
static DetectionType s_cat = DetectionType::UNKNOWN;
static uint8_t  s_catIdx[64];
static uint8_t  s_catRingN = 0, s_catLive = 0;
static uint16_t* s_catBb = nullptr;            // newest-first positions, as at s_catBbKept
static uint16_t s_catBbN = 0, s_catBbCap = 0, s_catBbKept = 0;
static uint32_t s_catBbAt = 0, s_catBbSig = 0;
static bool     s_catBbStale = true;
static uint16_t s_catN = 0;

// A column's CLR, per type: when, and the since-boot count then.
static uint32_t s_clearedAt[(uint8_t)DetectionType::COUNT]   = {};
static uint16_t s_clearedBoot[(uint8_t)DetectionType::COUNT] = {};
uint32_t uiLogClearedAt(DetectionType t)   { return (uint8_t)t < (uint8_t)DetectionType::COUNT ? s_clearedAt[(uint8_t)t] : 0; }
uint16_t uiLogClearedBoot(DetectionType t) { return (uint8_t)t < (uint8_t)DetectionType::COUNT ? s_clearedBoot[(uint8_t)t] : 0; }
void uiLogClearCategory(DetectionType column, const DetectionEngine& eng) {
    const uint32_t now = millis() ? millis() : 1;
    for (uint8_t t = 1; t < (uint8_t)DetectionType::COUNT; t++) {
        if (!uiClearColumnHolds(column, (DetectionType)t)) continue;
        s_clearedAt[t]   = now;
        s_clearedBoot[t] = eng.bootTypeCount((DetectionType)t);
    }
    s_catBbStale = true;
    g_scroll = 0;
}
// Seen since the column's CLR, if it had one.
static bool afterClear(const Detection& d) {
    const uint32_t at = uiLogClearedAt(d.type);
    return !at || (int32_t)(d.lastSeen - at) > 0;
}

static bool catLive(const Detection& d, uint32_t now) {
    return d.active && !d.restored && (int32_t)(now - d.lastSeen) <= 60000;
}

static void buildCategoryBb(const DetectionEngine& eng, const uint32_t* ringKeys, uint8_t ringN) {
    s_catBbN = 0;
    s_catBbKept = BlackBox::detectionsKept();
    s_catBbAt = millis();
    s_catBbStale = false;
    if (!BlackBox::ready() || !s_catBbKept) return;
    if (!s_catBb) {
        // Room for a busy day; a CYD short of heap gets the ring alone.
        for (uint16_t cap = 512; cap >= 64 && !s_catBb; cap /= 2) {
            s_catBb = (uint16_t*)malloc(cap * sizeof(uint16_t));
            if (s_catBb) s_catBbCap = cap;
        }
        if (!s_catBb) return;
    }
    uint32_t* seen = (uint32_t*)malloc(s_catBbCap * sizeof(uint32_t));
    if (!seen) return;
    // One walk over the black box. It used to be read eight records at a
    // time with readDetections(), which walks from the start on every call:
    // with a few thousand records this boot that was hundreds of walks, a
    // pill took seconds to open and, rebuilt every 1.5 s while detections
    // came in, BACK and CLR went deaf (2026-12-06).
    struct W {
        const uint32_t* ringKeys; uint8_t ringN;
        uint32_t* seen; uint16_t boot, idx;
    } w = { ringKeys, ringN, seen, BlackBox::bootNumber(), 0 };
    BlackBox::forEachDetection([](const BlackBox::DetRecord& r, void* c) {
        W& w = *(W*)c;
        const uint16_t at = w.idx++;
        if (r.boot != w.boot) return false;                // the rest are earlier boots
        if (s_catBbN >= s_catBbCap) return false;
        if (r.type >= (uint8_t)DetectionType::COUNT) return true;
        const DetectionType ty = (DetectionType)r.type;
        if (!uiClearColumnHolds(s_cat, ty)) return true;
        const uint32_t clr = uiLogClearedAt(ty);
        if (clr && (uint64_t)r.upSec * 1000u <= clr) return true;   // before the column's CLR
        const uint32_t key = LogIndex::key(r.mac, r.type);
        for (uint8_t q = 0; q < w.ringN; q++) if (w.ringKeys[q] == key) return true;
        for (uint16_t q = 0; q < s_catBbN; q++) if (w.seen[q] == key) return true;
        w.seen[s_catBbN] = key;
        s_catBb[s_catBbN++] = at;
        return true;
    }, &w);
    free(seen);
    (void)eng;
}

static void buildCategory(const DetectionEngine& eng) {
    s_catRingN = s_catLive = 0;
    const uint8_t n = eng.logCount() > 64 ? 64 : eng.logCount();
    const uint32_t now = millis();
    uint32_t keys[64];
    uint8_t keyN = 0;
    for (int pass = 0; pass < 2; pass++)
        for (uint8_t i = 0; i < n; i++) {
            const Detection* d = eng.logAt(i);
            if (!d || d->restored || !uiClearColumnHolds(s_cat, d->type) || !afterClear(*d)) continue;
            if (catLive(*d, now) != (pass == 0)) continue;
            s_catIdx[s_catRingN++] = i;
            keys[keyN++] = LogIndex::key(d->mac, (uint8_t)d->type);
            if (pass == 0) s_catLive++;
        }
    // The ring's membership: a new device pushes a row in at the newest end.
    uint32_t sig = n;
    for (uint8_t q = 0; q < keyN; q++) sig = sig * 31u + keys[q];
    const uint16_t kept = BlackBox::detectionsKept();
    if (kept < s_catBbKept) s_catBbStale = true;                  // a LOG CLR: positions mean nothing
    if (s_catBbStale || ((sig != s_catBbSig || kept != s_catBbKept) && millis() - s_catBbAt >= 1500)) {
        s_catBbSig = sig;
        buildCategoryBb(eng, keys, keyN);
        invalidatePage();
    }
    s_catN = (uint16_t)(s_catRingN + s_catBbN);
}

static void releaseCategory() {
    free(s_catBb);
    s_catBb = nullptr;
    s_catBbN = s_catBbCap = 0;
    s_catBbStale = true;
}

void uiLogSetCategory(DetectionType column) {
    s_cat = column;
    g_scroll = 0;
    s_catBbStale = true;
}
DetectionType uiLogCategory() { return s_cat; }
const char* uiLogCategoryLabel(DetectionType column) {
    switch (column) {
        case DetectionType::AIRTAG: return "TRACKERS";
        case DetectionType::CAMERA: return "CAMERAS";
        case DetectionType::HACKER: return "HACKER KIT";
        default:                    return detectionTypeName(column);
    }
}

// One black box record as a LOG row. Built into one row of its own, because
// everything downstream -- the drawing, the long press, the confirm panel --
// speaks Detection.
static const Detection* rowFromRecord(const BlackBox::DetRecord& r) {
    static Detection row;
    memset(&row, 0, sizeof row);
    memcpy(row.mac, r.mac, 6);
    row.rssi      = r.rssi;
    row.channel   = r.channel;
    row.type      = r.type < (uint8_t)DetectionType::COUNT ? (DetectionType)r.type
                                                           : DetectionType::UNKNOWN;
    row.conf      = r.conf <= (uint8_t)Confidence::HIGH_CONF ? (Confidence)r.conf
                                                             : Confidence::LOW_CONF;
    row.restored  = 1;
    row.firstSeen = r.epoch;        // a wall-clock second, not a millis() stamp
    row.hits      = r.hits ? r.hits : 1;
    row.prevRssi  = r.rssi;
    memcpy(row.name, r.name, sizeof row.name);
    row.name[sizeof row.name - 1] = '\0';
    // The vendor is a pointer into the signature tables everywhere else, and
    // the text read back from flash has nowhere to live -- so the row keeps
    // the name it was given and leaves the vendor empty, which vendorText()
    // already handles.
    return &row;
}

uint16_t uiLogRowCount(const DetectionEngine& eng) {
    if (s_cat != DetectionType::UNKNOWN) { buildCategory(eng); return s_catN; }
    ensureIndex(eng);
    return (uint16_t)(eng.logCount() + LogIndex::count());
}

const Detection* uiLogRow(const DetectionEngine& eng, int idx) {
    if (idx < 0) return nullptr;
    if (s_cat != DetectionType::UNKNOWN) {
        // Built by the uiLogRowCount() that every caller makes first; the
        // ring index is checked again in case it shrank in between.
        if (idx < s_catRingN) {
            if (s_catIdx[idx] >= eng.logCount()) return nullptr;
            return eng.logAt(s_catIdx[idx]);
        }
        const uint16_t want = (uint16_t)(idx - s_catRingN);
        if (want >= s_catBbN) return nullptr;
        // Records added since the walk all landed at the newest end.
        const uint16_t shift = (uint16_t)(BlackBox::detectionsKept() - s_catBbKept);
        if (!s_pageOk || s_pageKind != PageKind::CATEGORY ||
            want < s_pageFrom || want >= (uint16_t)(s_pageFrom + s_pageGot)) {
            uint16_t at[PAGE];
            uint8_t n = 0;
            for (uint16_t r = want; r < s_catBbN && n < PAGE; r++) at[n++] = (uint16_t)(s_catBb[r] + shift);
            s_pageFrom = want;
            s_pageGot  = (uint8_t)BlackBox::readDetectionsAt(at, n, s_page);
            s_pageOk   = s_pageGot > 0;
            s_pageKind = s_pageOk ? PageKind::CATEGORY : PageKind::NONE;
            if (!s_pageOk) return nullptr;
        }
        if (want >= (uint16_t)(s_pageFrom + s_pageGot)) return nullptr;
        return rowFromRecord(s_page[want - s_pageFrom]);
    }
    if (idx < (int)eng.logCount()) return eng.logAt((uint8_t)idx);

    const uint16_t want = (uint16_t)(idx - eng.logCount());
    if (want >= LogIndex::count()) return nullptr;
    if (!s_pageOk || s_pageKind != PageKind::DEVICES ||
        want < s_pageFrom || want >= (uint16_t)(s_pageFrom + s_pageGot)) {
        uint16_t at[PAGE];
        uint8_t n = 0;
        for (uint16_t r = want; r < LogIndex::count() && n < PAGE; r++) {
            uint16_t p;
            if (!LogIndex::position(r, p)) break;
            at[n++] = p;
        }
        s_pageFrom = want;
        s_pageGot  = (uint8_t)BlackBox::readDetectionsAt(at, n, s_page);
        // Short only if records were worn away mid-list; anything past
        // them would land on the wrong row, so the page ends there.
        s_pageOk   = s_pageGot > 0;
        s_pageKind = s_pageOk ? PageKind::DEVICES : PageKind::NONE;
        if (!s_pageOk) return nullptr;
    }
    if (want >= (uint16_t)(s_pageFrom + s_pageGot)) return nullptr;
    return rowFromRecord(s_page[want - s_pageFrom]);
}

// ---- EVENTS: the black box's records as they are, newest first --------------
static const BlackBox::DetRecord* eventAt(uint16_t want) {
    const uint16_t kept = BlackBox::detectionsKept();
    if (kept != s_eventSig) { s_eventSig = kept; invalidatePage(); }
    if (want >= kept) return nullptr;
    if (!s_pageOk || s_pageKind != PageKind::EVENTS ||
        want < s_pageFrom || want >= (uint16_t)(s_pageFrom + s_pageGot)) {
        s_pageFrom = want;
        s_pageGot  = (uint8_t)BlackBox::readDetections(want, PAGE, s_page);
        s_pageOk   = s_pageGot > 0;
        s_pageKind = s_pageOk ? PageKind::EVENTS : PageKind::NONE;
        if (!s_pageOk) return nullptr;
    }
    if (want >= (uint16_t)(s_pageFrom + s_pageGot)) return nullptr;
    return &s_page[want - s_pageFrom];
}

LogView uiLogView() { return g_view; }
void uiLogSetView(LogView view) {
    if (view == g_view) return;
    g_view = view;
    g_scroll = 0;
    invalidatePage();
}

// Tabs sit under the corner icons, clear of their finger-sized hit zones.
static bool tabsShown() { return s_cat == DetectionType::UNKNOWN && !Theme::compact(); }
static int  listTop()   { return tabsShown() ? 40 : 16; }
static void viewTabGeom(int screenW, int& y, int& h, int& devX, int& evtX, int& bw) {
    y = 18; h = 18;
    const int gap = 4;
    int total = screenW >= 400 ? 220 : 126;
    const int safe = screenW - 112;
    if (total > safe) total = safe;
    if (total < 92) total = 92;
    bw = (total - gap) / 2;
    devX = (screenW - (bw * 2 + gap)) / 2;
    evtX = devX + bw + gap;
}
LogViewTap uiLogHitView(int x, int y, int screenW, int screenH) {
    (void)screenH;
    if (!tabsShown()) return LogViewTap::NONE;
    int ty, th, dx, ex, bw;
    viewTabGeom(screenW, ty, th, dx, ex, bw);
    if (y < ty || y >= ty + th) return LogViewTap::NONE;
    if (x >= dx && x < dx + bw) return LogViewTap::DEVICES;
    if (x >= ex && x < ex + bw) return LogViewTap::EVENTS;
    return LogViewTap::NONE;
}
static void drawViewTabs(TFT_eSPI& t) {
    int y, h, dx, ex, bw;
    viewTabGeom(t.width(), y, h, dx, ex, bw);
    Theme::drawButton(t, dx, y, bw, h, "DEVICES", g_view == LogView::DEVICES);
    Theme::drawButton(t, ex, y, bw, h, "EVENTS",  g_view == LogView::EVENTS);
}

// The last minute of signal (the trail's samples, about four seconds apart)
// as a small line, oldest on the left.
static void drawRowSparkline(TFT_eSPI& t, const Detection& d, int x, int y, int w, int h) {
    const uint8_t n = d.sparkCount;
    int px = 0, py = 0;
    for (uint8_t i = 0; i < n; i++) {
        int rv = Trail::sparkAt(d, (uint8_t)(n - 1 - i));
        if (rv < -90) rv = -90;
        if (rv > -40) rv = -40;
        const int sx = x + (int)i * (w - 1) / (int)(n - 1);
        const int sy = y + h - 1 - (rv + 90) * (h - 1) / 50;
        if (i) t.drawLine(px, py, sx, sy, Theme::VAPOR_PINK);
        px = sx; py = sy;
    }
    t.fillCircle(px, py, 1, Theme::WHITE);
}

void uiLogLeave() {
    s_cat = DetectionType::UNKNOWN;
    releaseCategory();
    // The index's position list (up to 4 KB) is only for this screen; it
    // used to stay allocated from the first LOG visit until a restart.
    if (LogIndex::filtering()) LogIndex::release();
    s_indexWanted = true;
}

void uiLogInit(TFT_eSPI& t) {
    g_scroll = 0;
    g_view = LogView::DEVICES;
    s_eventSig = BlackBox::detectionsKept();
    invalidatePage();
    s_indexWanted = true;
    // fillScreen() relies on TFT_eSPI's base-class width/height, which
    // TFT_eSprite::createSprite() never updates — it leaves stale
    // remnants of whatever screen was drawn before when t is a sprite.
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiLogScroll(int delta) {
    invalidatePage();
    g_scroll += delta;
    if (g_scroll < 0) g_scroll = 0;
}

// RING (tag_ring.h): on a tracker's panel, on the boards built with it, a
// full-width row of its own between IGNORE/MORE INFO and CANCEL. The panel
// grows by that row; nothing else moves.
static bool s_ringRow = false;
static bool s_ringing = false;
static int  s_rgX, s_rgY, s_rgW, s_rgH;
void uiLogSetConfirmRing(bool show) { s_ringRow = show; }
void uiLogSetRinging(bool on)       { s_ringing = on; }

// Confirm panel geometry/drawing/hit-test. A 2x2 grid (WATCH/HUNT on
// top, INFO/CANCEL below) rather than the single row of three
// ui_rawscan.cpp's identical-minus-INFO panel uses (see that module's
// own comment for why it doesn't get a fourth button) -- a single row
// of four got too cramped on the narrowest 240px rotation once CANCEL
// had to share the row with three other labels.
static void confirmRects(int screenW, int screenH,
                          int& px, int& py, int& pw, int& ph,
                          int& wX, int& wY, int& wW, int& wH,
                          int& huX, int& huY, int& huW, int& huH,
                          int& infX, int& infY, int& infW, int& infH,
                          int& igX, int& igY, int& igW, int& igH,
                          int& cnX, int& cnY, int& cnW, int& cnH) {
    pw = screenW - 40;
    if (pw > 240) pw = 240;
    if (Theme::compact()) {
        // 135 rows: no question line, the name in the built-in face, and
        // shorter buttons closer together. Same five, same places.
        pw = screenW - 16;
        const int margin = 6, gap = 4, btnH = 20;
        ph = 104 + (s_ringRow ? btnH + gap : 0);
        px = (screenW - pw) / 2;
        py = (screenH - ph) / 2;
        const int btnW = (pw - 2 * margin - gap) / 2;
        cnY = py + ph - btnH - margin; cnH = btnH; cnX = px + margin; cnW = pw - 2 * margin;
        s_rgX = cnX; s_rgW = cnW; s_rgH = btnH; s_rgY = cnY - gap - btnH;
        igY = infY = (s_ringRow ? s_rgY : cnY) - gap - btnH; igH = infH = btnH;
        igX = px + margin; igW = btnW; infX = igX + btnW + gap; infW = btnW;
        wY = huY = igY - gap - btnH; wH = huH = btnH;
        wX = px + margin; wW = btnW; huX = wX + btnW + gap; huW = btnW;
        return;
    }
    // Was 132 for a 2x2 grid. IGNORE makes it three rows: WATCH/HUNT,
    // IGNORE/MORE INFO, then CANCEL alone across the bottom. CANCEL gets
    // the full width because it is the one button you hit by reflex and
    // the one that must never be mistaken for its neighbour.
    const int margin = 10, gap = 8, btnH = 24;
    ph = 164 + (s_ringRow ? btnH + gap : 0);
    px = (screenW - pw) / 2;
    py = (screenH - ph) / 2;
    int btnW = (pw - 2 * margin - gap) / 2;

    cnY = py + ph - btnH - margin;
    cnH = btnH;
    cnX = px + margin;
    cnW = pw - 2 * margin;
    s_rgX = cnX; s_rgW = cnW; s_rgH = btnH; s_rgY = cnY - gap - btnH;

    igY = infY = (s_ringRow ? s_rgY : cnY) - gap - btnH;
    igH = infH = btnH;
    igX  = px + margin;       igW  = btnW;
    infX = igX + btnW + gap;  infW = btnW;

    wY = huY = igY - gap - btnH;
    wH = huH = btnH;
    wX  = px + margin;      wW  = btnW;
    huX = wX + btnW + gap;  huW = btnW;
}

LogConfirmTap uiLogHitConfirm(int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH, infX, infY, infW, infH,
        igX, igY, igW, igH, cnX, cnY, cnW, cnH;
    confirmRects(screenW, screenH, px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH,
                 infX, infY, infW, infH, igX, igY, igW, igH, cnX, cnY, cnW, cnH);
    if (x >= wX && x <= wX + wW && y >= wY && y <= wY + wH) return LogConfirmTap::WATCH;
    if (x >= huX && x <= huX + huW && y >= huY && y <= huY + huH) return LogConfirmTap::HUNT;
    if (x >= igX && x <= igX + igW && y >= igY && y <= igY + igH) return LogConfirmTap::IGNORE;
    if (x >= infX && x <= infX + infW && y >= infY && y <= infY + infH) return LogConfirmTap::INFO;
    if (x >= cnX && x <= cnX + cnW && y >= cnY && y <= cnY + cnH) return LogConfirmTap::CANCEL;
    if (s_ringRow && x >= s_rgX && x <= s_rgX + s_rgW && y >= s_rgY && y <= s_rgY + s_rgH) return LogConfirmTap::RING;
    return LogConfirmTap::NONE;
}

static bool    s_whereHas = false;
static int32_t s_whereLat = 0, s_whereLon = 0;
void uiLogSetConfirmWhere(bool has, int32_t lat7, int32_t lon7) {
    s_whereHas = has; s_whereLat = lat7; s_whereLon = lon7;
}

// "SEEN AT 41.43910,-123.69580" (Bluff Creek, where the 1967 film was shot):
// five decimals is about a metre, more than any fix this board is given can
// claim.
static void whereText(char* out, size_t n) {
    const long la = (long)s_whereLat, lo = (long)s_whereLon;
    snprintf(out, n, "SEEN AT %s%ld.%05ld,%s%ld.%05ld",
             la < 0 ? "-" : "", labs(la) / 10000000L, (labs(la) % 10000000L) / 100L,
             lo < 0 ? "-" : "", labs(lo) / 10000000L, (labs(lo) % 10000000L) / 100L);
}

static void drawConfirmPanel(TFT_eSPI& t, int w, int h, const char* label, bool watched, bool hunted, bool ignored) {
    int px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH, infX, infY, infW, infH,
        igX, igY, igW, igH, cnX, cnY, cnW, cnH;
    confirmRects(w, h, px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH,
                 infX, infY, infW, infH, igX, igY, igW, igH, cnX, cnY, cnW, cnH);
    t.fillRoundRect(px, py, pw, ph, 6, Theme::BG);
    t.drawRoundRect(px, py, pw, ph, 6, Theme::PURPLE);

    if (Theme::compact()) {
        t.setTextWrap(false);
        t.setTextSize(2);
        char nm[24];
        snprintf(nm, sizeof nm, "%s", label);
        while (nm[0] && t.textWidth(nm) > pw - 12) nm[strlen(nm) - 1] = '\0';
        t.setTextColor(Theme::RED, Theme::BG);
        t.setCursor(px + (pw - t.textWidth(nm)) / 2, py + 6);
        t.print(nm);
        Theme::drawButton(t, wX, wY, wW, wH, watched ? "UNWATCH" : "WATCH", watched, 1);
        Theme::drawButton(t, huX, huY, huW, huH, hunted ? "STOP HUNT" : "HUNT", hunted, 1);
        Theme::drawButton(t, igX, igY, igW, igH, ignored ? "UN-IGNORE" : "IGNORE", ignored, 1);
        Theme::drawButton(t, infX, infY, infW, infH, "MORE INFO", false, 1);
        if (s_ringRow) Theme::drawButton(t, s_rgX, s_rgY, s_rgW, s_rgH, s_ringing ? "RINGING..." : "RING IT", s_ringing, 1);
        Theme::drawButton(t, cnX, cnY, cnW, cnH, "CANCEL", false, 1);
        return;
    }

    t.setTextWrap(false);
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    char where[40];
    if (s_whereHas) whereText(where, sizeof where);
    const char* q = s_whereHas ? where : "TRACK THIS TARGET?";
    int qw = t.textWidth(q);
    t.setCursor(px + (pw - qw) / 2, py + 8);
    t.print(q);

    // The Bangers glyph table is uppercase-only (it was built for
    // hardcoded shout-caps strings like "RING"/"FLOCK") -- lowercase
    // letters have no glyph and silently vanish (bangersFind() returns
    // null, drawBangersPass() skips it), which is why a real device
    // label like "Apple" rendered as just "A". Upper-case a local copy
    // before measuring/drawing rather than touching the caller's label.
    char upperLabel[32];
    uint8_t li = 0;
    for (; label[li] && li < sizeof(upperLabel) - 1; li++) upperLabel[li] = toupper((unsigned char)label[li]);
    upperLabel[li] = 0;

    int lw = Theme::bangersTextWidth(upperLabel, Theme::BangersSize::MD);
    int maxLw = pw - 16;
    if (lw > maxLw) lw = maxLw; // clipped, not shrunk -- real labels fit comfortably as-is
    Theme::drawBangersText(t, px + (pw - lw) / 2, py + 26, upperLabel, Theme::RED, Theme::BangersSize::MD);

    // See ui_rawscan.cpp's copy of this panel: toggling, so the label names
    // the next tap rather than the thing already done.
    Theme::drawButton(t, wX, wY, wW, wH, watched ? "UNWATCH" : "WATCH", watched);
    // Toggles like WATCH beside it -- see that button's comment.
    Theme::drawButton(t, huX, huY, huW, huH, hunted ? "STOP HUNT" : "HUNT", hunted);
    // Toggles too (issue #18): the only way to tell a device was ignored used
    // to be tapping IGNORE again and reading which toast came back.
    Theme::drawButton(t, igX, igY, igW, igH, ignored ? "UN-IGNORE" : "IGNORE", ignored);
    Theme::drawButton(t, infX, infY, infW, infH, "MORE INFO", false);
    // RING: asks the tracker to beep (tag_ring.h). Held down while it does.
    if (s_ringRow) Theme::drawButton(t, s_rgX, s_rgY, s_rgW, s_rgH, s_ringing ? "RINGING..." : "RING IT", s_ringing);
    Theme::drawButton(t, cnX, cnY, cnW, cnH, "CANCEL", false);
}

// Row geometry, shared by uiLogTick() (drawing) and uiLogRowAt() (hit
// testing) so the two can never drift apart -- same reasoning as
// ui_rawscan.cpp's rowLayout(): rowH depends on live font metrics, not
// a compile-time constant.
static void rowLayout(TFT_eSPI& t, int bodyTop, int& detailY, int& rowH) {
    if (Theme::compact()) {
        // One line a row on a 135-row screen: type, name or address,
        // signal, time. The address and the count are a press away, on
        // MORE INFO.
        t.setTextSize(1);
        detailY = 3;
        rowH = t.fontHeight() + 7;
        (void)bodyTop;
        return;
    }
    t.setTextSize(2);
    int nameH = t.fontHeight();
    Theme::bodyFontOn(t);           // the detail line's face (16 rows on the large panels)
    int detailH = t.fontHeight();
    Theme::bodyFontOff(t);
    // Each row is a card now, the same panel Settings draws: two pixels of
    // air above the type label, three below the detail line, and the card's
    // own two-pixel gap under that.
    const int topPad = 3;
    detailY = topPad + nameH;
    rowH = topPad + nameH + detailH + 3 + 2;
    (void)bodyTop;
}

int uiLogRowAt(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    Theme::ButtonBarGeom bar = Theme::computeButtonBar(screenW, screenH);
    const int bodyTop = listTop(), bodyBottom = bar.y - 4;
    if (g_view == LogView::EVENTS && s_cat == DetectionType::UNKNOWN) return -1;   // view only
    if (y < bodyTop || y >= bodyBottom) return -1;
    int detailY, rowH;
    rowLayout(t, bodyTop, detailY, rowH);
    return g_scroll + (y - bodyTop) / rowH;
}

void uiLogTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, int scrollOffset,
               bool confirmPending, const char* confirmLabel,
               bool infoPending, const char* infoTypeName, const char* infoText,
               bool confirmWatched, bool confirmHunted, bool confirmIgnored) {
    int w = t.width();
    int h = t.height();

    Theme::ButtonBarGeom bar = Theme::computeButtonBar(w, h);
    const int bodyTop    = listTop();
    const int bodyBottom = bar.y - 4;
    const int bodyH      = bodyBottom - bodyTop;


    // Body -- whatever background style CLEAR is showing, drawn at
    // reduced strength behind the list, same treatment Settings' body
    // got (see Theme::dimPaletteForOverlay()'s comment). Rows never had
    // a full-row fillRect of their own to begin with (just a
    // drawFastHLine separator plus per-field two-arg setTextColor()
    // calls, which already erase their own glyph cells against
    // Theme::BG), so this drops in with no further changes needed.
    Theme::Palette saved = Theme::dimPaletteForOverlay(179);
        // The background starts at the TOP OF THE SCREEN, not at the body's own
    // top. Those first sixteen rows used to be the title bar's; nothing owns
    // them now except the two corner buttons, which draw their own opaque
    // boxes over whatever is behind them. Leaving the animation to start
    // below them left a flat dead strip across the top of this screen --
    // the same relic CLEAR had, and the same fix.
    //
    // Only the BACKGROUND moves. Everything else on this screen still
    // begins where it did, so no content shifts.
    const int bgTop = 0;
if (!Theme::stillBackdrop(t)) switch (Settings::background()) {
        case Settings::Background::STARFIELD: Theme::drawStarfield(t, now, bgTop, bodyBottom); break;
        case Settings::Background::TOASTERS:   Theme::drawFlyingToasters(t, now, bgTop, bodyBottom); break;
        case Settings::Background::AQUARIUM:   Theme::drawAquarium(t, now, bgTop, bodyBottom); break;
        case Settings::Background::TERMINAL:   Theme::drawTerminalLog(t, now, bgTop, bodyBottom); break;
        case Settings::Background::FIREFLIES:  Theme::drawFireflies(t, now, bgTop, bodyBottom); break;
        case Settings::Background::FIRE:       Theme::drawFire(t, now, bgTop, bodyBottom); break;
        case Settings::Background::SNOWFALL:   Theme::drawSnowfall(t, now, bgTop, bodyBottom); break;
        case Settings::Background::SPECTRUM:   Theme::drawGibson(t, now, bgTop, bodyBottom, eng); break;
        case Settings::Background::SYNTHWAVE: Theme::drawSynthwave(t, now, bgTop, bodyBottom); break;
        case Settings::Background::ALLEY:     Theme::drawAlley(t, now, bgTop, bodyBottom); break;
        // Fills rather than skips -- see the note in drawActiveBackground.
        case Settings::Background::BLACK:      t.fillRect(0, bgTop, t.width(), bodyBottom - bgTop, Theme::BG); break;
        default:                               if (!Theme::drawForkBackground(t, Settings::background(), now, bgTop, bodyBottom)) Theme::drawDigitalRain(t, now, bgTop, bodyBottom, true); break;
    }
    Theme::restorePalette(saved);
    // Title bar
    char title[40];
    if (s_cat != DetectionType::UNKNOWN) {
        uiLogRowCount(eng);
        // Live now / everything this session, as the fork's pills showed.
        snprintf(title, sizeof(title), ">> %s  %u NOW / %u <<", uiLogCategoryLabel(s_cat),
                 (unsigned)s_catLive, (unsigned)s_catN);
    } else {
        const bool events = g_view == LogView::EVENTS && tabsShown();
        snprintf(title, sizeof(title), ">> LOG  (%u) <<",
                 (unsigned)(events ? BlackBox::detectionsKept() : uiLogRowCount(eng)));
    }
    Theme::drawTitleBar(t, title);
    if (tabsShown()) drawViewTabs(t);
    if (s_cat != DetectionType::UNKNOWN) {
        // The title bar draws no title any more (only its corner icons), so
        // the category names itself in that strip, between the icons.
        const char* shown = title + 3;                   // without the ">> "
        char line[40];
        snprintf(line, sizeof line, "%.*s", (int)strlen(shown) - 3, shown);   // nor " <<"
        t.setTextSize(1);
        t.setTextColor(Theme::CYAN, Theme::BG);
        const int tw = t.textWidth(line);
        t.fillRect((w - tw) / 2 - 3, 2, tw + 6, 12, Theme::BG);
        t.setCursor((w - tw) / 2, 4);
        t.print(line);
    }
    const Theme::ButtonBarMode footer = s_cat != DetectionType::UNKNOWN ? Theme::ButtonBarMode::BACK_CLR
                                                                        : Theme::ButtonBarMode::LOG;

    const bool events = g_view == LogView::EVENTS && tabsShown();
    const uint16_t count = events ? BlackBox::detectionsKept() : uiLogRowCount(eng);

    if (count == 0) {
        // Make the empty state impossible to mistake for a broken screen.
        float pulse = 0.55f + 0.45f * sinf((float)(now % 2000) / 2000.0f * 6.2831853f);
        uint16_t col = Theme::blend(Theme::GREEN, Theme::CYAN, (uint16_t)(pulse * 200.0f));
        t.setTextSize(3);
        t.setTextColor(col, Theme::BG);
        const char* msg = s_cat != DetectionType::UNKNOWN ? "NONE YET"
                        : events ? "NO EVENTS" : "LOG EMPTY";
        int mw = t.textWidth(msg);
        t.setCursor((w - mw) / 2, bodyTop + bodyH / 3);
        t.print(msg);

        t.setTextSize(1);
        t.setTextColor(Theme::CYAN, Theme::BG);
        const char* sub = events ? "first sightings and returns appear here" : "no detections yet";
        int sw = t.textWidth(sub);
        t.setCursor((w - sw) / 2, bodyTop + bodyH / 3 + 35);
        t.print(sub);

        // Own the whole strip below the list, not just the buttons (fork fix,
        // v1.22.1): MORE INFO and the confirm panel draw their buttons here,
        // and on a full-frame display nothing else repaints it, so closing
        // them left their BACK and GOT IT beside the list's own buttons.
        t.fillRect(0, bodyBottom, w, h - bodyBottom, Theme::BG);
        Theme::drawButtonBar(t, ButtonId::LOG, footer);
        if (infoPending)        Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);
        else if (confirmPending) drawConfirmPanel(t, w, h, confirmLabel, confirmWatched, confirmHunted, confirmIgnored);
        return;
    }

    if (events) {
        // One card per event: what happened and when, the signal, who, and
        // whether it is here now. Three small lines, so more fit than DEVICES.
        const int rowH = 34;
        uiClampScroll(g_scroll, count, bodyH, rowH);
        int y = bodyTop, idx = g_scroll;
        const int max = bodyH / rowH;
        for (int i = 0; i < max && idx < count; i++, idx++, y += rowH) {
            const BlackBox::DetRecord* r = eventAt((uint16_t)idx);
            if (!r) break;
            const DetectionType ty = r->type < (uint8_t)DetectionType::COUNT
                                   ? (DetectionType)r->type : DetectionType::UNKNOWN;
            const bool again = (r->flags & BlackBox::DET_AGAIN) != 0;
            Theme::drawListRowPanel(t, w, y, rowH);
            Theme::bodyFontOff(t);
            t.setTextSize(1);

            char stamp[16];
            if (r->epoch) Clock::formatEpochStamp(r->epoch, stamp, sizeof stamp);
            else snprintf(stamp, sizeof stamp, "UP+%lu:%02lu",
                          (unsigned long)(r->upSec / 60u), (unsigned long)(r->upSec % 60u));
            const int stampW = t.textWidth(stamp);
            char what[40];
            snprintf(what, sizeof what, "%s %s", again ? "BACK" : "FIRST", detectionTypeName(ty));
            while (what[0] && t.textWidth(what) > w - stampW - 22) what[strlen(what) - 1] = 0;
            t.setTextColor(again ? Theme::AMBER : Theme::colorFor(ty), Theme::BG);
            t.setCursor(6, y + 3);
            t.print(what);
            t.setTextColor(Theme::VAPOR_PINK, Theme::BG);
            t.setCursor(w - stampW - 8, y + 3);
            t.print(stamp);

            char mac[24];
            Privacy::mac(mac, sizeof mac, r->mac);   // the record keeps the real one
            t.setTextColor(Theme::WHITE, Theme::BG);
            t.setCursor(6, y + 13);
            t.print(mac);
            const char* cf = r->conf == (uint8_t)Confidence::HIGH_CONF ? "HIGH"
                           : r->conf == (uint8_t)Confidence::MED_CONF  ? "MED" : "LOW";
            char sig[40];
            snprintf(sig, sizeof sig, "%ddBm %s x%u", (int)r->rssi, cf, (unsigned)(r->hits ? r->hits : 1));
            const int sigX = 6 + t.textWidth("00:00:00:00:00:00") + 8;
            while (sig[0] && t.textWidth(sig) > w - sigX - 10) sig[strlen(sig) - 1] = 0;
            t.setTextColor(Theme::CYAN, Theme::BG);
            t.setCursor(sigX, y + 13);
            t.print(sig);

            bool here = false;
            for (uint8_t k = 0; k < eng.logCount() && !here; k++) {
                const Detection* d = eng.logAt(k);
                here = d && d->active && d->type == ty && memcmp(d->mac, r->mac, 6) == 0;
            }
            const char* pol = "";
            switch (IgnoreList::policy(r->mac)) {
                case IgnoreList::Policy::IGNORE:       pol = " IGN";    break;
                case IgnoreList::Policy::TRUSTED:      pol = " TRUST";  break;
                case IgnoreList::Policy::ALWAYS_ALERT: pol = " ALWAYS"; break;
                default: break;
            }
            char status[24];
            snprintf(status, sizeof status, "%s%s", here ? "HERE" : "GONE", pol);
            const int statusW = t.textWidth(status);
            char pv[40], who[40];
            const char* reg = Regulars::nameFor(r->mac);
            snprintf(who, sizeof who, "%s", reg ? reg : r->name[0] ? Privacy::name(r->name, pv, sizeof pv)
                                          : r->vendor[0] ? r->vendor : "UNKNOWN");
            while (who[0] && t.textWidth(who) > w - statusW - 22) who[strlen(who) - 1] = 0;
            t.setTextColor(reg ? Theme::VAPOR_PINK : Theme::W95_HILITE, Theme::BG);
            t.setCursor(6, y + 23);
            t.print(who);
            t.setTextColor(here ? Theme::GREEN : Theme::W95_SHADOW, Theme::BG);
            t.setCursor(w - statusW - 8, y + 23);
            t.print(status);
        }
        Theme::drawScrollbar(t, w - 4, bodyTop, bodyH, count, max, g_scroll);
        // Own the whole strip below the list, not just the buttons (fork fix,
        // v1.22.1): MORE INFO and the confirm panel draw their buttons here,
        // and on a full-frame display nothing else repaints it, so closing
        // them left their BACK and GOT IT beside the list's own buttons.
        t.fillRect(0, bodyBottom, w, h - bodyBottom, Theme::BG);
        Theme::drawButtonBar(t, ButtonId::LOG, footer);
        if (infoPending) Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);
        return;
    }

    // Row height derived from the actual rendered text heights, not a
    // guessed constant -- the size-2 type label is 16px tall, but the
    // MAC/RSSI/hits line below it used to start at a fixed y+14,
    // running the two lines into each other (confirmed on real
    // hardware: the label's bottom smeared into the MAC line above
    // it).
    // fontHeight() with NO argument -- fontHeight(int) takes a font
    // INDEX (2 means "built-in font #2", not "current font at size
    // 2"), which was silently querying an unrelated font's metrics
    // instead of the GLCD font actually being drawn here.
    t.setTextSize(2);
    int nameH = t.fontHeight();
    Theme::bodyFontOn(t);
    int detailH = t.fontHeight();
    Theme::bodyFontOff(t);
    int detailY, rowH;
    rowLayout(t, bodyTop, detailY, rowH);     // the hit test's numbers, exactly
    const int topPad = detailY - nameH;

    uiClampScroll(g_scroll, count, bodyH, rowH);
    int y = bodyTop;
    int idx = g_scroll;
    int max = (bodyH / rowH);

    for (int i = 0; i < max && idx < count; i++, idx++) {
        const Detection* d = uiLogRow(eng, idx);
        if (!d) break;
        // The card: Settings' row panel, so the two screens are one family.
        // It also puts a solid ground under the text, which the synthwave
        // sun used to shine through.
        Theme::drawListRowPanel(t, w, y, rowH);
        if (Theme::compact()) {
            const bool kept = d->restored;
            const uint16_t dim = Theme::W95_SHADOW;
            t.setTextSize(1);
            const int ty = y + detailY;
            t.setTextColor(kept ? dim : Theme::colorFor(d->type), Theme::BG);
            t.setCursor(6, ty);
            t.print(detectionTypeName(d->type));
            char ts[12];
            if (d->restored) Clock::formatEpochStamp(d->firstSeen, ts, sizeof(ts));
            else             Clock::formatStamp(d->firstSeen, ts, sizeof(ts));
            const int tsX = w - 10 - t.textWidth(ts);
            t.setTextColor(kept ? dim : Theme::VAPOR_PINK, Theme::BG);
            t.setCursor(tsX, ty);
            t.print(ts);
            char rs[8];
            snprintf(rs, sizeof rs, "%d", d->rssi);
            const int rsX = tsX - 6 - t.textWidth("-100");
            t.setTextColor(kept ? dim : Theme::CYAN, Theme::BG);
            t.setCursor(rsX + t.textWidth("-100") - t.textWidth(rs), ty);
            t.print(rs);
            // The name, or the regulars' name for it, or the address's tail.
            char nm[40], pv[40];
            const char* reg = Regulars::nameFor(d->mac);
            if (reg)             snprintf(nm, sizeof nm, "%s", reg);
            else if (d->name[0]) snprintf(nm, sizeof nm, "%s", Privacy::name(d->name, pv, sizeof pv));
            else { char mac[24]; Privacy::mac(mac, sizeof mac, d->mac); const size_t ml = strlen(mac);
                   snprintf(nm, sizeof nm, "%s", ml > 8 ? mac + ml - 8 : mac); }
            if (IgnoreList::contains(d->mac)) { char tmp[40]; snprintf(tmp, sizeof tmp, "(IGN) %s", nm); snprintf(nm, sizeof nm, "%s", tmp); }
#if defined(SQW_SMALL)
            // After the type, whichever is wider: GOOGLE_TAG ran into the name.
            int typeW = t.textWidth(detectionTypeName(d->type));
            if (typeW < t.textWidth("EVIL TWIN")) typeW = t.textWidth("EVIL TWIN");
            const int nx = 6 + typeW + 6, nmax = rsX - 6 - nx;
#else
            const int nx = 6 + t.textWidth("EVIL TWIN") + 6, nmax = rsX - 6 - nx;
#endif
            while (nm[0] && t.textWidth(nm) > nmax) nm[strlen(nm) - 1] = '\0';
            t.setTextColor(kept ? dim : (reg ? Theme::VAPOR_PINK : Theme::WHITE), Theme::BG);
            t.setCursor(nx, ty);
            t.print(nm);
            y += rowH;
            continue;
        }

        // A row the black box kept from an earlier boot is drawn faded: it
        // is history, and it sat beside live rows looking exactly like one.
        const bool kept = d->restored;
        const uint16_t dim = Theme::W95_SHADOW;

        // Type label (colored), in the system font whatever the row before
        // left behind.
        // A category list leads with who it is (its name, a regular's name
        // or the maker) and puts the type on the line below: the column
        // already says what kind of thing every row is.
        const bool byName = s_cat != DetectionType::UNKNOWN;
        char lead[24];
        if (byName) {
            char pv[40];
            const char* reg = Regulars::nameFor(d->mac);
            const char* who = reg ? reg : d->name[0] ? Privacy::name(d->name, pv, sizeof pv)
                            : vendorText(*d)[0] ? vendorText(*d) : detectionTypeName(d->type);
            snprintf(lead, sizeof lead, "%s", who);
        } else {
            snprintf(lead, sizeof lead, "%s", detectionTypeName(d->type));
        }
        Theme::bodyFontOff(t);
        t.setTextSize(2);
        // Room left for the time at the right edge.
        if (byName) while (lead[0] && t.textWidth(lead) > w - 92) lead[strlen(lead) - 1] = 0;
        t.setTextColor(kept ? dim : Theme::colorFor(d->type), Theme::BG);
        t.setCursor(8, y + topPad);
        t.print(lead);
        const int labelEnd = 8 + t.textWidth(lead);

        // MAC + RSSI line, in the body font (the system font at size 1
        // everywhere but the large panels). The type, in a category list.
        Theme::bodyFontOn(t);
        t.setTextColor(kept ? dim : Theme::WHITE, Theme::BG);
        char mac[24];
        if (byName) snprintf(mac, sizeof mac, "%s", detectionTypeName(d->type));
        else        Privacy::mac(mac, sizeof mac, d->mac);
        t.setCursor(8, y + detailY);
        t.print(mac);

        // RSSI — MAC above runs "XX:XX:XX:XX:XX:XX" (17 chars, 102px
        // in the system font) starting from x=8, so this column can't
        // start before ~114 without drawing on top of it. Measured, so the
        // body font's wider digits move the columns with them: 116 and 168
        // in the system font, as they always were.
        const int rssiX = 8 + t.textWidth("00:00:00:00:00:00") + 6;
        const int hitsX = rssiX + t.textWidth("-100dBm") + 10;
        t.setTextColor(kept ? dim : Theme::CYAN, Theme::BG);
        t.setCursor(rssiX, y + detailY);
        t.printf("%ddBm", d->rssi);
        // Closer or further since a couple of seconds ago, for a row that is
        // actually here: green up for nearer, red down for further, nothing
        // for the few dB of wobble a still device makes. The same arrow, and
        // the same deadband, as the raw scan's NEARBY list.
        // Once the trail holds the last few readings this is the trend over
        // them (a cyan dash when it is holding steady); until then, the
        // two-point arrow so a new row still shows which way it is going.
        if (!kept && d->active) {
            const int ax = rssiX + t.textWidth("-100dBm") + 3, ay = y + detailY + (detailH - 7) / 2;
            int dir;
            if (d->sparkCount >= 4) dir = Trail::trend(*d);
            else {
                const int delta = (int)d->rssi - (int)d->prevRssi;
                dir = delta >= 4 ? 1 : delta <= -4 ? -1 : 2;
            }
            if (dir == 1)       t.fillTriangle(ax, ay + 6, ax + 6, ay + 6, ax + 3, ay, Theme::GREEN);
            else if (dir == -1) t.fillTriangle(ax, ay, ax + 6, ay, ax + 3, ay + 6, Theme::RED);
            else if (dir == 0)  t.drawFastHLine(ax, ay + 3, 6, Theme::CYAN);
        }

        // Hits
        t.setTextColor(kept ? dim : Theme::VAPOR_PURPLE, Theme::BG);
        t.setCursor(hitsX, y + detailY);
        // Plus what it matched on (MFG, UUID, OUI, SSID...), where that fits
        // before the ignored tag. Rows read back from flash never knew.
        char hitsTxt[20];
        const char* ev = evidenceKindShortName(d->evidence);
        if (ev[0]) snprintf(hitsTxt, sizeof hitsTxt, "x%u %s", d->hits, ev);
        else       snprintf(hitsTxt, sizeof hitsTxt, "x%u", d->hits);
        while (t.textWidth(hitsTxt) > w - 14 - hitsX && strlen(hitsTxt) > 2) hitsTxt[strlen(hitsTxt) - 1] = 0;
        t.print(hitsTxt);
        const int hitsEnd = hitsX + t.textWidth(hitsTxt);

        // An ignored device says so on its row (issue #18): a grey tag at the
        // end of the detail line, IGNORED where it fits and IGN where the
        // screen is narrow. Grey, because an ignored device is one that has
        // been told to be quiet.
        if (IgnoreList::contains(d->mac)) {
            const char* tag = "IGNORED";
            if (w - 14 - t.textWidth(tag) - 4 < hitsEnd + 6) tag = "IGN";
            const int tw2 = t.textWidth(tag) + 4;
            const int tx  = w - 14 - tw2;
            if (tx >= hitsEnd + 6) {
                t.fillRoundRect(tx, y + detailY - 1, tw2, detailH + 1, 2, Theme::W95_SHADOW);
                t.setTextColor(Theme::WHITE, Theme::W95_SHADOW);
                t.setCursor(tx + 2, y + detailY);
                t.print(tag);
            }
        }

        // Timestamp (right edge)
        // Wall-clock once somebody has set it, minutes-since-boot until
        // then -- which is what this column always was. A row reading
        // "71581:47" was 71581 minutes of uptime, technically an ordering
        // and nothing more.
        char ts[12];
        // A row the black box kept from an earlier boot carries its
        // wall-clock second instead of a millis() stamp.
        if (d->restored) Clock::formatEpochStamp(d->firstSeen, ts, sizeof(ts));
        else             Clock::formatStamp(d->firstSeen, ts, sizeof(ts));
        int tw = t.textWidth(ts);
        t.setTextColor(kept ? dim : Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(w - tw - 14, y + topPad);
        t.print(ts);

        // The device's own name, in the gap between the type label and the
        // timestamp. Detection has carried this field all along and nothing
        // ever drew it, so a Flipper called "Ozzyx", a Pwnagotchi's name,
        // an iBeacon's deployment and a drone's serial were all being
        // captured and then thrown away at the last step.
        //
        // Truncated to whatever actually fits rather than clipped by the
        // driver: the timestamp is drawn already and text written past it
        // would land on top of it. Two characters of margin at each end
        // keep the columns visibly separate at a glance.
        // A regular's neighbour-name comes first, in pink, then whatever the
        // device calls itself. "Gary" on its own when it calls itself nothing.
        // The last minute of signal, just left of the time, when the gap is
        // wide enough that the name keeps its room. Text always wins.
        const int nameX = labelEnd + 8;
        int nameRight = (w - tw - 14) - 6;
        if (!kept && d->active && d->sparkCount >= 3) {
            const int sw = 30, sh = 9, sx = (w - tw - 14) - sw - 8;
            if (sx >= nameX + 18) {
                drawRowSparkline(t, *d, sx, y + topPad + (nameH - sh) / 2, sw, sh);
                nameRight = sx - 5;
            }
        }
        const char* reg = Regulars::nameFor(d->mac);
        if (!byName && (d->name[0] || reg)) {
            const int nameMax = nameRight - nameX;
            if (nameMax > 0) {
                char nm[sizeof(d->name) + 16];
                char pv[40];
                const char* own = Privacy::name(d->name, pv, sizeof pv);
                if (reg && d->name[0]) snprintf(nm, sizeof nm, "%s: %s", reg, own);
                else if (reg)          snprintf(nm, sizeof nm, "%s", reg);
                else                   snprintf(nm, sizeof nm, "%s", own);
                while (nm[0] && t.textWidth(nm) > nameMax) nm[strlen(nm) - 1] = '\0';
                if (nm[0]) {
                    // Centred against the size-2 type label beside it.
                    // Sharing its top edge would leave the small text
                    // hanging off the cap height of the big text.
                    t.setTextColor(kept ? dim : (reg ? Theme::VAPOR_PINK : Theme::WHITE), Theme::BG);
                    t.setCursor(nameX, y + topPad + (nameH - detailH) / 2);
                    t.print(nm);
                }
            }
        }

        y += rowH;
    }
    Theme::bodyFontOff(t);

    // Scroll position indicator -- reserved 10px on the right edge
    // (the timestamp column above already stops short of the true
    // edge to make room for it) so there's finally a visual hint this
    // list can hold more than what's on screen.
    Theme::drawScrollbar(t, w - 4, bodyTop, bodyH, count, max, g_scroll);

    // Bottom soft buttons
    Theme::drawButtonBar(t, ButtonId::LOG, footer);

    if (infoPending)        Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);
    else if (confirmPending) drawConfirmPanel(t, w, h, confirmLabel, confirmWatched, confirmHunted, confirmIgnored);
}
