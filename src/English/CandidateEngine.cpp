#include "English/CandidateEngine.h"

#include "English/AutoApplyPolicy.h"
#include "English/BuiltinLexicon.h"
#include "Foundation/DataPacks.h"
#include "English/ExternalLexiconProvider.h"
#include "English/ExternalRankingProviders.h"
#include "English/ExternalSlangProvider.h"
#include "English/HomophoneIndex.h"
#include "English/MisspellingProvider.h"
#include "English/PairContext.h"
#include "English/RunTogether.h"
#include "Special/SpecialConversions.h"
#include "English/UserDictionary.h"
#include "English/UserLearning.h"
#include "English/UserLexiconProvider.h"

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <memory>
#include <mutex>

namespace tekito {
namespace {

// Everything the default engine reads from Data Packs. Loading it takes
// seconds and hundreds of MB, and it is read-only afterwards (the providers
// that read files lock internally), so one copy serves every engine in the
// process -- a host application with several UI threads, each with its own
// text service, must not load it once per thread.
struct SharedProviders {
    ExternalLexiconProvider externalProvider;
    ExternalSlangProvider slangProvider;
    ExternalSlangProvider wiktionarySlangProvider;
    ExternalSlangProvider properNounProvider;
    // Names from Wikidata (english-names): people, companies, brands, works.
    ExternalSlangProvider namesProvider;
    ExternalSlangProvider emojiProvider;
    ExternalSlangProvider socialExpressionProvider;
    ExternalSlangProvider japanesePhoneticProvider;
    WikipediaCommonMisspellingsProvider wikipediaProvider;
    ExternalFrequencyProvider frequencyProvider;
    ExternalPhraseContextProvider phraseProvider;
    HomophoneIndex homophoneIndex;
    PairContext pairContext;
    BuiltinLexiconProvider builtinProvider;
    CompositeLexiconProvider externalWithFallback;
    CompositeLexiconProvider wiktionaryWithSlang;
    CompositeLexiconProvider emojiWithExpressions;
    CompositeLexiconProvider socialWithExpressions;
    CompositeLexiconProvider phoneticWithExpressions;
    CompositeLexiconProvider namesWithPhonetic;
    CompositeLexiconProvider supplementaryProvider;

    SharedProviders()
        : externalProvider(ExternalLexiconProvider::DefaultPath()),
          slangProvider(ExternalSlangProvider::DefaultPath()),
          wiktionarySlangProvider(PackDirectory(L"wiktionary-slang") / L"entries.tsv",
                                  CandidateSourceWiktionary),
          properNounProvider(PackDirectory(L"proper-nouns") / L"entries.tsv",
                             CandidateSourceProperNoun),
          namesProvider(PackDirectory(L"english-names") / L"entries.tsv",
                        CandidateSourceProperNoun),
          emojiProvider(PackDirectory(L"emoji") / L"entries.tsv",
                        CandidateSourceEmoji),
          socialExpressionProvider(PackDirectory(L"social-expression") / L"entries.tsv",
                                   CandidateSourceSocialExpression),
          japanesePhoneticProvider(PackDirectory(L"japanese-phonetic") / L"entries.tsv",
                                   CandidateSourceJapanesePhonetic),
          wikipediaProvider(WikipediaCommonMisspellingsProvider::DefaultPath()),
          frequencyProvider(ExternalFrequencyProvider::DefaultPath()),
          phraseProvider(ExternalPhraseContextProvider::DefaultPath()),
          homophoneIndex(HomophoneIndex::DefaultPath(), frequencyProvider),
          pairContext(PairContext::DefaultPath()),
          externalWithFallback(externalProvider, builtinProvider),
          wiktionaryWithSlang(wiktionarySlangProvider, slangProvider),
          emojiWithExpressions(emojiProvider, wiktionaryWithSlang),
          socialWithExpressions(socialExpressionProvider, emojiWithExpressions),
          phoneticWithExpressions(japanesePhoneticProvider, socialWithExpressions),
          namesWithPhonetic(namesProvider, phoneticWithExpressions),
          supplementaryProvider(properNounProvider, namesWithPhonetic) {
        // Precompute the frequency sum and homophone index on the background
        // preload thread so the first typed word never pays a cold 150ms stall
        // on the UI thread.
        (void)frequencyProvider.TotalCount();
        homophoneIndex.Preload();
    }
};

std::mutex g_sharedProvidersMutex;
std::shared_ptr<const SharedProviders> g_sharedProviders;  // kept for the life of the process
std::atomic<bool> g_sharedProvidersLoaded{false};

std::shared_ptr<const SharedProviders> AcquireSharedProviders() {
    // Held while loading, so concurrent callers wait for the one load
    // instead of each starting their own.
    std::lock_guard lock(g_sharedProvidersMutex);
    if (!g_sharedProviders) {
        g_sharedProviders = std::make_shared<const SharedProviders>();
        g_sharedProvidersLoaded.store(true, std::memory_order_release);
    }
    return g_sharedProviders;
}

const IUserLearningProvider& NoUserLearning() {
    static const NullUserLearningProvider provider;
    return provider;
}

const SocialLearningProvider& NoSocialLearning() {
    static const SocialLearningStore store;
    static const SocialLearningProvider provider(store);
    return provider;
}

}  // namespace

void PreloadDefaultEngineData() {
    (void)AcquireSharedProviders();
}

bool IsDefaultEngineDataLoaded() noexcept {
    return g_sharedProvidersLoaded.load(std::memory_order_acquire);
}

// Per-engine part: only the user's dictionary, layered over the shared data.
struct CandidateEngine::Providers {
    std::shared_ptr<const SharedProviders> shared;
    UserDictionary emptyUserDictionary;
    UserLexiconProvider userProvider;
    CompositeLexiconProvider provider;

