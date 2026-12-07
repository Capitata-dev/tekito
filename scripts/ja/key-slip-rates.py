#!/usr/bin/env python3
"""How likely each kind of romaji slip is, from JWTD v2 (KeySlips.h).

JWTD (Japanese Wikipedia Typo Dataset v2, Tanaka, Murawaki, Kawahara and
Kurohashi; CC BY-SA 3.0) pairs sentences of Japanese Wikipedia with the
same sentences after an edit put a typo right. Nothing of it is shipped:
this script only counts, and its counts were read when choosing the costs
in src/Japanese/Slips/KeySlips.h.

Each one-place edit whose text and a kana either side are all kana is typed
as romaji (the japanese-romaji pack, ん as n before a consonant), the two
key strings are aligned, and an edit of one key is put into the kinds of
KeySlips.cpp. Rates are per place a slip of that kind could happen in the
meant text (each key, each vowel, each ん, ...); printed as nats, relative
to a neighboring key:

  python -I scripts/ja/key-slip-rates.py --jwtd <train.jsonl>

Published text only shows slips that still read as kana (most swapped keys
do not), and some edits are style, not slips (している -> してる): read the
numbers as a check on the order of the kinds, not as the costs themselves.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from datapacks import pack_dir  # noqa: E402

ROWS = ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
VOWELS = "aiueo"


def neighbors(key: str) -> set[str]:
    for r, letters in enumerate(ROWS):
        c = letters.find(key)
        if c < 0:
            continue
        near = {letters[i] for i in (c - 1, c + 1) if 0 <= i < len(letters)}
        for o in (r - 1, r + 1):
            if 0 <= o < len(ROWS):
                near |= {ROWS[o][i] for i in (c - 1, c, c + 1) if 0 <= i < len(ROWS[o])}
        return near
    return set()


def romaji_table() -> dict[str, str]:
    keys_for: dict[str, str] = {}
    for line in (pack_dir("japanese-romaji") / "romaji.tsv").read_text(encoding="utf-8").splitlines():
        keys, output, pending = line.split("\t")
        if pending:
            continue
        current = keys_for.get(output)
        rank = (len(keys), keys[0] in "clqx", keys)
        if current is None or rank < (len(current), current[0] in "clqx", current):
            keys_for[output] = keys
    return keys_for


def hiragana(text: str) -> str:
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in text)


def is_kana(c: str) -> bool:
    return "ぁ" <= c <= "ゖ" or c == "ー"


def romanize(reading: str, keys_for: dict[str, str]) -> str | None:
    out: list[str] = []
    double = False
    i = 0
    while i < len(reading):
        ch = reading[i]
        if ch == "っ" and i + 1 < len(reading):
            double = True
            i += 1
            continue
        if ch == "ん":
            following = keys_for.get(reading[i + 1], "") if i + 1 < len(reading) else ""
            out.append("n" if following and following[0] not in "aiueoyn" else "nn")
            i += 1
            continue
        for length in (2, 1):
            part = reading[i:i + length]
            keys = keys_for.get(part)
            if keys and len(part) == length:
                if double:
                    if not keys[0].isalpha() or keys[0] in "aiueon":
                        return None
                    keys = keys[0] + keys
                    double = False
                out.append(keys)
                i += length
                break
        else:
            return None
    return None if double else "".join(out)


# The kinds as KeySlips.cpp names them, on the typed keys.
def dropped(typed: str, at: int, missing: str) -> str:
    before = typed[at - 1] if at > 0 else ""
    after = typed[at] if at < len(typed) else ""
    if missing in VOWELS:
        long_vowel = (missing == "u" and before in ("o", "u")) or (missing == "i" and before == "e")
        return "dropped-long" if long_vowel else "dropped-vowel"
    if missing == "n":
        if after == "n" or (before == "n" and after and (after in VOWELS or after == "y")):
            return "dropped-nn"
        if not after or (after not in VOWELS and after != "y"):
            return "dropped-n"
        return "dropped-consonant"
    return "dropped-double" if missing in (after, before) else "dropped-consonant"


def extra(typed: str, at: int) -> str:
    key = typed[at]
    before = typed[at - 1] if at > 0 else ""
    after = typed[at + 1] if at + 1 < len(typed) else ""
    if key in (before, after):
        return "repeated"
    if (before and key in neighbors(before)) or (after and key in neighbors(after)):
        return "extra-near"
    return "extra-other"


def classify(meant: str, typed: str) -> str | None:
    """The kind of the one-key slip that made `typed` of `meant`, if one."""
    p = 0
    while p < min(len(meant), len(typed)) and meant[p] == typed[p]:
        p += 1
    s = 0
    while s < min(len(meant), len(typed)) - p and meant[-1 - s] == typed[-1 - s]:
        s += 1
    m, t = meant[p:len(meant) - s], typed[p:len(typed) - s]
    if len(m) == 1 and len(t) == 1:
        if m in VOWELS and t in VOWELS:
            return "other-vowel"
        return "near-key" if m in neighbors(t) else "other-key"
    if len(m) == 1 and not t:
        return dropped(typed, p, m)
    if not m and len(t) == 1:
        return extra(typed, p)
    if len(m) == 2 and t == m[::-1] and m[0] != m[1]:
        return "swapped"
    return None


def places(keys: str) -> Counter:
    """Where each kind could happen in keys as meant."""
    out = Counter(key=len(keys), pair=max(0, len(keys) - 1))
    for i, k in enumerate(keys):
        before = keys[i - 1] if i else ""
        after = keys[i + 1] if i + 1 < len(keys) else ""
        if k in VOWELS:
            out["vowel"] += 1
            if (k == "u" and before in ("o", "u")) or (k == "i" and before == "e"):
                out["long"] += 1
        elif k == "n" and (not after or after not in VOWELS + "y"):
            out["n"] += 1
        elif k == after and k.isalpha():
            out["double"] += 1
        elif k.isalpha():
            out["consonant"] += 1
    return out


PLACE_OF = {
    "near-key": "key", "other-vowel": "vowel", "other-key": "key", "dropped-vowel": "vowel",
    "dropped-n": "n", "dropped-nn": "n", "dropped-consonant": "consonant", "dropped-double": "double",
    "dropped-long": "long", "repeated": "key", "extra-near": "key", "extra-other": "key", "swapped": "pair",
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--jwtd", type=Path, required=True, help="JWTD v2 train.jsonl")
    args = parser.parse_args()
    keys_for = romaji_table()
    slips: Counter = Counter()
    opportunities: Counter = Counter()
    with args.jwtd.open(encoding="utf-8") as lines:
        for line in lines:
            record = json.loads(line)
            post, pre = hiragana(record["post_text"]), hiragana(record["pre_text"])
            run = ""
            for c in post + "\0":
                if is_kana(c):
                    run += c
                    continue
                if len(run) >= 2 and (keys := romanize(run, keys_for)):
                    opportunities.update(places(keys))
                run = ""
            if len(record["diffs"]) != 1 or record["diffs"][0]["category"] not in (
                    "substitution", "deletion", "insertion_a", "insertion_b", "transposition"):
                continue
            a = 0
            while a < min(len(pre), len(post)) and pre[a] == post[a]:
                a += 1
            z = 0
            while z < min(len(pre), len(post)) - a and pre[-1 - z] == post[-1 - z]:
                z += 1
            lo = a
            while lo > 0 and a - lo < 3 and is_kana(post[lo - 1]):
                lo -= 1
            after = 0
            while after < 3 and len(post) - z + after < len(post) and is_kana(post[len(post) - z + after]):
                after += 1
            if a == lo or after == 0:  # a kana either side: not a word swapped whole
                continue
            meant_text = post[lo:len(post) - z + after]
            typed_text = pre[lo:len(pre) - z + after]
            if not all(is_kana(c) for c in meant_text + typed_text):
                continue
            meant, typed = romanize(meant_text, keys_for), romanize(typed_text, keys_for)
            if meant and typed and (kind := classify(meant, typed)):
                slips[kind] += 1
    rates = {kind: count / max(1, opportunities[PLACE_OF[kind]]) for kind, count in slips.items()}
    near = rates.get("near-key")
    print("kind\tslips\tper place\tnats\tagainst near-key")
    for kind, count in slips.most_common():
        nats = -math.log(rates[kind])
        relative = f"{nats + math.log(near):+.2f}" if near else ""
        print(f"{kind}\t{count}\t{rates[kind]:.2e}\t{nats:.2f}\t{relative}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
