#!/usr/bin/env python3
"""Draws the text mode icons (assets/icons/text-*.ico) for the taskbar's
"mode as text" setting: JA, Mix, EN over Auto, and EN, in M PLUS 1
(assets/fonts, weight 400), dark text for a light taskbar and white for a
dark one.

Every line is as tall as its share of the icon; one too wide for it (Mix,
Auto) is made a little smaller and narrowed the rest of the way, at most to
NARROWEST of its width. At 16 px "EN" over
"Auto" is too small to read, so Auto is "Auto" alone there. Needs Pillow.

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
NARROWEST = 0.8


def font(px: int) -> ImageFont.FreeTypeFont:
    loaded = ImageFont.truetype(str(FONT), px)
    loaded.set_variation_by_axes([WEIGHT])
    return loaded


def line(text: str, width: int, height: int) -> Image.Image:
    """The text's ink as a mask: the largest size whose capitals fit
    `height` and whose ink, narrowed at most to NARROWEST, fits `width`;
    narrowed to `width` when wider."""
    face = font(4)
    for px in range(height * 2, 3, -1):
        face = font(px)
        top, bottom = face.getbbox("EN")[1::2]
        left, right = face.getbbox(text)[0::2]
        if bottom - top <= height and (right - left) * NARROWEST <= width:
            break
    left, top, right, bottom = face.getbbox(text)
    mask = Image.new("L", (right - left, bottom - top), 0)
    ImageDraw.Draw(mask).text((-left, -top), text, font=face, fill=255)
    if mask.width > width:
        # Narrowed only: the rows stay as hinted.
        mask = mask.resize((width, mask.height), Image.LANCZOS)
    return mask


def draw(size: int, top: str, bottom: str | None, color: tuple[int, int, int]) -> bytes:
    if bottom is not None and size <= 16:
        top, bottom = bottom, None
    mask = Image.new("L", (size, size), 0)
    if bottom is None:
        lines = [line(top, size, round(size * 0.62))]
    else:
        lines = [line(top, size, round(size * 0.40)), line(bottom, size, round(size * 0.36))]
    gap = max(1, size // 12)
    y = (size - sum(part.height for part in lines) - gap * (len(lines) - 1)) // 2
    for part in lines:
        mask.paste(part, ((size - part.width) // 2, y))
        y += part.height + gap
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
