#include "Japanese/Slips/KeyConverter.h"

#include "Japanese/Romaji/RomajiReader.h"
#include "Japanese/Dictionary/JapaneseDictionary.h"
#include "Japanese/Text/KanaText.h"
#include "Foundation/KeyboardGeometry.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_set>

namespace tekito::japanese {
namespace {

// Costs in the connection matrix's units (slips: see Costs).
constexpr std::int64_t kUnknownKanaCost = 10000;
constexpr std::int64_t kUnknownKeyCost = 20000;
constexpr std::int64_t kSpellingCorrectionPenalty = 5000;
// Fewer keys than this are left as typed.
constexpr std::size_t kShortestKeys = 3;
// Slips are looked for this many keys into a word, and a corrected word is
// at most this long; longer words are rare enough to leave as typed.
constexpr std::size_t kTypoWindow = 12;
// Of the words a corrected reading can be, the cheapest this many.
constexpr std::size_t kCorrectedForms = 2;
// Corrected words allowed per this many keys (at least one): more slips than
// that is not Japanese mistyped but something else (English, a name), left
// as typed.
constexpr std::size_t kKeysPerSlip = 12;
constexpr std::int64_t kInfinity = std::numeric_limits<std::int64_t>::max() / 4;
constexpr std::size_t kNoKey = static_cast<std::size_t>(-1);

enum class NodeKind : std::uint8_t { Japanese, UnknownKana, UnknownKey };

struct Node {
    std::uint32_t begin{0};
    std::uint32_t end{0};
    std::uint32_t textOff{0};
    std::uint16_t textLen{0};
    std::uint16_t left{0};
    std::uint16_t right{0};
    NodeKind kind{NodeKind::Japanese};
    // A Japanese word read through a slip in the keys, and what the slip
    // costs.
    bool corrected{false};
    std::int64_t cost{0};
    std::int64_t slip{0};
};

// One slip in a run of keys, undone: helpers mapping positions in the
// run as meant back to the run as typed.
struct Slip {
    KeySlipKind kind;
    std::size_t at;

    [[nodiscard]] static bool IsDroppedKind(KeySlipKind kind) noexcept {
        switch (kind) {
            case KeySlipKind::DroppedVowel:
            case KeySlipKind::DroppedN:
            case KeySlipKind::DroppedNn:
            case KeySlipKind::DroppedConsonant:
            case KeySlipKind::DroppedDouble:
            case KeySlipKind::DroppedLong: return true;
            default: return false;
        }
    }
    [[nodiscard]] static bool IsExtraKind(KeySlipKind kind) noexcept {
        return kind == KeySlipKind::Repeated || kind == KeySlipKind::ExtraNear || kind == KeySlipKind::ExtraOther;
    }
    // Keys as typed consumed by the first `meant` keys as meant.
    [[nodiscard]] std::size_t Typed(std::size_t meant) const noexcept {
        if (IsDroppedKind(kind)) return meant <= at ? meant : meant - 1;
        if (IsExtraKind(kind)) return meant <= at ? meant : meant + 1;
        return meant;
    }
    // Whether a word over the first `meant` keys needs the slip undone.
    [[nodiscard]] bool Covered(std::size_t meant) const noexcept {
        return kind == KeySlipKind::Swapped ? meant > at + 1 : meant > at;
    }
};

// Flat open-addressed dedup set for (begin, end, record) keys using generation
// stamps: zero per-node heap allocations and zero table clears between calls.
struct FlatRecordSet {
    std::vector<std::uint64_t> keys;
    std::vector<std::uint32_t> slotGen;
    std::size_t mask{0};
    std::size_t count{0};
    std::uint32_t gen{0};

