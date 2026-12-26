#!/usr/bin/env python3
"""Builds the meaning packs for the other language than the word's, so the
candidate window can explain a word in the language Settings is shown in:

  english-meanings-ja  an English word in Japanese: its Japanese words and
                       the Japanese definition of each sense (heart: 心臓、
                       ハート：…)
  japanese-meanings-en a Japanese word in English: concise English glosses
                       keyed by (surface, hiragana reading), built primarily
                       from JMdict (EDRDG, CC BY-SA 4.0) with Japanese
                       WordNet 1.1 + Princeton WordNet 3.0 as fallback for
                       entries JMdict does not cover.

Each pack is one sorted TSV in the japanese-meanings format, read in place by
binary search:  word <TAB> reading <TAB> sense [<TAB> sense ...]
Rows are in bytewise UTF-8 order of the word (and most common reading first
among rows sharing a word).

Usage: python scripts/ja/build-bilingual-meaning-packs.py [--cache DIR] [--out DIR]
The sources are read from .cache/tekito-data (jmdict/JMdict_e.gz, wnjpn-1.1,
wordnet/WordNet-3.0, mozc); the packs are written to data/ja (not committed,
like japanese-wordnet).
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import re
import shutil
import xml.etree.ElementTree as ET
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CACHE = (
    ROOT.parents[2] / ".cache" / "tekito-data"
    if (ROOT.parents[2] / ".cache").exists()
    else ROOT / ".cache" / "tekito-data"
)
VERSION = "2026.12"

MAX_SENSES = 3
MAX_WORDS = 3
MAX_DEFINITION = 80
MAX_EN_SENSE = 90
POS_FILES = {"n": "noun", "v": "verb", "a": "adj", "r": "adv"}
KANA_ONLY = re.compile(r"^[ぁ-ゖァ-ヺー]+$")
UNUSED_FORM = ("search-only", "irregular kanji", "irregular kana")
RARE_FORM = ("rarely", "out-dated", "outdated")
SECONDARY_MISC = {
    "archaic",
    "obsolete term",
    "dated term",
    "historical term",
    "rare term",
    "vulgar expression or word",
    "derogatory",
}


def hiragana(text: str) -> str:
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in text)


def is_single_kana(text: str) -> bool:
    return len(text) == 1 and bool(KANA_ONLY.match(text))


def shorten(text: str, limit: int) -> str:
    text = re.sub(r"\s+", " ", text).strip()
    return text if len(text) <= limit else text[: limit - 1].rstrip("、。,; ") + "…"


def english_gloss(text: str) -> str:
    # The definition, without the examples after it ("; \"...\"").
    return text.split('; "')[0].strip()


def pri_score(tags: list[str]) -> int:
    score = 0
    for tag in tags:
        if tag == "ichi1":
            score = max(score, 100)
        elif tag == "spec1":
            score = max(score, 90)
        elif tag == "news1":
            score = max(score, 80)
        elif tag == "gai1":
            score = max(score, 70)
        elif tag in ("ichi2", "spec2", "news2", "gai2"):
            score = max(score, 35)
        elif tag.startswith("nf") and tag[2:].isdigit():
            score = max(score, max(10, 60 - int(tag[2:])))
    return score


def format_jmdict_sense(sense: ET.Element) -> str:
    plain: list[str] = []
    fallback: list[str] = []
    for g in sense.findall("gloss"):
        lang = g.attrib.get("{http://www.w3.org/XML/1998/namespace}lang", "eng")
        if lang != "eng":
            continue
        text = re.sub(r"\s+", " ", (g.text or "").replace("\t", " ")).strip()
        if not text:
            continue
        g_type = g.attrib.get("g_type", "")
        if g_type in ("lit", "fig"):
            if text not in fallback:
                fallback.append(f"({g_type}. {text})")
        else:
            if text not in plain:
                plain.append(text)
    chosen = plain if plain else fallback
    if not chosen:
        return ""
    out: list[str] = []
    total = 0
    for part in chosen:
        sep = 2 if out else 0
        if out and total + sep + len(part) > MAX_EN_SENSE:
            break
        out.append(part)
        total += sep + len(part)
        if len(out) >= 4:
            break
    return shorten(", ".join(out), MAX_EN_SENSE)


def read_jmdict(jmdict_path: Path, costs: dict[str, int]) -> tuple[dict[tuple[str, str], list[str]], dict[tuple[str, str], int]]:
    """Extracts concise English glosses per (surface, hiragana reading) from JMdict."""
    # Map (surface, reading) -> list of (rank_tuple, gloss_text)
    buckets: dict[tuple[str, str], list[tuple[tuple[int, int, int, int], str]]] = defaultdict(list)
    best_row_rank: dict[tuple[str, str], int] = {}

    with gzip.open(jmdict_path, "rb") as f:
        for _, entry in ET.iterparse(f, events=("end",)):
            if entry.tag != "entry":
                continue

            kanji_forms: list[tuple[str, int, bool]] = []
            for k in entry.findall("k_ele"):
                keb = (k.findtext("keb") or "").strip()
                if not keb:
                    continue
                info = " ".join(i.text or "" for i in k.findall("ke_inf")).lower()
                if any(u in info for u in UNUSED_FORM):
                    continue
                rare = any(r in info for r in RARE_FORM)
                score = pri_score([p.text or "" for p in k.findall("ke_pri")])
                kanji_forms.append((keb, score, rare))

            reading_forms: list[tuple[str, str, int, bool, bool, list[str]]] = []
            for r in entry.findall("r_ele"):
                reb = (r.findtext("reb") or "").strip()
                if not reb:
                    continue
                info = " ".join(i.text or "" for i in r.findall("re_inf")).lower()
                if any(u in info for u in UNUSED_FORM):
                    continue
                rare = any(r_tag in info for r_tag in RARE_FORM)
                score = pri_score([p.text or "" for p in r.findall("re_pri")])
                nokanji = r.find("re_nokanji") is not None
                restr = [x.text or "" for x in r.findall("re_restr") if x.text]
                reading_forms.append((reb, hiragana(reb), score, rare, nokanji, restr))

            senses_data: list[tuple[str, bool, bool, set[str], set[str], int]] = []
            for idx, sense in enumerate(entry.findall("sense")):
                gloss = format_jmdict_sense(sense)
                if not gloss:
                    continue
                misc = {(m.text or "").strip().lower() for m in sense.findall("misc")}
                is_uk = "word usually written using kana alone" in misc
                is_secondary = bool(misc & SECONDARY_MISC)
                stagk = {x.text for x in sense.findall("stagk") if x.text}
                stagr = {x.text for x in sense.findall("stagr") if x.text}
                senses_data.append((gloss, is_uk, is_secondary, stagk, stagr, idx))

            if not senses_data:
                entry.clear()
                continue

            has_any_uk = any(s[1] for s in senses_data)
            has_kanji = bool(kanji_forms)

            # 1) Kanji surfaces paired with each applicable reading.
            for keb, k_score, k_rare in kanji_forms:
                if is_single_kana(keb):
                    continue
                for reb, hira, r_score, r_rare, nokanji, restr in reading_forms:
                    if nokanji:
                        continue
                    if restr and keb not in restr:
                        continue
                    entry_pri = max(k_score, r_score)
                    mozc_cost = costs.get(keb, 1 << 20)
                    row_key = (keb, hira)
                    # Lower rank tuple = better.
                    base_rank = (1 if (k_rare or r_rare) else 0) * 10000 - entry_pri * 50 + min(mozc_cost, 20000) // 400
                    for gloss, _is_uk, is_sec, stagk, stagr, idx in senses_data:
                        if stagk and keb not in stagk:
                            continue
                        if stagr and reb not in stagr:
                            continue
                        rank = (1 if is_sec else 0, 1 if (k_rare or r_rare) else 0, -entry_pri, idx)
                        buckets[row_key].append((rank, gloss))
                        if row_key not in best_row_rank or base_rank < best_row_rank[row_key]:
                            best_row_rank[row_key] = base_rank

            # 2) Kana surfaces (hiragana & katakana readings as standalone candidates).
            for reb, hira, r_score, r_rare, nokanji, _restr in reading_forms:
                if is_single_kana(reb):
                    continue
                kana_preferred = (not has_kanji) or nokanji or has_any_uk
                # For kana surfaces, strongly prefer kana-only / uk entries over
                # rare kanji words that happen to share the same reading.
                entry_pri = r_score + (60 if kana_preferred else 0)
                mozc_cost = costs.get(reb, 1 << 20)
                row_key = (reb, hira)
                base_rank = (1 if r_rare else 0) * 10000 - entry_pri * 50 + min(mozc_cost, 20000) // 400
                for gloss, is_uk, is_sec, stagk, stagr, idx in senses_data:
                    if stagk:
                        continue
                    if stagr and reb not in stagr:
                        continue
                    sense_kana_pri = entry_pri + (40 if is_uk else 0)
                    rank = (1 if is_sec else 0, 1 if r_rare else 0, -sense_kana_pri, idx)
                    buckets[row_key].append((rank, gloss))
                    if row_key not in best_row_rank or base_rank < best_row_rank[row_key]:
                        best_row_rank[row_key] = base_rank

            entry.clear()

    rows: dict[tuple[str, str], list[str]] = {}
    for row_key, items in buckets.items():
        items.sort(key=lambda item: item[0])
        chosen: list[str] = []
        for _, gloss in items:
            if gloss not in chosen:
                chosen.append(gloss)
            if len(chosen) >= MAX_SENSES:
                break
        if chosen:
            rows[row_key] = chosen
    return rows, best_row_rank


def read_princeton(princeton: Path):
    """English words of each synset, and each English word's synsets by use."""
    words_of: dict[str, list[str]] = {}
    for pos, name in POS_FILES.items():
        for line in (princeton / f"data.{name}").read_text(encoding="latin-1").splitlines():
            if line.startswith("  "):
                continue
            fields = line.split(" ")
            offset, kind = fields[0], fields[2]
            count = int(fields[3], 16)
            words = [fields[4 + 2 * i].replace("_", " ") for i in range(count)]
            words = [re.sub(r"\(\w+\)$", "", w) for w in words]
            words_of[f"{offset}-{'a' if kind == 's' else kind}"] = words
    senses_of: dict[str, list[tuple[int, list[str]]]] = defaultdict(list)
    for pos, name in POS_FILES.items():
        for line in (princeton / f"index.{name}").read_text(encoding="latin-1").splitlines():
            if line.startswith("  "):
                continue
            fields = line.split(" ")
            lemma = fields[0].replace("_", " ")
            synset_count = int(fields[2])
            pointer_count = int(fields[3])
            tagged = int(fields[5 + pointer_count])
            offsets = fields[6 + pointer_count: 6 + pointer_count + synset_count]
            senses_of[lemma].append((tagged, [f"{offset}-{pos}" for offset in offsets]))
    order_of: dict[str, list[str]] = {}
    synset_rank: dict[str, int] = {}
    for lemma, groups in senses_of.items():
        # The part of speech used most in the tagged corpus leads; the others
        # follow two senses later (cat: the animal before the verb).
        groups.sort(key=lambda group: -group[0])
        ranked = []
        for index, (_, synsets) in enumerate(groups):
            ranked += [(rank + 2 * index, synset) for rank, synset in enumerate(synsets)]
        order_of[lemma] = [synset for _, synset in sorted(ranked)]
        for rank, synset in enumerate(order_of[lemma]):
            synset_rank[synset] = min(synset_rank.get(synset, rank), rank)
    # How often a synset's words were tagged in the corpus: the senses of a
    # Japanese word most used in English come first (本: a book, not an oeuvre).
    tagged_of: dict[str, int] = defaultdict(int)
    pos_of = {"1": "n", "2": "v", "3": "a", "4": "r", "5": "a"}
    for line in (princeton / "index.sense").read_text(encoding="latin-1").splitlines():
        fields = line.split(" ")
        if len(fields) >= 4:
            pos = pos_of[fields[0].split("%")[1][0]]
            tagged_of[f"{fields[1]}-{pos}"] += int(fields[3])
    return words_of, order_of, synset_rank, tagged_of


