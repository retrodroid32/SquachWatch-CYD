// Remote ID tracker (fork extra): two drones in range no longer wipe each
// other's half-built records.
#include "rid_tracker.h"
#include "test_util.h"
#include <cstring>

using RemoteId::Tracker;

static RemoteId::Info basic(const char* serial) {
    RemoteId::Info i; i.haveBasic = true; strncpy(i.serial, serial, 20); return i;
}

int main() {
    suite("Remote ID tracker");
    Tracker t;
    const uint8_t a[6] = {1, 2, 3, 4, 5, 6}, b[6] = {9, 9, 9, 9, 9, 9};
    RemoteId::Info r;
    ck("unknown aircraft has no record", !t.get(a, Tracker::BLE_LEGACY, 0, r) && !r.haveBasic);

    t.store(a, Tracker::BLE_LEGACY, basic("AAA"), 1000);
    t.store(b, Tracker::BLE_LEGACY, basic("BBB"), 1100);
    // A's location arrives after B was heard: A's ID must still be there.
    ck("A kept", t.get(a, Tracker::BLE_LEGACY, 1200, r) && strcmp(r.serial, "AAA") == 0);
    r.haveLoc = true; r.lat = 40.0f;
    t.store(a, Tracker::BLE_LEGACY, r, 1200);
    ck("A whole", t.get(a, Tracker::BLE_LEGACY, 1300, r) && r.haveBasic && r.haveLoc);
    ck("B untouched", t.get(b, Tracker::BLE_LEGACY, 1300, r) && strcmp(r.serial, "BBB") == 0 && !r.haveLoc);
    ck("two live", t.liveCount(1300) == 2);

    ck("same address on Wi-Fi is a separate record", !t.get(a, Tracker::WIFI_BEACON, 1300, r));
    t.store(a, Tracker::WIFI_BEACON, basic("AWIFI"), 1400);
    ck("getAny takes the newest transport", t.getAny(a, 1500, r) && strcmp(r.serial, "AWIFI") == 0);

    ck("quiet 30 s frees the slot", !t.get(b, Tracker::BLE_LEGACY, 1100 + Tracker::kExpiryMs + 1, r));

    Tracker full;
    for (uint8_t i = 0; i < Tracker::kCapacity; i++) {
        uint8_t m[6] = {i, 0, 0, 0, 0, 1};
        full.store(m, Tracker::BLE_LEGACY, basic("X"), 100 + i);
    }
    ck("eight held", full.liveCount(200) == Tracker::kCapacity);
    uint8_t ninth[6] = {0xEE, 0, 0, 0, 0, 1};
    full.store(ninth, Tracker::BLE_LEGACY, basic("NINE"), 300);
    uint8_t first[6] = {0, 0, 0, 0, 0, 1}, second[6] = {1, 0, 0, 0, 0, 1};
    ck("ninth evicts the one heard longest ago", !full.get(first, Tracker::BLE_LEGACY, 300, r) &&
                                                 full.get(second, Tracker::BLE_LEGACY, 300, r) &&
                                                 full.get(ninth, Tracker::BLE_LEGACY, 300, r));
    Tracker::Contact c;
    uint8_t n = 0;
    while (full.contactAt(n, 300, c)) n++;
    ck("contactAt walks every live one", n == Tracker::kCapacity);
    return report();
}
