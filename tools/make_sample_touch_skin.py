#!/usr/bin/env python3
"""Builds a sample touch skin (.zip) to share with players as a reference.

The art is the app's own Kenney input prompts (CC0, res/drawable-nodpi/
touch_*.png), redrawn at 256 px with a coloured glow: the Xbox 360 face
colours on A B X Y, orange elsewhere. No game data is used.

The zip shows both ways a skin names its files: the face buttons have their
own names, pointed at from skin.txt; the rest are named by control id.

  tools/make_sample_touch_skin.py [out.zip]   (default out/sample_touch_skin.zip)
"""
import io
import sys
import zipfile
from pathlib import Path

from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
ART = ROOT / "android/app/src/main/res/drawable-nodpi"
SIZE = 256
ORANGE = (255, 122, 26)

# control id -> (Kenney file, glow colour, file name in the skin or None for "<id>.png")
CONTROLS = {
    "a": ("touch_button_a.png", (93, 187, 47), "face_green.png"),
    "b": ("touch_button_b.png", (226, 35, 26), "face_red.png"),
    "x": ("touch_button_x.png", (0, 114, 206), "face_blue.png"),
    "y": ("touch_button_y.png", (247, 181, 0), "face_yellow.png"),
    "lb": ("touch_lb.png", ORANGE, None),
    "rb": ("touch_rb.png", ORANGE, None),
    "lt": ("touch_lt.png", ORANGE, None),
    "rt": ("touch_rt.png", ORANGE, None),
    "back": ("touch_back.png", ORANGE, None),
    "start": ("touch_start.png", ORANGE, None),
    "ls": ("touch_stick_left.png", ORANGE, None),
    "rs": ("touch_stick_right.png", ORANGE, None),
}

SKIN_TXT = """\
# Sample touch skin for Asura's Wrath Recompiled.
# Lines are key=value; anything after # is a comment.

# The name shown in Controls > Touch controls > Skin.
name=Sample (Xbox glow)

# A control's art is <control>.png (a.png, lb.png, ls.png...), or the file
# named here. These four point at files with other names:
a=face_green.png
b=face_red.png
x=face_blue.png
y=face_yellow.png

# Controls: a b x y lb rb lt rt back start ls rs
# Leave any out: those keep the default Kenney art.
"""

README = """\
Sample touch skin - Asura's Wrath Recompiled (Android)
=======================================================

Install: Launcher > Controls > Touch controls > Skin > Import, pick this .zip.

Make your own from it:
- One PNG per control: a b x y lb rb lt rt back start ls rs
  (ls / rs are the stick knobs; the ring around them is drawn by the app).
- Square images with a transparent background. Each one is stretched to a
  square, so other shapes come out squashed. 256x256 is plenty (art of
  1024 px or more is decoded smaller).
- Name a file after its control (lb.png), or name it anything and point to
  it from skin.txt (a=face_green.png), as this sample does for A B X Y.
- Controls you leave out keep the default art: a skin of only A B X Y works.
- No pressed image: a pressed button is drawn brighter. Opacity and size
  come from the touch layout settings.
- Zip the PNGs and skin.txt, at the top of the zip or in one folder inside.
  Other files are ignored; 64 MB at most.

Art: Kenney input prompts (www.kenney.nl), CC0 / public domain, with a
glow added. Free to change and share.
"""


def styled(path: Path, colour) -> Image.Image:
    art = Image.open(path).convert("RGBA")
    inner = int(SIZE * 0.84)
    art = art.resize((inner, inner), Image.LANCZOS)
    canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    offset = (SIZE - inner) // 2
    canvas.paste(art, (offset, offset), art)
    alpha = canvas.getchannel("A")
    # Outline: the shape grown by a few pixels; glow: grown more and blurred.
    outline = alpha.filter(ImageFilter.MaxFilter(9))
    glow = alpha.filter(ImageFilter.MaxFilter(15)).filter(ImageFilter.GaussianBlur(9))
    glow = glow.point(lambda v: int(v * 0.85))
    out = Image.new("RGBA", (SIZE, SIZE), colour + (0,))
    out.putalpha(glow)
    ring = Image.new("RGBA", (SIZE, SIZE), colour + (0,))
    ring.putalpha(outline)
    out = Image.alpha_composite(out, ring)
    out = Image.alpha_composite(out, canvas)
    return out


def main() -> None:
    target = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "out/sample_touch_skin.zip"
    target.parent.mkdir(parents=True, exist_ok=True)
    folder = "Sample (Xbox glow)/"
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as z:
        for control, (source, colour, name) in CONTROLS.items():
            data = io.BytesIO()
            styled(ART / source, colour).save(data, "PNG", optimize=True)
            z.writestr(folder + (name or f"{control}.png"), data.getvalue())
        z.writestr(folder + "skin.txt", SKIN_TXT)
        z.writestr(folder + "README.txt", README)
    print(target)


if __name__ == "__main__":
    main()