def read_mozc_costs(mozc: Path) -> dict[str, int]:
    costs: dict[str, int] = {}
    for path in sorted(mozc.glob("dictionary*.txt")):
        for line in path.read_text(encoding="utf-8").splitlines():
            fields = line.split("\t")
            if len(fields) >= 5:
                cost = int(fields[3])
                if cost < costs.get(fields[4], 1 << 30):
                    costs[fields[4]] = cost
    return costs


def read_wnjpn(wnjpn: Path):
    japanese_words: dict[str, list[str]] = defaultdict(list)
    with gzip.open(wnjpn / "wnjpn-ok.tab.gz", "rt", encoding="utf-8") as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) < 2:
                continue
            word = fields[1].replace("_", " ").strip()
            if word and not re.search(r"[A-Za-z]", word) and word not in japanese_words[fields[0]]:
                japanese_words[fields[0]].append(word)
    english_def: dict[str, str] = {}
    japanese_def: dict[str, str] = {}
    with gzip.open(wnjpn / "wnjpn-def.tab.gz", "rt", encoding="utf-8") as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 4 and fields[1] == "0":
                english_def.setdefault(fields[0], fields[2])
                if fields[3].strip():
                    japanese_def.setdefault(fields[0], fields[3])
    return japanese_words, english_def, japanese_def