    explicit Providers(const UserDictionary* dictionary)
        : shared(AcquireSharedProviders()),
          userProvider(dictionary ? *dictionary : emptyUserDictionary),
          provider(userProvider, shared->externalWithFallback) {}
};

CandidateEngine::CandidateEngine()
    : CandidateEngine(nullptr, NoUserLearning(), NoSocialLearning()) {}

CandidateEngine::CandidateEngine(const ILexiconProvider& lexiconProvider)
    : generator_(std::make_unique<CandidateGenerator>(lexiconProvider)) {}

CandidateEngine::CandidateEngine(const UserDictionary& dictionary)
    : CandidateEngine(&dictionary, NoUserLearning(), NoSocialLearning()) {}

CandidateEngine::CandidateEngine(const UserDictionary& dictionary,
                                 const IUserLearningProvider& learningProvider)
    : CandidateEngine(&dictionary, learningProvider, NoSocialLearning()) {}

CandidateEngine::CandidateEngine(const UserDictionary& dictionary,
                                 const IUserLearningProvider& learningProvider,
                                 const SocialLearningProvider& socialLearningProvider)
    : CandidateEngine(&dictionary, learningProvider, socialLearningProvider) {}

CandidateEngine::CandidateEngine(const UserDictionary* dictionary,
                                 const IUserLearningProvider& learningProvider,
                                 const SocialLearningProvider& socialLearningProvider)
    : providers_(std::make_unique<Providers>(dictionary)),
      generator_(std::make_unique<CandidateGenerator>(
          providers_->provider, providers_->shared->supplementaryProvider,
          providers_->shared->wikipediaProvider, providers_->shared->frequencyProvider,
          providers_->shared->phraseProvider, learningProvider, socialLearningProvider,
          &providers_->shared->homophoneIndex, &providers_->shared->pairContext)) {}

CandidateEngine::~CandidateEngine() = default;

void CandidateEngine::RefreshUserDictionary() {
    if (!providers_) return;
    // The top-level composite caches the user entries it was built from.
    providers_->userProvider.Refresh();
    providers_->provider.Refresh();
}

ConversionResult CandidateEngine::Convert(const ConversionRequest& request) const {
    if (!generator_) return {};

    auto rawText = request.rawText;
    const bool engineCapitalized = request.capitalization.origin ==
                                   CapitalizationOrigin::EngineApplied;
    if (engineCapitalized && !rawText.empty()) {
        rawText.front() = static_cast<wchar_t>(std::towlower(rawText.front()));
    }

    auto candidates = generator_->Generate(rawText, request.context.precedingText,
                                           request.context.followingText,
                                           request.options);
    if (request.options.spacelessEnglish) AddRunTogether(rawText, request.options, candidates);
    // A word written with a capital inside it (iPhone, macOS, eBay) keeps
    // its own first letter: IPhone is never meant.
    const auto ownCase = [](const std::wstring& text) {
        return !text.empty() && std::iswlower(text.front()) &&
               std::any_of(text.begin() + 1, text.end(), [](wchar_t c) { return std::iswupper(c) != 0; });
    };
    if (engineCapitalized) {
        for (auto& candidate : candidates) {
            if (!candidate.text.empty() && !candidate.isProtected &&
                candidate.label != SemanticLabel::ProperNoun && !ownCase(candidate.text)) {
                candidate.text.front() =
                    static_cast<wchar_t>(std::towupper(candidate.text.front()));
            }
        }
    } else if (request.context.sentenceStart && !rawText.empty() && std::iswlower(rawText.front())) {
        // Sentence-start capitalization is offered as a boundary normalization
        // rather than mutating the keystroke while typing, so tokens that end
        // without Space (e.g. kanta@example.com, https://example.com) stay as
        // typed without any field-type or address detection.
        const bool plainLower = std::all_of(rawText.begin(), rawText.end(), [](wchar_t c) {
            return std::iswlower(c) != 0 || c == L'\'' || c == L'\u2019';
        });
        const bool originalProtected = std::any_of(candidates.begin(), candidates.end(), [](const Candidate& c) {
            return c.isOriginal && (c.isProtected || (c.policyFlags & CandidatePolicyProtect) != 0);
        });
        const bool userCasingSpecified = std::any_of(candidates.begin(), candidates.end(), [](const Candidate& c) {
            return (c.sourceFlags & CandidateSourceUserDictionary) != 0 &&
                   ((c.policyFlags & CandidatePolicyProtect) != 0 ||
                    (!c.isOriginal && (c.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0));
        });
        if (plainLower && !originalProtected && !userCasingSpecified && !candidates.empty()) {
            const auto capitalize = [&](Candidate& candidate) {
                if (!candidate.text.empty() && !candidate.isProtected &&
                    candidate.label != SemanticLabel::ProperNoun &&
                    candidate.label != SemanticLabel::Emoji &&
                    !ownCase(candidate.text) && std::iswlower(candidate.text.front())) {
                    candidate.text.front() = static_cast<wchar_t>(std::towupper(candidate.text.front()));
                }
            };
            if (!candidates.front().isOriginal) {
                for (auto& candidate : candidates) {
                    if (!candidate.isOriginal) capitalize(candidate);
                }
            } else {
                // Keep rawText as an Original fallback candidate and insert the
                // sentence-start capitalized form at front so Space/punctuation
                // applies it (and Backspace restores rawText).
                for (auto& candidate : candidates) {
                    if (!candidate.isOriginal) capitalize(candidate);
                }
                std::wstring cap = rawText;
                cap.front() = static_cast<wchar_t>(std::towupper(cap.front()));
                const auto existing = std::find_if(candidates.begin(), candidates.end(),
                                                   [&](const Candidate& c) { return c.text == cap; });
                if (existing != candidates.end()) {
                    Candidate moved = std::move(*existing);
                    candidates.erase(existing);
                    moved.isOriginal = false;
                    moved.policyFlags = request.options.correctionEnabled ? CandidatePolicyNormalize
                                                                          : CandidatePolicySuggestOnly;
                    moved.sourceFlags |= CandidateSourceSingleEdit;
                    candidates.insert(candidates.begin(), std::move(moved));
                } else {
                    Candidate capCand;
                    capCand.text = std::move(cap);
                    capCand.label = SemanticLabel::None;
                    capCand.isOriginal = false;
                    capCand.score = candidates.front().score + 1.0;
                    capCand.policyFlags = request.options.correctionEnabled ? CandidatePolicyNormalize
                                                                            : CandidatePolicySuggestOnly;
                    capCand.sourceFlags = CandidateSourceSingleEdit;
                    candidates.insert(candidates.begin(), std::move(capCand));
                }
            }
        }
    }
    if (request.options.special.dates) AddDates(rawText, candidates);
    if (request.options.special.symbols) AddSymbols(rawText, candidates);
    if (request.options.special.numbers) AddNumbers(rawText, candidates);
    // Numbered as listed, with what was added.
    for (std::size_t i = 0; i < candidates.size(); ++i) candidates[i].id = static_cast<std::uint32_t>(i + 1);
    return {std::move(candidates)};
}

std::optional<std::wstring> CandidateEngine::Recheck(std::wstring_view word, std::wstring_view precedingText,
                                                     std::wstring_view followingText) const {
    if (!generator_) return std::nullopt;
    return generator_->Recheck(word, precedingText, followingText);
}

std::optional<std::wstring> CandidateEngine::Revise(std::wstring_view typed, std::wstring_view applied,
                                                    std::wstring_view precedingText,
                                                    std::wstring_view followingText) const {
    if (!generator_) return std::nullopt;
    return generator_->Revise(typed, applied, precedingText, followingText);
}

void CandidateEngine::AddRunTogether(std::wstring_view rawText, const ConversionOptions& options,
                                     std::vector<Candidate>& candidates) const {
    (void)options;
    // Long enough to be words; not a word the list has (therapist is not
    // the rapist). Words of three letters or more this well known, shorter
    // ones common; Space puts the spaces in when every word is this well
    // known (tomorrow, not github).
    constexpr std::size_t kShortest = 7;
    constexpr std::size_t kShortWord = 2;
    constexpr double kListed = 0.9;
    constexpr double kKnown = 2.5;
    constexpr double kCommon = 4.0;
    constexpr double kApply = 3.5;
    if (rawText.size() < kShortest || !std::all_of(rawText.begin(), rawText.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; })) {
        return;
    }
    // An engine made from a dictionary alone has no frequencies to split by.
    if (!providers_) return;
    const auto& frequency = providers_->shared->frequencyProvider;
    if (frequency.Score(rawText) >= kListed) return;
    const auto score = [&](std::wstring_view word) { return frequency.Score(word); };
    // One letter only as common as a and i; two-letter words only everyday
    // English words (so safetensors never splits into "safe ten so rs").
    constexpr double kOneLetterWord = 5.0;
    constexpr std::wstring_view kEverydayTwo[] = {L"of", L"in", L"on", L"at", L"to", L"is", L"it", L"be", L"by",
                                                  L"as", L"an", L"or", L"if", L"so", L"no", L"do", L"go", L"he",
                                                  L"me", L"my", L"we", L"up", L"us", L"am", L"ok"};
    const auto known = [&](std::wstring_view word) {
        if (word.size() == 1) {
            const wchar_t ch = word[0];
            return (ch == L'a' || ch == L'i') && score(word) >= kOneLetterWord;
        }
        if (word.size() <= kShortWord) {
            return std::find(std::begin(kEverydayTwo), std::end(kEverydayTwo), word) != std::end(kEverydayTwo) &&
                   score(word) >= kCommon;
        }
        return score(word) >= kKnown;
    };
    const auto words = SplitRunTogether(rawText, known, score);
    if (!words || words->size() < 2) return;
    // Two words are only offered here (ApplyWritingRules handles high-bigram 2-word splits);
    // 3+ words auto-apply only when every adjacent pair has real phrase support.
    constexpr std::size_t kApplyWords = 3;
    const auto& phrases = providers_->shared->phraseProvider;
    bool pairsCoherent = words->size() >= kApplyWords;
    if (pairsCoherent) {
        for (std::size_t i = 0; i + 1 < words->size(); ++i) {
            if (phrases.Score((*words)[i + 1], (*words)[i]) < 12.0) {
                pairsCoherent = false;
                break;
            }
        }
    }
    const bool common = pairsCoherent &&
                        std::all_of(words->begin(), words->end(), [&](const std::wstring& word) { return score(word) >= kApply; });
    // Each word as Space writes it alone (Monday, I).
    std::wstring text;
    for (const auto& word : *words) {
        std::wstring written = word;
        for (const auto& candidate : generator_->Generate(word)) {
            const auto& t = candidate.text;
            bool same = t.size() == word.size() && t != word && (candidate.policyFlags & CandidatePolicyNormalize) != 0;
            for (std::size_t i = 0; i < t.size() && same; ++i) same = std::towlower(t[i]) == word[i];
            if (same) {
                written = t;
                break;
            }
        }
        text += (text.empty() ? L"" : L" ") + written;
    }
    Candidate candidate;
    candidate.text = std::move(text);
    candidate.label = SemanticLabel::Suggestion;
    candidate.sourceFlags = CandidateSourceRunTogether;
    // A typo one edit away comes first (apartmet: apartment, staright:
    // straight, not st a right).
    constexpr std::uint32_t kOneEdit = CandidateSourceSingleEdit | CandidateSourceRepeatedKey | CandidateSourceTransposition |
                                       CandidateSourceMissingCharacter | CandidateSourceExtraCharacter;
    const bool corrected = AutoApplyPolicy().SelectForBoundary(rawText, candidates).has_value() ||
                           std::any_of(candidates.begin(), candidates.end(), [&](const Candidate& c) {
                               return !c.isOriginal && (c.policyFlags & CandidatePolicyCorrect) != 0 && (c.sourceFlags & kOneEdit) != 0;
                           });
    const bool apply = common && !corrected;
    candidate.policyFlags = apply ? CandidatePolicyNormalize : CandidatePolicySuggestOnly;
    if (apply) {
        // Space puts this in: the other choices are only offered.
        for (auto& other : candidates) {
            if (!other.isOriginal) other.policyFlags |= CandidatePolicySuggestOnly;
        }
        candidates.insert(candidates.begin(), std::move(candidate));
        return;
    }
    const auto original = std::find_if(candidates.begin(), candidates.end(),
                                       [](const Candidate& c) { return c.isOriginal; });
    candidates.insert(original == candidates.end() ? candidates.end() : original + 1, std::move(candidate));
}

void CandidateEngine::AddDates(std::wstring_view rawText, std::vector<Candidate>& candidates) {
    std::wstring word(rawText);
    for (auto& c : word) c = static_cast<wchar_t>(std::towlower(c));
    auto dates = SpecialConversions::Installed().Dates(SpecialConversions::Language::English, word,
                                                       LocalTime::Now());
    if (dates.empty() || candidates.empty()) return;
    // Keep up to two primary English date formats on Page 1 after the word as
    // typed; remaining formats start Page 2 so Page 1 is not filled solely by
    // date variants.
    constexpr std::size_t kPageOneDates = 2;
    constexpr std::size_t kSecondPage = 5;
    const auto original = std::find_if(candidates.begin(), candidates.end(),
                                       [](const Candidate& candidate) { return candidate.isOriginal; });
    std::size_t atIndex = original == candidates.end()
                              ? 1u
                              : static_cast<std::size_t>(original - candidates.begin()) + 1u;
    std::size_t inserted = 0;
    for (auto& date : dates) {
        Candidate candidate;
        candidate.text = std::move(date);
        candidate.isProtected = true;
        candidate.policyFlags = CandidatePolicySuggestOnly;
        if (inserted < kPageOneDates) {
            const auto pos = std::min(atIndex, candidates.size());
            candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(pos), std::move(candidate));
            atIndex = pos + 1u;
        } else {
            const auto pageTwo = std::min<std::size_t>(candidates.size(), kSecondPage + (inserted - kPageOneDates));
            candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(pageTwo), std::move(candidate));
        }
        ++inserted;
    }
}

