// SquachWatch-CYD — DetectionEngine public API
#pragma once
#if SQUACH_MESH
#include "squachmesh.h"
#endif
#include "state.h"
#include "sd_log.h"
#include "remote_id.h"
#include "rid_tracker.h"
#include "spam_watch.h"
#include <Preferences.h>
#include <cstring>   // memcmp, for the inline isWatched()/isHunted() below

// A single unfiltered BLE sighting from the manual raw scanner (see
// startRawBleScan() below) -- every device seen, not just ones
// matching a known surveillance signature like the log's Detection
// does.
struct RawBleResult {
    uint8_t mac[6];
    int8_t  rssi;
    int8_t  prev;       // the reading before this one; equal to rssi until there is one
    char    name[24];   // empty if the device didn't advertise one
};

#if SQUACH_MESH
// Phase 0: does advertising cost anything worth caring about?
//
// TWO questions, not one, and the second only turned up on reading
// platformio.ini. The obvious one is duty cycle -- the BLE scan runs at a 99%
// window, so a transmitter has to steal listening time. The one underneath it
// is heap: the broadcaster role was compiled OUT because its overhead made
// the CLEAR screen's frame-buffer realloc on rotate fail, and turning it back
// on may bring that with it.
//
// The measurement counts ADVERTS SEEN, not detections. Detections are rare
// and depend on what happens to walk past; adverts are thousands a minute
// anywhere populated, so the number is stable in seconds rather than hours.
//
// And the two arms ALTERNATE on a short cycle rather than running once each.
// The RF environment changes minute to minute -- a phone goes by, a bus
// passes -- so measuring off for five minutes and then on for five compares
// two environments, not two configurations. Alternating makes drift hit both
// arms equally.
namespace MeshProbe {
    struct Stats {
        uint16_t offRate;      // adverts/sec x10, advertising off
        uint16_t onRate;       // adverts/sec x10, advertising on
        int16_t  deltaPct;     // (on - off) / off, percent
        uint16_t cycles;       // completed on-arms; the sample size
        bool     advOn;        // which arm is running right now
        uint16_t advMs;        // the interval being measured
        uint32_t heapFreeKb;
        uint32_t heapBlockKb;  // largest contiguous -- the rotate-realloc canary
    };
    void  begin();
    void  tick(uint32_t now);
    void  noteAdvert();        // called from the BLE scan callback
    Stats stats();
    // True once the measurement has enough arms and has stopped flipping.
    bool  concluded();
}

// The radio half. Advertises who we are and listens for somebody else doing
// the same. Deliberately separate from the detection pipeline: a peer must
// never become a Detection -- the HACKER work kept bare Espressif out of the
// signature tables precisely so SquachWatches would not flag each other, and
// this would reintroduce that from the other side.
namespace Mesh {
    // Live controller status (not an assumption that start() succeeded).
    // A radio marked ON has started advertising; it is NOT proof the other
    // device has heard or decrypted a particular scan response.
    struct TxStatus {
        bool advertising;
        bool sendingFrame;
        uint32_t starts;
        uint32_t failures;
        uint8_t lastFailure; // 0 none, 1 stop, 2 adv payload, 3 response, 4 mode, 5 start
    };
    TxStatus txStatus();
    void begin();
    void tick(uint32_t now);

    // Called from the BLE scan callback with the raw manufacturer-data blob.
    // Returns true if it was one of ours, so the caller can stop looking.
    bool onManufacturerData(const uint8_t* d, size_t len, const uint8_t* mac, uint32_t now);

    // The visitor, or nullptr. Goes stale on its own if the peer walks away.
    const SquachMesh::Peer* peer();
    const uint8_t*          peerMac();
    // How many SquachWatches have been heard in the last twenty seconds (PEER_STALE_MS) --
    // the visitor and everybody else. For the small "+2" beside him.
    uint8_t                 squadCount(uint32_t now);
    // Every one of them, with what their advert said they look like -- for the
    // SQUAD screen. Sorted by address so the order holds still frame to frame.
    struct SquadMember {
        uint8_t          mac[6];
        SquachMesh::Peer peer;
        uint32_t         seen;
    };
    uint8_t                 squadList(uint32_t now, SquadMember* out, uint8_t cap);
    // What that board looked like the last time its advert was heard, in
    // range or not. False if it has never been heard this boot.
    bool                    peerLook(const uint8_t mac[6], SquachMesh::Peer& out);
    // Make this board the visitor. The one-visitor rule still holds; this only
    // says who wins it. The guest already here leaves on the next advert the
    // chosen one sends, and if the chosen one goes quiet, first-come applies.
    void                    preferPeer(const uint8_t mac[6]);
    bool                    advertising();
    // Our own advert payload, as the radio should send it (src/mesh.cpp).
    size_t                  buildSelf(uint8_t* out);
    // The radio half, called from tick(): detection.cpp on the device,
    // sim/meshsim.cpp in the emulator.
    void                    radioTick(uint32_t now);
}
#endif

// The BLE scan is restarted once a minute, which is what frees NimBLE's record
// of every device that never answered a scan request -- see scanFlushTick() in
// detection.cpp for the leak that closes. These say what each restart gave
// back, so the diagnostics screen can show whether it is doing anything.
struct ScanFlushStats {
    uint32_t count;        // restarts since boot
    uint32_t lastFreed;    // heap bytes the last one gave back
    uint32_t totalFreed;   // ...and all of them together
};
ScanFlushStats scanFlushStats();