def write_pack(
    pack_id: str,
    display_name: str,
    language: str,
    rows: list[tuple[str, str, list[str]]],
    out: Path,
    notice: str,
    license_id: str,
    source: str,
) -> None:
    pack = out / pack_id
    if pack.exists():
        shutil.rmtree(pack)
    pack.mkdir(parents=True)
    data = pack / "meanings.tsv"
    with data.open("w", encoding="utf-8", newline="\n") as target:
        for word, reading, senses in rows:
            target.write("\t".join([word, reading] + senses) + "\n")
    (pack / "NOTICE").write_text(notice.strip() + "\n", encoding="utf-8", newline="\n")
    digest = hashlib.sha256(data.read_bytes()).hexdigest().upper()
    manifest = {
        "pack_id": pack_id,
        "display_name": display_name,
        "schema_version": 1,
        "version": VERSION,
        "language": language,
        "type": "japanese-meanings",
        "format": "sorted-tsv-v1",
        "file": "meanings.tsv",
        "entry_count": len(rows),
        "sha256": {"file": digest},
        "license": license_id,
        "source": source,
        "notice_file": "NOTICE",
    }
    (pack / "manifest.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    print(f"{display_name}: {len(rows):,} entries, {data.stat().st_size / 1e6:.1f} MB")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--cache", type=Path, default=DEFAULT_CACHE)
    parser.add_argument("--jmdict", type=Path, default=None)
    parser.add_argument("--out", type=Path, default=ROOT / "data" / "ja")
    args = parser.parse_args()

    cache = args.cache
    wnjpn = cache / "wnjpn-1.1"
    princeton = cache / "wordnet" / "WordNet-3.0" / "dict"
    mozc = cache / "mozc-b9c3fcbd6d76b19649ef572324fa9da2559bc18e" / "dictionary_oss"
    jmdict_path = args.jmdict or (cache / "jmdict" / "JMdict_e.gz")
    if not jmdict_path.exists():
        raise FileNotFoundError(f"JMdict_e.gz not found at {jmdict_path} (pass --jmdict or --cache)")

    words_of, order_of, synset_rank, tagged_of = read_princeton(princeton)
    japanese_words, english_def, japanese_def = read_wnjpn(wnjpn)
    costs = read_mozc_costs(mozc)
    for words in japanese_words.values():
        words.sort(key=lambda w: costs.get(w, 1 << 20))

    # 1) English -> Japanese (WordNet)
    english_rows_map: dict[str, list[str]] = {}
    for lemma, synsets in order_of.items():
        if len(lemma) < 2 or not re.fullmatch(r"[a-z][a-z' -]*", lemma):
            continue
        out_senses: list[str] = []
        for synset in synsets:
            words = japanese_words.get(synset, [])[:MAX_WORDS]
            definition = japanese_def.get(synset, "")
            if not words and not definition:
                continue
            text = "、".join(words)
            if definition:
                text = (text + "：" if text else "") + shorten(definition, MAX_DEFINITION)
            if text not in out_senses:
                out_senses.append(text)
            if len(out_senses) >= MAX_SENSES:
                break
        if out_senses:
            english_rows_map[lemma] = out_senses
    english_rows = [
        (word, "", english_rows_map[word])
        for word in sorted(english_rows_map, key=lambda w: w.encode("utf-8"))
    ]

    # 2) Japanese -> English (JMdict primary + WordNet fallback for uncovered surfaces)
    jmdict_rows, jmdict_ranks = read_jmdict(jmdict_path, costs)
    jmdict_surfaces = {surface for surface, _ in jmdict_rows}

    wn_fallback: dict[str, list[str]] = defaultdict(list)
    for synset, words in sorted(
        japanese_words.items(),
        key=lambda item: (-tagged_of.get(item[0], 0), synset_rank.get(item[0], 1 << 20)),
    ):
        definition = english_def.get(synset, "")
        english = [w for w in words_of.get(synset, []) if w][:MAX_WORDS]
        if not definition and not english:
            continue
        text = ", ".join(english)
        if definition:
            text = (text + ": " if text else "") + shorten(english_gloss(definition), MAX_EN_SENSE)
        text = shorten(text, MAX_EN_SENSE)
        for word in words:
            if word in jmdict_surfaces or is_single_kana(word):
                continue
            if len(wn_fallback[word]) < MAX_SENSES and text not in wn_fallback[word]:
                wn_fallback[word].append(text)

    combined_ja_en: list[tuple[bytes, int, bytes, str, str, list[str]]] = []
    for (surface, reading), senses in jmdict_rows.items():
        combined_ja_en.append((
            surface.encode("utf-8"),
            jmdict_ranks.get((surface, reading), 0),
            reading.encode("utf-8"),
            surface,
            reading,
            senses,
        ))
    for surface, senses in wn_fallback.items():
        combined_ja_en.append((
            surface.encode("utf-8"),
            1 << 20,
            b"",
            surface,
            "",
            senses,
        ))
    combined_ja_en.sort(key=lambda item: (item[0], item[1], item[2]))
    japanese_rows = [(s, r, senses) for _, _, _, s, r, senses in combined_ja_en]

    license_text = (wnjpn / "license.txt").read_text(encoding="utf-8")
    princeton_license = (
        (princeton.parent / "LICENSE").read_text(encoding="latin-1")
        if (princeton.parent / "LICENSE").exists()
        else "WordNet 3.0 Copyright 2006 by Princeton University."
    )
    wn_notice = f"""
Word meanings across Japanese and English, from the Japanese WordNet 1.1
(https://bond-lab.github.io/wnja/) and Princeton WordNet 3.0
(https://wordnet.princeton.edu/), shortened by
scripts/ja/build-bilingual-meaning-packs.py.

Japanese WordNet license:

{license_text}

Princeton WordNet license:

{princeton_license}
"""
    ja_en_notice = f"""
Japanese word meanings in English, built from JMdict (EDRDG, CC BY-SA 4.0)
with fallback entries from Japanese WordNet 1.1 (https://bond-lab.github.io/wnja/)
and Princeton WordNet 3.0 (https://wordnet.princeton.edu/), shortened by
scripts/ja/build-bilingual-meaning-packs.py.

JMdict license:

JMdict is the property of the Electronic Dictionary Research and Development
Group (https://www.edrdg.org/), used in conformance with the Group's licence
(https://www.edrdg.org/edrdg/licence.html), under CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/). This pack is shared under
CC BY-SA 4.0.

Japanese WordNet license:

{license_text}

Princeton WordNet license:

{princeton_license}
"""
    write_pack(
        "english-meanings-ja",
        "English Words in Japanese (WordNet)",
        "en-US+ja-JP",
        english_rows,
        args.out,
        wn_notice,
        "WordNet AND Japanese-WordNet",
        "Princeton WordNet 3.0; Japanese WordNet 1.1 (bond-lab/wnja)",
    )
    write_pack(
        "japanese-meanings-en",
        "Japanese Words in English (JMdict + WordNet)",
        "ja-JP+en-US",
        japanese_rows,
        args.out,
        ja_en_notice,
        "CC-BY-SA-4.0 AND WordNet AND Japanese-WordNet",
        "JMdict (EDRDG, CC BY-SA 4.0); Princeton WordNet 3.0; Japanese WordNet 1.1 (bond-lab/wnja)",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
