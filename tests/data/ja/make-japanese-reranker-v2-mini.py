#!/usr/bin/env python3
"""Writes japanese-reranker-v2-mini, a tiny TKRR v2 Causal Transformer pack
for unit tests, with PyTorch reference self-normalized scores in expected.tsv.

  python tests/data/ja/make-japanese-reranker-v2-mini.py PIECES.model
"""

from __future__ import annotations

import importlib.util
import struct
import sys
from pathlib import Path

import numpy as np
import sentencepiece as spm
import torch
from sentencepiece import sentencepiece_model_pb2 as pb

ROOT = Path(__file__).resolve().parents[3]
OUT = Path(__file__).resolve().parent / "japanese-reranker-v2-mini"
EMBED, LAYERS, HEADS, KV_HEADS, FFN, CTX_PIECES, MAX_SEQ, TOP = 32, 2, 4, 2, 64, 16, 64, 3
NORMAL = [
    "▁", "今日", "▁今日", "は", "晴れ", "です", "。", "雨", "天気", "▁abc",
    "a", "b", "c", "12", "1", "2", "▁は", "今", "日", "晴", "れ", "で", "す",
]
CASES = [
    ("", "今日は晴れです。"),
    ("", "今日は雨です。"),
    ("今日は天気です。", "今日は晴れです。"),
    ("今日は天気です。", "abc 12"),
    ("abc 12", "今日は☃"),
]


