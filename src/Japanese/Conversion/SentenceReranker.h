#pragma once

#include "Foundation/MappedFile.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tekito::japanese {

// The japanese-reranker pack (ja-rerank-v1,
// scripts/ja/build-japanese-reranker-pack.py): a small language model over
// word pieces that says how naturally whole sentences read, to choose
// among the converter's likeliest sentences. Short text gives it little to
// go on, so it counts less there, and it replaces the converter's first
// sentence only when it reads clearly better. The weights are mapped and
// read in place.
class SentenceReranker final {
public:
    SentenceReranker();
    ~SentenceReranker();
    SentenceReranker(const SentenceReranker&) = delete;
    SentenceReranker& operator=(const SentenceReranker&) = delete;

    bool Open(const std::filesystem::path& packDirectory);
    // Up to how many characters the sentence model counts for less, in
    // proportion (the pack's own setting; 0: never less).
    [[nodiscard]] float RampChars() const noexcept { return rampChars_; }
    void SetRampChars(float chars) noexcept { rampChars_ = chars; }
    // Whether the text before (Choose's context) counts toward the ramp (on
    // by default): a word typed after it is read with it (経費を + せいさん: 精算).
    void SetRampWithContext(bool on) noexcept { rampWithContext_ = on; }
    // Context-Aware Decoding (CAD): when non-empty context is present, adds
    // `beta * ((logP(S|C) - logP(S0|C)) - (logP(S|empty) - logP(S0|empty)))`
    // (clamped to [-cap, +cap] when cap > 0) to counter unigram frequency bias
    // against context-matching homophones. Zero when context is empty.
    void SetContextContrast(float beta, float cap = 0.0f) noexcept {
        cadBeta_ = beta;
        cadCap_ = cap;
    }
    [[nodiscard]] float ContextContrast() const noexcept { return cadBeta_; }
    // Optional reversed twin reranker: scores rev(S) on the top forward
    // candidates for longer sentences and adds `weight * (bwd[i] - bwd[0])`.
    void SetBackwardReranker(const SentenceReranker* backward, float weight = 0.18f) noexcept {
        backward_ = backward;
        backwardWeight_ = weight;
    }
    [[nodiscard]] bool HasBackwardReranker() const noexcept { return backward_ && backward_->IsOpen(); }
    // Optional cross-architecture companion reranker (e.g. RG-LRU SSM paired
    // with a Transformer): blends `(1 - weight) * primary + weight * companion`
    // on the top candidates, optionally gated when top-2 primary margin < gateMargin.
    void SetCompanionReranker(const SentenceReranker* companion, float weight = 0.45f, float gateMargin = 0.0f) noexcept {
        companion_ = companion;
        companionWeight_ = weight;
        companionGateMargin_ = gateMargin;
    }
    [[nodiscard]] bool HasCompanionReranker() const noexcept { return companion_ && companion_->IsOpen(); }
    [[nodiscard]] std::vector<double> EvaluateReversed(std::span<const std::wstring> sentences,
                                                       std::wstring_view context = {}) const;
    [[nodiscard]] bool IsOpen() const noexcept { return vocab_ != 0; }
    // Pack format version (1 = LSTM, 2 = self-normalized Transformer).
    [[nodiscard]] std::uint32_t FormatVersion() const noexcept { return version_; }
    // How many of the converter's sentences it chooses among.
    [[nodiscard]] std::size_t Top() const noexcept { return prior_.size(); }

