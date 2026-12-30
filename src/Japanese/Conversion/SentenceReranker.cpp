#include "Japanese/Conversion/SentenceReranker.h"

#include "Foundation/NeuralMath.h"
#include "Foundation/SortedTsv.h"


#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tekito::japanese {
namespace {

constexpr char kMagic[4] = {'T', 'K', 'R', 'R'};
constexpr std::uint32_t kVersion1 = 1;
constexpr std::uint32_t kVersion2 = 2;
constexpr std::uint32_t kArchTransformer = 1;
constexpr std::uint32_t kArchHybrid = 2;
constexpr wchar_t kSpace = L'\x2581';  // SentencePiece's ▁ for a space

// Single stack-scoped Windows threadpool work object reused across all
// layers (zero persistent threads, 100% DllMain-safe).
struct ScopedTreePool {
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
    explicit ScopedTreePool(bool enable) noexcept {
        if (enable) work = CreateThreadpoolWork(Worker, &job, nullptr);
    }
    ~ScopedTreePool() noexcept {
        if (work) CloseThreadpoolWork(work);
    }
    ScopedTreePool(const ScopedTreePool&) = delete;
    ScopedTreePool& operator=(const ScopedTreePool&) = delete;
#else
    explicit ScopedTreePool(bool) noexcept {}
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

void ApplyRope(float* vec, std::uint32_t heads, std::uint32_t headDim, const float* cosRow,
               const float* sinRow) noexcept {
    const std::uint32_t half = headDim / 2;
    for (std::uint32_t h = 0; h < heads; ++h) {
        float* head = vec + std::size_t{h} * headDim;
        for (std::uint32_t j = 0; j < half; ++j) {
            const float x0 = head[2 * j];
            const float x1 = head[2 * j + 1];
            const float c = cosRow[j];
            const float s = sinRow[j];
            head[2 * j] = x0 * c - x1 * s;
            head[2 * j + 1] = x0 * s + x1 * c;
        }
    }
}

enum PieceType : int { kNormal = 1, kUnknown = 2, kControl = 3, kUserDefined = 4, kByte = 6 };

constexpr double kNone = -std::numeric_limits<double>::infinity();

// The best way found to read the text up to a point.
struct Best {
    double score{kNone};
    std::size_t from{0};
    std::uint32_t id{0};
    bool unknown{false};
};

std::wstring Normalized(std::wstring_view text) {
    const std::wstring nfkc = Nfkc(text);
    // No space at the ends, one between words, each written ▁, and one
    // before the text.
    std::wstring out(1, kSpace);
    bool space = false;
    for (const wchar_t c : nfkc) {
        if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r') {
            space = out.size() > 1;
            continue;
        }
        if (space) out += kSpace;
        space = false;
        out += c;
    }
    return out;
}

void AppendUtf8(char32_t c, std::vector<std::uint8_t>& out) {
    if (c < 0x80) {
        out.push_back(static_cast<std::uint8_t>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<std::uint8_t>(0xC0 | (c >> 6)));
        out.push_back(static_cast<std::uint8_t>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<std::uint8_t>(0xE0 | (c >> 12)));
        out.push_back(static_cast<std::uint8_t>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<std::uint8_t>(0x80 | (c & 0x3F)));
    } else {
        out.push_back(static_cast<std::uint8_t>(0xF0 | (c >> 18)));
        out.push_back(static_cast<std::uint8_t>(0x80 | ((c >> 12) & 0x3F)));
        out.push_back(static_cast<std::uint8_t>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<std::uint8_t>(0x80 | (c & 0x3F)));
    }
}

std::size_t CodePoints(std::wstring_view text) noexcept {
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] >= 0xD800 && text[i] <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 &&
            text[i + 1] <= 0xDFFF) {
            ++i;
        }
        ++count;
    }
    return count;
}

}  // namespace

bool SentenceReranker::OpenV1(const std::uint8_t* data, std::size_t size, std::size_t at, std::uint32_t& vocabOut,
                              std::uint32_t& embedOut, std::uint32_t& hiddenOut) {
    const auto read = [&](void* out, std::size_t bytes) {
        if (at + bytes > size) return false;
        std::memcpy(out, data + at, bytes);
        at += bytes;
        return true;
    };
    std::uint32_t header[4]{};
    float settings[5]{};
    if (!read(header, sizeof header) || !read(settings, sizeof settings)) return false;
    const std::uint32_t vocab = header[0], embed = header[1], hidden = header[2], top = header[3];
    // Sizes a model of this kind has (and no product of them overflows).
    if (vocab == 0 || vocab > (1u << 24) || embed == 0 || embed > 4096 || hidden == 0 || hidden > 4096 ||
        embed % 16 != 0 || hidden % 16 != 0 || top == 0 || top > 64) {
        return false;
    }
    prior_.resize(top);
    if (!read(prior_.data(), top * sizeof(float))) return false;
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
    const std::size_t gates = 4 * static_cast<std::size_t>(hidden);
    const auto* embedding = section(std::size_t{vocab} * embed);
    const auto* embeddingScale = section(std::size_t{vocab} * sizeof(float));
    const auto* inputWeights = section(gates * embed);
    const auto* inputScale = section(gates * sizeof(float));
    const auto* hiddenWeights = section(gates * hidden);
    const auto* hiddenScale = section(gates * sizeof(float));
    const auto* bias = section(gates * sizeof(float));
    const auto* projection = section(std::size_t{embed} * hidden * sizeof(float));
    const auto* projectionBias = section(std::size_t{embed} * sizeof(float));
    if (cut || !projectionBias || at != size) return false;
    version_ = kVersion1;
    arch_ = 0;
    selfNormalized_ = false;
    contextPieces_ = 24;
    outBias_ = nullptr;
    transformerLayers_.clear();
    finalNorm_ = nullptr;
    ropeCos_.clear();
    ropeSin_.clear();
    embedding_ = reinterpret_cast<const std::int8_t*>(embedding);
    embeddingScale_ = reinterpret_cast<const float*>(embeddingScale);
    inputWeights_ = reinterpret_cast<const std::int8_t*>(inputWeights);
    inputScale_ = reinterpret_cast<const float*>(inputScale);
    hiddenWeights_ = reinterpret_cast<const std::int8_t*>(hiddenWeights);
    hiddenScale_ = reinterpret_cast<const float*>(hiddenScale);
    bias_ = reinterpret_cast<const float*>(bias);
    projection_ = reinterpret_cast<const float*>(projection);
    projectionBias_ = reinterpret_cast<const float*>(projectionBias);
    scale_ = settings[0];
    weight_ = settings[1];
    rampChars_ = settings[2];
    margin_ = settings[3];
    unknownScore_ = settings[4];
    vocabOut = vocab;
    embedOut = embed;
    hiddenOut = hidden;
    return true;
}

