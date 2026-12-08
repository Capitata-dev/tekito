"""Fits Mix's attribution weights (src/Attribution/AttributionWeights.h).

Usage: python fit-attribution-weights.py <dir>

<dir> holds, for each set, `<set>_keys.tsv` (source, id, keys typed in
Space-separated chunks, expected text...) and `<set>.ev.tsv`, the evidence
`tekito_ja_eval --chunks <set>_keys.tsv --chunk-evidence <set>.ev.tsv` wrote.

Each chunk of letters is English when its letters are a word in Latin letters
of the expected text (in order; a slipped word close enough), Japanese
otherwise. A logistic model over the chunk's evidence and the chunks before it
(as the answers have them) gives the weights; the script prints how often the
current judge and the model (5-fold, each chunk after the model's own earlier
choices) get the language right, then the weights as C++.
"""
import difflib
import glob
import os
import re
import sys

import numpy as np

# The evidence columns tekito_ja_eval writes after source, id, index, chunk, word.
COLUMNS = ["letters", "readable", "rare", "score", "name", "own", "acronym", "in_japanese", "odds", "cost_per_kana",
           "japanese_word", "katakana", "own_katakana", "english_then_japanese", "splits", "slip_japanese", "spelled",
           "run_together", "kana", "said", "either", "particle", "starts_particle", "spelled_score"]

# The features, in AttributionWeights' order; keep in step with ChunkJudge::EnglishLogit.
FEATURES = ["bias", "readable", "rareLetters", "englishScore", "commonWord", "knownWord", "name", "ownForm", "acronym",
            "writtenInJapanese", "inJapaneseText", "letterOdds", "noJapanese", "japaneseCost", "japaneseCostShort",
            "japaneseWord", "katakana", "ownKatakana", "englishThenJapanese", "slipMakesJapanese", "spelledAsWord",
            "runTogether", "shortKeys", "longKeys", "particle", "englishBefore", "englishRun", "japaneseInSentence",
            "sentenceStart", "grammarBefore", "englishBeforeScore", "japaneseInSentenceWritten",
            "spelledScore", "englishBeforeSpelled",
            # The chunks after it, for the whole sentence only.
            "nextParticle", "nextWo", "nextJapanese", "japaneseAfter", "particleThenJapanese",
            "particleBeforeParticle"]
AHEAD = 6  # the last features look ahead


def load(directory):
    sentences = []
    for path in sorted(glob.glob(os.path.join(directory, "*.ev.tsv"))):
        name = os.path.basename(path)[:-len(".ev.tsv")]
        expected = {}
        with open(os.path.join(directory, name + "_keys.tsv"), encoding="utf-8") as f:
            for line in f:
                p = line.rstrip("\n").split("\t")
                if len(p) > 3:
                    expected[(p[0], p[1])] = p[3]
        rows = {}
        with open(path, encoding="utf-8") as f:
            for line in f:
                p = line.rstrip("\n").split("\t")
                if len(p) < 5 + len(COLUMNS):
                    continue
                c = dict(zip(COLUMNS, p[5:]))
                for k in COLUMNS:
                    if k in ("kana",):
                        continue
                    c[k] = None if c[k] == "NA" else float(c[k])
                c.update(set=name, index=int(p[2]), chunk=p[3], word=p[4], expected=expected.get((p[0], p[1]), ""))
                rows.setdefault((p[0], p[1]), []).append(c)
        sentences += rows.values()
    return sentences


def words(text):
    return [re.sub(r"[^a-z0-9]", "", w.lower()) for w in re.findall(r"[A-Za-z][A-Za-z0-9'\-]*", text)]


def label(sentences):
    kept = []
    for chunks in sentences:
        latin = words(chunks[0]["expected"])
        at = 0
        labels = []
        for c in chunks:
            w = re.sub(r"[^a-z0-9]", "", c["word"].lower())
            english = 0
            if any(ch.isalpha() for ch in w):
                for j in range(at, len(latin)):
                    t = latin[j]
                    if (w == t or (len(w) >= 4 and difflib.SequenceMatcher(None, w, t).ratio() >= 0.75)
                            or (len(w) >= 8 and "".join(latin[j:j + 6]).startswith(w))):
                        english, at = 1, j + 1
                        break
            labels.append(english)
        if sum(labels) != len(latin) and not any(c["run_together"] >= 2 for c in chunks):
            continue  # the answer's words and the chunks do not line up
        for c, y in zip(chunks, labels):
            c["y"] = y
        kept.append(chunks)
    return kept


