"""Fits JapaneseComposer::SentenceWeights from TEKITO_EVAL_FEATURES dumps.

Usage:
    python scripts/ja/fit-sentence-weights.py <feat_files...> [--eval <eval_feat_files...>]

Each TSV row written by `TEKITO_EVAL_FEATURES=<path>` has columns:
    source, id, k, meant, chosen,
    model, prior, whole, rank, cost, sig0, sig1, sig2, sig3, sig4, changed, keepsTopic, length,
    text

A listwise conditional logit (multi-positive log-sum-exp softmax over each
sentence's candidate list) with L2 regularization fits the 11 SentenceWeights
plus `margin` (represented as the indicator `k == 0`). Out-of-fold cross-
validation across input shards reports exact top-1 accuracy before and after
refitting, plus optional evaluation on separate feature dumps (never trained on).
"""
import argparse
import os
import sys

import numpy as np


# Columns in SentenceFeature order (after source, id, k, meant, chosen).
IDX_MODEL = 0
IDX_PRIOR = 1
IDX_WHOLE = 2
IDX_RANK = 3
IDX_COST = 4
IDX_SIG0 = 5
IDX_CHANGED = 10
IDX_KEEPS_TOPIC = 11
IDX_LENGTH = 12

WEIGHT_NAMES = [
    "model", "prior", "whole", "cost",
    "sig0", "sig1", "sig2", "sig3", "sig4",
    "changed", "keepsTopic", "margin",
]

# Current v1 defaults in src/Japanese/Composition/JapaneseComposer.h
DEFAULT_WEIGHTS = np.array([
    1.018, 0.163, -0.753, -0.333,
    -0.006, 0.034, 0.197, 0.0, 0.033,
    -0.294, -0.306, 0.500,
], dtype=np.float64)


def load_groups(path, max_top=None, max_wholes=None):
    """Load candidate groups from a TEKITO_EVAL_FEATURES TSV file."""
    groups = []
    cur_key = None
    cur_x = []
    cur_y = []
    cur_chosen = -1
    cur_texts = []
    cur_ranks = []
    cur_whole_count = 0

    def flush():
        if cur_x:
            groups.append((np.array(cur_x, dtype=np.float64),
                           np.array(cur_y, dtype=np.float64),
                           cur_chosen, cur_texts, np.array(cur_ranks, dtype=np.int32)))

    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\r\n").split("\t")
            if len(parts) < 5 + 13:
                continue
            key = (parts[0], parts[1])
            k = int(parts[2])
            if key != cur_key or k == 0:
                flush()
                cur_key = key
                cur_x, cur_y, cur_chosen, cur_texts, cur_ranks = [], [], -1, [], []
                cur_whole_count = 0
            meant = int(parts[3])
            chosen = int(parts[4])
            feats = [float(v) for v in parts[5:5 + 13]]
            is_whole = feats[IDX_WHOLE] > 0.5
            rank = int(round(feats[IDX_RANK]))
            if is_whole:
                if max_wholes is not None and cur_whole_count >= max_wholes:
                    continue
                cur_whole_count += 1
            else:
                if max_top is not None and rank >= max_top:
                    continue
            row = [
                feats[IDX_MODEL],
                feats[IDX_PRIOR],
                feats[IDX_WHOLE],
                max(0.0, min(10.0, feats[IDX_COST])),
                feats[IDX_SIG0 + 0],
                feats[IDX_SIG0 + 1],
                feats[IDX_SIG0 + 2],
                feats[IDX_SIG0 + 3],
                feats[IDX_SIG0 + 4],
                feats[IDX_CHANGED],
                feats[IDX_KEEPS_TOPIC],
                1.0 if len(cur_x) == 0 else 0.0,
            ]
            cur_x.append(row)
            cur_y.append(meant)
            if chosen:
                cur_chosen = len(cur_x) - 1
            cur_texts.append(parts[5 + 13] if len(parts) > 5 + 13 else "")
            cur_ranks.append(-1 if is_whole else rank)
    flush()
    return groups


def score_groups(groups, w):
    """Return (top1_hits, oracle_hits, total_groups) using exact C++ tie-breaking."""
    hits = 0
    oracle = 0
    for x, y, _, _, _ in groups:
        if y.sum() > 0:
            oracle += 1
        scores = x @ w
        # C++ breaks ties in favor of earlier candidates (strict >),
        # and compares k > 0 against first + margin (already baked into x[0, -1] == 1).
        best = 0
        best_s = scores[0]
        for k in range(1, len(scores)):
            if scores[k] > best_s:
                best_s = scores[k]
                best = k
        if y[best] > 0.5:
            hits += 1
    return hits, oracle, len(groups)