// Stage-1 performance telemetry for the two bounded radio mailboxes.
// Depth/high-water are entries, drops are since boot, drainAvgUs/drainMaxUs
// measure loop-task work only, and budgetHits counts passes that deliberately
// left work queued to protect UI/frame latency.
struct QueuePerfStats {
    uint8_t  bleDepth,  bleHighWater;
    uint8_t  wifiDepth, wifiHighWater;
    uint32_t bleDropped,  wifiDropped;
    uint32_t bleDrainAvgUs, wifiDrainAvgUs;
    uint32_t bleDrainMaxUs, wifiDrainMaxUs;
    uint32_t bleBudgetHits, wifiBudgetHits;
};

// The heap at each step of the radios coming up, for DIAGNOSTICS: a board
// that is short of heap in one place and not another says WHICH radio took
// it only if someone wrote the numbers down on the way. free/largest, bytes.
struct BootHeap {
    uint32_t wifiFree, wifiLargest;   // WiFi sniffing on, Bluetooth not yet
    uint32_t bleFree,  bleLargest;    // the Bluetooth scan just started
};
BootHeap bootHeap();
bool     scanPassiveNow();   // the scan is passive right now (the room, or heap pressure)
uint32_t advertRate();       // adverts/s the radio handed over in the last second
uint32_t wifiFramesSeen();   // frames the WiFi sniffer has been handed since boot
#if defined(TWATCH_S3)
// Bluetooth addresses heard that were not heard in the last five to ten
// minutes: something just arrived. The watch opens its WiFi window early on
// one. bleArrivalsRoll() is called from loop() and ages the memory.
uint32_t bleArrivals();
void     bleArrivalsRoll(uint32_t now);
#endif
void     radioReport(bool withScan);   // the RADIO console command
extern char g_bootRadioLine[192];     // how the radios started this boot
uint32_t advertsSeen();      // adverts the radio has handed over since boot, seatbelt or not
const volatile uint32_t* advertKinds();   // [ind, direct, scan, nonconn, other] since boot
// The scan window, 1..100 of the 100 ms interval, changed live: WINDOW N on
// the console. For pricing the WiFi/Bluetooth radio-time trade on the bench.
void     setScanWindow(uint8_t w);
// Base window plus temporary boost: the watch can choose its normal listen
// percentage while SquachMesh can temporarily lift it for an invite, then
// return to the selected base instead of a hard-coded value.
void     setScanWindowBase(uint8_t w);
void     setScanBoost(bool on);
void     setScanInterval(uint16_t ms, uint8_t window);   // bench: INTERVAL ms window
// SCAN ACTIVE / SCAN PASSIVE / SCAN AUTO on the console: pin the scan mode
// for a bench flood, or hand it back to the room. 0 auto, 1 active, 2 passive.
void     setScanPin(uint8_t pin);
uint32_t advertsDropped();   // adverts the seatbelt refused for want of heap
// LOG on the console: the RAM log as the LOG screen reads it, newest first,
// with KEPT on the rows the black box brought back from an earlier boot.
void     logDump();
#if defined(FREENOVE35_N)
void     logDumpTick(bool locked);
#endif

class DetectionEngine {
public:
    bool     init();
    void     loop();
    void     clearLog();
    uint8_t  logCount() const { return _logCount; }
    const Detection* logAt(uint8_t idx) const;     // 0 = newest
    const Detection* latest() const { return _latest; }
    uint32_t latestChangeMs() const { return _latestChangeMs; }
    using AlertOpportunitySink = void (*)(const Detection&);
    void setAlertOpportunitySink(AlertOpportunitySink sink) { _alertSink = sink; }
    // Current RAM row for a specific device/type. ALERT uses this to keep the
    // signal trend live while retaining its immutable alert snapshot for
    // identity and acknowledgement bookkeeping.
    const Detection* findDetection(const uint8_t* mac, DetectionType type) const;
    uint16_t countByType(DetectionType t) const { return _typeCounts[(uint8_t)t]; }
    // New detection rows this boot, independent of lifetime NVS totals.
    uint32_t bootTypeCount(DetectionType t) const {
        return (uint8_t)t < (uint8_t)DetectionType::COUNT
             ? _bootByType[(uint8_t)t] : 0u;
    }

    // Lifetime total across reboots (persisted to NVS), unlike the
    // live _typeCounts above which decay when a detection goes stale.
    uint32_t lifetimeTotal() const { return _lifetimeTotal; }

    QueuePerfStats queuePerf() const {
        QueuePerfStats s = {};
        s.bleDepth      = (uint8_t)((_bleQHead + BLE_Q_CAP - _bleQTail) % BLE_Q_CAP);
        s.bleHighWater  = _bleQHighWater;
        s.wifiDepth     = (uint8_t)((_wifiQHead + WIFI_Q_CAP - _wifiQTail) % WIFI_Q_CAP);
        s.wifiHighWater = _wifiQHighWater;
        s.bleDropped    = _bleQDropped;
        s.wifiDropped   = _wifiQDropped;
        s.bleDrainAvgUs = _bleDrainAvgUs;
        s.wifiDrainAvgUs= _wifiDrainAvgUs;
        s.bleDrainMaxUs = _bleDrainMaxUs;
        s.wifiDrainMaxUs= _wifiDrainMaxUs;
        s.bleBudgetHits = _bleBudgetHits;
        s.wifiBudgetHits= _wifiBudgetHits;
        return s;
    }

