// SquachWatch-CYD — SD log implementation
#include <fcntl.h>
#include <unistd.h>
#include "sd_log.h"
#include "frame_push.h"   // busLock(): the card shares the panel's bus
#include "sd_row.h"
#include "clock.h"
#if defined(CYD_GPS)
#include "gnss.h"
#endif
// The Freenove S3's slot (and the MeowKit's) is wired for SDMMC, not SPI: every
// card call in this file goes through CARD, which is SD_MMC there and SD
// everywhere else (sd_card_backend.h). Both are an fs::FS, so open/remove/
// cardSize read the same either way.
#include "sd_card_backend.h"
#define CARD SQW_CARD
#include "sd_io_policy.h"
#include "theme.h"        // the title bar's SD icon (fork extra)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>
static portMUX_TYPE sdQueueMux=portMUX_INITIALIZER_UNLOCKED;
#include <stdio.h>
// The Phantoms define CYD (they ARE a CYD) but still need this reference,
// because their touch shares the display's bus and SdLog::begin() has to hand
// SD the display's own SPI instance -- see the comment on that branch below.
// NM_CYD_C5 (and so WS_C5_35) also needs the `tft` reference: its branch below
// hands SD the display's own SPI instance. The NM-CYD-C5 env gets here via its
// -DRLPHANTOM_R, but the Waveshare C5 build does not set that flag, so key the
// reference on NM_CYD_C5 directly rather than relying on RLPHANTOM_R.
#if !defined(CYD) || defined(RLPHANTOM) || defined(RLPHANTOM_R) || defined(NM_CYD_C5)
#include <TFT_eSPI.h>
#include <esp_heap_caps.h>
// The single TFT_eSPI instance main.cpp already owns and has already
// init()'d by the time SdLog::begin() runs (see the comment below for
// why AWOK/cyd35 specifically need this reference).
extern TFT_eSPI tft;
#endif

// CYD SD card CS — see docs/PINOUT.md. AWOK: CS=14 on the on-board
// slot, sharing the DISPLAY'S VSPI bus (18/23/19). GPIO5 on this board
// is TFT_RST — reusing the CYD's CS=5 would fight the display. cyd35
// shares its display's VSPI bus too (14/13/12, not 18/19/23) but its
// real SD-slot CS is unconfirmed -- 5 is a placeholder guess (SD has
// failed to mount on every real unit tested so far regardless).
//
// NM-CYD-C5: CS=10, on the DISPLAY's bus (SCK 6, MISO 2, MOSI 7), from
// RockBase's connections.md. Not 5 -- GPIO5 on this board is the GPS header's
// UART, and the card simply never answers.
// Waveshare ESP32-C5-Touch-LCD-2.8: CS=23, on the display's bus (SCK 6,
// MISO 8, MOSI 7), per Waveshare's pin table. It takes the NM-CYD-C5's
// shared-bus branch below.
#if defined(AWOK)
    #define SD_CS_PIN 14
#elif defined(WAVESHARE_C5)
    #define SD_CS_PIN 23
#elif defined(WS_C5_35)
    // Waveshare C5 3.5": SD CS 9 on the display's shared bus (SCK 6/MISO 2/MOSI 7).
    #define SD_CS_PIN 9
#elif defined(NM_CYD_C5)
    #define SD_CS_PIN 10
#elif defined(CARDPUTER_ADV)
    #define SD_CS_PIN 12   // SCK 40, MISO 39, MOSI 14: the EXT screen's bus
    extern SPIClass g_cardSpi;   // main.cpp, the EXT screen's
#elif defined(TDECK_PLUS)
    #define SD_CS_PIN 39   // on the display's bus (40/38/41), per LilyGo's utilities.h
#else
    #define SD_CS_PIN 5
#endif

// Room for two open files, not the library's default five. The FAT driver
// reserves a 4 KB sector buffer per file slot up front, so five slots want a
// 25 KB block -- more than is left once both radios are up (largest block
// measured at 18 KB on the RL Phantom). This log has one file open at a time,
// plus a directory handle while it prunes old days.
#if defined(CONFIG_IDF_TARGET_ESP32) && defined(CYD) && !defined(CYD35) && !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
static const uint8_t SD_MAX_FILES = 1;
#else
static const uint8_t SD_MAX_FILES = 2;
#endif
// For a shared SPI bus where FramePush's inter-task lock is a no-op,
// keep both remount and append on the same loop task as display/touch.
#if defined(AWOK) || defined(CYD35) || defined(CARDPUTER_ADV)
static const bool LOOP_SD = true;
#else
static const bool LOOP_SD = false;
#endif

