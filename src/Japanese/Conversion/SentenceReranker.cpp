#include "Japanese/Conversion/SentenceReranker.h"

#include "Foundation/NeuralMath.h"
#include "Foundation/SortedTsv.h"


#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>

namespace tekito::japanese {
namespace {

constexpr char kMagic[4] = {'T', 'K', 'R', 'R'};
constexpr std::uint32_t kVersion1 = 1;
constexpr std::uint32_t kVersion2 = 2;
constexpr std::uint32_t kArchTransformer = 1;
constexpr wchar_t kSpace = L'\x2581';  // SentencePiece's ▁ for a space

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
    if (arch != kArchTransformer || vocab == 0 || vocab > (1u << 24) || embed == 0 || embed > 4096 ||
        embed % 16 != 0 || layers == 0 || layers > 32 || heads == 0 || kvHeads == 0 || heads % kvHeads != 0 ||
        embed % heads != 0 || ffnDim == 0 || ffnDim > 16384 || ffnDim % 16 != 0 || maxSeq == 0 || maxSeq > 4096 ||
        top > 64) {
        return false;
    }
    const std::uint32_t headDim = embed / heads;
    if (headDim % 2 != 0) return false;
    const std::uint32_t kvDim = kvHeads * headDim;
    prior_.resize(top);
    if (top > 0 && !read(prior_.data(), top * sizeof(float))) return false;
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
    std::vector<TransformerLayer> parsedLayers(layers);
    const std::size_t qkvRows = std::size_t{embed} + 2 * std::size_t{kvDim};
    const std::size_t guRows = 2 * std::size_t{ffnDim};
    for (std::uint32_t l = 0; l < layers; ++l) {
        auto& layer = parsedLayers[l];
        layer.attnNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        layer.wqkv = reinterpret_cast<const std::int8_t*>(section(qkvRows * embed));
        layer.wqkvScale = reinterpret_cast<const float*>(section(qkvRows * sizeof(float)));
        layer.wo = reinterpret_cast<const std::int8_t*>(section(std::size_t{embed} * embed));
        layer.woScale = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        layer.ffnNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
        layer.wgu = reinterpret_cast<const std::int8_t*>(section(guRows * embed));
        layer.wguScale = reinterpret_cast<const float*>(section(guRows * sizeof(float)));
        layer.wdown = reinterpret_cast<const std::int8_t*>(section(std::size_t{embed} * ffnDim));
        layer.wdownScale = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
    }
    const auto* finalNorm = reinterpret_cast<const float*>(section(std::size_t{embed} * sizeof(float)));
    if (cut || !finalNorm || at != size) return false;