bool SentenceReranker::OpenV2(const std::uint8_t* data, std::size_t size, std::size_t at, std::uint32_t& vocabOut,
                              std::uint32_t& embedOut) {
    const auto read = [&](void* out, std::size_t bytes) {
        if (at + bytes > size) return false;
        std::memcpy(out, data + at, bytes);
        at += bytes;
        return true;
    };
    std::uint32_t header[11]{};
    float settings[6]{};
    if (!read(header, sizeof header) || !read(settings, sizeof settings)) return false;
    const std::uint32_t arch = header[0], flags = header[1], vocab = header[2], embed = header[3];
    const std::uint32_t layers = header[4], heads = header[5], kvHeads = header[6], ffnDim = header[7];
    const std::uint32_t contextPieces = header[8], maxSeq = header[9], top = header[10];
    if ((arch != kArchTransformer && arch != kArchHybrid) || vocab == 0 || vocab > (1u << 24) || embed == 0 ||
        embed > 4096 || embed % 16 != 0 || layers == 0 || layers > 32 || heads == 0 || kvHeads == 0 ||
        heads % kvHeads != 0 || embed % heads != 0 || ffnDim == 0 || ffnDim > 16384 || ffnDim % 16 != 0 ||
        maxSeq == 0 || maxSeq > 4096 || top > 64) {
        return false;
    }
    const std::uint32_t headDim = embed / heads;
    if (headDim % 2 != 0) return false;
    const std::uint32_t kvDim = kvHeads * headDim;
    prior_.resize(top);
    if (top > 0 && !read(prior_.data(), top * sizeof(float))) return false;
    std::vector<TransformerLayer> parsedLayers(layers);
    std::uint32_t attnLayers = 0, ssmLayers = 0;
    std::size_t ssmStateSize = 0, ssmConvSize = 0;
    if (arch == kArchHybrid) {
        for (std::uint32_t l = 0; l < layers; ++l) {
            std::uint32_t spec[5]{};
            if (!read(spec, sizeof spec)) return false;
            auto& layer = parsedLayers[l];
            layer.kind = spec[0];
            layer.window = spec[1];
            layer.ssmDim = spec[2];
            layer.convK = spec[3];
            layer.ffnDim = spec[4];
            if (layer.kind > 1 || layer.ffnDim == 0 || layer.ffnDim > 16384 || layer.ffnDim % 16 != 0) return false;
            if (layer.kind == 0) {
                layer.attnSlot = attnLayers++;
            } else {
                if (layer.ssmDim == 0 || layer.ssmDim > 4096 || layer.ssmDim % 32 != 0 || layer.convK == 0 ||
                    layer.convK > 16) {
                    return false;
                }
                layer.ssmHOff = ssmStateSize;
                layer.ssmConvOff = ssmConvSize;
                ssmStateSize += layer.ssmDim;
                ssmConvSize += std::size_t{layer.convK - 1} * layer.ssmDim;
                ++ssmLayers;
            }
        }
    } else {
        for (std::uint32_t l = 0; l < layers; ++l) {
            parsedLayers[l].kind = 0;
            parsedLayers[l].window = 0;
            parsedLayers[l].attnSlot = l;
            parsedLayers[l].ffnDim = ffnDim;
        }
        attnLayers = layers;
    }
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
    const auto* embedding = section(std::size_t{vocab} * embed);
    const auto* embeddingScale = section(std::size_t{vocab} * sizeof(float));
    const auto* outBias = section(std::size_t{vocab} * sizeof(float));
    const std::size_t qkvRows = std::size_t{embed} + 2 * std::size_t{kvDim};
    for (std::uint32_t l = 0; l < layers; ++l) {
        auto& layer = parsedLayers[l];
        layer.attnNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        if (layer.kind == 0) {
            layer.wqkv = reinterpret_cast<const std::int8_t*>(section(qkvRows * embed));
            layer.wqkvScale = reinterpret_cast<const float*>(section(qkvRows * sizeof(float)));
            layer.wo = reinterpret_cast<const std::int8_t*>(section(std::size_t{embed} * embed));
            layer.woScale = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        } else {
            const std::size_t sd = layer.ssmDim;
            const std::size_t twoSd = 2 * sd;
            layer.win = reinterpret_cast<const std::int8_t*>(section(twoSd * embed));
            layer.winScale = reinterpret_cast<const float*>(section(twoSd * sizeof(float)));
            layer.convW = reinterpret_cast<const float*>(section(std::size_t{layer.convK} * sd * sizeof(float)));
            layer.convB = reinterpret_cast<const float*>(section(sd * sizeof(float)));
            layer.wai = reinterpret_cast<const std::int8_t*>(section(twoSd * sd));
            layer.waiScale = reinterpret_cast<const float*>(section(twoSd * sizeof(float)));
            layer.waiBias = reinterpret_cast<const float*>(section(twoSd * sizeof(float)));
            layer.decayRate = reinterpret_cast<const float*>(section(sd * sizeof(float)));
            layer.wout = reinterpret_cast<const std::int8_t*>(section(std::size_t{embed} * sd));
            layer.woutScale = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        }
        const std::size_t guRows = 2 * std::size_t{layer.ffnDim};
        layer.ffnNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        layer.wgu = reinterpret_cast<const std::int8_t*>(section(guRows * embed));
        layer.wguScale = reinterpret_cast<const float*>(section(guRows * sizeof(float)));
        layer.wdown = reinterpret_cast<const std::int8_t*>(section(std::size_t{embed} * layer.ffnDim));
        layer.wdownScale = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
    }
    const auto* finalNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
    if (cut || !finalNorm || at != size) return false;

    version_ = kVersion2;
    arch_ = arch;
    selfNormalized_ = (flags & 1u) != 0;
    layers_ = layers;
    attnLayers_ = attnLayers;
    ssmLayers_ = ssmLayers;
    ssmStateSize_ = ssmStateSize;
    ssmConvSize_ = ssmConvSize;
    heads_ = heads;
    kvHeads_ = kvHeads;
    headDim_ = headDim;
    kvDim_ = kvDim;
    ffnDim_ = ffnDim;
    contextPieces_ = contextPieces;
    maxSeq_ = maxSeq;
    ropeTheta_ = settings[0] > 0.0f ? settings[0] : 10000.0f;
    scale_ = settings[1];
    weight_ = settings[2];
    rampChars_ = settings[3];
    margin_ = settings[4];
    unknownScore_ = settings[5];

    embedding_ = reinterpret_cast<const std::int8_t*>(embedding);
    embeddingScale_ = reinterpret_cast<const float*>(embeddingScale);
    outBias_ = reinterpret_cast<const float*>(outBias);
    embeddingBias_.clear();
    if (CurrentSimd() == Simd::AvxVnni) {
        ComputeRowBias(embedding_, vocab, embed, embeddingBias_);
        for (auto& layer : parsedLayers) {
            if (layer.kind == 0) {
                ComputeRowBias(layer.wqkv, qkvRows, embed, layer.wqkvBias);
                ComputeRowBias(layer.wo, embed, embed, layer.woBias);
            } else {
                const std::size_t sd = layer.ssmDim;
                ComputeRowBias(layer.win, 2 * sd, embed, layer.winBias);
                ComputeRowBias(layer.wai, 2 * sd, sd, layer.waiRowBias);
                ComputeRowBias(layer.wout, embed, sd, layer.woutBias);
            }
            ComputeRowBias(layer.wgu, 2 * std::size_t{layer.ffnDim}, embed, layer.wguBias);
            ComputeRowBias(layer.wdown, embed, layer.ffnDim, layer.wdownBias);
        }
    }
    transformerLayers_ = std::move(parsedLayers);
    finalNorm_ = finalNorm;

    const std::uint32_t half = headDim_ / 2;
    ropeCos_.resize(std::size_t{maxSeq_} * half);
    ropeSin_.resize(std::size_t{maxSeq_} * half);
    for (std::uint32_t p = 0; p < maxSeq_; ++p) {
        for (std::uint32_t j = 0; j < half; ++j) {
            const double inv = 1.0 / std::pow(static_cast<double>(ropeTheta_), 2.0 * j / static_cast<double>(headDim_));
            const double angle = static_cast<double>(p) * inv;
            ropeCos_[std::size_t{p} * half + j] = static_cast<float>(std::cos(angle));
            ropeSin_[std::size_t{p} * half + j] = static_cast<float>(std::sin(angle));
        }
    }
    vocabOut = vocab;
    embedOut = embed;
    return true;
}

SentenceReranker::SentenceReranker() = default;
SentenceReranker::~SentenceReranker() = default;

