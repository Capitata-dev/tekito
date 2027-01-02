#!/usr/bin/env python3
"""Export a fine-tuned ModernBERT-ja checkpoint (70m or 310m) to TEKITO's
self-describing, mmap-friendly `ja-span-v1` Data Pack (`model.bin` + `pieces.bin`).

Supports any layer count / hidden size (70m, 310m, or future sizes) with
per-row symmetric INT8 quantization (Q8) compatible with NeuralMath::DotRowsBatch,
plus optional Zero-Softmax LogZ-Head.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import time
from pathlib import Path

import numpy as np
import torch
from transformers import AutoConfig, AutoTokenizer

MAGIC = b"TKSP"
VERSION = 1
ARCH_MODERNBERT = 1
FLAG_HAS_LOGZ_HEAD = 1 << 0
FLAG_HAS_DECODER_BIAS = 1 << 1

PIECE_NORMAL = 0
PIECE_BYTE = 1
PIECE_SPECIAL = 2


def quantize_rows_q8(tensor: torch.Tensor) -> tuple[np.ndarray, np.ndarray]:
    """Symmetric per-row INT8 quantization ([-127, 127]) matching TEKITO's NeuralMath."""
    w = tensor.detach().to(torch.float32).cpu().numpy()
    if w.ndim != 2:
        raise ValueError(f"Expected 2D tensor for Q8 quantization, got shape {w.shape}")
    max_abs = np.max(np.abs(w), axis=1)
    scales = np.where(max_abs > 0.0, max_abs / 127.0, 1.0).astype(np.float32)
    q = np.clip(np.round(w / scales[:, None]), -127, 127).astype(np.int8)
    return np.ascontiguousarray(q), np.ascontiguousarray(scales)


def align64(buf: bytearray) -> None:
    rem = len(buf) & 63
    if rem:
        buf.extend(b"\x00" * (64 - rem))


def append_bytes(buf: bytearray, arr: np.ndarray) -> None:
    align64(buf)
    buf.extend(np.ascontiguousarray(arr).tobytes())


def export_pieces_bin(tok, out_path: Path) -> None:
    """Export HuggingFace Unigram tokenizer vocabulary to compact binary `pieces.bin`.

    Format:
      magic[4] = 'T','K','S','V'
      uint32 version = 1
      uint32 vocab_size
      uint32 unk_id
      uint32 string_table_bytes
      entries[vocab_size]: (uint32 offset, uint16 length, uint8 kind, uint8 pad, float32 score) = 12 bytes each
      string_table[string_table_bytes]: raw UTF-8 piece strings (no NUL terminators)
    """
    tj = json.loads(tok.backend_tokenizer.to_str())
    model = tj["model"]
    if model.get("type") != "Unigram":
        raise ValueError(f"Expected Unigram tokenizer, got {model.get('type')}")
    vocab = model["vocab"]
    unk_id = int(model.get("unk_id", 0))
    special_ids = {int(a["id"]) for a in tj.get("added_tokens", []) if a.get("special")}

    strings = bytearray()
    entries = bytearray()
    for tid, (piece, score) in enumerate(vocab):
        raw = piece.encode("utf-8")
        kind = PIECE_NORMAL
        if tid in special_ids or tid == unk_id:
            kind = PIECE_SPECIAL
        elif len(raw) == 6 and raw.startswith(b"<0x") and raw.endswith(b">"):
            try:
                int(raw[3:5].decode("ascii"), 16)
                kind = PIECE_BYTE
            except ValueError:
                kind = PIECE_NORMAL
        if len(raw) > 65535:
            raise ValueError(f"Piece {tid} exceeds uint16 length")
        entries.extend(struct.pack("<IHBBf", len(strings), len(raw), kind, 0, float(score)))
        strings.extend(raw)

    header = struct.pack("<4sIIII", b"TKSV", 1, len(vocab), unk_id, len(strings))
    out_path.write_bytes(header + entries + strings)


