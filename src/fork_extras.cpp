// SquachWatch-CYD — the fork's extras. See fork_extras.h.
#include "fork_extras.h"
#include "detection.h"
#include "target_roster.h"
#include "watch_list.h"
#include "places.h"
#include "trail.h"
#include "must_hear.h"
#include "ignore_list.h"
#include "settings.h"
#include "clock.h"
#include "fork_squad.h"
#include "sd_log.h"
#if defined(ESP32)
#include "sd_card_backend.h"
#endif
#include <Arduino.h>
#include <esp_system.h>
#include <Preferences.h>
#include <string.h>
#include <stdio.h>

namespace ForkExtras {

static Preferences s_p;
static bool    s_follow = true;
static bool    s_home   = false;
static uint8_t s_recap  = 21;
static bool    s_closer = true;
static uint8_t s_shuffle = 0;
static uint32_t s_recapDay = 0;   // the local day the last recap was shown

static const uint8_t RECAP_HOURS[] = { 0, 18, 20, 21, 22 };

// HUNT TARGETS on flash: up to eight rows of address, kind and label.
struct SavedHunt { uint8_t mac[6]; uint8_t ble; uint8_t rawKind; char label[TargetRoster::Hunt::LABEL]; };

static void loadHunts() {
    SavedHunt rows[TargetRoster::CAP];
    const size_t got = s_p.getBytes("hunts", rows, sizeof rows);
    const uint8_t n = (uint8_t)(got / sizeof(SavedHunt));
    auto& h = TargetRoster::hunt();
    for (uint8_t i = 0; i < n && i < TargetRoster::CAP; i++) {
        rows[i].label[sizeof rows[i].label - 1] = 0;
        h.add(rows[i].mac, rows[i].ble != 0, rows[i].label, rows[i].rawKind);
    }
    h.dirty = false;
    if (n) Serial.printf("[extras] %u HUNT TARGETS back from flash\n", (unsigned)n);
}
static void saveHunts() {
    auto& h = TargetRoster::hunt();
    SavedHunt rows[TargetRoster::CAP];
    memset(rows, 0, sizeof rows);
    for (uint8_t i = 0; i < h.n; i++) {
        memcpy(rows[i].mac, h.t[i].sig.mac, 6);
        rows[i].ble = h.t[i].sig.ble;
        rows[i].rawKind = h.t[i].rawKind;
        memcpy(rows[i].label, h.t[i].label, sizeof rows[i].label);
    }
    if (h.n) s_p.putBytes("hunts", rows, sizeof(SavedHunt) * h.n);
    else     s_p.remove("hunts");
    h.dirty = false;
}

void begin() {
    s_p.begin("sqwfork", false);
    s_follow  = s_p.getBool("follow", true);
    s_home    = s_p.getBool("homeq", false);
    s_recap   = s_p.getUChar("recap", 21);
    s_closer  = s_p.getBool("closer", true);
    s_shuffle = s_p.getUChar("shuffle", 0);
    s_recapDay = s_p.getUInt("recapDay", 0);
    loadHunts();
    ForkSquad::begin();
}

void tick(uint32_t now) {
    static uint32_t dirtyAt = 0;
    if (TargetRoster::hunt().dirty) {
        if (!dirtyAt) dirtyAt = now | 1u;
        else if (now - dirtyAt > 2000) { saveHunts(); dirtyAt = 0; }
    }
    shuffleTick(now);
}

bool followAlert() { return s_follow; }
void toggleFollowAlert() { s_follow = !s_follow; s_p.putBool("follow", s_follow); }
bool homeQuiet() { return s_home; }
void toggleHomeQuiet() { s_home = !s_home; s_p.putBool("homeq", s_home); }
uint8_t recapHour() { return s_recap; }
void cycleRecapHour() {
    uint8_t i = 0;
    while (i < sizeof RECAP_HOURS && RECAP_HOURS[i] != s_recap) i++;
    s_recap = RECAP_HOURS[(i + 1) % sizeof RECAP_HOURS];
    s_p.putUChar("recap", s_recap);
}
bool closerBuzz() { return s_closer; }
void toggleCloserBuzz() { s_closer = !s_closer; s_p.putBool("closer", s_closer); }
uint8_t bgShuffle() { return s_shuffle; }
void cycleBgShuffle() { s_shuffle = (uint8_t)((s_shuffle + 1) % 3); s_p.putUChar("shuffle", s_shuffle); }

const char* recapLabel() {
    static char b[8];
    if (!s_recap) return "OFF";
    const uint8_t h = s_recap > 12 ? s_recap - 12 : s_recap;
    snprintf(b, sizeof b, "%u %s", (unsigned)h, s_recap >= 12 ? "PM" : "AM");
    return b;
}
const char* shuffleLabel() { return s_shuffle == 1 ? "HOURLY" : s_shuffle == 2 ? "EACH BOOT" : "OFF"; }

bool atHome() {
    const uint8_t here = Places::current();
    return here && Places::isHome(here);
}

bool homeQuieted(const Detection& d) {
    if (!s_home || !atHome()) return false;
    if (MustHear::is(d)) return false;                 // police gear, the owner's own patterns
    if (IgnoreList::alwaysAlert(d.mac)) return false;
    // Only ever heard at home (every stop on its trail a HOME place): quiet
    // while home. Heard anywhere else, even once, and it alerts as usual.
    // (The trail keeps its last few stops, so a device met elsewhere long
    // ago and only at home since does go quiet in time.)
    if (!d.stops) return false;
    for (uint8_t i = 0; i < d.stops; i++) if (!Places::isHome(d.stopPlace[i])) return false;
    return true;
}

// ---- IT'S FOLLOWING YOU ----------------------------------------------------
static uint8_t s_told[16][6];
static uint8_t s_toldN = 0, s_toldHead = 0;
static bool told(const uint8_t* m) {
    for (uint8_t i = 0; i < s_toldN; i++) if (!memcmp(s_told[i], m, 6)) return true;
    return false;
}
static void tell(const uint8_t* m) {
    memcpy(s_told[s_toldHead], m, 6);
    s_toldHead = (uint8_t)((s_toldHead + 1) % 16);
    if (s_toldN < 16) s_toldN++;
}
const Detection* newFollower(const DetectionEngine& eng) {
    if (!s_follow) return nullptr;
    for (uint8_t i = 0; i < eng.logCount(); i++) {
        const Detection* d = eng.logAt(i);
        if (!d || d->restored || !d->active) continue;
        if (!Trail::following(*d) || told(d->mac)) continue;
        if (IgnoreList::silenced(d->mac)) { tell(d->mac); continue; }
        if (IgnoreList::policy(d->mac) == IgnoreList::Policy::TRUSTED) { tell(d->mac); continue; }
        return d;   // told once the card is up (followTold)
    }
    return nullptr;
}
void followTold(const uint8_t* mac) { if (mac && !told(mac)) tell(mac); }

// ---- DAILY RECAP -------------------------------------------------------------
bool recapDue() {
    if (!s_recap || !Clock::isSet()) return false;
    if (Clock::hour() != s_recap) return false;
    const uint32_t day = Clock::localDay();
    if (day == s_recapDay) return false;
    s_recapDay = day;
    s_p.putUInt("recapDay", day);
    return true;
}

// ---- CLOSER BUZZ ---------------------------------------------------------------
int closerDue(uint32_t now) {
    if (!s_closer) return -1;
    auto& w = TargetRoster::watch();
    for (auto& x : w.sig.s) {
        if (!x.used) continue;
        const int8_t tr = (int8_t)x.trend();
        const int8_t was = x.lastTrend;
        x.lastTrend = tr;
        if (tr != (int8_t)TargetRoster::Trend::CLOSER || was == tr || !x.fresh(now)) continue;
        if (x.buzzMs && now - x.buzzMs < 120000) continue;
        const int i = WatchList::find(x.mac, x.ble);
        if (i < 0) continue;
        x.buzzMs = now | 1u;
        return i;
    }
    return -1;
}

// ---- BACKGROUND SHUFFLE -------------------------------------------------------------
void shuffleTick(uint32_t now) {
    static bool booted = false;
    static uint32_t last = 0;
    if (!s_shuffle) { booted = true; return; }
    const bool due = s_shuffle == 2 ? !booted && now > 3000
                                    : (now - last >= 3600000u && now > 3000) || !booted;
    if (!due) return;
    booted = true;
    last = now;
    const uint8_t steps = (uint8_t)(1 + esp_random() % (Settings::BACKGROUND_COUNT - 1));
    for (uint8_t k = 0; k < steps; k++) Settings::cycleBackground();
    Serial.printf("[extras] background shuffle: %u steps on\n", (unsigned)steps);
}

// ---- EXPORT MAP --------------------------------------------------------------------
// At the top of the card with the log, named so the wipe (the duress PIN,
// FORGET EVERYTHING) takes it with the log: it is a record of where you went.
const char* exportPath() { return "/squachwatch-sightings.kml"; }
#if defined(ESP32)

static void kmlText(File& f, const char* s) {
    for (; *s; s++) {
        if (*s == '&') f.print("&amp;");
        else if (*s == '<') f.print("&lt;");
        else if (*s == '>') f.print("&gt;");
        else f.write((uint8_t)*s);
    }
}
// A negative value between -1 and 0 loses its sign above: print it by hand.
static void kmlPointSigned(File& f, const char* name, const char* desc, int32_t lat7, int32_t lon7) {
    char la[16], lo[16];
    snprintf(la, sizeof la, "%s%ld.%07ld", lat7 < 0 ? "-" : "", (long)(labs(lat7) / 10000000), (long)(labs(lat7) % 10000000));
    snprintf(lo, sizeof lo, "%s%ld.%07ld", lon7 < 0 ? "-" : "", (long)(labs(lon7) / 10000000), (long)(labs(lon7) % 10000000));
    f.print("<Placemark><name>"); kmlText(f, name); f.print("</name><description>");
    kmlText(f, desc);
    f.printf("</description><Point><coordinates>%s,%s</coordinates></Point></Placemark>\n", lo, la);
}

int exportMap(DetectionEngine& eng) {
    SdLog& sd = eng.sd();
    if (!sd.browseLock()) return -1;
    File f = SQW_CARD.open(exportPath(), FILE_WRITE);
    if (!f) { sd.browseUnlock(); return -1; }
    f.print("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document>"
            "<name>SquachWatch sightings</name>\n");
    int n = 0;
    for (uint8_t i = 0; i < eng.logCount(); i++) {
        const Detection* d = eng.logAt(i);
        if (!d) continue;
        for (uint8_t s = 0; s < d->stops; s++) {
            const uint8_t pl = d->stopPlace[s];
            if (!Places::hasPos(pl)) continue;
            char name[48], desc[64];
            snprintf(name, sizeof name, "%s%s%s", detectionTypeName(d->type), d->name[0] ? ": " : "", d->name);
            snprintf(desc, sizeof desc, "%s  %02X:%02X:%02X:%02X:%02X:%02X  %d dBm", vendorText(*d),
                     d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5], (int)d->rssi);
            kmlPointSigned(f, name, desc, Places::lat7(pl), Places::lon7(pl));
            n++;
        }
    }
    uint8_t pn = 0;
    const ForkSquad::Pin* pins = ForkSquad::pins(pn);
    for (uint8_t i = 0; i < pn; i++) {
        if (!pins[i].used) continue;
        char name[48];
        snprintf(name, sizeof name, "SQUAD %s: %s", pins[i].who, pins[i].what);
        kmlPointSigned(f, name, "from the squad", pins[i].lat7, pins[i].lon7);
        n++;
    }
    f.print("</Document></kml>\n");
    f.close();
    sd.browseUnlock();
    Serial.printf("[extras] map export: %d placemarks to %s\n", n, exportPath());
    return n;
}
#else
int exportMap(DetectionEngine&) { return -1; }   // the emulator has no card
#endif

}  // namespace ForkExtras