    // The pieces `text` is read as, as SentencePiece reads it (NFKC, a
    // space before it, the likeliest pieces, unknown characters as their
    // UTF-8 bytes).
    [[nodiscard]] std::vector<std::uint32_t> Pieces(std::wstring_view text) const;
    // ln p of each sentence: its pieces and the end, after the start.
    // `context`: the text just before them, as the model was trained with
    // (its last pieces, then the separator); empty: none.
    // What LogProbabilities read after one context, kept by its caller for
    // the next time: the pieces sentences share with those read before
    // (the start of a sentence typed on) are not read again.
    class Memory;
    // `memory` (when given): what was read before after the same context,
    // added to; the same numbers as without it.
    [[nodiscard]] std::vector<double> LogProbabilities(std::span<const std::wstring> sentences,
                                                       std::wstring_view context = {}, Memory* memory = nullptr) const;
    // Returns (utf16CharEndInNormalized, edgeLogProb) for pieces of `sentence`
    // already evaluated in `memory` (zero transformer calls; returns empty on
    // cache miss or context mismatch). Uses cached edgeLogProb when scored, or
    // a single self-normalized dot product when the parent state is cached.
    [[nodiscard]] std::vector<std::pair<std::size_t, double>> PieceSurprisals(std::wstring_view sentence,
                                                                              std::wstring_view context = {},
                                                                              Memory* memory = nullptr) const;
    // Which of `sentences` (likeliest first, as the converter ranks them)
    // to take: 0 keeps the first. Only the first Top() of the first
    // `ranked` are looked at; those after `ranked` (whole texts read with
    // other phrase breaks) count as the last rank less `penalty`. `context`:
    // the text just before them. `read` (when given): each one's log
    // probability, weighted as compared (0 for those not looked at), and
    // its prior.
    [[nodiscard]] std::size_t Choose(std::span<const std::wstring> sentences, std::size_t ranked = SIZE_MAX,
                                     double penalty = 0.0, std::wstring_view context = {},
                                     std::vector<std::pair<double, double>>* read = nullptr, Memory* memory = nullptr) const;

    // Reads many texts that start alike, as a search phrase by phrase makes
    // them: what they share is read once.
    class Reader;

private:
    struct Piece {
        std::uint32_t id;
        float score;
    };
    struct PieceHash {
        using is_transparent = void;
        std::size_t operator()(std::wstring_view text) const noexcept {
            return std::hash<std::wstring_view>{}(text);
        }
    };
    struct PieceEqual {
        using is_transparent = void;
        bool operator()(std::wstring_view a, std::wstring_view b) const noexcept { return a == b; }
    };
    struct State {
        std::vector<float> h, c;
        // Attention layers' KV cache ([attnLayers * kvDim] each) and token position.
        std::vector<float> k, v;
        // SSM layers' recurrent state and causal conv history.
        std::vector<float> ssmH, ssmConv;
        std::size_t pos{0};
    };
    struct Scratch {
        std::vector<float> x, g, projected, logits;
        std::vector<std::int8_t> qx, qh, qp;
        std::vector<std::int32_t> fromInput, fromHidden, dots;
        // Transformer / SSM working buffers (reused across trie depth levels).
        std::vector<float> norm, qkv, attnOut, ffn, scores;
        std::vector<float> batchXs, batchScales, batchQ, batchAttn, batchFfn;
        std::vector<float> batchBx, batchBy, batchConv, batchAi, batchSsmY, tmpSsmH;
        std::vector<std::int8_t> batchQEmbed, batchQFfn, batchQSsm;
        std::vector<const float*> histK, histV;
    };
    struct TransformerLayer {
        std::uint32_t kind{0};      // 0 = Attention (full or sliding window), 1 = RG-LRU SSM
        std::uint32_t window{0};    // For kind == 0: 0 = full causal, >0 = sliding window width
        std::uint32_t attnSlot{0};  // Compact slot in KV cache among attention layers
        std::uint32_t ssmDim{0};    // For kind == 1: SSM channel width
        std::uint32_t convK{0};     // For kind == 1: causal depthwise conv kernel size
        std::uint32_t ffnDim{0};    // Per-layer SwiGLU FFN width
        std::size_t ssmHOff{0};     // Offset into State::ssmH
        std::size_t ssmConvOff{0};  // Offset into State::ssmConv
        const float* attnNorm{nullptr};
        // kind == 0 (Attention)
        const std::int8_t* wqkv{nullptr};
        const float* wqkvScale{nullptr};
        const std::int8_t* wo{nullptr};
        const float* woScale{nullptr};
        // kind == 1 (RG-LRU SSM)
        const std::int8_t* win{nullptr};
        const float* winScale{nullptr};
        const float* convW{nullptr};
        const float* convB{nullptr};
        const std::int8_t* wai{nullptr};
        const float* waiScale{nullptr};
        const float* waiBias{nullptr};
        const float* decayRate{nullptr};
        const std::int8_t* wout{nullptr};
        const float* woutScale{nullptr};
        // Shared SwiGLU FFN
        const float* ffnNorm{nullptr};
        const std::int8_t* wgu{nullptr};
        const float* wguScale{nullptr};
        const std::int8_t* wdown{nullptr};
        const float* wdownScale{nullptr};
        // Precomputed AVX-VNNI weight row sums (128 * sum_i w_i), empty on non-VNNI CPUs.
        std::vector<std::int32_t> wqkvBias, woBias, winBias, waiRowBias, woutBias, wguBias, wdownBias;
    };