    // Lifetime count PER TYPE, surviving reboots -- the live _typeCounts
    // decay as detections go stale, so they cannot answer "how many Flock
    // cameras have I ever logged". This is the number a long-haul reward
    // would be built on. Returns 0 for an out-of-range type.
    uint32_t lifetimeTypeCount(DetectionType t) const {
        return ((uint8_t)t < (uint8_t)DetectionType::COUNT)
               ? _lifetimeByType[(uint8_t)t] : 0u;
    }

    // Settings-menu "reset stats" action: zeroes the persisted lifetime
    // total and the live per-type counters. Does not touch the log
    // itself — that's clearLog()'s job.
    void resetLifetime();

    // Called from the promiscuous WiFi Rx callback (IRAM_ATTR context).
    // Posts a 6-byte MAC + RSSI for later processing in loop(). ssid is
    // optional (nullptr/empty for probe requests and data frames, which
    // don't carry one) — beacon frames pass the AP's SSID so it can be
    // matched against the SSID-prefix table as a fallback when the OUI
    // itself doesn't match anything (e.g. an Axon/Flock unit in pairing
    // mode, running on a WiFi module OUI we don't otherwise recognize).
    // `pwnagotchi` says the SSID field is carrying a pwnagotchi's own name
    // rather than a network name -- see pwnagotchiName(). It travels as a
    // flag instead of being re-derived in processWiFiQ() because the JSON
    // it came from is in the frame, and the frame is gone by then.
    // `flockWildcardProbe` does the same for an empty-SSID probe request:
    // the frame-level behavior is parsed in the callback, then combined with
    // the address evidence later on the loop task.
    void IRAM_ATTR postWiFi(const uint8_t* mac, int8_t rssi, uint8_t channel,
                            const char* ssid = nullptr, bool encrypted = false,
                            bool pwnagotchi = false, bool remoteId = false,
                            bool flockWildcardProbe = false);

    // Called from the promiscuous WiFi Rx callback (IRAM_ATTR context)
    // when a deauthentication management frame is seen. A single
    // frame is completely normal WiFi traffic (a phone disconnecting,
    // an AP restarting) -- it's a BURST that indicates an actual
    // attack, which processDeauthQ() (run from loop()) is what
    // actually decides, via a rolling window + cooldown rather than
    // firing per frame.
    void IRAM_ATTR postDeauth(const uint8_t* mac, int8_t rssi, uint8_t channel);

    // Called from the BLE scan callback when a hit is found. On device this
    // only enqueues the compact result; loop() owns the live log/counters.
    void postBle(Detection d);

    // ---- Remote ID ---------------------------------------------------
    // Feeds one raw advertisement through the ASTM F3411 decoder. Safe to
    // call for every advert; it returns immediately for anything that is
    // not a Remote ID message.
    //
    // Assemble up to eight aircraft independently across alternating
    // broadcasts; keep the legacy latest-record getter for the current UI.
    // The full table is read-only; callers must use millis() for the TTL.
    // Returns a snapshot for THIS aircraft, never a racy global latest
    // record that a concurrent Wi-Fi Remote ID packet may have replaced.
    bool mergeRemoteId(const uint8_t* mac, const uint8_t* payload, uint8_t len,
                       RemoteId::Info* decoded = nullptr);
    void mergeRemoteIdWifiPack(const uint8_t* mac, const uint8_t* pack, uint16_t len);
    const RemoteId::Info& remoteId() const { return _rid; }
    const uint8_t*        remoteIdMac() const { return _ridMac; }
    // BLE RX and Wi-Fi queue drain run on different FreeRTOS tasks.
    // Return copied read-only contacts, never pointers to a moving table.
    uint8_t remoteIdTrackCount(uint32_t now) const;
    bool copyRemoteIdTrack(uint8_t index, uint32_t now,
                           RemoteId::Tracker::Contact& out) const;

    // Called from the BT Classic inquiry callback when a name match hits.
    void postBtClassic(Detection d);

    // Called from the BLE scan callback while a raw BLE scan is active
    // (see startRawBleScan()) -- every advertisement, not just known
    // signatures.
    void postRawBle(RawBleResult r);

    // ---- Manual raw scanner (CLEAR screen's SCAN button picker) -----
    // Pauses the continuous signature-matched scan above entirely and
    // dedicates the radio to a single focused sweep -- only one of
    // these (or the continuous scan) is ever active at a time, which
    // is what keeps this from needing its own separate memory budget
    // on top of the continuous scan's already-measured heap usage.
    //
    // BLE stays on the same always-running NimBLE scan (just points its
    // callback at postRawBle() instead of the signature matcher) for a
    // fixed focused dwell; WiFi runs a real one-shot WiFi.scanNetworks()
    // AP sweep instead of the continuous promiscuous-frame sniffer.
    // stopRawScan() ends whichever is active and resumes the continuous
    // scan; safe to call even when neither is running.
    void     startRawBleScan();
    bool     rawBleScanDone() const;
    uint8_t  rawBleCount() const { return _rawBleCount; }
    const RawBleResult* rawBleAt(uint8_t idx) const;   // insertion order, nullptr if idx is out of range