void CandidateEngine::AddSymbols(std::wstring_view rawText, std::vector<Candidate>& candidates) {
    std::wstring word(rawText);
    for (auto& c : word) c = static_cast<wchar_t>(std::towlower(c));
    auto symbols = SpecialConversions::Installed().SymbolsNamed(word);
    if (symbols.empty() || candidates.empty()) return;
    // Compact symbols (♡, ♥, ☆, ★, →, ©, ™) stay on Page 1 after the word as
    // typed and its emoji (at most 2); multi-character kaomoji from the common
    // kaomoji pack start at Page 2 so Page 1 stays focused on English words,
    // slang expansions (I don't know, oh my god), and at most 1 emoji.
    constexpr std::size_t kPageOneSymbols = 2;
    constexpr std::size_t kSecondPage = 5;
    const auto original = std::find_if(candidates.begin(), candidates.end(),
                                       [](const Candidate& candidate) { return candidate.isOriginal; });
    std::size_t atIndex = original == candidates.end()
                              ? 1u
                              : static_cast<std::size_t>(original - candidates.begin()) + 1u;
    while (atIndex < candidates.size() && candidates[atIndex].label == SemanticLabel::Emoji) ++atIndex;
    std::size_t pageOneInserted = 0;
    std::size_t pageTwoInserted = 0;
    for (auto& symbol : symbols) {
        const bool seen = std::any_of(candidates.begin(), candidates.end(),
                                      [&](const Candidate& candidate) { return candidate.text == symbol; });
        if (seen) continue;
        const bool compactSymbol = symbol.size() <= 2;
        Candidate candidate;
        candidate.text = std::move(symbol);
        candidate.isProtected = true;
        candidate.policyFlags = CandidatePolicySuggestOnly;
        if (compactSymbol && pageOneInserted < kPageOneSymbols) {
            const auto pos = std::min(atIndex, candidates.size());
            candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(pos), std::move(candidate));
            atIndex = pos + 1u;
            ++pageOneInserted;
        } else {
            const auto dest = std::min<std::size_t>(candidates.size(), kSecondPage + pageTwoInserted);
            candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(dest), std::move(candidate));
            ++pageTwoInserted;
        }
    }
}

