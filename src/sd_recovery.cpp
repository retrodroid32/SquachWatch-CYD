// Isolate legacy Arduino-ESP32 / FatFs implementation details.
// Keep the validated retained-volume path. Verbose differential diagnostics
// are enabled explicitly by SQW_SD_DETAILED_DIAG; recovery remains active.
#include "sd_recovery.h"
#include "sd_card_backend.h"
#include <sd_diskio.h>
#include <ff.h>
#include <diskio.h>
#include <esp_vfs_fat.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <stdlib.h>
#include <string.h>
#ifdef SQW_SD_DETAILED_DIAG
#define SD_DIAG(...) Serial.printf(__VA_ARGS__)
#else
#define SD_DIAG(...) ((void)0)
#endif
namespace SdRecovery {
#if defined(CYD) && !defined(AWOK) && !defined(CYD35) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(TWATCH_S3) && !defined(NM_CYD_C5)
#define SQW_RETAIN_FAT 1
#else
#define SQW_RETAIN_FAT 0
#endif
bool capture(uint8_t& drive, void*& saved) {
#if SQW_RETAIN_FAT
    if (saved) return true;
    for (uint8_t pd=0; pd<FF_VOLUMES; ++pd) {
        if (sdcard_type(pd)==CARD_NONE) continue;
        char name[3]={char('0'+pd), ':', 0};
        FATFS* fs=nullptr; DWORD freeClusters=0;
        if (f_getfree(name,&freeClusters,&fs)==FR_OK && fs) {
            drive=pd; saved=fs; return true;
        }
    }
#endif
    return false;
}
void detach(uint8_t drive) {
#if SQW_RETAIN_FAT
    if (drive<FF_VOLUMES) sdcard_unmount(drive);
#endif
}
Result remount(uint8_t drive, void* fs) {
#if SQW_RETAIN_FAT
    if (!fs || drive>=FF_VOLUMES) return {false,"SD RETAINED FAT FAIL"};
    const DSTATUS state=disk_initialize(drive);
    if (state & STA_NOINIT) return {false,"SD REINSERT INIT FAILED"};
    char name[3]={char('0'+drive), ':', 0};
    const FRESULT fr=f_mount(static_cast<FATFS*>(fs),name,1);
    if (fr==FR_OK) return {true,"SD READY (REUSED VFS)"};
    sdcard_unmount(drive);
    return {false,fr==FR_NO_FILESYSTEM ? "SD FAT NOT RECOGNIZED"
               : fr==FR_NOT_READY ? "SD CARD NOT READY" : "SD RETAINED FAT FAIL"};
#else
    (void)drive; (void)fs; return {false,"SD RETAINED FAT UNAVAILABLE"};
#endif
}
// R9 post-failure differential diagnosis, performed only when the ordinary
// Arduino SDFS mount fails AFTER the physical CMD0 probe answered 0x01.
// The Arduino core's SD.begin() returns the same false for failures in
// card initialization, sector reads, FAT and VFS registration. The former
// "CMD0 OK; FAT MOUNT FAIL" label falsely blamed FAT for all four.
//
// This probe registers exactly the CYD SD CS/SPI as a TEMPORARY diskio drive,
// initializes it through the pinned Arduino-ESP32 SD driver's own dispatch,
// reads sector zero, mounts that SAME raw drive read-only via FatFs, unmounts
// it again, then unregisters the temporary drive. No writes or formatting.
// SD SPI and FS operations are serialized by the worker's _ioMutex.
// Returns a durable literal for rendering by the UI without a live buffer.
static const char* diagnose(uint8_t* sector) {
#if SQW_RETAIN_FAT
    const uint8_t pdrv = sdcard_init(SdCardBackend::CS, &SPI, 4000000);
    if (pdrv == 0xFF || pdrv >= FF_VOLUMES || pdrv > 9) {
        SD_DIAG("[sd diag] raw driver registration FAILED: pdrv=%u\n", (unsigned)pdrv);
        return "RAW DRIVER REGISTER FAIL";
    }
    const DSTATUS status = disk_initialize(pdrv);
    SD_DIAG("[sd diag] physical disk_initialize(pdrv=%u) status=0x%02X\n",
                  (unsigned)pdrv, (unsigned)status);
    const char* stage = nullptr;
    if (status & STA_NOINIT) {
        stage = "SD FULL INIT FAILED";
    } else if (disk_read(pdrv, sector, 0, 1) != RES_OK) {
        stage = "SD SECTOR READ FAILED";
        SD_DIAG("[sd diag] sector 0 read FAILED\n");
    } else {
        // Read-only FAT test: f_mount() may read metadata but does not
        // format or alter the user card. Unregister it before leaving.
        FATFS* fs = static_cast<FATFS*>(calloc(1, sizeof(FATFS)));
        if (!fs) {
            stage = "FAT TEST NO MEMORY";
        } else {
            const char drive[3] = {char('0' + pdrv), ':', '\0'};
            const FRESULT fr = f_mount(fs, drive, 1);
            SD_DIAG("[sd diag] raw f_mount(%s) result=%d, MBR/boot signature=%02X%02X\n",
                          drive, (int)fr, (unsigned)sector[511], (unsigned)sector[510]);
            if (fr == FR_OK)
                stage = "FAT OK; VFS MOUNT FAIL";
            else if (fr == FR_NO_FILESYSTEM)
                stage = "FAT NOT RECOGNIZED";
            else if (fr == FR_DISK_ERR || fr == FR_NOT_READY)
                stage = "FAT READ/READY ERROR";
            else
                stage = "FAT MOUNT ERROR";
            // Avoid unregistering the diskio driver while the temporary
            // FatFs instance is still registered. This never calls mkfs.
            f_mount(nullptr, drive, 0);
            free(fs);
        }
    }
    sdcard_uninit(pdrv);
    return stage ? stage : "MOUNT DIAG UNKNOWN";
#else
    (void)sector;
    return "SD MOUNT FAILED";
#endif
}


Result diagnoseAndRepair(uint8_t* sector, uint8_t maxFiles) {
#if SQW_RETAIN_FAT
    if (SdCardBackend::SHARED_BUS || SQW_SDMMC_BACKEND || !sector)
        return {false,"SD MOUNT FAILED"};
    const char* stage=diagnose(sector);
    if (strcmp(stage,"FAT OK; VFS MOUNT FAIL")!=0) return {false,stage};
    // Retain the prior orphan verification. Never unregister a live volume.
    FATFS* probeFs=nullptr;
    const esp_err_t reg=esp_vfs_fat_register("/sd","0:",maxFiles,&probeFs);
    if (reg==ESP_ERR_INVALID_STATE) {
        if (SD.cardType()!=CARD_NONE) return {false,"VFS OWNED - NO CLEANUP"};
        const esp_err_t cleared=esp_vfs_fat_unregister_path("/sd");
        return {cleared==ESP_OK, cleared==ESP_OK ? "VFS CLEARED" : "VFS CLEANUP FAILED"};
    }
    if (reg==ESP_OK) {
        const esp_err_t unreg=esp_vfs_fat_unregister_path("/sd");
        return {false,unreg==ESP_OK ? "VFS PATH FREE; SD FAIL" : "VFS PROBE CLEANUP FAIL"};
    }
    return {false,reg==ESP_ERR_NO_MEM ? "SD 1-FILE ALLOC FAILED" : "VFS PROBE ERROR"};
#else
    (void)sector; (void)maxFiles;
    return {false,"SD MOUNT FAILED"};
#endif
}
} // namespace SdRecovery
