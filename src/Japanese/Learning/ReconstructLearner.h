#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::japanese {

// Detects when a user discards a reading that did not convert as desired and
// immediately reconstructs the intended word by combining and trimming other
// conversions (e.g. discard "さいこう" -> commit "再度" + Backspace -> commit
// "校正" + Backspace -> "再校" => learns "さいこう" -> "再校").
//
// Also catches split commits ("さい" -> "再" + "こう" -> "校") and full/partial
// backspace rewrites right after a commit. Strict reading-overlap and timing
// guards reject unrelated retypes.
class ReconstructLearner final {
public:
    struct LearnedWord {
        std::wstring reading;
        std::wstring surface;
        bool operator==(const LearnedWord&) const = default;
    };

    static constexpr std::uint64_t kTimeoutMs = 30000;

    // A composition with `reading` was cancelled (Esc) or backspaced to empty.
    void OnCancelComposition(std::wstring_view reading, std::uint64_t nowMs);
    // A Japanese composition committed `surface` from `reading`. Returns a
    // learned pair if a previously assembled word just completed before an
    // unrelated continuation (such as a particle "をする" or next clause).
    std::optional<LearnedWord> OnCommit(std::wstring_view reading, std::wstring_view surface, std::uint64_t nowMs);
    // Backspace pressed outside composition (deletes from the document).
    void OnBackspace(std::uint64_t nowMs);
    // Caret move, Enter, Space, punctuation, or focus change: finalizes if a
    // valid reconstruction is ready, then clears active tracking.
    std::optional<LearnedWord> OnBoundary(std::uint64_t nowMs);
    void Reset() noexcept;

private:
    struct CharOrigin {
        wchar_t ch{0};
        std::size_t pieceId{0};
        std::wstring reading;
    };

    [[nodiscard]] bool Expired(std::uint64_t nowMs) const noexcept;
    [[nodiscard]] std::optional<LearnedWord> TryExtract() const;
    [[nodiscard]] static bool IsValidTargetReading(std::wstring_view reading) noexcept;
    [[nodiscard]] static bool IsValidSurface(std::wstring_view surface, std::wstring_view reading) noexcept;
    [[nodiscard]] static bool ReadingsCoverTarget(std::wstring_view target,
                                                  const std::vector<std::wstring>& pieceReadings) noexcept;

    std::wstring pendingReading_;
    std::wstring discardedSurface_;
    std::vector<CharOrigin> assembled_;
    std::size_t nextPieceId_{1};
    bool hadBackspace_{false};
    std::uint64_t lastActivityMs_{0};

    // Most recent committed word before any discard, so immediate backspaces
    // deleting all or part of it can initiate reconstruction seamlessly.
    std::wstring lastCommitReading_;
    std::wstring lastCommitOriginalSurface_;
    std::wstring lastCommitRemaining_;
    bool lastCommitEdited_{false};
    std::uint64_t lastCommitMs_{0};
};

}  // namespace tekito::japanese
