// SquachWatch-CYD — SD log implementation
#include "sd_log.h"
#include "clock.h"
#include "sd_timestamp.h"
#include "sd_row.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <esp_heap_caps.h>
#include "theme.h"
#include "sd_io_policy.h"
#include <time.h>
#include "sd_card_backend.h"
#include "sd_recovery.h"
#include <stdio.h>
#include <stdlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_system.h>
#include <esp_idf_version.h>

// Only bounded RAM copies under this lock; never perform card I/O here.
static portMUX_TYPE sdQueueMux = portMUX_INITIALIZER_UNLOCKED;

// A single open FILE is sufficient for all SD operations in this firmware.
// Directory iterators use FatFs DIR (opendir/readdir), not VFS FIL slots.
// The browser holds a directory while opening at most one child FILE;
// the logger pauses while browsing and every other SD operation is
// serialized by the SD mutex. A second VFS FIL slot demands a much larger
// contiguous allocation and has been demonstrated to fail on reinsert
// even though one slot can be registered (R5 hardware diagnosis).
// Do not increase without redesigning and verifying hot-insert allocation.
#if defined(FREENOVE35_N) || defined(FREENOVE_S3)
static const uint8_t SD_MAX_FILES = 2; // PSRAM board: directory + preview
#else
static const uint8_t SD_MAX_FILES = 1;
#endif

