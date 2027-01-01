// SquachWatch-CYD — SD log implementation
#include <fcntl.h>
#include <unistd.h>
#include "sd_log.h"
#include "sd_save.h"
#include "log_share.h"
#include <SPI.h>
#include "outfit_pack.h"
#include "frame_push.h"   // busLock(): the card shares the panel's bus
#include "sd_row.h"
#include "clock.h"
#include "alley_bg.h"
#include "pack_shelf.h"
#include "gps_find.h"
#if defined(CYD_GPS)
#include "gnss.h"
#endif
// The Freenove S3's slot (and the MeowKit's) is wired for SDMMC, not SPI: every
// card call in this file goes through CARD, which is SD_MMC there and SD
// everywhere else (sd_card_backend.h). Both are an fs::FS, so open/remove/
// cardSize read the same either way.
#include "sd_card_backend.h"
// The 2.8"/3.2" classic CYDs must take the RETAIN path (mount at boot, the
// loop's SD work): a check that the macros under it hold on this build.
#if defined(ARDUINO_ARCH_ESP32) && defined(CYD) && !defined(AWOK) && !defined(CYD35) && \
    !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(NM_CYD_C5) && !defined(SQW_S3) && \
    !defined(WS_C5_35) && !defined(WAVESHARE_C5) && !defined(CROWPANEL7) && !SQW_SD_RETAIN_CLASSIC
#error "classic CYD build without SQW_SD_RETAIN_CLASSIC"
#endif
#define CARD SQW_CARD
#include "sd_io_policy.h"
#include "sd_recovery.h"
#include "theme.h"        // the title bar's SD icon (fork extra)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>
static portMUX_TYPE sdQueueMux=portMUX_INITIALIZER_UNLOCKED;
#include <stdio.h>
// Keep the fork's validated single-FIL policy on classic SPI boards.
#include "film_sound.h"
#if SQW_SD_RETAIN_CLASSIC
static const uint8_t SD_MAX_FILES = 1;
#elif defined(BOARD_HAS_PSRAM)
static const uint8_t SD_MAX_FILES = SQW_FILM_SOUND ? 3 : 2;   // upstream v1.56: a film's soundtrack holds one of its own
#else
static const uint8_t SD_MAX_FILES = 2;
#endif
// Upstream v1.56's Theater keeps a film's reel open in the card's one slot on
// the boards with one; the log parks it while it appends, or the append would
// find no slot and the log would switch itself off. Weak: a build without
// theater.cpp still links, and then nothing is parked.
namespace Theater { bool reelPark() __attribute__((weak)); void reelUnpark() __attribute__((weak)); }
// Upstream asynchronous panel buses already have FramePush arbitration.
// Other shared SPI boards must serialize mount/write with the loop.
// The classic CYDs too (fork, 2026-12-11): with v1.52.0's frame and radios
// up, a 2.8" CYD never had the ~24 KB the monitor task wanted, so its card
// waited for good (SD WORKER DEFERRED - LOW RAM). The loop does the work
// and no task's stack is spent on it.
#if defined(AWOK) || defined(CYD35) || defined(CARDPUTER_ADV) || SQW_SD_RETAIN_CLASSIC
static const bool LOOP_SD = true;
#else
static const bool LOOP_SD = false;
#endif
// Fork (TRIAL-50): no room for the monitor task's stack. The Freenove 3.5
// on upstream's Dec 28 work had under 24 KB of internal RAM left at boot, so
// its card waited for good (SD WORKER DEFERRED - LOW RAM, ATTEMPTS 0). Then
// the loop mounts and writes, as on the boards that never have the task, and
// the task is still tried every ten seconds in case the room comes back.
static bool s_loopFallback = false;

// This board's slot, if it has one. The T-Watch has none (GPIO19/20 are the
// S3's USB pins); the CrowPanel's shares GPIO 4/5/6 with the I2S amplifier
// behind a switch on the board (K1), and the tested unit sits on the
// amplifier, so no log and no wipe of it here.
#if defined(TWATCH_S3) || (defined(SQW_SMALL) && !defined(CARDPUTER_ADV)) || defined(CROWPANEL7)
static const bool HAS_SLOT = false;
#else
static const bool HAS_SLOT = true;
#endif

#if SQW_SD_RETAIN_CLASSIC
// One sector buffer for the boot mount and the loop's remounts (the repair
// reads through it): RAM is what keeps the 2.8" CYD's card from mounting.
static uint8_t s_loopSector[512];
#endif

