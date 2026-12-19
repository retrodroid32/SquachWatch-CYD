#!/usr/bin/env python3
"""Write <site>/boards.json from the release manifests a Pages site carries.

The fork's publish-pages.yml calls this when a release site arrives without
one. tools/mirror_pages.py (the lab job) reads the live boards.json to find
each released board's manifest and, where "sign" is set, its .sig file.
"""
import json
import sys
from pathlib import Path


def build(site: Path) -> dict:
    boards = []
    for m in sorted(site.glob("manifest-*.json")):
        env = m.name[len("manifest-"):-len(".json")]
        if env.startswith("lab-") or env == "lab-index":
            continue
        boards.append({
            "id": env,
            "manifest": m.name,
            "release": True,
            "sign": (site / f"{env}-firmware.sig").is_file(),
        })
    if not boards:
        raise SystemExit(f"{site}: no release manifests to list")
    return {"schema": 1, "boards": boards}


if __name__ == "__main__":
    site = Path(sys.argv[1])
    data = build(site)
    (site / "boards.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print("boards.json: %d boards (%s)" % (len(data["boards"]), " ".join(b["id"] for b in data["boards"])))
