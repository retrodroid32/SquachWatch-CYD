// Evidence kinds (fork extra): the short tags the LOG prints and the names
// MORE INFO uses, and that a fresh Detection starts with none.
#include "state.h"
#include "test_util.h"
#include <cstring>

int main() {
    suite("Detection evidence kinds");
    Detection d{};
    ck("a new row has no evidence", d.evidence == EvidenceKind::UNKNOWN && d.evidenceCode == 0);
    ck("unknown has no tag", evidenceKindShortName(EvidenceKind::UNKNOWN)[0] == 0);
    ck("unknown has no name", evidenceKindName(EvidenceKind::UNKNOWN)[0] == 0);
    ck("Find My tag", std::strcmp(evidenceKindShortName(EvidenceKind::BLE_FINDMY), "FINDMY") == 0);
    ck("OUI tag", std::strcmp(evidenceKindShortName(EvidenceKind::WIFI_OUI), "OUI") == 0);
    ck("Remote ID tag", std::strcmp(evidenceKindShortName(EvidenceKind::WIFI_REMOTEID), "RID") == 0);
    bool all = true;
    for (uint8_t k = 1; k <= (uint8_t)EvidenceKind::WIFI_DEAUTH; k++) {
        const EvidenceKind e = (EvidenceKind)k;
        if (!evidenceKindName(e)[0] || !evidenceKindShortName(e)[0]) all = false;
        if (std::strlen(evidenceKindShortName(e)) > 7) all = false;   // fits the LOG row
    }
    ck("every kind has a name and a short tag of 7 or fewer", all);
    return report();
}