bool SdLog::begin() {
    if (_ready) return true;
    ++_mountAttempts;
    _statusDetail = "TRYING SD MOUNT";
    // Do not turn a detected unplug (red) back to gray during unsuccessful
    // remount attempts: the user must see the latched error until recovery.
#if defined(TWATCH_S3)
    return false;   // no card slot; GPIO19/20 are the S3's USB pins
#endif
#if defined(CYD) && !defined(CYD32) && !defined(CYD35) && !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    // Classic 2.8: SD/FAT consumed ~16 KB on the user's SD-in boot,
    // leaving just 48 contiguous bytes and making the mesh crypto self-test
    // fail. SD is optional; enough RAM for radios/crypto is not.
    // Re-evaluate every actual mount attempt, including monitor RESCAN.
    const size_t sdHeap = ESP.getFreeHeap();
    const size_t sdLargest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (sdHeap < 45000u || sdLargest < 28000u) {
        _statusDetail = "SD DEFERRED - LOW RAM";
        Serial.printf("[sd] deferred: insufficient mount reserve heap=%lu largest=%lu\n",
                      (unsigned long)sdHeap, (unsigned long)sdLargest);
        return false;  // no allocation, no FAT mutation, no forced reboot
    }
#endif
    Serial.printf("[sd] mounting: heap %lu, largest block %lu\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
#if defined(FREENOVE35_N) || defined(FREENOVE_S3)
    // SDMMC needs internal DMA memory even with PSRAM available.
    const size_t internalFree=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    const size_t internalLargest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if (internalFree<20000u || internalLargest<8192u) {
        _statusDetail="SDMMC DEFERRED - LOW RAM";
        Serial.printf("[sdmmc] deferred internal=%lu largest=%lu\n",(unsigned long)internalFree,(unsigned long)internalLargest);
        return false;
    }
#endif
    if (!SdCardBackend::mount(SD_MAX_FILES)) {
        // Said out loud either way: a board with no card, or a card on the
        // wrong pins, ran exactly like one that was logging, and the only
        // way to tell was to pull the card and look.
        Serial.println("[sd] no card, or it did not answer: nothing will be logged");
        _ready = false;
        _statusDetail = "MOUNT FAILED";
        Serial.printf("[sd] mount failed: attempt %lu, card previously seen=%d\n",
                      (unsigned long)_mountAttempts, (int)_everMounted);
        return false;
    }
    Serial.printf("[sd] card mounted: %llu MB\n", (unsigned long long)(SQW_CARD.cardSize() >> 20));
    if (!SdCardBackend::SHARED_BUS && !SQW_SDMMC_BACKEND && !_retainedFs) {
        if (SdRecovery::capture(_retainedPdrv, _retainedFs)) {
            _retainedDetached = false;
            Serial.printf("[sd] retained FAT/VFS context on drive %u for hot swap\n",
                          (unsigned)_retainedPdrv);
        }
    }
    discardPending(); // never replay rows belonging to an old card
    _ready = true;
    _everMounted = true;
    _statusDetail = "SD READY";
    Theme::setSdStatus(Theme::SdStatus::READY);
    _lastFlush = millis();
    return true;
}

// A removed card can make SQW_CARD.open()/File.write()/File.close() wait for SPI
// timeouts. Repeated retry in the UI loop makes the whole device stutter.
// A failed flush therefore latches logging off until reboot. There is no
// reliable card-detect input on the supported CYDs; guessing that the card
// has been reinserted would reintroduce the stalls during normal scanning.
// Do not tear down and reallocate SDFS/VFS when the card is physically
// swapped. sdcard_unmount() only marks the registered disk uninitialized and
// detaches the logical FAT volume; it does NOT sdcard_uninit(), unregister
// /sd, or free the existing SDFS object. disk_initialize() then performs
// the full new-card handshake, and f_mount() reuses the retained FATFS.
bool SdLog::remountRetained() {
    if (!_retainedFs || !_retainedDetached) return false;
    const auto result=SdRecovery::remount(_retainedPdrv,_retainedFs);
    _statusDetail=result.status;
    if (!result.ok) return false;
    _retainedDetached=false;
    discardPending();
    _ready=true;
    _everMounted=true;
    Theme::setSdStatus(Theme::SdStatus::READY);
    _lastFlush=millis();
    Serial.println("[sd] hot reinsertion succeeded without VFS realloc");
    return true;
}

void SdLog::disableAfterIoFailure(const char* operation) {
    if (!_ready) return;
    ++_flushFailures;
    Serial.printf("[sd] %s failed; disabling writes until remount\n", operation);
    _ready = false;
    if (_retainedFs && !_retainedDetached) {
        SdRecovery::detach(_retainedPdrv);
        _retainedDetached=true;
        Serial.printf("[sd] hot-swap: kept VFS allocation for drive %u\n",
                      (unsigned)_retainedPdrv);
    }
    _statusDetail = "CARD REMOVED / IO FAILED";
    Theme::setSdStatus(Theme::SdStatus::ERROR);
    discardPending();
}

void SdLog::browseFault() {
    disableAfterIoFailure("browser I/O");
}



// Monitor once per few seconds in its own FreeRTOS task. No SD SPI
// transaction occurs in title-bar painting or the main animation loop.
// SD.readRAW() is the SDFS wrapper around a real 512-byte sector read:
// unlike SD.cardType()/cardSize(), it is NOT a cached presence flag.
void SdLog::monitorEntry(void* ctx) {
    SdLog* self = static_cast<SdLog*>(ctx);
#if SQW_SDMMC_BACKEND
    // Arduino 2.0.x SDMMC has no readRAW API. Check root directory access
    // and let actual append/browser errors detect removal as well.
    // Only this worker mounts/unmounts; no SPI probing or FAT VFS surgery.
    uint32_t healthAt = 0;
    for (;;) {
        const uint32_t signalled=ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(50));
        if (!self) continue;
        const SemaphoreHandle_t m=static_cast<SemaphoreHandle_t>(self->_ioMutex);
        if (!m || xSemaphoreTake(m,pdMS_TO_TICKS(150))!=pdTRUE) continue;
        self->serviceWritesLocked();
        const uint32_t healthNow = millis();
        if (!signalled && !self->_requestRescan && healthNow - healthAt < 5000u && self->_mountAttempts) {
            xSemaphoreGive(m); continue;
        }
        healthAt = healthNow;
        if (self->_ready && !self->_browsing) {
            File root=SQW_CARD.open("/");
            const bool ok=root && root.isDirectory();
            if (root) root.close();
            if (!ok) self->disableAfterIoFailure("SDMMC directory check");
        }
        if (!self->_ready) {
            // First attempt immediately, then a slow retry cadence; RESCAN
            // wakes the worker. Do not reserve storage memory before radios.
            static uint32_t lastTry=0;
            const uint32_t now=millis();
            if (signalled || self->_requestRescan || !self->_mountAttempts ||
                (uint32_t)(now-lastTry)>=15000u) {
                lastTry=now;
                self->_remounting=true;
                SD_MMC.end();
                self->begin();
                self->_remounting=false;
                self->_requestRescan=false;
            }
        }
        xSemaphoreGive(m);
    }
#else
    uint8_t* sector = static_cast<uint8_t*>(malloc(512));
    // Avoid repeated full SDFS allocations after a failed *first*
    // mount. Re-arm only after a physical absence is observed.
    bool coldCardPresenceLatched = false;
    uint32_t healthAt = 0;
    for (;;) {
        if (!self) { vTaskDelay(pdMS_TO_TICKS(2500)); continue; }
        // RESCAN interrupts the regular 2.5 second delay. It does not
        // call synchronous FAT/SPI APIs on the touchscreen/UI thread.
        const uint32_t signalled = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        const SemaphoreHandle_t m = static_cast<SemaphoreHandle_t>(self->_ioMutex);
        if (!m || xSemaphoreTake(m, pdMS_TO_TICKS(150)) != pdTRUE) continue;
        self->serviceWritesLocked();
        const uint32_t healthNow = millis();
        if (!signalled && !self->_requestRescan && healthNow - healthAt < 2500u) {
            xSemaphoreGive(m); continue;
        }
        healthAt = healthNow;
        // A failed presence-buffer allocation must not disable queued writes.
        // Retry only on the health cadence, not every 50 ms.
        if (!sector) sector = static_cast<uint8_t*>(malloc(512));
        if (!sector) { xSemaphoreGive(m); continue; }
        // A file browser can be open while a card is removed/reinserted.
        // Skip raw reads while browsing, but ALWAYS allow an offline remount.
        // The browser borrows the same mutex only around individual I/O.
        // R8: cold-boot with no SD used to stay offline until RESCAN,
        // because repeatedly calling SD.begin() without a card allocates
        // and frees a large FAT/VFS context. On the independent SPI CYDs,
        // probe physical presence via low-speed CMD0 ONLY (no FAT or VFS
        // allocations) every 2.5 seconds. First positive response triggers
        // the existing first-mount path; once it succeeds R7b's retained
        // FAT/VFS hot-swap takes over unchanged.
        //
        // If the first full mount fails with the card present, do NOT
        // repeatedly allocate/free VFS on a timer. An explicit RESCAN or
        // a confirmed absence followed by reinsertion permits another try.
        if (!self->_ready && !self->_everMounted &&
            !self->_requestRescan && !signalled) {
#if defined(CYD) && !defined(AWOK) && !defined(CYD35) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(TWATCH_S3)
            SdCardBackend::prepareDedicatedBus(false);
            const uint8_t coldAck = SdCardBackend::probeDedicated();
            if (coldAck != 0x01) {
                // No card: do not call SD.end(), SD.begin(), or f_mount().
                // Re-arm auto detect when the slot becomes empty again.
                coldCardPresenceLatched = false;
                self->_statusDetail = "SD OFFLINE - AUTO DETECT";
                xSemaphoreGive(m);
                continue;
            }
            if (coldCardPresenceLatched) {
                self->_statusDetail = "SD SEEN - TAP RESCAN";
                xSemaphoreGive(m);
                continue;
            }
            coldCardPresenceLatched = true;
            Serial.println("[sd] first SD insertion detected by CMD0; attempting initial mount");
#else
            // Shared-SPI variants retain their prior manual RESCAN policy.
            self->_statusDetail = "SD OFFLINE - TAP RESCAN";
            xSemaphoreGive(m);
            continue;
#endif
        }
        if (!self->_browsing || !self->_ready) {
            if (self->_ready) {
                const uint32_t started = millis();
                const bool ok = SD.readRAW(sector, 0);
                const uint32_t elapsed = (uint32_t)(millis() - started);
                if (!ok || elapsed >= 500u) {
                    self->disableAfterIoFailure(ok ? "SD health timeout" : "card removed");
                }
            } else {
                // When the card is put back, clear Arduino's stale disk
                // handle before mounting it again. Never do this inside
                // the frame or from the title-bar icon.
                self->_remounting = true;
                self->_statusDetail = "REINITIALIZING SD";
                // The old path called SD.end() on EVERY hot-remount,
                // freeing the FAT/VFS context and forcing another large
                // contiguous allocation amid active BLE/WiFi/display work.
                // A detached retained drive already owns its FAT context;
                // do NOT call SD.end() or SD.begin() for that drive.
                const bool retained = self->_retainedDetached &&
                                      self->_retainedFs != nullptr;
                if (!retained) SD.end();
#if defined(CYD) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(CYD35)
                // Reinitialize the dedicated SD bus only, never display SPI.
                SdCardBackend::prepareDedicatedBus(true);
                const uint8_t ack = SdCardBackend::probeDedicated();
                if (ack != 0x01) {
                    self->_remounting = false;
                    self->_statusDetail = ack == 0xFF ? "NO CMD0 RESPONSE" : "CMD0 REJECTED";
                    ++self->_probeFailures;
                    Serial.printf("[sd] remount probe FAILED: CMD0=0x%02X, count=%lu (no FAT attempt)\n",
                                  (unsigned)ack, (unsigned long)self->_probeFailures);
                    // Preserve the retained VFS context even if no card is
                    // in the slot. SPI is reinitialized on the next probe.
                    SPI.end();
                    self->_requestRescan = false;
                    xSemaphoreGive(m);
                    continue;
                }
                self->_statusDetail = "CMD0 OK; MOUNTING";
                Serial.println("[sd] remount probe: CMD0=0x01 (card SPI responsive)");
#endif
                bool mounted = retained
                    ? self->remountRetained()
                    : self->begin();
                if (!mounted && !retained) {
                    const auto repair=SdRecovery::diagnoseAndRepair(sector,SD_MAX_FILES);
                    self->_statusDetail=repair.status;
                    if (repair.ok) {
                        mounted=self->begin();
                        self->_statusDetail=mounted ? "SD READY (VFS REPAIRED)" : "VFS CLEARED; MOUNT FAIL";
                    }
                }
                self->_remounting = false;
                if (!mounted && (self->_requestRescan || signalled))
                    Serial.println("[sd] RESCAN attempted, SD still offline");
                self->_requestRescan = false;
            }
        }
        xSemaphoreGive(m);
    }
#endif // SQW_SDMMC_BACKEND
}

