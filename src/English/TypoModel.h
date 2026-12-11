#pragma once

#include <cstddef>
#include <string_view>

namespace tekito {

class TypoChannel;

struct TypoEvidence {
    std::size_t distance{0};
    bool repeatedKey{false};
    bool transposition{false};
    bool missingCharacter{false};
    bool extraCharacter{false};
    bool qwertyNeighbor{false};
};

// Whether `typed` reads as `word` typed with slips a hand makes: a key next
// to the right one (or a vowel for another, as English is misspelled), two
// keys swapped, a key left out, or one added next to
// its neighbors or doubled; at most one for a word of up to four letters,
// two for a longer one. A letter for one far from it on the keyboard
// (kaggle for gaggle, pixiv for pixie) is no slip: a word the dictionary
// lacks, typed as meant.
[[nodiscard]] bool IsPlausibleSlip(std::wstring_view typed, std::wstring_view word) noexcept;

// General typo evidence only. It does not contain misspelling->correction
// rows and does not decide ranking or automatic application.
class TypoModel final {
public:
    TypoModel() = default;
    // Costs slips by `channel` when given, else by the hand-set costs.
    explicit TypoModel(const TypoChannel* channel) noexcept : channel_(channel) {}

    [[nodiscard]] TypoEvidence Compare(std::wstring_view input,
                                       std::wstring_view target) const noexcept;

    // Edit distance with insertions/deletions costed above substitutions
    // (matching classical weighted spelling-correction models, where a
    // dropped/added character is a less common typing error than fat-
    // fingering an adjacent key), so ranking can weigh a candidate's error
    // plausibility as a continuous cost instead of an integer distance that
    // makes every distance-1 candidate beat every distance-2 one outright.
    [[nodiscard]] double WeightedCost(std::wstring_view input,
                                      std::wstring_view target) const noexcept;

    // How unlikely `input` is as `target` typed, in the unit of word
    // frequency (log10): -log10 P(input | target) by the channel, each slip
    // also paying for a slip being made at all; without a channel, the
    // weighted edit distance at ten per edit.
    [[nodiscard]] double ErrorCost(std::wstring_view input, std::wstring_view target) const noexcept;

    // Whether slips are costed by a channel estimated from typos.
    [[nodiscard]] bool HasChannel() const noexcept { return channel_ != nullptr; }

private:
    const TypoChannel* channel_{nullptr};
};

}  // namespace tekito