// Upstream's CARD BACKUP (sd_save.cpp) reads a save before anything else is
// up: early mounts the card and nothing more, and end() lets it go again,
// so the boot's own begin() starts over as before.
static bool s_earlyMount = false;
void SdLog::end() {
    if (!s_earlyMount) return;
    FramePush::busLock();
    SdCardBackend::end();
    FramePush::busUnlock();
    s_earlyMount = false;
    _ready = false;
}

bool SdLog::begin(bool early) {
    if (_ready) return true;
    if (!HAS_SLOT) return false;
    if (early) {
        FramePush::busLock();
        const bool ok = SdCardBackend::mount(SD_MAX_FILES);
        FramePush::busUnlock();
        s_earlyMount = _ready = ok;
        return ok;
    }
    _slot=true;
    // There is a slot: SD FILES, the SD icon and DIAGNOSTICS' SD line show
    // from here on, mounted or not. Left at NO_SLOT, a card that waited for
    // RAM hid every SD option on the 2.8" CYD (2026-12-10).
    Theme::setSdStatus(Theme::SdStatus::ABSENT);
    // SDMMC builds mount only after mesh/radios reserve RAM.
#if SQW_SDMMC_BACKEND
    _statusDetail="SD DEFERRED UNTIL RADIOS READY";
    return false;
#elif SQW_SD_RETAIN_CLASSIC
    // The classic CYDs mount here, at boot, as upstream does (fork,
    // 2026-12-11). R16 waited for the radios because the mount at boot left
    // its mesh crypto self-test short of RAM; on v1.52.0's base the wait
    // never ended instead, the RAM only shrinking once everything was up.
    if (!_mutex) _mutex=(void*)xSemaphoreCreateMutex();
    const bool ok=remount(s_loopSector);
    Serial.printf("[sd] at boot: %s, heap now %lu free, %lu largest\n", _statusDetail,
                  (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    return ok;
#else
    if (!_mutex) _mutex=(void*)xSemaphoreCreateMutex();
    const bool ok=mount();
    startMonitor();
    return ok;
#endif
}

bool SdLog::mount() {
    const size_t freeHeap=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    const size_t largest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    ++_mountAttempts;
#if SQW_SD_RETAIN_CLASSIC
    // R16 asked 45000/28000 here: the mount takes about 16 KB, and at boot it
    // starved the mesh crypto self-test. The mount now comes after that test
    // (startMonitor() follows MeshTalk::begin()), and on v1.52.0 the 2.8"
    // CYD never had 45 KB free once its radios were up, so the card was
    // never mounted at all. Upstream mounts here with no floor; this keeps
    // a small one (the mount's own ~16 KB, in blocks of a few KB, plus room).
    // 18000/11000 now (2026-12-11): the 2.8" CYD read 19K free / 17K
    // largest at the mount and stayed off. The mount is about 9.5 KB here,
    // one block for the FAT context and its one file's buffer (4 KB sectors)
    // and a little for the card's driver, so this leaves ~8 KB.
    // 17000/10500 after upstream v1.54.1 (2026-12-16): it took 1.3 KB more
    // static RAM on the 2.8" CYD, which would have put its 19K back under.
    if (freeHeap<17000u || largest<10500u) {
        // The numbers in the status itself (fork, 2026-12-11): the 2.8"
        // CYD's console runs at 2 Mbaud, which the flasher's console cannot
        // read, so DIAGNOSTICS' SD line is where they can be seen.
        static char why[48];
        snprintf(why, sizeof why, "SD DEFERRED - LOW RAM %luK/%luK",
                 (unsigned long)(freeHeap/1000), (unsigned long)(largest/1000));
        _statusDetail=why;
        static uint32_t saidAt = 0;
        if (!saidAt || millis() - saidAt > 60000u) {
            saidAt = millis() | 1;
            Serial.printf("[sd] not mounting: %lu free, %lu largest (needs 17000/10500)\n",
                          (unsigned long)freeHeap, (unsigned long)largest);
        }
        return false;
    }
#elif SQW_SDMMC_BACKEND
    // 14000/6144 (fork, TRIAL-52): the FAT context and one 4 KB file buffer
    // fit in that with room over. 20000/8192 kept the Freenove 3.5's card off
    // after upstream's Dec 28 work. The numbers are shown, as on the CYD.
    if (freeHeap<14000u || largest<6144u) {
        static char why[48];
        snprintf(why, sizeof why, "SDMMC DEFERRED - LOW RAM %luK/%luK",
                 (unsigned long)(freeHeap/1000), (unsigned long)(largest/1000));
        _statusDetail=why; return false;
    }
#endif
    Serial.printf("[sd] mount internal=%lu largest=%lu\n",(unsigned long)freeHeap,(unsigned long)largest);
    if (!SdCardBackend::mount(SD_MAX_FILES)) {
        _statusDetail=_everMounted ? "SD REMOVED" : "MOUNT FAILED";
        Theme::setSdStatus(_everMounted ? Theme::SdStatus::ERROR : Theme::SdStatus::ABSENT);
        return false;
    }
    if (!_retainedFs) SdRecovery::capture(_retainedPdrv,_retainedFs);
    _retainedDetached=false;
    discardPending();
    _ready=true; _everMounted=true; _autoTries=0;
    _lastFlush=_lastIo=millis();
    _statusDetail="MOUNTED";
    Theme::setSdStatus(Theme::SdStatus::READY);
    return true;
}

bool SdLog::remount(uint8_t* sector) {
    _remounting=true;
    FramePush::busLock();
    bool ok=false;
#if SQW_SD_RETAIN_CLASSIC
    if (!_retainedDetached) SdCardBackend::end();
    SdCardBackend::prepareDedicatedBus(true);
    const uint8_t ack=SdCardBackend::probeDedicated();
    if (ack==0x01) {
        if (_retainedDetached) {
            const auto r=SdRecovery::remount(_retainedPdrv,_retainedFs);
            _statusDetail=r.status;
            if (r.ok) {
                discardPending(); _retainedDetached=false;
                _ready=true; _everMounted=true; _autoTries=0;
                _lastFlush=_lastIo=millis();
                Theme::setSdStatus(Theme::SdStatus::READY);
                ok=true;
            }
        } else {
            ok=mount();
            if (!ok && strncmp(_statusDetail,"SD DEFERRED - LOW RAM",21)!=0) {
                const auto r=SdRecovery::diagnoseAndRepair(sector,SD_MAX_FILES);
                _statusDetail=r.status;
                if (r.ok) ok=mount();
            }
        }
    } else _statusDetail="NO CARD RESPONSE";
#else
    (void)sector;
    SdCardBackend::end();
    ok=mount();
#endif
    FramePush::busUnlock();
    _remounting=false;
    return ok;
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
#if defined(SQW_STEPPING_STONE)
    const bool parked = false;   // no Theater in the classic two-slot builds
#else
    const bool parked = Theater::reelPark ? Theater::reelPark() : false;
#endif
    FramePush::busLock();
    const int fd=::open(path,O_WRONLY|O_APPEND|O_CREAT,0644);
    const ssize_t w=fd>=0 ? ::write(fd,batch.data,batch.len) : -1;
    const int closed=fd>=0 ? ::close(fd) : -1;
    FramePush::busUnlock();
#if !defined(SQW_STEPPING_STONE)
    if (parked) Theater::reelUnpark();
#endif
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
volatile bool SdLog::s_packHold = false;
void SdLog::holdForPack(bool on) { s_packHold = on; }

void SdLog::serviceWritesLocked() {
    if (!_ready || _browsing || s_packHold) return;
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
    if (_retainedFs && !_retainedDetached) {
        SdRecovery::detach(_retainedPdrv);
        _retainedDetached=true;
    }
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

// HUMAN SENSING on a board with no PSRAM (upstream v1.52.0): the mount holds
// the FAT driver's buffers, which sensing needs. release() unmounts for the
// visit and the monitor leaves the card alone until resume() mounts it again.
// Rows seen meanwhile are dropped, as with a pulled card.
void SdLog::release() {
    if (!_ready || !lockTry(1000)) return;
    AlleyBg::cardGone(); Wear::cardGone();
    _packMounted = false;
    discardPending();
    FramePush::busLock();
    SdCardBackend::end();
    FramePush::busUnlock();
    _ready = false;
    _released = true;
    _retainedDetached = false;
    _statusDetail = "SD PAUSED FOR SENSING";
    unlock();
    Serial.printf("[sd] card let go for HUMAN SENSING: largest block now %lu\n",
                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

bool SdLog::resume() {
    if (!_released) return _ready;
    if (!lockTry(1000)) return false;
    _released = false;
    FramePush::busLock();
    const bool ok = mount();
    FramePush::busUnlock();
    unlock();
    if (!ok) Serial.printf("[sd] the card did not mount again after HUMAN SENSING: %s\n", _statusDetail);
    return ok;
}

void SdLog::wipe() {
    // A wipe while the card is let go (the duress PIN during HUMAN SENSING)
    // mounts it first: the history it must erase is still on the card.
    if (!_ready && _released && !resume())
        Serial.println("[sd] WIPE: the card would not mount again; its log files are NOT erased");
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
        for (int i=0;i<n;++i) {
#if SQW_SD_SAVE
            // A save (sd_save.h) is scrubbed before it goes, as upstream does.
            char full[48];
            snprintf(full,sizeof full,"/sd%s",victims[i]);
            if (!strncmp(victims[i],"/squachwatch-save-",18)) SdSave::scrub(full);
#endif
            if (CARD.remove(victims[i])) ++removed;
        }
        if (!removed) break;
        vTaskDelay(1);
    }
    // Upstream v1.54.1: the T-Deck's and Wio's old wardrive files on the card
    // go too (their log moved to the board's flash).
#if defined(CYD_GPS) && (defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO))
    // The T-Deck and the Wio wardrove to the card before their log moved to
    // flash (wardrive.cpp, WD_FLASH): those /wigle-*.csv files, and the
    // uploaded ones in /wigle-sent, are a record of where the board has been.
    // The flash log is cleared by the duress wipe's own Wardrive::clear().
    for (const char* dirName : { "/", "/wigle-sent" }) {
        const bool sent = dirName[1] != 0;
        for (int pass = 0; pass < 64; pass++) {
            File d = CARD.open(dirName);
            if (!d) break;
            char gone[16][48];
            int  k = 0;
            for (File f = d.openNextFile(); f && k < 16; f = d.openNextFile()) {
                const char* nm = f.name();
                const char* base = nm;
                for (const char* p = nm; *p; p++) if (*p == '/') base = p + 1;
                const size_t len = strlen(base);
                const bool csv = len > 4 && strcmp(base + len - 4, ".csv") == 0;
                if (!f.isDirectory() && (sent || (strncmp(base, "wigle-", 6) == 0 && csv)) && len < 36) {
                    snprintf(gone[k], sizeof gone[k], "%s/%s", sent ? dirName : "", base);
                    k++;
                }
                f.close();
            }
            d.close();
            for (int i = 0; i < k; i++) CARD.remove(gone[i]);
            if (k < 16) { if (sent) CARD.rmdir(dirName); break; }
        }
    }
#endif
    FramePush::busUnlock();
    unlock();
}
void SdLog::tick() {
    if (!_slot) return;
    // ALLEY CAT's art pack (upstream v1.52.0) follows the mount. Looked at
    // here, on the loop, not in mount(): that runs on the monitor's small
    // stack, and the pack's reader is the loop's.
    if (_ready != _packMounted) {
        _packMounted = _ready;
        if (_ready) { AlleyBg::cardMounted(); Wear::look(); } else { AlleyBg::cardGone(); Wear::cardGone(); }
    }
#if SQW_PACK_SHELF
    // Upstream v1.54.1: the pack can be in the board's own flash, card or
    // none; look once at the start even when no card mounts.
    static bool shelfLooked = false;
    if (!shelfLooked && !_ready) { shelfLooked = true; AlleyBg::cardMounted(); Wear::look(); }
#endif
    static uint32_t reportAt=0, retryAt=0;
    const uint32_t now=millis();
    if (!_task && !LOOP_SD && now-retryAt>=10000u) { retryAt=now; startMonitor(); }
    if (!_task && lockTry(0)) {
#if SQW_SD_RETAIN_CLASSIC
        // No monitor here: RESCAN, and a card put in later (looked for every
        // ten seconds while there is none), are remounted from the loop.
        // Not mounted: try again on its own -- every 10 s while the card is
        // there but RAM was short, every 30 s while no card answers.
        // remount() probes the card itself and leaves the reason in the
        // status (DIAGNOSTICS' SD line); a tick() that only remounted after
        // a probe of its own answered left a 2.8" CYD on SD DEFERRED - LOW
        // RAM for good with 31 KB free (2026-12-11).
        static uint32_t lookAt=0;
        const bool noCard=!strcmp(_statusDetail,"NO CARD RESPONSE");
        if (!_ready && !_released && !_rescan && now-lookAt>=(noCard?30000u:10000u)) {
            lookAt=now;
            _rescan=true;
        }
        if (_rescan && !_ready && LOOP_SD) { _rescan=false; remount(s_loopSector); }
#else
        if (s_loopFallback && !_ready && !_released && !_rescan) {
            static uint32_t fbAt=0;
            const bool noCard=!strcmp(_statusDetail,"NO CARD RESPONSE");
            if (now-fbAt>=(noCard?30000u:10000u)) { fbAt=now; _rescan=true; }
        }
        if (_rescan && !_ready && (LOOP_SD || s_loopFallback)) { _rescan=false; remount(nullptr); }
#endif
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
    if (_task || !_slot || LOOP_SD) return;
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<24000u ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<12000u) {
        if (!_ready) _statusDetail="SD WORKER DEFERRED - LOW RAM";
        if (!s_loopFallback) { s_loopFallback=true; _rescan=true; }   // the loop mounts it meanwhile
        return;
    }
    if (!_mutex) _mutex=(void*)xSemaphoreCreateMutex();
    if (!_mutex) return;
    TaskHandle_t t = nullptr;
    if (xTaskCreatePinnedToCore(monitorEntry, "sd_mon", 4096, this, 1, &t, 0) == pdPASS) {
        _task=t;
        if (!_ready) { _rescan=true; xTaskNotifyGive(t); }
    }
    else Serial.println("[sd] no room for the card monitor: a card swap needs a restart");
}

void SdLog::monitorEntry(void* ctx) {
    SdLog* self = static_cast<SdLog*>(ctx);
    static const uint8_t AUTO_TRIES = 30;          // ten seconds apart: five minutes
    uint32_t lastTry = 0, lastHealth = 0;
    static uint8_t sector[512];
    bool coldPresenceLatched=false;
    for (;;) {
        const bool woken = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50)) > 0;
        if (!self->lockTry(150)) continue;
        self->serviceWritesLocked();
        const uint32_t now = millis();
        if (!woken && !self->_rescan && now-lastHealth<2500u) { self->unlock(); continue; }
        lastHealth=now;
        if (self->_ready && !self->_browsing && !s_packHold && !self->pendingBytes() && now - self->_lastIo > 2000) {
            FramePush::busLock();
#if SQW_SDMMC_BACKEND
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
        if (!self->_ready && !self->_released) {
            const bool asked=woken || self->_rescan;
            self->_rescan=false;
            bool again=false;
#if SQW_SD_RETAIN_CLASSIC
            if (!asked && !self->_everMounted) {
                // Under the bus lock (fork, 2026-12-10): the panel shares this
                // SPI peripheral, and the frame push can be mid-flight on the
                // other core; a probe racing it reads garbage as "no card".
                FramePush::busLock();
                SdCardBackend::prepareDedicatedBus(false);
                const uint8_t reply=SdCardBackend::probeDedicated();
                FramePush::busUnlock();
                const bool present=reply==0x01;
                static uint32_t saidAt=0;
                if (!saidAt || now-saidAt>60000u) {
                    saidAt=now|1;
                    Serial.printf("[sd] looking for a card: CMD0 answered 0x%02X (0x01 = card there), state: %s\n",
                                  reply, self->_statusDetail);
                }
                if (!present) coldPresenceLatched=false;
                else if ((!coldPresenceLatched || !strncmp(self->_statusDetail,"SD DEFERRED - LOW RAM",21))
                         && now-lastTry>=10000u) {
                    coldPresenceLatched=true; again=true;
                }
            }
#endif
            if ((SQW_SDMMC_BACKEND || (self->_everMounted && self->_autoTries<AUTO_TRIES)) &&
                now-lastTry>=10000u) again=true;
            if (asked || again) {
                lastTry=now;
                if (!asked && !SQW_SDMMC_BACKEND && self->_everMounted) ++self->_autoTries;
                self->remount(sector);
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

#if SQW_LOG_SHARE
// SHARE LOGS (upstream, Dec 29) serves the files straight off the card.
fs::FS* SdLog::card() { return SQW_CARD.cardType() == CARD_NONE ? nullptr : &SQW_CARD; }
#endif
