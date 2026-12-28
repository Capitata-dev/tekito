#!/usr/bin/env python3
"""Builds the optional keyboard-layouts Data Pack for TEKITO.

Generates `data/optional/keyboard-layouts/` containing:
  - `manifest.json` (format: keyboard-layouts-v1, with SHA-256 for every file)
  - `NOTICE`
  - `presets.tsv` (display-ordered index: id<TAB>file)
  - 12 verified preset `.tsv` files (QWERTY, Oonishi, Astarte, Colemak,
    Colemak-DH, Colemak-DH ANSI, Dvorak, Workman, Graphite, Canary, AZERTY,
    QWERTZ)

Optionally builds a deterministic release ZIP (`--zip DIR`) containing
`keyboard-layouts/...` and prints its SHA-256 and byte size for
`apps/tekito-settings/SettingsPacks.h`.

Usage:
  python scripts/build-keyboard-layouts-pack.py
  python scripts/build-keyboard-layouts-pack.py --zip artifacts
"""

from __future__ import annotations

import argparse
import hashlib
import json
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUT = ROOT / "data" / "optional" / "keyboard-layouts"
VERSION = "2026.12"
ROW_STAGGER = (0.0, 0.25, 0.75)

# (id, display_name, default_form, rows)
# Every preset MUST contain all 26 unique ASCII letters a..z.
PRESETS: list[tuple[str, str, str, tuple[str, str, str]]] = [
    ("qwerty", "QWERTY", "staggered", (
        "qwertyuiop",
        "asdfghjkl;",
        "zxcvbnm,./",
    )),
    ("oonishi", "大西配列 (Oonishi)", "staggered", (
        "qlu,.fwryp",
        "eiao-ktnsh",
        "zxcv;gdmjb",
    )),
    ("astarte", "Astarte (アスタルテ)", "staggered", (
        "qpuy,jdhgw",
        "ioea.ktnsr",
        "zx;c/mlfbv",
    )),
    ("colemak", "Colemak", "staggered", (
        "qwfpgjluy;",
        "arstdhneio",
        "zxcvbkm,./",
    )),
    ("colemak-dh", "Colemak-DH (Matrix / Split)", "ortho", (
        "qwfpbjluy;",
        "arstgmneio",
        "zxcdvkh,./",
    )),
    ("colemak-dh-ansi", "Colemak-DH (ANSI)", "staggered", (
        "qwfpbjluy;",
        "arstgmneio",
        "xcdvzkh,./",
    )),
    ("dvorak", "Dvorak", "staggered", (
        "',.pyfgcrl",
        "aoeuidhtns",
        ";qjkxbmwvz",
    )),
    ("workman", "Workman", "staggered", (
        "qdrwbjfup;",
        "ashtgyneoi",
        "zxmcvkl,./",
    )),
    ("graphite", "Graphite", "staggered", (
        "bldwz'fouj",
        "nrtsgyhaei",
        "qxmcvkp.,/",
    )),
    ("canary", "Canary", "staggered", (
        "wlypkzxou;",
        "crstbfneia",
        "jvdgqmh,./",
    )),
    ("azerty", "AZERTY (FR)", "staggered", (
        "azertyuiop",
        "qsdfghjklm",
        "wxcvbn,;:!",
    )),
    ("qwertz", "QWERTZ (DE)", "staggered", (
        "qwertzuiop",
        "asdfghjkl;",
        "yxcvbnm,.-",
    )),
]

NOTICE_TEXT = """TEKITO Keyboard Layouts Data Pack
=================================

This optional Data Pack provides geometric key-position presets used by
TEKITO's typo and slip proximity model for alternative and custom keyboard
layouts (including Japanese romaji layouts and ergonomic Latin layouts).

All files in this pack are authored for TEKITO and contain only geometric
key coordinates (no copyrighted dictionary or linguistic corpus data).
"""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def format_coord(value: float) -> str:
    text = f"{value:.2f}".rstrip("0").rstrip(".")
    return text or "0"


def build_preset_tsv(preset_id: str, name: str, form: str, rows: tuple[str, str, str]) -> str:
    letters = [ch for row in rows for ch in row if "a" <= ch <= "z"]
    if len(letters) != 26 or set(letters) != set("abcdefghijklmnopqrstuvwxyz"):
        missing = sorted(set("abcdefghijklmnopqrstuvwxyz") - set(letters))
        dupes = sorted({ch for ch in letters if letters.count(ch) > 1})
        raise ValueError(f"Preset {preset_id!r} invalid letters: missing={missing}, dupes={dupes}")

    lines = [
        f"# id {preset_id}",
        f"# name {name}",
        f"# form {form}",
    ]
    for row_idx, row in enumerate(rows):
        stagger = ROW_STAGGER[row_idx] if form == "staggered" else 0.0
        for col_idx, ch in enumerate(row):
            x = col_idx + stagger
            hand = 1 if col_idx < 5 else 2
            lines.append(f"{ch}\t{format_coord(x)}\t{row_idx}\t{hand}")
    return "\n".join(lines) + "\n"


def write_pack(out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    # Remove any stale preset TSVs from earlier builds.
    for old in out_dir.glob("*.tsv"):
        old.unlink()

    sha_map: dict[str, str] = {}
    index_lines = ["# id\tfile"]

    for preset_id, name, form, rows in PRESETS:
        filename = f"{preset_id}.tsv"
        content = build_preset_tsv(preset_id, name, form, rows).encode("utf-8")
        (out_dir / filename).write_bytes(content)
        sha_map[filename] = sha256_bytes(content)
        index_lines.append(f"{preset_id}\t{filename}")

    presets_bytes = ("\n".join(index_lines) + "\n").encode("utf-8")
    (out_dir / "presets.tsv").write_bytes(presets_bytes)
    (out_dir / "NOTICE").write_bytes(NOTICE_TEXT.encode("utf-8"))

    manifest = {
        "pack_id": "keyboard-layouts",
        "display_name": "Keyboard Layouts",
        "schema_version": 1,
        "version": VERSION,
        "language": "mul",
        "type": "keyboard-layouts",
        "format": "keyboard-layouts-v1",
        "file": "presets.tsv",
        "entry_count": len(PRESETS),
        "sha256": {
            "file": sha256_bytes(presets_bytes),
            **sha_map,
        },
        "license": "TEKITO-OWNED",
        "source": "scripts/build-keyboard-layouts-pack.py",
        "notice_file": "NOTICE",
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
        newline="\n",
    )


def write_zip(pack_dir: Path, zip_dir: Path) -> Path:
    zip_dir.mkdir(parents=True, exist_ok=True)
    archive = zip_dir / "TEKITO-keyboard-layouts.zip"
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(pack_dir.iterdir()):
            if not path.is_file():
                continue
            info = zipfile.ZipInfo(f"keyboard-layouts/{path.name}", date_time=(2026, 12, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(info, path.read_bytes())
    return archive


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--zip", type=Path, default=None, help="Directory to write TEKITO-keyboard-layouts.zip")
    args = parser.parse_args()

    out_dir = args.out.resolve()
    write_pack(out_dir)
    print(f"wrote {len(PRESETS)} keyboard layout presets to {out_dir}")

    if args.zip is not None:
        archive = write_zip(out_dir, args.zip.resolve())
        data = archive.read_bytes()
        print(f"zip: {archive}")
        print(f"sha256: {sha256_bytes(data)}")
        print(f"bytes: {len(data)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