def japanese_looking(c):
    """Japanese past doubt from its own evidence: romaji, four kana or more, no English word (the
    letters up to the first mark)."""
    return bool(c["readable"]) and len(c["kana"]) >= 4 and c["score"] < 2.5


def features(chunks, i, english, ahead):
    """`english`: the languages of the chunks before i (1: English); `ahead`: look at the chunks after."""
    c = chunks[i]
    run = 0
    for j in range(i - 1, -1, -1):
        if not english[j]:
            break
        run += 1
    japanese_in = any(not english[j] for j in range(i))
    grammar = any(chunks[j]["score"] >= 5.9 for j in range(i - run, i))
    before = i > 0 and english[i - 1]
    written = c["in_japanese"] is not None
    cost = c["cost_per_kana"]
    short = len(c["kana"]) <= 2
    after = chunks[i + 1:] if ahead else []
    return [1.0, c["readable"], c["rare"], c["score"], c["score"] >= 4.0, c["score"] >= 2.5, c["name"], c["own"],
            c["acronym"], written, c["in_japanese"] or 0.0, max(-15.0, min(15.0, c["odds"])) / 5.0, cost is None,
            0.0 if short else (cost or 0.0) / 1000.0, (cost or 0.0) / 1000.0 if short else 0.0,
            c["japanese_word"], c["katakana"], c["own_katakana"],
            c["english_then_japanese"], c["slip_japanese"], c["spelled"], c["run_together"] >= 2,
            len(c["word"]) <= 2, len(c["word"]) >= 12, c["particle"], before, run >= 2, japanese_in, i == 0, grammar,
            before * c["score"] / 4.0, japanese_in * (c["in_japanese"] or 0.0),
            c["spelled_score"], before * c["spelled_score"] / 4.0,
            bool(after) and after[0]["starts_particle"] and not after[0]["word"].startswith("wo"),
            bool(after) and after[0]["starts_particle"] and after[0]["word"].startswith("wo"),
            bool(after) and japanese_looking(after[0]), any(japanese_looking(a) for a in after),
            c["particle"] and any(japanese_looking(a) for a in after),
            c["particle"] and len(after) > 1 and after[1]["starts_particle"]]


def fit(x, y, l2=1e-2, rounds=50):
    w = np.zeros(x.shape[1])
    for _ in range(rounds):
        p = 1.0 / (1.0 + np.exp(-x @ w))
        gradient = x.T @ (p - y) + l2 * w
        hessian = (x.T * (p * (1 - p))) @ x + l2 * np.eye(len(w))
        w -= np.linalg.solve(hessian, gradient)
    return w


def matrix(sentences, ahead):
    x, y, said, group = [], [], [], []
    for r, chunks in enumerate(sentences):
        answer = [c["y"] for c in chunks]
        for i, c in enumerate(chunks):
            if c["letters"]:
                x.append([float(v) for v in features(chunks, i, answer, ahead)])
                y.append(c["y"])
                said.append(c["said"])
                group.append(r % 5)
    return np.array(x), np.array(y), np.array(said), np.array(group)


def wrong_by_folds(sentences, x, y, group, ahead):
    """Each chunk decided left to right after the model's own choices, 5-fold."""
    wrong = 0
    for k in range(5):
        w = fit(x[group != k], y[group != k])
        for r, chunks in enumerate(sentences):
            if r % 5 != k:
                continue
            english = []
            for i, c in enumerate(chunks):
                if not c["letters"]:
                    english.append(english[-1] if english else 0)
                    continue
                english.append(int(np.array(features(chunks, i, english, ahead), dtype=float) @ w > 0))
                wrong += english[-1] != c["y"]
    return wrong


def main():
    sentences = label(load(sys.argv[1]))
    print(f"sentences {len(sentences)}")
    for ahead, name in ((False, "kSpaceWeights"), (True, "kSentenceWeights")):
        x, y, said, group = matrix(sentences, ahead)
        if not ahead:
            x = x[:, :-AHEAD]
            print(f"chunks of letters {len(y)}, English {int(y.sum())}; current judge: {int((said != y).sum())} wrong")
        w = fit(x, y)
        if not ahead:
            w = np.concatenate([w, np.zeros(AHEAD)])
            xs = np.concatenate([x, np.zeros((len(x), AHEAD))], axis=1)
        else:
            xs = x
        print(f"{name}: 5-fold {wrong_by_folds(sentences, xs, y, group, ahead)} wrong")
        print(f"inline constexpr AttributionWeights {name}{{")
        for feature, value in zip(FEATURES, w):
            print(f"    .{feature} = {value:.3f},")
        print("};")


if __name__ == "__main__":
    main()