void SdLog::startMonitor() {
#if (defined(CYD) && !defined(TWATCH_S3)) || SQW_SDMMC_BACKEND
    if (SdCardBackend::SHARED_BUS) return;
    if (_monitorTask) return;
    if (!_ioMutex) _ioMutex = xSemaphoreCreateMutex();
    if (!_ioMutex) { Serial.println("[sd] monitor unavailable: no mutex"); return; }
    TaskHandle_t task = nullptr;
    if (xTaskCreatePinnedToCore(monitorEntry, "sd_presence", 4096, this, 1,
                                &task, 0) == pdPASS)
        _monitorTask = task;
    else Serial.println("[sd] monitor task allocation failed");
#if SQW_SDMMC_BACKEND
    if (_monitorTask) xTaskNotifyGive(static_cast<TaskHandle_t>(_monitorTask));
#endif
#endif
}

void SdLog::browseBegin() {
    // No SD operation here: opening the menu must not wait for a hot-unplug
    // SPI timeout in the worker. Each actual browser file operation takes
    // the mutex separately (try-lock, never blocks the display task).
    _browsing = true; // keep pending records when the browser opens
}
void SdLog::browseEnd() {
    _browsing = false;
}
bool SdLog::browseLock() {
    const SemaphoreHandle_t m = static_cast<SemaphoreHandle_t>(_ioMutex);
    return !m || xSemaphoreTake(m, 0) == pdTRUE;
}
void SdLog::discardQueuedFile(const char* path) {
    portENTER_CRITICAL(&sdQueueMux);
    const uint32_t n = _pending.erase(path);
    portEXIT_CRITICAL(&sdQueueMux);
    noteDropped(n);
}
void SdLog::browseUnlock() {
    const SemaphoreHandle_t m = static_cast<SemaphoreHandle_t>(_ioMutex);
    if (m) xSemaphoreGive(m);
}
bool SdLog::rescan() {
    // Do not manipulate SPI/FAT on the UI thread. The monitor wakes up
    // independently and makes the next remount attempt under its own lock.
    if (!_monitorTask && !SdCardBackend::SHARED_BUS) return false;
    _requestRescan = true;
    if (_monitorTask) xTaskNotifyGive(static_cast<TaskHandle_t>(_monitorTask));
    return true;
}