    void     startRawWifiScan();
    bool     rawWifiScanDone() const;
    // Distinguish a failed or timed-out radio sweep from a genuinely empty list.
    bool     rawWifiScanFailed() const;
    uint8_t  rawWifiCount() const;
    const char* rawWifiSsid(uint8_t idx) const;        // "" if idx is out of range
    int8_t   rawWifiRssi(uint8_t idx) const;
    uint8_t  rawWifiChannel(uint8_t idx) const;
    bool     rawWifiOpen(uint8_t idx) const;            // true = no encryption
    const uint8_t* rawWifiBssid(uint8_t idx) const;     // nullptr if idx is out of range -- for watchWifi()

    void     stopRawScan();

    // Bluetooth update mode (see ota_ble.h) gets the radio to itself: BLE
    // scanning, WiFi capture and mesh advertising all stop until
    // stopUpdateRadio(). Call startUpdateRadio() BEFORE OtaBle::begin().
    void     startUpdateRadio();
    void     stopUpdateRadio();
    // The watch's duty cycle: WiFi off (and BLE scanning too, if asked)
    // until wakeRadios(). False when something else owns the radio.
    bool     restRadios(bool bleToo);
    void     wakeRadios();
    bool     radiosResting();

    // ---- Watched targets ("stalker tracker") -------------------------
    // Session-only, bounded exactly like HUNT: up to eight BLE/Wi-Fi targets.
    // Every target keeps its own RSSI history and alert cooldown. One target
    // at a time may be "active" only while its alert detail is on screen; the
    // selected WATCH list itself remains independent of that detail.
    enum class WatchKind : uint8_t { NONE, BLE, WIFI };
    static const uint8_t WATCH_TARGET_CAP = 8;
    struct WatchTargetInfo {
        WatchKind kind = WatchKind::NONE;
        uint8_t   mac[6] = {0};
        char      label[24] = "";
        int8_t    rssi = -127;
        int8_t    previousRssi = -127;
        uint8_t   samples = 0;
        RssiTrend trend = RssiTrend::UNKNOWN;
        uint32_t  lastSeenMs = 0;
        bool      seen = false;
        bool      needsAcknowledgement = false;
    };
    enum class WatchToggle : uint8_t { ADDED, REMOVED, FULL };

    WatchToggle toggleWatchBle(const uint8_t* mac, const char* name);
    WatchToggle toggleWatchWifi(const uint8_t* bssid, const char* ssid);
    bool        isWatched(const uint8_t* mac, bool ble) const;
    uint8_t     watchTargetCount() const { return _watchTargetCount; }
    bool        watchTargetInfo(uint8_t idx, WatchTargetInfo& out) const;
    bool        activateWatchTarget(uint8_t idx);
    void        deactivateWatch();
    // A watch hit remains visible on the WATCH pill after its full-screen
    // card is minimized; it is removed only by ACK or UNWATCH.
    void        acknowledgeWatch();
    uint8_t     watchUnacknowledgedCount() const;
    void        clearWatch();     // remove active alert target only
    void        clearWatches();   // remove every selected WATCH target

    // Compatibility/direct-entry helpers: ensure this target is selected and
    // make it the active detail target.
    void watchBle(const uint8_t* mac, const char* name);
    void watchWifi(const uint8_t* bssid, const char* ssid);

    WatchKind watchKind() const { return _watchKind; }
    const char* watchLabel() const { return _watchLabel; }

    // Recent signal history for the active alert target.
    uint8_t watchRssiCount() const;
    int8_t  watchRssiAt(uint8_t idx) const;

    // Consumes the newest pending watched-device hit and makes that device the
    // active alert target before returning true.
    bool watchHitPending();

    // ---- AUTO SNOOZE -----------------------------------------------------
    // How much stronger a device has to come back before it may interrupt
    // again once it has used up its allowance. RSSI wobbles by about five
    // dB sample to sample with nothing moving, so a bare "stronger than last
    // time" is beaten by noise on the first reading and the setting does
    // nothing at all.
    static const int8_t   QUIET_MARGIN_DB = 7;
    // ...and how long a device has to be gone before its allowance is handed
    // back. Without this the bar only ever rises, so the device that once
    // came closest becomes the one you can never hear from again -- which is
    // backwards on a detector.
    static const uint32_t QUIET_DECAY_MS  = 30u * 60u * 1000u;

    // Whether this sighting is allowed to raise the full ALERT screen, and
    // the bookkeeping that goes with it -- call it once, at the moment an
    // alert would be raised, and obey the answer.
    //
    // `afterN` is Settings::autoQuietAfter(); 0 means the feature is off and
    // everything is allowed through. `exempt` is for the devices that must
    // always get through whatever they have cost you -- the one you asked to
    // WATCH, above all.
    //
    // `still` is the watch sitting still (see twatchStill()). A device's
    // allowance normally comes back half an hour after its last alert, which
    // for a Ring camera bobbing in and out all night is five more alerts every
    // half hour. On a still watch it comes back only when the device was
    // really gone for half an hour. Boards with no motion sensor pass false.
    enum class AlertGate : uint8_t {
        ALLOW,        // let it interrupt
        ALLOW_LAST,   // let it interrupt, and this was its last free one
        HOLD,         // it has not come closer; do not interrupt
    };
    // Inline because the emulator swaps src/detection.cpp for a stand-in
    // (sim/detection_sim.cpp) and this is pure arithmetic over the log --
    // one copy here means the emulator gates alerts exactly as the board
    // does, instead of a second implementation drifting from this one.
    // Tracker flood state. main.cpp consults this only after the normal
    // alert-policy gates have already allowed the sighting to interrupt.
    SpamWatch& spam() { return _spam; }