def load_v2_module():
    path = ROOT / "scripts" / "ja" / "train-japanese-reranker-v2.py"
    spec = importlib.util.spec_from_file_location("train_v2", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def quantize_rows(matrix: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    scale = np.abs(matrix).max(axis=1) / 127.0
    scale[scale == 0] = 1.0
    q = np.clip(np.rint(matrix / scale[:, None]), -127, 127).astype(np.int8)
    return q, scale.astype(np.float32)


def append_aligned(blob: bytearray, array: np.ndarray) -> None:
    blob += b"\0" * (-len(blob) % 64)
    blob += np.ascontiguousarray(array).tobytes()


def main() -> int:
    source = pb.ModelProto()
    source.ParseFromString(Path(sys.argv[1]).read_bytes())
    proto = pb.ModelProto()
    proto.normalizer_spec.CopyFrom(source.normalizer_spec)
    proto.trainer_spec.CopyFrom(source.trainer_spec)
    pieces = [("<unk>", 0.0, 2), ("<s>", 0.0, 3), ("</s>", 0.0, 3), ("<sep>", 0.0, 4)]
    pieces += [(f"<0x{b:02X}>", 0.0, 6) for b in range(256)]
    pieces += [(p, float(-1 - len(p) * 0.1 - i * 0.01), 1) for i, p in enumerate(NORMAL)]
    for text, score, kind in pieces:
        piece = proto.pieces.add()
        piece.piece, piece.score, piece.type = text, score, kind
    proto.trainer_spec.vocab_size = len(pieces)
    sp = spm.SentencePieceProcessor(model_proto=proto.SerializeToString())
    vocab = len(pieces)

    v2 = load_v2_module()
    torch.manual_seed(11)
    cfg = {
        "arch": "transformer",
        "vocab": vocab,
        "embed": EMBED,
        "layers": LAYERS,
        "heads": HEADS,
        "kv_heads": KV_HEADS,
        "ffn_dim": FFN,
        "context_pieces": CTX_PIECES,
        "max_seq": MAX_SEQ,
        "rope_theta": 10000.0,
        "self_normalized": True,
    }
    model = v2.build_model(cfg)
    with torch.no_grad():
        for name, param in model.named_parameters():
            if "norm" in name:
                param.fill_(1.0)
            elif name == "out_bias":
                param.normal_(-3.0, 0.3)
            else:
                param.normal_(0.0, 0.25)
    model.eval()
    state = {k: v.detach().float().numpy() for k, v in model.state_dict().items()}

    prior = np.array([0.0, -0.5, -1.0], dtype=np.float32)
    unk = min(p[1] for p in pieces if p[2] == 1) - 10.0
    OUT.mkdir(exist_ok=True)
    blob = bytearray(b"TKRR")
    blob += struct.pack(
        "<12I", 2, 1, 1, vocab, EMBED, LAYERS, HEADS, KV_HEADS, FFN, CTX_PIECES, MAX_SEQ, TOP
    )
    blob += struct.pack("<6f", 10000.0, 1.0, 1.0, 0.0, 0.0, unk) + prior.tobytes()

    emb_q, emb_s = quantize_rows(state["embed.weight"])
    append_aligned(blob, emb_q)
    append_aligned(blob, emb_s)
    append_aligned(blob, state["out_bias"].astype(np.float32))
    deq = {"embed.weight": torch.from_numpy(emb_q * emb_s[:, None]), "out_bias": torch.from_numpy(state["out_bias"].astype(np.float32))}
    for i in range(LAYERS):
        p = f"blocks.{i}."
        append_aligned(blob, state[p + "attn_norm.weight"].astype(np.float32))
        deq[p + "attn_norm.weight"] = torch.from_numpy(state[p + "attn_norm.weight"].astype(np.float32))
        wqkv_q, wqkv_s = quantize_rows(
            np.concatenate([state[p + "wq.weight"], state[p + "wk.weight"], state[p + "wv.weight"]], axis=0)
        )
        append_aligned(blob, wqkv_q)
        append_aligned(blob, wqkv_s)
        wqkv_f = wqkv_q * wqkv_s[:, None]
        kv_dim = KV_HEADS * (EMBED // HEADS)
        deq[p + "wq.weight"] = torch.from_numpy(wqkv_f[:EMBED])
        deq[p + "wk.weight"] = torch.from_numpy(wqkv_f[EMBED : EMBED + kv_dim])
        deq[p + "wv.weight"] = torch.from_numpy(wqkv_f[EMBED + kv_dim :])
        wo_q, wo_s = quantize_rows(state[p + "wo.weight"])
        append_aligned(blob, wo_q)
        append_aligned(blob, wo_s)
        deq[p + "wo.weight"] = torch.from_numpy(wo_q * wo_s[:, None])
        append_aligned(blob, state[p + "ffn_norm.weight"].astype(np.float32))
        deq[p + "ffn_norm.weight"] = torch.from_numpy(state[p + "ffn_norm.weight"].astype(np.float32))
        wgu_q, wgu_s = quantize_rows(
            np.concatenate([state[p + "w_gate.weight"], state[p + "w_up.weight"]], axis=0)
        )
        append_aligned(blob, wgu_q)
        append_aligned(blob, wgu_s)
        wgu_f = wgu_q * wgu_s[:, None]
        deq[p + "w_gate.weight"] = torch.from_numpy(wgu_f[:FFN])
        deq[p + "w_up.weight"] = torch.from_numpy(wgu_f[FFN:])
        wd_q, wd_s = quantize_rows(state[p + "w_down.weight"])
        append_aligned(blob, wd_q)
        append_aligned(blob, wd_s)
        deq[p + "w_down.weight"] = torch.from_numpy(wd_q * wd_s[:, None])
    append_aligned(blob, state["final_norm.weight"].astype(np.float32))
    deq["final_norm.weight"] = torch.from_numpy(state["final_norm.weight"].astype(np.float32))
    model.load_state_dict(deq)

    (OUT / "reranker.bin").write_bytes(bytes(blob))
    lines = [f"{i}\t{kind}\t{score:.6f}\t{text}" for i, (text, score, kind) in enumerate(pieces)]
    (OUT / "pieces.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    (OUT / "NOTICE").write_text("Random weights for tests only.\n", encoding="utf-8", newline="\n")
    (OUT / "manifest.json").write_text(
        '{\n  "pack_id": "japanese-reranker",\n  "type": "japanese-reranker",\n  "format": "ja-rerank-v2",\n'
        '  "file": "reranker.bin",\n  "license": "TEKITO-OWNED",\n  "notice_file": "NOTICE"\n}\n',
        encoding="utf-8",
        newline="\n",
    )

    with open(OUT / "expected.tsv", "w", encoding="utf-8", newline="\n") as f, torch.no_grad():
        for ctx, text in CASES:
            c_ids = sp.encode(ctx)[-CTX_PIECES:] if ctx else []
            t_ids = sp.encode(text)
            seq = c_ids + [3] + t_ids + [2]
            x = torch.tensor([seq], dtype=torch.long)
            start = torch.tensor([len(c_ids) + 1], dtype=torch.long)
            lengths = torch.tensor([len(seq)], dtype=torch.long)
            _, _, picked, _ = model.token_stats(x, start, lengths)
            score = float(picked.sum().item())
            f.write(f"{ctx}\t{text}\t{score:.5f}\n")
    print(f"{vocab} pieces, {len(blob)} bytes -> {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