def pack_groups(groups):
    """Pack active groups (with at least one positive and one negative) into flat numpy arrays."""
    xs, ys, gids = [], [], []
    gid = 0
    for x, y, _, _, _ in groups:
        pos = y > 0.5
        if not np.any(pos) or np.all(pos):
            continue
        xs.append(x)
        ys.append(pos)
        gids.append(np.full(len(x), gid, dtype=np.int32))
        gid += 1
    if not xs:
        return np.zeros((0, 12)), np.zeros((0,), dtype=bool), np.zeros((0,), dtype=np.int32), 0
    return np.vstack(xs), np.concatenate(ys), np.concatenate(gids), gid


def loss_and_grad_packed(packed, w, l2=1.0, active_mask=None, objective="nll", beta=2.0):
    """Vectorized multi-positive listwise NLL or smooth expected 0-1 error + L2."""
    X, pos, gids, G = packed
    loss = 0.5 * l2 * float(np.dot(w, w))
    grad = l2 * w
    if G == 0:
        return loss, grad
    if objective == "acc":
        s = beta * (X @ w)
        m_all = np.full(G, -1e30, dtype=np.float64)
        np.maximum.at(m_all, gids, s)
        ex_all = np.exp(s - m_all[gids])
        z_all = np.zeros(G, dtype=np.float64)
        np.add.at(z_all, gids, ex_all)
        p_all = ex_all / z_all[gids]
        P_pos = np.zeros(G, dtype=np.float64)
        np.add.at(P_pos, gids, np.where(pos, p_all, 0.0))
        loss += float(np.sum(1.0 - P_pos))
        # d(1 - P_pos)/ds_j = -p_j * (I[pos_j] - P_pos[g])
        ds = -p_all * (pos.astype(np.float64) - P_pos[gids])
        grad += beta * (X.T @ ds)
        if active_mask is not None:
            grad = grad * active_mask
        return loss, grad

    s = X @ w
    # All-candidate log-sum-exp per group
    m_all = np.full(G, -1e30, dtype=np.float64)
    np.maximum.at(m_all, gids, s)
    ex_all = np.exp(s - m_all[gids])
    z_all = np.zeros(G, dtype=np.float64)
    np.add.at(z_all, gids, ex_all)
    p_all = ex_all / z_all[gids]

    # Positive-only log-sum-exp per group
    s_pos = np.where(pos, s, -1e30)
    m_pos = np.full(G, -1e30, dtype=np.float64)
    np.maximum.at(m_pos, gids, s_pos)
    ex_pos = np.where(pos, np.exp(np.where(pos, s - m_pos[gids], -100.0)), 0.0)
    z_pos = np.zeros(G, dtype=np.float64)
    np.add.at(z_pos, gids, ex_pos)
    p_pos = ex_pos / z_pos[gids]

    loss += float(np.sum((m_all + np.log(z_all)) - (m_pos + np.log(z_pos))))
    grad += X.T @ (p_all - p_pos)
    if active_mask is not None:
        grad = grad * active_mask
    return loss, grad


def fit_weights(groups, l2=1.0, init=None, max_iter=300, active_mask=None, objective="nll", beta=2.0):
    """Fit weights with BFGS + Armijo backtracking (vectorized numpy)."""
    packed = pack_groups(groups)
    w = DEFAULT_WEIGHTS.copy() if init is None else init.copy()
    if active_mask is not None:
        w = w * active_mask
    n = len(w)
    h_inv = np.eye(n)
    f, g = loss_and_grad_packed(packed, w, l2=l2, active_mask=active_mask, objective=objective, beta=beta)
    for _ in range(max_iter):
        gnorm = float(np.linalg.norm(g))
        if gnorm < 1e-6:
            break
        d = -(h_inv @ g)
        if active_mask is not None:
            d = d * active_mask
        dg = float(np.dot(d, g))
        if dg >= 0:
            h_inv = np.eye(n)
            d = -g
            dg = float(np.dot(d, g))
        step = 1.0
        for _ in range(30):
            w_new = w + step * d
            f_new, g_new = loss_and_grad_packed(packed, w_new, l2=l2, active_mask=active_mask, objective=objective, beta=beta)
            if f_new <= f + 1e-4 * step * dg:
                break
            step *= 0.5
        s = w_new - w
        y = g_new - g
        sy = float(np.dot(s, y))
        if sy > 1e-12:
            rho = 1.0 / sy
            i_mat = np.eye(n)
            v = i_mat - rho * np.outer(s, y)
            h_inv = v @ h_inv @ v.T + rho * np.outer(s, s)
        w, f, g = w_new, f_new, g_new
        if float(np.linalg.norm(s)) < 1e-9:
            break
    return w


