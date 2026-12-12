#include "sd_pending.h"
#include "test_util.h"
#include <cstring>
int main() {
    SdPending::Queue q; SdPending::Batch b;
    suite("SD queue preserves file and schema boundaries");
    ck("first", q.push("/day1.log", SdPending::DAILY, "a\n", 2));
    ck("second", q.push("/day1.log", SdPending::DAILY, "b\n", 2));
    ck("next day", q.push("/day2.log", SdPending::DAILY, "c\n", 2));
    ck("first batch", q.take(b) && b.rows == 2 && b.len == 4 &&
       !strcmp(b.path, "/day1.log") && !memcmp(b.data, "a\nb\n", 4));
    ck("next batch", q.take(b) && b.rows == 1 && b.len == 2 &&
       !strcmp(b.path, "/day2.log"));
    ck("empty", !q.take(b));
    char row[210] = {};
    ck("bounded first", q.push("/evidence.log", SdPending::EVIDENCE, row, sizeof row));
    ck("bounded second", q.push("/adv.log", SdPending::ADVERT, row, sizeof row));
    ck("full rejects without mutation", !q.push("/x", SdPending::DAILY, "x", 1) && q.rows() == 2);
    ck("clear counts records", q.clear() == 2 && q.used() == 0);
    ck("reuse", q.push("/x", SdPending::DAILY, "x", 1) && q.take(b) && b.rows == 1);
    ck("enqueue delete candidate", q.push("/a", SdPending::DAILY, "1", 1));
    ck("enqueue surviving record", q.push("/b", SdPending::DAILY, "2", 1));
    ck("enqueue second delete candidate", q.push("/a", SdPending::DAILY, "3", 1));
    ck("erase exact path", q.erase("/a") == 2 && q.rows() == 1);
    ck("unrelated file survives", q.take(b) && !strcmp(b.path, "/b") && b.len == 1 && b.data[0] == '2');
    ck("deleted path not replayed", !q.take(b));
    return report();
}