bool SentenceReranker::OpenFile(const std::filesystem::path& binPath, const std::filesystem::path& piecesPath) {
    vocab_ = 0;
    if (!file_.Open(binPath)) return false;
    const std::uint8_t* data = file_.Data();
    const std::size_t size = file_.Size();
    std::size_t at = 0;
    const auto read = [&](void* out, std::size_t bytes) {
        if (at + bytes > size) return false;
        std::memcpy(out, data + at, bytes);
        at += bytes;
        return true;
    };
    char magic[4]{};
    std::uint32_t version = 0;
    if (!read(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 || !read(&version, sizeof version)) return false;
    std::uint32_t vocab = 0, embed = 0, hidden = 0;
    if (version == kVersion1) {
        if (!OpenV1(data, size, at, vocab, embed, hidden)) return false;
    } else if (version == kVersion2) {
        if (!OpenV2(data, size, at, vocab, embed)) return false;
    } else {
        return false;
    }

    // pieces.tsv: id, type, score, piece.
    std::ifstream pieces(piecesPath, std::ios::binary);
    if (!pieces) return false;
    pieces_.clear();
    longestPiece_ = 0;
    std::fill(std::begin(bytePiece_), std::end(bytePiece_), 0u);
    isBytePiece_.assign(vocab, 0);
    std::size_t count = 0, bytes = 0;
    for (std::string line; std::getline(pieces, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view rest(line);
        std::string_view fields[3];
        for (auto& field : fields) {
            const std::size_t tab = rest.find('\t');
            if (tab == std::string_view::npos) return false;
            field = rest.substr(0, tab);
            rest.remove_prefix(tab + 1);
        }
        const auto id = static_cast<std::uint32_t>(std::strtoul(std::string(fields[0]).c_str(), nullptr, 10));
        const int type = std::atoi(std::string(fields[1]).c_str());
        const float score = std::strtof(std::string(fields[2]).c_str(), nullptr);
        if (id >= vocab) return false;
        ++count;
        if (type == kByte) {
            // <0xHH>
            if (rest.size() != 6) return false;
            bytePiece_[std::strtoul(std::string(rest.substr(3, 2)).c_str(), nullptr, 16) & 0xFF] = id;
            isBytePiece_[id] = 1;
            ++bytes;
        } else if (type == kNormal || type == kUserDefined) {
            auto piece = FromUtf8(rest);
            longestPiece_ = std::max(longestPiece_, piece.size());
            pieces_.emplace(std::move(piece), Piece{id, score});
        } else if (type == kControl && rest == "</s>") {
            end_ = id;
        }
        if (rest == "<sep>") separator_ = id;
    }
    if (count != vocab || bytes != 256) return false;
    vocab_ = vocab;
    embed_ = embed;
    hidden_ = hidden;
    return true;
}

bool SentenceReranker::Open(const std::filesystem::path& packDirectory) {
    ownedBackward_.reset();
    backward_ = nullptr;
    backwardWeight_ = 0.0f;
    ownedCompanion_.reset();
    companion_ = nullptr;
    companionWeight_ = 0.0f;
    companionGateMargin_ = 0.0f;
    cadBeta_ = 0.0f;
    cadCap_ = 0.0f;
    if (!OpenFile(packDirectory / L"reranker.bin", packDirectory / L"pieces.tsv")) return false;
    if (version_ >= kVersion2) {
        // Default Context-Aware Decoding contrast for TKRR v2 packs, capped to
        // prevent rare/OOV candidates with extreme no-context scores from
        // receiving unbounded PMI bonuses. Balanced at 1.0 so Tier-0 provides
        // moderate context lift without overriding Tier-1 bidirectional CAD.
        cadBeta_ = 1.0f;
        cadCap_ = 4.5f;
        const auto backwardPath = packDirectory / L"backward.bin";
        std::error_code ec;
        if (std::filesystem::exists(backwardPath, ec)) {
            auto bwd = std::make_unique<SentenceReranker>();
            if (bwd->OpenFile(backwardPath, packDirectory / L"pieces.tsv")) {
                ownedBackward_ = std::move(bwd);
                backward_ = ownedBackward_.get();
                backwardWeight_ = 0.18f;
            }
        }
        const auto companionPath = packDirectory / L"companion.bin";
        if (std::filesystem::exists(companionPath, ec)) {
            auto comp = std::make_unique<SentenceReranker>();
            if (comp->OpenFile(companionPath, packDirectory / L"pieces.tsv")) {
                ownedCompanion_ = std::move(comp);
                companion_ = ownedCompanion_.get();
                companionWeight_ = 0.45f;
                companionGateMargin_ = 3.0f;
            }
        }
    }
    return true;
}

std::vector<std::uint32_t> SentenceReranker::Pieces(std::wstring_view text) const {
    std::vector<std::uint32_t> ids;
    if (!IsOpen()) return ids;
    const std::wstring normalized = Normalized(text);
    if (normalized.size() == 1) return ids;  // nothing but spaces
    // Viterbi over code points: the pieces with the highest sum of scores;
    // a character no piece starts with is unknown, at a penalty.
    std::vector<std::size_t> starts;  // code point offsets, and the end
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        starts.push_back(i);
        if (normalized[i] >= 0xD800 && normalized[i] <= 0xDBFF && i + 1 < normalized.size() &&
            normalized[i + 1] >= 0xDC00 && normalized[i + 1] <= 0xDFFF) {
            ++i;  // a surrogate pair (where wchar_t is UTF-16)
        }
    }
    starts.push_back(normalized.size());
    const std::size_t n = starts.size() - 1;
    std::vector<Best> best(n + 1);
    best[0].score = 0;
    const std::wstring_view normalizedView(normalized);
    for (std::size_t i = 0; i < n; ++i) {
        if (best[i].score == kNone) continue;
        bool single = false;
        for (std::size_t j = i + 1; j <= n && starts[j] - starts[i] <= longestPiece_; ++j) {
            const auto found = pieces_.find(normalizedView.substr(starts[i], starts[j] - starts[i]));
            if (found == pieces_.end()) continue;
            single = single || j == i + 1;
            const double score = best[i].score + found->second.score;
            if (score > best[j].score) best[j] = {score, i, found->second.id, false};
        }
        if (!single) {
            const double score = best[i].score + unknownScore_;
            if (score > best[i + 1].score) best[i + 1] = {score, i, 0, true};
        }
    }
    std::vector<std::size_t> path;
    for (std::size_t at = n; at > 0; at = best[at].from) path.push_back(at);
    std::reverse(path.begin(), path.end());
    for (const std::size_t end : path) {
        const Best& step = best[end];
        if (!step.unknown) {
            ids.push_back(step.id);
            continue;
        }
        // An unknown character goes as its UTF-8 bytes.
        const std::size_t begin = starts[step.from];
        char32_t c = normalized[begin];
        if (starts[end] - begin == 2) c = 0x10000 + ((c - 0xD800) << 10) + (normalized[begin + 1] - 0xDC00);
        std::vector<std::uint8_t> utf8;
        AppendUtf8(c, utf8);
        for (const std::uint8_t b : utf8) ids.push_back(bytePiece_[b]);
    }
    return ids;
}

SentenceReranker::State SentenceReranker::Start(std::wstring_view context, Scratch& scratch) const {
    State state{std::vector<float>(hidden_, 0.0f), std::vector<float>(hidden_, 0.0f)};
    // As trained: the context's last pieces, then the separator.
    constexpr std::size_t kContextPieces = 24;
    if (!context.empty()) {
        const auto pieces = Pieces(context);
        const std::size_t from = pieces.size() > kContextPieces ? pieces.size() - kContextPieces : 0;
        for (std::size_t i = from; i < pieces.size(); ++i) state = Step(state, pieces[i], scratch);
    }
    return Step(state, separator_, scratch);
}

SentenceReranker::State SentenceReranker::Step(const State& state, std::uint32_t piece, Scratch& scratch) const {
    // The piece's embedding, and both inputs as int8.
    scratch.x.resize(embed_);
    const std::int8_t* row = embedding_ + std::size_t{piece} * embed_;
    const float embScale = embeddingScale_[piece];
    for (std::uint32_t e = 0; e < embed_; ++e) scratch.x[e] = embScale * row[e];
    const float sx = Quantize(scratch.x, scratch.qx);
    const float sh = Quantize(state.h, scratch.qh);
    const std::size_t gates = 4 * std::size_t{hidden_};
    scratch.fromInput.resize(gates);
    scratch.fromHidden.resize(gates);
    DotRows(inputWeights_, gates, embed_, scratch.qx.data(), scratch.fromInput.data());
    DotRows(hiddenWeights_, gates, hidden_, scratch.qh.data(), scratch.fromHidden.data());
    scratch.g.resize(gates);
    for (std::size_t j = 0; j < gates; ++j) {
        scratch.g[j] = bias_[j] + inputScale_[j] * sx * static_cast<float>(scratch.fromInput[j]) +
                       hiddenScale_[j] * sh * static_cast<float>(scratch.fromHidden[j]);
    }
    // PyTorch's order: input, forget, cell, output.
    State next{std::vector<float>(hidden_), std::vector<float>(hidden_)};
    for (std::uint32_t k = 0; k < hidden_; ++k) {
        const float input = Sigmoid(scratch.g[k]);
        const float forget = Sigmoid(scratch.g[hidden_ + k]);
        const float cell = std::tanh(scratch.g[2 * hidden_ + k]);
        const float output = Sigmoid(scratch.g[3 * hidden_ + k]);
        next.c[k] = forget * state.c[k] + input * cell;
        next.h[k] = output * std::tanh(next.c[k]);
    }
    return next;
}

SentenceReranker::State SentenceReranker::StartTransformer(std::wstring_view context, std::vector<float>& ctxK,
                                                           std::vector<float>& ctxV, std::size_t& ctxLen,
                                                           Scratch& scratch) const {
    ctxK.clear();
    ctxV.clear();
    ctxLen = 0;
    const std::size_t stepStride = std::size_t{attnLayers_} * kvDim_;
    std::vector<std::uint32_t> seq;
    if (!context.empty() && contextPieces_ > 0) {
        const auto pieces = Pieces(context);
        const std::size_t from = pieces.size() > contextPieces_ ? pieces.size() - contextPieces_ : 0;
        seq.assign(pieces.begin() + static_cast<std::ptrdiff_t>(from), pieces.end());
    }
    const std::size_t ctxCount = seq.size();
    seq.push_back(separator_);
    std::vector<std::size_t> positions(seq.size());
    for (std::size_t i = 0; i < seq.size(); ++i) positions[i] = i;
    std::vector<std::vector<const float*>> emptyHist(1);
    const State* nullParent = nullptr;
    auto states = StepTransformerBatch(seq, positions, nullptr, nullptr, 0, emptyHist, emptyHist,
                                       std::span<const State* const>(&nullParent, 1), true, scratch, false);
    if (stepStride > 0 && ctxCount > 0) {
        ctxK.reserve(ctxCount * stepStride);
        ctxV.reserve(ctxCount * stepStride);
        for (std::size_t i = 0; i < ctxCount; ++i) {
            ctxK.insert(ctxK.end(), states[i].k.begin(), states[i].k.end());
            ctxV.insert(ctxV.end(), states[i].v.begin(), states[i].v.end());
        }
        ctxLen = ctxCount;
    }
    return std::move(states.back());
}

std::vector<SentenceReranker::State> SentenceReranker::StepTransformerBatch(
    std::span<const std::uint32_t> pieces, std::span<const std::size_t> positions, const float* ctxK,
    const float* ctxV, std::size_t ctxLen, const std::vector<std::vector<const float*>>& histK,
    const std::vector<std::vector<const float*>>& histV, std::span<const State* const> parentStates,
    bool causalChain, Scratch& scratch, bool keepIntermediateSsm, std::span<const std::uint8_t> keepSsm) const {
    const std::size_t batch = pieces.size();
    std::vector<State> states(batch);
    if (batch == 0) return states;

    const std::size_t stepStride = std::size_t{attnLayers_} * kvDim_;
    const std::size_t qkvRows = std::size_t{embed_} + 2 * std::size_t{kvDim_};
    const std::uint32_t groupSize = heads_ / kvHeads_;
    const float invSqrtD = 1.0f / std::sqrt(static_cast<float>(headDim_));
    const auto wantsSsm = [&](std::size_t b) noexcept {
        if (causalChain) return keepIntermediateSsm || (b + 1 == batch);
        return keepSsm.empty() || keepSsm[b] != 0;
    };
    const auto wantsOutH = [&](std::size_t b) noexcept {
        return !causalChain || keepIntermediateSsm || (b + 1 == batch);
    };
    const auto biasPtr = [](const std::vector<std::int32_t>& v) noexcept -> const std::int32_t* {
        return v.empty() ? nullptr : v.data();
    };

    auto& xs = scratch.batchXs;
    xs.resize(batch * embed_);
    for (std::size_t b = 0; b < batch; ++b) {
        states[b].pos = positions[b];
        if (stepStride > 0) {
            states[b].k.resize(stepStride);
            states[b].v.resize(stepStride);
        }
        if (wantsSsm(b)) {
            if (ssmStateSize_ > 0) states[b].ssmH.resize(ssmStateSize_);
            if (ssmConvSize_ > 0) states[b].ssmConv.resize(ssmConvSize_);
        }
        if (wantsOutH(b)) states[b].h.resize(embed_);
        const std::int8_t* embRow = embedding_ + std::size_t{pieces[b]} * embed_;
        const float embScale = embeddingScale_[pieces[b]];
        float* xb = xs.data() + b * embed_;
        for (std::uint32_t e = 0; e < embed_; ++e) xb[e] = embScale * static_cast<float>(embRow[e]);
    }

    auto& normBuf = scratch.norm;
    normBuf.resize(embed_);
    auto& scales = scratch.batchScales;
    scales.resize(batch);
    auto& qBuf = scratch.batchQ;
    auto& attnBuf = scratch.batchAttn;
    auto& ffnBuf = scratch.batchFfn;
    auto& qEmbed = scratch.batchQEmbed;
    qEmbed.resize(batch * embed_);
    auto& qFfn = scratch.batchQFfn;
    auto& dots = scratch.dots;

    auto quantizeInto = [&](const float* src, std::size_t n, std::int8_t* dst) {
        return Quantize(src, n, dst);
    };

    for (std::uint32_t l = 0; l < layers_; ++l) {
        const auto& layer = transformerLayers_[l];

        if (layer.kind == 0) {
            const std::size_t layerOff = std::size_t{layer.attnSlot} * kvDim_;
            qBuf.resize(batch * embed_);
            attnBuf.resize(batch * embed_);

            // 1. Attention RMSNorm + batched QKV projection.
            for (std::size_t b = 0; b < batch; ++b) {
                RmsNorm(xs.data() + b * embed_, layer.attnNorm, embed_, 1e-6f, normBuf.data());
                scales[b] = quantizeInto(normBuf.data(), embed_, qEmbed.data() + b * embed_);
            }
            dots.resize(batch * qkvRows);
            DotRowsBatch(layer.wqkv, qkvRows, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.wqkvBias));
            for (std::size_t b = 0; b < batch; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * qkvRows;
                float* qb = qBuf.data() + b * embed_;
                float* curK = states[b].k.data() + layerOff;
                float* curV = states[b].v.data() + layerOff;
                DequantScale(db, layer.wqkvScale, sb, embed_, qb);
                DequantScale(db + embed_, layer.wqkvScale + embed_, sb, kvDim_, curK);
                DequantScale(db + embed_ + kvDim_, layer.wqkvScale + embed_ + kvDim_, sb, kvDim_, curV);
                const std::size_t ropePos = std::min(positions[b], std::size_t{maxSeq_} - 1);
                const float* cosRow = ropeCos_.data() + ropePos * (headDim_ / 2);
                const float* sinRow = ropeSin_.data() + ropePos * (headDim_ / 2);
                ApplyRope(qb, heads_, headDim_, cosRow, sinRow);
                ApplyRope(curK, kvHeads_, headDim_, cosRow, sinRow);
            }

            // 2. Causal GQA Attention (full or sliding window) per token.
            for (std::size_t b = 0; b < batch; ++b) {
                const auto& hk = histK[causalChain ? 0 : b];
                const auto& hv = histV[causalChain ? 0 : b];
                const std::size_t chainExtra = causalChain ? b : 0;
                const std::size_t totalKeys = ctxLen + hk.size() + chainExtra + 1;
                const std::size_t firstKey =
                    (layer.window > 0 && totalKeys > layer.window) ? (totalKeys - layer.window) : 0;
                const std::size_t activeKeys = totalKeys - firstKey;
                scratch.scores.resize(activeKeys);
                const float* qb = qBuf.data() + b * embed_;
                float* ob = attnBuf.data() + b * embed_;
                for (std::uint32_t h = 0; h < heads_; ++h) {
                    const float* qh = qb + std::size_t{h} * headDim_;
                    const std::size_t kvhOff = std::size_t{h / groupSize} * headDim_;
                    float maxScore = -std::numeric_limits<float>::infinity();
                    std::size_t s = 0;
                    if (firstKey < ctxLen) {
                        for (std::size_t i = firstKey; i < ctxLen; ++i, ++s) {
                            const float sc = DotFloat(qh, ctxK + i * stepStride + layerOff + kvhOff, headDim_) * invSqrtD;
                            scratch.scores[s] = sc;
                            maxScore = std::max(maxScore, sc);
                        }
                    }
                    const std::size_t hkStart = firstKey > ctxLen ? firstKey - ctxLen : 0;
                    for (std::size_t i = hkStart; i < hk.size(); ++i, ++s) {
                        const float sc = DotFloat(qh, hk[i] + layerOff + kvhOff, headDim_) * invSqrtD;
                        scratch.scores[s] = sc;
                        maxScore = std::max(maxScore, sc);
                    }
                    const std::size_t chainBase = ctxLen + hk.size();
                    const std::size_t chStart = firstKey > chainBase ? firstKey - chainBase : 0;
                    for (std::size_t i = chStart; i < chainExtra; ++i, ++s) {
                        const float sc = DotFloat(qh, states[i].k.data() + layerOff + kvhOff, headDim_) * invSqrtD;
                        scratch.scores[s] = sc;
                        maxScore = std::max(maxScore, sc);
                    }
                    {
                        const float sc = DotFloat(qh, states[b].k.data() + layerOff + kvhOff, headDim_) * invSqrtD;
                        scratch.scores[s] = sc;
                        maxScore = std::max(maxScore, sc);
                    }
                    SoftmaxInPlace(scratch.scores.data(), activeKeys, maxScore);
                    float* oh = ob + std::size_t{h} * headDim_;
                    std::fill(oh, oh + headDim_, 0.0f);
                    s = 0;
                    if (firstKey < ctxLen) {
                        for (std::size_t i = firstKey; i < ctxLen; ++i, ++s) {
                            AddScaledFloat(oh, ctxV + i * stepStride + layerOff + kvhOff, scratch.scores[s], headDim_);
                        }
                    }
                    for (std::size_t i = hkStart; i < hv.size(); ++i, ++s) {
                        AddScaledFloat(oh, hv[i] + layerOff + kvhOff, scratch.scores[s], headDim_);
                    }
                    for (std::size_t i = chStart; i < chainExtra; ++i, ++s) {
                        AddScaledFloat(oh, states[i].v.data() + layerOff + kvhOff, scratch.scores[s], headDim_);
                    }
                    AddScaledFloat(oh, states[b].v.data() + layerOff + kvhOff, scratch.scores[s], headDim_);
                }
                scales[b] = quantizeInto(ob, embed_, qEmbed.data() + b * embed_);
            }

            // 3. Batched output projection + residual.
            dots.resize(batch * embed_);
            DotRowsBatch(layer.wo, embed_, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.woBias));
            for (std::size_t b = 0; b < batch; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * embed_;
                float* xb = xs.data() + b * embed_;
                DequantAdd(db, layer.woScale, sb, embed_, xb);
            }
        } else {
            // Selective State Space Block: Causal Depthwise Conv1D + RG-LRU.
            const std::size_t sd = layer.ssmDim;
            const std::size_t twoSd = 2 * sd;
            const std::size_t convK = layer.convK;
            const std::size_t histSlots = convK - 1;
            auto& bxBuf = scratch.batchBx;
            auto& byBuf = scratch.batchBy;
            auto& convBuf = scratch.batchConv;
            auto& aiBuf = scratch.batchAi;
            auto& ssmY = scratch.batchSsmY;
            auto& qSsm = scratch.batchQSsm;
            bxBuf.resize(batch * sd);
            byBuf.resize(batch * sd);
            convBuf.resize(batch * sd);
            aiBuf.resize(batch * twoSd);
            ssmY.resize(batch * sd);
            qSsm.resize(batch * sd);

            // 1. RMSNorm + batched input projection -> [bx, by].
            for (std::size_t b = 0; b < batch; ++b) {
                RmsNorm(xs.data() + b * embed_, layer.attnNorm, embed_, 1e-6f, normBuf.data());
                scales[b] = quantizeInto(normBuf.data(), embed_, qEmbed.data() + b * embed_);
            }
            dots.resize(batch * twoSd);
            DotRowsBatch(layer.win, twoSd, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.winBias));
            for (std::size_t b = 0; b < batch; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * twoSd;
                float* bx = bxBuf.data() + b * sd;
                float* by = byBuf.data() + b * sd;
                DequantScale(db, layer.winScale, sb, sd, bx);
                DequantScale(db + sd, layer.winScale + sd, sb, sd, by);
            }

            // 2. Exact causal depthwise Conv1D + update ssmConv history only when needed.
            for (std::size_t b = 0; b < batch; ++b) {
                const State* pState = causalChain ? (parentStates.empty() ? nullptr : parentStates[0])
                                                  : (b < parentStates.size() ? parentStates[b] : nullptr);
                const float* pConv = (pState && !pState->ssmConv.empty()) ? (pState->ssmConv.data() + layer.ssmConvOff) : nullptr;
                float* dst = convBuf.data() + b * sd;
                std::memcpy(dst, layer.convB, sd * sizeof(float));
                for (std::size_t k = 0; k < convK; ++k) {
                    const float* src = nullptr;
                    if (causalChain) {
                        if (b >= k) {
                            src = bxBuf.data() + (b - k) * sd;
                        } else if (pConv) {
                            src = pConv + (k - 1 - b) * sd;
                        }
                    } else {
                        if (k == 0) {
                            src = bxBuf.data() + b * sd;
                        } else if (pConv) {
                            src = pConv + (k - 1) * sd;
                        }
                    }
                    if (!src) continue;
                    const float* wk = layer.convW + k * sd;
                    MulAddFloat(dst, wk, src, sd);
                }
                if (histSlots > 0 && wantsSsm(b)) {
                    float* outConv = states[b].ssmConv.data() + layer.ssmConvOff;
                    for (std::size_t slot = 0; slot < histSlots; ++slot) {
                        const float* src = nullptr;
                        if (causalChain) {
                            if (b >= slot) {
                                src = bxBuf.data() + (b - slot) * sd;
                            } else if (pConv) {
                                src = pConv + (slot - 1 - b) * sd;
                            }
                        } else {
                            if (slot == 0) {
                                src = bxBuf.data() + b * sd;
                            } else if (pConv) {
                                src = pConv + (slot - 1) * sd;
                            }
                        }
                        if (src) {
                            std::memcpy(outConv + slot * sd, src, sd * sizeof(float));
                        } else {
                            std::fill(outConv + slot * sd, outConv + (slot + 1) * sd, 0.0f);
                        }
                    }
                }
                scales[b] = quantizeInto(dst, sd, qSsm.data() + b * sd);
            }

            // 3. Batched selective gate projection -> [ra, ri].
            dots.resize(batch * twoSd);
            DotRowsBatch(layer.wai, twoSd, sd, qSsm.data(), batch, dots.data(), biasPtr(layer.waiRowBias));
            for (std::size_t b = 0; b < batch; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * twoSd;
                float* ai = aiBuf.data() + b * twoSd;
                DequantScaleBias(db, layer.waiScale, layer.waiBias, sb, twoSd, ai);
            }

            // 4. RG-LRU recurrence update + SiLU output gate (AVX2 vectorized).
            scratch.tmpSsmH.resize(sd);
            for (std::size_t b = 0; b < batch; ++b) {
                const float* prevH = nullptr;
                if (causalChain) {
                    if (b > 0) {
                        prevH = wantsSsm(b - 1) ? (states[b - 1].ssmH.data() + layer.ssmHOff) : scratch.tmpSsmH.data();
                    } else if (!parentStates.empty() && parentStates[0] && !parentStates[0]->ssmH.empty()) {
                        prevH = parentStates[0]->ssmH.data() + layer.ssmHOff;
                    }
                } else {
                    if (b < parentStates.size() && parentStates[b] && !parentStates[b]->ssmH.empty()) {
                        prevH = parentStates[b]->ssmH.data() + layer.ssmHOff;
                    }
                }
                float* curH = wantsSsm(b) ? (states[b].ssmH.data() + layer.ssmHOff) : scratch.tmpSsmH.data();
                const float* convB = convBuf.data() + b * sd;
                const float* ra = aiBuf.data() + b * twoSd;
                const float* ri = ra + sd;
                const float* by = byBuf.data() + b * sd;
                float* yb = ssmY.data() + b * sd;
                RgLruStep(ra, ri, layer.decayRate, prevH, convB, by, sd, curH, yb);
                scales[b] = quantizeInto(yb, sd, qSsm.data() + b * sd);
            }

            // 5. Batched SSM output projection + residual.
            dots.resize(batch * embed_);
            DotRowsBatch(layer.wout, embed_, sd, qSsm.data(), batch, dots.data(), biasPtr(layer.woutBias));
            for (std::size_t b = 0; b < batch; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * embed_;
                float* xb = xs.data() + b * embed_;
                DequantAdd(db, layer.woutScale, sb, embed_, xb);
            }
        }

        // 4. FFN RMSNorm + batched gate/up projection + SwiGLU + batched down projection.
        const std::uint32_t layerFfn = layer.ffnDim;
        const std::size_t guRows = 2 * std::size_t{layerFfn};
        ffnBuf.resize(batch * layerFfn);
        qFfn.resize(batch * layerFfn);
        for (std::size_t b = 0; b < batch; ++b) {
            RmsNorm(xs.data() + b * embed_, layer.ffnNorm, embed_, 1e-6f, normBuf.data());
            scales[b] = quantizeInto(normBuf.data(), embed_, qEmbed.data() + b * embed_);
        }
        dots.resize(batch * guRows);
        DotRowsBatch(layer.wgu, guRows, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.wguBias));
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * guRows;
            float* fb = ffnBuf.data() + b * layerFfn;
            SwiGluDequant(db, layer.wguScale, sb, layerFfn, fb);
            scales[b] = quantizeInto(fb, layerFfn, qFfn.data() + b * layerFfn);
        }
        dots.resize(batch * embed_);
        DotRowsBatch(layer.wdown, embed_, layerFfn, qFfn.data(), batch, dots.data(), biasPtr(layer.wdownBias));
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * embed_;
            float* xb = xs.data() + b * embed_;
            DequantAdd(db, layer.wdownScale, sb, embed_, xb);
        }
    }

    for (std::size_t b = 0; b < batch; ++b) {
        if (wantsOutH(b)) RmsNorm(xs.data() + b * embed_, finalNorm_, embed_, 1e-6f, states[b].h.data());
    }
    return states;
}

