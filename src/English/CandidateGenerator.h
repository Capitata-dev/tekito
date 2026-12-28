#pragma once

#include "English/Candidate.h"
#include "English/CandidateRanker.h"
#include "English/ConversionEngine.h"
#include "English/LexiconProvider.h"
#include "English/MisspellingProvider.h"
#include "English/PhraseModel.h"
#include "English/PolicyEngine.h"
#include "English/TypoChannel.h"
#include "English/TypoModel.h"

#include <string_view>
#include <unordered_set>
#include <vector>

namespace tekito {

class HomophoneIndex;
class PairContext;
class SocialLearningProvider;

class CandidateGenerator final {
public:
    explicit CandidateGenerator(const ILexiconProvider& lexiconProvider);
    CandidateGenerator(const ILexiconProvider& lexiconProvider,
                       const IMisspellingProvider& misspellingProvider);
    CandidateGenerator(const ILexiconProvider& lexiconProvider,
                       const IFrequencyProvider& frequencyProvider,
                       const IPhraseContextProvider& phraseProvider);
    CandidateGenerator(const ILexiconProvider& lexiconProvider,
                       const IMisspellingProvider& misspellingProvider,
                       const IFrequencyProvider& frequencyProvider,
                       const IPhraseContextProvider& phraseProvider,
                       const IUserLearningProvider& learningProvider);
    CandidateGenerator(const ILexiconProvider& lexiconProvider,
                       const ILexiconProvider& supplementaryProvider,
                       const IMisspellingProvider& misspellingProvider,
                       const IFrequencyProvider& frequencyProvider,
                       const IPhraseContextProvider& phraseProvider,
                       const IUserLearningProvider& learningProvider);
    CandidateGenerator(const ILexiconProvider& lexiconProvider,
                       const ILexiconProvider& supplementaryProvider,
                       const IMisspellingProvider& misspellingProvider,
                       const IFrequencyProvider& frequencyProvider,
                       const IPhraseContextProvider& phraseProvider,
                       const IUserLearningProvider& learningProvider,
                       const SocialLearningProvider& socialLearningProvider,
                       const HomophoneIndex* homophoneIndex = nullptr,
                       const PairContext* pairContext = nullptr);

    [[nodiscard]] std::vector<Candidate> Generate(
        std::wstring_view rawText, std::wstring_view context = {},
        std::wstring_view followingContext = {},
        const ConversionOptions& options = {}) const;

    // IConversionEngine::Recheck: `word` is a real word, but one a slip away
    // goes with the words before and after it far better.
    [[nodiscard]] std::optional<std::wstring> Recheck(std::wstring_view word, std::wstring_view context,
                                                      std::wstring_view followingContext) const;
    // IConversionEngine::Revise.
    [[nodiscard]] std::optional<std::wstring> Revise(std::wstring_view typed, std::wstring_view applied,
                                                     std::wstring_view context, std::wstring_view followingContext) const;

private:
    // `flags` for `candidate`, except that a correction the user undid for
    // this input is only offered from then on.
    [[nodiscard]] std::uint32_t Offered(std::wstring_view lowerRaw, std::wstring_view candidate,
                                        std::uint32_t flags) const;
    // How English is written whatever the spelling search found: "I",
    // contractions typed without the apostrophe (dont), two words typed
    // without the space (ofthe), names written with capitals (monday,
    // iphone) and a second capital typed by mistake (THe).
    void ApplyWritingRules(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                           std::wstring_view rawText, std::wstring_view lower, bool exact,
                           const ConversionOptions& options) const;
    // Space pressed one letter too early or too late ("int he" -> "in the",
    // "an dthe" -> "and the", "woul dbe" -> "would be").
    void ApplySpaceShift(std::vector<Candidate>& output, std::wstring_view rawText, std::wstring_view lower,
                         std::wstring_view context, const ConversionOptions& options) const;
    // "the the": the second one taken out, or offered to be.
    // A capitalized word no list knows (Cjicago, Sunddays) one slip from
    // the only known capitalized word that close (Chicago, Sundays): that
    // word on Space, the word as typed still offered.
    void ApplyCapitalizedSlip(std::vector<Candidate>& output, std::wstring_view rawText, std::wstring_view lower,
                              bool exact) const;
    void ApplyDoubledWord(std::vector<Candidate>& output, std::wstring_view rawText, std::wstring_view lower,
                          std::wstring_view context, const ConversionOptions& options) const;
    // Words in the other spelling (colour, for American) offered in the one
    // chosen; the word typed in it put right on Space.
    void ApplySpellingVariety(std::vector<Candidate>& output, std::wstring_view rawText, std::wstring_view lower,
                              const ConversionOptions& options) const;
    // Words that often follow the words before, starting with what is typed.
    void AddPredictions(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                        std::wstring_view rawText, std::wstring_view lower, std::wstring_view context,
                        const ConversionOptions& options) const;
    [[nodiscard]] bool IsWord(std::wstring_view lower) const;
    // Whether `lower` is two words that news text writes apart far more
    // often than joined (ofthe: of the), `typedScore` its own frequency.
    [[nodiscard]] bool WrittenApartMoreOften(std::wstring_view lower, double typedScore) const;

    const ILexiconProvider& lexiconProvider_;
    const ILexiconProvider* supplementaryProvider_{nullptr};
    const IMisspellingProvider& misspellingProvider_;
    const IFrequencyProvider& frequencyProvider_;
    const IPhraseContextProvider& phraseProvider_;
    const IUserLearningProvider& learningProvider_;
    const SocialLearningProvider* socialLearningProvider_{nullptr};
    const HomophoneIndex* homophoneIndex_{nullptr};
    const PairContext* pairContext_{nullptr};
    // The phrase pack as probabilities: the context's part in ranking.
    PhraseModel phraseModel_{phraseProvider_, frequencyProvider_};
    PolicyEngine policyEngine_;
    // Slips costed by the channel, weighed against word frequencies; an
    // engine made from a dictionary alone has none, and keeps the hand-set
    // costs (with every word as likely, the channel would put neume, a
    // letter left out, before name for neme).
    [[nodiscard]] static const TypoChannel* ChannelFor(const IFrequencyProvider& frequencyProvider);
    TypoModel typoModel_{ChannelFor(frequencyProvider_)};
    CandidateRanker ranker_;
};

}  // namespace tekito