// File deletion deliberately replaces FAT formatting. It operates only on an
// already mounted card, using the same SQW_CARD.remove() path the browser verifies.
// It never touches the partition table, FAT geometry, NVS, or SPI registration.
//
// The parent uses a DIR iterator; openNextFile opens at most one FIL.
// Close both before deleting or descending; the VFS needs only one FILE
// slot. Re-open the parent each iteration to find the first remaining
// entry after delete.
static bool sdEraseDirectory(const char* folder, unsigned depth,
                             uint32_t& files, uint32_t& dirs,
                             char* failure, size_t failCap) {
    if (depth >= 12) {
        snprintf(failure, failCap, "TOO MANY FOLDER LEVELS");
        return false;
    }
    for (;;) {
        File parent = SQW_CARD.open(folder, FILE_READ);
        if (!parent || !parent.isDirectory()) {
            if (parent) parent.close();
            snprintf(failure, failCap, "CANNOT OPEN FOLDER");
            return false;
        }
        File item = parent.openNextFile();
        if (!item) {
            parent.close();
            return true; // all entries deleted, including nested folders
        }
        const char* rawName = item.name();
        const char* base = rawName ? strrchr(rawName, '/') : nullptr;
        base = base ? base + 1 : rawName;
        const bool isDir = item.isDirectory();
        char path[192];
        const bool safeName = base && *base && strcmp(base, ".") != 0 &&
                              strcmp(base, "..") != 0 && !strchr(base, '\\');
        const int n = safeName
            ? snprintf(path, sizeof path, "%s%s%s",
                       strcmp(folder, "/") == 0 ? "" : folder, "/", base)
            : -1;
        item.close();
        parent.close();
        if (!safeName || n <= 0 || (size_t)n >= sizeof path) {
            snprintf(failure, failCap, "INVALID OR LONG FILENAME");
            return false; // never use a truncated or synthetic path
        }
        if (isDir) {
            if (!sdEraseDirectory(path, depth + 1, files, dirs, failure, failCap))
                return false;
            if (!SQW_CARD.rmdir(path)) {
                snprintf(failure, failCap, "REMOVE FOLDER FAILED");
                Serial.printf("[sd wipe] rmdir failed: %s\n", path);
                return false;
            }
            ++dirs;
        } else {
            if (!SQW_CARD.remove(path)) {
                snprintf(failure, failCap, "DELETE FILE FAILED");
                Serial.printf("[sd wipe] remove failed: %s\n", path);
                return false;
            }
            ++files;
        }
        // A large card can take a while. Yield so the ESP32 watchdog and radio
        // tasks continue running instead of resetting during file deletion.
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

// Double-confirmed from the browser. A card with a broken/unmounted FAT
// volume cannot be wiped by SQW_CARD.remove(); request a computer reformat instead.
bool SdLog::wipeAllFiles() {
    const SemaphoreHandle_t m = static_cast<SemaphoreHandle_t>(_ioMutex);
    if (m && xSemaphoreTake(m, pdMS_TO_TICKS(500)) != pdTRUE) {
        snprintf(_wipeError, sizeof _wipeError, "SD BUSY - RETRY");
        return false;
    }
    struct Unlock { SemaphoreHandle_t m; ~Unlock() { if (m) xSemaphoreGive(m); } } unlock{m};
    if (!_browsing || !_ready) {
        snprintf(_wipeError, sizeof _wipeError, "INSERT / MOUNT SD FIRST");
        return false;
    }

    // Clear buffered rows: don't recreate a just-deleted log on the next
    // timer tick. A new detection may start a fresh file later, as expected.
    discardPending();
    _lastFlush = millis();

    uint32_t files = 0, dirs = 0;
    char failure[48] = {0};
    const bool ok = sdEraseDirectory("/", 0, files, dirs, failure, sizeof failure);
    if (!ok) {
        snprintf(_wipeError, sizeof _wipeError, "%s", failure);
        Serial.printf("[sd wipe] failed after %lu files, %lu dirs: %s\n",
                      (unsigned long)files, (unsigned long)dirs, failure);
        // Do not claim that nothing was deleted: the operation is NOT atomic.
        // Keep the mounted card available to the browser for inspection.
        return false;
    }
    snprintf(_wipeError, sizeof _wipeError, "%lu FILES, %lu FOLDERS",
             (unsigned long)files, (unsigned long)dirs);
    Serial.printf("[sd wipe] complete: %lu files, %lu folders deleted\n",
                  (unsigned long)files, (unsigned long)dirs);
    return true;
}

bool SdLog::enqueue(const char* path, SdPending::Kind kind, const char* row, size_t len) {
    portENTER_CRITICAL(&sdQueueMux);
    const bool online = _ready;
    const bool queued = online && _pending.push(path, kind, row, len);
    portEXIT_CRITICAL(&sdQueueMux);
    if (!queued) {
        noteDropped();
        if (!online) __atomic_fetch_add(&_offlineLines, 1u, __ATOMIC_RELAXED);
    }
    return queued;
}
void SdLog::discardPending() {
    portENTER_CRITICAL(&sdQueueMux);
    const uint32_t n = _pending.clear();
    portEXIT_CRITICAL(&sdQueueMux);
    __atomic_fetch_add(&_droppedLines, n, __ATOMIC_RELAXED);
}

// Shared POSIX append for all three existing file formats.
bool SdLog::writeBatch(const SdPending::Batch& batch) {
    char path[48];
    const int n = snprintf(path, sizeof path, "/sd%s", batch.path);
    if (n <= 0 || (size_t)n >= sizeof path) return false;
    const uint32_t started = millis();
    const int fd = ::open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd < 0) return false;
    bool ok = true;
    if (batch.kind != SdPending::DAILY) {
        struct stat st = {};
        ok = ::fstat(fd, &st) == 0;
        if (ok && st.st_size == 0) {
            const char* hdr = batch.kind == SdPending::EVIDENCE
                ? "timestamp,mode,type,mac,rssi,channel,name\n"
                : "timestamp,rssi,original_bytes,captured_bytes,ad_hex\n";
            const size_t len = strlen(hdr);
            ok = ::write(fd, hdr, len) == (ssize_t)len;
        }
    }
    const ssize_t written = ok ? ::write(fd, batch.data, batch.len) : -1;
    const int closed = ::close(fd);
    return ok && closed == 0 && written >= 0 &&
           SdIoPolicy::evaluate(true, batch.len, (size_t)written,
                               millis() - started) == SdIoPolicy::Verdict::OK;
}

bool SdLog::flushPendingLocked() {
    if (!_ready || _browsing) return true;
    SdPending::Batch batch;
    portENTER_CRITICAL(&sdQueueMux);
    const bool have = _pending.take(batch);
    portEXIT_CRITICAL(&sdQueueMux);
    if (!have) return true;
    _lastFlush = millis();
    if (!writeBatch(batch)) {
        __atomic_fetch_add(&_droppedLines, (uint32_t)batch.rows, __ATOMIC_RELAXED);
        disableAfterIoFailure("SD append");
        return false;
    }
    __atomic_fetch_add(&_writtenLines, (uint32_t)batch.rows, __ATOMIC_RELAXED);
    return true;
}

void SdLog::serviceWritesLocked() {
    if (!_ready || _browsing) return;
    portENTER_CRITICAL(&sdQueueMux);
    const size_t pending = _pending.used();
    portEXIT_CRITICAL(&sdQueueMux);
    const uint32_t elapsed = millis() - _lastFlush;
    if (pending && (elapsed >= 1000u || (pending >= WRITE_BUFFER_FLUSH_AT && elapsed >= 50u))) {
        if (flushPendingLocked()) {
            // One extra file batch only on the independent worker; shared
            // buses retain the previous single-append UI budget.
            if (_monitorTask) flushPendingLocked();
        }
    }
}

void SdLog::logEvent(const Detection& d) {
    if (!_ready) {
        noteDropped();
        __atomic_fetch_add(&_offlineLines, 1u, __ATOMIC_RELAXED);
        return;
    }
    char path[40], row[SdRow::ROW_MAX];
    const bool trusted = Clock::trusted();
    const uint32_t now = millis();
    if (!SdRow::fileName(path, sizeof path, trusted ? Clock::localDay() : 0)) {
        noteDropped(); return;
    }
#if defined(GPS_SUPPORT) || defined(CYD_GPS)
    const int n = SdRow::line(row, sizeof row, d, trusted ? Clock::nowEpoch() : 0,
                              now, &Gnss::fix(), Gnss::faked(), now);
#else
    const int n = SdRow::line(row, sizeof row, d, trusted ? Clock::nowEpoch() : 0,
                              now, nullptr, false, now);
#endif
    if (n > 0 && (size_t)n < sizeof row && row[n-1] == '\n')
        enqueue(path, SdPending::DAILY, row, (size_t)n);
    else noteDropped();
}

// One evidence file per watched/hunted MAC, or classified Evil Twin MAC.
// A successful evidence write is capped at one per target/type every five
// seconds. No radio callback ever invokes this method or touches SD.
void SdLog::logTargetEvidence(const Detection& d, bool watched, bool hunted) {
    const bool rogue = d.type == DetectionType::EVILTWIN;
    if (!watched && !hunted && !rogue) return;
    const uint32_t now = millis();
    struct Recent { uint32_t key, at; bool used; };
    static Recent recent[8] = {};
    uint32_t key = 2166136261u ^ (uint32_t)d.type ^ (rogue ? 0xEEu : watched ? 0x57u : 0x48u);
    for (uint8_t i = 0; i < 6; i++) key = (key ^ d.mac[i]) * 16777619u;
    Recent& slot = recent[key % 8];
    if (slot.used && slot.key == key && now - slot.at < 5000u) return;

    char path[40];
    snprintf(path, sizeof path,
             rogue ? "/evilportal-%02X%02X%02X%02X%02X%02X.log"
                   : "/scan-%02X%02X%02X%02X%02X%02X.log",
             d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5]);
    char ts[28];
    SdTimestamp::format(ts, sizeof ts, Clock::trusted(), Clock::nowEpoch(), now);
    char mac[18];
    snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X",
             d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5]);
    char safe[sizeof d.name] = {};
    SdRow::safeCopy(safe, sizeof safe, d.name);
    const char* mode = rogue ? "EVILTWIN" : watched && hunted ? "WATCH+HUNT"
                       : watched ? "WATCH" : "HUNT";
    char row[160];
    const int n = snprintf(row, sizeof row, "%s,%s,%s,%s,%d,%u,%s\n",
                           ts, mode, detectionTypeName(d.type), mac,
                           (int)d.rssi, (unsigned)d.channel, safe);
    if (n <= 0 || (size_t)n >= sizeof row) return;

    if (enqueue(path, SdPending::EVIDENCE, row, (size_t)n))
        slot = {key, now, true};
}

