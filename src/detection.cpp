// SquachWatch-CYD — DetectionEngine implementation
#include "detection.h"
#include "trail_history.h"
#include "hunt_signal.h"
#include "serial_flush.h"
#include "signatures.h"
#include "settings.h"
#include "ignore_list.h"
#include "blackbox.h"
#include "bingo.h"
#include "dex.h"
#include "regulars.h"
#include "clock.h"
#include "ble_adv_utils.h"
#include "channel_yield.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_netif.h>
#include <esp_wifi_netif.h>
#include <NimBLEDevice.h>
#include <NimBLEAdvertisedDevice.h>
#include <NimBLEScan.h>
// The host task's own event queue -- see the scan-result flush.
#if defined(CONFIG_NIMBLE_CPP_IDF)
#include "nimble/nimble_port.h"
#else
#include "nimble/porting/nimble/include/nimble/nimble_port.h"
#endif
#if SQUACH_MESH
#include "squachmesh.h"
#include "meshmsg.h"
#include "squachy.h"
#include "settings.h"
#endif
#include <esp_bt.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <SD.h>

#if defined(FREENOVE35_N)
extern void freenoveBootProgress(const char* stage);
#endif

// -------- global engine instance (referenced by callbacks) --------
static DetectionEngine* g_engine = nullptr;

// Wi-Fi RX callback -> Arduino loop: bounded Remote ID Message Pack mailbox.
// Never decode or write the shared aircraft model inside the radio callback.
// Each slot holds the ASTM maximum of 9 x 25-byte messages plus 3-byte header.
struct WifiRemoteIdRecord {
    uint8_t mac[6];
    uint8_t len;
    uint8_t pack[228];
};
static WifiRemoteIdRecord s_wifiRidQ[4] = {};
static uint8_t s_wifiRidHead = 0, s_wifiRidTail = 0;
static portMUX_TYPE s_wifiRidMutex = portMUX_INITIALIZER_UNLOCKED;
 // BLE RX callbacks and Wi-Fi queue drains run in different FreeRTOS tasks.
 // Keep the bounded contact table and its legacy latest-info snapshot atomic.
static portMUX_TYPE s_remoteIdMutex = portMUX_INITIALIZER_UNLOCKED;
// HUNT BLE writes arrive from NimBLE's host task while the gauge reads
// from the Arduino loop. Never render an RSSI count/timestamp mid-update.
static portMUX_TYPE s_huntMutex = portMUX_INITIALIZER_UNLOCKED;
static void queueWifiRemoteId(const uint8_t mac[6], const uint8_t* pack, uint16_t len) {
    if (!mac || !pack || len < 28 || len > 228) return;
    WifiRemoteIdRecord rec = {};
    memcpy(rec.mac, mac, 6);
    rec.len = (uint8_t)len;
    memcpy(rec.pack, pack, len);
    portENTER_CRITICAL(&s_wifiRidMutex);
    const uint8_t next = (uint8_t)((s_wifiRidHead + 1u) % 4u);
    if (next != s_wifiRidTail) {
        s_wifiRidQ[s_wifiRidHead] = rec;
        s_wifiRidHead = next;
    }
    portEXIT_CRITICAL(&s_wifiRidMutex);
}
static bool popWifiRemoteId(WifiRemoteIdRecord& rec) {
    bool got = false;
    portENTER_CRITICAL(&s_wifiRidMutex);
    if (s_wifiRidTail != s_wifiRidHead) {
        rec = s_wifiRidQ[s_wifiRidTail];
        s_wifiRidTail = (uint8_t)((s_wifiRidTail + 1u) % 4u);
        got = true;
    }
    portEXIT_CRITICAL(&s_wifiRidMutex);
    return got;
}

// NimBLE delivers scan results on its host task. Known detections are copied
// into DetectionEngine's fixed mailbox and applied by loop(); this mux protects
// only the tiny head/tail/copy operation, never log processing or flash I/O.
static portMUX_TYPE s_bleQMutex = portMUX_INITIALIZER_UNLOCKED;
// Radio callback -> loop-task mailbox for explicitly WATCHed BLE advertising
// data. Fixed storage; no filesystem, I/O, or heap allocations in NimBLE.
struct WatchAdvRecord {
    uint8_t mac[6];
    int8_t rssi;
    uint8_t len;
    uint16_t total;
    uint8_t bytes[64];
};
static WatchAdvRecord s_watchAdv[8] = {};
static uint8_t s_watchAdvHead = 0, s_watchAdvTail = 0;
static uint32_t s_watchAdvDropped = 0;
static portMUX_TYPE s_watchAdvMutex = portMUX_INITIALIZER_UNLOCKED;

static void enqueueWatchAdvert(const uint8_t mac[6],
                               const std::vector<uint8_t>& payload, int8_t rssi) {
    if (!mac || payload.empty()) return;
    WatchAdvRecord rec = {};
    memcpy(rec.mac, mac, 6);
    rec.rssi = rssi;
    rec.total = (uint16_t)(payload.size() > 65535u ? 65535u : payload.size());
    rec.len = (uint8_t)(payload.size() > sizeof rec.bytes ? sizeof rec.bytes : payload.size());
    memcpy(rec.bytes, payload.data(), rec.len);
    portENTER_CRITICAL(&s_watchAdvMutex);
    const uint8_t next = (uint8_t)((s_watchAdvHead + 1u) % 8u);
    if (next != s_watchAdvTail) {
        s_watchAdv[s_watchAdvHead] = rec;
        s_watchAdvHead = next;
    } else __atomic_fetch_add(&s_watchAdvDropped, 1u, __ATOMIC_RELAXED);
    portEXIT_CRITICAL(&s_watchAdvMutex);
}
static bool dequeueWatchAdvert(WatchAdvRecord& out) {
    bool got = false;
    portENTER_CRITICAL(&s_watchAdvMutex);
    if (s_watchAdvTail != s_watchAdvHead) {
        out = s_watchAdv[s_watchAdvTail];
        s_watchAdvTail = (uint8_t)((s_watchAdvTail + 1u) % 8u);
        got = true;
    }
    portEXIT_CRITICAL(&s_watchAdvMutex);
    return got;
}


// -------- manual raw scanner state (see startRawBleScan/startRawWifiScan) --------
// NONE = normal continuous signature-matched scanning (the default).
// Only one of these is ever active at a time -- see stopRawScan().
// REST is the watch's radio duty cycle: WiFi stopped, BLE scanning stopped
// or left running (s_restBle). Detections that do arrive are handled as
// usual, which is what sets it apart from UPDATE.
enum class RawScanMode : uint8_t { NONE, BLE, WIFI, UPDATE, REST };
static bool g_restBle = false;   // REST: is the BLE scan resting too?
static RawScanMode g_rawMode        = RawScanMode::NONE;
static uint32_t    g_rawBleStartMs  = 0;
#if defined(FREENOVE35_N)
static uint32_t s_fnWifiStartMs = 0;
static constexpr uint32_t FN_WIFI_SCAN_TIMEOUT_MS = 12000u;
#endif
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
// GPIO35 GPS firmware revealed raw WiFi and NimBLE competing for RF airtime.
// Pause BLE on its host task before doing an active WiFi survey, with a
// bounded wait and a single retry instead of SCANNING forever on an error.
static volatile bool s_rawWifiBlePaused = false;
static bool          s_rawWifiStarted = false;
static bool          s_rawWifiFinished = false;
static bool          s_rawWifiFailed = false;
static uint8_t       s_rawWifiAttempts = 0;
static uint32_t      s_rawWifiRequestMs = 0, s_rawWifiStartedMs = 0;
static uint32_t      s_bleRecoveryAt = 0;
#endif
// How long a raw BLE sweep stays open before the UI is told it's
// "done" -- a deliberately longer, focused dwell than the continuous
// scan ever gives any one moment, which is the actual "more thorough"
// part; devices keep updating in _rawBle past this point too (nothing
// stops capturing), it's purely a UI cue for when to stop showing
// "SCANNING..." and reveal the list.
static const uint32_t RAW_BLE_SCAN_MS = 8000;

// -------- helpers --------

