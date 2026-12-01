// SquachWatch-CYD — DetectionEngine's HUNT list, shared by the firmware and
// the emulator's engine (both include detection.h). Included at the end of
// detection.h; not a header to include on its own.
//
// The BLE scan callback runs on the other core and hears targets while the
// screen reads them, so on the board every touch of the list is in a short
// critical section. The emulator is single-threaded.
#pragma once
#include <atomic>

#if defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
inline portMUX_TYPE& sqwHuntMux() { static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED; return m; }
#define SQW_HUNT_LOCK()   portENTER_CRITICAL(&sqwHuntMux())
#define SQW_HUNT_UNLOCK() portEXIT_CRITICAL(&sqwHuntMux())
#else
#define SQW_HUNT_LOCK()   do {} while (0)
#define SQW_HUNT_UNLOCK() do {} while (0)
#endif

inline void DetectionEngine::huntMirrorActive() {
    // Off first, the address next, then the kind: the BLE task reading these
    // without the lock sees the old target or the new one, never a mix.
    const TargetKind k = _hunts.activeKind();
    _huntKind = WatchKind::NONE;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    memcpy(_huntMac, _hunts.activeMac(), 6);
    memcpy(_huntLabel, _hunts.activeLabel(), sizeof _huntLabel);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    _huntKind = k;
}
inline void DetectionEngine::huntRetarget(const uint8_t* newMac) {
    SQW_HUNT_LOCK(); _hunts.retargetActive(newMac); SQW_HUNT_UNLOCK();
}
inline DetectionEngine::HuntToggle DetectionEngine::toggleHuntBle(const uint8_t* mac, const char* name) {
    SQW_HUNT_LOCK(); const HuntToggle r = _hunts.toggle(mac, name, TargetKind::BLE); SQW_HUNT_UNLOCK();
    huntMirrorActive();
    return r;
}
inline DetectionEngine::HuntToggle DetectionEngine::toggleHuntWifi(const uint8_t* bssid, const char* ssid) {
    SQW_HUNT_LOCK(); const HuntToggle r = _hunts.toggle(bssid, ssid, TargetKind::WIFI); SQW_HUNT_UNLOCK();
    huntMirrorActive();
    return r;
}
inline uint8_t DetectionEngine::huntTargetCount() const {
    SQW_HUNT_LOCK(); const uint8_t n = _hunts.count(); SQW_HUNT_UNLOCK();
    return n;
}
inline bool DetectionEngine::huntTargetInfo(uint8_t idx, HuntTargetInfo& out) const {
    SQW_HUNT_LOCK(); const bool ok = _hunts.info(idx, out); SQW_HUNT_UNLOCK();
    return ok;
}
inline bool DetectionEngine::activateHuntTarget(uint8_t idx) {
    SQW_HUNT_LOCK(); const bool ok = _hunts.activate(idx); SQW_HUNT_UNLOCK();
    if (ok) { huntSwapReset(0); huntMirrorActive(); }
    return ok;
}
inline void DetectionEngine::deactivateHunt() {
    SQW_HUNT_LOCK(); _hunts.deactivate(); SQW_HUNT_UNLOCK();
    huntSwapReset(0);
    huntMirrorActive();
}
inline void DetectionEngine::clearHunts() {
    SQW_HUNT_LOCK(); _hunts.clear(); SQW_HUNT_UNLOCK();
    huntSwapReset(0);
    huntMirrorActive();
}
inline bool DetectionEngine::huntBle(const uint8_t* mac, const char* name, uint8_t rawKind) {
    if (!mac) return false;
    SQW_HUNT_LOCK(); const bool ok = _hunts.select(mac, name, TargetKind::BLE); SQW_HUNT_UNLOCK();
    _swapReady = false;   // an offer about the old target, raised mid-switch
    huntSwapReset(ok ? rawKind : 0);
    huntMirrorActive();
    return ok;
}
inline bool DetectionEngine::huntWifi(const uint8_t* bssid, const char* ssid) {
    if (!bssid) return false;
    SQW_HUNT_LOCK(); const bool ok = _hunts.select(bssid, ssid, TargetKind::WIFI); SQW_HUNT_UNLOCK();
    huntSwapReset(0);
    huntMirrorActive();
    return ok;
}
inline void DetectionEngine::clearHunt() {
    SQW_HUNT_LOCK(); _hunts.removeActive(); SQW_HUNT_UNLOCK();
    huntSwapReset(0);
    huntMirrorActive();
}
inline bool DetectionEngine::isHunted(const uint8_t* mac, bool ble) const {
    SQW_HUNT_LOCK(); const bool on = _hunts.contains(mac, ble ? TargetKind::BLE : TargetKind::WIFI); SQW_HUNT_UNLOCK();
    return on;
}
inline bool DetectionEngine::huntSignalSnapshot(HuntSignalSnapshot& out) const {
    SQW_HUNT_LOCK(); const bool ok = _hunts.snapshot(out); SQW_HUNT_UNLOCK();
    return ok;
}
inline uint8_t DetectionEngine::huntRssiCount() const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) ? s.samples : 0;
}
inline int8_t DetectionEngine::huntRssiAt(uint8_t idx) const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) && idx < s.samples ? s.rssi[idx] : 0;
}
inline bool DetectionEngine::huntSignalFresh(uint32_t now) const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) && HuntSignal::fresh(s.samples, s.lastSeenMs, now, s.kind == TargetKind::WIFI);
}
