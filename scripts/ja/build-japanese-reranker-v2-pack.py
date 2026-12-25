#!/usr/bin/env python3
"""Writes a japanese-reranker v2 Data Pack (TKRR v2) from a model trained by
train-japanese-reranker-v2.py: pieces.tsv and int8-quantized reranker.bin.

TKRR v2 header (little-endian):
  "TKRR", u32 version (2), u32 arch (1 = CausalTransformer), u32 flags (bit 0 = self_normalized)
  u32 vocab, embed, layers, heads, kv_heads, ffn_dim, context_pieces, max_seq, top
  f32 rope_theta, scale, weight, ramp_chars, margin, unk_score
  f32 prior[top]
Then, each starting at a multiple of 64 bytes:
  i8  embed_q[vocab][embed], f32 embed_s[vocab], f32 out_bias[vocab]
  For each layer 0..layers-1:
    f32 attn_norm[embed]
    i8  wqkv_q[embed + 2*kv_dim][embed], f32 wqkv_s[embed + 2*kv_dim]
    i8  wo_q[embed][embed],              f32 wo_s[embed]
    f32 ffn_norm[embed]
    i8  wgu_q[2*ffn_dim][embed],         f32 wgu_s[2*ffn_dim]
    i8  wdown_q[embed][ffn_dim],         f32 wdown_s[embed]
  f32 final_norm[embed]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np
import torch

NOTICE = """The language model that checks whole sentences, trained by TEKITO
(scripts/ja/train-japanese-reranker-v2.py) on Japanese text from:

- the zenz-v2.5-dataset (https://huggingface.co/datasets/Miwa-Keita/zenz-v2.5-dataset),
  its llm-jp-corpus-v3 part, under the Open Data Commons Attribution License
  (ODC-BY 1.0): https://opendatacommons.org/licenses/by/1-0/
- ABEJA-CC-JA (https://registry.opendata.aws/abeja-cc-ja/), under the Open Data
  Commons Public Domain Dedication and License (PDDL 1.0)
- YODAS (https://huggingface.co/datasets/espnet/yodas), its Japanese manual
  captions (ja000), under CC BY 3.0: https://creativecommons.org/licenses/by/3.0/
  X. Li et al., "YODAS: Youtube-Oriented Dataset for Audio and Speech", ASRU 2023
- ASDC, Megagon Labs (https://github.com/megagonlabs/asdc), under CC BY 4.0
- the Rosebleu dataset (c) Rosebleu, under the Apache License 2.0:
  https://www.apache.org/licenses/LICENSE-2.0
- Tatoeba (https://tatoeba.org), under CC BY 2.0 FR
- Common Voice text sentences (https://commonvoice.mozilla.org), under CC0 1.0
- the Leipzig Corpora Collection, Japanese news 2019 (jpn_newscrawl_2019_1M),
  under CC BY 4.0: D. Goldhahn, T. Eckart and U. Quasthoff, "Building Large
  Monolingual Dictionaries at the Leipzig Corpora Collection", LREC 2012

The pack holds the model's weights and word pieces only; it contains no
sentences from these sources.
"""


def quantize_rows(matrix: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    scale = np.abs(matrix).max(axis=1) / 127.0
    scale[scale == 0] = 1.0
    q = np.clip(np.rint(matrix / scale[:, None]), -127, 127).astype(np.int8)
    return q, scale.astype(np.float32)


def append_aligned(blob: bytearray, array: np.ndarray) -> None:
    blob += b"\0" * (-len(blob) % 64)
    blob += np.ascontiguousarray(array).tobytes()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", required=True)
    parser.add_argument("--checkpoint", default="finetuned.pt")
    parser.add_argument("--out", required=True)
    parser.add_argument("--weight", type=float, default=1.0)
    parser.add_argument("--ramp-chars", type=float, default=10.0)
    parser.add_argument("--margin", type=float, default=0.5)
    parser.add_argument("--extend-top", type=int, default=0,
                        help="If > len(prior), extend the rank prior tail linearly to this many candidates")
    parser.add_argument("--extend-step", type=float, default=0.03,
                        help="Per-rank decay when extending prior with --extend-top")
    parser.add_argument("--version", default="2026.12")
    args = parser.parse_args()

    from sentencepiece import sentencepiece_model_pb2 as pb

    model_dir, out = Path(args.model), Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    proto = pb.ModelProto()
    proto.ParseFromString((model_dir / "pieces.model").read_bytes())
    spec = proto.normalizer_spec
    assert spec.name == "nmt_nfkc" and spec.add_dummy_prefix and spec.escape_whitespaces, spec.name
    assert proto.trainer_spec.byte_fallback and proto.trainer_spec.model_type == 1

    saved = torch.load(model_dir / args.checkpoint, map_location="cpu", weights_only=False)
    cfg = saved["cfg"]
    arch_str = cfg["arch"]
    assert arch_str in ("transformer", "hybrid"), f"unsupported arch for TKRR v2 exporter: {arch_str}"
    arch_id = 1 if arch_str == "transformer" else 2
    state = {k: v.float().numpy() for k, v in saved["model"].items()}

    vocab = int(cfg["vocab"])
    embed = int(cfg["embed"])
    layers = int(cfg["layers"])
    heads = int(cfg["heads"])
    kv_heads = int(cfg["kv_heads"])
    ffn_dim = int(cfg["ffn_dim"])
    context_pieces = int(cfg["context_pieces"])
    max_seq = int(cfg["max_seq"])
    rope_theta = float(cfg.get("rope_theta", 10000.0))
    flags = 1 if cfg.get("self_normalized", False) else 0
    layer_specs = cfg.get("layer_specs", None)
    if arch_id == 2:
        assert layer_specs and len(layer_specs) == layers, "hybrid arch requires layer_specs of length layers"
    prior = saved["prior"].float().numpy() if "prior" in saved else np.zeros((0,), dtype=np.float32)
    if args.extend_top > len(prior) and len(prior) > 0:
        extra = args.extend_top - len(prior)
        tail = float(prior[-1]) - args.extend_step * np.arange(1, extra + 1, dtype=np.float32)
        prior = np.concatenate([prior, tail])
    scale = float(saved.get("scale", 1.0))
    top = len(prior)
    assert len(proto.pieces) == vocab, (len(proto.pieces), vocab)

    scores = [p.score for p in proto.pieces if p.type == 1]
    unk_score = min(scores) - 10.0
    lines = []
    for i, p in enumerate(proto.pieces):
        assert "\t" not in p.piece and "\n" not in p.piece
        lines.append(f"{i}\t{p.type}\t{p.score:.6f}\t{p.piece}")
    (out / "pieces.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    blob = bytearray(b"TKRR")
    blob += struct.pack(
        "<12I",
        2,
        arch_id,  # 1 = CausalTransformer, 2 = Hybrid (Attention/SWA + RG-LRU SSM)
        flags,
        vocab,
        embed,
        layers,
        heads,
        kv_heads,
        ffn_dim,
        context_pieces,
        max_seq,
        top,
    )
    blob += struct.pack("<6f", rope_theta, scale, args.weight, args.ramp_chars, args.margin, unk_score)
    if top > 0:
        blob += prior.astype(np.float32).tobytes()
    if arch_id == 2:
        for sp_row in layer_specs:
            blob += struct.pack(
                "<5I",
                int(sp_row["kind"]),
                int(sp_row.get("window", 0)),
                int(sp_row.get("ssm_dim", 0)),
                int(sp_row.get("conv_k", 0)),
                int(sp_row["ffn_dim"]),
            )

    emb_q, emb_s = quantize_rows(state["embed.weight"])
    append_aligned(blob, emb_q)
    append_aligned(blob, emb_s)
    append_aligned(blob, state["out_bias"].astype(np.float32))

    for i in range(layers):
        prefix = f"blocks.{i}."
        kind = int(layer_specs[i]["kind"]) if arch_id == 2 else 0
        if kind == 0:
            norm_key = prefix + ("attn_norm.weight" if (prefix + "attn_norm.weight") in state else "norm.weight")
            append_aligned(blob, state[norm_key].astype(np.float32))
            wqkv = np.concatenate(
                [state[prefix + "wq.weight"], state[prefix + "wk.weight"], state[prefix + "wv.weight"]], axis=0
            )
            wqkv_q, wqkv_s = quantize_rows(wqkv)
            append_aligned(blob, wqkv_q)
            append_aligned(blob, wqkv_s)
            wo_q, wo_s = quantize_rows(state[prefix + "wo.weight"])
            append_aligned(blob, wo_q)
            append_aligned(blob, wo_s)
        else:
            append_aligned(blob, state[prefix + "norm.weight"].astype(np.float32))
            win_q, win_s = quantize_rows(state[prefix + "w_in.weight"])
            append_aligned(blob, win_q)
            append_aligned(blob, win_s)
            append_aligned(blob, state[prefix + "conv_w"].astype(np.float32))
            append_aligned(blob, state[prefix + "conv_b"].astype(np.float32))
            if (prefix + "w_ai.weight") in state:
                wai = state[prefix + "w_ai.weight"]
                wai_b = state[prefix + "w_ai.bias"]
            else:
                wai = np.concatenate([state[prefix + "w_a.weight"], state[prefix + "w_i.weight"]], axis=0)
                wai_b = np.concatenate([state[prefix + "w_a.bias"], state[prefix + "w_i.bias"]], axis=0)
            wai_q, wai_s = quantize_rows(wai)
            append_aligned(blob, wai_q)
            append_aligned(blob, wai_s)
            append_aligned(blob, wai_b.astype(np.float32))
            decay_rate = np.exp(np.clip(state[prefix + "log_a"].astype(np.float32), -8.0, 2.0)).astype(np.float32)
            append_aligned(blob, decay_rate)
            wout_q, wout_s = quantize_rows(state[prefix + "w_out.weight"])
            append_aligned(blob, wout_q)
            append_aligned(blob, wout_s)
        ffn_prefix = prefix + ("ffn." if (prefix + "ffn.norm.weight") in state else "")
        ffn_norm_key = (ffn_prefix + "norm.weight") if (ffn_prefix + "norm.weight") in state else (prefix + "ffn_norm.weight")
        append_aligned(blob, state[ffn_norm_key].astype(np.float32))
        wgu = np.concatenate([state[ffn_prefix + "w_gate.weight"], state[ffn_prefix + "w_up.weight"]], axis=0)
        wgu_q, wgu_s = quantize_rows(wgu)
        append_aligned(blob, wgu_q)
        append_aligned(blob, wgu_s)
        wdown_q, wdown_s = quantize_rows(state[ffn_prefix + "w_down.weight"])
        append_aligned(blob, wdown_q)
        append_aligned(blob, wdown_s)

    append_aligned(blob, state["final_norm.weight"].astype(np.float32))

    (out / "reranker.bin").write_bytes(bytes(blob))
    (out / "NOTICE").write_text(NOTICE, encoding="utf-8", newline="\n")

    def sha(name: str) -> str:
        return hashlib.sha256((out / name).read_bytes()).hexdigest().upper()

    manifest = {
        "pack_id": "japanese-reranker",
        "display_name": "Japanese Sentence Check",
        "schema_version": 1,
        "version": args.version,
        "language": "ja-JP",
        "type": "japanese-reranker",
        "format": "ja-rerank-v2",
        "file": "reranker.bin",
        "pieces_file": "pieces.tsv",
        "entry_count": vocab,
        "sha256": {"file": sha("reranker.bin"), "pieces": sha("pieces.tsv")},
        "license": "TEKITO-OWNED",
        "source": "scripts/ja/train-japanese-reranker-v2.py on zenz-v2.5-dataset (ODC-BY 1.0), ABEJA-CC-JA (PDDL), "
        "YODAS ja000 (CC BY 3.0), ASDC (CC BY 4.0), Rosebleu (Apache-2.0), Tatoeba (CC BY 2.0 FR), "
        "Common Voice (CC0), Leipzig jpn_newscrawl_2019_1M (CC BY 4.0)",
        "notice_file": "NOTICE",
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"reranker.bin {len(blob):,} bytes, {vocab} pieces, {layers} layers -> {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