static void formatMac(char* dst, size_t dstSize, const uint8_t* mac) {
    snprintf(dst, dstSize, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// Allocation-free view of one AD structure inside NimBLE's already-owned
// payload vector. len is data bytes only (the AD type byte is excluded).
// Legacy scan responses are appended to this same vector by NimBLE, so the
// walk naturally sees both the original advert and its scan response.
struct AdvFieldView {
    const uint8_t* data = nullptr;
    uint8_t len = 0;
};

static bool advFieldAt(const std::vector<uint8_t>& payload, uint8_t type,
                       uint8_t wantedIndex, AdvFieldView& out) {
    size_t pos = 0;
    uint8_t seen = 0;
    while (pos < payload.size()) {
        const uint8_t fieldLen = payload[pos];
        if (fieldLen == 0) {
            pos++;
            continue;
        }
        const size_t next = pos + 1u + fieldLen;
        if (next > payload.size()) return false;
        const uint8_t fieldType = payload[pos + 1];
        if (fieldType == type) {
            if (seen == wantedIndex) {
                out.data = &payload[pos + 2];
                out.len = (uint8_t)(fieldLen - 1);
                return true;
            }
            seen++;
        }
        pos = next;
    }
    return false;
}

static void copyAdvName(const std::vector<uint8_t>& payload, char* dst, size_t dstSize) {
    BleAdv::copyLocalName(payload.data(), payload.size(), dst, dstSize);
}

static bool matchKnownServiceUuid16(const std::vector<uint8_t>& payload,
                                    DetectionType& type, const char*& label,
                                    uint16_t* matchedUuid = nullptr) {
    // NimBLE enumerates incomplete 16-bit UUID lists before complete lists.
    // Keep that ordering so Stage 3B changes allocation behavior, not which
    // matching signature wins when a device advertises several services.
    static const uint8_t kUuidFieldTypes[] = {
        BLE_HS_ADV_TYPE_INCOMP_UUIDS16,
        BLE_HS_ADV_TYPE_COMP_UUIDS16,
    };

    for (uint8_t fieldType : kUuidFieldTypes) {
        for (uint8_t fieldIndex = 0;; fieldIndex++) {
            AdvFieldView field;
            if (!advFieldAt(payload, fieldType, fieldIndex, field)) break;
            for (uint8_t off = 0; (uint16_t)off + 1u < field.len; off = (uint8_t)(off + 2)) {
                const uint16_t uuid = (uint16_t)field.data[off] |
                                      ((uint16_t)field.data[off + 1] << 8);
                if (uuid == 0xFEAA || uuid == 0xFFFA) continue;
                const DetectionType matched = lookupUuid(uuid);
                if (matched != DetectionType::UNKNOWN) {
                    type = matched;
                    label = uuidName(uuid);
                    if (matchedUuid) *matchedUuid = uuid;
                    return true;
                }
            }
        }
    }
    // v1.50: trackers commonly announce their assigned 16-bit service
    // UUID inside SERVICE DATA (AD 0x16), not in a UUID list. A bare
    // FEAA Eddystone frame is NEVER a tracker: fmdnFrameType checks it.
    for (uint8_t fieldIndex = 0;; ++fieldIndex) {
        AdvFieldView field;
        if (!advFieldAt(payload, 0x16, fieldIndex, field)) break;
        if (field.len < 2) continue;
        const uint16_t uuid = (uint16_t)field.data[0] |
                              ((uint16_t)field.data[1] << 8);
        if (uuid == 0xFEAA || uuid == 0xFFFA) continue;
        const DetectionType matched = lookupUuid(uuid);
        if (matched == DetectionType::UNKNOWN) continue;
        type = matched;
        label = uuidName(uuid);
        if (matchedUuid) *matchedUuid = uuid;
        return true;
    }
    return false;
}

// scan->start(0, ...) starts an indefinite scan (0 = "forever" per
// NimBLEScan::start()'s own implementation); its completion callback
// never fires for a forever-scan, which is why an early version of this
// file never detected anything. Live detection comes from the scan
// callbacks set with setScanCallbacks(): onDiscovered() for every advert
// as it arrives, onResult() once the library considers a device's data
// complete (at once in a passive scan; after the reply or the reply
// timeout in an active one).
static uint32_t s_advertsDropped = 0;   // adverts refused for want of heap; reported with the flush
// Set on the loop task by scanFlushTick from one heap walk a frame, and read
// here on the host task: the walk itself takes the heap lock and a few
// hundred microseconds, and at 130 adverts a second that is not a thing to
// do per advert on the task that also has to receive them.
static volatile bool s_heapLow = false;
static BootHeap s_bootHeap = { 0, 0, 0, 0 };
BootHeap bootHeap()       { return s_bootHeap; }
uint32_t advertsDropped() { return s_advertsDropped; }

static volatile uint32_t s_advRaw = 0;   // every advert the radio handed over, seatbelt or not
// ...and by kind: 0 ADV_IND (connectable, scannable), 1 DIRECT, 2 SCAN_IND
// (scannable only), 3 NONCONN (neither), 4 anything else. Only kinds 0 and 2
// make an active scanner wait for a reply, so only they can pile its list up.
static volatile uint32_t s_advKind[5] = { 0, 0, 0, 0, 0 };
const volatile uint32_t* advertKinds() { return s_advKind; }
static volatile uint32_t s_wifiRaw = 0;  // every frame the sniffer was handed
// Frames heard on each channel since the hop onto it, and how busy each one
// has been lately: frames a second, times 16, smoothed over visits. See
// hopChannel().
static volatile uint16_t s_chanFrames[14];
static uint16_t          s_chanRate[14];
static uint16_t          s_chanYield[14]; // smoothed new AP BSSID/s
// 32-bit approximate distinct BSSID count per channel dwell (atomic bitset).
// Deliberately reset on each visit; 56 bytes total and no dynamic allocations.
static uint32_t          s_chanSeenBssidBits[14] = {};
#if defined(TWATCH_S3)
// Two 512-bit memories of Bluetooth addresses, by hash: this five minutes
// and the five before. An address in neither is an arrival. A collision
// only ever hides one, and the count is a nudge, not a detection.
static uint8_t           s_seenNow[64], s_seenPrev[64];
static volatile uint32_t s_bleArrivals = 0;
uint32_t bleArrivals() { return s_bleArrivals; }
void bleArrivalsRoll(uint32_t now) {
    static uint32_t at = 0;
    if (now - at < 300000u) return;
    at = now;
    memcpy(s_seenPrev, s_seenNow, sizeof s_seenPrev);
    memset(s_seenNow, 0, sizeof s_seenNow);
}
static void noteBleAddress(const uint8_t* a) {
    uint32_t h = 2166136261u;
    for (uint8_t i = 0; i < 6; i++) h = (h ^ a[i]) * 16777619u;
    const uint16_t ix = (uint16_t)(h & 511u);
    const uint8_t byte = (uint8_t)(ix >> 3), bit = (uint8_t)(1u << (ix & 7));
    if (s_seenNow[byte] & bit) return;
    s_seenNow[byte] |= bit;
    if (!(s_seenPrev[byte] & bit)) s_bleArrivals++;
}
#endif
uint32_t wifiFramesSeen() { return s_wifiRaw; }
uint32_t advertsSeen()    { return s_advRaw; }

// The RADIO console command: what the radios are doing right now, so a boot
// that hears and a boot that does not can be compared side by side. With
// "SCAN" it also runs the driver's own WiFi scan (sniffer paused for it).
char g_bootRadioLine[192] = "";
void radioReport(bool withScan) {
    if (g_bootRadioLine[0]) Serial.printf("[radio] boot: %s\n", g_bootRadioLine);
    Serial.printf("[radio] power saver %s, radio duty %s (set to %s)\n", Settings::powerSaver() ? "ON" : "OFF",
                  Settings::radioDutyName(Settings::radioDuty()), Settings::radioDutyName(Settings::radioDutyRaw()));
    wifi_mode_t mode = WIFI_MODE_NULL;
    const esp_err_t me = esp_wifi_get_mode(&mode);
    bool promisc = false;
    esp_wifi_get_promiscuous(&promisc);
    uint8_t ch = 0; wifi_second_chan_t ch2 = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &ch2);
    int8_t txp = 0;
    esp_wifi_get_max_tx_power(&txp);
    wifi_country_t cc = {};
    esp_wifi_get_country(&cc);
    Serial.printf("[radio] wifi: mode %d (err %d), sniffer %s, channel %u, tx max %d, country %.2s %u-%u, frames %lu\n",
                  (int)mode, (int)me, promisc ? "on" : "off", (unsigned)ch, (int)txp, cc.cc,
                  (unsigned)cc.schan, (unsigned)(cc.schan + cc.nchan - 1), (unsigned long)s_wifiRaw);
    NimBLEScan* sc = NimBLEDevice::getScan();
    const QueuePerfStats qp = g_engine ? g_engine->queuePerf() : QueuePerfStats{};
    Serial.printf("[radio] ble: init %d, scanning %d, adverts %lu, q %u hi %u drop %lu, drain %lu/%lu us, budget %lu, raw mode %d, chip %.1f C, up %lu s\n",
                  (int)NimBLEDevice::isInitialized(), sc ? (int)sc->isScanning() : -1,
                  (unsigned long)s_advRaw, (unsigned)qp.bleDepth, (unsigned)qp.bleHighWater,
                  (unsigned long)qp.bleDropped, (unsigned long)qp.bleDrainAvgUs,
                  (unsigned long)qp.bleDrainMaxUs, (unsigned long)qp.bleBudgetHits,
                  (int)g_rawMode, temperatureRead(), (unsigned long)(millis() / 1000));
    Serial.printf("[radio] ble gate: %s suppressed=%lu rawResults=%u heap=%lu/%lu\n",
                  s_heapLow ? "BLOCKED" : "OPEN",
                  (unsigned long)s_advertsDropped,
                  g_engine ? (unsigned)g_engine->rawBleCount() : 0u,
                  (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    Serial.printf("[radio] wifi queue: q %u hi %u drop %lu, drain %lu/%lu us, budget %lu\n",
                  (unsigned)qp.wifiDepth, (unsigned)qp.wifiHighWater,
                  (unsigned long)qp.wifiDropped, (unsigned long)qp.wifiDrainAvgUs,
                  (unsigned long)qp.wifiDrainMaxUs, (unsigned long)qp.wifiBudgetHits);
    {
        char line[160];
        int n = snprintf(line, sizeof line, "[radio] channel busyness, frames/s:");
        for (uint8_t c = 1; c <= 13; c++) n += snprintf(line + n, sizeof line - n, " %u:%u", (unsigned)c, (unsigned)(s_chanRate[c] / 16));
#if defined(TWATCH_S3)
        snprintf(line + n, sizeof line - n, "; BLE arrivals %lu", (unsigned long)s_bleArrivals);
#endif
        Serial.println(line);
    }
    if (!withScan) return;
    if (g_rawMode != RawScanMode::NONE || WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
        Serial.printf("[radio] driver scan SKIPPED: another scan/update owns radio (raw mode %u, WiFi state %d)\n",
                      (unsigned)g_rawMode, (int)WiFi.scanComplete());
        return;
    }
    // Arduino-ESP32 2.0.14's WIFI_EVENT_SCAN_DONE handler unconditionally
    // calls esp_wifi_scan_get_ap_records(), even for a scan started directly
    // using esp_wifi_scan_start(). That consumes/frees the driver AP table.
    // The old RADIO SCAN therefore printed 'found=5, read=0, err=0':
    // a second get_ap_records() *after* Arduino had already consumed it.
    // Use ONE API owner and read Arduino's retained scan table instead.
    const uint32_t heapBefore = ESP.getFreeHeap();
    const uint32_t blockBefore = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    const esp_err_t promOff = esp_wifi_set_promiscuous(false);
    WiFi.scanDelete();
    const uint32_t t0 = millis();
    // Same passive scan timing as the original RADIO SCAN; show hidden too.
    const int n = WiFi.scanNetworks(false, true, true, 150);
    int retrieved = 0, strongest = -127;
    uint8_t channelCounts[14] = {};
    if (n > 0) {
        for (int i = 0; i < n; ++i) {
            String ssid;
            uint8_t encryption = 0;
            int32_t rssi = -127, channel = 0;
            uint8_t* bssid = nullptr;
            if (!WiFi.getNetworkInfo((uint8_t)i, ssid, encryption, rssi, bssid, channel))
                continue;
            ++retrieved;
            if (rssi > strongest) strongest = (int)rssi;
            if (channel >= 1 && channel <= 13 && channelCounts[channel] < 255)
                ++channelCounts[channel];
        }
    }
    const uint32_t heapAfter = ESP.getFreeHeap();
    const uint32_t blockAfter = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    Serial.printf("[radio] arduino scan: found=%d readable=%d strongest=%d dBm, %lu ms, heap %lu/%lu -> %lu/%lu, promOff=%d\n",
                  n, retrieved, retrieved ? strongest : 0,
                  (unsigned long)(millis() - t0),
                  (unsigned long)heapBefore, (unsigned long)blockBefore,
                  (unsigned long)heapAfter, (unsigned long)blockAfter,
                  (int)promOff);
    if (retrieved) {
        char summary[130];
        int used = snprintf(summary, sizeof(summary), "[radio] AP channels:");
        for (int c = 1; c <= 13 && used < (int)sizeof(summary) - 12; ++c)
            if (channelCounts[c])
                used += snprintf(summary + used, sizeof(summary) - used,
                                 " %d:%u", c, (unsigned)channelCounts[c]);
        Serial.println(summary);
    }
    // Free Arduino's heap-allocated AP array before resuming scanning.
    WiFi.scanDelete();
    const esp_err_t promOn = esp_wifi_set_promiscuous(true);
    const esp_err_t chanRestore = esp_wifi_set_channel(ch ? ch : 1, WIFI_SECOND_CHAN_NONE);
    if (promOn != ESP_OK || chanRestore != ESP_OK)
        Serial.printf("[radio] restore: promErr=%d chanErr=%d\n",
                      (int)promOn, (int)chanRestore);
}
static volatile uint8_t s_windowReq = 0;   // a WINDOW command waiting for the next restart
static bool             s_windowPending = false;
void setScanWindow(uint8_t w) { if (w >= 1 && w <= 100) { s_windowReq = w; s_windowPending = true; } }
static uint8_t s_baseWindow = 75;   // matches the setWindow(75) at init
static bool    s_boosted    = false;
void setScanWindowBase(uint8_t w) {
    if (w < 1 || w > 100 || w == s_baseWindow) return;
    s_baseWindow = w;
    if (!s_boosted) setScanWindow(w);
}
void setScanBoost(bool on) {
    s_boosted = on;
    setScanWindow(on ? 99 : s_baseWindow);
}
// BENCH: INTERVAL N (ms), with the window in the same message; see scanFlushOnHost.
static volatile uint16_t s_intervalReq = 0;
void setScanInterval(uint16_t ms, uint8_t w) {
    if (ms < 20 || ms > 1000 || w < 1 || w > ms) return;
    s_intervalReq = ms; s_windowReq = w; s_windowPending = true;
}
static volatile uint8_t s_scanPin = 0;   // 0 auto, 1 active, 2 passive -- the bench's say
void setScanPin(uint8_t pin) { s_scanPin = pin > 2 ? 0 : pin; }

class BleScanCallbacks : public NimBLEScanCallbacks {
    // First sight of every advert, before any reply. The counts live here
    // and not in onResult: in an active scan a device that never answers
    // is not handed to onResult until the wait times out, and the advert
    // rate the passive switch runs on has to see exactly those devices --
    // they are the ones that fill the list. Measured with the fake flood:
    // counted at onResult, 200 unanswering adverts a second read as a
    // quiet room right up to the crash.
    void onDiscovered(const NimBLEAdvertisedDevice* adv) override {
        s_advRaw++;
#if defined(TWATCH_S3)
        noteBleAddress(adv->getAddress().getBase()->val);
#endif
        const uint8_t t = adv->getAdvType();
        s_advKind[t == BLE_HCI_ADV_TYPE_ADV_IND ? 0 : t == BLE_HCI_ADV_TYPE_ADV_DIRECT_IND_HD ? 1 :
                  t == BLE_HCI_ADV_TYPE_ADV_SCAN_IND ? 2 : t == BLE_HCI_ADV_TYPE_ADV_NONCONN_IND ? 3 : 4]++;
#if SQUACH_MESH
        // Counted here, once per advert, whatever handle() goes on to do
        // with it. The measurement is of what the RADIO heard, not of what
        // the signature tables liked, and not of how many times the library
        // hands the same advert over (see below: up to twice).
        MeshProbe::noteAdvert();
#endif
        // Detection at first sight, for the one case the library holds back:
        // an active scan and a scannable advert. The library waits for that
        // device's reply before calling onResult, and a device that never
        // answers but keeps advertising restarts that wait every time, so it
        // would never be reported at all -- and a scan restart deletes it
        // unreported. Everything else (passive, or an advert nobody asks) is
        // handed to onResult at once and is handled there. When a reply or
        // the reply timeout does come, onResult runs the same handling again
        // with whatever the reply added (a name, a squad message); the log
        // keeps the entry it already has and takes the name from the reply
        // (see postBle).
        if (!scanPassiveNow() && adv->isLegacyAdvertisement() && adv->isScannable()) handle(adv);
    }
    void onResult(const NimBLEAdvertisedDevice* adv) override { handle(adv); }
    void handle(const NimBLEAdvertisedDevice* adv) {
        // The low-heap seatbelt remains even though Stage 3B parses names,
        // manufacturer data and 16-bit service UUIDs directly from NimBLE's
        // existing payload vector. Other callback-side work can still need
        // heap, and dropping one advert is safer than aborting the host task.
        if (s_heapLow) {
            s_advertsDropped++;
            return;
        }
        // NimBLE exposes ble_addr_t::val in controller/native byte order.
        // Keep that representation only for stack-internal mesh handling, then
        // normalize once for every user-facing/stored SquachWatch address.
        const uint8_t* nimbleMac = adv->getAddress().getBase()->val;
        uint8_t mac[6];
        BleAdv::canonicalMacFromNimble(nimbleMac, mac);
        const std::vector<uint8_t>& payload = adv->getPayload();
#if SQUACH_MESH
        // A peer is handled here and RETURNS, so it never reaches the
        // signature tables and can never become a Detection. Getting that
        // wrong would have two SquachWatches alarming at each other -- the
        // exact failure the HACKER bucket was shaped to avoid.
        // Every manufacturer-data block, not just the first. A peer sending a
        // message carries TWO -- its advert's, then its scan response's (see
        // include/meshmsg.h for why the message rides there) -- in that order,
        // which is what lets the name from the first travel with the second.
        // v1.5.23 and earlier only ever read the first, and that is exactly
        // what keeps them seeing a peer that is in the middle of a message.
        {
            bool ours = false;
            for (uint8_t i = 0;; i++) {
                AdvFieldView md;
                if (!advFieldAt(payload, BLE_HS_ADV_TYPE_MFG_DATA, i, md)) break;
                if (Mesh::onManufacturerData(md.data, md.len, nimbleMac, millis())) ours = true;
            }
            // A SquachWatch is not a detection, but it can be a hunt target:
            // the SQUAD screen's HUNT aims the gauge at one. Its advert feeds
            // the watch and hunt slots and then stops here, as before.
            if (ours) {
                if (g_engine) {
                    const int8_t r = (int8_t)adv->getRSSI();
                    g_engine->checkWatchBle(mac, r);
                    g_engine->checkHuntBle(mac, r);
                }
                return;
            }
        }
#endif
        if (!g_engine) return;
        // Checked regardless of raw-scan mode -- a watched/hunted
        // target still fires even if it's not a known signature and
        // even while the raw-scan screen happens to be open. The two
        // are independent slots (see detection.h), so both are always
        // checked -- either, both, or neither can match a given frame.
        int8_t rssi = (int8_t)adv->getRSSI();
        g_engine->checkWatchBle(mac, rssi);
        g_engine->checkHuntBle(mac, rssi);
#if SQUACH_MESH
        // Do not capture an encrypted SquachMesh frame merely because DETECT
        // was disabled (which makes Mesh::onManufacturerData return false).
        // A legacy advertisement can have multiple manufacturer fields.
        bool hasMeshPayload = false;
        for (uint8_t i = 0;; ++i) {
            AdvFieldView md;
            if (!advFieldAt(payload, BLE_HS_ADV_TYPE_MFG_DATA, i, md)) break;
            if (md.len >= 2 && (uint16_t)(md.data[0] | ((uint16_t)md.data[1] << 8)) == SquachMesh::COMPANY_ID &&
                (MeshMsg::isFrame(md.data + 2, md.len - 2) ||
                 (md.len >= 2 + SquachMesh::LEN_INDEXED &&
                  md.data[2] == SquachMesh::MAGIC[0] &&
                  md.data[3] == SquachMesh::MAGIC[1] &&
                  md.data[4] == SquachMesh::MAGIC[2] &&
                  md.data[5] == SquachMesh::MAGIC[3]))) {
                hasMeshPayload = true;
                break;
            }
        }
        if (!hasMeshPayload && g_rawMode != RawScanMode::UPDATE && g_rawMode != RawScanMode::WIFI &&
            g_engine->isWatched(mac, true))
            enqueueWatchAdvert(mac, payload, rssi);
#else
        if (g_rawMode != RawScanMode::UPDATE && g_rawMode != RawScanMode::WIFI && g_engine->isWatched(mac, true))
            enqueueWatchAdvert(mac, payload, rssi);
#endif
        // The radio is dedicated to a WiFi sweep or a firmware update right now.
        if (g_rawMode == RawScanMode::WIFI || g_rawMode == RawScanMode::UPDATE) return;
        if (g_rawMode == RawScanMode::BLE) {
            RawBleResult r;
            memset(&r, 0, sizeof(r));
            memcpy(r.mac, mac, 6);
            r.rssi = adv->getRSSI();
            copyAdvName(payload, r.name, sizeof(r.name));
            // The raw browser is user-facing and runs only for a focused
            // eight-second sweep. If our allocation-free AD walker did not
            // find a name, let NimBLE parse its assembled advert + scan
            // response as a fallback. Keep the returned std::string alive
            // while copying it; never take c_str() from a temporary.
            if (!r.name[0] && adv->haveName()) {
                const std::string name = adv->getName();
                if (!name.empty()) {
                    strncpy(r.name, name.c_str(), sizeof(r.name) - 1);
                    r.name[sizeof(r.name) - 1] = 0;
                }
            }
            g_engine->postRawBle(r);
            return;
        }
        Detection det;
        memset(&det, 0, sizeof(det));
        memcpy(det.mac, mac, 6);
        const uint32_t seenNow = millis();
        detectionRssiInit(det, (int8_t)adv->getRSSI(), seenNow);
        det.channel= 0;
        det.firstSeen = det.lastSeen = seenNow;
        det.hits   = 1;
        det.repeats = 1;
        det.active = true;
        copyAdvName(payload, det.name, sizeof(det.name));
        // The matched row's own label, for the types that cover several
        // devices -- see where the vendor is written, below.
        const char* label = nullptr;
        // Manufacturer data. Read the first raw AD field directly rather
        // than asking NimBLE to copy it into a temporary std::string.
        AdvFieldView mfg;
        if (advFieldAt(payload, BLE_HS_ADV_TYPE_MFG_DATA, 0, mfg) && mfg.len >= 2) {
            const uint16_t mfgId = (uint16_t)mfg.data[0] | ((uint16_t)mfg.data[1] << 8);
            det.type = lookupMfgId(mfgId);
            label    = mfgIdName(mfgId);
            if (det.type != DetectionType::UNKNOWN) {
                det.evidence = EvidenceKind::BLE_MFG;
                det.evidenceCode = mfgId;
            }
            // Apple's company ID alone is every Apple device, so it
            // still has to be confirmed as a tag. That check now
            // runs against the RAW advert rather than this parsed
            // field -- see isAirTagPayload().
            if (det.type == DetectionType::AIRTAG) {
                if (!isAirTagPayload(payload.data(), (uint8_t)payload.size())) {
                    det.type = DetectionType::UNKNOWN;
                    label    = nullptr;
                    det.evidence = EvidenceKind::UNKNOWN;
                    det.evidenceCode = 0;
                    // Apple's company ID is also how an iBeacon announces
                    // itself, so this is where they used to die: not an
                    // AirTag, therefore nothing, therefore dropped. They
                    // are probably the most numerous tracking transmitter
                    // most people walk past in a day.
                    const uint8_t* b = mfg.data;
                    if (isIBeacon(b, mfg.len)) {
                        det.type = DetectionType::IBEACON;
                        det.evidence = EvidenceKind::BLE_IBEACON;
                        det.evidenceCode = 0x004C;
                        // Major and minor are BIG endian here, unlike the
                        // company ID two bytes earlier -- Apple's format
                        // is network order inside the block and Bluetooth
                        // order outside it.
                        const unsigned major = (unsigned)((b[20] << 8) | b[21]);
                        const unsigned minor = (unsigned)((b[22] << 8) | b[23]);
                        // Six hex of the proximity UUID plus major.minor.
                        // The UUID is the DEPLOYMENT -- every beacon a
                        // chain owns shares it -- so two sightings with
                        // the same first half are the same operator in two
                        // places, which is the part worth seeing. Six and
                        // not eight so the unit number cannot be truncated
                        // off the end of a 20-byte field.
                        snprintf(det.name, sizeof(det.name), "%02X%02X%02X %u.%u",
                                 b[4], b[5], b[6], major, minor);
                    } else if (isHomePodSiri(b, mfg.len)) {
                        det.type = DetectionType::LISTENER;
                        label = "HomePod";
                        det.evidence = EvidenceKind::BLE_MFG;
                        det.evidenceCode = 0x004C;
                    }
                }
            }
        }
        // Raw-advert fallback. The block above only runs when NimBLE
        // parsed a manufacturer-data field and put Apple's company ID
        // first; the reference implementation this came from does not
        // depend on either, it just scans the bytes. An advert that
        // carries the Find My structure behind another AD structure, or
        // in a scan response, reaches the detector only through here.
        if (det.type == DetectionType::UNKNOWN &&
            isAirTagPayload(payload.data(), (uint8_t)payload.size())) {
            det.type = DetectionType::AIRTAG;
            det.evidence = EvidenceKind::BLE_FINDMY;
            det.evidenceCode = 0x004C;
        } else if (det.type == DetectionType::AIRTAG) {
            // The Apple company ID is only accepted after the Find My
            // structure check above, so report the stronger evidence.
            det.evidence = EvidenceKind::BLE_FINDMY;
            det.evidenceCode = 0x004C;
        }

        // OpenDroneID Bluetooth Legacy does NOT advertise 0xFFFA in the
        // ordinary UUID-list fields above. ASTM F3411 carries it inside
        // AD type 0x16 (Service Data - 16-bit UUID), followed by app code
        // 0x0D and the Remote ID message. Recognize that transport before
        // the generic UUID-list matcher or compliant drones are invisible.
        if (det.type == DetectionType::UNKNOWN &&
            RemoteId::isBluetoothLegacy(payload.data(), (uint8_t)payload.size())) {
            det.type = DetectionType::DRONE;
            label = "DroneID";
            det.evidence = EvidenceKind::BLE_UUID;
            det.evidenceCode = 0xFFFA;
        }

        // v1.50: Find Hub's 0x40 / 0x41 service-data frame is specific.
        // Bare Eddystone/0xFEAA UUIDs are not Google tracking signatures.
        if (det.type == DetectionType::UNKNOWN &&
            isFmdnPayload(payload.data(), (uint8_t)payload.size())) {
            det.type = DetectionType::GOOGLE_TAG;
            label = "FindHub";
            det.evidence = EvidenceKind::BLE_UUID;
            det.evidenceCode = 0xFEAA;
        }

        if (det.type == DetectionType::UNKNOWN &&
            isAxonBwcPayload(payload.data(), (uint8_t)payload.size())) {
            det.type = DetectionType::AXON;
            label = "Axon-BWC";
            det.evidence = EvidenceKind::BLE_UUID;
            det.evidenceCode = 0;
        }

        // Other service UUIDs. Parse 16-bit UUID-list AD fields directly
        // from the payload, avoiding temporary NimBLEUUID objects in the scan path.
        if (det.type == DetectionType::UNKNOWN) {
            uint16_t matchedUuid = 0;
            if (matchKnownServiceUuid16(payload, det.type, label, &matchedUuid)) {
                det.evidence = EvidenceKind::BLE_UUID;
                det.evidenceCode = matchedUuid;
            }
        }
        // Name fallback
        bool matchedByName = false;
        if (det.type == DetectionType::UNKNOWN && det.name[0]) {
            det.type = lookupBtName(det.name);
            label    = nullptr;          // the name itself identifies it
            matchedByName = (det.type != DetectionType::UNKNOWN);
            if (matchedByName) det.evidence = EvidenceKind::BLE_NAME;
        }
        if (det.type == DetectionType::UNKNOWN) return;
        // BLE matches on service UUIDs, company IDs and device names --
        // none of those tables has a per-row grade, so the type's own
        // grade stands. Only the OUI table needed splitting.
        det.conf = confidenceFor(det.type);
        if (det.type == DetectionType::LISTENER && label && strcmp(label, "HomePod") == 0)
            det.conf = Confidence::HIGH_CONF;
        if (det.type == DetectionType::AIRTAG) {
            uint8_t status = 0;
            const uint8_t frameType = airTagFrame(payload.data(), (uint8_t)payload.size(), &status);
            det.owner = frameType == 0x02 ? OWNER_WITH :
                        frameType == 0x19 ? OWNER_AWAY : OWNER_UNKNOWN;
        }
        if (det.type == DetectionType::GOOGLE_TAG) {
            const uint8_t frameType = fmdnFrameType(payload.data(), (uint8_t)payload.size());
            det.owner = frameType == 0x40 ? OWNER_WITH :
                        frameType == 0x41 ? OWNER_AWAY : OWNER_UNKNOWN;
        }
        // Common Apple proximity payloads can be AirPods or other accessories.
        // Only the narrower Find My subtype retains the type-level grade.
        if (det.type == DetectionType::AIRTAG &&
            !isSeparatedFindMyPayload(payload.data(), (uint8_t)payload.size()))
            det.conf = Confidence::LOW_CONF;
        // ...except HACKER, which is the one type deliberately holding
        // signatures of very different strength. Reaching here on anything
        // but the name means one of the exact ones matched: a service UUID
        // that exists on no other product, or Flipper's own SIG company ID.
        // Arriving on the name alone means somebody's BLE device is called
        // "Flipper", which is a string, not a signature.
        if (det.type == DetectionType::HACKER) {
            det.conf = matchedByName ? Confidence::MED_CONF : Confidence::HIGH_CONF;
        }
        // A Flock/Penguin advertised name is useful, including the firmware-
        // derived battery serial forms, but it is still user-controlled text.
        // Company-ID and other non-name Flock evidence keep their stronger
        // grade; name-only hits stay MED rather than pretending the string is
        // cryptographic identity.
        if (det.type == DetectionType::FLOCK && matchedByName) {
            det.conf = Confidence::MED_CONF;
        }
        // Generic Bluetooth serial modules are not proof of a skimmer.
        if (det.type == DetectionType::SKIMMER && matchedByName)
            det.conf = Confidence::LOW_CONF;
        // A Remote ID advert carries far more than the fact that it exists.
        // Decode it before the entry is posted so the log row can be named
        // after the actual aircraft rather than after a service UUID.
        if (det.type == DetectionType::DRONE) {
            RemoteId::Info rid;
            if (g_engine->mergeRemoteId(mac, adv->getPayload().data(),
                                        (uint8_t)adv->getPayload().size(), &rid) &&
                rid.haveBasic && rid.serial[0]) {
                strncpy(det.name, rid.serial, sizeof(det.name) - 1);
                det.name[sizeof(det.name) - 1] = '\0';
            }
        }
        // Set vendor label based on the matched table entry.
        if (det.type == DetectionType::AIRTAG) {
            det.vendor = "Apple";
        } else if (det.type == DetectionType::DRONE) {
            det.vendor = "DroneID";
        } else if (det.type == DetectionType::META) {
            // Which row matched, because META is four devices: Ray-Ban
            // Meta's own UUID, any Meta radio, Luxottica, Snap Spectacles.
            det.vendor = label ? label : "Meta";
        } else if (det.type == DetectionType::RAVEN) {
            det.vendor = "Raven";
        } else if (det.type == DetectionType::FLOCK) {
            det.vendor = "Flock-BLE";
        } else if (det.type == DetectionType::SAMSUNG_TAG) {
            det.vendor = "Samsung";
        } else if (det.type == DetectionType::GOOGLE_TAG) {
            det.vendor = label ? label : "Google";
        } else if (det.type == DetectionType::LISTENER) {
            det.vendor = label ? label : "Sonos";
        } else if (det.type == DetectionType::TILE) {
            det.vendor = "Tile";
        } else if (det.type == DetectionType::IBEACON) {
            det.vendor = "iBeacon";
        } else if (det.type == DetectionType::HACKER) {
            // Everything that reaches HACKER over BLE is a Flipper: the
            // three service UUIDs, the company ID and the name prefix are
            // all theirs. The Pineapple and the deauther arrive over WiFi
            // and are labelled in processWiFiQ().
            det.vendor = "Flipper";
        } else if (det.type == DetectionType::SKIMMER && label) {
            // The serial-port UUID's row. A skimmer matched on its NAME has
            // no label and stays "BLE": its page is found by the name.
            det.vendor = label;
        } else {
            det.vendor = "BLE";
        }
        g_engine->postBle(det);
    }
};
static BleScanCallbacks g_bleScanCallbacks;

// -------- DetectionEngine --------

void DetectionEngine::saveLifetimeByType() {
    _prefs.putBytes("typetot", _lifetimeByType, sizeof(_lifetimeByType));
}

void DetectionEngine::resetLifetime() {
    _lifetimeTotal  = 0;
    _lifetimeDirty  = false;
    _prefs.putUInt("total", 0);
    for (uint8_t i = 0; i < (uint8_t)DetectionType::COUNT; i++) {
        _typeCounts[i]     = 0;
        _lifetimeByType[i] = 0;
    }
    saveLifetimeByType();
}

bool DetectionEngine::init() {
    if (g_engine) return true;
    g_engine = this;

    // The SD card is mounted LAST, after both radios -- see the end of this
    // function. It used to be first, and on a board with a card in the slot
    // the mount took the heap Bluetooth's controller needs a moment later:
    // NimBLEDevice::init() hit ESP_ERR_NO_MEM inside an ESP_ERROR_CHECK,
    // aborted, and the board rebooted every three seconds, forever. That was
    // "the SD boot loop", filed for months as a display-driver problem
    // because the boards it showed on happened to be the ones with cards in.

    // Lifetime detection count survives reboots — Squachy references it
    // for milestone quips. Live _typeCounts above deliberately don't
    // persist (they decay when a detection goes stale), so this is
    // tracked separately.
    _prefs.begin("squachwatch", false);
    _lifetimeTotal = _prefs.getUInt("total", 0);
    // A short read means the key predates this field or the type list has
    // grown since it was written; take what is there and leave the rest at
    // zero rather than discarding counts someone has spent months earning.
    {
        size_t have = _prefs.getBytesLength("typetot");
        if (have > sizeof(_lifetimeByType)) have = sizeof(_lifetimeByType);
        if (have >= sizeof(uint32_t)) _prefs.getBytes("typetot", _lifetimeByType, have);
    }

    // 2. WiFi promiscuous mode for OUI/SSID detection
    //
    // Each radio start is announced -- and flushed, so the line is out before
    // the step that might brown the board out -- because a brownout leaves no
    // crash dump and the reset reason alone does not say which of the two it
    // was. A board that boot-loops prints the last one it reached.
#if defined(TWATCH_S3)
    // Not on the watch. It has the heap to spare, and tearing the driver down
    // 50 ms after WiFi.mode() started it -- while the radio may still be
    // calibrating -- is the leading suspect for its deaf boots (2026-09-24:
    // deaf through resets, reflashes and a power cut, while the bare stock
    // sketch on the same watch heard 15 networks the same minute).
    static const bool SLIM_WIFI = false;
#else
    static const bool SLIM_WIFI = true;    // A/B on the bench: 45 frames/40 s slim, 20/45 s stock
#endif
#if defined(FREENOVE35_N)
    freenoveBootProgress("Starting Wi-Fi...");
#endif
    Serial.println("[boot] starting WiFi");
    serialFlush();
    Serial.printf("[boot] heap before WiFi: %lu free, %lu largest\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(50);
    // The driver again, on a sniffer's budget. The Arduino core starts WiFi
    // sized for a laptop-style connection: four DMA receive buffers, a
    // cache of transmit buffers, packet aggregation both ways. A board that
    // listens and only ever transmits for an update needs the minimum of
    // each, and the difference is heap nothing else can reach. The core's
    // network interface stays; it is re-attached to the new driver so an
    // update over WiFi still gets an address.
    if (SLIM_WIFI) {
#if defined(FREENOVE35_N)
        freenoveBootProgress("Configuring Wi-Fi memory...");
#endif
        esp_wifi_stop();
        esp_wifi_deinit();
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        cfg.static_rx_buf_num  = 2;    // the DMA landing zone; 2 is the floor
        cfg.dynamic_rx_buf_num = 16;
        cfg.static_tx_buf_num  = 0;
        cfg.dynamic_tx_buf_num = 8;
        cfg.tx_buf_type        = 1;
        cfg.cache_tx_buf_num   = 1;    // cannot be zero with dynamic TX
        cfg.ampdu_rx_enable    = 0;
        cfg.ampdu_tx_enable    = 0;
        cfg.amsdu_tx_enable    = 0;
        cfg.csi_enable         = 0;
        cfg.mgmt_sbuf_num      = 6;    // the floor
        cfg.nvs_enable         = 0;
        const esp_err_t rc = esp_wifi_init(&cfg);
        if (rc == ESP_OK) {
            esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (sta) esp_netif_attach_wifi_station(sta);
            esp_wifi_set_mode(WIFI_MODE_STA);
            esp_wifi_start();
        } else {
            Serial.printf("[boot] slim WiFi init failed (%d), back to the core's\n", (int)rc);
            WiFi.mode(WIFI_OFF);
            WiFi.mode(WIFI_STA);
        }
    }
    Serial.printf("[boot] heap with WiFi started: %lu free, %lu largest\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    esp_wifi_set_promiscuous(true);
    wifi_promiscuous_filter_t filter;
    filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
    esp_wifi_set_promiscuous_filter(&filter);
    esp_wifi_set_promiscuous_rx_cb([](void* buf, wifi_promiscuous_pkt_type_t) {
        s_wifiRaw++;
        if (!g_engine) return;
        const wifi_promiscuous_pkt_t* pkt = (const wifi_promiscuous_pkt_t*)buf;
        {
            const uint8_t ch = pkt->rx_ctrl.channel;
            if (ch >= 1 && ch <= 13 && s_chanFrames[ch] < 0xFFFF) s_chanFrames[ch]++;
        }
        if (pkt->rx_ctrl.sig_len < 24) return;
        // 802.11 frame header: bytes 0..23 contain frame control, duration,
        // addr1 (DA, offset 4), addr2 (SA, offset 10), addr3 (BSSID, offset 16)
        const uint8_t* frame = pkt->payload;
        uint8_t fc0 = frame[0];
        uint8_t type  = (fc0 & 0x0C) >> 2;
        uint8_t subtype = (fc0 & 0xF0) >> 4;
        // Management frame probe request: type=0, subtype=4
        if (type == 0 && subtype == 4) {
            // addr2 (transmitter) is at offset 10. Flock-You's field research
            // found Flock cameras repeatedly sending wildcard probes (empty
            // SSID IE), so carry that frame-level corroboration with the MAC.
            const bool flockWildcard =
                isWifiWildcardProbe(frame, (uint32_t)pkt->rx_ctrl.sig_len);
            g_engine->postWiFi(frame + 10, pkt->rx_ctrl.rssi,
                               pkt->rx_ctrl.channel, nullptr, false, false,
                               false, flockWildcard);
        } else if (type == 0 && subtype == 5) {
            // Probe Response: addr1 is the receiver. A sleeping Flock camera
            // may be silent during our dwell yet still appear here when a
            // nearby AP answers its wildcard probe. This is second-hand
            // evidence, so no wildcard flag is attached; community prefixes
            // therefore remain LOW on this receiver-only path.
            g_engine->postWiFi(frame + 4, pkt->rx_ctrl.rssi,
                               pkt->rx_ctrl.channel);
        } else if (type == 2) {
            // Data frame: addr1 (DA) and addr2 (SA) both interesting
            g_engine->postWiFi(frame + 4,  pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
            g_engine->postWiFi(frame + 10, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
        } else if (type == 0 && subtype == 13 &&
                   RemoteId::isWifiNanAction(frame, (uint16_t)pkt->rx_ctrl.sig_len)) {
            // OpenDroneID Wi-Fi NAN public-action frame. Use addr2 as the
            // aircraft radio identity and route it through the same bounded
            // Wi-Fi queue as beacon-form Remote ID.
            g_engine->postWiFi(frame + 10, pkt->rx_ctrl.rssi,
                               pkt->rx_ctrl.channel, nullptr, false, false, true);
        } else if (type == 0 && subtype == 8) {
            // Beacon: fixed params (timestamp+interval+capability) run
            // 12 bytes after the 24-byte header, then the SSID is the
            // first information element — tag 0x00, 1-byte length,
            // then up to 32 bytes of SSID (unescaped, not
            // null-terminated in the frame itself).
            char ssid[33] = {0};
            uint32_t sigLen = pkt->rx_ctrl.sig_len;
            if (sigLen > 37) {
                const uint8_t* ie = frame + 36;
                if (ie[0] == 0x00) {
                    uint8_t ssidLen = ie[1];
                    if (ssidLen > 32) ssidLen = 32;
                    if (36 + 2 + ssidLen <= sigLen) {
                        memcpy(ssid, ie + 2, ssidLen);
                        ssid[ssidLen] = 0;
                    }
                }
            }
            // Capability info is the last 2 bytes of the 12-byte fixed
            // parameter block following the 24-byte header, so offset
            // 34. Bit 4 (0x10) is Privacy: set means this BSS requires
            // encryption. That one bit is what separates a mesh node
            // from an evil twin -- see noteApBeacon().
            bool enc = (sigLen > 35) && ((frame[34] & 0x10) != 0);
            // A pwnagotchi's beacon is checked before it is treated as an
            // ordinary AP, and posts addr2 rather than the BSSID: this is a
            // device announcing itself to its own kind, not an access point
            // offering a network, and its SSID is throwaway. Its name goes
            // where the SSID would have.
            const uint8_t* ridPack = nullptr;
            uint16_t ridPackLen = 0;
            const bool remoteId = RemoteId::wifiBeaconPack(frame, (uint16_t)sigLen,
                                                              ridPack, ridPackLen);
            if (remoteId) queueWifiRemoteId(frame + 10, ridPack, ridPackLen);
            char pwnName[33];
            if (remoteId) {
                // Use addr2 (the transmitter) as the device identity. In a
                // normal beacon addr2 and BSSID are the same, but Remote ID
                // is about the aircraft radio, not the network abstraction.
                g_engine->postWiFi(frame + 10, pkt->rx_ctrl.rssi,
                                   pkt->rx_ctrl.channel, ssid, enc, false, true);
            } else if (pwnagotchiName(frame, sigLen, pwnName, sizeof(pwnName))) {
                g_engine->postWiFi(frame + 10, pkt->rx_ctrl.rssi,
                                   pkt->rx_ctrl.channel, pwnName, false, true);
            } else {
                g_engine->postWiFi(frame + 16, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel, ssid, enc);
            }
        } else if (type == 0 && (subtype == 12 || subtype == 10)) {
            // Deauthentication and disassociation share addr2 (transmitter -- the attacker, or
            // a spoofed AP address) at the same offset probe requests
            // use above. A single frame here is completely normal
            // WiFi traffic (a phone disconnecting, an AP restarting);
            // postDeauth()/processDeauthQ() is what actually decides
            // whether a BURST of them is happening.
            g_engine->postDeauth(frame + 10, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
        }
    });

    // 3. NimBLE scan — onResult() fires live per-advertisement via
    // g_bleScanCallbacks (see above), not via a scan-complete callback
    // that would never fire on an indefinite (duration 0) scan.
    // A breath between the two radios' start-up bursts, so the supply is not
    // asked for both at once -- see the backlight note in main.cpp's setup().
    delay(150);
    s_bootHeap.wifiFree    = ESP.getFreeHeap();
    s_bootHeap.wifiLargest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    Serial.printf("[boot] heap with WiFi up: %lu free, %lu largest\n",
                  (unsigned long)s_bootHeap.wifiFree, (unsigned long)s_bootHeap.wifiLargest);
#if defined(FREENOVE35_N)
    freenoveBootProgress("Starting Bluetooth...");
#endif
    Serial.println("[boot] starting Bluetooth");
    serialFlush();
    NimBLEDevice::init("");
#if defined(FREENOVE35_N)
    freenoveBootProgress("Starting BLE scan...");
#endif
    NimBLEScan* scan = NimBLEDevice::getScan();
    // Passive to start, whatever the room: the first second of an active
    // scan in a crowded building is what killed a user's board. Active
    // comes once the rate of adverts says the room can afford it -- see
    // scanModeTick() below.
    scan->setActiveScan(false);
    scan->setInterval(100);
    // The Bluetooth scan and the WiFi sniffer share one radio, and the scan
    // window is the share. Measured on the bench 2026-09-15, four minutes each
    // at the same spot: window 99 gave 44 WiFi frames and 2641 adverts, 75 gave
    // 866 frames and 2458 adverts, 50 gave 1851 frames and 1485 adverts. At 99
    // the sniffer was deaf -- one frame a second in a house with a router
    // beaconing ten times a second -- and 75 buys it twenty times that for a
    // dip in adverts inside run-to-run noise. 50 costs half the adverts.
    scan->setWindow(75);
    scan->setDuplicateFilter(false);
    // How long an active scan waits for a device's reply before reporting
    // it as it is and letting its record go. The library's default is the
    // longest advertising interval, 10.24 s, and at 200 unanswering devices
    // a second that is two thousand records -- the college-floor crash, and
    // the fake flood reproduces it in seconds. A reply that is coming
    // arrives inside the same advertising event, well under a millisecond,
    // so 200 ms loses none and bounds the list to a few dozen records.
    scan->setScanResponseTimeout(200);
    // wantDuplicates=true: every sighting of a device reaches the
    // callbacks, not just the first, so lastSeen/RSSI keep updating
    // (postBle()/expireStale() rely on that for the still-active log).
    scan->setScanCallbacks(&g_bleScanCallbacks, true);
    // Without this, NimBLE keeps its OWN permanent record of every
    // distinct BLE address it has ever seen since scan start (a
    // separate, unbounded structure from our own bounded 200-entry
    // _log) -- one new NimBLEAdvertisedDevice heap allocation per
    // never-before-seen address, held forever because this scan runs
    // indefinitely (duration 0) and never fires a scan-complete
    // callback to clear it. Confirmed on real hardware: a commute
    // exposes a steady stream of genuinely distinct devices (phones,
    // headsets, cars, AirTags), and that leak crashed the device after
    // enough of them. maxResults=0 is documented in NimBLEScan.cpp as
    // "none (callbacks only)" — it deletes each device immediately
    // after onResult() returns instead of retaining it, which is
    // exactly this project's usage (everything comes through the
    // per-advertisement callback; the retained-results list and the
    // scan-complete callback below are never read).
    scan->setMaxResults(0);
    scan->start(0, false, false);   // forever; not a restart
    s_bootHeap.bleFree    = ESP.getFreeHeap();
    s_bootHeap.bleLargest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    Serial.printf("[boot] heap with Bluetooth up: %lu free, %lu largest\n",
                  (unsigned long)s_bootHeap.bleFree, (unsigned long)s_bootHeap.bleLargest);

    // 4. BT Classic inquiry for skimmer names (best-effort, every 60 s)
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        // We don't try to *start* the controller here — NimBLE may have
        // taken it over. The v1.0 implementation is BLE-only for skimmers
        // (advertised name match). Documented in docs/DETECTIONS.md.
    }

    // 5. SD card (best-effort), now that the radios have what they need.
#if !defined(FREENOVE35_N) && !defined(FREENOVE_S3)
    _sd.begin();
#if !(defined(CYD) && !defined(CYD32) && !defined(CYD35) && !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R))
    _sd.startMonitor();  // other boards preserve original startup behavior
#else
    // Start the optional monitor only after MeshTalk's crypto self-test has
    // run; the 2.8 boot log shows the SD stack exhausting its last block.
#endif

#else
    // FNK0104N shares LCD/SD resources differently from CYD. Never start
    // the classic SPI SD implementation on an unvalidated QSPI panel bus.
    Serial.println("[freenove35] SDMMC worker starts after Mesh initialization");
#endif
    return true;
}

#if SQUACH_MESH
namespace MeshProbe {

// THE EXPERIMENT IS OVER, and this is what is left of it.
//
// It alternated advertising on and off in thirty-second arms to find out
// whether transmitting costs the scanner anything. Answer, measured on
// hardware over sixty-two arms: 68.7 adverts/sec with advertising off
// against 68.6 with it on at a 1500ms interval. Nothing.
//
// It had to be torn out rather than left running, because it advertised
// WITHOUT ASKING. Only Mesh::tick consulted Settings::meshEnabled(); the
// probe drove the same NimBLE advertising singleton straight past it, so a
// device told not to announce itself announced itself every other arm. On a
// tool whose whole premise is that it does not transmit unless asked, that
// is not a measurement artefact, it is the thing the setting exists to
// prevent.
//
// It also fought Mesh for the same singleton the rest of the time, switching
// advertising off for thirty seconds at a stretch while a peer was trying to
// find us.
//
// What stays is the counter, which costs one increment per advert and
// answers "is the radio actually hearing anything" -- worth having when a
// peer does not turn up and the question is whether the scanner is alive.
static uint32_t s_seen    = 0;
static uint32_t s_windowAt = 0;
static uint16_t s_rate     = 0;   // adverts/sec x10

void noteAdvert() { s_seen++; }

void begin() { s_seen = 0; s_windowAt = 0; s_rate = 0; }

void tick(uint32_t now) {
    if (!s_windowAt) { s_windowAt = now; return; }
    const uint32_t dur = now - s_windowAt;
    if (dur < 5000) return;                       // a five-second window
    s_rate = (uint16_t)((uint64_t)s_seen * 10000ull / dur);
    s_seen = 0;
    s_windowAt = now;
}

bool concluded() { return true; }                 // it did; see above

Stats stats() {
    Stats st{};
    st.offRate = s_rate;                          // the live rate now
    st.onRate  = 0;
    st.deltaPct = 0;
    st.cycles = 0;
    st.advOn  = Mesh::advertising();
    st.advMs  = 1500;
    st.heapFreeKb  = ESP.getFreeHeap() / 1024;
    st.heapBlockKb = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024;
    return st;
}

} // namespace MeshProbe
#endif

#if SQUACH_MESH
#include "meshmsg.h"
#include "meshtalk.h"
#include "mesh_airtime.h"
#include "mesh_tx_policy.h"
#include "mesh_appearance_policy.h"
#include "mesh_primary_transport.h"

// SquachMesh's radio half: our advert, our scan response and our own
// address. Everything that does not touch NimBLE -- who is visiting, the
// decoder, where a message frame goes -- is src/mesh.cpp, so that the
// emulator compiles the same code; sim/meshsim.cpp is its radio half.
namespace Mesh {

static bool            s_advOn      = false;
static uint32_t        s_advAt      = 0;
// Which outgoing message the scan response carries right now; 0 is none.
static uint32_t        s_srGen      = 0;
static bool            s_macSet     = false;
static uint32_t        s_txStarts   = 0;
static uint32_t        s_txFailures = 0;
static uint32_t        s_txLastTry  = 0;
static uint8_t         s_txLastError = 0;
static bool            s_txWasSending = false;

// The old s_advOn flag meant "we requested advertising" and was set even
// when NimBLE failed to start. Never use it to claim that RF is enabled.
bool advertising() {
    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    return adv && adv->isAdvertising();
}
TxStatus txStatus() {
    size_t len = 0; uint32_t gen = 0;
    const bool sending = MeshTalk::sending(millis());
    return { advertising(), sending, s_txStarts, s_txFailures, s_txLastError };
}
static void txFailure(uint8_t code, const char* stage) {
    s_txFailures++;
    s_txLastError = code;
    s_advOn = false;
    // Frequent failures must not themselves become a memory/logging flood.
    if (s_txFailures <= 8 || (s_txFailures % 50) == 0)
        Serial.printf("[mesh-tx] FAILED %s (%u), count=%lu, heap=%lu, largest=%lu\n",
                      stage, (unsigned)code, (unsigned long)s_txFailures,
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

// The payload we last handed the stack, so an unchanged one is never handed
// over twice.
static uint8_t s_lastAdv[SquachMesh::LEN_MAX];
static size_t  s_lastAdvLen = 0;

static void setAdvertising(bool on, uint32_t now) {
    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    if (!adv) return;
    if (!on) {
        if (adv->isAdvertising() && !adv->stop()) txFailure(1, "stop");
        s_advOn = adv->isAdvertising();
        return;
    }

    uint8_t buf[SquachMesh::LEN_MAX];
    const size_t n = buildSelf(buf);

    // Only touch the stack when the advert actually differs.
    //
    // This was every ten seconds unconditionally, and each pass built a
    // std::string and a NimBLEAdvertisementData and pushed them into NimBLE
    // -- roughly 360 allocation cycles an hour, into a heap that a one-hour
    // soak showed dropping from a 17 KB largest free block to 1.4 KB. That
    // is the fragmentation the broadcaster role was disabled to avoid in the
    // first place, arriving by a route this file created.
    //
    // The point of re-advertising was that a changed outfit or name should
    // propagate without a reboot. Comparing gets that for one memcmp and
    // no allocation at all on the pass where nothing changed, which is
    // every pass but the rare one.
    // A frame, presence slot or end-of-message changes the primary payload.
    size_t   outLen = 0;
    uint32_t outGen = 0;
    const uint8_t* out = MeshTalk::outgoing(now, outLen, outGen);
    const bool same = !MeshAppearancePolicy::changed(buf, n, s_lastAdv, s_lastAdvLen) &&
                      outGen == s_srGen;
    if (same && s_advOn) return;

    // Never put both identity and message in one 31-byte legacy ADV.
    // The existing frame (max 27 B) plus manufacturer ID (2 B) and
    // AD header (2 B) fits a PRIMARY non-scannable advertisement.
    const uint8_t* payload = out ? out : buf;
    const size_t payloadLen = out ? outLen : n;
    if ((out && !MeshPrimaryTransport::fitsPrimary(outLen)) ||
        (!out && (n < SquachMesh::LEN_INDEXED || n > SquachMesh::LEN_MAX))) {
        txFailure(6, "primary-size");
        return;
    }
    std::string md;
    md.reserve(payloadLen + 2);
    md.push_back((char)(SquachMesh::COMPANY_ID & 0xFF));
    md.push_back((char)(SquachMesh::COMPANY_ID >> 8));
    md.append((const char*)payload, payloadLen);

    NimBLEAdvertisementData d;
    if (!d.setManufacturerData(md)) {
        txFailure(2, "manufacturer-size");
        return;
    }
    // If the library fails any stage, keep state uncommitted and retry.
    if (adv->isAdvertising() && !adv->stop()) {
        txFailure(1, "stop");
        return;
    }
    // IMPORTANT with NimBLE-Arduino 2.5.1:
    // setDiscoverableMode() adds FLAGS to the stored advertisement, and
    // enableScanResponse() clears its cached-data flag. If either runs
    // after setAdvertisementData(), start() may re-submit 31 bytes PLUS
    // 3 bytes of FLAGS and reject the entire primary message. Configure
    // all modes first; publish the exact complete manufacturer AD *last*.
    adv->enableScanResponse(false);
    if (!adv->setDiscoverableMode(BLE_GAP_DISC_MODE_NON)) {
        txFailure(4, "non-discoverable-mode");
        return;
    }
    // Never connectable. The BLE OTA update server shares this advertiser;
    // its ownership logic above remains the same.
    if (!adv->setConnectableMode(BLE_GAP_CONN_MODE_NON)) {
        txFailure(4, "non-connectable-mode");
        return;
    }
    if (!adv->setAdvertisementData(d)) {
        txFailure(2, "advert-data");
        return;
    }
    // Message frames live in legacy scan responses. Formerly the 1.5s
    // advertising interval was almost as long as each 1.6s frame dwell:
    // every part could miss its only beacon after a stop/restart, leaving
    // the invitee with a code but the inviter without one. Increase the
    // beacon cadence *only while a frame is present*. Idle stays 1.5s.
    // Presence slots during an outgoing message must also use 400ms
    // beacons; the 1.6s slot would otherwise provide only one chance.
    const uint16_t advMs = MeshTalk::sending(now) ? MeshAirtime::MESSAGE_ADVERTISING_MS
                                                  : MeshAirtime::IDLE_ADVERTISING_MS;
    adv->setMinInterval((uint16_t)(advMs * 8 / 5));
    adv->setMaxInterval((uint16_t)(advMs * 8 / 5 + 16));
    if (!adv->start() || !adv->isAdvertising()) {
        txFailure(5, "start");
        return;
    }
    s_txStarts++;
    if (out && !s_txWasSending) {
        Serial.printf("[mesh-tx] controller advertising PRIMARY MESSAGE/INVITE (%u-byte frame), heap=%lu, largest=%lu\n",
                      (unsigned)outLen, (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    s_txWasSending = MeshTalk::sending(now);
    memcpy(s_lastAdv, buf, n);
    s_lastAdvLen = n;
    s_advOn = true;
    s_srGen = outGen;
}

void radioTick(uint32_t now) {
    // Update mode owns the advertiser; see DetectionEngine::startUpdateRadio().
    // Resting radios have nothing to advertise with unless BLE stayed up.
    if (g_rawMode == RawScanMode::UPDATE) return;
    if (g_rawMode == RawScanMode::REST && g_restBle) return;
    // Our own address goes into the nonce of every message we send, so the
    // runtime needs it -- read once, after the stack is up, and copied out of
    // a named NimBLEAddress rather than through a pointer into a temporary.
    if (!s_macSet) {
        const NimBLEAddress a = NimBLEDevice::getAddress();
        MeshTalk::setOwnMac(a.getBase()->val);
        s_macSet = true;
    }

    const bool want = Settings::meshTransmit();
    size_t   ol = 0;
    uint32_t og = 0;
    MeshTalk::outgoing(now, ol, og);
    const bool live = advertising();

    // An outfit, shades or name can change while both SquachWatches are
    // already in range. Previously the radio did not *look* for that change
    // until the 10-second housekeeping pass. The receiver displays the new
    // outfit as soon as its next advert arrives; comparing the compact
    // eight/twenty-byte payload here lets it reach them on the next loop.
    //
    // This is strictly a read: it does not allocate, touch NVS, or stop
    // NimBLE unless the appearance actually differs. Keep the existing
    // periodic check and transmit-consent gate as well.
    bool appearanceChanged = false;
    if (want && live && s_advOn) {
        uint8_t current[SquachMesh::LEN_MAX];
        const size_t n = buildSelf(current);
        appearanceChanged = MeshAppearancePolicy::changed(
            current, n, s_lastAdv, s_lastAdvLen);
    }
    const bool needUpdate = !s_advOn || !live || appearanceChanged ||
                            (now - s_advAt) > 10000 || og != s_srGen;
    // A message can be fully queued while the controller refuses the start;
    // retry with a short backoff, including a single-part message whose
    // outgoing generation would otherwise remain unchanged for 30 seconds.
    if (MeshTxPolicy::attempt(want, needUpdate, now, s_txLastTry)) {
        s_txLastTry = now;
        setAdvertising(true, now);
        s_advAt = now;
    }
    if (!want && live) setAdvertising(false, now);
    if (!want) s_txWasSending = false;
}

void stopAdvertisingForUpdate() { setAdvertising(false, 0); }

} // namespace Mesh
#endif

// ---- the scan-result flush --------------------------------------------------
// The scan is restarted once a minute. Under the old library this was the
// only thing that ever freed a record for a device that never answered a
// scan request; the 200 ms reply timeout set in init() does that now, and
// detection no longer waits on the reply (see onDiscovered). What the
// restart still does: it clears the duplicate cache and any record the
// timeout has not reached, and it is the moment a mode change or a WINDOW
// command takes effect. It costs the adverts of the stop/start gap, and any
// device still inside its 200 ms wait at that moment is dropped from the
// library's list unreported -- which is why first-sight detection matters.
static const uint32_t SCAN_FLUSH_MS = 60000;
// The minute was sized at a workplace where the list grew 480 bytes a
// minute. A user's board in a denser place -- 129 adverts a second, and a
// screen photo of DIAGNOSTICS to prove it -- ate the heap in 28 seconds and
// aborted in the host task before the first flush ever came round. So the
// heap is watched too: a flush also goes out the moment the largest free
// block falls under this, no more than once every few seconds.
static const uint32_t SCAN_FLUSH_MIN_MS   = 4000;
// Measured on the bench: a healthy 2.8" board has 12 KB in a piece with
// Bluetooth up, and a board under real pressure sat at 5 KB and below, so
// the flush bar goes between them. Keep 8 KB for ALL boards now that mesh
// packets are delivered in primary advertisements, including while passive.
static const uint32_t SCAN_FLUSH_BLOCK_B = 8192;
// A breath after the radios come up, no more: the same user's board, with
// fifteen seconds here, was dead at two seconds up.
static const uint32_t SCAN_FLUSH_SETTLE_MS = 1000;
// And when flushing is not enough -- the same user's board, on the first
// fix, flushed six times in 28 seconds, 9 KB each, and sat at 14 KB free
// with a 5 KB largest block between them -- the scan goes PASSIVE for a
// while. A passive scan sends no scan requests, so nothing waits on a
// scan response and the list cannot grow at all. What it costs is the
// scan responses themselves: the names some devices only give when asked.
// Two minutes of that, then active again, and again if it comes to it.
static const uint32_t SCAN_PASSIVE_MS     = 120000;
static const uint8_t  SCAN_PRESSED_LIMIT  = 3;       // pressed flushes inside a minute
// And the rate itself decides, before the heap ever has to: an active scan
// keeps a record for every device it has asked and not yet heard back from,
// and at 184 adverts a second (a college IT floor, measured on a user's
// board) those records ate a 14 KB block in under a second. So the scan is
// passive until the room has been quiet for a while, active while it stays
// quiet, and passive again the moment it gets loud. A passive scan misses
// only what a device says when asked, such as some device names. SquachMesh
// now sends messages in primary advertisements, without scan responses.
static const uint32_t SCAN_ACTIVE_BELOW   = 50;      // adverts/s: quiet enough to ask
// Raised from 90 to 300 on 2.x: with the 200 ms reply timeout an active scan
// costs about 3 KB under a 200-a-second flood (measured, the fake flood plus
// a Flipper), so a busy room keeps its names and squad messages. Passive is
// still the net above this, and heap pressure still forces it regardless.
static const uint32_t SCAN_PASSIVE_ABOVE  = 300;     // adverts/s: too loud to keep asking
// Restore the original 8 KB contiguous-memory bar for ACTIVE scans on
// every board. PASSIVE remains capable of receiving all upgraded SquachMesh
// primary messages, so no reduced mesh-specific memory threshold is needed.
static const uint32_t SCAN_ACTIVE_BLOCK_B = 8192;
static const uint32_t SCAN_MODE_SETTLE_MS = 5000;    // listen this long before the first change
static const uint32_t SCAN_MODE_DWELL_MS  = 30000;   // and this long between changes
static volatile bool  s_wantPassive = true;          // the loop task's decision, read on the host task
static uint32_t       s_advRate     = 0;             // adverts/s over the last second
static uint32_t       s_lastFlush   = 0;
static uint32_t       s_pressedAt[SCAN_PRESSED_LIMIT] = { 0, 0, 0 };
static uint8_t        s_pressedIx   = 0;
static volatile uint32_t s_passiveUntil = 0;        // read on the host task
static bool           s_passiveNow  = true;          // what the host task last set: passive from init()
bool scanPassiveNow() { return s_passiveNow; }
static ScanFlushStats s_flush       = { 0, 0, 0 };   // written on the host task
static uint32_t       s_flushLogged = 0;
static struct ble_npl_event s_flushEv;
static bool           s_flushEvReady = false;

ScanFlushStats scanFlushStats() { return s_flush; }

// Runs on the NimBLE host task.
static void scanFlushOnHost(struct ble_npl_event*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    // Checked again here: a raw scan may have started, or scanning been
    // switched off, between the post and now.
    if ((g_rawMode != RawScanMode::NONE && !(g_rawMode == RawScanMode::REST && !g_restBle)) ||
        !scan) return;
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // Scan ownership is already held by the host task here. Repair an
    // unexpectedly stopped BLE scanner without rebooting or touching mesh.
    if (!scan->isScanning()) {
        scan->setActiveScan(!s_wantPassive);
        s_passiveNow = s_wantPassive;
        scan->start(0, false, true);
        Serial.printf("[scan] BLE scan recovery: running=%u\n", (unsigned)scan->isScanning());
        return;
    }
#else
    if (!scan->isScanning()) return;
#endif
    // Measured across the stop alone -- start() may allocate, and that is not
    // what this number is for.
    const uint32_t before = ESP.getFreeHeap();
    scan->stop();
    const uint32_t after = ESP.getFreeHeap();
    // Active or passive, as the loop task decided; the mode only takes at
    // a start, which is why the decision is carried in here.
    const uint32_t nowMs = millis();
    (void)nowMs;
    if (s_intervalReq) { scan->setInterval(s_intervalReq); s_intervalReq = 0; }
    if (s_windowReq) { scan->setWindow(s_windowReq); s_windowReq = 0; }
    const bool passive = s_wantPassive;
    if (passive != s_passiveNow) { scan->setActiveScan(!passive); s_passiveNow = passive; }
    scan->start(0, false, true);
    const uint32_t freed = (after > before) ? after - before : 0;
    s_flush.lastFreed   = freed;
    s_flush.totalFreed += freed;
    s_flush.count++;
}

// Once a second: the advert rate, and whether the scan should be asking.
// Returns true when the mode changed and the scan wants a restart.
static bool scanModeTick(uint32_t now, uint32_t largest) {
    static uint32_t lastAt = 0, lastRaw = 0, modeSince = 0;
    if (now - lastAt < 1000) return false;
    const uint32_t raw = s_advRaw;
    s_advRate = (raw - lastRaw) * 1000UL / (now - lastAt);
    lastRaw = raw;
    lastAt  = now;
    const bool pressedWindow = s_passiveUntil && (int32_t)(s_passiveUntil - now) > 0;
    bool want = s_wantPassive;
    // Heap pressure first: the bench may pin the scan active to watch it
    // suffer, but a board that is out of room goes passive whatever the pin
    // says, since the pin ships in every build and the abort is real. That
    // is the pressed window (three early flushes in a minute) and the same
    // block bar that gates going active in AUTO.
    if (pressedWindow) want = true;
    else if (s_scanPin == 1) {
        // Pinned active, while there is room: under the bar it goes passive
        // at once, and comes back only after the same dwell AUTO keeps, or
        // a flood that hovers at the bar would restart the scan every second.
        if (largest < SCAN_ACTIVE_BLOCK_B) want = true;
        else if (!s_wantPassive || now - modeSince >= (modeSince ? SCAN_MODE_DWELL_MS : SCAN_MODE_SETTLE_MS)) want = false;
    }
    else if (s_scanPin == 2) want = true;
    else if (!s_wantPassive && s_advRate > SCAN_PASSIVE_ABOVE) want = true;
    else if (s_wantPassive && now - modeSince >= (modeSince ? SCAN_MODE_DWELL_MS : SCAN_MODE_SETTLE_MS) &&
             s_advRate < SCAN_ACTIVE_BELOW && largest >= SCAN_ACTIVE_BLOCK_B) want = false;
    if (want == s_wantPassive) return false;
    s_wantPassive = want;
    modeSince = now;
    Serial.printf("[scan] %s: %lu adverts/s, largest block %lu\n",
                  want ? "passive, the room is loud" : "active, the room is quiet",
                  (unsigned long)s_advRate, (unsigned long)largest);
    return true;
}

uint32_t advertRate() { return s_advRate; }

static void scanFlushTick() {
    // Printed from here rather than the host task, which should never be kept
    // waiting on the UART.
    if (s_flush.count != s_flushLogged) {
        s_flushLogged = s_flush.count;
        Serial.printf("[scan] restart %lu freed %lu B (%lu total), heap %lu, largest %lu, dropped %lu\n",
                      (unsigned long)s_flush.count, (unsigned long)s_flush.lastFreed,
                      (unsigned long)s_flush.totalFreed, (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                      (unsigned long)s_advertsDropped);
    }
    const uint32_t now = millis();
    const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    s_heapLow = largest < 1536;
    bool modeChanged = scanModeTick(now, largest);
    if (s_windowPending) { s_windowPending = false; modeChanged = true; Serial.printf("[scan] window %u from the next restart\n", (unsigned)s_windowReq); }
    // A passive scan holds nothing between flushes, so heap pressure there
    // is somebody else's and a restart would not help.
    const bool pressed = !s_passiveNow && largest < SCAN_FLUSH_BLOCK_B &&
                         now > SCAN_FLUSH_SETTLE_MS &&
                         now - s_lastFlush >= SCAN_FLUSH_MIN_MS;
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    NimBLEScan* scan = NimBLEDevice::getScan();
    const bool bleStopped = g_rawMode == RawScanMode::NONE && scan && !scan->isScanning();
    const bool needsRecovery = bleStopped && now - s_bleRecoveryAt >= 5000u;
    if (!pressed && !modeChanged && !needsRecovery && now - s_lastFlush < SCAN_FLUSH_MS) return;
    if (needsRecovery) {
        s_bleRecoveryAt = now;
        Serial.printf("[scan] BLE stopped unexpectedly, requesting host-task restart (heap %lu, largest %lu)\n",
                      (unsigned long)ESP.getFreeHeap(), (unsigned long)largest);
    }
#else
    if (!pressed && !modeChanged && now - s_lastFlush < SCAN_FLUSH_MS) return;
#endif
    if (pressed) {
        Serial.printf("[scan] heap pressed: largest block %lu, flushing early\n", (unsigned long)largest);
        // Three pressed flushes inside a minute: flushing is losing, go passive.
        s_pressedAt[s_pressedIx] = now;
        s_pressedIx = (uint8_t)((s_pressedIx + 1) % SCAN_PRESSED_LIMIT);
        bool allRecent = true;
        for (uint8_t i = 0; i < SCAN_PRESSED_LIMIT; i++)
            if (!s_pressedAt[i] || now - s_pressedAt[i] > 60000) allRecent = false;
        if (allRecent && !(s_passiveUntil && (int32_t)(s_passiveUntil - now) > 0)) {
            s_passiveUntil = now + SCAN_PASSIVE_MS;
            for (uint8_t i = 0; i < SCAN_PRESSED_LIMIT; i++) s_pressedAt[i] = 0;
            Serial.printf("[scan] passive for %lu s: too many devices for the heap here\n",
                          (unsigned long)(SCAN_PASSIVE_MS / 1000));
        }
    }
    s_lastFlush = now;
#if !(defined(GPS_SUPPORT) && defined(GPS_RX_PIN))
    NimBLEScan* scan = NimBLEDevice::getScan();
#endif
    // Never override an UPDATE/REST/WIFI owner. Normal CYD operation may
    // recover a stopped scan via scanFlushOnHost(), not from this loop task.
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    if (!scan || (!scan->isScanning() && !needsRecovery)) return;
#else
    if (!scan || !scan->isScanning()) return;
#endif
    if (!s_flushEvReady) {
        ble_npl_event_init(&s_flushEv, scanFlushOnHost, nullptr);
        s_flushEvReady = true;
    }
    // A post while the last one is still queued is ignored by NimBLE's port.
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_flushEv);
}

static void rawWifiScanTick();
void DetectionEngine::loop() {
    // Bound radio work per pass so a dense RF burst cannot monopolise one UI
    // frame. When a mailbox is at least half full the allowance expands
    // automatically so the engine catches up quickly without returning to the
    // old unbounded "drain everything before drawing" behaviour.
    const QueuePerfStats q0 = queuePerf();
    const bool blePressed  = q0.bleDepth  >= (BLE_Q_CAP  / 2);
    const bool wifiPressed = q0.wifiDepth >= (WIFI_Q_CAP / 2);
    const uint32_t bleBudgetUs  = blePressed  ? 2200u : 1100u;
    const uint32_t wifiBudgetUs = wifiPressed ? 2200u : 1100u;
    const uint8_t bleMax  = blePressed  ? (BLE_Q_CAP  - 1) : 4;
    const uint8_t wifiMax = wifiPressed ? (WIFI_Q_CAP - 1) : 3;

    // First take ownership of anything NimBLE handed us. This runs before the
    // raw-scan early return so a result queued just before a mode change is not
    // stranded until that scan ends.
#if SQW_TRAIL_ENABLED
    Places::tick(millis());
#endif
    processBleQ(bleBudgetUs, bleMax);
    rawWifiScanTick();
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // Manual BLE mode returns early instead of calling scanFlushTick().
    // Its low-memory flag was therefore stale and could suppress EVERY
    // result even after the heap became usable. Refresh without touching
    // NimBLE's host task or allocating memory inside its callback.
    if (g_rawMode == RawScanMode::BLE) {
        static uint32_t lastRawBleHeapAt = 0;
        const uint32_t now = millis();
        if (now - lastRawBleHeapAt >= 500u) {
            lastRawBleHeapAt = now;
            const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
            const bool low = largest < 1536u;
            if (low != s_heapLow)
                Serial.printf("[raw-ble] memory gate %s largest=%lu B results=%u\n",
                              low ? "BLOCKED" : "OPEN",
                              (unsigned long)largest, (unsigned)_rawBleCount);
            s_heapLow = low;
        }
    }
#endif

    // Resting radios still take the BLE side of the loop when BLE is up;
    // only the WiFi steps below are skipped, since WiFi is stopped.
    if (g_rawMode != RawScanMode::NONE && g_rawMode != RawScanMode::REST) {
        // A raw scan owns the radio right now -- channel hopping here
        // would fight WiFi.scanNetworks()'s own hopping during a WIFI
        // sweep, and the WiFi promiscuous queue is empty anyway (it's
        // disabled for the duration of either raw mode, see
        // startRawBleScan/startRawWifiScan).
        _sd.tick();
        return;
    }
    // After the raw-scan return above, so a raw scan that owns the radio is
    // never restarted out from under it.
    scanFlushTick();
    if (g_rawMode != RawScanMode::REST) {
        hopChannel();
        processWiFiQ(wifiBudgetUs, wifiMax);
        // Drain at most two Wi-Fi Remote ID packs per loop iteration. Preserve
        // the existing BLE decode model and never block the radio task.
        WifiRemoteIdRecord ridRecord;
        for (uint8_t i = 0; i < 2 && popWifiRemoteId(ridRecord); ++i)
            mergeRemoteIdWifiPack(ridRecord.mac, ridRecord.pack, ridRecord.len);
        processDeauthQ();
    }
    expireStale();

    // A flood can be faster than STALE_MS: if forty genuinely new tracker
    // identities arrived in the last minute, trip the same per-type guard
    // without waiting for each row to age out. Only pushLog() feeds this
    // counter, so repeats/reactivations do not inflate it.
    {
        const uint32_t now = millis();
        if (!_spamMinuteAt) _spamMinuteAt = now;
        if ((uint32_t)(now - _spamMinuteAt) >= 60000u) {
            _spamMinuteAt = now;
            for (uint8_t k = 0; k < SpamWatch::TYPES; k++) {
                const uint16_t n = _newBleThisMinute[k];
                _newBleThisMinute[k] = 0;
                if (n && _spam.noteBurst((DetectionType)k, n, now)) {
                    Serial.printf("[spam] %s flood: %u new tracker identities in a minute\n",
                                  detectionTypeName((DetectionType)k), (unsigned)n);
                }
            }
        }
    }

    decayChannelActivity();
    saveLifetime(millis());
    drainBlackBox(millis());
    if (_sdQTail != _sdQHead) {
        // Radio callbacks only enqueue detections. Evidence and ordinary
        // event logging are both handled by this loop-task consumer.
        const Detection& event = _sdQ[_sdQTail];
        _sd.logEvent(event);
        const bool watched = isWatched(event.mac, true) || isWatched(event.mac, false);
        const bool hunted = isHunted(event.mac, true) || isHunted(event.mac, false);
        if (watched || hunted || event.type == DetectionType::EVILTWIN)
            _sd.logTargetEvidence(event, watched, hunted);
        _sdQTail = (uint8_t)((_sdQTail + 1) % SD_Q_CAP);
    }
    // Drain at most one record per loop; the queue drops excess traffic
    // rather than holding NimBLE or consuming unlimited RAM.
    _sd.noteDropped(__atomic_exchange_n(&s_watchAdvDropped, 0u, __ATOMIC_RELAXED));
    WatchAdvRecord watched = {};
    if (dequeueWatchAdvert(watched))
        _sd.logWatchAdvertisement(watched.mac, watched.bytes,
                                  watched.len, watched.total, watched.rssi);
    _sd.tick();
}

void DetectionEngine::decayChannelActivity() {
    uint32_t now = millis();
    for (uint8_t ch = 1; ch <= 13; ch++) {
        if (_channelActivity[ch] > 0 && now - _channelLastMs[ch] > 200) {
            _channelActivity[ch] = (_channelActivity[ch] > 4) ? _channelActivity[ch] - 4 : 0;
            _channelLastMs[ch] = now;
        }
    }
}

void DetectionEngine::hopChannel() {
    // Cycling 1-13 -- without this the promiscuous sniffer stays parked on
    // whatever channel the radio defaulted to and only ever sees traffic on
    // that one channel, missing anything (real hardware included, not just
    // test rigs) transmitting elsewhere in the band.
    //
    // Not an even 300 ms each any more. Most of a building's WiFi sits on
    // two or three channels and the rest are often silent, so the busy ones
    // get more of the sweep and the silent ones a quick look. The sweep
    // still takes about four seconds, so the watch's five-second window
    // still sees every channel; the shortest look still outlasts a router's
    // beacon interval (about 100 ms).
    const uint32_t now = millis();
    // While the user is actively hunting a Wi-Fi target, spend airtime on
    // the observed BSSID's actual channel instead of sweeping 13 others.
    // Resume the normal adaptive sweep if no target packet arrives within
    // two seconds; this also lets us reacquire an AP that changes channel.
    // No retune is attempted during raw scans, REST, or Wi-Fi USE (caller
    // already excludes those modes).
    HuntSignalSnapshot hunt;
    if (huntSignalSnapshot(hunt) && hunt.kind == WatchKind::WIFI &&
        HuntSignal::focusWifi(hunt.channel, hunt.samples, hunt.lastSeenMs, now)) {
        if (_wifiChannel != hunt.channel) {
            _wifiChannel = hunt.channel;
            _lastHopMs = now;
            s_chanFrames[_wifiChannel] = 0;
            esp_wifi_set_channel(_wifiChannel, WIFI_SECOND_CHAN_NONE);
        }
        return;
    }
    if (now - _lastHopMs < _dwellMs) return;
    {
        // How busy the channel being left was: frames a second, times 16.
        // A visit that ran long (the loop was held up, or the radios were
        // resting) says nothing fair, so it is not scored.
        const uint32_t spent = now - _lastHopMs;
        const uint32_t f = s_chanFrames[_wifiChannel];
        s_chanFrames[_wifiChannel] = 0;
        const uint32_t bits = __atomic_exchange_n(
            &s_chanSeenBssidBits[_wifiChannel], 0u, __ATOMIC_RELAXED);
        if (spent <= 2u * _dwellMs + 200u) {
            s_chanYield[_wifiChannel] = updateChannelYieldEma(
                s_chanYield[_wifiChannel],
                (uint16_t)__builtin_popcount(bits), spent);
            uint32_t rate = f * 16000u / (spent ? spent : 1);
            if (rate > 0xFFFFu) rate = 0xFFFFu;
            s_chanRate[_wifiChannel] = (uint16_t)(((uint32_t)s_chanRate[_wifiChannel] * 3u + rate) / 4u);
        }
    }
    _lastHopMs = now;
    _wifiChannel = (_wifiChannel % 13) + 1;
    s_chanFrames[_wifiChannel] = 0;
    // Shares: 4 for a channel at least a quarter as busy as the busiest,
    // 2 for one with anything on it, 1 for a silent one. Split 3.9 s.
    uint16_t top = 0, topYield = 0;
    for (uint8_t c = 1; c <= 13; c++) {
        if (s_chanRate[c] > top) top = s_chanRate[c];
        if (s_chanYield[c] > topYield) topYield = s_chanYield[c];
    }
    uint16_t total = 0, mine = 2;
    for (uint8_t c = 1; c <= 13; c++) {
        const uint16_t r = s_chanRate[c];
        const uint16_t base = !top ? 2 : ((uint32_t)r * 4u >= top ? 4 : (r ? 2 : 1));
        const uint16_t sh = base + (channelYieldBonus(s_chanYield[c], topYield) ? 1u : 0u);
        total += sh;
        if (c == _wifiChannel) mine = sh;
    }
    _dwellMs = (uint16_t)(3900u * mine / total);
    if (_dwellMs < 120) _dwellMs = 120;
    esp_wifi_set_channel(_wifiChannel, WIFI_SECOND_CHAN_NONE);
}

uint8_t DetectionEngine::logIndexHash(const uint8_t* mac, DetectionType type) const {
    uint32_t h = 2166136261u;
    for (uint8_t i = 0; i < 6; i++) h = (h ^ mac[i]) * 16777619u;
    h = (h ^ (uint8_t)type) * 16777619u;
    return (uint8_t)(h & (LOG_INDEX_CAP - 1));
}

int16_t DetectionEngine::findLogSlot(const uint8_t* mac, DetectionType type) const {
    const uint8_t start = logIndexHash(mac, type);
    for (uint8_t probe = 0; probe < LOG_INDEX_CAP; probe++) {
        const uint8_t ix = (uint8_t)((start + probe) & (LOG_INDEX_CAP - 1));
        const uint8_t encoded = _logIndex[ix];
        if (encoded == 0) return -1;
        if (encoded == LOG_INDEX_TOMBSTONE) continue;
        const uint8_t slot = (uint8_t)(encoded - 1);
        if (slot < LOG_CAP && _log[slot].type == type &&
            memcmp(_log[slot].mac, mac, 6) == 0) {
            return slot;
        }
    }
    return -1;
}

void DetectionEngine::rebuildLogIndex() {
    memset(_logIndex, 0, sizeof _logIndex);
    _logIndexTombstones = 0;
    for (uint8_t i = 0; i < _logCount; i++) {
        const uint8_t slot = (uint8_t)((_logHead + LOG_CAP - 1 - i) % LOG_CAP);
        indexLogSlot(slot);
    }
}

void DetectionEngine::indexLogSlot(uint8_t slot) {
    if (slot >= LOG_CAP) return;
    if (_logIndexTombstones >= (LOG_INDEX_CAP / 4)) rebuildLogIndex();

    const Detection& d = _log[slot];
    const uint8_t start = logIndexHash(d.mac, d.type);
    int16_t firstTombstone = -1;
    for (uint8_t probe = 0; probe < LOG_INDEX_CAP; probe++) {
        const uint8_t ix = (uint8_t)((start + probe) & (LOG_INDEX_CAP - 1));
        const uint8_t encoded = _logIndex[ix];
        if (encoded == LOG_INDEX_TOMBSTONE) {
            if (firstTombstone < 0) firstTombstone = ix;
            continue;
        }
        if (encoded == 0) {
            const uint8_t dst = firstTombstone >= 0 ? (uint8_t)firstTombstone : ix;
            if (_logIndex[dst] == LOG_INDEX_TOMBSTONE && _logIndexTombstones) {
                _logIndexTombstones--;
            }
            _logIndex[dst] = (uint8_t)(slot + 1);
            return;
        }

        const uint8_t other = (uint8_t)(encoded - 1);
        if (other == slot ||
            (other < LOG_CAP && _log[other].type == d.type &&
             memcmp(_log[other].mac, d.mac, 6) == 0)) {
            _logIndex[ix] = (uint8_t)(slot + 1);
            return;
        }
    }

    // With 128 buckets for at most 64 live rows this is only reachable if
    // the table is saturated with tombstones. A rebuild re-indexes every
    // valid ring row, including this slot when the ring is full.
    rebuildLogIndex();
    if (findLogSlot(d.mac, d.type) == slot) return;

    // Defensive path for a not-yet-counted slot; normally unreachable.
    const uint8_t retry = logIndexHash(d.mac, d.type);
    for (uint8_t probe = 0; probe < LOG_INDEX_CAP; probe++) {
        const uint8_t ix = (uint8_t)((retry + probe) & (LOG_INDEX_CAP - 1));
        if (_logIndex[ix] == 0) {
            _logIndex[ix] = (uint8_t)(slot + 1);
            return;
        }
    }
}

void DetectionEngine::unindexLogSlot(uint8_t slot) {
    if (slot >= LOG_CAP) return;
    const Detection& d = _log[slot];
    const uint8_t start = logIndexHash(d.mac, d.type);
    for (uint8_t probe = 0; probe < LOG_INDEX_CAP; probe++) {
        const uint8_t ix = (uint8_t)((start + probe) & (LOG_INDEX_CAP - 1));
        const uint8_t encoded = _logIndex[ix];
        if (encoded == 0) return;
        if (encoded == (uint8_t)(slot + 1)) {
            _logIndex[ix] = LOG_INDEX_TOMBSTONE;
            _logIndexTombstones++;
            return;
        }
    }
}

void DetectionEngine::clearLog() {
#if SQW_TRAIL_ENABLED
    TrailHistory::clear();
#endif
    _logCount = 0;
    _logHead  = 0;
    _latest   = nullptr;
    memset(_logIndex, 0, sizeof _logIndex);
    _logIndexTombstones = 0;
    for (uint8_t i = 0; i < (uint8_t)DetectionType::COUNT; i++) {
        _typeCounts[i] = 0;
    }
}

void IRAM_ATTR DetectionEngine::postWiFi(const uint8_t* mac, int8_t rssi, uint8_t channel,
                                         const char* ssid, bool encrypted,
                                         bool pwnagotchi, bool remoteId,
                                         bool flockWildcardProbe) {
    if (!mac) return;
    // Group-addressed (broadcast/multicast) destinations can never be a
    // real device: bit 0 of byte 0 is the I/G bit, and every OUI in
    // kOuiTable is a globally-administered unicast prefix with it
    // clear, so these could only ever fall through lookupOui() as
    // UNKNOWN. Rejected here rather than in processWiFiQ() because the
    // queue only holds 7 entries and is drained once per rendered
    // frame -- a slot spent on ff:ff:ff:ff:ff:ff or 01:00:5e:... is a
    // slot a real beacon can't have.
    //
    // This costs the RF-spectrum background's channel-activity level
    // nothing: the data-frame path that produces these is the same one
    // that also posts addr2 (the transmitter, always unicast) with an
    // identical rssi/channel, so every frame still lands in that
    // running maximum exactly once.
    if (mac[0] & 0x01) return;
    if (ssid && ssid[0] && !pwnagotchi && !remoteId &&
        channel >= 1 && channel <= 13) {
        uint32_t h = 2166136261u;
        for (uint8_t i = 0; i < 6; i++) h = (h ^ mac[i]) * 16777619u;
        // Only capture distinct hash buckets, not packet counts. This is
        // the extra metric from ESP32DualBandWardriver. Atomic: the
        // promiscuous task and loop hop can run on different cores.
        __atomic_fetch_or(&s_chanSeenBssidBits[channel],
                          (uint32_t)1u << (h & 31u), __ATOMIC_RELAXED);
    }
    uint8_t next = (_wifiQHead + 1) % WIFI_Q_CAP;
    if (next == _wifiQTail) { _wifiQDropped++; return; } // queue full, drop
    WiFiQEntry& e = (WiFiQEntry&)_wifiQ[_wifiQHead];
    memcpy((void*)e.mac, mac, 6);
    e.rssi    = rssi;
    e.channel = channel;
    if (ssid && ssid[0]) {
        strncpy((char*)e.ssid, ssid, sizeof(e.ssid) - 1);
        e.ssid[sizeof(e.ssid) - 1] = 0;
    } else {
        e.ssid[0] = 0;
    }
    e.encrypted = encrypted;
    e.pwnagotchi = pwnagotchi;
    e.remoteId = remoteId;
    e.flockWildcardProbe = flockWildcardProbe;
    _wifiQHead = next;
    const uint8_t depth = (uint8_t)((_wifiQHead + WIFI_Q_CAP - _wifiQTail) % WIFI_Q_CAP);
    if (depth > _wifiQHighWater) _wifiQHighWater = depth;
}

void IRAM_ATTR DetectionEngine::postDeauth(const uint8_t* mac, int8_t rssi, uint8_t channel) {
    if (!mac) return;
    uint8_t next = (_deauthQHead + 1) % DEAUTH_Q_CAP;
    if (next == _deauthQTail) return;           // queue full, drop
    DeauthQEntry& e = (DeauthQEntry&)_deauthQ[_deauthQHead];
    memcpy((void*)e.mac, mac, 6);
    e.rssi    = rssi;
    e.channel = channel;
    _deauthQHead = next;
}

void DetectionEngine::processDeauthQ() {
    while (_deauthQTail != _deauthQHead) {
        DeauthQEntry e;
        {
            noInterrupts();
            e = (const DeauthQEntry&)_deauthQ[_deauthQTail];
            _deauthQTail = (_deauthQTail + 1) % DEAUTH_Q_CAP;
            interrupts();
        }

        uint32_t now = millis();
        // Rolling window: resets after a gap longer than the window
        // itself rather than a fixed calendar-aligned interval, so an
        // isolated frame (normal traffic) never counts toward a burst
        // that happened long before or after it.
        if (now - _deauthWinStart > DEAUTH_WINDOW_MS) {
            _deauthWinStart = now;
            _deauthWinCount = 0;
        }
        _deauthWinCount++;

        // Window/cooldown bookkeeping above still runs even while
        // disabled, so re-enabling doesn't instantly fire off a stale
        // accumulated count -- only the actual recording is gated.
        if (_deauthWinCount >= DEAUTH_THRESHOLD &&
            (_deauthLastFireMs == 0 || (uint32_t)(now - _deauthLastFireMs) > DEAUTH_COOLDOWN_MS) &&
            Settings::typeEnabled(DetectionType::DEAUTH)) {
            _deauthLastFireMs = now ? now : 1u; // 0 is the never-fired sentinel
            Detection d;
            memset(&d, 0, sizeof(d));
            memcpy(d.mac, e.mac, 6);
            detectionRssiInit(d, e.rssi, now);
            d.channel = e.channel;
            d.type    = DetectionType::DEAUTH;
            d.conf    = confidenceFor(DetectionType::DEAUTH);
            d.evidence = EvidenceKind::WIFI_DEAUTH;
            d.vendor = "Deauth";
            d.firstSeen = d.lastSeen = now;
            // One qualifying burst is one sighting. Keep raw frame count in
            // hits; repeats must retain the same meaning across radios so a
            // future "alert after N sightings" rule cannot be satisfied by
            // one noisy deauth burst.
            d.repeats = 1;
            // hits doubles as "how many frames triggered this" here,
            // rather than a repeat-sighting count like every other
            // type uses it for -- there's no single persistent device
            // identity behind a flood the way there is for a tracker
            // or camera.
            d.hits   = _deauthWinCount;
            d.active = true;
            // A second flood from the same source is the same attacker, so
            // it lands on the row the first one made -- it used to push a
            // fresh row per burst, and a noisy neighbour filled the LOG with
            // copies of one MAC. It counts and alerts again, like any device
            // that went quiet and came back.
            const int16_t foundSlot = findLogSlot(e.mac, DetectionType::DEAUTH);
            if (foundSlot >= 0) {
                Detection& row = _log[(uint8_t)foundSlot];
                const bool reactivating = !row.active;
                const uint8_t beforeRepeats = reactivating ? 0 : row.repeats;
                if (reactivating) {
                    row.repeats = 1;
                    detectionRssiInit(row, e.rssi, now);
                } else {
                    if (row.repeats < 255) row.repeats++;
                    detectionRssiSample(row, e.rssi, now);
                }
                row.channel   = e.channel;
                row.hits      = _deauthWinCount;
                row.lastSeen  = now;
                row.firstSeen = now;
                row.restored  = 0;
                row.evidence  = EvidenceKind::WIFI_DEAUTH;
                if (reactivating) {
                    row.active = true;
                    _typeCounts[(uint8_t)DetectionType::DEAUTH]++;
                }
                Bingo::note(DetectionType::DEAUTH);
                Dex::note(DetectionType::DEAUTH, e.rssi);
                Regulars::note(e.mac, DetectionType::DEAUTH);
                const uint8_t need = Settings::alertMinRepeats(row.type);
                const bool ruleEvent = need <= 1 ||
                    (beforeRepeats < need && row.repeats >= need);
                if (ruleEvent) {
                    publishAlertOpportunity(&row, now);
                }
                queueBlackBox(row, true);
                return;
            }
            pushLog(d);
        }
    }
}

bool DetectionEngine::mergeRemoteId(const uint8_t* mac, const uint8_t* payload,
                                    uint8_t len, RemoteId::Info* decoded) {
    // BLE host callback: independent MAC+transport record. Wi-Fi decoding
    // also runs on the Arduino loop, so guard both writers with one lock.
    if (!mac || !payload) return false;
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_remoteIdMutex);
    const RemoteId::Tracker::Contact* contact =
        _ridTracker.ingestBle(mac, payload, len, now);
    const bool accepted = contact != nullptr;
    if (contact) {
        _rid = contact->info;  // preserve existing most-recent UI
        memcpy(_ridMac, contact->mac, sizeof(_ridMac));
        // Copy under the same lock: BLE log labels must describe this
        // packet's MAC, even if Wi-Fi updates the latest record next.
        if (decoded) *decoded = contact->info;
    }
    portEXIT_CRITICAL(&s_remoteIdMutex);
    return accepted;
}

void DetectionEngine::mergeRemoteIdWifiPack(const uint8_t* mac, const uint8_t* pack,
                                            uint16_t len) {
    // Radio callback only enqueues; we decode in the regular loop.
    if (!mac || !pack) return;
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_remoteIdMutex);
    const RemoteId::Tracker::Contact* contact =
        _ridTracker.ingestWifiPack(mac, pack, len, now);
    if (contact) {
        _rid = contact->info;
        memcpy(_ridMac, contact->mac, sizeof(_ridMac));
    }
    portEXIT_CRITICAL(&s_remoteIdMutex);
}

uint8_t DetectionEngine::remoteIdTrackCount(uint32_t now) const {
    portENTER_CRITICAL(&s_remoteIdMutex);
    const uint8_t n = _ridTracker.liveCount(now);
    portEXIT_CRITICAL(&s_remoteIdMutex);
    return n;
}

bool DetectionEngine::copyRemoteIdTrack(uint8_t index, uint32_t now,
                                        RemoteId::Tracker::Contact& out) const {
    portENTER_CRITICAL(&s_remoteIdMutex);
    const RemoteId::Tracker::Contact* rec = _ridTracker.contactAt(index, now);
    if (rec) out = *rec;
    portEXIT_CRITICAL(&s_remoteIdMutex);
    return rec != nullptr;
}

void DetectionEngine::postBle(Detection d) {
#if defined(ESP32) || defined(ARDUINO_ARCH_ESP32)
    portENTER_CRITICAL(&s_bleQMutex);
    const uint8_t next = (uint8_t)((_bleQHead + 1) % BLE_Q_CAP);
    if (next != _bleQTail) {
        _bleQ[_bleQHead] = d;
        _bleQHead = next;
        const uint8_t depth = (uint8_t)((_bleQHead + BLE_Q_CAP - _bleQTail) % BLE_Q_CAP);
        if (depth > _bleQHighWater) _bleQHighWater = depth;
    } else {
        // Under an extreme burst, prefer refreshing an already-queued device
        // to losing a distinct one. Only if all pending rows are different is
        // this result dropped; the counter is exposed by RADIO diagnostics.
        bool merged = false;
        for (uint8_t i = _bleQTail; i != _bleQHead; i = (uint8_t)((i + 1) % BLE_Q_CAP)) {
            if (_bleQ[i].type == d.type && memcmp(_bleQ[i].mac, d.mac, 6) == 0) {
                _bleQ[i] = d;
                merged = true;
                break;
            }
        }
        if (!merged) _bleQDropped++;
    }
    portEXIT_CRITICAL(&s_bleQMutex);
#else
    // Native tests/emulator are single-threaded and keep the historical
    // immediate semantics.
    applyBle(d);
#endif
}

void DetectionEngine::processBleQ(uint32_t budgetUs, uint8_t maxItems) {
#if defined(ESP32) || defined(ARDUINO_ARCH_ESP32)
    const uint32_t started = micros();
    uint8_t processed = 0;
    for (;;) {
        if (processed >= maxItems || (processed && (uint32_t)(micros() - started) >= budgetUs)) {
            if (_bleQTail != _bleQHead) _bleBudgetHits++;
            break;
        }
        Detection d;
        bool have = false;
        portENTER_CRITICAL(&s_bleQMutex);
        if (_bleQTail != _bleQHead) {
            d = _bleQ[_bleQTail];
            _bleQTail = (uint8_t)((_bleQTail + 1) % BLE_Q_CAP);
            have = true;
        }
        portEXIT_CRITICAL(&s_bleQMutex);
        if (!have) break;
        applyBle(d);
        processed++;
    }
    const uint32_t spent = micros() - started;
    if (processed) {
        _bleDrainAvgUs = _bleDrainAvgUs ? _bleDrainAvgUs + ((int32_t)spent - (int32_t)_bleDrainAvgUs) / 8 : spent;
        if (spent > _bleDrainMaxUs) _bleDrainMaxUs = spent;
    }
#else
    (void)budgetUs;
    (void)maxItems;
#endif
}

void DetectionEngine::applyBle(Detection d) {
    // Disabled types (Settings > DETECTION FILTER) are dropped here,
    // before the dedupe/merge below -- that merge branch re-activates
    // and re-alerts on an already-logged device without ever reaching
    // pushLog(), so gating pushLog() alone would miss it. An entry
    // already in the log for a type disabled after the fact isn't
    // touched or removed; it just stops updating and ages out through
    // the normal expireStale() path like any other device that goes
    // out of range.
    if (!Settings::typeEnabled(d.type)) return;
    // Try to dedupe / merge with existing log entry by MAC+type.
    const int16_t foundSlot = findLogSlot(d.mac, d.type);
    if (foundSlot >= 0) {
        const uint8_t slot = (uint8_t)foundSlot;
            // Real bug, not a no-op: this used to be
            // `_typeCounts[...] = _typeCounts[...]`, which does
            // nothing. If the device had already gone stale (see
            // expireStale — active=false, counter decremented) and
            // is now seen again, it landed right here on every repeat
            // sighting: hits/rssi/lastSeen updated, but active never
            // flipped back on and the counter never re-incremented —
            // so a device that comes and goes (exactly what an AirTag
            // does) would only ever get counted once, on its very
            // first sighting, and then silently stop being detected
            // for good.
            bool reactivating = !_log[slot].active;
            // The reply to an active scan carries what the advert did not:
            // the name, usually. Under 2.x the entry is made at first sight
            // from the advert alone, so the reply's name lands here, on the
            // entry that already exists.
            if (d.name[0]) memcpy(_log[slot].name, d.name, sizeof _log[slot].name);
            if (d.vendor && !_log[slot].vendor) _log[slot].vendor = d.vendor;
            // hits counts distinct sightings (comes-and-goes, gated by
            // expireStale's active flag), not raw advertisement
            // packets -- a BLE beacon like an AirTag advertises every
            // 1-2s, so incrementing on every packet made this climb
            // into the thousands within an hour of it just sitting
            // nearby instead of meaning anything. rssi/lastSeen still
            // update on every packet regardless, since those drive
            // "is it still actually here" freshness, not the count.
            const uint32_t nowMs = millis();
            const uint8_t beforeRepeats = _log[slot].repeats;
            if (_log[slot].repeats < 255) _log[slot].repeats++;
            detectionRssiSample(_log[slot], d.rssi, nowMs);
#if SQW_TRAIL_ENABLED
            TrailHistory::note(_log[slot].mac,(uint8_t)_log[slot].type,nowMs);
#endif
            _log[slot].lastSeen = nowMs;
            if (_log[slot].evidence == EvidenceKind::UNKNOWN &&
                d.evidence != EvidenceKind::UNKNOWN) {
                _log[slot].evidence = d.evidence;
                _log[slot].evidenceCode = d.evidenceCode;
            }
            Bingo::note(d.type);
            Dex::note(d.type, d.rssi);
            Regulars::note(d.mac, d.type);
            const uint8_t need = Settings::alertMinRepeats(d.type);
            if (!reactivating && beforeRepeats < need && _log[slot].repeats >= need) {
                publishAlertOpportunity(&_log[slot], nowMs);
            }
            if (reactivating) {
                _log[slot].hits++;
                _log[slot].active = true;
                _log[slot].restored = 0;
                _log[slot].firstSeen = nowMs;      // fresh sighting for alert purposes
                _log[slot].repeats = 1;
                detectionRssiInit(_log[slot], d.rssi, nowMs);
                _typeCounts[(uint8_t)d.type]++;
                publishAlertOpportunity(&_log[slot], nowMs);
                queueBlackBox(_log[slot], true);
            }
        return;
    }
    pushLog(d);
}

// Nothing calls this today (the Classic inquiry was never switched on), but
// if something does, it gets the same MAC+type merge as BLE rather than a
// new row per sighting.
void DetectionEngine::postBtClassic(Detection d) {
    postBle(d);
}

void DetectionEngine::postRawBle(RawBleResult r) {
    // Looked up by MAC and updated in place -- this is "everything
    // currently visible", not a chronological log, so a device seen
    // again just refreshes its existing row instead of duplicating it.
    for (uint8_t i = 0; i < _rawBleCount; i++) {
        if (memcmp(_rawBle[i].mac, r.mac, 6) == 0) {
            _rawBle[i].prev = _rawBle[i].rssi;   // for the NEARBY list's closer/further arrow
            _rawBle[i].rssi = r.rssi;
            if (r.name[0]) strncpy(_rawBle[i].name, r.name, sizeof(_rawBle[i].name) - 1);
            return;
        }
    }
    if (_rawBleCount < RAW_BLE_CAP) {
        r.prev = r.rssi;
        _rawBle[_rawBleCount++] = r;
    }
    // else: full -- ignore further new devices until the next
    // startRawBleScan() resets the list. RAW_BLE_CAP entries is plenty
    // for a single focused sweep and keeps this bounded regardless of
    // how many devices happen to be nearby.
}

// Manual BLE browsing needs scan responses: many perfectly ordinary BLE
// devices put their Local Name in the scan response rather than the primary
// advertisement. The normal detector may deliberately run passive in a busy
// room for heap safety, but the manual eight-second BLE sweep is bounded and
// should actively ask for those responses. Stop/restart must happen on the
// NimBLE host task -- doing it from loop() can free a record underneath a
// callback on the other core.
static struct ble_npl_event s_rawBleModeEv;
static bool                 s_rawBleModeEvReady = false;

static void rawBleModeOnHost(struct ble_npl_event*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // The raw WiFi survey temporarily needs the shared 2.4 GHz radio.
    // All NimBLE stop/start operations remain on the host task.
    if (g_rawMode == RawScanMode::WIFI) {
        if (scan && scan->isScanning()) scan->stop();
        s_rawWifiBlePaused = true;
        return;
    }
    if (g_rawMode == RawScanMode::UPDATE ||
        (g_rawMode == RawScanMode::REST && g_restBle)) return;
    if (!scan) return;
    // Also recover a scan that unexpectedly stopped; the old guard
    // returned without ever restarting, leaving BLE deaf until reboot.
    const bool passive = (g_rawMode == RawScanMode::BLE) ? false : s_wantPassive;
    if (scan->isScanning()) {
        if (passive == s_passiveNow) return;
        scan->stop();
    }
    scan->setActiveScan(!passive);
    s_passiveNow = passive;
    const bool started = scan->start(0, false, true);
    if (g_rawMode == RawScanMode::BLE)
        Serial.printf("[raw-ble] host start=%u scanning=%u largest=%lu\n",
                      (unsigned)started, (unsigned)scan->isScanning(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
#else
    if (!scan || !scan->isScanning()) return;
    const bool passive = (g_rawMode == RawScanMode::BLE) ? false : s_wantPassive;
    if (passive == s_passiveNow) return;
    scan->stop();
    scan->setActiveScan(!passive);
    s_passiveNow = passive;
    scan->start(0, false, true);
#endif
}

static void requestRawBleScanMode() {
    if (!s_rawBleModeEvReady) {
        ble_npl_event_init(&s_rawBleModeEv, rawBleModeOnHost, nullptr);
        s_rawBleModeEvReady = true;
    }
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_rawBleModeEv);
}

void DetectionEngine::startRawBleScan() {
    if (g_rawMode == RawScanMode::WIFI) {
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
        if (s_rawWifiStarted && !s_rawWifiFinished) esp_wifi_scan_stop();
        s_rawWifiStarted = s_rawWifiFinished = s_rawWifiFailed = false;
#endif
        WiFi.scanDelete();
    }
    _rawBleCount = 0;
    // The same indefinite NimBLE scanner is reused, but the focused manual
    // sweep temporarily forces ACTIVE scanning so Local Names carried in scan
    // responses are available. The host-task event above performs the safe
    // restart; leaving raw BLE restores the detector's normal scan mode.
    esp_wifi_set_promiscuous(false);
    g_rawMode = RawScanMode::BLE;
    g_rawBleStartMs = millis();
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    s_heapLow = largest < 1536u;
    Serial.printf("[raw-ble] enter heap=%lu/%lu gate=%s\n",
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)largest,
                  s_heapLow ? "BLOCKED" : "OPEN");
#endif
    requestRawBleScanMode();
}

bool DetectionEngine::rawBleScanDone() const {
    return g_rawMode == RawScanMode::BLE && (millis() - g_rawBleStartMs) >= RAW_BLE_SCAN_MS;
}

const RawBleResult* DetectionEngine::rawBleAt(uint8_t idx) const {
    if (idx >= _rawBleCount) return nullptr;
    return &_rawBle[idx];
}

void DetectionEngine::startRawWifiScan() {
    const bool leavingRawBle = (g_rawMode == RawScanMode::BLE);
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    if (g_rawMode == RawScanMode::WIFI && s_rawWifiStarted && !s_rawWifiFinished)
        esp_wifi_scan_stop();
    WiFi.scanDelete();
    s_rawWifiBlePaused = false;
    s_rawWifiStarted = s_rawWifiFinished = s_rawWifiFailed = false;
    s_rawWifiAttempts = 0;
    s_rawWifiRequestMs = millis();
    s_rawWifiStartedMs = 0;
#endif
    _rawWifiCachedCount = 0;
    g_rawMode = RawScanMode::WIFI;
    esp_wifi_set_promiscuous(false);
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // Host-task acknowledgement prevents an active BLE scan from consuming
    // 75% of airtime while WiFi surveys all the available 2.4 GHz channels.
    requestRawBleScanMode();
#else
    if (leavingRawBle) requestRawBleScanMode();
#if defined(FREENOVE35_N)
    // A transient WIFI_SCAN_FAILED can precede the asynchronous completion.
    // Do not expose it as terminal while the scan's completion window is open.
    WiFi.scanDelete();
    s_fnWifiStartMs = millis();
#endif
    WiFi.scanNetworks(true /* async */, true /* hidden */, true /* passive */, 150);
#endif
}

// Called from the regular loop, never from NimBLE callbacks or UI paint.
static void rawWifiScanTick() {
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    if (g_rawMode != RawScanMode::WIFI || s_rawWifiFinished) return;
    const uint32_t now = millis();
    if (!s_rawWifiStarted) {
        // A dead BLE host must not prevent the WiFi survey indefinitely.
        if (!s_rawWifiBlePaused && now - s_rawWifiRequestMs < 1500u) return;
        if (s_rawWifiAttempts && now - s_rawWifiRequestMs < 350u) return;
        if (!s_rawWifiBlePaused)
            Serial.println("[raw-wifi] BLE pause unacknowledged after 1500 ms");
        // Active directed probes discover ordinary broadcasting APs. Include
        // hidden networks, use a longer bounded channel dwell than the old
        // default, and do not change the ongoing promiscuous detector profile.
        const uint32_t beforeHeap = ESP.getFreeHeap();
        const uint32_t beforeBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        wifi_country_t cc = {};
        esp_wifi_get_country(&cc);
        const int rc = WiFi.scanNetworks(true, true, true, 180);
        Serial.printf("[raw-wifi] start rc=%d heap=%lu/%lu country=%.2s ch=%u-%u\n",
                      rc, (unsigned long)beforeHeap, (unsigned long)beforeBlock,
                      cc.cc, (unsigned)cc.schan, (unsigned)(cc.schan + cc.nchan - 1));
        ++s_rawWifiAttempts;
        s_rawWifiStartedMs = now;
        if (rc == -2) {
            Serial.printf("[raw-wifi] start failed (try %u)\n", (unsigned)s_rawWifiAttempts);
            WiFi.scanDelete();
            if (s_rawWifiAttempts >= 2) { s_rawWifiFailed = s_rawWifiFinished = true; }
            else s_rawWifiRequestMs = now;
            return;
        }
        s_rawWifiStarted = true;
        Serial.printf("[raw-wifi] scan started (try %u, BLE paused %u)\n",
                      (unsigned)s_rawWifiAttempts, (unsigned)s_rawWifiBlePaused);
    }
    const int result = WiFi.scanComplete();
    if (result >= 0) {
        s_rawWifiFinished = true;
        Serial.printf("[raw-wifi] scan complete: %d networks in %lu ms, heap=%lu/%lu\n",
                      result, (unsigned long)(now - s_rawWifiStartedMs),
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        // AP identity is deliberately NOT logged. Channel distribution
        // shows if a 3.2 board is actually sweeping all 2.4 GHz channels.
        uint8_t chCounts[14] = {};
        int8_t strongest = -127;
        for (int i = 0; i < result; ++i) {
            const int ch = WiFi.channel(i);
            if (ch >= 1 && ch <= 13 && chCounts[ch] != 255) ++chCounts[ch];
            const int8_t rssi = (int8_t)WiFi.RSSI(i);
            if (rssi > strongest) strongest = rssi;
        }
        char summary[130];
        int n = snprintf(summary, sizeof(summary), "[raw-wifi] channels:");
        for (int ch = 1; ch <= 13 && n < (int)sizeof(summary)-12; ++ch)
            if (chCounts[ch]) n += snprintf(summary+n, sizeof(summary)-n,
                                            " %d:%u", ch, (unsigned)chCounts[ch]);
        Serial.printf("%s; strongest=%d dBm\n", summary,
                      result ? (int)strongest : 0);
    } else if (result == -2 || now - s_rawWifiStartedMs >= 12000u) {
        Serial.printf("[raw-wifi] scan %s (try %u, elapsed %lu ms)\n",
                      result == -2 ? "failed" : "timed out",
                      (unsigned)s_rawWifiAttempts,
                      (unsigned long)(now - s_rawWifiStartedMs));
        if (result == -1) esp_wifi_scan_stop();
        WiFi.scanDelete();
        s_rawWifiStarted = false;
        if (s_rawWifiAttempts >= 2) s_rawWifiFailed = s_rawWifiFinished = true;
        else s_rawWifiRequestMs = now;
    }
#endif
}

bool DetectionEngine::rawWifiScanDone() const {
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    return g_rawMode == RawScanMode::WIFI && s_rawWifiFinished && !s_rawWifiFailed &&
           WiFi.scanComplete() >= 0;
#else
    return g_rawMode == RawScanMode::WIFI && WiFi.scanComplete() >= 0;
#endif
}
bool DetectionEngine::rawWifiScanFailed() const {
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    return g_rawMode == RawScanMode::WIFI && s_rawWifiFailed;
#else
#if defined(FREENOVE35_N)
    if (g_rawMode != RawScanMode::WIFI) return false;
    const int result = WiFi.scanComplete();
    // Success always takes precedence; do not flash a failure during startup.
    return result < 0 && (uint32_t)(millis() - s_fnWifiStartMs) >= FN_WIFI_SCAN_TIMEOUT_MS;
#else
    return g_rawMode == RawScanMode::WIFI && WiFi.scanComplete() == -2;
#endif
#endif
}

uint8_t DetectionEngine::rawWifiCount() const {
    if (rawWifiScanDone()) {
        const int n = WiFi.scanComplete();
        return n > 0 ? (uint8_t)((n > RAW_WIFI_CAP) ? RAW_WIFI_CAP : n) : 0;
    }
    return _rawWifiCachedCount;
}

const char* DetectionEngine::rawWifiSsid(uint8_t idx) const {
    // WiFi.SSID() returns a temporary String -- copy into a static
    // buffer rather than returning a pointer into it (same pattern as
    // macFmt() below). Once the active scan is released, serve the
    // preserved snapshot instead.
    static char buf[33];
    buf[0] = 0;
    if (rawWifiScanDone()) {
        if (idx < rawWifiCount()) {
            String s = WiFi.SSID(idx);
            strncpy(buf, s.c_str(), sizeof(buf) - 1);
            buf[sizeof(buf) - 1] = 0;
            if (buf[0] == 0) strncpy(buf, "(hidden)", sizeof(buf) - 1);
        }
    } else if (idx < _rawWifiCachedCount) {
        strncpy(buf, _rawWifi[idx].ssid, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
    }
    return buf;
}

int8_t DetectionEngine::rawWifiRssi(uint8_t idx) const {
    if (rawWifiScanDone())
        return idx < rawWifiCount() ? (int8_t)WiFi.RSSI(idx) : 0;
    return idx < _rawWifiCachedCount ? _rawWifi[idx].rssi : 0;
}

uint8_t DetectionEngine::rawWifiChannel(uint8_t idx) const {
    if (rawWifiScanDone())
        return idx < rawWifiCount() ? (uint8_t)WiFi.channel(idx) : 0;
    return idx < _rawWifiCachedCount ? _rawWifi[idx].channel : 0;
}

bool DetectionEngine::rawWifiOpen(uint8_t idx) const {
    if (rawWifiScanDone())
        return idx < rawWifiCount() && WiFi.encryptionType(idx) == WIFI_AUTH_OPEN;
    return idx < _rawWifiCachedCount && _rawWifi[idx].open;
}

const uint8_t* DetectionEngine::rawWifiBssid(uint8_t idx) const {
    if (rawWifiScanDone())
        return idx < rawWifiCount() ? WiFi.BSSID(idx) : nullptr;
    return idx < _rawWifiCachedCount ? _rawWifi[idx].bssid : nullptr;
}

void DetectionEngine::stopRawScan() {
    const bool leavingRawBle = (g_rawMode == RawScanMode::BLE);
    const bool leavingRawWifi = (g_rawMode == RawScanMode::WIFI);
    if (g_rawMode == RawScanMode::WIFI) {
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
        if (s_rawWifiStarted && !s_rawWifiFinished) esp_wifi_scan_stop();
#endif
        // A TRACK THIS TARGET action can temporarily leave this screen.
        // Copy the completed scan before freeing Arduino-WiFi's table so BACK
        // can restore the exact rows without another RF sweep.
        const int n = WiFi.scanComplete();
        if (n >= 0) {
            const uint8_t keep = (uint8_t)((n > RAW_WIFI_CAP) ? RAW_WIFI_CAP : n);
            _rawWifiCachedCount = keep;
            for (uint8_t i = 0; i < keep; ++i) {
                RawWifiResult& r = _rawWifi[i];
                const uint8_t* bssid = WiFi.BSSID(i);
                if (bssid) memcpy(r.bssid, bssid, sizeof r.bssid);
                else       memset(r.bssid, 0, sizeof r.bssid);
                r.rssi = (int8_t)WiFi.RSSI(i);
                r.channel = (uint8_t)WiFi.channel(i);
                r.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
                String s = WiFi.SSID(i);
                strncpy(r.ssid, s.c_str(), sizeof(r.ssid) - 1);
                r.ssid[sizeof(r.ssid) - 1] = 0;
                if (!r.ssid[0]) strncpy(r.ssid, "(hidden)", sizeof(r.ssid) - 1);
            }
        }
        WiFi.scanDelete();
    }
    g_rawMode = RawScanMode::NONE;
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    s_rawWifiStarted = s_rawWifiFinished = s_rawWifiFailed = false;
    // Return the host-owned BLE scanner to its normal mode after WiFi has
    // finished, even if the previous scan had already stopped unexpectedly.
    if (leavingRawBle || leavingRawWifi) requestRawBleScanMode();
#else
    if (leavingRawBle) requestRawBleScanMode();
#endif
    const esp_err_t rc = esp_wifi_set_promiscuous(true);
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    if (rc != ESP_OK) Serial.printf("[raw-wifi] promiscuous restore failed (%d)\n", (int)rc);
#else
    (void)rc;
#endif
}

// ---- Bluetooth update mode --------------------------------------------------
// The scan stops and starts ON THE HOST TASK, for the reason spelled out above
// scanFlushOnHost(): the host hands its records to the scan callbacks on the
// other core, and a stop() from the loop task once freed one mid-callback.
static struct ble_npl_event s_updStopEv;
static struct ble_npl_event s_updStartEv;
static bool                 s_updEvReady = false;

static void updScanStopOnHost(struct ble_npl_event*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    if (scan && scan->isScanning()) scan->stop();
}

static void updScanStartOnHost(struct ble_npl_event*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    if (g_rawMode == RawScanMode::NONE && scan && !scan->isScanning()) scan->start(0, false, false);
}

void DetectionEngine::startUpdateRadio() {
    if (!s_updEvReady) {
        ble_npl_event_init(&s_updStopEv,  updScanStopOnHost,  nullptr);
        ble_npl_event_init(&s_updStartEv, updScanStartOnHost, nullptr);
        s_updEvReady = true;
    }
    if (g_rawMode == RawScanMode::WIFI) WiFi.scanDelete();
    g_rawMode = RawScanMode::UPDATE;
    esp_wifi_set_promiscuous(false);
#if SQUACH_MESH
    Mesh::stopAdvertisingForUpdate();
#endif
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_updStopEv);
}

void DetectionEngine::stopUpdateRadio() {
    if (g_rawMode != RawScanMode::UPDATE) return;
    g_rawMode = RawScanMode::NONE;
    esp_wifi_set_promiscuous(true);
    if (s_updEvReady) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_updStartEv);
}

// The watch's radio duty cycle. WiFi is stopped outright -- a started WiFi
// radio draws most of its power just sitting there, and taking it out of
// promiscuous mode alone saves almost nothing. BLE scanning stops too when
// asked, or keeps going in the BLE-always mode, where trackers walking past
// are the catches that cannot wait. Only from NONE: a raw scan or an update
// owns the radio, and the cycle waits its turn.
bool DetectionEngine::restRadios(bool bleToo) {
    if (g_rawMode != RawScanMode::NONE) return false;
    if (!s_updEvReady) {
        ble_npl_event_init(&s_updStopEv,  updScanStopOnHost,  nullptr);
        ble_npl_event_init(&s_updStartEv, updScanStartOnHost, nullptr);
        s_updEvReady = true;
    }
    g_rawMode = RawScanMode::REST;
    g_restBle = bleToo;
    esp_wifi_set_promiscuous(false);
    esp_wifi_stop();
    if (bleToo) {
#if SQUACH_MESH
        Mesh::stopAdvertisingForUpdate();
#endif
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_updStopEv);
    }
    return true;
}

void DetectionEngine::wakeRadios() {
    if (g_rawMode != RawScanMode::REST) return;
    g_rawMode = RawScanMode::NONE;
    esp_wifi_start();
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(_wifiChannel, WIFI_SECOND_CHAN_NONE);
    _lastHopMs = millis();                       // the visit starts now, not before the rest
    s_chanFrames[_wifiChannel] = 0;
    if (g_restBle && s_updEvReady) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_updStartEv);
    g_restBle = false;
}

bool DetectionEngine::radiosResting() { return g_rawMode == RawScanMode::REST; }

int8_t DetectionEngine::findWatchTarget(const uint8_t* mac, WatchKind kind) const {
    if (!mac || kind == WatchKind::NONE) return -1;
    for (uint8_t i = 0; i < _watchTargetCount; i++) {
        if (_watchTargets[i].kind == kind && memcmp(_watchTargets[i].mac, mac, 6) == 0)
            return (int8_t)i;
    }
    return -1;
}

int8_t DetectionEngine::watchEntryRssiAt(const WatchEntry& e, uint8_t idx) const {
    if (idx >= e.rssiCount) return 0;
    const uint8_t start = (e.rssiCount < WATCH_RSSI_CAP) ? 0 : e.rssiHead;
    return e.rssiHist[(uint8_t)((start + idx) % WATCH_RSSI_CAP)];
}

DetectionEngine::WatchToggle DetectionEngine::toggleWatch(const uint8_t* mac,
                                                           const char* label,
                                                           WatchKind kind) {
    const int8_t found = findWatchTarget(mac, kind);
    if (found >= 0) {
        const bool wasActive = (_watchKind == kind && memcmp(_watchMac, mac, 6) == 0);
        for (uint8_t i = (uint8_t)found; i + 1 < _watchTargetCount; i++)
            _watchTargets[i] = _watchTargets[i + 1];
        if (_watchTargetCount) {
            _watchTargetCount--;
            _watchTargets[_watchTargetCount] = WatchEntry();
        }
        if (wasActive) deactivateWatch();
        return WatchToggle::REMOVED;
    }

    if (_watchTargetCount >= WATCH_TARGET_CAP) return WatchToggle::FULL;
    WatchEntry& e = _watchTargets[_watchTargetCount++];
    e = WatchEntry();
    e.kind = kind;
    memcpy(e.mac, mac, 6);
    const char* fallback = (kind == WatchKind::BLE) ? "Unnamed device" : "(hidden)";
    strncpy(e.label, (label && label[0]) ? label : fallback, sizeof(e.label) - 1);
    e.label[sizeof(e.label) - 1] = 0;
    return WatchToggle::ADDED;
}

DetectionEngine::WatchToggle DetectionEngine::toggleWatchBle(const uint8_t* mac, const char* name) {
    return toggleWatch(mac, name, WatchKind::BLE);
}

DetectionEngine::WatchToggle DetectionEngine::toggleWatchWifi(const uint8_t* bssid, const char* ssid) {
    return toggleWatch(bssid, ssid, WatchKind::WIFI);
}

bool DetectionEngine::isWatched(const uint8_t* mac, bool ble) const {
    return findWatchTarget(mac, ble ? WatchKind::BLE : WatchKind::WIFI) >= 0;
}

bool DetectionEngine::watchTargetInfo(uint8_t idx, WatchTargetInfo& out) const {
    if (idx >= _watchTargetCount) return false;
    const WatchEntry& e = _watchTargets[idx];
    out = WatchTargetInfo();
    out.kind = e.kind;
    memcpy(out.mac, e.mac, 6);
    strncpy(out.label, e.label, sizeof(out.label) - 1);
    out.label[sizeof(out.label) - 1] = 0;
    out.samples = e.rssiCount;
    out.lastSeenMs = e.lastSeenMs;
    out.seen = e.rssiCount > 0;
    out.needsAcknowledgement = e.unacknowledged;
    if (e.rssiCount) {
        out.rssi = watchEntryRssiAt(e, (uint8_t)(e.rssiCount - 1));
        out.previousRssi = e.rssiCount >= 2
            ? watchEntryRssiAt(e, (uint8_t)(e.rssiCount - 2))
            : out.rssi;
        out.trend = classifyRssiTrend((int)watchEntryRssiAt(e, 0),
                                     (int)out.rssi, e.rssiCount);
    }
    return true;
}

bool DetectionEngine::activateWatchTarget(uint8_t idx) {
    if (idx >= _watchTargetCount) return false;
    const WatchEntry& e = _watchTargets[idx];
    _watchKind = e.kind;
    memcpy(_watchMac, e.mac, 6);
    strncpy(_watchLabel, e.label, sizeof(_watchLabel) - 1);
    _watchLabel[sizeof(_watchLabel) - 1] = 0;
    return true;
}

void DetectionEngine::deactivateWatch() {
    _watchKind = WatchKind::NONE;
    memset(_watchMac, 0, sizeof _watchMac);
    _watchLabel[0] = 0;
}

void DetectionEngine::acknowledgeWatch() {
    const int8_t idx = findWatchTarget(_watchMac, _watchKind);
    if (idx >= 0) {
        _watchTargets[(uint8_t)idx].unacknowledged = false;
        _watchTargets[(uint8_t)idx].pending = false;
    }
    deactivateWatch();
}

uint8_t DetectionEngine::watchUnacknowledgedCount() const {
    uint8_t count = 0;
    for (uint8_t i = 0; i < _watchTargetCount; i++) {
        const WatchEntry& e = _watchTargets[i];
        if (e.unacknowledged && (!IgnoreList::snoozed(e.mac) || IgnoreList::alwaysAlert(e.mac)))
            count++;
    }
    return count;
}

void DetectionEngine::clearWatch() {
    if (_watchKind == WatchKind::NONE) return;
    const int8_t found = findWatchTarget(_watchMac, _watchKind);
    if (found >= 0) {
        for (uint8_t i = (uint8_t)found; i + 1 < _watchTargetCount; i++)
            _watchTargets[i] = _watchTargets[i + 1];
        _watchTargetCount--;
        _watchTargets[_watchTargetCount] = WatchEntry();
    }
    deactivateWatch();
}

void DetectionEngine::clearWatches() {
    for (uint8_t i = 0; i < WATCH_TARGET_CAP; i++) _watchTargets[i] = WatchEntry();
    _watchTargetCount = 0;
    deactivateWatch();
}

void DetectionEngine::watchBle(const uint8_t* mac, const char* name) {
    int8_t idx = findWatchTarget(mac, WatchKind::BLE);
    if (idx < 0) {
        if (toggleWatch(mac, name, WatchKind::BLE) != WatchToggle::ADDED) return;
        idx = findWatchTarget(mac, WatchKind::BLE);
    }
    if (idx >= 0) activateWatchTarget((uint8_t)idx);
}

void DetectionEngine::watchWifi(const uint8_t* bssid, const char* ssid) {
    int8_t idx = findWatchTarget(bssid, WatchKind::WIFI);
    if (idx < 0) {
        if (toggleWatch(bssid, ssid, WatchKind::WIFI) != WatchToggle::ADDED) return;
        idx = findWatchTarget(bssid, WatchKind::WIFI);
    }
    if (idx >= 0) activateWatchTarget((uint8_t)idx);
}

void DetectionEngine::noteWatchRssi(WatchEntry& e, int8_t rssi) {
    const uint32_t now = millis();
    e.lastSeenMs = now;
    if (e.rssiCount && now - e.rssiLastMs < WATCH_RSSI_SAMPLE_MS) return;
    e.rssiLastMs = now;
    e.rssiHist[e.rssiHead] = rssi;
    e.rssiHead = (uint8_t)((e.rssiHead + 1) % WATCH_RSSI_CAP);
    if (e.rssiCount < WATCH_RSSI_CAP) e.rssiCount++;
}

void DetectionEngine::checkWatchBle(const uint8_t* mac, int8_t rssi) {
    const uint32_t now = millis();
    for (uint8_t i = 0; i < _watchTargetCount; i++) {
        WatchEntry& e = _watchTargets[i];
        if (e.kind != WatchKind::BLE || memcmp(e.mac, mac, 6) != 0) continue;
        noteWatchRssi(e, rssi);
        if (e.lastHitMs && now - e.lastHitMs < WATCH_COOLDOWN_MS) return;
        e.lastHitMs = now;
        // A minimized but unacknowledged hit already has a visible WATCH
        // pill notice. Avoid repeatedly reopening its card every cooldown.
        if (!e.unacknowledged) e.pending = true;
        return;
    }
}

void DetectionEngine::checkWatchWifi(const uint8_t* mac, int8_t rssi) {
    const uint32_t now = millis();
    for (uint8_t i = 0; i < _watchTargetCount; i++) {
        WatchEntry& e = _watchTargets[i];
        if (e.kind != WatchKind::WIFI || memcmp(e.mac, mac, 6) != 0) continue;
        noteWatchRssi(e, rssi);
        if (e.lastHitMs && now - e.lastHitMs < WATCH_COOLDOWN_MS) return;
        e.lastHitMs = now;
        if (!e.unacknowledged) e.pending = true;
        return;
    }
}

bool DetectionEngine::watchHitPending() {
    int8_t best = -1;
    uint32_t newest = 0;
    for (uint8_t i = 0; i < _watchTargetCount; i++) {
        WatchEntry& e = _watchTargets[i];
        // Explicit SNOOZE removes old notices too; otherwise an alert
        // minimized yesterday can reappear when a timed snooze expires.
        if (IgnoreList::snoozed(e.mac) && !IgnoreList::alwaysAlert(e.mac)) {
            e.pending = false;
            e.unacknowledged = false;
            continue;
        }
        if (!e.pending || e.unacknowledged) continue;
        if (best < 0 || (int32_t)(e.lastSeenMs - newest) > 0) {
            best = (int8_t)i;
            newest = e.lastSeenMs;
        }
    }
    if (best < 0) return false;
    _watchTargets[(uint8_t)best].pending = false;
    _watchTargets[(uint8_t)best].unacknowledged = true;
    return activateWatchTarget((uint8_t)best);
}

uint8_t DetectionEngine::watchRssiCount() const {
    const int8_t found = findWatchTarget(_watchMac, _watchKind);
    return found >= 0 ? _watchTargets[(uint8_t)found].rssiCount : 0;
}

int8_t DetectionEngine::watchRssiAt(uint8_t idx) const {
    const int8_t found = findWatchTarget(_watchMac, _watchKind);
    return found >= 0 ? watchEntryRssiAt(_watchTargets[(uint8_t)found], idx) : 0;
}

int8_t DetectionEngine::findHuntTarget(const uint8_t* mac, WatchKind kind) const {
    if (!mac || kind == WatchKind::NONE) return -1;
    for (uint8_t i = 0; i < _huntTargetCount; i++) {
        if (_huntTargets[i].kind == kind && memcmp(_huntTargets[i].mac, mac, 6) == 0)
            return (int8_t)i;
    }
    return -1;
}

int8_t DetectionEngine::huntEntryRssiAt(const HuntEntry& e, uint8_t idx) const {
    if (idx >= e.rssiCount) return 0;
    const uint8_t start = (e.rssiCount < HUNT_RSSI_CAP) ? 0 : e.rssiHead;
    return e.rssiHist[(uint8_t)((start + idx) % HUNT_RSSI_CAP)];
}


DetectionEngine::HuntToggle DetectionEngine::toggleHunt(const uint8_t* mac,
                                                         const char* label,
                                                         WatchKind kind) {
    if (!mac) return HuntToggle::FULL;
    portENTER_CRITICAL(&s_huntMutex);
    const int8_t found = findHuntTarget(mac, kind);
    if (found >= 0) {
        const bool wasActive = (_huntKind == kind && memcmp(_huntMac, mac, 6) == 0);
        for (uint8_t i = (uint8_t)found; i + 1 < _huntTargetCount; i++)
            _huntTargets[i] = _huntTargets[i + 1];
        if (_huntTargetCount) {
            _huntTargetCount--;
            _huntTargets[_huntTargetCount] = HuntEntry{};
        }
        if (wasActive) {
            _huntKind = WatchKind::NONE;
            memset(_huntMac, 0, sizeof _huntMac);
            _huntLabel[0] = 0;
        }
        portEXIT_CRITICAL(&s_huntMutex);
        return HuntToggle::REMOVED;
    }
    if (_huntTargetCount >= HUNT_TARGET_CAP) {
        portEXIT_CRITICAL(&s_huntMutex);
        return HuntToggle::FULL;
    }
    HuntEntry& e = _huntTargets[_huntTargetCount++];
    e = HuntEntry();
    e.kind = kind;
    memcpy(e.mac, mac, 6);
    const char* fallback = (kind == WatchKind::BLE) ? "Unnamed device" : "(hidden)";
    strncpy(e.label, (label && label[0]) ? label : fallback, sizeof(e.label) - 1);
    e.label[sizeof(e.label) - 1] = 0;
    portEXIT_CRITICAL(&s_huntMutex);
    return HuntToggle::ADDED;
}

DetectionEngine::HuntToggle DetectionEngine::toggleHuntBle(const uint8_t* mac, const char* name) {
    return toggleHunt(mac, name, WatchKind::BLE);
}

DetectionEngine::HuntToggle DetectionEngine::toggleHuntWifi(const uint8_t* bssid, const char* ssid) {
    return toggleHunt(bssid, ssid, WatchKind::WIFI);
}


bool DetectionEngine::isHunted(const uint8_t* mac, bool ble) const {
    portENTER_CRITICAL(&s_huntMutex);
    const bool found = findHuntTarget(mac, ble ? WatchKind::BLE : WatchKind::WIFI) >= 0;
    portEXIT_CRITICAL(&s_huntMutex);
    return found;
}


bool DetectionEngine::huntTargetInfo(uint8_t idx, HuntTargetInfo& out) const {
    HuntEntry local;
    portENTER_CRITICAL(&s_huntMutex);
    const bool valid = idx < _huntTargetCount;
    if (valid) local = _huntTargets[idx];
    portEXIT_CRITICAL(&s_huntMutex);
    if (!valid) return false;
    out = HuntTargetInfo();
    out.kind = local.kind;
    memcpy(out.mac, local.mac, 6);
    strncpy(out.label, local.label, sizeof(out.label) - 1);
    out.label[sizeof(out.label) - 1] = 0;
    out.samples = local.rssiCount;
    out.lastSeenMs = local.lastSeenMs;
    out.seen = local.rssiCount > 0;
    if (local.rssiCount) {
        out.rssi = huntEntryRssiAt(local, (uint8_t)(local.rssiCount - 1));
        out.previousRssi = (local.rssiCount >= 2)
            ? huntEntryRssiAt(local, (uint8_t)(local.rssiCount - 2))
            : out.rssi;
        out.trend = classifyRssiTrend((int)huntEntryRssiAt(local, 0),
                                     (int)out.rssi, local.rssiCount);
    }
    return true;
}


bool DetectionEngine::activateHuntTarget(uint8_t idx) {
    portENTER_CRITICAL(&s_huntMutex);
    if (idx >= _huntTargetCount) {
        portEXIT_CRITICAL(&s_huntMutex);
        return false;
    }
    const HuntEntry& e = _huntTargets[idx];
    _huntKind = e.kind;
    memcpy(_huntMac, e.mac, 6);
    strncpy(_huntLabel, e.label, sizeof(_huntLabel) - 1);
    _huntLabel[sizeof(_huntLabel) - 1] = 0;
    portEXIT_CRITICAL(&s_huntMutex);
    return true;
}


void DetectionEngine::deactivateHunt() {
    portENTER_CRITICAL(&s_huntMutex);
    _huntKind = WatchKind::NONE;
    memset(_huntMac, 0, sizeof _huntMac);
    _huntLabel[0] = 0;
    portEXIT_CRITICAL(&s_huntMutex);
}


void DetectionEngine::clearHunt() {
    portENTER_CRITICAL(&s_huntMutex);
    if (_huntKind != WatchKind::NONE) {
        const int8_t found = findHuntTarget(_huntMac, _huntKind);
        if (found >= 0) {
            for (uint8_t i = (uint8_t)found; i + 1 < _huntTargetCount; i++)
                _huntTargets[i] = _huntTargets[i + 1];
            _huntTargetCount--;
            _huntTargets[_huntTargetCount] = HuntEntry{};
        }
        _huntKind = WatchKind::NONE;
        memset(_huntMac, 0, sizeof _huntMac);
        _huntLabel[0] = 0;
    }
    portEXIT_CRITICAL(&s_huntMutex);
}


void DetectionEngine::clearHunts() {
    portENTER_CRITICAL(&s_huntMutex);
    for (HuntEntry& h : _huntTargets) h = HuntEntry{};
    _huntTargetCount = 0;
    _huntKind = WatchKind::NONE;
    memset(_huntMac, 0, sizeof _huntMac);
    _huntLabel[0] = 0;
    portEXIT_CRITICAL(&s_huntMutex);
}


bool DetectionEngine::huntBle(const uint8_t* mac, const char* name) {
    int8_t idx = findHuntTarget(mac, WatchKind::BLE);
    if (idx < 0) {
        if (toggleHunt(mac, name, WatchKind::BLE) != HuntToggle::ADDED) return false;
        idx = findHuntTarget(mac, WatchKind::BLE);
    } else if (name && name[0]) {
        portENTER_CRITICAL(&s_huntMutex);
        strncpy(_huntTargets[(uint8_t)idx].label, name,
                sizeof(_huntTargets[(uint8_t)idx].label) - 1);
        _huntTargets[(uint8_t)idx].label[sizeof(_huntTargets[(uint8_t)idx].label) - 1] = 0;
        portEXIT_CRITICAL(&s_huntMutex);
    }
    return idx >= 0 && activateHuntTarget((uint8_t)idx);
}


bool DetectionEngine::huntWifi(const uint8_t* bssid, const char* ssid) {
    int8_t idx = findHuntTarget(bssid, WatchKind::WIFI);
    if (idx < 0) {
        if (toggleHunt(bssid, ssid, WatchKind::WIFI) != HuntToggle::ADDED) return false;
        idx = findHuntTarget(bssid, WatchKind::WIFI);
    } else if (ssid && ssid[0]) {
        portENTER_CRITICAL(&s_huntMutex);
        strncpy(_huntTargets[(uint8_t)idx].label, ssid,
                sizeof(_huntTargets[(uint8_t)idx].label) - 1);
        _huntTargets[(uint8_t)idx].label[sizeof(_huntTargets[(uint8_t)idx].label) - 1] = 0;
        portEXIT_CRITICAL(&s_huntMutex);
    }
    return idx >= 0 && activateHuntTarget((uint8_t)idx);
}

void DetectionEngine::noteHuntRssi(HuntEntry& e, int8_t rssi) {
    const uint32_t now = millis();
    // A new packet after silence starts a new RSSI trend. Never use an old
    // strong reading as the previous sample for HOT/CAUGHT on reacquisition.
    if (HuntSignal::restartHistory(e.rssiCount, e.lastSeenMs, now,
                                   e.kind == WatchKind::WIFI)) {
        e.rssiHead = 0;
        e.rssiCount = 0;
        e.rssiLastMs = 0;
    }
    e.lastSeenMs = now;
    if (e.rssiCount && now - e.rssiLastMs < WATCH_RSSI_SAMPLE_MS) return;
    e.rssiLastMs = now;
    e.rssiHist[e.rssiHead] = rssi;
    e.rssiHead = (uint8_t)((e.rssiHead + 1) % HUNT_RSSI_CAP);
    if (e.rssiCount < HUNT_RSSI_CAP) e.rssiCount++;
}

void DetectionEngine::checkHuntBle(const uint8_t* mac, int8_t rssi) {
    if (!mac) return;
    portENTER_CRITICAL(&s_huntMutex);
    for (uint8_t i = 0; i < _huntTargetCount; i++) {
        HuntEntry& e = _huntTargets[i];
        if (e.kind == WatchKind::BLE && memcmp(e.mac, mac, 6) == 0) {
            noteHuntRssi(e, rssi);
            break;
        }
    }
    portEXIT_CRITICAL(&s_huntMutex);
}

void DetectionEngine::checkHuntWifi(const uint8_t* mac, int8_t rssi, uint8_t channel) {
    if (!mac) return;
    portENTER_CRITICAL(&s_huntMutex);
    for (uint8_t i = 0; i < _huntTargetCount; i++) {
        HuntEntry& e = _huntTargets[i];
        if (e.kind == WatchKind::WIFI && memcmp(e.mac, mac, 6) == 0) {
            if (channel >= 1 && channel <= 13) e.channel = channel;
            noteHuntRssi(e, rssi);
            break;
        }
    }
    portEXIT_CRITICAL(&s_huntMutex);
}

bool DetectionEngine::huntSignalSnapshot(HuntSignalSnapshot& out) const {
    out = HuntSignalSnapshot();
    HuntEntry local;
    portENTER_CRITICAL(&s_huntMutex);
    const int8_t ix = findHuntTarget(_huntMac, _huntKind);
    const bool valid = ix >= 0;
    if (valid) local = _huntTargets[(uint8_t)ix];
    portEXIT_CRITICAL(&s_huntMutex);
    if (!valid) return false;
    out.kind = local.kind;
    out.channel = local.channel;
    out.samples = local.rssiCount;
    out.lastSeenMs = local.lastSeenMs;
    for (uint8_t n = 0; n < out.samples && n < 8; ++n)
        out.rssi[n] = huntEntryRssiAt(local, n);
    return true;
}

uint8_t DetectionEngine::huntRssiCount() const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) ? s.samples : 0;
}

int8_t DetectionEngine::huntRssiAt(uint8_t idx) const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) && idx < s.samples ? s.rssi[idx] : 0;
}

bool DetectionEngine::huntSignalFresh(uint32_t now) const {
    HuntSignalSnapshot s;
    return huntSignalSnapshot(s) &&
           HuntSignal::fresh(s.samples, s.lastSeenMs, now,
                             s.kind == WatchKind::WIFI);
}


// Same vendor, ignoring the locally-administered bit. Multi-SSID and
// mesh APs routinely derive per-radio BSSIDs by setting that bit on
// their base MAC (34:12:98 becomes 36:12:98) -- byte 0 differs by 2 and
// a plain memcmp calls that a different manufacturer, which is how the
// first version of this managed to flag an entire mesh network.
static inline bool sameVendor(const uint8_t* a, const uint8_t* b) {
    return ((a[0] & ~0x02) == (b[0] & ~0x02)) && a[1] == b[1] && a[2] == b[2];
}

// See the AP table's comment in detection.h for why the encryption
// mismatch is the actual test and what it trades away.
//
// One inherent limitation worth naming: whichever BSSID is seen first
// becomes the baseline. If a rogue is already up when you arrive, it
// gets recorded as legitimate and the real AP is what trips the alert.
// The pair is still surfaced either way -- the device is telling you
// two boxes claim one name and disagree about security, which is the
// finding; it can't tell you which of them is lying.
bool DetectionEngine::noteApBeacon(const uint8_t* bssid, const char* ssid, bool encrypted) {
    for (uint8_t i = 0; i < _apCount; i++) {
        if (strncmp(_aps[i].ssid, ssid, sizeof(_aps[i].ssid) - 1) != 0) continue;
        // Same SSID, same BSSID -- just this AP beaconing again. Refresh
        // the posture so a legitimate security change re-baselines
        // rather than alerting forever after.
        if (memcmp(_aps[i].bssid, bssid, 6) == 0) {
            _aps[i].encrypted = encrypted;
            return false;
        }
        // Same hardware vendor -- mesh node, or the other band of the
        // same box. Never flagged, whatever else it says.
        if (sameVendor(_aps[i].bssid, bssid)) return false;
        // Different vendor, but both agree on security. Can't tell a
        // rogue from a mixed-vendor network here, so stay quiet.
        if (_aps[i].encrypted == encrypted) return false;
        // Different vendor AND disagreeing about encryption: one of
        // these two is not what it claims to be.
        return true;
    }
    // First sighting of this SSID: record it as the baseline. Round-
    // robin eviction once full, so a busy area can't grow this without
    // bound.
    ApEntry& slot = (_apCount < AP_CAP) ? _aps[_apCount++] : _aps[_apNext];
    if (_apCount >= AP_CAP) _apNext = (uint8_t)((_apNext + 1) % AP_CAP);
    strncpy(slot.ssid, ssid, sizeof(slot.ssid) - 1);
    slot.ssid[sizeof(slot.ssid) - 1] = 0;
    memcpy(slot.bssid, bssid, 6);
    slot.encrypted = encrypted;
    return false;
}

void DetectionEngine::processWiFiQ(uint32_t budgetUs, uint8_t maxItems) {
    const uint32_t started = micros();
    uint8_t processed = 0;
    while (_wifiQTail != _wifiQHead) {
        if (processed >= maxItems || (processed && (uint32_t)(micros() - started) >= budgetUs)) {
            _wifiBudgetHits++;
            break;
        }
        WiFiQEntry e;
        {
            // copy out under volatile guard
            noInterrupts();
            e = (const WiFiQEntry&)_wifiQ[_wifiQTail];
            _wifiQTail = (_wifiQTail + 1) % WIFI_Q_CAP;
            interrupts();
        }
        processed++;
        // Checked for every dequeued frame, regardless of what (if
        // anything) it ends up matching below -- a watched AP's own
        // MAC shows up here as addr2 (probe/data) or addr3/BSSID
        // (beacon), same offsets postWiFi() was already called with.
        checkWatchWifi(e.mac, e.rssi);
        checkHuntWifi(e.mac, e.rssi, e.channel);
#if SQW_TRAIL_ENABLED
        if (e.ssid[0] && !e.pwnagotchi && !e.remoteId && e.channel>=1 && e.channel<=13)
            Places::noteBssid(e.mac,e.rssi,e.ssid,millis());
#endif
        // Every captured frame feeds the spectrum-waterfall's channel
        // activity level, whether or not it ends up matching anything
        // below — this is meant to reflect real ambient RF traffic,
        // not just known-vendor hits.
        if (e.channel >= 1 && e.channel <= 13) {
            int level = ((int)e.rssi + 90) * 100 / 60;
            if (level < 0) level = 0;
            if (level > 100) level = 100;
            if ((uint8_t)level > _channelActivity[e.channel]) _channelActivity[e.channel] = (uint8_t)level;
            _channelLastMs[e.channel] = millis();
        }
        // Evil-twin check runs ahead of the signature lookups and wins
        // over them. "This SSID is beaconing from a second, different-
        // vendor BSSID" is a statement about the *network*, not about
        // whichever radio chip happens to be in this particular box --
        // and a rogue AP built on commodity hardware would otherwise be
        // logged as whatever its OUI matched, or dropped as UNKNOWN,
        // burying the thing actually worth saying. Only beacons carry
        // an SSID (see the promiscuous callback), so this is naturally
        // limited to them.
        DetectionType t = DetectionType::UNKNOWN;
        // Seeded from the type and then overwritten by whichever row
        // actually matched, if that row has its own grade. An OUI hit off a
        // module vendor and an OUI hit off the product's own registration
        // are the same DetectionType and very different claims.
        Confidence conf = Confidence::HIGH_CONF;
        bool matchedBySsid = false;
        bool flockFirmwareProbe = false;
        EvidenceKind evidence = EvidenceKind::UNKNOWN;
        // Ahead of everything, including the evil-twin check: a pwnagotchi
        // told us what it is, in its own words, along with how many
        // handshakes it has taken. No inference beats that, and its
        // throwaway SSID must not be fed to the AP tracker as if it were a
        // network somebody might be impersonating.
        bool evilTwin = false;
        if (e.remoteId) {
            t = DetectionType::DRONE;
            conf = confidenceFor(t);
            evidence = EvidenceKind::WIFI_REMOTEID;
        } else if (e.pwnagotchi) {
            t = DetectionType::HACKER;
            conf = Confidence::HIGH_CONF;
            evidence = EvidenceKind::WIFI_PWNAGOTCHI;
        } else if ((evilTwin = (e.ssid[0] && noteApBeacon(e.mac, e.ssid, e.encrypted)))) {
            t = DetectionType::EVILTWIN;
            evidence = EvidenceKind::WIFI_EVILTWIN;
        } else {
            // Check OUI first (per DESIGN.md §6.2 precedence); fall back
            // to the SSID prefix (e.g. an Axon/Flock unit in pairing
            // mode, broadcasting from a WiFi module OUI we don't
            // otherwise know) if the OUI itself didn't match anything.
            t = lookupOui(e.mac, &conf);
            if (t != DetectionType::UNKNOWN) {
                evidence = EvidenceKind::WIFI_OUI;
                // The community Flock prefixes are intentionally LOW by
                // themselves. An empty-SSID probe is the independent behavior
                // Flock-You observed in the field, so the combination earns
                // MED -- still below Flock Safety's own MA-L block.
                if (e.flockWildcardProbe && t == DetectionType::FLOCK &&
                    conf == Confidence::LOW_CONF) {
                    conf = Confidence::MED_CONF;
                }
            }
            // QCA9377 default MACs with 00:03:7F were extracted directly
            // from Flock camera firmware. Qualcomm uses that prefix elsewhere,
            // so never classify it by OUI alone: require the wildcard-probe
            // behavior in the same captured frame.
            if (t == DetectionType::UNKNOWN && e.flockWildcardProbe &&
                isFlockFirmwareWifiPrefix(e.mac)) {
                t = DetectionType::FLOCK;
                conf = Confidence::MED_CONF;
                evidence = EvidenceKind::WIFI_OUI;
                flockFirmwareProbe = true;
            }
            if (t == DetectionType::UNKNOWN && e.ssid[0]) {
                t = lookupSsid(e.ssid);
                matchedBySsid = (t != DetectionType::UNKNOWN);
                if (matchedBySsid) evidence = EvidenceKind::WIFI_SSID;
                // The SSID tables have no per-row grade, so an SSID match
                // falls back to what the type is worth.
                if (matchedBySsid) conf = confidenceFor(t);
            }
        }
        if (t == DetectionType::UNKNOWN) continue;
        // Disabled types (Settings > DETECTION FILTER) dropped here too
        // -- same reasoning as postBle()'s guard: the dedupe/merge loop
        // just below can re-activate and re-count an already-logged
        // device without ever reaching pushLog().
        if (!Settings::typeEnabled(t)) continue;
        // Try to dedupe / merge. Same reactivation fix as postBle()'s
        // merge branch — a device that went stale and comes back needs
        // active flipped back on and the counter bumped again, or it
        // silently stops being counted after its first sighting.
        const int16_t foundSlot = findLogSlot(e.mac, t);
        if (foundSlot >= 0) {
            const uint8_t slot = (uint8_t)foundSlot;
            bool reactivating = !_log[slot].active;
            Bingo::note(t);
            Dex::note(t, e.rssi);
            Regulars::note(e.mac, t);
            _log[slot].hits++;
            const uint32_t nowMs = millis();
            const uint8_t beforeRepeats = _log[slot].repeats;
            if (_log[slot].repeats < 255) _log[slot].repeats++;
            detectionRssiSample(_log[slot], e.rssi, nowMs);
#if SQW_TRAIL_ENABLED
            TrailHistory::note(_log[slot].mac,(uint8_t)_log[slot].type,nowMs);
#endif
            _log[slot].lastSeen = nowMs;
            _log[slot].channel = e.channel;
            // A field-prefix sighting may arrive before the camera's
            // characteristic wildcard probe. Preserve the row, but let that
            // later independent behavior upgrade the confidence from LOW to
            // MEDIUM instead of freezing the first weaker classification.
            if (t == DetectionType::FLOCK && e.flockWildcardProbe &&
                _log[slot].conf == Confidence::LOW_CONF &&
                conf >= Confidence::MED_CONF) {
                _log[slot].conf = Confidence::MED_CONF;
            }
            if (_log[slot].evidence == EvidenceKind::UNKNOWN)
                _log[slot].evidence = evidence;
            const uint8_t need = Settings::alertMinRepeats(t);
            if (!reactivating && beforeRepeats < need && _log[slot].repeats >= need) {
                publishAlertOpportunity(&_log[slot], nowMs);
            }
            if (reactivating) {
                _log[slot].active = true;
                _log[slot].restored = 0;
                _log[slot].firstSeen = nowMs;
                _log[slot].repeats = 1;
                detectionRssiInit(_log[slot], e.rssi, nowMs);
                _typeCounts[(uint8_t)t]++;
                publishAlertOpportunity(&_log[slot], nowMs);
                queueBlackBox(_log[slot], true);
            }
            continue;
        }
        Detection d;
        memset(&d, 0, sizeof(d));
        memcpy(d.mac, e.mac, 6);
        const uint32_t nowMs = millis();
        detectionRssiInit(d, e.rssi, nowMs);
        d.channel = e.channel;
        d.type    = t;
        d.conf    = (t == DetectionType::EVILTWIN) ? confidenceFor(t) : conf;
        d.evidence = evidence;
        d.repeats = 1;
        // Vendor label: from the SSID-prefix table if that's what
        // matched, otherwise from the OUI table. An evil twin gets
        // neither -- what matters is which network is being
        // impersonated, so the SSID goes in as the name.
        if (t == DetectionType::EVILTWIN) {
            d.vendor = "EvilTwin";
            strncpy(d.name, e.ssid, sizeof(d.name) - 1);
        } else if (e.remoteId) {
            d.vendor = "DroneID";
            if (e.ssid[0]) {
                strncpy(d.name, e.ssid, sizeof(d.name) - 1);
                d.name[sizeof(d.name) - 1] = 0;
            }
        } else if (e.pwnagotchi) {
            d.vendor = "Pwnagotchi";
            strncpy(d.name, e.ssid, sizeof(d.name) - 1);
        } else if (flockFirmwareProbe) {
            d.vendor = "Flock-QCA";
        } else if (matchedBySsid) {
            const char* name = ssidVendorName(e.ssid);
            if (name) d.vendor = name;
            // The SSID itself is the concrete evidence on this path. Keep it
            // in the row's existing fixed name field so MORE INFO/LOG can say
            // what actually matched without allocating or enlarging Detection.
            strncpy(d.name, e.ssid, sizeof(d.name) - 1);
            d.name[sizeof(d.name) - 1] = 0;
        } else {
            const char* vendor = ouiVendorName(e.mac);
            if (vendor) d.vendor = vendor;
        }
        d.firstSeen = d.lastSeen = nowMs;
        d.hits   = 1;
        d.active = true;
        pushLog(d);
    }
    const uint32_t spent = micros() - started;
    if (processed) {
        _wifiDrainAvgUs = _wifiDrainAvgUs ? _wifiDrainAvgUs + ((int32_t)spent - (int32_t)_wifiDrainAvgUs) / 8 : spent;
        if (spent > _wifiDrainMaxUs) _wifiDrainMaxUs = spent;
    }
}

void DetectionEngine::pushLog(const Detection& d) {
    const uint8_t slot = _logHead;
    if (_logCount == LOG_CAP) unindexLogSlot(slot);
    _log[slot] = d;
#if SQW_TRAIL_ENABLED
    if (!d.restored) TrailHistory::note(d.mac,(uint8_t)d.type,millis());
#endif
    if (_log[slot].repeats == 0) _log[slot].repeats = 1;
    if (_log[slot].rssiHistCount == 0)
        detectionRssiInit(_log[slot], d.rssi, millis());
    indexLogSlot(slot);
    _logHead = (_logHead + 1) % LOG_CAP;
    if (_logCount < LOG_CAP) _logCount++;
    publishAlertOpportunity(&_log[slot], millis());
    const uint8_t typeIx = (uint8_t)d.type;
    if (typeIx < (uint8_t)DetectionType::COUNT) _typeCounts[typeIx]++;
    // channel 0 is BLE in the live detector. Count only brand-new eligible
    // tracker identities; pushLog is not reached by ordinary repeats or
    // reactivations, which is exactly what the burst detector needs.
    if (d.channel == 0 && SpamWatch::eligible(d.type) &&
        typeIx < SpamWatch::TYPES && _newBleThisMinute[typeIx] != 0xFFFFu) {
        _newBleThisMinute[typeIx]++;
    }
    _lifetimeTotal++;
    if (typeIx < (uint8_t)DetectionType::COUNT) {
        _lifetimeByType[typeIx]++;
        // Repeat adverts update the existing row; only pushLog counts.
        if (_bootByType[typeIx] != 0xffffffffu) ++_bootByType[typeIx];
    }
    // Counted here, on the Bluetooth host task, and written to flash from
    // loop() (see saveLifetime). A flash write stalls both cores for a
    // millisecond and every so often for a sector erase, and two of them
    // per new detection on the task that receives the adverts was what let
    // a bench flood of new trackers back the radio up until the heap went.
    _lifetimeDirty = true;
    Bingo::note(d.type);
    Dex::note(d.type, d.rssi);
    const uint8_t next = (uint8_t)((_sdQHead + 1) % SD_Q_CAP);
    if (next != _sdQTail) { _sdQ[_sdQHead] = d; _sdQHead = next; }
    else _sd.noteDropped();
    queueBlackBox(d, false);
}

static portMUX_TYPE s_bbMux = portMUX_INITIALIZER_UNLOCKED;


void DetectionEngine::queueBlackBox(const Detection& d, bool again) {
    if (!BlackBox::ready()) return;
    portENTER_CRITICAL(&s_bbMux);
    const uint8_t next = (uint8_t)((_bbQHead + 1) % BB_Q_CAP);
    if (next != _bbQTail) {       // full: a flood loses black box lines, never detections
        BlackBoxQ& q = _bbQ[_bbQHead];
        memcpy(q.mac, d.mac, 6);
        q.type  = d.type;
        q.again = again;
        q.ms    = millis();
        _bbQHead = next;
    }
    portEXIT_CRITICAL(&s_bbMux);
}

// One a pass, and only once it is a second and a half old: the flash write
// stalls both cores, so a burst is spread over the loop instead of landing
// on one frame.
void DetectionEngine::drainBlackBox(uint32_t now) {
    BlackBoxQ q;
    portENTER_CRITICAL(&s_bbMux);
    const bool have = _bbQTail != _bbQHead && now - _bbQ[_bbQTail].ms >= 1500;
    if (have) { q = _bbQ[_bbQTail]; _bbQTail = (uint8_t)((_bbQTail + 1) % BB_Q_CAP); }
    portEXIT_CRITICAL(&s_bbMux);
    if (!have) return;

    // Six in a burst, then one every three seconds. Measured on the bench:
    // a flood of two hundred adverts a second is two thousand first sights a
    // minute, which wrote a record fifteen times a second and erased a sector
    // every four. The ring only holds eighteen hundred sightings, so nothing
    // real is lost by capping it -- and a crowded festival stops wearing the
    // flash out at a hundred times the rate an ordinary day does.
    static const uint8_t  BURST = 6;
    static const uint32_t EVERY = 3000;
    static uint8_t  tokens = BURST;
    static uint32_t filled = 0;
    if (!filled) filled = now;
    while (tokens < BURST && now - filled >= EVERY) { tokens++; filled += EVERY; }
    if (now - filled > EVERY) filled = now;      // long gap: start the clock here
    if (!tokens) return;
    tokens--;
    const int16_t foundSlot = findLogSlot(q.mac, q.type);
    if (foundSlot >= 0) {
        BlackBox::noteDetection(_log[(uint8_t)foundSlot], q.again);
        return;
    }
    // Gone from the 64-row live log already. Nothing left to say about it.
}

// LOG on the console. Here rather than in clock.cpp because the ring is the
// engine's, and g_engine is the only handle on the live one.
#if defined(FREENOVE35_N)
// Native HWCDC uses a 2048-byte TX ring and zero timeout. Snapshot complete
// lines from the real ring on the loop task, then send only when space exists.
// No internal-heap fallback, no radio callback, no flush, no waiting for host.
namespace {
constexpr size_t LOG_LINE_BYTES = 96;
constexpr uint8_t LOG_LINES = 66; // 64 live rows plus the two protocol lines
char (*s_logLines)[LOG_LINE_BYTES] = nullptr;
uint8_t s_logLine = 0, s_logCount = 0;
size_t s_logOffset = 0;
uint32_t s_logProgress = 0;
bool s_logAgain = false;
void resetLogTx() {
    if (s_logLines) heap_caps_free(s_logLines);
    s_logLines = nullptr;
    s_logLine = s_logCount = 0;
    s_logOffset = 0;
    s_logAgain = false;
}
}
void logDump() {
    if (s_logLines) { s_logAgain = true; return; }
    s_logLines = static_cast<char (*)[LOG_LINE_BYTES]>(
        heap_caps_malloc(LOG_LINES * LOG_LINE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_logLines) { Serial.println("[log] insufficient PSRAM"); return; }
    s_logLine = 0;
    s_logOffset = 0;
    s_logProgress = millis();
    if (!g_engine) {
        snprintf(s_logLines[0], LOG_LINE_BYTES, "[log] no engine\r\n");
        s_logCount = 1;
        return;
    }
    const uint8_t n = g_engine->logCount();
    snprintf(s_logLines[0], LOG_LINE_BYTES, "[log] %u rows, newest first\n", (unsigned)n);
    snprintf(s_logLines[1], LOG_LINE_BYTES, "row,type,mac,rssi,hits,state,when\r\n");
    s_logCount = 2;
    for (uint8_t i = 0; i < n && s_logCount < LOG_LINES; ++i) {
        const Detection* d = g_engine->logAt(i);
        if (!d) break;
        char when[16];
        if (d->restored) Clock::formatEpochStamp(d->firstSeen, when, sizeof when);
        else             Clock::formatStamp(d->firstSeen, when, sizeof when);
        const int len = snprintf(s_logLines[s_logCount], LOG_LINE_BYTES,
                      "%u,%s,%02x:%02x:%02x:%02x:%02x:%02x,%d,%u,%s,%s\n",
                      (unsigned)i, detectionTypeName(d->type),
                      d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5],
                      (int)d->rssi, (unsigned)d->hits,
                      d->restored ? "KEPT" : (d->active ? "here" : "gone"), when);
        if (len < 0 || len >= (int)LOG_LINE_BYTES) {
            resetLogTx();
            Serial.println("[log] row formatting failed");
            return;
        }
        ++s_logCount;
    }
    // Advertise the actual snapshot count, not a changing live ring count.
    snprintf(s_logLines[0], LOG_LINE_BYTES, "[log] %u rows, newest first\n", (unsigned)(s_logCount - 2));
}
void logDumpTick(bool locked) {
    if (!s_logLines) return;
    if (locked || (uint32_t)(millis() - s_logProgress) >= 10000u) {
        resetLogTx();
        return;
    }
    // Drain up to 16 rows per loop to reduce observation-window latency.
    // Bounded work per loop. Never start a line unless the complete remaining
    // bytes fit; a rare short write advances only by the reported byte count.
    for (uint8_t budget = 0; budget < 16 && s_logLine < s_logCount; ++budget) {
        const char* line = s_logLines[s_logLine];
        const size_t remaining = strlen(line) - s_logOffset;
        const int room = Serial.availableForWrite();
        if (room < (int)remaining) break;
        const size_t sent = Serial.write(reinterpret_cast<const uint8_t*>(line + s_logOffset), remaining);
        if (!sent) break;
        s_logOffset += sent;
        s_logProgress = millis();
        if (s_logOffset < strlen(line)) break;
        s_logOffset = 0;
        ++s_logLine;
    }
    if (s_logLine == s_logCount) {
        const bool again = s_logAgain;
        resetLogTx();
        if (again) logDump();
    }
}
#else
void logDump() {
    if (!g_engine) { Serial.println("[log] no engine"); return; }
    const uint8_t n = g_engine->logCount();
    Serial.printf("[log] %u rows, newest first\n", (unsigned)n);
    Serial.println("row,type,mac,rssi,hits,state,when");
    for (uint8_t i = 0; i < n; i++) {
        const Detection* d = g_engine->logAt(i);
        if (!d) break;
        char when[16];
        if (d->restored) Clock::formatEpochStamp(d->firstSeen, when, sizeof when);
        else             Clock::formatStamp(d->firstSeen, when, sizeof when);
        Serial.printf("%u,%s,%02x:%02x:%02x:%02x:%02x:%02x,%d,%u,%s,%s\n",
                      (unsigned)i, detectionTypeName(d->type),
                      d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5],
                      (int)d->rssi, (unsigned)d->hits,
                      d->restored ? "KEPT" : (d->active ? "here" : "gone"), when);
    }
}


#endif

// The lifetime tally, to flash: at most once every five seconds while it
// has changed. Five seconds of counting is what a power cut can lose.
void DetectionEngine::saveLifetime(uint32_t now) {
    if (!_lifetimeDirty || now - _lifetimeSavedMs < 5000) return;
    _lifetimeDirty   = false;
    _lifetimeSavedMs = now;
    _prefs.putUInt("total", _lifetimeTotal);
    saveLifetimeByType();
}

void DetectionEngine::expireStale() {
    uint32_t now = millis();
    for (uint8_t i = 0; i < _logCount; i++) {
        uint8_t slot = (_logHead + LOG_CAP - 1 - i) % LOG_CAP;
        // Signed: lastSeen is written from the radio tasks and can land a
        // moment after `now` was read.
        if (_log[slot].active && (int32_t)(now - _log[slot].lastSeen) > (int32_t)STALE_MS) {
            Detection& gone = _log[slot];
            gone.active = false;

            // One short BLE visit from an eligible tracker identity is weak
            // evidence; enough different identities in a short span becomes
            // a flood. hits, not repeats, is the distinct-visit counter in
            // this fork, so a real address that disappears and later returns
            // stops contributing as a throw-away identity.
            if (gone.channel == 0 &&
                _spam.noteVanish(gone.type,
                                 (uint32_t)(gone.lastSeen - gone.firstSeen),
                                 gone.hits, now)) {
                Serial.printf("[spam] %s flood: short-lived tracker identities piling up\n",
                              detectionTypeName(gone.type));
            }

            if (_typeCounts[(uint8_t)gone.type] > 0) {
                _typeCounts[(uint8_t)gone.type]--;
            }
        }
    }
}

const Detection* DetectionEngine::logAt(uint8_t idx) const {
    if (idx >= _logCount) return nullptr;
    uint8_t slot = (_logHead + LOG_CAP - 1 - idx) % LOG_CAP;
    return &_log[slot];
}

const Detection* DetectionEngine::findDetection(const uint8_t* mac, DetectionType type) const {
    if (!mac) return nullptr;
    const int16_t slot = findLogSlot(mac, type);
    return slot >= 0 ? &_log[(uint8_t)slot] : nullptr;
}

bool DetectionEngine::alertCooldownReady(const uint8_t* mac, DetectionType type,
                                             uint16_t cooldownSec, uint32_t now) const {
    if (!cooldownSec) return true;
    const int16_t slot = findLogSlot(mac, type);
    if (slot < 0) return true;
    const uint32_t last = _log[(uint8_t)slot].lastAlertMs;
    return !last || (uint32_t)(now - last) >= (uint32_t)cooldownSec * 1000u;
}

void DetectionEngine::noteAlertRaised(const uint8_t* mac, DetectionType type, uint32_t now) {
    const int16_t slot = findLogSlot(mac, type);
    if (slot >= 0) _log[(uint8_t)slot].lastAlertMs = now;
}


// Module-level helpers used by main / UI
static char g_macBuf[20];
const char* macFmt(const uint8_t* mac) {
    formatMac(g_macBuf, sizeof(g_macBuf), mac);
    return g_macBuf;
}
