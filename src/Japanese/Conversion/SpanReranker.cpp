#include "Japanese/Conversion/SpanReranker.h"

#include "Foundation/NeuralMath.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <thread>
#include <tuple>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tekito::japanese {
namespace {

constexpr char kModelMagic[4] = {'T', 'K', 'S', 'P'};
constexpr char kPiecesMagic[4] = {'T', 'K', 'S', 'V'};
constexpr std::uint32_t kModelVersion = 1;
constexpr std::uint32_t kPiecesVersion = 1;
constexpr std::uint32_t kArchModernBert = 1;
constexpr std::uint32_t kFlagHasLogzHead = 1u << 0;
constexpr std::uint32_t kFlagHasDecoderBias = 1u << 1;

constexpr std::uint8_t kPieceNormal = 0;
constexpr std::uint8_t kPieceByte = 1;

constexpr std::size_t kMaxCandidates = 20;
constexpr std::size_t kMaxDiffTokens = 12;
constexpr std::size_t kMaxDiffHunks = 4;

// Exact PyTorch GELU (used only on the tiny MLM head / LogZ MLP).
inline float Gelu(float x) noexcept {
    constexpr float kInvSqrt2 = 0.70710678118654752440f;
    return 0.5f * x * (1.0f + std::erff(x * kInvSqrt2));
}

// DllMain-safe stack-scoped parallel-for over [0, count) using a single
// reusable Windows OS Threadpool work object across all encoder layers
// (calling thread participates; zero persistent threads; ~1 Create/Close per
// RunEncoderBatch instead of ~80).
struct ScopedChunkPool {
#if defined(_WIN32)
    struct Dispatch {
        void (*fn)(void*, std::size_t, std::size_t) noexcept {nullptr};
        void* ctx{nullptr};
        std::size_t count{0};
        std::size_t chunk{1};
        std::atomic<std::size_t> next{0};
    };
    Dispatch job;
    PTP_WORK work{nullptr};
    static VOID CALLBACK Worker(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_WORK) noexcept {
        auto& j = *static_cast<Dispatch*>(ctx);
        for (;;) {
            const std::size_t start = j.next.fetch_add(j.chunk, std::memory_order_relaxed);
            if (start >= j.count) break;
            const std::size_t end = std::min(start + j.chunk, j.count);
            j.fn(j.ctx, start, end);
        }
    }
    explicit ScopedChunkPool(bool enable) noexcept {
        if (enable) work = CreateThreadpoolWork(Worker, &job, nullptr);
    }
    ~ScopedChunkPool() noexcept {
        if (work) CloseThreadpoolWork(work);
    }
    ScopedChunkPool(const ScopedChunkPool&) = delete;
    ScopedChunkPool& operator=(const ScopedChunkPool&) = delete;
#else
    explicit ScopedChunkPool(bool) noexcept {}
#endif
    template <typename Fn>
    void Run(std::size_t count, std::size_t chunk, std::size_t maxWorkers, Fn&& fn) noexcept {
        if (count == 0) return;
#if defined(_WIN32)
        static const std::size_t hwCap = []() -> std::size_t {
            const unsigned hw = std::thread::hardware_concurrency();
            if (hw <= 2) return 1;
            return std::min<std::size_t>(8, std::max<std::size_t>(2, hw / 2));
        }();
        const std::size_t cap = std::min(maxWorkers, hwCap);
        const std::size_t numChunks = (count + chunk - 1) / chunk;
        if (work && cap > 1 && numChunks >= 2) {
            job.fn = [](void* c, std::size_t a, std::size_t b) noexcept { (*static_cast<Fn*>(c))(a, b); };
            job.ctx = &fn;
            job.count = count;
            job.chunk = chunk;
            job.next.store(0, std::memory_order_relaxed);
            const std::size_t workers = std::min(cap, numChunks);
            for (std::size_t t = 1; t < workers; ++t) SubmitThreadpoolWork(work);
            Worker(nullptr, &job, nullptr);
            WaitForThreadpoolWorkCallbacks(work, FALSE);
            return;
        }
#endif
        fn(0, count);
    }
};

// Split-half RoPE (ModernBERT rotate_half): pairs (j, j + headDim / 2).
inline void ApplySplitHalfRope(float* vec, std::uint32_t heads, std::uint32_t headDim, const float* cosRow,
                               const float* sinRow) noexcept {
    const std::uint32_t half = headDim / 2;
    for (std::uint32_t h = 0; h < heads; ++h) {
        float* head = vec + std::size_t{h} * headDim;
        for (std::uint32_t j = 0; j < half; ++j) {
            const float x0 = head[j];
            const float x1 = head[j + half];
            const float c = cosRow[j];
            const float s = sinRow[j];
            head[j] = x0 * c - x1 * s;
            head[j + half] = x1 * c + x0 * s;
        }
    }
}

// Converts UTF-16 to UTF-8 with Metaspace (prepend_scheme='never'):
// replaces ASCII ' ' (0x20) with U+2581 (▁ = E2 96 81).
std::string ToMetaspaceUtf8(std::wstring_view text) {
    std::string out;
    out.reserve(text.size() * 3);
    for (std::size_t i = 0; i < text.size(); ++i) {
        char32_t cp = text[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | (text[i + 1] - 0xDC00));
            ++i;
        }
        if (cp == U' ') {
            out.push_back(static_cast<char>(0xE2));
            out.push_back(static_cast<char>(0x96));
            out.push_back(static_cast<char>(0x81));
        } else if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

inline std::size_t Utf8CharLen(unsigned char lead) noexcept {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

int ParseHexBytePiece(std::string_view piece) noexcept {
    if (piece.size() != 6 || piece.substr(0, 3) != "<0x" || piece[5] != '>') return -1;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    const int hi = hex(piece[3]);
    const int lo = hex(piece[4]);
    return (hi >= 0 && lo >= 0) ? (hi * 16 + lo) : -1;
}

struct DiffHunk {
    std::size_t aStart{0};
    std::size_t aEnd{0};
    std::size_t bStart{0};
    std::size_t bEnd{0};
};

// Multi-hunk LCS diff alignment between token sequences `a` and `b`.
// Splits separated edits across unchanged anchors (`>= 2` tokens normally,
// falling back to `>= 1` only when a single hunk would otherwise exceed
// `kMaxDiffTokens`), guaranteeing every emitted hunk is non-empty on both sides.
// Single-hunk diffs are identical to minimal common-prefix/common-suffix diffing.
std::vector<DiffHunk> ExtractDiffHunks(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
    const std::size_t minLen = std::min(a.size(), b.size());
    std::size_t p = 0;
    while (p < minLen && a[p] == b[p]) ++p;
    std::size_t s = 0;
    while (s < minLen - p && a[a.size() - 1 - s] == b[b.size() - 1 - s]) ++s;
    const std::size_t aEnd = a.size() - s;
    const std::size_t bEnd = b.size() - s;
    const std::size_t m = aEnd - p;
    const std::size_t n = bEnd - p;
    if (m == 0 || n == 0) return {};

    // Fast path: too short for 2 non-empty hunks separated by >= 1 anchor token,
    // or too large for LCS DP.
    if (m < 3 || n < 3 || m * n > 16384) {
        return {{p, aEnd, p, bEnd}};
    }

    // Bottom-up LCS length table on a[p..aEnd) x b[p..bEnd).
    const std::size_t stride = n + 1;
    std::vector<std::uint16_t> dp((m + 1) * stride, 0);
    for (std::size_t i = m; i-- > 0;) {
        const std::uint32_t tokA = a[p + i];
        std::uint16_t* row = dp.data() + i * stride;
        const std::uint16_t* nextRow = dp.data() + (i + 1) * stride;
        for (std::size_t j = n; j-- > 0;) {
            if (tokA == b[p + j]) {
                row[j] = static_cast<std::uint16_t>(1 + nextRow[j + 1]);
            } else {
                row[j] = std::max(nextRow[j], row[j + 1]);
            }
        }
    }
    if (dp[0] == 0) return {{p, aEnd, p, bEnd}};

    struct Anchor {
        std::size_t aStart;
        std::size_t bStart;
        std::size_t len;
    };
    std::vector<Anchor> anchors;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < m && j < n) {
        if (a[p + i] == b[p + j] && dp[i * stride + j] == 1 + dp[(i + 1) * stride + (j + 1)]) {
            const std::size_t a0 = p + i;
            const std::size_t b0 = p + j;
            std::size_t len = 0;
            while (i < m && j < n && a[p + i] == b[p + j] &&
                   dp[i * stride + j] == 1 + dp[(i + 1) * stride + (j + 1)]) {
                ++i;
                ++j;
                ++len;
            }
            anchors.push_back({a0, b0, len});
        } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
            ++i;
        } else {
            ++j;
        }
    }

    auto buildHunks = [&](std::size_t minAnchor) {
        std::vector<DiffHunk> out;
        std::size_t curA = p;
        std::size_t curB = p;
        for (const auto& anc : anchors) {
            if (anc.len < minAnchor) continue;
            if (anc.aStart > curA && anc.bStart > curB && anc.aStart + anc.len < aEnd &&
                anc.bStart + anc.len < bEnd) {
                out.push_back({curA, anc.aStart, curB, anc.bStart});
                curA = anc.aStart + anc.len;
                curB = anc.bStart + anc.len;
            }
        }
        out.push_back({curA, aEnd, curB, bEnd});
        return out;
    };

    auto hunks = buildHunks(2);
    const bool anyTooLong = std::any_of(hunks.begin(), hunks.end(), [](const DiffHunk& h) {
        return (h.aEnd - h.aStart) > kMaxDiffTokens || (h.bEnd - h.bStart) > kMaxDiffTokens;
    });
    if (anyTooLong) {
        hunks = buildHunks(1);
    }
    return hunks;
}

}  // namespace

