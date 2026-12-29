#!/usr/bin/env python3
"""Fork: a finishing pass over the 3D Squachy (src/squachy_star_art.h).

The pictures come from upstream's Blender scene, which isn't in this repo, cut
down to 32 RGB332 colors. That leaves his fur grainy (lone pixels of a shade
different from all around them) and his browns orange, since RGB332 has only
eight reds and four blues. This pass:

- clears the grain: a fur or face pixel matching at most one of its
  neighbours takes their commonest shade (twice over), so lone specks go and
  the shading the render had stays;
- gives the plain look its own RGB565 palette (PAL565): the same browns and
  golds, but evenly spaced, which RGB332 can't do (its steps jump from
  maroon to orange). Outfits keep their own palettes.

It runs once: the header it writes says so, and a second run stops.
    python3 tools/refine_star.py [--preview out.png]
"""
import re, sys
from pathlib import Path

HDR = Path(__file__).resolve().parent.parent / "src" / "squachy_star_art.h"
FUR = {1, 2, 3, 4, 5, 6, 19, 22}
FACE = {7, 8, 9, 16, 17}
# The plain look's colors where RGB332 was far off, RGB888; the rest are as cut.
NEW = {1: (40, 8, 0), 2: (76, 36, 6), 3: (112, 46, 10), 4: (150, 80, 22), 5: (186, 114, 40),
       6: (220, 150, 90), 19: (184, 144, 92), 22: (36, 30, 8),
       7: (255, 214, 110), 8: (250, 180, 96), 9: (255, 222, 172)}


def arr(s, name):
    m = re.search(r"\b" + name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", s, re.S)
    return [int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", m.group(1))]


def rgb332(c):
    return ((c >> 5 & 7) * 255 // 7, (c >> 2 & 7) * 255 // 7, (c & 3) * 255 // 3)


def to565(r, g, b):
    return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)


def decode(s):
    cw, ch, fr = (int(re.search(name + r"\s*=\s*(\d+)", s).group(1)) for name in ("CW", "CH", "FRAMES"))
    base, row, runs = arr(s, "BASE"), arr(s, "ROW"), arr(s, "RUNS")
    frames = []
    for f in range(fr):
        im = [[0] * cw for _ in range(ch)]
        for v in range(ch):
            p = base[f] + row[f * ch + v]
            if f * ch + v + 1 < fr * ch and v + 1 < ch: e = base[f] + row[f * ch + v + 1]
            elif f + 1 < fr: e = base[f + 1]
            else: e = len(runs)
            x = 0
            while p < e and x < cw:
                c, l = runs[p] >> 3, (runs[p] & 7) + 1
                for _ in range(l):
                    if x < cw: im[v][x] = c; x += 1
                p += 1
        frames.append(im)
    return cw, ch, frames


def despeckle(im, group, passes, keep):
    h, w = len(im), len(im[0])
    for _ in range(passes):
        out = [r[:] for r in im]
        for y in range(1, h - 1):
            for x in range(1, w - 1):
                c = im[y][x]
                if c not in group: continue
                nb = [im[y + dy][x + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1) if (dy or dx)]
                nb = [n for n in nb if n in group]
                if len(nb) < 6 or sum(n == c for n in nb) > keep: continue
                count = {}
                for n in nb: count[n] = count.get(n, 0) + 1
                out[y][x] = max(count, key=count.get)
        im = out
    return im


def encode(frames, cw, ch):
    base, row, runs = [], [], []
    for im in frames:
        base.append(len(runs))
        start = len(runs)
        for v in range(ch):
            row.append(len(runs) - start)
            r = im[v]
            last = max((i for i, c in enumerate(r) if c), default=-1)
            x = 0
            while x <= last:
                c, l = r[x], 1
                while x + l <= last and r[x + l] == c and l < 8: l += 1
                runs.append(c << 3 | (l - 1))
                x += l
    return base, row, runs


def block(name, typ, vals, per=24):
    lines = [",".join(str(v) for v in vals[i:i + per]) + "," for i in range(0, len(vals), per)]
    return f"const {typ} {name}[{len(vals)}] = {{\n    " + "\n    ".join(lines) + "\n};\n"


def main():
    s = HDR.read_text()
    if "PAL565" in s:
        sys.exit("squachy_star_art.h is already refined; this pass runs once")
    cw, ch, frames = decode(s)
    frames = [despeckle(despeckle(im, FUR, 2, 1), FACE, 2, 1) for im in frames]
    base, row, runs = encode(frames, cw, ch)
    assert max(row) < 65536
    pal = arr(s, "PAL")
    p565 = [to565(*NEW.get(i, rgb332(pal[i]))) for i in range(32)]
    head = s[:s.index("const uint32_t BASE")]
    head = head.replace("Do not edit by hand.",
                        "Do not edit by hand.\n// Fork: then tools/refine_star.py (grain cleared, PAL565 for the plain look).")
    head = re.sub(r"(const uint8_t PAL\[32\].*\n)",
                  r"\1const uint16_t PAL565[32] = { " + ", ".join(f"0x{c:04X}" for c in p565) +
                  " };   // fork: the plain look's own colors, RGB565\n", head)
    out = head + block("BASE", "uint32_t", base, 13) + block("ROW", "uint16_t", row) + \
        block("RUNS", "uint8_t", runs, 64) + "}  // namespace Star\n"
    HDR.write_text(out)
    print(f"RUNS {len(arr(s, 'RUNS'))} -> {len(runs)} bytes")


if __name__ == "__main__":
    main()
