// SquachWatch-CYD — ALERT screen implementation
#include "ui_alert.h"
#if defined(FREENOVE35_N)
#include "december.h"
#endif
#include "theme.h"
#include "settings.h"
#include "privacy.h"
#include "signatures.h"
#include "detection.h"
#include "ignore_list.h"
#include <Arduino.h>


static Detection s_last;
static bool s_touched = false;
static bool s_snoozePrompt = false;
static uint8_t s_snoozeStep = 0;
static uint32_t s_snoozeLastTap = 0;
void uiAlertSetSnoozePrompt(bool enabled) {
    s_snoozePrompt = enabled;
    if (!enabled) s_snoozeStep = 0;
}
bool uiAlertSnoozePrompt() { return s_snoozePrompt; }
void uiAlertAdvanceSnooze(uint32_t now) {
    s_snoozeStep = (uint8_t)(s_snoozeStep % 6u + 1u);
    s_snoozeLastTap = now;
    s_snoozePrompt = true;
}
bool uiAlertSnoozeDue(uint32_t now) {
    return s_snoozePrompt && (uint32_t)(now - s_snoozeLastTap) >= 3000u;
}
uint8_t uiAlertSnoozeStep() { return s_snoozeStep; }
static uint16_t snoozeProgress(uint32_t now) {
    if (!s_snoozePrompt) return 0;
    const uint32_t elapsed = (uint32_t)(now - s_snoozeLastTap);
    if (elapsed >= 3000u) return 0;
    return (uint16_t)(1000u - elapsed * 1000u / 3000u);
}
static bool s_redacted = false;
static uint8_t s_queueCount = 0;
void uiAlertSetQueue(uint8_t count) { s_queueCount = count; }
void uiAlertSetRedacted(bool r) { s_redacted = r; }

// Six saturated stops blended pairwise. The same construction the CLEAR
// headline's rainbow uses, and for the same reason: RGB332 has 8 levels of
// red and green but only FOUR of blue, so a computed HSV sweep bands badly
// while a walk between colours known to survive the downconvert does not.
static uint16_t hue6(uint32_t pos) {
    static const uint16_t STOPS[6] = {
        Theme::RED, Theme::AMBER, Theme::GREEN,
        Theme::CYAN, Theme::VAPOR_PURPLE, Theme::PINK
    };
    pos %= 1536u;
    const unsigned i = pos >> 8;
    return Theme::blend(STOPS[i], STOPS[i == 5 ? 0 : i + 1], pos & 255u);
}

static uint16_t lighten(uint16_t c, uint16_t amt) { return Theme::blend(c, Theme::WHITE, amt); }
static uint16_t darken (uint16_t c, uint16_t amt) { return Theme::blend(c, Theme::BLACK, amt); }

// The RGB frame. One full spectrum wrapped exactly once around the
// perimeter, rotating -- so every hue is on screen at all times and the
// border never goes dark or reads as switched off.
//
// The walk is what makes that possible: d is the distance travelled around
// the outer rectangle, continuous from 0 back to P, so the hue at the last
// pixel of the left edge meets the hue at the first pixel of the top. Each
// step paints BORDER_W pixels inward, which means the four corners are
// painted twice -- they agree, because both visits carry the same d.
static const int   BORDER_W  = 2;
// 400 ms per colour stop; fixed-point phase wraps every 2.4 seconds.
static void drawRgbBorder(TFT_eSPI& t, int w, int h, uint32_t now) {
    const uint32_t perimeter = 2u * (w + h);
    if (!perimeter) return;
    const uint32_t phase = (now % 2400u) * 16u / 25u;
    for (int x = 0; x < w; ++x) {
        t.drawFastVLine(x, 0, BORDER_W, hue6(phase + (uint32_t)x * 1536u / perimeter));
        t.drawFastVLine(x, h - BORDER_W, BORDER_W,
                       hue6(phase + (uint32_t)(2 * w + h - 1 - x) * 1536u / perimeter));
    }
    for (int y = 0; y < h; ++y) {
        t.drawFastHLine(w - BORDER_W, y, BORDER_W,
                       hue6(phase + (uint32_t)(w + y) * 1536u / perimeter));
        t.drawFastHLine(0, y, BORDER_W,
                       hue6(phase + (uint32_t)(2 * w + 2 * h - 1 - y) * 1536u / perimeter));
    }
}

// The header strip's bevel, built from the strip's OWN colour rather than
// Win95 grey: the strip is a coloured title bar, and grey chrome around it
// would read as a second, unrelated widget sitting behind the type name.
//
// Pushed harder than the IGNORE button's bevel. That one has five distinct
// greys to build from; a bevel made out of a single colour has only what
// lightening and darkening can reach from that colour, and on a mid purple
// through RGB332 the gentle version came back as almost nothing.
static void stripBevel(TFT_eSPI& t, int x, int y, int w, int stripH, uint16_t c) {
    const uint16_t lit = lighten(c, 170), litSoft = lighten(c, 75);
    const uint16_t shd = darken(c, 170),  shdSoft = darken(c, 75);
    const int R = x + w - 1, Bm = y + stripH - 1;
    t.drawFastHLine(x, y, w, lit);
    t.drawFastHLine(x, y + 1, w, litSoft);
    t.drawFastHLine(x, Bm - 1, w, shdSoft);
    t.drawFastHLine(x, Bm, w, shd);
    t.drawFastVLine(x, y, stripH, lit);
    t.drawFastVLine(x + 1, y, stripH, litSoft);
    t.drawFastVLine(R - 1, y, stripH, shdSoft);
    t.drawFastVLine(R, y, stripH, shd);
}

