#!/usr/bin/env python3
"""Trains a next-generation in-process Japanese sentence reranker LM.

Supports two architectures under a shared data and evaluation pipeline:
  - transformer: Pre-norm RMSNorm causal Transformer with RoPE, GQA, SwiGLU
  - lstm2:       2-layer residual LSTM with projection

Key upgrades over v1 (train-japanese-wordlm.py):
  - Self-normalizing output layer (log Z penalty + per-piece output bias) so
    inference scores each candidate piece with one dot product instead of a
    full vocabulary softmax.
  - Longer left context (configurable, default 96 pieces vs v1's 24).
  - Larger vocabulary (configurable, default 24000 vs v1's 16000).
  - Built-in GPU safety throttling (--memory-fraction <= 0.80, --duty-cycle).

Steps:
  prepare   Build SentencePiece model and tokenized binary arrays from
            (context, text) TSV files while excluding benchmark sentences.
  pretrain  Next-piece language model training with self-normalization.
  distill   Distill from teacher list scores (and/or ground-truth meant rows)
            while preserving self-normalization.
  check-sn  Measure exact vs self-normalized log-prob error on held-out data.
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import importlib.util
import json
import math
import os
import random
import re
import shutil
import sys
import time
from pathlib import Path

import numpy as np

SEP, EOS = 3, 2  # SentencePiece ids: 0 unk, 1 bos, 2 eos, 3 <sep>


def load_keys_module():
    path = Path(__file__).resolve().parent / "make-reranker-keys.py"
    spec = importlib.util.spec_from_file_location("make_reranker_keys", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def excluded_test(exclude_dirs: list[str], exclude_sha1: list[str]):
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

    def test(text: str) -> bool:
        if text in excluded:
            return True
        if not hashes:
            return False
        parts = [text, *(p for p in re.split(r"(?<=[。！？.!?])", text) if p)]
        return any(hashlib.sha1(p.encode("utf-8")).hexdigest() in hashes for p in parts)

    return test


def select_device(memory_fraction: float, force_cpu: bool = False):
    import torch

    torch.backends.cudnn.enabled = False  # MIOpen RNN kernels fail to compile on Windows
    if force_cpu or not torch.cuda.is_available():
        return torch.device("cpu")
    capped = max(0.1, min(0.80, float(memory_fraction)))
    torch.cuda.set_per_process_memory_fraction(capped)
    return torch.device("cuda")


class DutyLimiter:
    """Keeps sustained GPU duty cycle below a target fraction via step pacing."""

    def __init__(self, duty_cycle: float, is_cuda: bool):
        self.duty = max(0.1, min(0.80, float(duty_cycle)))
        self.is_cuda = is_cuda
        self._t0 = time.perf_counter()

    def begin(self) -> None:
        self._t0 = time.perf_counter()

    def end(self) -> None:
        if not self.is_cuda or self.duty >= 0.999:
            return
        import torch

        torch.cuda.synchronize()
        busy = time.perf_counter() - self._t0
        idle = busy * (1.0 - self.duty) / self.duty
        if idle > 0.0005:
            time.sleep(min(idle, 0.5))


def build_model(cfg: dict):
    import torch
    import torch.nn as nn
    import torch.nn.functional as F

    arch = cfg["arch"]
    vocab = int(cfg["vocab"])
    embed = int(cfg["embed"])

    if arch == "lstm2":
        hidden = int(cfg["hidden"])
        layers = int(cfg.get("layers", 2))

        class ResidualLSTM(nn.Module):
            def __init__(self):
                super().__init__()
                self.cfg = dict(cfg)
                self.embed = nn.Embedding(vocab, embed)
                self.layers = nn.ModuleList(
                    [nn.LSTM(embed if i == 0 else hidden, hidden, batch_first=True) for i in range(layers)]
                )
                self.norms = nn.ModuleList([nn.RMSNorm(hidden, eps=1e-6) for _ in range(layers)])
                self.project = nn.Linear(hidden, embed)
                self.out_bias = nn.Parameter(torch.full((vocab,), -math.log(vocab)))
                nn.init.normal_(self.embed.weight, std=0.02)
                nn.init.normal_(self.project.weight, std=0.02)
                nn.init.zeros_(self.project.bias)

            def hidden_states(self, x):
                h = self.embed(x)
                for i, (lstm, norm) in enumerate(zip(self.layers, self.norms)):
                    out, _ = lstm(h)
                    h = norm(out + h) if i > 0 else norm(out)
                return self.project(h)

            def logits_at(self, h_sel):
                return F.linear(h_sel, self.embed.weight, self.out_bias).float()

            def token_stats(self, x, start, lengths):
                proj = self.hidden_states(x[:, :-1])
                positions = torch.arange(1, x.shape[1], device=x.device).unsqueeze(0)
                mask = (positions >= start.unsqueeze(1)) & (positions < lengths.unsqueeze(1))
                rows = torch.nonzero(mask, as_tuple=True)[0]
                targets = x[:, 1:][mask]
                logits = self.logits_at(proj[mask])
                log_z = torch.logsumexp(logits, dim=-1)
                picked = logits.gather(-1, targets.unsqueeze(-1)).squeeze(-1)
                exact_logp = picked - log_z
                return rows, exact_logp, picked, log_z

        return ResidualLSTM()

    if arch == "transformer":
        n_layers = int(cfg["layers"])
        n_heads = int(cfg["heads"])
        n_kv_heads = int(cfg["kv_heads"])
        ffn_dim = int(cfg["ffn_dim"])
        max_seq = int(cfg.get("max_seq", 256))
        rope_theta = float(cfg.get("rope_theta", 10000.0))
        head_dim = embed // n_heads
        assert embed % n_heads == 0 and n_heads % n_kv_heads == 0 and head_dim % 2 == 0

        def precompute_rope(seq_len: int, dim: int, theta: float):
            inv = 1.0 / (theta ** (torch.arange(0, dim, 2, dtype=torch.float32) / dim))
            pos = torch.arange(seq_len, dtype=torch.float32)
            angles = torch.outer(pos, inv)
            return torch.cos(angles), torch.sin(angles)

        def apply_rope(t, cos, sin):
            # t: [B, H, T, D], cos/sin: [T, D/2]
            t_even = t[..., 0::2]
            t_odd = t[..., 1::2]
            c = cos[: t.shape[2]].unsqueeze(0).unsqueeze(0)
            s = sin[: t.shape[2]].unsqueeze(0).unsqueeze(0)
            out_even = t_even * c - t_odd * s
            out_odd = t_even * s + t_odd * c
            return torch.stack((out_even, out_odd), dim=-1).flatten(-2)

        class Block(nn.Module):
            def __init__(self):
                super().__init__()
                self.attn_norm = nn.RMSNorm(embed, eps=1e-6)
                self.wq = nn.Linear(embed, n_heads * head_dim, bias=False)
                self.wk = nn.Linear(embed, n_kv_heads * head_dim, bias=False)
                self.wv = nn.Linear(embed, n_kv_heads * head_dim, bias=False)
                self.wo = nn.Linear(n_heads * head_dim, embed, bias=False)
                self.ffn_norm = nn.RMSNorm(embed, eps=1e-6)
                self.w_gate = nn.Linear(embed, ffn_dim, bias=False)
                self.w_up = nn.Linear(embed, ffn_dim, bias=False)
                self.w_down = nn.Linear(ffn_dim, embed, bias=False)

            def forward(self, x, cos, sin):
                bsz, seqlen, _ = x.shape
                h = self.attn_norm(x)
                q = self.wq(h).view(bsz, seqlen, n_heads, head_dim).transpose(1, 2)
                k = self.wk(h).view(bsz, seqlen, n_kv_heads, head_dim).transpose(1, 2)
                v = self.wv(h).view(bsz, seqlen, n_kv_heads, head_dim).transpose(1, 2)
                q = apply_rope(q, cos, sin)
                k = apply_rope(k, cos, sin)
                if n_kv_heads != n_heads:
                    rep = n_heads // n_kv_heads
                    k = k.repeat_interleave(rep, dim=1)
                    v = v.repeat_interleave(rep, dim=1)
                attn = F.scaled_dot_product_attention(q, k, v, is_causal=True)
                attn = attn.transpose(1, 2).contiguous().view(bsz, seqlen, embed)
                x = x + self.wo(attn)
                h2 = self.ffn_norm(x)
                x = x + self.w_down(F.silu(self.w_gate(h2)) * self.w_up(h2))
                return x

        class CausalTransformerLM(nn.Module):
            def __init__(self):
                super().__init__()
                self.cfg = dict(cfg)
                self.embed = nn.Embedding(vocab, embed)
                self.blocks = nn.ModuleList([Block() for _ in range(n_layers)])
                self.final_norm = nn.RMSNorm(embed, eps=1e-6)
                self.out_bias = nn.Parameter(torch.full((vocab,), -math.log(vocab)))
                cos, sin = precompute_rope(max_seq, head_dim, rope_theta)
                self.register_buffer("rope_cos", cos, persistent=False)
                self.register_buffer("rope_sin", sin, persistent=False)
                self._init_weights(n_layers)

            def _init_weights(self, n_layers: int):
                nn.init.normal_(self.embed.weight, std=0.02)
                resid_std = 0.02 / math.sqrt(2 * n_layers)
                for block in self.blocks:
                    for mod in (block.wq, block.wk, block.wv, block.w_gate, block.w_up):
                        nn.init.normal_(mod.weight, std=0.02)
                    nn.init.normal_(block.wo.weight, std=resid_std)
                    nn.init.normal_(block.w_down.weight, std=resid_std)

            def hidden_states(self, x):
                h = self.embed(x)
                cos = self.rope_cos.to(dtype=h.dtype)
                sin = self.rope_sin.to(dtype=h.dtype)
                for block in self.blocks:
                    h = block(h, cos, sin)
                return self.final_norm(h)

            def logits_at(self, h_sel):
                return F.linear(h_sel, self.embed.weight, self.out_bias).float()

            def token_stats(self, x, start, lengths):
                proj = self.hidden_states(x[:, :-1])
                positions = torch.arange(1, x.shape[1], device=x.device).unsqueeze(0)
                mask = (positions >= start.unsqueeze(1)) & (positions < lengths.unsqueeze(1))
                rows = torch.nonzero(mask, as_tuple=True)[0]
                targets = x[:, 1:][mask]
                logits = self.logits_at(proj[mask])
                log_z = torch.logsumexp(logits, dim=-1)
                picked = logits.gather(-1, targets.unsqueeze(-1)).squeeze(-1)
                exact_logp = picked - log_z
                return rows, exact_logp, picked, log_z

        return CausalTransformerLM()

    raise ValueError(f"unknown arch: {arch}")


def pad(seqs, dev):
    import torch

    width = max(len(s) for s in seqs)
    x = torch.zeros((len(seqs), width), dtype=torch.long)
    for i, s in enumerate(seqs):
        x[i, : len(s)] = torch.as_tensor(s, dtype=torch.long)
    return x.to(dev, non_blocking=True)


def prepare(args) -> None:
    import sentencepiece as spm

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    left_out = excluded_test(args.exclude_dir, args.exclude_sha1)

    rows: list[tuple[str, str]] = []
    dropped = 0
    default_cap = (args.max_sentences * 2 // len(args.lm_tsv)) + 1 if args.max_sentences else 0
    for spec in args.lm_tsv:
        lm_tsv, sep_at, limit_s = spec.rpartition("@")
        if sep_at and limit_s.isdigit():
            per_file_cap = int(limit_s)
        else:
            lm_tsv = spec
            per_file_cap = default_cap
        kept_here = 0
        with open(lm_tsv, encoding="utf-8", errors="replace") as f:
            for line in f:
                context, _, text = line.rstrip("\n").partition("\t")
                text = text.strip()
                if not text:
                    continue
                if left_out(text):
                    dropped += 1
                    continue
                rows.append((context.strip(), text))
                kept_here += 1
                if per_file_cap and kept_here >= per_file_cap:
                    break
        print(f"loaded {kept_here:,} from {Path(lm_tsv).name} (total {len(rows):,})", flush=True)

    random.Random(args.seed).shuffle(rows)
    if args.max_sentences and len(rows) > args.max_sentences:
        rows = rows[: args.max_sentences]
    print(f"{len(rows):,} sentences kept, {dropped:,} excluded", flush=True)

    if args.pieces:
        for suffix in (".model", ".vocab"):
            shutil.copyfile(Path(args.pieces).with_suffix(suffix), out / f"pieces{suffix}")
    else:
        sample = out / "pieces_sample.txt"
        sample_n = min(len(rows), args.piece_sample)
        with open(sample, "w", encoding="utf-8", newline="\n") as f:
            for _, text in rows[:sample_n]:
                f.write(text + "\n")
        spm.SentencePieceTrainer.train(
            input=str(sample),
            model_prefix=str(out / "pieces"),
            vocab_size=args.vocab,
            model_type="unigram",
            character_coverage=0.9995,
            byte_fallback=True,
            user_defined_symbols=["<sep>"],
            unk_id=0,
            bos_id=1,
            eos_id=2,
            num_threads=max(1, min(16, os.cpu_count() or 4)),
            input_sentence_size=sample_n if sample_n > 100 else 0,
            shuffle_input_sentence=True,
            max_sentence_length=4096,
        )
        sample.unlink()

    sp = spm.SentencePieceProcessor(model_file=str(out / "pieces.model"))
    assert sp.piece_to_id("<sep>") == SEP
    vocab_size = sp.get_piece_size()
    token_dtype = np.uint16 if vocab_size <= 65535 else np.uint32

    import array

    typecode = "H" if vocab_size <= 65535 else "I"
    tokens_buf = array.array(typecode)
    starts = np.empty(len(rows) + 1, dtype=np.int64)
    targets = np.empty(len(rows), dtype=np.int32)
    starts[0] = 0
    ctx_limit = args.context_pieces
    max_pieces = args.max_pieces
    idx = 0
    for begin in range(0, len(rows), 100000):
        chunk = rows[begin : begin + 100000]
        contexts = sp.encode([c for c, _ in chunk])
        texts = sp.encode([t for _, t in chunk])
        for c, t in zip(contexts, texts):
            t = t[: max_pieces - 1] + [EOS]
            seq = (c[-ctx_limit:] if ctx_limit > 0 else []) + [SEP] + t
            targets[idx] = len(seq) - len(t)
            tokens_buf.extend(seq)
            idx += 1
            starts[idx] = len(tokens_buf)
        if idx % 2000000 == 0:
            print(f"tokenized {idx:,}/{len(rows):,} sentences ({len(tokens_buf):,} pieces)", flush=True)

    tokens_arr = np.frombuffer(tokens_buf, dtype=token_dtype)
    np.save(out / "tokens.npy", tokens_arr)
    np.save(out / "starts.npy", starts)
    np.save(out / "targets.npy", targets)
    meta = {
        "sentences": len(targets),
        "tokens": len(tokens_arr),
        "vocab": vocab_size,
        "context_pieces": ctx_limit,
        "max_pieces": max_pieces,
    }
    (out / "data_meta.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {len(tokens_arr):,} pieces across {len(targets):,} sentences (vocab={vocab_size}, ctx={ctx_limit})")


def pretrain(args) -> None:
    import sentencepiece as spm
    import torch

    data_dir = Path(args.data)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for suffix in (".model", ".vocab"):
        src = data_dir / f"pieces{suffix}"
        dst = out / f"pieces{suffix}"
        if src.exists() and src.resolve() != dst.resolve():
            shutil.copyfile(src, dst)

    meta = json.loads((data_dir / "data_meta.json").read_text(encoding="utf-8"))
    dev = select_device(args.memory_fraction, force_cpu=args.cpu)
    limiter = DutyLimiter(args.duty_cycle, dev.type == "cuda")

    tokens = np.load(data_dir / "tokens.npy", mmap_mode="r")
    starts = np.load(data_dir / "starts.npy")
    targets = np.load(data_dir / "targets.npy")
    n = len(targets)
    keep = max(1, min(args.keep_apart, n // 10))
    sp = spm.SentencePieceProcessor(model_file=str(data_dir / "pieces.model"))
    vocab = sp.get_piece_size()

    cfg = {
        "arch": args.arch,
        "vocab": vocab,
        "embed": args.embed,
        "hidden": args.hidden,
        "layers": args.layers,
        "heads": args.heads,
        "kv_heads": args.kv_heads,
        "ffn_dim": args.ffn_dim,
        "context_pieces": int(meta["context_pieces"]),
        "max_pieces": int(meta["max_pieces"]),
        "max_seq": int(meta["context_pieces"]) + int(meta["max_pieces"]) + 8,
        "self_normalized": args.sn_alpha > 0.0,
        "sn_alpha": args.sn_alpha,
    }
    torch.manual_seed(args.seed)
    model = build_model(cfg).to(dev)
    if args.init:
        saved = torch.load(args.init, map_location="cpu")
        model.load_state_dict(saved["model"])

    param_count = sum(p.numel() for p in model.parameters())
    print(f"arch={args.arch} params={param_count:,} dev={dev} ctx={cfg['context_pieces']} sn_alpha={args.sn_alpha}", flush=True)

    opt = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=args.weight_decay)
    train_n = n - keep
    steps_per_epoch = max(1, train_n // args.batch)
    steps_total = args.max_steps if args.max_steps > 0 else args.epochs * steps_per_epoch
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=args.lr, total_steps=max(1, steps_total), pct_start=0.03)
    amp = {"fp16": torch.float16, "bf16": torch.bfloat16, "none": None}[args.amp] if dev.type == "cuda" else None

    def make_batch(ids):
        seqs = [tokens[starts[i] : starts[i + 1]].astype(np.int64) for i in ids]
        x = pad(seqs, dev)
        lengths = torch.as_tensor([len(s) for s in seqs], device=dev)
        start = torch.as_tensor(targets[ids], device=dev)
        return x, start, lengths

    def evaluate():
        model.eval()
        nll_sum = sn_sq_sum = abs_z_sum = 0.0
        piece_count = 0
        with torch.no_grad():
            for b in range(0, keep, args.eval_batch):
                ids = np.arange(b, min(keep, b + args.eval_batch))
                x, start, lengths = make_batch(ids)
                with torch.autocast("cuda", dtype=amp, enabled=amp is not None):
                    _, exact_logp, _, log_z = model.token_stats(x, start, lengths)
                nll_sum -= float(exact_logp.sum().item())
                sn_sq_sum += float((log_z**2).sum().item())
                abs_z_sum += float(log_z.abs().sum().item())
                piece_count += int(exact_logp.numel())
        model.train()
        ppl = math.exp(nll_sum / max(1, piece_count))
        return ppl, math.sqrt(sn_sq_sum / max(1, piece_count)), abs_z_sum / max(1, piece_count)

    def save_ckpt(name: str):
        torch.save({"model": model.state_dict(), "cfg": cfg}, out / name)

    order = np.arange(keep, n)
    began = time.time()
    step = 0
    for epoch in range(args.epochs):
        np.random.default_rng(args.seed + epoch).shuffle(order)
        for b in range(0, len(order) - args.batch + 1, args.batch):
            limiter.begin()
            ids = order[b : b + args.batch]
            # Sort by sequence length within batch for minimal padding waste.
            lens = starts[ids + 1] - starts[ids]
            ids = ids[np.argsort(lens)]
            x, start, lengths = make_batch(ids)
            with torch.autocast("cuda", dtype=amp, enabled=amp is not None):
                _, exact_logp, _, log_z = model.token_stats(x, start, lengths)
            nll = -exact_logp.mean()
            sn = (log_z**2).mean()
            loss = nll + args.sn_alpha * sn
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            sched.step()
            limiter.end()
            step += 1

            if step == 100 and dev.type == "cuda":
                print(
                    f"100 steps in {time.time() - began:.1f}s, GPU mem peak "
                    f"{torch.cuda.max_memory_allocated() / 2**30:.2f} GB",
                    flush=True,
                )
            if step % args.print_every == 0:
                print(
                    f"step {step}/{steps_total} nll={nll.item():.3f} rmse_logZ={math.sqrt(sn.item()):.3f} "
                    f"elapsed={time.time() - began:.0f}s",
                    flush=True,
                )
            if step % args.log_every == 0:
                ppl, rmse_z, mae_z = evaluate()
                print(
                    f"eval step {step}/{steps_total}: ppl={ppl:.2f} rmse_logZ={rmse_z:.3f} mae_logZ={mae_z:.3f} "
                    f"({time.time() - began:.0f}s)",
                    flush=True,
                )
                save_ckpt("pretrained.pt")
            if args.max_steps and step >= args.max_steps:
                break
        if args.max_steps and step >= args.max_steps:
            break

    ppl, rmse_z, mae_z = evaluate()
    print(f"done: ppl={ppl:.2f} rmse_logZ={rmse_z:.3f} mae_logZ={mae_z:.3f} ({time.time() - began:.1f}s)", flush=True)
    save_ckpt("pretrained.pt")


def distill(args) -> None:
    import sentencepiece as spm
    import torch

    src_dir = Path(args.model_dir)
    out = Path(args.write)
    out.mkdir(parents=True, exist_ok=True)
    for suffix in (".model", ".vocab"):
        src = src_dir / f"pieces{suffix}"
        if src.exists():
            shutil.copyfile(src, out / f"pieces{suffix}")

    dev = select_device(args.memory_fraction, force_cpu=args.cpu)
    limiter = DutyLimiter(args.duty_cycle, dev.type == "cuda")
    sp = spm.SentencePieceProcessor(model_file=str(src_dir / "pieces.model"))
    saved = torch.load(src_dir / args.checkpoint, map_location="cpu")
    cfg = dict(saved["cfg"])
    model = build_model(cfg).to(dev)
    model.load_state_dict(saved["model"])

    ctx_limit = int(cfg["context_pieces"])
    max_pieces = int(cfg["max_pieces"])
    top = args.top

    contexts = {}
    if args.contexts:
        with open(args.contexts, encoding="utf-8") as f:
            for line in f:
                k, _, c = line.rstrip("\n").partition("\t")
                contexts[k] = c

    lists: dict[str, tuple[list[str], list[int]]] = {}
    for pattern in args.lists:
        for path in sorted(glob.glob(pattern)):
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    if len(parts) < 5 or int(parts[2]) >= top:
                        continue
                    texts, meant = lists.setdefault(parts[1], ([], [-1]))
                    if parts[3] == "1" and meant[0] < 0:
                        meant[0] = len(texts)
                    texts.append(parts[4])

    taught: dict[str, dict[int, float]] = {}
    for pattern in args.teacher:
        for path in sorted(glob.glob(pattern)):
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    if len(parts) >= 5 and int(parts[2]) < top:
                        taught.setdefault(parts[1], {})[int(parts[2])] = float(parts[4])

    data = {}
    for k, (texts, meant) in lists.items():
        lp = taught.get(k, {})
        if len(texts) > 1 and all(r in lp for r in range(len(texts))):
            data[k] = (texts, meant[0], [lp[r] for r in range(len(texts))])

    ids = sorted(data)
    random.Random(args.seed).shuffle(ids)
    apart_n = max(1, min(args.apart_max or len(ids), len(ids) * 5 // 100))
    apart = ids[:apart_n]
    train_ids = ids[apart_n:]
    if args.max_lists:
        train_ids = train_ids[: args.max_lists]
    with_meant = sum(data[k][1] >= 0 for k in ids)
    print(
        f"{len(ids):,} lists ({with_meant:,} with meant; train={len(train_ids):,}, apart={len(apart):,})",
        flush=True,
    )

    prior = torch.nn.Parameter(
        saved["prior"].float().to(dev) if "prior" in saved else torch.zeros(top, device=dev)
    )
    scale = torch.nn.Parameter(
        torch.tensor(float(saved.get("scale", 0.3)), device=dev)
    )
    opt = torch.optim.AdamW(
        [{"params": model.parameters(), "lr": args.lr}, {"params": [prior, scale], "lr": 1e-3}],
        weight_decay=0.0,
    )
    amp = {"fp16": torch.float16, "bf16": torch.bfloat16, "none": None}[args.amp] if dev.type == "cuda" else None

    def score_batch(batch_ids):
        seqs, starts, ranks = [], [], []
        for k in batch_ids:
            c = sp.encode(contexts.get(k, ""))[-ctx_limit:] + [SEP]
            for r, t in enumerate(sp.encode(data[k][0])):
                seqs.append(c + t[: max_pieces - 1] + [EOS])
                starts.append(len(c))
                ranks.append(r)
        x = pad(seqs, dev)
        lengths = torch.as_tensor([len(s) for s in seqs], device=dev)
        with torch.autocast("cuda", dtype=amp, enabled=amp is not None):
            rows, exact_logp, picked, log_z = model.token_stats(x, torch.as_tensor(starts, device=dev), lengths)
        n_seqs = len(seqs)
        exact_sum = torch.zeros(n_seqs, device=dev).index_add_(0, rows, exact_logp)
        sn_sum = torch.zeros(n_seqs, device=dev).index_add_(0, rows, picked)
        sn_pen = (log_z**2).mean()
        r_idx = torch.as_tensor(ranks, device=dev)
        return scale * exact_sum + prior[r_idx], scale * sn_sum + prior[r_idx], sn_pen

    def loss_and_counts(batch_ids):
        s_exact, s_sn, sn_pen = score_batch(batch_ids)
        loss = args.sn_alpha * sn_pen
        at = 0
        # [with_meant, engine_first, teacher_right, model_exact_right, model_sn_right, match_teacher]
        counts = [0, 0, 0, 0, 0, 0]
        for k in batch_ids:
            texts, meant, teacher = data[k]
            row_e = s_exact[at : at + len(texts)]
            row_s = s_sn[at : at + len(texts)]
            at += len(texts)
            t = torch.tensor(teacher, device=dev)
            target = torch.softmax(t / args.temperature, 0)
            logp = torch.log_softmax(row_s if args.score_with_sn else row_e, 0)
            loss = loss + ((1.0 - args.alpha) * -(target * logp).sum()) / len(batch_ids)
            if meant >= 0:
                loss = loss + (args.alpha * -logp[meant]) / len(batch_ids)
                counts[0] += 1
                counts[1] += int(meant == 0)
                counts[2] += int(int(t.argmax()) == meant)
                counts[3] += int(int(row_e.argmax()) == meant)
                counts[4] += int(int(row_s.argmax()) == meant)
            counts[5] += int(int(row_s.argmax()) == int(t.argmax()))
        return loss, counts, float(sn_pen.item())

    def check():
        model.eval()
        total = [0] * 6
        sn_sum, batches = 0.0, 0
        with torch.no_grad():
            for b in range(0, len(apart), 16):
                limiter.begin()
                _, c, snp = loss_and_counts(apart[b : b + 16])
                limiter.end()
                total = [x + y for x, y in zip(total, c)]
                sn_sum += snp
                batches += 1
        model.train()
        n = max(1, total[0])
        return (
            f"apart (meant={total[0]}): first={100 * total[1] / n:.1f}% teacher={100 * total[2] / n:.1f}% "
            f"exact={100 * total[3] / n:.1f}% sn={100 * total[4] / n:.1f}% "
            f"as_teacher={100 * total[5] / len(apart):.1f}% rmse_logZ={math.sqrt(sn_sum / max(1, batches)):.3f}"
        )

    print(f"before: {check()}", flush=True)
    began = time.time()
    step = 0
    best_sn = -1.0
    for epoch in range(args.epochs):
        random.Random(args.seed + epoch).shuffle(train_ids)
        for b in range(0, len(train_ids), args.batch):
            limiter.begin()
            loss, _, _ = loss_and_counts(train_ids[b : b + args.batch])
            if not torch.isfinite(loss):
                raise RuntimeError(f"non-finite loss at step {step}: {loss.item()}")
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            limiter.end()
            step += 1
            if step % args.check_every == 0:
                msg = check()
                print(f"epoch {epoch} step {step}: {msg} scale={scale.item():.3f} ({time.time() - began:.0f}s)", flush=True)
                m_sn = re.search(r"sn=([0-9.]+)%", msg)
                if m_sn and float(m_sn.group(1)) > best_sn:
                    best_sn = float(m_sn.group(1))
                    torch.save(
                        {"model": model.state_dict(), "cfg": cfg, "prior": prior.detach().cpu(), "scale": float(scale.item())},
                        out / "best.pt",
                    )
            if args.max_steps and step >= args.max_steps:
                break
        if args.max_steps and step >= args.max_steps:
            break

    print(f"done: {check()}", flush=True)
    torch.save(
        {"model": model.state_dict(), "cfg": cfg, "prior": prior.detach().cpu(), "scale": float(scale.item())},
        out / "finetuned.pt",
    )
    print(f"-> {out / 'finetuned.pt'}")


def char_errors(a: str, b: str) -> int:
    row = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        prev, row[0] = row[0], i
        for j, cb in enumerate(b, 1):
            prev, row[j] = row[j], min(row[j] + 1, row[j - 1] + 1, prev + (ca != cb))
    return row[-1]


def mwer(args) -> None:
    import sentencepiece as spm
    import torch
    import unicodedata

    src_dir = Path(args.model_dir)
    out = Path(args.write)
    out.mkdir(parents=True, exist_ok=True)
    for suffix in (".model", ".vocab"):
        src = src_dir / f"pieces{suffix}"
        if src.exists():
            shutil.copyfile(src, out / f"pieces{suffix}")

    dev = select_device(args.memory_fraction, force_cpu=args.cpu)
    limiter = DutyLimiter(args.duty_cycle, dev.type == "cuda")
    sp = spm.SentencePieceProcessor(model_file=str(src_dir / "pieces.model"))
    saved = torch.load(src_dir / args.checkpoint, map_location="cpu")
    cfg = dict(saved["cfg"])
    model = build_model(cfg).to(dev)
    model.load_state_dict(saved["model"])
    init_prior = saved["prior"].float() if "prior" in saved else torch.zeros(args.top, dtype=torch.float32)
    init_scale = float(saved.get("scale", 0.05))
    top = len(init_prior)
    ctx_limit = int(cfg["context_pieces"])
    max_pieces = int(cfg["max_pieces"])

    meant_texts = {}
    with open(args.meant, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 3:
                meant_texts[parts[0]] = [unicodedata.normalize("NFKC", t) for t in parts[2:]]
    contexts = {}
    if args.contexts:
        with open(args.contexts, encoding="utf-8") as f:
            for line in f:
                k, _, c = line.rstrip("\n").partition("\t")
                contexts[k] = c

    def load(patterns):
        lists = {}
        for pattern in patterns:
            for path in sorted(glob.glob(pattern)):
                with open(path, encoding="utf-8", errors="replace") as f:
                    for line in f:
                        parts = line.rstrip("\n").split("\t")
                        if len(parts) < 8 or parts[1] not in meant_texts:
                            continue
                        k, whole = int(parts[2]), parts[3] == "1"
                        if not whole and k >= top:
                            continue
                        shown = unicodedata.normalize("NFKC", parts[6])
                        errs = 0 if parts[4] == "1" else min(char_errors(shown, m) for m in meant_texts[parts[1]])
                        lists.setdefault(parts[1], []).append((-1 if whole else k, parts[7], errs, parts[4] == "1"))
        return {k: v for k, v in lists.items() if len(v) > 1 and v[0][0] == 0}

    data = load(args.lists)
    apart = load(args.keep_apart) if args.keep_apart else {}
    for k in apart:
        data.pop(k, None)
    train_ids = sorted(data)
    print(f"mwer: {len(train_ids):,} train lists, {len(apart):,} apart lists", flush=True)

    prior = torch.nn.Parameter(init_prior.to(dev))
    scale = torch.nn.Parameter(torch.tensor(init_scale, device=dev))
    opt = torch.optim.AdamW(
        [{"params": model.parameters(), "lr": args.lr}, {"params": [prior, scale], "lr": 1e-3}],
        weight_decay=0.0,
    )
    amp = {"fp16": torch.float16, "bf16": torch.bfloat16, "none": None}[args.amp] if dev.type == "cuda" else None

    def score_batch(lists, batch_ids):
        seqs, starts, priors, ramps = [], [], [], []
        for k in batch_ids:
            ctx = contexts.get(k, "")
            c = sp.encode(ctx)[-ctx_limit:] + [SEP]
            rows = lists[k]
            ramp = min(1.0, (len(rows[0][1]) + len(ctx)) / args.ramp_chars) if args.ramp_chars > 0 else 1.0
            for rank, text, _, _ in rows:
                t = sp.encode(text)
                seqs.append(c + t[: max_pieces - 1] + [EOS])
                starts.append(len(c))
                priors.append(rank)
                ramps.append(ramp)
        x = pad(seqs, dev)
        lengths = torch.as_tensor([len(s) for s in seqs], device=dev)
        with torch.autocast("cuda", dtype=amp, enabled=amp is not None):
            rows_idx, exact_logp, picked, log_z = model.token_stats(x, torch.as_tensor(starts, device=dev), lengths)
        n_seqs = len(seqs)
        lp = torch.zeros(n_seqs, device=dev).index_add_(0, rows_idx, picked if args.score_with_sn else exact_logp)
        sn_pen = (log_z**2).mean()
        ranks = torch.as_tensor(priors, device=dev)
        p = torch.where(ranks >= 0, prior[ranks.clamp(min=0)], prior[-1] - args.whole_penalty)
        return torch.as_tensor(ramps, device=dev) * scale * lp + p, sn_pen

    def loss_and_counts(lists, batch_ids):
        s, sn_pen = score_batch(lists, batch_ids)
        loss = args.sn_alpha * sn_pen
        at = 0
        counts = [0, 0, 0, 0, 0, 0]
        for k in batch_ids:
            rows = lists[k]
            row = s[at : at + len(rows)]
            at += len(rows)
            errors = torch.tensor([float(r[2]) for r in rows], device=dev)
            p = torch.softmax(row / args.temperature, 0)
            loss = loss + (p * (errors - errors.mean())).sum() / len(batch_ids)
            meant = next((i for i, r in enumerate(rows) if r[3]), -1)
            if meant >= 0 and args.ce > 0:
                loss = loss - (args.ce * torch.log_softmax(row, 0)[meant]) / len(batch_ids)
            best = int(row.argmax())
            chosen = best if float((row[best] - row[0]).detach().item()) > args.margin else 0
            counts[0] += 1
            counts[1] += int(rows[0][3])
            counts[2] += int(rows[chosen][3])
            counts[3] += len(rows[0][1])
            counts[4] += rows[0][2]
            counts[5] += rows[chosen][2]
        return loss, counts, float(sn_pen.item())

    def check():
        if not apart:
            return "no apart lists", 0, 1e9
        model.eval()
        total = [0] * 6
        sn_sum, batches = 0.0, 0
        ids = sorted(apart)
        with torch.no_grad():
            for b in range(0, len(ids), 16):
                limiter.begin()
                _, c, snp = loss_and_counts(apart, ids[b : b + 16])
                limiter.end()
                total = [x + y for x, y in zip(total, c)]
                sn_sum += snp
                batches += 1
        model.train()
        n = max(1, total[0])
        msg = (
            f"apart {total[0]}: first={100 * total[1] / n:.1f}% chosen={100 * total[2] / n:.1f}% "
            f"errs={total[4]}->{total[5]} rmse_logZ={math.sqrt(sn_sum / max(1, batches)):.3f}"
        )
        return msg, total[2], total[5]

    msg, _, best_errs = check()
    print(f"before: {msg}", flush=True)
    began = time.time()
    step = 0
    for epoch in range(args.epochs):
        random.Random(args.seed + epoch).shuffle(train_ids)
        for b in range(0, len(train_ids), args.batch):
            limiter.begin()
            loss, _, _ = loss_and_counts(data, train_ids[b : b + args.batch])
            if not torch.isfinite(loss):
                raise RuntimeError(f"non-finite mwer loss at step {step}: {loss.item()}")
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            limiter.end()
            step += 1
            if step % args.check_every == 0:
                msg, _, errs = check()
                print(f"epoch {epoch} step {step}: {msg} scale={scale.item():.3f} ({time.time() - began:.0f}s)", flush=True)
                if errs < best_errs:
                    best_errs = errs
                    torch.save(
                        {"model": model.state_dict(), "cfg": cfg, "prior": prior.detach().cpu(), "scale": float(scale.item())},
                        out / "best.pt",
                    )
            if args.max_steps and step >= args.max_steps:
                break
        if args.max_steps and step >= args.max_steps:
            break

    msg, _, _ = check()
    print(f"done: {msg}", flush=True)
    torch.save(
        {"model": model.state_dict(), "cfg": cfg, "prior": prior.detach().cpu(), "scale": float(scale.item())},
        out / "finetuned.pt",
    )
    print(f"-> {out / 'finetuned.pt'}")


def refit_prior(args) -> None:
    import sentencepiece as spm
    import torch

    src_dir = Path(args.model_dir)
    dev = select_device(args.memory_fraction, force_cpu=args.cpu)
    sp = spm.SentencePieceProcessor(model_file=str(src_dir / "pieces.model"))
    saved = torch.load(src_dir / args.checkpoint, map_location="cpu")
    cfg = dict(saved["cfg"])
    model = build_model(cfg).to(dev)
    model.load_state_dict(saved["model"])
    model.eval()
    old_prior = saved["prior"].double() if "prior" in saved else torch.zeros(args.top, dtype=torch.double)
    old_scale = torch.tensor(float(saved.get("scale", 0.05)), dtype=torch.double)
    top = len(old_prior)
    ctx_limit = int(cfg["context_pieces"])
    max_pieces = int(cfg["max_pieces"])

    contexts = {}
    if args.contexts:
        with open(args.contexts, encoding="utf-8") as f:
            for line in f:
                k, _, c = line.rstrip("\n").partition("\t")
                contexts[k] = c

    lists: dict[str, tuple[list[str], list[int]]] = {}
    for pattern in args.lists:
        for path in sorted(glob.glob(pattern)):
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    if len(parts) < 5 or int(parts[2]) >= top:
                        continue
                    texts, meant = lists.setdefault(parts[1], ([], [-1]))
                    if parts[3] == "1" and meant[0] < 0:
                        meant[0] = len(texts)
                    texts.append(parts[4])
    lists_clean = {k: (t, m[0]) for k, (t, m) in lists.items() if m[0] >= 0 and len(t) > 1}
    ids = sorted(lists_clean)
    random.Random(0).shuffle(ids)
    apart = set(ids[: max(1, len(ids) // 10)])
    amp = {"fp16": torch.float16, "bf16": torch.bfloat16, "none": None}[args.amp] if dev.type == "cuda" else None

    lps, ranks, owners, meant = [], [], [], []
    began = time.time()
    with torch.no_grad():
        for b in range(0, len(ids), 16):
            seqs, starts = [], []
            for k in ids[b : b + 16]:
                texts, m = lists_clean[k]
                c = sp.encode(contexts.get(k, ""))[-ctx_limit:] + [SEP]
                meant.append(m)
                for r, t in enumerate(sp.encode(texts)):
                    seqs.append(c + t[: max_pieces - 1] + [EOS])
                    starts.append(len(c))
                    ranks.append(r)
                    owners.append(len(meant) - 1)
            x = pad(seqs, dev)
            lengths = torch.as_tensor([len(s) for s in seqs], device=dev)
            with torch.autocast("cuda", dtype=amp, enabled=amp is not None):
                rows_idx, exact_logp, picked, _ = model.token_stats(x, torch.as_tensor(starts, device=dev), lengths)
            seq_lp = torch.zeros(len(seqs), device=dev).index_add_(
                0, rows_idx, picked if args.score_with_sn else exact_logp
            )
            lps.append(seq_lp.float().cpu())

    lp = torch.cat(lps).double()
    ranks_t, owners_t = torch.as_tensor(ranks), torch.as_tensor(owners)
    meant_t = torch.as_tensor(meant)
    held = torch.as_tensor([k in apart for k in ids])
    print(f"refit: {len(ids):,} lists ({int(held.sum()):,} apart), {len(lp):,} seqs ({time.time() - began:.0f}s)")

    def loss_and_right(p, sc, which):
        s = sc * lp + p[ranks_t]
        largest = torch.full((len(meant_t),), -1e30, dtype=s.dtype).scatter_reduce(0, owners_t, s, "amax")
        sums = torch.zeros(len(meant_t), dtype=s.dtype).index_add_(0, owners_t, (s - largest[owners_t]).exp())
        logsum = largest + sums.log()
        firsts = torch.zeros(len(meant_t), dtype=torch.long).scatter_reduce(
            0, owners_t, torch.arange(len(s)), "amin", include_self=False
        )
        picked_lp = s[firsts + meant_t] - logsum
        best = torch.full((len(meant_t),), -1e30, dtype=s.dtype).scatter_reduce(0, owners_t, s, "amax")
        right = s[firsts + meant_t] >= best
        return -picked_lp[which].mean(), 100.0 * right[which].double().mean().item()

    prior = old_prior.clone().requires_grad_(True)
    scale = old_scale.clone().requires_grad_(not args.keep_scale)
    opt = torch.optim.LBFGS([prior] if args.keep_scale else [prior, scale], max_iter=200, line_search_fn="strong_wolfe")

    def closure():
        opt.zero_grad()
        loss, _ = loss_and_right(prior, scale, ~held)
        loss.backward()
        return loss

    opt.step(closure)
    with torch.no_grad():
        new_prior = prior - prior[0] + old_prior[0]
        for name, p, c in (("before", old_prior, old_scale), ("after", new_prior, scale)):
            loss, right = loss_and_right(p, c, held)
            print(
                f"{name}: loss={loss.item():.4f} meant={right:.1f}% scale={c.item():.4f} "
                f"prior={' '.join(f'{v:.3f}' for v in p.tolist())}"
            )
    saved["prior"] = new_prior.float()
    saved["scale"] = float(scale.item())
    out_path = Path(args.write)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    torch.save(saved, out_path)
    print(f"-> {out_path}")


def main() -> int:
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="step", required=True)

    p = sub.add_parser("prepare")
    p.add_argument("--out", required=True)
    p.add_argument("--lm-tsv", action="append", required=True)
    p.add_argument("--pieces", help="existing pieces.model to reuse")
    p.add_argument("--exclude-dir", action="append", default=[])
    p.add_argument("--exclude-sha1", action="append", default=[])
    p.add_argument("--vocab", type=int, default=24000)
    p.add_argument("--piece-sample", type=int, default=2000000)
    p.add_argument("--context-pieces", type=int, default=96)
    p.add_argument("--max-pieces", type=int, default=128)
    p.add_argument("--max-sentences", type=int, default=0)
    p.add_argument("--seed", type=int, default=0)

    t = sub.add_parser("pretrain")
    t.add_argument("--data", required=True)
    t.add_argument("--out", required=True)
    t.add_argument("--arch", choices=["transformer", "lstm2"], default="transformer")
    t.add_argument("--embed", type=int, default=384)
    t.add_argument("--hidden", type=int, default=768)
    t.add_argument("--layers", type=int, default=6)
    t.add_argument("--heads", type=int, default=6)
    t.add_argument("--kv-heads", type=int, default=2)
    t.add_argument("--ffn-dim", type=int, default=1024)
    t.add_argument("--epochs", type=int, default=1)
    t.add_argument("--batch", type=int, default=128)
    t.add_argument("--eval-batch", type=int, default=128)
    t.add_argument("--keep-apart", type=int, default=10000)
    t.add_argument("--lr", type=float, default=1e-3)
    t.add_argument("--weight-decay", type=float, default=0.01)
    t.add_argument("--sn-alpha", type=float, default=0.05)
    t.add_argument("--amp", choices=["fp16", "bf16", "none"], default="bf16")
    t.add_argument("--log-every", type=int, default=2000)
    t.add_argument("--print-every", type=int, default=200)
    t.add_argument("--max-steps", type=int, default=0)
    t.add_argument("--init")
    t.add_argument("--seed", type=int, default=0)
    t.add_argument("--memory-fraction", type=float, default=0.80)
    t.add_argument("--duty-cycle", type=float, default=0.75)
    t.add_argument("--cpu", action="store_true")

    d = sub.add_parser("distill")
    d.add_argument("--model-dir", required=True)
    d.add_argument("--checkpoint", default="pretrained.pt")
    d.add_argument("--lists", action="append", required=True)
    d.add_argument("--teacher", action="append", required=True)
    d.add_argument("--contexts")
    d.add_argument("--write", required=True)
    d.add_argument("--top", type=int, default=10)
    d.add_argument("--temperature", type=float, default=2.0)
    d.add_argument("--alpha", type=float, default=0.5)
    d.add_argument("--sn-alpha", type=float, default=0.05)
    d.add_argument("--score-with-sn", action="store_true")
    d.add_argument("--epochs", type=int, default=2)
    d.add_argument("--batch", type=int, default=16)
    d.add_argument("--lr", type=float, default=1e-4)
    d.add_argument("--check-every", type=int, default=500)
    d.add_argument("--apart-max", type=int, default=0)
    d.add_argument("--max-lists", type=int, default=0)
    d.add_argument("--max-steps", type=int, default=0)
    d.add_argument("--amp", choices=["fp16", "bf16", "none"], default="bf16")
    d.add_argument("--seed", type=int, default=0)
    d.add_argument("--memory-fraction", type=float, default=0.80)
    d.add_argument("--duty-cycle", type=float, default=0.75)
    d.add_argument("--cpu", action="store_true")

    w = sub.add_parser("mwer")
    w.add_argument("--model-dir", required=True)
    w.add_argument("--checkpoint", default="finetuned.pt")
    w.add_argument("--top", type=int, default=12)
    w.add_argument("--lists", action="append", required=True)
    w.add_argument("--keep-apart", action="append", default=[])
    w.add_argument("--meant", required=True)
    w.add_argument("--contexts")
    w.add_argument("--write", required=True)
    w.add_argument("--temperature", type=float, default=1.0)
    w.add_argument("--ce", type=float, default=0.1)
    w.add_argument("--sn-alpha", type=float, default=0.05)
    w.add_argument("--score-with-sn", action="store_true")
    w.add_argument("--ramp-chars", type=float, default=10.0)
    w.add_argument("--margin", type=float, default=0.5)
    w.add_argument("--whole-penalty", type=float, default=0.0)
    w.add_argument("--epochs", type=int, default=2)
    w.add_argument("--batch", type=int, default=16)
    w.add_argument("--lr", type=float, default=1e-4)
    w.add_argument("--check-every", type=int, default=1000)
    w.add_argument("--max-steps", type=int, default=0)
    w.add_argument("--amp", choices=["fp16", "bf16", "none"], default="bf16")
    w.add_argument("--seed", type=int, default=0)
    w.add_argument("--memory-fraction", type=float, default=0.80)
    w.add_argument("--duty-cycle", type=float, default=0.75)
    w.add_argument("--cpu", action="store_true")

    q = sub.add_parser("refit-prior")
    q.add_argument("--model-dir", required=True)
    q.add_argument("--checkpoint", default="finetuned.pt")
    q.add_argument("--top", type=int, default=12)
    q.add_argument("--lists", action="append", required=True)
    q.add_argument("--contexts")
    q.add_argument("--write", required=True)
    q.add_argument("--keep-scale", action="store_true")
    q.add_argument("--score-with-sn", action="store_true")
    q.add_argument("--amp", choices=["fp16", "bf16", "none"], default="bf16")
    q.add_argument("--memory-fraction", type=float, default=0.80)
    q.add_argument("--cpu", action="store_true")

    args = parser.parse_args()
    {"prepare": prepare, "pretrain": pretrain, "distill": distill, "mwer": mwer, "refit-prior": refit_prior}[
        args.step
    ](args)
    return 0


if __name__ == "__main__":
    code = main()
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(code)
