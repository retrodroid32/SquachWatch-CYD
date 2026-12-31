// SquachWatch-CYD -- HEAP PROBE. See include/heap_probe.h.
#include "serial_flush.h"
#include "heap_probe.h"
#if SQW_HEAP_PROBE
#include <Arduino.h>
#include <esp_heap_caps.h>
#if __has_include(<esp_cpu.h>)
#include <esp_cpu.h>
#endif
#if __has_include(<soc/cpu.h>)
#include <soc/cpu.h>
#endif
#ifndef ESP_WATCHPOINT_STORE
#define ESP_WATCHPOINT_STORE 0x80000000
#endif

namespace HeapProbe {

static bool        s_on       = false;
static bool        s_reported = false;
static const char* s_lastOk   = "start";

// ---- the block after a known allocation ------------------------------------
// TRIAL-3 (2026-12-01): every crash was the heap header of the block two
// after the sensing spectrum (0x3d8535ec on that board), overwritten with
// what looks like 8-bit IQ pairs. The full heap check could not report it --
// it crashed on the same header, so the backtraces only said WHEN. This
// watches those two headers directly, without walking the heap: a change
// prints where it was seen and the bytes around it, and once they have held
// still long enough a hardware watchpoint goes on the second one, on both
// cores, so the next write to it stops the board with the WRITER's backtrace.
//
// The allocator is TLSF: a block's size word sits 4 bytes before its user
// pointer (low 2 bits are flags), and the next block's size word sits right
// after the user area.
static volatile uint32_t* s_hdr2 = nullptr;   // size word of the block after it
static volatile uint32_t* s_hdr3 = nullptr;   // size word of the one after that
static uint32_t s_v2 = 0, s_v3 = 0;
static uint16_t s_still = 0, s_changes = 0;
static bool     s_watching = false;

static void dumpAround(const char* why, const char* where) {
    Serial.printf("[heap] %s at \"%s\" (whole at \"%s\"): size words %08lx (was %08lx) at %p, %08lx (was %08lx) at %p\n",
                  why, where, s_lastOk, (unsigned long)*s_hdr2, (unsigned long)s_v2, (void*)s_hdr2,
                  (unsigned long)*s_hdr3, (unsigned long)s_v3, (void*)s_hdr3);
    const uint8_t* p = (const uint8_t*)s_hdr2 - 8;
    for (int row = 0; row < 6; row++) {
        Serial.printf("[heap]   %p:", (const void*)(p + row * 16));
        for (int i = 0; i < 16; i++) Serial.printf(" %02x", p[row * 16 + i]);
        Serial.println();
    }
    serialFlush();
}

static bool sane(uint32_t v) { return (v & ~3u) >= 12 && (v & ~3u) < 0x800000; }

static void setWatch(void* adr) {
#if __has_include(<esp_cpu.h>)
    if (adr) esp_cpu_set_watchpoint(0, adr, 4, ESP_WATCHPOINT_STORE);
    else     esp_cpu_clear_watchpoint(0);
#else
    (void)adr;
#endif
}
static void watchTask(void* adr) { setWatch(adr); vTaskDelete(nullptr); }
static void watchBothCores(void* adr) {
    setWatch(adr);   // this core
    xTaskCreatePinnedToCore(watchTask, "hpwatch", 2048, adr, 20, nullptr, xPortGetCoreID() ? 0 : 1);
    delay(5);
}

void watchAfter(const void* p) {
    if (!p) return;
    const uint8_t* u = (const uint8_t*)p;
    const uint32_t sz1 = *(const uint32_t*)(u - 4) & ~3u;
    s_hdr2 = (volatile uint32_t*)(u + sz1);
    const uint32_t sz2 = *s_hdr2 & ~3u;
    if (!sane(*s_hdr2)) { s_hdr2 = nullptr; return; }
    s_hdr3 = (volatile uint32_t*)(u + sz1 + 4 + sz2);
    s_v2 = *s_hdr2; s_v3 = *s_hdr3;
    s_still = 0; s_changes = 0; s_watching = false;
    Serial.printf("[heap] watching the blocks after %p: next %p, %lu bytes, %s; then %p\n",
                  p, (const void*)(s_hdr2 + 1), (unsigned long)sz2, (s_v2 & 1) ? "free" : "in use",
                  (const void*)(s_hdr3 + 1));
}

void on(bool yes) {
    if (yes && !s_on) s_lastOk = "probe on";
    if (!yes && s_on) {
        if (s_watching) watchBothCores(nullptr);
        s_watching = false; s_hdr2 = s_hdr3 = nullptr;
    }
    s_on = yes;
}

void at(const char* where) {
    if (!s_on || s_reported) return;
    if (s_hdr2) {
        const uint32_t v2 = *s_hdr2, v3 = *s_hdr3;
        if (!sane(v2) || !sane(v3)) {
            dumpAround("DAMAGED next to the spectrum", where);
            s_reported = true;
            return;
        }
        if (v2 != s_v2 || v3 != s_v3) {
            if (s_changes < 12) { s_changes++; dumpAround("changed (the heap may have done this)", where); }
            s_v2 = v2; s_v3 = v3; s_still = 0;
        } else if (!s_watching && ++s_still >= 400) {
            s_watching = true;
            Serial.printf("[heap] still for 400 checks: hardware watch on %p, both cores\n", (void*)s_hdr3);
            serialFlush();
            watchBothCores((void*)s_hdr3);
        }
    }
    // The full walk; it faults on a broken header rather than reporting it,
    // which still names the window in the backtrace.
    const bool ext = heap_caps_check_integrity(MALLOC_CAP_SPIRAM, false);
    const bool in  = heap_caps_check_integrity(MALLOC_CAP_INTERNAL, false);
    if (ext && in) { s_lastOk = where; return; }
    s_reported = true;
    Serial.printf("\n[heap] DAMAGED (%s%s): found at \"%s\", whole at \"%s\"\n",
                  ext ? "" : "PSRAM ", in ? "" : "internal", where, s_lastOk);
    if (!ext) heap_caps_check_integrity(MALLOC_CAP_SPIRAM, true);
    if (!in)  heap_caps_check_integrity(MALLOC_CAP_INTERNAL, true);
    serialFlush();
}

void noteAlloc(const char* what, const void* p, unsigned size) {
    Serial.printf("[heap] %s at %p, %u bytes\n", what, p, size);
}

}  // namespace HeapProbe
#endif