// Whether the player's selected background animates behind the alert.
// Kept as a named constant rather than inlined so it is one edit to take
// back out, and 0..255 of dim so it can be tuned without touching the
// draw order.
static const bool     ALERT_SHOW_BACKGROUND = true;
static const uint16_t ALERT_PALETTE_DIM     = 150;  // palette knock-back
static const uint8_t  ALERT_BACKGROUND_DIM  = 128;  // every other row to BG

// ALERT gets its own deliberate glitch cadence instead of waiting on
// the shared ambient 5-10s roll -- one right away (so the screen reads
// as glitchy from the first frame, not just eventually), then again at
// 5s/8s/10s, each one louder than the last (see
// Theme::triggerGlitchBurst()'s intensity param), then holding at the
// loudest level every 2.5s for as long as the alert stays up. All of
// it fires through that same shared burst drawBangersText()/
// drawGlitchStatic() everywhere else already read from, so this is
// just a schedule + escalation curve, not a second rendering path.
static uint32_t s_alertStart = 0;
static uint8_t  s_glitchStep = 0;

// step 0 (immediate) -> level 1, step 1 (2.5s) -> level 2, step 2 (4s)
// -> level 3 (screen tear joins in), step 3 (5s) -> level 4 (loudest),
// step 4+ (every 1.25s after) stays pinned at 4. Twice the cadence of
// the original 0/5/8/10s + 2.5s schedule -- same shape, half the wait.
static uint32_t glitchStepOffsetMs(uint8_t step) {
    switch (step) {
        case 0: return 0;
        case 1: return 2500;
        case 2: return 4000;
        case 3: return 5000;
        default: return 5000 + (uint32_t)(step - 3) * 1250;
    }
}
static uint8_t glitchStepLevel(uint8_t step) {
    uint16_t lv = (uint16_t)step + 1;
    return (uint8_t)(lv > 4 ? 4 : lv);
}

static bool     s_first          = false;
static bool     s_night          = false;
static bool     s_lastFree       = false;
static bool     s_spam           = false;
static uint16_t s_spamIdentities = 0;
void uiAlertSetFirst(bool first) { s_first = first; }
void uiAlertSetNight(bool night) { s_night = night; }
void uiAlertSetLastFree(bool lastFree) { s_lastFree = lastFree; }
void uiAlertSetSpam(bool spam, uint16_t identities) {
    s_spam = spam;
    s_spamIdentities = identities;
}

