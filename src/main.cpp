// SquachWatch-CYD — main firmware
// Wires the state machine (DESIGN.md §9) across the UI modules
// and the DetectionEngine.

#include <Arduino.h>
#include <type_traits>
#include "serial_flush.h"
#include <SPI.h>
#include <Wire.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>
#include <Preferences.h>  // AWOK's own per-rotation touch-cal storage; see the AWOK block below pollTouch()'s globals
#include <esp_heap_caps.h>   // heap_caps_get_largest_free_block() -- diagnostics screen
#include <esp_system.h>      // esp_reset_reason() -- diagnostics screen
// The core dump's own summary -- which task, and where. The emulator has
// neither header, and nothing to summarise.
#if __has_include(<esp_core_dump.h>)
#include <esp_core_dump.h>
#include <esp_ota_ops.h>
#define HAVE_COREDUMP_SUMMARY (CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF)
#else
#define HAVE_COREDUMP_SUMMARY 0
#endif
// The whole NVS store, for a wipe that really erases -- see physicalNvsWipe().
// The emulator has no flash and gets the logical wipe instead.
#if __has_include(<nvs_flash.h>)
#include <nvs_flash.h>
#include <nvs.h>
#include <string>
#include <vector>
#define HAVE_NVS_ERASE 1
#else
#define HAVE_NVS_ERASE 0
#endif
#include <esp_heap_caps.h>
#include "ui_diagnostics.h"   // CrashReport, used by the breadcrumb below
#include "blackbox.h"
#include "ui_bingo.h"
#include "bingo.h"
#include "dex.h"
#include "ui_dex.h"
#include "regulars.h"
#include "notices.h"
#include "pet.h"              // native companion touch/throw gestures
#include "theme.h"            // the crash card on the splash
#include "privacy.h"
#include "clock.h"
#include "info_card.h"
// Opening the ALERT screen from a manual scan row (RAW SCAN / terminal): a
// Freenove 3.5" feature. It used to share SQW_INFO_CARD with the card.
#if defined(FREENOVE35_N)
#define SQW_SCAN_ALERT 1
#else
#define SQW_SCAN_ALERT 0
#endif
#if defined(FREENOVE35_N)
#include "december.h"
#endif
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
#include "gps_runtime.h"
#endif

// Written every second, read once on the next boot. RTC_NOINIT_ATTR is the
// point: it survives a software reset WITHOUT being zeroed on the way back
// up, which is exactly what a post-mortem needs and what a normal static
// cannot do. The magic is how we tell a real breadcrumb from whatever was in
// RTC RAM after a cold boot.
static const uint32_t CRUMB_MAGIC = 0x5175A0FEu;
RTC_NOINIT_ATTR static struct {
    uint32_t magic;
    uint32_t uptimeMs;
    uint32_t heapFree;
    uint32_t heapBlock;
    uint32_t lifetime;
    uint8_t  screen;
} g_crumb;
// Why this boot happened, for the black box's boot record.
static esp_reset_reason_t g_resetReason = ESP_RST_UNKNOWN;

// Snapshotted at boot, before the live breadcrumb starts overwriting it.
static CrashReport g_lastCrash = {};

// A wipe restarts the board -- see performWipe() -- and this says how it is to
// come back: unlocked and straight to the main screen after a duress PIN or a
// forgotten-PIN wipe, so the unlock looks like an unlock; locked after the
// tenth wrong guess. RTC RAM survives the restart and nothing else, and it is
// only believed after a software reset, never after a power-on.
static const uint32_t WIPEBOOT_MAGIC = 0x57A1E000u;
enum class WipeBoot : uint8_t { NONE, UNLOCKED, LOCKED };
RTC_NOINIT_ATTR static uint32_t g_wipeBoot;
// The boot update check ran and the frame buffer then failed to allocate:
// restart once without the check rather than run on with no frame buffer.
// Same RTC-memory shape as the wipe flag, and believed only after a software
// reset.
static const uint32_t CHKSKIP_MAGIC = 0x5C1BB00Cu;
RTC_NOINIT_ATTR static uint32_t g_bootCheckSkip;
static bool takeBootCheckSkip() {
    const uint32_t v = g_bootCheckSkip;
    g_bootCheckSkip = 0;
    return esp_reset_reason() == ESP_RST_SW && v == CHKSKIP_MAGIC;
}
#if defined(TWATCH_S3)
// The watch's radio self-heal: how many restarts in a row it has made because
// it heard nothing at all. Same RTC-memory shape as the flags above: a magic
// in the top bits, believed only after the heal's own deep-sleep wake (or a
// software reset, the older way). See
// twatchRadioHealTick().
static const uint32_t HEAL_MAGIC = 0x4EA10000u;
RTC_NOINIT_ATTR static uint32_t g_healWord;
static uint8_t s_healCount = 0;   // this boot's view of it, read once in setup
static void takeHealCount() {
    const uint32_t v = g_healWord;
    g_healWord = 0;
    s_healCount = ((esp_reset_reason() == ESP_RST_DEEPSLEEP || esp_reset_reason() == ESP_RST_SW) && (v & 0xFFFF0000u) == HEAL_MAGIC) ? (uint8_t)(v & 0xFF) : 0;
}
#endif
static WipeBoot takeWipeBoot() {
    const uint32_t v = g_wipeBoot;
    g_wipeBoot = 0;
    if (esp_reset_reason() != ESP_RST_SW) return WipeBoot::NONE;
    if ((v & 0xFFFFFF00u) != WIPEBOOT_MAGIC) return WipeBoot::NONE;
    const uint8_t m = (uint8_t)(v & 0xFF);
    if (m == (uint8_t)WipeBoot::UNLOCKED) return WipeBoot::UNLOCKED;
    if (m == (uint8_t)WipeBoot::LOCKED)   return WipeBoot::LOCKED;
    return WipeBoot::NONE;
}

static void crashReportInit() {
    const esp_reset_reason_t r = esp_reset_reason();
#if defined(TWATCH_S3)
    takeHealCount();
#endif
    g_resetReason = r;
    const bool panicked = (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT ||
                           r == ESP_RST_TASK_WDT || r == ESP_RST_WDT);
    // A magic that survived with garbage behind it -- 31 days up and 20 MB
    // free, on a photo -- is RTC RAM that half-survived a power dip.
    if (g_crumb.magic == CRUMB_MAGIC &&
        (g_crumb.uptimeMs > 30UL * 24 * 3600 * 1000 || g_crumb.heapFree > 400000)) g_crumb.magic = 0;
    if (panicked && g_crumb.magic == CRUMB_MAGIC) {
        g_lastCrash.valid     = true;
        g_lastCrash.uptimeMs  = g_crumb.uptimeMs;
        g_lastCrash.heapFree  = g_crumb.heapFree;
        g_lastCrash.heapBlock = g_crumb.heapBlock;
        g_lastCrash.lifetime  = g_crumb.lifetime;
        g_lastCrash.screen    = g_crumb.screen;
    }
#if HAVE_COREDUMP_SUMMARY
    // The resets that write a core dump are the panics and the two watchdogs
    // that panic -- not the RTC watchdog, after which the dump in flash is an
    // earlier crash's. The summary is what the esp-coredump tool leads with.
    if (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT) {
        // On the stack: it is read once, here, and ~200 bytes of BSS for
        // the life of the board would be paying for it forever.
        esp_core_dump_summary_t s;
        if (esp_core_dump_get_summary(&s) == ESP_OK) {
            g_lastCrash.haveDump = true;
            strncpy(g_lastCrash.task, s.exc_task, sizeof g_lastCrash.task - 1);
            g_lastCrash.task[sizeof g_lastCrash.task - 1] = '\0';
            g_lastCrash.pc    = s.exc_pc;
            g_lastCrash.cause = s.ex_info.exc_cause;
            g_lastCrash.vaddr = s.ex_info.exc_vaddr;
            // The backtrace usually starts at the faulting PC itself; the
            // frames above it are the ones worth the screen space.
            uint32_t i = (s.exc_bt_info.depth && s.exc_bt_info.bt[0] == s.exc_pc) ? 1 : 0;
            uint8_t  n = 0;
            for (; i < s.exc_bt_info.depth && i < 16 && n < 4; i++) g_lastCrash.bt[n++] = s.exc_bt_info.bt[i];
            g_lastCrash.btN = n;
            char running[APP_ELF_SHA256_SZ] = { 0 };
            esp_ota_get_app_elf_sha256(running, sizeof running);
            g_lastCrash.dumpOlder =
                strncmp((const char*)s.app_elf_sha256, running, sizeof running - 1) != 0;
        }
    }
#endif
    g_crumb.magic = CRUMB_MAGIC;
}

// Once a second is plenty: this is for telling a slow heap death from a
// sudden one, and a second's resolution answers that.
static void crashCrumbTick(uint32_t now, uint32_t lifetime, uint8_t screen) {
    static uint32_t last = 0;
    if (now - last < 1000) return;
    last = now;
    g_crumb.uptimeMs  = now;
    g_crumb.heapFree  = ESP.getFreeHeap();
    g_crumb.heapBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    g_crumb.lifetime  = lifetime;
    g_crumb.screen    = screen;
}

// The crash, on the splash. DIAGNOSTICS has shown the last crash since
// v1.7.x, and a user in a boot loop cannot reach DIAGNOSTICS: the board
// dies before the menu. So on a boot after a panic the splash holds for
// nine seconds with the same lines in a box at the bottom, and a photo of
// the splash is the bug report.
static bool crashCardWanted() { return g_lastCrash.valid || g_lastCrash.haveDump; }
static const char* resetReasonName();
static void drawCrashCard(TFT_eSPI& t, int physicalW = 0, int physicalH = 0) {
    const int w = physicalW > 0 ? physicalW : t.width();
    const int h = physicalH > 0 ? physicalH : t.height();
    const int lines = 1 + (g_lastCrash.haveDump ? 2 : (g_lastCrash.valid ? 1 : 0));
    const int bh = 8 + lines * 11;
    const int y0 = h - bh - 4;
    t.fillRoundRect(4, y0, w - 8, bh, 4, Theme::BG);
    t.drawRoundRect(4, y0, w - 8, bh, 4, Theme::RED);
    t.setTextSize(1);
    t.setTextWrap(false);
    t.setTextColor(Theme::RED, Theme::BG);
    int y = y0 + 4;
    char line[64];
    if (g_lastCrash.valid)
        snprintf(line, sizeof line, "LAST CRASH: %lum%02lus up, %lu free, %lu block",
                 (unsigned long)(g_lastCrash.uptimeMs / 60000), (unsigned long)((g_lastCrash.uptimeMs / 1000) % 60),
                 (unsigned long)g_lastCrash.heapFree, (unsigned long)g_lastCrash.heapBlock);
    else
        snprintf(line, sizeof line, "LAST RESET: %s", resetReasonName());
    t.setCursor(10, y); t.print(line); y += 11;
    if (g_lastCrash.haveDump) {
        snprintf(line, sizeof line, "IN: %s @ %08lX%s", g_lastCrash.task, (unsigned long)g_lastCrash.pc,
                 g_lastCrash.dumpOlder ? " (old fw)" : "");
        t.setCursor(10, y); t.print(line); y += 11;
        size_t o = snprintf(line, sizeof line, "BT:");
        for (uint8_t i = 0; i < g_lastCrash.btN && i < 4; i++)
            o += snprintf(line + o, sizeof line - o, " %08lX", (unsigned long)g_lastCrash.bt[i]);
        t.setCursor(10, y); t.print(line); y += 11;
    } else if (g_lastCrash.valid) {
        snprintf(line, sizeof line, "ON: screen %u, %lu detections", (unsigned)g_lastCrash.screen,
                 (unsigned long)g_lastCrash.lifetime);
        t.setCursor(10, y); t.print(line); y += 11;
    }
}
#include "state.h"
#include "theme.h"
#include "detection.h"
#include "clock.h"
#include "ui_desk.h"
#include "ui_zone.h"
#include "ui_wifinets.h"
#include "flood_bench.h"
#include "ui_boot.h"
#include "ui_clear.h"
#include "crowd_bench.h"
#include "ui_alert.h"
#include "ui_log.h"
#include "ui_rawscan.h"
#include "ui_watchalert.h"
#include "watch_alert_actions.h"
#include "ui_settings.h"
#include "ui_sd_browser.h"
#include "ui_diagnostics.h"
#include "ui_hunt.h"
#include "ui_colorcheck.h"
#include "alert_queue.h"
#include "trail_history.h"
#include "detection_info.h"
#include "ui_diary.h"
#include "ui_outfit.h"
#include "ui_outfit_unlock.h"
#include "ui_ignorelist.h"
#include "ui_alertrules.h"
#include "frame_push.h"
#include "draw_band.h"
#include "frame_prof.h"
#include "fast_sprite.h"
#if SQUACH_MESH
#include "ui_phone.h"
#include "ui_meshmenu.h"
#include "ui_meshwarn.h"
#include "meshtalk.h"
#include "ui_meshphrase.h"
#include "ui_meshcompose.h"
#include "meshtutor.h"
#include "ui_squad.h"
#include "ui_nudge.h"
#include "ui_squadupdate.h"
#include "ui_invite.h"
#include "meshmsg.h"
#endif
#include "ignore_list.h"
#include "ui_detfilter.h"
#include "ui_beaconwarn.h"
#include "ui_power.h"
#include "security.h"
#include "ui_security.h"
#include "squachy.h"
#include "cap_touch.h"
#if defined(TWATCH_S3)
#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>
#endif
#include "touch_cal.h"
#include "settings.h"
#include "signatures.h"
#include "ota_core.h"
#include "ota_ble.h"
#include "ota_wifi.h"
#include "wifi_use_policy.h"
#include "ui_update.h"
#include "ui_wifipass.h"
#include "ui_sysprops.h"
#if SQUACH_MESH
#endif
#include "status_light.h"
#include "ui_light.h"

// Two CYD board variants are supported from this one firmware:
//   - jczn_2432s028r (original): resistive XPT2046 touch on its own
//     dedicated SPI bus, backlight on GPIO21. Confirmed against
//     Espressif's official board-variant file for this exact board
//     (arduino-esp32 variants/jczn_2432s028r/pins_arduino.h):
//       display: DC=2 MISO=12 MOSI=13 SCK=14 CS=15 BL=21  (VSPI, via TFT_eSPI)
//       touch:   CS=33 IRQ=36 SCK=25  MOSI=32 MISO=39      (independent bus)
//   - JC2432W328C: capacitive CST816/CST820 touch over I2C, backlight
//     on GPIO27. Confirmed empirically against a physical unit: same
//     display driver/pins as above, touch chip answers at I2C 0x15 on
//     SDA=33/SCL=32 with a reset pulse on GPIO25.
// Both variants route their touch controller through the same
// GPIO25/32/33 trio (SPI vs I2C), so probing for the I2C chip at boot
// tells us which board this is — see setup().
//   - ESP32-2432S032R / E32R32P (3.2", env:cyd32-st7798): 240x320
//     ST7789/ST7798-compatible panel, backlight GPIO27, resistive XPT2046
//     sharing the display SPI bus (SCK/MOSI/MISO=14/13/12, CS=33).
//   - ESP32-3248S035R (3.5", built separately as env:cyd35): resistive
//     XPT2046 again, CS=33 sharing the *display's* SPI bus (SCK/MOSI/
//     MISO = 14/13/12) instead of getting a dedicated peripheral —
//     this board has no capacitive-touch chip at all, so the I2C probe
//     below is skipped entirely rather than just failing. Raw reads go
//     through TFT_eSPI's own touch accessors, same as AWOK below, not
//     the standalone XPT2046_Touchscreen library — a separate SPIClass
//     on the same physical bus as TFT_eSPI produced constant garbage
//     reads and a free-running IRQ when that was tried.
//   - AWOK 2.4" (Marauder V6.1, built separately as env:awok): resistive
//     XPT2046 sharing the display's VSPI bus like cyd35, read the same
//     way. The constructor still gets
//     built below regardless of board (it costs nothing unused), but
//     neither AWOK nor cyd35 ever calls touch.begin() or
//     touchSPI.begin() on it.
// Boards whose resistive touch chip shares the DISPLAY's SPI bus rather than
// getting a dedicated one. Two peripherals driving one set of pins is the
// thing this avoids: the XPT2046_Touchscreen library is never begin()'d on
// any of them, and raw reads go through TFT_eSPI's own accessors.
//
// Every board's raw values then go through the same TouchFit mapping (see
// pollTouch()). The two names below survive for what still differs:
//
//   TOUCH_ON_DISPLAY_BUS  -- AWOK. Reads through the same filter TFT_eSPI's
//     getTouch() applied (rawReadFiltered()), as the 3.5" does, and may have
//     an old TFT_eSPI calibration blob to convert for SKIP.
//
//   TOUCH_RAW_SHARED_BUS  -- the RL Phantom's resistive variant. A plain
//     pressure-gated raw read, and the 2.8"-style old calibration.
#if defined(AWOK) || defined(CYD32)
    // AWOK and the 3.2" CYD both put XPT2046 on the LCD's SPI bus.
    #define TOUCH_ON_DISPLAY_BUS 1
#endif
#if defined(RLPHANTOM_R)
    #define TOUCH_RAW_SHARED_BUS 1
#endif
// Everything that is true of BOTH: no dedicated touch peripheral, so nothing
// ever calls touch.begin()/touchSPI.begin().
#if defined(TOUCH_ON_DISPLAY_BUS) || defined(TOUCH_RAW_SHARED_BUS)
    #define TOUCH_SHARES_DISPLAY_BUS 1
#endif

#if defined(CYD35)
    #define TOUCH_SCK  TFT_SCLK
    #define TOUCH_MOSI TFT_MOSI
    #define TOUCH_MISO TFT_MISO
#elif defined(TOUCH_SHARES_DISPLAY_BUS)
    // No dedicated touch bus on AWOK — TFT_eSPI drives touch on the
    // display's own VSPI. Values below are placeholders so the compile
    // still works; the AWOK branches skip touchSPI.begin() entirely.
    #define TOUCH_SCK  TFT_SCLK
    #define TOUCH_MOSI TFT_MOSI
    #define TOUCH_MISO TFT_MISO
#else
    #define TOUCH_SCK  25
    #define TOUCH_MOSI 32
    #define TOUCH_MISO 39
#endif
// AWOK's user setup already #defines TOUCH_CS=21 (pulled in via the
// -include in platformio.ini) — awok_user_setup.h's TFT_eSPI touch
// path needs that value armed, so this can't unconditionally redefine
// it to 33 the way the other two boards share.
#ifndef TOUCH_CS
#define TOUCH_CS   33
#endif
#define TOUCH_IRQ  36
#define CAP_SDA    33
#define CAP_SCL    32
#define CAP_RST    25
// Backlight brightness (Settings menu): all three boards' backlight
// pins are driven at boot regardless of which one is actually wired
// (see the digitalWrite(HIGH) comment in setup() — same reasoning
// applies here), each on its own LEDC channel so ledcWrite can dim
// whichever one is real without needing to know which board this is.
// AWOK's BL sits on GPIO32; the other boards' pins (21, 27) are simply
// unused GPIOs on AWOK, so driving all three is harmless.
#define BL_PIN_ORIG 21
#define BL_PIN_CAP  27
#define BL_PIN_AWOK 32
#define BL_PIN_TWATCH 45
#define BL_CH_ORIG  0
#define BL_CH_CAP   1
#define BL_CH_AWOK  2

// invertDisplay() sets an ABSOLUTE panel state -- it doesn't toggle
// relative to whatever TFT_INVERSION_ON/OFF a board's user-setup header
// set at compile time, it just overwrites it. That header define is
// therefore dead code for actually choosing a board's polarity -- a
// real bug found on real hardware (AWOK), several rounds of flipping
// the header setting with zero visible effect, before finding this is
// the actual control point. Settings::inverted() is a cosmetic
// per-user theme toggle, unrelated to a given panel's actual required
// polarity, so every invertDisplay() call XORs the two: this constant
// is the panel's own baseline, and the user's cosmetic toggle flips
// relative to it. File-scope (not local to setup()) so the Settings >
// INVERT row handler in loop() can use the same XOR instead of
// clobbering this baseline with an absolute call.
#if defined(FREENOVE35_N)
// FNK0104N LAB hardware showed inverted black/white after R14.2 used INVON.
// Restore the earlier native port's INVOFF default; retain the user's toggle.
constexpr bool PANEL_NEEDS_INVERSION = false;
#elif defined(FREENOVE_S3)
// Freenove's ILI9341 setup specifies inversion on.
constexpr bool PANEL_NEEDS_INVERSION = true;
#elif defined(TWATCH_S3)
// Confirmed on the watch 2026-09-22: the ST7789 wants inversion on (as
// LilyGo's own setup says); false showed every colour inverted.
constexpr bool PANEL_NEEDS_INVERSION = true;
#elif defined(FREENOVE32)
// Freenove's own ST7789 setup specifies inversion on; upstream confirmed
// that baseline on real FNK0103L/FNK0114L hardware.
constexpr bool PANEL_NEEDS_INVERSION = true;
#elif defined(CYD32)
// E32R32P/ST7789P3 baseline: BGR colour order, no inversion.
constexpr bool PANEL_NEEDS_INVERSION = false;
#elif defined(CYD35)
// UNCONFIRMED on real hardware post-fix: the original port's "true"
// guess predates discovering the override bug above, so whatever
// testing produced that value was toggling a header define that does
// nothing -- not a real confirmation. Trying false first, same as
// AWOK's ILI9341 (this panel's ST7796 may differ; adjust from live
// observation).
constexpr bool PANEL_NEEDS_INVERSION = false;
#elif defined(AWOK)
// Confirmed on real hardware: true visibly changed something (proving
// this, not the dead awok_user_setup.h define, is the actual control
// point) but looked inverted/wrong. false is the ILI9341's normal
// (non-inverted) polarity, matching the original CYD board this panel
// shares a driver with.
constexpr bool PANEL_NEEDS_INVERSION = false;
#else
constexpr bool PANEL_NEEDS_INVERSION = false;
#endif

// TFT_eSprite::createSprite() no-ops (returns the existing buffer
// untouched) if the sprite is already created, so the only way to
// reuse an already-allocated buffer at a new width/height is to poke
// its own bookkeeping fields directly -- createSprite() itself does
// nothing more than this plus the calloc. Both are protected in
// TFT_eSPI/TFT_eSprite, reachable from a subclass. This only produces
// a *valid* buffer when the new w*h matches what was actually
// allocated -- true here because every rotation of a rectangular
// panel needs the same total pixel count (320x240 and 240x320 are
// both 76800 pixels), so one boot-time allocation covers every
// orientation forever and rotate never needs to free/realloc again.
// ...and it sits on FastSprite, which takes over the sprite's slow
// primitives; see fast_sprite.h.
class ResizableSprite : public FastSprite {
public:
    explicit ResizableSprite(TFT_eSPI* tft) : FastSprite(tft) {}
    void resizeInPlace(int16_t w, int16_t h) {
        if (!_created) return;
        _iwidth = _dwidth = _bitwidth = w;
        _iheight = _dheight = h;
        cursor_x = 0;
        cursor_y = 0;
        _sx = 0;
        _sy = 0;
        _sw = w;
        _sh = h;
        rotation = 0;
        setViewport(0, 0, _dwidth, _dheight);
        setPivot(_iwidth / 2, _iheight / 2);
    }
};

// ---- Globals ----
#if defined(FREENOVE35_N)
#include "st77922_qspi.h"
#include "st77922_touch.h"
// Logical geometry/font metrics only. No TFT_eSPI SPI initialization on QSPI.
class FreenoveGeometry : public TFT_eSPI {
public:
    void setRotation(uint8_t r) {
        rotation=r&3; _width=(r&1)?480:320; _height=(r&1)?320:480;
        resetViewport();
    }
    void invertDisplay(bool on) { St77922::invert(on); }
    void fillScreen(uint32_t c) { St77922::fillRect(0,0,320,480,(uint16_t)c); }
};
FreenoveGeometry tft;
static uint16_t* fnDma=nullptr;
static constexpr size_t FN_CHUNK=2048; // reserve 12 KiB more internal DMA heap for radio startup
static uint32_t fnHash[480]={};
static bool fnDirty=true;
static bool fnSwapRedBlue=false;
// RGB565 sprite storage is high-byte-first. Convert only at the QSPI boundary.
static inline uint16_t fnSwapWireRB(uint16_t wire) {
    const uint16_t rgb=(uint16_t)((wire<<8)|(wire>>8));
    const uint16_t swapped=(uint16_t)((rgb&0x07E0u)|((rgb&0xF800u)>>11)|((rgb&0x001Fu)<<11));
    return (uint16_t)((swapped<<8)|(swapped>>8));
}
// Physical row mapping is invariant across each scanline.
#include "freenove_frame_rows.h"
static uint32_t fnNextHash[480];
static bool fnRowDirty[480];
static uint32_t fnHashUs=0,fnCopyUs=0,fnWireUs=0,fnRowsSent=0;
static uint32_t fnFrameCount=0,fnPushTotalUs=0,fnHashTotalUs=0,fnCopyTotalUs=0,fnWireTotalUs=0,fnRowsTotal=0;
static inline void pushFrame(int x, int y);
static void fnBootStage(const char* stage, uint16_t color) {
    Serial.printf("[FNK0104N R14.7-R6.2] %s heap=%lu psram=%lu stack=%lu\n", stage,
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getFreePsram(),
                  (unsigned long)uxTaskGetStackHighWaterMark(nullptr));
    St77922::fillRect(0,0,320,8,color);
    fnDirty=true;
}
static void fnMap(uint8_t r,int px,int py,int& x,int& y) {
    switch(r&3){case 1:x=py;y=319-px;break;case 2:x=319-px;y=479-py;break;case 3:x=479-py;y=px;break;default:x=px;y=py;break;}
}
#else
TFT_eSPI            tft = TFT_eSPI();
#endif
// All screens draw into this off-screen buffer, pushed to the physical
// display in one shot at the end of each loop(). Without it, every
// screen's erase-then-redraw sequence is briefly visible on real
// hardware — most noticeable as flickering text.
//
// cyd35 exception: at 320x480 this sprite needs ~150KB contiguous heap
// (8-bit), and that board's largest free block measured ~110KB on real
// hardware (no PSRAM, and WiFi/BLE fragment the heap before setup()
// even runs) -- createSprite() reliably fails there. Rather than a
// banded/partial-height rewrite of every draw call, cyd35 skips the
// double buffer entirely and draws straight to the panel via `canvas`
// below, accepting the erase/redraw flicker the buffer normally hides.
ResizableSprite     frame = ResizableSprite(&tft);
// A pointer, not a reference: confirmed on real hardware that
// re-createSprite()'ing `frame` after a rotation can fail even with
// generous total free heap (NimBLE/WiFi churn fragments it -- see the
// rotate handler in loop()). When that happens we permanently fail
// over to drawing straight into `tft` for the rest of the session,
// same tradeoff cyd35 already accepts by default -- which needs
// `canvas` to be reseatable at runtime, not bound once at startup.
#if defined(CYD35)
    TFT_eSPI*        canvas = &tft;
#else
    TFT_eSPI*        canvas = &frame;
#endif
XPT2046_Touchscreen touch(TOUCH_CS, TOUCH_IRQ);
// cyd35's touch bus IS the display's bus, shared via CS rather than a
// separate peripheral — see the CYD35 touch-init branch in setup(),
// which uses tft.getSPIinstance() instead of this object. A second,
// independent SPIClass(VSPI) pointed at the same pins TFT_eSPI already
// owns fights it at the GPIO-matrix level rather than sharing cleanly;
// touchSPI here is only ever used on the original (HSPI) board.
SPIClass         touchSPI(HSPI);
// Set once in setup() by probing for the capacitive controller —
// decides which branch pollTouch() takes for the rest of the run.
bool                usingCapTouch = false;
// Set false if a post-boot frame.createSprite() ever fails (rotate —
// see loop()). cyd35's CLEAR screen checks this to fall back from its
// banded render to direct-to-tft; the other board's `canvas` pointer
// gets reseated to &tft directly at the point of failure instead.
bool                frameBufferOk = true;
DetectionEngine     engine;
AppState            state     = AppState::BOOT;
uint32_t            bootStart = 0;
uint32_t            alertStart= 0;
uint32_t            watchAlertStart = 0;
static bool         s_watchAlertArmed = false; // opening touch must lift before alert actions
static bool         s_watchAlertFromRoster = false; // route the alert back to its opening screen
uint32_t            lastTouch = 0;
bool                prevTouchValid = false; // last frame's tp.valid, for true press/release edge detection (see loop())
DetectionType       lastAlertType = DetectionType::UNKNOWN;
Confidence          lastAlertConf = Confidence::HIGH_CONF;
uint32_t            lastAlertHits = 1; // times this exact MAC+type has ever matched — see Squachy's "seen before" reaction
int8_t              lastAlertRssi = 0; // signal strength of that hit — scales how hard Squachy reacts to it
const uint16_t      TOUCH_DEBOUNCE_MS = 200;
// The longest a touch can last and still be a tap on a list. A thumb that
// rests on a row for longer was reaching in to scroll, not choosing -- people
// kept opening rows they were only scrolling past -- so a long touch that
// never moved is spent, not acted on. Long presses that mean something (a
// LOG row's WATCH/HUNT) are timed separately and unaffected.
static const uint32_t TAP_MAX_MS = 500;

// Hidden "unlock every Squachy outfit" gesture: hold the third button (DESK)
// for CLR_UNLOCK_HOLD_MS on the CLEAR screen (see the CLEAR case's touch
// handling in loop()) -- replaces a fragile 11-tap sequence that broke once
// SCAN stopped being a no-op there. The name is from when that button was CLR.
// The ALERT screen carries real information (type, confidence, MAC,
// RSSI) — tapping it away is the expected dismiss, but the automatic
// fallback still needs to actually clear itself in a reasonable time
// if nobody's there to tap it.
const uint32_t      ALERT_AUTO_DISMISS_MS = 10000;
// Longer than an alert's: this one is a reward, not a warning, and the
// reveal animation alone eats the first second of it.
const uint32_t      OUTFIT_UNLOCK_AUTO_MS = 12000;
// TFT_eSPI rotation: all four orientations are supported (0/2 portrait,
// 1/3 landscape), cycled in order by the rotate button in the title
// bar -- except AWOK, which has no rotate button (see loop()) and
// stays fixed at its case's one physical orientation, confirmed on
// real hardware to be portrait/rotation 0.
#if defined(AWOK)
uint8_t             screenRotation = 0;
#else
uint8_t             screenRotation = 1;
#endif
// Timestamp of the last screen/rotation change — drives a brief CRT
// tear/glitch overlay on the new frame so transitions have some punch
// instead of just snapping straight to the next screen.
uint32_t            transitionStart = 0;
static const uint32_t TRANSITION_MS = 220;

// RGB/BGR color order (Settings menu): setRotation() bakes the
// compile-time TFT_RGB_ORDER into the MADCTL byte it writes, same as
// every rotation -- there's no library API to change just that one bit
// afterward, so this reissues MADCTL by hand. The 0x36/0x80/0x40/0x20/
// 0x08 values are the standard MIPI DCS MADCTL command and MY/MX/MV/BGR
// bits, confirmed identical across this project's own vendored
// TFT_eSPI driver headers for ST7789, ILI9341, and ST7796 -- not
// reachable as named macros from here (they live in each driver's own
// TFT_Drivers/<X>_Defines.h, which main.cpp has no normal include path
// to), so hardcoded directly rather than re-derived by guesswork.
static const uint8_t MADCTL_CMD = 0x36;
static const uint8_t MADCTL_MY  = 0x80;
static const uint8_t MADCTL_MX  = 0x40;
static const uint8_t MADCTL_MV  = 0x20;
static const uint8_t MADCTL_BGR = 0x08;

// Per-rotation MX/MY/MV bits (color-order bit excluded, ORed in
// separately below) -- copied verbatim from this project's vendored
// TFT_Drivers/<X>_Rotation.h for whichever driver this board actually
// uses, not re-derived, so a transcription slip can't quietly rotate
// or mirror the image on some rotation instead of just its color.
// ILI9341 and ST7796's tables happen to be identical; ST7789's is its
// own.
static uint8_t madctlRotationBits(uint8_t rotation) {
#if defined(ST7789_DRIVER)
    static const uint8_t BITS[4] = {
        0, MADCTL_MX | MADCTL_MV, MADCTL_MX | MADCTL_MY, MADCTL_MV | MADCTL_MY
    };
#else  // ILI9341_DRIVER or ST7796_DRIVER -- identical rotation table
    static const uint8_t BITS[4] = {
        MADCTL_MX, MADCTL_MV, MADCTL_MY, MADCTL_MX | MADCTL_MY | MADCTL_MV
    };
#endif
    return BITS[rotation % 4];
}

// Same XOR-against-a-compile-time-baseline convention
// PANEL_NEEDS_INVERSION/Settings::inverted() already uses, for the same
// reason: the header's TFT_RGB_ORDER is this panel's own correct
// default, and Settings::rgbSwapped() is a "no, actually swap it" user
// override on top for boards whose panel batch disagrees with the
// header's guess -- not a replacement for it. Call after every
// setRotation(), since the rotation-dependent bits above have to be
// reissued alongside it either way.
static void applyColorOrder() {
#if defined(FREENOVE35_N)
    // Keep native panel geometry and RGB register fixed. The user ORDER
    // toggle is applied in software so it works even if MADCTL BGR is ignored.
    const uint8_t b=0;
    St77922::writeReg(0x36,&b,1);
    fnSwapRedBlue=Settings::rgbSwapped();fnDirty=true;
    return;
#endif
#ifdef TFT_RGB_ORDER
    bool baselineBgr = (TFT_RGB_ORDER != TFT_RGB);
#else
    bool baselineBgr = true;
#endif
    bool wantBgr = baselineBgr != Settings::rgbSwapped();
    uint8_t bits = madctlRotationBits(screenRotation) | (wantBgr ? MADCTL_BGR : 0);
    tft.writecommand(MADCTL_CMD);
    tft.writedata(bits);
}

// ---- Touch helpers ----
struct TouchPoint { bool valid; int x; int y; };

// Defined further down with the other raw readers, but pollTouch() needs it
// above them on the boards whose touch shares the display bus: there is no
// dedicated peripheral to read from, so the raw values come through here.
static bool rawReadResistive(int16_t& a, int16_t& b);

// CST816/CST820 native coordinate range — factory defaults measured
// against one specific JC2432W328C unit's 4 corners in landscape
// (rotation 1). Not const: overwritten at boot if a saved calibration
// exists (see loadOrDefaultCal()/TouchCal), and by the long-press
// calibration flow (see checkCalibrationTrigger()).
static uint16_t CAP_NX_MIN = 32,  CAP_NX_MAX = 166;
static uint16_t CAP_NY_MIN = 10,  CAP_NY_MAX = 308;
// Resistive XPT2046 raw ADC range — same idea, factory default was a
// flat 200-3800 for both axes; not const for the same reason.
static uint16_t RAW_X_MIN = 200, RAW_X_MAX = 3800;
static uint16_t RAW_Y_MIN = 200, RAW_Y_MAX = 3800;

// Minimum acceptable raw-unit spread for a calibration axis to count
// as valid -- see TouchCal::load()/runInteractive()'s header comment
// for the full reasoning. Capacitive touch's whole legitimate range is
// naturally small (factory default X span is just 134 units,
// CAP_NX_MIN/MAX above), so it needs a much looser floor than
// resistive, whose real range should span most of a 12-bit ADC (up to
// 4095). Confirmed on real hardware: a resistive calibration with a
// spread of ~180-190 -- comfortably clearing a capacitive-safe
// threshold -- was still nowhere near a real full-range calibration
// and left touch unusable.
static const int16_t CAP_TOUCH_MIN_SPREAD = 50;
static const int16_t RESISTIVE_MIN_SPREAD = 800;

#if defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
// TFT_eSPI::setTouch()'s own calibration format, as older firmware saved it
// on AWOK and the 3.5": [0] and [2] are the raw readings at the low edge of
// each axis, [1] and [3] the SPANS from there (calibrateTouch() subtracts
// before it exports), and [4] a bitflag byte where only bits 0-2
// (swap/invert_x/invert_y) mean anything -- see Touch.cpp. Checked before it
// is trusted, since an interrupted NVS write is a confirmed real-world way
// to get garbage here. Both boards are resistive, so the resistive floor.
static bool touchCalPlausible(const uint16_t* p) {
    if (p[4] > 7) return false;
    auto ok = [](uint16_t lo, uint16_t span) {
        return lo >= 1 && lo <= 4095 && span >= RESISTIVE_MIN_SPREAD && lo + span <= 4200;
    };
    return ok(p[0], p[1]) && ok(p[2], p[3]);
}
#endif

// ---- The mapping in force: raw touch -> screen, every board ----
// A TouchFit::Fit (touch_fit.h) from the five-target calibration, or, until
// a board has one, whatever it used before -- see initTouchFit() below.
// Rotation is applied after the Fit, so one calibration serves all four.
static TouchFit::Fit s_touchFit = TouchFit::fromRanges(RAW_X_MIN, RAW_X_MAX, RAW_Y_MIN, RAW_Y_MAX, 240, 320);

// Where s_touchFit came from, for the diagnostics screen and for deciding
// whether boot has to ask for a calibration.
enum class CalSource : uint8_t { BUILT_IN, OLD_SAVED, SAVED };
static CalSource s_calSource = CalSource::BUILT_IN;

#if defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
// ---- Calibrations older firmware saved through TFT_eSPI ----
// AWOK and the 3.5" used to hand touch to TFT_eSPI's calibrateTouch() /
// getTouch(). Its blob is only read now, once, so an owner who SKIPs the
// new calibration keeps the touch they had: fromTftEspi() turns it into a
// Fit. The 3.5" kept one per rotation, because the blob bakes in the
// rotation it was taken at; any one of them is enough for a Fit, which
// does not.
#if defined(CYD35)
static const char* TFT_ESPI_TOUCH_NS = "cyd35touch";
#else
static const char* TFT_ESPI_TOUCH_NS = "awoktouch";
#endif

static bool loadTftEspiBlob(const char* key, uint16_t* out) {
    Preferences p;
    p.begin(TFT_ESPI_TOUCH_NS, true);
    bool has = p.isKey(key) && p.getBytes(key, out, 5 * sizeof(uint16_t)) == 5 * sizeof(uint16_t);
    p.end();
    return has && touchCalPlausible(out);
}

// The hold-at-boot reset clears these too, or SKIP would bring back the
// very calibration the owner was trying to get rid of.
static void clearTftEspiBlobs() {
    Preferences p;
    p.begin(TFT_ESPI_TOUCH_NS, false);
    p.clear();
    p.end();
}

// Blob -> Fit. True if a usable blob was found.
static bool fitFromTftEspiBlobs(TouchFit::Fit& out) {
    // The screen size rotation `r` has, from the one we are in now.
    const int w = tft.width(), h = tft.height();
    auto dims = [&](uint8_t r, int& rw, int& rh) {
        const bool same = (r & 1) == (screenRotation & 1);
        rw = same ? w : h;
        rh = same ? h : w;
    };
    uint16_t blob[5];
#if defined(CYD35)
    for (uint8_t i = 0; i < 4; i++) {
        const uint8_t r = (uint8_t)((screenRotation + i) & 3);   // this rotation's first
        char key[8];
        snprintf(key, sizeof(key), "cal5_%u", r);
        if (!loadTftEspiBlob(key, blob)) continue;
        int rw, rh;
        dims(r, rw, rh);
        if (TouchFit::fromTftEspi(blob, r, rw, rh, out)) return true;
    }
    return false;
#else
    // AWOK has no rotate button, so its one blob was taken in the rotation
    // it is in now.
    if (!loadTftEspiBlob("cal5", blob)) return false;
    int rw, rh;
    dims(screenRotation, rw, rh);
    return TouchFit::fromTftEspi(blob, screenRotation, rw, rh, out);
#endif
}
#endif  // TOUCH_ON_DISPLAY_BUS || CYD35

static bool readTouchRaw(int16_t& a, int16_t& b);

// Raw touch -> screen, the same way on every board: the Fit gives a point
// in the panel's native (rotation 0) frame, and the rotation step turns it
// into this rotation's coordinates. No board has its own maths any more.
static TouchPoint pollTouch() {
#if defined(FREENOVE35_N)
    uint16_t px=0,py=0;TouchPoint native={false,0,0};
    native.valid=St77922Touch::read(px,py);
    if(native.valid)fnMap(screenRotation,px,py,native.x,native.y);
    return native;
#endif
    TouchPoint tp = { false, 0, 0 };
    int16_t a, b;
    if (!readTouchRaw(a, b)) return tp;
    const int w = tft.width(), h = tft.height();
    float sx, sy;
    TouchFit::toScreen(s_touchFit, a, b, screenRotation, sx, sy);
    // Truncated, as the map() calls this replaced were.
    tp.x = (int)sx;
    tp.y = (int)sy;
    // Clamp into bounds instead of invalidating -- the map extrapolates, it
    // doesn't clip, so a touch landing just past a calibrated edge
    // (completely normal: fingers don't land exactly on the pixel a
    // calibration sampled) used to read as "no touch at all" rather than
    // "slightly imprecise at the edge". Confirmed on real hardware that even
    // a technically-valid calibration could leave EVERY touch just outside
    // bounds and the whole screen unresponsive, since a rejected touch and
    // no touch look identical downstream. A hard sanity cap (2x the screen
    // dimension either direction) still rejects genuinely wild readings.
    bool sane = tp.x > -w && tp.x < 2 * w && tp.y > -h && tp.y < 2 * h;
    if (sane) {
        if (tp.x < 0) tp.x = 0; else if (tp.x >= w) tp.x = w - 1;
        if (tp.y < 0) tp.y = 0; else if (tp.y >= h) tp.y = h - 1;
    }
    tp.valid = sane;
    return tp;
}

// ---- Raw readers ----
static bool rawReadCap(int16_t& a, int16_t& b) {
#if defined(FREENOVE35_N)
    uint16_t x=0,y=0;if(!St77922Touch::read(x,y))return false;a=x;b=y;return true;
#endif
    uint16_t nx, ny;
    if (!CapTouch::read(nx, ny)) return false;
    a = (int16_t)nx;
    b = (int16_t)ny;
    return true;
}

static bool rawReadResistive(int16_t& a, int16_t& b) {
#if defined(TOUCH_SHARES_DISPLAY_BUS) || defined(CYD35)
    // None of these boards' `touch` (XPT2046_Touchscreen) object is ever
    // begin()'d -- a second SPI driver on the display's own bus produced
    // garbage -- so this goes through TFT_eSPI's raw-touch accessors.
    // getTouchRaw() alone always returns true in TFT_eSPI 2.5.43, so the
    // actual "is a finger down" gate is the pressure threshold.
    if (tft.getTouchRawZ() < 350) return false;
    uint16_t rx, ry;
    tft.getTouchRaw(&rx, &ry);
    a = (int16_t)rx;
    b = (int16_t)ry;
    return true;
#else
    if (!touch.tirqTouched() || !touch.touched()) return false;
    TS_Point p = touch.getPoint();
    a = (int16_t)p.x;
    b = (int16_t)p.y;
    return true;
#endif
}

#if defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
// AWOK and the 3.5" used TFT_eSPI's getTouch(), whose filtering is part of
// how their touch feels. It is private to the library (validTouch()), so it
// is repeated here step for step: wait for the pressure to stop rising,
// then two reads that must agree within _RAWERR (20).
//
// A cheap pressure read comes FIRST. The debounce loop pays a delay(1) per
// turn even when nobody is touching, and on the 3.5" that measured 12.9 ms
// of a 106 ms frame -- more than a tenth of the device's time asking a
// screen nobody was touching. Same 600 threshold the library uses, so a
// touch it would have seen is a touch this sees.
static bool rawReadFiltered(int16_t& a, int16_t& b) {
    const uint16_t THRESHOLD = 600, RAWERR = 20;
    if (tft.getTouchRawZ() <= THRESHOLD) return false;
    uint16_t z1 = 1, z2 = 0;
    while (z1 > z2) { z2 = z1; z1 = tft.getTouchRawZ(); delay(1); }
    if (z1 <= THRESHOLD) return false;
    uint16_t x1, y1, x2, y2;
    tft.getTouchRaw(&x1, &y1);
    delay(1);
    if (tft.getTouchRawZ() <= THRESHOLD) return false;
    delay(2);
    tft.getTouchRaw(&x2, &y2);
    if (abs((int)x1 - (int)x2) > RAWERR || abs((int)y1 - (int)y2) > RAWERR) return false;
    a = (int16_t)x1;
    b = (int16_t)y1;
    return true;
}
#endif

// The one reader pollTouch(), the calibration and the diagnostics screen all
// use, so what the calibration measures is exactly what touch then reads.
static bool readTouchRaw(int16_t& a, int16_t& b) {
    if (usingCapTouch) return rawReadCap(a, b);
#if defined(CYD32)
    // The 3.2-inch board uses pressure-gated raw samples; TouchCal smooths them.
    return rawReadResistive(a, b);
#elif defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
    return rawReadFiltered(a, b);
#else
    return rawReadResistive(a, b);
#endif
}

// Set by the power-saver timer in loop(). Kept out of Settings on purpose:
// it is a live state, not a preference, and it must never be persisted --
// coming back from a reboot into a dimmed screen with no memory of why would
// look exactly like a broken backlight.
static bool s_screenDimmed = false;
#if defined(CYD) && !defined(TWATCH_S3)
// Classic CYD BOOT/GPIO0 pocket mode: nonpersistent, radios keep running.
static bool s_pocketDark = false;
static bool s_pocketArmed = false;
static bool s_pocketWasDown = false;
static uint32_t s_pocketDownAt = 0;
#endif
#if defined(TWATCH_S3)
// A watch goes dark, not dim. When the screen timeout lands, the backlight
// goes off and the ST7789 is put to sleep (DISPOFF, SLPIN: about a milliamp
// instead of tens), and pushFrame() stops sending frames it would not show.
// A tap or the crown wakes it: SLPOUT needs 120 ms before DISPON, which is
// the one delay a person can feel here, and it is once per wake.
static bool s_panelAsleep = false;
#if defined(TWATCH_S3)
// A crown press with the screen on turns it off at once, cable or not.
// It stays off until the next touch, crown press or alert: lastTouch
// moving past this moment is what ends it.
static bool     s_crownDark   = false;
static uint32_t s_crownDarkAt = 0;
// After an alert lights a crown-darkened screen, it stays lit until this
// moment -- the screen timeout, counted from the alert's end -- then goes
// dark again. 0 = no alert has lit it.
static uint32_t s_crownLitUntil = 0;
// On the cable, read every two seconds in twatchRadioTick(). The screen
// stays lit while it is true: a watch on its charger is a desk clock.
static bool     s_onUsb = true;
#endif
static bool s_radiosResting = false;   // the duty cycle's state; see twatchRadioTick()
#endif

static void applyCpuClock();

static void applyBrightness() {
    uint8_t duty = s_screenDimmed ? Settings::dimLevel() : Settings::brightness();
#if defined(CYD) && !defined(TWATCH_S3)
    if (s_pocketDark && s_screenDimmed) duty = 0;
#endif
#if defined(TWATCH_S3)
    if (s_screenDimmed) {
        if (!s_panelAsleep) {
            ledcWrite(BL_CH_ORIG, 0);
            tft.writecommand(0x28);   // DISPOFF
            tft.writecommand(0x10);   // SLPIN
            s_panelAsleep = true;
            Serial.println("[panel] asleep");
            applyCpuClock();   // SLEEP CPU
        }
        return;
    }
    if (s_panelAsleep) {
        tft.writecommand(0x11);   // SLPOUT
        delay(120);
        tft.writecommand(0x29);   // DISPON
        s_panelAsleep = false;
        FramePush::invalidate();
        Serial.println("[panel] awake");
        applyCpuClock();   // back to CPU CLOCK
    }
#endif
    ledcWrite(BL_CH_ORIG, duty);
    ledcWrite(BL_CH_CAP,  duty);
    ledcWrite(BL_CH_AWOK, duty);
}

// A short BOOT press toggles pocket mode; ignore the held button at boot and
// long presses, which may be used for power or recovery on other profiles.
#if defined(CYD) && !defined(TWATCH_S3)
static void classicPocketButtonTick(uint32_t now) {
    const bool down = digitalRead(0) == LOW;
    if (!s_pocketArmed) {
        if (!down) s_pocketArmed = true;
        s_pocketWasDown = down;
        return;
    }
    if (down && !s_pocketWasDown) s_pocketDownAt = now;
    if (!down && s_pocketWasDown) {
        const uint32_t held = now - s_pocketDownAt;
        if (held >= 40 && held < 1200) {
            s_pocketDark = !s_pocketDark;
            lastTouch = now;
            s_screenDimmed = s_pocketDark;
            applyBrightness();
            Serial.printf("[pocket] classic CYD %s\n", s_pocketDark ? "ON" : "OFF");
        }
    }
    s_pocketWasDown = down;
}
#endif

// 240, 160 or 80 MHz. Never lower: the radio needs an 80 MHz APB clock, and
// the display's SPI divisor and the console's baud divisor are both derived
// from it, so going under would take out scanning, the panel and the serial
// console in one move. Only called when the value actually changes --
// setCpuFrequencyMhz() reconfigures peripherals, so calling it every frame
// would be both wasteful and a good way to find a driver's re-entrancy bug.
static uint16_t s_cpuMhzApplied = 240;
static void applyCpuClock() {
    uint16_t want = Settings::cpuMhz();
#if defined(TWATCH_S3)
    if (s_panelAsleep) {
        const uint16_t idle = Settings::idleCpuMhz();
        if (idle < want) want = idle;
    }
#endif
    if (want == s_cpuMhzApplied) return;
    setCpuFrequencyMhz(want);
    s_cpuMhzApplied = want;
}

static int16_t minSpread() {
    return usingCapTouch ? CAP_TOUCH_MIN_SPREAD : RESISTIVE_MIN_SPREAD;
}

// Loads the saved Fit, or builds the mapping this board used before the
// five-target calibration existed, so a board that has not calibrated yet
// (or skips it) behaves exactly as it did.
//   - 2.8" boards and the Phantom: their old min/max calibration if one is
//     saved, else the compiled-in ranges. The old pollTouch() maths was
//     exactly fromRanges() plus rotation; test/touchfit_test.cpp checks it.
//   - AWOK and 3.5": their old TFT_eSPI blob, converted.
static void initTouchFit() {
    const bool portrait = (screenRotation & 1) == 0;
    const int w0 = portrait ? tft.width() : tft.height();
    const int h0 = portrait ? tft.height() : tft.width();

    TouchFit::Fit saved;
    if (TouchCal::loadFit(saved) && saved.w0 == w0 && saved.h0 == h0) {
        s_touchFit = saved;
        s_calSource = CalSource::SAVED;
        Serial.println("Loaded saved touch calibration.");
        return;
    }

    s_calSource = CalSource::BUILT_IN;
#if defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
    TouchFit::Fit old;
    if (fitFromTftEspiBlobs(old)) {
        s_touchFit = old;
        s_calSource = CalSource::OLD_SAVED;
        Serial.println("Touch: using the calibration older firmware saved.");
        return;
    }
#endif
    TouchCal::Cal cal;
    if (TouchCal::load(cal, minSpread())) {
        // How older firmware's applyCal() read the four numbers.
        if (usingCapTouch) {
            CAP_NX_MAX = (uint16_t)cal.aTop;  CAP_NX_MIN = (uint16_t)cal.aBottom;
            CAP_NY_MIN = (uint16_t)cal.bLeft; CAP_NY_MAX = (uint16_t)cal.bRight;
        } else {
            RAW_X_MAX = (uint16_t)cal.aTop;   RAW_X_MIN = (uint16_t)cal.aBottom;
            RAW_Y_MIN = (uint16_t)cal.bLeft;  RAW_Y_MAX = (uint16_t)cal.bRight;
        }
        s_calSource = CalSource::OLD_SAVED;
        Serial.println("Touch: using the calibration older firmware saved.");
    }
    s_touchFit = usingCapTouch
        ? TouchFit::fromRanges(CAP_NX_MIN, CAP_NX_MAX, CAP_NY_MIN, CAP_NY_MAX, w0, h0)
        : TouchFit::fromRanges(RAW_X_MIN, RAW_X_MAX, RAW_Y_MIN, RAW_Y_MAX, w0, h0);
}

// esp_reset_reason() as a short, human-readable string -- the
// diagnostics screen's answer to "did it actually crash", the exact
// question a live serial monitor was needed for earlier today.
static const char* resetReasonName() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:   return "power-on";
        case ESP_RST_SW:        return "software";
        case ESP_RST_PANIC:     return "PANIC/crash";
        case ESP_RST_INT_WDT:   return "interrupt watchdog";
        case ESP_RST_TASK_WDT:  return "task watchdog";
        case ESP_RST_WDT:       return "other watchdog";
        case ESP_RST_DEEPSLEEP: return "deep sleep wake";
        case ESP_RST_BROWNOUT:  return "brownout";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "unknown";
    }
}

// ---- State transitions ----
#if defined(CYD35)
// BOOT/CLEAR/ALERT all share the one half-height `frame` sprite for
// their two-pass rendering (see each state's case in loop()), but each
// screen's own xxxInit() clears *canvas -- the real display for this
// board, not `frame` itself -- so it never actually touches the
// buffer the two-pass rendering reads from. Harmless back when only
// CLEAR ever used `frame` (its own content was always self-consistent
// frame to frame), but once BOOT/ALERT started reusing that same
// buffer, switching screens could leave one screen's leftover pixels
// sitting in whatever region the next screen's own drawing never
// touches (confirmed on real hardware: CLEAR's background animation
// stops short of the button bar row's gaps, so BOOT's last frame was
// showing through there as colored noise after switching to CLEAR).
// One full clear of the real physical buffer on entry to any of these
// three screens is enough -- nothing after that leaves stray pixels
// behind on its own.
static void clearSharedFrameBuffer() {
    if (frameBufferOk) frame.fillRect(0, 0, frame.width(), frame.height(), Theme::BG);
}
#endif

// Long-press-to-watch/hunt confirmation -- see the LOG and RAWSCAN
// cases in loop(). Owned here rather than in ui_log.cpp/ui_rawscan.cpp
// so main.cpp can decide what WATCH/HUNT actually do (call
// DetectionEngine::watchBle/watchWifi/huntBle/huntWifi) without those
// modules needing to know about DetectionEngine's tracking API at all,
// just how to draw/hit-test the panel they're given. Shared by both
// screens since only one can ever be showing at a time.
static bool    s_confirmPending = false;
static uint8_t s_confirmMac[6];
// Which DEVICE the MORE INFO page is about, not just which type: the label
// and name off the log entry, which is what device_info.cpp matches on. The
// alert keeps its own copy for when its MORE INFO is tapped.
static char s_confirmVendor[16] = "";
static char s_confirmName[sizeof(Detection::name)]     = "";
static char s_alertVendor[16]   = "";
static char s_alertName[sizeof(Detection::name)]       = "";
static char    s_confirmLabel[24];
// Only self-reported device names and SSIDs are private. Vendor/type labels are public.
static bool s_confirmLabelIsName = false;
static const char* privLabel(const char* in) { static char b[40]; return Privacy::name(in, b, sizeof b); }
static const char* privName(const char* in)  { static char b[40]; return Privacy::name(in, b, sizeof b); }
static const char* confirmLabelOnScreen() {
    return s_confirmLabelIsName ? privLabel(s_confirmLabel) : s_confirmLabel;
}
// LOG's long-press sets this per-row (BLE vs WiFi isn't implied by a
// "current mode" the way it is for RAWSCAN, which already knows that
// from s_rawScanIsBle) -- RAWSCAN's own WATCH/HUNT branches don't
// touch this, only LOG's do.
static bool    s_confirmIsBle = true;
static bool s_alertLastFree = false;
static bool s_alertSpam     = false;

// Whether a sighting may take the screen, and AUTO SNOOZE's bookkeeping
// with it. Call it once for each alert about to be raised and obey the
// answer -- it counts, so asking twice spends two of the device's allowance.
//
// The WATCH target is exempt outright. Asking to be told about one device is
// the clearest statement of intent this board takes, and a feature whose
// whole job is to interrupt less must never be the thing that overrides it.
#if defined(TWATCH_S3)
static bool twatchStill();
#endif

// A fresh opportunity is either a new/reactivated row or the exact packet that
// crossed a per-type repeat threshold. The engine publishes both through its
// existing _latest/_latestChangeMs pair, so no timestamp is added to every
// Detection just for Stage B.
static AlertQueue<DetectionType,4> s_alertQueue;
static __attribute__((noinline)) void alertTrace(const char* event, DetectionType type, const uint8_t* mac, const char* reason = "-") {
    if (type != DetectionType::SKIMMER) return;
    if (Settings::privacyMode() || Security::locked()) return;
    Serial.printf("[alert] %s type=%u mac=%02X:%02X:%02X:%02X:%02X:%02X q=%u reason=%s\n",
        event, (unsigned)type, mac[0],mac[1],mac[2],mac[3],mac[4],mac[5],s_alertQueue.size(),reason);
}
static __attribute__((noinline)) bool alertSuppressed(const Detection& d, const char* why) {
    alertTrace("ALERT_SUPPRESSED",d.type,d.mac,why);
    return false;
}
static __attribute__((noinline)) bool freshAlertCandidate(const Detection& d, uint32_t now) {
    if (IgnoreList::alwaysAlert(d.mac)) {
        // ALWAYS ALERT fires on the fresh visit itself, not again when the
        // ordinary per-type repeat threshold is crossed a few packets later.
        // firstSeen is reset on a new/reactivated visit (and on each deauth
        // burst), so this preserves "always" without duplicate threshold alerts.
        return (uint32_t)(now - d.firstSeen) < 250u;
    }
    return (uint32_t)(now - engine.latestChangeMs()) < 250u &&
           d.repeats >= Settings::alertMinRepeats(d.type);
}

// Shared, non-mutating policy checks for admission and delivery.
static __attribute__((noinline)) bool alertPolicyReady(const Detection& d, bool always) {
    if (!Settings::typeEnabled(d.type)) return alertSuppressed(d,"TYPE_OFF");
    if (always) return true;
    const char* why = !Settings::alertEnabled(d.type) ? "LOG_ONLY" :
        IgnoreList::silenced(d.mac) ? "SNOOZE" :
        d.conf < Settings::alertMinConfidence(d.type) ? "CONFIDENCE" :
        d.repeats < Settings::alertMinRepeats(d.type) ? "REPEATS" : nullptr;
    return !why || alertSuppressed(d,why);
}
static __attribute__((noinline)) bool alertMayInterrupt(const Detection& d) {
    // WATCH keeps its v1.20.1 meaning: it bypasses AUTO SNOOZE only. ALWAYS
    // ALERT is stronger direct per-device intent: it bypasses per-type alert
    // rules, confidence/repeats/cooldown and device snooze, but still cannot
    // resurrect a disabled detection type or override lock-screen security.
    const bool watched = engine.isWatched(d.mac, true) || engine.isWatched(d.mac, false);
    const bool always  = IgnoreList::alwaysAlert(d.mac);
    s_alertSpam = false;

    if (!alertPolicyReady(d,always)) return false;

    const uint32_t now = millis();
    if (!always &&
        !engine.alertCooldownReady(d.mac, d.type,
                                   Settings::alertCooldownSec(d.type), now))
        return alertSuppressed(d,"COOLDOWN");

    // If this flood already spent its one explanatory alert, stop here --
    // before alertGate() mutates AUTO SNOOZE counters for an interruption
    // that will never happen. A pending first announcement is allowed to
    // continue through AUTO SNOOZE and is only consumed if that gate passes.
    const bool spamActive =
        !watched && !always && engine.spam().active(d.type, now);
    if (spamActive && !engine.spam().announcementPending(d.type))
        return alertSuppressed(d,"SPAM");

#if defined(TWATCH_S3)
    const bool still = twatchStill();
#else
    const bool still = false;
#endif
    const DetectionEngine::AlertGate g =
        engine.alertGate(d.mac, Settings::autoQuietAfter(), watched || always, still);
#if defined(TWATCH_S3)
    if (g == DetectionEngine::AlertGate::HOLD)
        Serial.printf("[snooze] %02x:%02x held, watch %s\n",
                      d.mac[4], d.mac[5], still ? "still" : "moving");
#endif
    if (g == DetectionEngine::AlertGate::HOLD) return alertSuppressed(d,"AUTO_SNOOZE");

    s_alertLastFree = (g == DetectionEngine::AlertGate::ALLOW_LAST);

    // Consume the one flood announcement only after every ordinary policy
    // gate, including AUTO SNOOZE, has actually allowed this interruption.
    // That keeps SpamWatch suppression from spending AUTO SNOOZE allowance
    // and keeps a blocked first announcement available for the next eligible
    // tracker identity.
    if (spamActive) {
        if (!engine.spam().takeAnnounce(d.type)) return false;
        s_alertSpam = true;
        Serial.printf("[spam] %s flood announced: %u tracker identities; later ones stay in LOG\n",
                      detectionTypeName(d.type), (unsigned)engine.spam().fakes(d.type));
    }

    engine.noteAlertRaised(d.mac, d.type, now);
    alertTrace("ALERT_ELIGIBLE",d.type,d.mac);
    return true;
}

// The current alert's target, captured in enterAlert(). Kept separate
// from the s_confirm* trio above on purpose: those belong to LOG's
// long-press confirm panel, and an alert arriving while that panel is
// open would otherwise redirect a WATCH/HUNT the user was part-way
// through choosing at a completely different device.
static uint8_t s_alertMac[6];
static char    s_alertLabel[24];
static bool    s_alertIsBle = true;
// Captured alongside mac/label at row-hold time (LOG) or straight from
// the current alert (ALERT, see enterAlert()) so MORE INFO knows what
// to explain without needing the original Detection* to still be valid
// by the time it's tapped. RAWSCAN's own results aren't necessarily
// matched to any known type at all, so its panel has no INFO button
// and never touches this.
static DetectionType s_confirmType = DetectionType::UNKNOWN;
static Detection     s_confirmDetection = {};

// The MORE INFO card for the detection behind the open panel, fed every frame
// it is up (InfoCard::fresh() lets drawInfoPanel use it). The short lines come
// from tools/card_text.json; WHY is this sighting's own evidence when the
// engine recorded one (what the old EVIDENCE page showed), the type's line
// otherwise. The tiles are hidden in privacy mode and on a locked board.
// PLACES / FOLLOWING come from TrailHistory where the board has it, with
// upstream's rule for FOLLOWING (3 stops over at least 15 minutes); boards
// without trail history show dashes rather than a guess.
static void feedInfoCard(const Detection& d, const char* title, const char* body, uint32_t now) {
    const char* nm = privName(s_confirmName);
    const DetectionInfo::CardLines L = DetectionInfo::cardLines(s_confirmType, s_confirmVendor, nm);
    InfoCard::Card c{};
    c.name  = title;
    c.head  = L.head;
    const char* ev = evidenceKindShortName(d.evidence);
    c.why   = (ev && ev[0]) ? ev : L.why;
    c.tip   = L.tip;
    c.kindA = L.kindA; c.kindB = L.kindB;
    c.conf  = d.conf == Confidence::HIGH_CONF ? 2 : d.conf == Confidence::MED_CONF ? 1 : 0;
    c.body  = body;
    c.type  = s_confirmType;
    c.history = !(Settings::privacyMode() || Security::locked());
    if (c.history) {
        snprintf(c.seen, sizeof c.seen, "%uX", (unsigned)d.repeats);
        char first[24];
        if (d.restored) Clock::formatEpochStamp(d.firstSeen, first, sizeof first);
        else            Clock::formatStamp(d.firstSeen, first, sizeof first);
        snprintf(c.first, sizeof c.first, "%.5s", first);   // HH:MM
#if SQW_TRAIL_ENABLED
        const TrailHistory::Entry* e = d.restored ? nullptr
            : TrailHistory::cache().find(d.mac, (uint8_t)d.type);
        if (e) {
            uint8_t n = 0;
            for (uint8_t i = 0; i < e->count; i++) if (Places::exists(e->stop[i])) ++n;
            if (n) {
                c.trail = true;
                snprintf(c.places, sizeof c.places, "%u", (unsigned)(n % 10));
                c.following = n >= 3 && (e->lastMs - e->firstMs) >= 15u * 60u * 1000u;
            }
        }
#endif
    }
    InfoCard::feed(c, now);
}

// MORE INFO: the one-time RSSI/confidence primer, then the card. The old
// EVIDENCE and TRAIL pages were folded into the card (WHY and the tiles).
enum class InfoPage : uint8_t { PRIMER = 0, EXPLAIN };

// MORE INFO has three layers: the one-time RSSI/confidence primer, concrete
// evidence for this exact sighting, then the longer device/type explanation.
static bool     s_infoPending = false;
static InfoPage s_infoPage    = InfoPage::EXPLAIN;
// Same "ignore the touch that opened this" gate s_confirmArmed uses,
// applied to the info panel's own GOT IT button.
static bool          s_infoArmed         = false;
// True once the touch that triggered the long-press has actually been
// released. The confirm panel appears mid-hold (finger still down at
// whatever row/result was long-pressed), and without this gate the
// panel's own tap handling -- which only checks "is a touch down past
// the debounce window", not "did a NEW touch just start" -- could fire
// immediately using that still-held position, landing on whichever
// button happens to sit under it. Reset to false every time a fresh
// long-press opens the panel; only tap handling that runs after this
// flips true is ever allowed to register a WATCH/HUNT/CANCEL tap.
static bool    s_confirmArmed = false;

// Every way into touch calibration goes through here: first boot, the
// title-bar long-press, and Settings > CALIBRATE TOUCH. Callers decide where
// to go afterwards, which is the only thing that ever differed between them.
//
// Drawn straight onto tft, not *canvas -- canvas is an offscreen sprite on
// most boards and nothing in the flow pushes it. The frame push remembers
// what it last sent, so it is told the panel changed under it.
//
// SKIP (offered whenever there is a mapping to fall back on) keeps the
// current one, and saves it as the calibration so first boot never asks
// again; from SETTINGS it is simply a cancel.
// The compiled-in ranges are a 2.8" board's. Anywhere else -- the digitisers
// on the display's own bus -- they put taps nowhere near the finger, so a
// board with nothing better has no SKIP to offer.
#if defined(TOUCH_SHARES_DISPLAY_BUS) || defined(CYD35) || defined(TWATCH_S3) || defined(FREENOVE_S3) || defined(FREENOVE35_N)
static const bool DEFAULT_TOUCH_USABLE = false;
#else
static const bool DEFAULT_TOUCH_USABLE = true;
#endif

static bool s_calRanThisBoot = false;   // for the RADIO report on the watch
static void runTouchCalibration() {
#if defined(FREENOVE35_N)
    // Native TDDI reports panel pixels; resistive affine calibration is inapplicable.
    Theme::showToast("NATIVE CAPACITIVE TOUCH",nullptr,Theme::CYAN);return;
#endif
    s_calRanThisBoot = true;
    TouchFit::Fit fit;
#if defined(TWATCH_S3)
    TouchCal::setDensityScale(1.6f);   // 240 px across 27 mm, against the 2.8" board's 5.6 px/mm
#endif
    const bool canSkip = s_calSource != CalSource::BUILT_IN || DEFAULT_TOUCH_USABLE;
    const TouchCal::Outcome r =
        TouchCal::runInteractive(tft, readTouchRaw, screenRotation,
                                 canSkip ? &s_touchFit : nullptr, minSpread(),
                                 Theme::BG, Theme::WHITE, Theme::CYAN, fit);
    if (r == TouchCal::Outcome::SAVED) {
        TouchCal::saveFit(fit);
        s_touchFit = fit;
        s_calSource = CalSource::SAVED;
    } else if (r == TouchCal::Outcome::SKIPPED && s_calSource != CalSource::SAVED) {
        TouchCal::saveFit(s_touchFit);
        s_calSource = CalSource::SAVED;
    }
    FramePush::invalidate();
    // The finger that just did all that counts as a touch: lastTouch was
    // still 0 from boot, so with the power saver on, a calibration longer
    // than the screen timeout came back to a screen already dimmed.
    lastTouch = millis();
}

// Shared by the boot splash and home-screen adaptive multi-band renderer.
// Must be declared before enterBoot() in CYD32 GNSS builds.
static uint8_t s_recoveryBands = 1;
#if defined(FREENOVE35_N)
// Only called synchronously by setup()/DetectionEngine::init() on the loop task.
void freenoveBootProgress(const char* stage) {
    fnBootStage(stage,0xFFE0);
    if (!frame.created() || !fnDma) return;
    frame.fillSprite(TFT_BLACK);
    frame.setTextColor(TFT_WHITE,TFT_BLACK);
    frame.setTextSize(2); frame.setCursor(12,24); frame.print("SquachWatch");
    frame.setTextSize(1); frame.setCursor(12,52); frame.print(stage);
    frame.setCursor(12,102); frame.print("Freenove LAB R14.7 / v1.50 R6.2");
    frame.setCursor(12,70); frame.printf("Internal heap: %lu",(unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    frame.setCursor(12,84); frame.printf("Largest block: %lu",(unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    pushFrame(0,0);
}
#endif
static void enterBoot() {
    state = AppState::BOOT;
    bootStart = millis();
    transitionStart = bootStart;
    // The GPS-enabled 3.2 CYD owns only a half-height sprite. Prepare its
    // boot canvas in that sprite rather than clearing the live LCD each
    // time the unbuffered splash starts.
#if defined(CYD32)
    if (frameBufferOk && s_recoveryBands > 1) uiBootInit(frame);
    else                                      uiBootInit(*canvas);
#elif defined(CYD) && !defined(CYD35) && !defined(AWOK) && \
      !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    // R8: CYD28's 8/16-band startup has canvas=&tft. Reset the boot
    // animation on its retained tiny sprite, not by clearing the panel.
    if (frameBufferOk && s_recoveryBands > 1) uiBootInit(frame);
    else                                      uiBootInit(*canvas);
#else
    uiBootInit(*canvas);
#endif
#if defined(CYD35)
    clearSharedFrameBuffer();
#endif
}

// True while CLEAR's SCAN button has swapped the bottom bar to the
// [BLE][WIFI][BACK] picker (see the CLEAR case's touch handling in
// loop()). Reset on every enterClear() so returning here from
// anywhere else never leaves a stale picker showing.
static bool s_scanPickerOpen = false;

static void enterLocked();
// The frame buffer lent to a WiFi download, and taken back; defined with the update code below.
static void lendFrameToDownload(bool preservePanel = false);
static void restoreFrameBuffer();
// Every way home goes through here, which makes it the one place the lock has
// to be honoured: while locked, "home" is the lock screen.
// An ALERT opened from the desk's small card goes back to the desk when it
// is dismissed, not to CLEAR. Set in enterAlert(), spent here.
static bool s_backToDesk = false;
#if SQW_SCAN_ALERT
static bool s_alertFromScan=false, s_alertScanBle=false, s_alertFromTerminal=false;
static void enterRawScanCached(bool isBle);
#endif
static void enterDesk();

// The screens that run the raw scan, which switches detection off while it
// runs. Leaving one by anything but its own BACK -- the lock icon, the gear,
// an auto-lock -- has to stop it, or detection stays off until a restart.
static bool onRawScanScreen() {
    return state == AppState::RAWSCAN || state == AppState::WIFI_ADD
#if SQUACH_MESH
        || state == AppState::SQUAD_UPDATE
#endif
        ;
}
// Adaptive framebuffer recovery uses the band count declared above enterBoot().
static void enterClear() {
#if SQW_SCAN_ALERT
    s_alertFromScan=false; s_alertFromTerminal=false;
#endif
    InfoCard::clear();
    s_alertQueue.clear();
    if (Security::locked()) { enterLocked(); return; }
    restoreFrameBuffer();   // lent to a download that did not end in a restart
    if (s_backToDesk) { s_backToDesk = false; enterDesk(); return; }
    Settings::deskActive(false);
    Theme::releaseClockBackdrop();   // the clock fire's heat, if the desk had one
    state = AppState::CLEAR;
    transitionStart = millis();
    s_scanPickerOpen = false;
    // A recovered multi-band sprite renders the entire home screen on its
    // first draw. Do not blank the physical LCD here: doing so exposes a
    // dark lower band while the first multi-pass frame is being composed.
    // The normal full-frame and unbuffered paths retain the old init.
#if !defined(CYD35)
    if (!(frameBufferOk && s_recoveryBands > 1)) uiClearInit(*canvas);
#else
    uiClearInit(*canvas);
#endif
#if defined(CYD35)
    clearSharedFrameBuffer();
#endif
}

static uint32_t outfitUnlockStart = 0;

static void enterOutfitUnlock(uint8_t idx) {
    state = AppState::OUTFIT_UNLOCK;
    outfitUnlockStart = millis();
    transitionStart = outfitUnlockStart;
    uiOutfitUnlockInit(*canvas, idx);
}

// The companion's card. Same screen state and the same dismiss path -- it is
// the same card in a different mode, so there is nothing here for the rest
// of the loop to learn.
static void enterPetUnlock() {
    state = AppState::OUTFIT_UNLOCK;
    outfitUnlockStart = millis();
    transitionStart = outfitUnlockStart;
    uiPetUnlockInit(*canvas);
}

// Pops the celebration if Squachy has earned anything that has not been
// shown yet. Polled from CLEAR rather than pushed from the unlock sites:
// an outfit can be earned mid-ALERT (the detection that crossed the
// threshold is the one being alerted about) or from the werewolf summon
// on the FIRE background, and CLEAR is the one screen both of those
// paths land back on. Returns true if the screen changed.
static bool maybeEnterOutfitUnlock() {
    uint8_t idx;
    if (Squachy::consumeOutfitUnlock(idx)) { enterOutfitUnlock(idx); return true; }
    // The pet after the outfits, not before: catching the lil guy can only
    // earn the companion, but a detection that crosses a threshold at the
    // same moment would have its costume pushed behind a card it has nothing
    // to do with. Whichever is left is picked up on the next poll.
    if (Squachy::consumePetUnlockCard()) { enterPetUnlock(); return true; }
    return false;
}

// The alert card takes no touch until the finger that opened it has lifted.
// Opened by a press-and-hold on NEARBY, the card appeared under a finger that
// was still down, and the first frame read that as a tap and closed it.
static bool s_alertArmed = true;

// Squachy's line for a first-of-its-kind catch, said once he is back on the
// main screen: his bubble lives there, not on the card.
static char s_firstLine[64] = "";

// Every catch Squachy hears about goes through here, so the things the
// engine's numbers do not carry -- the device's neighbour-name, whether the
// type is his nemesis, whether it came closer than ever -- reach him too.
static void squachyCatch(DetectionType type, const uint8_t* mac, uint32_t hits, int8_t rssi, Confidence conf) {
    Squachy::catchContext(Regulars::nameFor(mac), Regulars::takeNewRegular(mac),
                          Dex::nemesis(engine) == type, Dex::takeNewClosest(type));
    Squachy::trigger(Squachy::Event::DETECTION, type, engine.lifetimeTotal(), hits, rssi, conf);
}

#if defined(TWATCH_S3)
enum class Buzz : uint8_t { ALERT, WATCH, SAMPLE };
static void twatchBuzz(Buzz kind);
#endif
static void enterAlert(const Detection& d, bool preserveQueue = false
#if SQW_SCAN_ALERT
                       , bool manualScan = false
#endif
                       ) {
#if SQW_SCAN_ALERT
    s_alertFromScan=manualScan; s_alertFromTerminal=false;
#endif
    if (state != AppState::ALERT) {
        if (!preserveQueue) s_alertQueue.clear();
        s_backToDesk = (state == AppState::DESK);
    }
    s_firstLine[0] = '\0';
    state = AppState::ALERT;
#if defined(TWATCH_S3)
    twatchBuzz(Buzz::ALERT);
#endif
    // FIRST. uiAlertInit() clears the card's banner flags, and it used to run
    // at the END of this function -- after the two uiAlertSet* calls below --
    // so it wiped them both every time. FIRST OF ITS KIND and AT NIGHT have
    // therefore never once appeared on an alert card. The spoken line still
    // worked, which is presumably why nobody noticed the banner was missing.
    s_infoPending = false;
    uiAlertInit(*canvas, d);
    uiAlertSetQueue(s_alertQueue.size());
    // The lifetime count for the type includes this one, so one means first.
    {
        const bool first = engine.lifetimeTypeCount(d.type) == 1;
        uiAlertSetFirst(first);
        // The hour, from the real clock: a tracker at two in the morning
        // is a different thing from one at lunch, and the card says so.
        const bool night = Clock::night();
        uiAlertSetNight(night);
        uiAlertSetLastFree(s_alertLastFree);
        s_alertLastFree = false;
        // Spent here so manually opened cards can never inherit the banner
        // from the last automatic tracker-flood announcement.
        uiAlertSetSpam(s_alertSpam, engine.spam().fakes(d.type));
        s_alertSpam = false;
        if (night && !first) {
            static const char* const NIGHT_LINES[] = {
                "A %s at this hour. That's not nothing.", "%s. At night. I don't love it.",
                "Who runs a %s past midnight? Noted.",   "A %s while the street's asleep. Hm.",
            };
            snprintf(s_firstLine, sizeof s_firstLine, NIGHT_LINES[random(0, 4)],
                     detectionTypeName(d.type));
        }
        if (first) {
            static const char* const FIRST_LINES[] = {
                "A %s! Never had one of those.", "First %s ever. Mark the date.",
                "New one for the book: %s.",     "A %s. So that's what they look like.",
            };
            snprintf(s_firstLine, sizeof s_firstLine, FIRST_LINES[random(0, 4)],
                     detectionTypeName(d.type));
        }
    }
    s_alertArmed = false;
    alertStart = millis();
    transitionStart = alertStart;
    lastAlertType = d.type;
    snprintf(s_alertVendor, sizeof s_alertVendor, "%s", vendorText(d));
    memcpy(s_alertName,   d.name,   sizeof s_alertName);
    lastAlertConf = d.conf;
    lastAlertHits = d.hits;
    lastAlertRssi = d.rssi;
    s_confirmDetection = d;
    // Copied rather than kept as a Detection* -- the log is a ring
    // buffer that keeps being written while the alert is up, so the
    // entry this came from can be overwritten before HUNT is tapped.
    memcpy(s_alertMac, d.mac, 6);
#if SQW_SCAN_ALERT
    if (!s_alertFromScan)
#endif
        alertTrace("POPUP_OPENED",d.type,d.mac);
    s_alertIsBle = (d.channel == 0);   // same discriminator LOG's long-press uses
    {
        const char* lbl = d.name[0] ? d.name : vendorText(d);
        strncpy(s_alertLabel, lbl, sizeof(s_alertLabel) - 1);
        s_alertLabel[sizeof(s_alertLabel) - 1] = 0;
    }
#if defined(CYD35)
    clearSharedFrameBuffer();
#endif
}

// Queue identities, not pointers into the mutable detection log. Admission is
// side-effect-free; spend the existing cooldown/auto-snooze/spam gates only
// when a waiting card actually takes the screen.
static void collectQueuedAlert(const Detection& candidate) {
#if SQW_SCAN_ALERT
    // Manual inspection is not an automatic catch screen.
    if (s_alertFromScan && state == AppState::ALERT) return;
#endif
    if (Security::locked()) { s_alertQueue.clear(); return; }
    if (state != AppState::ALERT && state != AppState::CLEAR) return;
    const Detection* d = &candidate;
    alertTrace("DETECTION_REGISTERED",d->type,d->mac);
    if (state == AppState::ALERT && d->type == lastAlertType && memcmp(d->mac,s_alertMac,6)==0) {
        alertSuppressed(*d,"ACTIVE_ID"); return;
    }
    const bool always = IgnoreList::alwaysAlert(d->mac);
    if (always && state == AppState::CLEAR && (uint32_t)(millis()-d->firstSeen)>=250u) {
        alertSuppressed(*d,"OLD_VISIT"); return;
    }
    if (!alertPolicyReady(*d,always)) return;
    if (s_alertQueue.push(d->mac,d->type))
        alertTrace("ALERT_QUEUED",d->type,d->mac);
    else alertSuppressed(*d,"DUP_OR_FULL");
}
static bool nextQueuedAlert() {
    if (Security::locked()) { s_alertQueue.clear(); return false; }
    AlertQueue<DetectionType,4>::Entry q;
    while (s_alertQueue.pop(q)) {
        const Detection* d = engine.findDetection(q.mac,q.type);
        if (!d || !d->active || !Settings::typeEnabled(d->type)) {
            alertTrace("ALERT_SUPPRESSED",q.type,q.mac,"STALE_OR_OFF"); continue;
        }
        if (!alertMayInterrupt(*d)) continue;
        const Detection copy = *d;
        uiAlertSetRedacted(false);
        enterAlert(copy,true);
        return true;
    }
    return false;
}
static void acknowledgeAlert() __attribute__((noinline));
static void acknowledgeAlert() {
#if SQW_SCAN_ALERT
    if(s_alertFromScan){s_alertFromScan=false;s_infoPending=false;InfoCard::clear();if(Security::locked() || s_alertFromTerminal)enterClear();else enterRawScanCached(s_alertScanBle);return;}
#endif
    alertTrace("POPUP_DISMISSED",lastAlertType,s_alertMac);
    squachyCatch(lastAlertType, s_alertMac, lastAlertHits, lastAlertRssi, lastAlertConf);
    if (!nextQueuedAlert()) enterClear();
}

static void enterWatchAlert(bool fromRoster = false) {
    s_alertQueue.clear();
    s_watchAlertFromRoster = fromRoster;
    state = AppState::WATCH_ALERT;
#if defined(TWATCH_S3)
    twatchBuzz(Buzz::WATCH);
#endif
    watchAlertStart = millis();
    s_watchAlertArmed = false;
    transitionStart = watchAlertStart;
    uiWatchAlertInit(*canvas, !fromRoster); // preserve roster position on manual OPEN ALERT
#if defined(CYD35)
    clearSharedFrameBuffer();
#endif
}

// HUNT is a drill-down, not a one-way trip to CLEAR. Remember the screen
// that launched it so BACK/STOP can return to the user's working context.
// Raw-scan returns reopen the cached result list; they do not silently run
// another radio sweep and move the user's rows around.
enum class HuntReturn : uint8_t { HOME, LOG, RAWSCAN_BLE, RAWSCAN_WIFI };
static HuntReturn s_huntReturn = HuntReturn::HOME;

static void enterLog() {
    state = AppState::LOG;
    transitionStart = millis();
    s_confirmPending = false;
    s_infoPending    = false;
    uiLogInit(*canvas);
}

// Category pages reuse LOG's device actions, not a second Watch/Hunt UI.
static void enterCategoryLog(DetectionType category) {
    enterLog();
    uiLogSetCategory(category);
}

// Capture a real device snapshot BEFORE presenting a WATCH/HUNT/IGNORE
// action. The live ring can change while a menu is open; the menu never
// holds a pointer into a slot that may be overwritten.
static bool armLogConfirmAt(int x, int y) {
    const int row = uiLogRowAt(tft, x, y, tft.width(), tft.height());
    const Detection* d = row >= 0 ? uiLogRow(engine, row) : nullptr;
    if (!d) return false;
    memcpy(s_confirmMac, d->mac, 6);
    s_confirmIsBle = (d->channel == 0);
    s_confirmType = d->type;
    s_confirmDetection = *d;
    snprintf(s_confirmVendor, sizeof s_confirmVendor, "%s", vendorText(*d));
    memcpy(s_confirmName, d->name, sizeof s_confirmName);
    s_confirmLabelIsName = d->name[0] != 0;
    const char* lbl = s_confirmLabelIsName ? d->name : vendorText(*d);
    strncpy(s_confirmLabel, lbl, sizeof(s_confirmLabel) - 1);
    s_confirmLabel[sizeof(s_confirmLabel) - 1] = 0;
    s_confirmPending = true;
    s_confirmArmed = false;
    return true;
}

static bool    s_rawScanIsBle = true;
static bool    s_rawScanCachedView = false;

static void enterRawScan(bool isBle) {
    state = AppState::RAWSCAN;
    transitionStart = millis();
    s_rawScanIsBle = isBle;
    s_rawScanCachedView = false;
    s_confirmPending = false;
    // Identical scan entry and UI path to the working 2.8-inch CYD.
    // Memory headroom on CYD32 comes from its smaller buffered sprite
    // at boot, not from deleting/recreating the sprite during a scan.
    if (isBle) engine.startRawBleScan();
    else       engine.startRawWifiScan();
    uiRawScanInit(*canvas, isBle);
}

// Return from WATCH/HUNT to exactly the list the user was working from.
// Do not call uiRawScanInit(): its scroll reset and STARTED reaction are for
// a new sweep, not for reopening an existing result set.
static void enterRawScanCached(bool isBle) {
    state = AppState::RAWSCAN;
    transitionStart = millis();
    s_rawScanIsBle = isBle;
    s_rawScanCachedView = true;
    s_confirmPending = false;
}

static void returnFromHunt() {
    const HuntReturn dest = s_huntReturn;
    s_huntReturn = HuntReturn::HOME;  // a later unrelated HUNT starts clean
    switch (dest) {
        case HuntReturn::LOG:          enterLog();                break;
        case HuntReturn::RAWSCAN_BLE:  enterRawScanCached(true);   break;
        case HuntReturn::RAWSCAN_WIFI: enterRawScanCached(false);  break;
        default:                       enterClear();        break;
    }
}

static void enterSettings() {
    restoreFrameBuffer();   // lent to a download that did not end in a restart
    Settings::deskActive(false);
    Theme::releaseClockBackdrop();
    state = AppState::SETTINGS;
    transitionStart = millis();
#if defined(CYD) && !defined(CYD32) && !defined(CYD35) && \
    !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    if (frameBufferOk && s_recoveryBands > 1) {
        // canvas points at the physical LCD in R1 band-recovery mode.
        // Reset SETTINGS offscreen, not by wiping a live physical panel
        // just as the buffered SD FILES transitions to it.
        uiSettingsInit(frame);
    } else
#endif
    uiSettingsInit(*canvas);
}

static void enterDesk() {
    Settings::deskActive(true);
    state = AppState::DESK;
    transitionStart = millis();
    uiDeskInit(*canvas);
}

static bool s_sdFilesDirty = true;
static uint16_t s_sdFilesLastW = 0, s_sdFilesLastH = 0;
static bool s_sdFilesLastReady = false;
static bool s_sdFilesNeedsReload = false;
static uint32_t s_sdFilesNextStatusDraw = 0;
static void enterSdFiles() {
    s_sdFilesDirty = true;
    s_sdFilesNeedsReload = false;
    s_sdFilesLastReady = engine.sd().ready();
    state = AppState::SD_FILES;
    transitionStart = millis();
    s_sdFilesNeedsReload = !SdBrowser::begin(engine.sd());
}

static void enterDiagnostics() {
    state = AppState::DIAGNOSTICS;
    transitionStart = millis();
    OtaCore::refreshOther();    // reads flash: once on the way in, not per frame
    uiDiagnosticsInit(*canvas);
}

static void enterUpdate() {
    Theme::releaseClockBackdrop();   // the download wants every byte
    state = AppState::UPDATE;
    transitionStart = millis();
    uiUpdateInit(*canvas);
}

#if SQUACH_MESH
// ---- the squad update -----------------------------------------------------
// A nudge heard on the mesh waits here until the main screen is showing,
// then becomes the countdown. Three minutes and it is forgotten: a nudge
// from a while ago is not something to act on when a menu finally closes.
static MeshTalk::NudgeIn s_nudge = {};
static bool              s_nudgePending = false;
static const uint32_t    NUDGE_HOLD_MS  = 180000;
static const uint16_t    NUDGE_COUNT_S  = 30;

// The update a nudge started, driven from the UPDATE state's tick in place
// of the taps the manual flow takes. The shared network is used once and
// wiped the moment it has been handed to the radio.
static struct {
    bool     active = false, connected = false, installed = false, haveCreds = false;
    uint32_t failAt = 0;
    char     ssid[MeshMsg::WIFI_SSID_MAX + 1] = "";
    char     pass[MeshMsg::WIFI_PASS_MAX + 1] = "";
} s_auto;

static void enterNudge() {
    state = AppState::NUDGE;
    transitionStart = millis();
    lastTouch = transitionStart;     // undims a sleeping screen, like an alert
    if (s_screenDimmed) { s_screenDimmed = false; applyBrightness(); }
    uiNudgeInit(*canvas, s_nudge.from, s_nudge.ver, NUDGE_COUNT_S, transitionStart);
}

static void enterBingo() {
    state = AppState::BINGO;
    transitionStart = millis();
    uiBingoInit(*canvas);
}

static void enterDex() {
    state = AppState::DEX;
    transitionStart = millis();
    uiDexInit(*canvas);
}

static void enterSquadUpdate() {
    state = AppState::SQUAD_UPDATE;
    transitionStart = millis();
    // The scan behind SHARE WIFI: which saved network is in this room. Mesh
    // keeps its radio through a WiFi scan (only an update takes that), so
    // the nudge can still go out while this is running.
    engine.startRawWifiScan();
    uiSquadUpdateInit(*canvas);
}

static void enterInvite() {
    state = AppState::INVITE;
    transitionStart = millis();
    lastTouch = transitionStart;
    if (s_screenDimmed) { s_screenDimmed = false; applyBrightness(); }
    uiInviteInit(*canvas);
}

// INVERT and ROT on the console -- see clock.cpp. Consumed in loop().
volatile bool g_consoleInvert = false;
volatile bool g_consoleAdc = false;
volatile bool g_consoleXyzzy = false;
volatile bool g_consoleLegend = false;
volatile bool g_consoleJail = false;
volatile bool g_consoleOutfitSet = false;
volatile int8_t g_consoleOutfit = -1;
volatile bool g_consoleFree = false;      // ADC: spare input-only analog pins on ESP32 CYD hardware
volatile bool g_consoleRotate = false;
volatile bool g_consoleRadioTest = false; // RADIO TEST: cycle even on the cable with the screen on (bench)
volatile bool g_consoleBatt    = false;   // BATT: one reading, now
volatile bool g_consoleBattLog = false;   // BATTLOG: every sample kept, newest first
volatile bool g_consoleHeal = false;  // RADIO HEAL: take the self-heal path now, as if deaf (watch)
volatile bool g_consoleXtal = false;   // XTAL: CLOCK CHECK from the console (watch)
volatile bool g_consoleMotion = false; // MOTION: the motion sensor's reading and verdict (watch)
volatile bool g_consoleBuzz = false;  // BUZZ: play the alert pattern now and report the driver (watch)
volatile bool g_consoleRtc = false;   // RTC: read the clock chip (watch)
volatile bool g_consolePmu = false;   // PMU: dump the power chip's registers (watch)

#ifdef BENCH_TOOLS
// UPDATE NOW and UPDATE STOP on the console, for the bench: the unattended
// version of the update the squad nudge does, and of the CANCEL button.
// Bench builds only.
volatile bool g_benchUpdateNow  = false;
volatile bool g_benchUpdateStop = false;
#endif

// Why OtaWifi::begin() said no. It refuses while the board is locked, and
// also while a cancelled attempt's task is still unwinding the request it was
// waiting on -- a second or two, and nothing the owner did wrong.
static const char* updateRefusedWhy() {
    return Security::locked() ? "Unlock the board first" : "Try again in a moment";
}

static void startNudgedUpdate() {
    s_auto = {};
    if (!OtaWifi::hasSaved())
        s_auto.haveCreds = MeshTalk::takeNudgeWifi(s_nudge, s_auto.ssid, s_auto.pass);
    if (!OtaWifi::hasSaved() && !s_auto.haveCreds) {
        Theme::showToast("NO WIFI TO USE", "Do one WiFi update by hand first", Theme::AMBER);
        enterClear();
        return;
    }
    enterUpdate();
    engine.startUpdateRadio();
    lendFrameToDownload();
    if (!OtaWifi::begin()) {
        restoreFrameBuffer();
        engine.stopUpdateRadio();
        memset(s_auto.pass, 0, sizeof s_auto.pass);
        Theme::showToast("CAN'T START UPDATE", nullptr, Theme::AMBER);
        enterClear();
        return;
    }
    s_auto.active = true;
    Serial.printf("[nudge] updating on %s's word, network %s\n", s_nudge.from,
                  OtaWifi::hasSaved() ? "saved" : "shared");
}

// The taps the manual flow would make, made by the tick instead.
static void autoUpdateTick(uint32_t now) {
    if (!s_auto.active) return;
    const OtaWifi::State ws = OtaWifi::state();
    if (ws == OtaWifi::State::PICK && !s_auto.connected) {
        s_auto.connected = true;
        if (OtaWifi::hasSaved()) OtaWifi::connectSaved();
        else                     OtaWifi::connect(s_auto.ssid, s_auto.pass, false);
        memset(s_auto.pass, 0, sizeof s_auto.pass);
    } else if (ws == OtaWifi::State::READY && !s_auto.installed) {
        s_auto.installed = true;
        if (OtaWifi::upToDate()) {
            // The nudge said newer; the site disagrees. Nothing to do, and
            // Bluetooth is already gone, so this restarts the board.
            s_auto.active = false;
            if (!OtaWifi::end()) { engine.stopUpdateRadio(); enterClear(); }
        } else {
            MeshTalk::markNudged();
            lendFrameToDownload();
            OtaWifi::install();
        }
    } else if (ws == OtaWifi::State::FAILED) {
        // On screen for a minute, then back to work on the old version.
        if (!s_auto.failAt) s_auto.failAt = now;
        else if (now - s_auto.failAt > 60000) {
            s_auto.active = false;
            if (!OtaWifi::end()) { engine.stopUpdateRadio(); enterClear(); }
            else uiUpdateInit(*canvas);
        }
    } else if (ws == OtaWifi::State::OFF && !OtaCore::restartPending()) {
        s_auto.active = false;      // somebody tapped CANCEL
    }
}
#endif

// The frame buffer, handed back: 77 KB at 320x240, the biggest single
// allocation on the heap. The duress wipe does it because the board is
// about to restart and the copying the wipe does ran the heap dry without
// it. Afterwards the screens draw straight to the panel, the fallback a
// failed rotate already uses.
static void releaseFrameBuffer(const char* who, bool clearPanel = true) {
#if defined(FREENOVE35_N)
    // PSRAM sprite is the only drawable surface; it does not compete with TLS internal heap.
    (void)who;(void)clearPanel;return;
#endif
#if !defined(CYD35)
    if (!frameBufferOk) return;
    frame.deleteSprite();
    frameBufferOk = false;
    canvas = &tft;
    // A saved-network USE check must not blank the LCD when freeing the
    // framebuffer: that used to cause an obvious full-screen flash at tap.
    if (clearPanel) tft.fillScreen(Theme::BG);
    Serial.printf("[%s] frame buffer released: largest block %lu\n", who,
                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
#else
    (void)who;
#endif
}

// A WiFi download lends it out too. The buffer went back to being kept
// through updates in v1.12.0, once plain HTTP had done away with the one
// 17 KB block TLS wanted -- but it is not one block the download needs, it
// is room: the WiFi driver and the TCP stack take every packet out of the
// heap, and by v1.19.0 the board had 18 KB free and a 6 KB largest block
// the moment the download began. The first 16-30 KB arrived, then nothing
// could be received, and the connection closed. So the buffer is lent from
// INSTALL until the board is back on an ordinary screen; the update screen
// already knows how to draw without it. A successful update restarts; a
// failed or cancelled one gets the buffer back on its way out, or, if the
// heap will not give a 77 KB block again, draws unbuffered until a restart
// (the same fallback a failed rotate takes).
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
// R11: a full 320x240 RGB332 buffer is 76,800 bytes. Only *attempt*
// it if a 64 KiB radio/GPS/SD heap reserve and 24 KiB largest-block
// reserve (plus an 8 KiB allocation cushion) are available beforehand.
// Check both again AFTER allocation; keep original HALF8 if either fails.
// The pixel buffer must stay in ordinary 8-bit internal heap.
static bool cyd32CanTryFull8() {
    const uint32_t pixels = (uint32_t)tft.width() * (uint32_t)tft.height();
    return ESP.getFreeHeap() >= pixels + 64u * 1024u + 8u * 1024u &&
           heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >=
               pixels + 24u * 1024u + 8u * 1024u;
}
static bool cyd32Full8ReservesIntact() {
    return ESP.getFreeHeap() >= 64u * 1024u &&
           heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= 24u * 1024u;
}
#endif
static bool s_frameLent = false;
// Number of vertical sprite bands in ordinary (non-CYD35) builds. Normal
// operation uses a full frame (1). After an OTA check, fragmented ESP32 heap
// can make 76.8 KB / 38.4 KB contiguous allocations impossible. Recover
// with the smallest power-of-two band count that fits: 2, 4, 8, or 16.
// Every supported 240x320 / 320x240 rotation divides evenly by those counts.
static void lendFrameToDownload(bool preservePanel) {
#if defined(FREENOVE35_N)
    (void)preservePanel;return;
#endif
    if (!frameBufferOk) return;
    releaseFrameBuffer(preservePanel ? "wifi-use" : "ota", !preservePanel);
    s_recoveryBands = 1;
    s_frameLent = true;
}
static void restoreFrameBuffer() {
    if (!s_frameLent) return;
#if defined(CYD)
    // Both classic CYDs lend their framebuffer during saved WiFi USE.
    // USE temporarily lends the full ~77KB sprite so FreeRTOS and the
    // WiFi STA driver can allocate during association. Do not steal the
    // memory back before its worker finishes and radio detection resumes.
    if (OtaWifi::savedTestState() != OtaWifi::SavedTest::IDLE) return;
#endif
#if defined(CYD35)
    // CYD35 keeps its half-screen sprite during OTA: nothing to allocate.
    s_frameLent = false;
#else
    if (frameBufferOk) { s_frameLent = false; return; }
    // end() puts OTA in OFF immediately, but its worker may still be
    // unwinding an HTTPS request and holding the heap we need for 320x240.
    if (OtaWifi::state() != OtaWifi::State::OFF || OtaWifi::taskActive()) return;
    // Keep the loan outstanding after an allocation failure. The worker's
    // last TLS allocations may take time to unwind, and we can recover
    // without rebooting once a contiguous block becomes available.
    static uint32_t nextAttempt = 0;
    const uint32_t now = millis();
    if (nextAttempt && (int32_t)(now - nextAttempt) < 0) return;
    nextAttempt = now + 2000;
    frame.setColorDepth(8);
    bool recovered = false;
    // The first Wi-Fi check on tested hardware leaves only a 51 KB largest
    // block: 2 bands of 38.4 KB work. A *second* check can leave only 32 KB,
    // so the 2-band retry fails forever unless we can step down to 4+ bands.
    // All drawing stays buffered: the same sprite is reused one band at a
    // time and the framebuffer never writes erase-then-redraw directly to
    // the display. 16 bands needs just 4,800 bytes on 320x240 CYDs.
    for (uint8_t bands = 1; bands <= 16; bands <<= 1) {
        if (tft.height() % bands != 0) continue;
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
        // A fragmented post-Wi-Fi heap is not equivalent to boot memory.
        // Don't silently steal 76.8KB from radio/GPS by retrying FULL8
        // without the exact same pre/post-allocation reserve checks.
        if (bands == 1 && !cyd32CanTryFull8()) continue;
#endif
        const int bandHeight = tft.height() / bands;
        if (!frame.createSprite(tft.width(), bandHeight)) continue;
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
        if (bands == 1 && !cyd32Full8ReservesIntact()) {
            frame.deleteSprite();
            continue;
        }
#endif
        frame.setTextSize(1);
        frameBufferOk = true;
        s_recoveryBands = bands;
        canvas = (bands == 1) ? (TFT_eSPI*)&frame : &tft;
        s_frameLent = false;
        nextAttempt = 0;
        FramePush::invalidate();
        if (bands == 1) {
            Serial.println("[ota] frame buffer restored after WiFi cleanup");
        } else {
            Serial.printf("[ota] recovered %u-band frame buffer (%lu bytes; largest free %lu)\n",
                          (unsigned)bands,
                          (unsigned long)(tft.width() * bandHeight),
                          (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        }
        recovered = true;
        break;
    }
    if (!recovered) {
        Serial.printf("[ota] frame buffer still unavailable (largest block %lu); will retry\n",
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
#endif
}

static void enterWifiPass(const char* ssid) {
    state = AppState::WIFI_PASS;
    transitionStart = millis();
    uiWifiPassInit(*canvas, ssid);
}

// WIFI NETWORKS, and the scan it adds from. The password keyboard is the
// update flow's; this flag says whose turn it is when it comes back.
static bool s_passForNets = false;
// The screen this board lives on: the desk for a board on a desk, the main
// screen for every other one. Where anything that took the screen over goes
// when it is done -- the update window, and BINGO's OK.
static void goHome() {
    if (Settings::deskWanted()) enterDesk();
    else                        enterClear();
}
static bool s_sysPropsFromSettings = false;
static void enterSysProps(bool fromSettings = false) {
    s_sysPropsFromSettings = fromSettings;
    state = AppState::SYS_PROPS;
    transitionStart = millis();
    // Squachy said this line out loud until now, and two boards talking to
    // each other painted over it. Taken here so he does not say it twice.
    (void)OtaCore::takeAvailableNotice();
    uiSysPropsInit(*canvas);
}

static void enterWifiNets() {
    state = AppState::WIFI_NETS;
    transitionStart = millis();
    uiWifiNetsInit(*canvas);
}
static void enterWifiAdd() {
    state = AppState::WIFI_ADD;
    transitionStart = millis();
    // Same Wi-Fi scan start as the 2.8-inch. No release of the screen
    // framebuffer during RF scanning, which caused direct-panel flicker.
    engine.startRawWifiScan();
    uiWifiAddInit(*canvas);
}

static void enterHunt(HuntReturn returnTo = HuntReturn::HOME) {
    s_huntReturn = returnTo;
    state = AppState::HUNT;
    transitionStart = millis();
    uiHuntInit(*canvas);
}

static void enterHuntList() {
    engine.deactivateHunt();
    state = AppState::HUNT_LIST;
    transitionStart = millis();
    uiHuntInit(*canvas);
}

static void enterWatchList(bool preserveScroll = false) {
    engine.deactivateWatch();
    state = AppState::WATCH_LIST;
    transitionStart = millis();
    // When returning from a manually opened alert, the roster will
    // repaint itself on the first frame. Do not reset the scroll
    // position via uiWatchAlertInit(): the user should land on the row
    // they just inspected, including after ACK, REMOVE, or timeout.
    if (!preserveScroll) uiWatchAlertInit(*canvas);
}

// The same WATCH card can be opened automatically or via WATCH TARGETS.
// Only the latter returns to the roster. Reset the origin flag before
// transitioning so later background alerts always return to CLEAR.
static void leaveWatchAlert() {
    const bool backToRoster = s_watchAlertFromRoster;
    s_watchAlertFromRoster = false;
    if (WatchAlertActions::returnPage(backToRoster) == WatchAlertActions::ReturnPage::ROSTER)
        enterWatchList(true);
    else
        enterClear();
}

// true when reached via the first-boot flow (DONE -> CLEAR, straight
// into the normal onboarding overlay if this is also a first boot),
// false when reached later via Settings' "CHECK COLORS" row
// (DONE -> back to SETTINGS, matching OUTFIT's same back-to-where-you-
// came-from feel).
static bool s_colorCheckFromSettings = false;

static void enterColorCheck(bool fromSettings) {
    state = AppState::COLOR_CHECK;
    transitionStart = millis();
    s_colorCheckFromSettings = fromSettings;
    uiColorCheckInit(*canvas);
}

static void enterDiary() {
    state = AppState::DIARY;
    transitionStart = millis();
    uiDiaryInit(*canvas);
}

static void enterOutfit() {
    state = AppState::OUTFIT;
    transitionStart = millis();
    uiOutfitInit(*canvas);
}

static void enterIgnoreList() {
    state = AppState::IGNORE_LIST;
    transitionStart = millis();
    uiIgnoreListInit(*canvas);
}

static void enterAlertRules() {
    state = AppState::ALERT_RULES;
    transitionStart = millis();
    uiAlertRulesInit(*canvas);
}

#if SQUACH_MESH
static void enterMeshPhrase() {
    state = AppState::MESH_PHRASE;
    transitionStart = millis();
    uiMeshPhraseInit(*canvas);
}

static void enterMeshCompose() {
    state = AppState::MESH_COMPOSE;
    transitionStart = millis();
    uiMeshComposeInit(*canvas);
}

static void enterSquad(bool roster = false) {
    state = AppState::SQUAD;
    transitionStart = millis();
    uiSquadInit(*canvas, roster);
}

static void enterMeshWarn() {
    state = AppState::MESH_WARN;
    transitionStart = millis();
    uiMeshWarnInit(*canvas);
}

static void enterMeshMenu() {
    state = AppState::MESH_MENU;
    transitionStart = millis();
    uiMeshMenuInit(*canvas);
}

static void enterPhone() {
    state = AppState::PHONE;
    transitionStart = millis();
    uiPhoneInit(*canvas);
}

// The same payphone, typing a SquachMesh message instead of a name.
static void enterPhoneMessage(const char* text) {
    state = AppState::PHONE;
    transitionStart = millis();
    uiPhoneInitMessage(*canvas, text);
}
#endif

static void enterDetFilter(bool keepScroll = false) {
    state = AppState::DETECTION_FILTER;
    transitionStart = millis();
    uiDetFilterInit(*canvas, keepScroll);
}

static void enterBeaconWarn() {
    state = AppState::BEACON_WARN;
    transitionStart = millis();
    uiBeaconWarnInit(*canvas);
}

// ---- the PIN lock ------------------------------------------------------------
// SECURITY is the menu; PIN_ENTRY is the payphone asking for a PIN on its
// behalf, with BACK; LOCKED is the payphone as the lock screen, without.
enum class PinFlow : uint8_t { SET_NEW, SET_AGAIN, OFF_VERIFY, CHANGE_CUR, CHANGE_NEW, CHANGE_AGAIN,
                               DURESS_CUR, DURESS_NEW, DURESS_AGAIN, DURESS_OFF };
static PinFlow s_pinFlow = PinFlow::SET_NEW;
static char    s_pinFirst[9]  = "";   // the first entry of a confirm-by-repeating pair
static char    s_pinPromptBuf[28] = "";

static void enterSecurity() {
    state = AppState::SECURITY;
    transitionStart = millis();
    uiSecurityInit(*canvas);
}

static const char* pinFlowPrompt(PinFlow f) {
    switch (f) {
        case PinFlow::SET_NEW:
            snprintf(s_pinPromptBuf, sizeof s_pinPromptBuf, "NEW %u-DIGIT PIN", (unsigned)Security::pinLength());
            return s_pinPromptBuf;
        case PinFlow::SET_AGAIN:
        case PinFlow::CHANGE_AGAIN:
        case PinFlow::DURESS_AGAIN: return "AGAIN TO CONFIRM";
        case PinFlow::CHANGE_NEW:   return "NEW PIN";
        case PinFlow::DURESS_NEW:   return "DURESS PIN";
        default:                    return "CURRENT PIN";
    }
}

static void startPinFlow(PinFlow f, const char* prompt = nullptr) {
    s_pinFlow = f;
    state = AppState::PIN_ENTRY;
    transitionStart = millis();
    uiPhoneInitPin(*canvas, Security::pinLength(), prompt ? prompt : pinFlowPrompt(f), true);
}

static void enterLocked() {
#if SQW_SCAN_ALERT
    s_alertFromScan=false; s_alertFromTerminal=false;
#endif
    InfoCard::clear();
    s_alertQueue.clear();
    Settings::deskActive(false);
    state = AppState::LOCKED;
    transitionStart = millis();
    s_scanPickerOpen = false;
    uiPhoneInitPin(*canvas, Security::pinLength(), "LOCKED", false);
    uiPhonePinAllowForgot(true);
}

#if HAVE_NVS_ERASE
// The NVS erase that actually erases. Deleting a key only marks its entry
// erased -- the bytes sit in flash until that page is reused, and a USB cable
// can read them -- so the secrets are removed by erasing the WHOLE store and
// writing only explicitly harmless UI/device preferences back. A duress wipe
// must not preserve encounter-derived history, credentials, message material,
// PIN state, crash history, or any future namespace merely because it was not
// added to a denylist.
struct KeptEntry {
    std::string ns, key;
    nvs_type_t  type;
    uint64_t    num;
    std::vector<uint8_t> bytes;
};

static bool safeNamespaceToPreserve(const char* ns) {
    // Explicit allowlist: these contain appearance/control preferences or
    // touch calibration only. Everything else is erased by default.
    return !strcmp(ns, "settings") ||
           !strcmp(ns, "touchfit") ||
           !strcmp(ns, "touchcal") ||
           !strcmp(ns, "fn32fit") ||
           !strcmp(ns, "fn32cal") ||
           !strcmp(ns, "awoktouch") ||
           !strcmp(ns, "cyd35touch");
}

static void physicalNvsWipe() {
    std::vector<KeptEntry> kept;
    // Grown once, up front. Grown by doubling as entries arrived, the last
    // step asked for more than the heap had left and the board panicked
    // between the erase and the restart -- with the secrets already gone,
    // which is the one part that mattered, but as a crash, not a quiet reboot.
    kept.reserve(128);
    Serial.printf("[wipe] preserving safe preferences only: heap %lu\n", (unsigned long)ESP.getFreeHeap());
    nvs_iterator_t it = nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY);
    while (it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        nvs_handle_t h;
        if (safeNamespaceToPreserve(info.namespace_name) &&
            nvs_open(info.namespace_name, NVS_READONLY, &h) == ESP_OK) {
            KeptEntry e;
            e.ns = info.namespace_name; e.key = info.key; e.type = info.type; e.num = 0;
            bool ok = true;
            switch (info.type) {
                case NVS_TYPE_U8:  { uint8_t  v; ok = nvs_get_u8 (h, info.key, &v) == ESP_OK; e.num = v; break; }
                case NVS_TYPE_I8:  { int8_t   v; ok = nvs_get_i8 (h, info.key, &v) == ESP_OK; e.num = (uint64_t)(int64_t)v; break; }
                case NVS_TYPE_U16: { uint16_t v; ok = nvs_get_u16(h, info.key, &v) == ESP_OK; e.num = v; break; }
                case NVS_TYPE_I16: { int16_t  v; ok = nvs_get_i16(h, info.key, &v) == ESP_OK; e.num = (uint64_t)(int64_t)v; break; }
                case NVS_TYPE_U32: { uint32_t v; ok = nvs_get_u32(h, info.key, &v) == ESP_OK; e.num = v; break; }
                case NVS_TYPE_I32: { int32_t  v; ok = nvs_get_i32(h, info.key, &v) == ESP_OK; e.num = (uint64_t)(int64_t)v; break; }
                case NVS_TYPE_U64: { uint64_t v; ok = nvs_get_u64(h, info.key, &v) == ESP_OK; e.num = v; break; }
                case NVS_TYPE_I64: { int64_t  v; ok = nvs_get_i64(h, info.key, &v) == ESP_OK; e.num = (uint64_t)v; break; }
                case NVS_TYPE_STR: {
                    size_t n = 0;
                    ok = nvs_get_str(h, info.key, nullptr, &n) == ESP_OK;
                    if (ok) { e.bytes.resize(n); ok = nvs_get_str(h, info.key, (char*)e.bytes.data(), &n) == ESP_OK; }
                    break;
                }
                case NVS_TYPE_BLOB: {
                    size_t n = 0;
                    ok = nvs_get_blob(h, info.key, nullptr, &n) == ESP_OK;
                    if (ok) { e.bytes.resize(n); ok = nvs_get_blob(h, info.key, e.bytes.data(), &n) == ESP_OK; }
                    break;
                }
                default: ok = false; break;
            }
            nvs_close(h);
            if (ok) kept.push_back(std::move(e));
        }
        it = nvs_entry_next(it);
    }
    nvs_release_iterator(it);
    Serial.printf("[wipe] %u entries kept, heap %lu; erasing\n", (unsigned)kept.size(), (unsigned long)ESP.getFreeHeap());
    serialFlush();

    nvs_flash_erase();       // de-initialises, then erases every page
    nvs_flash_init();

    for (const KeptEntry& e : kept) {
        nvs_handle_t h;
        if (nvs_open(e.ns.c_str(), NVS_READWRITE, &h) != ESP_OK) continue;
        const char* k = e.key.c_str();
        switch (e.type) {
            case NVS_TYPE_U8:   nvs_set_u8 (h, k, (uint8_t)e.num);  break;
            case NVS_TYPE_I8:   nvs_set_i8 (h, k, (int8_t)e.num);   break;
            case NVS_TYPE_U16:  nvs_set_u16(h, k, (uint16_t)e.num); break;
            case NVS_TYPE_I16:  nvs_set_i16(h, k, (int16_t)e.num);  break;
            case NVS_TYPE_U32:  nvs_set_u32(h, k, (uint32_t)e.num); break;
            case NVS_TYPE_I32:  nvs_set_i32(h, k, (int32_t)e.num);  break;
            case NVS_TYPE_U64:  nvs_set_u64(h, k, e.num);           break;
            case NVS_TYPE_I64:  nvs_set_i64(h, k, (int64_t)e.num);  break;
            case NVS_TYPE_STR:  nvs_set_str(h, k, (const char*)e.bytes.data()); break;
            case NVS_TYPE_BLOB: nvs_set_blob(h, k, e.bytes.data(), e.bytes.size()); break;
            default: break;
        }
        nvs_commit(h);
        nvs_close(h);
    }
}
#endif

// The wipe: the secrets in NVS, the SD log, and -- on the device -- a real
// erase of the store and a restart, which also takes the RAM log, the inbox
// and every open handle to the old store with it. `after` is how the board
// comes back; see takeWipeBoot().
static void performWipe(WipeBoot after) {
    // Dark first. A duress restart has to look like any other restart, and
    // the light is the one thing visible from the back of the board.
    StatusLight::off();
    Security::wipeSecrets();
    engine.sd().wipe();
    BlackBox::wipe();        // the log and the crash history kept in flash
#if HAVE_NVS_ERASE
    // The frame buffer is 77 KB the wipe can have: the board restarts in a
    // moment and the screen is meant to go quiet anyway. Without it the copy
    // of the kept settings ran the heap dry.
    releaseFrameBuffer("wipe");
    physicalNvsWipe();
    Serial.println("[wipe] done, restarting");
    serialFlush();
    g_wipeBoot = WIPEBOOT_MAGIC | (uint8_t)after;
    delay(20);
    esp_restart();
#else
#if SQUACH_MESH
    MeshTalk::forget();
#endif
    engine.clearLog();
    engine.clearWatches();
    engine.clearHunts();
    if (after == WipeBoot::LOCKED) Security::lock();
    enterClear();
#endif
}

static void enterPower() {
    state = AppState::POWER_SAVER;
    transitionStart = millis();
    uiPowerInit(*canvas);
}

static void enterLight() {
    state = AppState::STATUS_LIGHT;
    transitionStart = millis();
    uiLightInit(*canvas);
}

#if defined(TWATCH_S3)
// The T-Watch S3's AXP2101 gates the screen backlight (ALDO2), the touch
// chip (ALDO3), the RTC's supply (ALDO1), the radio (ALDO4) and the haptic
// driver (BLDO2). Nothing on the display or touch bus answers until these
// are on, so this runs first thing in setup(). Rails and volts are LilyGo's
// own from LilyGoLib.cpp; the charger is left at the chip's defaults.
static XPowersAXP2101 s_pmu;
static bool           s_pmuOk = false;
static void twatchPowerUp() {
    Wire1.begin(10, 11);
    s_pmuOk = s_pmu.begin(Wire1, AXP2101_SLAVE_ADDRESS, 10, 11);
    if (!s_pmuOk) { Serial.println("[pmu] AXP2101 did not answer -- screen may stay dark"); return; }
    // The chip's own rail, set rather than assumed: a full power-off (a dead
    // battery) puts the PMU back to its register defaults. It read 3300
    // either way on 2026-09-23; the deaf radios that morning were not this.
    s_pmu.enableVbusVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_pmu.enableBattVoltageMeasure();
    Serial.printf("[pmu] DC1 %u mV (%s), ALDO4 %u mV, VBUS %u mV, SYS %u mV, VBUS limit code %u, charge code %u\n",
                  (unsigned)s_pmu.getDC1Voltage(), s_pmu.isEnableDC1() ? "on" : "off",
                  (unsigned)s_pmu.getALDO4Voltage(), (unsigned)s_pmu.getVbusVoltage(),
                  (unsigned)s_pmu.getSystemVoltage(), (unsigned)s_pmu.getVbusCurrentLimit(),
                  (unsigned)s_pmu.getChargerConstantCurr());
    s_pmu.setDC1Voltage(3300);
    // The USB input limit and the charge current. After a full power-off the
    // PMU is back to its register defaults, and with the cell flat the
    // system rail is whatever the USB path is allowed to pass: not enough
    // for a radio burst. 500 mA from USB, 200 mA into the cell (LilyGo's
    // own example uses 1500 and 200).
    s_pmu.setVbusCurrentLimit(XPOWERS_AXP2101_VBUS_CUR_LIM_500MA);
    s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_200MA);
    s_pmu.setSysPowerDownVoltage(2600);
    s_pmu.setALDO1Voltage(3300); s_pmu.enableALDO1();   // RTC
    s_pmu.setALDO2Voltage(3300); s_pmu.enableALDO2();   // backlight supply
    s_pmu.setALDO3Voltage(3300); s_pmu.enableALDO3();   // touch
    s_pmu.setALDO4Voltage(3300); s_pmu.enableALDO4();   // radio
    s_pmu.setBLDO2Voltage(3300); s_pmu.enableBLDO2();   // DRV2605 haptics

    s_pmu.disableDC2(); s_pmu.disableDC4(); s_pmu.disableDC5();
    s_pmu.disableDLDO2();
    // The crown is the PMU's power key. A short press is read as an IRQ flag
    // from the loop (see twatchCrownTick); a long press powers the watch off
    // in the chip itself, which is what a watch's crown should do.
    s_pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    s_pmu.clearIrqStatus();
    s_pmu.enableIRQ(XPOWERS_AXP2101_PKEY_SHORT_IRQ);
    // The clock chip's backup cell. LilyGo's own setup charges it; ours did
    // not, so the chip would lose the time the first time the battery ran
    // flat.
    s_pmu.setButtonBatteryChargeVoltage(3300);
    s_pmu.enableButtonBatteryCharge();
    delay(20);
    Serial.printf("[pmu] AXP2101 up: battery %d%%, %s\n", s_pmu.getBatteryPercent(),
                  s_pmu.isVbusIn() ? "on USB" : "on battery");
}
#endif

#if defined(FREENOVE_S3)
// One-cell LiPo through the board's 200K/200K divider to ADC1 GPIO9.
// There is no fuel-gauge IC and the charger status is not wired to the ESP32,
// so this is explicitly a voltage-derived estimate, never a charging claim.
static uint16_t freenoveS3BatteryMv() {
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(9);
    return (uint16_t)(sum / 8 * 2);
}
static uint8_t freenoveS3BatteryPct(uint16_t mv) {
    static const uint16_t MV[]  = {3300,3500,3600,3700,3750,3800,3850,3900,4000,4100,4200};
    static const uint8_t  PCT[] = {0,5,10,20,30,40,50,60,75,90,100};
    if (mv <= MV[0]) return 0;
    for (uint8_t i = 1; i < sizeof(MV)/sizeof(MV[0]); i++)
        if (mv <= MV[i]) return (uint8_t)(PCT[i-1] + (uint32_t)(PCT[i]-PCT[i-1]) * (mv-MV[i-1]) / (MV[i]-MV[i-1]));
    return 100;
}
void boardBatteryLine(char* out, size_t n) {
    static uint32_t at = 0;
    static char line[16] = "";
    const uint32_t now = millis();
    if (!line[0] || now - at >= 2000u) {
        at = now ? now : 1;
        const uint16_t mv = freenoveS3BatteryMv();
        if (mv < 2500) snprintf(line, sizeof line, "NONE");
        else snprintf(line, sizeof line, "%u%% %u.%02uV", (unsigned)freenoveS3BatteryPct(mv),
                      (unsigned)(mv/1000), (unsigned)(mv%1000/10));
    }
    snprintf(out, n, "%s", line);
}
#endif

#if defined(TWATCH_S3)
// One battery sample into the black box. See BattRecord for what it holds
// and why. Printed too, so a bench run shows the same line the ring keeps.
// ---- the haptic motor: a DRV2605 on the power chip's bus ------------------
// Driven by register, no library: out of standby, the ERM effect library,
// internal trigger, then a sequence of effect numbers and waits and GO.
// Effect 1 is a strong click, 47 a full buzz; a byte with the top bit set is
// a wait of that many tens of milliseconds.
static const uint8_t DRV_ADDR = 0x5A;
static bool s_drvOk = false;
static uint32_t s_drvAwakeAt = 0;   // when the last buzz woke it; 0 = in standby

static bool drvWrite(uint8_t reg, uint8_t v) {
    Wire1.beginTransmission(DRV_ADDR);
    Wire1.write(reg);
    Wire1.write(v);
    return Wire1.endTransmission() == 0;
}
static uint8_t drvRead(uint8_t reg) {
    Wire1.beginTransmission(DRV_ADDR);
    Wire1.write(reg);
    if (Wire1.endTransmission(false) != 0) return 0;
    if (Wire1.requestFrom(DRV_ADDR, (uint8_t)1) != 1) return 0;
    return Wire1.read();
}

// Apply the selected haptic strength. Library 1 is the driver's 1.3 V
// ERM table; library 2 is the 3 V table appropriate for the T-Watch motor.
// HIGH also raises the overdrive clamp slightly for short alert effects.
static void twatchHapticApply() {
    const uint8_t lvl = Settings::buzzStrength(); // 0 LOW, 1 MED, 2 HIGH
    drvWrite(0x03, lvl == 0 ? 0x01 : 0x02);
    drvWrite(0x17, lvl == 2 ? 0xA5 : 0x8C);
}

static void twatchHapticBegin() {
    if (!s_pmuOk) return;
    s_drvOk = drvWrite(0x01, 0x00);          // MODE: out of standby, internal trigger
    if (!s_drvOk) { Serial.println("[buzz] DRV2605 did not answer"); return; }
    drvWrite(0x02, 0x00);                    // no real-time input
    twatchHapticApply();
    drvWrite(0x1A, drvRead(0x1A) & 0x7F);    // FEEDBACK: ERM, not LRA
    drvWrite(0x1D, drvRead(0x1D) | 0x20);    // CONTROL3: ERM open loop
    drvWrite(0x01, 0x40);                    // STANDBY until a buzz: a few uA instead of ~0.5 mA
    Serial.println("[buzz] DRV2605 ready");
}

static void twatchBuzz(Buzz kind) {
    if (!s_drvOk) return;
    if (kind != Buzz::SAMPLE && !Settings::buzz()) { Serial.println("[buzz] alert, but BUZZ is off"); return; }
    // A room of Ring cameras alerts every few seconds. One buzz in ten
    // seconds for those; a device you asked to WATCH always gets through.
    static uint32_t lastAt = 0;
    const uint32_t now = millis();
    if (kind == Buzz::ALERT && lastAt && now - lastAt < 10000) return;
    lastAt = now;
    uint8_t seq[8] = { 0 };
    // Effect library numbers: 1 strong click, 14 strong buzz,
    // 15 ~750 ms alert, 16 ~1000 ms alert, 47 buzz.
    const uint8_t lvl = Settings::buzzStrength();
    if (kind == Buzz::WATCH) {               // three long buzzes
        const uint8_t e = lvl == 2 ? 16 : 47;
        seq[0] = e; seq[1] = 0x80 | 12; seq[2] = e; seq[3] = 0x80 | 12; seq[4] = e;
    } else {                                 // a double click, or double buzz
        const uint8_t e = lvl == 0 ? 1 : lvl == 1 ? 14 : 15;
        seq[0] = e; seq[1] = 0x80 | 10; seq[2] = e;
    }
    drvWrite(0x01, 0x00);                    // out of standby for this one
    s_drvAwakeAt = millis();
    for (uint8_t i = 0; i < 8; i++) drvWrite(0x04 + i, seq[i]);
    const bool go = drvWrite(0x0C, 0x01);    // GO
    Serial.printf("[buzz] %s%s\n", kind == Buzz::WATCH ? "watch alert" : kind == Buzz::ALERT ? "alert" : "sample",
                  go ? "" : " -- the motor driver did not answer");
}

// ---- the motion sensor: a BMA423 on the same bus --------------------------
// Used for one thing so far: whether the watch is sitting still, which is
// what tells a nightstand from a wrist. Raw readings only -- the step counter
// and tilt features need a program loaded into the chip, and "has it moved"
// does not. Twice a second, one six-byte read.
static const uint8_t BMA_ADDR = 0x19;
static bool     s_bmaOk = false;
static uint64_t s_moveBits[2] = { 0, 0 };   // one bit a second, the last 128 s; bit 0 is now
static uint32_t s_moveSec = 0;              // the second bit 0 stands for
static int16_t  s_acc[3];
static bool     s_accHave = false;
// A reading this far from the last one is movement. +-4 g at twelve bits is
// 512 a g, so about 0.06 g: well above the chip's noise, well below a wrist.
static const int16_t  MOVE_LSB = 30;
// Still is fewer than this many seconds with movement in the last two
// minutes. A sleeper turning over is a few; a walk is most of them.
static const uint8_t  MOVE_SECS = 10;

static bool bmaWrite(uint8_t reg, uint8_t v) {
    Wire1.beginTransmission(BMA_ADDR);
    Wire1.write(reg);
    Wire1.write(v);
    const bool ok = Wire1.endTransmission() == 0;
    delay(1);   // in its power-save mode the chip wants a gap between writes
    return ok;
}
static bool bmaRead(uint8_t reg, uint8_t* buf, uint8_t n) {
    Wire1.beginTransmission(BMA_ADDR);
    Wire1.write(reg);
    if (Wire1.endTransmission(false) != 0) return false;
    if (Wire1.requestFrom(BMA_ADDR, n) != n) return false;
    for (uint8_t i = 0; i < n; i++) buf[i] = Wire1.read();
    return true;
}

static void twatchMotionBegin() {
    if (!s_pmuOk) return;
    uint8_t id = 0;
    if (!bmaRead(0x00, &id, 1) || id != 0x13) { Serial.printf("[motion] BMA423 did not answer (id %02X)\n", id); return; }
    bmaWrite(0x7C, 0x00);    // PWR_CONF: power save off while it is set up
    bmaWrite(0x40, 0x15);    // ACC_CONF: averaging mode, 2 samples, 12.5 Hz
    bmaWrite(0x41, 0x01);    // ACC_RANGE: +-4 g
    bmaWrite(0x7D, 0x04);    // PWR_CTRL: accelerometer on
    bmaWrite(0x7C, 0x03);    // PWR_CONF: power save back on, a few uA
    s_bmaOk = true;
    Serial.println("[motion] BMA423 ready");
}

static uint8_t movedSecs() {
    return (uint8_t)(__builtin_popcountll(s_moveBits[0]) + __builtin_popcountll(s_moveBits[1]));
}

// No sensor, no verdict: without one the watch counts as moving, which is
// how AUTO SNOOZE has always behaved.
static bool twatchStill() { return s_bmaOk && s_accHave && movedSecs() < MOVE_SECS; }

static void twatchMotionTick(uint32_t now) {
    if (!s_bmaOk) return;
    static uint32_t last = 0;
    if (now - last < 500) return;
    last = now;
    uint8_t b[6];
    if (!bmaRead(0x12, b, 6)) return;
    bool moved = false;
    for (uint8_t k = 0; k < 3; k++) {
        const int16_t a = (int16_t)((uint16_t)b[2 * k + 1] << 8 | b[2 * k]) >> 4;
        if (s_accHave && abs(a - s_acc[k]) > MOVE_LSB) moved = true;
        s_acc[k] = a;
    }
    const bool wasStill = twatchStill();
    // Slide the history along to this second.
    const uint32_t sec = now / 1000, n = sec - s_moveSec;
    s_moveSec = sec;
    if (n >= 128)      { s_moveBits[0] = s_moveBits[1] = 0; }
    else if (n >= 64)  { s_moveBits[1] = s_moveBits[0] << (n - 64); s_moveBits[0] = 0; }
    else if (n)        { s_moveBits[1] = (s_moveBits[1] << n) | (s_moveBits[0] >> (64 - n)); s_moveBits[0] <<= n; }
    if (moved) s_moveBits[0] |= 1;
    if (!s_accHave) { s_accHave = true; return; }
    const bool isStill = twatchStill();
    if (isStill != wasStill) Serial.printf("[motion] %s\n", isStill ? "still" : "moving");
}

// ---- the clock chip: a PCF8563 on the same bus, with a backup cell ---------
// Kept in UTC. Read once at boot, after Clock::begin(); written whenever the
// clock learns the real time from anywhere, through Clock::onSet().
static const uint8_t RTC_ADDR = 0x51;
// Our mark in the chip's minute-alarm register, with its disabled bit set
// (and alarm interrupts off in control 2), so nothing acts on it. A chip without it holds somebody else's time:
// the factory firmware leaves China time in it, eight hours off UTC, and
// believing that moved the clock by eight hours.
static const uint8_t RTC_MARK = 0xC2;   // alarm disabled, minute 42
static bool s_rtcLoading = false;   // our own set at boot: nothing to write back

static uint8_t bcd2bin(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

// Days since 1970-01-01 for a civil date, and back (Howard Hinnant's).
static int32_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}
static void civilFromDays(int32_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);
}

static void rtcWrite(uint32_t epoch) {
    if (s_rtcLoading || !s_pmuOk) return;
    int y; unsigned mo, d;
    civilFromDays((int32_t)(epoch / 86400u), y, mo, d);
    const uint32_t sod = epoch % 86400u;
    Wire1.beginTransmission(RTC_ADDR);
    Wire1.write(0x00);
    Wire1.write(0x00);                                   // control 1: running
    Wire1.write(0x00);                                   // control 2: no alarms
    Wire1.write(bin2bcd((uint8_t)(sod % 60)));           // seconds, VL cleared
    Wire1.write(bin2bcd((uint8_t)(sod / 60 % 60)));
    Wire1.write(bin2bcd((uint8_t)(sod / 3600)));
    Wire1.write(bin2bcd((uint8_t)d));
    Wire1.write((uint8_t)((epoch / 86400u + 4) % 7));    // 1970-01-01 was a Thursday
    Wire1.write(bin2bcd((uint8_t)mo));
    Wire1.write(bin2bcd((uint8_t)(y % 100)));
    bool ok = Wire1.endTransmission() == 0;
    Wire1.beginTransmission(RTC_ADDR);
    Wire1.write(0x09);
    Wire1.write(RTC_MARK);                               // minute alarm: off, and our mark
    ok = (Wire1.endTransmission() == 0) && ok;
    Serial.printf("[rtc] clock chip %s %04d-%02u-%02u %02lu:%02lu UTC\n", ok ? "set to" : "FAILED at",
                  y, mo, d, (unsigned long)(sod / 3600), (unsigned long)(sod / 60 % 60));
}

// 0 when the chip is missing, has lost the time (its VL flag), or holds
// something no build could believe.
static uint32_t rtcRead(bool* lost = nullptr, bool* foreign = nullptr) {
    if (lost) *lost = false;
    if (foreign) *foreign = false;
    if (!s_pmuOk) return 0;
    Wire1.beginTransmission(RTC_ADDR);
    Wire1.write(0x09);
    if (Wire1.endTransmission(false) != 0 || Wire1.requestFrom(RTC_ADDR, (uint8_t)1) != 1) return 0;
    if (Wire1.read() != RTC_MARK) { if (foreign) *foreign = true; return 0; }
    Wire1.beginTransmission(RTC_ADDR);
    Wire1.write(0x02);
    if (Wire1.endTransmission(false) != 0) return 0;
    if (Wire1.requestFrom(RTC_ADDR, (uint8_t)7) != 7) return 0;
    uint8_t r[7];
    for (uint8_t i = 0; i < 7; i++) r[i] = Wire1.read();
    if (r[0] & 0x80) { if (lost) *lost = true; return 0; }   // VL: the backup ran out
    const int y = 2000 + bcd2bin(r[6]);
    const unsigned mo = bcd2bin(r[5] & 0x1F), d = bcd2bin(r[3] & 0x3F);
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    const uint32_t days = (uint32_t)daysFromCivil(y, mo, d);
    return days * 86400u + bcd2bin(r[2] & 0x3F) * 3600u + bcd2bin(r[1] & 0x7F) * 60u + bcd2bin(r[0] & 0x7F);
}

// At boot: the chip's time, when it has one worth believing, sets the clock
// as a real answer -- trusted, not the ten-minute note's guess.
static void twatchRtcBegin() {
    bool lost = false, foreign = false;
    const uint32_t t = rtcRead(&lost, &foreign);
    if (t) {
        s_rtcLoading = true;
        const bool ok = Clock::setEpoch(t) && Clock::isSet();
        s_rtcLoading = false;
        Serial.printf("[rtc] clock chip says %lu: %s\n", (unsigned long)t, ok ? "clock set from it" : "not believable");
    } else {
        Serial.printf("[rtc] clock chip has no time (%s)\n", lost ? "backup ran out" : foreign ? "not set by SquachWatch" : "not answering");
    }
    Clock::onSet(rtcWrite);
    // A clock that already knew the time (kept by the ESP32 across a soft
    // reset) goes to a chip that did not.
    if (!t && Clock::trusted()) rtcWrite(Clock::nowEpoch());
}

// The WATCH page's BATTERY row: "81% 4.12V", or "CHG 81%" on the cable.
void twatchBatteryLine(char* out, size_t n) {
    if (!s_pmuOk) { snprintf(out, n, "?"); return; }
    static uint32_t at = 0;
    static char     line[16] = "";
    const uint32_t now = millis();
    if (!line[0] || now - at >= 2000) {   // two I2C reads, not one per frame
        at = now;
        const int pct = s_pmu.getBatteryPercent();
        if (s_pmu.isCharging()) snprintf(line, sizeof line, "CHG %d%%", pct);
        else snprintf(line, sizeof line, "%d%% %u.%02uV", pct, (unsigned)(s_pmu.getBattVoltage() / 1000),
                      (unsigned)(s_pmu.getBattVoltage() % 1000 / 10));
    }
    snprintf(out, n, "%s", line);
}

// The chip's own temperature sensor, read at most every two seconds: the
// settings row asks every frame, and each read starts and stops the sensor.
int twatchChipC() {
    static uint32_t at = 0;
    static int c = 0;
    const uint32_t now = millis();
    if (!at || now - at >= 2000) { at = now ? now : 1; c = (int)lroundf(temperatureRead()); }
    return c;
}

// CLOCK CHECK: the ESP32's 40 MHz crystal against the clock chip's own
// 32 kHz one. Both radios tune off the ESP32's crystal, and so does micros();
// a crystal that started up off-frequency would leave the CPU, the screen and
// USB working and both radios deaf -- and only a power cut would restart it,
// which is exactly how the deaf spells behave (2026-09-24). The clock chip's
// seconds tick is the yardstick: catch one tick, count XTAL_SECS of them,
// catch the last, and compare with micros(). Catching a tick means polling
// the chip for up to a second, so the screen stalls twice, briefly.
// Healthy is within about +-30 ppm (both crystals together); the radios need
// the ESP32's within about +-25 ppm of true.
static const uint32_t XTAL_SECS = 60;
static uint8_t  s_xtalState = 0;          // 0 never run, 1 counting, 2 done, 3 failed
static uint32_t s_xtalT0 = 0, s_xtalStartMs = 0;
static uint8_t  s_xtalSec0 = 0;
static int32_t  s_xtalPpm = 0;
static int      s_xtalChipC = 0;
// Polls the clock chip's seconds until they change; the micros() of the
// change and the new second. False if the chip did not answer or never ticked.
static bool rtcTick(uint32_t& atUs, uint8_t& sec) {
    auto readSec = [](uint8_t& s) -> bool {
        Wire1.beginTransmission(RTC_ADDR);
        Wire1.write(0x02);
        if (Wire1.endTransmission(false) != 0) return false;
        if (Wire1.requestFrom(RTC_ADDR, (uint8_t)1) != 1) return false;
        s = bcd2bin(Wire1.read() & 0x7F);
        return true;
    };
    uint8_t first;
    if (!readSec(first)) return false;
    const uint32_t t0 = millis();
    while (millis() - t0 < 1500) {
        uint8_t s;
        if (!readSec(s)) return false;
        if (s != first) { atUs = micros(); sec = s; return true; }
    }
    return false;
}
static void twatchXtalStart() {
    if (s_xtalState == 1) return;
    if (!s_pmuOk || !rtcTick(s_xtalT0, s_xtalSec0)) {
        s_xtalState = 3;
        Serial.println("[xtal] the clock chip did not tick; no check");
        return;
    }
    s_xtalState = 1;
    s_xtalStartMs = millis();
    Serial.printf("[xtal] counting %lu clock-chip seconds against micros()...\n", (unsigned long)XTAL_SECS);
}
static void twatchXtalTick(uint32_t now) {
    if (s_xtalState != 1 || now - s_xtalStartMs < (XTAL_SECS - 1) * 1000u) return;
    uint32_t t1; uint8_t s1;
    if (!rtcTick(t1, s1)) { s_xtalState = 3; Serial.println("[xtal] lost the clock chip's tick"); return; }
    const uint32_t us = t1 - s_xtalT0;
    const uint32_t n  = (us + 500000u) / 1000000u;   // whole seconds the chip counted
    if (!n || (s_xtalSec0 + n) % 60 != s1) { s_xtalState = 3; Serial.println("[xtal] the seconds did not add up"); return; }
    s_xtalPpm   = (int32_t)(((int64_t)us - (int64_t)n * 1000000) * 1000000 / ((int64_t)n * 1000000));
    s_xtalChipC = twatchChipC();
    s_xtalState = 2;
    Serial.printf("[xtal] %lu s by the clock chip took %lu us by the ESP32: %+ld ppm (chip %d C; radios heard %lu adverts, %lu frames since boot)\n",
                  (unsigned long)n, (unsigned long)us, (long)s_xtalPpm, s_xtalChipC,
                  (unsigned long)advertsSeen(), (unsigned long)wifiFramesSeen());
}
void twatchXtalLine(char* out, size_t n) {
    switch (s_xtalState) {
        case 1: {
            const uint32_t el = (millis() - s_xtalStartMs) / 1000u;
            snprintf(out, n, "%lus", (unsigned long)(el < XTAL_SECS ? XTAL_SECS - el : 0));
            break;
        }
        case 2:  snprintf(out, n, "%+ld PPM", (long)s_xtalPpm); break;
        case 3:  snprintf(out, n, "FAILED"); break;
        default: snprintf(out, n, "GO"); break;
    }
}

// STEADY POWER: DC1 -- the ESP32 and its radio -- in forced PWM, or back to
// the chip's automatic PWM/PFM. Applied at boot and on every toggle.
static void twatchApplySteady() {
    if (!s_pmuOk) return;
    s_pmu.settDC1WorkModeToPwm(Settings::steadyPower() ? 1 : 0);
    Serial.printf("[pmu] DC1 %s (reg 0x81 = %02X)\n", Settings::steadyPower() ? "forced PWM (STEADY POWER)" : "automatic PWM/PFM",
                  (unsigned)s_pmu.readRegister(0x81));
}

static void twatchBatterySample(uint8_t why) {
    if (!s_pmuOk) return;
    BlackBox::BattRecord r;
    memset(&r, 0, sizeof r);
    r.mv       = s_pmu.getBattVoltage();
    r.pct      = (uint8_t)s_pmu.getBatteryPercent();
    r.why      = why;
    r.epoch    = Clock::trusted() ? Clock::nowEpoch() : 0;
    r.upSec    = millis() / 1000u;
    r.cpuMhz10 = (uint8_t)(getCpuFrequencyMhz() / 10);
    if (s_pmu.isVbusIn())   r.flags |= BlackBox::BATT_USB;
    if (s_pmu.isCharging()) r.flags |= BlackBox::BATT_CHARGING;
    if (!s_panelAsleep)     r.flags |= BlackBox::BATT_SCREEN_ON;
    if (!s_radiosResting)   r.flags |= BlackBox::BATT_RADIOS_ON;
    r.chipC   = (int8_t)twatchChipC();
    r.steady  = Settings::steadyPower() ? 1 : 0;
    r.adverts = advertsSeen();
    r.frames  = wifiFramesSeen();
    BlackBox::noteBattery(r);
    static const char* const WHY[] = { "timer", "boot", "usb", "screen", "radio reset", "self-heal" };
    Serial.printf("[batt] %u mV  %u%%  %s%s  screen %s  cpu %u MHz  up %lu s  chip %d C  heard %lu/%lu  (%s)\n",
                  (unsigned)r.mv, (unsigned)r.pct, (r.flags & BlackBox::BATT_USB) ? "on USB" : "on battery",
                  (r.flags & BlackBox::BATT_CHARGING) ? ", charging" : "", s_panelAsleep ? "off" : "on",
                  (unsigned)getCpuFrequencyMhz(), (unsigned long)r.upSec, (int)r.chipC,
                  (unsigned long)r.adverts, (unsigned long)r.frames, WHY[why < 6 ? why : 0]);
}

// Every ten minutes, at boot, and whenever the cable or the screen changes
// state: the points where the slope of the curve changes.
static void twatchBatteryTick(uint32_t now) {
    if (!s_pmuOk) return;
    static uint32_t lastAt = 0;
    static bool first = true, wasUsb = false, wasAsleep = false;
    if (first) {
        first = false; lastAt = now;
        wasUsb = s_pmu.isVbusIn(); wasAsleep = s_panelAsleep;
        twatchBatterySample(BlackBox::BATT_WHY_BOOT);
        return;
    }
    if (wasAsleep != s_panelAsleep) {
        wasAsleep = s_panelAsleep; lastAt = now;
        twatchBatterySample(BlackBox::BATT_WHY_SCREEN);
        return;
    }
    if (now - lastAt < 600000u) return;
    lastAt = now;
    const bool usb = s_pmu.isVbusIn();   // one I2C read, ten minutes apart
    if (usb != wasUsb) { wasUsb = usb; twatchBatterySample(BlackBox::BATT_WHY_USB); return; }
    twatchBatterySample(BlackBox::BATT_WHY_TIMER);
}

// The radio duty cycle. The radios are on the cable, on with the screen
// (someone is looking), on through an alert, and on whenever anything else
// has the radio (an update, a raw scan). Otherwise they run for the on part
// of the cycle and rest for the rest of it. What "rest" means is the
// engine's business: see DetectionEngine::restRadios().
static void twatchRadioTick(uint32_t now) {
    static uint32_t phaseAt = 0, usbAt = 0;
    static bool     usb = true;
    // A rest cut short by a Bluetooth arrival is paid back on the next one,
    // so the WiFi on-time is the same as the plain cycle: the window just
    // lands when something turned up instead of on the clock.
    static uint32_t owedMs = 0, arrivalsAt = 0;
    bleArrivalsRoll(now);
    if (now - usbAt >= 2000) { usbAt = now; usb = s_pmuOk && s_pmu.isVbusIn(); s_onUsb = usb; }
    // BLE LISTEN applies on battery while POWER SAVER is on. USB keeps the
    // historical 75% receive window.
    setScanWindowBase(usb ? 75 : Settings::bleListen());
    // RADIO TEST on the console forces BLE+5/30 whatever the settings say.
    const uint8_t duty = g_consoleRadioTest ? 3 : Settings::radioDuty();
    // Only a device you asked to WATCH holds the radios awake. Every alert
    // did, and a room with a Ring camera and a Flipper in it alerts every
    // few seconds, so WiFi never got a rest at home.
    const bool alerting = (state == AppState::WATCH_ALERT);
    const bool wantOn = duty == 0 || (!g_consoleRadioTest && (usb || !s_panelAsleep)) || alerting ||
                        state == AppState::UPDATE || OtaWifi::state() != OtaWifi::State::OFF;
    uint32_t onMs = 5000, offMs = 25000;
    if (duty == 2) { onMs = 10000; offMs = 50000; }
    if (wantOn) {
        static uint32_t saidAt = 0;
        if (g_consoleRadioTest && now - saidAt >= 10000) {
            saidAt = now;
            Serial.printf("[radio] held awake: duty %u, alerting %d, app state %u, update state %u\n",
                          (unsigned)duty, (int)alerting, (unsigned)state, (unsigned)OtaWifi::state());
        }
        if (s_radiosResting) { engine.wakeRadios(); s_radiosResting = false; Serial.println("[radio] awake"); }
        phaseAt = now;
        return;
    }
    if (!s_radiosResting) {
        if (now - phaseAt < onMs) return;
        if (engine.restRadios(duty != 3)) {
            s_radiosResting = true;
            arrivalsAt = bleArrivals();
            Serial.printf("[radio] resting: %s\n", duty == 3 ? (owedMs ? "WiFi off, BLE on, paying back an early window" : "WiFi off, BLE on") : "WiFi and BLE off");
        }
        phaseAt = now;   // either way: a refused rest tries again after another on-window
    } else {
        const uint32_t rested = now - phaseAt;
        // Only with Bluetooth listening, only once a rest has settled, and
        // not on a rest that is paying back the last early one.
        const bool arrival = duty == 3 && !owedMs && rested >= 3000 && rested < offMs &&
                             bleArrivals() != arrivalsAt;
        if (arrival || rested >= offMs + owedMs) {
            owedMs = arrival ? offMs - rested : 0;
            engine.wakeRadios(); s_radiosResting = false; phaseAt = now;
            if (arrival) Serial.printf("[radio] awake early: a new Bluetooth device, %lu s into the rest\n", (unsigned long)(rested / 1000));
            else         Serial.println("[radio] awake (timed)");
        }
    }
}

// The radio self-heal. The watch's radios have gone deaf more than once --
// started, configured, hearing nothing -- sometimes both, sometimes only
// Bluetooth (2026-09-24 at work: WiFi came back by itself, Bluetooth only
// after the crown switched the watch off and on). Bluetooth is the tell: it
// listens nearly all the time, and there is hardly a place with no adverts in
// it. So: two minutes of Bluetooth listening without one advert, at any point
// in the day and not just after boot, and the watch restarts itself.
//
// Never the software kind (ESP.restart): parts of the chip, the radio's
// analog side among them, stay powered through that, and every cure seen so
// far was deeper -- the cable reset of an esptool MAC check (a whole-chip
// reset) and the crown's off-and-on. Firmware cannot reach either. The PMU's
// own "restart the SoC" (reg 0x10 bit 1) was tried first and HUNG the watch
// on the wrist until a crown hard-off (2026-09-24), so it is out. What is
// left is a second of deep sleep: the radio, the CPU and the digital core are
// powered down, and the chip's RTC timer, which needs nothing from the PMU,
// wakes it into a full boot. At most HEAL_MAX in a row: the count clears the
// moment an advert arrives, so a field with no radios in it costs two
// restarts and then waits, rather than looping.
static const uint8_t  HEAL_MAX       = 2;
static const uint32_t HEAL_DEAF_MS   = 120000;   // of Bluetooth listening, not of clock
// Power the chip down for a second and let its own timer bring it back into
// a full boot, leaving `count` in RTC memory (which deep sleep keeps) for the
// next boot to read. The black box gets a battery line first, with why, so a
// morning read-out shows every one of these.
static void twatchPowerCycle(uint8_t count, uint8_t why) {
    twatchBatterySample(why);
    Serial.println("[heal] a second of deep sleep, then a full boot");
    serialFlush();
    g_healWord = HEAL_MAGIC | (uint32_t)count;
    engine.restRadios(true);   // WiFi stopped and Bluetooth's scan asked to stop, as a rest does
    delay(100);
    esp_sleep_enable_timer_wakeup(1000000ULL);
    esp_deep_sleep_start();
}

// RADIO RESET under WATCH: two taps within three seconds, so a stray one
// does not blank the watch. Does not spend the self-heal's allowance.
static uint32_t s_radioResetArmedAt = 0;
bool twatchRadioResetArmed() {
    return s_radioResetArmedAt && millis() - s_radioResetArmedAt < 3000;
}
static void twatchRadioResetTap() {
    if (!twatchRadioResetArmed()) { s_radioResetArmedAt = millis(); if (!s_radioResetArmedAt) s_radioResetArmedAt = 1; return; }
    s_radioResetArmedAt = 0;
    Serial.printf("[heal] RADIO RESET tapped: %lu adverts and %lu WiFi frames since boot; restarting\n",
                  (unsigned long)advertsSeen(), (unsigned long)wifiFramesSeen());
    twatchPowerCycle(0, BlackBox::BATT_WHY_RESET);
}

static bool bleShouldHear() {
    // Resting with Bluetooth off (the 5/30 and 10/60 duties), a raw scan, an
    // update: none of those are the radio's fault.
    if (s_radiosResting && Settings::radioDuty() != 3) return false;
    if (onRawScanScreen() || state == AppState::UPDATE || OtaWifi::state() != OtaWifi::State::OFF) return false;
    return true;
}
static void twatchRadioHealTick(uint32_t now) {
    static bool     said = false, gaveUp = false;
    static uint32_t lastAdv = 0, lastAt = 0, deafMs = 0;
    if (!said) {
        said = true;
        lastAt = now; lastAdv = advertsSeen();
        if (s_healCount) Serial.printf("[heal] this boot is self-heal restart %u of %u\n", (unsigned)s_healCount, (unsigned)HEAL_MAX);
    }
    const bool forced = g_consoleHeal;
    g_consoleHeal = false;
    if (!forced) {
        if (now - lastAt < 1000) return;
        const uint32_t adv = advertsSeen();
        if (adv != lastAdv) {
            lastAdv = adv; deafMs = 0; gaveUp = false;
            if (s_healCount) {
                Serial.printf("[heal] hearing again after %u self-heal restart(s)\n", (unsigned)s_healCount);
                s_healCount = 0;   // the next deaf spell starts from one
            }
        } else if (bleShouldHear()) {
            deafMs += now - lastAt;
        }
        lastAt = now;
        if (deafMs < HEAL_DEAF_MS) return;
        deafMs = 0;
    }
    if (s_healCount >= HEAL_MAX) {
        if (!gaveUp) Serial.printf("[heal] still deaf after %u restarts; waiting until it hears something\n", (unsigned)s_healCount);
        gaveUp = true;
        return;
    }
    const uint8_t next = (uint8_t)(s_healCount + 1);
    Serial.printf("[heal] Bluetooth deaf: no adverts in %lu s of listening (%lu WiFi frames since boot)%s; restarting (%u of %u)\n",
                  (unsigned long)(HEAL_DEAF_MS / 1000), (unsigned long)wifiFramesSeen(), forced ? " (bench test)" : "",
                  (unsigned)next, (unsigned)HEAL_MAX);
    twatchPowerCycle(next, BlackBox::BATT_WHY_HEAL);
}

// Polled ten times a second: one I2C read of the PMU's interrupt flags. A
// short press of the crown counts as a touch, which is what wakes the screen
// and holds off the timeout; nothing else is bound to it yet.
static void twatchCrownTick(uint32_t now) {
    static uint32_t at = 0;
    if (!s_pmuOk || now - at < 100) return;
    at = now;
    // The haptic driver back to standby once the longest pattern (three
    // buzzes, about 1.5 s) is surely over.
    if (s_drvAwakeAt && now - s_drvAwakeAt > 3000) { s_drvAwakeAt = 0; drvWrite(0x01, 0x40); }
    s_pmu.getIrqStatus();
    if (s_pmu.isPekeyShortPressIrq()) {
        if (!s_screenDimmed) {
            s_crownDark = true;
            s_crownDarkAt = now;
            s_crownLitUntil = 0;
            Serial.println("[crown] screen off");
        } else {
            s_crownDark = false;
            lastTouch = now;
            Serial.println("[crown] screen on");
        }
    }
    s_pmu.clearIrqStatus();
}
#endif

// Runtime UART speed -- set per-board in platformio.ini (-DSERIAL_BAUD=...)
// for hardware confirmed to hold a faster rate cleanly; boards without
// an explicit override fall back to this conservative default rather
// than inheriting cyd's verified-fast rate on unverified hardware.
#ifndef SERIAL_BAUD
#define SERIAL_BAUD 921600
#endif

// The serial boot banner. Box-drawing and block characters, so it wants a
// UTF-8 terminal -- every monitor used with this board is one, and the
// console runs at 2,000,000 baud where a few hundred extra bytes cost
// nothing. Written out as literal characters rather than \u escapes so the
// art is legible here, which is the only place anyone will edit it.
//
// The version is NOT typed in. The line this replaced said "v1.0" from the
// day it was written to the day it was deleted, which is what happens to a
// hand-written version string. FIRMWARE_VERSION is stamped from the git tag
// at build time by extra_script.py -- the same one the boot screen and the
// diary already show.
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "unknown"
#endif
static void printBootBanner() {
    // Compact serial greeting on space-constrained boards; retain full version/reset.
#if defined(CYD) && !defined(FREENOVE35_N) && !defined(FREENOVE_S3)
    Serial.printf("SQUACHWATCH %s | last reset: %s\n", FIRMWARE_VERSION, resetReasonName());
#else
    Serial.println("╔══════════════════════════════════════════════════╗");
    Serial.println("║   .-\"\"\"-.                                        ║");
    Serial.println("║  /  ^ ^  \\     ███ S Q U A C H W A T C H ███     ║");
    Serial.println("║  | [o|o] |     surveillance detector             ║");
    // %-13.13s holds the right border in place whatever the tag turns out
    // to be: the fixed text ahead of it is 37 columns and the box is 50.
    // The precision matters as much as the width -- a working tree builds as
    // "v1.5.16-dirty" and a commit past a tag as "v1.5.16-3-g554330d", both
    // of which walk the border off the end of the line. Truncated here only;
    // the boot screen and the diary still show the version in full.
    Serial.printf ("║  |   -   |     TALKING SASQUACH  .  %-13.13s║\n", FIRMWARE_VERSION);
    // Same %-34s trick as the version line above: the reason is variable
    // length ("interrupt watchdog" is the longest at eighteen characters)
    // and the right border has to stay put.
    char rst[40];
    snprintf(rst, sizeof(rst), "last reset: %s", resetReasonName());
    Serial.printf ("║  \\  \\_/  /     %-34s║\n", rst);
    Serial.println("║   )     (      2.4 GHz  .  ESP32  .  CYD         ║");
    Serial.println("║  /_/   \\_\\                                       ║");
    Serial.println("╚══════════════════════════════════════════════════╝");

#endif

    // A panic, a watchdog or a brownout is worth shouting about rather than
    // leaving as one word inside a box. The crash itself is already sitting
    // in the coredump partition (0x3F0000, 64K -- see the partition table in
    // platformio.ini), and nobody goes looking for it unless they are told
    // it is there. This is the difference between a bug report that says
    // "it keeps restarting" and one that says which task died.
    switch (esp_reset_reason()) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_BROWNOUT:
            Serial.println("*** That was not a clean boot.");
            Serial.println("*** The crash is saved in flash. To read it out:");
            Serial.println("***   esptool read_flash 0x3F0000 0x10000 core.bin");
            Serial.println("***   espcoredump.py info_corefile -c core.bin firmware.elf");
            if (g_lastCrash.haveDump) {
                Serial.printf("*** In task %s at 0x%08lx (cause %lu, address 0x%08lx)%s\n",
                              g_lastCrash.task, (unsigned long)g_lastCrash.pc,
                              (unsigned long)g_lastCrash.cause, (unsigned long)g_lastCrash.vaddr,
                              g_lastCrash.dumpOlder ? " -- written by other firmware" : "");
                Serial.print("*** Backtrace:");
                for (uint8_t i = 0; i < g_lastCrash.btN; i++)
                    Serial.printf(" 0x%08lx", (unsigned long)g_lastCrash.bt[i]);
                Serial.println();
            }
            break;
        default:
            break;
    }
}

// ---- Arduino setup / loop ----
void setup() {
    // Before anything else can allocate: the breadcrumb has to be read out
    // while it is still the previous life's, not this one's.
    crashReportInit();
#if defined(FREENOVE35_N)
    // HWCDC buffers must be sized before begin(). A complete command and
    // several rows can survive concurrent startup/background console prints.
    Serial.setRxBufferSize(512);
    Serial.setTxBufferSize(2048);
#endif
    Serial.begin(SERIAL_BAUD);
#if defined(TWATCH_S3) || defined(FREENOVE_S3) || defined(FREENOVE35_N)
    // Native USB: with nothing reading the port, every print would otherwise
    // wait its full timeout for a host, and after the chatty first-boot
    // calibration the loop crawled so slowly the screen looked frozen black.
    // Drop the bytes instead when nobody is listening.
    Serial.setTxTimeoutMs(0);
#endif
    delay(200);
    Serial.println();
    printBootBanner();
#if defined(TWATCH_S3)
    twatchPowerUp();
#endif
#if defined(CYD35)
    // One-time diagnostic: is PSRAM actually present on this unit? The
    // "no PSRAM" conclusion driving the no-full-framebuffer tradeoff
    // (see `frame`'s declaration up top) was from an earlier pass --
    // worth confirming directly before deciding whether a PSRAM-backed
    // full double buffer is even on the table.
    Serial.printf("PSRAM found: %s (%u bytes)\n", psramFound() ? "yes" : "no", (unsigned)ESP.getPsramSize());
#endif

    // Backlight: the original board uses GPIO21 for this, the
    // JC2432W328C uses GPIO27 (confirmed by sweeping candidate pins on
    // a physical unit). Driving both HIGH is harmless either way —
    // each is simply an unused GPIO on the "other" board — and means
    // the screen lights up before we've even figured out which board
    // this is.
    //
    // GPIO21 exception on AWOK: it's TOUCH_CS there, not a spare. A
    // brief digitalWrite HIGH pre-init just holds CS deasserted and
    // would be harmless on its own, but the LEDC attach further down
    // would fight TFT_eSPI's control of the pin, so pin 21 is skipped
    // off entirely on AWOK for consistency with that.
// Not on AWOK (TOUCH_CS there) and not on either RL Phantom, where GPIO21 is
// the capacitive controller's INTERRUPT line. Driving it high at boot is the
// same mistake as the LEDC attach further down, just earlier.
#if !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R) && !defined(TWATCH_S3) && !defined(FREENOVE_S3) && !defined(FREENOVE35_N)
    pinMode(21, OUTPUT); digitalWrite(21, HIGH);
#endif
#if defined(TWATCH_S3) || defined(FREENOVE_S3) || defined(FREENOVE35_N)
    // S3 board: use its dedicated GPIO45 backlight and leave legacy CYD pins alone.
#if defined(FREENOVE35_N)
    pinMode(St77922::IO_BL,OUTPUT);digitalWrite(St77922::IO_BL,LOW);
#else
    pinMode(45, OUTPUT); digitalWrite(45, HIGH);
#endif
#else
    pinMode(27, OUTPUT); digitalWrite(27, HIGH);
#if !defined(FREENOVE32)
    pinMode(32, OUTPUT); digitalWrite(32, HIGH);  // AWOK's real BL pin; not a known-spare Freenove GPIO
#endif
#endif

#if defined(FREENOVE35_N)
    if(!St77922::begin()){Serial.println("[fatal] ST77922 init");digitalWrite(St77922::IO_BL,HIGH);while(true)delay(1000);}
    digitalWrite(St77922::IO_BL,HIGH);
    fnBootStage("panel ready",0x001F);
    fnDma=(uint16_t*)heap_caps_malloc(FN_CHUNK*2,MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL);
    if(!fnDma){fnBootStage("FATAL QSPI DMA allocation",0xF800);while(true)delay(1000);}
    St77922Touch::begin(38,39,48,47);St77922::reinit();
    fnBootStage("touch init complete",0x07FF);
#else
    tft.init();
#endif

    // Load persisted settings before the first real pixel is drawn, so
    // boot itself already reflects the saved theme/invert choice
    // instead of flashing the defaults for a moment first. Moved ahead
    // of tft.setRotation() below so that call can already use the
    // saved rotation instead of always starting from the board default.
    Settings::load();
    Clock::begin();   // after Settings: the zone is applied there, the history here
#if defined(TWATCH_S3)
    twatchRtcBegin();      // after Clock::begin(): a real time beats the note's guess
    twatchHapticBegin();
    twatchMotionBegin();
    twatchApplySteady();   // after Settings::load(), which it reads
#endif
    Security::begin();
    // Which version lives in this slot, and whether this boot is a fresh
    // update on probation or the aftermath of one that was rolled back.
    OtaCore::boot();
#if !defined(AWOK)
    // AWOK has no rotate button and stays fixed at its one physical
    // orientation (see screenRotation's own comment above) -- only
    // boards that can actually rotate restore a saved orientation.
    screenRotation = Settings::rotation();
#endif
    // Landscape (320 wide × 240 tall) — the CYD's natural orientation
    // with the ST7789 driver. The 0xC2 unlock that was here was for
    // ST7796U and will lock up an ST7789 panel; do not re-add it unless
    // we confirm the panel is actually ST7796.
    tft.setRotation(screenRotation);
#if defined(AWOK)
    // No rotate button on this board (see the rotate handler in
    // loop(), not even compiled in on AWOK) -- hide the icon too so
    // there's nothing dead-looking left in the title bar.
    Theme::setRotateIconVisible(false);
#endif
    // See PANEL_NEEDS_INVERSION's definition up top for why this XORs
    // against a per-board baseline instead of calling invertDisplay()
    // with Settings::inverted() directly.
    tft.invertDisplay(PANEL_NEEDS_INVERSION != Settings::inverted());
    applyColorOrder();
    tft.fillScreen(Theme::BG);
#if defined(FREENOVE35_N)
    fnBootStage("settings and security loaded",0x07FF);
#endif

    // Hand the digitalWrite(HIGH) backlight pins above off to LEDC PWM
    // so the settings-menu brightness slider can dim them — same
    // "drive both boards' pin, only one is really wired" reasoning as
    // the digitalWrite call, just with a duty cycle instead of a flat
    // HIGH. BL_CH_ORIG/GPIO21 is skipped on AWOK because it's TOUCH_CS
    // there (same reasoning as the digitalWrite skip above) — attaching
    // LEDC to it would fight TFT_eSPI's control of the pin.
// GPIO21 is the backlight on the 2.8" boards and NOT on two others: it is
// TOUCH_CS on AWOK, and the capacitive controller's INTERRUPT line on the RL
// Phantom. Driving a 5 kHz PWM onto either is the kind of fault that looks
// like dead touch, which is exactly how it presented on the Phantom.
#if defined(TWATCH_S3) || defined(FREENOVE_S3) || defined(FREENOVE35_N)
    // One backlight, GPIO45, on the first channel. The CYD pins below are
    // flash/PSRAM lines and the power chip's interrupt on an S3.
    ledcSetup(BL_CH_ORIG, 5000, 8);
#if defined(FREENOVE35_N)
    ledcAttachPin(St77922::IO_BL,BL_CH_ORIG);
#else
    ledcAttachPin(BL_PIN_TWATCH, BL_CH_ORIG);
#endif
#else
#if !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    ledcSetup(BL_CH_ORIG, 5000, 8);
    ledcAttachPin(BL_PIN_ORIG, BL_CH_ORIG);
#endif
    ledcSetup(BL_CH_CAP, 5000, 8);
    ledcAttachPin(BL_PIN_CAP, BL_CH_CAP);
#if !defined(FREENOVE32)
    ledcSetup(BL_CH_AWOK, 5000, 8);
    ledcAttachPin(BL_PIN_AWOK, BL_CH_AWOK);
#endif
#endif
    applyBrightness();
#if defined(CYD) && !defined(TWATCH_S3)
    pinMode(0, INPUT_PULLUP); // BOOT sampled after startup; never driven
#endif
    // A saved core clock has to be restored here too, or the setting silently
    // reverts to 240 MHz on every reboot and looks like it never took.
    applyCpuClock();
    // The light on the back, and its half-second sweep during the splash.
#if !defined(FREENOVE35_N)
    StatusLight::begin();
    StatusLight::boot(millis());
#endif

    // The boot check: a few seconds on the saved WiFi asking the site whether
    // there is a newer release, and only ever HERE, before Bluetooth exists.
    // Joining WiFi on a running board means giving Bluetooth up until the
    // next restart, so on a running board the same question is a whole mode
    // (UPDATE OVER WIFI). And before the frame buffer, too: the TLS
    // handshake wants about 40 KB in one piece, and with the buffer in place
    // the largest block is 35 KB -- measured, the first try returned -1.
    // Tells, never installs. Skipped with no saved network, with the board
    // locked, or with UPDATE CHECK off.
    bool bootCheckRan = false;
    if (takeBootCheckSkip()) {
        Serial.println("[ota] boot check skipped: the frame buffer failed after the last one");
    } else if (Settings::updateCheck() && !Security::locked() && OtaCore::available() && OtaWifi::hasSaved()) {
        bootCheckRan = true;
        // The backlight down first, for the same reason it goes down at the
        // radio start below: WiFi's RF calibration plus a full backlight is
        // more than a weak USB port holds, and the first run of this check
        // browned the Phantom out into a second boot.
        ledcWrite(BL_CH_ORIG, 24);
        ledcWrite(BL_CH_CAP,  24);
        ledcWrite(BL_CH_AWOK, 24);
#if !defined(FREENOVE35_N)
        tft.fillScreen(Theme::BG);
        tft.setTextSize(1);
        tft.setTextWrap(false);
        tft.setTextColor(Theme::CYAN, Theme::BG);
        const char* m = "CHECKING FOR UPDATES...";
        tft.setCursor((tft.width() - tft.textWidth(m)) / 2, tft.height() / 2 - 4);
        tft.print(m);
#endif
        OtaWifi::bootCheck(9000);
        tft.fillScreen(Theme::BG);
    }


#if defined(CYD35)
    // No FULL-screen double buffer on this board — confirmed on real
    // hardware that the 320x480 panel's ~150KB sprite need exceeds the
    // largest contiguous free heap block (~110KB, no PSRAM). `canvas`
    // aliases `tft` directly for this build (see its declaration up
    // top) and is what most screens draw into, unbuffered.
    //
    // The CLEAR screen is the exception: it's the most visibly animated
    // (Squachy + a background effect), so it gets a real half-height
    // sprite (~76KB at 8-bit, comfortably fits) and renders in two
    // bands via setViewport() -- see the AppState::CLEAR case in
    // loop(). `advance` on uiClearTick()/Squachy::tick()/
    // Theme::drawDigitalRain() gates state mutation to the first band
    // only, so calling them twice per logical frame doesn't double
    // animation speed.
    canvas->setTextSize(1);
    frame.setColorDepth(8);
    if (!frame.createSprite(tft.width(), tft.height() / 2)) {
        Serial.println("ERROR: cyd35 half-height frame buffer allocation failed");
    }
    frame.setTextSize(1);
#else
    // 8-bit (palette) mode: 320x240 needs ~75KB instead of ~150KB at
    // 16-bit — the full 16-bit buffer didn't fit in the available
    // contiguous heap on this board.
#if defined(FREENOVE35_N)
    frame.setColorDepth(16);
    frame.setAttribute(PSRAM_ENABLE,true);
#else
    frame.setColorDepth(8);
#endif
#if defined(TWATCH_S3)
    // 57.6 KB fits in internal RAM with room to spare, and a sprite in
    // PSRAM pushes slower and cannot go by DMA. Keep it inside.
    frame.setAttribute(PSRAM_ENABLE, false);
#endif
#if defined(CYD) && !defined(CYD32) && !defined(CYD35) && !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    // CYD 2.8 SD-in boot: user hardware showed largest contiguous block
    // 53236 after OTA boot check. A 76800-byte full RGB332 sprite cannot
    // fit and used to force a software restart. Worse, SD mounted after
    // the radios and exhausted all remaining allocatable memory.
    // Reserve radio + mesh heap by using a modest sprite on the classic
    // 2.8; the existing drawTwoBandCore can render any dividing band count.
    // No reset on allocation failure: direct LCD is a safe last resort.
    bool cyd28Allocated = false;
    for (uint8_t bands = 8; bands <= 16; bands <<= 1) {
        if (tft.height() % bands) continue;
        const int bandHeight = tft.height() / bands;
        const uint32_t wanted = (uint32_t)tft.width() * (uint32_t)bandHeight;
        const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        if (largest < wanted + 1024u) {
            Serial.printf("[frame-boot] CYD28 skip %u bands: need %lu, largest %lu\n",
                          (unsigned)bands, (unsigned long)wanted, (unsigned long)largest);
            continue;
        }
        if (!frame.createSprite(tft.width(), bandHeight)) continue;
        s_recoveryBands = bands;
        frameBufferOk = true;
        canvas = &tft;
        cyd28Allocated = true;
        Serial.printf("[frame-boot] CYD28 ready: bands=%u sprite=%lu heap=%lu largest=%lu\n",
                      (unsigned)bands, (unsigned long)wanted,
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        break;
    }
    if (!cyd28Allocated) {
        frameBufferOk = false;
        s_recoveryBands = 1;
        canvas = &tft;
        Serial.printf("[frame-boot] CYD28 DIRECT PANEL: heap=%lu largest=%lu\n",
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
#else
    // R12: CYD32 SD-in cold boot recovery, preserving R11's guarded FULL8.
    // Step down through 2/4/8/16 bands when HALF8 cannot fit the heap.
#if defined(CYD32)
    bool cyd32Allocated = false;
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    if (cyd32CanTryFull8() && frame.createSprite(tft.width(), tft.height())) {
        if (cyd32Full8ReservesIntact()) {
            cyd32Allocated = true;
            s_recoveryBands = 1;
        } else {
            frame.deleteSprite();
        }
    }
#endif
    if (!cyd32Allocated) {
        for (uint8_t bands = 2; bands <= 16; bands <<= 1) {
            if (tft.height() % bands) continue;
            const int bandHeight = tft.height() / bands;
            const uint32_t wanted = (uint32_t)tft.width() * (uint32_t)bandHeight;
            const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
            if (largest < wanted + 1024u) {
                Serial.printf("[frame-boot] CYD32 skip %u bands: need %lu + reserve, largest %lu\n",
                              (unsigned)bands, (unsigned long)wanted, (unsigned long)largest);
                continue;
            }
            if (!frame.createSprite(tft.width(), bandHeight)) {
                Serial.printf("[frame-boot] CYD32 %u-band allocation failed; retrying smaller\n",
                              (unsigned)bands);
                continue;
            }
            cyd32Allocated = true;
            s_recoveryBands = bands;
            break;
        }
    }
    if (cyd32Allocated) {
        frameBufferOk = true;
        canvas = s_recoveryBands == 1 ? (TFT_eSPI*)&frame : &tft;
        Serial.printf("[frame-boot] CYD32 ready: bands=%u sprite=%lu free=%lu largest=%lu\n",
                      (unsigned)s_recoveryBands,
                      (unsigned long)((uint32_t)tft.width() * (uint32_t)(tft.height() / s_recoveryBands)),
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    } else {
        frameBufferOk = false;
        s_recoveryBands = 1;
        canvas = &tft;
        Serial.printf("[frame-boot] CYD32 DIRECT PANEL: no sprite; free=%lu largest=%lu\n",
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
#else
    // Other boards retain their original allocation and recovery policy.
    if (!frame.createSprite(tft.width(), tft.height() / s_recoveryBands)) {
        Serial.println("ERROR: frame buffer allocation failed (low memory)");
#if defined(FREENOVE35_N)
        fnBootStage("FATAL RGB565 sprite allocation",0xF800);
        while(true)delay(1000);
#endif
    #if HAVE_NVS_ERASE
        if (bootCheckRan) {
            g_bootCheckSkip = CHKSKIP_MAGIC;
            serialFlush();
            delay(20);
            esp_restart();
        }
    #else
        (void)bootCheckRan;
    #endif
    }
#endif
#endif
    frame.setTextSize(1);
#if defined(CYD32)
    if (frameBufferOk && frame.created()) {
        Serial.printf("[frame] CYD32 %u-band buffered renderer, heap %lu/%lu\n",
                      (unsigned)s_recoveryBands,
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
#endif
#endif

 #if defined(FREENOVE35_N)
    // Confirm the sprite geometry before any renderer or physical row reader uses it.
    if (!frame.created() || !frame.getPointer() || frame.bufW()!=tft.width() || frame.bufH()!=tft.height()) {
        fnBootStage("FATAL sprite geometry",0xF800); while(true)delay(1000);
    }
    Serial.printf("[FNK0104N] inversion baseline=%d saved toggle=%d\n", (int)PANEL_NEEDS_INVERSION, (int)Settings::inverted());
    freenoveBootProgress("Framebuffer ready");
#endif

    // Builds a 512-byte lookup table and nothing else; it touches no bus
    // and can go anywhere after the display is up.
#if !defined(FREENOVE35_N)
    FramePush::begin();
#endif

#if defined(CYD35)
    // The standalone XPT2046_Touchscreen library (own SPIClass, own
    // IRQ pin) produced constant garbage reads and a free-running IRQ
    // here -- not a wrong-pin problem, a second SPI master fighting
    // TFT_eSPI for the same physical bus. Same wiring shape as AWOK
    // (touch shares the display's own SPI bus, no dedicated
    // peripheral), so this uses the same fix: drive touch entirely
    // through TFT_eSPI's own calibrateTouch()/setTouch()/getTouch()
    // path instead, which shares the bus properly. No I2C cap-touch
    // chip on this board either, so no probe -- no touch.begin(), no
    // touchSPI. All subsequent touch reads go through pollTouch()'s
    // CYD35 branch (tft.getTouch()).
    usingCapTouch = false;
    Serial.println("cyd35 build -- XPT2046 on shared VSPI bus via TFT_eSPI.");
#elif defined(TOUCH_RAW_SHARED_BUS)
    // Resistive shared-bus boards: the XPT2046 sits on the display's own SPI
    // bus, so there is no second SPI master and no capacitive probe.
    usingCapTouch = false;
#if defined(FREENOVE32)
    Serial.println("Freenove 3.2 -- XPT2046 on shared HSPI bus, raw reads + rotation maths.");
#else
    Serial.println("RL Phantom (resistive) -- XPT2046 on shared bus, raw reads + rotation maths.");
#endif
#elif defined(TWATCH_S3)
    // The T-Watch's FT6336, on I2C SDA 39 / SCL 40 at 0x38. No reset line;
    // the AXP2101 powers it (ALDO3) in twatchPowerUp(), before this runs.
    CapTouch::begin(39, 40, -1, 0x38);
    usingCapTouch = CapTouch::probe();
    Serial.println(usingCapTouch ? "T-Watch S3 -- FT6336 capacitive touch answered."
                                 : "T-Watch S3 -- FT6336 did not answer; no touch.");
#elif defined(FREENOVE35_N)
    usingCapTouch=St77922Touch::probe();
#elif defined(FREENOVE_S3)
    // FNK0104B: FT6336 at 0x38 on SDA16/SCL15 with reset on GPIO18.
    // FNK0104A has no touch controller and safely continues without touch.
    CapTouch::begin(16, 15, 18, 0x38);
    usingCapTouch = CapTouch::probe();
    Serial.println(usingCapTouch ? "Freenove S3 -- FT6336 capacitive touch answered."
                                 : "Freenove S3 -- FT6336 did not answer; no touch (FNK0104A?).");
    { char b[16]; boardBatteryLine(b, sizeof b); Serial.printf("[batt] %s\n", b); }
#elif defined(TOUCH_ON_DISPLAY_BUS)
    // AWOK's XPT2046 sits on the display's own shared VSPI bus (TOUCH_CS=21,
    // already armed by TFT_eSPI itself once awok_user_setup.h's #define
    // is in scope) and is driven entirely through TFT_eSPI's own touch
    // path -- no I2C cap-touch probe (this board has no cap-touch chip
    // at all), no touch.begin(), no touchSPI. All subsequent touch
    // reads go through pollTouch()'s AWOK branch (tft.getTouch()).
    usingCapTouch = false;
#if defined(CYD32)
    Serial.println("CYD 3.2 build -- XPT2046 on shared LCD SPI bus via TFT_eSPI.");
#else
    Serial.println("AWOK build -- XPT2046 on shared VSPI bus via TFT_eSPI.");
#endif
#else
    // Touch: probe for the capacitive controller first (I2C 0x15 on
    // SDA=33/SCL=32, reset on GPIO25 — the JC2432W328C). If it doesn't
    // answer, release the I2C bus and fall back to the resistive
    // XPT2046 on its own dedicated SPI bus (the original board) — a
    // genuinely separate HSPI peripheral on pins that don't overlap
    // the display's VSPI pins at all, so there's no GPIO-matrix
    // conflict either way.
    CapTouch::begin(CAP_SDA, CAP_SCL, CAP_RST);
    usingCapTouch = CapTouch::probe();
    if (usingCapTouch) {
        Serial.println("Capacitive touch (CST816/820) detected -- JC2432W328C-style board.");
    } else {
        Wire.end();
        Serial.println("No capacitive touch found -- assuming resistive XPT2046.");
        touchSPI.begin(TOUCH_SCK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
        touch.begin(touchSPI);
        touch.setRotation(0);
    }
#endif

#if !defined(FREENOVE35_N)
    // Recovery escape hatch: hold touch ANYWHERE for ~1s right here to
    // wipe a saved calibration back to defaults. A bad calibration can
    // make touch too inaccurate to reliably re-tap a "recalibrate"
    // button, so this needs no precision at all — just a hold anywhere
    // during the window right after boot.
    tft.fillScreen(Theme::BG);
    tft.setTextColor(Theme::AMBER, Theme::BG);
    tft.setTextSize(1);
    tft.setCursor(4, 4);
    tft.print("Hold anywhere now to reset touch calibration...");
    {
        uint32_t holdStart = 0;
        uint32_t windowStart = millis();
        while (millis() - windowStart < 1200) {
            int16_t a, b;
            bool down = usingCapTouch ? rawReadCap(a, b) : rawReadResistive(a, b);
            if (down) {
                if (holdStart == 0) holdStart = millis();
                else if (millis() - holdStart > 800) {
                    TouchCal::reset();
#if defined(TOUCH_ON_DISPLAY_BUS) || defined(CYD35)
                    // TouchCal::reset() clears the Fit and the 2.8"-style
                    // calibration; these boards' old TFT_eSPI blobs live in
                    // a namespace of their own, and SKIP would bring them
                    // straight back.
                    clearTftEspiBlobs();
#endif
                    tft.fillScreen(Theme::BG);
                    tft.setTextColor(Theme::AMBER, Theme::BG);
                    tft.setTextSize(2);
                    const char* msg = "CALIBRATION RESET";
                    tft.setCursor((tft.width() - tft.textWidth(msg)) / 2, tft.height() / 2 - 8);
                    tft.print(msg);
                    delay(1200);
                    break;
                }
            } else {
                holdStart = 0;
            }
            delay(10);
        }
    }
    tft.fillScreen(Theme::BG);

    // Touch calibration. Every board gets the five-target calibration once:
    // at first boot, and once more after updating from a firmware that used
    // the old corner calibrations, which were wrong in portrait on the 2.8"
    // and sat under the lip of a case on AWOK. A board with a mapping worth
    // keeping is offered SKIP, which keeps it and stops asking.
    //
    // Nobody touching the screen (a board on a desk, powered from USB) is
    // not an answer: the flow times out, boot carries on with the old
    // mapping, and it asks again next boot.
    //
    // Hardware only. The emulators build this file too, and their taps are
    // injected against the compiled-in ranges -- a calibration screen would
    // just sit there waiting for a finger.
    initTouchFit();
#if defined(ESP32)
    if (s_calSource != CalSource::SAVED) {
        Serial.println("Touch: no five-target calibration yet -- running it now.");
        runTouchCalibration();
    }
#endif

#endif
    // Seed the PRNG so the digital rain starts in a fresh-looking state.
#if defined(FREENOVE_S3) || defined(FREENOVE35_N)
    // Avoid guessing which S3 pins are safe ADC inputs around OPI PSRAM.
    randomSeed(esp_random());
#else
    // Analog read on a floating pin is plenty on the classic ESP32 boards.
    randomSeed(analogRead(34));
#endif

    // The backlight goes down while the radios come up, and back to your
    // setting once they are running.
    //
    // WiFi calibrates its RF front end when it starts and Bluetooth does the
    // same a moment later, and together they are the largest current the
    // board ever draws. On top of a full-brightness backlight that was more
    // than a weak USB port could hold: the JC2432W328C capacitive board
    // browned out at exactly this point on every boot -- three seconds a
    // cycle, forever -- off any supply short of a powered hub. The backlight
    // is the one large load that nobody misses for a second at boot.
    ledcWrite(BL_CH_ORIG, 24);
    ledcWrite(BL_CH_CAP,  24);
    ledcWrite(BL_CH_AWOK, 24);

    // The black box, before the radios: this boot's record -- with the crash
    // in it when there was one -- then the log as the last boot left it, so
    // nothing live has landed in the log yet. After the boot check, so the
    // record has the time when there is a network to ask.
#if defined(FREENOVE35_N)
    freenoveBootProgress("Opening persistent event log...");
#endif
    if (BlackBox::begin()) {
        BlackBox::BootRecord br;
        memset(&br, 0, sizeof br);
        br.reason = (uint8_t)g_resetReason;
        br.epoch  = Clock::trusted() ? Clock::nowEpoch() : 0;
        if (g_lastCrash.valid) {
            br.flags    |= BlackBox::BOOT_CRUMB;
            br.upSec     = g_lastCrash.uptimeMs / 1000u;
            br.heapFree  = g_lastCrash.heapFree;
            br.heapBlock = g_lastCrash.heapBlock;
            br.screen    = g_lastCrash.screen;
        }
        if (g_lastCrash.haveDump) {
            br.flags |= BlackBox::BOOT_DUMP;
            if (g_lastCrash.dumpOlder) br.flags |= BlackBox::BOOT_DUMP_OLDER;
            br.pc    = g_lastCrash.pc;
            br.cause = g_lastCrash.cause;
            strncpy(br.task, g_lastCrash.task, sizeof br.task - 1);
        }
        BlackBox::noteBoot(br);
    }

#if defined(TWATCH_S3)
    // What the watch is like at the moment the radios start. A boot that
    // ran the touch calibration first hears the room; a plain boot comes up
    // deaf. Logged so the two kinds of boot can be compared line by line.
    {
        nvs_stats_t st = {};
        nvs_get_stats(NULL, &st);
        snprintf(g_bootRadioLine, sizeof g_bootRadioLine,
                 "radios started at %lu ms; chip %.1f C; heap %lu; nvs used %u free %u; calibration %s; self-heal restart %u",
                 (unsigned long)millis(), temperatureRead(), (unsigned long)ESP.getFreeHeap(),
                 (unsigned)st.used_entries, (unsigned)st.free_entries,
                 s_calRanThisBoot ? "RAN this boot" : "skipped", (unsigned)s_healCount);
        Serial.printf("[boot] %s\n", g_bootRadioLine);
    }
#endif
 #if defined(FREENOVE35_N)
    freenoveBootProgress("Starting detection engine...");
#endif
    engine.init();
#if defined(FREENOVE35_N)
    freenoveBootProgress("Loading detection statistics...");
#endif
    // After the engine: the card leans on the lifetime counts to pick which
    // type sits out, and those are read in init().
    Bingo::begin(engine);
    Dex::begin();
    Regulars::begin();
    Squachy::setIdleProvider([]() { return Notices::idleLine(engine); });
#if SQUACH_MESH
    // After the radio is up and before anything can ask whether messages are
    // ready: this is where the crypto self-test runs, on the real cipher,
    // against a frame built by an independent implementation.
#if defined(FREENOVE35_N)
    freenoveBootProgress("Initializing SquachMesh...");
#endif
    MeshTalk::begin();
#endif
#if defined(FREENOVE35_N) || defined(FREENOVE_S3)
#if defined(FREENOVE35_N)
    freenoveBootProgress("Starting SDMMC worker...");
#endif
    engine.sd().startMonitor(); // mount asynchronously after Mesh and radios
#if defined(FREENOVE35_N)
    freenoveBootProgress("Starting shared application...");
#endif
#endif
#if defined(CYD) && !defined(CYD32) && !defined(CYD35) && !defined(AWOK) && !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
    // Only create the optional 4 KB SD presence task when enough heap
    // survives WiFi, BLE and the mandatory mesh crypto self-test.
    // If skipped, SD remains explicitly offline (not falsely mounted).
    if (ESP.getFreeHeap() >= 24000u &&
        heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= 12000u) {
        engine.sd().startMonitor();
        Serial.println("[sd] CYD28 SD monitor started after mesh init");
    } else {
        Serial.printf("[sd] CYD28 monitor deferred: heap=%lu largest=%lu\n",
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
#endif
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // The GPS UART allocation follows the mesh cipher self-test, as proven
    // necessary on the low-heap CYD ST7798 startup path.
    GpsRuntime::begin();
#endif
    applyBrightness();
    // After a wipe the board comes back the way the wipe asked: straight to the
    // main screen, unlocked, with no splash and no boot quip, after a duress
    // PIN -- so it reads as an unlock and not a restart -- or locked after the
    // tenth wrong guess.
    const WipeBoot wb = takeWipeBoot();
    if (wb == WipeBoot::UNLOCKED) {
        Security::forceUnlock();
        enterClear();
    } else {
        if (wb == WipeBoot::LOCKED) Security::lock();
        Squachy::trigger(Squachy::Event::BOOTED, DetectionType::UNKNOWN, engine.lifetimeTotal());
        enterBoot();
    }
}

// ---- PRIM: what each drawing primitive costs on the real sprite ----
// Every framerate conversation before this was a guess about whether a
// fillCircle is expensive or a gradient is, made without a single number.
// PRIM on the console draws each primitive N times into the frame buffer
// and prints the microseconds per call. The frame it scribbles on is
// repainted on the very next pass, so nothing is visible.
volatile bool g_benchPrimNow = false;
#if defined(ARDUINO_ARCH_ESP32)   // the board only: the emulator's sprite has none of this
template <typename F>
static void primTime(const char* name, uint32_t n, F body) {
    const uint32_t t0 = micros();
    for (uint32_t i = 0; i < n; i++) body(i);
    const uint32_t us = micros() - t0;
    Serial.printf("[prim] %-28s %6lu.%02lu us/call  (%lu x)\n", name,
                  (unsigned long)(us / n), (unsigned long)((us * 100UL / n) % 100), (unsigned long)n);
}
static void runPrimBench() {
    if (!frameBufferOk) { Serial.println("[prim] no frame buffer"); return; }
    ResizableSprite& f = frame;
    const int w = f.width(), h = f.height();
    volatile uint32_t sink = 0;
    Serial.printf("[prim] sprite %dx%d, 8-bit\n", w, h);
    primTime("drawFastHLine 320",   2000, [&](uint32_t i){ f.drawFastHLine(0, (int)(i & 127), w, (uint16_t)i); });
    primTime("drawFastVLine 200",   2000, [&](uint32_t i){ f.drawFastVLine((int)(i & 255), 0, 200, (uint16_t)i); });
    primTime("fillRect 20x20",      2000, [&](uint32_t i){ f.fillRect((int)(i & 255), (int)((i >> 2) & 127), 20, 20, (uint16_t)i); });
    primTime("fillRect full screen",  20, [&](uint32_t i){ f.fillRect(0, 0, w, h, (uint16_t)i); });
    primTime("drawPixel",          20000, [&](uint32_t i){ f.drawPixel((int)(i & 255), (int)((i >> 4) & 127), (uint16_t)i); });
    primTime("drawLine 100x60",     1000, [&](uint32_t i){ f.drawLine((int)(i & 127), 0, (int)(i & 127) + 100, 60, (uint16_t)i); });
    primTime("fillCircle r10",      1000, [&](uint32_t i){ f.fillCircle(20 + (int)(i & 255), 20 + (int)((i >> 2) & 127), 10, (uint16_t)i); });
    primTime("fillCircle r30",       300, [&](uint32_t i){ f.fillCircle(40 + (int)(i & 127), 40 + (int)((i >> 1) & 127), 30, (uint16_t)i); });
    primTime("fillRoundRect 30x20 r5",1000,[&](uint32_t i){ f.fillRoundRect((int)(i & 255), (int)((i >> 2) & 127), 30, 20, 5, (uint16_t)i); });
    primTime("fillEllipse 12x8",    1000, [&](uint32_t i){ f.fillEllipse(20 + (int)(i & 255), 20 + (int)((i >> 2) & 127), 12, 8, (uint16_t)i); });
    primTime("fillTriangle 30x20",  1000, [&](uint32_t i){ int x = (int)(i & 255), y = (int)((i >> 2) & 127); f.fillTriangle(x, y + 20, x + 15, y, x + 30, y + 20, (uint16_t)i); });
    f.setTextSize(1); f.setTextColor(Theme::CYAN, Theme::BG);
    primTime("print 11 chars size 1", 300, [&](uint32_t i){ f.setCursor((int)(i & 127), (int)((i >> 1) & 127)); f.print("HELLO WORLD"); });
    f.setTextSize(2);
    primTime("print 11 chars size 2", 300, [&](uint32_t i){ f.setCursor((int)(i & 63), (int)((i >> 1) & 127)); f.print("HELLO WORLD"); });
    f.setTextSize(1);
    f.setTextFont(2);
    primTime("print 11 chars font 2",  300, [&](uint32_t i){ f.setCursor((int)(i & 127), (int)((i >> 1) & 127)); f.print("HELLO WORLD"); });
    f.setTextFont(1);
    primTime("Bangers NEARBY LG",      50, [&](uint32_t i){ Theme::drawBangersText(f, 40, 60, "NEARBY", Theme::AMBER, Theme::BangersSize::LG); });
    primTime("Bangers NEARBY MD",      50, [&](uint32_t i){ Theme::drawBangersText(f, 40, 60, "NEARBY", Theme::AMBER, Theme::BangersSize::MD); });
    primTime("Theme::blend",        20000, [&](uint32_t i){ sink += Theme::blend((uint16_t)i, (uint16_t)(i * 3), (uint16_t)(i & 255)); });
    primTime("color565",            20000, [&](uint32_t i){ sink += f.color565((uint8_t)i, (uint8_t)(i >> 2), (uint8_t)(i >> 4)); });
    primTime("sinf",                20000, [&](uint32_t i){ sink += (uint32_t)(sinf((float)i * 0.01f) * 100.0f); });
    primTime("float mul+add",       20000, [&](uint32_t i){ sink += (uint32_t)((float)i * 1.7f + 3.2f); });
    primTime("int mul+add",         20000, [&](uint32_t i){ sink += i * 17u + 3u; });
    // The library's own versions of the four the sprite subclass takes over,
    // so the gain is on the record next to the cost. And then the proof.
    primTime("drawPixel (library)",  20000, [&](uint32_t i){ f.basePixel((int)(i & 255), (int)((i >> 4) & 127), (uint16_t)i); });
    primTime("drawFastVLine 200 (library)", 2000, [&](uint32_t i){ f.baseVLine((int)(i & 255), 0, 200, (uint16_t)i); });
    primTime("drawLine 100x60 (library)",   1000, [&](uint32_t i){ f.baseLine((int)(i & 127), 0, (int)(i & 127) + 100, 60, (uint16_t)i); });
    primTime("11 chars size 1 (library)",    300, [&](uint32_t i){ for (int k = 0; k < 11; k++) f.baseChar((int)(i & 127) + k * 6, (int)((i >> 1) & 127), (uint16_t)('A' + k), Theme::CYAN, Theme::BG, 1); });
    primTime("11 chars size 1 (fast)",       300, [&](uint32_t i){ for (int k = 0; k < 11; k++) f.drawChar((int)(i & 127) + k * 6, (int)((i >> 1) & 127), (uint16_t)('A' + k), Theme::CYAN, Theme::BG, 1); });
    primTime("11 chars size 2 (library)",    300, [&](uint32_t i){ for (int k = 0; k < 11; k++) f.baseChar((int)(i & 63) + k * 12, (int)((i >> 1) & 127), (uint16_t)('A' + k), Theme::CYAN, Theme::BG, 2); });
    primTime("11 chars size 2 (fast)",       300, [&](uint32_t i){ for (int k = 0; k < 11; k++) f.drawChar((int)(i & 63) + k * 12, (int)((i >> 1) & 127), (uint16_t)('A' + k), Theme::CYAN, Theme::BG, 2); });
    const int bad = f.selfCheck(Serial);
    Serial.printf("[check] %s\n", bad == 0 ? "every fast path is pixel-identical to the library" : "FAST PATHS DIFFER -- do not ship");
    primTime("index arithmetic only",20000, [&](uint32_t i){ sink += (uint32_t)((int)(i & 255) + (int)((i >> 4) & 127)); });
    Serial.printf("[prim] done (%lu)\n", (unsigned long)sink);
}
#endif

// ---- Frame timing ----
// Wall-clock cost of the two things that actually set the frame rate:
// pushing the sprite over SPI, and everything else put together. Both
// are exponentially smoothed (1/8 per frame) because the raw per-frame
// numbers jitter by several ms and are unreadable on a live screen.
//
// The push is the interesting one: it's a fixed 153,600 bytes at
// 16bpp, so it costs whatever SPI_FREQUENCY says it costs and nothing
// else in the firmware can move it. At 40MHz that's ~30.7ms, which is
// most of a frame -- reading the real number here is the only way to
// tell whether a change to that clock did what the arithmetic claims.
static uint32_t s_pushUsAvg  = 0;
static uint32_t s_frameUsAvg = 0;
static uint32_t s_loopsSinceSay = 0;
static uint32_t s_pushAccumUs = 0;   // summed within a frame: cyd35 pushes twice
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
static uint32_t s_cyd32OnePassDrawUs = 0;  // FULL8 BOOT/CLEAR paint, not radio/input work
#endif

// Stage 2: keep radio/input logic free to loop quickly without repainting the
// animated CLEAR screen faster than a person can see. 30 fps is above the
// mascot's own 120 ms step cadence and preserves smooth time-based background
// motion; slower boards naturally render below this and are never delayed.
static const uint32_t CLEAR_RENDER_MS = 33;
static uint32_t s_clearLastRenderAt = 0;
static uint32_t s_clearRenderScreenAt = 0;
static bool     s_clearStaticKeyValid = false;
static uint32_t s_clearStaticKey = 0;
static uint32_t s_clearDrawsSinceSay = 0;
static uint32_t s_clearCadenceSkipsSinceSay = 0;
static uint32_t s_clearStaticSkipsSinceSay = 0;
static uint32_t s_clearSleepSkipsSinceSay = 0;

static bool clearAnyActive(const DetectionEngine& eng) {
    for (uint8_t i = 0; i < (uint8_t)DetectionType::COUNT; i++)
        if (eng.countByType((DetectionType)i) > 0) return true;
    return false;
}

static inline void clearKeyMix(uint32_t& h, uint32_t v) {
    h = (h ^ (uint8_t)v) * 16777619u;
    h = (h ^ (uint8_t)(v >> 8)) * 16777619u;
    h = (h ^ (uint8_t)(v >> 16)) * 16777619u;
    h = (h ^ (uint8_t)(v >> 24)) * 16777619u;
}

static uint32_t clearStaticVisualKey(const DetectionEngine& eng, bool scanMenu) {
    uint32_t h = 2166136261u;
    clearKeyMix(h, (uint32_t)tft.width());
    clearKeyMix(h, (uint32_t)tft.height());
    clearKeyMix(h, scanMenu ? 1u : 0u);
    clearKeyMix(h, (uint32_t)eng.watchKind());
    clearKeyMix(h, (uint32_t)eng.huntKind());
    clearKeyMix(h, Settings::typeEnabled(DetectionType::IBEACON) ? 1u : 0u);
    clearKeyMix(h, Security::enabled() ? 1u : 0u);
    clearKeyMix(h, Settings::rotationLocked() ? 1u : 0u);
#if defined(TWATCH_S3)
    // The only moving chrome in a truly-static T-Watch CLEAR frame is its
    // minute clock. Wake the frame exactly when the displayed minute changes.
    clearKeyMix(h, Clock::nowEpoch() / 60u);
#endif
    return h;
}

static bool clearShouldRender(uint32_t now, const DetectionEngine& eng,
                              bool scanMenu, bool touchLive, bool forceVisual) {
#if defined(TWATCH_S3)
    if (s_panelAsleep) {
        s_clearStaticKeyValid = false;
        s_clearSleepSkipsSinceSay++;
        return false;
    }
#endif
    const bool newScreen = s_clearRenderScreenAt != transitionStart;
    if (newScreen) {
        s_clearRenderScreenAt = transitionStart;
        s_clearLastRenderAt = 0;
        s_clearStaticKeyValid = false;
    }

    const bool active = clearAnyActive(eng);
    const bool overlay = Theme::toastActive(now) || uiZoneCardWanted() || Theme::glitchActive();
    bool force = forceVisual || touchLive || newScreen ||
                 (uint32_t)(now - transitionStart) < TRANSITION_MS ||
                 Theme::glitchActive();

    // BLACK + boring mode + no live event/overlay is genuinely static. In
    // that one state there is no animated background, mascot, pet, headline,
    // crowd or toast to advance, so retain the already-rendered framebuffer
    // until something visible changes instead of redrawing identical pixels.
    const bool trulyStatic = Settings::boringMode() &&
                             Settings::background() == Settings::Background::BLACK &&
                             !active && !overlay;
    if (trulyStatic && !force) {
        const uint32_t key = clearStaticVisualKey(eng, scanMenu);
        if (s_clearStaticKeyValid && key == s_clearStaticKey) {
            s_clearStaticSkipsSinceSay++;
            return false;
        }
        s_clearStaticKey = key;
        s_clearStaticKeyValid = true;
        force = true;
    } else if (!trulyStatic && s_clearStaticKeyValid) {
        // Leaving the retained static frame must repaint immediately so a new
        // animation/event cannot wait behind the normal cadence limiter.
        s_clearStaticKeyValid = false;
        force = true;
    }

    if (!force && s_clearLastRenderAt &&
        (uint32_t)(now - s_clearLastRenderAt) < CLEAR_RENDER_MS) {
        s_clearCadenceSkipsSinceSay++;
        return false;
    }

    s_clearLastRenderAt = now;
    s_clearDrawsSinceSay++;
    return true;
}
#if defined(CYD35)
static uint32_t s_bandUs[2] = {0, 0};      // measurement: the 3.5"'s two draw passes
#endif

// Physical-write diagnostics for the two target rosters.
static uint8_t  s_rosterPushesThisLoop = 0;
static uint32_t s_rosterPushDiagAt = 0;

static inline void pushFrame(int x, int y) {
#if defined(FREENOVE35_N)
    const uint32_t t0=micros();
    if(!frame.created()||!fnDma||x||y)return;
    const uint16_t* src=(const uint16_t*)frame.getPointer();
    const int w=frame.bufW();
    const bool full=fnDirty;
    bool ok=true;
    // Hash physical rows, transfer contiguous changed spans. Sprite bytes are already wire order.
    // Keep row scratch off the Arduino loop task stack.
    uint32_t* next=fnNextHash; bool* dirty=fnRowDirty;
    const int h=frame.bufH();
    if(w!=((screenRotation&1)?480:320)||h!=((screenRotation&1)?320:480)) {
        fnBootStage("invalid frame geometry",0xF800); return;
    }
    const uint32_t hashAt=micros();
    const unsigned rot=screenRotation&3;
    for(int py=0;py<480;py++){
        const auto row=FreenoveRows::row(rot,py);
        const uint32_t hash=FreenoveRows::hash(src,row);
        next[py]=hash;dirty[py]=full||hash!=fnHash[py];
    }
    fnHashUs=micros()-hashAt;fnCopyUs=fnWireUs=fnRowsSent=0;
    for(int first=0;first<480&&ok;){
        if(!dirty[first]){++first;continue;}
        int end=first+1;while(end<480&&dirty[end])++end;
        St77922::setWindow(0,first,319,end-1);
        // Send whole rows; no division, modulo, or rotation switch per pixel.
        // 6 rows fit in the existing 2048-pixel DMA scratch allocation.
        bool initial=true;
        for(int py=first;py<end;){
            const int rows=(end-py)<(int)(FN_CHUNK/320)?end-py:(int)(FN_CHUNK/320);
            uint32_t stamp=micros();
            St77922::wait();
            fnWireUs+=micros()-stamp;
            stamp=micros();
            for(int i=0;i<rows;++i)
                FreenoveRows::copy(src,FreenoveRows::row(rot,py+i),fnDma+i*320);
            const size_t n=(size_t)rows*320;
            if(fnSwapRedBlue)for(size_t i=0;i<n;i++)fnDma[i]=fnSwapWireRB(fnDma[i]);
            fnCopyUs+=micros()-stamp;
            stamp=micros();
            if(!St77922::queuePixels(fnDma,n,initial)){ok=false;break;}
            fnWireUs+=micros()-stamp;
            initial=false;py+=rows;fnRowsSent+=rows;
        }
        const uint32_t waitAt=micros();
        St77922::wait();fnWireUs+=micros()-waitAt;first=end;
    }
    if(ok)memcpy(fnHash,next,sizeof fnHash);
    static bool firstFrameReported=false;
    if(ok&&!firstFrameReported){Serial.println("[FNK0104N R14.7-R6.2] first QSPI framebuffer transfer complete");firstFrameReported=true;}
    fnDirty=!ok;
    const uint32_t total=micros()-t0;
    s_pushAccumUs+=total;
    if(ok){++fnFrameCount;fnPushTotalUs+=total;fnHashTotalUs+=fnHashUs;
        fnCopyTotalUs+=fnCopyUs;fnWireTotalUs+=fnWireUs;fnRowsTotal+=fnRowsSent;}
    static uint32_t reportAt=0;
    const uint32_t reportNow=millis();
    if(!reportAt)reportAt=reportNow;
    const uint32_t elapsed=reportNow-reportAt;
    if(elapsed>=5000u && fnFrameCount){
        Serial.printf("[fn-frame] fps=%lu.%lu push_us=%lu hash_us=%lu copy_us=%lu wire_us=%lu rows=%lu rot=%u heap=%lu\n",
            (unsigned long)(fnFrameCount*1000u/elapsed),(unsigned long)(fnFrameCount*10000u/elapsed%10u),
            (unsigned long)(fnPushTotalUs/fnFrameCount),(unsigned long)(fnHashTotalUs/fnFrameCount),
            (unsigned long)(fnCopyTotalUs/fnFrameCount),(unsigned long)(fnWireTotalUs/fnFrameCount),
            (unsigned long)(fnRowsTotal/fnFrameCount),(unsigned)rot,(unsigned long)ESP.getFreeHeap());
        reportAt=reportNow;fnFrameCount=fnPushTotalUs=fnHashTotalUs=fnCopyTotalUs=fnWireTotalUs=fnRowsTotal=0;
    }
#else
#if defined(TWATCH_S3)
    if (s_panelAsleep) return;   // nothing to show it to; see applyBrightness()
#endif
    uint32_t t0 = micros();
    const bool roster =
        state == AppState::WATCH_LIST || state == AppState::HUNT_LIST;

    if (roster) {
        // Isolation path: no changed-row hashing, no multiple address-window
        // spans and no periodic FramePush full refresh. The complete sprite is
        // transferred in one ordinary TFT_eSPI operation.
        s_rosterPushesThisLoop++;
        frame.pushSprite(x, y);
        FramePush::invalidate();

        if (s_rosterPushesThisLoop > 1 &&
            millis() - s_rosterPushDiagAt >= 1000) {
            s_rosterPushDiagAt = millis();
            Serial.printf("[roster-push] WARNING state=%u pushes=%u x=%d y=%d\n",
                          (unsigned)state, (unsigned)s_rosterPushesThisLoop, x, y);
        }
#if defined(CYD32)
    } else {
        // Hardware isolation: ST7798 sometimes retains old portrait/
        // landscape rows even after FramePush::invalidate() and offscreen
        // sprite scrubs. Bypass its raw SPI-register burst writer and
        // row-hash windows on this board. TFT_eSPI::pushSprite() uses the
        // display driver's own address-window/SPI transaction implementation
        // for BOTH full-screen and clipped recovery-band buffers.
        //
        // This is intentionally slower but is a controlled hardware
        // diagnostic, not a new redraw heuristic. 2.8 CYD is unchanged.
        static bool loggedNative = false;
        if (!loggedNative) {
            loggedNative = true;
            Serial.println("[push] CYD32 NATIVE TFT_eSPI pushSprite; FramePush bypassed");
        }
        frame.pushSprite(x, y);
        FramePush::invalidate();
#else
    } else if (frame.getColorDepth() != 8 ||
               !FramePush::push(tft, frame.buf(), frame.bufW(), frame.bufH(), x, y)) {
        frame.pushSprite(x, y);
        FramePush::invalidate();
#endif
    }
    s_pushAccumUs += micros() - t0;
#endif  // FREENOVE35_N
}

// Draw a whole screen the way the 3.5" has to: into the half-height sprite
// twice, once for each band, and push each band as it is finished.
//
// Every screen except the main one, boot and the alerts has always drawn
// STRAIGHT AT THE PANEL on that board -- canvas points at tft there, because
// the sprite is only half a screen -- so you watch each rectangle and each
// line land, one at a time. That is the flicker. It also means a menu, which
// does not change from one frame to the next, is re-sent to the panel in full
// forever: on every other board it goes through the sprite, the row hashes
// all match and it sends nothing at all.
//
// `draw` is called once per band and handed the sprite and an `advance` flag,
// false on the second pass, for anything that steps on its own clock. A
// screen has to be safe to draw twice with the same `now` to come through
// here: no random(), no state that moves by the call rather than by the
// clock. The UI screens use no random() at all, and the two things that do
// move by the call -- the animated background and the mascot -- both already
// take the flag, because the main screen needed exactly this.
//
// Everywhere else this is one call on the full-screen sprite, which is what
// those boards already did, and loop()'s own push at the end still ships it.
// One renderer body is shared by every screen. The old F&& template
// instantiated full CYD multi-band viewport, push timing and diagnostic
// machinery for each capture lambda; this flash-duplicates the renderer
// dozens of times as screens are added. Keep only the small draw thunk
// templated. Calls are synchronous: the captured frame state remains live.
using DrawTwoBandCallback = void (*)(void*, TFT_eSPI&, bool);
static __attribute__((noinline, noclone)) void drawTwoBandCore(
    DrawTwoBandCallback invoke, void* context) {
#if defined(CYD35)
    if (frameBufferOk) {
        const int halfH = tft.height() / 2;
        DrawBand::set(0, halfH);
        frame.setViewport(0, 0, tft.width(), tft.height(), true);
        invoke(context, (TFT_eSPI&)frame, true);
        pushFrame(0, 0);
        DrawBand::set(halfH, tft.height());
        frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
        invoke(context, (TFT_eSPI&)frame, false);
        pushFrame(0, halfH);
        DrawBand::all();
        frame.resetViewport();
        return;
    }
#else
    if (s_recoveryBands > 1 && frameBufferOk) {
        // Reuse the CYD35 clipping hints as well as its viewport technique.
        // Previously we rendered EVERY background cell/menu row for EVERY
        // band; the viewport discarded most pixels only after expensive
        // colour blends, text layout, and graphics work had already run.
        const int bandH = tft.height() / s_recoveryBands;
        uint32_t totalDrawUs = 0, totalPushUs = 0;
        uint32_t slowestDrawUs = 0, slowestPushUs = 0;
        uint8_t slowestDrawBand = 0, slowestPushBand = 0;
        DrawBand::setEnabled(true);
        for (int b = 0; b < s_recoveryBands; ++b) {
            const int y = b * bandH;
            DrawBand::set(y, y + bandH);
            // One sprite serves every band, so whatever a pass does not paint
            // still holds the PREVIOUS band's pixels -- and gets pushed. Any
            // screen that paints its background once on entry (DIARY) or
            // leaves gaps (HUNT's gauge area, LOG's footer between buttons)
            // showed the top half ghosted over the bottom on the 3.2", and on
            // a 2.8"/Freenove in recovery bands. Nothing can legitimately
            // survive here between frames (the other band overwrites it), so
            // starting each band from BG never removes real content. The 3.5"
            // learned the same lesson: see clearSharedFrameBuffer().
            frame.resetViewport();
            frame.fillRect(0, 0, frame.width(), frame.height(), Theme::BG);
            frame.setViewport(0, -y, tft.width(), tft.height(), true);
            const uint32_t drawStartUs = micros();
            invoke(context, (TFT_eSPI&)frame, b == 0);
            const uint32_t drawUs = micros() - drawStartUs;
            totalDrawUs += drawUs;
            if (drawUs > slowestDrawUs) {
                slowestDrawUs = drawUs;
                slowestDrawBand = (uint8_t)b;
            }
            const uint32_t pushStartUs = micros();
            pushFrame(0, y);
            const uint32_t pushUs = micros() - pushStartUs;
            totalPushUs += pushUs;
            if (pushUs > slowestPushUs) {
                slowestPushUs = pushUs;
                slowestPushBand = (uint8_t)b;
            }
        }
        frame.resetViewport();
        DrawBand::all();
        DrawBand::setEnabled(false);
#if defined(CYD32)
        // R10 / SquachEmit R14.3 performance parity. Count COMPLETED
        // physical screens, not band pushes or loop iterations. Keep the
        // ST7798's native pushSprite() path and exact GPS half-frame size.
        // BOOT is short (~3s), so report each second; MAIN every 5s.
        // No heap allocation and no per-frame serial traffic.
        {
            static AppState lastMeasured = AppState::BOOT;
            static uint32_t windowStartMs = 0;
            static uint32_t completed = 0;
            static uint32_t drawTotalUs = 0, pushTotalUs = 0;
            static uint32_t drawWorstUs = 0, pushWorstUs = 0;
            const uint32_t measureNow = millis();
            if (!windowStartMs || state != lastMeasured) {
                lastMeasured = state;
                windowStartMs = measureNow;
                completed = 0;
                drawTotalUs = pushTotalUs = 0;
                drawWorstUs = pushWorstUs = 0;
            }
            if (state == AppState::BOOT || state == AppState::CLEAR) {
                ++completed;
                drawTotalUs += totalDrawUs;
                pushTotalUs += totalPushUs;
                if (totalDrawUs > drawWorstUs) drawWorstUs = totalDrawUs;
                if (totalPushUs > pushWorstUs) pushWorstUs = totalPushUs;
                const uint32_t windowMs = (uint32_t)(measureNow - windowStartMs);
                const uint32_t intervalMs = state == AppState::BOOT ? 1000u : 5000u;
                if (windowMs >= intervalMs && completed) {
                    Serial.printf("[cyd32-frame] screen=%s fps=%lu bands=%u draw_us=%lu push_us=%lu draw_max_us=%lu push_max_us=%lu free=%lu largest=%lu mode=NATIVE\n",
                                  state == AppState::BOOT ? "BOOT" : "MAIN",
                                  (unsigned long)(completed * 1000u / windowMs),
                                  (unsigned)s_recoveryBands,
                                  (unsigned long)(drawTotalUs / completed),
                                  (unsigned long)(pushTotalUs / completed),
                                  (unsigned long)drawWorstUs,
                                  (unsigned long)pushWorstUs,
                                  (unsigned long)ESP.getFreeHeap(),
                                  (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
                    windowStartMs = measureNow;
                    completed = drawTotalUs = pushTotalUs = 0;
                    drawWorstUs = pushWorstUs = 0;
                }
            }
        }
#endif
        // Diagnostic only; once per five seconds, not on every frame.
        // Main-screen latency can be caused by expensive paint work OR SPI.
        // Distinguish the two and identify the physical band responsible.
        static uint32_t lastBandDiagMs = 0;
        const uint32_t diagNow = millis();
        if (state == AppState::CLEAR && diagNow - lastBandDiagMs >= 5000) {
            lastBandDiagMs = diagNow;
            Serial.printf("[bands] n=%u draw=%lu us push=%lu us slow-draw=%u:%lu slow-push=%u:%lu\n",
                          (unsigned)s_recoveryBands,
                          (unsigned long)totalDrawUs,
                          (unsigned long)totalPushUs,
                          (unsigned)slowestDrawBand, (unsigned long)slowestDrawUs,
                          (unsigned)slowestPushBand, (unsigned long)slowestPushUs);
        }
        return;
    }
#endif
    invoke(context, *canvas, true);
}

template <typename F>
static inline void drawTwoBand(F&& draw) {
    // The thunk preserves every existing lambda's captured references
    // without allocating or type-erasing on the heap. No callback survives
    // this function call (including the 3.2-inch half-height sprite passes).
    drawTwoBandCore(
        [](void* context, TFT_eSPI& screen, bool advance) {
            (*static_cast<typename std::remove_reference<F>::type*>(context))(screen, advance);
        },
        &draw);
}

static inline uint32_t emaUpdate(uint32_t avg, uint32_t sample) {
    return avg ? avg + ((int32_t)sample - (int32_t)avg) / 8 : sample;
}

// The frame time of the last screen worth timing, for DIAGNOSTICS: the whole
// frame (drawing, push and everything else in the loop), not the backdrop
// alone, and not the menu the reading is taken from. Its own average, begun
// afresh on each such screen once its entry glitch is over, so none of the
// screen before it is mixed in.
static const char* timedScreenName(AppState s) {
    switch (s) {
        case AppState::CLEAR:       return "MAIN";
        case AppState::LOG:         return "LOG";
        case AppState::DESK:        return "DESK";
        case AppState::RAWSCAN:     return "SCAN";
        case AppState::HUNT:        return "HUNT";
        case AppState::ALERT:       return "ALERT";
        case AppState::WATCH_ALERT: return "WATCH";
        case AppState::WATCH_LIST:  return "WATCH LIST";
        case AppState::HUNT_LIST:   return "HUNT LIST";
        default:                    return nullptr;
    }
}
static const char* s_lastScreenName = nullptr;
static uint32_t    s_lastScreenUs   = 0;
static uint32_t    s_lastScreenAt   = 0;     // transitionStart of the screen being timed

void loop() {
    // Cheap and unconditional: available() is a register read, and this
    // is the only way in for the one serial command the firmware takes.
    Clock::pollSerial();
#if defined(FREENOVE35_N)
    logDumpTick(Security::locked());
#endif
    uint32_t frameStartUs = micros();
    s_loopsSinceSay++;   // the real loop rate, pacing delays included; on the [frame] line
    FrameProf::begin();
    s_pushAccumUs = 0;
    s_rosterPushesThisLoop = 0;
    FramePush::newFrame();
    bool renderedThisLoop = true;
    uint32_t now = millis();
#if defined(TWATCH_S3)
    twatchCrownTick(now);
    twatchMotionTick(now);
    twatchXtalTick(now);
    if (g_consoleXtal) { g_consoleXtal = false; twatchXtalStart(); }
    twatchRadioTick(now);
    twatchRadioHealTick(now);
    twatchBatteryTick(now);
    if (g_consoleBatt) { g_consoleBatt = false; twatchBatterySample(BlackBox::BATT_WHY_TIMER); }
    if (g_consoleBattLog) {
        g_consoleBattLog = false;
        Serial.println("[battlog] newest first: boot  up(s)  epoch  mV  %  flags(usb/chg/scr/radio)  cpu  why  chipC  steady  adverts  frames");
        BlackBox::forEachBattery([](const BlackBox::BattRecord& r, void*) {
            Serial.printf("[battlog] %u  %lu  %lu  %u  %u  %c%c%c%c  %u  %u\n", (unsigned)r.boot,
                          (unsigned long)r.upSec, (unsigned long)r.epoch, (unsigned)r.mv, (unsigned)r.pct,
                          (r.flags & BlackBox::BATT_USB) ? 'U' : '-', (r.flags & BlackBox::BATT_CHARGING) ? 'C' : '-',
                          (r.flags & BlackBox::BATT_SCREEN_ON) ? 'S' : '-', (r.flags & BlackBox::BATT_RADIOS_ON) ? 'R' : '-',
                          (unsigned)r.cpuMhz10 * 10, (unsigned)r.why);
            Serial.printf("[battlog]    %d C  %u  %lu  %lu\n", (int)r.chipC, (unsigned)r.steady,
                          (unsigned long)r.adverts, (unsigned long)r.frames);
            return true;
        }, nullptr);
    }
#endif
    Clock::tick(now);   // the note to self, when it is due
#if SQUACH_MESH && defined(BENCH_TOOLS)
    if (g_benchUpdateNow && (state == AppState::CLEAR || state == AppState::DESK)) {
        // Waits for the main screen rather than barging in from wherever the
        // board happens to be -- the same place a person would start from.
        g_benchUpdateNow = false;
        memset(&s_nudge, 0, sizeof s_nudge);
        strncpy(s_nudge.from, "the bench", sizeof s_nudge.from - 1);
        startNudgedUpdate();
    }
    if (g_benchUpdateStop) {
        g_benchUpdateStop = false;
        s_auto.active = false;
        if (OtaWifi::state() != OtaWifi::State::OFF) {
            if (!OtaWifi::end()) { engine.stopUpdateRadio(); enterClear(); }
        }
    }
#endif
    // The bingo card: marks the radio task handed over, the week turning
    // over, and the one flash write that follows a batch of marks.
#if defined(ARDUINO_ARCH_ESP32)
    if (g_benchPrimNow) { g_benchPrimNow = false; runPrimBench(); }
#endif
    Bingo::tick(now);
    Dex::tick(now);
    Regulars::tick(now);
    {
        DetectionType bt = DetectionType::UNKNOWN;
        char sub[40];
        switch (Bingo::takeEvent(bt)) {
            case Bingo::Event::MARKED:
                snprintf(sub, sizeof sub, "%s  (%u of 16)", detectionTypeName(bt),
                         (unsigned)Bingo::markedCount());
                Theme::showToast("SQUARE MARKED", sub, Theme::GREEN, 2200);
                break;
            case Bingo::Event::LINE:
                snprintf(sub, sizeof sub, "%u line%s called", (unsigned)Bingo::linesCalled(),
                         Bingo::linesCalled() == 1 ? "" : "s");
                Theme::showToast("BINGO!", sub, Theme::AMBER, 3000);
                break;
            case Bingo::Event::FULL:
                Theme::showToast("FULL CARD", "Sixteen for sixteen", Theme::AMBER, 4000);
                break;
            case Bingo::Event::NEW_CARD:
                Theme::showToast("NEW BINGO CARD", "A fresh sixteen", Theme::CYAN, 2500);
                break;
            default: break;
        }
    }

    // BOOT remains responsive independently of touch and radio scanning.
#if defined(CYD) && !defined(TWATCH_S3)
    classicPocketButtonTick(now);
#endif
    TouchPoint tp = pollTouch();
    // True only on the exact frame a touch begins/ends -- unlike
    // TOUCH_DEBOUNCE_MS below (a cooldown timer that still re-fires on a
    // long-held finger once the cooldown elapses), these compare this
    // frame's tp.valid against last frame's, so they each fire exactly
    // once per physical press no matter how long it's held.
    bool touchJustDown = tp.valid && !prevTouchValid;
    bool touchJustUp    = !tp.valid && prevTouchValid;

    // The tap that wakes a dimmed screen only wakes it. Without this, feeling
    // for the device in the dark cycles a background or opens a menu on the
    // way, because every screen's own handlers see that first touch as a real
    // press. Swallowed for the whole gesture, not just the frame it lands on,
    // so a wake tap that turns into a drag cannot scroll a list either.
    //
    // lastTouch is still updated here, because that is what actually undims
    // on the next frame -- the touch is being consumed, not ignored.
    static bool s_swallowTouch = false;
    if (s_screenDimmed && touchJustDown) {
        s_swallowTouch = true;
#if defined(CYD) && !defined(TWATCH_S3)
        if (!s_pocketDark) lastTouch = now; // touches cannot wake pocket mode
#else
        lastTouch = now;
#endif
    }
    if (!tp.valid) s_swallowTouch = false;
    if (s_swallowTouch) {
        tp.valid = false;
        touchJustDown = false;
        touchJustUp = false;
    }
    // CLEAR collects opportunities from this scan pass, not a mutable latest row.
    // Never carry a candidate across a user-owned screen or onboarding.
    if (state != AppState::ALERT) s_alertQueue.clear();
    engine.setAlertOpportunitySink((state == AppState::ALERT || state == AppState::CLEAR) ? collectQueuedAlert : nullptr);
    engine.loop();
    const uint32_t alertPollNow = millis();
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    GpsRuntime::tick(now);
#endif
    floodTick();   // nothing outside a FLOOD_BENCH build
    // The heap at the first pass of loop(), for DIAGNOSTICS' BOOT line.
    static uint32_t s_loopHeapFree = 0, s_loopHeapLargest = 0;
    if (!s_loopHeapFree) {
        s_loopHeapFree    = ESP.getFreeHeap();
        s_loopHeapLargest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        Serial.printf("[boot] heap at the first loop: %lu free, %lu largest\n",
                      (unsigned long)s_loopHeapFree, (unsigned long)s_loopHeapLargest);
    }
    crashCrumbTick(now, engine.lifetimeTotal(), (uint8_t)state);
    // Confirms a probationary image once it has run long enough, and drives a
    // Bluetooth update's flash work -- the BLE callbacks only hand it jobs.
    OtaCore::tick(now);
    OtaBle::tick(now);
    OtaWifi::tick(now);
    // A cancelled WiFi check can leave Settings before the HTTPS task has
    // finished. Retry the framebuffer loan after that task releases memory,
    // rather than permanently leaving all ordinary screens unbuffered.
    if (s_frameLent && state != AppState::UPDATE && state != AppState::WIFI_PASS)
        restoreFrameBuffer();
    if (state == AppState::CLEAR) {
        const char* sub = nullptr;
        bool good = false;
        if (const char* head = OtaCore::takeBootNote(&sub, &good))
            Theme::showToast(head, sub, good ? Theme::CYAN : Theme::AMBER);
    }
#if SQUACH_MESH
    MeshProbe::tick(now);
    Mesh::tick(now);
    MeshTalk::tick(now);
    {
        char who[13];
        if (MeshTalk::takeRead(who, sizeof who)) {
            static char sub[40];
            snprintf(sub, sizeof sub, "%s opened your message", who);
            Theme::showToast("READ", sub, Theme::GREEN, 3000);   // a solid three seconds: it is the whole reply
            // And from the messenger himself, when he is on screen to say it.
            static char line[32];
            snprintf(line, sizeof line, "%s read it.", who);
            if (state == AppState::CLEAR) Squachy::announce(line);
        }
    }
    {
        MeshTalk::NudgeIn n;
        if (MeshTalk::takeNudge(n)) {
            uint8_t mine[3] = { 0, 0, 0 };
            MeshMsg::parseVersion(OtaCore::runningVersion(), mine);
            if (!Settings::remoteUpdate())            Serial.println("[nudge] ignored: REMOTE UPDATE is off");
            else if (Security::locked())              Serial.println("[nudge] ignored: locked");
            else if (!MeshMsg::versionNewer(n.ver, mine)) Serial.println("[nudge] ignored: not newer than this build");
            else { s_nudge = n; s_nudgePending = true; }
        }
        if (s_nudgePending && (int32_t)(now - s_nudge.at) > (int32_t)NUDGE_HOLD_MS) s_nudgePending = false;
        if (s_nudgePending && state == AppState::CLEAR && !Security::locked()) {
            s_nudgePending = false;
            enterNudge();
        }
        MeshTalk::UpdatedIn u;
        if (MeshTalk::takeUpdated(u) && state == AppState::SQUAD_UPDATE) uiSquadUpdateReported(u.from);
        // Somebody offered us their squad. Asked from the main screen only,
        // and never while locked; the offer stays on the air a minute.
        if (MeshTalk::inviteState() == MeshTalk::InviteState::ASKED && state == AppState::CLEAR &&
            !Security::locked()) enterInvite();
    }
    // Beside the radio, not inside the draw: an emote arriving while any other
    // screen is up -- or while boring mode has turned Squachy off -- still has
    // to be taken off the queue and acted on when CLEAR comes back.
    uiClearEmoteTick(now);
#endif

    // The padlock, left of the rotate icon while a PIN is set, on the screens
    // that draw the corner icons. Ahead of the rotate handler, whose oversized
    // target overlaps it, and it takes the whole gesture -- the same swallow a
    // wake tap gets -- so nothing underneath sees the finger.
    if (touchJustDown && Security::enabled() && !Security::locked() &&
        (state == AppState::CLEAR || state == AppState::LOG || state == AppState::SETTINGS ||
         state == AppState::OUTFIT || state == AppState::RAWSCAN || state == AppState::DETECTION_FILTER ||
         state == AppState::IGNORE_LIST || state == AppState::POWER_SAVER || state == AppState::SECURITY ||
         state == AppState::STATUS_LIGHT ||
         state == AppState::DIARY || state == AppState::HUNT || state == AppState::DIAGNOSTICS ||
         state == AppState::DESK) &&
        Theme::lockButtonHit(tp.x, tp.y, tft.width())) {
        lastTouch = now;
        if (onRawScanScreen()) engine.stopRawScan();
        Security::lock();
        enterLocked();
        s_swallowTouch = true;
        tp.valid = false;
        touchJustDown = false;
        touchJustUp = false;
    }

    // Rotate button lives in the title bar's top-right corner, shown on
    // the CLEAR, LOG, SETTINGS and OUTFIT screens (drawTitleBar always
    // draws it on the two boards that have one — gating the hit-test
    // to these keeps it inert wherever there's no title bar drawn at
    // all, i.e. BOOT/ALERT). Not built at all on AWOK: confirmed on
    // real hardware that board's case only holds the panel in one
    // orientation (portrait), so rotation was pure unused complexity
    // there — see Theme::setRotateIconVisible(false) in setup(), which
    // also hides the icon itself, not just this handler. When
    // Settings::rotationLocked() is on, the icon is not drawn either (see
    // drawTitleBar) and this handler is skipped — so there is no control
    // on screen that looks live and does nothing.
#if !defined(AWOK)
    // Neither corner button answers a finger that is carrying Squachy: dragged
    // into a corner, he used to open Settings or rotate the screen mid-carry,
    // and the release that would have dropped him never came.
#if defined(TWATCH_S3)
    // Every AXP2101 register, sixteen to a line, so a deaf boot and a
    // hearing boot can be compared register by register.
    if (g_consoleMotion) {
        g_consoleMotion = false;
        Serial.printf("[motion] %s: x %d y %d z %d, moved %u of the last 128 s, %s; snooze after %u\n",
                      s_bmaOk ? "BMA423" : "no sensor", s_acc[0], s_acc[1], s_acc[2], (unsigned)movedSecs(),
                      twatchStill() ? "STILL" : "MOVING", (unsigned)Settings::autoQuietAfter());
    }
    if (g_consoleBuzz) {
        g_consoleBuzz = false;
        Serial.printf("[buzz] test: screen %s, cpu %u MHz, driver status %02X mode %02X lib %02X\n",
                      s_panelAsleep ? "asleep" : "awake", (unsigned)getCpuFrequencyMhz(),
                      drvRead(0x00), drvRead(0x01), drvRead(0x03));
        twatchBuzz(Buzz::SAMPLE);
        const uint8_t go0 = drvRead(0x0C);
        delay(60);
        const uint8_t go1 = drvRead(0x0C);
        delay(400);
        Serial.printf("[buzz] test: GO %u right after, %u at 60 ms, %u at 460 ms; status %02X\n",
                      go0, go1, drvRead(0x0C), drvRead(0x00));
    }
    if (g_consoleRtc) {
        g_consoleRtc = false;
        bool lost = false, foreign = false;
        const uint32_t t = rtcRead(&lost, &foreign);
        Serial.printf("[rtc] chip %lu, system %lu, %s\n", (unsigned long)t, (unsigned long)Clock::nowEpoch(),
                      lost ? "LOST (backup ran out)" : foreign ? "not set by SquachWatch" : t ? (Clock::trusted() ? "clock trusted" : "clock not trusted") : "no time");
    }
    if (g_consolePmu) {
        g_consolePmu = false;
        for (uint8_t base = 0x00; base < 0xA0; base += 16) {
            char line[80];
            int n = snprintf(line, sizeof line, "[pmu] %02X:", base);
            for (uint8_t k = 0; k < 16; k++) {
                Wire1.beginTransmission(0x34);
                Wire1.write((uint8_t)(base + k));
                uint8_t v = 0xEE;
                if (Wire1.endTransmission(false) == 0 && Wire1.requestFrom((uint8_t)0x34, (uint8_t)1) == 1) v = Wire1.read();
                n += snprintf(line + n, sizeof line - n, " %02X", v);
            }
            Serial.println(line);
        }
    }
#endif
#if defined(ARDUINO_ARCH_ESP32) && !defined(SQW_S3) && !defined(CROWPANEL7)
    if (g_consoleOutfitSet) {
        g_consoleOutfitSet = false;
        const int8_t idx = g_consoleOutfit;
        if (idx >= -1 && idx < (int8_t)Squachy::outfitCount()) {
            Squachy::setOutfitPreview(idx);
            Serial.printf("[outfit] bench preview %d: %s\n", (int)idx,
                          idx >= 0 ? Squachy::outfitNameAt((uint8_t)idx) : "off");
        } else {
            Serial.println("[outfit] invalid index; use -1 to 19");
        }
    }
    if (g_consoleJail) {
        g_consoleJail = false;
        Squachy::jailStart();
        Serial.println("[jail] ten-minute sentence started; pet throw counter not integrated");
    }
    if (g_consoleFree) {
        g_consoleFree = false;
        Squachy::jailFree();
        Serial.println("[jail] sentence ended; STRIPES unlocked");
    }
    if (g_consoleLegend) {
        g_consoleLegend = false;
        Squachy::previewLegend(!Squachy::legendPreview());
        Serial.printf("[legend] preview %s\n", Squachy::legendPreview() ? "ON" : "off");
    }
    if (g_consoleXyzzy) {
        g_consoleXyzzy = false;
        Theme::summonXyzzy();
        Serial.println("[xyzzy] the terminal types it now (TERMINAL background only)");
    }
    if (g_consoleAdc) {
        g_consoleAdc = false;
        const uint8_t pins[] = {
            34,
#if !(defined(GPS_SUPPORT) && defined(GPS_RX_PIN) && GPS_RX_PIN == 35)
            35,
#endif
            36, 39
        };
        char line[112];
        int n = snprintf(line, sizeof line, "[adc]");
        for (uint8_t p : pins) {
            uint32_t mv = 0;
            for (int k = 0; k < 16; k++) mv += analogReadMilliVolts(p);
            n += snprintf(line + n, sizeof line - n, "  GPIO%u %lu mV",
                          p, (unsigned long)(mv / 16));
        }
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN) && GPS_RX_PIN == 35
        n += snprintf(line + n, sizeof line - n, "  GPIO35 GPS RX");
#endif
        Serial.println(line);
    }
#endif
    if (g_consoleInvert) {
        g_consoleInvert = false;
        Settings::toggleInvert();
        tft.invertDisplay(PANEL_NEEDS_INVERSION != Settings::inverted());
        Serial.printf("[console] invert setting %s (panel baseline %s)\n", Settings::inverted() ? "ON" : "OFF",
                      PANEL_NEEDS_INVERSION ? "inverted" : "normal");
    }
    if (g_consoleRotate || (tp.valid && !Settings::rotationLocked() && !Squachy::isHeld() &&
        (state == AppState::CLEAR || state == AppState::LOG ||
                      state == AppState::SETTINGS || state == AppState::OUTFIT ||
                      state == AppState::RAWSCAN || state == AppState::DETECTION_FILTER ||
                      state == AppState::IGNORE_LIST || state == AppState::DESK) &&
        Theme::rotateButtonHit(tp.x, tp.y, tft.width()) &&
        (now - lastTouch) > TOUCH_DEBOUNCE_MS)) {
        if (g_consoleRotate) { g_consoleRotate = false; Serial.printf("[console] rotation -> %u\n", (unsigned)((screenRotation + 1) % 4)); }
        lastTouch = now;
        Squachy::trigger(Squachy::Event::ROTATED);
        screenRotation = (screenRotation + 1) % 4;
        Settings::saveRotation(screenRotation);
        tft.setRotation(screenRotation);
        FramePush::invalidate();   // the panel was re-initialised; send every row next
        // The MX/MY/MV bits applyColorOrder() writes are rotation-
        // dependent, so it has to be reissued alongside every
        // setRotation() call, not just at boot.
        applyColorOrder();
#if defined(CYD32)
        // TFT_eSPI::setRotation() updates MADCTL but does not erase GRAM.
        // On the 3.2 ST7798 that can leave rotated old-orientation pixels
        // visible until the next complete transfer. Clear the *physical
        // panel* once, on rotation ONLY. Do not put this in render loops.
        tft.fillScreen(Theme::BG);
        Serial.printf("[rotate] CYD32 native TFT panel clear, angle=%u size=%dx%d\n",
                      (unsigned)screenRotation, (int)tft.width(), (int)tft.height());
#endif
        // Landscape and portrait need differently-*shaped* buffers, but
        // not differently-*sized* ones -- a rectangular panel has the
        // same total pixel count either way (320x240 and 240x320 are
        // both 76800 px), so the buffer allocated once at boot already
        // fits every orientation. resizeInPlace() (see ResizableSprite
        // above) just re-points the sprite's own width/height/stride
        // bookkeeping at the new shape; it never frees or reallocates.
        //
        // This replaces an earlier delete+recreate-every-rotate
        // approach that looked safe (retried 3x with delays between
        // attempts) but confirmed-failed on real hardware despite 123KB
        // of TOTAL free heap -- the largest contiguous block was only
        // 73.7KB against a 76.8KB need, pure fragmentation from
        // WiFi/BLE churn, not a shortage retries could out-wait (delay()
        // doesn't make the ESP32 heap allocator compact anything). Since
        // resizeInPlace() never frees the buffer, that failure mode is
        // now structurally impossible after the first successful boot
        // allocation -- there's no more free/realloc cycle left to lose
        // the fragmentation gamble against.
        if (frame.created()) {
#if defined(CYD35)
            frame.resizeInPlace(tft.width(), tft.height() / 2);
#else
            frame.resizeInPlace(tft.width(), tft.height() / s_recoveryBands);
#endif
        } else if (frameBufferOk) {
            // Never got its one-time boot-time allocation in the first
            // place (see setup()) -- same permanent fallback a failed
            // rotate used to trigger, since there's no buffer to resize.
            Serial.println("[rotate] frame buffer was never allocated -- falling back to unbuffered rendering");
            frameBufferOk = false;
#if !defined(CYD35)
            canvas = &tft;
#endif
        }
        transitionStart = now;
    }
#endif  // !AWOK

    // Settings button lives in the title bar's top-left corner, shown
    // on the same screens as the rotate button. Tapping it while
    // already on the SETTINGS screen backs out to CLEAR instead of
    // re-entering itself — same toggle-off feel as the LOG button. From
    // OUTFIT or DETECTION_FILTER (only reachable from SETTINGS' own
    // rows) it backs out to SETTINGS instead of CLEAR, matching where
    // it was entered from — this is the only way back out of either
    // screen, since OUTFIT's own taps are all claimed by the arrows and
    // DETECTION_FILTER's are all claimed by row toggles.
    if (tp.valid && !Squachy::isHeld() &&
        (state == AppState::CLEAR || state == AppState::LOG ||
                      state == AppState::SETTINGS || state == AppState::OUTFIT ||
                      state == AppState::RAWSCAN || state == AppState::DETECTION_FILTER ||
                      state == AppState::IGNORE_LIST || state == AppState::POWER_SAVER ||
                      state == AppState::SECURITY || state == AppState::STATUS_LIGHT ||
                      state == AppState::DESK) &&
        Theme::settingsButtonHit(tp.x, tp.y) &&
        // ...but not where either target pill is sitting. The gear's tap box
        // is 55x50, much larger than its 28px glyph, so it reaches into the
        // title bar's middle. The pills only exist while their targets are set.
        !(state == AppState::CLEAR &&
          (uiClearWatchPillHit(tp.x, tp.y) || uiClearHuntPillHit(tp.x, tp.y))) &&
        (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
        lastTouch = now;
        if (state == AppState::STATUS_LIGHT) {
            // Back to the APPEARANCE page it was opened from, not the top.
            enterSettings();
            uiSettingsOpenAppearance(true);
        }
        else if (state == AppState::OUTFIT || state == AppState::DETECTION_FILTER ||
            state == AppState::IGNORE_LIST || state == AppState::POWER_SAVER ||
            state == AppState::SECURITY) enterSettings();
        else if (state == AppState::SETTINGS) {
            // The gear on a sub-page goes back up a level, the way it does
            // from every other screen Settings opens.
            if (uiSettingsCurrentPage() != SettingsPage::MAIN) uiSettingsOpenPage(uiSettingsParentPage());
            else                                               enterClear();
        }
        else {
            // Leaving RAWSCAN via the settings icon, same as BACK does
            // -- otherwise the raw scan (and the continuous detection
            // scan it's pausing) would just sit there indefinitely
            // while the user is off in Settings.
            if (onRawScanScreen()) engine.stopRawScan();
            // From the desk, Settings' BACK comes back to the desk, the way
            // the alert card's does. The gear drew on the desk from the day
            // desk mode shipped and this is the first time it did anything.
            if (state == AppState::DESK) s_backToDesk = true;
            // The main list, as from every other screen. The desk's own page
            // is the gear at the bottom left of the desk.
            enterSettings();
        }
    }

    // Long-press the middle of the title bar (between the settings and
    // BOTTOM centre now, not the title bar -- the bar is gone. A 1.5 second
    // hold on the middle of the button bar on CLEAR/LOG recalibrates touch.
    //
    // It lands on the LOG button, which is deliberate rather than awkward:
    // the DESK button beside it already carries a four second hold for the
    // outfit unlock, so this follows a gesture the same bar already has
    // instead of inventing one. LOG had no hold of its own.
    //
    // Still no confirmation panel. This is the way back when touch is
    // already too far out to hit a button, which is exactly when a CONFIRM
    // button would be the thing standing between you and a working screen.
    //
    // Honest trade against what it replaces: the old target was a 220x20
    // strip and this is a 96x20 button, so the escape hatch is less than
    // half the size. It is also one somebody might actually find.
    static uint32_t calHoldStart = 0;
    const int calW = tft.width(), calH = tft.height();
    bool overBottomMid = tp.valid && tp.x >= calW / 3 && tp.x < (calW * 2) / 3
                         && tp.y >= calH - 34;
    if ((state == AppState::CLEAR || state == AppState::LOG) && overBottomMid) {
        if (calHoldStart == 0) calHoldStart = now;
        else if (now - calHoldStart > 1500) {
            calHoldStart = 0;
            lastTouch = now;
            // Swallow the rest of this gesture, or the finger coming off the
            // LOG button opens the log the moment calibration finishes. Same
            // whole-gesture swallow the dim-wake tap uses above.
            s_swallowTouch = true;
            runTouchCalibration();
            enterClear();
        }
    } else {
        calHoldStart = 0;
    }

    FrameProf::lap(FrameProf::PRE);
    switch (state) {
        case AppState::BOOT: {
#if defined(CYD35)
            if (frameBufferOk) {
                // Same two-pass half-height `frame` trick CLEAR uses --
                // reuses that same already-allocated sprite (see its
                // setup() comment) rather than needing a second
                // allocation, since BOOT/CLEAR/ALERT are never on
                // screen at the same time. uiBootTick() has no internal
                // per-call state to double-advance, so no advance flag
                // needed here unlike uiClearTick().
                int halfH = tft.height() / 2;
                frame.setViewport(0, 0, tft.width(), tft.height(), true);
                uiBootTick(frame, now);
                pushFrame(0, 0);
                frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
                uiBootTick(frame, now);
                pushFrame(0, halfH);
                frame.resetViewport();
            } else {
                uiBootTick(tft, now);
            }
#elif defined(CYD32)
            // SquachEmit R14.2/R14.3 parity: BOOT uses exactly the same
            // physical 320x240 (or rotated 240x320) composition as MAIN,
            // even though its low-memory RGB332 sprite is only half tall.
            // The old uiBootTick(t, now) laid out Squachy and the lower
            // status against the sprite's height rather than LCD height.
            // One now for both passes; native TFT_eSPI pushes unchanged.
            if (frameBufferOk && s_recoveryBands > 1) {
                drawTwoBand([&](TFT_eSPI& t, bool) {
                    uiBootTick(t, now, tft.width(), tft.height(), true);
                    if (crashCardWanted())
                        drawCrashCard(t, tft.width(), tft.height());
                });
            } else {
                // FULL8 (when R11 heap guards permit) renders once into
                // the retained sprite. The fallback still keeps R10's
                // native panel / scripted-glitch suppression behavior.
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
                const uint32_t paintAt = micros();
#endif
                uiBootTick(*canvas, now, 0, 0, true);
                if (crashCardWanted()) drawCrashCard(*canvas);
#if defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
                if (frameBufferOk)
                    s_cyd32OnePassDrawUs = micros() - paintAt;
#endif
            }
#elif defined(CYD) && !defined(CYD35) && !defined(AWOK) && \
      !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
            // R8: only BOOT needed a renderer correction after R7. Draw
            // the full rotated intro with R1's already-proven buffered
            // band path, the same path used by the stable MAIN screen.
            // We do NOT touch MAIN, SETTINGS, SD FILES or FramePush.
            if (frameBufferOk && s_recoveryBands > 1) {
                // R9 boot-only performance telemetry. R8 removed flashing
                // but the full intro was choppy on physical CYD28. Measure
                // elapsed render time and real completed screen frames,
                // including all stripes, once per second (not each stripe).
                const uint32_t bootRenderStartUs = micros();
                drawTwoBand([&](TFT_eSPI& t, bool) {
                    uiBootTick(t, now, tft.width(), tft.height(), true);
                    if (crashCardWanted())
                        drawCrashCard(t, tft.width(), tft.height());
                });
                static uint32_t bootStatsAt = 0;
                static uint32_t bootRenderTotalUs = 0;
                static uint32_t bootRenderWorstUs = 0;
                static uint16_t bootFrames = 0;
                const uint32_t us = micros() - bootRenderStartUs;
                if (!bootStatsAt) bootStatsAt = now;
                bootRenderTotalUs += us;
                if (us > bootRenderWorstUs) bootRenderWorstUs = us;
                ++bootFrames;
                const uint32_t dt = (uint32_t)(now - bootStatsAt);
                if (dt >= 1000u) {
                    Serial.printf("[boot-r9] bands=%u fps=%lu render_avg_us=%lu render_max_us=%lu heap=%lu\n",
                                  (unsigned)s_recoveryBands,
                                  (unsigned long)((uint32_t)bootFrames * 1000u / dt),
                                  (unsigned long)(bootRenderTotalUs / bootFrames),
                                  (unsigned long)bootRenderWorstUs,
                                  (unsigned long)ESP.getFreeHeap());
                    bootFrames = 0;
                    bootRenderTotalUs = bootRenderWorstUs = 0;
                    bootStatsAt = now;
                }
            } else {
                // Last-resort low-heap direct fallback: no buffer exists.
                // Suppress intentional boot glitch bursts regardless.
                uiBootTick(*canvas, now, 0, 0, true);
                if (crashCardWanted()) drawCrashCard(*canvas);
            }
#else
            uiBootTick(*canvas, now);
            if (crashCardWanted()) drawCrashCard(*canvas);
#endif
            bool leave = uiBootDone(bootStart, crashCardWanted() ? 9000 : 3000);
            if (leave) {
                // First-ever boot only -- goes straight into the normal
                // onboarding overlay once this screen's own DONE button
                // reaches enterClear(), same as it always did before
                // this existed.
                if (!Settings::colorChecked())    enterColorCheck(false);
                // Something newer is out: the window says so before the
                // board gets on with its day. Not over the first-boot
                // walkthrough, which has a screen of its own to finish.
                else if (OtaCore::availableVersion()[0] && !Security::locked()) enterSysProps();
                else if (Settings::deskWanted())  enterDesk();   // switched off on the desk: back to it
                else                              enterClear();
            }
            break;
        }
        case AppState::BINGO: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiBingoTick(t, now, engine, advance); });
            if (touchJustDown) {
                lastTouch = now;
                // OK leaves for the main screen or the desk, not back into
                // the settings menu: somebody who opened the card to look at
                // it wants the board back, not another list.
                if (uiBingoHitTest(*canvas, tp.x, tp.y, tft.width(), tft.height()) == BingoTap::BACK)
                    goHome();
            }
            break;
        }
        case AppState::DEX: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiDexTick(t, now, engine, advance); });
            if (touchJustDown) {
                lastTouch = now;
                if (uiDexHitTest(*canvas, tp.x, tp.y, tft.width(), tft.height()) == DexTap::BACK)
                    goHome();
            }
            break;
        }
        case AppState::SYS_PROPS: {
            // An automatic update-news window may yield to an alert, but
            // a window deliberately opened from SYSTEM is user-owned.
            // Keep it visible while detections continue to be logged.
            // Do not consume the pending WATCH hit until the user leaves.
            if (!s_sysPropsFromSettings) {
                const Detection* latest = engine.latest();
                if (latest && freshAlertCandidate(*latest, alertPollNow) &&
                    alertMayInterrupt(*latest)) {
                    uiAlertSetRedacted(false);
                    enterAlert(*latest);
                    s_backToDesk = Settings::deskWanted();   // dismissed, back where the window was over
                    break;
                }
                if (engine.watchHitPending()) { enterWatchAlert(); break; }
            }
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiSysPropsTick(t, now, engine, advance); });
            if (touchJustDown) {
                switch (uiSysPropsTouch(*canvas, tp.x, tp.y)) {
                    case SysPropsHit::UPDATE_NOW:
                        // The same start the UPDATE screen's own WiFi button
                        // makes: the radio changes hands and the update screen
                        // carries it from there.
                        enterUpdate();
                        engine.startUpdateRadio();
                        lendFrameToDownload();
                        if (!OtaWifi::begin()) {
                            restoreFrameBuffer();
                            engine.stopUpdateRadio();
                            Theme::showToast("CAN'T START UPDATE", updateRefusedWhy(), Theme::AMBER);
                        }
                        break;
                    case SysPropsHit::CLOSE:
                        if (s_sysPropsFromSettings) {
                            s_sysPropsFromSettings = false;
                            enterSettings();
                            uiSettingsOpenPage(SettingsPage::SYSTEM);
                        } else {
                            goHome();
                        }
                        break;
                    case SysPropsHit::NONE:  break;
                }
                lastTouch = now;
            }
            break;
        }
        case AppState::CLEAR: {
            // A newer release heard of AFTER the intro: the window, now. The
            // intro only opens it for news that is already known when the
            // intro ends, and on a board whose boot check could not reach the
            // site the news comes later, in a squad member's hello -- which on
            // the bench landed a few seconds either side of that moment, so
            // the window came up on one boot and not the next. Once per
            // version: takeAvailableNotice() answers once, and a newer version
            // arms it again. Not over a visit's banter any more either: being
            // painted over by it is why this is a window at all.
            if (now - transitionStart > 1500 && OtaCore::takeAvailableNotice()) {
                enterSysProps();
                break;
            }
            if (now - transitionStart > 7000 && !Squachy::visiting()) {
                // Once a day, a hello with the date in it; on the days that
                // count, how long it has been.
                const char* dl = Squachy::takeDayLine();
                if (dl) Squachy::announce(dl);
            }
            // And the first-of-its-kind line, straight after the card.
            if (s_firstLine[0] && now - transitionStart > 1200) {
                Squachy::announce(s_firstLine);
                s_firstLine[0] = '\0';
            }
            // Checked before drawing so the celebration takes over on the
            // same frame it becomes due, rather than after one frame of
            // CLEAR flashing up behind it.
            if (maybeEnterOutfitUnlock()) break;

            bool forceClearVisual = false;
#if CROWD_BENCH
            forceClearVisual = CrowdBench::active();
#endif
            const bool drawClear = clearShouldRender(
                now, engine, s_scanPickerOpen,
                tp.valid || touchJustDown || touchJustUp,
                forceClearVisual);

            if (drawClear) {
#if defined(CYD35)
                if (frameBufferOk) {
                    // Two passes through the half-height sprite. State advances
                    // only on the first pass; the second paints the same logical
                    // frame into the lower physical band.
                    const int halfH = tft.height() / 2;
                    uint32_t tBand = micros();
                    DrawBand::set(0, halfH);
                    frame.setViewport(0, 0, tft.width(), tft.height(), true);
                    uiClearTick(frame, now, engine, true, s_scanPickerOpen, tft.width(), tft.height());
                    s_bandUs[0] = micros() - tBand;
                    pushFrame(0, 0);

                    tBand = micros();
                    DrawBand::set(halfH, tft.height());
                    frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
                    uiClearTick(frame, now, engine, false, s_scanPickerOpen, tft.width(), tft.height());
                    s_bandUs[1] = micros() - tBand;
                    pushFrame(0, halfH);
                    DrawBand::all();
                    frame.resetViewport();
                } else {
                    uiClearTick(tft, now, engine, true, s_scanPickerOpen, tft.width(), tft.height());
                }
#else
                if (s_recoveryBands > 1) {
                    // Draw all overlays INSIDE each buffered half before it
                    // is pushed; drawing them later via canvas=&tft would
                    // resurrect the direct-to-panel flicker.
                    drawTwoBand([&](TFT_eSPI& t, bool advance) {
                        uiClearTick(t, now, engine, advance, s_scanPickerOpen, tft.width(), tft.height());
                        if (uiZoneCardWanted()) uiZoneCardDraw(t, now);
#if defined(FREENOVE35_N)
                        else if(!s_scanPickerOpen && December::cardWanted(now)) December::cardDraw(t,now,tft.width(),tft.height());
#endif
                        Theme::drawToast(t, now);
#if CROWD_BENCH
                        if (CrowdBench::active()) CrowdBench::drawOver(t, now);
#endif
                    });
                } else {
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
                    const uint32_t paintAt = micros();
#endif
                    uiClearTick(*canvas, now, engine, true, s_scanPickerOpen, tft.width(), tft.height());
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
                    if (frameBufferOk)
                        s_cyd32OnePassDrawUs = micros() - paintAt;
#endif
                }
#endif
                FrameProf::lap(FrameProf::CHROME);

                if (
#if !defined(CYD35)
                    s_recoveryBands == 1
#else
                    true
#endif
                ) {
                    // For ordinary full-screen frames, overlays are part of
                    // the retained frame and pushed at the end of loop().
                    if (uiZoneCardWanted()) uiZoneCardDraw(*canvas, now);
#if defined(FREENOVE35_N)
                    else if(!s_scanPickerOpen && December::cardWanted(now)) December::cardDraw(*canvas,now,tft.width(),tft.height());
#endif
                    Theme::drawToast(*canvas, now);
#if CROWD_BENCH
                    if (CrowdBench::active()) CrowdBench::drawOver(*canvas, now);
#endif
                }
            } else {
                renderedThisLoop = false;
            }

#if defined(FREENOVE35_N)
            if(!uiZoneCardWanted() && !s_scanPickerOpen && December::cardWanted(now) && touchJustDown &&
               (now-lastTouch)>TOUCH_DEBOUNCE_MS){
                auto hit=December::cardHit(tp.x,tp.y,tft.width(),tft.height());
                if(hit!=December::CardHit::NONE){
                    lastTouch=now;
                    if(hit==December::CardHit::OFF || hit==December::CardHit::KEEP)
                        December::cardAnswer(hit==December::CardHit::KEEP);
                    break;
                }
            }
#endif
            // Hit testing is independent of whether this loop repainted. The
            // retained frame is still exactly what the user is touching.
            if (uiZoneCardWanted() &&
                touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                const ZoneHit zh = uiZoneCardHit(tp.x, tp.y, tft.width(), tft.height());
                if (zh != ZoneHit::NONE) {
                    lastTouch = now;
                    if      (zh == ZoneHit::PREV) Settings::stepTimeZone(-1);
                    else if (zh == ZoneHit::NEXT) Settings::stepTimeZone(1);
                    else if (zh == ZoneHit::OK)   Settings::markTimeZoneChosen();
                    break;
                }
            }

#if CROWD_BENCH
            // The benchmark forces every CLEAR render above, then owns taps.
            if (CrowdBench::active()) {
                if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                    lastTouch = now;
                    CrowdBench::tap();
                }
                break;
            }
#endif
            // Check for new detection — gated by the settings-menu
            // confidence filter (LOW_CONF/default = no filtering, every
            // match still interrupts with the ALERT screen).
            // A watched target coming back takes priority over a
            // routine signature-match alert -- it's not filtered by
            // the confidence setting either, since it isn't a
            // signature guess at all, it's the exact thing the user
            // explicitly asked to be told about.
            //
            // Neither one interrupts the first-boot walkthrough: a real
            // detection popping the full-screen ALERT (or watch-alert)
            // mid-explanation would cut Squachy off before he's done
            // introducing everything. The detection itself still gets
            // logged/counted as normal either way (that already
            // happened before this check runs) -- this only decides
            // whether it pops up over the tutorial. watchHitPending()
            // is deliberately NOT called in that branch since it's
            // consumed on read; leaving it untouched means it stays
            // pending and still fires for real once onboarding ends.
            if (Squachy::onboardingActive()
#if SQUACH_MESH
                || MeshTutor::active()     // same courtesy for the messages tutorial
#endif
               ) {
                // deliberately no-op
            } else if (engine.watchHitPending()) {
                enterWatchAlert();
            } else {
                nextQueuedAlert();
            }
            // First-boot walkthrough: tapping its bubble advances (or
            // ends) it. Checked before everything else below so it eats
            // the tap on a hit — but it only ever hits its own bubble,
            // never Squachy himself or the button bar, so pet-tap,
            // background-cycling and the buttons all keep working
            // normally throughout the walkthrough, same as any other
            // time on this screen. Both this and the pet-tap check are
            // skipped outright in "boring mode": uiClearTick() never
            // draws him there, so hitTest() would otherwise still be
            // checking against wherever he last stood before the mode
            // was turned on — a tap on empty background shouldn't pet
            // a mascot that isn't there.
            // Summoning the werewolf earns the WOLF PELT costume. Read
            // here rather than inside theme.cpp so the background
            // renderer stays unaware of the outfit system.
            if (Theme::consumeWerewolfSummon()) Squachy::unlockWolfPelt();
            if (Theme::consumeToasterCatch())   Squachy::unlockChromeWing();
            if (Theme::consumeEyeCatch())       Squachy::unlockVoidEye();
            if (Theme::consumeLodgeKnock())     Squachy::unlockParka();
            if (Theme::consumeOwlReek())        Squachy::unlockShambler();
            if (Theme::consumeRedGlyph())       Squachy::unlockTh3();
            Theme::setOwlAsks(!Squachy::shamblerUnlocked());
            Theme::setRedGlyph(!Squachy::th3Unlocked());
            if (Theme::consumeSharkCatch())     Squachy::unlockShark();
            if (const uint8_t said = Theme::consumeXyzzy()) Squachy::magicWord(said);
    if (Theme::consumePetUnlock())      Squachy::unlockPet();

            bool boring = Settings::boringMode();
#if defined(FREENOVE35_N)
            // The terminal owns only its drawn window; all other controls remain live.
            if (state != AppState::CLEAR) break;
            Detection terminalPick{};
            bool picked = false;
            if (uiClearTerminalTouch(tp.x,tp.y,tp.valid,touchJustDown,touchJustUp,
                    boring && !s_scanPickerOpen && !Security::locked() &&
                    !Squachy::onboardingActive() && Settings::background()==Settings::Background::TERMINAL,
                    engine,terminalPick,picked)) {
                lastTouch=now;
                if(picked) {
                    uiAlertSetRedacted(false);
                    enterAlert(terminalPick,false,true);
                    s_alertFromTerminal=true;
                    uiAlertSetFirst(false);uiAlertSetNight(false);
                    uiAlertSetLastFree(false);uiAlertSetSpam(false,0);
                    s_firstLine[0]=0;
                }
                break;
            }
#endif
            DetectionType tappedCategory = DetectionType::UNKNOWN;
            ButtonId barBtn = tp.valid ? Theme::hitTestButtonBar(tp.x, tp.y, tft.width(), tft.height()) : ButtonId::NONE;

            // Left/right 10% slivers of the screen (excluding the button
            // bar row itself, so its own leftmost/rightmost buttons still
            // win there) cycle the background one step. Edge-triggered on
            // touchJustDown rather than the TOUCH_DEBOUNCE_MS cooldown
            // below, so a held finger fires exactly once no matter how
            // long it stays down. This frees up tapping Squachy himself
            // for the gesture classifier instead of also nudging the
            // background, so he can be poked without changing the scene.
            const int edgeZoneW = tft.width() / 10;
            bool inEdgeZone = tp.valid && barBtn == ButtonId::NONE &&
                               (tp.x < edgeZoneW || tp.x >= tft.width() - edgeZoneW);

            // Squachy gesture state, tracked across frames from the
            // moment a touch lands on him until it releases. A quick tap
            // (released before SQ_HOLD_MS with negligible movement) reads
            // as PETTED -- the only one of the three that counts toward
            // the persisted pet-count/milestones. A stationary press held
            // past SQ_HOLD_MS reads as HELD. Movement past SQ_MOVE_PX
            // reads as PETTING (a drag/stroke) and keeps firing, throttled
            // internally by squachy.cpp, for as long as the stroke
            // continues.
            static bool     petGrabActive = false;
            static bool     sqActive = false;
            static bool     sqHeld = false;
            static bool     sqPetting = false;
            static uint32_t sqStartMs = 0;
            static int      sqStartX = 0, sqStartY = 0;
            static int32_t  sqLastDx = 0;   // the stroke's reach so far, for the flick
            constexpr uint32_t SQ_HOLD_MS = 600;
            constexpr int32_t  SQ_MOVE_PX = 12;
            constexpr int32_t  SQ_MOVE_PX_SQ = SQ_MOVE_PX * SQ_MOVE_PX;

            // Hidden outfit-unlock gesture: hold the third button -- DESK
            // now, CLR when this was written -- (not tap it) for
            // CLR_UNLOCK_HOLD_MS. Same tracked-across-frames shape as
            // Squachy's own HELD/PETTED just below -- a touch that
            // starts on CLR is armed for that touch's whole lifetime,
            // so it can't also fire the normal "clear log" tap action
            // once the hold succeeds; released early, it still clears
            // the log exactly like a normal tap always has (see
            // touchJustUp below).
            static bool     clrHoldActive = false;
            static bool     clrHoldFired  = false;
            static uint32_t clrHoldStart  = 0;
            constexpr uint32_t CLR_UNLOCK_HOLD_MS = 4000;

            // Long-press NEARBY: open the closest live device. The headline
            // sits on top of Squachy, so the same touch is also tracked as a
            // possible pet -- a quick tap still pets him, a stroke still
            // strokes him, and only a still press held past the threshold
            // becomes this instead.
            static bool     nbActive = false;
            static uint32_t nbStart  = 0;
            constexpr uint32_t NEARBY_HOLD_MS = 600;

            // Decide up front whether a brand-new touch lands on Squachy
            // -- this only updates gesture-tracking state, it doesn't by
            // itself claim the touch, so a miss still falls through to
            // the button-bar branch below instead of being swallowed.
            // (A touch that DOES land on him, or continues an already-
            // active gesture, still takes priority over the button bar
            // in the branch below -- Squachy is drawn well clear of the
            // button row, so the two never really compete in practice.)
            // A different screen may have consumed the release edge (for
            // example, an incoming ALERT). Cancel the stale hold safely
            // before a new touch or a touchless return to CLEAR.
            if (petGrabActive && (touchJustDown || (!tp.valid && !touchJustUp))) {
                Pet::cancel(now);
                petGrabActive = false;
            }
            if (touchJustDown) {
                // The pet can sit directly over Squachy's head. Give the
                // companion first refusal, then leave every existing UI
                // and Squachy gesture path unchanged when it is missed.
                // Tutorials, onboarding and show-off intentionally own all
                // touches until dismissed; never start a stranded pet grip.
                bool petCanGrab = !boring && !Squachy::onboardingActive() &&
                                  !Squachy::showOffActive();
#if SQUACH_MESH
                petCanGrab = petCanGrab && !MeshTutor::active();
#endif
                petGrabActive = petCanGrab && Pet::grab(tp.x, tp.y, now);
                sqActive = !petGrabActive && !boring && Squachy::hitTest(tp.x, tp.y);
                sqHeld = false;
                sqPetting = false;
                sqStartMs = now;
                sqStartX = tp.x;
                sqStartY = tp.y;
                sqLastDx = 0;
                clrHoldActive = !s_scanPickerOpen && barBtn == ButtonId::CLR;
                clrHoldFired  = false;
                clrHoldStart  = now;
                nbActive = !petGrabActive && !s_scanPickerOpen && uiClearNearbyHit(tp.x, tp.y);
                nbStart  = now;
            }

            // Any tap at all ends the parade, and is consumed doing it --
            // checked ahead of everything else so a tap cannot both stop
            // the show and cycle a background or pet him on the way out.
            if (Squachy::showOffActive() && tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                Squachy::stopShowOff();
                lastTouch = now;
                sqActive  = false;
#if SQUACH_MESH
            } else if (MeshTutor::active() && tp.valid) {
                // The messages tutorial owns the screen while it runs: every
                // touch goes to it, so nobody pets Squachy, cycles the scene
                // or clears the log halfway through a sentence. The whole
                // gesture is claimed, and the CLR long-press disarmed with it.
                sqActive      = false;
                clrHoldActive = false;
                if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                    lastTouch = now;
                    if (MeshTutor::cardTap(tp.x, tp.y) == MeshTutor::Tap::SKIP) {
                        MeshTutor::stop();
                    } else if (MeshTutor::step() == MeshTutor::Step::TAP_ICON) {
                        // Only the bubble moves this step on: it is the one
                        // thing the step is teaching.
                        if (uiClearBubbleHit(tp.x, tp.y)) { MeshTutor::next(); enterMeshCompose(); }
                    } else if (MeshTutor::waitsForTap()) {
                        MeshTutor::next();
                    }
                }
#endif
            } else if (petGrabActive) {
                // Latch for the entire finger gesture: movement over a
                // WATCH/HUNT pill, edge zone or other button cannot turn
                // one pet throw into an unrelated UI action.
                if (tp.valid) Pet::drag(tp.x, tp.y, now);
                if (touchJustUp) {
                    Pet::release(now);
                    petGrabActive = false;
                    lastTouch = now;
                }
            } else if (!boring && Squachy::onboardingActive() && tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                Squachy::onboardingTapAdvance(tp.x, tp.y)) {
                lastTouch = now;
#if SQUACH_MESH
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       uiClearBubbleHit(tp.x, tp.y)) {
                // The message bubble. Ahead of the background and the edge
                // zones: it can sit over the right-hand one, and a tap on it
                // must never cycle the scene on the way to the message.
                lastTouch = now;
                sqActive  = false;
                enterMeshCompose();
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       uiClearWatchPillHit(tp.x, tp.y)) {
                // WATCH pill opens the selected-target roster, not an alert
                // for whichever target happened to be active most recently.
                lastTouch = now;
                sqActive  = false;
                enterWatchList();
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       uiClearHuntPillHit(tp.x, tp.y)) {
                // The HUNT pill is the selected-target roster. Clear only
                // the active gauge selection; every queued target stays.
                lastTouch = now;
                sqActive  = false;
                s_huntReturn = HuntReturn::HOME;
                enterHuntList();
            } else if (touchJustDown && !s_scanPickerOpen &&
                       (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       (tappedCategory = uiClearCategoryHit(
                           tp.x, tp.y, tft.width(), tft.height())) != DetectionType::UNKNOWN) {
                lastTouch = now;
                sqActive = false;
                enterCategoryLog(tappedCategory);
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       uiClearSquadHit(tp.x, tp.y)) {
                // The squad badge, ahead of the scene gestures for the same
                // reason as the bubble above.
                lastTouch = now;
                sqActive  = false;
                enterSquad();
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       uiClearCrowdTap(tp.x, tp.y, now)) {
                // Asking one of the crowd who he is. Below the bubble and the
                // badge, which sit over the crowd and mean something more
                // specific; above the edge zones, so asking a stranger his
                // name cannot also change the background out from under him.
                lastTouch = now;
                sqActive  = false;
#endif
            } else if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                       Theme::backgroundTap(tp.x, tp.y, now)) {
                // Something tappable in the background itself claimed
                // this touch -- currently only the moon on the FIRE
                // scene. Checked BEFORE the edge zone below on purpose:
                // the moon sits high on the right, and while it has been
                // moved clear of the background-cycling sliver, ordering
                // it first means the egg cannot be broken by a later
                // change to either one.
                lastTouch = now;
            } else if (touchJustDown && inEdgeZone && !Settings::backgroundLocked() &&
                       (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                // The debounce check above matters more here than it
                // looks -- the title-bar SETTINGS icon lives in this
                // same left-edge zone, and tapping it to leave Settings
                // calls enterClear() earlier in this same loop()
                // iteration, before this switch runs. Without this
                // guard, the exact touch that just closed Settings fell
                // straight through into CLEAR's edge-zone gesture on
                // the very same frame and cycled the background right
                // as the screen appeared.
                lastTouch = now;
                if (tp.x < edgeZoneW) Settings::cyclePrevBackground();
                else                  Settings::cycleBackground();
            } else if (tp.valid && nbActive) {
                const int32_t dx = tp.x - sqStartX, dy = tp.y - sqStartY;
                // A much wider allowance than Squachy's pet stroke: a thumb
                // held still on a resistive panel wanders several pixels a
                // frame, and at the pet threshold every hold on a real board
                // was cancelled as a stroke and handed to him instead.
                constexpr int32_t NB_MOVE_PX_SQ = 24 * 24;
                if ((dx * dx + dy * dy) > NB_MOVE_PX_SQ) {
                    // A real stroke, not a press: Squachy gets it from here on.
                    nbActive = false;
                } else if ((now - nbStart) >= NEARBY_HOLD_MS) {
                    nbActive = false;
                    sqActive = false;
                    lastTouch = now;
                    // Closest means strongest signal, among devices that are
                    // live right now. RSSI is a guess at distance, not a
                    // measurement, which is why the card still shows the dBm.
                    const Detection* best = nullptr;
                    for (uint8_t i = 0; i < engine.logCount(); i++) {
                        const Detection* d = engine.logAt(i);
                        if (d && d->active && (!best || d->rssi > best->rssi)) best = d;
                    }
                    if (best) {
                        uiAlertSetRedacted(false);
                        enterAlert(*best);
                    } else {
                        Theme::showToast("NOTHING NEARBY", "It just left", Theme::CYAN);
                    }
                }
            } else if (!boring && tp.valid && sqActive) {
                int32_t dx = tp.x - sqStartX;
                int32_t dy = tp.y - sqStartY;
                // Moving BEFORE the hold threshold is a stroke; moving
                // after it is a carry. Latching sqPetting only while
                // !sqHeld is what keeps the two gestures apart -- without
                // that guard the first drag after a successful hold fell
                // straight back into petting, and he could never be
                // picked up at all.
                if (!sqHeld && (dx * dx + dy * dy) > SQ_MOVE_PX_SQ) sqPetting = true;
                sqLastDx = dx;
                if (sqHeld) {
                    Squachy::grabTo(tp.x, tp.y);
                } else if (sqPetting) {
                    Squachy::trigger(Squachy::Event::PETTING);
                } else if ((now - sqStartMs) >= SQ_HOLD_MS) {
                    sqHeld = true;
                    Squachy::trigger(Squachy::Event::HELD);
                }
            } else if (tp.valid && clrHoldActive) {
                if (!clrHoldFired && (now - clrHoldStart) >= CLR_UNLOCK_HOLD_MS) {
                    clrHoldFired = true;
                    Squachy::unlockAllOutfits();
                }
            } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                lastTouch = now;
                if (s_scanPickerOpen) {
                    // The bar's slots are relabeled [BLE][WIFI][BACK]
                    // right now (see the scanMenu arg on uiClearTick()
                    // above) -- same ButtonId::SCAN/LOG/CLR positions,
                    // different meaning while this is open.
                    if (barBtn == ButtonId::SCAN)      { s_scanPickerOpen = false; enterRawScan(true); }
                    else if (barBtn == ButtonId::LOG)  { s_scanPickerOpen = false; enterRawScan(false); }
                    else if (barBtn == ButtonId::CLR)  { s_scanPickerOpen = false; }
                } else if (barBtn == ButtonId::LOG)  { Squachy::trigger(Squachy::Event::LOG_OPENED); enterLog(); }
                else if (barBtn == ButtonId::SCAN) { s_scanPickerOpen = true; }
                else if (boring && tp.y >= 20 && !Settings::backgroundLocked()) {
                    // No Squachy to tap for this in boring mode — any tap
                    // on the main content area (below the title bar, not
                    // a real button, and not already claimed by an edge
                    // zone above) cycles the background instead, so it's
                    // still reachable without him.
                    Settings::cycleBackground();
                }
            }

            // Finalize the Squachy gesture on the exact frame the touch
            // releases, wherever the finger happens to end up (it can
            // slide off him mid-stroke and still release cleanly).
            if (touchJustUp && sqActive) {
                if (sqHeld) {
                    Squachy::release();     // drop him wherever he ended up
                } else if (!sqPetting) {
                    Squachy::noteTapAt(sqStartX, sqStartY);
                    Squachy::trigger(Squachy::Event::PETTED);
                } else if ((now - sqStartMs) < 320 && (sqLastDx > 48 || sqLastDx < -48)) {
                    // A stroke that covered fifty pixels in under a third of a
                    // second is a flick, not a pet.
                    Squachy::flick(sqLastDx > 0 ? 1 : -1);
                }
                sqActive = false;
            }
            // Released before the hold threshold -- a normal tap on DESK.
            // Clearing the log moved to the LOG screen's own CLR, where the
            // thing being cleared is in front of you.
            if (touchJustUp && clrHoldActive) {
                clrHoldActive = false;
                // Only a press that started on THIS screen. One that began
                // before an alert or the update window took over, and lifts
                // after it handed back, is not a tap on DESK.
                if (!clrHoldFired && clrHoldStart >= transitionStart) enterDesk();
            }
            break;
        }
        case AppState::ALERT: {
            uiAlertSetQueue(Security::locked() ? 0 : s_alertQueue.size());
            // A modal must never outlive the unlocked session that opened it.
            if (Security::locked()) s_infoPending = false;
            const char* alertInfoText = !s_infoPending ? nullptr :
                s_infoPage == InfoPage::PRIMER ? DetectionInfo::rssiConfidencePrimer()
              : DetectionInfo::explainFor(s_confirmType, s_confirmVendor, privName(s_confirmName), engine);
            const char* alertInfoTypeName = !s_infoPending ? nullptr :
                s_infoPage == InfoPage::PRIMER ? nullptr
              : DetectionInfo::titleFor(s_confirmType, s_confirmVendor, privName(s_confirmName));
            if (s_infoPending && s_infoPage == InfoPage::EXPLAIN && !Security::locked())
                feedInfoCard(s_confirmDetection, alertInfoTypeName, alertInfoText, now);
            else InfoCard::clear();
#if defined(CYD35)
            if (frameBufferOk) {
                // Same two-pass half-height `frame` trick CLEAR/BOOT
                // use, reusing that same already-allocated sprite.
                // uiAlertTick() (and everything it calls) is a pure
                // function of `now`/the alert's own fixed detection
                // data, so calling it twice with the same `now` is safe.
                int halfH = tft.height() / 2;
                frame.setViewport(0, 0, tft.width(), tft.height(), true);
                uiAlertTick(frame, now, engine, s_infoPending, alertInfoTypeName, alertInfoText);
                pushFrame(0, 0);
                frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
                uiAlertTick(frame, now, engine, s_infoPending, alertInfoTypeName, alertInfoText);
                pushFrame(0, halfH);
                frame.resetViewport();
            } else {
                uiAlertTick(tft, now, engine, s_infoPending, alertInfoTypeName, alertInfoText);
            }
#else
            drawTwoBand([&](TFT_eSPI& t, bool) {
                uiAlertTick(t, now, engine, s_infoPending, alertInfoTypeName, alertInfoText);
            });
#endif
            // The finger that opened the card has to lift before the card
            // listens: see s_alertArmed. The auto-dismiss timer below still
            // runs, so a hand left resting on the screen can't pin it open.
            if (!s_alertArmed) {
                if (!tp.valid) s_alertArmed = true;
                else           tp.valid = false;
            }

            // Same "ignore the touch that opened this until it releases"
            // gate LOG's info panel uses, applied here too -- MORE INFO
            // appears on the exact tap that opened it, so without this
            // the still-held finger could instantly dismiss it.
            // Distinct taps advance Snooze; the held finger never repeats.
            // Three seconds after the last tap, commit exactly once.
            if (uiAlertSnoozePrompt()) {
                // Only a NEW finger-down advances one selection.
                // Holding or dragging does not repeat and a new alert
                // does not inherit stale static touch state.
                if (touchJustDown && tp.valid &&
                    (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                    lastTouch = now;
                    uiAlertAdvanceSnooze(now);
                }
                if (uiAlertSnoozeDue(now)) {
                    const uint8_t step = uiAlertSnoozeStep();
                    bool ok = false;
                    if (step == 6u) {
                        ok = !IgnoreList::snoozed(s_alertMac) || IgnoreList::unsnooze(s_alertMac);
                    } else {
                        const IgnoreList::SnoozeDuration duration =
                            step == 1u ? IgnoreList::SnoozeDuration::MIN_10 :
                            step == 2u ? IgnoreList::SnoozeDuration::MIN_30 :
                            step == 3u ? IgnoreList::SnoozeDuration::HOUR_1 :
                            step == 4u ? IgnoreList::SnoozeDuration::HOUR_4 :
                                         IgnoreList::SnoozeDuration::ALWAYS;
                        ok = IgnoreList::snooze(s_alertMac, duration);
                    }
                    if (ok) {
                        uiAlertSetSnoozePrompt(false);
                        Theme::showToast(step == 6u ? "SNOOZE OFF" : "SNOOZED",
                            step == 5u ? "Until you unsnooze" :
                            step == 6u ? "Alerts restored" : "Expires automatically", Theme::AMBER);
                        acknowledgeAlert();
                    } else {
                        Theme::showToast("SNOOZE FAILED", "List full or save failed", Theme::RED);
                        uiAlertSetSnoozePrompt(false);
                        alertStart = now;
                    }
                }
                break;
            }
            if (s_infoPending) {
                if (!s_infoArmed) {
                    if (!tp.valid) s_infoArmed = true;
                } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                           (s_infoPage == InfoPage::EXPLAIN && InfoCard::fresh(now)
                                ? (touchJustDown && InfoCard::tapCloses(tp.x,tp.y,tft.width(),tft.height()))
                                : Theme::infoPanelHitDismiss(tp.x, tp.y, tft.width(), tft.height()))
                           ) {
                    lastTouch = now;
                    if (s_infoPage == InfoPage::PRIMER) {
                        Settings::markInfoPrimerShown();
                        s_infoPage = InfoPage::EXPLAIN;
                        s_infoArmed = false;
                    } else {
                        // Return to the original alert card. A held finger
                        // cannot trigger WATCH/HUNT or acknowledge it.
                        s_infoPending = false;
                        s_alertArmed = false;
                        alertStart = now;
                    }
                }
                break;
            }

            // Locked: an alert is for looking at, not acting on. MORE INFO,
            // IGNORE, WATCH and HUNT would change the device without PIN, so
            // any tap -- or the timeout -- goes back to the lock screen.
            if (Security::locked()) {
                if ((tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) ||
                    (now - alertStart) > ALERT_AUTO_DISMISS_MS) {
                    lastTouch = now;
                    enterClear();       // the lock screen, while locked
                }
                break;
            }
            if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                lastTouch = now;
                if (uiAlertHitMoreInfo(tp.x, tp.y, tft.width(), tft.height())) {
                    s_confirmType        = lastAlertType;
                    memcpy(s_confirmVendor, s_alertVendor, sizeof s_confirmVendor);
                    memcpy(s_confirmName,   s_alertName,   sizeof s_confirmName);
                    const Detection* live = engine.findDetection(s_alertMac, lastAlertType);
                    if (live) s_confirmDetection = *live;
                    s_infoPage           = Settings::infoPrimerShown() ? InfoPage::EXPLAIN : InfoPage::PRIMER;
                    s_infoPending        = true;
                    s_infoArmed          = false;
                } else if (uiAlertHitIgnore(tp.x, tp.y, tft.width(), tft.height())) {
                    // Toggle, not just add: the button reads MUTED once the
                    // device is on the list, so tapping it again has to be
                    // the way back off. Fires the DETECTION trigger for the
                    // same reason HUNT does below -- leaving by this route
                    // is still the user acknowledging the alert.
                    lastTouch = now;
                    if (IgnoreList::contains(s_alertMac)) IgnoreList::remove(s_alertMac);
                    else                                  IgnoreList::add(s_alertMac, lastAlertType);
                    acknowledgeAlert();
                } else if (uiAlertHitSnooze(tp.x, tp.y, tft.width(), tft.height())) {
                    // First tap selects 10 minutes; further distinct taps cycle
                    // 30m, 1h, 4h, ALWAYS and OFF before idle commit.
                    lastTouch = now;
                    uiAlertAdvanceSnooze(now);
                } else if (uiAlertHitWatch(tp.x, tp.y, tft.width(), tft.height())) {
                    // One-tap WATCH from an ordinary detection alert. Guard
                    // against toggleWatch*() removing an existing target:
                    // WATCHED remains selected until explicitly un-watched
                    // from WATCH TARGETS, LOG, or raw scan.
                    const WatchAlertActions::AddResult result =
                        WatchAlertActions::addOnly(engine, s_alertMac, s_alertLabel, s_alertIsBle);
                    if (result == WatchAlertActions::AddResult::ADDED)
                        Theme::showToast("ADDED TO WATCH", s_alertLabel, Theme::CYAN);
                    else if (result == WatchAlertActions::AddResult::ALREADY_WATCHED)
                        Theme::showToast("ALREADY WATCHING", s_alertLabel, Theme::CYAN);
                    else
                        Theme::showToast("WATCH LIST FULL", "Maximum 8 targets", Theme::AMBER);
                    acknowledgeAlert();
                } else if (uiAlertHitHunt(tp.x, tp.y, tft.width(), tft.height())) {
                    // Same call pair LOG's confirm panel makes. The
                    // DETECTION trigger fires here too: leaving via HUNT
                    // is still the user acknowledging this alert, and
                    // without it a detection chased straight from the
                    // alert would never register with Squachy at all --
                    // the only other exits (tap-to-dismiss, and GOT IT
                    // on the info panel) both fire it.
                    if (s_alertIsBle) engine.huntBle(s_alertMac, s_alertLabel);
                    else              engine.huntWifi(s_alertMac, s_alertLabel);
#if SQW_SCAN_ALERT
                    if(s_alertFromScan){
                        s_alertFromScan=false;s_alertQueue.clear();
                        const bool terminal=s_alertFromTerminal;s_alertFromTerminal=false;
                        enterHunt(terminal?HuntReturn::HOME:(s_alertScanBle?HuntReturn::RAWSCAN_BLE:HuntReturn::RAWSCAN_WIFI));break;
                    }
#endif
                    alertTrace("POPUP_DISMISSED",lastAlertType,s_alertMac,"HUNT");
                    squachyCatch(lastAlertType, s_alertMac, lastAlertHits, lastAlertRssi, lastAlertConf);
                    s_alertQueue.clear(); // explicit HUNT owns the next screen
                    enterHunt();
                } else {
                    acknowledgeAlert();
                }
            } else if (
#if SQW_SCAN_ALERT
                       !s_alertFromScan &&
#endif
                       (now - alertStart) > ALERT_AUTO_DISMISS_MS) {
                acknowledgeAlert();
            }
            break;
        }
        case AppState::OUTFIT_UNLOCK: {
#if defined(CYD35)
            if (frameBufferOk) {
                // Same two-pass half-height `frame` trick the other
                // full-screen states use. This one draws Squachy, so
                // `advance` would matter -- except uiOutfitUnlockTick()
                // drives him through drawWaving(), which is a pure
                // function of `now` with no state to double-advance.
                int halfH = tft.height() / 2;
                frame.setViewport(0, 0, tft.width(), tft.height(), true);
                uiOutfitUnlockTick(frame, now, engine);
                pushFrame(0, 0);
                frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
                uiOutfitUnlockTick(frame, now, engine);
                pushFrame(0, halfH);
                frame.resetViewport();
            } else {
                uiOutfitUnlockTick(tft, now, engine);
            }
#else
            drawTwoBand([&](TFT_eSPI& t, bool) { uiOutfitUnlockTick(t, now, engine); });
#endif
            const bool timedOut = (now - outfitUnlockStart) > OUTFIT_UNLOCK_AUTO_MS;
            const bool tapped   = tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                                  uiOutfitUnlockDismissable(now);
            if (tapped || timedOut) {
                if (tapped) lastTouch = now;
                // Straight into the next one if two were earned at once,
                // rather than bouncing through CLEAR between them.
                if (!maybeEnterOutfitUnlock()) enterClear();
            }
            break;
        }
        case AppState::WATCH_ALERT: {
#if defined(CYD35)
            if (frameBufferOk) {
                int halfH = tft.height() / 2;
                frame.setViewport(0, 0, tft.width(), tft.height(), true);
                uiWatchAlertTick(frame, now, engine, true);
                pushFrame(0, 0);
                frame.setViewport(0, -halfH, tft.width(), tft.height(), true);
                uiWatchAlertTick(frame, now, engine, false);
                pushFrame(0, halfH);
                frame.resetViewport();
            } else {
                uiWatchAlertTick(tft, now, engine, true);
            }
#else
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiWatchAlertTick(t, now, engine, advance); });
#endif
            // A held touch from the roster's OPEN ALERT action must not
            // instantly acknowledge the card it just opened.
            if (!s_watchAlertArmed) {
                if (!tp.valid) s_watchAlertArmed = true;
                else break;
            }
            // A PIN-locked screen must never allow WATCH removal or
            // acknowledgement. Exit the alert with unread state intact.
            if (Security::locked()) {
                if (touchJustDown || (now-watchAlertStart)>ALERT_AUTO_DISMISS_MS) {
                    engine.deactivateWatch();
                    leaveWatchAlert();
                }
                break;
            }
            if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                lastTouch = now;
                if (uiWatchAlertHitRemove(*canvas, tp.x, tp.y)) {
                    engine.clearWatch(); // only the target of the active card
                    Theme::showToast("REMOVED FROM WATCH", nullptr, Theme::CYAN);
                } else {
                    // A tap anywhere outside REMOVE acknowledges this
                    // WATCH alert. The target remains on the WATCH list.
                    engine.acknowledgeWatch();
                }
                leaveWatchAlert();
            } else if ((now - watchAlertStart) > ALERT_AUTO_DISMISS_MS) {
                // An unattended alert returns home after 10 seconds,
                // leaving its unread WATCH marker intact. This permits other
                // WATCH and ordinary alerts and normal screen/lock timeouts,
                // with no separate manual MINIMIZE control.
                engine.deactivateWatch();
                leaveWatchAlert();
            }
            break;
        }
        case AppState::WATCH_LIST: {
            // Long-press a roster target for OPEN ALERT / REMOVE / CANCEL.
            // Keep an identity snapshot, never a sorted row number: the order
            // can change during the hold as incoming RSSI samples update.
            static bool wlGesture=false, wlMoved=false, wlTargetValid=false;
            static bool wlMenuOpen=false;
            static int wlStartX=0, wlStartY=0, wlLastY=-1;
            static uint32_t wlDownAt=0;
            static DetectionEngine::WatchTargetInfo wlTarget = {};
            static uint32_t wlLastDrawAt=0, wlEntryAt=0;
            static bool wlDirty=false;
            const bool wlNewEntry = wlEntryAt != transitionStart;
            if (wlNewEntry) {
                wlMenuOpen=false; wlGesture=false; wlMoved=false;
                wlTargetValid=false; wlEntryAt=transitionStart;
                wlDirty=true;
            }
            // BACK is a dedicated button, not a scrollable row. Handle its
            // press immediately, before expensive multi-band rendering and
            // without depending on a later release edge. In landscape the
            // release can be missed while the display is being pushed.
            if (!wlMenuOpen && touchJustDown &&
                (now-lastTouch)>TOUCH_DEBOUNCE_MS &&
                uiWatchAlertListHitBack(tp.x,tp.y,tft.width(),tft.height())) {
                lastTouch=now;
                wlGesture=false;
                enterClear();
                break;
            }
            // In recovery-band mode each roster render is multiple physical
            // passes. Redrawing continuously during a held finger starves
            // touch polling, causing BACK to require repeated taps.
            // Render on state changes, not every loop while touch is held.
            const bool wlNeedsDraw = wlDirty || wlNewEntry || touchJustDown || touchJustUp ||
                                     (now-wlLastDrawAt>=2000);
            if (wlNeedsDraw) {
                wlLastDrawAt=now;
                wlDirty=false;
                drawTwoBand([&](TFT_eSPI& t, bool) {
                    uiWatchListTick(t, now, engine);
                    if (wlMenuOpen) {
                        char pv[40];
                        uiWatchAlertListActionMenu(t, Privacy::name(wlTarget.label, pv, sizeof pv));
                    }
                });
            } else {
                renderedThisLoop=false;
            }

            // While the menu is open it owns the entire touch surface.
            // It is first drawn on a RELEASE, so the gesture that opened
            // it cannot accidentally select a destructive action.
            if (wlMenuOpen) {
                if (touchJustDown && (now-lastTouch)>TOUCH_DEBOUNCE_MS) {
                    lastTouch=now;
                    const WatchListAction action=uiWatchAlertListActionHit(
                        tp.x,tp.y,tft.width(),tft.height());
                    if (action!=WatchListAction::NONE) {
                        wlMenuOpen=false;
                        wlDirty=true; // Repaint roster after modal removal/cancel.
                        if (action==WatchListAction::REMOVE || action==WatchListAction::OPEN_ALERT) {
                            // The selected row may have disappeared while
                            // the modal was up; never toggle/add a stale MAC.
                            int match=-1;
                            for (uint8_t i=0;i<engine.watchTargetCount();i++) {
                                DetectionEngine::WatchTargetInfo info;
                                if (engine.watchTargetInfo(i,info) &&
                                    info.kind==wlTarget.kind &&
                                    memcmp(info.mac,wlTarget.mac,6)==0) { match=i; break; }
                            }
                            if (match>=0) {
                                if (action==WatchListAction::OPEN_ALERT) {
                                    if (engine.activateWatchTarget((uint8_t)match))
                                        enterWatchAlert(true);
                                } else {
                                    if (wlTarget.kind==DetectionEngine::WatchKind::BLE)
                                        engine.toggleWatchBle(wlTarget.mac,wlTarget.label);
                                    else
                                        engine.toggleWatchWifi(wlTarget.mac,wlTarget.label);
                                }
                            }
                        }
                    }
                }
                break;
            }
            if (touchJustDown) {
                wlGesture=true; wlMoved=false;
                wlStartX=tp.x; wlStartY=tp.y; wlLastY=tp.y;
                wlDownAt=now;
                wlTargetValid=uiWatchAlertListTargetAt(tft,wlStartX,wlStartY,engine,wlTarget);
            }
            if (tp.valid && wlGesture) {
                const int dy=tp.y-wlLastY;
                if (abs(dy)>10) {
                    wlMoved=true;
                    uiWatchAlertListScroll(dy>0?-1:1);
                    wlDirty=true;
                    wlLastY=tp.y;
                }
                if (abs(tp.x-wlStartX)>22 || abs(tp.y-wlStartY)>24) wlMoved=true;
            }
            if (touchJustUp && wlGesture) {
                if (!wlMoved && uiWatchAlertListHitBack(
                        wlStartX,wlStartY,tft.width(),tft.height())) {
                    lastTouch=now;
                    wlGesture=false;
                    enterClear();
                    break;
                } else if (!wlMoved && wlTargetValid && now-wlDownAt>=650) {
                    wlDirty=true;
                    wlMenuOpen=true;
                    lastTouch=now;
                }
                wlGesture=false;
            }
            break;
        }
        case AppState::LOG: {
            const char* infoText =
                s_infoPage == InfoPage::PRIMER ? DetectionInfo::rssiConfidencePrimer()
              : DetectionInfo::explainFor(s_confirmType, s_confirmVendor, privName(s_confirmName), engine);

            const char* infoTypeName =
                s_infoPage == InfoPage::PRIMER ? nullptr
              : DetectionInfo::titleFor(s_confirmType, s_confirmVendor, privName(s_confirmName));
            if (s_infoPending && s_infoPage == InfoPage::EXPLAIN && !Security::locked())
                feedInfoCard(s_confirmDetection, infoTypeName, infoText, now);
            else InfoCard::clear();
            // The shared background renderer advances only on the first
            // logical frame pass; this also fixes double-stepping on CYD32.
            drawTwoBand([&](TFT_eSPI& t, bool advance) {
                uiLogTick(t, now, engine, 0, s_confirmPending, confirmLabelOnScreen(),
                          s_infoPending, infoTypeName, infoText,
                          engine.isWatched(s_confirmMac, s_confirmIsBle),
                          engine.isHunted(s_confirmMac, s_confirmIsBle),
                          IgnoreList::contains(s_confirmMac),
                          tft.width(), tft.height(), advance);
                Theme::drawToast(t, now);
            });

            // Same "ignore the touch that opened this until it releases"
            // gate s_confirmArmed uses on the confirm panel, applied to
            // the info panel's own GOT IT button -- it appears mid-hold
            // on the exact same MORE INFO tap that opened it, so without
            // this the still-held finger could instantly dismiss it.
            if (s_infoPending) {
                if (!s_infoArmed) {
                    if (!tp.valid) s_infoArmed = true;
                } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                           (s_infoPage == InfoPage::EXPLAIN && InfoCard::fresh(now)
                                ? (touchJustDown && InfoCard::tapCloses(tp.x,tp.y,tft.width(),tft.height()))
                                : Theme::infoPanelHitDismiss(tp.x, tp.y, tft.width(), tft.height()))
                           ) {
                    lastTouch = now;
                    if (s_infoPage == InfoPage::PRIMER) {
                        Settings::markInfoPrimerShown();
                        s_infoPage = InfoPage::EXPLAIN;
                        s_infoArmed = false;
                    } else {
                        s_infoPending = false;
                    }
                }
                break;
            }

            // The confirm panel is modal: while it's up, a tap only
            // ever means WATCH, HUNT, INFO, or CANCEL on it, nothing
            // else on this screen (the button bar, another long-press,
            // scrolling) is reachable underneath it -- same pattern
            // RAWSCAN's identical (minus INFO) panel uses.
            if (s_confirmPending) {
                if (!s_confirmArmed) {
                    // Still the same touch that opened the panel --
                    // ignore it until it's released (see s_confirmArmed's
                    // comment) so it can't register as an instant tap.
                    if (!tp.valid) s_confirmArmed = true;
                } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                    LogConfirmTap ctap = uiLogHitConfirm(tp.x, tp.y, tft.width(), tft.height());
                    if (ctap == LogConfirmTap::WATCH) {
                        lastTouch = now;
                        s_confirmPending = false;
                        const DetectionEngine::WatchToggle r = s_confirmIsBle
                            ? engine.toggleWatchBle(s_confirmMac, s_confirmLabel)
                            : engine.toggleWatchWifi(s_confirmMac, s_confirmLabel);
                        if (r == DetectionEngine::WatchToggle::ADDED)
                            Theme::showToast("ADDED TO WATCH", s_confirmLabel, Theme::CYAN);
                        else if (r == DetectionEngine::WatchToggle::REMOVED)
                            Theme::showToast("REMOVED FROM WATCH", s_confirmLabel, Theme::CYAN);
                        else
                            Theme::showToast("WATCH LIST FULL", "Maximum 8 targets", Theme::AMBER);
                    } else if (ctap == LogConfirmTap::IGNORE) {
                        lastTouch = now;
                        s_confirmPending = false;
                        // Toggling, so the toast has to say which way it went --
                        // "IGNORED" after un-ignoring would be worse than no
                        // feedback at all.
                        const bool wasOn = IgnoreList::contains(s_confirmMac);
                        if (wasOn) IgnoreList::remove(s_confirmMac);
                        else       IgnoreList::add(s_confirmMac, s_confirmType);
                        Theme::showToast(wasOn ? "UN-IGNORED" : "IGNORED",
                                         detectionTypeName(s_confirmType),
                                         Theme::colorFor(s_confirmType));
                    } else if (ctap == LogConfirmTap::HUNT) {
                        lastTouch = now;
                        s_confirmPending = false;
                        const DetectionEngine::HuntToggle r = s_confirmIsBle
                            ? engine.toggleHuntBle(s_confirmMac, s_confirmLabel)
                            : engine.toggleHuntWifi(s_confirmMac, s_confirmLabel);
                        if (r == DetectionEngine::HuntToggle::ADDED)
                            Theme::showToast("ADDED TO HUNT", s_confirmLabel, Theme::AMBER);
                        else if (r == DetectionEngine::HuntToggle::REMOVED)
                            Theme::showToast("REMOVED FROM HUNT", s_confirmLabel, Theme::CYAN);
                        else
                            Theme::showToast("HUNT LIST FULL", "Maximum 8 targets", Theme::AMBER);
                    } else if (ctap == LogConfirmTap::INFO) {
                        lastTouch = now;
                        s_confirmPending = false;
                        s_infoPage = Settings::infoPrimerShown() ? InfoPage::EXPLAIN : InfoPage::PRIMER;
                        s_infoPending = true;
                        s_infoArmed   = false;
                    } else if (ctap == LogConfirmTap::CANCEL) {
                        lastTouch = now;
                        s_confirmPending = false;
                    }
                }
                break;
            }

            // Tap commits on release, not on press, and only if the
            // touch never moved past the scroll threshold -- firing on
            // press meant a swipe that started on a button/row acted on
            // it instantly, before the drag had any chance to be
            // recognized as a scroll instead. Same tracked-across-
            // frames shape as Squachy's own PETTED/HELD gesture and the
            // CLR-hold costume unlock.
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            static int  lastY = -1;
            static uint32_t gestureDownMs = 0;
            static bool     clrArmed = false;
            static uint32_t clrArmedAt = 0;
            constexpr uint32_t CLR_CONFIRM_MS = 2500;
            if (touchJustDown) {
                gestureActive = true;
                gestureMoved  = false;
                gestureStartX = tp.x;
                gestureStartY = tp.y;
                lastY = tp.y;
                gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    clrArmed = false;
                    uiLogScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
                // Protect tap-to-select against horizontal/slight diagonal
                // swipes that do not pass the vertical scroll threshold.
                if (uiLogCategory() != DetectionType::UNKNOWN &&
                    (abs(tp.x - gestureStartX) > 16 ||
                     abs(tp.y - gestureStartY) > 12))
                    gestureMoved = true;
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    if (uiLogCategory() != DetectionType::UNKNOWN) {
                        // On the focused category page a short tap opens the
                        // same menu previously reachable only by long press.
                        // The BACK button is the only footer action: a stray
                        // swipe can NEVER erase the whole detection log.
                        if (uiLogCategoryHitBack(gestureStartX, gestureStartY,
                                                 tft.width(), tft.height()))
                            enterClear();
                        else
                            armLogConfirmAt(gestureStartX, gestureStartY);
                    } else {
                    const LogViewTap viewTap =
                        uiLogHitView(gestureStartX, gestureStartY, tft.width(), tft.height());
                    if (viewTap == LogViewTap::DEVICES) {
                        uiLogSetView(LogView::DEVICES);
                    } else if (viewTap == LogViewTap::EVENTS) {
                        s_confirmPending = false;
                        s_infoPending = false;
                        uiLogSetView(LogView::EVENTS);
                    } else {
                        ButtonId b = Theme::hitTestButtonBar(gestureStartX, gestureStartY,
                                                            tft.width(), tft.height());
                        if (b == ButtonId::SCAN) { clrArmed = false; enterClear(); }
                        if (b == ButtonId::CLR)  {
                            if (clrArmed && (now - clrArmedAt) <= CLR_CONFIRM_MS) {
                                clrArmed = false;
                                engine.clearLog();
                                BlackBox::markCleared();   // or a restart brings it all back
                                Squachy::trigger(Squachy::Event::LOG_CLEARED);
                                // The confirmation has served its purpose.
                                // Remove it immediately and refresh LOG in place
                                // instead of throwing the user back to CLEAR.
                                Theme::clearToast();
                                enterLog();
                            } else {
                                clrArmed = true;
                                clrArmedAt = now;
                                Theme::showToast("ERASE THE LOG?", "CLR again to erase",
                                                 Theme::RED, CLR_CONFIRM_MS);
                            }
                        }
                        if (b == ButtonId::LOG)  { clrArmed = false; enterClear(); }   // toggle off
                    }
                    } // ordinary (unfiltered) LOG navigation
                }
                gestureActive = false;
            }

            // Long-press a log entry to bring up the same WATCH/HUNT/
            // CANCEL panel RAWSCAN's results use -- disambiguated from
            // the drag-to-scroll gesture above the same way RAWSCAN's
            // is, by requiring the touch to stay roughly still past a
            // hold threshold (same pattern CLEAR uses for petting
            // Squachy). BLE vs WiFi is inferred from channel: postBle()
            // always leaves it 0 (see detection.h), every WiFi-sourced
            // entry (including DEAUTH) carries the real 1..13 channel
            // it was captured on.
            static bool     rowHoldFired = false;
            static uint32_t rowHoldStart = 0;
            static int      rowHoldX = 0, rowHoldY = 0;
            constexpr uint32_t ROW_HOLD_MS    = 500;
            constexpr int32_t  ROW_MOVE_PX_SQ = 12 * 12;
            if (touchJustDown) {
                rowHoldFired = false;
                rowHoldStart = now;
                rowHoldX = tp.x;
                rowHoldY = tp.y;
            }
            if (uiLogView() == LogView::DEVICES && tp.valid && !rowHoldFired) {
                int32_t hdx = tp.x - rowHoldX, hdy = tp.y - rowHoldY;
                if ((hdx * hdx + hdy * hdy) <= ROW_MOVE_PX_SQ && (now - rowHoldStart) >= ROW_HOLD_MS) {
                    // Full LOG preserves long press; the category page also
                    // supports a short tap. Both share one safe snapshot.
                    if (armLogConfirmAt(tp.x, tp.y))
                        rowHoldFired = true;
                }
            }
            break;
        }
        case AppState::RAWSCAN: {
            const bool done = s_rawScanCachedView ||
                              (s_rawScanIsBle ? engine.rawBleScanDone() :
                               (engine.rawWifiScanDone() || engine.rawWifiScanFailed()));
            // 2.8 and 3.2 use the same buffered renderer on both radios.
            drawTwoBand([&](TFT_eSPI& t, bool advance) {
                uiRawScanTick(t, now, engine, s_rawScanIsBle, done, s_confirmPending, confirmLabelOnScreen(),
                              engine.isWatched(s_confirmMac, s_rawScanIsBle),
                              engine.isHunted(s_confirmMac, s_rawScanIsBle),
                              IgnoreList::contains(s_confirmMac), advance);
                Theme::drawToast(t, now);
            });

            // The confirm panel is modal: while it's up, a tap only
            // ever means WATCH, HUNT, or CANCEL on it, nothing else on
            // this screen (BACK/SWITCH, another long-press, scrolling)
            // is reachable underneath it.
            if (s_confirmPending) {
                if (!s_confirmArmed) {
                    // Still the same touch that opened the panel --
                    // ignore it until it's released (see s_confirmArmed's
                    // comment) so it can't register as an instant tap.
                    if (!tp.valid) s_confirmArmed = true;
                } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                    RawScanConfirmTap ctap = uiRawScanHitConfirm(tp.x, tp.y, tft.width(), tft.height());
                    if (ctap == RawScanConfirmTap::WATCH) {
                        lastTouch = now;
                        s_confirmPending = false;
                        const DetectionEngine::WatchToggle r = s_rawScanIsBle
                            ? engine.toggleWatchBle(s_confirmMac, s_confirmLabel)
                            : engine.toggleWatchWifi(s_confirmMac, s_confirmLabel);
                        if (r == DetectionEngine::WatchToggle::ADDED)
                            Theme::showToast("ADDED TO WATCH", s_confirmLabel, Theme::CYAN);
                        else if (r == DetectionEngine::WatchToggle::REMOVED)
                            Theme::showToast("REMOVED FROM WATCH", s_confirmLabel, Theme::CYAN);
                        else
                            Theme::showToast("WATCH LIST FULL", "Maximum 8 targets", Theme::AMBER);
                    } else if (ctap == RawScanConfirmTap::IGNORE) {
                        lastTouch = now;
                        s_confirmPending = false;
                        // The raw scanner classifies nothing, so there is no
                        // type to record and none to name in the toast.
                        const bool wasOn = IgnoreList::contains(s_confirmMac);
                        if (wasOn) IgnoreList::remove(s_confirmMac);
                        else       IgnoreList::add(s_confirmMac, DetectionType::UNKNOWN);
                        Theme::showToast(wasOn ? "UN-IGNORED" : "IGNORED",
                                         nullptr, Theme::CYAN);
                    } else if (ctap == RawScanConfirmTap::HUNT) {
                        lastTouch = now;
                        s_confirmPending = false;
                        const DetectionEngine::HuntToggle r = s_rawScanIsBle
                            ? engine.toggleHuntBle(s_confirmMac, s_confirmLabel)
                            : engine.toggleHuntWifi(s_confirmMac, s_confirmLabel);
                        if (r == DetectionEngine::HuntToggle::ADDED)
                            Theme::showToast("ADDED TO HUNT", s_confirmLabel, Theme::AMBER);
                        else if (r == DetectionEngine::HuntToggle::REMOVED)
                            Theme::showToast("REMOVED FROM HUNT", s_confirmLabel, Theme::CYAN);
                        else
                            Theme::showToast("HUNT LIST FULL", "Maximum 8 targets", Theme::AMBER);
                    } else if (ctap == RawScanConfirmTap::CANCEL) {
                        lastTouch = now;
                        s_confirmPending = false;
                    }
                }
                break;
            }

            // BACK/SWITCH commit on release, not press, and only if the
            // touch never moved past the scroll threshold -- same
            // reasoning as LOG's identical fix: firing on press meant a
            // swipe starting on a button acted on it instantly, before
            // the drag could be recognized as a scroll. Independent of
            // (but coexists fine with) the row-hold gesture below --
            // whichever one actually has a target at the touch's start
            // position is the only one that ever fires anything.
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            if (touchJustDown) {
                gestureActive = true;
                gestureMoved  = false;
                gestureStartX = tp.x;
                gestureStartY = tp.y;
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved) {
                    RawScanTap tap = uiRawScanHitTest(gestureStartX, gestureStartY, tft.width(), tft.height());
                    if (tap == RawScanTap::BACK) {
                        lastTouch = now;
                        engine.stopRawScan();
                        enterClear();
                    } else if (tap == RawScanTap::SWITCH) {
                        lastTouch = now;
                        enterRawScan(!s_rawScanIsBle);
                    }
                }
                gestureActive = false;
            }
            // Long-press a result row (once the scan's actually done)
            // to bring up the watch-confirm panel above -- disambiguated
            // from the drag-to-scroll gesture below by requiring the
            // touch to stay roughly still past a hold threshold, same
            // pattern CLEAR uses for petting Squachy (HELD).
            static bool     rowHoldFired  = false;
            static uint32_t rowHoldStart  = 0;
            static int      rowHoldX = 0, rowHoldY = 0;
            constexpr uint32_t ROW_HOLD_MS      = 500;
            constexpr int32_t  ROW_MOVE_PX_SQ   = 12 * 12;
            if (touchJustDown) {
                rowHoldFired = false;
                rowHoldStart = now;
                rowHoldX = tp.x;
                rowHoldY = tp.y;
            }
            if (gestureActive && tp.valid && !rowHoldFired) {
                int32_t hdx = tp.x - rowHoldX, hdy = tp.y - rowHoldY;
                // Once a finger leaves the hold radius, returning to its
                // original position must not resurrect a row selection.
                if (gestureMoved || hdx * hdx + hdy * hdy > ROW_MOVE_PX_SQ)
                    rowHoldFired = gestureMoved = true;
                if (done && !rowHoldFired && (now - rowHoldStart) >= ROW_HOLD_MS) {
                    int row = uiRawScanRowAt(*canvas, tp.x, tp.y, tft.width(), tft.height());
                    uint8_t count = s_rawScanIsBle ? engine.rawBleCount() : engine.rawWifiCount();
                    if (row >= 0 && row < (int)count) {
                        rowHoldFired = true;
                        gestureActive = false;
                        bool haveTarget = false;
                        if (s_rawScanIsBle) {
                            const RawBleResult* r = engine.rawBleAt((uint8_t)row);
                            if (r) {
                                memcpy(s_confirmMac, r->mac, 6);
                                s_confirmLabelIsName = true; // BLE self-name / placeholder
                                strncpy(s_confirmLabel, r->name[0] ? r->name : "Unnamed device",
                                        sizeof(s_confirmLabel) - 1);
                                haveTarget = true;
                            }
                        } else {
                            const uint8_t* bssid = engine.rawWifiBssid((uint8_t)row);
                            if (bssid) {
                                memcpy(s_confirmMac, bssid, 6);
                                const char* ssid = engine.rawWifiSsid((uint8_t)row);
                                s_confirmLabelIsName = true; // Wi-Fi SSID / hidden placeholder
                                strncpy(s_confirmLabel, ssid[0] ? ssid : "(hidden)", sizeof(s_confirmLabel) - 1);
                                haveTarget = true;
                            }
                        }
                        if (haveTarget) {
                            s_confirmLabel[sizeof(s_confirmLabel) - 1] = 0;
#if SQW_SCAN_ALERT
                            // Open only a real classified log record matching this radio and MAC.
                            // Unknown scan rows retain the existing tracking menu.
                            for(uint8_t i=0;i<engine.logCount();++i){
                                const Detection* d=engine.logAt(i);
                                if(!d || d->type==DetectionType::UNKNOWN || (d->channel==0)!=s_rawScanIsBle || memcmp(d->mac,s_confirmMac,6))continue;
                                const Detection copy=*d;
                                engine.stopRawScan();
                                uiAlertSetRedacted(false);
                                s_alertScanBle=s_rawScanIsBle;
                                enterAlert(copy,false,true);
                                uiAlertSetFirst(false);uiAlertSetNight(false);
                                uiAlertSetLastFree(false);uiAlertSetSpam(false,0);
                                s_firstLine[0]=0;
                                break;
                            }
                            if(s_alertFromScan)break;
#endif
                            s_confirmPending = true;
                            s_confirmArmed   = false;
                        }
                    }
                }
            }
            // Swipe to scroll, same as LOG -- also marks gestureMoved
            // so the deferred BACK/SWITCH tap above cancels correctly
            // when this touch turns out to be a scroll.
            static int lastY = -1;
            if (touchJustDown) lastY = tp.y;
            if (tp.valid && lastY >= 0) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    uiRawScanScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
            } else if (!tp.valid) {
                lastY = -1;
            }
            break;
        }
        case AppState::SETTINGS: {
            if (frameBufferOk) {
                // Buffered path: animations and unchanged-row suppression
                // behave as normal.
                drawTwoBand([&](TFT_eSPI& t, bool advance) { uiSettingsTick(t, now, engine, false, advance); });
            } else {
                // When WiFi OTA leaves too little contiguous RAM to restore
                // the full-screen sprite, drawing every loop straight to
                // the LCD produces the rapid full-screen flicker. Keep the
                // menu usable without forcing a reboot: render a still
                // background only on entry, navigation, touch/scroll, and an
                // occasional refresh of dynamic counters/snooze durations.
                static uint32_t paintedScene = UINT32_MAX;
                static uint32_t paintedAt = 0;
                static SettingsPage paintedPage = SettingsPage::MAIN;
                static int prevX = -1, prevY = -1;
                static bool paintNext = false;
                const SettingsPage page = uiSettingsCurrentPage();
                const bool moved = tp.valid && prevX >= 0 &&
                                   (abs(tp.x - prevX) > 3 || abs(tp.y - prevY) > 3);
                const bool first = paintedScene != transitionStart || paintedPage != page;
                const bool input = touchJustDown || touchJustUp || paintNext;
                const bool slowRefresh = (uint32_t)(now - paintedAt) >= 30000UL;
                // Limit costly direct draws during a drag; taps and page
                // changes always refresh immediately.
                if (first || input || slowRefresh || (moved && (uint32_t)(now - paintedAt) >= 120UL)) {
                    uiSettingsTick(*canvas, now, engine, true);
                    paintedScene = transitionStart;
                    paintedPage = page;
                    paintedAt = now;
                }
                // Settings commits taps after this drawing step. Schedule
                // one more pass to show the new value on the next loop.
                paintNext = touchJustUp;
                prevX = tp.valid ? tp.x : -1;
                prevY = tp.valid ? tp.y : -1;
            }
            // Row taps commit on release, not on press, and only if
            // the touch never moved past the scroll threshold -- same
            // fix as LOG/raw-scan: firing on press meant a swipe that
            // started on a row acted on it instantly, before the drag
            // could be recognized as a scroll instead.
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            static int  lastY = -1;
            // A tap is short. A thumb that rests on a row for half a second
            // was reaching for the list to scroll it, not choosing the row --
            // people kept opening things they were only scrolling past -- so
            // a long touch that never moved is spent, not acted on. Buttons
            // that need a hold (nothing on this screen) are unaffected.
            static uint32_t gestureDownMs = 0;
            // While a confirm panel is up it owns the screen: it answers the
            // tap, and the list underneath neither scrolls nor acts. Handled
            // before the gesture machinery rather than inside it so a drag
            // that starts on the panel cannot scroll the list out from under
            // the question being asked.
            static int confirmDownX = 0, confirmDownY = 0;
            if (uiSettingsConfirmRow() != SettingsRow::NONE) {
                // Where the finger went DOWN, not where it came up: tp is not
                // reliable on the release edge, which is why the row hit test
                // below keeps its own start coordinates too.
                if (touchJustDown) { confirmDownX = tp.x; confirmDownY = tp.y; }
                if (touchJustUp) {
                    lastTouch = now;
                    const SettingsRow pending = uiSettingsConfirmRow();
                    const SettingsConfirmTap ct =
                        uiSettingsHitConfirm(confirmDownX, confirmDownY, tft.width(), tft.height());
                    if (ct == SettingsConfirmTap::CONFIRM) {
                        uiSettingsSetConfirm(SettingsRow::NONE);
                        if (pending == SettingsRow::CALIBRATE) {
                            runTouchCalibration();
                            enterSettings();
                        } else if (pending == SettingsRow::RESET_STATS) {
                            engine.resetLifetime();
                            Dex::reset();
                            Regulars::reset();
                        } else if (pending == SettingsRow::BORING_MODE) {
                            Settings::toggleBoringMode();
                        } else if (pending == SettingsRow::REPLAY_INTRO) {
                            Squachy::replayIntro();
                            enterClear();
                        }
                    } else if (ct == SettingsConfirmTap::CANCEL) {
                        uiSettingsSetConfirm(SettingsRow::NONE);
                    }
                }
                gestureActive = false;
                break;
            }
            if (touchJustDown) {
                gestureActive = true;
                gestureMoved  = false;
                gestureStartX = tp.x;
                gestureStartY = tp.y;
                lastY = tp.y;
                gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    uiSettingsScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved && now - gestureDownMs > TAP_MAX_MS) {
                    gestureActive = false;
                    break;
                }
                if (!gestureMoved) {
                    lastTouch = now;
                    // The pinned strip along the bottom: up a level from a
                    // sub-page, out of Settings from the main list. Reachable
                    // from anywhere in the list, which is the point of it.
                    // OK on the DESK MODE page: out, to the desk if that is
                    // where Settings was opened from (enterClear() honours
                    // that), otherwise the main screen.
                    if (uiSettingsTapPinnedOk(gestureStartX, gestureStartY, tft.width(), tft.height())) {
                        enterClear();
                        gestureActive = false;
                        break;
                    }
                    if (uiSettingsTapPinnedBack(*canvas, gestureStartX, gestureStartY,
                                                 tft.width(), tft.height())) {
                        if (uiSettingsCurrentPage() != SettingsPage::MAIN)
                            uiSettingsOpenPage(uiSettingsParentPage());
                        else
                            enterClear();
                        gestureActive = false;
                        break;
                    }
                    // Group headings are labels only. uiSettingsHitTest()
                    // returns NONE for them, so tapping a heading is inert.
                    SettingsRow row = uiSettingsHitTest(*canvas, gestureStartX, gestureStartY, tft.width(), tft.height());
                    // Switched off by a mode: say so, rather than doing nothing
                    // and reading as a broken row.
                    if (uiSettingsRowIsOff(row)) {
                        Theme::showToast("BORING MODE IS ON", nullptr, Theme::CYAN);
                        gestureActive = false;
                        break;
                    }
                    switch (row) {
                        case SettingsRow::SYSTEM:
                            uiSettingsOpenPage(SettingsPage::SYSTEM);
                            break;
                        case SettingsRow::FONTS:
                            uiSettingsOpenPage(SettingsPage::FONTS);
                            break;
                        case SettingsRow::FONT_MENUS:
                        case SettingsRow::FONT_TEXT:
                        case SettingsRow::FONT_BUTTONS:
                        case SettingsRow::FONT_BUBBLES:
                        case SettingsRow::FONT_PETS:
                        case SettingsRow::FONT_XP:
                            // Stage B: local preview and preferences only.
                            uiSettingsFontTap(*canvas, gestureStartX, gestureStartY,
                                              tft.width(), tft.height());
                            break;
                        // Tapping a tracking row stops it. This and the pill on
                        // CLEAR are the only two ways to end a watch short of a
                        // reboot; before either existed there were none.
                        case SettingsRow::WATCH_TARGET:
                            engine.clearWatches();
                            Theme::showToast("WATCH LIST CLEARED", nullptr, Theme::CYAN);
                            break;
                        case SettingsRow::HUNT_TARGET:
                            engine.clearHunts();
                            Theme::showToast("HUNT LIST CLEARED", nullptr, Theme::CYAN);
                            break;
                        case SettingsRow::THEME:      Settings::cyclePalette(); break;
                        case SettingsRow::BACKGROUND: Settings::cycleBackground(); break;
                        case SettingsRow::BACKGROUND_LOCK: Settings::toggleBackgroundLocked(); break;
                        case SettingsRow::UPDATE_CHECK:    Settings::toggleUpdateCheck();     break;
                        case SettingsRow::TIME_ZONE:
                            // The arrows both live inside the left-aligned label.
                            // Match their rendered positions, not the screen midpoint.
                            Settings::stepTimeZone(uiSettingsTimeZoneStepForTap(
                                tft, gestureStartX, tft.width(), tft.height()));
                            Settings::markTimeZoneChosen();
                            break;
                        case SettingsRow::INVERT:
                            Settings::toggleInvert();
                            // XOR against the panel's own baseline, not an
                            // absolute call -- see PANEL_NEEDS_INVERSION.
                            tft.invertDisplay(PANEL_NEEDS_INVERSION != Settings::inverted());
                            break;
                        case SettingsRow::RGB_SWAP:
                            Settings::toggleRgbSwap();
                            applyColorOrder();
                            break;
                        case SettingsRow::ROTATION_LOCK: Settings::toggleRotationLock(); break;
                        case SettingsRow::BRIGHTNESS:
                            Settings::adjustBrightness(
                                uiSettingsBrightnessDeltaForTap(tft, gestureStartX,
                                                                tft.width(), tft.height()));
                            applyBrightness();
                            break;
                        case SettingsRow::CONFIDENCE: Settings::cycleMinConfidence(); break;
                        case SettingsRow::AUTO_QUIET:  Settings::cycleAutoQuiet(); break;
                        case SettingsRow::ALERT_RULES: enterAlertRules(); break;
                        case SettingsRow::DETECTION_FILTER: enterDetFilter(); break;
                        case SettingsRow::POWER_SAVER: enterPower(); break;
                        case SettingsRow::SHOW_WIFI_ICON: Settings::toggleWifiIcon(); break;
                        case SettingsRow::SHOW_SD_ICON: Settings::toggleSdIcon(); break;
                        case SettingsRow::SHOW_GPS_ICON: Settings::toggleGpsIcon(); break;
                        case SettingsRow::PRIVACY:
                            Settings::togglePrivacyMode();
                            Theme::showToast(Settings::privacyMode() ? "PRIVACY MODE ON" : "PRIVACY MODE OFF",
                                             Settings::privacyMode() ? "Addresses and names are hidden" : nullptr, Theme::CYAN);
                            break;
#if defined(TWATCH_S3)
                        case SettingsRow::WATCH_RADIO: Settings::cycleRadioDuty(); break;
                        case SettingsRow::WATCH_LISTEN: Settings::cycleBleListen(); break;
                        case SettingsRow::WATCH_IDLE_CPU: Settings::cycleIdleCpu(); applyCpuClock(); break;
                        case SettingsRow::WATCH_BATTERY: break;   // a reading, not a switch
                        case SettingsRow::WATCH_RADIO_RESET: twatchRadioResetTap(); break;
                        case SettingsRow::WATCH_STEADY:
                            Settings::toggleSteadyPower();
                            twatchApplySteady();
                            twatchBatterySample(BlackBox::BATT_WHY_TIMER);   // a line in the log at the switch
                            break;
                        case SettingsRow::WATCH_TEMP: break;   // a reading, not a switch
                        case SettingsRow::WATCH_XTAL: twatchXtalStart(); break;
                        case SettingsRow::WATCH_SETTINGS:
                            uiSettingsOpenPage(SettingsPage::WATCH);
                            break;
                        case SettingsRow::WATCH_BUZZ:
                            Settings::cycleBuzz();
                            // Every enabled level demonstrates itself. OFF is
                            // deliberately silent so the UI never says one
                            // thing while the motor suggests another.
                            if (Settings::buzz()) {
                                drvWrite(0x01, 0x00);
                                twatchHapticApply();
                                twatchBuzz(Buzz::SAMPLE);
                            }
                            Serial.printf("[buzz] %s\n", Settings::buzzModeName());
                            break;
#endif
                        case SettingsRow::STATUS_LIGHT: enterLight(); break;
                        case SettingsRow::SECURITY:    enterSecurity(); break;
                        case SettingsRow::IGNORED_DEVICES:  enterIgnoreList(); break;
                        case SettingsRow::SNOOZE_MANAGER:
                            uiSettingsOpenPage(SettingsPage::SNOOZES);
                            break;
                        case SettingsRow::SNOOZE_ENTRY: {
                            // The Settings renderer and hit-test share row geometry
                            // and scroll position. Use a copied MAC because removal
                            // compacts the list before the next frame.
                            const int index = uiSettingsSnoozeIndexAt(tft, gestureStartX,
                                gestureStartY, tft.width(), tft.height());
                            uint8_t mac[6]; uint32_t remaining = 0; bool always = false;
                            if (index >= 0 && IgnoreList::snoozeInfo((uint8_t)index, mac, remaining, always)) {
                                if (IgnoreList::unsnooze(mac))
                                    Theme::showToast("UNSNOOZED", "Alerts restored for this device", Theme::CYAN);
                                else
                                    Theme::showToast("UNSNOOZE FAILED", "Could not save change", Theme::RED);
                            }
                            break;
                        }
                        case SettingsRow::SNOOZE_EMPTY: break;
#if SQUACH_MESH
                        case SettingsRow::SQUACHMESH:
                            // Asked once. After that the row opens the menu
                            // directly -- re-consenting on every visit trains
                            // people to dismiss the thing without reading it,
                            // which is worse than not asking.
                            if (Settings::meshConsent()) enterMeshMenu();
                            else                        enterMeshWarn();
                            break;
#endif
                        // These ask first -- see the confirm panel over in
                        // ui_settings. A row earns one when tapping it a
                        // second time does not put things back: calibration
                        // overwrites the calibration you are using, reset
                        // zeroes a count that most of the outfits are gated
                        // on, and the intro takes the screen over.
                        case SettingsRow::CALIBRATE:
                        case SettingsRow::RESET_STATS:
                        case SettingsRow::REPLAY_INTRO:
                            uiSettingsSetConfirm(row);
                            break;
                        case SettingsRow::BORING_MODE:
                            // Asked on the way IN only. Boring mode hides
                            // every Squachy row, which is exactly what makes
                            // it hard to undo by accident -- but turning it
                            // back off restores all of them, so a panel there
                            // would just be friction on the fix for the thing
                            // the panel exists to warn about.
                            if (Settings::boringMode()) Settings::toggleBoringMode();
                            else                        uiSettingsSetConfirm(row);
                            break;
#if defined(FREENOVE35_N)
                        case SettingsRow::SEASONAL:
                            December::setForce(0);
                            Settings::setSeasonal(!Settings::seasonal());break;
#endif
                        case SettingsRow::CHECK_COLORS: enterColorCheck(true); break;
                        case SettingsRow::DIAGNOSTICS:  enterDiagnostics(); break;
                        case SettingsRow::SYSTEM_PROPERTIES: enterSysProps(true); break;
                        case SettingsRow::WIFI_NETWORKS: enterWifiNets(); break;
                        case SettingsRow::SD_FILES: enterSdFiles(); break;
                        case SettingsRow::DESK_MODE:    uiSettingsOpenPage(SettingsPage::DESK); break;
                        case SettingsRow::DESK_OPEN:
                            // Settings' BACK from the desk comes back to it;
                            // having just been sent there, that is not a
                            // detour anybody wants on the way out.
                            s_backToDesk = false;
                            enterDesk();
                            break;
                        case SettingsRow::DESK_BACKGROUND:
                            if (gestureStartX < tft.width() / 2) Settings::cyclePrevDeskBackground();
                            else                                 Settings::cycleDeskBackground();
                            break;
                        case SettingsRow::CLOCK_FONT:     Settings::cycleClockFont();     break;
                        case SettingsRow::CLOCK_SIZE:     Settings::cycleClockSize();     break;
                        case SettingsRow::CLOCK_BACKDROP: Settings::cycleClockBackdrop(); break;
                        case SettingsRow::CLOCK_FORMAT: Settings::toggleClock24Hour(); break;
#if SQUACH_MESH
                        case SettingsRow::DESK_SQUAD:   Settings::toggleDeskSquad();     break;
                        case SettingsRow::DESK_CROWD:   Settings::cycleDeskCrowd();      break;
                        case SettingsRow::DESK_VISIT:   Settings::toggleDeskFullVisit(); break;
#endif
                        case SettingsRow::UPDATE_FIRMWARE: enterUpdate(); break;
                        case SettingsRow::SHOW_OFF:
                            Squachy::startShowOff();
                            enterClear();
                            break;
                        case SettingsRow::SHADES_COLOR: Squachy::cycleShadesColor(); break;
                        case SettingsRow::SQUACHY_SIZE: Settings::cycleSquachySize(); break;
                        case SettingsRow::OUTFIT:
                        case SettingsRow::PET:
                            if (Squachy::jailed()) {
                                const uint32_t secs = (Squachy::jailLeftMs() + 999u) / 1000u;
                                char msg[28];
                                snprintf(msg, sizeof(msg), "%lu:%02lu left. Behave.", (unsigned long)(secs / 60u), (unsigned long)(secs % 60u));
                                Theme::showToast("SERVING TIME", msg, Theme::AMBER, 2500);
                            } else if (row == SettingsRow::OUTFIT) enterOutfit();
                            else Squachy::cyclePet();
                            break;
                        case SettingsRow::BANTER:       Settings::cycleBanter(); break;
                        case SettingsRow::VIEW_DIARY:   enterDiary(); break;
                        case SettingsRow::BINGO:        enterBingo(); break;
                        case SettingsRow::DEX:          enterDex(); break;
                        case SettingsRow::APPEARANCE:  uiSettingsOpenAppearance(true); break;
                        case SettingsRow::AURA:        Settings::toggleAura(); break;
                        // From a sub-page, back to the main list; from the
                        // main list, out.
                        case SettingsRow::BACK:
                            if (uiSettingsCurrentPage() != SettingsPage::MAIN) uiSettingsOpenPage(uiSettingsParentPage());
                            else                                               enterClear();
                            break;
                        default: break;
                    }
                }
                gestureActive = false;
            }
            break;
        }
#if SQUACH_MESH
        case AppState::MESH_PHRASE: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiMeshPhraseTick(t, now, engine, advance); });
            if (touchJustDown) uiMeshPhraseTouch(tp.x, tp.y);
            if (uiMeshPhraseDone()) enterMeshMenu();
            break;
        }
        case AppState::MESH_COMPOSE: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiMeshComposeTick(t, now, engine, advance); });
            // Sent or not, back to the main screen -- that is where the
            // bubble's dots show it going out.
            if (touchJustDown) {
                const ComposeHit hit = uiMeshComposeTouch(tp.x, tp.y, now);
                // TYPE -- or EDIT on a typed message -- opens the keyboard,
                // carrying whatever is typed so far.
                if (hit == ComposeHit::TYPE) { enterPhoneMessage(uiMeshComposeTyped()); break; }
                // "?" replays the tutorial, which runs on the main screen.
                if (hit == ComposeHit::HELP) MeshTutor::start();
                if (hit != ComposeHit::NONE) enterClear();
            }
            break;
        }
        case AppState::MESH_WARN: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiMeshWarnTick(t, now, engine, advance); });
            if (touchJustDown) {
                switch (uiMeshWarnHitTest(*canvas, tp.x, tp.y)) {
                    case MeshWarnHit::YES:
                        Settings::setMeshConsent(true);
                        enterMeshMenu();
                        break;
                    // Nothing is stored on NO. Declining is not a decision
                    // worth remembering -- it just means not now.
                    case MeshWarnHit::NO: enterSettings(); break;
                    default: break;
                }
            }
            break;
        }
        case AppState::MESH_MENU: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiMeshMenuTick(t, now, engine, advance); });
            if (touchJustDown && Theme::pinnedBackHit(tp.x, tp.y, canvas->width(), canvas->height())) {
                lastTouch = now;
                enterSettings();
                break;
            }
            if (touchJustDown) {
                switch (uiMeshMenuHitTest(*canvas, tp.x, tp.y,
                                          canvas->width(), canvas->height())) {
                    case MeshMenuRow::DETECT:   Settings::cycleMeshDetect();   break;
                    case MeshMenuRow::TRANSMIT: Settings::cycleMeshTransmit(); break;
                    case MeshMenuRow::MESSAGES:
                        Settings::toggleMessages();
                        // The first time they go on, the tutorial runs. It is
                        // marked seen as it STARTS, so skipping it counts; the
                        // "?" on the message screen replays it. Not in boring
                        // mode, which has no Squachy to visit.
                        if (Settings::messagesOn() && !Settings::meshTutorSeen() &&
                            !Settings::boringMode()) {
                            Settings::setMeshTutorSeen();
                            MeshTutor::start();
                            enterClear();
                        }
                        break;
                    case MeshMenuRow::CROWD:    Settings::cycleMeshCrowd();    break;
                    case MeshMenuRow::SQUAD:    enterSquad(true);              break;
                    case MeshMenuRow::PHRASE:   enterMeshPhrase();             break;
                    case MeshMenuRow::NAME:     enterPhone();                  break;
                    case MeshMenuRow::BACK:     enterSettings();               break;
                    default: break;
                }
            }
            break;
        }
        case AppState::UPDATE: {
            // An update in progress owns the screen. Dimming, auto-lock and
            // the idle frame cap all run off lastTouch, so holding it at now
            // keeps all three away until it is over.
            if (OtaBle::state() != OtaBle::State::OFF || OtaWifi::state() != OtaWifi::State::OFF ||
                OtaCore::restartPending()) lastTouch = now;
            {
                // Without the frame buffer every draw lands on the panel as it
                // happens, so a full redraw each frame would flicker. Redraw
                // only when something on the screen would actually change.
                // A full repaint only when the screen changes to something
                // else; while a download runs, just the bar and its numbers,
                // painted over what is already there, four times a second.
                //
                // frameBufferOk was standing in for "the drawing is buffered",
                // and on the 3.5" those are not the same thing: the buffer
                // exists but every screen except the main one drew straight at
                // the panel, so this screen took the full-repaint branch and
                // repainted the glass itself, whole, every frame. That is the
                // flicker and the diagonal tear -- the panel was scanning out
                // rows while they were still being drawn. Through the bands it
                // is buffered like everything else, and a screen that is not
                // changing sends no rows at all.
                if (frameBufferOk) {
                    drawTwoBand([&](TFT_eSPI& t, bool) { uiUpdateTick(t, now); });
                } else {
                    static uint32_t lastKey = 0xFFFFFFFFUL, lastLive = 0;
                    const uint32_t key = ((uint32_t)OtaWifi::state() << 24) | ((uint32_t)OtaBle::state() << 20) |
                                         ((uint32_t)OtaWifi::netCount() << 1) |
                                         (OtaWifi::canTryAgain() ? 2u : 0u) | (OtaCore::restartPending() ? 1u : 0u);
                    if (key != lastKey) {
                        uiUpdateTick(*canvas, now, true);
                        lastKey  = key;
                        lastLive = now;
                    } else if (now - lastLive >= 250) {
                        uiUpdateTick(*canvas, now, false);
                        lastLive = now;
                    }
                }
            }
#if SQUACH_MESH
            autoUpdateTick(now);
#endif
            // touchJustDown, not the debounce timer: lastTouch is pinned above.
            if (touchJustDown) {
                int netIndex = -1;
                switch (uiUpdateHitTest(*canvas, tp.x, tp.y, &netIndex)) {
                    case UpdateHit::WIFI_START:
                        engine.startUpdateRadio();
                        lendFrameToDownload();
                        if (!OtaWifi::begin()) {
                            restoreFrameBuffer();
                            engine.stopUpdateRadio();
                            Theme::showToast("CAN'T START UPDATE", updateRefusedWhy(), Theme::AMBER);
                        }
                        break;
                    case UpdateHit::NETWORK: {
                        const OtaWifi::Net* n = OtaWifi::net((uint8_t)netIndex);
                        if (!n) break;
                        const int8_t k = OtaWifi::savedIndexOf(n->ssid);
                        if (k >= 0) {
                            OtaWifi::connectSavedAt((uint8_t)k);
                        } else if (n->open) {
                            OtaWifi::connect(n->ssid, "", true);
                        } else {
                            enterWifiPass(n->ssid);
                        }
                        break;
                    }
                    case UpdateHit::RESCAN:    OtaWifi::rescan();   break;
                    case UpdateHit::INSTALL:   lendFrameToDownload(); OtaWifi::install(); break;
                    case UpdateHit::TRY_AGAIN: OtaWifi::tryAgain(); break;
                    case UpdateHit::BT_START:
                        // The radio first: NimBLE will not register the update
                        // service while a scan is still running.
                        engine.startUpdateRadio();
                        if (!OtaBle::begin()) {
                            engine.stopUpdateRadio();
                            Theme::showToast("CAN'T START UPDATE", "Leave and try again", Theme::AMBER);
                        }
                        break;
                    case UpdateHit::SWITCH:        uiUpdateAskSwitch(true);  break;
                    case UpdateHit::SWITCH_CANCEL: uiUpdateAskSwitch(false); break;
                    case UpdateHit::SWITCH_CONFIRM:
                        uiUpdateAskSwitch(false);
                        if (OtaCore::switchToOther() != OtaCore::Fail::NONE)
                            Theme::showToast("CAN'T SWITCH", "That version won't start", Theme::AMBER);
                        break;
                    case UpdateHit::CANCEL:
                    case UpdateHit::OK:
                        if (OtaWifi::state() != OtaWifi::State::OFF) {
                            // end() answers false now: nothing was handed
                            // back, so detection just starts again. It kept
                            // the true-means-restart answer from when an
                            // update cost the board its Bluetooth.
                            if (!OtaWifi::end()) engine.stopUpdateRadio();
                        } else {
                            OtaBle::end();
                            engine.stopUpdateRadio();
                        }
                        uiUpdateInit(*canvas);
                        break;
                    case UpdateHit::BACK:
                        enterSettings();
                        uiSettingsOpenPage(SettingsPage::SYSTEM);
                        break;
#if SQUACH_MESH
                    case UpdateHit::SQUAD_START: enterSquadUpdate(); break;
#endif
                    default: break;
                }
            }
            break;
        }
        case AppState::WIFI_PASS: {
            // Still inside update mode, with detection paused: the same pin on
            // lastTouch keeps auto-lock from taking the screen mid-password.
            lastTouch = now;
            // The board redraws only what changed, so it is the same with the
            // frame buffer and without it (given up for a download).
#if defined(CYD)
            if (WifiScreenPolicy::keyboardDirectPanel(frameBufferOk, s_recoveryBands)) {
                // A 3.2-inch board may be unbuffered, or may have recovered
                // only a partial-height sprite after WiFi USE. In either
                // case draw once on the full-size panel, with atomic
                // key patches and no repeated whole-keyboard redraws.
                uiWifiPassTick(tft, now, true);
            } else
#endif
                drawTwoBand([&](TFT_eSPI& t, bool) { uiWifiPassTick(t, now); });
            if (touchJustDown)    uiWifiPassTouch(tp.x, tp.y, now, WifiPassTouch::DOWN);
            else if (tp.valid)    uiWifiPassTouch(tp.x, tp.y, now, WifiPassTouch::MOVE);
            else if (touchJustUp) uiWifiPassTouch(tp.x, tp.y, now, WifiPassTouch::UP);
            const WifiPassResult r = uiWifiPassResult();
            if (r == WifiPassResult::OK && s_passForNets) {
                s_passForNets = false;
                const bool ok = OtaWifi::saveNetwork(uiWifiPassSsid(), uiWifiPassText());
                uiWifiPassClear();
                Theme::showToast(ok ? "SAVED" : "LIST FULL", ok ? "Checked at the next boot" : "Remove one first",
                                 ok ? Theme::CYAN : Theme::AMBER);
                enterWifiNets();
            } else if (r == WifiPassResult::BACK && s_passForNets) {
                s_passForNets = false;
                uiWifiPassClear();
                enterWifiNets();
            } else if (r == WifiPassResult::OK) {
                OtaWifi::connect(uiWifiPassSsid(), uiWifiPassText(), true);
                uiWifiPassClear();
                enterUpdate();
            } else if (r == WifiPassResult::BACK) {
                uiWifiPassClear();
                enterUpdate();
            }
            break;
        }
        case AppState::WIFI_NETS: {
            const OtaWifi::SavedTest test = OtaWifi::savedTestState();
            if (test == OtaWifi::SavedTest::CONNECTING) lastTouch = now;
            else if (test != OtaWifi::SavedTest::IDLE) {
                OtaWifi::clearSavedTest();
                engine.stopUpdateRadio();
#if defined(CYD)
                // Recovery can choose smaller bands if the WiFi heap is
                // fragmented. Never hold the large framebuffer during USE.
                restoreFrameBuffer();
#endif
                switch (test) {
                    case OtaWifi::SavedTest::JOINED:       Theme::showToast("WIFI CONNECTED", "Verified; scanning resumed", Theme::GREEN); break;
                    case OtaWifi::SavedTest::BAD_PASSWORD: Theme::showToast("AUTH FAILED", "Check saved password", Theme::AMBER); break;
                    case OtaWifi::SavedTest::NOT_FOUND:    Theme::showToast("NETWORK NOT FOUND", nullptr, Theme::AMBER); break;
                    default:                               Theme::showToast("CONNECTION FAILED", "Try again or move closer", Theme::AMBER); break;
                }
            }
#if defined(CYD)
            // When a classic CYD has lent its framebuffer (or recovered
            // only a small sprite band), don't clear/repaint the full LCD
            // for every finger down/up. The incremental painter updates only
            // the rows, buttons and toast region whose content changed.
            if (WifiScreenPolicy::networksDirectPanel(frameBufferOk, s_recoveryBands))
                uiWifiNetsTickDirect(tft, now);
            else
#endif
                drawTwoBand([&](TFT_eSPI& t, bool) { uiWifiNetsTick(t, now); });
            if (test == OtaWifi::SavedTest::CONNECTING) break;
            if (touchJustDown) {
                int row = -1;
                switch (uiWifiNetsHit(*canvas, tp.x, tp.y, &row)) {
                    case WifiNetsHit::ROW: uiWifiNetsSelect(row); break;
                    case WifiNetsHit::USE: {
                        const int s = uiWifiNetsSelected();
                        if (s >= 0 && s < OtaWifi::savedCount()) {
                            if (Security::locked()) {
                                Theme::showToast("UNLOCK FIRST", nullptr, Theme::AMBER);
                            } else {
                                OtaWifi::useSaved((uint8_t)s);
                                engine.startUpdateRadio();
#if defined(CYD)
                                // Free the 77KB framebuffer before allocating
                                // the 6144-byte saved-network WiFi task.
                                // Boot WiFi succeeds before UI/frame allocation.
                                // USE previously tried to create a 6KB task
                                // with the 77KB sprite still resident; failure
                                // was mislabeled WIFI BUSY. Match OTA's proven
                                // framebuffer loan on this board only.
                                lendFrameToDownload(true);
#endif
                                if (OtaWifi::testSavedAt((uint8_t)s))
                                    Theme::showToast("CONNECTING", "Testing saved WiFi only", Theme::CYAN);
                                else {
                                    engine.stopUpdateRadio();
#if defined(CYD)
                                    restoreFrameBuffer();
#endif
                                    Theme::showToast("WIFI CAN'T START", OtaWifi::savedTestStartIssue(), Theme::AMBER);
                                }
                            }
                        }
                        break;
                    }
                    case WifiNetsHit::REMOVE: {
                        const int s = uiWifiNetsSelected();
                        if (s >= 0 && s < OtaWifi::savedCount()) {
                            OtaWifi::removeSaved((uint8_t)s);
                            uiWifiNetsSelect(OtaWifi::savedCount() ? (int)OtaWifi::savedUse() : -1);
                            Theme::showToast("REMOVED", nullptr, Theme::CYAN);
                        }
                        break;
                    }
                    case WifiNetsHit::ADD:
                        if (OtaWifi::savedCount() >= OtaWifi::SAVED_MAX)
                            Theme::showToast("LIST FULL", "Remove one first", Theme::AMBER);
                        else
                            enterWifiAdd();
                        break;
                    case WifiNetsHit::BACK: enterSettings(); break;
                    default: break;
                }
            }
            break;
        }
        case AppState::WIFI_ADD: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiWifiAddTick(t, now, engine); });
            if (touchJustDown) {
                int row = -1;
                switch (uiWifiAddHit(*canvas, tp.x, tp.y, engine, &row)) {
                    case WifiAddHit::ROW: {
                        char ssid[33];
                        snprintf(ssid, sizeof ssid, "%s", engine.rawWifiSsid((uint8_t)row));
                        const bool open = engine.rawWifiOpen((uint8_t)row);
                        engine.stopRawScan();
                        if (!ssid[0]) {
                            Theme::showToast("HIDDEN NETWORK", "No name to save", Theme::AMBER);
                            enterWifiNets();
                        } else if (open) {
                            const bool ok = OtaWifi::saveNetwork(ssid, "");
                            Theme::showToast(ok ? "SAVED" : "LIST FULL", ok ? "Open network" : "Remove one first",
                                             ok ? Theme::CYAN : Theme::AMBER);
                            enterWifiNets();
                        } else {
                            s_passForNets = true;
                            enterWifiPass(ssid);
                        }
                        break;
                    }
                    case WifiAddHit::PREV:   uiWifiAddPage(-1); break;
                    case WifiAddHit::NEXT:   uiWifiAddPage(+1); break;
                    case WifiAddHit::RESCAN:
                        engine.stopRawScan();
                        engine.startRawWifiScan();
                        uiWifiAddInit(*canvas);
                        break;
                    case WifiAddHit::BACK:   engine.stopRawScan(); enterWifiNets(); break;
                    default: break;
                }
            }
            break;
        }
        case AppState::NUDGE: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiNudgeTick(t, now, engine); });
            lastTouch = now;     // no dimming, no auto-lock, mid-count
            NudgeHit hit = NudgeHit::NONE;
            if (touchJustDown) hit = uiNudgeHit(*canvas, tp.x, tp.y);
            if (hit == NudgeHit::SKIP) { Serial.println("[nudge] skipped"); enterClear(); break; }
            if (hit == NudgeHit::NOW || uiNudgeSecondsLeft(now) <= 0) startNudgedUpdate();
            break;
        }
        case AppState::SQUAD_UPDATE: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiSquadUpdateTick(t, now, engine); });
            if (touchJustDown) {
                switch (uiSquadUpdateHit(*canvas, tp.x, tp.y)) {
                    case SquadUpdateHit::SHARE: uiSquadUpdateToggleShare(); break;
                    case SquadUpdateHit::SEND: {
                        uint8_t ver[3] = { 0, 0, 0 };
                        MeshMsg::parseVersion(OtaCore::runningVersion(), ver);
                        char ssid[33] = "", pass[65] = "";
                        const int8_t share = uiSquadUpdateShareIndex();
                        if (uiSquadUpdateShareWifi() && share >= 0) {
                            snprintf(ssid, sizeof ssid, "%s", OtaWifi::savedSsidAt((uint8_t)share));
                            OtaWifi::savedPassAt((uint8_t)share, pass, sizeof pass);
                        }
                        const MeshTalk::Send r = MeshTalk::sendNudge(ver, ssid[0] ? ssid : nullptr, pass, now);
                        memset(pass, 0, sizeof pass);
                        uiSquadUpdateSent(r == MeshTalk::Send::OK, now);
                        if (r == MeshTalk::Send::NOT_READY)    Theme::showToast("CAN'T SEND", "Messages need a phrase first", Theme::AMBER);
                        else if (r == MeshTalk::Send::TRANSMIT_OFF) Theme::showToast("CAN'T SEND", "Turn TRANSMIT on in SquachMesh", Theme::AMBER);
                        else if (r != MeshTalk::Send::OK)      Theme::showToast("CAN'T SEND", "WiFi password too long to share", Theme::AMBER);
                        break;
                    }
                    case SquadUpdateHit::BACK: engine.stopRawScan(); enterUpdate(); break;
                    default: break;
                }
            }
            break;
        }
        case AppState::INVITE: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiInviteTick(t, now, engine); });
            lastTouch = now;
            // A confirmed finish -- YOU'RE IN on one board, ADDED on the
            // other -- shows for a few seconds and then gets out of the
            // way, the same on both sides. Anything unconfirmed or failed
            // waits to be read.
            {
                const MeshTalk::InviteState st = MeshTalk::inviteState();
                const bool happy = st == MeshTalk::InviteState::JOINED ||
                                   (st == MeshTalk::InviteState::DONE && MeshTalk::inviteConfirmed());
                if (happy && now - MeshTalk::inviteSince() > 4000) {
                    MeshTalk::inviteCancel();
                    enterClear();
                    break;
                }
            }
            if (touchJustDown) {
                switch (uiInviteHit(*canvas, tp.x, tp.y)) {
                    case InviteHit::ACCEPT: {
                        const MeshTalk::Send r = MeshTalk::inviteAccept(now);
                        if (r == MeshTalk::Send::TRANSMIT_OFF) {
                            Theme::showToast("CAN'T ANSWER", "Turn TRANSMIT on in SquachMesh", Theme::AMBER);
                            MeshTalk::inviteCancel();
                            enterClear();
                        }
                        break;
                    }
                    case InviteHit::DECLINE: MeshTalk::inviteDecline(); enterClear(); break;
                    case InviteHit::MATCH:   MeshTalk::inviteConfirm(now); break;
                    case InviteHit::NOMATCH: MeshTalk::inviteCancel(); Theme::showToast("INVITE STOPPED", "The digits did not match", Theme::AMBER); enterClear(); break;
                    case InviteHit::CANCEL:  MeshTalk::inviteCancel(); enterClear(); break;
                    case InviteHit::SHOW:    break;     // the screen shows the phrase itself
                    case InviteHit::BACK:
                        // Leaving a finished or failed invite clears it; leaving
                        // SENDING lets the phrase finish its time on the air.
                        if (MeshTalk::inviteState() != MeshTalk::InviteState::SENDING) MeshTalk::inviteCancel();
                        enterClear();
                        break;
                    default: break;
                }
            }
            break;
        }
        case AppState::SQUAD: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiSquadTick(t, now, engine, advance); });
            // Same lost-tap bug fixed in SD_FILES (R14): the physical DOWN
            // edge happens once. If the unrelated global 200 ms cooldown
            // rejects it, holding the button cannot ever register ADD.
            // Process every fresh DOWN exactly once, without changing any
            // other menu or allowing held touches to repeat.
            if (touchJustDown && tp.valid) {
                lastTouch = now;
                switch (uiSquadTouch(tp.x, tp.y, now)) {
                    case SquadHit::BACK:    if (uiSquadRosterMode()) enterMeshMenu(); else enterClear(); break;
                    // Back to the main screen to watch the swap happen.
                    case SquadHit::INVITED: enterClear(); break;
                    case SquadHit::REPLY:   enterMeshCompose(); break;
                    case SquadHit::SEND:    enterMeshCompose(); break;
                    // A fox hunt: their board is the target, the HUNT gauge the
                    // receiver. Already hunting them: just go to the gauge.
                    case SquadHit::HUNT: {
                        const uint8_t* mac = uiSquadSelectedMac();
                        if (!mac) break;
                        if (engine.huntBle(mac, uiSquadSelectedName())) enterHunt();
                        else Theme::showToast("HUNT LIST FULL", "Maximum 8 targets", Theme::AMBER);
                        break;
                    }
                    case SquadHit::ADD: {
                        const uint8_t* mac = uiSquadSelectedMac();
                        if (!mac) break;
                        // A tap reached ADD even if an invite cannot start.
                        // Never log or generate the private squad phrase here.
                        Serial.printf("[mesh-ui] ADD tapped: phrase=%u crypto=%u tx=%u\n",
                                      (unsigned)MeshTalk::havePhrase(),
                                      (unsigned)MeshTalk::selfTestOk(),
                                      (unsigned)Settings::meshTransmit());
                        if (!MeshTalk::selfTestOk()) {
                            Theme::showToast("CRYPTO TEST FAILED", "Cannot share a squad phrase", Theme::AMBER);
                            break;
                        }
                        if (!MeshTalk::havePhrase()) {
                            // ERASE ALL clears the saved squad phrase. The old
                            // ADD only showed a transient toast even though
                            // invitation cannot start without a phrase.
                            // Open its existing setup instead of silently
                            // failing, without changing or leaking any key.
                            enterMeshPhrase();
                            break;
                        }
                        if (!Settings::meshDetect()) {
                            Theme::showToast("DETECT IS OFF", "Enable DETECT on both boards", Theme::AMBER, 4500);
                            break;
                        }
                        if (!Settings::messagesOn()) {
                            // Public invite frames are deliberately discarded
                            // by Mesh::onManufacturerData() while MESSAGES is
                            // disabled. A phrase and TRANSMIT alone cannot
                            // complete the two-way handshake.
                            Theme::showToast("MESSAGES OFF", "Enable MESSAGES on both boards", Theme::AMBER, 4500);
                            break;
                        }
                        if (!Settings::meshTransmit()) {
                            // Never silently enable an explicitly gated radio
                            // setting. Explain what needs user consent.
                            Theme::showToast("TRANSMIT OFF", "Enable TRANSMIT to invite", Theme::AMBER, 4500);
                            break;
                        }
                        const MeshTalk::Send r = MeshTalk::inviteStart(mac, uiSquadSelectedName(), now);
                        if (r == MeshTalk::Send::OK)            enterInvite();
                        else if (r == MeshTalk::Send::NOT_READY) {
                            if (!MeshTalk::selfTestOk())
                                Theme::showToast("CRYPTO TEST FAILED", "Cannot share a squad phrase", Theme::AMBER);
                            else
                                Theme::showToast("NO PHRASE TO SHARE", "Set one under SQUACHMESH first", Theme::AMBER);
                        }
                        else if (r == MeshTalk::Send::TRANSMIT_OFF) Theme::showToast("CAN'T SEND", "Turn TRANSMIT on in SquachMesh", Theme::AMBER);
                        else                                     Theme::showToast("CAN'T START", "Try again in a moment", Theme::AMBER);
                        break;
                    }
                    default: break;
                }
            }
            break;
        }
        case AppState::PHONE: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiPhoneTick(t, now, engine, advance); });
            // All three edges of a touch, not just the press. The payphone
            // keypad still acts on the press and ignores the rest; the
            // QWERTY board previews on the press, follows the finger, and
            // types on the release -- see ui_phone.h. Both come through here
            // because the choice between them is a setting the screen reads,
            // not a different screen.
            //
            // The wake-tap swallow near the top of loop() clears tp.valid and
            // both edges for the whole gesture, so a touch that only woke the
            // display reaches none of these.
            if (touchJustDown)    uiPhoneTouch(tp.x, tp.y, now, PhoneTouch::DOWN);
            else if (tp.valid)    uiPhoneTouch(tp.x, tp.y, now, PhoneTouch::MOVE);
            else if (touchJustUp) uiPhoneTouch(tp.x, tp.y, now, PhoneTouch::UP);
            // Back to where it was opened from, not to Settings.
            if (uiPhoneDone()) {
                // A message goes back to the message screen to be read over
                // before it is sent; a name goes back to the menu it came from.
                if (uiPhoneMessageMode()) {
                    const char* m = uiPhoneMessage();
                    enterMeshCompose();
                    if (m && m[0]) uiMeshComposeSetTyped(m);
                } else {
                    enterMeshMenu();
                }
            }
            break;
        }
#endif
        case AppState::IGNORE_LIST: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiIgnoreListTick(t, now); });
            // Same drag-to-scroll / act-on-release gesture the detection
            // filter uses: committing on press would make a swipe that
            // starts on a policy button fire it before the drag is
            // recognised as a scroll.
            static bool ilActive = false, ilMoved = false;
            static int  ilStartX = 0, ilStartY = 0, ilLastY = -1;
            if (touchJustDown) {
                ilActive = true; ilMoved = false;
                ilStartX = tp.x; ilStartY = tp.y; ilLastY = tp.y;
            }
            if (tp.valid && ilActive) {
                int dy = tp.y - ilLastY;
                if (abs(dy) > 10) {
                    ilMoved = true;
                    uiIgnoreListScroll(dy > 0 ? -1 : 1);
                    ilLastY = tp.y;
                }
            }
            if (touchJustUp && ilActive) {
                if (!ilMoved && Theme::pinnedBackHit(ilStartX, ilStartY, tft.width(), tft.height())) {
                    ilActive = false;
                    lastTouch = now;
                    enterSettings();
                    break;
                }
                if (!ilMoved) {
                    uint8_t hit = uiIgnoreListHitPolicy(*canvas, ilStartX, ilStartY,
                                                        tft.width(), tft.height());
                    if (hit != 0xFF) {
                        lastTouch = now;
                        const uint8_t* mac = IgnoreList::macAt(hit);
                        if (mac) {
                            // Copy first: cycling ALWAYS -> NORMAL removes the
                            // row and may backfill its slot.
                            uint8_t tmp[6];
                            memcpy(tmp, mac, 6);
                            const DetectionType ty = IgnoreList::typeAt(hit);
                            const IgnoreList::Policy cur = IgnoreList::policyAt(hit);
                            IgnoreList::Policy next = IgnoreList::Policy::NORMAL;
                            const char* toast = "NORMAL";
                            if (cur == IgnoreList::Policy::IGNORE) {
                                next = IgnoreList::Policy::TRUSTED; toast = "TRUSTED";
                            } else if (cur == IgnoreList::Policy::TRUSTED) {
                                next = IgnoreList::Policy::ALWAYS_ALERT; toast = "ALWAYS ALERT";
                            } else if (cur == IgnoreList::Policy::ALWAYS_ALERT) {
                                next = IgnoreList::Policy::NORMAL; toast = "NORMAL";
                            }
                            if (IgnoreList::setPolicy(tmp, ty, next)) {
                                Theme::showToast(toast, detectionTypeName(ty),
                                                 Theme::colorFor(ty));
                                uiIgnoreListScroll(0);   // re-clamp after removal
                            } else {
                                Theme::showToast("POLICY SAVE FAILED", nullptr, Theme::AMBER);
                            }
                        }
                    }
                }
                ilActive = false;
            }
            break;
        }
        case AppState::ALERT_RULES: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiAlertRulesTick(t, now); });
            static bool arActive = false, arMoved = false;
            static int arStartX = 0, arStartY = 0, arLastY = -1;
            static uint32_t arDownMs = 0;

            if (touchJustDown) {
                arActive = true;
                arMoved = false;
                arStartX = tp.x;
                arStartY = tp.y;
                arLastY = tp.y;
                arDownMs = now;
            }
            if (tp.valid && arActive && !uiAlertRulesInDetail()) {
                const int dy = tp.y - arLastY;
                if (abs(dy) > 10) {
                    arMoved = true;
                    uiAlertRulesScroll(dy > 0 ? -1 : 1);
                    arLastY = tp.y;
                }
            }
            if (touchJustUp && arActive) {
                if (!arMoved && now - arDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    const AlertRuleHit hit =
                        uiAlertRulesHitTest(*canvas, arStartX, arStartY,
                                            tft.width(), tft.height());
                    const DetectionType ty = uiAlertRulesSelected();
                    switch (hit) {
                        case AlertRuleHit::BACK:
                            if (uiAlertRulesInDetail()) uiAlertRulesBackToList();
                            else enterSettings();
                            break;
                        case AlertRuleHit::ENABLED:
                            Settings::toggleAlertEnabled(ty); break;
                        case AlertRuleHit::CONFIDENCE:
                            Settings::cycleAlertMinConfidence(ty); break;
                        case AlertRuleHit::REPEATS:
                            Settings::cycleAlertMinRepeats(ty); break;
                        case AlertRuleHit::COOLDOWN:
                            Settings::cycleAlertCooldown(ty); break;
                        case AlertRuleHit::WAKE:
                            Settings::toggleAlertWakeScreen(ty); break;
                        default:
                            break;  // TYPE already opened detail
                    }
                }
                arActive = false;
            }
            break;
        }
        case AppState::DETECTION_FILTER: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiDetFilterTick(t, now, engine); });
            // Same drag-to-scroll / tap-on-release-to-toggle gesture
            // the Settings screen above uses, and for the same reason:
            // committing on press would make a swipe that starts on a
            // row toggle it before the drag is recognized as a scroll.
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            static int  lastY = -1;
            static uint32_t gestureDownMs = 0;
            if (touchJustDown) {
                gestureActive = true;
                gestureMoved  = false;
                gestureStartX = tp.x;
                gestureStartY = tp.y;
                lastY = tp.y;
                gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    uiDetFilterScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS && Theme::pinnedBackHit(gestureStartX, gestureStartY, tft.width(), tft.height())) {
                    gestureActive = false;
                    lastTouch = now;
                    enterSettings();
                    break;
                }
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    DetectionType hit = uiDetFilterHitTest(*canvas, gestureStartX, gestureStartY, tft.width(), tft.height());
                    // iBeacons ask first, on the way ON only: see
                    // ui_beaconwarn.h for why this one type does.
                    if (hit == DetectionType::IBEACON && !Settings::typeEnabled(hit)) enterBeaconWarn();
                    else if (hit != DetectionType::COUNT) Settings::toggleType(hit);
                }
                gestureActive = false;
            }
            break;
        }
        case AppState::BEACON_WARN: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiBeaconWarnTick(t, now, engine, advance); });
            if (touchJustDown) {
                switch (uiBeaconWarnHitTest(*canvas, tp.x, tp.y)) {
                    case BeaconWarnHit::ENABLE:
                        if (!Settings::typeEnabled(DetectionType::IBEACON))
                            Settings::toggleType(DetectionType::IBEACON);
                        enterDetFilter(true);
                        break;
                    case BeaconWarnHit::KEEP_OFF: enterDetFilter(true); break;
                    default: break;
                }
            }
            break;
        }
        case AppState::SECURITY: {
            drawTwoBand([&](TFT_eSPI& t, bool) {
                uiSecurityTick(t, now, engine);
                Theme::drawToast(t, now);
            });
            // The same drag-to-scroll, act-on-release gesture as POWER SAVER.
            static bool gestureActive = false, gestureMoved = false;
            static int  gestureStartX = 0, gestureStartY = 0, lastY = -1;
            static uint32_t gestureDownMs = 0;
            if (touchJustDown) {
                gestureActive = true; gestureMoved = false;
                gestureStartX = tp.x; gestureStartY = tp.y; lastY = tp.y; gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) { gestureMoved = true; uiSecurityScroll(dy > 0 ? -1 : 1); lastY = tp.y; }
            }
            if (touchJustUp && gestureActive) {
                gestureActive = false;
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS && Theme::pinnedBackHit(gestureStartX, gestureStartY, tft.width(), tft.height())) {
                    lastTouch = now;
                    enterSettings();
                    break;
                }
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    const bool on = Security::enabled();
                    // Everything below PIN LOCK is inert until a PIN exists,
                    // and PIN LENGTH is inert once one does -- the row draws
                    // dim to match.
                    switch (uiSecurityHitTest(*canvas, gestureStartX, gestureStartY, tft.width(), tft.height())) {
                        case SecurityRow::PIN_LOCK:
                            startPinFlow(on ? PinFlow::OFF_VERIFY : PinFlow::SET_NEW);
                            break;
                        case SecurityRow::PIN_LENGTH:
                            if (!on) {
                                const Security::PinLen n = Security::pinLen();
                                Security::setPinLength(n == Security::PinLen::FOUR ? Security::PinLen::SIX
                                                     : n == Security::PinLen::SIX  ? Security::PinLen::EIGHT
                                                                                   : Security::PinLen::FOUR);
                            }
                            break;
                        case SecurityRow::CHANGE_PIN:   if (on) startPinFlow(PinFlow::CHANGE_CUR); break;
                        case SecurityRow::DURESS_PIN:
                            if (on) startPinFlow(Security::hasDuress() ? PinFlow::DURESS_OFF : PinFlow::DURESS_CUR);
                            break;
                        case SecurityRow::AUTO_LOCK:    if (on) Security::cycleAutoLock(); break;
                        case SecurityRow::LOCK_AT_BOOT: if (on) Security::setLockAtBoot(!Security::lockAtBoot()); break;
                        case SecurityRow::WIPE_ON_FAIL: if (on) Security::setWipeOnFail(!Security::wipeOnFail()); break;
                        case SecurityRow::LOCK_ALERTS:  if (on) Security::cycleLockAlerts(); break;
                        case SecurityRow::REMOTE_UPDATE: Settings::toggleRemoteUpdate(); break;
                        default: break;
                    }
                }
            }
            break;
        }
        case AppState::PIN_ENTRY: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiPhoneTick(t, now, engine, advance); });
            if (touchJustDown) uiPhoneTouch(tp.x, tp.y, now, PhoneTouch::DOWN);
            if (!uiPhoneDone()) break;
            if (!uiPhonePinReady()) { memset(s_pinFirst, 0, sizeof s_pinFirst); enterSecurity(); break; }   // BACK
            char d[9];
            strncpy(d, uiPhonePinDigits(), sizeof d - 1);
            d[sizeof d - 1] = '\0';
            const bool same = strcmp(d, s_pinFirst) == 0;
            bool done = false;
            switch (s_pinFlow) {
                case PinFlow::SET_NEW:
                case PinFlow::CHANGE_NEW:
                    if (Security::isDuress(d)) { startPinFlow(s_pinFlow, "THAT IS THE DURESS PIN"); break; }
                    memcpy(s_pinFirst, d, sizeof s_pinFirst);
                    startPinFlow(s_pinFlow == PinFlow::SET_NEW ? PinFlow::SET_AGAIN : PinFlow::CHANGE_AGAIN);
                    break;
                case PinFlow::SET_AGAIN:
                case PinFlow::CHANGE_AGAIN: {
                    const bool first = (s_pinFlow == PinFlow::SET_AGAIN);
                    if (!same) { startPinFlow(first ? PinFlow::SET_NEW : PinFlow::CHANGE_NEW, "DIDN'T MATCH - AGAIN"); break; }
                    Security::setPin(s_pinFirst);
                    // Said once, where it is set: what the lock is for, and
                    // what it is not.
                    if (first) Theme::showToast("PIN LOCK ON", "Snoops, not USB cables", Theme::AMBER);
                    else       Theme::showToast("PIN CHANGED", nullptr, Theme::GREEN);
                    done = true;
                    break;
                }
                case PinFlow::OFF_VERIFY:
                    if (!Security::verify(d)) { startPinFlow(PinFlow::OFF_VERIFY, "WRONG - CURRENT PIN"); break; }
                    Security::disable();
                    Theme::showToast("PIN LOCK OFF", nullptr, Theme::AMBER);
                    done = true;
                    break;
                case PinFlow::CHANGE_CUR:
                case PinFlow::DURESS_CUR:
                    if (!Security::verify(d)) { startPinFlow(s_pinFlow, "WRONG - CURRENT PIN"); break; }
                    startPinFlow(s_pinFlow == PinFlow::CHANGE_CUR ? PinFlow::CHANGE_NEW : PinFlow::DURESS_NEW);
                    break;
                case PinFlow::DURESS_NEW:
                    if (Security::verify(d)) { startPinFlow(PinFlow::DURESS_NEW, "MUST DIFFER FROM PIN"); break; }
                    memcpy(s_pinFirst, d, sizeof s_pinFirst);
                    startPinFlow(PinFlow::DURESS_AGAIN);
                    break;
                case PinFlow::DURESS_AGAIN:
                    if (!same) { startPinFlow(PinFlow::DURESS_NEW, "DIDN'T MATCH - AGAIN"); break; }
                    Security::setDuress(s_pinFirst);
                    Theme::showToast("DURESS PIN SET", "Wipes, then unlocks", Theme::RED);
                    done = true;
                    break;
                case PinFlow::DURESS_OFF:
                    if (!Security::verify(d)) { startPinFlow(PinFlow::DURESS_OFF, "WRONG - CURRENT PIN"); break; }
                    Security::clearDuress();
                    Theme::showToast("DURESS PIN OFF", nullptr, Theme::AMBER);
                    done = true;
                    break;
            }
            memset(d, 0, sizeof d);
            if (done) { memset(s_pinFirst, 0, sizeof s_pinFirst); enterSecurity(); }
            break;
        }
        case AppState::LOCKED: {
            // Detection runs on underneath, and ALERTS WHEN LOCKED decides how
            // much of a new one reaches the glass. The same test CLEAR makes.
            {
                const Security::LockAlerts la = Security::lockAlerts();
                const Detection* latest = engine.latest();
                if (la != Security::LockAlerts::NONE && latest &&
                    freshAlertCandidate(*latest, alertPollNow) && alertMayInterrupt(*latest)) {
                    uiAlertSetRedacted(la == Security::LockAlerts::TYPE_ONLY);
                    enterAlert(*latest);
                    break;
                }
                if (la == Security::LockAlerts::FULL && engine.watchHitPending()) { enterWatchAlert(); break; }
            }
            const uint32_t wait = Security::lockoutRemainingMs(now);
            static char waitMsg[24];
            if (wait) {
                snprintf(waitMsg, sizeof waitMsg, "WAIT %lu s", (unsigned long)((wait + 999) / 1000));
                uiPhonePinWait(waitMsg);
            } else {
                uiPhonePinWait(nullptr);
            }
#if SQUACH_MESH
            uiPhonePinPrompt(MeshTalk::inbox().unread ? "LOCKED - NEW MESSAGE" : "LOCKED");
#endif
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiPhoneTick(t, now, engine, advance); });
            if (touchJustDown) uiPhoneTouch(tp.x, tp.y, now, PhoneTouch::DOWN);
            if (uiPhonePinForgot()) {
                // A forgotten PIN: every secret goes, and the PIN with it, and
                // the board comes back unlocked. Settings and outfits stay.
                Security::disable();
                performWipe(WipeBoot::UNLOCKED);
                break;
            }
            if (uiPhoneDone() && uiPhonePinReady()) {
                switch (Security::check(uiPhonePinDigits(), now)) {
                    case Security::Check::OK:
                        uiAlertSetRedacted(false);
                        enterClear();
                        break;
                    case Security::Check::DURESS: performWipe(WipeBoot::UNLOCKED); break;
                    case Security::Check::WIPED:  performWipe(WipeBoot::LOCKED);   break;
                    default:                      uiPhonePinReject();              break;
                }
            }
            break;
        }
        case AppState::POWER_SAVER: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiPowerTick(t, now, engine); });
            // Same drag-to-scroll, commit-on-release gesture the Settings and
            // type-filter lists use, and for the same reason: committing on
            // press turns a swipe that happens to start on a row into a
            // toggle before the drag is ever recognised as a scroll.
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            static int  lastY = -1;
            static uint32_t gestureDownMs = 0;
            if (touchJustDown) {
                gestureActive = true; gestureMoved = false;
                gestureStartX = tp.x; gestureStartY = tp.y; lastY = tp.y; gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    uiPowerScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS && Theme::pinnedBackHit(gestureStartX, gestureStartY, tft.width(), tft.height())) {
                    gestureActive = false;
                    lastTouch = now;
                    enterSettings();
                    break;
                }
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    PowerRow hit = uiPowerHitTest(*canvas, gestureStartX, gestureStartY,
                                                  tft.width(), tft.height());
                    switch (hit) {
                        case PowerRow::ENABLED:
                            Settings::togglePowerSaver();
                            // Turning it off has to undo whatever it was
                            // doing, immediately and on this frame -- leaving
                            // a dimmed screen behind after switching the
                            // feature off would read as a bug.
                            applyCpuClock();
                            if (s_screenDimmed) { s_screenDimmed = false; applyBrightness(); }
                            break;
                        case PowerRow::SCREEN_TIMEOUT: Settings::cycleScreenTimeout(); break;
                        case PowerRow::DIM_LEVEL:
                            // Left half darker, right half brighter, the same
                            // split the BRIGHTNESS row uses.
                            Settings::adjustDimLevel(gestureStartX < tft.width() / 2 ? -8 : 8);
                            if (s_screenDimmed) applyBrightness();   // show it live
                            break;
                        case PowerRow::IDLE_FPS:      Settings::cycleIdleFps(); break;
                        case PowerRow::IDLE_AFTER:    Settings::cycleIdleAfter(); break;
                        case PowerRow::CPU_CLOCK:
                            Settings::cycleCpuMhz();
                            applyCpuClock();
                            break;
                        case PowerRow::WAKE_ON_ALERT: Settings::toggleWakeOnAlert(); break;
#if defined(TWATCH_S3)
                        case PowerRow::RADIO_DUTY:    Settings::cycleRadioDuty(); break;
#endif
#if defined(TWATCH_S3)
#endif
                        default: break;
                    }
                }
                gestureActive = false;
            }
            break;
        }
        case AppState::STATUS_LIGHT: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiLightTick(t, now, engine); });
            static bool gestureActive = false;
            static bool gestureMoved  = false;
            static int  gestureStartX = 0, gestureStartY = 0;
            static int  lastY = -1;
            static uint32_t gestureDownMs = 0;
            if (touchJustDown) {
                gestureActive = true; gestureMoved = false;
                gestureStartX = tp.x; gestureStartY = tp.y; lastY = tp.y; gestureDownMs = now;
            }
            if (tp.valid && gestureActive) {
                int dy = tp.y - lastY;
                if (abs(dy) > 10) {
                    gestureMoved = true;
                    uiLightScroll(dy > 0 ? -1 : 1);
                    lastY = tp.y;
                }
            }
            if (touchJustUp && gestureActive) {
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS && Theme::pinnedBackHit(gestureStartX, gestureStartY, tft.width(), tft.height())) {
                    gestureActive = false;
                    lastTouch = now;
                    enterSettings();
                    uiSettingsOpenAppearance(true);
                    break;
                }
                if (!gestureMoved && now - gestureDownMs <= TAP_MAX_MS) {
                    lastTouch = now;
                    LightRow hit = uiLightHitTest(*canvas, gestureStartX, gestureStartY,
                                                  tft.width(), tft.height());
                    switch (hit) {
                        case LightRow::ENABLED:    Settings::toggleLight(); break;
                        case LightRow::ALERTS:     Settings::toggleLightAlerts(); break;
                        case LightRow::MESSAGES:   Settings::toggleLightMessages(); break;
                        case LightRow::IDLE:       Settings::cycleLightIdle(); break;
                        case LightRow::IDLE_COLOR: Settings::cycleLightColor(); break;
                        case LightRow::BRIGHTNESS: Settings::cycleLightBrightness(); break;
                        case LightRow::TEST:       StatusLight::test(now); break;
                        default: break;
                    }
                }
                gestureActive = false;
            }
            break;
        }
        case AppState::DESK: {
            Settings::deskActive(true);
            // The same late news as on the main screen (see CLEAR). An alert
            // already takes the desk over a focus block, so this may too, and
            // LATER comes back here: deskActive stays set through the window.
            if (now - transitionStart > 1500 && OtaCore::takeAvailableNotice()) {
                enterSysProps();
                break;
            }
            // The same test CLEAR makes, but the answer is a small card
            // beside the clock, and Squachy's reaction, not a new screen.
            {
                const Detection* latest = engine.latest();
                if (latest && freshAlertCandidate(*latest, alertPollNow) &&
                    alertMayInterrupt(*latest)) {
                    uiDeskAlert(*latest, now);
                    if (s_alertSpam) {
                        char sub[40];
                        snprintf(sub, sizeof sub, "%u IDs; later ones stay in LOG",
                                 (unsigned)engine.spam().fakes(latest->type));
                        Theme::showToast("TRACKER SPAM", sub, Theme::RED, 3500);
                        s_alertSpam = false;
                    }
                    lastAlertType = latest->type;
                    squachyCatch(latest->type, latest->mac, latest->hits, latest->rssi, latest->conf);
                }
            }
            // The toast goes inside: anything drawn after the bands are
            // pushed would land straight on the panel again, over the top of
            // what was just sent, and flicker on its own.
            drawTwoBand([&](TFT_eSPI& t, bool advance) {
                uiDeskTick(t, now, engine, advance);
                Theme::drawToast(t, now);
            });
            // A fresh press only. A finger still down from the screen before
            // -- LATER on the update window opens the desk under it -- used to
            // land on BACK or the timer the moment the debounce ran out.
            if (touchJustDown && tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                // The same edge slivers CLEAR uses, below the title bar and
                // above the buttons: left edge back, right edge forward.
                const int ez = tft.width() / 10;
                const bool edge = (tp.x < ez || tp.x >= tft.width() - ez) && tp.y >= 16 &&
                                  tp.y < Theme::computeButtonBar(tft.width(), tft.height()).y;
                if (uiDeskHitMessage(tp.x, tp.y)) {
                    lastTouch = now;
                } else if (uiDeskHitAlert(tp.x, tp.y, now)) {
                    lastTouch = now;
                    uiAlertSetRedacted(false);
                    enterAlert(*uiDeskAlertDetection());
                } else if (uiDeskHitBack(tp.x, tp.y, tft.width(), tft.height())) {
                    lastTouch = now;
                    enterClear();   // BACK means the main screen, not the settings it came through
                } else if (uiDeskHitSettings(tp.x, tp.y, tft.width(), tft.height())) {
                    // The desk's own page in Settings, and back to the desk on
                    // the way out. (The title bar's icon opens the main list.)
                    lastTouch = now;
                    s_backToDesk = true;
                    enterSettings();
                    uiSettingsOpenPage(SettingsPage::DESK);
                } else if (uiDeskHitTimer(tp.x, tp.y, tft.width(), tft.height())) {
                    lastTouch = now;
                    uiDeskTapTimer(now);
                } else if (touchJustDown && uiDeskHitClockEdge(tp.x, tp.y) != 0) {
                    // The clock's own background turns over the same way the
                    // scene's does: right fifth forward, left fifth back.
                    lastTouch = now;
                    if (uiDeskHitClockEdge(tp.x, tp.y) > 0) Settings::cycleClockBackdrop();
                    else                                    Settings::cyclePrevClockBackdrop();
                    Theme::showToast(Settings::clockBackdropName(), "CLOCK BG", Theme::CYAN);
                } else if (edge && touchJustDown && !Settings::backgroundLocked()) {
                    lastTouch = now;
                    if (tp.x < ez) Settings::cyclePrevDeskBackground();
                    else           Settings::cycleDeskBackground();
                    Theme::showToast(Settings::backgroundName(Settings::background()), "DESK BACKGROUND", Theme::CYAN);
                }
            }
            break;
        }
        case AppState::SD_FILES: {
            // Unlike a static file listing, an offline mount status evolves
            // on a separate task. Refresh sparingly while offline so RESCAN
            // attempts/errors are visible without touching or repainting
            // every animation frame.
            if (!engine.sd().ready() && (int32_t)(now - s_sdFilesNextStatusDraw) >= 0) {
                s_sdFilesDirty = true;
                s_sdFilesNextStatusDraw = now + 1200u;
            }
            const bool resized = s_sdFilesLastW != tft.width() || s_sdFilesLastH != tft.height();
            const bool mounted = engine.sd().ready();
            if (mounted != s_sdFilesLastReady) {
                s_sdFilesLastReady = mounted;
                if (mounted) s_sdFilesNeedsReload = true;
                s_sdFilesDirty = true;
            }
            if (mounted && s_sdFilesNeedsReload) {
                if (SdBrowser::reloadMountedCard()) s_sdFilesNeedsReload = false;
                s_sdFilesDirty = true;
            }
            if (resized) {
                s_sdFilesLastW = tft.width(); s_sdFilesLastH = tft.height();
                s_sdFilesDirty = true;
            }
#if defined(CYD32)
            // Preserve the previously validated native CYD32 file browser.
            if (s_sdFilesDirty) SdBrowser::draw(tft);
#elif defined(CYD) && !defined(CYD35) && !defined(AWOK) && \
    !defined(RLPHANTOM) && !defined(RLPHANTOM_R)
            if (s_sdFilesDirty) {
                // R7: keep the R1 buffered renderer. R2 switched this
                // screen to physical LCD writes; R3-R6 mixed incompatible
                // buffered and direct screen paths. Instead pass the real
                // rotated LCD geometry to SD FILES *inside* the R1 bands.
                drawTwoBand([&](TFT_eSPI& t, bool) {
                    SdBrowser::draw(t, tft.width(), tft.height());
                });
            }
#else
            if (s_sdFilesDirty)
                drawTwoBand([&](TFT_eSPI& t, bool) { SdBrowser::draw(t); });
#endif
            s_sdFilesDirty = false;
            // SD browser already uses the physical press edge. Applying the
            // unrelated 200 ms global lastTouch cooldown here swallowed an
            // entire BACK tap (the touch edge only lasts one frame), forcing
            // users to lift and tap again. Let each new press through once.
            // This is local to SD_FILES and leaves other screens unchanged.
            if (touchJustDown && tp.valid) {
                lastTouch = now;
                if (SdBrowser::tap(tp.x, tp.y, tft.width(), tft.height())) {
                    SdBrowser::end();
                    enterSettings();
                    uiSettingsOpenPage(SettingsPage::SYSTEM);
                } else s_sdFilesDirty = true;
            }
            break;
        }
        case AppState::DIAGNOSTICS: {
            DiagnosticsInfo info;
            {
                int16_t a = 0, b = 0;
                info.hasRaw = true;
                info.rawTouching = readTouchRaw(a, b);
                info.rawA = a;
                info.rawB = b;
                info.usingSavedCal = s_calSource == CalSource::SAVED;
                info.calSource = s_calSource == CalSource::SAVED     ? "saved"
                               : s_calSource == CalSource::OLD_SAVED ? "older firmware's"
                                                                     : "compiled-in default";
                // What the panel's top-left and bottom-right corners read
                // as, raw -- the old min/max pairs, for a Fit.
                float a0 = 0, b0 = 0, a1 = 0, b1 = 0;
                TouchFit::toRaw(s_touchFit, 0, 0, a0, b0);
                TouchFit::toRaw(s_touchFit, s_touchFit.w0, s_touchFit.h0, a1, b1);
                info.calA0 = (int16_t)lroundf(a0); info.calA1 = (int16_t)lroundf(a1);
                info.calB0 = (int16_t)lroundf(b0); info.calB1 = (int16_t)lroundf(b1);
            }
            info.usingCapTouch = usingCapTouch;
#if defined(FREENOVE35_N)
            info.boardName="Freenove FNK0104N 3.5";
#elif defined(FREENOVE_S3)
            info.boardName = "Freenove S3 2.8";
#elif defined(FREENOVE32)
            info.boardName = "Freenove 3.2";
#elif defined(CYD32)
            info.boardName = "CYD 3.2";
#elif defined(TOUCH_ON_DISPLAY_BUS)
            info.boardName = "AWOK";
#elif defined(CYD35)
            info.boardName = "cyd35 BETA";
#else
            info.boardName = "cyd";
#endif
            info.touchValid = tp.valid;
            info.mappedX = tp.x;
            info.mappedY = tp.y;
            info.crash   = g_lastCrash;
            info.pushUs  = s_pushUsAvg;
            info.frameUs = s_frameUsAvg;
            info.bgUs    = Theme::backgroundUs();
            info.lastScreenName = s_lastScreenName;
            info.lastScreenUs   = s_lastScreenUs;
            info.freeHeap = ESP.getFreeHeap();
            info.largestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
            info.resetReason = resetReasonName();
            info.loopFree    = s_loopHeapFree;
            info.loopLargest = s_loopHeapLargest;
            info.otaSlot  = OtaCore::runningSlot();
            info.otaOther = OtaCore::otherVersion();
            info.bbReady   = BlackBox::ready();
            info.bbKept    = BlackBox::detectionsKept();
            info.bbCrashes = BlackBox::crashesKept();
            info.bbHaveLast = BlackBox::lastCrash(info.bbLast);

            drawTwoBand([&](TFT_eSPI& t, bool) { uiDiagnosticsTick(t, now, engine, info); });
            // One swipe = one complete page. The old incremental row
            // scroll could stop halfway through a diagnostic value.
            // BACK and PREV/NEXT are committed on finger release.
            static bool diagTouchActive = false, diagTouchMoved = false;
            static int diagStartX = 0, diagStartY = 0;
            if (touchJustDown && tp.valid) {
                diagTouchActive = true;
                diagTouchMoved = false;
                diagStartX = tp.x;
                diagStartY = tp.y;
            }
            if (tp.valid && diagTouchActive && !diagTouchMoved &&
                diagStartY < Theme::computeButtonBar(tft.width(), tft.height()).y - 20) {
                const int dy = tp.y - diagStartY;
                if (abs(dy) >= 30) {
                    diagTouchMoved = true;
                    uiDiagnosticsScroll(dy < 0 ? 1 : -1);
                }
            }
            if (touchJustUp && diagTouchActive) {
                if (!diagTouchMoved) {
                    // Footer PAGE keys are a reliable alternative to
                    // repeated swipes on short/low-sensitivity panels.
                    const int page = uiDiagnosticsHitPage(
                        diagStartX, diagStartY, tft.width(), tft.height());
                    if (page) {
                        uiDiagnosticsPage(page);
                    } else if (uiDiagnosticsHitBack(
                                   diagStartX, diagStartY,
                                   tft.width(), tft.height())) {
                        lastTouch = now;
                        enterSettings();
                        uiSettingsOpenPage(SettingsPage::SYSTEM);
                    }
                }
                diagTouchActive = false;
            }
            break;
        }
        case AppState::HUNT: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) {
                uiHuntTick(t, now, engine, advance, tft.width(), tft.height());
                Theme::drawToast(t, now);
            });

            if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS &&
                uiHuntHitGraph(tp.x, tp.y, tft.width(), tft.height())) {
                lastTouch = now;
                uiHuntToggleGraph();   // one toggle per physical press
            } else if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                if (uiHuntHitStop(tp.x, tp.y, tft.width(), tft.height())) {
                    lastTouch = now;
                    engine.clearHunt();
                    Theme::showToast("REMOVED FROM HUNT", nullptr, Theme::CYAN);
                    if (engine.huntTargetCount()) enterHuntList();
                    else returnFromHunt();
                } else if (uiHuntHitBack(tp.x, tp.y, tft.width(), tft.height())) {
                    lastTouch = now;
                    engine.deactivateHunt();
                    enterHuntList();
                }
            }
            break;
        }
        case AppState::HUNT_LIST: {
            // Same retained-screen rule as WATCH_LIST. The selected targets'
            // signal histories only advance at ~2 s intervals, so the panel
            // stays completely untouched between meaningful roster updates.
            static uint32_t hlLastDrawAt = 0, hlEntryAt = 0;
            const bool hlNewEntry = hlEntryAt != transitionStart;
            const bool hlNeedsDraw = hlNewEntry || touchJustDown || touchJustUp ||
                                     tp.valid || (now - hlLastDrawAt >= 2000);
            if (hlNeedsDraw) {
                hlEntryAt = transitionStart;
                hlLastDrawAt = now;
                drawTwoBand([&](TFT_eSPI& t, bool) {
                    uiHuntListTick(t, now, engine, tft.width(), tft.height());
                });
            } else {
                renderedThisLoop = false;
            }

            static bool listGesture = false, listMoved = false;
            static int listStartX = 0, listStartY = 0, listLastY = -1;
            static int listTarget = -1;
            if (touchJustDown) {
                listGesture = true;
                listMoved = false;
                listStartX = tp.x;
                listStartY = tp.y;
                listLastY = tp.y;
                listTarget = uiHuntListHitTarget(*canvas, tp.x, tp.y,
                                                 tft.width(), tft.height());
            }
            if (tp.valid && listGesture) {
                const int dy = tp.y - listLastY;
                if (abs(dy) > 10) {
                    listMoved = true;
                    uiHuntListScroll(dy > 0 ? -1 : 1);
                    listLastY = tp.y;
                }
            }
            if (touchJustUp && listGesture) {
                if (!listMoved) {
                    lastTouch = now;
                    if (listTarget >= 0 && engine.activateHuntTarget((uint8_t)listTarget)) {
                        enterHunt(s_huntReturn);
                    } else if (uiHuntListHitBack(listStartX, listStartY,
                                                 tft.width(), tft.height())) {
                        returnFromHunt();
                    }
                }
                listGesture = false;
            }
            break;
        }
        case AppState::COLOR_CHECK: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiColorCheckTick(t, now); });
#if defined(FREENOVE35_N)
            // A held capacitive tap must not toggle the calibration repeatedly.
            if (touchJustDown && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
#else
            if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
#endif
                ColorCheckTap ctap = uiColorCheckHitTest(tp.x, tp.y, tft.width(), tft.height());
                if (ctap == ColorCheckTap::INVERT) {
                    lastTouch = now;
                    Settings::toggleInvert();
                    // XOR against the panel's own baseline, not an
                    // absolute call -- see PANEL_NEEDS_INVERSION.
                    tft.invertDisplay(PANEL_NEEDS_INVERSION != Settings::inverted());
                } else if (ctap == ColorCheckTap::ORDER) {
                    lastTouch = now;
                    Settings::toggleRgbSwap();
                    applyColorOrder();
                } else if (ctap == ColorCheckTap::DONE) {
                    lastTouch = now;
                    Settings::markColorChecked();
                    if (s_colorCheckFromSettings) enterSettings();
                    else                           enterClear();
                }
            }
            break;
        }
        case AppState::DIARY: {
            drawTwoBand([&](TFT_eSPI& t, bool) { uiDiaryTick(t, now, engine); });
            // Simple read-only info panel — any tap takes you back,
            // no button bar or scroll needed.
            if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                lastTouch = now;
                enterClear();
            }
            break;
        }
        case AppState::OUTFIT: {
            drawTwoBand([&](TFT_eSPI& t, bool advance) { uiOutfitTick(t, now, engine, advance); });
            // Arrow taps cycle the equipped outfit (already persisted
            // live, no separate "confirm" step needed); a tap anywhere
            // else jumps straight back to the main screen, same "tap to
            // dismiss" feel as the Diary screen — the settings icon
            // (handled by the global back-navigation check above, which
            // runs before this switch and already changes `state`
            // itself when it fires) remains the way back to SETTINGS
            // specifically.
            if (tp.valid && (now - lastTouch) > TOUCH_DEBOUNCE_MS) {
                lastTouch = now;
                if (!uiOutfitTapArrow(tp.x, tp.y, tft.width(), tft.height())) {
                    enterClear();
                }
            }
            break;
        }
    }

#if !defined(CYD35)
    // Skipped on cyd35: this effect reads back already-drawn pixels to
    // shift them sideways, which is instant/reliable against the sprite
    // in RAM but would mean a live SPI readback from the panel itself
    // with no sprite buffer -- pixel readback (MISO) is a known-flaky
    // path on cheap SPI panels, not worth the risk for a 220ms cosmetic
    // transition effect.
    //
    // frameBufferOk guards both: if a rotate ever failed to reallocate
    // `frame` (see the rotate handler above), canvas already points
    // straight at tft and every draw this frame already landed on the
    // real screen -- pushing `frame` here would just paint stale data
    // from the sprite we stopped using back over the top of it.
    if (frameBufferOk && s_recoveryBands == 1 && renderedThisLoop
#if defined(CYD32)
        && state != AppState::SD_FILES  // direct-panel file browser owns the glass
#endif
        ) {
        const bool targetRoster =
            state == AppState::HUNT_LIST || state == AppState::WATCH_LIST;
        if (!targetRoster && now - transitionStart < TRANSITION_MS) {
            Theme::drawTransitionGlitch(frame, now - transitionStart, TRANSITION_MS);
        }
        FrameProf::lap(FrameProf::POST);
        pushFrame(0, 0);
        FrameProf::lap(FrameProf::PUSH);
    }
#endif

    if ((state == AppState::WATCH_LIST || state == AppState::HUNT_LIST) &&
        now - s_rosterPushDiagAt >= 1000) {
        s_rosterPushDiagAt = now;
        Serial.printf("[roster-push] state=%u physical-pushes=%u framebuffer=%s\n",
                      (unsigned)state, (unsigned)s_rosterPushesThisLoop,
                      frameBufferOk ? "yes" : "no");
    }

    const uint32_t frameUs = micros() - frameStartUs;
#if defined(CYD32) && defined(GPS_SUPPORT) && defined(GPS_RX_PIN)
    // R11: a FULL8 render takes just one logical background/Squachy
    // pass and one native TFT_eSPI push. Log real completed physical
    // FPS and draw/SPI cost, comparable with R10 HALF8 [cyd32-frame].
    if (frameBufferOk && s_recoveryBands == 1 && renderedThisLoop &&
        (state == AppState::BOOT || state == AppState::CLEAR)) {
        static uint32_t winAt = 0, count = 0;
        static uint32_t drawSum = 0, pushSum = 0;
        static uint32_t drawMax = 0, pushMax = 0;
        static AppState measuredState = AppState::BOOT;
        if (!winAt || measuredState != state) {
            winAt = now;
            measuredState = state;
            count = drawSum = pushSum = drawMax = pushMax = 0;
        }
        ++count;
        drawSum += s_cyd32OnePassDrawUs;
        pushSum += s_pushAccumUs;
        if (s_cyd32OnePassDrawUs > drawMax) drawMax = s_cyd32OnePassDrawUs;
        if (s_pushAccumUs > pushMax) pushMax = s_pushAccumUs;
        const uint32_t elapsed = now - winAt;
        if (elapsed >= (state == AppState::BOOT ? 1000u : 5000u) && count) {
            Serial.printf("[cyd32-frame] screen=%s fps=%lu bands=1 draw_us=%lu push_us=%lu draw_max_us=%lu push_max_us=%lu free=%lu largest=%lu mode=NATIVE_FULL8\n",
                          state == AppState::BOOT ? "BOOT" : "MAIN",
                          (unsigned long)(count * 1000u / elapsed),
                          (unsigned long)(drawSum / count),
                          (unsigned long)(pushSum / count),
                          (unsigned long)drawMax, (unsigned long)pushMax,
                          (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            winAt = now;
            count = drawSum = pushSum = drawMax = pushMax = 0;
        }
    }
#endif
    if (renderedThisLoop) {
        s_pushUsAvg  = emaUpdate(s_pushUsAvg, s_pushAccumUs);
        s_frameUsAvg = emaUpdate(s_frameUsAvg, frameUs);
        FrameProf::endFrame(frameUs);
        if (const char* nm = timedScreenName(state)) {
            if (now - transitionStart >= TRANSITION_MS) {
                if (s_lastScreenAt != transitionStart) {
                    s_lastScreenAt   = transitionStart;
                    s_lastScreenName = nm;
                    s_lastScreenUs   = 0;
                }
                s_lastScreenUs = emaUpdate(s_lastScreenUs, frameUs);
            }
        }
    }
    // The same two numbers DIAGNOSTICS shows, once every ten seconds on
    // serial, so a frame-rate change can be read off a capture rather than
    // off a screen somebody has to navigate to and photograph. Ten seconds
    // is the [scan] restart cadence; the log stays readable.
    {
        static uint32_t lastFrameSay = 0;
        if (s_frameUsAvg && now - lastFrameSay >= 10000) {
            lastFrameSay = now;
            const uint32_t loopsPerS = s_loopsSinceSay / 10;
            s_loopsSinceSay = 0;
            FrameProf::print();
            {
                const QueuePerfStats qp = engine.queuePerf();
                Serial.printf("[queue] ble q %u hi %u drop %lu drain %lu/%lu us budget %lu  wifi q %u hi %u drop %lu drain %lu/%lu us budget %lu\n",
                              (unsigned)qp.bleDepth, (unsigned)qp.bleHighWater,
                              (unsigned long)qp.bleDropped, (unsigned long)qp.bleDrainAvgUs,
                              (unsigned long)qp.bleDrainMaxUs, (unsigned long)qp.bleBudgetHits,
                              (unsigned)qp.wifiDepth, (unsigned)qp.wifiHighWater,
                              (unsigned long)qp.wifiDropped, (unsigned long)qp.wifiDrainAvgUs,
                              (unsigned long)qp.wifiDrainMaxUs, (unsigned long)qp.wifiBudgetHits);
            }
            Serial.printf("[render] clear draw %lu  cadence-skip %lu  static-skip %lu  sleep-skip %lu\n",
                          (unsigned long)s_clearDrawsSinceSay,
                          (unsigned long)s_clearCadenceSkipsSinceSay,
                          (unsigned long)s_clearStaticSkipsSinceSay,
                          (unsigned long)s_clearSleepSkipsSinceSay);
            s_clearDrawsSinceSay = s_clearCadenceSkipsSinceSay =
                s_clearStaticSkipsSinceSay = s_clearSleepSkipsSinceSay = 0;
#if defined(CYD35)
            // Measurement, not a feature: where the 3.5"'s frame really goes.
            Serial.printf("[bands] draw %lu / %lu us   hash %lu us   wire %lu us   rows %ld\n",
                          (unsigned long)s_bandUs[0], (unsigned long)s_bandUs[1],
                          (unsigned long)FramePush::hashUs(), (unsigned long)FramePush::wireUs(),
                          (long)FramePush::lastRows());
#endif
            const volatile uint32_t* ak = advertKinds();
            Serial.printf("[frame] avg %lu.%lu ms (%lu fps, loop %lu/s)  push %lu.%lu ms (%ld rows)  screen %u  bg %u  heap %lu/%lu  wifi %lu  ble %lu/s  adv %lu  kinds %lu/%lu/%lu/%lu/%lu  det %lu\n",
                          (unsigned long)(s_frameUsAvg / 1000), (unsigned long)((s_frameUsAvg / 100) % 10),
                          (unsigned long)(1000000UL / s_frameUsAvg), (unsigned long)loopsPerS,
                          (unsigned long)(s_pushUsAvg / 1000), (unsigned long)((s_pushUsAvg / 100) % 10), (long)FramePush::lastRows(),
                          (unsigned)state, (unsigned)Settings::background(), (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                          (unsigned long)wifiFramesSeen(), (unsigned long)advertRate(), (unsigned long)advertsSeen(),
                          (unsigned long)ak[0], (unsigned long)ak[1], (unsigned long)ak[2], (unsigned long)ak[3], (unsigned long)ak[4],
                          (unsigned long)engine.lifetimeTotal());
        }
    }
#if CROWD_BENCH
    CrowdBench::noteFrame(micros() - frameStartUs, s_pushAccumUs);
#endif
    if (!renderedThisLoop) delay(1);

    // ---- power saver ------------------------------------------------------
    // Both timers hang off lastTouch, which every screen already maintains.
    // They are separate settings because they are very different impositions:
    // slowing the animation down is barely noticeable, and blanking the screen
    // is not, so most people will want them on different clocks.
    {
        const uint32_t idleMs = now - lastTouch;

        // An alert has to be visible. A detector that dims itself and then
        // hides the thing it just found is worse than one with no saver at all.
        const bool alerting = (state == AppState::ALERT || state == AppState::WATCH_ALERT);
        const bool alertWantsWake = Settings::wakeOnAlert() && alerting &&
            (state == AppState::WATCH_ALERT || Settings::alertWakeScreen(lastAlertType));
        const uint16_t timeoutSec = Settings::screenTimeoutSec();
        // Desk mode is a clock; a clock that goes dark is not there.
        bool wantDim = timeoutSec && idleMs > (uint32_t)timeoutSec * 1000UL &&
                       !alertWantsWake && state != AppState::DESK;
#if defined(TWATCH_S3)
        // On the cable the watch stays lit; on battery the timeout always runs
        // (see Settings::screenTimeoutSec), unless it is set to NEVER.
        if (s_onUsb) wantDim = false;
        // The crown, which beats the cable, the desk and a timeout of NEVER.
        // A touch since the press, or an alert that wants the screen, ends it.
        //
        // An alert lights it without ending it: once the alert is over the
        // screen goes dark again after the screen timeout (30 s when that is
        // NEVER), the way it would on battery. Taps on the alert card -- the
        // one that dismisses it above all -- do not count as the touch that
        // ends crown mode; a touch after that does.
        {
            static bool wasAlerting = false;
            if (s_crownDark) {
                if (alerting || wasAlerting) s_crownDarkAt = now;
                if (wasAlerting && !alerting) {
                    uint32_t t = Settings::screenTimeoutSecRaw();
                    if (!t) t = 30;
                    s_crownLitUntil = now + t * 1000UL;
                    if (!s_crownLitUntil) s_crownLitUntil = 1;
                }
                if ((int32_t)(lastTouch - s_crownDarkAt) > 0) s_crownDark = false;
            }
            wasAlerting = alerting;
        }
        if (s_crownDark) {
            const bool lit = s_crownLitUntil && (int32_t)(s_crownLitUntil - now) > 0;
            wantDim = !alertWantsWake && !lit;
        }
#endif
        // Pocket mode overrides timeout NEVER and Desk, but a qualifying
        // alert temporarily borrows the display without cancelling pocket.
#if defined(CYD) && !defined(TWATCH_S3)
        if (s_pocketDark) wantDim = !alertWantsWake;
#endif
        if (wantDim != s_screenDimmed) {
            s_screenDimmed = wantDim;
            applyBrightness();
        }

        // Auto-lock, on the saver's idle clock: after N idle minutes, or the
        // moment the saver dims the screen. Never out of the boot, a PIN being
        // typed, or an alert that is still up.
        if (Security::enabled() && !Security::locked() &&
            state != AppState::BOOT && state != AppState::COLOR_CHECK && state != AppState::PIN_ENTRY &&
            state != AppState::ALERT && state != AppState::WATCH_ALERT) {
            const uint32_t lockMs = Security::autoLockIdleMs();
            if ((lockMs && idleMs >= lockMs) || (Security::autoLockOnSleep() && s_screenDimmed)) {
                if (onRawScanScreen()) engine.stopRawScan();
                Security::lock();
                enterLocked();
            }
        }

        // Hold the loop to the chosen rate once idle. delay() hands the core
        // to the RTOS idle task, which parks it in WAITI -- a real saving
        // because the clock gates, though not the same order as a true light
        // sleep, which this firmware cannot take while the radio is scanning.
        //
        // Note which way this points: the slack being given back only exists
        // because the panel push is fast. On the 40 MHz build there is no idle
        // time left to hand over, so the faster SPI clock is what makes this
        // saving possible rather than something to trade against it.
#if defined(TWATCH_S3)
        // Asleep, the loop only needs to hear the radios and feel a tap:
        // ten passes a second is plenty, and the rest of the time is idle.
        if (s_panelAsleep) {
            const uint32_t spentUs = micros() - frameStartUs;
            if (spentUs < 100000UL) delay((100000UL - spentUs) / 1000UL);
        }
#endif
        const uint8_t fps = Settings::idleFps();
        if (fps && idleMs > (uint32_t)Settings::idleAfterSec() * 1000UL) {
            const uint32_t budgetUs = 1000000UL / fps;
            const uint32_t spentUs  = micros() - frameStartUs;
            if (spentUs < budgetUs) delay((budgetUs - spentUs) / 1000UL);
        }
    }

    // The light on the back reads the state machine rather than being told
    // about transitions, so there is no exit path it can miss.
    {
        StatusLight::Context lc;
        lc.alert      = (state == AppState::ALERT);
        lc.alertColor = Theme::colorFor(lastAlertType);
        // A fox caught on the HUNT gauge flashes the light green, the same
        // three flashes a detection gets in its own colour.
        if (state == AppState::HUNT && uiHuntCaught()) { lc.alert = true; lc.alertColor = Theme::GREEN; }
        if (state == AppState::DESK && uiDeskChime(now)) { lc.alert = true; lc.alertColor = Theme::GREEN; }
        if (state == AppState::DESK && uiDeskAlertUp(now)) { lc.alert = true; lc.alertColor = Theme::colorFor(uiDeskAlertDetection()->type); }
#if SQUACH_MESH
        lc.unread     = MeshTalk::inbox().unread;
        lc.visiting   = Squachy::visiting();
#else
        lc.unread     = false;
        lc.visiting   = false;
#endif
        lc.update = 0;
        {
            const OtaBle::State  b = OtaBle::state();
            const OtaWifi::State w = OtaWifi::state();
            if (b == OtaBle::State::DONE || w == OtaWifi::State::DONE) lc.update = 2;
            else if (b == OtaBle::State::FAILED || w == OtaWifi::State::FAILED) lc.update = 3;
            else if (b == OtaBle::State::RECEIVING || b == OtaBle::State::VERIFYING ||
                     w == OtaWifi::State::CONNECTING || w == OtaWifi::State::CHECKING ||
                     w == OtaWifi::State::DOWNLOADING || w == OtaWifi::State::VERIFYING) lc.update = 1;
        }
        lc.quiet        = (state == AppState::LOCKED || state == AppState::PIN_ENTRY);
        lc.screenDimmed = s_screenDimmed;
        lc.screenDark   = s_screenDimmed && Settings::dimLevel() == 0;
        StatusLight::tick(now, lc);
    }
    prevTouchValid = tp.valid;
}
