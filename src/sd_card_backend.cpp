// Board-specific card wiring. No logging, formatting, UI or queue policy.
#include "sd_card_backend.h"
#include <Arduino.h>
#include <SPI.h>
#if defined(CYD35) || defined(NM_CYD_C5) || defined(TDECK_PLUS) || defined(WAVESHARE_C5) || defined(WS_C5_35)
#include <TFT_eSPI.h>

extern TFT_eSPI tft;
#endif
#if defined(CARDPUTER_ADV)
extern SPIClass g_cardSpi;
#endif
// Upstream v1.55.2: the plain CYD's card wire (18/19/23) shares an SPI
// engine with the screen, and TFT_eSPI's initDMA() (the updater intro's fast
// push) routes MISO back to the screen's pin 12 -- the card goes deaf. This
// puts MISO back on pin 19 once the card has had the bus.
static bool g_ownBus = false;
#if defined(SQUACHSIM) || !defined(ARDUINO_ARCH_ESP32)
void sdBusRestore() { (void)g_ownBus; }
#else
void sdBusRestore() { if (g_ownBus) spiAttachMISO(SPI.bus(), 19); }
#endif
#if !defined(SQUACHSIM) && defined(ARDUINO_ARCH_ESP32)
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
// Does the card take a write and give it back? Opening it only proves a read
// or two. Some cards open at 20 MHz and then lose every write (upstream issue
// #237: "cannot write to the card (is one in?)" with the card mounted), and
// nothing ever tried them slower. A full card is not a slow one. 24 ms at
// mount. (Upstream 6cfdfeff, for this fork's mount.)
[[maybe_unused]] static bool cardKeeps() {
    static const char P[] = "/sd/sqwtest.tmp";
    uint8_t out[64], in[64];
    for (uint8_t i = 0; i < sizeof out; i++) out[i] = (uint8_t)(i * 37 + millis());
    int fd = ::open(P, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && ::write(fd, out, sizeof out) == (ssize_t)sizeof out;
    const bool full = !ok && errno == ENOSPC;
    if (fd >= 0 && ::close(fd) != 0) ok = false;
    if (ok) {
        fd = ::open(P, O_RDONLY);
        ok = fd >= 0 && ::read(fd, in, sizeof in) == (ssize_t)sizeof in && !memcmp(in, out, sizeof in);
        if (fd >= 0) ::close(fd);
    }
    ::unlink(P);
    return ok || full;
}
#endif
namespace SdCardBackend {
bool mount(uint8_t files) {
#if defined(TWATCH_S3) || defined(CROWPANEL7) || (defined(SQW_SMALL) && !defined(CARDPUTER_ADV))
    return false;
#elif defined(MEOWKIT)
    return SD_MMC.setPins(47,48,21) && SD_MMC.begin("/sd",true,false,SDMMC_FREQ_DEFAULT,files);
#elif SQW_SDMMC_BACKEND
    // Upstream v1.51.1 Freenove pin map; never format on mount failure.
#if defined(FREENOVE35_N) || defined(FREENOVE_S3_35)
    const bool pins4 = SD_MMC.setPins(5,4,6,7,2,3);
#else
    const bool pins4 = SD_MMC.setPins(38,40,39,41,48,47);
#endif
    bool mounted = pins4 && SD_MMC.begin("/sd",false,false,SDMMC_FREQ_DEFAULT,files);
    if (!mounted) {
        SD_MMC.end();
#if defined(FREENOVE35_N) || defined(FREENOVE_S3_35)
        const bool pins1 = SD_MMC.setPins(5,4,6);
#else
        const bool pins1 = SD_MMC.setPins(38,40,39);
#endif
        mounted = pins1 && SD_MMC.begin("/sd",true,false,SDMMC_FREQ_DEFAULT,files);
        if (mounted) Serial.println("[sdmmc] mounted in 1-bit fallback");
    } else Serial.println("[sdmmc] mounted in 4-bit mode");
    if (!mounted) SD_MMC.end();
    return mounted;
#elif defined(CYD35) || defined(NM_CYD_C5) || defined(TDECK_PLUS) || defined(WAVESHARE_C5) || defined(WS_C5_35)
    // Reuse the already initialized display SPI, not the global instance:
    // a second begin attaches the wrong pins on the GPIO matrix.
    return SD.begin(CS, tft.getSPIinstance(), 4000000, "/sd", files);
#elif defined(CARDPUTER_ADV)
    pinMode(5, OUTPUT); digitalWrite(5, HIGH);
    g_cardSpi.begin(40,39,14,-1);
    return SD.begin(CS, g_cardSpi, 4000000, "/sd", files);
#elif defined(AWOK)
    // Preserve the hardware-tested AWOK exception.
    return SD.begin(CS, SPI, 4000000, "/sd", files);
#else
    SPI.begin(18,19,23,CS);
    g_ownBus = true;   // sdBusRestore() (sd_log.h, upstream v1.55.2)
    // 20 MHz first, as upstream v1.52.0 does: the card has this bus to
    // itself, and ALLEY CAT reads her ~60 KB alley off it every frame -- at
    // 4 MHz that was most of a frame and she crawled on the 2.8" CYD
    // (TRIAL-30). A card that will not run that fast is mounted at 4 MHz,
    // as this fork always did.
    if (SD.begin(CS, SPI, 20000000, "/sd", files)) {
        if (cardKeeps()) return true;
        // Mounted, but a write did not come back: try it at 4 MHz.
        SD.end();
        const bool slow = SD.begin(CS, SPI, 4000000, "/sd", files);
        if (slow) Serial.printf("[sd] the card lost a write at 20 MHz; at 4 it %s\n", cardKeeps() ? "keeps them" : "does too: locked?");
        return slow;
    }
    SD.end();
    const bool slow = SD.begin(CS, SPI, 4000000, "/sd", files);
    if (slow) Serial.println("[sd] the card would not run at 20 MHz; mounted at 4");
    return slow;
#endif
}
void end() { SQW_CARD.end(); }
void prepareDedicatedBus(bool reset) {
    if (SHARED_BUS || SQW_SDMMC_BACKEND) return;
    if (reset) SPI.end();
    pinMode(CS, OUTPUT);
    digitalWrite(CS, HIGH);
    if (reset) delay(120);
    SPI.begin(18,19,23,CS);
}
uint8_t probeDedicated() {
    if (SHARED_BUS || SQW_SDMMC_BACKEND) return 0xFF;
    static const uint8_t cmd0[6] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
    uint8_t reply = 0xFF;
    SPI.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
    digitalWrite(CS, HIGH);
    for (int i = 0; i < 16; ++i) SPI.transfer(0xFF); // >=128 idle clocks
    for (int attempt = 0; attempt < 3; ++attempt) {
        digitalWrite(CS, LOW);
        SPI.transfer(0xFF);
        for (uint8_t byte : cmd0) SPI.transfer(byte);
        reply = 0xFF;
        for (int i = 0; i < 12; ++i) {
            const uint8_t b = SPI.transfer(0xFF);
            if ((b & 0x80u) == 0) { reply = b; break; }
        }
        digitalWrite(CS, HIGH);
        SPI.transfer(0xFF);
        if (reply == 0x01) break;
        delay(10);
    }
    SPI.endTransaction();
    return reply;
}

} // namespace SdCardBackend
