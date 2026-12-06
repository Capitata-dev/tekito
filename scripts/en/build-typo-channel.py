"""Builds the typo-channel data pack: how often a hand makes each slip when
it types an English word (a key for another, a key left out, one added, two
swapped), per letter, for ranking corrections by how likely the typed word
is as each candidate typed with slips.

Counted in the GitHub Typo Corpus v1.0.0 (Hagiwara and Mita, LREC 2020):
the English edits the corpus marks as typos where exactly one word changed,
the word written after the fix is a known word (in the frequency pack) and
the one before it is not. Each distinct pair counts once. A pair one slip
apart gives that slip; each slip's rate is its count over the chances to
make it in the words meant (the letter, the doubled letter, the letter pair,
the gap between letters), pulled toward the rate of its kind where a letter
was seen little. A cost is -log10 of the rate.

The rows are kind<TAB>a<TAB>b<TAB>cost:
  sub         meant letter a typed as b
  del-double  letter a left out where it is doubled (ocurred)
  del-single  letter a left out elsewhere
  ins-repeat  a key added next to the same key (untill)
  ins-near    a key added next to a key it neighbors (on QWERTY)
  ins-other   any other key added
  trans       letters a then b typed the other way round
  trans-default  two letters swapped, for pairs not seen
  first-*     how much dearer each kind is in a word's first letter

The pack holds these numbers only, no text of the corpus.

The corpus was published at
https://github-typo-corpus.s3.amazonaws.com/data/github-typo-corpus.v1.0.0.jsonl.gz;
that bucket is gone, and the Internet Archive keeps the file
(http://web.archive.org/web/20201016020610id_/ followed by that address).

Usage:
  python scripts/en/build-typo-channel.py --corpus <github-typo-corpus.v1.0.0.jsonl.gz>
"""

from __future__ import annotations

import argparse
import collections
import gzip
import hashlib
import json
import math
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from datapacks import pack_dir  # noqa: E402

LETTERS = "abcdefghijklmnopqrstuvwxyz"
VOWELS = set("aeiou")
ROWS = ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
POSITION = {c: (r, i) for r, row in enumerate(ROWS) for i, c in enumerate(row)}
TOKEN = re.compile(r"[A-Za-z]+|[^A-Za-z]+")
# The meant word: at least this long and this well known (log10 count).
SHORTEST = 3
KNOWN = 2.0
# Pseudo-slips pulling a letter seen little toward its kind's rate.
PRIOR = 2.0
# Letters that could be added at a gap, by kind: the same key as a neighbor
# (one or two), a key next to one (about eight), any other (about sixteen).
ADDED_WIDTH = {"repeat": 1.5, "near": 8.0, "other": 16.0}

NOTICE = """\
Slip rates estimated from the GitHub Typo Corpus v1.0.0:
Masato Hagiwara and Masato Mita, "GitHub Typo Corpus: A Large-Scale
Multilingual Dataset of Misspellings and Grammatical Errors", Proceedings of
the 12th Language Resources and Evaluation Conference (LREC 2020).
https://github.com/mhagiwara/github-typo-corpus

The corpus collects edits from public GitHub repositories under the
Apache-2.0, MIT, BSD-2-Clause, BSD-3-Clause, CC0-1.0, Unlicense, CC-BY-4.0
and BSL-1.0 licenses; each edit's text stays under the license of its
repository. TEKITO counted, in the English edits the corpus marks as typos,
how often each kind of slip turns a word into another, and keeps only these
rates per letter: no text of the corpus is in this pack
(scripts/en/build-typo-channel.py).
"""


def neighbor(a: str, b: str) -> bool:
    if a not in POSITION or b not in POSITION:
        return False
    (r1, c1), (r2, c2) = POSITION[a], POSITION[b]
    dr, dc = abs(r1 - r2), abs(c1 - c2)
    return dc == 1 if dr == 0 else dr == 1 and dc <= 1


def read_known(path: Path) -> dict[str, float]:
    known = {}
    with path.open(encoding="utf-8") as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 2:
                known[fields[0]] = float(fields[1])
    return known


def read_pairs(corpus: Path, known: dict[str, float]) -> set[tuple[str, str]]:
    """(typed, meant) word pairs: one word changed in an English typo fix."""
    pairs = set()
    with gzip.open(corpus, "rt", encoding="utf-8") as source:
        for line in source:
            for edit in json.loads(line)["edits"]:
                if not edit.get("is_typo"):
                    continue
                if edit["src"].get("lang") != "eng" or edit["tgt"].get("lang") != "eng":
                    continue
                before = TOKEN.findall(edit["src"]["text"])
                after = TOKEN.findall(edit["tgt"]["text"])
                if len(before) != len(after):
                    continue
                changed = [(x, y) for x, y in zip(before, after) if x != y]
                if len(changed) != 1:
                    continue
                typed, meant = changed[0]
                if not (typed.isalpha() and meant.isalpha()) or typed.lower() == meant.lower():
                    continue
                # Identifiers with capitals inside are code, not prose.
                if not (meant.islower() or (meant[0].isupper() and meant[1:].islower())):
                    continue
                typed, meant = typed.lower(), meant.lower()
                if len(meant) < SHORTEST or len(typed) > 30:
                    continue
                if known.get(meant, 0.0) < KNOWN or typed in known:
                    continue
                if set(typed) <= set(LETTERS) and set(meant) <= set(LETTERS):
                    pairs.add((typed, meant))
    return pairs


def added_kind(typed: str, i: int) -> str:
    key = typed[i]
    before = typed[i - 1] if i else ""
    after = typed[i + 1] if i + 1 < len(typed) else ""
    if key in (before, after):
        return "repeat"
    return "near" if neighbor(before, key) or neighbor(after, key) else "other"


