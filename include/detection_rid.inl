// SquachWatch-CYD — DetectionEngine's Remote ID records (rid_tracker.h),
// shared by the firmware and the emulator's engine. Included at the end of
// detection.h; not a header to include on its own.
//
// Bluetooth adverts arrive on the BLE host task and Wi-Fi beacons on the
// Wi-Fi task, so on the board the table is only touched in a short critical
// section -- a copy in or out. The decoding happens outside it.
#pragma once

#if defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
inline portMUX_TYPE& sqwRidMux() { static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED; return m; }
#define SQW_RID_LOCK()   portENTER_CRITICAL(&sqwRidMux())
#define SQW_RID_UNLOCK() portEXIT_CRITICAL(&sqwRidMux())
#else
#define SQW_RID_LOCK()   do {} while (0)
#define SQW_RID_UNLOCK() do {} while (0)
#endif

inline bool DetectionEngine::mergeRemoteId(const uint8_t* mac, const uint8_t* payload, uint16_t len,
                                           RemoteId::Info* decoded) {
    if (!mac || !payload) return false;
    const uint32_t now = millis();
    RemoteId::Info rec;
    SQW_RID_LOCK(); _ridTracker.get(mac, RemoteId::Tracker::BLE_LEGACY, now, rec); SQW_RID_UNLOCK();
    if (!RemoteId::merge(payload, len, rec, now)) return false;
    SQW_RID_LOCK();
    _ridTracker.store(mac, RemoteId::Tracker::BLE_LEGACY, rec, now);
    _rid = rec;
    memcpy(_ridMac, mac, 6);
    SQW_RID_UNLOCK();
    if (decoded) *decoded = rec;
    return true;
}

inline bool DetectionEngine::mergeRemoteIdBeacon(const uint8_t* mac, const uint8_t* ies, uint16_t len,
                                                 RemoteId::Info* decoded) {
    if (!mac || !ies || !len) return false;
    const uint32_t now = millis();
    RemoteId::Info rec;
    SQW_RID_LOCK(); _ridTracker.get(mac, RemoteId::Tracker::WIFI_BEACON, now, rec); SQW_RID_UNLOCK();
    if (!RemoteId::mergeBeacon(ies, len, rec, now)) return false;
    SQW_RID_LOCK();
    _ridTracker.store(mac, RemoteId::Tracker::WIFI_BEACON, rec, now);
    _rid = rec;
    memcpy(_ridMac, mac, 6);
    SQW_RID_UNLOCK();
    if (decoded) *decoded = rec;
    return true;
}

inline bool DetectionEngine::mergeRemoteIdNan(const uint8_t* mac, const uint8_t* body, uint16_t len,
                                              RemoteId::Info* decoded) {
    if (!mac || !body || !len) return false;
    const uint32_t now = millis();
    RemoteId::Info rec;
    SQW_RID_LOCK(); _ridTracker.get(mac, RemoteId::Tracker::WIFI_BEACON, now, rec); SQW_RID_UNLOCK();
    if (!RemoteId::mergeNan(body, len, rec, now)) return false;
    SQW_RID_LOCK();
    _ridTracker.store(mac, RemoteId::Tracker::WIFI_BEACON, rec, now);
    _rid = rec;
    memcpy(_ridMac, mac, 6);
    SQW_RID_UNLOCK();
    if (decoded) *decoded = rec;
    return true;
}

inline bool DetectionEngine::remoteIdFor(const uint8_t* mac, RemoteId::Info& out) const {
    if (!mac) return false;
    SQW_RID_LOCK(); const bool ok = _ridTracker.getAny(mac, millis(), out); SQW_RID_UNLOCK();
    return ok;
}
inline uint8_t DetectionEngine::remoteIdCount() const {
    SQW_RID_LOCK(); const uint8_t n = _ridTracker.liveCount(millis()); SQW_RID_UNLOCK();
    return n;
}
inline bool DetectionEngine::remoteIdAt(uint8_t idx, RemoteId::Tracker::Contact& out) const {
    SQW_RID_LOCK(); const bool ok = _ridTracker.contactAt(idx, millis(), out); SQW_RID_UNLOCK();
    return ok;
}
