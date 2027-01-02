#pragma once

#include "Foundation/MappedFile.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tekito::japanese {

// Result of a Tier-1 span reranker pass over candidate sentences.
// `scores[k]` is the calibrated log-probability delta relative to candidates[0]
// (`scores[0] == 0.0`). `ran` is false when scoring was skipped or unavailable.
struct SpanRerankOutput {
    std::vector<double> scores;
    double topMargin{0.0};
    bool ran{false};
};

enum class SpanScoringMode : std::uint8_t {
    Symmetric = 0,  // 0.5 * (L2R + R2L) chain-rule unmasking
    R2L = 1,        // Right-to-left chain-rule unmasking (~1.6x fewer queries on multi-token diffs)
    L2R = 2,        // Left-to-right chain-rule unmasking (~1.6x fewer queries on multi-token diffs)
};

// Abstract interface for Tier-1 bidirectional/contextual span rerankers.
// ComposerSentenceCheck depends only on this interface so different model sizes
// (70m, 310m), future architectures, or future out-of-process AI backends can
// be plugged in without touching composition logic.
class ISpanReranker {
public:
    virtual ~ISpanReranker() = default;

    [[nodiscard]] virtual bool IsOpen() const noexcept = 0;
    [[nodiscard]] virtual float BlendWeight() const noexcept = 0;
    [[nodiscard]] virtual float EscalateMargin() const noexcept = 0;
    [[nodiscard]] virtual std::size_t MaxContextChars() const noexcept = 0;
    [[nodiscard]] virtual std::size_t MaxCandidates() const noexcept { return 6; }
    [[nodiscard]] virtual float CandidateScoreCap() const noexcept { return 6.0f; }
    [[nodiscard]] virtual SpanRerankOutput ScoreCandidates(std::span<const std::wstring> candidates,
                                                           std::wstring_view context = {}) const = 0;
};

// Self-describing, mmap-shared ModernBERT-ja INT8 (Q8) span reranker
// (`ja-span-v1`: model.bin + pieces.bin). Supports arbitrary layer/hidden sizes
// (70m, 310m, etc.), exact symmetric Chain-Rule Unmasking (SYM = (L2R+R2L)/2),
// and Zero-Softmax LogZ-Head (with exact softmax fallback when absent).
//
// Thread-safe after Open(): all per-call scratch buffers are stack/local.
class SpanReranker final : public ISpanReranker {
public:
    SpanReranker();
    ~SpanReranker() override;
    SpanReranker(const SpanReranker&) = delete;
    SpanReranker& operator=(const SpanReranker&) = delete;

    [[nodiscard]] bool Open(const std::filesystem::path& packDirectory);
    void Close() noexcept;

    [[nodiscard]] bool IsOpen() const noexcept override { return open_; }
    [[nodiscard]] float BlendWeight() const noexcept override { return blendWeight_; }
    [[nodiscard]] float EscalateMargin() const noexcept override { return escalateMargin_; }
    [[nodiscard]] std::size_t MaxContextChars() const noexcept override { return maxCtxChars_; }
    [[nodiscard]] std::size_t MaxCandidates() const noexcept override { return maxCandidates_; }
    [[nodiscard]] float CandidateScoreCap() const noexcept override { return candidateScoreCap_; }
    [[nodiscard]] SpanScoringMode ScoringMode() const noexcept { return scoringMode_; }
    [[nodiscard]] std::size_t MaxQueries() const noexcept { return maxQueries_; }
    [[nodiscard]] float LengthBonus() const noexcept { return lengthBonus_; }
    [[nodiscard]] float ContextContrast() const noexcept { return cadBeta_; }
    [[nodiscard]] float ContextContrastCap() const noexcept { return cadCap_; }
    void SetBlendWeight(float weight) noexcept { blendWeight_ = weight; }
    void SetEscalateMargin(float margin) noexcept { escalateMargin_ = margin; }
    void SetMaxContextChars(std::uint32_t chars) noexcept { maxCtxChars_ = chars; }
    void SetMaxCandidates(std::size_t maxCands) noexcept { maxCandidates_ = maxCands; }
    void SetCandidateScoreCap(float cap) noexcept { candidateScoreCap_ = cap; }
    void SetScoringMode(SpanScoringMode mode) noexcept { scoringMode_ = mode; }
    void SetMaxQueries(std::size_t maxQ) noexcept { maxQueries_ = maxQ; }
    void SetLengthBonus(float bonus) noexcept { lengthBonus_ = bonus; }
    // Context-Aware Decoding (CAD): when preceding context is present, adds
    // `beta * ramp * clamp(score(with_ctx) - score(no_ctx), -cap, +cap)` to
    // counter triple-counted unigram frequency priors on context-dependent words.
    void SetContextContrast(float beta, float cap = 4.0f) noexcept {
        cadBeta_ = beta;
        cadCap_ = cap;
    }

    // Model metadata (for diagnostics / tests).
    [[nodiscard]] std::uint32_t Layers() const noexcept { return layers_; }
    [[nodiscard]] std::uint32_t HiddenSize() const noexcept { return hidden_; }
    [[nodiscard]] std::uint32_t VocabSize() const noexcept { return vocab_; }
    [[nodiscard]] bool HasLogZHead() const noexcept { return hasLogzHead_; }

    // Exact Unigram Viterbi tokenization matching HuggingFace ModernBERT-ja.
    [[nodiscard]] std::vector<std::uint32_t> Tokenize(std::wstring_view text) const;