    AlertGate alertGate(const uint8_t* mac, uint8_t afterN, bool exempt, bool still = false) {
    if (afterN == 0 || exempt) return AlertGate::ALLOW;
    const uint32_t now = millis();
    for (uint8_t i = 0; i < _logCount; i++) {
        const uint8_t slot = (_logHead + LOG_CAP - 1 - i) % LOG_CAP;
        if (memcmp(_log[slot].mac, mac, 6) != 0) continue;
        Detection& d = _log[slot];

        const uint16_t nowMin = (uint16_t)(now / 60000u);
        const bool     gone   = (uint16_t)(nowMin - d.askedMin) > QUIET_DECAY_MS / 60000u;
        d.askedMin = nowMin;

        // Gone long enough to have earned a clean slate.
        if (d.alerts && (gone || (!still && (now - d.lastAlertMs) > QUIET_DECAY_MS))) {
            d.alerts   = 0;
            d.quietBar = 0;
        }

        if (d.alerts < afterN) {
            d.alerts++;
            d.lastAlertMs = now;
            // The bar is the strongest it has ever interrupted at, not the
            // last one: five alerts at -80 and one at -60 should leave a
            // device having to beat -60.
            if (d.alerts == 1 || d.rssi > d.quietBar) d.quietBar = d.rssi;
            return (d.alerts == afterN) ? AlertGate::ALLOW_LAST : AlertGate::ALLOW;
        }

        // Out of free ones. It has to come closer than it ever has, by
        // enough that noise cannot do it for it.
        if (d.rssi >= (int)d.quietBar + QUIET_MARGIN_DB) {
            d.quietBar    = d.rssi;      // the new bar to beat
            d.lastAlertMs = now;
            return AlertGate::ALLOW;
        }
        return AlertGate::HOLD;
    }
    return AlertGate::ALLOW;             // not in the log: nothing to go on
    }

    // Per-type cooldown shares Detection::lastAlertMs with AUTO SNOOZE: both
    // answer the same question -- when did this device last actually
    // interrupt? Implemented separately by firmware and emulator so neither
    // reaches through the other's private log-index implementation.
    bool alertCooldownReady(const uint8_t* mac, DetectionType type,
                            uint16_t cooldownSec, uint32_t now) const;
    void noteAlertRaised(const uint8_t* mac, DetectionType type, uint32_t now);

    // ---- Hunt targets + active HUNT MODE target -----------------------
    // Up to eight session-only targets may be selected at once. The HUNT
    // list ranks them by current RSSI; one of those targets can then be made
    // active for the existing full-screen gauge. WATCH remains completely
    // independent.
    static const uint8_t HUNT_TARGET_CAP = 8;
    struct HuntTargetInfo {
        WatchKind kind = WatchKind::NONE;
        uint8_t   mac[6] = {0};
        char      label[24] = "";
        int8_t    rssi = -127;
        int8_t    previousRssi = -127;
        uint8_t   samples = 0;
        RssiTrend trend = RssiTrend::UNKNOWN;
        uint32_t  lastSeenMs = 0;
        bool      seen = false;
    };
    // Single coherent HUNT gauge snapshot. NimBLE writes on its host task;
    // the frame renderer must not mix a newly arrived timestamp with an
    // old sample count or a half-reset RSSI history.
    struct HuntSignalSnapshot {
        WatchKind kind = WatchKind::NONE;
        uint8_t channel = 0;
        uint8_t samples = 0;
        uint32_t lastSeenMs = 0;
        int8_t rssi[8] = {0};  // chronological, oldest first
    };
    enum class HuntToggle : uint8_t { ADDED, REMOVED, FULL };

    HuntToggle toggleHuntBle(const uint8_t* mac, const char* name);
    HuntToggle toggleHuntWifi(const uint8_t* bssid, const char* ssid);
    bool       isHunted(const uint8_t* mac, bool ble) const;
    uint8_t    huntTargetCount() const { return _huntTargetCount; }
    bool       huntTargetInfo(uint8_t idx, HuntTargetInfo& out) const;
    bool       activateHuntTarget(uint8_t idx);
    void       deactivateHunt();       // leave the gauge; keep the selected list
    void       clearHunt();            // remove the active target from the selected list
    void       clearHunts();           // remove every selected target

    // Direct entry used by places such as the SquachMesh roster: ensure this
    // target is selected and make it the active gauge target immediately.
    bool huntBle(const uint8_t* mac, const char* name);
    bool huntWifi(const uint8_t* bssid, const char* ssid);

