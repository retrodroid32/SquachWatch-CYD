#!/usr/bin/env python3
"""Add this build's lab boards to a mirrored copy of the live flasher site.

The LAB branch's release run (release-flasher.yml, job lab-branch) first
mirrors the live Pages site byte for byte (tools/mirror_pages.py), then runs
this. It only ever ADDS files whose names start with "lab-" or
"manifest-lab-", and adds their manifests to the ?lab=1 picker in index.html.
Every released file and the public picker stay exactly as they were live.

With --page, the fork's own flasher page (web-flasher/index.html) replaces
the live one. Its board list stays on the released manifests (the plain URL
installs the public release); ?lab=1 swaps each for this build's lab one.

Each lab board carries its own bootloader, partition table and otadata
under lab- names, so a lab install never borrows a released board's files.
"""
from __future__ import annotations

import argparse
import json
import shutil
from pathlib import Path

# build env -> (lab id the picker lists, chip, name). The ids the fork's LAB
# already used are kept, so the picker entries a tester knows still work.
BOARDS = [
    # The classic CYDs on the updater layout (TRIAL-41 on): the -next twins,
    # under the lab ids they always had.
    ("cyd-std-next",      "cyd",                "ESP32",    'CYD 2.8" (ST7789)'),
    ("cyd-ili9341-next",  "cyd-ili9341",        "ESP32",    'CYD 2.8" (ILI9341)'),
    ("cyd32-st7798-next", "cyd32-st7798",       "ESP32",    'CYD 3.2" resistive (ST7798)'),
    # The 2.8" at 40 MHz only: at 80 its screen tore and touch went astray.
    ("freenove-s3-40mhz", "freenove-s3",        "ESP32-S3", 'Freenove 2.8" (ESP32-S3)'),
    ("freenove-s3-35-40", "freenove35-st77922", "ESP32-S3", 'Freenove 3.5" (40 MHz)'),
    ("freenove-s3-35",    "freenove-s3-35",     "ESP32-S3", 'Freenove 3.5" (80 MHz)'),
    ("tdeck-plus",        "tdeck-plus",         "ESP32-S3", "LilyGo T-Deck Plus"),
]


# release manifest the page lists -> lab id built here
PAGE_MAP = {
    "manifest-cyd.json":               "cyd",
    "manifest-cyd-ili9341.json":       "cyd-ili9341",
    "manifest-cyd32-st7798.json":      "cyd32-st7798",
    "manifest-cyd-std-next.json":      "cyd",            # v1.25.0 on: the picker lists the updater-layout twins
    "manifest-cyd-ili9341-next.json":  "cyd-ili9341",
    "manifest-cyd32-st7798-next.json": "cyd32-st7798",
    "manifest-freenove-s3-40mhz.json": "freenove-s3",
    "manifest-freenove-s3-35-40.json": "freenove35-st77922",
    "manifest-freenove-s3-35.json":    "freenove-s3-35",
    "manifest-tdeck-plus.json":        "tdeck-plus",
}


# The -next twin's manifest -> the two-slot one the page listed before v1.25.0.
TWO_SLOT = {
    "manifest-cyd-std-next.json":      "manifest-cyd.json",
    "manifest-cyd-ili9341-next.json":  "manifest-cyd-ili9341.json",
    "manifest-cyd32-st7798-next.json": "manifest-cyd32-st7798.json",
}


