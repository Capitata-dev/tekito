#pragma once

#include <array>
#include <filesystem>
#include <string_view>

namespace tekito {

// What a hand does to a word it means to type, as costs: -log10 of how
// often each slip is made per chance to make it (a key for another, a key
// left out, one added, two swapped), estimated from typos people fixed.
// Kept in the Data Pack typo-channel; ranking weighs a candidate by the
// cost of the slips that turn it into what was typed.
class TypoChannel final {
public:
    // The pack's table, read once; nullptr when the pack is not there.
    [[nodiscard]] static const TypoChannel* Default();

    // Reads a table of kind<TAB>a<TAB>b<TAB>cost rows; false when the file
    // cannot be read or holds no rows.
    [[nodiscard]] bool Load(const std::filesystem::path& path);

    // `typed` for the meant letter `meant`.
    [[nodiscard]] double Substitution(wchar_t meant, wchar_t typed, bool first) const noexcept;
    // The meant letter `meant` left out; `before` is the meant letter before
    // it (0 at the start).
    [[nodiscard]] double Missing(wchar_t before, wchar_t meant, bool first) const noexcept;
    // The key `typed` added between the typed keys `before` and `after`
    // (0 at either end).
    [[nodiscard]] double Extra(wchar_t before, wchar_t typed, wchar_t after, bool first) const noexcept;
    // The meant letters `a` then `b` typed the other way round.
    [[nodiscard]] double Transposition(wchar_t a, wchar_t b, bool first) const noexcept;

private:
    static constexpr std::size_t kLetters = 26;
    std::array<std::array<double, kLetters>, kLetters> substitution_{};
    std::array<double, kLetters> missingDoubled_{};
    std::array<double, kLetters> missingSingle_{};
    std::array<std::array<double, kLetters>, kLetters> transposition_{};
    double extraRepeat_{2.3};
    double extraNear_{2.9};
    double extraOther_{3.1};
    double transpositionDefault_{1.7};
    double firstSubstitution_{0.0};
    double firstTransposition_{0.0};
    double firstExtra_{0.0};
    double firstMissing_{0.0};
    // Costs for a key that is no letter (a digit, an apostrophe): the
    // dearest of each kind.
    double otherSubstitution_{3.5};
    double otherMissing_{2.0};
    // Empirical mean substitution costs for QWERTY neighbors vs distant keys,
    // calibrated directly from channel.tsv on Load() for non-QWERTY layouts.
    double nearSubCost_{2.75};
    double farSubCost_{3.85};
};

}  // namespace tekito
