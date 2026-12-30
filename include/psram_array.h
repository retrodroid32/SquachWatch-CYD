// SquachWatch-CYD (fork) -- a table kept in PSRAM on the boards that have it.
//
//   static SQW_PSRAM_ARRAY(Node, s_nodes, CAP);
//
// On an ESP32 with PSRAM this is a reference to an array made in PSRAM at
// start-up (zeroed, as a static one would be), so sizeof, range-for and [i]
// all still work. Everywhere else it is the plain static array it was.
// For plain-data types only: no constructor runs.
//
// Why (TRIAL-55): the Freenove 3.5" ran out of internal RAM with its radios
// up (SDMMC DEFERRED - LOW RAM 5K/4K), and the LoRa tables alone held
// 23 KB of it on a board that, without the add-on, never uses them.
#pragma once
#include <stddef.h>
#include <stdlib.h>

#if defined(ESP32) && defined(BOARD_HAS_PSRAM) && !defined(SQUACHSIM)
#include <esp_heap_caps.h>
template <typename T, size_t N>
T (&sqwPsramArray())[N] {
    void* p = heap_caps_calloc(N, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = calloc(N, sizeof(T));
    if (!p) abort();
    return *reinterpret_cast<T (*)[N]>(p);
}
#define SQW_PSRAM_ARRAY(T, name, N) T (&name)[N] = sqwPsramArray<T, N>()
#else
#define SQW_PSRAM_ARRAY(T, name, N) T name[N]
#endif
