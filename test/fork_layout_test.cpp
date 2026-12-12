// A board coming from this fork's own builds keeps its saved data under
// upstream's type numbering (fork_layout.h): the fork's LISTENER was 18,
// upstream's is 20, with LORAWAN at 18 and MINE at 19.
#include "test_util.h"
#include "fork_layout.h"
#include "state.h"
#include <Preferences.h>
#include <filesystem>
#include <cstdlib>

using namespace ForkLayout;
static const uint8_t L = (uint8_t)DetectionType::LISTENER;

int main() {
    suite("The pure helpers");
    {
        const uint32_t fork = (1u << 1) | (1u << 5) | (1u << FORK_LISTENER);
        const uint32_t m = remapMask(fork, L, 18, 19);
        ck("LISTENER's switch moves to its new bit", (m & (1u << L)) && (m & (1u << 1)) && (m & (1u << 5)));
        ck("LORAWAN and MINE arrive on", (m & (1u << 18)) && (m & (1u << 19)));
        const uint32_t off = remapMask((1u << 1), L, 18, 19);
        ck("a LISTENER that was off stays off", !(off & (1u << L)));

        uint8_t in[19], out[21];
        for (uint8_t i = 0; i < 19; i++) in[i] = (uint8_t)(100 + i);
        const uint8_t fill = 7;
        remapTable(in, 19, out, 21, 1, FORK_LISTENER, L, &fill);
        ck("cells before LISTENER keep their place", out[0] == 100 && out[17] == 117);
        ck("the fork's LISTENER cell moves to 20", out[L] == 118);
        ck("LORAWAN and MINE get the fill", out[18] == 7 && out[19] == 7);
        ck("an old type byte is renumbered, others not", remapType(18, L) == L && remapType(17, L) == 17);
    }

    suite("A fork board's stores, upgraded once");
    {
        const char* dir = "fork_layout_nvs";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directory(dir);
        setenv("SQUACHSIM_NVS", dir, 1);
        {
            Preferences s; s.begin("settings", false);
            s.putUInt("typecount", FORK_COUNT);
            s.putUInt("typemask", (1u << 1) | (1u << FORK_LISTENER));
            uint8_t rules[FORK_COUNT * 4];
            for (int i = 0; i < FORK_COUNT; i++) { rules[i*4] = 3; rules[i*4+1] = 0xFF; rules[i*4+2] = 1; rules[i*4+3] = 0; }
            rules[FORK_LISTENER * 4] = 0;   // LISTENER set to LOG ONLY on the fork
            rules[FORK_LISTENER * 4 + 3] = 2;
            s.putBytes("alrules", rules, sizeof rules);
            s.end();
            Preferences d; d.begin("squachwatch", false);
            uint32_t tot[FORK_COUNT] = {}; tot[1] = 5; tot[FORK_LISTENER] = 42;
            d.putBytes("typetot", tot, sizeof tot); d.end();
            d.begin("dex", false);
            uint8_t rec[(FORK_COUNT - 1) * 12] = {};
            rec[(FORK_LISTENER - 1) * 12] = 0x99;   // LISTENER's firstEpoch, low byte
            d.putBytes("rec", rec, sizeof rec); d.end();
            d.begin("ignore", false);
            const uint8_t dev2[16] = { 1,2,3,4,5,6, FORK_LISTENER, 2,  9,9,9,9,9,9, 4, 1 };
            d.putBytes("dev2", dev2, sizeof dev2); d.end();
            d.begin("bingo", false);
            const uint8_t card[3] = { 3, FORK_LISTENER, 5 };
            d.putBytes("card", card, sizeof card); d.end();
        }
        ck("the upgrade runs on a fork board", migrateIfNeeded());
        ck("and says its black box needs reading through", listenerRemap());

        Preferences s; s.begin("settings", false);
        ck("typecount is upstream's now", s.getUInt("typecount", 0) == (uint32_t)DetectionType::COUNT);
        const uint32_t m = s.getUInt("typemask", 0);
        ck("the mask's LISTENER switch moved", (m & (1u << L)) && (m & (1u << 1)));
        uint8_t rules[(uint8_t)DetectionType::COUNT * 4] = {};
        ck("alert rules grew to every type", s.getBytesLength("alrules") == sizeof rules);
        s.getBytes("alrules", rules, sizeof rules);
        ck("LISTENER's LOG ONLY + cooldown moved with it", rules[L * 4] == 0 && rules[L * 4 + 3] == 2);
        ck("LORAWAN gets the default rule", rules[18 * 4] == 3 && rules[18 * 4 + 1] == 0xFF && rules[18 * 4 + 2] == 1);
        s.end();
        Preferences d; d.begin("squachwatch", false);
        uint32_t tot[(uint8_t)DetectionType::COUNT] = {};
        d.getBytes("typetot", tot, sizeof tot); d.end();
        ck("lifetime counts follow their types", tot[1] == 5 && tot[L] == 42 && tot[18] == 0);
        d.begin("dex", false);
        uint8_t rec[CATALOGUE_N * 12] = {};
        ck("the DEX grew a slot", d.getBytesLength("rec") == sizeof rec);
        d.getBytes("rec", rec, sizeof rec); d.end();
        const uint8_t li = catalogueIndex(DetectionType::LISTENER);
        ck("LISTENER's DEX record moved to its catalogue slot", rec[li * 12] == 0x99);
        ck("LORAWAN's slot is empty, closest -128", rec[17 * 12] == 0 && rec[17 * 12 + 8] == 0x80);
        d.begin("ignore", false);
        uint8_t dev2[16] = {}; d.getBytes("dev2", dev2, sizeof dev2); d.end();
        ck("a device policy keeps its type", dev2[6] == L && dev2[14] == 4 && dev2[7] == 2);
        d.begin("bingo", false);
        uint8_t card[3] = {}; d.getBytes("card", card, sizeof card); d.end();
        ck("a bingo square keeps its type", card[1] == L && card[0] == 3);

        ck("it does not run twice", !migrateIfNeeded() && listenerRemap());
        std::filesystem::remove_all(dir);
    }

    suite("An upstream or fresh board is left alone");
    {
        const char* dir = "fork_layout_nvs2";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directory(dir);
        setenv("SQUACHSIM_NVS", dir, 1);
        { Preferences s; s.begin("settings", false); s.putUInt("typecount", (uint32_t)DetectionType::COUNT); s.end(); }
        ck("no upgrade for upstream's count", !migrateIfNeeded());
        std::filesystem::remove_all(dir);
    }
    return report();
}