struct SpanReranker::Scratch {
    std::vector<float> hidden;     // [T * d]
    std::vector<float> normed;     // [T * d]
    std::vector<std::int8_t> qAct; // [T * max(d, ffn)]
    std::vector<float> actScale;   // [T]
    std::vector<std::int32_t> dots; // [T * max(3*d, 2*ffn)]
    std::vector<float> q;          // [T * d]
    std::vector<float> k;          // [T * d]
    std::vector<float> v;          // [T * d]
    std::vector<float> attnOut;    // [T * d]
    std::vector<std::uint32_t> tokPos; // [T] position within its query
    std::vector<float> maskNorm;   // [d]
    std::vector<std::int8_t> qMask; // [d]
    std::vector<std::int32_t> headDots; // [d]
    std::vector<float> headPre;    // [d]
    std::vector<float> logzMid;    // [logzMid_]
    std::vector<std::int32_t> vocabDots; // [vocab_] (exact softmax fallback only)
    std::vector<float> vocabLogits;      // [vocab_] (exact softmax fallback only)
};

SpanReranker::SpanReranker() = default;
SpanReranker::~SpanReranker() = default;

void SpanReranker::Close() noexcept {
    open_ = false;
    modelFile_.Close();
    piecesFile_.Close();
    encoderLayers_.clear();
    tokEmbBias_.clear();
    headDenseBias_.clear();
    globalCos_.clear();
    globalSin_.clear();
    localCos_.clear();
    localSin_.clear();
    pieces_.clear();
    byteIds_.fill(0);
    maxPieceBytes_ = 0;
    vocab_ = 0;
    hidden_ = 0;
    layers_ = 0;
    heads_ = 0;
    headDim_ = 0;
    ffn_ = 0;
}

bool SpanReranker::Open(const std::filesystem::path& packDirectory) {
    Close();
    if (!OpenModel(packDirectory / L"model.bin")) {
        Close();
        return false;
    }
    if (!OpenPieces(packDirectory / L"pieces.bin")) {
        Close();
        return false;
    }
    open_ = true;
    return true;
}