// Best-effort evidence from the bounded NimBLE mailbox. SD I/O never runs
// inside NimBLE callbacks. Exact duplicate payloads are paced for five seconds
// to limit flash churn and keep scanning/UI responsive.
void SdLog::logWatchAdvertisement(const uint8_t mac[6], const uint8_t* bytes,
                                   uint8_t len, uint16_t originalLen, int8_t rssi) {
    if (!mac || !bytes || len == 0 || len > 64) return;
    const uint32_t now = millis();
    static struct { uint32_t hash, at; bool used; } recent[8] = {};
    uint32_t hash = 2166136261u;
    for (uint8_t i = 0; i < 6; i++) hash = (hash ^ mac[i]) * 16777619u;
    for (uint8_t i = 0; i < len; i++) hash = (hash ^ bytes[i]) * 16777619u;
    hash = (hash ^ len) * 16777619u;
    hash = (hash ^ originalLen) * 16777619u;
    auto& slot = recent[hash % 8];
    if (slot.used && slot.hash == hash && now - slot.at < 5000u) return;

    char path[40];
    snprintf(path, sizeof path, "/watchadv-%02X%02X%02X%02X%02X%02X.log",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    char timestamp[28];
    SdTimestamp::format(timestamp, sizeof timestamp, Clock::trusted(), Clock::nowEpoch(), now);
    static const char hexDigits[] = "0123456789ABCDEF";
    char hex[129];
    for (uint8_t i = 0; i < len; i++) {
        hex[2 * i] = hexDigits[bytes[i] >> 4];
        hex[2 * i + 1] = hexDigits[bytes[i] & 0x0F];
    }
    hex[2 * len] = '\0';
    char row[210];
    const int n = snprintf(row, sizeof row, "%s,%d,%u,%u,%s\n",
                           timestamp, (int)rssi, (unsigned)originalLen, (unsigned)len, hex);
    if (n <= 0 || (size_t)n >= sizeof row) return;

    if (enqueue(path, SdPending::ADVERT, row, (size_t)n))
        slot = {hash, now, true};
}

// Duress wipe only touches exact application-owned file patterns. It never
// deletes a human's file such as scan-notes.log.
static bool isOwnedEvidenceFilename(const char* name, const char* prefix) {
    const size_t p = strlen(prefix);
    if (strncmp(name, prefix, p) != 0 || strlen(name) != p + 12u + 4u) return false;
    for (size_t i = 0; i < 12u; i++) {
        const char c = name[p + i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
    }
    return strcmp(name + p + 12u, ".log") == 0;
}

void SdLog::wipe() {
    if (!_ready || _browsing) return;
    const SemaphoreHandle_t m = static_cast<SemaphoreHandle_t>(_ioMutex);
    if (m && xSemaphoreTake(m, portMAX_DELAY) != pdTRUE) return;
    // RAII releases mutex through every exit from this multi-pass wipe.
    struct Unlock { SemaphoreHandle_t sem; ~Unlock() { if (sem) xSemaphoreGive(sem); } } unlock{m};

    // A wipe means "forget it", including rows not yet committed to the card.
    // Never flush these first or a detection queued just before a duress wipe
    // would be written immediately before the files are deleted.
    discardPending();
    _lastFlush = millis();

    // Walk the root and remove every file this firmware writes. Names are
    // /squachwatch-YYYYMMDD.log; matching on the prefix takes them all rather
    // than only today's, which is the whole point of a wipe.
    File dir = SQW_CARD.open("/");
    if (!dir) return;
    dir.close();

    // Collect then remove in bounded batches. A card can hold far more than
    // sixteen daily logs; the old one-batch implementation left older files
    // behind during a security/duress wipe.
    for (;;) {
        char victims[16][40];
        int n = 0;
        File pass = SQW_CARD.open("/");
        if (!pass) break;
        for (File f = pass.openNextFile(); f && n < 16; f = pass.openNextFile()) {
            const char* nm = f.name();
            const char* base = nm;
            for (const char* p = nm; *p; p++) if (*p == '/') base = p + 1;
            if (strncmp(base, "squachwatch-", 12) == 0 ||
                isOwnedEvidenceFilename(base, "scan-") ||
                isOwnedEvidenceFilename(base, "evilportal-") ||
                isOwnedEvidenceFilename(base, "watchadv-")) {
                snprintf(victims[n], sizeof victims[n], "/%s", base);
                n++;
            }
            f.close();
        }
        pass.close();
        if (!n) break;
        int removed = 0;
        for (int i = 0; i < n; i++) if (SQW_CARD.remove(victims[i])) removed++;
        if (!removed) break;
    }
}

void SdLog::tick() {
    // Safe serialized fallback on shared-bus boards and if task allocation fails.
    // No concurrent display/card operations on those boards.
#if (defined(CYD) && !defined(TWATCH_S3)) || SQW_SDMMC_BACKEND
    // On the classic boot path the optional worker may be deferred to protect
    // mesh memory. Retry when the same measured reserve becomes available.
    static uint32_t workerRetryAt = 0;
    const uint32_t workerNow = millis();
    if (!_monitorTask && !SdCardBackend::SHARED_BUS &&
        workerNow - workerRetryAt >= 10000u) {
        workerRetryAt = workerNow;
        if (ESP.getFreeHeap() >= 24000u &&
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 12000u)
            startMonitor();
    }
#endif
    if (!_monitorTask) {
        // A manual RESCAN on shared SPI is serialized with display/touch,
        // rather than allowing a concurrent monitor to change the bus pins.
        if (SdCardBackend::SHARED_BUS && _requestRescan && !_ready) {
            _requestRescan=false;
            _remounting=true;
            SdCardBackend::end();
            begin();
            _remounting=false;
        }
        serviceWritesLocked();
    }
    static uint32_t reportAt = 0;
    const uint32_t now = millis();
    if (now - reportAt >= 60000u) {
        reportAt = now;
        Serial.printf("[sd] written=%lu dropped=%lu offline=%lu\n",
            (unsigned long)__atomic_load_n(&_writtenLines, __ATOMIC_RELAXED),
            (unsigned long)droppedLines(),
            (unsigned long)__atomic_load_n(&_offlineLines, __ATOMIC_RELAXED));
    }
}