def build(pairs: set[tuple[str, str]]) -> list[tuple[str, str, str, float]]:
    substituted = collections.Counter()
    missing = collections.Counter()
    added = collections.Counter()
    swapped = collections.Counter()
    first = collections.Counter()
    letters = collections.Counter()
    first_letters = 0
    doubled = collections.Counter()
    letter_pairs = collections.Counter()
    gaps = 0
    for typed, meant in sorted(pairs):
        first_letters += 1
        for k, ch in enumerate(meant):
            letters[ch] += 1
            if k:
                letter_pairs[meant[k - 1] + ch] += 1
                if meant[k - 1] == ch:
                    doubled[ch] += 1
        gaps += len(meant) + 1
        if len(typed) == len(meant):
            diff = [i for i in range(len(typed)) if typed[i] != meant[i]]
            if len(diff) == 1:
                i = diff[0]
                substituted[(meant[i], typed[i])] += 1
                first["sub"] += i == 0
            elif (len(diff) == 2 and diff[1] == diff[0] + 1 and typed[diff[0]] == meant[diff[1]]
                  and typed[diff[1]] == meant[diff[0]]):
                swapped[meant[diff[0]] + meant[diff[1]]] += 1
                first["trans"] += diff[0] == 0
        elif len(typed) == len(meant) + 1:
            places = [i for i in range(len(typed)) if typed[:i] + typed[i + 1:] == meant]
            if places:
                # The reading a hand makes: the same key again, then a neighbor.
                order = {"repeat": 0, "near": 1, "other": 2}
                i = min(places, key=lambda i: order[added_kind(typed, i)])
                added[added_kind(typed, i)] += 1
                first["ins"] += i == 0
        elif len(typed) + 1 == len(meant):
            places = [i for i in range(len(meant)) if meant[:i] + meant[i + 1:] == typed]
            if places:
                double = [i for i in places if i and meant[i - 1] == meant[i]]
                i = double[0] if double else places[0]
                missing[("double" if double else "single", meant[i])] += 1
                first["del"] += i == 0

    def cost(rate: float) -> float:
        return -math.log10(rate)

    rows = []

    def kind_of(x: str, y: str) -> str:
        return "near" if neighbor(x, y) else "vowel" if x in VOWELS and y in VOWELS else "far"

    kind_count = collections.Counter()
    kind_chances = collections.Counter()
    for x in LETTERS:
        for y in LETTERS:
            if x != y:
                kind_count[kind_of(x, y)] += substituted[(x, y)]
                kind_chances[kind_of(x, y)] += letters[x]
    for x in LETTERS:
        for y in LETTERS:
            if x != y:
                prior = kind_count[kind_of(x, y)] / kind_chances[kind_of(x, y)]
                rows.append(("sub", x, y, cost((substituted[(x, y)] + PRIOR) / (letters[x] + PRIOR / prior))))
    single = {x: letters[x] - doubled[x] for x in LETTERS}
    for kind, chances in (("double", doubled), ("single", single)):
        prior = sum(missing[(kind, x)] for x in LETTERS) / sum(chances.values())
        for x in LETTERS:
            rows.append(("del-" + kind, x, "", cost((missing[(kind, x)] + PRIOR) / (chances[x] + PRIOR / prior))))
    for kind in ("repeat", "near", "other"):
        rows.append(("ins-" + kind, "", "", cost(added[kind] / (gaps * ADDED_WIDTH[kind]))))
    prior = sum(swapped.values()) / sum(letter_pairs.values())
    for pair in sorted(letter_pairs):
        rows.append(("trans", pair[0], pair[1], cost((swapped[pair] + PRIOR) / (letter_pairs[pair] + PRIOR / prior))))
    rows.append(("trans-default", "", "", cost(prior)))
    # A kind's share of slips in the first letter against the first letter's
    # share of chances.
    total_letters = sum(letters.values())
    for kind, count in (("sub", sum(substituted.values())), ("trans", sum(swapped.values())),
                        ("ins", sum(added.values())), ("del", sum(missing.values()))):
        chance_share = len(pairs) / gaps if kind == "ins" else first_letters / total_letters
        rows.append(("first-" + kind, "", "", -math.log10(max(first[kind] / count, 1e-6) / chance_share)))
    return rows


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--scores", type=Path, default=pack_dir("frequency") / "word-scores.tsv")
    args = parser.parse_args()

    pairs = read_pairs(args.corpus, read_known(args.scores))
    rows = build(pairs)
    pack = pack_dir("typo-channel")
    pack.mkdir(parents=True, exist_ok=True)
    data = pack / "channel.tsv"
    with data.open("w", encoding="utf-8", newline="\n") as out:
        for kind, a, b, value in rows:
            out.write(f"{kind}\t{a}\t{b}\t{value:.3f}\n")
    (pack / "NOTICE").write_text(NOTICE, encoding="utf-8", newline="\n")
    manifest = {
        "pack_id": "typo-channel",
        "display_name": "Typing Slip Rates",
        "schema_version": 1,
        "version": "github-typo-corpus-1.0.0",
        "language": "en-US",
        "type": "typo-channel",
        "file": "channel.tsv",
        "entry_count": len(rows),
        "sha256": {"file": digest(data)},
        "license": "TEKITO-OWNED (rates); corpus Apache-2.0, MIT, BSD, CC0, Unlicense, CC-BY-4.0, BSL-1.0",
        "source": "https://github.com/mhagiwara/github-typo-corpus",
        "notice_file": "NOTICE",
        "source_version": "1.0.0",
    }
    (pack / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"Built typo-channel: {len(rows)} rows from {len(pairs):,} typo pairs")


if __name__ == "__main__":
    main()
