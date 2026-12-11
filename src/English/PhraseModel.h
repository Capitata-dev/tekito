#pragma once

#include "English/RankingData.h"

#include <string>
#include <string_view>
#include <vector>

namespace tekito {

// The phrase pack as probabilities (Article 7): how likely a word is after
// the one or two words before it, the counts discounted and the rest of the
// probability given to what a shorter context says (interpolated absolute
// discounting, down to the word on its own from the frequency pack).
class PhraseModel final {
public:
    PhraseModel(const IPhraseContextProvider& phrases, const IFrequencyProvider& frequency) noexcept
        : phrases_(phrases), frequency_(frequency) {}

    // log10 P(word | context), the context's last one or two words used;
    // nothing known about the word: 0.
    [[nodiscard]] double LogProbability(std::wstring_view word, const std::vector<std::wstring>& context) const;
    // How much likelier the words around make `word` than it is on its own:
    // the words before it, and the next words after it given it, ten times
    // log10 of the ratio (the phrase pack's own scale). 0 when nothing is
    // known.
    [[nodiscard]] double ContextGain(std::wstring_view word, const std::vector<std::wstring>& previous,
                                     const std::vector<std::wstring>& following) const;

private:
    [[nodiscard]] double Unigram(std::wstring_view word) const;
    // P(word | the last `length` words of context).
    [[nodiscard]] double Probability(std::wstring_view word, const std::vector<std::wstring>& context,
                                     std::size_t length) const;

    const IPhraseContextProvider& phrases_;
    const IFrequencyProvider& frequency_;
};

}  // namespace tekito