    void Init(std::size_t expected) {
        std::size_t cap = 512;
        while (cap < expected * 2) cap <<= 1;
        count = 0;
        if (keys.size() < cap || gen >= 0xFFFFFFF0u) {
            keys.resize(cap);
            slotGen.assign(cap, 0);
            mask = cap - 1;
            gen = 1;
        } else {
            ++gen;
        }
    }
    static std::size_t Hash(std::uint64_t k) noexcept {
        k ^= k >> 33;
        k *= 0xff51afd7ed558ccdULL;
        k ^= k >> 33;
        k *= 0xc4ceb9fe1a85ec53ULL;
        return static_cast<std::size_t>(k ^ (k >> 33));
    }
    void Grow() {
        std::vector<std::uint64_t> oldKeys = std::move(keys);
        std::vector<std::uint32_t> oldGen = std::move(slotGen);
        const std::size_t cap = oldKeys.size() * 2;
        keys.resize(cap);
        slotGen.assign(cap, 0);
        mask = cap - 1;
        const std::uint32_t g = gen;
        for (std::size_t i = 0; i < oldKeys.size(); ++i) {
            if (oldGen[i] != g) continue;
            const std::uint64_t k = oldKeys[i];
            std::size_t slot = Hash(k) & mask;
            while (slotGen[slot] == g) slot = (slot + 1) & mask;
            keys[slot] = k;
            slotGen[slot] = g;
        }
    }
    bool Insert(std::uint64_t k) {
        if ((count + 1) * 2 >= keys.size()) Grow();
        const std::uint32_t g = gen;
        std::size_t slot = Hash(k) & mask;
        while (true) {
            if (slotGen[slot] != g) {
                keys[slot] = k;
                slotGen[slot] = g;
                ++count;
                return true;
            }
            if (keys[slot] == k) return false;
            slot = (slot + 1) & mask;
        }
    }
};

struct BestRight {
    std::uint16_t right;
    std::int64_t cost;
    int node;
};

struct KeyConvScratch {
    std::vector<Node> nodes;
    std::wstring textArena;
    std::vector<std::vector<int>> beginningAt;
    std::vector<std::vector<int>> endingAt;
    std::vector<std::size_t> cleanBeginCount;
    std::vector<std::size_t> cleanEndCount;
    FlatRecordSet correctionRecords;
    std::vector<std::int64_t> best[2];
    std::vector<int> previous[2];
    std::vector<int> paths[2];
    std::vector<BestRight> bestRight[2];
    std::vector<std::uint32_t> rightGen;
    std::vector<std::uint32_t> leftGen;
    std::vector<std::uint32_t> rightSlot;
    std::vector<std::int64_t> leftBestCost;
    std::vector<int> leftBestPrev;
    std::vector<std::uint16_t> uniqueLefts;
    std::vector<std::int64_t> cleanFwd;
    std::vector<std::int64_t> cleanBack;
    std::vector<std::uint16_t> prefixUnkKey;
    std::vector<std::uint16_t> prefixUnkKana;
    std::wstring readKana;
    ReadingCodes readCodes;
    std::vector<std::size_t> readKeyAfter;
    std::vector<std::size_t> bounds;
    std::vector<ReadingCodes> unitCodes;
    std::vector<KeySlipEdit> edits;
    std::wstring slipKeys, prefixKana, tailKana, fullKana;
    ReadingCodes prefixCodes, tailCodes, fullCodes;
    std::vector<std::size_t> prefixKeyAfter, tailKeyAfter, fullKeyAfter, unitOffset;
    std::vector<JapaneseDictionary::PrefixCursor> earlierCursors;
    std::uint32_t gen{0};
};

}  // namespace

std::optional<KeyConversion> KeyConverter::Convert(std::wstring_view keys, std::uint16_t context,
                                                   std::span<const std::wstring> contextWords,
                                                   const JapaneseUserDictionary* user, bool phrases) const {
    const std::size_t n = keys.size();
    if (n < kShortestKeys || costs_.perNat <= 0) return std::nullopt;
    // A slip in a word starting at key `at`: dearer early, cheaper late.
    // DroppedConsonant rewrites a clean vowel-initial syllable (e.g. あくもん
    // -> がくもん) with no unreadable leftover letter, so keep its full
    // earlyPercent cost mid-sentence instead of discounting down to 3.85 nats.
    const auto SlipCost = [&](std::size_t at, KeySlipKind kind) {
        const std::int64_t percent =
            kind == KeySlipKind::DroppedConsonant
                ? costs_.earlyPercent
                : costs_.earlyPercent +
                      (costs_.latePercent - costs_.earlyPercent) * static_cast<std::int64_t>(at) /
                          static_cast<std::int64_t>(n);
        return static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * costs_.slips.Cost(kind)) * percent / 100;
    };
    const std::uint16_t unknown = dictionary_.UnknownId();
    // The first key typed twice, in keys long enough to be a phrase.
    const bool doubledFirst = n >= costs_.doubledFirstKeys && keys[0] == keys[1] &&
                              std::wstring_view(L"aiueon").find(keys[0]) == std::wstring_view::npos;

    thread_local KeyConvScratch sc;
    auto& nodes = sc.nodes;
    nodes.clear();
    if (nodes.capacity() < n * 64 + 64) nodes.reserve(n * 64 + 64);
    auto& textArena = sc.textArena;
    textArena.clear();
    if (textArena.capacity() < n * 192 + 128) textArena.reserve(n * 192 + 128);
    auto& beginningAt = sc.beginningAt;
    auto& endingAt = sc.endingAt;
    if (beginningAt.size() < n + 1) beginningAt.resize(n + 1);
    if (endingAt.size() < n + 1) endingAt.resize(n + 1);
    for (std::size_t i = 0; i <= n; ++i) {
        beginningAt[i].clear();
        endingAt[i].clear();
    }
    const auto add = [&](std::uint32_t begin, std::uint32_t end, std::uint16_t left, std::uint16_t right,
                         std::int64_t cost, NodeKind kind, std::wstring_view text, bool corrected = false,
                         std::int64_t slip = 0) {
        const std::uint32_t off = static_cast<std::uint32_t>(textArena.size());
        textArena.append(text);
        const int index = static_cast<int>(nodes.size());
        beginningAt[begin].push_back(index);
        endingAt[end].push_back(index);
        nodes.push_back({begin, end, off, static_cast<std::uint16_t>(text.size()), left, right, kind, corrected, cost, slip});
    };
    const auto nodeText = [&](const Node& nd) noexcept -> std::wstring_view {
        return std::wstring_view(textArena).substr(nd.textOff, nd.textLen);
    };