void SentenceReranker::EvaluateAttentionTree(Memory& store, std::span<const std::uint8_t> needState,
                                             Scratch& scratch) const {
    auto& nodes = store.nodes_;
    const float* ctxK = store.ctxK_.data();
    const float* ctxV = store.ctxV_.data();
    const std::size_t ctxLen = store.ctxLen_;
    // Collect all trie nodes requiring a Transformer state in topological
    // (BFS depth) order so every node's ancestors appear either already cached
    // in `nodes` or at an earlier index in `evalNodes`.
    struct TreeScratch {
        std::vector<std::size_t> depth;
        std::vector<std::vector<std::size_t>> levels;
        std::vector<std::size_t> evalNodes;
        std::vector<std::size_t> evalIdx;
        std::vector<std::size_t> ancOff;
        std::vector<const float*> ancK;
        std::vector<const float*> ancV;
        std::vector<std::size_t> path;
    };
    thread_local TreeScratch ts;
    auto& depth = ts.depth;
    depth.assign(nodes.size(), 0);
    std::size_t maxDepth = 0;
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        depth[i] = depth[nodes[i].parent] + 1;
        if (needState[i]) maxDepth = std::max(maxDepth, depth[i]);
    }
    if (maxDepth == 0) return;

    auto& levels = ts.levels;
    if (levels.size() < maxDepth + 1) levels.resize(maxDepth + 1);
    for (std::size_t d = 0; d <= maxDepth; ++d) levels[d].clear();
    std::size_t batch = 0;
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        if (needState[i]) {
            levels[depth[i]].push_back(i);
            ++batch;
        }
    }
    if (batch == 0) return;

    auto& evalNodes = ts.evalNodes;
    evalNodes.clear();
    if (evalNodes.capacity() < batch) evalNodes.reserve(batch);
    auto& evalIdx = ts.evalIdx;
    evalIdx.assign(nodes.size(), SIZE_MAX);
    for (std::size_t d = 1; d <= maxDepth; ++d) {
        for (const std::size_t u : levels[d]) {
            evalIdx[u] = evalNodes.size();
            evalNodes.push_back(u);
        }
    }

    const std::size_t stepStride = std::size_t{attnLayers_} * kvDim_;
    const std::size_t qkvRows = std::size_t{embed_} + 2 * std::size_t{kvDim_};
    const std::uint32_t groupSize = heads_ / kvHeads_;
    const float invSqrtD = 1.0f / std::sqrt(static_cast<float>(headDim_));
    const auto biasPtr = [](const std::vector<std::int32_t>& v) noexcept -> const std::int32_t* {
        return v.empty() ? nullptr : v.data();
    };

    // Allocate all output State KV buffers up front so their `.data()` pointers
    // remain stable across the entire layer loop and can be referenced directly
    // by descendants' ancestor lists.
    std::vector<State> states(batch);
    auto& xs = scratch.batchXs;
    xs.resize(batch * embed_);
    for (std::size_t b = 0; b < batch; ++b) {
        const std::size_t u = evalNodes[b];
        const std::size_t p = nodes[u].parent;
        const std::size_t parentPos = (evalIdx[p] != SIZE_MAX) ? states[evalIdx[p]].pos : nodes[p].state->pos;
        states[b].pos = parentPos + 1;
        if (stepStride > 0) {
            states[b].k.resize(stepStride);
            states[b].v.resize(stepStride);
        }
        states[b].h.resize(embed_);
        const std::uint32_t piece = nodes[u].piece;
        const std::int8_t* embRow = embedding_ + std::size_t{piece} * embed_;
        const float embScale = embeddingScale_[piece];
        float* xb = xs.data() + b * embed_;
        for (std::uint32_t e = 0; e < embed_; ++e) xb[e] = embScale * static_cast<float>(embRow[e]);
    }

    // Build flat root-to-self ancestor KV pointer arrays for each trie node `b`.
    auto& ancOff = ts.ancOff;
    ancOff.assign(batch + 1, 0);
    auto& ancK = ts.ancK;
    auto& ancV = ts.ancV;
    ancK.clear();
    ancV.clear();
    const std::size_t estAnc = batch * std::min<std::size_t>(maxDepth + 2, 32);
    if (ancK.capacity() < estAnc) ancK.reserve(estAnc);
    if (ancV.capacity() < estAnc) ancV.reserve(estAnc);
    auto& path = ts.path;
    for (std::size_t b = 0; b < batch; ++b) {
        path.clear();
        for (std::size_t up = evalNodes[b];; up = nodes[up].parent) {
            path.push_back(up);
            if (up == 0) break;
        }
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const std::size_t anc = *it;
            const State& st = (evalIdx[anc] != SIZE_MAX) ? states[evalIdx[anc]] : *nodes[anc].state;
            ancK.push_back(st.k.data());
            ancV.push_back(st.v.data());
        }
        ancOff[b + 1] = ancK.size();
    }

    auto& scales = scratch.batchScales;
    scales.resize(batch);
    auto& qBuf = scratch.batchQ;
    auto& attnBuf = scratch.batchAttn;
    auto& ffnBuf = scratch.batchFfn;
    auto& qEmbed = scratch.batchQEmbed;
    qEmbed.resize(batch * embed_);
    auto& qFfn = scratch.batchQFfn;
    auto& dots = scratch.dots;

    ScopedTreePool pool(batch >= 32);
    const std::size_t parElemWorkers = (batch >= 96) ? 4 : 1;
    const std::size_t attnWorkers = (batch >= 96) ? 8 : ((batch >= 32) ? 4 : 1);

    for (std::uint32_t l = 0; l < layers_; ++l) {
        const auto& layer = transformerLayers_[l];
        const std::size_t layerOff = std::size_t{layer.attnSlot} * kvDim_;
        qBuf.resize(batch * embed_);
        attnBuf.resize(batch * embed_);

        // 1. Attention RMSNorm + single batched QKV projection for entire trie.
        pool.Run(batch, 16, parElemWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            thread_local std::vector<float> tlsNorm;
            if (tlsNorm.size() < embed_) tlsNorm.resize(embed_);
            for (std::size_t b = b0; b < b1; ++b) {
                RmsNorm(xs.data() + b * embed_, layer.attnNorm, embed_, 1e-6f, tlsNorm.data());
                scales[b] = Quantize(tlsNorm.data(), embed_, qEmbed.data() + b * embed_);
            }
        });
        dots.resize(batch * qkvRows);
        DotRowsBatch(layer.wqkv, qkvRows, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.wqkvBias));
        pool.Run(batch, 16, parElemWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            for (std::size_t b = b0; b < b1; ++b) {
                const float sb = scales[b];
                const std::int32_t* db = dots.data() + b * qkvRows;
                float* qb = qBuf.data() + b * embed_;
                float* curK = states[b].k.data() + layerOff;
                float* curV = states[b].v.data() + layerOff;
                DequantScale(db, layer.wqkvScale, sb, embed_, qb);
                DequantScale(db + embed_, layer.wqkvScale + embed_, sb, kvDim_, curK);
                DequantScale(db + embed_ + kvDim_, layer.wqkvScale + embed_ + kvDim_, sb, kvDim_, curV);
                const std::size_t ropePos = std::min(states[b].pos, std::size_t{maxSeq_} - 1);
                const float* cosRow = ropeCos_.data() + ropePos * (headDim_ / 2);
                const float* sinRow = ropeSin_.data() + ropePos * (headDim_ / 2);
                ApplyRope(qb, heads_, headDim_, cosRow, sinRow);
                ApplyRope(curK, kvHeads_, headDim_, cosRow, sinRow);
            }
        });

        // 2. Exact causal tree GQA Attention (context + trie ancestors + self),
        // grouped by KV head so each ancestor K/V cache line is loaded once
        // across all `groupSize` query heads (bit-exact with per-head loop).
        pool.Run(batch, 8, attnWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            thread_local std::vector<float> tlsScores;
            thread_local std::vector<float> tlsMax;
            if (tlsMax.size() < groupSize) tlsMax.resize(groupSize);
            for (std::size_t b = b0; b < b1; ++b) {
                const std::size_t aBegin = ancOff[b];
                const std::size_t aLen = ancOff[b + 1] - aBegin;
                const std::size_t totalKeys = ctxLen + aLen;
                const std::size_t firstKey =
                    (layer.window > 0 && totalKeys > layer.window) ? (totalKeys - layer.window) : 0;
                const std::size_t activeKeys = totalKeys - firstKey;
                const std::size_t neededScores = std::size_t{groupSize} * activeKeys;
                if (tlsScores.size() < neededScores) tlsScores.resize(neededScores);
                const float* qb = qBuf.data() + b * embed_;
                float* ob = attnBuf.data() + b * embed_;
                const std::size_t ancStart = firstKey > ctxLen ? firstKey - ctxLen : 0;
                for (std::uint32_t kvh = 0; kvh < kvHeads_; ++kvh) {
                    const std::size_t kvhOff = std::size_t{kvh} * headDim_;
                    const std::uint32_t hBase = kvh * groupSize;
                    for (std::uint32_t g = 0; g < groupSize; ++g) {
                        tlsMax[g] = -std::numeric_limits<float>::infinity();
                    }
                    std::size_t s = 0;
                    if (firstKey < ctxLen) {
                        for (std::size_t i = firstKey; i < ctxLen; ++i, ++s) {
                            const float* kp = ctxK + i * stepStride + layerOff + kvhOff;
                            for (std::uint32_t g = 0; g < groupSize; ++g) {
                                const float* qh = qb + std::size_t{hBase + g} * headDim_;
                                const float sc = DotFloat(qh, kp, headDim_) * invSqrtD;
                                tlsScores[std::size_t{g} * activeKeys + s] = sc;
                                if (sc > tlsMax[g]) tlsMax[g] = sc;
                            }
                        }
                    }
                    for (std::size_t i = ancStart; i < aLen; ++i, ++s) {
                        const float* kp = ancK[aBegin + i] + layerOff + kvhOff;
                        for (std::uint32_t g = 0; g < groupSize; ++g) {
                            const float* qh = qb + std::size_t{hBase + g} * headDim_;
                            const float sc = DotFloat(qh, kp, headDim_) * invSqrtD;
                            tlsScores[std::size_t{g} * activeKeys + s] = sc;
                            if (sc > tlsMax[g]) tlsMax[g] = sc;
                        }
                    }
                    for (std::uint32_t g = 0; g < groupSize; ++g) {
                        SoftmaxInPlace(tlsScores.data() + std::size_t{g} * activeKeys, activeKeys, tlsMax[g]);
                        float* oh = ob + std::size_t{hBase + g} * headDim_;
                        std::fill(oh, oh + headDim_, 0.0f);
                    }
                    s = 0;
                    if (firstKey < ctxLen) {
                        for (std::size_t i = firstKey; i < ctxLen; ++i, ++s) {
                            const float* vp = ctxV + i * stepStride + layerOff + kvhOff;
                            for (std::uint32_t g = 0; g < groupSize; ++g) {
                                float* oh = ob + std::size_t{hBase + g} * headDim_;
                                AddScaledFloat(oh, vp, tlsScores[std::size_t{g} * activeKeys + s], headDim_);
                            }
                        }
                    }
                    for (std::size_t i = ancStart; i < aLen; ++i, ++s) {
                        const float* vp = ancV[aBegin + i] + layerOff + kvhOff;
                        for (std::uint32_t g = 0; g < groupSize; ++g) {
                            float* oh = ob + std::size_t{hBase + g} * headDim_;
                            AddScaledFloat(oh, vp, tlsScores[std::size_t{g} * activeKeys + s], headDim_);
                        }
                    }
                }
                scales[b] = Quantize(ob, embed_, qEmbed.data() + b * embed_);
            }
        });

        // 3. Single batched output projection + residual + FFN RMSNorm + Quantize.
        dots.resize(batch * embed_);
        DotRowsBatch(layer.wo, embed_, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.woBias));
        const std::uint32_t layerFfn = layer.ffnDim;
        const std::size_t guRows = 2 * std::size_t{layerFfn};
        ffnBuf.resize(batch * layerFfn);
        qFfn.resize(batch * layerFfn);
        pool.Run(batch, 16, parElemWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            thread_local std::vector<float> tlsNorm;
            if (tlsNorm.size() < embed_) tlsNorm.resize(embed_);
            for (std::size_t b = b0; b < b1; ++b) {
                float* xb = xs.data() + b * embed_;
                DequantAdd(dots.data() + b * embed_, layer.woScale, scales[b], embed_, xb);
                RmsNorm(xb, layer.ffnNorm, embed_, 1e-6f, tlsNorm.data());
                scales[b] = Quantize(tlsNorm.data(), embed_, qEmbed.data() + b * embed_);
            }
        });
        dots.resize(batch * guRows);
        DotRowsBatch(layer.wgu, guRows, embed_, qEmbed.data(), batch, dots.data(), biasPtr(layer.wguBias));
        pool.Run(batch, 16, parElemWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            for (std::size_t b = b0; b < b1; ++b) {
                float* fb = ffnBuf.data() + b * layerFfn;
                SwiGluDequant(dots.data() + b * guRows, layer.wguScale, scales[b], layerFfn, fb);
                scales[b] = Quantize(fb, layerFfn, qFfn.data() + b * layerFfn);
            }
        });
        dots.resize(batch * embed_);
        DotRowsBatch(layer.wdown, embed_, layerFfn, qFfn.data(), batch, dots.data(), biasPtr(layer.wdownBias));
        pool.Run(batch, 16, parElemWorkers, [&](std::size_t b0, std::size_t b1) noexcept {
            for (std::size_t b = b0; b < b1; ++b) {
                DequantAdd(dots.data() + b * embed_, layer.wdownScale, scales[b], embed_, xs.data() + b * embed_);
            }
        });
    }

    for (std::size_t b = 0; b < batch; ++b) {
        RmsNorm(xs.data() + b * embed_, finalNorm_, embed_, 1e-6f, states[b].h.data());
        nodes[evalNodes[b]].state = std::move(states[b]);
    }
}