void CandidateEngine::AddNumbers(std::wstring_view rawText, std::vector<Candidate>& candidates) {
    const auto digits = SpecialConversions::EnglishNumber(rawText);
    if (!digits || candidates.empty()) return;
    // In English Auto mode, offer ASCII digits and the English ordinal (3, 3rd)
    // on Page 1 instead of Japanese full-width digits and kanji numerals (３, 三, 参).
    std::vector<std::wstring> numbers{*digits};
    if (!digits->empty() && std::all_of(digits->begin(), digits->end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
        const wchar_t last = digits->back();
        const bool teen = digits->size() >= 2 && (*digits)[digits->size() - 2] == L'1';
        const std::wstring_view suffix = teen ? L"th"
                                              : last == L'1' ? L"st"
                                              : last == L'2' ? L"nd"
                                              : last == L'3' ? L"rd"
                                                             : L"th";
        numbers.push_back(*digits + std::wstring(suffix));
    }
    // After the word as typed and its emoji, as symbols are: a number is
    // only ever offered.
    auto at = std::find_if(candidates.begin(), candidates.end(),
                           [](const Candidate& candidate) { return candidate.isOriginal; });
    at = at == candidates.end() ? candidates.begin() + 1 : at + 1;
    while (at != candidates.end() && at->label == SemanticLabel::Emoji) ++at;
    for (auto& number : numbers) {
        const bool seen = std::any_of(candidates.begin(), candidates.end(),
                                      [&](const Candidate& candidate) { return candidate.text == number; });
        if (seen) continue;
        Candidate candidate;
        candidate.text = std::move(number);
        candidate.isProtected = true;
        candidate.policyFlags = CandidatePolicySuggestOnly;
        at = candidates.insert(at, std::move(candidate)) + 1;
    }
}

std::vector<Candidate> CandidateEngine::Generate(std::wstring_view rawText) const {
    return generator_ ? generator_->Generate(rawText) : std::vector<Candidate>{};
}

const IPhraseContextProvider& SharedPhraseContext() {
    return AcquireSharedProviders()->phraseProvider;
}

}  // namespace tekito
