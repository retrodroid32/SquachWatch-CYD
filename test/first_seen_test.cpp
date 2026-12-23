// SquachWatch-CYD (fork, from PR #230) -- a device that comes back keeps its
// first sighting. firstSeen moves to the return (the alert and the spam watch
// measure the visit from it); firstSightingMs() still says when it was first
// heard, to the minute, which is what the LOG and the alert card show.
#include "test_util.h"
#include "state.h"
#include <cstring>
#include <cstddef>

int main() {
    suite("First sighting kept across returns");
    {
        Detection d;
        memset(&d, 0, sizeof d);
        d.firstSeen = d.lastSeen = 60000u;                  // heard at 1 min
        ck("a new row: first sighting is firstSeen", firstSightingMs(d) == 60000u);
        detectionRevisit(d, 60000u + 30u * 60000u + 5000u); // back 30 min 5 s later
        ck("the visit starts at the return", d.firstSeen == 60000u + 30u * 60000u + 5000u);
        ck("the first sighting stays, to the minute", firstSightingMs(d) == 60000u + 5000u);
        detectionRevisit(d, d.firstSeen + 10u * 60000u);    // and again 10 min later
        ck("minutes add up over returns", d.firstAgoMin == 40);
        ck("still about the original minute", firstSightingMs(d) / 60000u == 1u);
    }
    {
        Detection d;
        memset(&d, 0, sizeof d);
        d.firstSeen = 0;
        d.firstAgoMin = 0xFFF0;
        detectionRevisit(d, 3600000u);                      // an hour on: saturates, no wrap
        ck("held at the top, not wrapped", d.firstAgoMin == 0xFFFF);
    }
    {
        Detection d;
        memset(&d, 0, sizeof d);
        d.restored = 1;
        d.firstSeen = 1789430400u;                          // a black-box row: wall-clock seconds
        ck("a kept row is left as it is", firstSightingMs(d) == 1789430400u);
        detectionRevisit(d, 5000u);
        ck("on its return it is this boot's sighting", d.firstAgoMin == 0 && d.firstSeen == 5000u);
    }
    {
        // The field lives in what was padding: the row did not grow.
        ck("Detection's firstAgoMin sits in padding", offsetof(Detection, firstAgoMin) + 2 <= offsetof(Detection, lastAlertMs));
    }
    return report();
}
