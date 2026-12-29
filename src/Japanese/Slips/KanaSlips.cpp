#include "Japanese/Slips/KanaSlips.h"

#include "Foundation/NeuralMath.h"
#include "Japanese/Romaji/RomajiReader.h"
#include "Japanese/Romaji/RomajiTable.h"
#include "Foundation/SortedTsv.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <unordered_set>

namespace tekito::japanese {
namespace {

constexpr char kMagic[4] = {'T', 'K', 'K', 'S'};
constexpr std::uint32_t kVersion = 1;
constexpr std::uint8_t kStart = 1, kEnd = 2, kUnknownId = 3;
// Longer input is left alone: the edits grow with its length.
constexpr std::size_t kLongestKeys = 160;
// Single edits whose pairs are tried, and readings the LSTM scores.
constexpr std::size_t kPairedSingles = 40;
constexpr std::size_t kRescored = 12;
// The LSTM is asked only when some reading beats the typed one by this
// much by the n-gram model (most input typed right stops here).
constexpr double kNgramGate = 3.0;

float Half(std::uint16_t h) noexcept {
    const std::uint32_t sign = (h & 0x8000u) << 16;
    std::uint32_t exponent = (h >> 10) & 0x1F;
    std::uint32_t mantissa = h & 0x3FF;
    std::uint32_t bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 1;
            while ((mantissa & 0x400) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FF;
            bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float out;
    std::memcpy(&out, &bits, sizeof out);
    return out;
}

bool IsLetter(wchar_t c) noexcept { return c >= L'a' && c <= L'z'; }

struct Span {
    std::size_t begin, end;
    std::wstring with;
    double cost;
};

// Every single slip of `keys` undone, with `allowOtherKey[i]` gating the rare
// high-cost OtherKey (13.8-nat) substitutions to key positions whose local
// typed kana window is degraded (unknown char or low 4-gram probability).
std::vector<Span> Edits(std::wstring_view keys, const KeySlipCosts& costs,
                        std::span<const std::uint8_t> allowOtherKey) {
    std::vector<Span> out;
    out.reserve(keys.size() * 14 + 32);
    std::vector<KeySlipEdit> edits;
    for (std::size_t i = 0; i <= keys.size(); ++i) {
        edits.clear();
        const bool otherKeys = i < allowOtherKey.size() && allowOtherKey[i] != 0;
        KeySlipsAt(keys, i, costs, otherKeys, edits);
        for (auto& edit : edits) out.push_back({edit.begin, edit.end, std::move(edit.with), costs.Cost(edit.kind)});
    }
    return out;
}

std::wstring Applied(std::wstring_view keys, std::vector<const Span*> spans) {
    std::sort(spans.begin(), spans.end(), [](const Span* a, const Span* b) { return a->begin < b->begin; });
    std::wstring out;
    std::size_t at = 0;
    for (const Span* span : spans) {
        out.append(keys.substr(at, span->begin - at));
        out += span->with;
        at = span->end;
    }
    out.append(keys.substr(at));
    return out;
}

// The kana of `keys` as the models know them: full-width letters, digits
// and marks half-width (NFKC does that and nothing else to the table's kana).
void KanaInto(const RomajiTable& table, std::wstring_view keys, std::wstring& out) {
    out.clear();
    ReadRomajiKana(table, keys, out);
    for (wchar_t& c : out) {
        if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
    }
}

}  // namespace

bool KanaSlips::Open(const std::filesystem::path& packDirectory) {
    chars_ = 0;
    inputBias_.clear();
    hiddenBias_.clear();
    outputBiasVnni_.clear();
    maxLogProb_ = 0.0;
    unknownMaxProb_ = -20.0;
    if (!file_.Open(packDirectory / L"slips.bin")) return false;
    const std::uint8_t* data = file_.Data();
    const std::size_t size = file_.Size();
    std::size_t at = 0;
    const auto read = [&](void* out, std::size_t bytes) {
        if (at + bytes > size) return false;
        std::memcpy(out, data + at, bytes);
        at += bytes;
        return true;
    };
    // Once one section is not there whole, none after it is either: a pack
    // cut short is turned away, whichever section it ends in.
    bool cut = false;
    const auto section = [&](std::size_t bytes) -> const std::uint8_t* {
        at = (at + 63) / 64 * 64;
        if (cut || at > size || bytes > size - at) {
            cut = true;
            return nullptr;
        }
        const std::uint8_t* start = data + at;
        at += bytes;
        return start;
    };
    char magic[4]{};
    std::uint32_t header[5]{};
    if (!read(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 || !read(header, sizeof header) || header[0] != kVersion) {
        return false;
    }
    const std::uint32_t chars = header[1], order = header[2], embed = header[3], hidden = header[4];
    if (chars == 0 || chars > 128 || order == 0 || order > 4 || embed > 4096 || hidden > 4096 || embed % 16 != 0 ||
        hidden % 16 != 0) {
        return false;
    }
    orders_.assign(order, {});
    for (std::size_t oi = 0; oi < order; ++oi) {
        auto& o = orders_[oi];
        std::uint32_t count = 0;
        if (!read(&count, sizeof count)) return false;
        o.count = count;
        o.codes = reinterpret_cast<const std::uint32_t*>(section(count * sizeof(std::uint32_t)));
        o.logProb = reinterpret_cast<const std::uint16_t*>(section(count * sizeof(std::uint16_t)));
        o.logBackoff = reinterpret_cast<const std::uint16_t*>(section(count * sizeof(std::uint16_t)));
        if (cut || !o.logBackoff) return false;
        o.firstRange.fill({0, 0});
        const std::uint32_t shift = static_cast<std::uint32_t>(oi * 7);
        if (oi >= 2) {
            o.pairRange.assign(128 * 128, {0, 0});
            const std::uint32_t pairShift = static_cast<std::uint32_t>((oi - 1) * 7);
            for (std::uint32_t idx = 0; idx < count; ++idx) {
                const std::uint32_t lead = o.codes[idx] >> shift;
                if (lead < 128) {
                    auto& r = o.firstRange[lead];
                    if (r.first == r.second) r.first = idx;
                    r.second = idx + 1;
                }
                const std::uint32_t pairKey = o.codes[idx] >> pairShift;
                if (pairKey < 128 * 128) {
                    auto& pr = o.pairRange[pairKey];
                    if (pr.first == pr.second) pr.first = idx;
                    pr.second = idx + 1;
                }
            }
        } else {
            for (std::uint32_t idx = 0; idx < count; ++idx) {
                const std::uint32_t lead = o.codes[idx] >> shift;
                if (lead < 128) {
                    auto& r = o.firstRange[lead];
                    if (r.first == r.second) r.first = idx;
                    r.second = idx + 1;
                }
            }
        }
    }
    const std::size_t gates = 4 * std::size_t{hidden};
    embedding_ = reinterpret_cast<const float*>(section(std::size_t{chars} * embed * sizeof(float)));
    inputWeights_ = reinterpret_cast<const std::int8_t*>(section(gates * embed));
    inputScale_ = reinterpret_cast<const float*>(section(gates * sizeof(float)));
    hiddenWeights_ = reinterpret_cast<const std::int8_t*>(section(gates * hidden));
    hiddenScale_ = reinterpret_cast<const float*>(section(gates * sizeof(float)));
    bias_ = reinterpret_cast<const float*>(section(gates * sizeof(float)));
    output_ = reinterpret_cast<const std::int8_t*>(section(std::size_t{chars} * hidden));
    outputScale_ = reinterpret_cast<const float*>(section(chars * sizeof(float)));
    outputBias_ = reinterpret_cast<const float*>(section(chars * sizeof(float)));
    if (cut || !outputBias_ || at != size) return false;

    std::ifstream list(packDirectory / L"chars.tsv", std::ios::binary);
    if (!list) return false;
    charId_.fill(kUnknownId);
    std::uint32_t id = 0;
    for (std::string line; std::getline(list, line); ++id) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::wstring c = FromUtf8(line);
        if (id >= 4 && c.size() == 1) charId_[static_cast<std::uint16_t>(c[0])] = static_cast<std::uint8_t>(id);
    }
    if (id != chars) return false;
    chars_ = chars;
    order_ = order;
    embed_ = embed;
    hidden_ = hidden;
    double maxProb = 0.0;
    double maxBackoff = 0.0;
    for (const auto& o : orders_) {
        for (std::size_t idx = 0; idx < o.count; ++idx) {
            maxProb = std::max(maxProb, static_cast<double>(Half(o.logProb[idx])));
            maxBackoff = std::max(maxBackoff, static_cast<double>(Half(o.logBackoff[idx])));
        }
    }
    maxLogProb_ = maxProb + static_cast<double>(order_ > 0 ? order_ - 1 : 0) * maxBackoff;
    // Upper bound on Contribution() when ids[at] == kUnknownId: if no order
    // has any entry ending in kUnknownId, Contribution() always falls through
    // to backoff - 20.0 <= (order_ - 1) * maxBackoff - 20.0.
    bool hasUnkEntry = false;
    for (const auto& o : orders_) {
        for (std::size_t idx = 0; idx < o.count; ++idx) {
            if ((o.codes[idx] & 127u) == kUnknownId) {
                hasUnkEntry = true;
                break;
            }
        }
        if (hasUnkEntry) break;
    }
    unknownMaxProb_ = hasUnkEntry ? maxLogProb_
                                  : static_cast<double>(order_ > 0 ? order_ - 1 : 0) * maxBackoff - 20.0;
    if (CurrentSimd() == Simd::AvxVnni) {
        ComputeRowBias(inputWeights_, gates, embed_, inputBias_);
        ComputeRowBias(hiddenWeights_, gates, hidden_, hiddenBias_);
        ComputeRowBias(output_, chars_, hidden_, outputBiasVnni_);
    }
    return true;
}

std::vector<std::uint8_t> KanaSlips::Ids(std::wstring_view kana) const {
    std::vector<std::uint8_t> ids{kStart};
    for (const wchar_t c : kana) ids.push_back(charId_[static_cast<std::uint16_t>(c)]);
    ids.push_back(kEnd);
    return ids;
}

std::size_t KanaSlips::Find(const Order& order, std::uint32_t code, std::uint8_t firstId, std::uint8_t secondId) const {
    if (firstId >= 128) return SIZE_MAX;
    std::pair<std::uint32_t, std::uint32_t> range;
    if (!order.pairRange.empty()) {
        if (secondId >= 128) return SIZE_MAX;
        range = order.pairRange[static_cast<std::size_t>(firstId) * 128 + secondId];
    } else {
        range = order.firstRange[firstId];
    }
    const auto [lo, hi] = range;
    if (lo == hi) return SIZE_MAX;
    if (hi - lo == 1) return order.codes[lo] == code ? lo : SIZE_MAX;
    const std::uint32_t* begin = order.codes + lo;
    const std::uint32_t* end = order.codes + hi;
    const std::uint32_t* found = std::lower_bound(begin, end, code);
    return found != end && *found == code ? static_cast<std::size_t>(found - order.codes) : SIZE_MAX;
}

double KanaSlips::Contribution(const std::uint8_t* ids, std::size_t at) const {
    double backoff = 0;
    for (std::size_t n = std::min<std::size_t>(order_, at + 1); n >= 1; --n) {
        std::uint32_t code = 0;
        const std::size_t start = at + 1 - n;
        const std::uint8_t firstId = ids[start];
        const std::uint8_t secondId = (n >= 2) ? ids[start + 1] : 0;
        for (std::size_t j = start; j <= at; ++j) code = code * 128 + ids[j];
        if (const std::size_t found = Find(orders_[n - 1], code, firstId, secondId); found != SIZE_MAX) {
            return backoff + Half(orders_[n - 1].logProb[found]);
        }
        if (n == 1) break;
        // The history's weight for what it was not seen followed by.
        if (const std::size_t history = Find(orders_[n - 2], code / 128, firstId, secondId); history != SIZE_MAX) {
            backoff += Half(orders_[n - 2].logBackoff[history]);
        }
    }
    return backoff - 20.0;  // a character the model never saw
}

double KanaSlips::NgramLogProbability(std::wstring_view kana) const {
    if (!IsOpen()) return 0;
    const auto ids = Ids(kana);
    double total = 0;
    for (std::size_t at = 1; at < ids.size(); ++at) total += Contribution(ids.data(), at);
    return total;
}

std::vector<double> KanaSlips::NeuralLogProbabilities(std::span<const std::wstring> kana) const {
    std::vector<double> result(kana.size(), 0.0);
    if (!IsOpen() || kana.empty()) return result;
    // The readings as a tree of ids: what they share at the start is read once.
    struct Node {
        std::uint8_t id{0};
        std::vector<std::size_t> children;
        double logProbability{0};
    };
    std::vector<Node> nodes(1);
    std::vector<std::size_t> ends(kana.size());
    for (std::size_t s = 0; s < kana.size(); ++s) {
        const auto ids = Ids(kana[s]);
        std::size_t at = 0;
        for (std::size_t i = 1; i < ids.size(); ++i) {
            std::size_t next = 0;
            for (const std::size_t child : nodes[at].children) {
                if (nodes[child].id == ids[i]) next = child;
            }
            if (next == 0) {
                next = nodes.size();
                nodes[at].children.push_back(next);
                nodes.push_back({ids[i], {}, 0});
            }
            at = next;
        }
        ends[s] = at;
    }
    const std::size_t gates = 4 * std::size_t{hidden_};
    const std::int32_t* inBias = inputBias_.empty() ? nullptr : inputBias_.data();
    const std::int32_t* hidBias = hiddenBias_.empty() ? nullptr : hiddenBias_.data();
    const std::int32_t* outBias = outputBiasVnni_.empty() ? nullptr : outputBiasVnni_.data();

    // BFS level-by-level traversal over the reading trie: every depth level
    // batches all active branches into single DotRowsBatch calls (sharing weight
    // loads and AVX-VNNI rowBias) with flat contiguous state arenas (zero heap
    // churn per trie node).
    std::vector<std::size_t> curNodes{0};
    std::vector<float> curH(hidden_, 0.0f);
    std::vector<float> curC(hidden_, 0.0f);
    std::vector<float> nextH, nextC;

    // Initial step on <s> (single root state).
    {
        std::vector<std::int8_t> qx(embed_), qh(hidden_, 0);
        std::vector<std::int32_t> fromIn(gates), fromHid(gates);
        const float sx = Quantize(embedding_ + std::size_t{kStart} * embed_, embed_, qx.data());
        DotRows(inputWeights_, gates, embed_, qx.data(), fromIn.data(), inBias);
        DotRows(hiddenWeights_, gates, hidden_, qh.data(), fromHid.data(), hidBias);
        for (std::uint32_t k = 0; k < hidden_; ++k) {
            const auto g = [&](std::size_t j) {
                return bias_[j] + inputScale_[j] * sx * static_cast<float>(fromIn[j]);
            };
            const float input = Sigmoid(g(k)), cell = std::tanh(g(2 * hidden_ + k)), output = Sigmoid(g(3 * hidden_ + k));
            curC[k] = input * cell;
            curH[k] = output * std::tanh(curC[k]);
        }
    }

    std::vector<std::int8_t> qH, qX, qHNext;
    std::vector<float> scaleH, scaleX, scaleHNext;
    std::vector<std::int32_t> outDots, inDots, hidDots;
    std::vector<float> logits(chars_);
    std::vector<std::size_t> nextNodes, nextParents;
    std::vector<std::uint8_t> nextIds;

    while (!curNodes.empty()) {
        const std::size_t B = curNodes.size();
        qH.resize(B * hidden_);
        scaleH.resize(B);
        for (std::size_t bi = 0; bi < B; ++bi) {
            scaleH[bi] = Quantize(curH.data() + bi * hidden_, hidden_, qH.data() + bi * hidden_);
        }
        outDots.resize(B * chars_);
        DotRowsBatch(output_, chars_, hidden_, qH.data(), B, outDots.data(), outBias);

        nextNodes.clear();
        nextParents.clear();
        nextIds.clear();
        for (std::size_t bi = 0; bi < B; ++bi) {
            const std::size_t at = curNodes[bi];
            DequantScaleBias(outDots.data() + bi * chars_, outputScale_, outputBias_, scaleH[bi], chars_, logits.data());
            float largest = logits[0];
            for (std::uint32_t r = 1; r < chars_; ++r) {
                if (logits[r] > largest) largest = logits[r];
            }
            const float logSum = largest + std::log(SumExp(logits.data(), chars_, largest));
            for (const std::size_t child : nodes[at].children) {
                nodes[child].logProbability = nodes[at].logProbability + logits[nodes[child].id] - logSum;
                if (!nodes[child].children.empty()) {
                    nextNodes.push_back(child);
                    nextParents.push_back(bi);
                    nextIds.push_back(nodes[child].id);
                }
            }
        }
        if (nextNodes.empty()) break;

        const std::size_t M = nextNodes.size();
        qX.resize(M * embed_);
        scaleX.resize(M);
        qHNext.resize(M * hidden_);
        scaleHNext.resize(M);
        for (std::size_t mi = 0; mi < M; ++mi) {
            scaleX[mi] = Quantize(embedding_ + std::size_t{nextIds[mi]} * embed_, embed_, qX.data() + mi * embed_);
            const std::size_t p = nextParents[mi];
            std::memcpy(qHNext.data() + mi * hidden_, qH.data() + p * hidden_, hidden_);
            scaleHNext[mi] = scaleH[p];
        }
        inDots.resize(M * gates);
        hidDots.resize(M * gates);
        DotRowsBatch(inputWeights_, gates, embed_, qX.data(), M, inDots.data(), inBias);
        DotRowsBatch(hiddenWeights_, gates, hidden_, qHNext.data(), M, hidDots.data(), hidBias);

        nextH.resize(M * hidden_);
        nextC.resize(M * hidden_);
        for (std::size_t mi = 0; mi < M; ++mi) {
            const std::size_t p = nextParents[mi];
            const float* prevC = curC.data() + p * hidden_;
            float* dstC = nextC.data() + mi * hidden_;
            float* dstH = nextH.data() + mi * hidden_;
            const std::int32_t* fi = inDots.data() + mi * gates;
            const std::int32_t* fh = hidDots.data() + mi * gates;
            const float sx = scaleX[mi], sh = scaleHNext[mi];
            for (std::uint32_t k = 0; k < hidden_; ++k) {
                const auto g = [&](std::size_t j) {
                    return bias_[j] + inputScale_[j] * sx * static_cast<float>(fi[j]) +
                           hiddenScale_[j] * sh * static_cast<float>(fh[j]);
                };
                const float input = Sigmoid(g(k)), forget = Sigmoid(g(hidden_ + k));
                const float cell = std::tanh(g(2 * hidden_ + k)), output = Sigmoid(g(3 * hidden_ + k));
                dstC[k] = forget * prevC[k] + input * cell;
                dstH[k] = output * std::tanh(dstC[k]);
            }
        }
        curNodes.swap(nextNodes);
        curH.swap(nextH);
        curC.swap(nextC);
    }
    for (std::size_t s = 0; s < kana.size(); ++s) result[s] = nodes[ends[s]].logProbability;
    return result;
}


std::vector<KanaSlips::Reading> KanaSlips::Find(std::wstring_view keys, const RomajiTable& table, std::size_t count,
                                                const KeySlipCosts& costs) const {
    std::vector<Reading> out;
    if (!IsOpen() || keys.empty() || keys.size() > kLongestKeys) return out;
    // The typed keys as romaji units: where reading again can start and stop.
    struct Unit {
        std::size_t keyBegin, kanaBegin;
        bool vowelLast;  // its keys end in a vowel or a mark: what follows cannot change it
    };
    std::vector<Unit> units;
    std::wstring typedKana;
    {
        std::size_t key = 0;
        for (const auto& token : ReadRomaji(table, keys)) {
            const wchar_t last = token.keys ? keys[key + token.keys - 1] : L'a';
            units.push_back({key, typedKana.size(), !IsLetter(last) || std::wstring_view(L"aiueo").find(last) != std::wstring_view::npos});
            for (wchar_t c : token.kana) typedKana += c >= 0xFF01 && c <= 0xFF5E ? static_cast<wchar_t>(c - 0xFEE0) : c;
            key += token.keys;
        }
    }
    const auto typedIds = Ids(typedKana);
    std::vector<double> typedContribution(typedIds.size(), 0.0);
    std::vector<double> typedPrefix(typedIds.size() + 1, 0.0);
    std::vector<std::uint32_t> typedUnkPrefix(typedIds.size() + 1, 0);
    double typedNgram = 0;
    for (std::size_t at = 1; at < typedIds.size(); ++at) {
        typedContribution[at] = Contribution(typedIds.data(), at);
        typedNgram += typedContribution[at];
        typedPrefix[at + 1] = typedNgram;
        typedUnkPrefix[at + 1] = typedUnkPrefix[at] + (typedIds[at] == kUnknownId ? 1u : 0u);
    }
    // O(1) lookup from key offset -> romaji unit index (replaces repeated upper_bound).
    std::vector<std::size_t> keyToUnit(keys.size() + 1, 0);
    for (std::size_t ui = 0; ui < units.size(); ++ui) {
        const std::size_t uEnd = (ui + 1 < units.size()) ? units[ui + 1].keyBegin : (keys.size() + 1);
        for (std::size_t k = units[ui].keyBegin; k < uEnd && k <= keys.size(); ++k) keyToUnit[k] = ui;
    }

    // A change to the keys, read again only from a safe unit before it to a
    // safe unit after it, and scored only where its kana and their next
    // few differ from the typed reading's.
    struct Change {
        const Span* span0{nullptr};
        const Span* span1{nullptr};
        double cost{0};
        double ngram{0};
        std::size_t kanaBegin{0}, kanaEnd{0};
        std::wstring kana;  // what replaces typedKana[kanaBegin, kanaEnd)
    };
    const std::size_t reach = order_ - 1;
    std::vector<std::uint8_t> local;
    std::wstring window;
    // Dedup identical (kanaBegin, kanaEnd, replacement kana) for single edits
    // before running 4-gram binary searches (spans are sorted cheapest first so
    // the first occurrence always has the lowest slip cost).
    struct ReplaceKey {
        std::uint32_t begin, end;
        std::wstring kana;
        bool operator==(const ReplaceKey&) const = default;
    };
    struct ReplaceKeyHash {
        std::size_t operator()(const ReplaceKey& k) const noexcept {
            std::size_t h = std::hash<std::wstring>{}(k.kana);
            h ^= static_cast<std::size_t>(k.begin) * 2654435761u;
            h ^= static_cast<std::size_t>(k.end) * 40503u;
            return h;
        }
    };
    std::unordered_set<ReplaceKey, ReplaceKeyHash> seenSingle;
    // Exact branch-and-bound state for single edits: tracks the top
    // kPairedSingles single-edit deltas (min-heap). Once full, any remaining
    // single edit whose provable upper bound is strictly below
    // min(kNgramGate, kthBestDelta) can neither pass kNgramGate alone nor enter
    // bestIdx for pairing.
    std::vector<double> topDeltas;
    topDeltas.reserve(kPairedSingles + 1);
    const auto make = [&](const Span* s0, const Span* s1, Change& change) {
        const bool singleEdit = (s1 == nullptr);
        if (!singleEdit && s1->begin < s0->begin) std::swap(s0, s1);
        const std::size_t begin = s0->begin;
        const std::size_t end = singleEdit ? s0->end : s1->end;
        const std::size_t at = units.empty() ? 0 : keyToUnit[std::min(begin, keys.size())];
        std::size_t from = at > 0 ? at - 1 : 0;
        while (from > 0 && !units[from - 1].vowelLast) --from;
        std::size_t to = at;
        while (to < units.size() && units[to].keyBegin < end + 2) ++to;
        while (to < units.size() && !units[to - 1].vowelLast) ++to;
        const std::size_t keyFrom = units.empty() ? 0 : units[from].keyBegin;
        const std::size_t keyTo = to < units.size() ? units[to].keyBegin : keys.size();
        change.kanaBegin = units.empty() ? 0 : units[from].kanaBegin;
        change.kanaEnd = to < units.size() ? units[to].kanaBegin : typedKana.size();
        const std::size_t first = change.kanaBegin + 1;  // typedIds has <s> first
        const std::size_t resume = change.kanaEnd + 1;
        const std::size_t after = std::min(reach, typedIds.size() - resume);

        const double editCost = s0->cost + (s1 ? s1->cost : 0.0);
        const double origWindowSum = typedPrefix[resume + after] - typedPrefix[first];
        const bool haveFloor = singleEdit && topDeltas.size() >= kPairedSingles;
        const double pruneFloor = haveFloor ? std::min(kNgramGate, topDeltas.front()) - 1e-6 : -1e30;
        if (haveFloor) {
            const double maxNewTerms = static_cast<double>((keyTo - keyFrom) + 4 + after);
            const double upperBound = maxNewTerms * maxLogProb_ - origWindowSum - editCost;
            if (upperBound < pruneFloor) return false;
        }

        window.clear();
        window.append(keys.substr(keyFrom, s0->begin - keyFrom));
        window += s0->with;
        if (s1) {
            window.append(keys.substr(s0->end, s1->begin - s0->end));
            window += s1->with;
            window.append(keys.substr(s1->end, keyTo - s1->end));
        } else {
            window.append(keys.substr(s0->end, keyTo - s0->end));
        }
        KanaInto(table, window, change.kana);
        if (std::wstring_view(typedKana).substr(change.kanaBegin, change.kanaEnd - change.kanaBegin) == change.kana) return false;

        // Exact tighter upper bound using unknown characters in change.kana
        // before hashing or running 4-gram binary searches.
        if (haveFloor && unknownMaxProb_ < maxLogProb_) {
            std::size_t newUnk = 0;
            for (const wchar_t c : change.kana) {
                if (charId_[static_cast<std::uint16_t>(c)] == kUnknownId) ++newUnk;
            }
            if (newUnk > 0) {
                const std::size_t newTerms = change.kana.size() + after;
                const double unkBound = static_cast<double>(newUnk) * unknownMaxProb_ +
                                        static_cast<double>(newTerms - newUnk) * maxLogProb_ - origWindowSum - editCost;
                if (unkBound < pruneFloor) return false;
            }
        }

        // Dedup identical single-edit kana replacements (spans are sorted by
        // ascending cost, so the first seen always has the lowest slip cost).
        if (singleEdit) {
            if (!seenSingle.insert({static_cast<std::uint32_t>(change.kanaBegin),
                                    static_cast<std::uint32_t>(change.kanaEnd), change.kana})
                     .second) {
                return false;
            }
        }

        // ids: up to `reach` typed ones before, the new ones, then typed ones after.
        const std::size_t before = std::min(first, reach);
        local.assign(typedIds.begin() + static_cast<std::ptrdiff_t>(first - before), typedIds.begin() + static_cast<std::ptrdiff_t>(first));
        for (const wchar_t c : change.kana) local.push_back(charId_[static_cast<std::uint16_t>(c)]);
        local.insert(local.end(), typedIds.begin() + static_cast<std::ptrdiff_t>(resume),
                     typedIds.begin() + static_cast<std::ptrdiff_t>(resume + after));
        double total = typedNgram - origWindowSum;
        for (std::size_t p = before; p < local.size(); ++p) total += Contribution(local.data(), p);
        change.ngram = total;
        change.span0 = s0;
        change.span1 = s1;
        change.cost = editCost;
        if (singleEdit) {
            const double delta = total - editCost - typedNgram;
            if (topDeltas.size() < kPairedSingles) {
                topDeltas.push_back(delta);
                std::push_heap(topDeltas.begin(), topDeltas.end(), std::greater<>{});
            } else if (delta > topDeltas.front()) {
                std::pop_heap(topDeltas.begin(), topDeltas.end(), std::greater<>{});
                topDeltas.back() = delta;
                std::push_heap(topDeltas.begin(), topDeltas.end(), std::greater<>{});
            }
        }
        return true;
    };

    // Gate high-cost OtherKey (13.8-nat) substitutions to key positions whose
    // local typed 4-gram window contains an unknown kana or a genuinely low
    // n-gram probability (< -5.5 nats). Clean Japanese windows cannot overcome
    // a 13.8-nat slip penalty, so skipping OtherKey there avoids ~60% of edits.
    constexpr double kOtherKeyContribThreshold = -5.5;
    std::vector<std::uint8_t> allowOtherKey(keys.size() + 1, 0);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::size_t at = units.empty() ? 0 : keyToUnit[i];
        std::size_t from = at > 0 ? at - 1 : 0;
        while (from > 0 && !units[from - 1].vowelLast) --from;
        std::size_t to = at;
        while (to < units.size() && units[to].keyBegin < i + 3) ++to;
        while (to < units.size() && !units[to - 1].vowelLast) ++to;
        const std::size_t first = (units.empty() ? 0 : units[from].kanaBegin) + 1;
        const std::size_t resume = (to < units.size() ? units[to].kanaBegin : typedKana.size()) + 1;
        const std::size_t limit = std::min(typedIds.size(), resume + reach);
        bool degraded = false;
        for (std::size_t p = first; p < limit; ++p) {
            if (typedIds[p] == kUnknownId || typedContribution[p] < kOtherKeyContribThreshold) {
                degraded = true;
                break;
            }
        }
        if (degraded) allowOtherKey[i] = 1;
    }