    WatchKind huntKind() const { return _huntKind; }   // active gauge target, if any
    const char* huntLabel() const { return _huntLabel; }
    uint8_t huntRssiCount() const;
    int8_t  huntRssiAt(uint8_t idx) const;
    bool    huntSignalSnapshot(HuntSignalSnapshot& out) const;
    // True only while the selected HUNT target has actually been heard
    // within the short radio-loss window (not the 60s LOG retention).
    bool    huntSignalFresh(uint32_t now) const;

    // Called from the BLE scan callback (every advertisement, any
    // mode) -- public for the same reason postBle()/postRawBle() are:
    // the callback lives in a separate class, not a DetectionEngine
    // member.
    void checkWatchBle(const uint8_t* mac, int8_t rssi);
    void checkHuntBle(const uint8_t* mac, int8_t rssi);

    // SD log helper accessor.
    SdLog& sd() { return _sd; }

    // Rough per-channel activity level for the spectrum-waterfall
    // background (0..100, quiet..very active) — not a real dBm
    // reading, just how strong/recent the loudest frame seen on that
    // channel during the last hop cycle was, decaying over time.
    // channel is 1..13; anything else returns 0.
    uint8_t channelActivity(uint8_t channel) const {
        return (channel >= 1 && channel <= 13) ? _channelActivity[channel] : 0;
    }

private:
    // Sixty-four, not the two hundred this was. Two hundred rows cost 11.6 KB
    // of the board's static RAM -- by far the largest thing it owned -- and
    // bought history depth the black box now keeps in flash instead: the LOG
    // screen scrolls out of these rows and straight into eighteen hundred
    // sightings on disk (see uiLogRow). Sixty-four is still four screens of
    // rows before the first flash read, and it gave back nearly 8 KB.
    static const uint8_t  LOG_CAP       = 64;
    // Keep the mailbox in internal RAM; the classic targets have tighter heap.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    static const uint8_t  WIFI_Q_CAP    = 64;
#else
    static const uint8_t  WIFI_Q_CAP    = 16;
#endif
    static const uint32_t STALE_MS      = 60000;
    static const uint32_t ALERT_GRACE_MS= 200;
    // Manual/raw browsers: enough room for a dense room without making
    // either list unbounded. Raw BLE is ~2 KB; the Wi-Fi snapshot is ~3 KB.
    static const uint8_t  RAW_BLE_CAP   = 64;
    static const uint8_t  RAW_WIFI_CAP  = 64;

    // Known BLE detections cross from NimBLE's host task to the Arduino loop
    // through this bounded mailbox. Keeping _log/_typeCounts loop-owned means
    // UI readers never race a callback that is rewriting the same row.
    static const uint8_t BLE_Q_CAP = 16;
    Detection _bleQ[BLE_Q_CAP];
    volatile uint8_t   _bleQHead = 0;
    volatile uint8_t   _bleQTail = 0;
    volatile uint8_t   _bleQHighWater = 0;
    volatile uint32_t  _bleQDropped = 0;
    uint32_t _bleDrainAvgUs = 0, _bleDrainMaxUs = 0, _bleBudgetHits = 0;
    void      processBleQ(uint32_t budgetUs, uint8_t maxItems);
    void      applyBle(Detection d);

    // Raw (unfiltered) BLE scan results -- see startRawBleScan(). Not a
    // ring buffer like _log: entries are looked up by MAC and updated
    // in place, so this reads as "everything currently visible" rather
    // than a chronological history.
    RawBleResult _rawBle[RAW_BLE_CAP];
    uint8_t      _rawBleCount = 0;

    // WiFi.scanNetworks() owns its result table and scanDelete() frees it.
    // Keep a compact snapshot so WATCH/HUNT can temporarily leave the raw
    // scanner and BACK can restore the exact list instead of rescanning.
    struct RawWifiResult {
        uint8_t bssid[6];
        int8_t  rssi;
        uint8_t channel;
        bool    open;
        char    ssid[33];
    };
    RawWifiResult _rawWifi[RAW_WIFI_CAP];
    uint8_t       _rawWifiCachedCount = 0;

    struct WiFiQEntry {
        uint8_t mac[6];
        int8_t  rssi;
        uint8_t channel;
        char    ssid[33];  // empty string if none (see postWiFi)
        bool    encrypted; // beacon Privacy bit; meaningless without an ssid
        bool    pwnagotchi;// ssid holds a pwnagotchi's name, not a network's
        bool    remoteId;  // ASTM F3411 Wi-Fi Beacon vendor IE matched
        bool    flockWildcardProbe; // probe request carried empty SSID IE
    };

    // WiFi mailbox (filled in IRAM, drained in loop)
    volatile WiFiQEntry _wifiQ[WIFI_Q_CAP];
    volatile uint8_t    _wifiQHead = 0;
    volatile uint8_t    _wifiQTail = 0;
    volatile uint8_t    _wifiQHighWater = 0;
    volatile uint32_t   _wifiQDropped = 0;
    uint32_t _wifiDrainAvgUs = 0, _wifiDrainMaxUs = 0, _wifiBudgetHits = 0;