    // Scores `candidates` using symmetric Chain-Rule Unmasking around minimal
    // pair-diff spans relative to candidates[0].
    [[nodiscard]] SpanRerankOutput ScoreCandidates(std::span<const std::wstring> candidates,
                                                   std::wstring_view context = {}) const override;

    // Evaluates a single masked sequence at specific mask token positions and
    // returns per-position (head vector, predicted or exact logZ) — exposed for
    // exact parity tests against PyTorch.
    struct MaskEval {
        std::vector<float> head;  // [hidden_]
        float logZ{0.0f};
    };
    [[nodiscard]] std::vector<MaskEval> EvaluateMasked(std::span<const std::uint32_t> inputIds,
                                                       std::span<const std::uint32_t> maskPositions) const;
    [[nodiscard]] float TokenLogit(std::span<const float> headVec, std::uint32_t tokenId) const noexcept;

private:
    struct Layer {
        const float* attnNorm{nullptr};  // nullptr for layer 0 (embeddings.norm already applied)
        const std::int8_t* wqkv{nullptr};
        const float* wqkvScale{nullptr};
        std::vector<std::int32_t> wqkvBias;
        const std::int8_t* wo{nullptr};
        const float* woScale{nullptr};
        std::vector<std::int32_t> woBias;
        const float* mlpNorm{nullptr};
        const std::int8_t* wi{nullptr};
        const float* wiScale{nullptr};
        std::vector<std::int32_t> wiBias;
        const std::int8_t* wdown{nullptr};
        const float* wdownScale{nullptr};
        std::vector<std::int32_t> wdownBias;
        bool isGlobal{true};
    };

    struct PieceInfo {
        std::uint32_t id{0};
        float score{0.0f};
    };

    struct StringViewHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    struct Scratch;

    struct QuerySpec {
        std::span<const std::uint32_t> inputIds;
        std::span<const std::uint32_t> maskPositions;
    };

    [[nodiscard]] bool OpenModel(const std::filesystem::path& modelPath);
    [[nodiscard]] bool OpenPieces(const std::filesystem::path& piecesPath);
    void RunEncoderBatch(std::span<const QuerySpec> batch, Scratch& scratch,
                         std::vector<std::vector<MaskEval>>& out) const;

    MappedFile modelFile_;
    MappedFile piecesFile_;
    bool open_{false};

    // Architecture parameters (read from model.bin header)
    std::uint32_t vocab_{0};
    std::uint32_t hidden_{0};
    std::uint32_t layers_{0};
    std::uint32_t heads_{0};
    std::uint32_t headDim_{0};
    std::uint32_t ffn_{0};
    std::uint32_t globalEvery_{3};
    std::uint32_t localWindow_{128};
    std::uint32_t maxSeqLen_{256};
    std::uint32_t maxCtxChars_{220};
    std::uint32_t logzMid_{0};
    std::uint32_t clsId_{6};
    std::uint32_t sepId_{4};
    std::uint32_t maskId_{5};
    std::uint32_t unkId_{0};
    bool hasLogzHead_{false};
    bool hasDecoderBias_{false};

    float normEps_{1e-5f};
    float globalRopeTheta_{160000.0f};
    float localRopeTheta_{10000.0f};
    float blendWeight_{1.20f};
    float escalateMargin_{2.0f};
    std::size_t maxCandidates_{6};
    float candidateScoreCap_{6.0f};
    std::size_t maxQueries_{16};  // caps worst-case multi-hunk/CAD tail latency (0 = unlimited)
    float lengthBonus_{0.0f};    // optional per-token ΔL adjustment (default 0.0)
    float cadBeta_{1.3f};        // Context-Aware Decoding weight when context is present
    float cadCap_{4.5f};         // per-candidate CAD clamp (nats)
    SpanScoringMode scoringMode_{SpanScoringMode::Symmetric};

    // Mapped weight pointers
    const std::int8_t* tokEmb_{nullptr};
    const float* tokEmbScale_{nullptr};
    std::vector<std::int32_t> tokEmbBias_;  // populated only if exact softmax fallback needed + AVX-VNNI
    const float* embNorm_{nullptr};
    std::vector<Layer> encoderLayers_;
    const float* finalNorm_{nullptr};
    const std::int8_t* headDense_{nullptr};
    const float* headDenseScale_{nullptr};
    std::vector<std::int32_t> headDenseBias_;
    const float* headNorm_{nullptr};
    const float* decoderBias_{nullptr};
    const float* logzW1_{nullptr};
    const float* logzB1_{nullptr};
    const float* logzW2_{nullptr};
    const float* logzB2_{nullptr};

    // Precomputed RoPE tables [maxSeqLen_ * (headDim_ / 2)]
    std::vector<float> globalCos_;
    std::vector<float> globalSin_;
    std::vector<float> localCos_;
    std::vector<float> localSin_;

    [[nodiscard]] bool IsByteOrUnk(std::uint32_t id) const noexcept {
        if (id == unkId_) return true;
        if (id < byteIdMin_) return false;
        const std::size_t off = static_cast<std::size_t>(id - byteIdMin_);
        return off < byteIdMask_.size() && byteIdMask_[off] != 0;
    }

    // Tokenizer lookup pointing directly into piecesFile_ mmap
    std::unordered_map<std::string_view, PieceInfo, StringViewHash, std::equal_to<>> pieces_;
    std::array<std::uint32_t, 256> byteIds_{};
    std::uint32_t byteIdMin_{0xFFFFFFFFu};
    std::vector<std::uint8_t> byteIdMask_;
    std::size_t maxPieceBytes_{0};
};

}  // namespace tekito::japanese