double SentenceReranker::ScoreSelfNormalized(const State& state, std::uint32_t piece) const noexcept {
    const std::int8_t* row = embedding_ + std::size_t{piece} * embed_;
    const float dot = DotFloatInt8(state.h.data(), row, embed_);
    const float bias = outBias_ ? outBias_[piece] : 0.0f;
    return static_cast<double>(embeddingScale_[piece] * dot + bias);
}

void SentenceReranker::NextLogits(const State& state, Scratch& scratch, std::vector<float>& logits,
                                  float& logSum) const {
    if (version_ == kVersion2) {
        const float sp = Quantize(state.h, scratch.qp);
        scratch.dots.resize(vocab_);
        DotRows(embedding_, vocab_, embed_, scratch.qp.data(), scratch.dots.data(),
                embeddingBias_.empty() ? nullptr : embeddingBias_.data());
        logits.resize(vocab_);
        float largest = -std::numeric_limits<float>::infinity();
        for (std::uint32_t v = 0; v < vocab_; ++v) {
            const float val = embeddingScale_[v] * sp * static_cast<float>(scratch.dots[v]) +
                              (outBias_ ? outBias_[v] : 0.0f);
            logits[v] = val;
            largest = std::max(largest, val);
        }
        logSum = largest + std::log(SumExp(logits.data(), vocab_, largest));
        return;
    }
    scratch.projected.resize(embed_);
    DotRowsFloat(projection_, embed_, hidden_, state.h.data(), projectionBias_, scratch.projected.data());
    const float sp = Quantize(scratch.projected, scratch.qp);
    scratch.dots.resize(vocab_);
    DotRows(embedding_, vocab_, embed_, scratch.qp.data(), scratch.dots.data());
    logits.resize(vocab_);
    const float largest = ScaleAndMax(scratch.dots.data(), embeddingScale_, sp, vocab_, logits.data());
    logSum = largest + std::log(SumExp(logits.data(), vocab_, largest));
}