    // Deauth mailbox (filled in IRAM, drained in loop) -- see
    // postDeauth()/processDeauthQ(). Separate from _wifiQ above since
    // this feeds a rolling burst-window counter, not the OUI/SSID
    // signature matcher.
    static const uint8_t  DEAUTH_Q_CAP       = 8;
    static const uint8_t  DEAUTH_THRESHOLD   = 6;      // frames within...
    static const uint32_t DEAUTH_WINDOW_MS   = 3000;   // ...this window...
    static const uint32_t DEAUTH_COOLDOWN_MS = 15000;  // ...then this long before re-firing.
    struct DeauthQEntry {
        uint8_t mac[6];
        int8_t  rssi;
        uint8_t channel;
    };
    // ---- Evil-twin / rogue-AP tracking --------------------------
    // First BSSID seen beaconing each SSID, with the security posture it
    // advertised. A later beacon for that SSID from different hardware
    // *and* disagreeing about encryption is flagged EVILTWIN.
    //
    // The encryption mismatch is the real test, and it exists because
    // the obvious one doesn't work. "Same SSID, different BSSID" is not
    // a rogue -- it is also every mesh network and every dual-band AP,
    // and confirmed on a real mesh here it fires constantly. Even "same
    // SSID, different OUI" over-fires, because vendors ship across
    // several OUI blocks.
    //
    // What a mesh never does is disagree with itself about security:
    // every node on one SSID advertises the same Privacy bit. An evil
    // twin usually must disagree -- cloning a WPA network without the
    // key gets an attacker nothing, so the practical attack is an open
    // twin of an encrypted network, which is exactly what a captive
    // "evil portal" is.
    //
    // The cost, stated plainly: an attacker who advertises matching
    // encryption walks past this. That attacker also can't complete a
    // handshake, so it's a much rarer attack than the one this catches.
    //
    // Fixed table, oldest-evicted -- an unbounded map of every SSID in
    // range is exactly the kind of growth that crashed the BLE path.
    static const uint8_t  AP_CAP = 24;
    struct ApEntry {
        char    ssid[33];
        uint8_t bssid[6];
        bool    encrypted;
    };
    ApEntry  _aps[AP_CAP];
    uint8_t  _apCount = 0;
    uint8_t  _apNext  = 0;          // round-robin eviction cursor
    // Returns true if this beacon looks like an evil twin of an SSID
    // already on file. Records the SSID on first sighting.
    bool noteApBeacon(const uint8_t* bssid, const char* ssid, bool encrypted);

    volatile DeauthQEntry _deauthQ[DEAUTH_Q_CAP];
    volatile uint8_t      _deauthQHead = 0;
    volatile uint8_t      _deauthQTail = 0;
    uint8_t  _deauthWinCount   = 0;
    uint32_t _deauthWinStart   = 0;
    uint32_t _deauthLastFireMs = 0;

    // Selected WATCH targets and one active alert-detail target.
    static const uint32_t WATCH_COOLDOWN_MS = 30000;
    static const uint8_t  WATCH_RSSI_CAP = 40;
    static const uint32_t WATCH_RSSI_SAMPLE_MS = 2000;
    struct WatchEntry {
        WatchKind kind = WatchKind::NONE;
        uint8_t   mac[6] = {0};
        char      label[24] = "";
        int8_t    rssiHist[WATCH_RSSI_CAP] = {0};
        uint8_t   rssiHead = 0;
        uint8_t   rssiCount = 0;
        uint32_t  rssiLastMs = 0;
        uint32_t  lastSeenMs = 0;
        uint32_t  lastHitMs = 0;
        bool      pending = false;
        bool      unacknowledged = false;
    };
    WatchEntry _watchTargets[WATCH_TARGET_CAP] = {};
    uint8_t    _watchTargetCount = 0;

    WatchKind _watchKind = WatchKind::NONE;
    uint8_t   _watchMac[6] = {0};
    char      _watchLabel[24] = "";

    int8_t      findWatchTarget(const uint8_t* mac, WatchKind kind) const;
    WatchToggle toggleWatch(const uint8_t* mac, const char* label, WatchKind kind);
    int8_t      watchEntryRssiAt(const WatchEntry& e, uint8_t idx) const;
    void        noteWatchRssi(WatchEntry& e, int8_t rssi);
    void        checkWatchWifi(const uint8_t* mac, int8_t rssi);

    // // Selected HUNT targets. Each keeps only eight cadence-limited RSSI
    // samples: enough for the shared trend classifier and the ranked list,
    // while eight targets still cost well under half a kilobyte.
    static const uint8_t HUNT_RSSI_CAP = 8;
    struct HuntEntry {
        WatchKind kind = WatchKind::NONE;
        uint8_t   mac[6] = {0};
        char      label[24] = "";
        int8_t    rssiHist[HUNT_RSSI_CAP] = {0};
        uint8_t   rssiHead = 0;
        uint8_t   rssiCount = 0;
        uint32_t  rssiLastMs = 0;
        uint32_t  lastSeenMs = 0;
        uint8_t   channel = 0; // last received Wi-Fi channel; zero for BLE/unknown
    };
    HuntEntry _huntTargets[HUNT_TARGET_CAP] = {};
    uint8_t   _huntTargetCount = 0;

    // The one target currently open in the full HUNT gauge. It always points
    // at an entry above; BACK can deactivate it without dropping the entry.
    WatchKind _huntKind = WatchKind::NONE;
    uint8_t   _huntMac[6] = {0};
    char      _huntLabel[24] = "";