def export_pack(
    ckpt_path: Path,
    model_id: str,
    out_dir: Path,
    blend_weight: float,
    escalate_margin: float,
    max_seq_len: int = 256,
    max_ctx_chars: int = 220,
) -> None:
    t0 = time.perf_counter()
    out_dir.mkdir(parents=True, exist_ok=True)
    cfg = AutoConfig.from_pretrained(model_id)
    tok = AutoTokenizer.from_pretrained(model_id)
    raw = torch.load(ckpt_path, map_location="cpu")
    mlm = raw["mlm"] if "mlm" in raw else raw
    logz = raw.get("logz_head")

    vocab_size = int(cfg.vocab_size)
    hidden = int(cfg.hidden_size)
    layers = int(cfg.num_hidden_layers)
    heads = int(cfg.num_attention_heads)
    ffn = int(cfg.intermediate_size)
    global_every = int(getattr(cfg, "global_attn_every_n_layers", 3))
    local_window = int(getattr(cfg, "local_attention", 128))
    norm_eps = float(getattr(cfg, "norm_eps", 1e-5))

    rope_params = getattr(cfg, "rope_parameters", None) or {}
    global_theta = float(
        rope_params.get("full_attention", {}).get("rope_theta", getattr(cfg, "global_rope_theta", 160000.0) or 160000.0)
    )
    local_theta = float(
        rope_params.get("sliding_attention", {}).get("rope_theta", getattr(cfg, "local_rope_theta", 10000.0) or 10000.0)
    )

    has_decoder_bias = "decoder.bias" in mlm
    has_logz = logz is not None and "net.0.weight" in logz
    logz_mid = int(logz["net.0.weight"].shape[0]) if has_logz else 0
    flags = (FLAG_HAS_LOGZ_HEAD if has_logz else 0) | (FLAG_HAS_DECODER_BIAS if has_decoder_bias else 0)

    cls_id = int(tok.cls_token_id)
    sep_id = int(tok.sep_token_id)
    mask_id = int(tok.mask_token_id)
    unk_id = int(tok.unk_token_id)

    buf = bytearray()
    buf.extend(struct.pack("<4sI", MAGIC, VERSION))
    buf.extend(
        struct.pack(
            "<16I",
            ARCH_MODERNBERT,
            flags,
            vocab_size,
            hidden,
            layers,
            heads,
            ffn,
            global_every,
            local_window,
            max_seq_len,
            max_ctx_chars,
            logz_mid,
            cls_id,
            sep_id,
            mask_id,
            unk_id,
        )
    )
    buf.extend(
        struct.pack(
            "<8f",
            norm_eps,
            global_theta,
            local_theta,
            float(blend_weight),
            float(escalate_margin),
            0.0,
            0.0,
            0.0,
        )
    )

    # 1. Tied token embeddings + embedding norm
    emb_q, emb_s = quantize_rows_q8(mlm["model.embeddings.tok_embeddings.weight"])
    append_bytes(buf, emb_q)
    append_bytes(buf, emb_s)
    append_bytes(buf, mlm["model.embeddings.norm.weight"].to(torch.float32).cpu().numpy())

    # 2. Encoder layers
    for l in range(layers):
        p = f"model.layers.{l}"
        if l > 0:
            append_bytes(buf, mlm[f"{p}.attn_norm.weight"].to(torch.float32).cpu().numpy())
        for key in (f"{p}.attn.Wqkv.weight", f"{p}.attn.Wo.weight"):
            q, s = quantize_rows_q8(mlm[key])
            append_bytes(buf, q)
            append_bytes(buf, s)
        append_bytes(buf, mlm[f"{p}.mlp_norm.weight"].to(torch.float32).cpu().numpy())
        for key in (f"{p}.mlp.Wi.weight", f"{p}.mlp.Wo.weight"):
            q, s = quantize_rows_q8(mlm[key])
            append_bytes(buf, q)
            append_bytes(buf, s)

    # 3. Final norm + prediction head
    append_bytes(buf, mlm["model.final_norm.weight"].to(torch.float32).cpu().numpy())
    hd_q, hd_s = quantize_rows_q8(mlm["head.dense.weight"])
    append_bytes(buf, hd_q)
    append_bytes(buf, hd_s)
    append_bytes(buf, mlm["head.norm.weight"].to(torch.float32).cpu().numpy())

    # 4. Optional decoder bias + Zero-Softmax LogZ-Head
    if has_decoder_bias:
        append_bytes(buf, mlm["decoder.bias"].to(torch.float32).cpu().numpy())
    if has_logz:
        append_bytes(buf, logz["net.0.weight"].to(torch.float32).cpu().numpy())
        append_bytes(buf, logz["net.0.bias"].to(torch.float32).cpu().numpy())
        append_bytes(buf, logz["net.2.weight"].to(torch.float32).cpu().numpy().reshape(-1))
        append_bytes(buf, logz["net.2.bias"].to(torch.float32).cpu().numpy().reshape(-1))

    model_path = out_dir / "model.bin"
    pieces_path = out_dir / "pieces.bin"
    model_path.write_bytes(buf)
    export_pieces_bin(tok, pieces_path)

    manifest = {
        "pack_id": out_dir.name,
        "display_name": "TEKITO-Span (Japanese Span Reranker)",
        "schema_version": 1,
        "version": time.strftime("%Y.%m"),
        "language": "ja-JP",
        "type": "japanese-span",
        "format": "ja-span-v1",
        "file": "model.bin",
        "pieces_file": "pieces.bin",
        "layers": layers,
        "hidden": hidden,
        "vocab": vocab_size,
        "has_logz_head": has_logz,
        "blend_weight": blend_weight,
        "escalate_margin": escalate_margin,
        "sha256": {
            "file": hashlib.sha256(model_path.read_bytes()).hexdigest().upper(),
            "pieces": hashlib.sha256(pieces_path.read_bytes()).hexdigest().upper(),
        },
        "license": "FSL-1.1-ALv2",
        "source": (
            f"TEKITO-Span (ja-span-v1: {layers}-layer INT8 Q8 span reranker"
            + (" with Zero-Softmax LogZ-Head" if has_logz else "")
            + f"), fine-tuned from {model_id} (MIT) with offline logit distillation "
            "from sbintuitions/modernbert-ja-310m (MIT) on commercial-safe Japanese corpora "
            "(ODC-BY 1.0, PDDL 1.0, CC BY 3.0/4.0, Apache-2.0, CC BY 2.0 FR, CC0)"
        ),
        "notice_file": "NOTICE",
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    notice_path = out_dir / "NOTICE"
    if not notice_path.exists():
        notice_path.write_text(
            f"TEKITO-Span (ja-span-v1): the in-process neural span reranker\n"
            f"({layers}-layer INT8 Q8"
            + (" with Zero-Softmax LogZ-Head" if has_logz else "")
            + ")\n"
            "trained and exported by TEKITO under FSL-1.1-ALv2 (Copyright 2026 Capitata).\n\n"
            "Base model and offline logit distillation teacher (permissive licenses):\n\n"
            f"- {model_id} (SB Intuitions Corp.), under the MIT License\n"
            "- sbintuitions/modernbert-ja-310m (SB Intuitions Corp.), under the MIT License\n\n"
            "Fine-tuning corpora (commercial-safe, non-copyleft Japanese text):\n\n"
            "- the zenz-v2.5-dataset (https://huggingface.co/datasets/Miwa-Keita/zenz-v2.5-dataset),\n"
            "  its llm-jp-corpus-v3 part, under the Open Data Commons Attribution License\n"
            "  (ODC-BY 1.0): https://opendatacommons.org/licenses/by/1-0/\n"
            "- ABEJA-CC-JA (https://registry.opendata.aws/abeja-cc-ja/), under the Open Data\n"
            "  Commons Public Domain Dedication and License (PDDL 1.0)\n"
            "- YODAS (https://huggingface.co/datasets/espnet/yodas), its Japanese manual\n"
            "  captions (ja000), under CC BY 3.0: https://creativecommons.org/licenses/by/3.0/\n"
            '  X. Li et al., "YODAS: Youtube-Oriented Dataset for Audio and Speech", ASRU 2023\n'
            "- ASDC, Megagon Labs (https://github.com/megagonlabs/asdc), under CC BY 4.0\n"
            "- the Rosebleu dataset (c) Rosebleu, under the Apache License 2.0:\n"
            "  https://www.apache.org/licenses/LICENSE-2.0\n"
            "- Tatoeba (https://tatoeba.org), under CC BY 2.0 FR\n"
            "- Common Voice text sentences (https://commonvoice.mozilla.org), under CC0 1.0\n"
            "- the Leipzig Corpora Collection, Japanese news 2019 (jpn_newscrawl_2019_1M),\n"
            '  under CC BY 4.0: D. Goldhahn, T. Eckart and U. Quasthoff, "Building Large\n'
            '  Monolingual Dictionaries at the Leipzig Corpora Collection", LREC 2012\n\n'
            "The pack holds the model's quantized weights and word pieces only; it contains\n"
            "no sentences from these sources.\n",
            encoding="utf-8",
        )

    print(
        f"Exported ja-span-v1 pack -> {out_dir}\n"
        f"  model.bin : {model_path.stat().st_size / (1024 * 1024):.2f} MB "
        f"({layers}L d={hidden} h={heads} ffn={ffn} logz={has_logz})\n"
        f"  pieces.bin: {pieces_path.stat().st_size / (1024 * 1024):.2f} MB ({vocab_size} pieces)\n"
        f"  elapsed   : {time.perf_counter() - t0:.2f}s"
    )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", type=Path, required=True)
    ap.add_argument("--model-id", type=str, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--blend-weight", type=float, default=1.20)
    ap.add_argument("--escalate-margin", type=float, default=2.0)
    args = ap.parse_args()
    export_pack(args.ckpt, args.model_id, args.out, args.blend_weight, args.escalate_margin)


if __name__ == "__main__":
    main()
