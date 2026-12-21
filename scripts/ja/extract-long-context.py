#!/usr/bin/env python3
"""Extracts genuine multi-sentence (long_context, sentence) TSV pairs from
document-level Japanese corpora (ABEJA-CC-JA parquet files and Wikipedia
intros JSONL) while excluding benchmark sentences.

Each emitted row has at least --min-context characters of preceding document
text (up to --max-context characters), giving long-context models real
paragraph-level signal across 25..96 subword pieces.
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import importlib.util
import json
import re
import sys
from pathlib import Path

SENT_SPLIT = re.compile(r"(?<=[。！？])|\r?\n+")
JA_CHAR = re.compile(r"[\u3040-\u30ff\u3400-\u9fff]")


def load_keys_module():
    path = Path(__file__).resolve().parent / "make-reranker-keys.py"
    spec = importlib.util.spec_from_file_location("make_reranker_keys", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build_excluder(exclude_dirs: list[str], exclude_sha1: list[str]):
    keys = load_keys_module()
    files = [
        str(p)
        for folder in exclude_dirs
        for p in sorted(Path(folder).rglob("*"))
        if p.is_file() and p.suffix in (".tsv", ".txt", ".jsonl")
    ]
    excluded = keys.read_excluded(files) if files else set()
    hashes = set()
    for path in exclude_sha1:
        with open(path, encoding="utf-8") as f:
            hashes.update(line.strip().lower() for line in f if line.strip())

    def is_excluded(text: str) -> bool:
        if text in excluded:
            return True
        if not hashes:
            return False
        parts = [text, *(p for p in re.split(r"(?<=[。！？.!?])", text) if p)]
        return any(hashlib.sha1(p.encode("utf-8")).hexdigest() in hashes for p in parts)

    return is_excluded


def clean_sentences(doc: str) -> list[str]:
    out = []
    for raw in SENT_SPLIT.split(doc):
        s = raw.replace("\t", " ").strip()
        if not (6 <= len(s) <= 120):
            continue
        if s.startswith(("#", "|", "http", "www.", "- ", "* ")):
            continue
        ja = len(JA_CHAR.findall(s))
        if ja < 4 or ja * 3 < len(s):
            continue
        out.append(s)
    return out


def emit_doc(doc: str, out_f, is_excluded, min_ctx: int, max_ctx: int, remaining: int) -> tuple[int, int]:
    sents = clean_sentences(doc)
    if len(sents) < 2:
        return 0, 0
    written = skipped = 0
    history = sents[0]
    for sent in sents[1:]:
        if remaining <= 0:
            break
        if len(history) >= min_ctx:
            if is_excluded(sent):
                skipped += 1
            else:
                ctx = history[-max_ctx:].lstrip()
                if len(ctx) >= min_ctx:
                    out_f.write(f"{ctx}\t{sent}\n")
                    written += 1
                    remaining -= 1
        history = (history + sent)[-max_ctx * 2 :]
    return written, skipped


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--abeja-glob", help="glob for ABEJA-CC-JA parquet files")
    parser.add_argument("--jawiki-jsonl", help="path to jawiki intros.jsonl")
    parser.add_argument("--exclude-dir", action="append", default=[])
    parser.add_argument("--exclude-sha1", action="append", default=[])
    parser.add_argument("--min-context", type=int, default=35)
    parser.add_argument("--max-context", type=int, default=180)
    parser.add_argument("--max-pairs", type=int, default=4500000)
    args = parser.parse_args()

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    is_excluded = build_excluder(args.exclude_dir, args.exclude_sha1)

    total_written = total_skipped = 0
    with open(out_path, "w", encoding="utf-8", newline="\n") as out_f:
        if args.jawiki_jsonl:
            with open(args.jawiki_jsonl, encoding="utf-8") as f:
                for line in f:
                    if total_written >= args.max_pairs:
                        break
                    obj = json.loads(line)
                    text = obj.get("text", "")
                    w, sk = emit_doc(
                        text, out_f, is_excluded, args.min_context, args.max_context, args.max_pairs - total_written
                    )
                    total_written += w
                    total_skipped += sk
            print(f"after jawiki: {total_written:,} pairs written, {total_skipped:,} excluded", flush=True)

        if args.abeja_glob and total_written < args.max_pairs:
            import pyarrow.parquet as pq

            files = sorted(glob.glob(args.abeja_glob))
            per_file_target = max(1, (args.max_pairs - total_written) // max(1, len(files)) + 1)
            for path in files:
                if total_written >= args.max_pairs:
                    break
                file_written = 0
                pf = pq.ParquetFile(path)
                for rg in range(pf.num_row_groups):
                    if file_written >= per_file_target or total_written >= args.max_pairs:
                        break
                    col = pf.read_row_group(rg, columns=["content"])["content"]
                    for val in col:
                        if file_written >= per_file_target or total_written >= args.max_pairs:
                            break
                        doc = val.as_py()
                        if not doc:
                            continue
                        cap = min(per_file_target - file_written, args.max_pairs - total_written)
                        w, sk = emit_doc(doc, out_f, is_excluded, args.min_context, args.max_context, cap)
                        file_written += w
                        total_written += w
                        total_skipped += sk
                print(
                    f"after {Path(path).name}: +{file_written:,} (total {total_written:,}, excluded {total_skipped:,})",
                    flush=True,
                )

    print(f"done: {total_written:,} long-context pairs -> {out_path}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
