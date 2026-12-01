#!/usr/bin/env python3
"""Flash room per board: each firmware.bin against its own OTA slot.

    python3 tools/size_report.py cyd cyd-ili9341 cyd32-st7798 ...

Reads .pio/build/<env>/partitions.bin for the size of the app slot the image
is written to (the smallest OTA slot, or factory when there is none), so a board on a bigger
table is measured against its own room. Prints a Markdown table (to the job
summary when GITHUB_STEP_SUMMARY is set) and fails if any board has less
than --reserve bytes left: an image that fills its slot cannot take the next
fix over the air.
"""
import argparse
import os
import struct
import sys
from pathlib import Path


def app_slot(partitions: bytes) -> int:
    ota = []
    factory = 0
    for i in range(0, len(partitions) - 31, 32):
        magic, ptype, sub, _off, size = struct.unpack_from("<HBBII", partitions, i)
        if magic != 0x50AA:
            break
        if ptype == 0 and 0x10 <= sub <= 0x1F:
            ota.append(size)
        if ptype == 0 and sub == 0x00:
            factory = size
    if ota:
        return min(ota)
    if factory:
        return factory
    raise ValueError("no app partition")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("envs", nargs="+")
    ap.add_argument("--reserve", type=int, default=8192, help="bytes that must stay free (default 8 KiB)")
    ap.add_argument("--build-dir", default=".pio/build")
    a = ap.parse_args()

    rows, bad = [], []
    for env in a.envs:
        d = Path(a.build_dir) / env
        fw, pt = d / "firmware.bin", d / "partitions.bin"
        if not fw.exists() or not pt.exists():
            rows.append(f"| {env} | not built | | | |")
            bad.append(env)
            continue
        used, slot = fw.stat().st_size, app_slot(pt.read_bytes())
        free = slot - used
        ok = free >= a.reserve
        if not ok:
            bad.append(env)
        rows.append(f"| {env} | {used:,} | {slot:,} | {free:,} | {'ok' if ok else 'UNDER RESERVE'} |")

    out = ["| Board | Image (B) | Slot (B) | Free (B) | ≥ reserve |", "|---|---:|---:|---:|---|", *rows]
    text = "\n".join(out) + "\n"
    print(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as f:
            f.write(f"### Flash room (reserve {a.reserve:,} B)\n\n{text}\n")
    if bad:
        print(f"::error::under the {a.reserve} B reserve or missing: {', '.join(bad)}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