    version_ = kVersion2;
    arch_ = arch;
    selfNormalized_ = (flags & 1u) != 0;
    layers_ = layers;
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
    cadBeta_ = 0.0f;
    cadCap_ = 0.0f;
    if (!OpenFile(packDirectory / L"reranker.bin", packDirectory / L"pieces.tsv")) return false;
    if (version_ >= kVersion2) {
        // Default Context-Aware Decoding contrast for TKRR v2 packs, capped to
        // prevent rare/OOV candidates with extreme no-context scores from
        // receiving unbounded PMI bonuses.
        cadBeta_ = 1.8f;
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
    const std::size_t stepStride = std::size_t{layers_} * kvDim_;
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
    auto states = StepTransformerBatch(seq, positions, nullptr, nullptr, 0, emptyHist, emptyHist, true, scratch);
    ctxK.reserve(ctxCount * stepStride);
    ctxV.reserve(ctxCount * stepStride);
    for (std::size_t i = 0; i < ctxCount; ++i) {
        ctxK.insert(ctxK.end(), states[i].k.begin(), states[i].k.end());
        ctxV.insert(ctxV.end(), states[i].v.begin(), states[i].v.end());
    }
    ctxLen = ctxCount;
    return std::move(states.back());
}

std::vector<SentenceReranker::State> SentenceReranker::StepTransformerBatch(
    std::span<const std::uint32_t> pieces, std::span<const std::size_t> positions, const float* ctxK,
    const float* ctxV, std::size_t ctxLen, const std::vector<std::vector<const float*>>& histK,
    const std::vector<std::vector<const float*>>& histV, bool causalChain, Scratch& scratch) const {
    const std::size_t batch = pieces.size();
    std::vector<State> states(batch);
    if (batch == 0) return states;
    if (batch == 1) {
        states[0] = StepTransformer(pieces[0], positions[0], ctxK, ctxV, ctxLen, histK[0], histV[0], scratch);
        return states;
    }

    const std::size_t stepStride = std::size_t{layers_} * kvDim_;
    const std::size_t qkvRows = std::size_t{embed_} + 2 * std::size_t{kvDim_};
    const std::size_t guRows = 2 * std::size_t{ffnDim_};
    const std::uint32_t groupSize = heads_ / kvHeads_;
    const float invSqrtD = 1.0f / std::sqrt(static_cast<float>(headDim_));

    auto& xs = scratch.batchXs;
    xs.resize(batch * embed_);
    for (std::size_t b = 0; b < batch; ++b) {
        states[b].pos = positions[b];
        states[b].k.resize(stepStride);
        states[b].v.resize(stepStride);
        states[b].h.resize(embed_);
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
    qBuf.resize(batch * embed_);
    auto& attnBuf = scratch.batchAttn;
    attnBuf.resize(batch * embed_);
    auto& ffnBuf = scratch.batchFfn;
    ffnBuf.resize(batch * ffnDim_);
    auto& qEmbed = scratch.batchQEmbed;
    qEmbed.resize(batch * embed_);
    auto& qFfn = scratch.batchQFfn;
    qFfn.resize(batch * ffnDim_);
    auto& dots = scratch.dots;

    auto quantizeInto = [&](const float* src, std::size_t n, std::int8_t* dst) {
        return Quantize(src, n, dst);
    };

    for (std::uint32_t l = 0; l < layers_; ++l) {
        const auto& layer = transformerLayers_[l];
        const std::size_t layerOff = std::size_t{l} * kvDim_;

        // 1. Attention RMSNorm + batched QKV projection.
        for (std::size_t b = 0; b < batch; ++b) {
            RmsNorm(xs.data() + b * embed_, layer.attnNorm, embed_, 1e-6f, normBuf.data());
            scales[b] = quantizeInto(normBuf.data(), embed_, qEmbed.data() + b * embed_);
        }
        dots.resize(batch * qkvRows);
        DotRowsBatch(layer.wqkv, qkvRows, embed_, qEmbed.data(), batch, dots.data());
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * qkvRows;
            float* qb = qBuf.data() + b * embed_;
            float* curK = states[b].k.data() + layerOff;
            float* curV = states[b].v.data() + layerOff;
            for (std::uint32_t i = 0; i < embed_; ++i) {
                qb[i] = layer.wqkvScale[i] * sb * static_cast<float>(db[i]);
            }
            for (std::uint32_t i = 0; i < kvDim_; ++i) {
                curK[i] = layer.wqkvScale[embed_ + i] * sb * static_cast<float>(db[embed_ + i]);
                curV[i] = layer.wqkvScale[embed_ + kvDim_ + i] * sb * static_cast<float>(db[embed_ + kvDim_ + i]);
            }
            const std::size_t ropePos = std::min(positions[b], std::size_t{maxSeq_} - 1);
            const float* cosRow = ropeCos_.data() + ropePos * (headDim_ / 2);
            const float* sinRow = ropeSin_.data() + ropePos * (headDim_ / 2);
            ApplyRope(qb, heads_, headDim_, cosRow, sinRow);
            ApplyRope(curK, kvHeads_, headDim_, cosRow, sinRow);
        }

        // 2. Causal GQA Attention per token.
        for (std::size_t b = 0; b < batch; ++b) {
            const auto& hk = histK[causalChain ? 0 : b];
            const auto& hv = histV[causalChain ? 0 : b];
            const std::size_t chainExtra = causalChain ? b : 0;
            const std::size_t totalKeys = ctxLen + hk.size() + chainExtra + 1;
            scratch.scores.resize(totalKeys);
            const float* qb = qBuf.data() + b * embed_;
            float* ob = attnBuf.data() + b * embed_;
            for (std::uint32_t h = 0; h < heads_; ++h) {
                const float* qh = qb + std::size_t{h} * headDim_;
                const std::size_t kvhOff = std::size_t{h / groupSize} * headDim_;
                float maxScore = -std::numeric_limits<float>::infinity();
                std::size_t t = 0;
                for (std::size_t i = 0; i < ctxLen; ++i, ++t) {
                    const float sc = DotFloat(qh, ctxK + i * stepStride + layerOff + kvhOff, headDim_) * invSqrtD;
                    scratch.scores[t] = sc;
                    maxScore = std::max(maxScore, sc);
                }
                for (std::size_t i = 0; i < hk.size(); ++i, ++t) {
                    const float sc = DotFloat(qh, hk[i] + layerOff + kvhOff, headDim_) * invSqrtD;
                    scratch.scores[t] = sc;
                    maxScore = std::max(maxScore, sc);
                }
                for (std::size_t i = 0; i < chainExtra; ++i, ++t) {
                    const float sc = DotFloat(qh, states[i].k.data() + layerOff + kvhOff, headDim_) * invSqrtD;
                    scratch.scores[t] = sc;
                    maxScore = std::max(maxScore, sc);
                }
                {
                    const float sc = DotFloat(qh, states[b].k.data() + layerOff + kvhOff, headDim_) * invSqrtD;
                    scratch.scores[t] = sc;
                    maxScore = std::max(maxScore, sc);
                }
                float sumExp = 0.0f;
                for (std::size_t i = 0; i < totalKeys; ++i) {
                    const float w = std::exp(scratch.scores[i] - maxScore);
                    scratch.scores[i] = w;
                    sumExp += w;
                }
                const float invSum = 1.0f / sumExp;
                float* oh = ob + std::size_t{h} * headDim_;
                std::fill(oh, oh + headDim_, 0.0f);
                t = 0;
                for (std::size_t i = 0; i < ctxLen; ++i, ++t) {
                    AddScaledFloat(oh, ctxV + i * stepStride + layerOff + kvhOff, scratch.scores[t] * invSum, headDim_);
                }
                for (std::size_t i = 0; i < hv.size(); ++i, ++t) {
                    AddScaledFloat(oh, hv[i] + layerOff + kvhOff, scratch.scores[t] * invSum, headDim_);
                }
                for (std::size_t i = 0; i < chainExtra; ++i, ++t) {
                    AddScaledFloat(oh, states[i].v.data() + layerOff + kvhOff, scratch.scores[t] * invSum, headDim_);
                }
                AddScaledFloat(oh, states[b].v.data() + layerOff + kvhOff, scratch.scores[t] * invSum, headDim_);
            }
            scales[b] = quantizeInto(ob, embed_, qEmbed.data() + b * embed_);
        }

        // 3. Batched output projection + residual.
        dots.resize(batch * embed_);
        DotRowsBatch(layer.wo, embed_, embed_, qEmbed.data(), batch, dots.data());
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * embed_;
            float* xb = xs.data() + b * embed_;
            for (std::uint32_t e = 0; e < embed_; ++e) {
                xb[e] += layer.woScale[e] * sb * static_cast<float>(db[e]);
            }
        }

        // 4. FFN RMSNorm + batched gate/up projection + SwiGLU + batched down projection.
        for (std::size_t b = 0; b < batch; ++b) {
            RmsNorm(xs.data() + b * embed_, layer.ffnNorm, embed_, 1e-6f, normBuf.data());
            scales[b] = quantizeInto(normBuf.data(), embed_, qEmbed.data() + b * embed_);
        }
        dots.resize(batch * guRows);
        DotRowsBatch(layer.wgu, guRows, embed_, qEmbed.data(), batch, dots.data());
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * guRows;
            float* fb = ffnBuf.data() + b * ffnDim_;
            for (std::uint32_t j = 0; j < ffnDim_; ++j) {
                const float gate = layer.wguScale[j] * sb * static_cast<float>(db[j]);
                const float up = layer.wguScale[ffnDim_ + j] * sb * static_cast<float>(db[ffnDim_ + j]);
                fb[j] = (gate * Sigmoid(gate)) * up;
            }
            scales[b] = quantizeInto(fb, ffnDim_, qFfn.data() + b * ffnDim_);
        }
        dots.resize(batch * embed_);
        DotRowsBatch(layer.wdown, embed_, ffnDim_, qFfn.data(), batch, dots.data());
        for (std::size_t b = 0; b < batch; ++b) {
            const float sb = scales[b];
            const std::int32_t* db = dots.data() + b * embed_;
            float* xb = xs.data() + b * embed_;
            for (std::uint32_t e = 0; e < embed_; ++e) {
                xb[e] += layer.wdownScale[e] * sb * static_cast<float>(db[e]);
            }
        }
    }

