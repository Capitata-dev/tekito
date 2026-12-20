#!/usr/bin/env python3
"""Draws the text mode icons (assets/icons/text-*.ico) for the taskbar's
"mode as text" setting: JA, Mix, EN over Auto, and EN, in M PLUS 1
(assets/fonts, weight 400), dark text for a light taskbar and white for a
dark one.

At 16 px "EN" over "Auto" is too small to read, so Auto is "Auto" alone
there. Needs Pillow.

  python scripts/build-text-mode-icons.py
"""

from __future__ import annotations

import io
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from importlib import import_module

write_ico = import_module("build-mode-icons").write_ico

ICONS = ROOT / "assets" / "icons"
FONT = ROOT / "assets" / "fonts" / "MPLUS1-wght.ttf"
WEIGHT = 400
SIZES = [16, 20, 24, 32, 40, 48, 64, 256]
# Name: top line, bottom line (None for one line).
LABELS = {
    "text-japanese": ("JA", None),
    "text-mixed": ("Mix", None),
    "text-auto": ("EN", "Auto"),
    "text-direct": ("EN", None),
}
COLORS = {"": (26, 26, 26), "-dark": (255, 255, 255)}


def font(px: int) -> ImageFont.FreeTypeFont:
    loaded = ImageFont.truetype(str(FONT), px)
    loaded.set_variation_by_axes([WEIGHT])
    return loaded


def fit(text: str, width: int, height: int) -> ImageFont.FreeTypeFont:
    """The largest size whose ink fits in width x height."""
    for px in range(height * 2, 3, -1):
        loaded = font(px)
        left, top, right, bottom = loaded.getbbox(text)
        if right - left <= width and bottom - top <= height:
            return loaded
    return font(4)


def draw(size: int, top: str, bottom: str | None, color: tuple[int, int, int]) -> bytes:
    if bottom is not None and size <= 16:
        top, bottom = bottom, None
    mask = Image.new("L", (size, size), 0)
    pen = ImageDraw.Draw(mask)
    if bottom is None:
        face = fit(top, size, round(size * 0.62))
        left, upper, right, lower = face.getbbox(top)
        pen.text((round((size - (right - left)) / 2 - left), round((size - (lower - upper)) / 2 - upper)), top,
                 font=face, fill=255)
    else:
        faces = fit(top, size, round(size * 0.44)), fit(bottom, size, round(size * 0.40))
        boxes = [face.getbbox(text) for face, text in zip(faces, (top, bottom))]
        heights = [box[3] - box[1] for box in boxes]
        gap = max(1, size // 12)
        y = (size - (heights[0] + gap + heights[1])) // 2
        for face, text, box in zip(faces, (top, bottom), boxes):
            pen.text((round((size - (box[2] - box[0])) / 2 - box[0]), y - box[1]), text, font=face, fill=255)
            y += box[3] - box[1] + gap
    image = Image.new("RGBA", (size, size), color + (0,))
    image.putalpha(mask)
    out = io.BytesIO()
    image.save(out, "PNG")
    return out.getvalue()


def main() -> int:
    for name, (top, bottom) in LABELS.items():
        for suffix, color in COLORS.items():
            path = ICONS / f"{name}{suffix}.ico"
            write_ico(path, [(size, draw(size, top, bottom, color)) for size in SIZES])
            print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
