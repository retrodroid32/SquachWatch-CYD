// SquachWatch-CYD -- HEAP PROBE. See include/heap_probe.h.
#include "heap_probe.h"
#if SQW_HEAP_PROBE
#include <Arduino.h>
#include <esp_heap_caps.h>

namespace HeapProbe {

static bool        s_on       = false;
static bool        s_reported = false;
static const char* s_lastOk   = "start";

void on(bool yes) {
    if (yes && !s_on) s_lastOk = "probe on";
    s_on = yes;
}

void at(const char* where) {
    if (!s_on || s_reported) return;
    // PSRAM is where the damage was found; internal is cheap to check too.
    const bool ext = heap_caps_check_integrity(MALLOC_CAP_SPIRAM, false);
    const bool in  = heap_caps_check_integrity(MALLOC_CAP_INTERNAL, false);
    if (ext && in) { s_lastOk = where; return; }
    s_reported = true;
    Serial.printf("\n[heap] DAMAGED (%s%s): found at \"%s\", whole at \"%s\"\n",
                  ext ? "" : "PSRAM ", in ? "" : "internal", where, s_lastOk);
    // Again with the details: the address of the bad block.
    if (!ext) heap_caps_check_integrity(MALLOC_CAP_SPIRAM, true);
    if (!in)  heap_caps_check_integrity(MALLOC_CAP_INTERNAL, true);
    Serial.flush();
}

void noteAlloc(const char* what, const void* p, unsigned size) {
    Serial.printf("[heap] %s at %p, %u bytes\n", what, p, size);
}

}  // namespace HeapProbe
#endif
