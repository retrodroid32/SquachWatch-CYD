// SquachWatch-CYD -- HEAP PROBE: find where the heap gets damaged.
//
// The Freenove 3.5 resets during HUMAN SENSING with the heap's own walk
// faulting on a damaged block header in PSRAM (LoadProhibited inside
// tlsf_walk_pool, from heap_caps_get_largest_free_block, 2026-12-01). The
// probe checks the heap at named points in the loop while sensing runs; the
// first check that fails prints where it was found and the last point it was
// still whole, so the next crash log names the code between the two.
// S3 boards only; nothing anywhere else.
#pragma once
#if defined(ESP_PLATFORM)
#include <sdkconfig.h>   // CONFIG_IDF_TARGET_*, whatever was included first
#endif

// Off: the sensing crash turned out to be the Wi-Fi driver's (upstream
// crashes the same; see promiscOn in sense_cyd.cpp). Set SQW_HEAP_PROBE_ON to
// bring the probe back for a hunt.
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SQW_HEAP_PROBE_ON)
#define SQW_HEAP_PROBE 1
#else
#define SQW_HEAP_PROBE 0
#endif

namespace HeapProbe {
#if SQW_HEAP_PROBE
void on(bool yes);               // checks run only while on
void at(const char* where);      // check here
void noteAlloc(const char* what, const void* p, unsigned size);   // console line with the address
void watchAfter(const void* p);  // watch the two heap blocks after this allocation
#else
inline void on(bool) {}
inline void at(const char*) {}
inline void noteAlloc(const char*, const void*, unsigned) {}
inline void watchAfter(const void*) {}
#endif
}