def install_page(site: Path, page: Path, ids: list[str]) -> None:
    """The fork's page, still listing the RELEASED manifests: the plain URL
    installs the public release. Its labMap block gets release -> lab, which
    the page applies only on ?lab=1."""
    html = page.read_text(encoding="utf-8")
    lab_map = {}
    for rel, lab_id in PAGE_MAP.items():
        if lab_id not in ids:
            raise SystemExit(f"the page lists {rel} but this build made no {lab_id}")
        if not (site / rel).is_file():
            # The -next twins are listed from v1.25.0 on; until a release has
            # put them on the live site there is nothing of theirs to swap.
            # The page then lists the two-slot build it had before, so the plain
            # URL keeps installing what the live site has.
            if "-next" in rel:
                html = html.replace("./" + rel, "./" + TWO_SLOT[rel])
                continue
            raise SystemExit(f"the live site has no {rel}: the plain page would list a board it cannot install")
        lab_map["./" + rel] = "./manifest-lab-" + lab_id + ".json"
    empty = '<script type="application/json" id="labMap">{}</script>'
    if html.count(empty) != 1:
        raise SystemExit("the page has no empty labMap block; refusing to publish it")
    html = html.replace(empty, '<script type="application/json" id="labMap">'
                        + json.dumps(lab_map) + "</script>")
    (site / "index.html").write_text(html, encoding="utf-8")


def add_to_picker(site: Path, ids: list[str]) -> None:
    page = site / "index.html"
    html = page.read_text(encoding="utf-8")
    start = html.find("function addLabOptions()")
    end = html.find("].forEach(function (path)", start)
    if start < 0 or end < 0 or end - start > 3000:
        raise SystemExit("LAB picker array not found in the live index.html; refusing to edit it")
    for board in ids:
        entry = "'./manifest-lab-" + board + ".json'"
        if entry in html[start:end]:
            continue
        html = html[:end] + ", " + entry + html[end:]
        end += len(", " + entry)
    page.write_text(html, encoding="utf-8")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--site", required=True, type=Path)
    ap.add_argument("--build", required=True, type=Path, help=".pio/build")
    ap.add_argument("--updater-build", type=Path, help=".pio/updater: the updaters of the -next envs")
    ap.add_argument("--otadata", required=True, type=Path, help="the framework's boot_app0.bin")
    ap.add_argument("--label", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--page", type=Path, help="flasher page to publish in place of the live one")
    a = ap.parse_args()

    for f in ("index.html", "boards.json", "versions.json", "update/index.html", "emulator/index.html"):
        if not (a.site / f).is_file():
            raise SystemExit(f"mirrored site is missing {f}; refusing to publish a partial site")

    added = []
    for env, lab_id, chip, name in BOARDS:
        src = a.build / env
        if not (src / "firmware.bin").is_file():
            raise SystemExit(f"no build for {env}")
        parts = []
        # The updater layout (partitions_updater.csv): the updater at 0x10000,
        # SquachWatch at 0x110000.
        upd = env.endswith("-next")
        files = [
            ("bootloader", 0x1000 if chip == "ESP32" else 0x0, src / "bootloader.bin"),
            ("partitions", 0x8000, src / "partitions.bin"),
            ("otadata",    0xE000, a.otadata),
        ]
        if upd:
            u = (a.updater_build or Path(".pio/updater")) / env / "firmware.bin"
            if not u.is_file():
                raise SystemExit(f"no updater build for {env}")
            files += [("updater", 0x10000, u), ("firmware", 0x110000, src / "firmware.bin")]
        else:
            files += [("firmware", 0x10000, src / "firmware.bin")]
        for kind, offset, path in files:
            out = f"lab-{lab_id}-{kind}.bin"
            shutil.copyfile(path, a.site / out)
            # The build's version on the URL: the file names are the same
            # every trial, and a browser or the Pages cache that still had
            # the last trial's firmware.bin flashed THAT under a page saying
            # the new trial (TRIAL-23's CYD kept TRIAL-22's SD code).
            parts.append({"path": f"{out}?v={a.version}", "offset": offset})
        manifest = {
            "name": f"LAB {a.label} -- SquachWatch-CYD ({name})",
            "version": a.version,
            "funding_url": "https://talkingsasquach.com",
            "new_install_prompt_erase": True,
            "builds": [{"chipFamily": chip, "parts": parts}],
        }
        out = a.site / f"manifest-lab-{lab_id}.json"
        out.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        added.append(lab_id)
    if a.page:
        install_page(a.site, a.page, added)
    else:
        add_to_picker(a.site, added)
    print("lab boards added:", ", ".join(added), "as", a.version)


if __name__ == "__main__":
    main()