    [[nodiscard]] bool OpenFile(const std::filesystem::path& binPath, const std::filesystem::path& piecesPath);
    [[nodiscard]] bool OpenV1(const std::uint8_t* data, std::size_t size, std::size_t at, std::uint32_t& vocabOut,
                              std::uint32_t& embedOut, std::uint32_t& hiddenOut);
    [[nodiscard]] bool OpenV2(const std::uint8_t* data, std::size_t size, std::size_t at, std::uint32_t& vocabOut,
                              std::uint32_t& embedOut);
    [[nodiscard]] State Start(std::wstring_view context, Scratch& scratch) const;
    [[nodiscard]] State StartTransformer(std::wstring_view context, std::vector<float>& ctxK, std::vector<float>& ctxV,
                                         std::size_t& ctxLen, Scratch& scratch) const;
    [[nodiscard]] State Step(const State& state, std::uint32_t piece, Scratch& scratch) const;
    // Batched Transformer / Hybrid-SSM forward pass sharing weight loads across
    // `pieces.size()` tokens. When `causalChain` is true, item b follows item
    // b - 1 starting from `parentStates[0]` (context prefill or unbranched
    // prefix chain); otherwise item b branches from `parentStates[b]`.
    [[nodiscard]] std::vector<State> StepTransformerBatch(std::span<const std::uint32_t> pieces,
                                                          std::span<const std::size_t> positions, const float* ctxK,
                                                          const float* ctxV, std::size_t ctxLen,
                                                          const std::vector<std::vector<const float*>>& histK,
                                                          const std::vector<std::vector<const float*>>& histV,
                                                          std::span<const State* const> parentStates,
                                                          bool causalChain, Scratch& scratch,
                                                          bool keepIntermediateSsm = true,
                                                          std::span<const std::uint8_t> keepSsm = {}) const;
    // Tree-batched layer-major forward pass for pure-attention models
    // (ssmLayers_ == 0): evaluates all uncomputed trie nodes in one pass over
    // the layers (reading model weights once instead of once per trie depth).
    void EvaluateAttentionTree(Memory& store, std::span<const std::uint8_t> needState, Scratch& scratch) const;
    [[nodiscard]] double ScoreSelfNormalized(const State& state, std::uint32_t piece) const noexcept;
    [[nodiscard]] bool IsBytePiece(std::uint32_t piece) const noexcept {
        return piece < isBytePiece_.size() && isBytePiece_[piece] != 0;
    }
    // ln p of every piece after `state`'s, as logits less their log-sum.
    void NextLogits(const State& state, Scratch& scratch, std::vector<float>& logits, float& logSum) const;
    // Log probabilities of `sentences` after `context`; when `relative` is
    // true, skips scoring the common prefix shared by all sentences (all
    // returned scores shift by the same constant, so differences are exact).
    [[nodiscard]] std::vector<double> Evaluate(std::span<const std::wstring> sentences, std::wstring_view context,
                                               Memory* memory, bool relative) const;
    [[nodiscard]] std::vector<double> EvaluatePieceLists(std::span<const std::vector<std::uint32_t>> pieceLists,
                                                         std::wstring_view context, Memory* memory,
                                                         bool relative) const;

