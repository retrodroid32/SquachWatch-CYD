#!/usr/bin/env python3
"""The fork's README pictures, from the emulator.

    make -C sim && python3 sim/make_fork_gallery.py

Writes into docs/:
  backgrounds-s3.png   the four S3 backgrounds (WATERFALL, SERVER ROOM, ARCADE, PIPES)
  spectrum.gif         SPECTRUM's four looks, moving
  serious.png          SERIOUS MODE's three looks and the first-boot question
  squad-mail.png       a squad message in NEWSROOM's news bar

All at 320x240, the Freenove 2.8" panel. The date is pinned to September
so no Santa hats or snow get in (SQUACH_EPOCH, SQUACHSIM_XMAS=2).
"""
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
SIM = os.path.join(HERE, "squachsim")
DOCS = os.path.join(HERE, "..", "docs")
W, H = 320, 240
PAD, GAP, LABEL = 6, 6, 19
BG = (10, 8, 16)
INK = (170, 165, 190)

ENV = dict(os.environ, SQUACH_EPOCH="1789396740", SQUACHSIM_XMAS="2")


def font():
    for f in ("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
              "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"):
        if os.path.exists(f):
            return ImageFont.truetype(f, 12)
    return ImageFont.load_default()


def shot(tmp, name, screen, *args, env=None, frames=90):
    out = os.path.join(tmp, name + ".png")
    e = dict(ENV, **(env or {}))
    subprocess.run([SIM, screen, out, "--size", f"{W}x{H}", "--frames", str(frames), *args],
                   env=e, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return Image.open(out).convert("RGB")


def film(tmp, name, screen, n, *args, env=None, frames=90):
    base = os.path.join(tmp, name + ".png")
    e = dict(ENV, **(env or {}))
    subprocess.run([SIM, screen, base, "--size", f"{W}x{H}", "--frames", str(frames), "--sequence", str(n), *args],
                   env=e, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return [Image.open(os.path.join(tmp, f"{name}_{i:04d}.png")).convert("RGB") for i in range(n)]


def sheet(cells, cols, path):
    """cells: [(image, label)]. A dark sheet, labels under each panel."""
    rows = (len(cells) + cols - 1) // cols
    sw = PAD * 2 + cols * W + (cols - 1) * GAP
    sh = PAD + rows * (H + LABEL) + (rows - 1) * GAP
    im = Image.new("RGB", (sw, sh), BG)
    d = ImageDraw.Draw(im)
    f = font()
    for i, (cell, label) in enumerate(cells):
        x = PAD + (i % cols) * (W + GAP)
        y = PAD + (i // cols) * (H + LABEL + GAP)
        im.paste(cell, (x, y))
        d.text((x, y + H + 3), label, fill=INK, font=f)
    im.save(path)
    print("wrote", os.path.relpath(path))


def gif(frames, path, ms=66):
    pal = [f.quantize(colors=255, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE) for f in frames]
    pal[0].save(path, save_all=True, append_images=pal[1:], duration=ms, loop=0, optimize=False, disposal=1)
    print("wrote", os.path.relpath(path), f"({os.path.getsize(path) // 1024} KB, {len(frames)} frames)")


def main():
    if not os.path.exists(SIM):
        sys.exit("build the emulator first: make -C sim")
    tmp = tempfile.mkdtemp()
    try:
        # The S3 backgrounds (Settings::Background 13..16).
        bgs = [(13, "waterfall"), (14, "server room"), (15, "arcade"), (16, "pipes")]
        sheet([(shot(tmp, f"bg{b}", "clear", "--bg", str(b), frames=300), lab) for b, lab in bgs], 2,
              os.path.join(DOCS, "backgrounds-s3.png"))

        # SPECTRUM: each look on the band it shows off best. 'm' steps the
        # look, pressed at frame 460 (main_sim.cpp), so warm up past it.
        looks = [("", "wifi", "SIGNAL CITY"), ("m", "wifi", "SCANNER"),
                 ("mm", "camera", "BUG SWEEP"), ("mmm", "wifi", "SURF REPORT")]
        clip = []
        for keys, band, _label in looks:
            env = {"SQUACHSIM_SPECTRUM": band, "SQUACHSIM_SPECKEYS": keys}
            fr = film(tmp, "spec" + (keys or "0"), "spectrum", 40, env=env, frames=480)
            clip += fr
        gif(clip, os.path.join(DOCS, "spectrum.gif"))

        # SERIOUS MODE: its three looks, and the question at first boot.
        cells = [(shot(tmp, f"ser{l}", "clear", env={"SQUACHSIM_SERIOUS": str(l)}), lab)
                 for l, lab in ((0, "colors: FIELD"), (1, "colors: NIGHT RED"), (2, "colors: DAYLIGHT"))]
        cells.append((shot(tmp, "ask", "ask"), "first boot"))
        sheet(cells, 2, os.path.join(DOCS, "serious.png"))

        # Squad mail in the news bar: one message, mid-show.
        mail = shot(tmp, "mail", "signal", "--msgs", frames=600,
                    env={"SQUACHSIM_MAILAT": "1500:RIDGE:FLOCK CAM ON MAIN ST. HEADS UP"})
        mail.save(os.path.join(DOCS, "squad-mail.png"))
        print("wrote docs/squad-mail.png")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