std::vector<double> SentenceReranker::Evaluate(std::span<const std::wstring> sentences, std::wstring_view context,
                                               Memory* memory, bool relative) const {
    if (!IsOpen() || sentences.empty()) return std::vector<double>(sentences.size(), 0.0);
    std::vector<std::vector<std::uint32_t>> pieceLists;
    pieceLists.reserve(sentences.size());
    for (const auto& sentence : sentences) {
        auto pieces = Pieces(sentence);
        pieces.push_back(end_);
        pieceLists.push_back(std::move(pieces));
    }
    return EvaluatePieceLists(pieceLists, context, memory, relative);
}

std::vector<double> SentenceReranker::EvaluateReversed(std::span<const std::wstring> sentences,
                                                       std::wstring_view context) const {
    if (!IsOpen() || sentences.empty()) return std::vector<double>(sentences.size(), 0.0);
    std::vector<std::uint32_t> revContext;
    if (!context.empty() && contextPieces_ > 0) {
        auto ctx = Pieces(context);
        if (ctx.size() > contextPieces_) ctx.erase(ctx.begin(), ctx.end() - static_cast<std::ptrdiff_t>(contextPieces_));
        std::reverse(ctx.begin(), ctx.end());
        revContext = std::move(ctx);
    }
    std::vector<std::vector<std::uint32_t>> pieceLists;
    pieceLists.reserve(sentences.size());
    const std::size_t maxLen = maxSeq_ > 2 ? maxSeq_ - 2 : 1;
    for (const auto& sentence : sentences) {
        auto pieces = Pieces(sentence);
        std::reverse(pieces.begin(), pieces.end());
        if (!revContext.empty()) {
            pieces.push_back(separator_);
            pieces.insert(pieces.end(), revContext.begin(), revContext.end());
        }
        if (pieces.size() > maxLen) pieces.resize(maxLen);
        pieces.push_back(end_);
        pieceLists.push_back(std::move(pieces));
    }
    return EvaluatePieceLists(pieceLists, {}, nullptr, true);
}

