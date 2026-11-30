// SquachWatch-CYD — detection type explanations
#include "detection_info.h"
#include "detection.h"
#include "device_info.h"
#include <stdio.h>
#include <string.h>

namespace DetectionInfo {

// Indexed by DetectionType -- keep in the exact same order as the enum
// in state.h (UNKNOWN..DEAUTH), one entry per value up to COUNT.
static const char* const EXPLAIN_TEXT[] = {
    // UNKNOWN
    "Nothing in the signature tables matched this one. It is the fallback the panel falls back TO, so if you are reading it about a real sighting, that sighting got logged under a type with no explanation of its own -- which is a bug worth reporting.",
    // FLOCK
    "Flock Safety makes automated license-plate-reader cameras, usually mounted on poles at neighborhood entrances. One WiFi block is Flock-owned; 32 field-observed prefixes are low-confidence by address alone and get stronger when the same radio sends Flock's wildcard-probe pattern. A Qualcomm firmware-default prefix is accepted only with that behavior. Check the confidence: a weak radio clue is not proof of a camera.",
    // AXON
    "Axon makes body cameras and TASERs for law enforcement. This picks up a body cam's own wireless signal, not necessarily an officer's exact location.",
    // META
    "Camera glasses -- Ray-Ban Meta, Snap Spectacles and the like. They record video and photos, and the little LED that's supposed to warn you is easy to miss and easier to cover. Careful with this one: Meta puts the same Bluetooth ID on Quest headsets, so it can also just be a VR headset in a bag.",
    // SKIMMER
    "A Bluetooth card skimmer, usually wired into an ATM or gas pump reader. It quietly exfiltrates stolen card data over BLE instead of needing physical pickup.",
    // RAVEN
    "A Raven gunshot-detection sensor, usually mounted on a streetlight or rooftop. It listens constantly, not just after something happens. Matched on Raven's own Bluetooth service IDs, which have not been checked against real hardware -- hence the middling confidence. NOT ShotSpotter: those hold no registered hardware ID at all and backhaul over cellular rather than broadcasting, so nothing here can see one.",
    // AIRTAG
    "An Apple AirTag, riding Apple's Find My network. Legitimate for keys and luggage -- also a known method for tracking a person or vehicle without consent.",
    // DRONE
    "A drone broadcasting Remote ID, the wireless 'license plate' the FAA requires most drones to transmit. It is decoded, not just spotted: where the aircraft is, and often where the person flying it is standing. Not its camera feed -- that stays private, which is rather the point of the complaint. Bluetooth Legacy only: this chip is BLE 4.2, so a drone using the Bluetooth 5 long-range form is invisible to it and always will be.",
    // ALPR
    "An automated license-plate reader from a vendor other than Flock. Same idea: logs every plate that passes, usually feeding a shared database.",
    // CAMERA
    "A camera-brand WiFi or Bluetooth radio, matched by hardware vendor rather than a specific known network. Could be a doorbell, a security cam, almost anything with a lens.",
    // SAMSUNG_TAG
    "A Samsung Galaxy SmartTag, riding Samsung's own item-finder network. Same tracking-without-consent concern as an AirTag, different ecosystem.",
    // GOOGLE_TAG
    "A tracker on Google's Find My Device network -- Chipolo, Pebblebee, Moto Tag and others all ride the same system. Android's answer to Find My.",
    // TILE
    "A Tile Bluetooth tracker, one of the original item-finders. Independent of Apple/Google/Samsung's networks, same basic capability either way.",
    // RING
    "A Ring doorbell or camera, Amazon's video doorbell line. Often networked into neighborhood-wide sharing through the Neighbors app.",
    // DEAUTH
    "Not a device -- a burst of WiFi deauthentication frames, the kind used to forcibly knock devices off a network. One frame is normal traffic; a flood like this usually isn't.",
    // EVILTWIN
    "Two different boxes are broadcasting the same network name, and they disagree about security -- one wants a password, the other is wide open. That's how a fake hotspot lures you on. A mesh system never argues with itself about encryption, which is what separates this from your own router.",
    // IBEACON
    "A proximity beacon, the kind bolted inside shops, stadiums and airports. It does not track you by itself -- it shouts an ID, and an app you already installed notices and reports where you are. The number shown is which deployment and which unit, so the same first half in two places is the same operator. This is the one detection that ships switched OFF, and about volume rather than importance: one shop can put more beacons in range than this device would otherwise see all week. Turn it on in DETECTION FILTER.",
    // HACKER
    "Wireless testing hardware: a Flipper Zero, a Pwnagotchi, a WiFi Pineapple or an ESP deauther. These are legitimate tools and most owners are hobbyists or people paid to break things -- but unlike everything else here, this is gear that transmits at other radios rather than just watching. A Pwnagotchi reports its own name and how many WiFi handshakes it has captured, because it is trying to be seen by others like it. Nothing here flags a bare ESP32 dev board: that would flag half the electronics in the room, and this detector too.",
    // LISTENER (v1.50)
    "A smart speaker family such as Sonos or HomePod. A Sonos radio address does not prove a microphone because some Sonos speakers have none. HomePod is only identified from its wake-word advert. Google speakers can be seen during setup. Detection ships OFF; enable in DETECTION FILTER for room checks.",
};
static const uint8_t EXPLAIN_TEXT_N = sizeof(EXPLAIN_TEXT) / sizeof(EXPLAIN_TEXT[0]);

// Add a DetectionType without writing its MORE INFO paragraph and this
// fails the build. Without it explain() quietly clamps out-of-range to 0,
// so the new detection would show UNKNOWN's text -- wrong, plausible, and
// invisible until somebody happened to tap it.
static_assert(EXPLAIN_TEXT_N == (uint8_t)DetectionType::COUNT,
              "every DetectionType needs a MORE INFO entry, in enum order");

const char* explain(DetectionType t) {
    uint8_t idx = (uint8_t)t;
    if (idx >= EXPLAIN_TEXT_N) idx = 0;
    return EXPLAIN_TEXT[idx];
}

const char* explainLive(DetectionType t, const DetectionEngine& eng) {
    if (t != DetectionType::DRONE) return explain(t);

    const RemoteId::Info& rid = eng.remoteId();
    if (!rid.haveBasic && !rid.haveLoc && !rid.haveOperator) return explain(t);

    // Replaces the paragraph rather than appending to it: Theme::wrapText
    // caps at 320 characters and the stock DRONE text already spends 185.
    // Only the parts actually received are printed -- the three messages
    // arrive as separate adverts, and 0,0 is a real place off Africa rather
    // than a safe stand-in for "not known yet".
    static char buf[320];
    int n = 0;
    if (rid.haveBasic)
        n += snprintf(buf + n, sizeof(buf) - n, "ID %s, a %s. ",
                      rid.serial, RemoteId::uaTypeName(rid.uaType));
    if (rid.haveLoc && n < (int)sizeof(buf))
        n += snprintf(buf + n, sizeof(buf) - n, "AIRCRAFT %.5f, %.5f at %dm. ",
                      (double)rid.lat, (double)rid.lon, (int)rid.altM);
    if (rid.haveOperator && n < (int)sizeof(buf))
        n += snprintf(buf + n, sizeof(buf) - n,
                      "OPERATOR %.5f, %.5f -- that is where the pilot is standing.",
                      (double)rid.opLat, (double)rid.opLon);
    buf[sizeof(buf) - 1] = '\0';
    return buf;
}

const char* explainFor(DetectionType t, const char* vendor, const char* name,
                       const DetectionEngine& eng) {
    if (t == DetectionType::DRONE) return explainLive(t, eng);
    const DeviceInfo::Device* d = DeviceInfo::find(t, vendor, name);
    return d ? d->text : explain(t);
}

// ---- the info card's short lines (ported from upstream) --------------------
// Per-device lines cost about 6 KB of flash. The classic 4 MB boards (CYD
// 2.8/3.2, Freenove 3.2) have the LAB's 64 KiB flash-recovery goal to keep,
// so they show the per-type lines; the 16 MB boards and the emulator get
// both. Same split as trail history (SQW_TRAIL_ENABLED).
#if defined(FREENOVE35_N) || defined(TWATCH_S3) || defined(TDECK_PLUS) || !defined(ARDUINO_ARCH_ESP32)
#define SQW_CARD_DEVICE_LINES 1
#else
#define SQW_CARD_DEVICE_LINES 0
#endif
struct CardType { const char* head; const char* why; const char* tip; uint16_t a, b; };
struct CardPage { const char* title; const char* head; const char* why; const char* tip; };
#include "card_text.inc"
static_assert(sizeof(CARD_TYPES) / sizeof(CARD_TYPES[0]) == (size_t)DetectionType::COUNT,
              "every DetectionType needs a line in tools/card_text.json, in enum order");

CardLines cardLines(DetectionType t, const char* vendor, const char* name) {
    uint8_t idx = (uint8_t)t;
    if (idx >= (uint8_t)DetectionType::COUNT) idx = 0;
    const CardType& ct = CARD_TYPES[idx];
    CardLines c = { ct.head, ct.why, ct.tip, ct.a, ct.b };
#if SQW_CARD_DEVICE_LINES
    if (const DeviceInfo::Device* d = DeviceInfo::find(t, vendor, name)) {
        for (const CardPage& p : CARD_PAGES)
            if (strcmp(p.title, d->title) == 0) { c.head = p.head; c.why = p.why; c.tip = p.tip; break; }
    }
#else
    (void)vendor; (void)name;
#endif
    return c;
}

const char* titleFor(DetectionType t, const char* vendor, const char* name) {
    const DeviceInfo::Device* d = DeviceInfo::find(t, vendor, name);
    return d ? d->title : detectionTypeName(t);
}

const char* rssiConfidencePrimer() {
    // Trimmed to fit the bigger text size this now renders at --
    // shorter sentences, same two facts.
    return "RSSI is signal strength in dBm -- closer to zero means closer, more negative means farther. "
           "Confidence is how sure the match is: HIGH is a strong match, MED/LOW are looser guesses.";
}

const char* evidenceText(const Detection& d) {
    static char buf[320];
    const char* conf = d.conf == Confidence::HIGH_CONF ? "HIGH"
                     : d.conf == Confidence::MED_CONF ? "MEDIUM" : "LOW";
    char evidence[72];

    switch (d.evidence) {
        case EvidenceKind::BLE_MFG:
        case EvidenceKind::BLE_UUID:
            snprintf(evidence, sizeof evidence, "%s 0x%04X",
                     evidenceKindName(d.evidence), (unsigned)d.evidenceCode);
            break;
        case EvidenceKind::BLE_FINDMY:
        case EvidenceKind::BLE_IBEACON:
            snprintf(evidence, sizeof evidence, "%s (Apple 0x%04X)",
                     evidenceKindName(d.evidence), (unsigned)d.evidenceCode);
            break;
        case EvidenceKind::WIFI_OUI:
            snprintf(evidence, sizeof evidence, "%s %02X:%02X:%02X",
                     evidenceKindName(d.evidence), d.mac[0], d.mac[1], d.mac[2]);
            break;
        case EvidenceKind::BLE_NAME:
        case EvidenceKind::WIFI_SSID:
        case EvidenceKind::WIFI_PWNAGOTCHI:
        case EvidenceKind::WIFI_EVILTWIN:
            if (d.name[0])
                snprintf(evidence, sizeof evidence, "%s '%s'",
                         evidenceKindName(d.evidence), d.name);
            else
                snprintf(evidence, sizeof evidence, "%s", evidenceKindName(d.evidence));
            break;
        default:
            snprintf(evidence, sizeof evidence, "%s", evidenceKindName(d.evidence));
            break;
    }

    // BlackBox's fixed 64-byte historical record predates Stage A and does
    // not persist evidence or the rolling RSSI samples. Be explicit rather
    // than turning zeroed compatibility fields into made-up "one sighting"
    // evidence.
    if (d.restored) {
        const unsigned hits = d.hits ? (unsigned)d.hits : 1u;
        snprintf(buf, sizeof buf,
                 "%s confidence historical record. Match evidence and RSSI trend "
                 "were not stored with this event. Recorded signal %d dBm; hit count %u.",
                 conf, (int)d.rssi, hits);
        buf[sizeof buf - 1] = 0;
        return buf;
    }

    const RssiTrend trend = detectionRssiTrend(d);
    const unsigned repeats = d.repeats ? (unsigned)d.repeats : 1u;
    if (d.rssiHistCount >= 2) {
        snprintf(buf, sizeof buf,
                 "%s confidence. Matched by %s. Seen %u time%s this visit. "
                 "Signal %d dBm, %s across %u samples (%d to %d dBm).",
                 conf, evidence, repeats, repeats == 1 ? "" : "s",
                 (int)d.rssi, rssiTrendName(trend), (unsigned)d.rssiHistCount,
                 (int)detectionRssiAt(d, 0),
                 (int)detectionRssiAt(d, (uint8_t)(d.rssiHistCount - 1)));
    } else {
        snprintf(buf, sizeof buf,
                 "%s confidence. Matched by %s. Seen %u time%s this visit. "
                 "Signal %d dBm; more samples are needed for a trend.",
                 conf, evidence, repeats, repeats == 1 ? "" : "s", (int)d.rssi);
    }
    buf[sizeof buf - 1] = 0;
    return buf;
}

}