bool SpanReranker::OpenModel(const std::filesystem::path& modelPath) {
    if (!modelFile_.Open(modelPath)) return false;
    const std::uint8_t* data = modelFile_.Data();
    const std::size_t size = modelFile_.Size();
    std::size_t at = 0;
    const auto read = [&](void* out, std::size_t bytes) -> bool {
        if (bytes > size - at) return false;
        std::memcpy(out, data + at, bytes);
        at += bytes;
        return true;
    };

    char magic[4]{};
    std::uint32_t version = 0;
    std::uint32_t ihdr[16]{};
    float fhdr[8]{};
    if (!read(magic, 4) || std::memcmp(magic, kModelMagic, 4) != 0) return false;
    if (!read(&version, 4) || version != kModelVersion) return false;
    if (!read(ihdr, sizeof(ihdr)) || !read(fhdr, sizeof(fhdr))) return false;

    const std::uint32_t arch = ihdr[0];
    const std::uint32_t flags = ihdr[1];
    const std::uint32_t vocab = ihdr[2];
    const std::uint32_t hidden = ihdr[3];
    const std::uint32_t layers = ihdr[4];
    const std::uint32_t heads = ihdr[5];
    const std::uint32_t ffn = ihdr[6];
    const std::uint32_t globalEvery = ihdr[7];
    const std::uint32_t localWindow = ihdr[8];
    const std::uint32_t maxSeqLen = ihdr[9];
    const std::uint32_t maxCtxChars = ihdr[10];
    const std::uint32_t logzMid = ihdr[11];
    const std::uint32_t clsId = ihdr[12];
    const std::uint32_t sepId = ihdr[13];
    const std::uint32_t maskId = ihdr[14];
    const std::uint32_t unkId = ihdr[15];

    if (arch != kArchModernBert || vocab == 0 || vocab > (1u << 24) || hidden == 0 || hidden > 4096 ||
        hidden % 16 != 0 || layers == 0 || layers > 64 || heads == 0 || hidden % heads != 0 || ffn == 0 ||
        ffn > 16384 || ffn % 16 != 0 || maxSeqLen == 0 || maxSeqLen > 4096 || clsId >= vocab || sepId >= vocab ||
        maskId >= vocab || unkId >= vocab) {
        return false;
    }
    const std::uint32_t headDim = hidden / heads;
    if (headDim % 2 != 0) return false;

    const bool hasLogz = (flags & kFlagHasLogzHead) != 0;
    const bool hasDecBias = (flags & kFlagHasDecoderBias) != 0;
    if (hasLogz && (logzMid == 0 || logzMid > 2048)) return false;

    bool cut = false;
    const auto section = [&](std::size_t bytes) -> const std::uint8_t* {
        at = (at + 63) / 64 * 64;
        if (cut || at > size || bytes > size - at) {
            cut = true;
            return nullptr;
        }
        const std::uint8_t* ptr = data + at;
        at += bytes;
        return ptr;
    };

    const auto* tokEmb = reinterpret_cast<const std::int8_t*>(section(std::size_t{vocab} * hidden));
    const auto* tokEmbScale = reinterpret_cast<const float*>(section(std::size_t{vocab} * sizeof(float)));
    const auto* embNorm = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));

    std::vector<Layer> parsedLayers(layers);
    const std::size_t qkvRows = 3 * std::size_t{hidden};
    const std::size_t wiRows = 2 * std::size_t{ffn};
    for (std::uint32_t l = 0; l < layers; ++l) {
        auto& layer = parsedLayers[l];
        layer.isGlobal = (globalEvery == 0) || (l % globalEvery == 0);
        if (l > 0) {
            layer.attnNorm = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
        }
        layer.wqkv = reinterpret_cast<const std::int8_t*>(section(qkvRows * hidden));
        layer.wqkvScale = reinterpret_cast<const float*>(section(qkvRows * sizeof(float)));
        layer.wo = reinterpret_cast<const std::int8_t*>(section(std::size_t{hidden} * hidden));
        layer.woScale = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
        layer.mlpNorm = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
        layer.wi = reinterpret_cast<const std::int8_t*>(section(wiRows * hidden));
        layer.wiScale = reinterpret_cast<const float*>(section(wiRows * sizeof(float)));
        layer.wdown = reinterpret_cast<const std::int8_t*>(section(std::size_t{hidden} * ffn));
        layer.wdownScale = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
    }

    const auto* finalNorm = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
    const auto* headDense = reinterpret_cast<const std::int8_t*>(section(std::size_t{hidden} * hidden));
    const auto* headDenseScale = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));
    const auto* headNorm = reinterpret_cast<const float*>(section(std::size_t{hidden} * sizeof(float)));

    const float* decoderBias =
        hasDecBias ? reinterpret_cast<const float*>(section(std::size_t{vocab} * sizeof(float))) : nullptr;
    const float* logzW1 = nullptr;
    const float* logzB1 = nullptr;
    const float* logzW2 = nullptr;
    const float* logzB2 = nullptr;
    if (hasLogz) {
        logzW1 = reinterpret_cast<const float*>(section(std::size_t{logzMid} * hidden * sizeof(float)));
        logzB1 = reinterpret_cast<const float*>(section(std::size_t{logzMid} * sizeof(float)));
        logzW2 = reinterpret_cast<const float*>(section(std::size_t{logzMid} * sizeof(float)));
        logzB2 = reinterpret_cast<const float*>(section(sizeof(float)));
    }

    if (cut || !headNorm || at != size) return false;

    vocab_ = vocab;
    hidden_ = hidden;
    layers_ = layers;
    heads_ = heads;
    headDim_ = headDim;
    ffn_ = ffn;
    globalEvery_ = globalEvery;
    localWindow_ = localWindow;
    maxSeqLen_ = maxSeqLen;
    maxCtxChars_ = maxCtxChars;
    logzMid_ = logzMid;
    clsId_ = clsId;
    sepId_ = sepId;
    maskId_ = maskId;
    unkId_ = unkId;
    hasLogzHead_ = hasLogz;
    hasDecoderBias_ = hasDecBias;

    normEps_ = fhdr[0] > 0.0f ? fhdr[0] : 1e-5f;
    globalRopeTheta_ = fhdr[1] > 0.0f ? fhdr[1] : 160000.0f;
    localRopeTheta_ = fhdr[2] > 0.0f ? fhdr[2] : 10000.0f;
    blendWeight_ = fhdr[3];
    escalateMargin_ = fhdr[4];
    // Large models (e.g. 310m, hidden >= 768) keep symmetric chain-rule scoring
    // (avoiding the ~3pt R2L drop on mid-sentence context) while using Top-4 /
    // 4.5-nat pruning, 128-char context, a 10-query cap, and gentler CAD so
    // latency stays bounded and context never over-shoots.
    if (hidden_ >= 768) {
        scoringMode_ = SpanScoringMode::Symmetric;
        maxCandidates_ = 4;
        candidateScoreCap_ = 4.5f;
        maxCtxChars_ = std::min<std::uint32_t>(maxCtxChars_, 128u);
        maxQueries_ = 10;
        cadBeta_ = 0.45f;
        cadCap_ = 3.0f;
    } else {
        scoringMode_ = SpanScoringMode::Symmetric;
        maxCandidates_ = 6;
        candidateScoreCap_ = 6.0f;
        maxQueries_ = 16;
        cadBeta_ = 1.3f;
        cadCap_ = 4.5f;
    }

    tokEmb_ = tokEmb;
    tokEmbScale_ = tokEmbScale;
    embNorm_ = embNorm;
    finalNorm_ = finalNorm;
    headDense_ = headDense;
    headDenseScale_ = headDenseScale;
    headNorm_ = headNorm;
    decoderBias_ = decoderBias;
    logzW1_ = logzW1;
    logzB1_ = logzB1;
    logzW2_ = logzW2;
    logzB2_ = logzB2;

    if (CurrentSimd() == Simd::AvxVnni) {
        for (auto& layer : parsedLayers) {
            ComputeRowBias(layer.wqkv, qkvRows, hidden_, layer.wqkvBias);
            ComputeRowBias(layer.wo, hidden_, hidden_, layer.woBias);
            ComputeRowBias(layer.wi, wiRows, hidden_, layer.wiBias);
            ComputeRowBias(layer.wdown, hidden_, ffn_, layer.wdownBias);
        }
        ComputeRowBias(headDense_, hidden_, hidden_, headDenseBias_);
        if (!hasLogzHead_) {
            ComputeRowBias(tokEmb_, vocab_, hidden_, tokEmbBias_);
        }
    }
    encoderLayers_ = std::move(parsedLayers);

    // Precompute global & local RoPE tables.
    const std::uint32_t half = headDim_ / 2;
    globalCos_.resize(std::size_t{maxSeqLen_} * half);
    globalSin_.resize(std::size_t{maxSeqLen_} * half);
    localCos_.resize(std::size_t{maxSeqLen_} * half);
    localSin_.resize(std::size_t{maxSeqLen_} * half);
    for (std::uint32_t p = 0; p < maxSeqLen_; ++p) {
        for (std::uint32_t j = 0; j < half; ++j) {
            const double expVal = 2.0 * static_cast<double>(j) / static_cast<double>(headDim_);
            const double ga = static_cast<double>(p) / std::pow(static_cast<double>(globalRopeTheta_), expVal);
            const double la = static_cast<double>(p) / std::pow(static_cast<double>(localRopeTheta_), expVal);
            globalCos_[std::size_t{p} * half + j] = static_cast<float>(std::cos(ga));
            globalSin_[std::size_t{p} * half + j] = static_cast<float>(std::sin(ga));
            localCos_[std::size_t{p} * half + j] = static_cast<float>(std::cos(la));
            localSin_[std::size_t{p} * half + j] = static_cast<float>(std::sin(la));
        }
    }
    return true;
}

