// SquachWatch-CYD — optional SD card event log
// If the SD card is mounted at boot, each Detection is appended to
// /squachwatch-YYYYMMDD.log as one CSV line, one file per local day. Until the
// clock is trusted the rows go to /squachwatch-nodate.log, because a guessed
// date can be days behind.
// Row columns: time (UTC "YYYY-MM-DDTHH:MM:SSZ", or millis() since boot when
// the clock is not trusted), type, rssi, mac, channel, vendor, name. A GPS
// build adds latitude, longitude and accuracy (see sd_row.h).
// If the card is absent, every call is a silent no-op.
//
// Fork extras:
//  - Rows are gathered in a small RAM buffer and written a batch at a time.
//  - A failed, short or slow write (sd_io_policy.h) switches logging off
//    rather than stalling the loop on every row: a card pulled out mid-run
//    used to cost a timeout per detection.
//  - A monitor task notices a card going and coming back (and RESCAN), so
//    a card can be swapped without a restart. It does every remount itself;
//    the loop never waits on one.
//  - SD FILES (ui_sd_browser.h) browses the card through the same lock.
//  - The title bar's SD icon follows all of this (Theme::setSdStatus).
#pragma once
namespace fs { class FS; }
#include <Arduino.h>
#include "state.h"
#include "sd_pending.h"

// The plain CYD's card has a wire of its own (18/19/23) on the same SPI
// engine as the screen (14/13/12). TFT_eSPI's initDMA() (the boot intro's
// fast push) routes that engine's MISO back to the screen's pin 12, and the
// card goes deaf: "Select Failed" from then on, every read and write
// (2026-12-18). This puts MISO back on the card's pin; a no-op elsewhere.
void sdBusRestore();

class SdLog {
public:
    // returns true if card mounted. early: only that, before anything else is
    // up (sd_save.cpp); end() lets it go again and begin() starts over.
    bool begin(bool early = false);
    void end();
    bool ready() const { return _ready; }
    bool released() const { return _released; }   // let go for HUMAN SENSING: there, just not mounted
    void logEvent(const Detection& d);
    // Upstream's batch form (Dec 29). The fork queues every row itself, so
    // this hands them over one by one and never asks to be called again.
    bool logEvents(const Detection* ring, uint8_t cap, uint8_t from, uint8_t n) {
        for (uint8_t i = 0; i < n; i++) logEvent(ring[(from + i) % cap]);
        return true;
    }
    static fs::FS* card();     // the card itself, or nullptr when none is mounted (SHARE LOGS)
    void tick();               // diagnostics and serialized fallback
    void startMonitor();       // called after mesh initialization on low-memory boards
    void noteDropped(uint32_t n=1) { __atomic_fetch_add(&_dropped,n,__ATOMIC_RELAXED); }
    uint32_t droppedLines() const { return __atomic_load_n(&_dropped,__ATOMIC_RELAXED); }
    // Deletes every squachwatch log file on the card. For the security wipe --
    // the phrase and the ignore list live in NVS, but the detection history a
    // wipe must also erase is here. A no-op when no card is mounted.
    void wipe();

    // ---- SD FILES ----
    // The browser takes the lock around each operation of its own, never for
    // its whole visit, and never waits for it (a card being remounted would
    // hang the screen): false means busy, try again.
    void browseBegin();
    void browseEnd();
    bool browseLock();
    void browseUnlock();
    void discardQueuedFile(const char* path);
    void browseFault();        // the browser's own read failed: the card is gone
    bool rescan();             // ask the monitor for a remount now
    bool wipeAllFiles();       // every file and folder; FAT itself stays. Twice-confirmed by the screen.
    const char* wipeError() const { return _wipeError; }
    const char* statusDetail() const { return _statusDetail; }
    uint32_t mountAttempts() const { return _mountAttempts; }
    bool remounting() const { return _remounting; }

    // HUMAN SENSING on a board with no PSRAM (upstream v1.52.0): the mount
    // holds the FAT driver's buffers, which sensing needs. release()
    // unmounts for the visit; resume() mounts again after, only if release()
    // was what unmounted it. Rows seen meanwhile are not logged.
    void release();
    bool resume();

    // An art pack being written (fork): the log keeps its rows queued and
    // the monitor leaves the card alone meanwhile, because the classic CYD's
    // card has one file slot and the pack's file holds it between blocks.
    static void holdForPack(bool on);

private:
    static constexpr size_t BUF_FLUSH_AT = 384;
    SdPending::Queue _pending;
    uint32_t _written = 0, _offline = 0;
    uint8_t _retainedPdrv = 0xFF;
    void* _retainedFs = nullptr;
    bool _retainedDetached = false;
    bool remount(uint8_t* sector);
    size_t pendingBytes();
    void discardPending();
    void serviceWritesLocked();

    volatile bool _ready = false;
    volatile bool _released = false;  // unmounted by release(), not by a missing card
    static volatile bool s_packHold;
    bool     _packMounted = false;    // what ALLEY CAT's pack last saw (tick())
    volatile bool _browsing = false;
    volatile bool _rescan = false;
    volatile bool _remounting = false;
    volatile uint32_t _mountAttempts = 0;
    const char* volatile _statusDetail = "NO SD CARD";
    bool     _slot = false;          // this board has a slot and begin() tried it
    bool     _everMounted = false;
    uint8_t  _autoTries = 0;         // remounts tried since the card went
    void*    _mutex = nullptr;       // FreeRTOS mutex: opaque to keep this header plain
    void*    _task = nullptr;
    uint32_t _lastFlush = 0;
    uint32_t _lastIo = 0;
    uint32_t _dropped = 0;
    char     _wipeError[40] = {0};

    bool     mount();                // the board's own begin(), unchanged from upstream
    bool     lockTry(uint32_t waitMs);
    void     unlock();
    bool     flushLocked();
    void     disable(const char* why);
    static void monitorEntry(void* self);
};