    MappedFile file_;
    std::uint32_t version_{1}, arch_{0};
    bool selfNormalized_{false};
    std::uint32_t vocab_{0}, embed_{0}, hidden_{0};
    std::uint32_t layers_{0}, heads_{0}, kvHeads_{0}, headDim_{0}, kvDim_{0}, ffnDim_{0};
    std::uint32_t attnLayers_{0}, ssmLayers_{0};
    std::size_t ssmStateSize_{0}, ssmConvSize_{0};
    std::uint32_t contextPieces_{24}, maxSeq_{128};
    float ropeTheta_{10000.0f};
    float scale_{0}, weight_{0}, rampChars_{0}, margin_{0}, unknownScore_{0};
    float cadBeta_{0.0f}, cadCap_{0.0f};
    std::unique_ptr<SentenceReranker> ownedBackward_;
    const SentenceReranker* backward_{nullptr};
    float backwardWeight_{0.0f};
    std::unique_ptr<SentenceReranker> ownedCompanion_;
    const SentenceReranker* companion_{nullptr};
    float companionWeight_{0.0f};
    float companionGateMargin_{0.0f};
    bool rampWithContext_{true};
    std::vector<float> prior_;
    const std::int8_t* embedding_{nullptr};
    const float* embeddingScale_{nullptr};
    const float* outBias_{nullptr};
    std::vector<std::int32_t> embeddingBias_;
    const std::int8_t* inputWeights_{nullptr};
    const float* inputScale_{nullptr};
    const std::int8_t* hiddenWeights_{nullptr};
    const float* hiddenScale_{nullptr};
    const float* bias_{nullptr};
    const float* projection_{nullptr};
    const float* projectionBias_{nullptr};
    std::vector<TransformerLayer> transformerLayers_;
    const float* finalNorm_{nullptr};
    std::vector<float> ropeCos_, ropeSin_;

    std::unordered_map<std::wstring, Piece, PieceHash, PieceEqual> pieces_;
    std::size_t longestPiece_{0};
    std::uint32_t bytePiece_[256]{};
    std::vector<std::uint8_t> isBytePiece_;
    std::uint32_t separator_{3}, end_{2};
};

class SentenceReranker::Memory final {
public:
    void Clear() noexcept {
        context_.clear();
        nodes_.clear();
        ctxK_.clear();
        ctxV_.clear();
        ctxLen_ = 0;
        if (noCtx_) noCtx_->Clear();
    }

private:
    friend class SentenceReranker;
    Memory& NoCtx() {
        if (!noCtx_) noCtx_ = std::make_unique<Memory>();
        return *noCtx_;
    }
    struct Node {
        std::uint32_t piece{0};
        std::size_t parent{0};
        std::vector<std::size_t> children;
        double edgeLogProb{0};
        // False until edgeLogProb has been computed from parent's state.
        bool scored{false};
        std::optional<State> state;
    };
    std::wstring context_;
    std::vector<Node> nodes_;
    // Cached context KV prefix for TKRR v2 ([ctxLen_ * layers_ * kvDim_]).
    std::vector<float> ctxK_, ctxV_;
    std::size_t ctxLen_{0};
    // Cached empty-context KV trie reused across CAD passes (Pass 1/2/3).
    std::unique_ptr<Memory> noCtx_;
};

class SentenceReranker::Reader final {
public:
    // `context`: the text just before them.
    Reader(const SentenceReranker& model, std::wstring_view context = {});
    // ln p of `text`'s pieces after the start, and of the end with `end`.
    [[nodiscard]] double LogProbability(std::wstring_view text, bool end);
    // Lets go of what was worked out for the pieces after each read so far
    // (the most memory); it is worked out again when needed.
    void Forget() noexcept;

private:
    struct Node {
        std::uint32_t piece{0};
        std::size_t parent{0};
        std::vector<std::size_t> children;
        double logProbability{0};
        std::optional<State> state;
        std::vector<float> logits;
        float logSum{0};
    };
    const State& StateOf(std::size_t node);

    const SentenceReranker& model_;
    std::vector<Node> nodes_;
    std::vector<float> ctxK_, ctxV_;
    std::size_t ctxLen_{0};
};

}  // namespace tekito::japanese
