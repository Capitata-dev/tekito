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
constexpr std::uint32_t kVersion = 1;
constexpr wchar_t kSpace = L'\x2581';  // SentencePiece's ▁ for a space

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

bool SentenceReranker::Open(const std::filesystem::path& packDirectory) {
    vocab_ = 0;
    if (!file_.Open(packDirectory / L"reranker.bin")) return false;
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
    std::uint32_t header[5]{};
    float settings[5]{};
    if (!read(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 || !read(header, sizeof header) ||
        header[0] != kVersion || !read(settings, sizeof settings)) {
        return false;
    }
    const std::uint32_t vocab = header[1], embed = header[2], hidden = header[3], top = header[4];
    // Sizes a model of this kind has (and no product of them overflows).
    if (vocab == 0 || vocab > (1u << 24) || embed == 0 || embed > 4096 || hidden == 0 || hidden > 4096 ||
        embed % 16 != 0 || hidden % 16 != 0 || top == 0 || top > 64) {
        return false;
    }
    prior_.resize(top);
    if (!read(prior_.data(), top * sizeof(float))) return false;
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

    // pieces.tsv: id, type, score, piece.
    std::ifstream pieces(packDirectory / L"pieces.tsv", std::ios::binary);
    if (!pieces) return false;
    pieces_.clear();
    longestPiece_ = 0;
    std::fill(std::begin(bytePiece_), std::end(bytePiece_), 0u);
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

void SentenceReranker::NextLogits(const State& state, Scratch& scratch, std::vector<float>& logits,
                                  float& logSum) const {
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
    std::vector<double> result(sentences.size(), 0.0);
    if (!IsOpen() || sentences.empty()) return result;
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
        root.state = Start(context, scratch);
    }
    std::vector<std::size_t> ends(sentences.size());
    for (std::size_t s = 0; s < sentences.size(); ++s) {
        auto pieces = Pieces(sentences[s]);
        pieces.push_back(end_);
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
        float logSum = 0;
        NextLogits(*nodes[at].state, scratch, scratch.logits, logSum);
        for (const std::size_t child : nodes[at].children) {
            if (nodes[child].scored) continue;
            nodes[child].edgeLogProb = static_cast<double>(scratch.logits[nodes[child].piece] - logSum);
            nodes[child].scored = true;
        }
    }
    for (std::size_t s = 0; s < sentences.size(); ++s) {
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
    const auto logProbabilities = Evaluate(read, context, memory, true);
    const double readChars = static_cast<double>(CodePoints(sentences[0]) + (rampWithContext_ ? CodePoints(context) : 0));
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
        root.state = model_.Start(context, scratch);
    }
}

const SentenceReranker::State& SentenceReranker::Reader::StateOf(std::size_t node) {
    // The nearest node with its state, then down from there.
    std::vector<std::size_t> path;
    for (std::size_t at = node; !nodes_[at].state; at = nodes_[at].parent) path.push_back(at);
    Scratch scratch;
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        nodes_[*it].state = model_.Step(*nodes_[nodes_[*it].parent].state, nodes_[*it].piece, scratch);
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
            if (nodes_[at].logits.empty()) {
                const State& state = StateOf(at);
                model_.NextLogits(state, scratch, nodes_[at].logits, nodes_[at].logSum);
            }
            next = nodes_.size();
            Node child;
            child.piece = piece;
            child.parent = at;
            child.logProbability = nodes_[at].logProbability + nodes_[at].logits[piece] - nodes_[at].logSum;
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