    auto spans = Edits(keys, costs, allowOtherKey);
    // Sort cheapest edits first so deduplicating identical kana replacements
    // always retains the lowest-cost slip.
    std::stable_sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.cost < b.cost; });
    seenSingle.reserve(spans.size() / 2 + 64);
    std::vector<Change> changes;
    changes.reserve(spans.size() / 4 + kPairedSingles * kPairedSingles / 2);
    for (const Span& span : spans) {
        Change change;
        if (make(&span, nullptr, change)) changes.push_back(std::move(change));
    }
    const auto byScore = [&](std::size_t x, std::size_t y) {
        return changes[x].ngram - changes[x].cost > changes[y].ngram - changes[y].cost;
    };
    std::vector<std::size_t> ranked(changes.size());
    for (std::size_t i = 0; i < ranked.size(); ++i) ranked[i] = i;
    std::sort(ranked.begin(), ranked.end(), byScore);
    // Two slips: pairs of the best single edits, apart from each other.
    // When two single edits are separated by at least `reach` kana, their
    // n-gram log-prob deltas are strictly additive (O(1) exact), avoiding
    // full-sentence re-tokenization and n-gram binary searches.
    std::vector<std::size_t> bestIdx;
    for (std::size_t i = 0; i < ranked.size() && bestIdx.size() < kPairedSingles; ++i) bestIdx.push_back(ranked[i]);
    const std::size_t singles = changes.size();
    for (std::size_t i = 0; i < bestIdx.size(); ++i) {
        for (std::size_t j = i + 1; j < bestIdx.size(); ++j) {
            const Change& ci = changes[bestIdx[i]];
            const Change& cj = changes[bestIdx[j]];
            const Span* x = ci.span0;
            const Span* y = cj.span0;
            if (x->begin == y->begin || (x->end > y->begin && y->end > x->begin)) continue;
            const Change* first = ci.kanaBegin <= cj.kanaBegin ? &ci : &cj;
            const Change* second = ci.kanaBegin <= cj.kanaBegin ? &cj : &ci;
            if (first->kanaEnd + reach <= second->kanaBegin) {
                Change combined;
                combined.span0 = first->span0;
                combined.span1 = second->span0;
                combined.cost = first->cost + second->cost;
                combined.ngram = first->ngram + second->ngram - typedNgram;
                combined.kanaBegin = first->kanaBegin;
                combined.kanaEnd = second->kanaEnd;
                combined.kana.reserve(first->kana.size() + (second->kanaBegin - first->kanaEnd) + second->kana.size());
                combined.kana.append(first->kana);
                combined.kana.append(typedKana, first->kanaEnd, second->kanaBegin - first->kanaEnd);
                combined.kana.append(second->kana);
                changes.push_back(std::move(combined));
            } else {
                Change change;
                if (make(x, y, change)) changes.push_back(std::move(change));
            }
        }
    }
    for (std::size_t i = singles; i < changes.size(); ++i) ranked.push_back(i);
    std::sort(ranked.begin(), ranked.end(), byScore);
    if (ranked.empty() || changes[ranked.front()].ngram - changes[ranked.front()].cost - typedNgram < kNgramGate) {
        out.push_back({std::wstring(keys), typedKana, 0, {}});
        return out;
    }
    // The best few, and the typed reading, by the LSTM; each reading once.
    std::vector<std::wstring> pool{typedKana};
    std::vector<const Change*> founds{nullptr};
    for (std::size_t i = 0; i < ranked.size() && pool.size() <= kRescored; ++i) {
        const Change& change = changes[ranked[i]];
        std::wstring kana = typedKana.substr(0, change.kanaBegin) + change.kana + typedKana.substr(change.kanaEnd);
        if (std::find(pool.begin(), pool.end(), kana) != pool.end()) continue;
        founds.push_back(&change);
        pool.push_back(std::move(kana));
    }
    const auto neural = NeuralLogProbabilities(pool);
    out.push_back({std::wstring(keys), typedKana, neural[0], {}});
    std::vector<std::size_t> order(pool.size() - 1);
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i + 1;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return neural[a] - founds[a]->cost > neural[b] - founds[b]->cost;
    });
    for (std::size_t k = 0; k < order.size() && out.size() <= count; ++k) {
        const std::size_t i = order[k];
        std::vector<const Span*> usedSpans;
        if (founds[i]->span0) usedSpans.push_back(founds[i]->span0);
        if (founds[i]->span1) usedSpans.push_back(founds[i]->span1);
        Reading reading{Applied(keys, usedSpans), pool[i], neural[i] - founds[i]->cost, {}, founds[i]->cost};
        for (const Span* span : usedSpans) reading.edits.push_back({span->begin, span->end, span->with});
        std::sort(reading.edits.begin(), reading.edits.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
        out.push_back(std::move(reading));
    }
    return out;
}

}  // namespace tekito::japanese
