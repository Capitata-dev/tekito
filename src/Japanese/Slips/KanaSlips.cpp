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
    wchar_t with[4]{};
    std::uint8_t withLen{0};
    double cost{0};

    [[nodiscard]] std::wstring_view WithView() const noexcept { return {with, withLen}; }
};

// Every single slip of `keys` undone, with `allowOtherKey[i]` gating the rare
// high-cost OtherKey (13.8-nat) substitutions to key positions whose local
// typed kana window is degraded (unknown char or low 4-gram probability).
void FillEdits(std::wstring_view keys, const KeySlipCosts& costs,
               std::span<const std::uint8_t> allowOtherKey, std::vector<Span>& out,
               std::vector<KeySlipEdit>& edits) {
    out.clear();
    if (out.capacity() < keys.size() * 14 + 32) out.reserve(keys.size() * 14 + 32);
    for (std::size_t i = 0; i <= keys.size(); ++i) {
        edits.clear();
        const bool otherKeys = i < allowOtherKey.size() && allowOtherKey[i] != 0;
        KeySlipsAt(keys, i, costs, otherKeys, edits);
        for (const auto& edit : edits) {
            if (edit.with.size() > 4) continue;
            Span s{edit.begin, edit.end, {}, static_cast<std::uint8_t>(edit.with.size()), costs.Cost(edit.kind)};
            for (std::size_t k = 0; k < edit.with.size(); ++k) s.with[k] = edit.with[k];
            out.push_back(s);
        }
    }
}

std::wstring Applied(std::wstring_view keys, std::vector<const Span*> spans) {
    std::sort(spans.begin(), spans.end(), [](const Span* a, const Span* b) { return a->begin < b->begin; });
    std::wstring out;
    std::size_t at = 0;
    for (const Span* span : spans) {
        out.append(keys.substr(at, span->begin - at));
        out.append(span->WithView());
        at = span->end;
    }
    out.append(keys.substr(at));
    return out;
}

// Flat open-addressed dedup set for (begin, end, kana) single-edit replacements
// backed by a single contiguous wstring arena and generation stamps (zero
// per-entry heap allocations or table clears between calls).
struct FlatReplaceSet {
    struct Slot {
        std::uint32_t gen{0};
        std::uint32_t begin{0};
        std::uint32_t end{0};
        std::uint32_t off{0};
        std::uint32_t len{0};
        std::size_t hash{0};
    };
    std::vector<Slot> slots;
    std::wstring arena;
    std::size_t mask{0};
    std::size_t count{0};
    std::uint32_t gen{0};

