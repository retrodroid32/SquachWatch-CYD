#if defined(FREENOVE35_N)
// The December look. See december.h.
//
// Picked 2026-11-25 from the December Look lab: the "lean" version (snow,
// a drift, three strands of lights) with the CLASSIC hat, and no blizzard.
// Everything is worked out from the clock each frame, so it holds no memory
// while it shows and none at all the rest of the year.
#include "december.h"

#include <TFT_eSPI.h>
#include <math.h>
#include <time.h>

#include "clock.h"
#include "detection.h"
#include "settings.h"
#include "theme.h"

namespace December {

namespace {

uint8_t  s_force   = 0;      // 0 by the date, 1 on, 2 off
bool     s_on      = false;
uint32_t s_checkAt = 0;
bool     s_checked = false;
const uint8_t GUESS_BOOTS_MAX = 7;   // power-ons on a guessed clock before December stops believing it

// The desk clock's hash (theme.cpp), so the flakes fall the same way.
uint32_t hsh32(uint32_t v) {
    v ^= v >> 16; v *= 0x7feb352dU; v ^= v >> 15; v *= 0x846ca68bU; v ^= v >> 16;
    return v;
}

// Three depths: far ones small, slow and dim; near ones big and white.
const uint16_t FLAKE[3] = { 0xC69F, 0xE73F, 0xFFFF };

// The desk clock's snow (theme.cpp, kind 2), over the whole screen, flakes
// one to three pixels. `salt` gives the front layer flakes of its own.
void snow(TFT_eSPI& t, uint32_t now, int w, int h, uint32_t salt) {
    if (w <= 0 || h <= 0) return;
    const int N = 30;
    for (int i = 0; i < N; i++) {
        const uint32_t hs = hsh32((uint32_t)(i + salt) * 40503U + 7U);
        const int layer = i % 3;
        const uint32_t speed = (uint32_t)(6 + layer * 7 + hs % 5);          // px per second
        const int fy = (int)(((uint64_t)now * speed / 1000U + (hs >> 4)) % (uint32_t)(h + 4)) - 2;
        const float sway = sinf((float)now / (900.0f + (float)(hs % 700)) + (float)(hs % 628) / 100.0f);
        int fx = (int)((hs >> 12) % (uint32_t)w) + (int)(sway * (1.5f + (float)layer));
        if (fx < 0) fx += w; else if (fx >= w) fx -= w;
        t.fillRect(fx, fy, layer + 1, layer + 1, FLAKE[layer]);
    }
}

// Flash only on real classified lifetime-counter increments, not raw adverts.
uint32_t s_seen[(unsigned)DetectionType::COUNT]={};
uint32_t s_flareAt=0,s_snowStart=0;
bool s_seeded=false,s_flare=false,s_snowStarted=false;
DetectionType s_flareType=DetectionType::UNKNOWN;

void lights(TFT_eSPI& t, uint32_t now, int w, int top) {
    static const DetectionType KINDS[6] = {
        DetectionType::FLOCK, DetectionType::META, DetectionType::DRONE,
        DetectionType::CAMERA, DetectionType::AIRTAG, DetectionType::RING,
    };
    uint16_t pal[6];
    for (int i = 0; i < 6; i++) pal[i] = Theme::colorFor(KINDS[i]);

    const bool flaring=s_flare && (uint32_t)(now-s_flareAt)<350;
    const int chase = (int)(now / 200U);

    // Three swags across the width, as in the lab: ends a little off screen.
    const int xs[4] = { -4, w * 110 / 320, w * 214 / 320, w + 4 };
    const int ys[4] = { top + 2, top, top + 4, top };
    const int sag[3] = { 14, 16, 14 };
    const int SEG = 10;
    for (int s = 0; s < 3; s++) {
        int px = xs[s], py = ys[s];
        for (int i = 1; i <= SEG; i++) {
            const float u = (float)i / SEG;
            const int x = xs[s] + (int)((xs[s + 1] - xs[s]) * u);
            const int y = ys[s] + (int)((ys[s + 1] - ys[s]) * u + sag[s] * 4.0f * u * (1.0f - u));
            t.drawLine(px, py, x, y, 0x1A45);
            if (i < SEG) {
                const int k = s*(SEG-1)+i-1; // 0..26, no duplicate indices
                const bool flare=flaring && (k%6)==((unsigned)s_flareType%6);
                const bool on = ((k + chase) % 3) != 0;
                if (flare) t.drawCircle(x, y + 3, 4, 0xFFFF);
                t.fillRect(x - 1, y, 3, 1, 0x2945);
                t.fillRect(x - 1, y + 1, 3, 4, flare ? Theme::colorFor(s_flareType) : on ? pal[k % 6] : 0x3986);
            }
            px = x; py = y;
        }
    }
}

// A drift along the floor, its height per column from two sine waves.
void drift(TFT_eSPI& t, uint32_t now, int w, int floorY) {
    const uint32_t age=(uint32_t)(now-s_snowStart)/15000u;
    const int extra=age>8?8:(int)age;
    // The drift profile is static; cache exact heights once instead of
    // evaluating two sines for every column on every animation frame.
    static int8_t profile[240];
    static bool ready=false;
    if(!ready){
        for(int i=0;i<240;++i){const int x=i*2;
            profile[i]=(int8_t)lroundf(4.0f+2.0f*sinf(x*0.05f)+1.5f*sinf(x*0.13f+1.0f));}
        ready=true;
    }
    for (int x = 0; x < w; x += 2) {
        const int hgt=extra+(x<480?profile[x/2]:(int)lroundf(4.0f+2.0f*sinf(x*0.05f)+1.5f*sinf(x*0.13f+1.0f)));
        t.fillRect(x, floorY - hgt, 2, hgt, 0xF7BF);
        t.fillRect(x, floorY - hgt, 2, 1, 0xFFFF);
    }
}

}  // namespace

void setForce(uint8_t mode) { s_force = mode > 2 ? 0 : mode; s_checked = false; }
uint8_t force() { return s_force; }

bool active(uint32_t nowMs) {
    if (Settings::boringMode()) return false;
    if (s_force == 1) return true;
    if (s_force == 2) return false;
    if (!Settings::seasonal()) return false;
    // Never keep a cached seasonal decision after losing trustworthy date data.
    if (!Clock::isSet() || (Clock::guessed() && Clock::guessBoots() > GUESS_BOOTS_MAX)){
        s_checked=false;s_on=false;return false;
    }
    if (s_checked && nowMs - s_checkAt < 1000) return s_on;
    s_checked = true; s_checkAt = nowMs;
    s_on = false;
    struct tm tmv{};
    const time_t e = (time_t)Clock::nowEpoch();
    if(!localtime_r(&e, &tmv))return false;
    s_on = dateAllows(tmv.tm_mon,tmv.tm_mday,Clock::guessed(),Clock::guessBoots());
    return s_on;
}

void observe(const DetectionEngine& eng,uint32_t now,bool enabled){
    if(!enabled){s_seeded=false;s_flare=false;s_snowStarted=false;return;}
    if(!s_snowStarted){s_snowStarted=true;s_snowStart=now;}
    for(unsigned i=1;i<(unsigned)DetectionType::COUNT;++i){
        const auto type=(DetectionType)i;
        const uint32_t count=eng.lifetimeTypeCount(type);
        if(s_seeded && count>s_seen[i]){s_flare=true;s_flareAt=now;s_flareType=type;}
        s_seen[i]=count;
    }
    s_seeded=true;
}
void back(TFT_eSPI& t, uint32_t now, int w, int top, int floorY) {
    snow(t, now, w, floorY, 0);
    lights(t, now, w, top);
    drift(t, now, w, floorY);
}

void front(TFT_eSPI& t, uint32_t now, int w, int top, int floorY) {
    (void)top;
    snow(t, now, w, floorY, 1000);
}

// CLASSIC from the hat lab: a cone whose tip flops to his left with a
// swinging bobble, a white rolled brim. Inked like the outfits: every part
// once in black a pixel out each way, then in its colour.
void hat(TFT_eSPI& t, int cx, int hy, uint32_t now, float scale) {
    auto S = [scale](int v) { return (int)(v * scale); };
    const uint16_t ink = 0x0000, red = 0xD8A3, redD = 0x9000, wh = 0xFFFF, grey = 0xB5B6;
    const float sw = sinf((float)now / 380.0f);
    const int dx = (int)(sw * (float)S(2)), dy = (int)(fabsf(sw) * (float)S(1));
    const int tx = cx + S(19) + dx, ty = hy - S(5) + dy;
    static const int8_t O[5][2] = { {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {0, 0} };
    for (int i = 0; i < 5; i++) {
        const int ox = O[i][0], oy = O[i][1];
        const uint16_t c = i < 4 ? ink : red;
        t.fillTriangle(cx - S(14) + ox, hy + oy, cx + S(13) + ox, hy + oy, cx + S(3) + ox, hy - S(15) + oy, c);
        t.fillTriangle(cx - S(1) + ox, hy - S(12) + oy, cx + S(7) + ox, hy - S(14) + oy, tx + ox, ty + oy, c);
    }
    t.fillTriangle(cx - S(14), hy, cx - S(6), hy, cx + S(3), hy - S(15), redD);
    const int br = S(3) < 1 ? 1 : S(3);
    for (int i = 0; i < 5; i++) {
        const int ox = O[i][0], oy = O[i][1];
        const uint16_t c = i < 4 ? ink : wh;
        t.fillRoundRect(cx - S(17) + ox, hy - S(2) + oy, S(34), S(7), br, c);
        t.fillCircle(tx + ox, ty + oy, br, c);
    }
    t.fillRect(cx - S(16), hy + S(3), S(32), S(1) > 0 ? S(1) : 1, grey);
}


// Physical panel dimensions are passed explicitly for banded rendering.
namespace {
uint16_t cardYear(){if(!Clock::isSet())return 1;struct tm v{};time_t e=(time_t)Clock::nowEpoch();localtime_r(&e,&v);return (uint16_t)(v.tm_year+1900);}
void cardRect(int sw,int sh,int& x,int& y,int& w){w=sw<300?sw-16:284;x=(sw-w)/2;y=(sh-100)/2;}
}
bool cardWanted(uint32_t now){return Settings::seasonal() && active(now) && Settings::seasonAskedYear()!=cardYear();}
void cardDraw(TFT_eSPI& t,uint32_t now,int sw,int sh){
    int x,y,w;cardRect(sw,sh,x,y,w);
    t.fillRoundRect(x,y,w,100,6,Theme::BG);t.drawRoundRect(x,y,w,100,6,Theme::GREEN);
    t.setTextFont(1);t.setTextSize(2);t.setTextWrap(false);t.setTextColor(Theme::WHITE,Theme::BG);
    const char* title="HOLIDAY MODE!";t.setCursor(x+(w-t.textWidth(title))/2,y+10);t.print(title);
    t.setTextSize(1);const char* sub="Snow, lights and a Santa hat";t.setCursor(x+(w-t.textWidth(sub))/2,y+35);t.print(sub);
    sub="Until December 26";t.setCursor(x+(w-t.textWidth(sub))/2,y+47);t.print(sub);
    int bw=(w-18)/2;Theme::drawButton(t,x+6,y+66,bw,26,"TURN OFF",false);Theme::drawButton(t,x+12+bw,y+66,bw,26,"KEEP IT",false);
    (void)now;
}
CardHit cardHit(int tx,int ty,int sw,int sh){
    int x,y,w;cardRect(sw,sh,x,y,w);if(tx<x||tx>=x+w||ty<y||ty>=y+100)return CardHit::NONE;
    int bw=(w-18)/2;if(ty>=y+66 && ty<y+92){
        if(tx>=x+6 && tx<x+6+bw)return CardHit::OFF;
        if(tx>=x+12+bw && tx<x+12+2*bw)return CardHit::KEEP;
    }return CardHit::CARD;
}
void cardAnswer(bool keep){Settings::setSeasonAskedYear(cardYear());if(!keep){Settings::setSeasonal(false);setForce(0);}}
} // namespace December

#endif