bool SpanReranker::OpenPieces(const std::filesystem::path& piecesPath) {
    if (!piecesFile_.Open(piecesPath)) return false;
    const std::uint8_t* data = piecesFile_.Data();
    const std::size_t size = piecesFile_.Size();
    if (size < 20) return false;
    if (std::memcmp(data, kPiecesMagic, 4) != 0) return false;
    std::uint32_t hdr[4]{};
    std::memcpy(hdr, data + 4, sizeof(hdr));
    const std::uint32_t version = hdr[0];
    const std::uint32_t vocab = hdr[1];
    const std::uint32_t unkId = hdr[2];
    const std::uint32_t strBytes = hdr[3];
    if (version != kPiecesVersion || vocab != vocab_ || unkId >= vocab) return false;
    const std::size_t entriesBytes = std::size_t{vocab} * 12;
    if (20 + entriesBytes + strBytes != size) return false;

    const std::uint8_t* entries = data + 20;
    const char* strings = reinterpret_cast<const char*>(entries + entriesBytes);

    pieces_.clear();
    pieces_.reserve(vocab);
    byteIds_.fill(unkId_);
    byteIdMin_ = 0xFFFFFFFFu;
    byteIdMask_.clear();
    std::uint32_t byteIdMax = 0;
    bool hasByteIds = false;
    maxPieceBytes_ = 0;

    for (std::uint32_t id = 0; id < vocab; ++id) {
        const std::uint8_t* e = entries + std::size_t{id} * 12;
        std::uint32_t offset = 0;
        std::uint16_t len = 0;
        const std::uint8_t kind = e[6];
        float score = 0.0f;
        std::memcpy(&offset, e, 4);
        std::memcpy(&len, e + 4, 2);
        std::memcpy(&score, e + 8, 4);
        if (std::size_t{offset} + len > strBytes) return false;
        const std::string_view piece(strings + offset, len);
        if (kind == kPieceByte) {
            const int b = ParseHexBytePiece(piece);
            if (b >= 0 && b < 256) {
                byteIds_[static_cast<std::size_t>(b)] = id;
                if (id < byteIdMin_) byteIdMin_ = id;
                if (id > byteIdMax) byteIdMax = id;
                hasByteIds = true;
            }
        } else if (kind == kPieceNormal && !piece.empty()) {
            pieces_.emplace(piece, PieceInfo{id, score});
            if (piece.size() > maxPieceBytes_) maxPieceBytes_ = piece.size();
        }
    }
    if (hasByteIds && byteIdMax >= byteIdMin_) {
        byteIdMask_.assign(static_cast<std::size_t>(byteIdMax - byteIdMin_) + 1u, 0);
        for (const std::uint32_t bid : byteIds_) {
            if (bid >= byteIdMin_ && bid <= byteIdMax) {
                byteIdMask_[static_cast<std::size_t>(bid - byteIdMin_)] = 1;
            }
        }
    }
    return true;
}

std::vector<std::uint32_t> SpanReranker::Tokenize(std::wstring_view text) const {
    if (!open_ || text.empty()) return {};
    const std::string utf8 = ToMetaspaceUtf8(text);
    const std::size_t n = utf8.size();
    if (n == 0) return {};

    // Unigram Viterbi DP over UTF-8 byte offsets.
    constexpr double kNegInf = -std::numeric_limits<double>::infinity();
    constexpr double kByteFallbackPenalty = -100.0;
    struct Node {
        double score;
        std::size_t from;
        std::uint32_t id;
        bool byteFallback;
    };
    std::vector<Node> best(n + 1, Node{kNegInf, 0, 0, false});
    best[0].score = 0.0;

    for (std::size_t i = 0; i < n; ++i) {
        if (best[i].score == kNegInf) continue;
        bool matchedAny = false;
        const std::size_t limit = std::min(n - i, maxPieceBytes_);
        for (std::size_t len = 1; len <= limit; ++len) {
            // Only test pieces ending at a UTF-8 code-point boundary.
            if (i + len < n && (static_cast<unsigned char>(utf8[i + len]) & 0xC0) == 0x80) continue;
            const auto it = pieces_.find(std::string_view(utf8.data() + i, len));
            if (it == pieces_.end()) continue;
            matchedAny = true;
            const double cand = best[i].score + static_cast<double>(it->second.score);
            if (cand > best[i + len].score) {
                best[i + len] = {cand, i, it->second.id, false};
            }
        }
        if (!matchedAny) {
            const std::size_t clen = std::min(Utf8CharLen(static_cast<unsigned char>(utf8[i])), n - i);
            const double cand = best[i].score + kByteFallbackPenalty;
            if (cand > best[i + clen].score) {
                best[i + clen] = {cand, i, unkId_, true};
            }
        }
    }

    // Backtrack segments, expanding byte fallback characters into <0xXX> IDs.
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    std::vector<std::uint32_t> segIds;
    std::vector<bool> segFallback;
    for (std::size_t pos = n; pos > 0;) {
        const auto& node = best[pos];
        if (node.score == kNegInf) break;
        spans.emplace_back(node.from, pos);
        segIds.push_back(node.id);
        segFallback.push_back(node.byteFallback);
        pos = node.from;
    }

    std::vector<std::uint32_t> ids;
    ids.reserve(spans.size() + 4);
    for (std::size_t k = spans.size(); k-- > 0;) {
        if (segFallback[k]) {
            for (std::size_t b = spans[k].first; b < spans[k].second; ++b) {
                ids.push_back(byteIds_[static_cast<unsigned char>(utf8[b])]);
            }
        } else {
            ids.push_back(segIds[k]);
        }
    }
    return ids;
}

float SpanReranker::TokenLogit(std::span<const float> headVec, std::uint32_t tokenId) const noexcept {
    if (!open_ || tokenId >= vocab_ || headVec.size() != hidden_) return 0.0f;
    const std::int8_t* row = tokEmb_ + std::size_t{tokenId} * hidden_;
    float val = DotFloatInt8(headVec.data(), row, hidden_) * tokEmbScale_[tokenId];
    if (decoderBias_) val += decoderBias_[tokenId];
    return val;
}