    void Reset(std::size_t expected) {
        std::size_t cap = 256;
        while (cap < expected * 2) cap <<= 1;
        arena.clear();
        count = 0;
        if (slots.size() < cap || gen >= 0xFFFFFFF0u) {
            slots.assign(cap, {});
            mask = cap - 1;
            gen = 1;
        } else {
            ++gen;
        }
    }
    static std::size_t HashKey(std::uint32_t begin, std::uint32_t end, std::wstring_view kana) noexcept {
        std::size_t h = std::hash<std::wstring_view>{}(kana);
        h ^= static_cast<std::size_t>(begin) * 2654435761u;
        h ^= static_cast<std::size_t>(end) * 40503u;
        return h;
    }
    void Grow() {
        std::vector<Slot> old = std::move(slots);
        const std::size_t cap = old.size() * 2;
        slots.assign(cap, {});
        mask = cap - 1;
        const std::uint32_t g = gen;
        for (const auto& s : old) {
            if (s.gen != g) continue;
            std::size_t idx = s.hash & mask;
            while (slots[idx].gen == g) idx = (idx + 1) & mask;
            slots[idx] = s;
        }
    }
    bool Insert(std::uint32_t begin, std::uint32_t end, std::wstring_view kana) {
        if ((count + 1) * 2 >= slots.size()) Grow();
        const std::size_t h = HashKey(begin, end, kana);
        std::size_t idx = h & mask;
        const std::uint32_t g = gen;
        while (true) {
            auto& s = slots[idx];
            if (s.gen != g) {
                const std::uint32_t off = static_cast<std::uint32_t>(arena.size());
                arena.append(kana);
                s = {g, begin, end, off, static_cast<std::uint32_t>(kana.size()), h};
                ++count;
                return true;
            }
            if (s.hash == h && s.begin == begin && s.end == end && s.len == kana.size() &&
                std::wstring_view(arena).substr(s.off, s.len) == kana) {
                return false;
            }
            idx = (idx + 1) & mask;
        }
    }
};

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
    precomputedInput_.clear();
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
    // Precompute `bias_ + inputWeights_ * q(embedding_[c])` for every char id
    // once at load time (bit-exact with per-step Quantize + DotRows).
    precomputedInput_.resize(std::size_t{chars_} * gates);
    {
        std::vector<std::int8_t> qx(embed_);
        std::vector<std::int32_t> fromIn(gates);
        const std::int32_t* inBias = inputBias_.empty() ? nullptr : inputBias_.data();
        for (std::uint32_t c = 0; c < chars_; ++c) {
            const float sx = Quantize(embedding_ + std::size_t{c} * embed_, embed_, qx.data());
            DotRows(inputWeights_, gates, embed_, qx.data(), fromIn.data(), inBias);
            float* dst = precomputedInput_.data() + std::size_t{c} * gates;
            for (std::size_t j = 0; j < gates; ++j) {
                dst[j] = bias_[j] + inputScale_[j] * sx * static_cast<float>(fromIn[j]);
            }
        }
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
    struct LstmScratch {
        std::vector<Node> nodes;
        std::vector<std::size_t> ends;
        std::vector<std::size_t> curNodes, nextNodes, nextParentSlot;
        std::vector<std::size_t> activeParents;
        std::vector<std::uint8_t> nextIds;
        std::vector<float> curH, curC, nextH, nextC;
        std::vector<std::int8_t> qH, qHActive;
        std::vector<float> scaleH, scaleHActive;
        std::vector<std::int32_t> outDots, hidDots;
        std::vector<float> logits;
    };
    thread_local LstmScratch s;
    auto& nodes = s.nodes;
    nodes.clear();
    nodes.emplace_back();
    s.ends.resize(kana.size());
    for (std::size_t si = 0; si < kana.size(); ++si) {
        const auto ids = Ids(kana[si]);
        std::size_t at = 0;
        for (std::size_t i = 1; i < ids.size(); ++i) {
            std::size_t next = 0;
            for (const std::size_t child : nodes[at].children) {
                if (nodes[child].id == ids[i]) {
                    next = child;
                    break;
                }
            }
            if (next == 0) {
                next = nodes.size();
                nodes[at].children.push_back(next);
                nodes.push_back({ids[i], {}, 0});
            }
            at = next;
        }
        s.ends[si] = at;
    }
    const std::size_t gates = 4 * std::size_t{hidden_};
    const std::int32_t* hidBias = hiddenBias_.empty() ? nullptr : hiddenBias_.data();
    const std::int32_t* outBias = outputBiasVnni_.empty() ? nullptr : outputBiasVnni_.data();

    // BFS level-by-level traversal over the reading trie: every depth level
    // batches all active branches into single DotRowsBatch calls, uses
    // precomputed input projections (zero input GEMMs), and deduplicates
    // hidden projections across sibling branches sharing a parent state.
    s.curNodes.clear();
    s.curNodes.push_back(0);
    s.curH.resize(hidden_);
    s.curC.resize(hidden_);
    s.logits.resize(chars_);

    // Initial step on <s> (single root state; h_0 = 0 so hidden term is 0).
    {
        const float* inRow = precomputedInput_.data() + std::size_t{kStart} * gates;
        for (std::uint32_t k = 0; k < hidden_; ++k) {
            const float input = Sigmoid(inRow[k]);
            const float cell = std::tanh(inRow[2 * hidden_ + k]);
            const float output = Sigmoid(inRow[3 * hidden_ + k]);
            s.curC[k] = input * cell;
            s.curH[k] = output * std::tanh(s.curC[k]);
        }
    }

    while (!s.curNodes.empty()) {
        const std::size_t B = s.curNodes.size();
        s.qH.resize(B * hidden_);
        s.scaleH.resize(B);
        for (std::size_t bi = 0; bi < B; ++bi) {
            s.scaleH[bi] = Quantize(s.curH.data() + bi * hidden_, hidden_, s.qH.data() + bi * hidden_);
        }
        s.outDots.resize(B * chars_);
        DotRowsBatch(output_, chars_, hidden_, s.qH.data(), B, s.outDots.data(), outBias);

        s.nextNodes.clear();
        s.nextParentSlot.clear();
        s.nextIds.clear();
        s.activeParents.clear();
        for (std::size_t bi = 0; bi < B; ++bi) {
            const std::size_t at = s.curNodes[bi];
            DequantScaleBias(s.outDots.data() + bi * chars_, outputScale_, outputBias_, s.scaleH[bi], chars_,
                             s.logits.data());
            float largest = s.logits[0];
            for (std::uint32_t r = 1; r < chars_; ++r) {
                if (s.logits[r] > largest) largest = s.logits[r];
            }
            const float logSum = largest + std::log(SumExp(s.logits.data(), chars_, largest));
            std::size_t parentSlot = SIZE_MAX;
            for (const std::size_t child : nodes[at].children) {
                nodes[child].logProbability = nodes[at].logProbability + s.logits[nodes[child].id] - logSum;
                if (!nodes[child].children.empty()) {
                    if (parentSlot == SIZE_MAX) {
                        parentSlot = s.activeParents.size();
                        s.activeParents.push_back(bi);
                    }
                    s.nextNodes.push_back(child);
                    s.nextParentSlot.push_back(parentSlot);
                    s.nextIds.push_back(nodes[child].id);
                }
            }
        }
        if (s.nextNodes.empty()) break;

        // Compute hiddenWeights_ * qH once per unique active parent (P <= B <= M).
        const std::size_t P = s.activeParents.size();
        s.qHActive.resize(P * hidden_);
        s.scaleHActive.resize(P);
        for (std::size_t pi = 0; pi < P; ++pi) {
            const std::size_t bi = s.activeParents[pi];
            std::memcpy(s.qHActive.data() + pi * hidden_, s.qH.data() + bi * hidden_, hidden_);
            s.scaleHActive[pi] = s.scaleH[bi];
        }
        s.hidDots.resize(P * gates);
        DotRowsBatch(hiddenWeights_, gates, hidden_, s.qHActive.data(), P, s.hidDots.data(), hidBias);

        const std::size_t M = s.nextNodes.size();
        s.nextH.resize(M * hidden_);
        s.nextC.resize(M * hidden_);
        for (std::size_t mi = 0; mi < M; ++mi) {
            const std::size_t ps = s.nextParentSlot[mi];
            const std::size_t p = s.activeParents[ps];
            const float* prevC = s.curC.data() + p * hidden_;
            float* dstC = s.nextC.data() + mi * hidden_;
            float* dstH = s.nextH.data() + mi * hidden_;
            const float* inRow = precomputedInput_.data() + std::size_t{s.nextIds[mi]} * gates;
            const std::int32_t* fh = s.hidDots.data() + ps * gates;
            const float sh = s.scaleHActive[ps];
            for (std::uint32_t k = 0; k < hidden_; ++k) {
                const auto g = [&](std::size_t j) {
                    return inRow[j] + hiddenScale_[j] * sh * static_cast<float>(fh[j]);
                };
                const float input = Sigmoid(g(k)), forget = Sigmoid(g(hidden_ + k));
                const float cell = std::tanh(g(2 * hidden_ + k)), output = Sigmoid(g(3 * hidden_ + k));
                dstC[k] = forget * prevC[k] + input * cell;
                dstH[k] = output * std::tanh(dstC[k]);
            }
        }
        s.curNodes.swap(s.nextNodes);
        s.curH.swap(s.nextH);
        s.curC.swap(s.nextC);
    }
    for (std::size_t si = 0; si < kana.size(); ++si) result[si] = nodes[s.ends[si]].logProbability;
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
    struct Change {
        const Span* span0{nullptr};
        const Span* span1{nullptr};
        double cost{0};
        double ngram{0};
        std::size_t kanaBegin{0}, kanaEnd{0};
        std::wstring kana;  // what replaces typedKana[kanaBegin, kanaEnd)
    };
    struct FindScratch {
        std::vector<Unit> units;
        std::wstring typedKana;
        std::vector<double> typedContribution;
        std::vector<double> typedPrefix;
        std::vector<std::size_t> keyToUnit;
        std::vector<std::uint8_t> local;
        std::wstring window;
        FlatReplaceSet seenSingle;
        std::vector<double> topDeltas;
        std::vector<std::uint8_t> allowOtherKey;
        std::vector<KeySlipEdit> edits;
        std::vector<Span> spans;
        std::vector<Change> changes;
        std::vector<std::size_t> ranked;
        std::vector<std::size_t> bestIdx;
    };
    thread_local FindScratch fs;
    auto& units = fs.units;
    units.clear();
    auto& typedKana = fs.typedKana;
    typedKana.clear();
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
    auto& typedContribution = fs.typedContribution;
    auto& typedPrefix = fs.typedPrefix;
    typedContribution.assign(typedIds.size(), 0.0);
    typedPrefix.assign(typedIds.size() + 1, 0.0);
    double typedNgram = 0;
    for (std::size_t at = 1; at < typedIds.size(); ++at) {
        typedContribution[at] = Contribution(typedIds.data(), at);
        typedNgram += typedContribution[at];
        typedPrefix[at + 1] = typedNgram;
    }
    // O(1) lookup from key offset -> romaji unit index (replaces repeated upper_bound).
    auto& keyToUnit = fs.keyToUnit;
    keyToUnit.assign(keys.size() + 1, 0);
    for (std::size_t ui = 0; ui < units.size(); ++ui) {
        const std::size_t uEnd = (ui + 1 < units.size()) ? units[ui + 1].keyBegin : (keys.size() + 1);
        for (std::size_t k = units[ui].keyBegin; k < uEnd && k <= keys.size(); ++k) keyToUnit[k] = ui;
    }

    // A change to the keys, read again only from a safe unit before it to a
    // safe unit after it, and scored only where its kana and their next
    // few differ from the typed reading's.
    const std::size_t reach = order_ - 1;
    auto& local = fs.local;
    auto& window = fs.window;
    auto& seenSingle = fs.seenSingle;
    auto& topDeltas = fs.topDeltas;
    topDeltas.clear();
    if (topDeltas.capacity() < kPairedSingles + 1) topDeltas.reserve(kPairedSingles + 1);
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
        window.append(s0->WithView());
        if (s1) {
            window.append(keys.substr(s0->end, s1->begin - s0->end));
            window.append(s1->WithView());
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
            if (!seenSingle.Insert(static_cast<std::uint32_t>(change.kanaBegin),
                                   static_cast<std::uint32_t>(change.kanaEnd), change.kana)) {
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
    auto& allowOtherKey = fs.allowOtherKey;
    allowOtherKey.assign(keys.size() + 1, 0);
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

    auto& spans = fs.spans;
    FillEdits(keys, costs, allowOtherKey, spans, fs.edits);
    // Sort cheapest edits first so deduplicating identical kana replacements
    // always retains the lowest-cost slip.
    std::stable_sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.cost < b.cost; });
    seenSingle.Reset(spans.size() / 2 + 64);
    auto& changes = fs.changes;
    changes.clear();
    if (changes.capacity() < spans.size() / 4 + kPairedSingles * kPairedSingles / 2) {
        changes.reserve(spans.size() / 4 + kPairedSingles * kPairedSingles / 2);
    }
    for (const Span& span : spans) {
        Change change;
        if (make(&span, nullptr, change)) changes.push_back(std::move(change));
    }
    const auto byScore = [&](std::size_t x, std::size_t y) {
        return changes[x].ngram - changes[x].cost > changes[y].ngram - changes[y].cost;
    };
    auto& ranked = fs.ranked;
    ranked.resize(changes.size());
    for (std::size_t i = 0; i < ranked.size(); ++i) ranked[i] = i;
    std::sort(ranked.begin(), ranked.end(), byScore);
    // Two slips: pairs of the best single edits, apart from each other.
    // When two single edits are separated by at least `reach` kana, their
    // n-gram log-prob deltas are strictly additive (O(1) exact), avoiding
    // full-sentence re-tokenization and n-gram binary searches.
    auto& bestIdx = fs.bestIdx;
    bestIdx.clear();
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
                const double combinedNgram = first->ngram + second->ngram - typedNgram;
                const double combinedCost = first->cost + second->cost;
                // Skip disjoint pairs strictly worse than the typed reading
                // itself (cannot pass kNgramGate = 3.0 or SlipGate >= 3.0).
                if (combinedNgram - combinedCost < typedNgram) continue;
                Change combined;
                combined.span0 = first->span0;
                combined.span1 = second->span0;
                combined.cost = combinedCost;
                combined.ngram = combinedNgram;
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
        for (const Span* span : usedSpans) reading.edits.push_back({span->begin, span->end, std::wstring(span->WithView())});
        std::sort(reading.edits.begin(), reading.edits.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
        out.push_back(std::move(reading));
    }
    return out;
}

}  // namespace tekito::japanese