void uiAlertInit(TFT_eSPI& t, const Detection& d) {
    s_last = d;
    s_first = false;
    s_night = false;
    s_lastFree = false;
    s_spam = false;
    s_spamIdentities = 0;
    s_touched = false;
    s_snoozePrompt = false;
    s_snoozeStep = 0;
    s_snoozeLastTap = 0;
    s_alertStart = millis();
    s_glitchStep = 0;
    // fillScreen() relies on TFT_eSPI's base-class width/height, which
    // TFT_eSprite::createSprite() never updates — it leaves stale
    // remnants of whatever screen was drawn before when t is a sprite.
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

// MORE INFO button, bottom-right corner -- every other element on this
// screen (title, target label, confidence, vendor, MAC, RSSI, radar,
// wordmark) stays horizontally centered regardless of rotation, so a
// corner is the one spot guaranteed clear on all of them.
// Every number on this screen was measured against a 320x240 panel and then
// fixed there, so on the 3.5" the card, the radar and the three buttons all
// kept their old sizes and drifted apart around a hole in the middle. These
// scale them together; the narrow case returns exactly what it always did.
static inline bool wideAlert(int w) { return w >= 400; }
static inline int  stripHOf(int w)  { return wideAlert(w) ? 56 : 42; }

static void moreInfoBtnRect(int screenW, int screenH, int& bx, int& by, int& bw, int& bh) {
    // Stacked "MORE"/"INFO" on two lines (see the draw call below)
    // instead of one wide "MORE INFO" row -- a size-2 attempt at a
    // bigger tap target that widened the button instead ate into the
    // running critter animation's clear margin on the narrowest 240px
    // landscape rotation. Going taller instead of wider keeps the
    // footprint narrow enough to actually clear the radar/MAC/wordmark
    // over there while still being a generously padded, easy target.
    // Sized off this font's known 12x16px-per-glyph metrics at size 2
    // (both words are 4 characters, so one width covers both) rather
    // than a live measurement, since these are fixed literal strings,
    // not runtime data -- the actual draw call still centers each line
    // with a live t.textWidth() regardless, so a few px of slop here
    // just shows up as slightly uneven padding, never a layout break.
    bw = wideAlert(screenW) ? 104 : 70;
    bh = wideAlert(screenW) ?  64 : 48;
    bx = screenW - bw - 4;
    by = screenH - bh - 4;
}

// HUNT button, bottom-LEFT corner -- the mirror of moreInfoBtnRect()
// above, and for the same reason: the corners are the only spots
// guaranteed clear of the centered column of text on every rotation.
// Same 70x48 footprint so the two read as a matched pair, even though
// "HUNT" is one short line and doesn't need the height -- matching the
// neighbour matters more here than shrinking to fit the label.
static void huntBtnRect(int screenW, int screenH, int& bx, int& by, int& bw, int& bh) {
    bw = wideAlert(screenW) ? 104 : 70;
    bh = wideAlert(screenW) ?  64 : 48;
    bx = 4;
    by = screenH - bh - 4;
}

// Height of the coloured header strip the detection type is named in. File
// scope rather than a local in the draw function because the IGNORE button
// sits inside this strip and is centred in it -- a number two things have to
// agree on is not one either of them should own privately.


// IGNORE sits in the header strip, at its right-hand end. The bottom two
// corners are taken by HUNT and MORE INFO, and the strip's left-hand end is
// where the detection type is named, so this is the remaining spot that
// stays clear on the narrow rotations as well as the wide ones.
static void ignoreBtnRect(int screenW, int screenH, int& bx, int& by, int& bw, int& bh) {
    (void)screenH;
    // Deliberately smaller than HUNT and MORE INFO, which are 70x48 down
    // in the corners where nothing else goes. Up here it shares the header
    // strip with the target label, and the label's budget is measured off
    // this rect (see the stripHOf(w) block), so every pixel taken here is a
    // pixel taken from the longest type names.
    //
    // 62x28. Thicker than the 54x20 it replaced, and WIDER in step with it
    // rather than just taller: "IGNORE" is 36px at size 1, so inside the 2px
    // bevel 62x28 leaves 11px of air each side against 8 above and below.
    // Horizontal padding exceeding vertical is the proportion that makes a
    // push button look like one, and growing the height alone would have
    // inverted it -- a Win95 button is a wide, shallow thing (75x23 dialog
    // units, about 3.3:1), so getting chunkier has to mean getting bigger,
    // not getting squarer.
    //
    // The width is capped by the header label beside it, whose budget is
    // measured off this rect: on the 240px rotation that budget is 218-bw,
    // and every type name was measured in Bangers MD to find the real
    // ceiling. The longest that still fits the face is "CARD SKIMMER" at
    // 151px, so bw can reach 67 before it would push that one into the
    // built-in font. 62 leaves 5px of margin. The only two names over the
    // line -- "PROXIMITY BEACON" at 188 and "HACKER HARDWARE" at 187 --
    // were already stepping down at any width.
    bw = wideAlert(screenW) ? 92 : 62;
    bh = wideAlert(screenW) ? 38 : 28;
    // 8 from the edge rather than 4. The margin has to clear the BORDER, not
    // the screen: with a 3px frame drawn over the outermost columns, a 4px
    // margin left the button one pixel off it, which reads as a collision
    // rather than a gap. 8 leaves 5 clear of the widest frame.
    bx = screenW - bw - 8;
    // Centred in the strip rather than pinned 4px below its top edge, which
    // left 18 rows of dead colour underneath and made the button read as
    // stuck to the ceiling instead of sitting in a title bar. The strip is
    // the only thing behind it, so centring on the strip IS centring on
    // everything it overlaps -- and it is derived, so if stripHOf(w) ever moves
    // the button moves with it.
    by = (stripHOf(screenW) - bh) / 2;
}

bool uiAlertHitIgnore(int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh;
    ignoreBtnRect(screenW, screenH, bx, by, bw, bh);
    // Padded outward. The button lost 4 rows becoming the right shape, and
    // a correctly proportioned button is no use if a resistive panel and a
    // fingertip cannot land on it -- so the drawn rect shrank and the
    // target grew. Nothing else is up here to steal a near miss from: the
    // slop runs into the screen edge on two sides and into the header
    // strip's own dead space on the others.
    const int SLOP = 6;
    return x >= bx - SLOP && x <= bx + bw + SLOP &&
           y >= by - SLOP && y <= by + bh + SLOP;
}

// SNOOZE, bottom centre. The corners are taken and the plate ends well
// above the bottom row, so between HUNT and MORE INFO is the one strip
// left clear on every rotation: 92 px on the narrow one, 84 used.
static void snoozeBtnRect(int screenW, int screenH, int& bx, int& by, int& bw, int& bh) {
    bw = wideAlert(screenW) ? 124 : 84;
    bh = wideAlert(screenW) ?  40 : 28;
    bx = (screenW - bw) / 2;
    by = screenH - bh - 4;
}

// WATCH is a deliberate one-tap add above SNOOZE; neither box overlaps
// HUNT/MORE INFO along the bottom. Shared geometry prevents draw/hit drift.
static void watchBtnRect(int screenW, int screenH, int& bx, int& by, int& bw, int& bh) {
    int sx, sy, sw, sh;
    snoozeBtnRect(screenW, screenH, sx, sy, sw, sh);
    bw = sw;
    bh = wideAlert(screenW) ? 32 : 24;
    bx = sx;
    by = sy - bh - 6;
}

bool uiAlertHitWatch(int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh;
    watchBtnRect(screenW, screenH, bx, by, bw, bh);
    return x >= bx && x < bx + bw && y >= by && y < by + bh;
}

bool uiAlertHitSnooze(int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh;
    snoozeBtnRect(screenW, screenH, bx, by, bw, bh);
    return x >= bx && x <= bx + bw && y >= by && y <= by + bh;
}

static void snoozePickerRect(int w, int h, int& x, int& y) {
    x = (w - 232) / 2;
    y = (h - 174) / 2;
}

AlertSnoozeChoice uiAlertHitSnoozeChoice(int tx, int ty, int w, int h) {
    if (!s_snoozePrompt) return AlertSnoozeChoice::NONE;
    int x, y;
    snoozePickerRect(w, h, x, y);
    if (tx < x || tx >= x + 232 || ty < y || ty >= y + 174)
        return AlertSnoozeChoice::NONE;
    // Match the four drawn buttons and the bottom cancel button.
    if (ty >= y + 38 && ty < y + 70) {
        if (tx >= x + 10 && tx < x + 110) return AlertSnoozeChoice::MIN_10;
        if (tx >= x + 122 && tx < x + 222) return AlertSnoozeChoice::MIN_30;
    }
    if (ty >= y + 78 && ty < y + 110) {
        if (tx >= x + 10 && tx < x + 110) return AlertSnoozeChoice::HOUR_1;
        if (tx >= x + 122 && tx < x + 222) return AlertSnoozeChoice::ALWAYS;
    }
    if (tx >= x + 10 && tx < x + 222 && ty >= y + 125 && ty < y + 157)
        return AlertSnoozeChoice::CANCEL;
    return AlertSnoozeChoice::NONE;
}


bool uiAlertHitHunt(int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh;
    huntBtnRect(screenW, screenH, bx, by, bw, bh);
    return x >= bx && x <= bx + bw && y >= by && y <= by + bh;
}

bool uiAlertHitMoreInfo(int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh;
    moreInfoBtnRect(screenW, screenH, bx, by, bw, bh);
    return x >= bx && x <= bx + bw && y >= by && y <= by + bh;
}

void uiAlertTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng,
                 bool infoPending, const char* infoTypeName, const char* infoText) {
    int w = t.width();
    int h = t.height();

    // Keep identity/type from the alert snapshot, but read signal history
    // from the current RAM row so the card continues learning while open.
    const Detection* livePtr = eng.findDetection(s_last.mac, s_last.type);
    const Detection& signalDet = livePtr ? *livePtr : s_last;

    uint32_t elapsed = now - s_alertStart;
    // Capped well short of wrapping the uint8_t step counter -- an
    // alert would need to sit on screen for ~10+ minutes to get here,
    // at which point it's already been holding at the loudest level
    // for a long time and one more (or zero more) re-trigger makes no
    // visible difference.
    while (s_glitchStep < 200 && elapsed >= glitchStepOffsetMs(s_glitchStep)) {
        Theme::triggerGlitchBurst(glitchStepLevel(s_glitchStep));
        s_glitchStep++;
    }

    // The player's chosen background runs behind the alert, then the
    // themed detection FX layer on top of it without their own erase.
    // Dimmed on the way past: at full brightness a starfield or a fire
    // competes with the headline type for attention, and this screen has
    // to stay readable first. ALERT_SHOW_BACKGROUND is the single switch
    // if that turns out to be the wrong call -- false restores the flat
    // Theme::BG this screen had before.
    if (ALERT_SHOW_BACKGROUND) {
        // Two-stage knock-back, both cheap. The palette dim costs
        // nothing at all -- the background renderers read these globals,
        // so they simply draw darker -- but it only reaches colours that
        // come from the palette, and several backgrounds (the starfield's
        // tunnel rings and planets especially) pack their own literals.
        // The scanline pass catches whatever the palette could not.
        Theme::Palette saved = Theme::dimPaletteForOverlay(ALERT_PALETTE_DIM);
        Theme::drawActiveBackground(t, now, 0, h, eng);
        Theme::restorePalette(saved);
        Theme::dimRegion(t, 0, 0, w, h, ALERT_BACKGROUND_DIM);
    } else {
        t.fillRect(0, 0, w, h, Theme::BG);
    }

    // ---- header strip ------------------------------------------------
    // Replaces the pulsing border and the "!! DETECTION !!" headline with
    // one solid bar in the detection's own colour. Three things fall out of
    // that. The category is readable before any word is: HACKER and the
    // attack types come up red, cameras cyan, trackers purple. The border's
    // six pixels come back on all four sides. And "!! DETECTION !!" stops
    // spending the best row on the screen restating what the screen is.
    //
    // 42 rows because Bangers MD is a 33px cell and it has to sit inside.
    const uint16_t typeCol = Theme::colorFor(s_last.type);
    t.fillRect(0, 0, w, stripHOf(w), typeCol);

    // Inset by the border width. The frame draws last and would otherwise
    // paint straight over the strip's lit top edge and both its side edges,
    // leaving only the bottom shadow -- which is not a bevel. The strip sits
    // INSIDE the frame, so its bevel has to as well.
    stripBevel(t, BORDER_W, BORDER_W, w - 2 * BORDER_W, stripHOf(w) - BORDER_W, typeCol);

    // The label in Bangers MD rather than LG: MD is narrower per glyph, and
    // the longest labels here ("PROXIMITY BEACON", "HACKER HARDWARE") are
    // longer than the "CARD SKIMMER" the LG sizing note was written for.
    // Measured anyway, with a fallback, because a label that runs off the
    // side of a 240px rotation is not something to find out on hardware.
    {
        const char* tgt = detectionTypeDisplayName(s_last.type);
        // The budget is the space left of the IGNORE button, NOT the screen
        // width. The button is drawn over this strip's right-hand end, so
        // measuring against w put "PROXIMITY BEACON" straight through it on
        // the 240px rotation -- which is exactly the sort of thing that only
        // shows up on the narrow board. Read from ignoreBtnRect rather than
        // restated, so the two cannot drift when the button is resized.
        int ibx, iby, ibw, ibh;
        ignoreBtnRect(w, h, ibx, iby, ibw, ibh);
        // The 6 is the gap between this label and the button, down from 8 to
        // pay for the button's new edge margin without shrinking the button
        // or pushing "CARD SKIMMER" -- the longest name that still fits the
        // Bangers face, at 151px -- into the built-in fallback. On the 240px
        // rotation the budget is now 154, so it clears by 3.
        const int avail = ibx - 10 - 6;
        const int tw = Theme::bangersTextWidth(tgt, Theme::BangersSize::MD);
        if (tw <= avail) {
            Theme::drawBangersText(t, 10, 4, tgt, Theme::BG, Theme::BangersSize::MD);
        } else {
            // No smaller Bangers exists, so step down through the built-in
            // font rather than clip.
            t.setTextSize(wideAlert(w) ? 3 : 2);
            if (t.textWidth(tgt) > avail) t.setTextSize(wideAlert(w) ? 2 : 1);
            t.setTextColor(Theme::BG, typeCol);
            t.setCursor(10, (stripHOf(w) - t.fontHeight()) / 2);
            t.print(tgt);
        }
    }

    // Just the grade, not the old "~60%": that was a number invented to
    // sound precise, and the grade is what the ALERT FILTER gates on.
    Confidence conf = s_last.conf;
    uint16_t confColor = (conf == Confidence::HIGH_CONF) ? Theme::GREEN
                        : (conf == Confidence::MED_CONF) ? Theme::AMBER
                        : Theme::RED;

    // ---- data plate ----------------------------------------------------
    // A solid ground with a hairline in the type's colour. The background
    // still runs behind and around it, so the screen keeps its character,
    // but six-pixel text stops competing with a sunset gradient -- which
    // was the single worst thing about the old layout.
    // Two columns when there is width for them: identity on the left,
    // the gauge on the right. The 240px rotation cannot hold both, so it
    // keeps the full-width plate and puts a smaller gauge underneath.
    // Two columns need a LANDSCAPE shape, not just 300 pixels of width. The
    // 3.5" in portrait is 320x480: wide enough by the old test, so it took the
    // side-by-side layout meant for 320x240 and left the bottom half of the
    // screen empty under it. Asking whether the panel is wider than it is tall
    // sorts that out and cannot change any existing board -- 320x240 is still
    // wide, 240x320 was already narrow.
    const bool wide = (w >= 300 && w > h);
    const int PLATE_X = wide ? 12 : 14;
    const int PLATE_Y = stripHOf(w) + 12;
    const int PLATE_W = wideAlert(w) ? 250 : (wide ? 168 : (w - 28));
    const int PLATE_H = wideAlert(w) ? 152 : 98;

    // Where each line sits inside the plate. The old numbers were measured
    // against a 98px card and a size-1 readout; a wide panel gets a 138px card
    // and a size-2 one, so they are re-measured rather than stretched.
    const bool  bigPlate = wideAlert(w);
    const uint8_t readSz = bigPlate ? 2 : 1;
    const int NAME_DY  = bigPlate ?  46 : 38;
    const int MAC_DY   = bigPlate ?  66 : 50;
    const int BAR_DY   = bigPlate ? 112 : 72;
    const int LABEL_DY = bigPlate ?  22 : 12;   // above the bar
    const int INFO_DY  = bigPlate ?  22 : 11;   // up from the plate's bottom
    const int BAR_HH   = bigPlate ?  14 : 12;

    t.fillRect(PLATE_X, PLATE_Y, PLATE_W, PLATE_H, Theme::BG);
    t.drawRect(PLATE_X, PLATE_Y, PLATE_W, PLATE_H, typeCol);

    // Vendor in Bangers, upper-cased. Bangers carries A-Z, 0-9, space, '!'
    // and (since the hyphen was added for exactly this) '-'. Anything else
    // is SKIPPED by drawBangersText with no advance, so "DroneID" would
    // come out "DID" -- upper-casing is what makes the vendor strings in
    // signatures.cpp renderable at all.
    {
        const char* src = s_redacted ? "LOCKED" : vendorText(s_last);
        char up[16];
        size_t i = 0;
        for (; src[i] && i + 1 < sizeof(up); i++) {
            const char c = src[i];
            up[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        }
        up[i] = '\0';
        const int vw = Theme::bangersTextWidth(up, Theme::BangersSize::MD);
        if (vw > 0 && vw <= PLATE_W - 8) {
            Theme::drawBangersText(t, PLATE_X + (PLATE_W - vw) / 2, PLATE_Y + 2, up,
                                   Theme::CYAN, Theme::BangersSize::MD);
        } else {
            t.setTextSize(2);
            t.setTextColor(Theme::CYAN, Theme::BG);
            t.setCursor(PLATE_X + (PLATE_W - t.textWidth(src)) / 2, PLATE_Y + (bigPlate ? 14 : 10));
            t.print(src);
        }
    }

    // The device's own name, where it has one -- a Flipper's nickname, a
    // Pwnagotchi's, a drone's serial, an iBeacon's deployment. Carried in
    // Detection all along and never drawn on this screen.
    t.setTextSize(readSz);
    t.setTextColor(Theme::WHITE, Theme::BG);
    if (s_last.name[0] && !s_redacted) {
        char pv[40];
        const char* nm = Privacy::name(s_last.name, pv, sizeof pv);
        const int maxChars = (PLATE_W - 12) / (6 * readSz);
        char clipped[40];
        const int limit = maxChars < (int)sizeof(clipped) - 1 ? maxChars : (int)sizeof(clipped) - 1;
        const size_t n = strnlen(nm, limit > 0 ? limit : 0);
        memcpy(clipped, nm, n);
        clipped[n] = '\0';
        t.setCursor(PLATE_X + (PLATE_W - t.textWidth(clipped)) / 2, PLATE_Y + NAME_DY);
        t.print(clipped);
    }

    char mac[24];
    if (s_redacted)
        snprintf(mac, sizeof(mac), "%s", "-- LOCKED --");
    else
        Privacy::mac(mac, sizeof mac, s_last.mac);
    t.setCursor(PLATE_X + (PLATE_W - t.textWidth(mac)) / 2, PLATE_Y + MAC_DY);
    t.print(mac);

    // Signal as a bar as well as a number: -90 dBm empty, -40 full. The
    // number is for the log; the bar is what reads from across a room.
    {
        const int BAR_X = PLATE_X + 8, BAR_Y = PLATE_Y + BAR_DY;
        const int BAR_W = PLATE_W - 16, BAR_H = BAR_HH;
        t.setTextColor(Theme::CYAN, Theme::BG);
        // Label above the bar rather than beside it: the two-column layout
        // leaves the plate 168 wide, and a label plus a usable meter do not
        // both fit on one line at that width. The grade shares that row,
        // right-aligned -- which is also what takes it out of the readout
        // line below, where the four fields together ran 174px into a 168px
        // plate and pushed the sighting count off the edge.
        t.setCursor(PLATE_X + 8, BAR_Y - LABEL_DY);
        char signalLabel[18];
        const char* ev = evidenceKindShortName(signalDet.evidence);
        if (ev[0]) snprintf(signalLabel, sizeof signalLabel, "%s SIG", ev);
        else       snprintf(signalLabel, sizeof signalLabel, "SIGNAL");
        t.print(signalLabel);
        t.setTextColor(confColor, Theme::BG);
        const char* cl = confidenceLabel(conf);
        t.setCursor(PLATE_X + PLATE_W - 8 - t.textWidth(cl), BAR_Y - LABEL_DY);
        t.print(cl);
        int v = signalDet.rssi;
        if (v < -90) v = -90;
        if (v > -40) v = -40;
        const int fill = (v + 90) * (BAR_W - 2) / 50;
        t.drawRect(BAR_X, BAR_Y, BAR_W, BAR_H, Theme::CYAN);
        if (fill > 0) t.fillRect(BAR_X + 1, BAR_Y + 1, fill, BAR_H - 2, Theme::CYAN);

    }

    // ALERT is an immediate notification, not a tracking screen. A fresh
    // detection usually has too little cadence history for a trustworthy
    // movement trend, so keep the alert honest and useful: current strength,
    // channel and repeat count. HUNT owns the sustained warmer/steady/colder
    // guidance; LOG keeps its compact live trend indicator.
    char info[48];
    snprintf(info, sizeof(info), "%d dBm   CH %u   x%u",
             signalDet.rssi, s_last.channel,
             (unsigned)(signalDet.repeats ? signalDet.repeats : 1));
    if (t.textWidth(info) > PLATE_W - 12) t.setTextSize(1);
    t.setTextColor(confColor, Theme::BG);
    t.setCursor(PLATE_X + (PLATE_W - t.textWidth(info)) / 2, PLATE_Y + PLATE_H - INFO_DY);
    t.print(info);
    t.setTextSize(readSz);
    // One line of context above the plate. A tracker flood beats FIRST /
    // AT NIGHT because it explains why later matching identities will stay
    // quiet; FIRST / NIGHT still win over ordinary AUTO SNOOZE housekeeping.
    char context[64] = "";
    uint16_t contextColor = Theme::CYAN;
    if (s_spam) {
        snprintf(context, sizeof context, "SPAM: %u TRACKER IDS", (unsigned)s_spamIdentities);
        contextColor = Theme::RED;
    } else if (s_first || s_night) {
        snprintf(context, sizeof context, "%s", (s_first && s_night) ? "FIRST, AND AT NIGHT"
                       : s_first ? "FIRST OF ITS KIND" : "AT NIGHT");
        contextColor = Theme::VAPOR_YELLOW;
    } else if (s_lastFree) {
        snprintf(context, sizeof context, "%s", "QUIET UNLESS IT NEARS");
    }
    const char* owner=nullptr;
    if (!s_redacted && !Settings::privacyMode() &&
        (signalDet.type==DetectionType::AIRTAG || signalDet.type==DetectionType::GOOGLE_TAG ||
         signalDet.type==DetectionType::SAMSUNG_TAG || signalDet.type==DetectionType::TILE)) {
        owner=signalDet.owner==OWNER_WITH?"WITH OWNER":signalDet.owner==OWNER_AWAY?"OWNER AWAY":"OWNER ?";
        const size_t used=strlen(context);
        // Reserve the entire WAITING suffix before deciding whether both
        // contexts fit. Alternate only the context, never the queue count.
        t.setTextFont(1);t.setTextSize(1);
        const int reserve=(s_queueCount && !s_redacted)?t.textWidth(" | +255 WAITING"):0;
        if(used && t.textWidth(context)+t.textWidth(" | ")+t.textWidth(owner)+reserve>w-12){
            if((elapsed/1500u)&1u){
                snprintf(context,sizeof context,"%s",owner);
                contextColor=signalDet.owner==OWNER_AWAY?Theme::AMBER:Theme::CYAN;
            }
        }else{
            snprintf(context+used,sizeof context-used,"%s%s",used?" | ":"",owner);
            if(!used)contextColor=signalDet.owner==OWNER_AWAY?Theme::AMBER:Theme::CYAN;
        }
    }
    if (s_queueCount && !s_redacted) {
        const size_t used = strlen(context);
        snprintf(context + used, sizeof context - used, "%s+%u WAITING",
                 used ? " | " : "", (unsigned)s_queueCount);
    }
    if (context[0]) {
        t.setTextSize(1);
        t.setTextColor(contextColor, Theme::BG);
        const int tw = t.textWidth(context);
        t.setCursor(tw <= w - 12 ? (w - tw) / 2 : 6, stripHOf(w) + 2);
        t.print(context);
    }

    // ---- the gauge -----------------------------------------------------
    // The detected thing, drawn large with the instrument grid over the top
    // of it. The old screen had a 22px radar tucked under the readout and a
    // separate icon at the bottom of the panel, and the two never met -- one
    // said "a contact is out there", the other said "this is what it is".
    // One object, one gauge.
    //
    // Deliberately NOT viewer-centred with the icon riding a bearing: the
    // bearing is derived from the MAC so it holds still during an alert, and
    // it is otherwise arbitrary. One antenna cannot do direction finding, and
    // putting a recognisable object at a compass position would claim it can.
    // Distance is honest -- RSSI really does map to a ring -- so that is what
    // the rings show, with the object at the centre of its own field.
    {
        // The band the gauge actually owns: below the header strip, above
        // the buttons. Centring it on the PLATE instead put its well three
        // pixels into the strip -- the plate starts 12 rows below the strip,
        // so a circle centred on the plate is not centred on the gap.
        const int ceilY  = stripHOf(w) + 4;
        // Leave a clear strip for the WATCH button stacked over SNOOZE.
        // On 480px landscape the radar otherwise reaches into that button.
        const int floorY = h - ((wide && wideAlert(w)) ? 90 : 56);
        const int gx = wide ? (PLATE_X + PLATE_W + (w - PLATE_X - PLATE_W) / 2)
                            : (w / 2);
        const int gy = wide ? ((ceilY + floorY) / 2)
                            : (PLATE_Y + PLATE_H + 30);
        // Bounded by whichever runs out first: the width beside the plate,
        // or the height of the band -- and the well is 4px larger than the
        // radius on every side, so that is what has to fit, not the circle.
        int gr = wide ? ((w - PLATE_X - PLATE_W) / 2 - 6) : 26;
        if (gy - gr - 4 < ceilY)  gr = gy - ceilY - 4;
        if (gy + gr + 4 > floorY) gr = floorY - gy - 4;
        const int grMax = wideAlert(w) ? 92 : 60;
        if (gr > grMax) gr = grMax;
        if (gr > 8) {
            t.fillRect(gx - gr - 4, gy - gr - 4, (gr + 4) * 2, (gr + 4) * 2, Theme::BG);
            t.drawRect(gx - gr - 4, gy - gr - 4, (gr + 4) * 2, (gr + 4) * 2, typeCol);
            Theme::drawTypeIcon(t, s_last.type, gx, gy, gr / 2);
            // Grid over the object, not under it.
            t.drawCircle(gx, gy, gr,         t.color565(0, 90, 86));
            t.drawCircle(gx, gy, gr * 2 / 3, t.color565(0, 64, 60));
            t.drawCircle(gx, gy, gr / 3,     t.color565(0, 48, 45));
            t.drawFastHLine(gx - gr, gy, 2 * gr, t.color565(0, 40, 38));
            t.drawFastVLine(gx, gy - gr, 2 * gr, t.color565(0, 40, 38));
            const float sweep = (float)(now % 2000) / 2000.0f * 6.2831853f;
            t.drawLine(gx, gy, gx + (int)(sinf(sweep) * gr),
                       gy - (int)(cosf(sweep) * gr), Theme::GREEN);
            t.drawCircle(gx, gy, gr, Theme::VAPOR_PINK);
        }
    }

    // MORE INFO -- opens the same explanation panel LOG's long-press
    // menu does (see uiAlertHitMoreInfo()), so a fresh detection can be
    // looked up without having to remember to go find it in LOG after.
    // "MORE"/"INFO" stacked on two lines (see moreInfoBtnRect()'s
    // comment) rather than Theme::drawButton()'s usual single-line
    // label, so this button doesn't need to go wide to stay legible.
    // IGNORE: stops this exact device raising the alert again. Labelled on
    // two lines like its neighbours so all three buttons match.
    {
        int bx, by, bw, bh;
        ignoreBtnRect(w, h, bx, by, bw, bh);
        const bool already = IgnoreList::contains(s_last.mac);
        // A real system button rather than the vaporwave chrome the rest of
        // the device wears. It is the one control on this screen that is not
        // about the detection -- it changes what the firmware will do from
        // now on -- and looking like it was lifted out of a system dialog is
        // how that reads at a glance.
        //
        // MUTED is the SAME button held down, not a differently coloured
        // one. Win95 had a word for a button that stays in after you let go
        // and this is it, so the state costs no new colour, no legend and
        // nothing to learn: the thing is pushed in, and pushed in means done.
        Theme::drawWin95Button(t, bx, by, bw, bh,
                               already ? "MUTED" : "IGNORE", already);
    }

    {
        int bx, by, bw, bh;
        moreInfoBtnRect(w, h, bx, by, bw, bh);
        t.fillRect(bx, by, bw, bh, Theme::BG);
        t.drawRect(bx, by, bw, bh, Theme::PURPLE);
        const int half=(bh-3)/2;
        Theme::drawButtonLabel(t,bx,by,bw,half,"MORE",Theme::CYAN,Theme::BG);
        Theme::drawButtonLabel(t,bx,by+half+3,bw,half,"INFO",Theme::CYAN,Theme::BG);
    }

    // HUNT -- starts tracking this exact device straight from the alert,
    // the same engine.huntBle()/huntWifi() call LOG's long-press confirm
    // panel makes. Without it, chasing a device you were just warned
    // about meant dismissing the alert, opening LOG, finding the row
    // again and long-pressing it -- by which point a moving target may
    // already be out of range. Drawn in AMBER rather than the CYAN
    // MORE INFO uses: this one changes what the device is doing, the
    // other only opens a text panel.
    {
        int bx, by, bw, bh;
        huntBtnRect(w, h, bx, by, bw, bh);
        t.fillRect(bx, by, bw, bh, Theme::BG);
        t.drawRect(bx, by, bw, bh, Theme::PURPLE);
        Theme::drawButtonLabel(t,bx,by,bw,bh,"HUNT",Theme::AMBER,Theme::BG);
    }
    // While cycling a snooze duration, WATCH becomes the two-line
    // hint used by the previously tested on-card interaction.
    {
        int bx, by, bw, bh;
        watchBtnRect(w, h, bx, by, bw, bh);
        if (s_snoozePrompt) {
            Theme::drawButton(t, bx, by, bw, bh, "", false);
            const char* a = "TAP AGAIN";
            const char* b = "TO CHANGE";
            const int half=(bh-2)/2;
            Theme::drawButtonLabel(t,bx,by,bw,half,a,Theme::CYAN,Theme::BG);
            Theme::drawButtonLabel(t,bx,by+half+2,bw,half,b,Theme::CYAN,Theme::BG);
        } else {
            const bool watched = eng.isWatched(s_last.mac, s_last.channel == 0);
            Theme::drawButton(t, bx, by, bw, bh,
                              watched ? "WATCHED" : "WATCH", watched);
        }
    }
    // Show each selection INSIDE the existing SNOOZE button, not a modal
    // or an overlay across the alert. The amber bar counts down from 3 s.
    {
        static const char* choices[] = {"SNOOZE", "10 MIN", "30 MIN",
                                        "1 HOUR", "4 HOURS", "ALWAYS", "OFF"};
        int bx, by, bw, bh;
        snoozeBtnRect(w, h, bx, by, bw, bh);
        const uint8_t step = s_snoozePrompt && s_snoozeStep <= 6u ? s_snoozeStep : 0u;
        Theme::drawButton(t, bx, by, bw, bh, choices[step], step != 0u);
        if (step) {
            const int range = bw - 6;
            const int progress = (int)((uint32_t)range * snoozeProgress(now) / 1000u);
            t.fillRect(bx + 3, by + bh - 4, range, 2, Theme::BG);
            if (progress > 0)
                t.fillRect(bx + 3, by + bh - 4, progress, 2, Theme::AMBER);
        }
    }

    // TV-static snow over the whole screen during the same random burst
    // the Bangers headline text above already glitches on -- drawn
    // last so it overlays everything, including the MAC/RSSI readout;
    // briefly obscuring the readout mid-burst reads as "interference"
    // rather than a bug, which fits an alert about surveillance gear.
    Theme::drawGlitchStatic(t, 0, 0, w, h);

    // The RGB frame, after the static so the chrome stays clean: the static
    // is meant to read as interference in the CONTENT, and a frame that
    // breaks up along with it stops reading as a frame at all.
#if defined(FREENOVE35_N)
    // Seasonal chrome replaces only the existing two-pixel decorative
    // border. Type colors, labels, hit regions and alert priority stay intact.
    if(!s_redacted && December::active(now)){
        for(int x=0;x<w;x+=6){
            uint16_t color=((x/6+now/300u)&1u)?0xD8A3:0xFFFF;
            int run=w-x<6?w-x:6;
            t.fillRect(x,0,run,BORDER_W,color);
            t.fillRect(x,h-BORDER_W,run,BORDER_W,color);
        }
        for(int y=BORDER_W;y<h-BORDER_W;y+=6){
            uint16_t color=((y/6+now/300u)&1u)?0x2E8A:0xFFFF;
            int run=h-BORDER_W-y<6?h-BORDER_W-y:6;
            t.fillRect(0,y,BORDER_W,run,color);
            t.fillRect(w-BORDER_W,y,BORDER_W,run,color);
        }
    }else
#endif
    drawRgbBorder(t, w, h, now);

    // Info panel drawn last, opaquely on top of everything above
    // (including the static) -- same "modal drawn every tick on top of
    // a screen that keeps rendering underneath" pattern LOG's confirm/
    // info panels use.
    if (infoPending) Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);

}

bool uiAlertTouched() {
    return s_touched;
}

// Hook called by main when it polls touch during ALERT.
void uiAlertNoteTouch() { s_touched = true; }
