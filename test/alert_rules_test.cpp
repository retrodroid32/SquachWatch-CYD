// ALERT RULES (alert_rules.h): stored rules read back safely, and the
// per-device cooldown.
#include "test_util.h"
#include "alert_rules.h"

using namespace AlertRules;

int main() {
    suite("A stored rule that does not read is the default, never silence");
    {
        const Rule ok = { F_ALERT, 1, 2, 3 };
        const Rule r = sanitize(ok);
        ck("a good rule reads back as it was", r.flags == F_ALERT && r.minConf == 1 && r.minRepeats == 2 && r.cooldownIx == 3);
        ck("an odd repeat count becomes 1, the rest kept", sanitize({ F_ALERT, 1, 4, 3 }).minRepeats == 1 && sanitize({ F_ALERT, 1, 4, 3 }).cooldownIx == 3);
        const Rule junk[] = { { 0xFF, INHERIT, 1, 0 }, { F_ALERT, 7, 1, 0 }, { F_ALERT, INHERIT, 1, COOLDOWN_N } };
        bool allDefault = true;
        for (const Rule& j : junk) {
            const Rule s = sanitize(j);
            allDefault = allDefault && s.flags == DEFAULT_RULE.flags && s.minConf == DEFAULT_RULE.minConf &&
                         s.cooldownIx == DEFAULT_RULE.cooldownIx;
        }
        ck("bad flags, confidence or cooldown come back as the default", allDefault);
        ck("and the default alerts and wakes", (DEFAULT_RULE.flags & F_ALERT) && (DEFAULT_RULE.flags & F_WAKE));
    }

    suite("A cooldown holds one device of one type, nothing else");
    {
        Cooldown c;
        const uint8_t a[6] = { 1, 2, 3, 4, 5, 6 }, b[6] = { 1, 2, 3, 4, 5, 7 };
        ck("never seen: ready", c.ready(a, 6, 60, 1000));
        c.note(a, 6, 1000);
        ck("inside a minute: held", !c.ready(a, 6, 60, 1000 + 59999));
        ck("at the minute: ready", c.ready(a, 6, 60, 1000 + 60000));
        ck("another device is not held", c.ready(b, 6, 60, 2000));
        ck("the same device as another type is not held", c.ready(a, 12, 60, 2000));
        ck("a cooldown of OFF never holds", c.ready(a, 6, 0, 1001));
        c.note(a, 6, 0xFFFFFF00u);
        ck("across millis() wrap it still counts", !c.ready(a, 6, 30, 0x00000100u) && c.ready(a, 6, 1, 0x00000400u));
    }

    suite("Seventeen devices: the oldest gives its slot up");
    {
        Cooldown c;
        uint8_t m[17][6] = {};
        for (int i = 0; i < 17; i++) { m[i][5] = (uint8_t)i; c.note(m[i], 1, 1000u + (uint32_t)i); }
        ck("the newest sixteen are held", !c.ready(m[16], 1, 60, 2000) && !c.ready(m[1], 1, 60, 2000));
        ck("the oldest is ready again", c.ready(m[0], 1, 60, 2000));
    }
    return report();
}