void SpanReranker::RunEncoderBatch(std::span<const QuerySpec> batch, Scratch& s,
                                   std::vector<std::vector<MaskEval>>& out) const {
    const std::size_t B = batch.size();
    out.resize(B);
    if (B == 0) return;

    std::vector<std::size_t> qOff(B, 0);
    std::vector<std::size_t> qLen(B, 0);
    std::size_t totalT = 0;
    std::size_t maxT = 0;
    for (std::size_t b = 0; b < B; ++b) {
        const std::size_t len = std::min<std::size_t>(batch[b].inputIds.size(), maxSeqLen_);
        qOff[b] = totalT;
        qLen[b] = len;
        totalT += len;
        if (len > maxT) maxT = len;
    }
    if (totalT == 0) return;

    const std::size_t d = hidden_;
    const std::size_t ffn = ffn_;
    const std::size_t qkvRows = 3 * d;
    const std::size_t wiRows = 2 * ffn;
    const std::uint32_t halfHead = headDim_ / 2;
    const float invSqrtHead = 1.0f / std::sqrt(static_cast<float>(headDim_));
    const std::size_t halfWin = localWindow_ / 2;

    s.hidden.resize(totalT * d);
    s.normed.resize(totalT * d);
    s.qAct.resize(totalT * std::max(d, ffn));
    s.actScale.resize(totalT);
    s.dots.resize(totalT * std::max(qkvRows, wiRows));
    s.q.resize(totalT * d);
    s.k.resize(totalT * d);
    s.v.resize(totalT * d);
    s.attnOut.resize(totalT * d);
    s.tokPos.resize(totalT);

    // 1. Embeddings + embeddings.norm + initial QKV quantization packed across all queries (zero padding!)
    const bool layer0NeedsAttnNorm = layers_ > 0 && encoderLayers_[0].attnNorm != nullptr;
    for (std::size_t b = 0; b < B; ++b) {
        const auto ids = batch[b].inputIds;
        const std::size_t base = qOff[b];
        for (std::size_t t = 0; t < qLen[b]; ++t) {
            const std::size_t gt = base + t;
            s.tokPos[gt] = static_cast<std::uint32_t>(t);
            const std::uint32_t tid = ids[t] < vocab_ ? ids[t] : unkId_;
            const std::int8_t* row = tokEmb_ + std::size_t{tid} * d;
            const float sc = tokEmbScale_[tid];
            float* dst = s.normed.data() + gt * d;
            for (std::size_t j = 0; j < d; ++j) dst[j] = static_cast<float>(row[j]) * sc;
            float* hid = s.hidden.data() + gt * d;
            tekito::LayerNormNoBias(dst, embNorm_, d, normEps_, hid);
            if (!layer0NeedsAttnNorm) {
                s.actScale[gt] = Quantize(hid, d, s.qAct.data() + gt * d);
            }
        }
    }

    const std::size_t tokChunk = (d >= 768) ? 8 : 16;
    const std::size_t parTokWorkers = (totalT * d >= 49152) ? 8 : 1;
    const std::size_t totalHeads = B * heads_;
    const std::size_t attnChunk = (totalHeads >= 24) ? 2 : 1;
    const std::size_t attnWorkers = (totalT >= 48 && totalHeads >= 8) ? 8 : 1;
    ScopedChunkPool pool(parTokWorkers > 1 || attnWorkers > 1);

    // 2. Encoder layers: each layer's weights are streamed from memory ONCE for all B queries!
    for (std::uint32_t l = 0; l < layers_; ++l) {
        const auto& layer = encoderLayers_[l];
        if (l == 0 && layer.attnNorm) {
            pool.Run(totalT, tokChunk, parTokWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
                for (std::size_t t = t0; t < t1; ++t) {
                    float* norm = s.normed.data() + t * d;
                    tekito::LayerNormNoBias(s.hidden.data() + t * d, layer.attnNorm, d, normEps_, norm);
                    s.actScale[t] = Quantize(norm, d, s.qAct.data() + t * d);
                }
            });
        }

        // Batched QKV projection across all totalT tokens
        DotRowsBatch(layer.wqkv, qkvRows, d, s.qAct.data(), totalT, s.dots.data(),
                     layer.wqkvBias.empty() ? nullptr : layer.wqkvBias.data());

        // Fused Dequant + Split-Half RoPE across tokens
        const float* cosTable = layer.isGlobal ? globalCos_.data() : localCos_.data();
        const float* sinTable = layer.isGlobal ? globalSin_.data() : localSin_.data();
        pool.Run(totalT, tokChunk, parTokWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
            for (std::size_t gt = t0; gt < t1; ++gt) {
                const std::size_t pos = s.tokPos[gt];
                const std::int32_t* tdots = s.dots.data() + gt * qkvRows;
                const float asc = s.actScale[gt];
                float* qPtr = s.q.data() + gt * d;
                float* kPtr = s.k.data() + gt * d;
                float* vPtr = s.v.data() + gt * d;
                DequantScale(tdots, layer.wqkvScale, asc, d, qPtr);
                DequantScale(tdots + d, layer.wqkvScale + d, asc, d, kPtr);
                DequantScale(tdots + 2 * d, layer.wqkvScale + 2 * d, asc, d, vPtr);
                ApplySplitHalfRope(qPtr, heads_, headDim_, cosTable + pos * halfHead, sinTable + pos * halfHead);
                ApplySplitHalfRope(kPtr, heads_, headDim_, cosTable + pos * halfHead, sinTable + pos * halfHead);
            }
        });

        // Parallel per-(query, head) bidirectional multi-head attention (global or sliding window)
        pool.Run(totalHeads, attnChunk, attnWorkers, [&](std::size_t item0, std::size_t item1) noexcept {
            thread_local std::vector<float> tlsScores;
            if (tlsScores.size() < maxT) tlsScores.resize(maxT);
            for (std::size_t item = item0; item < item1; ++item) {
                const std::size_t b = item / heads_;
                const std::uint32_t h = static_cast<std::uint32_t>(item % heads_);
                const std::size_t base = qOff[b];
                const std::size_t T = qLen[b];
                const std::size_t hOff = std::size_t{h} * headDim_;
                for (std::size_t i = 0; i < T; ++i) {
                    const std::size_t j0 = layer.isGlobal ? 0 : (i > halfWin ? i - halfWin : 0);
                    const std::size_t j1 = layer.isGlobal ? T : std::min(T, i + halfWin + 1);
                    const std::size_t spanLen = j1 - j0;
                    const float* qVec = s.q.data() + (base + i) * d + hOff;
                    float maxScore = -std::numeric_limits<float>::infinity();
                    for (std::size_t j = j0; j < j1; ++j) {
                        const float sc = DotFloat(qVec, s.k.data() + (base + j) * d + hOff, headDim_) * invSqrtHead;
                        tlsScores[j - j0] = sc;
                        if (sc > maxScore) maxScore = sc;
                    }
                    SoftmaxInPlace(tlsScores.data(), spanLen, maxScore);
                    float* outVec = s.attnOut.data() + (base + i) * d + hOff;
                    std::memset(outVec, 0, headDim_ * sizeof(float));
                    for (std::size_t j = j0; j < j1; ++j) {
                        AddScaledFloat(outVec, s.v.data() + (base + j) * d + hOff, tlsScores[j - j0], headDim_);
                    }
                }
            }
        });

        // Quantize attention output + batched output projection
        const std::size_t qAttnWorkers = (totalT * d >= 65536) ? parTokWorkers : 1;
        pool.Run(totalT, tokChunk, qAttnWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
            for (std::size_t t = t0; t < t1; ++t) {
                s.actScale[t] = Quantize(s.attnOut.data() + t * d, d, s.qAct.data() + t * d);
            }
        });
        DotRowsBatch(layer.wo, d, d, s.qAct.data(), totalT, s.dots.data(),
                     layer.woBias.empty() ? nullptr : layer.woBias.data());

        // Fused Wo residual add + MLP LayerNorm + Wi input quantization
        pool.Run(totalT, tokChunk, parTokWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
            for (std::size_t t = t0; t < t1; ++t) {
                float* hid = s.hidden.data() + t * d;
                float* norm = s.normed.data() + t * d;
                DequantAdd(s.dots.data() + t * d, layer.woScale, s.actScale[t], d, hid);
                tekito::LayerNormNoBias(hid, layer.mlpNorm, d, normEps_, norm);
                s.actScale[t] = Quantize(norm, d, s.qAct.data() + t * d);
            }
        });

        // Batched MLP Wi -> L1-fused AVX2 GeGLU + Quantize -> Batched Wdown
        DotRowsBatch(layer.wi, wiRows, d, s.qAct.data(), totalT, s.dots.data(),
                     layer.wiBias.empty() ? nullptr : layer.wiBias.data());
        pool.Run(totalT, tokChunk, parTokWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
            thread_local std::vector<float> tlsFfn;
            if (tlsFfn.size() < ffn) tlsFfn.resize(ffn);
            for (std::size_t t = t0; t < t1; ++t) {
                GeGluDequant(s.dots.data() + t * wiRows, layer.wiScale, s.actScale[t], ffn, tlsFfn.data());
                s.actScale[t] = Quantize(tlsFfn.data(), ffn, s.qAct.data() + t * ffn);
            }
        });
        DotRowsBatch(layer.wdown, d, ffn, s.qAct.data(), totalT, s.dots.data(),
                     layer.wdownBias.empty() ? nullptr : layer.wdownBias.data());

        // Fused Wdown residual add + next layer's AttnNorm + QKV input quantization
        const float* nextAttnNorm = (l + 1 < layers_) ? encoderLayers_[l + 1].attnNorm : nullptr;
        const bool prepNext = (l + 1 < layers_);
        pool.Run(totalT, tokChunk, parTokWorkers, [&](std::size_t t0, std::size_t t1) noexcept {
            for (std::size_t t = t0; t < t1; ++t) {
                float* hid = s.hidden.data() + t * d;
                DequantAdd(s.dots.data() + t * d, layer.wdownScale, s.actScale[t], d, hid);
                if (prepNext) {
                    if (nextAttnNorm) {
                        float* norm = s.normed.data() + t * d;
                        tekito::LayerNormNoBias(hid, nextAttnNorm, d, normEps_, norm);
                        s.actScale[t] = Quantize(norm, d, s.qAct.data() + t * d);
                    } else {
                        s.actScale[t] = Quantize(hid, d, s.qAct.data() + t * d);
                    }
                }
            }
        });
    }

    // 3. MLM Head ONLY on requested mask positions across all queries
    s.maskNorm.resize(d);
    s.qMask.resize(d);
    s.headDots.resize(d);
    s.headPre.resize(d);
    if (hasLogzHead_) {
        s.logzMid.resize(logzMid_);
    } else {
        s.vocabDots.resize(vocab_);
        s.vocabLogits.resize(vocab_);
    }

    for (std::size_t b = 0; b < B; ++b) {
        const auto mpos = batch[b].maskPositions;
        const std::size_t base = qOff[b];
        const std::size_t T = qLen[b];
        out[b].resize(mpos.size());
        for (std::size_t mi = 0; mi < mpos.size(); ++mi) {
            const std::uint32_t pos = mpos[mi];
            auto& eval = out[b][mi];
            eval.head.assign(d, 0.0f);
            eval.logZ = 0.0f;
            if (pos >= T) continue;

            tekito::LayerNormNoBias(s.hidden.data() + (base + pos) * d, finalNorm_, d, normEps_, s.maskNorm.data());
            const float mScale = Quantize(s.maskNorm.data(), d, s.qMask.data());
            DotRows(headDense_, d, d, s.qMask.data(), s.headDots.data(),
                    headDenseBias_.empty() ? nullptr : headDenseBias_.data());
            for (std::size_t j = 0; j < d; ++j) {
                s.headPre[j] = Gelu(static_cast<float>(s.headDots[j]) * headDenseScale_[j] * mScale);
            }
            tekito::LayerNormNoBias(s.headPre.data(), headNorm_, d, normEps_, eval.head.data());

            if (hasLogzHead_) {
                DotRowsFloat(logzW1_, logzMid_, d, eval.head.data(), logzB1_, s.logzMid.data());
                for (std::size_t j = 0; j < logzMid_; ++j) s.logzMid[j] = Gelu(s.logzMid[j]);
                eval.logZ = DotFloat(logzW2_, s.logzMid.data(), logzMid_) + logzB2_[0];
            } else {
                const float hScale = Quantize(eval.head.data(), d, s.qMask.data());
                DotRows(tokEmb_, vocab_, d, s.qMask.data(), s.vocabDots.data(),
                        tokEmbBias_.empty() ? nullptr : tokEmbBias_.data());
                float maxLogit = -std::numeric_limits<float>::infinity();
                for (std::uint32_t v = 0; v < vocab_; ++v) {
                    float lg = static_cast<float>(s.vocabDots[v]) * tokEmbScale_[v] * hScale;
                    if (decoderBias_) lg += decoderBias_[v];
                    s.vocabLogits[v] = lg;
                    if (lg > maxLogit) maxLogit = lg;
                }
                const float sumExp = SumExp(s.vocabLogits.data(), vocab_, maxLogit);
                eval.logZ = maxLogit + std::log(sumExp);
            }
        }
    }
}