std::vector<double> SentenceReranker::EvaluatePieceLists(std::span<const std::vector<std::uint32_t>> pieceLists,
                                                         std::wstring_view context, Memory* memory,
                                                         bool relative) const {
    std::vector<double> result(pieceLists.size(), 0.0);
    if (!IsOpen() || pieceLists.empty()) return result;
    thread_local Scratch scratch;
    Memory local;
    Memory& store = memory ? *memory : local;
    constexpr std::size_t kMostNodes = 2048;
    auto& nodes = store.nodes_;
    if (nodes.empty() || store.context_ != context || nodes.size() > kMostNodes) {
        nodes.clear();
        store.context_ = std::wstring(context);
        auto& root = nodes.emplace_back();
        root.scored = true;
        if (version_ == kVersion2) {
            root.state = StartTransformer(context, store.ctxK_, store.ctxV_, store.ctxLen_, scratch);
        } else {
            root.state = Start(context, scratch);
        }
    }
    std::vector<std::size_t> ends(pieceLists.size());
    for (std::size_t s = 0; s < pieceLists.size(); ++s) {
        const auto& pieces = pieceLists[s];
        std::size_t at = 0;
        for (const std::uint32_t piece : pieces) {
            std::size_t next = 0;
            for (const std::size_t child : nodes[at].children) {
                if (nodes[child].piece == piece) next = child;
            }
            if (next == 0) {
                next = nodes.size();
                nodes[at].children.push_back(next);
                Memory::Node child;
                child.piece = piece;
                child.parent = at;
                nodes.push_back(std::move(child));
            }
            at = next;
        }
        ends[s] = at;
    }
    // Lowest common ancestor of all sentences in this call: when only score
    // differences matter (`relative`), edges above `lca` contribute the exact
    // same constant to every sentence and need no NextLogits() call.
    std::size_t lca = 0;
    if (relative && !ends.empty()) {
        auto pathToRoot = [&](std::size_t node) {
            std::vector<std::size_t> path;
            for (std::size_t u = node;; u = nodes[u].parent) {
                path.push_back(u);
                if (u == 0) break;
            }
            std::reverse(path.begin(), path.end());
            return path;
        };
        auto common = pathToRoot(ends[0]);
        std::size_t depth = common.size();
        for (std::size_t s = 1; s < ends.size() && depth > 1; ++s) {
            const auto path = pathToRoot(ends[s]);
            std::size_t k = 0;
            const std::size_t limit = std::min(depth, path.size());
            while (k < limit && common[k] == path[k]) ++k;
            depth = k;
        }
        lca = depth > 0 ? common[depth - 1] : 0;
    }
    // Mark nodes strictly below `lca` that belong to this batch and still
    // need edgeLogProb.
    std::vector<std::uint8_t> needed(nodes.size(), 0);
    for (const std::size_t end : ends) {
        for (std::size_t u = end; u != lca && !needed[u]; u = nodes[u].parent) {
            needed[u] = 1;
            if (u == 0) break;
        }
    }
    if (version_ == kVersion2) {
        // Compute all needed Transformer states in BFS depth batches (grouping
        // unbranched chains into a single causal prefill batch) to share weight
        // memory loads across multiple trie nodes.
        std::vector<std::uint8_t> needState(nodes.size(), 0);
        for (std::size_t at = 0; at < nodes.size(); ++at) {
            const bool needHere = std::any_of(nodes[at].children.begin(), nodes[at].children.end(),
                                              [&](std::size_t child) { return needed[child] && !nodes[child].scored; });
            if (!needHere) continue;
            for (std::size_t up = at; !nodes[up].state && !needState[up]; up = nodes[up].parent) {
                needState[up] = 1;
                if (up == 0) break;
            }
        }
        if (ssmLayers_ == 0) {
            // Pure-attention model: evaluate the entire trie in a single
            // layer-major pass so weights are read once instead of once per
            // trie depth (bit-exact with depth-by-depth evaluation).
            EvaluateAttentionTree(store, needState, scratch);
        } else {
        std::vector<std::size_t> depth(nodes.size(), 0);
        std::size_t maxDepth = 0;
        for (std::size_t i = 1; i < nodes.size(); ++i) {
            depth[i] = depth[nodes[i].parent] + 1;
            if (needState[i]) maxDepth = std::max(maxDepth, depth[i]);
        }
        std::vector<std::vector<std::size_t>> levels(maxDepth + 1);
        for (std::size_t i = 1; i < nodes.size(); ++i) {
            if (needState[i]) levels[depth[i]].push_back(i);
        }
        std::vector<std::size_t> computed;
        auto gatherAncestors = [&](std::size_t parentNode, std::vector<const float*>& hk,
                                   std::vector<const float*>& hv) {
            computed.clear();
            for (std::size_t up = parentNode;; up = nodes[up].parent) {
                computed.push_back(up);
                if (up == 0) break;
            }
            hk.reserve(computed.size());
            hv.reserve(computed.size());
            for (auto it = computed.rbegin(); it != computed.rend(); ++it) {
                hk.push_back(nodes[*it].state->k.data());
                hv.push_back(nodes[*it].state->v.data());
            }
        };
        for (std::size_t d = 1; d <= maxDepth; ++d) {
            if (levels[d].empty()) continue;
            if (levels[d].size() == 1) {
                // Extend unbranched chain across consecutive depths.
                std::vector<std::size_t> chain{levels[d][0]};
                while (d + 1 <= maxDepth && levels[d + 1].size() == 1 && nodes[levels[d + 1][0]].parent == chain.back()) {
                    ++d;
                    chain.push_back(levels[d][0]);
                }
                std::vector<std::uint32_t> chainPieces(chain.size());
                std::vector<std::size_t> chainPos(chain.size());
                const std::size_t basePos = nodes[nodes[chain[0]].parent].state->pos + 1;
                for (std::size_t i = 0; i < chain.size(); ++i) {
                    chainPieces[i] = nodes[chain[i]].piece;
                    chainPos[i] = basePos + i;
                }
                std::vector<std::vector<const float*>> hk(1), hv(1);
                if (attnLayers_ > 0) gatherAncestors(nodes[chain[0]].parent, hk[0], hv[0]);
                const State* pState = &*nodes[nodes[chain[0]].parent].state;
                auto states = StepTransformerBatch(chainPieces, chainPos, store.ctxK_.data(), store.ctxV_.data(),
                                                   store.ctxLen_, hk, hv, std::span<const State* const>(&pState, 1),
                                                   true, scratch);
                for (std::size_t i = 0; i < chain.size(); ++i) nodes[chain[i]].state = std::move(states[i]);
            } else {
                const auto& level = levels[d];
                std::vector<std::uint32_t> levelPieces(level.size());
                std::vector<std::size_t> levelPos(level.size());
                std::vector<std::vector<const float*>> hk(level.size()), hv(level.size());
                std::vector<const State*> parents(level.size());
                std::vector<std::uint8_t> keepSsm(level.size(), 0);
                for (std::size_t i = 0; i < level.size(); ++i) {
                    const std::size_t u = level[i];
                    levelPieces[i] = nodes[u].piece;
                    levelPos[i] = nodes[nodes[u].parent].state->pos + 1;
                    parents[i] = &*nodes[nodes[u].parent].state;
                    if (attnLayers_ > 0) gatherAncestors(nodes[u].parent, hk[i], hv[i]);
                    if (ssmLayers_ > 0) {
                        // Only retain SSM state if this node has a child whose
                        // state will be evaluated (or may be reused in memory).
                        keepSsm[i] = (memory != nullptr) ||
                                     std::any_of(nodes[u].children.begin(), nodes[u].children.end(),
                                                 [&](std::size_t ch) { return needState[ch] != 0; })
                                         ? 1
                                         : 0;
                    }
                }
                auto states = StepTransformerBatch(levelPieces, levelPos, store.ctxK_.data(), store.ctxV_.data(),
                                                   store.ctxLen_, hk, hv, parents, false, scratch, true, keepSsm);
                for (std::size_t i = 0; i < level.size(); ++i) nodes[level[i]].state = std::move(states[i]);
            }
        }
        }
    }
    for (std::size_t at = 0; at < nodes.size(); ++at) {
        const bool needHere = std::any_of(nodes[at].children.begin(), nodes[at].children.end(),
                                          [&](std::size_t child) { return needed[child] && !nodes[child].scored; });
        if (!needHere) continue;
        if (!nodes[at].state) {
            std::vector<std::size_t> path;
            for (std::size_t up = at; !nodes[up].state; up = nodes[up].parent) path.push_back(up);
            for (auto it = path.rbegin(); it != path.rend(); ++it) {
                nodes[*it].state = Step(*nodes[nodes[*it].parent].state, nodes[*it].piece, scratch);
            }
        }
        // Self-normalization (log Z ~= 0) can lose calibration on UTF-8
        // byte-fallback continuations (out-of-vocabulary characters) where
        // unnormalized logits exceed 0 (>100% probability). Fall back to exact
        // log-softmax when a byte-fallback transition produces a positive logit,
        // keeping normal vocabulary tokens on the fast self-normalized path so
        // CAD context/no-context differences stay symmetric.
        bool exactSoftmax = !selfNormalized_;
        if (!exactSoftmax) {
            const bool parentIsByte = at > 0 && IsBytePiece(nodes[at].piece);
            for (const std::size_t child : nodes[at].children) {
                if (nodes[child].scored) continue;
                const double lp = ScoreSelfNormalized(*nodes[at].state, nodes[child].piece);
                if (lp > 0.0 && (parentIsByte || IsBytePiece(nodes[child].piece))) {
                    exactSoftmax = true;
                    break;
                }
                nodes[child].edgeLogProb = lp;
            }
        }
        if (exactSoftmax) {
            float logSum = 0;
            NextLogits(*nodes[at].state, scratch, scratch.logits, logSum);
            for (const std::size_t child : nodes[at].children) {
                if (nodes[child].scored) continue;
                nodes[child].edgeLogProb = static_cast<double>(scratch.logits[nodes[child].piece] - logSum);
                nodes[child].scored = true;
            }
        } else {
            for (const std::size_t child : nodes[at].children) {
                if (!nodes[child].scored) nodes[child].scored = true;
            }
        }
    }
    for (std::size_t s = 0; s < pieceLists.size(); ++s) {
        double sum = 0.0;
        for (std::size_t u = ends[s]; u != lca; u = nodes[u].parent) {
            sum += nodes[u].edgeLogProb;
            if (u == 0) break;
        }
        result[s] = sum;
    }
    return result;
}

std::vector<double> SentenceReranker::LogProbabilities(std::span<const std::wstring> sentences,
                                                       std::wstring_view context, Memory* memory) const {
    return Evaluate(sentences, context, memory, false);
}

std::vector<std::pair<std::size_t, double>> SentenceReranker::PieceSurprisals(std::wstring_view sentence,
                                                                              std::wstring_view context,
                                                                              Memory* memory) const {
    std::vector<std::pair<std::size_t, double>> out;
    if (!IsOpen() || !memory || memory->nodes_.empty() || memory->context_ != context) return out;
    const std::wstring normalized = Normalized(sentence);
    if (normalized.size() <= 1) return out;
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        starts.push_back(i);
        if (normalized[i] >= 0xD800 && normalized[i] <= 0xDBFF && i + 1 < normalized.size() &&
            normalized[i + 1] >= 0xDC00 && normalized[i + 1] <= 0xDFFF) {
            ++i;
        }
    }
    starts.push_back(normalized.size());
    const std::size_t n = starts.size() - 1;
    std::vector<Best> best(n + 1);
    best[0].score = 0;
    const std::wstring_view normalizedView(normalized);
    for (std::size_t i = 0; i < n; ++i) {
        if (best[i].score == kNone) continue;
        bool single = false;
        for (std::size_t j = i + 1; j <= n && starts[j] - starts[i] <= longestPiece_; ++j) {
            const auto found = pieces_.find(normalizedView.substr(starts[i], starts[j] - starts[i]));
            if (found == pieces_.end()) continue;
            single = single || j == i + 1;
            const double score = best[i].score + found->second.score;
            if (score > best[j].score) best[j] = {score, i, found->second.id, false};
        }
        if (!single) {
            const double score = best[i].score + unknownScore_;
            if (score > best[i + 1].score) best[i + 1] = {score, i, 0, true};
        }
    }
    std::vector<std::size_t> path;
    for (std::size_t at = n; at > 0; at = best[at].from) path.push_back(at);
    std::reverse(path.begin(), path.end());
    std::vector<std::pair<std::uint32_t, std::size_t>> pieces;
    for (const std::size_t end : path) {
        const Best& step = best[end];
        // Subtract 1 for the leading ▁ injected by Normalized(), clamping at 0.
        const std::size_t charEnd = starts[end] > 0 ? starts[end] - 1 : 0;
        if (!step.unknown) {
            pieces.emplace_back(step.id, charEnd);
            continue;
        }
        const std::size_t begin = starts[step.from];
        char32_t c = normalized[begin];
        if (starts[end] - begin == 2) c = 0x10000 + ((c - 0xD800) << 10) + (normalized[begin + 1] - 0xDC00);
        std::vector<std::uint8_t> utf8;
        AppendUtf8(c, utf8);
        for (const std::uint8_t b : utf8) pieces.emplace_back(bytePiece_[b], charEnd);
    }
    const auto& nodes = memory->nodes_;
    std::size_t at = 0;
    out.reserve(pieces.size());
    for (const auto& [piece, charEnd] : pieces) {
        std::size_t next = 0;
        for (const std::size_t child : nodes[at].children) {
            if (nodes[child].piece == piece) {
                next = child;
                break;
            }
        }
        if (next == 0) {
            out.clear();
            return out;
        }
        if (nodes[next].scored) {
            out.emplace_back(charEnd, nodes[next].edgeLogProb);
        } else if (selfNormalized_ && nodes[at].state) {
            out.emplace_back(charEnd, ScoreSelfNormalized(*nodes[at].state, piece));
        }
        at = next;
    }
    return out;
}