    for (std::size_t b = 0; b < batch; ++b) {
        RmsNorm(xs.data() + b * embed_, finalNorm_, embed_, 1e-6f, states[b].h.data());
    }
    return states;
}

SentenceReranker::State SentenceReranker::StepTransformer(std::uint32_t piece, std::size_t pos, const float* ctxK,
                                                          const float* ctxV, std::size_t ctxLen,
                                                          const std::vector<const float*>& histK,
                                                          const std::vector<const float*>& histV,
                                                          Scratch& scratch) const {
    const std::size_t stepStride = std::size_t{layers_} * kvDim_;
    const std::size_t qkvRows = std::size_t{embed_} + 2 * std::size_t{kvDim_};
    const std::size_t guRows = 2 * std::size_t{ffnDim_};
    const std::uint32_t groupSize = heads_ / kvHeads_;
    const float invSqrtD = 1.0f / std::sqrt(static_cast<float>(headDim_));
    const std::size_t ropePos = std::min(pos, std::size_t{maxSeq_} - 1);
    const float* cosRow = ropeCos_.data() + ropePos * (headDim_ / 2);
    const float* sinRow = ropeSin_.data() + ropePos * (headDim_ / 2);

    scratch.x.resize(embed_);
    const std::int8_t* embRow = embedding_ + std::size_t{piece} * embed_;
    const float embScale = embeddingScale_[piece];
    for (std::uint32_t e = 0; e < embed_; ++e) scratch.x[e] = embScale * static_cast<float>(embRow[e]);

    State next;
    next.pos = pos;
    next.k.resize(stepStride);
    next.v.resize(stepStride);
    next.h.resize(embed_);

    scratch.norm.resize(embed_);
    scratch.qkv.resize(qkvRows);
    scratch.attnOut.resize(embed_);
    scratch.ffn.resize(ffnDim_);
    const std::size_t totalKeys = ctxLen + histK.size() + 1;
    scratch.scores.resize(totalKeys);

    for (std::uint32_t l = 0; l < layers_; ++l) {
        const auto& layer = transformerLayers_[l];
        RmsNorm(scratch.x.data(), layer.attnNorm, embed_, 1e-6f, scratch.norm.data());
        const float sn = Quantize(scratch.norm, scratch.qx);
        scratch.dots.resize(qkvRows);
        DotRows(layer.wqkv, qkvRows, embed_, scratch.qx.data(), scratch.dots.data());
        for (std::size_t i = 0; i < qkvRows; ++i) {
            scratch.qkv[i] = layer.wqkvScale[i] * sn * static_cast<float>(scratch.dots[i]);
        }
        float* q = scratch.qkv.data();
        float* curK = next.k.data() + std::size_t{l} * kvDim_;
        float* curV = next.v.data() + std::size_t{l} * kvDim_;
        std::memcpy(curK, scratch.qkv.data() + embed_, std::size_t{kvDim_} * sizeof(float));
        std::memcpy(curV, scratch.qkv.data() + embed_ + kvDim_, std::size_t{kvDim_} * sizeof(float));
        ApplyRope(q, heads_, headDim_, cosRow, sinRow);
        ApplyRope(curK, kvHeads_, headDim_, cosRow, sinRow);

        const std::size_t layerOff = std::size_t{l} * kvDim_;
        for (std::uint32_t h = 0; h < heads_; ++h) {
            const float* qh = q + std::size_t{h} * headDim_;
            const std::size_t kvhOff = std::size_t{h / groupSize} * headDim_;
            float maxScore = -std::numeric_limits<float>::infinity();
            std::size_t t = 0;
            for (std::size_t i = 0; i < ctxLen; ++i, ++t) {
                const float* kh = ctxK + i * stepStride + layerOff + kvhOff;
                const float sc = DotFloat(qh, kh, headDim_) * invSqrtD;
                scratch.scores[t] = sc;
                maxScore = std::max(maxScore, sc);
            }
            for (std::size_t i = 0; i < histK.size(); ++i, ++t) {
                const float* kh = histK[i] + layerOff + kvhOff;
                const float sc = DotFloat(qh, kh, headDim_) * invSqrtD;
                scratch.scores[t] = sc;
                maxScore = std::max(maxScore, sc);
            }
            {
                const float sc = DotFloat(qh, curK + kvhOff, headDim_) * invSqrtD;
                scratch.scores[t] = sc;
                maxScore = std::max(maxScore, sc);
            }
            float sumExp = 0.0f;
            for (std::size_t i = 0; i < totalKeys; ++i) {
                const float w = std::exp(scratch.scores[i] - maxScore);
                scratch.scores[i] = w;
                sumExp += w;
            }
            const float invSum = 1.0f / sumExp;
            float* oh = scratch.attnOut.data() + std::size_t{h} * headDim_;
            std::fill(oh, oh + headDim_, 0.0f);
            t = 0;
            for (std::size_t i = 0; i < ctxLen; ++i, ++t) {
                const float w = scratch.scores[t] * invSum;
                const float* vh = ctxV + i * stepStride + layerOff + kvhOff;
                AddScaledFloat(oh, vh, w, headDim_);
            }
            for (std::size_t i = 0; i < histV.size(); ++i, ++t) {
                const float w = scratch.scores[t] * invSum;
                const float* vh = histV[i] + layerOff + kvhOff;
                AddScaledFloat(oh, vh, w, headDim_);
            }
            {
                const float w = scratch.scores[t] * invSum;
                const float* vh = curV + kvhOff;
                AddScaledFloat(oh, vh, w, headDim_);
            }
        }

        const float sa = Quantize(scratch.attnOut, scratch.qx);
        scratch.dots.resize(embed_);
        DotRows(layer.wo, embed_, embed_, scratch.qx.data(), scratch.dots.data());
        for (std::uint32_t e = 0; e < embed_; ++e) {
            scratch.x[e] += layer.woScale[e] * sa * static_cast<float>(scratch.dots[e]);
        }

        RmsNorm(scratch.x.data(), layer.ffnNorm, embed_, 1e-6f, scratch.norm.data());
        const float s2 = Quantize(scratch.norm, scratch.qx);
        scratch.dots.resize(guRows);
        DotRows(layer.wgu, guRows, embed_, scratch.qx.data(), scratch.dots.data());
        for (std::uint32_t j = 0; j < ffnDim_; ++j) {
            const float gate = layer.wguScale[j] * s2 * static_cast<float>(scratch.dots[j]);
            const float up = layer.wguScale[ffnDim_ + j] * s2 * static_cast<float>(scratch.dots[ffnDim_ + j]);
            scratch.ffn[j] = (gate * Sigmoid(gate)) * up;
        }
        const float sf = Quantize(scratch.ffn, scratch.qx);
        scratch.dots.resize(embed_);
        DotRows(layer.wdown, embed_, ffnDim_, scratch.qx.data(), scratch.dots.data());
        for (std::uint32_t e = 0; e < embed_; ++e) {
            scratch.x[e] += layer.wdownScale[e] * sf * static_cast<float>(scratch.dots[e]);
        }
    }

    RmsNorm(scratch.x.data(), finalNorm_, embed_, 1e-6f, next.h.data());
    return next;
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
        DotRows(embedding_, vocab_, embed_, scratch.qp.data(), scratch.dots.data());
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
    Scratch scratch;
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
                gatherAncestors(nodes[chain[0]].parent, hk[0], hv[0]);
                auto states = StepTransformerBatch(chainPieces, chainPos, store.ctxK_.data(), store.ctxV_.data(),
                                                   store.ctxLen_, hk, hv, true, scratch);
                for (std::size_t i = 0; i < chain.size(); ++i) nodes[chain[i]].state = std::move(states[i]);
            } else {
                const auto& level = levels[d];
                std::vector<std::uint32_t> levelPieces(level.size());
                std::vector<std::size_t> levelPos(level.size());
                std::vector<std::vector<const float*>> hk(level.size()), hv(level.size());
                for (std::size_t i = 0; i < level.size(); ++i) {
                    const std::size_t u = level[i];
                    levelPieces[i] = nodes[u].piece;
                    levelPos[i] = nodes[nodes[u].parent].state->pos + 1;
                    gatherAncestors(nodes[u].parent, hk[i], hv[i]);
                }
                auto states = StepTransformerBatch(levelPieces, levelPos, store.ctxK_.data(), store.ctxV_.data(),
                                                   store.ctxLen_, hk, hv, false, scratch);
                for (std::size_t i = 0; i < level.size(); ++i) nodes[level[i]].state = std::move(states[i]);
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

std::size_t SentenceReranker::Choose(std::span<const std::wstring> sentences, std::size_t ranked,
                                     double penalty, std::wstring_view context,
                                     std::vector<std::pair<double, double>>* scored, Memory* memory) const {
    ranked = std::min(ranked, sentences.size());
    const std::size_t count = std::min(ranked, prior_.size());
    if (!IsOpen() || count + (sentences.size() - ranked) < 2 || count == 0) return 0;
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
                const auto noContext = Evaluate(subset, {}, nullptr, true);
                if (noContext.size() == active.size()) {
                    const double noCtx0 = noContext[0];
                    for (std::size_t j = 1; j < active.size(); ++j) {
                        const std::size_t idx = active[j];
                        double pmi = (logProbabilities[idx] - ctx0) - (noContext[j] - noCtx0);
                        if (cadCap_ > 0.0f) pmi = std::clamp(pmi, -static_cast<double>(cadCap_), static_cast<double>(cadCap_));
                        logProbabilities[idx] += static_cast<double>(cadBeta_) * ctxRamp * pmi;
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
    std::size_t best = 0;
    std::vector<double> scores(read.size());
    for (std::size_t i = 0; i < read.size(); ++i) {
        const double prior = i < count ? prior_[i] : prior_.back() - penalty;
        scores[i] = weight_ * ramp * scale_ * logProbabilities[i] + prior;
        if (scores[i] > scores[best]) best = i;
    }
    if (scored) {
        scored->assign(sentences.size(), {0.0, 0.0});
        for (std::size_t i = 0; i < read.size(); ++i) {
            const double prior = i < count ? prior_[i] : prior_.back() - penalty;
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
        std::vector<std::size_t> computed;
        for (std::size_t up = nodes_[path.back()].parent;; up = nodes_[up].parent) {
            computed.push_back(up);
            if (up == 0) break;
        }
        for (auto it = computed.rbegin(); it != computed.rend(); ++it) {
            scratch.histK.push_back(nodes_[*it].state->k.data());
            scratch.histV.push_back(nodes_[*it].state->v.data());
        }
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const std::size_t nodeId = *it;
            const std::size_t pos = nodes_[nodes_[nodeId].parent].state->pos + 1;
            nodes_[nodeId].state = model_.StepTransformer(nodes_[nodeId].piece, pos, ctxK_.data(), ctxV_.data(),
                                                          ctxLen_, scratch.histK, scratch.histV, scratch);
            scratch.histK.push_back(nodes_[nodeId].state->k.data());
            scratch.histV.push_back(nodes_[nodeId].state->v.data());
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