def tune_margin(groups, w):
    """Fast vectorized grid-search of margin (w[-1]) on training groups."""
    w0 = w.copy()
    w0[-1] = 0.0
    # For each group, record (first_score, first_hit, best_other_score, best_other_hit)
    n = len(groups)
    diff = np.full(n, -1e30, dtype=np.float64)
    first_hit = np.zeros(n, dtype=np.int32)
    other_hit = np.zeros(n, dtype=np.int32)
    for idx, (x, y, _, _, _) in enumerate(groups):
        s = x @ w0
        first_hit[idx] = 1 if y[0] > 0.5 else 0
        if len(s) > 1:
            best_k = 1 + int(np.argmax(s[1:]))
            diff[idx] = s[best_k] - s[0]
            other_hit[idx] = 1 if y[best_k] > 0.5 else 0
    best_m = w[-1]
    best_hits = -1
    for m in np.linspace(-0.5, 1.5, 201):
        take_other = diff > m
        hits = int(np.sum(np.where(take_other, other_hit, first_hit)))
        if hits > best_hits:
            best_hits = hits
            best_m = float(m)
    out = w.copy()
    out[-1] = best_m
    return out


def format_cpp(w):
    return (
        "    struct SentenceWeights {\n"
        "        bool on{true};\n"
        f"        float model{{{w[0]:.3f}f}}, prior{{{w[1]:.3f}f}}, whole{{{w[2]:.3f}f}}, cost{{{w[3]:.3f}f}};\n"
        f"        std::array<float, 5> signals{{{w[4]:.3f}f, {w[5]:.3f}f, {w[6]:.3f}f, {w[7]:.3f}f, {w[8]:.3f}f}};\n"
        f"        float changed{{{w[9]:.3f}f}}, keepsTopic{{{w[10]:.3f}f}};\n"
        f"        float margin{{{w[11]:.3f}f}};\n"
        "    };"
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("train", nargs="+", help="Training shard *.feat.tsv files (used for leave-one-shard-out CV + final fit)")
    ap.add_argument("--eval", nargs="*", default=[], help="Optional held-out/dev *.feat.tsv files (report only)")
    ap.add_argument("--l2", type=float, default=10.0, help="L2 regularization strength (default 10.0)")
    ap.add_argument("--sweep-l2", action="store_true", help="Sweep L2 values on CV")
    ap.add_argument("--tune-margin", action="store_true", help="Also grid-search margin on train fold")
    ap.add_argument("--normalize-model", action="store_true", help="Normalize weights so model ~= 1.0 (cosmetic)")
    ap.add_argument("--max-top", type=int, default=None, help="Keep only ranked candidates with rank < max_top")
    ap.add_argument("--max-wholes", type=int, default=None, help="Keep only first max_wholes whole candidates")
    ap.add_argument("--zero-whole-cost", action="store_true", help="Zero out cost feature for whole sentences (ablation)")
    ap.add_argument("--grid", action="store_true", help="Compare (top, wholes) x whole_cost grid via CV")
    ap.add_argument("--fit-rank-prior", action="store_true", help="Also report per-rank empirical hit distribution")
    ap.add_argument("--objective", choices=["nll", "acc"], default="nll", help="Loss objective: listwise NLL or smooth expected top-1")
    ap.add_argument("--beta", type=float, default=2.0, help="Inverse temperature for smooth expected top-1 objective")
    args = ap.parse_args()

    if args.fit_rank_prior:
        shards = [(os.path.basename(p), load_groups(p, args.max_top, args.max_wholes)) for p in args.train]
        all_tr = [g for _, gs in shards for g in gs]
        max_r = max((int(np.max(ranks)) for _, _, _, _, ranks in all_tr if len(ranks)), default=0)
        counts = np.zeros(max_r + 1, dtype=np.int64)
        whole_hits = 0
        for _, y, _, _, ranks in all_tr:
            for yi, ri in zip(y, ranks):
                if yi > 0.5:
                    if ri < 0:
                        whole_hits += 1
                    else:
                        counts[ri] += 1
        print(f"Meant hits by rank (0..{max_r}): " + " ".join(f"{r}:{counts[r]}" for r in range(len(counts))))
        print(f"Meant hits in wholes: {whole_hits}")
        return

    if args.grid:
        for t, w_lim in [(10, 10), (20, 10), (20, 20), (30, 10), (30, 20)]:
            raw_shards = [(os.path.basename(p), load_groups(p, t, w_lim)) for p in args.train]
            raw_eval = [(os.path.basename(p), load_groups(p, t, w_lim)) for p in args.eval]
            for zero_wc in (True, False):
                def tx(gs):
                    if not zero_wc:
                        return gs
                    out = []
                    for x, y, ch, txts, ranks in gs:
                        x2 = x.copy()
                        x2[x2[:, 2] > 0.5, 3] = 0.0
                        out.append((x2, y, ch, txts, ranks))
                    return out
                sh = [(n, tx(gs)) for n, gs in raw_shards]
                all_tr = [g for _, gs in sh for g in gs]
                b_h, b_o, b_n = score_groups(all_tr, DEFAULT_WEIGHTS)
                cv_h = 0
                for i, (_, val_gs) in enumerate(sh):
                    tr_gs = [g for j, (_, gs) in enumerate(sh) if j != i for g in gs]
                    wf = fit_weights(tr_gs, l2=args.l2)
                    if args.tune_margin:
                        wf = tune_margin(tr_gs, wf)
                    h, _, _ = score_groups(val_gs, wf)
                    cv_h += h
                w_full = fit_weights(all_tr, l2=args.l2)
                if args.tune_margin:
                    w_full = tune_margin(all_tr, w_full)
                ev_str = "  ".join(
                    f"{n.split('.')[0]}={100*score_groups(tx(gs), w_full)[0]/len(gs):.1f}%"
                    for n, gs in raw_eval
                )
                wc_tag = "wc=OFF" if zero_wc else "wc=ON "
                print(f"t={t:2d} w={w_lim:2d} {wc_tag} | oracle={100*b_o/b_n:5.2f}%  v1={100*b_h/b_n:5.2f}%  CV={100*cv_h/b_n:5.2f}% ({cv_h-b_h:+4d}) | {ev_str}")
        return

    def maybe_zero(gs):
        if not args.zero_whole_cost:
            return gs
        out = []
        for x, y, ch, txts, ranks in gs:
            x2 = x.copy()
            x2[x2[:, 2] > 0.5, 3] = 0.0
            out.append((x2, y, ch, txts, ranks))
        return out

    shards = [(os.path.basename(p), maybe_zero(load_groups(p, args.max_top, args.max_wholes))) for p in args.train]
    all_train = [g for _, gs in shards for g in gs]
    eval_sets = [(os.path.basename(p), maybe_zero(load_groups(p, args.max_top, args.max_wholes))) for p in args.eval]

    base_h, base_o, base_n = score_groups(all_train, DEFAULT_WEIGHTS)
    print(f"Train total: {base_n} sentences, oracle={base_o}/{base_n} ({100*base_o/base_n:.2f}%)")
    print(f"Default v1 weights on train: {base_h}/{base_n} ({100*base_h/base_n:.2f}%)")

    # Also check model-only (no SentenceWeights except model+prior)
    model_only = np.zeros(12)
    model_only[0] = 1.0
    model_only[1] = 1.0
    mo_h, _, _ = score_groups(all_train, model_only)
    print(f"Model+prior only on train:   {mo_h}/{base_n} ({100*mo_h/base_n:.2f}%)")

    l2_grid = [0.1, 1.0, 3.0, 10.0, 30.0, 100.0, 300.0] if args.sweep_l2 else [args.l2]
    best_l2 = args.l2
    best_cv = -1
    for l2 in l2_grid:
        cv_hits = 0
        cv_n = 0
        for i, (name, val_gs) in enumerate(shards):
            tr_gs = [g for j, (_, gs) in enumerate(shards) if j != i for g in gs]
            w = fit_weights(tr_gs, l2=l2, objective=args.objective, beta=args.beta)
            if args.tune_margin:
                w = tune_margin(tr_gs, w)
            h, _, n = score_groups(val_gs, w)
            cv_hits += h
            cv_n += n
        print(f"CV (l2={l2:6.1f}): {cv_hits}/{cv_n} ({100*cv_hits/cv_n:.2f}%)  delta={cv_hits - base_h:+d}")
        if cv_hits > best_cv:
            best_cv = cv_hits
            best_l2 = l2

    w_full = fit_weights(all_train, l2=best_l2, objective=args.objective, beta=args.beta)
    if args.tune_margin:
        w_full = tune_margin(all_train, w_full)
    if args.normalize_model and w_full[0] > 0:
        w_full = w_full / w_full[0]

    tr_h, _, _ = score_groups(all_train, w_full)
    print(f"\nFitted (l2={best_l2}) on train: {tr_h}/{base_n} ({100*tr_h/base_n:.2f}%)  delta={tr_h - base_h:+d}")
    print("Weights:")
    for name, v0, v1 in zip(WEIGHT_NAMES, DEFAULT_WEIGHTS, w_full):
        print(f"  {name:12s}: {v0:8.3f} -> {v1:8.3f}")
    print("\nC++ snippet:")
    print(format_cpp(w_full))

    if eval_sets:
        print("\nEval sets (never trained on):")
        for name, gs in eval_sets:
            h0, o, n = score_groups(gs, DEFAULT_WEIGHTS)
            h1, _, _ = score_groups(gs, w_full)
            print(f"  {name:24s}: oracle={100*o/n:5.2f}%  v1={h0:3d}/{n} ({100*h0/n:5.2f}%)  fitted={h1:3d}/{n} ({100*h1/n:5.2f}%)  delta={h1-h0:+d}")


if __name__ == "__main__":
    main()
