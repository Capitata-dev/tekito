"""Adds counters.tsv to the japanese-homophones pack: for counters that share
their reading with another counter (じょう: 畳, 条, 錠; けん: 件, 軒), the
words a sentence has besides when the counter follows a number (6畳: 部屋,
和室; 第3条: 憲法, 法律), so that conversion can tell them apart by what
else the sentence says (部屋が6畳, not 6条).

The counters are those of Mozc's dictionary (名詞,接尾,助数詞) written in
kanji. In the text, a counter counts right after a number in digits (6畳;
after kanji numbers too many are parts of other words: 三畳紀, 二条城); the
runs of kanji and katakana of two characters or more in the rest of the
sentence are its context. A context word is kept when
it is in thirty sentences or more, was seen with the counter at least three
times and clearly more often than chance (pointwise mutual information);
for each counter, the ones that tell most (seen often, and often only with
it). Counted in the same text as contexts.tsv (build-japanese-homophones-pack.py).

Rows "counter context<TAB>pmi", sorted bytewise.

Usage:
  python scripts/ja/build-japanese-counter-contexts.py --mozc <dictionary_oss> --leipzig <leipzig-ja folder> \\
      --zenz <train_llm-jp-corpus-v3.jsonl> --zenz-lines 10000000 --exclude '<eval keys files glob>'
"""

from __future__ import annotations

import argparse
import collections
import glob
import hashlib
import json
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from datapacks import pack_dir  # noqa: E402

RUN = re.compile("[㐀-鿿々ァ-ヺー]{2,}")
KANJI_ONLY = re.compile("[㐀-鿿々]{1,3}")
NUMBER = "[0-9０-９]+(?:[.,．，][0-9０-９]+)*"
LEIPZIG = ["jpn_newscrawl_2019_1M", "jpn_wikipedia_2021_1M"]
COUNTER_POS = "名詞,接尾,助数詞,"
MIN_PAIR = 3
MIN_PMI = 1.0
MIN_CONTEXT = 30
PER_COUNTER = 60


def counters(mozc: Path) -> set[str]:
    """Counters written in kanji whose reading another counter has too."""
    names = {}
    for line in (mozc / "id.def").read_text(encoding="utf-8").splitlines():
        number, _, pos = line.partition(" ")
        names[int(number)] = pos
    by_reading: dict[str, set[str]] = collections.defaultdict(set)
    for path in sorted(mozc.glob("dictionary0*.txt")):
        for line in path.read_text(encoding="utf-8").splitlines():
            fields = line.split("\t")
            if len(fields) >= 5 and names.get(int(fields[1]), "").startswith(COUNTER_POS) and \
                    KANJI_ONLY.fullmatch(fields[4]):
                by_reading[fields[0]].add(fields[4])
    found: set[str] = set()
    for surfaces in by_reading.values():
        if len(surfaces) >= 2:
            found |= surfaces
    return found


def sentences(args, kept_apart: set[str]):
    for corpus in LEIPZIG:
        for line in open(args.leipzig / corpus / f"{corpus}-sentences.txt", encoding="utf-8"):
            yield line.split("\t", 1)[-1]
    if args.zenz and args.zenz_lines:
        with open(args.zenz, encoding="utf-8") as source:
            for n, line in enumerate(source):
                if n >= args.zenz_lines:
                    break
                text = json.loads(line).get("output") or ""
                if text not in kept_apart:
                    yield text


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mozc", type=Path, required=True)
    parser.add_argument("--leipzig", type=Path, required=True)
    parser.add_argument("--zenz", type=Path)
    parser.add_argument("--zenz-lines", type=int, default=0)
    parser.add_argument("--exclude", action="append", default=[])
    args = parser.parse_args()

    kept_apart: set[str] = set()
    for pattern in args.exclude:
        for path in glob.glob(pattern):
            for line in open(path, encoding="utf-8"):
                kept_apart.update(f for f in line.rstrip("\n").split("\t")[3:] if f)
    targets = counters(args.mozc)
    print(f"{len(targets):,} counters that share a reading", flush=True)
    # Longest first, so 番線 is found before 番.
    counted = re.compile(NUMBER + "(" + "|".join(sorted(map(re.escape, targets), key=len, reverse=True)) + ")")

    context_count: collections.Counter[str] = collections.Counter()
    counter_count: collections.Counter[str] = collections.Counter()
    pairs: collections.Counter[tuple[str, str]] = collections.Counter()
    total = 0
    for text in sentences(args, kept_apart):
        runs = [(m.start(), m.end(), m.group()) for m in RUN.finditer(text)]
        if not runs:
            continue
        total += 1
        context_count.update({run for _, _, run in runs})
        found: dict[str, list[tuple[int, int]]] = collections.defaultdict(list)
        for match in counted.finditer(text):
            found[match.group(1)].append(match.span())
        for counter, spans in found.items():
            counter_count[counter] += 1
            contexts = set()
            for start, end, run in runs:
                # Not the run the number and counter are part of (六畳間).
                if any(start < span_end and span_start < end for span_start, span_end in spans):
                    continue
                if counter not in run:
                    contexts.add(run)
            for context in contexts:
                pairs[(counter, context)] += 1
        if total % 2_000_000 == 0:
            print(f"{total:,} sentences", flush=True)

    by_counter: dict[str, list[tuple[str, float, int]]] = collections.defaultdict(list)
    for (counter, context), seen in pairs.items():
        if seen < MIN_PAIR or context_count[context] < MIN_CONTEXT:
            continue
        pmi = math.log(seen * total / (counter_count[counter] * context_count[context]))
        if pmi >= MIN_PMI:
            by_counter[counter].append((f"{counter} {context}", pmi, seen))
    kept = []
    for counter, items in by_counter.items():
        items.sort(key=lambda item: -item[1] * item[2])
        kept += [(key, pmi) for key, pmi, _ in items[:PER_COUNTER]]
    kept.sort(key=lambda row: row[0].encode("utf-8"))

    pack = pack_dir("japanese-homophones")
    data = pack / "counters.tsv"
    with data.open("w", encoding="utf-8", newline="\n") as output:
        for key, pmi in kept:
            output.write(f"{key}\t{pmi:.2f}\n")
    manifest_path = pack / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    files = manifest.get("files") or [manifest["file"]]
    if data.name not in files:
        files.append(data.name)
    manifest["files"] = files
    manifest.setdefault("sha256", {})["counters"] = hashlib.sha256(data.read_bytes()).hexdigest().upper()
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    notice = pack / "NOTICE"
    line = ("counters.tsv: which words the sentences of counters (Mozc's 名詞,接尾,助数詞) have besides, "
            "counted in the same text (scripts/ja/build-japanese-counter-contexts.py).")
    if line not in notice.read_text(encoding="utf-8"):
        with notice.open("a", encoding="utf-8", newline="\n") as out:
            out.write(line + "\n")
    print(f"{len(kept):,} rows for {len(by_counter):,} counters, {total:,} sentences")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