std::vector<SpanReranker::MaskEval> SpanReranker::EvaluateMasked(std::span<const std::uint32_t> inputIds,
                                                                 std::span<const std::uint32_t> maskPositions) const {
    if (!open_ || inputIds.empty() || maskPositions.empty()) return {};
    thread_local Scratch scratch;
    const QuerySpec spec{inputIds, maskPositions};
    std::vector<std::vector<MaskEval>> batchOut;
    RunEncoderBatch(std::span<const QuerySpec>(&spec, 1), scratch, batchOut);
    return batchOut.empty() ? std::vector<MaskEval>{} : std::move(batchOut[0]);
}

SpanRerankOutput SpanReranker::ScoreCandidates(std::span<const std::wstring> candidates,
                                               std::wstring_view context) const {
    SpanRerankOutput result;
    const std::size_t K = std::min(candidates.size(), kMaxCandidates);
    result.scores.assign(candidates.size(), 0.0);
    if (!open_ || K < 2) return result;

    // Tail of preceding context (last maxCtxChars_ UTF-16 code units).
    const std::wstring_view ctxTail =
        context.size() > maxCtxChars_ ? context.substr(context.size() - maxCtxChars_) : context;

    std::vector<std::vector<std::uint32_t>> fulls(K);
    std::wstring buf;
    for (std::size_t k = 0; k < K; ++k) {
        buf.assign(ctxTail);
        buf.append(candidates[k]);
        fulls[k] = Tokenize(buf);
    }
    const auto& base = fulls[0];
    if (base.empty()) return result;

    // Deduplicate encoder queries by exact input token sequence (so L2R and R2L
    // first steps on multi-token spans share a single transformer forward pass!).
    // Skip CAD on very long target sentences (> 36 chars), which already carry
    // strong internal context and would otherwise inflate p95 batch latency.
    const bool useCad = cadBeta_ > 0.0f && ctxTail.size() >= 4 && candidates[0].size() <= 36;
    const auto endsSentence = [](std::wstring_view s) noexcept {
        std::size_t end = s.size();
        while (end > 0 && (s[end - 1] == L' ' || s[end - 1] == L'\x3000' || s[end - 1] == L'\t')) --end;
        return end > 0 && std::wstring_view(L"。．.！!？?\r\n").find(s[end - 1]) != std::wstring_view::npos;
    };
    const bool crossSentenceCtx = useCad && endsSentence(ctxTail);
    std::vector<std::vector<std::uint32_t>> noCtxFulls;
    if (useCad) {
        noCtxFulls.resize(K);
        for (std::size_t k = 0; k < K; ++k) {
            noCtxFulls[k] = Tokenize(candidates[k]);
        }
    }

    struct EvalOp {
        std::uint8_t dir;  // 0 = L2R, 1 = R2L, 2 = both (L == 1)
        std::uint8_t isNoCtx;
        std::size_t candIdx;
        double sign;
        std::uint32_t tpos;
        std::uint32_t tid;
    };
    struct QueryGroup {
        std::vector<std::uint32_t> inputIds;
        std::vector<std::uint32_t> maskPositions;
        std::vector<EvalOp> ops;
    };
    std::vector<QueryGroup> queries;
    std::map<std::vector<std::uint32_t>, std::size_t> seqToQuery;

    struct PendingOp {
        std::uint8_t dir;
        std::uint8_t isNoCtx;
        double sign;
        std::vector<std::uint32_t> seq;
        std::uint32_t tpos;
        std::uint32_t tid;
    };
    std::vector<PendingOp> candOps;

    auto collectOp = [&](std::uint8_t dir, std::uint8_t isNoCtx, double sign, const std::vector<std::uint32_t>& pref,
                         std::size_t nmask, const std::vector<std::uint32_t>& suff, std::size_t midx,
                         std::uint32_t tid) {
        const std::size_t budget = maxSeqLen_ > nmask + 2 ? (maxSeqLen_ - nmask - 2) : 0;
        std::size_t suffLen = suff.size();
        std::size_t maxP = budget > suffLen ? (budget - suffLen) : 0;
        if (maxP < 8) {
            const std::size_t maxSuff = maxSeqLen_ > nmask + 24 ? (maxSeqLen_ - nmask - 24) : 0;
            suffLen = std::min(suffLen, maxSuff);
            maxP = budget > suffLen ? (budget - suffLen) : 0;
        }
        const std::size_t prefStart = pref.size() > maxP ? (pref.size() - maxP) : 0;
        const std::size_t prefLen = pref.size() - prefStart;

        std::vector<std::uint32_t> seq;
        seq.reserve(2 + prefLen + nmask + suffLen);
        seq.push_back(clsId_);
        seq.insert(seq.end(), pref.begin() + static_cast<std::ptrdiff_t>(prefStart), pref.end());
        for (std::size_t m = 0; m < nmask; ++m) seq.push_back(maskId_);
        seq.insert(seq.end(), suff.begin(), suff.begin() + static_cast<std::ptrdiff_t>(suffLen));
        seq.push_back(sepId_);

        const std::uint32_t tpos = static_cast<std::uint32_t>(1 + prefLen + midx);
        candOps.push_back({dir, isNoCtx, sign, std::move(seq), tpos, tid});
    };

    auto collectChains = [&](std::uint8_t isNoCtx, double sign, const std::vector<std::uint32_t>& pIds,
                             const std::vector<std::uint32_t>& qIds, const std::vector<std::uint32_t>& d) {
        const std::size_t L = d.size();
        if (L == 1) {
            collectOp(2, isNoCtx, sign, pIds, 1, qIds, 0, d[0]);
            return;
        }
        std::vector<std::uint32_t> pref;
        std::vector<std::uint32_t> suff;
        if (scoringMode_ != SpanScoringMode::R2L) {
            // L2R chain-rule unmasking
            for (std::size_t j = 0; j < L; ++j) {
                pref = pIds;
                pref.insert(pref.end(), d.begin(), d.begin() + static_cast<std::ptrdiff_t>(j));
                collectOp(0, isNoCtx, sign, pref, L - j, qIds, 0, d[j]);
            }
        }
        if (scoringMode_ != SpanScoringMode::L2R) {
            // R2L chain-rule unmasking
            for (std::size_t j = 0; j < L; ++j) {
                const std::size_t rem = L - j;
                suff.assign(d.begin() + static_cast<std::ptrdiff_t>(rem), d.end());
                suff.insert(suff.end(), qIds.begin(), qIds.end());
                collectOp(1, isNoCtx, sign, pIds, rem, suff, rem - 1, d[rem - 1]);
            }
        }
    };

    std::vector<double> lenAdj(K, 0.0);
    std::vector<double> noCtxLenAdj(K, 0.0);
    std::vector<std::uint8_t> hasNoCtx(K, 0);
    std::vector<std::uint32_t> hunkPref;
    std::vector<std::uint32_t> hunkSuff;
    const auto hasByteOrUnk = [&](const std::vector<std::uint32_t>& toks, std::size_t s, std::size_t e) noexcept {
        for (std::size_t i = s; i < e; ++i) {
            if (IsByteOrUnk(toks[i])) return true;
        }
        return false;
    };
    std::vector<std::uint32_t> hunkDiffA;
    std::vector<std::uint32_t> hunkDiffB;
    for (std::size_t k = 1; k < K; ++k) {
        const auto hunks = ExtractDiffHunks(base, fulls[k]);
        if (hunks.empty() || hunks.size() > kMaxDiffHunks) continue;
        bool valid = true;
        for (const auto& h : hunks) {
            if (h.aStart >= h.aEnd || h.bStart >= h.bEnd || (h.aEnd - h.aStart) > kMaxDiffTokens ||
                (h.bEnd - h.bStart) > kMaxDiffTokens) {
                valid = false;
                break;
            }
            // If Tier-0's Top-1 (`base`) contains an OOV kanji split into UTF-8
            // byte-fallback/UNK tokens (e.g. 矩 -> <0xE7><0x9F><0xA9>, 轢 -> 3 bytes)
            // while challenger `k` substitutes an in-vocabulary token (く, 区, 引),
            // the 3-byte token-count handicap systematically under-scores `base`.
            // Abstain so SpanReranker never sabotages Tier-0's OOV kanji choice
            // (while still allowing an OOV challenger like 窺える to win if confident).
            if (hasByteOrUnk(base, h.aStart, h.aEnd) && !hasByteOrUnk(fulls[k], h.bStart, h.bEnd)) {
                valid = false;
                break;
            }
        }
        if (!valid) continue;

        candOps.clear();
        double candLenAdj = 0.0;
        // Progressive telescoping across hunks: X_0 -> X_1 -> ... -> X_H.
        // Step `h` evaluates `diffB` vs `diffA` with prior hunks already
        // replaced by `fulls[k]` and subsequent hunks still at `base`,
        // capturing cross-hunk context while deduplicating X_0 -> X_1 with
        // single-hunk candidates.
        for (const auto& h : hunks) {
            hunkPref.assign(fulls[k].begin(), fulls[k].begin() + static_cast<std::ptrdiff_t>(h.bStart));
            hunkSuff.assign(base.begin() + static_cast<std::ptrdiff_t>(h.aEnd), base.end());
            hunkDiffA.assign(base.begin() + static_cast<std::ptrdiff_t>(h.aStart),
                             base.begin() + static_cast<std::ptrdiff_t>(h.aEnd));
            hunkDiffB.assign(fulls[k].begin() + static_cast<std::ptrdiff_t>(h.bStart),
                             fulls[k].begin() + static_cast<std::ptrdiff_t>(h.bEnd));
            collectChains(0, +1.0, hunkPref, hunkSuff, hunkDiffB);
            collectChains(0, -1.0, hunkPref, hunkSuff, hunkDiffA);
            candLenAdj += static_cast<double>(lengthBonus_) *
                          (static_cast<double>(hunkDiffB.size()) - static_cast<double>(hunkDiffA.size()));
        }

        // Enforce unique-query budget (when configured): candidates that reuse
        // existing masked queries (newSeqs == 0, e.g. same-position 1-token
        // homophones at rank 4..9) are ALWAYS admitted for free!
        if (k > 1 && maxQueries_ > 0) {
            std::size_t newSeqs = 0;
            for (std::size_t oi = 0; oi < candOps.size(); ++oi) {
                const auto& seq = candOps[oi].seq;
                if (seqToQuery.find(seq) != seqToQuery.end()) continue;
                bool dupInCand = false;
                for (std::size_t pj = 0; pj < oi; ++pj) {
                    if (candOps[pj].seq == seq) {
                        dupInCand = true;
                        break;
                    }
                }
                if (!dupInCand) ++newSeqs;
            }
            if (newSeqs > 0 && queries.size() + newSeqs > maxQueries_) continue;
        }

        // Batched Context-Aware Decoding (CAD): queue the context-free diff
        // hunks for the same candidate into the same encoder batch so we can
        // compute pure context lift `score(with_ctx) - score(no_ctx)`.
        if (useCad && !noCtxFulls[0].empty() && !noCtxFulls[k].empty()) {
            const auto& ncBase = noCtxFulls[0];
            const auto& ncCand = noCtxFulls[k];
            const auto ncHunks = ExtractDiffHunks(ncBase, ncCand);
            bool ncValid = !ncHunks.empty() && ncHunks.size() <= kMaxDiffHunks;
            for (const auto& h : ncHunks) {
                if (!ncValid) break;
                if (h.aStart >= h.aEnd || h.bStart >= h.bEnd || (h.aEnd - h.aStart) > kMaxDiffTokens ||
                    (h.bEnd - h.bStart) > kMaxDiffTokens ||
                    (hasByteOrUnk(ncBase, h.aStart, h.aEnd) && !hasByteOrUnk(ncCand, h.bStart, h.bEnd))) {
                    ncValid = false;
                }
            }
            if (ncValid) {
                hasNoCtx[k] = 1;
                double ncLen = 0.0;
                for (const auto& h : ncHunks) {
                    hunkPref.assign(ncCand.begin(), ncCand.begin() + static_cast<std::ptrdiff_t>(h.bStart));
                    hunkSuff.assign(ncBase.begin() + static_cast<std::ptrdiff_t>(h.aEnd), ncBase.end());
                    hunkDiffA.assign(ncBase.begin() + static_cast<std::ptrdiff_t>(h.aStart),
                                     ncBase.begin() + static_cast<std::ptrdiff_t>(h.aEnd));
                    hunkDiffB.assign(ncCand.begin() + static_cast<std::ptrdiff_t>(h.bStart),
                                     ncCand.begin() + static_cast<std::ptrdiff_t>(h.bEnd));
                    collectChains(1, +1.0, hunkPref, hunkSuff, hunkDiffB);
                    collectChains(1, -1.0, hunkPref, hunkSuff, hunkDiffA);
                    ncLen += static_cast<double>(lengthBonus_) *
                             (static_cast<double>(hunkDiffB.size()) - static_cast<double>(hunkDiffA.size()));
                }
                noCtxLenAdj[k] = ncLen;
            }
        }

        lenAdj[k] = candLenAdj;
        for (auto& op : candOps) {
            auto [it, inserted] = seqToQuery.emplace(std::move(op.seq), queries.size());
            if (inserted) {
                QueryGroup grp;
                grp.inputIds = it->first;
                queries.push_back(std::move(grp));
            }
            auto& grp = queries[it->second];
            if (std::find(grp.maskPositions.begin(), grp.maskPositions.end(), op.tpos) == grp.maskPositions.end()) {
                grp.maskPositions.push_back(op.tpos);
            }
            grp.ops.push_back({op.dir, op.isNoCtx, k, op.sign, op.tpos, op.tid});
        }
    }

    if (queries.empty()) return result;

    std::vector<double> l2r(K, 0.0);
    std::vector<double> r2l(K, 0.0);
    std::vector<double> ncL2r(K, 0.0);
    std::vector<double> ncR2l(K, 0.0);
    thread_local Scratch scratch;
    std::vector<QuerySpec> chunkSpecs;
    std::vector<std::size_t> chunkIndices;
    std::vector<std::vector<MaskEval>> batchEvals;
    constexpr std::size_t kMaxBatchTokens = 1536;

    std::size_t qi = 0;
    while (qi < queries.size()) {
        chunkSpecs.clear();
        chunkIndices.clear();
        std::size_t tokCount = 0;
        while (qi < queries.size()) {
            const std::size_t len = std::min<std::size_t>(queries[qi].inputIds.size(), maxSeqLen_);
            if (!chunkSpecs.empty() && tokCount + len > kMaxBatchTokens) break;
            chunkSpecs.push_back({queries[qi].inputIds, queries[qi].maskPositions});
            chunkIndices.push_back(qi);
            tokCount += len;
            ++qi;
        }
        RunEncoderBatch(chunkSpecs, scratch, batchEvals);
        for (std::size_t b = 0; b < chunkIndices.size(); ++b) {
            const auto& grp = queries[chunkIndices[b]];
            const auto& evals = batchEvals[b];
            for (const auto& op : grp.ops) {
                const auto posIt = std::find(grp.maskPositions.begin(), grp.maskPositions.end(), op.tpos);
                if (posIt == grp.maskPositions.end()) continue;
                const auto& eval = evals[static_cast<std::size_t>(posIt - grp.maskPositions.begin())];
                const double lp = static_cast<double>(TokenLogit(eval.head, op.tid) - eval.logZ);
                auto& dstL = op.isNoCtx ? ncL2r : l2r;
                auto& dstR = op.isNoCtx ? ncR2l : r2l;
                if (op.dir == 0) {
                    dstL[op.candIdx] += op.sign * lp;
                } else if (op.dir == 1) {
                    dstR[op.candIdx] += op.sign * lp;
                } else {
                    dstL[op.candIdx] += op.sign * lp;
                    dstR[op.candIdx] += op.sign * lp;
                }
            }
        }
    }

    const double ctxRamp = useCad ? std::min(1.0, static_cast<double>(ctxTail.size()) / 12.0) : 0.0;
    // Cross-sentence context (after 。/！/？) yields a clean standalone no-ctx
    // sentence, so it tolerates slightly stronger CAD (+15%) than mid-sentence
    // continuations where no-ctx begins mid-clause.
    const double effCadBeta = static_cast<double>(cadBeta_) * (crossSentenceCtx ? 1.15 : 1.0);
    double best1 = -std::numeric_limits<double>::infinity();
    double best2 = -std::numeric_limits<double>::infinity();
    for (std::size_t k = 0; k < K; ++k) {
        double sc = 0.0;
        if (scoringMode_ == SpanScoringMode::L2R) {
            sc = l2r[k];
        } else if (scoringMode_ == SpanScoringMode::R2L) {
            sc = r2l[k];
        } else {
            sc = 0.5 * (l2r[k] + r2l[k]);
        }
        sc += lenAdj[k];
        if (useCad && k > 0 && hasNoCtx[k]) {
            double ncSc = 0.0;
            if (scoringMode_ == SpanScoringMode::L2R) {
                ncSc = ncL2r[k];
            } else if (scoringMode_ == SpanScoringMode::R2L) {
                ncSc = ncR2l[k];
            } else {
                ncSc = 0.5 * (ncL2r[k] + ncR2l[k]);
            }
            ncSc += noCtxLenAdj[k];
            double lift = sc - ncSc;
            if (cadCap_ > 0.0f) {
                lift = std::clamp(lift, -static_cast<double>(cadCap_), static_cast<double>(cadCap_));
            }
            sc += effCadBeta * ctxRamp * lift;
        }
        result.scores[k] = sc;
        if (sc > best1) {
            best2 = best1;
            best1 = sc;
        } else if (sc > best2) {
            best2 = sc;
        }
    }
    result.topMargin = (K >= 2) ? (best1 - best2) : 0.0;
    result.ran = true;
    return result;
}

}  // namespace tekito::japanese
