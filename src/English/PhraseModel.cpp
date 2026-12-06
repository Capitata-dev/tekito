#include "English/PhraseModel.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace tekito {

namespace {

// Taken from every count seen after a context, and given to the shorter
// context instead, in proportion to how many different words followed.
constexpr double kDiscount = 0.75;
// A word the frequency pack lacks counts as half of one seen once.
constexpr double kUnseenCount = 0.5;

std::wstring Lower(std::wstring_view text) {
    std::wstring lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return lower;
}

}  // namespace

double PhraseModel::Unigram(std::wstring_view word) const {
    const double total = frequency_.TotalCount();
    if (total <= 0.0) return 0.0;
    const double score = frequency_.Score(word);
    return (score > 0.0 ? std::pow(10.0, score) : kUnseenCount) / total;
}

double PhraseModel::Probability(std::wstring_view word, const std::vector<std::wstring>& context,
                                std::size_t length) const {
    if (length == 0 || context.size() < length) return Unigram(word);
    const double shorter = Probability(word, context, length - 1);
    std::wstring key;
    for (std::size_t i = context.size() - length; i < context.size(); ++i) {
        if (!key.empty()) key.push_back(L' ');
        key += Lower(context[i]);
    }
    const auto counts = phrases_.Counts(word, key);
    if (counts.total <= 0.0) return shorter;
    return std::max(counts.pair - kDiscount, 0.0) / counts.total +
           kDiscount * counts.kinds / counts.total * shorter;
}

double PhraseModel::LogProbability(std::wstring_view word, const std::vector<std::wstring>& context) const {
    const double probability = Probability(Lower(word), context, std::min<std::size_t>(2, context.size()));
    return probability > 0.0 ? std::log10(probability) : 0.0;
}

double PhraseModel::ContextGain(std::wstring_view word, const std::vector<std::wstring>& previous,
                                const std::vector<std::wstring>& following) const {
    constexpr double kScale = 10.0;
    const auto target = Lower(word);
    const double alone = Unigram(target);
    if (alone <= 0.0) return 0.0;
    double gain = 0.0;
    // The words before it.
    if (!previous.empty()) {
        gain += std::log10(Probability(target, previous, std::min<std::size_t>(2, previous.size())) / alone);
    }
    // The next word, after it (and the word before it); and the one after
    // that, after it and the next.
    if (!following.empty()) {
        std::vector<std::wstring> context;
        if (!previous.empty()) context.push_back(previous.back());
        context.push_back(target);
        const auto next = Lower(following[0]);
        const double nextAlone = Unigram(next);
        if (nextAlone > 0.0) gain += std::log10(Probability(next, context, context.size()) / nextAlone);
        if (following.size() > 1) {
            const auto after = Lower(following[1]);
            const std::vector<std::wstring> both{target, next};
            const std::vector<std::wstring> nextOnly{next};
            const double without = Probability(after, nextOnly, 1);
            if (without > 0.0) gain += std::log10(Probability(after, both, 2) / without);
        }
    }
    return kScale * gain;
}

}  // namespace tekito