    // Japanese words from key `i`: those `kana` starts with, where a word
    // ends on a whole romaji unit (keyAfter[k] is the key after the first k
    // kana, kNoKey inside a unit). Corrected words must be at least
    // `shortest` kana long (to take in the slip); each is added once, in its
    // likeliest forms only.
    // With one code for each character, a key's record names its kana: the
    // record, not the kana, says which word it is (a set of numbers, not of
    // strings, for the thousands of words a long input tries).
    const bool byRecord = dictionary_.OneCodeEachCharacter();
    auto& correctionRecords = sc.correctionRecords;
    const bool useFlatRecord = byRecord && n < 4096;
    if (useFlatRecord) correctionRecords.Init(n * 32 + 256);
    std::set<std::tuple<std::size_t, std::size_t, std::wstring>> corrections;
    bool useSingleSlipBound = false;
    std::int64_t singleSlipLimit = kInfinity;
    auto& cleanFwd = sc.cleanFwd;
    auto& cleanBack = sc.cleanBack;
    auto& prefixUnkKey = sc.prefixUnkKey;
    auto& prefixUnkKana = sc.prefixUnkKana;
    const auto emitMatch = [&](std::size_t i, std::wstring_view kana, const std::size_t* keyAfter, bool corrected,
                               std::size_t shortest, std::int64_t slipCost, std::size_t length, std::uint32_t record,
                               KeySlipKind slipKind, bool firstTwice, auto&& visitWords) {
        const std::size_t end = keyAfter[length];
        if (end == kNoKey || length < shortest) return;
        std::int64_t effSlipCost = slipCost;
        if (corrected && !firstTwice && !prefixUnkKey.empty()) {
            const bool coversUnkKey = prefixUnkKey[end] > prefixUnkKey[i];
            const bool coversUnkKana = prefixUnkKana[end] > prefixUnkKana[i];
            if (!coversUnkKey) {
                if (prefixUnkKey[n] > 0) {
                    double nats = costs_.slips.Cost(slipKind);
                    if (slipKind == KeySlipKind::Swapped && nats < 6.0) nats = 6.0;
                    effSlipCost = static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * nats) *
                                  costs_.earlyPercent / 100;
                    if (!coversUnkKana) {
                        // The sentence has an unreadable typo elsewhere; do not
                        // piggyback a second edit onto an unrelated clean word span.
                        effSlipCost += static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * 2.0);
                    }
                } else if (slipKind == KeySlipKind::Swapped && costs_.slips.Cost(slipKind) < 5.5) {
                    const std::int64_t percent =
                        costs_.earlyPercent +
                        (costs_.latePercent - costs_.earlyPercent) * static_cast<std::int64_t>(i) /
                            static_cast<std::int64_t>(n);
                    effSlipCost = static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * 5.5) * percent / 100;
                }
            }
        }
        const std::int64_t spanFloor = useSingleSlipBound && corrected ? (cleanFwd[i] + cleanBack[end]) : 0;
        if (useSingleSlipBound && corrected && spanFloor + effSlipCost > singleSlipLimit) return;
        if (corrected) {
            if (useFlatRecord) {
                const std::uint64_t key = (static_cast<std::uint64_t>(record) << 24) |
                                          (static_cast<std::uint64_t>(i) << 12) | static_cast<std::uint64_t>(end);
                if (!correctionRecords.Insert(key)) return;
            } else if (!corrections.insert({i, end, std::wstring(kana.substr(0, length))}).second) {
                return;
            }
        }
        std::size_t forms = 0;
        const std::wstring_view piece = kana.substr(0, length);
        visitWords([&](const DictionaryWord& word) {
            const std::int64_t wCost =
                word.cost + (word.spellingCorrection ? kSpellingCorrectionPenalty : 0) + effSlipCost;
            if (!useSingleSlipBound || !corrected || spanFloor + wCost <= singleSlipLimit) {
                add(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(end), word.left, word.right,
                    wCost, NodeKind::Japanese, piece, corrected, effSlipCost);
            }
            return !corrected || ++forms < kCorrectedForms;
        });
    };
    const auto addWords = [&](std::size_t i, std::wstring_view kana, ReadingCodesView codes,
                              const std::size_t* keyAfter, bool corrected, std::size_t shortest,
                              std::int64_t slipCost = 0, KeySlipKind slipKind = KeySlipKind::NearKey,
                              bool firstTwice = false) {
        if (corrected) {
            // Search the core dictionary for typo-corrected words so high-fanout
            // slip probes skip massive added proper-noun/title packs while Pass 1
            // clean lookup still recognizes every added pack word.
            dictionary_.ForEachCommonPrefixBase(codes, shortest,
                                                [&](std::size_t length, std::uint32_t record, auto&& visitWords) {
                emitMatch(i, kana, keyAfter, true, shortest, slipCost, length, record, slipKind, firstTwice,
                          visitWords);
            });
        } else {
            dictionary_.ForEachCommonPrefix(codes, shortest,
                                            [&](std::size_t length, std::uint32_t record, auto&& visitWords) {
                emitMatch(i, kana, keyAfter, false, shortest, slipCost, length, record, slipKind, firstTwice,
                          visitWords);
            });
        }
    };
    const auto addWordsFrom = [&](std::size_t i, const JapaneseDictionary::PrefixCursor& cursor, std::wstring_view kana,
                                  ReadingCodesView codes, const std::size_t* keyAfter, std::size_t shortest,
                                  std::int64_t slipCost, KeySlipKind slipKind) {
        dictionary_.ForEachCommonPrefixBaseFrom(cursor, codes, shortest,
                                                [&](std::size_t length, std::uint32_t record, auto&& visitWords) {
            emitMatch(i, kana, keyAfter, true, shortest, slipCost, length, record, slipKind, false, visitWords);
        });
    };
    // The keys from `i` read as romaji, up to the first unit the table
    // cannot read.
    auto& readKana = sc.readKana;
    auto& readCodes = sc.readCodes;
    auto& readKeyAfter = sc.readKeyAfter;
    const auto readWords = [&](std::size_t i) {
        readKana.clear();
        readKeyAfter.clear();
        readKeyAfter.push_back(i);
        std::size_t position = i;
        ReadRomajiReadable(table_, keys.substr(i), [&](std::size_t keyCount, std::wstring_view tokKana) {
            position += keyCount;
            readKana += tokKana;
            for (std::size_t c = 1; c < tokKana.size(); ++c) readKeyAfter.push_back(kNoKey);
            readKeyAfter.push_back(position);
        });
        if (readKana.empty()) return;
        dictionary_.EncodeInto(readKana, readCodes);
        addWords(i, readKana, readCodes, readKeyAfter.data(), false, 1);
        std::size_t first = 1;
        while (first < readKeyAfter.size() && readKeyAfter[first] == kNoKey) ++first;
        add(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(readKeyAfter[first]), unknown, unknown,
            kUnknownKanaCost, NodeKind::UnknownKana, std::wstring_view(readKana).substr(0, first));
    };

    for (std::size_t i = 0; i < n; ++i) {
        readWords(i);
        // A key the table does not read, as it is.
        add(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i + 1), unknown, unknown, kUnknownKeyCost,
            NodeKind::UnknownKey, keys.substr(i, 1));
    }

    // Record the clean-node boundaries in beginningAt/endingAt before any
    // corrected nodes are appended, so Pass 2's layer 0 -> layer 1 transitions
    // only scan clean predecessors and corrected successors.
    auto& cleanBeginCount = sc.cleanBeginCount;
    auto& cleanEndCount = sc.cleanEndCount;
    cleanBeginCount.resize(n + 1);
    cleanEndCount.resize(n + 1);
    for (std::size_t i = 0; i <= n; ++i) {
        cleanBeginCount[i] = beginningAt[i].size();
        cleanEndCount[i] = endingAt[i].size();
    }

    // The likeliest path, and the likeliest with no slip and with one or
    // more: each node's best cost on paths that have (1) or have not (0)
    // undone a slip up to it. Collapse endingAt[i] by (layer, rightId) and
    // cache best incoming cost per (layer, leftId) using generation-stamped
    // tables (exact Viterbi equivalence in O(uniqueRight * uniqueLeft)).
    auto& best = sc.best;
    auto& previous = sc.previous;
    auto& paths = sc.paths;
    paths[0].clear();
    paths[1].clear();
    auto& bestRight = sc.bestRight;
    const std::uint32_t matrixDim = matrix_.Size();
    const std::size_t matrixSize = std::max<std::size_t>(matrixDim, static_cast<std::size_t>(unknown) + 1);
    const std::int64_t maxConnCost = matrix_.MaxInBoundsCost();
    const int connScale = matrix_.Scale();
    auto& rightGen = sc.rightGen;
    auto& leftGen = sc.leftGen;
    auto& rightSlot = sc.rightSlot;
    auto& leftBestCost = sc.leftBestCost;
    auto& leftBestPrev = sc.leftBestPrev;
    auto& uniqueLefts = sc.uniqueLefts;
    if (rightGen.size() < matrixSize || sc.gen >= 0xFFFF0000u) {
        rightGen.assign(matrixSize, 0);
        leftGen.assign(matrixSize, 0);
        rightSlot.resize(matrixSize);
        leftBestCost.resize(matrixSize);
        leftBestPrev.resize(matrixSize);
        sc.gen = 0;
    }
    if (uniqueLefts.capacity() < 128) uniqueLefts.reserve(128);
    std::int64_t pathCost[2] = {kInfinity, kInfinity};
    auto& gen = sc.gen;
    // Pass 1 (`correctedPass == false`): solves layer 0 (clean nodes only).
    // Pass 2 (`correctedPass == true`): reuses exact layer-0 costs/path from
    // Pass 1 and solves only layer 1 (paths containing >= 1 corrected node).
    const auto bestPath = [&](bool correctedPass) {
        if (!correctedPass) {
            best[0].assign(nodes.size(), kInfinity);
            previous[0].assign(nodes.size(), -1);
            for (std::size_t i = 0; i < n; ++i) {
                if (i == 0) {
                    for (const int k : beginningAt[0]) {
                        const Node& node = nodes[k];
                        best[0][k] = node.cost + matrix_.Cost(context, node.left);
                    }
                    continue;
                }
                auto& br = bestRight[0];
                br.clear();
                ++gen;
                for (const int p : endingAt[i]) {
                    const std::int64_t bp = best[0][p];
                    if (bp >= kInfinity) continue;
                    const std::uint16_t r = nodes[p].right;
                    if (r < matrixSize) {
                        if (rightGen[r] == gen) {
                            auto& entry = br[rightSlot[r]];
                            if (bp < entry.cost) {
                                entry.cost = bp;
                                entry.node = p;
                            }
                        } else {
                            rightGen[r] = gen;
                            rightSlot[r] = static_cast<std::uint32_t>(br.size());
                            br.push_back({r, bp, p});
                        }
                    } else {
                        bool found = false;
                        for (auto& entry : br) {
                            if (entry.right == r) {
                                if (bp < entry.cost) {
                                    entry.cost = bp;
                                    entry.node = p;
                                }
                                found = true;
                                break;
                            }
                        }
                        if (!found) br.push_back({r, bp, p});
                    }
                }
                if (br.empty()) continue;
                ++gen;
                for (const int k : beginningAt[i]) {
                    const Node& node = nodes[k];
                    const std::uint16_t left = node.left;
                    std::int64_t inBest = kInfinity;
                    int inPrev = -1;
                    if (left < matrixSize && leftGen[left] == gen) {
                        inBest = leftBestCost[left];
                        inPrev = leftBestPrev[left];
                    } else {
                        for (const auto& entry : br) {
                            const std::int64_t c = entry.cost + matrix_.Cost(entry.right, left);
                            if (c < inBest) {
                                inBest = c;
                                inPrev = entry.node * 2;
                            }
                        }
                        if (left < matrixSize) {
                            leftGen[left] = gen;
                            leftBestCost[left] = inBest;
                            leftBestPrev[left] = inPrev;
                        }
                    }
                    const std::int64_t cost = inBest + node.cost;
                    if (cost < best[0][k]) {
                        best[0][k] = cost;
                        previous[0][k] = inPrev;
                    }
                }
            }
            pathCost[0] = kInfinity;
            int last = -1;
            for (const int p : endingAt[n]) {
                if (best[0][p] >= kInfinity) continue;
                const std::int64_t cost = best[0][p] + matrix_.Cost(nodes[p].right, 0);
                if (cost < pathCost[0]) {
                    pathCost[0] = cost;
                    last = p;
                }
            }
            paths[0].clear();
            for (int k = last; k >= 0;) {
                paths[0].push_back(k);
                const int back = previous[0][k];
                k = back < 0 ? -1 : back / 2;
            }
            std::reverse(paths[0].begin(), paths[0].end());
            return paths[0];
        }

        // Layer-1 pass: extend best[0] with infinity for newly added corrected nodes,
        // and solve only layer 1 (from=0 -> corrected nodes, from=1 -> all nodes,
        // or clean nodes only when maxSlips == 1).
        best[0].resize(nodes.size(), kInfinity);
        best[1].assign(nodes.size(), kInfinity);
        previous[1].assign(nodes.size(), -1);
        for (std::size_t i = 0; i < n; ++i) {
            if (i == 0) {
                const auto& b0 = beginningAt[0];
                for (std::size_t bi = cleanBeginCount[0]; bi < b0.size(); ++bi) {
                    const int k = b0[bi];
                    const Node& node = nodes[k];
                    best[1][k] = node.cost + matrix_.Cost(context, node.left);
                }
                continue;
            }
            for (int from = 0; from < 2; ++from) {
                const auto& ends = endingAt[i];
                const auto& begins = beginningAt[i];
                const std::size_t endLimit = from == 0 ? cleanEndCount[i] : ends.size();
                const std::size_t beginStart = from == 0 ? cleanBeginCount[i] : 0;
                const std::size_t beginLimit = begins.size();
                if (endLimit == 0 || beginStart >= beginLimit) continue;
                auto& br = bestRight[from];
                br.clear();
                ++gen;
                std::int64_t minInBounds = kInfinity;
                for (std::size_t ei = 0; ei < endLimit; ++ei) {
                    const int p = ends[ei];
                    const std::int64_t bp = best[from][p];
                    if (bp >= kInfinity) continue;
                    const std::uint16_t r = nodes[p].right;
                    if (r < matrixDim && bp < minInBounds) minInBounds = bp;
                    if (r < matrixSize) {
                        if (rightGen[r] == gen) {
                            auto& entry = br[rightSlot[r]];
                            if (bp < entry.cost) {
                                entry.cost = bp;
                                entry.node = p;
                            }
                        } else {
                            rightGen[r] = gen;
                            rightSlot[r] = static_cast<std::uint32_t>(br.size());
                            br.push_back({r, bp, p});
                        }
                    } else {
                        bool found = false;
                        for (auto& entry : br) {
                            if (entry.right == r) {
                                if (bp < entry.cost) {
                                    entry.cost = bp;
                                    entry.node = p;
                                }
                                found = true;
                                break;
                            }
                        }
                        if (!found) br.push_back({r, bp, p});
                    }
                }
                if (br.empty()) continue;
                // Exact dominance prune: every in-bounds connection cost is in
                // [0, maxConnCost], so any predecessor with cost > minInBounds +
                // maxConnCost can never win for any in-bounds left id.
                const bool hasOutOfBoundsRight =
                    std::any_of(br.begin(), br.end(), [&](const BestRight& e) { return e.right >= matrixDim; });
                if (minInBounds < kInfinity && !hasOutOfBoundsRight) {
                    const std::int64_t cutoff = minInBounds + maxConnCost;
                    std::size_t write = 0;
                    for (std::size_t ri = 0; ri < br.size(); ++ri) {
                        if (br[ri].cost <= cutoff) br[write++] = br[ri];
                    }
                    br.resize(write);
                }
                // Collect unique in-bounds left ids and scan connection.bin
                // row-by-row (outer = previousRight, inner = uniqueLefts) so
                // every row stays hot in L1 cache instead of striding columns.
                ++gen;
                uniqueLefts.clear();
                bool anyOutOfBoundsLeft = false;
                for (std::size_t bi = beginStart; bi < beginLimit; ++bi) {
                    const std::uint16_t left = nodes[begins[bi]].left;
                    if (left < matrixDim) {
                        if (leftGen[left] != gen) {
                            leftGen[left] = gen;
                            leftBestCost[left] = kInfinity;
                            leftBestPrev[left] = -1;
                            uniqueLefts.push_back(left);
                        }
                    } else {
                        anyOutOfBoundsLeft = true;
                    }
                }
                if (!uniqueLefts.empty()) {
                    for (const auto& entry : br) {
                        const int prev = entry.node * 2 + from;
                        if (const std::uint8_t* row = matrix_.CostRow(entry.right)) {
                            const std::int64_t base = entry.cost;
                            for (const std::uint16_t left : uniqueLefts) {
                                const std::int64_t c = base + static_cast<std::int64_t>(row[left]) * connScale;
                                if (c < leftBestCost[left]) {
                                    leftBestCost[left] = c;
                                    leftBestPrev[left] = prev;
                                }
                            }
                        } else {
                            const std::int64_t c = entry.cost + ConnectionMatrix::kUnknownCost;
                            for (const std::uint16_t left : uniqueLefts) {
                                if (c < leftBestCost[left]) {
                                    leftBestCost[left] = c;
                                    leftBestPrev[left] = prev;
                                }
                            }
                        }
                    }
                }
                std::int64_t oobBest = kInfinity;
                int oobPrev = -1;
                if (anyOutOfBoundsLeft) {
                    for (const auto& entry : br) {
                        const std::int64_t c = entry.cost + ConnectionMatrix::kUnknownCost;
                        if (c < oobBest) {
                            oobBest = c;
                            oobPrev = entry.node * 2 + from;
                        }
                    }
                }
                for (std::size_t bi = beginStart; bi < beginLimit; ++bi) {
                    const int k = begins[bi];
                    const Node& node = nodes[k];
                    const std::uint16_t left = node.left;
                    const std::int64_t inBest = left < matrixDim ? leftBestCost[left] : oobBest;
                    const int inPrev = left < matrixDim ? leftBestPrev[left] : oobPrev;
                    const std::int64_t cost = inBest + node.cost;
                    if (cost < best[1][k]) {
                        best[1][k] = cost;
                        previous[1][k] = inPrev;
                    }
                }
            }
        }
        pathCost[1] = kInfinity;
        int last = -1;
        for (const int p : endingAt[n]) {
            if (best[1][p] >= kInfinity) continue;
            const std::int64_t cost = best[1][p] + matrix_.Cost(nodes[p].right, 0);
            if (cost < pathCost[1]) {
                pathCost[1] = cost;
                last = p;
            }
        }
        paths[1].clear();
        for (int k = last, layer = 1; k >= 0;) {
            paths[1].push_back(k);
            const int back = previous[layer][k];
            k = back < 0 ? -1 : back / 2;
            layer = back < 0 ? 0 : back % 2;
        }
        std::reverse(paths[1].begin(), paths[1].end());
        return pathCost[1] < pathCost[0] ? paths[1] : paths[0];
    };
    std::vector<int> path = bestPath(false);
    prefixUnkKey.assign(n + 1, 0);
    prefixUnkKana.assign(n + 1, 0);
    for (const int k : paths[0]) {
        if (nodes[k].kind == NodeKind::UnknownKey) {
            for (std::size_t p = nodes[k].begin; p < nodes[k].end && p < n; ++p) prefixUnkKey[p + 1] = 1;
        } else if (nodes[k].kind == NodeKind::UnknownKana) {
            for (std::size_t p = nodes[k].begin; p < nodes[k].end && p < n; ++p) prefixUnkKana[p + 1] = 1;
        }
    }
    for (std::size_t p = 1; p <= n; ++p) {
        prefixUnkKey[p] += prefixUnkKey[p - 1];
        prefixUnkKana[p] += prefixUnkKana[p - 1];
    }

    std::size_t maxSlips = std::max<std::size_t>(1, n / kKeysPerSlip);
    if (!path.empty()) {
        const std::size_t unknownKeys0 = static_cast<std::size_t>(
            std::count_if(paths[0].begin(), paths[0].end(), [&](int k) { return nodes[k].kind == NodeKind::UnknownKey; }));
        const bool hasUnkKana0 =
            std::any_of(paths[0].begin(), paths[0].end(), [&](int k) { return nodes[k].kind == NodeKind::UnknownKana; });
        bool hasMultiRepeat = false;
        if (n >= 11 && n < 24) {
            std::size_t repeatPairs = 0;
            for (std::size_t i = 0; i + 1 < n; ++i) {
                if (keys[i] >= L'a' && keys[i] <= L'z' && keys[i] == keys[i + 1]) {
                    if (i + 2 < n && keys[i + 2] == keys[i]) {
                        hasMultiRepeat = true;
                        break;
                    }
                    if (std::wstring_view(L"bdfghjmrvwyz").find(keys[i]) != std::wstring_view::npos) {
                        hasMultiRepeat = true;
                        break;
                    }
                    if (std::wstring_view(L"aiueo").find(keys[i]) != std::wstring_view::npos) ++repeatPairs;
                }
            }
            if (repeatPairs >= 2) hasMultiRepeat = true;
        }
        if (unknownKeys0 >= 1 && unknownKeys0 <= 2 && n >= 10 && n < 24) {
            maxSlips = 2;
        } else if (unknownKeys0 == 0 && n >= 11 && n < 24 && (hasUnkKana0 || hasMultiRepeat)) {
            maxSlips = 2;
        }
    }

    // Words one slip away from the keys, the slip within the word. A slip
    // only changes the romaji from the unit before it (that unit may be an
    // n the next key decides), so the units before that are read once, from
    // the start.
    if (!path.empty()) {
        // When at most 1 slip is allowed (`maxSlips == 1`), any corrected node
        // over [b, e) must connect from clean prefix [0..b] and to clean suffix
        // [e..n]. Compute exact minimum clean forward/backward costs so hopeless
        // corrected nodes (exceeding clean pathCost[0] + generous LM allowance)
        // never enter the Layer-1 lattice.
        if (maxSlips == 1 && pathCost[0] < kInfinity) {
            cleanFwd.assign(n + 1, kInfinity);
            cleanBack.assign(n + 1, kInfinity);
            cleanFwd[0] = 0;
            for (std::size_t i = 1; i <= n; ++i) {
                std::int64_t m = kInfinity;
                for (const int p : endingAt[i]) {
                    if (best[0][p] < m) m = best[0][p];
                }
                cleanFwd[i] = m;
            }
            cleanBack[n] = 0;
            for (std::size_t i = n; i-- > 0;) {
                std::int64_t m = kInfinity;
                for (const int k : beginningAt[i]) {
                    const Node& nd = nodes[k];
                    const std::int64_t tail = cleanBack[nd.end];
                    if (tail < kInfinity && nd.cost + tail < m) m = nd.cost + tail;
                }
                cleanBack[i] = m;
            }
            // Generous margin (12,000 ~= 13.8 nats) preserves every candidate
            // that `contextDecides` LM re-scoring could ever overturn.
            useSingleSlipBound = true;
            singleSlipLimit = pathCost[0] + (costs_.contextDecides ? 12000 : 0);
        }
        const auto units = ReadRomaji(table_, keys);
        auto& bounds = sc.bounds;
        bounds.clear();
        bounds.push_back(0);
        auto& unitCodes = sc.unitCodes;
        unitCodes.clear();
        if (unitCodes.capacity() < units.size()) unitCodes.reserve(units.size());
        for (const auto& unit : units) {
            bounds.push_back(bounds.back() + unit.keys);
            unitCodes.push_back(dictionary_.Encode(unit.kana));
        }

        auto& edits = sc.edits;
        auto& slipKeys = sc.slipKeys;
        auto& prefixKana = sc.prefixKana;
        auto& tailKana = sc.tailKana;
        auto& fullKana = sc.fullKana;
        auto& prefixCodes = sc.prefixCodes;
        auto& tailCodes = sc.tailCodes;
        auto& fullCodes = sc.fullCodes;
        auto& prefixKeyAfter = sc.prefixKeyAfter;
        auto& tailKeyAfter = sc.tailKeyAfter;
        auto& fullKeyAfter = sc.fullKeyAfter;
        auto& unitOffset = sc.unitOffset;
        auto& earlierCursors = sc.earlierCursors;
        const std::size_t before = nodes.size();
        for (std::size_t g = 0; g <= n && !units.empty(); ++g) {
            // The unit the slip is in, and the one before it.
            std::size_t unit = static_cast<std::size_t>(std::upper_bound(bounds.begin(), bounds.end(), g) -
                                                        bounds.begin()) - 1;
            unit = std::min(unit, units.size() - 1);
            const std::size_t from = unit > 0 ? unit - 1 : 0;
            const std::size_t fromKey = bounds[from];
            const std::size_t toKey = std::min(n, g + kTypoWindow);
            std::size_t earliest = from;
            while (earliest > 0 && !units[earliest - 1].leftover && g - bounds[earliest - 1] < kTypoWindow) --earliest;
            // Pre-narrow every earlier unit's fixed prefix once across all
            // dictionaries, so every slip at `g` resumes directly past the
            // prefix and skips dictionaries with no longer match.
            prefixKana.clear();
            prefixCodes.clear();
            prefixKeyAfter.clear();
            unitOffset.clear();
            earlierCursors.clear();
            bool anyEarlier = false;
            if (earliest < from) {
                for (std::size_t u = earliest; u < from; ++u) {
                    unitOffset.push_back(prefixKana.size());
                    const std::wstring& uk = units[u].kana;
                    prefixKana += uk;
                    prefixCodes += unitCodes[u];
                    prefixKeyAfter.push_back(bounds[u]);
                    for (std::size_t c = 1; c < uk.size(); ++c) prefixKeyAfter.push_back(kNoKey);
                }
                earlierCursors.resize(from - earliest);
                for (std::size_t earlier = from; earlier-- > earliest;) {
                    const std::size_t off = unitOffset[earlier - earliest];
                    auto cursor = dictionary_.NarrowPrefixBase(ReadingCodesView(prefixCodes).substr(off));
                    if (cursor.hasLonger) anyEarlier = true;
                    earlierCursors[earlier - earliest] = cursor;
                }
            }
            const std::wstring_view slice = keys.substr(fromKey, toKey - fromKey);
            const std::size_t slipAt = g - fromKey;
            edits.clear();
            KeySlipsAt(slice, slipAt, costs_.slips, false, edits);
            for (const auto& edit : edits) {
                slipKeys.clear();
                slipKeys.append(slice.substr(0, edit.begin));
                slipKeys.append(edit.with);
                slipKeys.append(slice.substr(edit.end));
                const Slip slip{edit.kind, slipAt};
                // The keys as meant from `fromKey` (and from the slip's own
                // unit, when that starts a word), then earlier units in front.
                for (std::size_t start = from; start <= unit; ++start) {
                    const std::size_t skip = bounds[start] - fromKey;
                    if (skip > slip.at) break;
                    tailKana.clear();
                    tailKeyAfter.clear();
                    tailKeyAfter.push_back(bounds[start]);
                    std::size_t meant = skip;
                    std::size_t shortest = kNoKey;
                    ReadRomajiReadable(table_, std::wstring_view(slipKeys).substr(skip),
                                       [&](std::size_t keyCount, std::wstring_view tokKana) {
                        meant += keyCount;
                        tailKana += tokKana;
                        for (std::size_t c = 1; c < tokKana.size(); ++c) tailKeyAfter.push_back(kNoKey);
                        tailKeyAfter.push_back(fromKey + slip.Typed(meant));
                        if (shortest == kNoKey && slip.Covered(meant)) shortest = tailKana.size();
                    });
                    if (shortest == kNoKey) continue;
                    dictionary_.EncodeInto(tailKana, tailCodes);
                    const bool firstTwice = doubledFirst && Slip::IsExtraKind(slip.kind) && fromKey + slip.at <= 1;
                    const std::int64_t slipCost =
                        firstTwice ? static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * costs_.doubledFirstNats)
                                   : SlipCost(bounds[start], slip.kind);
                    addWords(bounds[start], tailKana, tailCodes, tailKeyAfter.data(), true, shortest, slipCost,
                             slip.kind, firstTwice);
                    if (start != from || !anyEarlier) continue;
                    // Earlier starts: append slip tail to prebuilt prefix once,
                    // resuming each earlier unit from its pre-narrowed PrefixCursor.
                    const std::size_t fromOff = prefixKana.size();
                    fullKana.assign(prefixKana);
                    fullKana += tailKana;
                    fullCodes.assign(prefixCodes);
                    fullCodes += tailCodes;
                    fullKeyAfter.assign(prefixKeyAfter.begin(), prefixKeyAfter.end());
                    fullKeyAfter.insert(fullKeyAfter.end(), tailKeyAfter.begin(), tailKeyAfter.end());
                    for (std::size_t earlier = from; earlier-- > earliest;) {
                        const auto& cursor = earlierCursors[earlier - earliest];
                        if (!cursor.hasLonger) continue;
                        const std::size_t off = unitOffset[earlier - earliest];
                        const std::size_t extra = fromOff - off;
                        addWordsFrom(bounds[earlier], cursor, std::wstring_view(fullKana).substr(off),
                                     ReadingCodesView(fullCodes).substr(off), fullKeyAfter.data() + off,
                                     shortest + extra, SlipCost(bounds[earlier], slip.kind), slip.kind);
                    }
                }
            }
        }
        if (nodes.size() > before) path = bestPath(true);
    }

    // The keys as typed against the likeliest slip undone, converted with
    // the language model after the text before them.
    if (costs_.contextDecides && !paths[1].empty()) {
        const auto readingOf = [&](const std::vector<int>& p) {
            std::wstring reading;
            for (const int k : p) reading += nodeText(nodes[k]);
            return reading;
        };
        const auto readable = [&](const std::vector<int>& p) {
            return !p.empty() && std::none_of(p.begin(), p.end(), [&](int k) { return nodes[k].kind == NodeKind::UnknownKey; });
        };
        const auto slips1 = static_cast<std::size_t>(
            std::count_if(paths[1].begin(), paths[1].end(), [&](int k) { return nodes[k].corrected; }));
        const bool readable0 = readable(paths[0]);
        const bool readable1 = slips1 > 0 && slips1 <= maxSlips && readable(paths[1]);
        if (!readable1) {
            if (readable0) return std::nullopt;
        } else if (readable0 && pathCost[1] > pathCost[0] + 10000) {
            return std::nullopt;
        } else {
            std::int64_t slipCosts = 0;
            for (const int k : paths[1]) slipCosts += nodes[k].slip;
            const auto typed = readable0 ? converter_.Cost(readingOf(paths[0]), context, user) : std::nullopt;
            const auto meant = converter_.Cost(readingOf(paths[1]), context, user);
            if (meant && (!typed || *meant + slipCosts + costs_.keepTypedBy < *typed)) {
                path = paths[1];
            } else if (typed) {
                return std::nullopt;
            }
        }
    }

    const auto slips = static_cast<std::size_t>(
        std::count_if(path.begin(), path.end(), [&](int k) { return nodes[k].corrected; }));
    if (slips > maxSlips) return std::nullopt;
    const bool unreadable = std::any_of(path.begin(), path.end(),
                                        [&](int k) { return nodes[k].kind == NodeKind::UnknownKey; });
    if (path.empty() || slips == 0 || unreadable) return std::nullopt;

    // The corrected reading is converted as usual.
    KeyConversion result;
    std::int64_t totalSlipCost = 0;
    for (const int k : path) {
        result.reading += nodeText(nodes[k]);
        totalSlipCost += nodes[k].slip;
    }
    result.slipCostNats = static_cast<double>(totalSlipCost) / static_cast<double>(costs_.perNat);
    result.latticeCost = pathCost[1];
    result.keyAt.assign(result.reading.size() + 1, std::wstring::npos);
    for (std::size_t offset = 0; const int k : path) {
        result.keyAt[offset] = nodes[k].begin;
        offset += nodes[k].textLen;
        result.keyAt[offset] = nodes[k].end;
    }

    // Extract up to 3 runner-up distinct corrected readings via exact backward
    // A* K-best over the already-computed forward DP tables `best[0]`/`best[1]`.
    if (pathCost[1] < kInfinity) {
        struct BackState {
            std::int64_t f{0};
            std::int64_t g{0};
            int node{-1};
            std::uint8_t layer{1};
            std::uint8_t slips{0};
            int parent{-1};
        };
        struct BackCmp {
            bool operator()(const BackState& a, const BackState& b) const noexcept { return a.f > b.f; }
        };
        constexpr std::size_t kMaxAlts = 3;
        constexpr std::size_t kMaxPops = 200;
        constexpr std::size_t kMaxPushes = 1024;
        const std::int64_t altLimit = pathCost[1] + 5000;
        std::priority_queue<BackState, std::vector<BackState>, BackCmp> pq;
        std::vector<BackState> expanded;
        expanded.reserve(kMaxPops + 16);
        std::unordered_set<std::wstring> seenReadings;
        seenReadings.insert(result.reading);
        std::size_t pushes = 0;
        for (const int p : endingAt[n]) {
            if (p >= static_cast<int>(best[1].size()) || best[1][p] >= kInfinity) continue;
            if (nodes[p].kind == NodeKind::UnknownKey) continue;
            const std::uint8_t pSlips = nodes[p].corrected ? 1 : 0;
            if (pSlips > maxSlips) continue;
            const std::int64_t g = matrix_.Cost(nodes[p].right, 0);
            const std::int64_t f = best[1][p] + g;
            if (f > altLimit) continue;
            if (pushes++ >= kMaxPushes) break;
            pq.push({f, g, p, 1, pSlips, -1});
        }
        std::size_t pops = 0;
        std::vector<int> revNodes;
        while (!pq.empty() && result.alternatives.size() < kMaxAlts && pops < kMaxPops) {
            const BackState st = pq.top();
            pq.pop();
            if (st.f > altLimit) break;
            ++pops;
            const Node& cur = nodes[st.node];
            if (cur.begin == 0) {
                const bool layerOk = (st.layer == 1) ? cur.corrected : !cur.corrected;
                if (!layerOk || st.slips == 0 || st.slips > maxSlips) continue;
                revNodes.clear();
                revNodes.push_back(st.node);
                int pid = st.parent;
                while (pid >= 0) {
                    revNodes.push_back(expanded[pid].node);
                    pid = expanded[pid].parent;
                }
                std::wstring altReading;
                std::int64_t altSlipCost = 0;
                bool ok = true;
                for (const int k : revNodes) {
                    if (nodes[k].kind == NodeKind::UnknownKey) {
                        ok = false;
                        break;
                    }
                    altReading += nodeText(nodes[k]);
                    altSlipCost += nodes[k].slip;
                }
                if (!ok || altReading.empty() || !seenReadings.insert(altReading).second) continue;
                std::vector<std::size_t> altKeyAt(altReading.size() + 1, std::wstring::npos);
                for (std::size_t offset = 0; const int k : revNodes) {
                    altKeyAt[offset] = nodes[k].begin;
                    offset += nodes[k].textLen;
                    altKeyAt[offset] = nodes[k].end;
                }
                result.alternatives.push_back({std::move(altReading), std::move(altKeyAt),
                                               static_cast<double>(altSlipCost) / static_cast<double>(costs_.perNat),
                                               st.f});
                continue;
            }
            const int curIdx = static_cast<int>(expanded.size());
            expanded.push_back(st);
            const auto& ends = endingAt[cur.begin];
            const auto tryPrevLayer = [&](std::uint8_t prevLayer, std::size_t endLimit) {
                for (std::size_t ei = 0; ei < endLimit; ++ei) {
                    const int prev = ends[ei];
                    if (prev >= static_cast<int>(best[prevLayer].size()) || best[prevLayer][prev] >= kInfinity) continue;
                    const Node& pn = nodes[prev];
                    if (pn.kind == NodeKind::UnknownKey) continue;
                    const std::uint8_t nextSlips = static_cast<std::uint8_t>(st.slips + (pn.corrected ? 1 : 0));
                    if (nextSlips > maxSlips) continue;
                    const std::int64_t nextG = st.g + cur.cost + matrix_.Cost(pn.right, cur.left);
                    const std::int64_t nextF = best[prevLayer][prev] + nextG;
                    if (nextF > altLimit) continue;
                    if (pushes >= kMaxPushes) return;
                    ++pushes;
                    pq.push({nextF, nextG, prev, prevLayer, nextSlips, curIdx});
                }
            };
            if (st.layer == 0) {
                tryPrevLayer(0, cleanEndCount[cur.begin]);
            } else if (cur.corrected) {
                tryPrevLayer(0, cleanEndCount[cur.begin]);
                if (st.slips < maxSlips) tryPrevLayer(1, ends.size());
            } else {
                tryPrevLayer(1, ends.size());
            }
        }
    }

    if (phrases) result.phrases = converter_.Convert(result.reading, {}, context, contextWords, user);
    return result;
}

}  // namespace tekito::japanese