    int8_t  findHuntTarget(const uint8_t* mac, WatchKind kind) const;
    HuntToggle toggleHunt(const uint8_t* mac, const char* label, WatchKind kind);
    void    checkHuntWifi(const uint8_t* mac, int8_t rssi, uint8_t channel);
    void    noteHuntRssi(HuntEntry& e, int8_t rssi);
    int8_t  huntEntryRssiAt(const HuntEntry& e, uint8_t idx) const;

    // The most recently decoded Remote ID broadcast, and whose it is.
    RemoteId::Info _rid;
    uint8_t        _ridMac[6] = {0, 0, 0, 0, 0, 0};
    RemoteId::Tracker _ridTracker;  // 8 bounded aircraft; no dynamic allocation

    // Detection log
    Detection  _log[LOG_CAP];
    uint8_t    _logCount = 0;            // number of valid entries (<= LOG_CAP)
    uint8_t    _logHead  = 0;            // next slot to write
    Detection* _latest   = nullptr;      // pointer into _log or null
    uint32_t   _latestChangeMs = 0;
    AlertOpportunitySink _alertSink = nullptr;
    void publishAlertOpportunity(Detection* d, uint32_t now) {
        _latest = d;
        _latestChangeMs = now;
        if (_alertSink && !d->restored) _alertSink(*d);
    }
    DetectionType _lastAlertType = DetectionType::UNKNOWN;

    // Fixed MAC+type index for hot-path log lookups. Bucket value 0 means
    // empty, 0xFF is a tombstone, and 1..LOG_CAP encodes physical slot+1.
    // The ring remains the source of truth and chronological UI/expiry scans
    // still walk it directly; this only replaces repeated dedupe searches.
    static const uint8_t LOG_INDEX_CAP = 128;
    static const uint8_t LOG_INDEX_TOMBSTONE = 0xFF;
    uint8_t _logIndex[LOG_INDEX_CAP] = {0};
    uint8_t _logIndexTombstones = 0;
    uint8_t logIndexHash(const uint8_t* mac, DetectionType type) const;
    int16_t findLogSlot(const uint8_t* mac, DetectionType type) const;
    void indexLogSlot(uint8_t slot);
    void unindexLogSlot(uint8_t slot);
    void rebuildLogIndex();

    // Live counters (one per DetectionType)
    uint16_t _typeCounts[(uint8_t)DetectionType::COUNT] = {0};
    // Session-only cumulative records, not limited to the 64-row RAM ring.
    uint32_t _bootByType[(uint8_t)DetectionType::COUNT] = {0};

    SdLog       _sd;
    Preferences _prefs;
    uint32_t    _lifetimeTotal = 0;
    // Persisted as ONE blob rather than a key per type. NVS allocates in
    // 32-byte entries, so 14 separate uint32 keys would burn 14 entries
    // where the whole array fits in three, and it means one write per
    // detection instead of one per type.
    uint32_t    _lifetimeByType[(uint8_t)DetectionType::COUNT] = {0};
    bool        _lifetimeDirty   = false;   // counted since the last write
    // Detections waiting for their SD CSV line. BLE and WiFi detections are
    // applied from loop(), and SD formatting stays deferred here. Stage 3C
    // then batches those rows in SdLog's fixed write buffer, so ordinary
    // frames do not open/write/close the card for every detection. A burst
    // past eight loses log lines, never detections.
    static const uint8_t SD_Q_CAP = 8;
    Detection _sdQ[SD_Q_CAP];
    uint8_t   _sdQHead = 0, _sdQTail = 0;

    // Sightings owed to the black box. Not the Detection itself: the entry
    // is read back from the log when it is written, a second and a half
    // later, so the name an active scan's reply brings is on it. Filled from
    // the host task and loop() both, so under a lock; drained by loop().
    struct BlackBoxQ { uint8_t mac[6]; DetectionType type; bool again; uint32_t ms; };
    static const uint8_t BB_Q_CAP = 16;
    BlackBoxQ _bbQ[BB_Q_CAP];
    uint8_t   _bbQHead = 0, _bbQTail = 0;
    void queueBlackBox(const Detection& d, bool again);
    void drainBlackBox(uint32_t now);
    uint32_t    _lifetimeSavedMs = 0;
    void        saveLifetime(uint32_t now); // from loop()
    void        saveLifetimeByType();

    // Promiscuous mode only ever receives on whatever channel the
    // radio is currently tuned to — without actively hopping, the
    // sniffer stays parked on one channel and misses anything
    // transmitting on the other 12. See hopChannel().
    SpamWatch   _spam;
    uint16_t    _newBleThisMinute[SpamWatch::TYPES] = {0};
    uint32_t    _spamMinuteAt = 0;

    uint8_t     _wifiChannel = 1;
    uint32_t    _lastHopMs   = 0;
    uint16_t    _dwellMs     = 300;   // how long this channel gets, set on arrival

    // Index 1..13; 0 is unused. Fed from every captured mgmt/data
    // frame in processWiFiQ() (not just ones that match a known
    // signature) so it reflects real ambient channel activity, then
    // decayed over time in loop().
    uint8_t     _channelActivity[14] = {0};
    uint32_t    _channelLastMs[14]   = {0};

    void pushLog(const Detection& d);
    void processWiFiQ(uint32_t budgetUs, uint8_t maxItems);
    void processDeauthQ();
    void expireStale();
    void hopChannel();
    void decayChannelActivity();
};
