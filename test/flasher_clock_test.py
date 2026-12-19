#!/usr/bin/env python3
"""The web flasher's SET TIME & ZONE, against the board's console replies.

ZONE must go before TIME: the board prints "[clock] set to" in the zone it
has at that moment (UTC on a fresh install), so TIME first showed a time
hours off. And the [zone] reply ends with "(clock)" as it stood before TIME
arrived, so the page keeps only the zone name from it -- which only works
if no zone name contains "(".
"""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
flasher = (root / "web-flasher" / "index.html").read_text(encoding="utf-8")
clock = (root / "src" / "clock.cpp").read_text(encoding="utf-8")

send = re.search(r"var lines = '\\n(\w+) [^;]*?'\\n(\w+) ", flasher)
assert send, "SET TIME & ZONE send line not found"
assert send.groups() == ("ZONE", "TIME"), f"flasher sends {send.groups()}; ZONE must precede TIME"

table = re.search(r"static const Zone ZONES\[\]\s*=\s*\{(.*?)\n\};", clock, re.S)
assert table, "zone table not found in clock.cpp"
names = re.findall(r'\{\s*"([^"]+)"\s*,', table.group(1))
assert names, "no zone names parsed"
assert not any("(" in n for n in names), "a zone name contains '('"

# The page's own reply parsing, run on what the board really prints.
zone_re = re.search(r"var gotZone\s*=\s*/(.+?)/\.exec", flasher)
assert zone_re, "gotZone pattern not found"
pat = re.compile(zone_re.group(1).replace("\\/", "/"))
for name in names:
    reply = f"[zone] {name} (12:00 AM)\r\n[clock] set to 7:03 PM\r\n"
    m = pat.search(reply)
    assert m and m.group(1) == name, f"{name!r} parsed as {m.group(1) if m else None!r}"
for word in ("[clock] refused", "[zone] unknown"):
    assert f"indexOf('{word}')" in flasher, f"the page does not report {word!r}"

print(f"PASS: ZONE before TIME, {len(names)} zone names parse cleanly, refusals reported")