// This board's slot, if it has one. The T-Watch has none (GPIO19/20 are the
// S3's USB pins); the CrowPanel's shares GPIO 4/5/6 with the I2S amplifier
// behind a switch on the board (K1), and the tested unit sits on the
// amplifier, so no log and no wipe of it here.
#if defined(TWATCH_S3) || (defined(SQW_SMALL) && !defined(CARDPUTER_ADV)) || defined(CROWPANEL7)
static const bool HAS_SLOT = false;
#else
static const bool HAS_SLOT = true;
#endif

bool SdLog::begin() {
    if (_ready) return true;
    if (!HAS_SLOT) return false;
    if (!_mutex) _mutex = (void*)xSemaphoreCreateMutex();
    _slot = true;
    const bool ok = mount();
    _mountAttempts = _mountAttempts + 1;
    if (ok) {
        _everMounted = true;
        _autoTries = 0;
        _statusDetail = "MOUNTED";
        Theme::setSdStatus(Theme::SdStatus::READY);
    } else {
        _statusDetail = _everMounted ? "SD REMOVED" : "NO SD CARD";
        Theme::setSdStatus(Theme::SdStatus::ABSENT);
    }
    startMonitor();
    return ok;
}

// The board's own mount, as upstream wrote it.
bool SdLog::mount() {
    // INTERNAL SRAM, not whatever pool happens to have the biggest block in
    // it: what a failed mount runs out of is the driver's own buffers, and
    // those are internal. MALLOC_CAP_8BIT alone also matches PSRAM on the
    // boards that build with -DBOARD_HAS_PSRAM, so on those this line used to
    // print a megabyte-scale number and say nothing at all about the pool the
    // mount was actually short of. See the note at the top of detection.cpp.
    Serial.printf("[sd] mounting: heap %lu, largest block %lu\n", (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#if defined(MEOWKIT)
    // The MeowKit's slot is SDMMC with one data line wired: CLK 47, CMD 48,
    // D0 21 (the maker's pin map). 1-bit only, so no 4-bit try first.
    SD_MMC.setPins(47, 48, 21);
    if (!SD_MMC.begin("/sd", true, false, SDMMC_FREQ_DEFAULT, SD_MAX_FILES)) {
#elif defined(FREENOVE_S3) || defined(FREENOVE_S3_35)
    // SDMMC on the S3's GPIO matrix. Pins from Freenove's own SDMMC sketch and
    // the schematic: CLK 38, CMD 40, D0 39, D1 41, D2 48, D3 47 on the 2.8",
    // CLK 5, CMD 4, D0 6, D1 7, D2 2, D3 3 on the 3.5", each with a 10K
    // pull-up on the board. 4-bit first; if a card will not start that way,
    // 1-bit (CLK/CMD/D0 only) before giving up, and the log says which.
#if defined(FREENOVE_S3_35)
    SD_MMC.setPins(5, 4, 6, 7, 2, 3);
#else
    SD_MMC.setPins(38, 40, 39, 41, 48, 47);
#endif
    bool mounted = SD_MMC.begin("/sd", false, false, SDMMC_FREQ_DEFAULT, SD_MAX_FILES);
    if (!mounted) {
        SD_MMC.end();
#if defined(FREENOVE_S3_35)
        SD_MMC.setPins(5, 4, 6);
#else
        SD_MMC.setPins(38, 40, 39);
#endif
        mounted = SD_MMC.begin("/sd", true, false, SDMMC_FREQ_DEFAULT, SD_MAX_FILES);
        if (mounted) Serial.println("[sd] 4-bit did not start; mounted 1-bit");
    }
    if (!mounted) {
#elif defined(CYD35)
    // (The RL Phantom used to land here too, and its SD card never worked as
    // a result: the card is on 18/19/23, and the display's SPI engine never
    // clocked those pins. Its display now runs on HSPI -- see its user setup
    // -- so it takes the original board's branch below with a bus of its own.)
    // The RL Phantom landed here for the same reason cyd35 does, and it cost a
    // tester an evening: its resistive touch chip sits on the DISPLAY's bus, so
    // the extra pins this attaches corrupt MISO for every touch read afterwards.
    // The symptom is precise and was reported exactly as described below --
    // the 4-corner calibration works (it runs BEFORE engine.init() brings SD up)
    // and touch is dead on the very next screen. Not a bad calibration blob: a
    // corrupted bus underneath a perfectly good one.
    //
    // SD.begin(csPin) defaults its SPIClass& parameter to the Arduino
    // *global* `SPI` object -- a separate, never-begun C++ instance
    // from TFT_eSPI's own internal one, even though both ultimately
    // target the same VSPI hardware. SDFS::begin() (ESP32 core's
    // SD.cpp) unconditionally calls that object's own spi.begin() with
    // NO arguments; for a never-begun SPIClass, SPIClass::begin() falls
    // back to the compiled-in esp32dev board defaults -- SCK=18,
    // MISO=19, MOSI=23 -- regardless of this board's real shared-bus
    // pins (14/13/12 here). Root-caused on real cyd35 hardware: those
    // extra pins get ADDITIONALLY attached to VSPI's signals via the
    // GPIO matrix (spiAttachSCK() etc. are additive, not exclusive),
    // corrupting MISO for every touch read afterward even though the
    // display's write-only path looked completely fine.
    //
    // Passing TFT_eSPI's own already-init()'d SPI instance instead
    // makes SDFS::begin()'s internal spi.begin() call a genuine no-op
    // (SPIClass::begin() returns immediately if already begun -- see
    // its own guard), so nothing extra ever gets attached to the bus.
    //
    // AWOK deliberately does NOT get this treatment despite sharing
    // the same VSPI-bus shape: real hardware regression testing showed
    // its touch stops responding once SD.begin() runs with the shared
    // instance passed in (SD.begin() still attempts real transactions
    // over that peripheral even though `begin()` itself becomes a
    // no-op, and AWOK's touch chip is apparently more sensitive to
    // that than cyd35's) -- so it keeps the plain no-args SD.begin()
    // below, same as before this fix existed.
    if (!SD.begin(SD_CS_PIN, tft.getSPIinstance(), 4000000, "/sd", SD_MAX_FILES)) {
#elif defined(NM_CYD_C5)
    // Same shape as cyd35 above, and for the same reason: the card is on the
    // DISPLAY's SPI bus here (SCK 6, MISO 2, MOSI 7), so it gets TFT_eSPI's
    // already-begun instance and nothing extra is ever attached to the bus.
    //
    // It matters more on this board than the comment above suggests, because
    // -DRLPHANTOM_R sends it to the #else branch otherwise, and that branch
    // runs SPI.begin(18, 19, 23, 5) -- pins chosen for the original CYD's
    // dedicated SD bus. Two separate faults on a C5: those are not this
    // board's SD pins, so the card never answers (observed:
    // "Card Failed! cmd: 0x00" and then "no card, or it did not answer"
    // with a working card inserted); and GPIO23 is this board's TFT_CS, so
    // the additive GPIO-matrix attach the comment above warns about lands on
    // the display's own chip select.
    if (!SD.begin(SD_CS_PIN, tft.getSPIinstance(), 4000000, "/sd", SD_MAX_FILES)) {
#elif defined(TDECK_PLUS)
    // The T-Deck's slot is on the DISPLAY's bus too (SCK 40, MISO 38, MOSI 41,
    // CS 39), with the SX1262 beside it on CS 9: the same shared-bus treatment
    // as the C5 above, TFT_eSPI's own instance and nothing extra attached.
    if (!SD.begin(SD_CS_PIN, tft.getSPIinstance(), 4000000, "/sd", SD_MAX_FILES)) {
#elif defined(CARDPUTER_ADV)
    // The slot shares SCK 40 and MOSI 14 with the EXT screen (main.cpp), so
    // both use one SPIClass on one host: two hosts on the same pins fight in
    // the GPIO matrix. The EXT panel's CS is parked high first, so a panel
    // that was never switched on does not listen in.
    pinMode(5, OUTPUT); digitalWrite(5, HIGH);
    g_cardSpi.begin(40, 39, 14, -1);
    if (!SD.begin(SD_CS_PIN, g_cardSpi, 4000000, "/sd", SD_MAX_FILES)) {
#elif defined(AWOK)
    if (!SD.begin(SD_CS_PIN, SPI, 4000000, "/sd", SD_MAX_FILES)) {
#else
    // Original board only: a genuinely separate, dedicated SD bus (not
    // shared with the display), so it does need its own explicit begin()
    // -- SD.begin()'s internal default-pin fallback happens to match
    // this board's real wiring too, but stay explicit for clarity.
    SPI.begin(18, 19, 23, SD_CS_PIN);  // SCK, MISO, MOSI, CS
    if (!SD.begin(SD_CS_PIN, SPI, 4000000, "/sd", SD_MAX_FILES)) {
#endif
        // Said out loud either way: a board with no card, or a card on the
        // wrong pins, ran exactly like one that was logging, and the only
        // way to tell was to pull the card and look.
        Serial.println("[sd] no card, or it did not answer: nothing will be logged");
        _ready = false;
        return false;
    }
    Serial.printf("[sd] card mounted: %llu MB\n", (unsigned long long)(CARD.cardSize() >> 20));
    discardPending();
    _ready = true;
    _lastFlush=millis();
    return true;
}

size_t SdLog::pendingBytes() {
    portENTER_CRITICAL(&sdQueueMux);
    const size_t n=_pending.used();
    portEXIT_CRITICAL(&sdQueueMux);
    return n;
}
void SdLog::discardPending() {
    portENTER_CRITICAL(&sdQueueMux);
    const uint32_t n=_pending.clear();
    portEXIT_CRITICAL(&sdQueueMux);
    noteDropped(n);
}
void SdLog::discardQueuedFile(const char* path) {
    portENTER_CRITICAL(&sdQueueMux);
    const uint32_t n=_pending.erase(path);
    portEXIT_CRITICAL(&sdQueueMux);
    noteDropped(n);
}
void SdLog::logEvent(const Detection& d) {
    if (!_slot) return;
    if (!_ready) { noteDropped(); __atomic_fetch_add(&_offline,1u,__ATOMIC_RELAXED); return; }
    char path[40], row[SdRow::ROW_MAX];
    const bool trusted=Clock::trusted();
    const uint32_t now=millis();
    if (!SdRow::fileName(path,sizeof path,trusted ? Clock::localDay() : 0)) { noteDropped(); return; }
#if defined(CYD_GPS)
    const int n=SdRow::line(row,sizeof row,d,trusted ? Clock::nowEpoch() : 0,now,
                            &Gnss::fix(),Gnss::faked(),now);
#else
    const int n=SdRow::line(row,sizeof row,d,trusted ? Clock::nowEpoch() : 0,now,nullptr,false,0);
#endif
    if (n<=0 || (size_t)n>=sizeof row || row[n-1]!='\n') { noteDropped(); return; }
    portENTER_CRITICAL(&sdQueueMux);
    const bool queued=_ready && _pending.push(path,SdPending::DAILY,row,(size_t)n);
    portEXIT_CRITICAL(&sdQueueMux);
    if (!queued) noteDropped();
}
bool SdLog::flushLocked() {
    if (!_ready || _browsing) return true;
    SdPending::Batch batch;
    portENTER_CRITICAL(&sdQueueMux);
    const bool have=_pending.take(batch);
    portEXIT_CRITICAL(&sdQueueMux);
    if (!have) return true;
    char path[48]; snprintf(path,sizeof path,"/sd%s",batch.path);
    const uint32_t t0=millis();
    _lastFlush=t0;
    FramePush::busLock();
    const int fd=::open(path,O_WRONLY|O_APPEND|O_CREAT,0644);
    const ssize_t w=fd>=0 ? ::write(fd,batch.data,batch.len) : -1;
    const int closed=fd>=0 ? ::close(fd) : -1;
    FramePush::busUnlock();
    _lastIo=millis();
    const auto v=SdIoPolicy::evaluate(fd>=0,batch.len,w<0?0:(size_t)w,_lastIo-t0);
    if (closed || v!=SdIoPolicy::Verdict::OK) {
        noteDropped(batch.rows);
        disable("SD APPEND FAILED");
        return false;
    }
    __atomic_fetch_add(&_written,(uint32_t)batch.rows,__ATOMIC_RELAXED);
    return true;
}
void SdLog::serviceWritesLocked() {
    if (!_ready || _browsing) return;
    const size_t n=pendingBytes();
    const uint32_t elapsed=millis()-_lastFlush;
    if (n && (elapsed>=1000u || (n>=BUF_FLUSH_AT && elapsed>=50u))) {
        if (flushLocked() && _task) flushLocked();
    }
}

void SdLog::disable(const char* why) {
    if (!_ready) return;
    _ready = false;
    discardPending();
    _statusDetail = why;
    Theme::setSdStatus(Theme::SdStatus::ERROR);
    Serial.printf("[sd] %s: logging off until the card is back (%lu rows dropped so far)\n",
                  why, (unsigned long)droppedLines());
}

bool SdLog::lockTry(uint32_t waitMs) {
    if (!_mutex) return true;
    return xSemaphoreTake((SemaphoreHandle_t)_mutex, pdMS_TO_TICKS(waitMs)) == pdTRUE;
}
void SdLog::unlock() {
    if (_mutex) xSemaphoreGive((SemaphoreHandle_t)_mutex);
}

void SdLog::wipe() {
    if (!_ready || !lockTry(1000)) return;
    discardPending();
    FramePush::busLock();
    for (;;) {
        char victims[16][40]; int n=0;
        File dir=CARD.open("/");
        if (!dir) break;
        for (File f=dir.openNextFile(); f && n<16; f=dir.openNextFile()) {
            const char* nm=f.name();
            const char* base=nm ? strrchr(nm,'/') : nullptr;
            base=base ? base+1 : nm;
            if (base && !f.isDirectory() && !strncmp(base,"squachwatch-",12) &&
                strlen(base)<sizeof victims[0]-1)
                snprintf(victims[n++],sizeof victims[0],"/%s",base);
            f.close();
        }
        dir.close();
        if (!n) break;
        int removed=0;
        for (int i=0;i<n;++i) if (CARD.remove(victims[i])) ++removed;
        if (!removed) break;
        vTaskDelay(1);
    }
    FramePush::busUnlock();
    unlock();
}
void SdLog::tick() {
    if (!_slot) return;
    static uint32_t reportAt=0;
    const uint32_t now=millis();
    if (!_task && lockTry(0)) {
        if (_rescan && !_ready) {
            _rescan=false; _remounting=true;
            FramePush::busLock(); CARD.end(); const bool ok=mount(); FramePush::busUnlock();
            ++_mountAttempts; _remounting=false;
            if (ok) { _everMounted=true; _statusDetail="MOUNTED"; Theme::setSdStatus(Theme::SdStatus::READY); }
        }
        serviceWritesLocked(); unlock();
    }
    if (now-reportAt>=60000u) {
        reportAt=now;
        Serial.printf("[sd] written=%lu dropped=%lu offline=%lu\n",
            (unsigned long)__atomic_load_n(&_written,__ATOMIC_RELAXED),
            (unsigned long)droppedLines(),
            (unsigned long)__atomic_load_n(&_offline,__ATOMIC_RELAXED));
    }
}

// ---- the monitor (fork extra) -----------------------------------------------
// Its own task, so a remount or a card that stopped answering never holds up
// the screen. Every two and a half seconds: a mounted card that has been
// quiet is read once (a raw sector on SPI, the root folder on SDMMC); one
// that is gone is remounted when RESCAN asks, or on its own every ten
// seconds for five minutes after it was pulled -- not forever, because a
// failed mount allocates and frees the whole FAT context each time.
void SdLog::startMonitor() {
    if (_task || !_slot || LOOP_SD || !_mutex) return;
    TaskHandle_t t = nullptr;
    if (xTaskCreatePinnedToCore(monitorEntry, "sd_mon", 4096, this, 1, &t, 0) == pdPASS) _task = t;
    else Serial.println("[sd] no room for the card monitor: a card swap needs a restart");
}

void SdLog::monitorEntry(void* ctx) {
    SdLog* self = static_cast<SdLog*>(ctx);
    static const uint8_t AUTO_TRIES = 30;          // ten seconds apart: five minutes
    uint32_t lastTry = 0, lastHealth = 0;
#if !defined(FREENOVE_S3) && !defined(FREENOVE_S3_35) && !defined(MEOWKIT)
    static uint8_t sector[512];
#endif
    for (;;) {
        const bool woken = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50)) > 0;
        if (!self->lockTry(150)) continue;
        self->serviceWritesLocked();
        const uint32_t now = millis();
        if (!woken && !self->_rescan && now-lastHealth<2500u) { self->unlock(); continue; }
        lastHealth=now;
        if (self->_ready && !self->_browsing && !self->pendingBytes() && now - self->_lastIo > 2000) {
            FramePush::busLock();
#if defined(FREENOVE_S3) || defined(FREENOVE_S3_35) || defined(MEOWKIT)
            File root = CARD.open("/");
            const bool ok = root && root.isDirectory();
            if (root) root.close();
#else
            const bool ok = CARD.readRAW(sector, 0);
#endif
            FramePush::busUnlock();
            self->_lastIo = now;
            if (!ok) self->disable("SD REMOVED");
        }
        if (!self->_ready) {
            const bool asked = woken || self->_rescan;
            const bool again = self->_everMounted && self->_autoTries < AUTO_TRIES && now - lastTry >= 10000;
            if (asked || again) {
                lastTry = now;
                if (!asked) self->_autoTries++;
                self->_rescan = false;
                self->_remounting = true;
                FramePush::busLock();   // the panel may share the bus: no frame mid-mount
                CARD.end();
                const bool ok = self->mount();
                FramePush::busUnlock();
                self->_mountAttempts = self->_mountAttempts + 1;
                if (ok) {
                    self->_everMounted = true;
                    self->_autoTries = 0;
                    self->_lastIo = millis();
                    self->_statusDetail = "MOUNTED";
                    Theme::setSdStatus(Theme::SdStatus::READY);
                    Serial.println("[sd] card back: logging again");
                } else {
                    self->_statusDetail = self->_everMounted ? "SD REMOVED" : "NO SD CARD";
                    Theme::setSdStatus(Theme::SdStatus::ABSENT);
                }
                self->_remounting = false;
            }
        }
        self->unlock();
    }
}

// ---- SD FILES ---------------------------------------------------------------
void SdLog::browseBegin() {
    // Never wait on storage or discard pending records on browser entry.
    _browsing = true;
}
void SdLog::browseEnd()    { _browsing = false; }
bool SdLog::browseLock()   { if (!lockTry(0)) return false; FramePush::busLock(); return true; }
void SdLog::browseUnlock() { FramePush::busUnlock(); unlock(); }
void SdLog::browseFault()  { disable("SD READ FAILED"); }
bool SdLog::rescan() {
    _rescan = true;
    if (_task) xTaskNotifyGive((TaskHandle_t)_task);
    return _slot;
}

// Every file and folder, depth first. Not atomic: a failure part way says
// where it stopped, and what was deleted stays deleted.
static bool eraseFolder(const char* folder, unsigned depth, uint32_t& files, uint32_t& dirs,
                        char* failure, size_t failCap) {
    if (depth >= 12) { snprintf(failure, failCap, "TOO MANY FOLDER LEVELS"); return false; }
    for (;;) {
        File parent = CARD.open(folder, FILE_READ);
        if (!parent || !parent.isDirectory()) {
            if (parent) parent.close();
            snprintf(failure, failCap, "CANNOT OPEN FOLDER");
            return false;
        }
        File item = parent.openNextFile();
        if (!item) { parent.close(); return true; }
        const char* raw = item.name();
        const char* base = raw ? strrchr(raw, '/') : nullptr;
        base = base ? base + 1 : raw;
        const bool isDir = item.isDirectory();
        char path[192];
        const bool safe = base && *base && strcmp(base, ".") != 0 && strcmp(base, "..") != 0 && !strchr(base, '\\');
        const int n = safe ? snprintf(path, sizeof path, "%s/%s", strcmp(folder, "/") == 0 ? "" : folder, base) : -1;
        item.close();
        parent.close();
        if (!safe || n <= 0 || (size_t)n >= sizeof path) { snprintf(failure, failCap, "INVALID OR LONG NAME"); return false; }
        if (isDir) {
            if (!eraseFolder(path, depth + 1, files, dirs, failure, failCap)) return false;
            if (!CARD.rmdir(path)) { snprintf(failure, failCap, "REMOVE FOLDER FAILED"); return false; }
            ++dirs;
        } else {
            if (!CARD.remove(path)) { snprintf(failure, failCap, "DELETE FILE FAILED"); return false; }
            ++files;
        }
        vTaskDelay(1);
    }
}

bool SdLog::wipeAllFiles() {
    if (!lockTry(500)) { snprintf(_wipeError, sizeof _wipeError, "SD BUSY - TRY AGAIN"); return false; }
    if (!_ready || !_browsing) { unlock(); snprintf(_wipeError, sizeof _wipeError, "OPEN SD FILES FIRST"); return false; }
    discardPending();
    uint32_t files = 0, dirs = 0;
    char failure[40] = {0};
    FramePush::busLock();
    const bool ok = eraseFolder("/", 0, files, dirs, failure, sizeof failure);
    FramePush::busUnlock();
    unlock();
    if (ok) snprintf(_wipeError, sizeof _wipeError, "%lu FILES, %lu FOLDERS", (unsigned long)files, (unsigned long)dirs);
    else    snprintf(_wipeError, sizeof _wipeError, "%s", failure);
    Serial.printf("[sd] wipe all: %s\n", _wipeError);
    return ok;
}
