#!/usr/bin/env python3
"""Measured recovery gate, in addition to the unchanged 8192-byte OTA gate.
Reference: R16.1.14 exact CI firmware log, job 141019931080.
Never substitute ELF section estimates or adjust the flash partition.
"""
from pathlib import Path
from check_app_image_sizes import ota_app_slots, MIN_HEADROOM
BASELINE = {
    "cyd": 1973888,
    "cyd-ili9341": 1974096,
    "cyd32-st7798": 1973472,
    "cyd-fast": 1973968,
    "cyd-ili9341-fast": 1974160,
    "cyd32-st7798-fast": 1973552,
}
TARGET = 65536
SLOT = 1982464

def verify(root):
    failures = []
    for env, before in BASELINE.items():
        folder = root / env
        after = (folder / "firmware.bin").stat().st_size
        slots = ota_app_slots((folder / "partitions.bin").read_bytes())
        # Require the same exact dual-OTA layout, not a larger partition.
        if [(s[0],s[1],s[2]) for s in slots] != [("app0",0x10000,0x1f0000),("app1",0x200000,0x1e4000)]:
            failures.append(f"{env}: partition layout changed")
            continue
        saved = before-after
        free = SLOT-after
        print(f"{env}: before={before:,} after={after:,} recovered={saved:,} free={free:,}")
        if saved < TARGET or free < MIN_HEADROOM:
            failures.append(f"{env}: {saved:,} recovered; require {TARGET:,} and {MIN_HEADROOM:,} free")
    if failures:
        raise SystemExit("\n".join(failures))
    print("PASS: every classic CYD target recovered at least 65,536 bytes without partition changes")

if __name__ == "__main__":
    verify(Path(".pio/build"))