std::size_t SentenceReranker::Choose(std::span<const std::wstring> sentences, std::size_t ranked,
                                     double penalty, std::wstring_view context,
                                     std::vector<std::pair<double, double>>* scored, Memory* memory) const {
    ranked = std::min(ranked, sentences.size());
    const std::size_t count =
        (version_ >= kVersion2 && !prior_.empty()) ? ranked : std::min(ranked, prior_.size());
    if (!IsOpen() || count + (sentences.size() - ranked) < 2 || count == 0) return 0;
    const auto priorOf = [&](std::size_t i) noexcept {
        return i < count ? prior_[std::min(i, prior_.size() - 1)] : prior_.back() - penalty;
    };
    std::vector<std::wstring> read(sentences.begin(), sentences.begin() + static_cast<std::ptrdiff_t>(count));
    read.insert(read.end(), sentences.begin() + static_cast<std::ptrdiff_t>(ranked), sentences.end());
    auto logProbabilities = Evaluate(read, context, memory, true);
    const std::size_t sentChars = CodePoints(sentences[0]);
    const std::size_t ctxChars = CodePoints(context);
    const bool useCad = cadBeta_ > 0.0f && ctxChars >= 4 && version_ >= kVersion2 && read.size() >= 2;
    const bool useBwd = !useCad && backward_ && backward_->IsOpen() && backwardWeight_ > 0.0f && sentChars >= 9 &&
                        read.size() >= 2;
    if (useCad || useBwd) {
        // Run at most one secondary pass (CAD when context is present, or
        // Backward Twin on long context-free sentences) on candidate 0 plus
        // the top forward candidates to keep latency minimal.
        constexpr std::size_t kSecondaryTop = 6;
        std::vector<std::size_t> active;
        active.reserve(std::min(read.size(), kSecondaryTop));
        active.push_back(0);
        std::vector<std::size_t> rest;
        rest.reserve(read.size() - 1);
        for (std::size_t i = 1; i < read.size(); ++i) rest.push_back(i);
        if (rest.size() > kSecondaryTop - 1) {
            std::partial_sort(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(kSecondaryTop - 1), rest.end(),
                              [&](std::size_t a, std::size_t b) { return logProbabilities[a] > logProbabilities[b]; });
            rest.resize(kSecondaryTop - 1);
        }
        for (const std::size_t idx : rest) active.push_back(idx);
        if (active.size() >= 2) {
            std::vector<std::wstring> subset;
            subset.reserve(active.size());
            for (const std::size_t idx : active) subset.push_back(read[idx]);
            const double ctx0 = logProbabilities[0];
            if (useCad) {
                const double ctxRamp = std::min(1.0, static_cast<double>(ctxChars) / 12.0);
                // Safe exact skip: if CAD is capped and even the maximum
                // possible CAD boost cannot bring any alternate within range of
                // candidate 0, skip the redundant no-context pass.
                bool needCadPass = true;
                if (cadCap_ > 0.0f) {
                    const double maxCadBoost = static_cast<double>(cadBeta_) * ctxRamp * static_cast<double>(cadCap_);
                    double bestAltGap = -std::numeric_limits<double>::infinity();
                    for (std::size_t j = 1; j < active.size(); ++j) {
                        bestAltGap = std::max(bestAltGap, logProbabilities[active[j]] - ctx0);
                    }
                    const double skipThreshold = (scored == nullptr) ? -1.0 : -8.0;
                    if (bestAltGap + maxCadBoost < skipThreshold) needCadPass = false;
                }
                if (needCadPass) {
                    const auto noContext = Evaluate(subset, {}, memory ? &memory->NoCtx() : nullptr, true);
                    if (noContext.size() == active.size()) {
                        const double noCtx0 = noContext[0];
                        for (std::size_t j = 1; j < active.size(); ++j) {
                            const std::size_t idx = active[j];
                            double pmi = (logProbabilities[idx] - ctx0) - (noContext[j] - noCtx0);
                            if (cadCap_ > 0.0f) pmi = std::clamp(pmi, -static_cast<double>(cadCap_), static_cast<double>(cadCap_));
                            logProbabilities[idx] += static_cast<double>(cadBeta_) * ctxRamp * pmi;
                        }
                    }
                }
            } else if (useBwd) {
                // Backward twin specializes in right-to-left within-sentence structure
                // (rev(S)) when no preceding context is available.
                const auto bwd = backward_->EvaluateReversed(subset, {});
                if (bwd.size() == active.size()) {
                    const double bwd0 = bwd[0];
                    for (std::size_t j = 1; j < active.size(); ++j) {
                        logProbabilities[active[j]] += static_cast<double>(backwardWeight_) * (bwd[j] - bwd0);
                    }
                }
            }
        }
    }
    const double readChars = static_cast<double>(CodePoints(sentences[0]) + (rampWithContext_ ? ctxChars : 0));
    const double ramp = rampChars_ > 0 ? std::min(1.0, readChars / static_cast<double>(rampChars_)) : 1.0;
    if (companion_ && companion_->IsOpen() && companionWeight_ > 0.0f && read.size() >= 2) {
        constexpr std::size_t kCompTop = 5;
        std::vector<std::size_t> order(read.size());
        for (std::size_t i = 0; i < read.size(); ++i) order[i] = i;
        const auto primaryScore = [&](std::size_t i) {
            return weight_ * ramp * scale_ * logProbabilities[i] + priorOf(i);
        };
        std::sort(order.begin(), order.end(),
                  [&](std::size_t a, std::size_t b) { return primaryScore(a) > primaryScore(b); });
        const double topGap = primaryScore(order[0]) - primaryScore(order[1]);
        if (companionGateMargin_ <= 0.0f || topGap < static_cast<double>(companionGateMargin_)) {
            std::vector<std::size_t> active;
            active.reserve(std::min(read.size(), kCompTop + 1));
            active.push_back(0);
            for (const std::size_t idx : order) {
                if (idx == 0) continue;
                active.push_back(idx);
                if (active.size() >= kCompTop) break;
            }
            std::vector<std::wstring> subset;
            subset.reserve(active.size());
            for (const std::size_t idx : active) subset.push_back(read[idx]);
            auto compLp = companion_->Evaluate(subset, context, nullptr, true);
            if (compLp.size() == active.size()) {
                if (useCad) {
                    const double ctxRamp = std::min(1.0, static_cast<double>(ctxChars) / 12.0);
                    const auto compNo = companion_->Evaluate(subset, {}, nullptr, true);
                    if (compNo.size() == active.size()) {
                        const double c0 = compLp[0];
                        const double n0 = compNo[0];
                        for (std::size_t j = 1; j < active.size(); ++j) {
                            double pmi = (compLp[j] - c0) - (compNo[j] - n0);
                            if (cadCap_ > 0.0f) {
                                pmi = std::clamp(pmi, -static_cast<double>(cadCap_), static_cast<double>(cadCap_));
                            }
                            compLp[j] += static_cast<double>(cadBeta_) * ctxRamp * pmi;
                        }
                    }
                }
                const double comp0 = compLp[0];
                const double w = std::clamp(static_cast<double>(companionWeight_), 0.0, 1.0);
                for (std::size_t j = 1; j < active.size(); ++j) {
                    const std::size_t idx = active[j];
                    logProbabilities[idx] =
                        (1.0 - w) * logProbabilities[idx] + w * (logProbabilities[0] + (compLp[j] - comp0));
                }
            }
        }
    }
    std::size_t best = 0;
    std::vector<double> scores(read.size());
    for (std::size_t i = 0; i < read.size(); ++i) {
        const double prior = priorOf(i);
        scores[i] = weight_ * ramp * scale_ * logProbabilities[i] + prior;
        if (scores[i] > scores[best]) best = i;
    }
    if (scored) {
        scored->assign(sentences.size(), {0.0, 0.0});
        for (std::size_t i = 0; i < read.size(); ++i) {
            const double prior = priorOf(i);
            (*scored)[i < count ? i : ranked + (i - count)] = {weight_ * ramp * scale_ * logProbabilities[i], prior};
        }
    }
    if (scores[best] - scores[0] <= margin_) return 0;
    return best < count ? best : ranked + (best - count);
}

SentenceReranker::Reader::Reader(const SentenceReranker& model, std::wstring_view context) : model_(model) {
    auto& root = nodes_.emplace_back();
    if (model_.IsOpen()) {
        Scratch scratch;
        if (model_.version_ == kVersion2) {
            root.state = model_.StartTransformer(context, ctxK_, ctxV_, ctxLen_, scratch);
        } else {
            root.state = model_.Start(context, scratch);
        }
    }
}

const SentenceReranker::State& SentenceReranker::Reader::StateOf(std::size_t node) {
    // The nearest node with its state, then down from there.
    std::vector<std::size_t> path;
    for (std::size_t at = node; !nodes_[at].state; at = nodes_[at].parent) path.push_back(at);
    Scratch scratch;
    if (model_.version_ == kVersion2 && !path.empty()) {
        std::vector<std::vector<const float*>> hk(1), hv(1);
        if (model_.attnLayers_ > 0) {
            std::vector<std::size_t> computed;
            for (std::size_t up = nodes_[path.back()].parent;; up = nodes_[up].parent) {
                computed.push_back(up);
                if (up == 0) break;
            }
            for (auto it = computed.rbegin(); it != computed.rend(); ++it) {
                hk[0].push_back(nodes_[*it].state->k.data());
                hv[0].push_back(nodes_[*it].state->v.data());
            }
        }
        std::vector<std::uint32_t> chainPieces;
        std::vector<std::size_t> chainPos;
        chainPieces.reserve(path.size());
        chainPos.reserve(path.size());
        const std::size_t basePos = nodes_[nodes_[path.back()].parent].state->pos + 1;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            chainPieces.push_back(nodes_[*it].piece);
            chainPos.push_back(basePos + chainPieces.size() - 1);
        }
        const State* pState = &*nodes_[nodes_[path.back()].parent].state;
        auto states = model_.StepTransformerBatch(chainPieces, chainPos, ctxK_.data(), ctxV_.data(), ctxLen_, hk, hv,
                                                  std::span<const State* const>(&pState, 1), true, scratch);
        std::size_t idx = 0;
        for (auto it = path.rbegin(); it != path.rend(); ++it, ++idx) {
            nodes_[*it].state = std::move(states[idx]);
        }
    } else {
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            nodes_[*it].state = model_.Step(*nodes_[nodes_[*it].parent].state, nodes_[*it].piece, scratch);
        }
    }
    return *nodes_[node].state;
}

double SentenceReranker::Reader::LogProbability(std::wstring_view text, bool end) {
    if (!model_.IsOpen()) return 0.0;
    auto pieces = model_.Pieces(text);
    if (end) pieces.push_back(model_.end_);
    Scratch scratch;
    std::size_t at = 0;
    for (const std::uint32_t piece : pieces) {
        std::size_t next = 0;
        for (const std::size_t child : nodes_[at].children) {
            if (nodes_[child].piece == piece) next = child;
        }
        if (next == 0) {
            double edge = 0.0;
            bool exactSoftmax = !model_.selfNormalized_;
            if (!exactSoftmax) {
                edge = model_.ScoreSelfNormalized(StateOf(at), piece);
                if (edge > 0.0 && ((at > 0 && model_.IsBytePiece(nodes_[at].piece)) || model_.IsBytePiece(piece))) {
                    exactSoftmax = true;
                }
            }
            if (exactSoftmax) {
                if (nodes_[at].logits.empty()) {
                    const State& state = StateOf(at);
                    model_.NextLogits(state, scratch, nodes_[at].logits, nodes_[at].logSum);
                }
                edge = static_cast<double>(nodes_[at].logits[piece] - nodes_[at].logSum);
            }
            next = nodes_.size();
            Node child;
            child.piece = piece;
            child.parent = at;
            child.logProbability = nodes_[at].logProbability + edge;
            nodes_[at].children.push_back(next);
            nodes_.push_back(std::move(child));
        }
        at = next;
    }
    return nodes_[at].logProbability;
}

void SentenceReranker::Reader::Forget() noexcept {
    for (auto& node : nodes_) {
        node.logits.clear();
        node.logits.shrink_to_fit();
    }
}

}  // namespace tekito::japanese
