#include "English/CandidateGenerator.h"

#include "English/HomophoneIndex.h"
#include "English/PairContext.h"
#include "Foundation/KeyboardGeometry.h"
#include "English/SpellingVariants.h"

#include "English/UserLearning.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_set>

namespace tekito {
namespace {

std::wstring Lower(std::wstring_view value) {
    std::wstring result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return result;
}

std::vector<std::wstring> ContextWords(std::wstring_view value) {
    std::vector<std::wstring> words;
    std::wstring current;
    for (const wchar_t ch : value) {
        if (std::iswalpha(ch) || ch == L'\'' || ch == L'\u2019') {
            current.push_back(ch == L'\u2019' ? L'\'' : static_cast<wchar_t>(std::towlower(ch)));
        } else if (!current.empty()) {
            words.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) words.push_back(std::move(current));
    return words;
}

std::wstring JoinWords(const std::vector<std::wstring>& words, std::size_t start,
                       std::size_t count) {
    std::wstring result;
    for (std::size_t index = start; index < start + count && index < words.size(); ++index) {
        if (!result.empty()) result.push_back(L' ');
        result += words[index];
    }
    return result;
}

bool IsAllLower(std::wstring_view value) {
    return std::all_of(value.begin(), value.end(), [](wchar_t ch) {
        return !std::iswalpha(ch) || std::iswlower(ch);
    });
}

bool IsCapitalized(std::wstring_view value) {
    return value.size() > 1 && std::iswupper(value.front()) &&
           std::all_of(value.begin() + 1, value.end(), [](wchar_t ch) {
               return !std::iswalpha(ch) || std::iswlower(ch);
           });
}

// A word typed with a second capital by mistake: "THe", "MOnday" (two
// capitals, then only small letters).
bool HasTwoInitialCapitals(std::wstring_view value) {
    if (value.size() < 3 || !std::iswupper(value[0]) || !std::iswupper(value[1])) return false;
    return std::all_of(value.begin() + 2, value.end(), [](wchar_t ch) { return std::iswlower(ch) != 0; });
}

struct CasingRule {
    std::wstring_view lower;
    std::wstring_view written;
    bool automatic;
};

// Words always written with capitals: the pronoun I, days, months, languages and
// nationalities, holidays and a few product names. Those that are also
// everyday small words (march, may, august, polish, china, turkey) are
// only offered.
constexpr CasingRule kCasingRules[] = {
    {L"i", L"I", true},
    {L"monday", L"Monday", true}, {L"tuesday", L"Tuesday", true}, {L"wednesday", L"Wednesday", true},
    {L"thursday", L"Thursday", true}, {L"friday", L"Friday", true}, {L"saturday", L"Saturday", true},
    {L"sunday", L"Sunday", true},
    {L"january", L"January", true}, {L"february", L"February", true}, {L"march", L"March", false},
    {L"april", L"April", true}, {L"may", L"May", false}, {L"june", L"June", true}, {L"july", L"July", true},
    {L"august", L"August", false}, {L"september", L"September", true}, {L"october", L"October", true},
    {L"november", L"November", true}, {L"december", L"December", true},
    {L"english", L"English", true}, {L"japanese", L"Japanese", true}, {L"chinese", L"Chinese", true},
    {L"korean", L"Korean", true}, {L"french", L"French", true}, {L"german", L"German", true},
    {L"spanish", L"Spanish", true}, {L"italian", L"Italian", true}, {L"russian", L"Russian", true},
    {L"portuguese", L"Portuguese", true}, {L"dutch", L"Dutch", true}, {L"arabic", L"Arabic", true},
    {L"hindi", L"Hindi", true}, {L"thai", L"Thai", true}, {L"vietnamese", L"Vietnamese", true},
    {L"indonesian", L"Indonesian", true}, {L"greek", L"Greek", true}, {L"swedish", L"Swedish", true},
    {L"norwegian", L"Norwegian", true}, {L"danish", L"Danish", true}, {L"finnish", L"Finnish", true},
    {L"turkish", L"Turkish", true}, {L"hebrew", L"Hebrew", true}, {L"latin", L"Latin", true},
    {L"polish", L"Polish", false}, {L"american", L"American", true}, {L"british", L"British", true},
    {L"european", L"European", true}, {L"asian", L"Asian", true}, {L"african", L"African", true},
    {L"canadian", L"Canadian", true}, {L"australian", L"Australian", true}, {L"mexican", L"Mexican", true},
    {L"brazilian", L"Brazilian", true}, {L"indian", L"Indian", true}, {L"irish", L"Irish", true},
    {L"scottish", L"Scottish", true}, {L"welsh", L"Welsh", true},
    {L"japan", L"Japan", true}, {L"china", L"China", false}, {L"turkey", L"Turkey", false},
    {L"christmas", L"Christmas", true}, {L"easter", L"Easter", true}, {L"halloween", L"Halloween", true},
    {L"iphone", L"iPhone", true}, {L"ipad", L"iPad", true}, {L"ipod", L"iPod", true}, {L"imac", L"iMac", true},
    {L"macos", L"macOS", true}, {L"youtube", L"YouTube", true}, {L"github", L"GitHub", true},
    {L"linkedin", L"LinkedIn", true}, {L"paypal", L"PayPal", true}, {L"ebay", L"eBay", true},
    {L"javascript", L"JavaScript", true}, {L"typescript", L"TypeScript", true},
    {L"powerpoint", L"PowerPoint", true}, {L"playstation", L"PlayStation", true},
    {L"whatsapp", L"WhatsApp", true}, {L"tiktok", L"TikTok", true},
    {L"mcdonalds", L"McDonald's", true}, {L"mcdonald's", L"McDonald's", true},
};

// The written form for a small-letter word, with a plural or possessive
// ending kept (mondays, january's).
std::optional<std::pair<std::wstring, bool>> WrittenForm(std::wstring_view lower) {
    for (const auto& rule : kCasingRules) {
        if (lower == rule.lower) return std::pair{std::wstring(rule.written), rule.automatic};
    }
    for (const std::wstring_view ending : {std::wstring_view(L"'s"), std::wstring_view(L"s")}) {
        if (lower.size() <= ending.size() || !lower.ends_with(ending)) continue;
        const auto base = lower.substr(0, lower.size() - ending.size());
        for (const auto& rule : kCasingRules) {
            // Not a letter of its own (is is no plural of I).
            if (base == rule.lower && rule.lower.size() > 1 && !rule.written.ends_with(L"'s")) {
                return std::pair{std::wstring(rule.written) + std::wstring(ending), rule.automatic};
            }
        }
    }
    return std::nullopt;
}

// `text` in the case `raw` was typed in; "I" stays a capital.
std::wstring WithCaseOf(std::wstring_view raw, std::wstring text) {
    const bool allUpper = std::any_of(raw.begin(), raw.end(), [](wchar_t ch) { return std::iswupper(ch) != 0; }) &&
                          std::none_of(raw.begin(), raw.end(), [](wchar_t ch) { return std::iswlower(ch) != 0; });
    if (allUpper && raw.size() > 1) {
        for (auto& ch : text) ch = static_cast<wchar_t>(std::towupper(ch));
    } else if (!raw.empty() && std::iswupper(raw.front()) && !text.empty()) {
        text.front() = static_cast<wchar_t>(std::towupper(text.front()));
    }
    return text;
}

// Takes `text` out of `output`, keeping what is known about it (it is put
// back elsewhere); a new candidate when it was not there.
Candidate TakeOut(std::vector<Candidate>& output, const std::wstring& text) {
    const auto found = std::find_if(output.begin(), output.end(),
                                    [&](const Candidate& candidate) { return !candidate.isOriginal && candidate.text == text; });
    if (found == output.end()) return Candidate{text, SemanticLabel::None, false, 0.0, false, CandidatePolicyNone,
                                                CandidateSourceNone};
    Candidate candidate = std::move(*found);
    output.erase(found);
    return candidate;
}

bool IsProtectedToken(std::wstring_view value) {
    bool hasUpper = false;
    bool hasLower = false;
    bool hasSpecial = false;
    for (wchar_t ch : value) {
        hasUpper = hasUpper || std::iswupper(ch);
        hasLower = hasLower || std::iswlower(ch);
        hasSpecial = hasSpecial || std::iswdigit(ch) || ch == L'-' || ch == L'_';
    }
    return hasSpecial || (hasUpper && hasLower) || (hasUpper && !hasLower);
}

std::wstring MatchCase(std::wstring_view raw, std::wstring text) {
    if (IsAllLower(raw)) return Lower(text);
    if (IsCapitalized(raw) && !text.empty()) {
        text = Lower(text);
        text.front() = static_cast<wchar_t>(std::towupper(text.front()));
    }
    return text;
}

std::uint32_t SourceFlagsFor(const BuiltinLexiconEntry& entry, SemanticLabel label) {
    if (entry.sourceFlags != CandidateSourceEmbeddedLexicon) return entry.sourceFlags;
    if (label == SemanticLabel::Emoji) return CandidateSourceEmoji;
    if (PolicyEngine::IsTekitoOwnedExpression(entry.rawLabel) || label == SemanticLabel::Standard) {
        return CandidateSourceTekitoOwnedSlang;
    }
    return CandidateSourceEmbeddedLexicon;
}

std::wstring DictionaryEntryIdFor(const BuiltinLexiconEntry& entry, SemanticLabel label) {
    if (label == SemanticLabel::None && entry.candidate.empty()) return {};
    const std::wstring_view prefix = entry.sourceFlags == CandidateSourceUserDictionary ? L"user:"
                                     : entry.sourceFlags == CandidateSourceExternalLexicon ? L"external:"
                                     : entry.sourceFlags == CandidateSourceWikipediaMisspelling ? L"wikipedia:"
                                     : entry.sourceFlags == CandidateSourceProperNoun ? L"proper:"
                                     : entry.sourceFlags == CandidateSourceWiktionary ? L"wiktionary:"
                                     : entry.sourceFlags == CandidateSourceSocialExpression ? L"social:"
                                     : entry.sourceFlags == CandidateSourceJapanesePhonetic ? L"phonetic:"
                                     : entry.sourceFlags == CandidateSourceQwertyTypoCatalog ? L"qwerty:"
                                     : label == SemanticLabel::Emoji       ? L"emoji:"
                                     : PolicyEngine::IsTekitoOwnedExpression(entry.rawLabel) ? L"tekito-owned:"
                                                                               : L"embedded:";
    return std::wstring(prefix) + std::wstring(entry.raw);
}

void AddUnique(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
               std::wstring text, SemanticLabel label = SemanticLabel::None,
               bool original = false, double score = 0.0, bool isProtected = false,
               std::uint32_t policyFlags = CandidatePolicyNone,
               std::uint32_t sourceFlags = CandidateSourceNone,
               std::wstring dictionaryEntryId = {},
               std::uint8_t socialRange = SocialRangeUnspecified) {
    if (text.empty() || !seen.insert(text).second) return;
    output.push_back({std::move(text), label, original, score, isProtected, policyFlags,
                      sourceFlags, std::move(dictionaryEntryId), socialRange});
}

void AddOriginal(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                 std::wstring_view raw, SemanticLabel label = SemanticLabel::Original,
                 double score = 0.0, bool isProtected = false,
                 std::uint32_t policyFlags = CandidatePolicyNone,
                 std::uint32_t sourceFlags = CandidateSourceNone,
                 std::wstring dictionaryEntryId = {},
                 std::uint8_t socialRange = SocialRangeUnspecified) {
    AddUnique(output, seen, std::wstring(raw), label, true, score, isProtected, policyFlags,
              sourceFlags, std::move(dictionaryEntryId), socialRange);
}

// Marks the typed text as intended: protected, and first in the list.
void ProtectOriginal(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                     std::wstring_view raw) {
    auto original = std::find_if(output.begin(), output.end(),
                                 [](const Candidate& candidate) { return candidate.isOriginal; });
    if (original == output.end()) {
        AddOriginal(output, seen, raw);
        original = std::find_if(output.begin(), output.end(),
                                [&](const Candidate& candidate) { return candidate.isOriginal || candidate.text == raw; });
        if (original == output.end()) return;
        original->isOriginal = true;
    }
    original->isProtected = true;
    original->policyFlags |= CandidatePolicyProtect;
    std::rotate(output.begin(), original, original + 1);
}

void FinalizeCandidates(std::vector<Candidate>& candidates, std::wstring_view rawText) {
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        candidates[index].id = static_cast<std::uint32_t>(index + 1);
        candidates[index].replaceSpan = {0, static_cast<std::uint32_t>(rawText.size())};
    }
}

bool HasOriginal(const std::vector<Candidate>& candidates) {
    return std::any_of(candidates.begin(), candidates.end(),
                       [](const Candidate& candidate) { return candidate.isOriginal; });
}

std::vector<std::wstring> SearchPrefixes(std::wstring_view rawText) {
    std::vector<std::wstring> prefixes;
    std::unordered_set<std::wstring> seen;
    const auto addPrefix = [&](std::wstring_view value) {
        if (value.empty()) return;
        std::wstring prefix(value.substr(0, std::min<std::size_t>(3, value.size())));
        if (seen.insert(prefix).second) prefixes.push_back(std::move(prefix));
    };

    addPrefix(rawText);
    if (rawText.size() > 1) {
        for (std::size_t index = 0; index < rawText.size(); ++index) {
            std::wstring deleted(rawText);
            deleted.erase(index, 1);
            addPrefix(deleted);
        }

        std::wstring transposed(rawText);
        std::swap(transposed[0], transposed[1]);
        addPrefix(transposed);
    }
    if (rawText.size() >= 3) {
        for (wchar_t first = L'a'; first <= L'z'; ++first) {
            std::wstring replaced(rawText);
            replaced[0] = first;
            addPrefix(replaced);

            std::wstring inserted(1, first);
            inserted.append(rawText);
            addPrefix(inserted);
        }
    }
    return prefixes;
}

const IMisspellingProvider& DefaultMisspellingProvider() {
    static const NullMisspellingProvider provider;
    return provider;
}

const IFrequencyProvider& DefaultFrequencyProvider() {
    static const NullFrequencyProvider provider;
    return provider;
}

const IPhraseContextProvider& DefaultPhraseContextProvider() {
    static const NullPhraseContextProvider provider;
    return provider;
}

const IUserLearningProvider& DefaultUserLearningProvider() {
    static const NullUserLearningProvider provider;
    return provider;
}

const SocialLearningProvider& DefaultSocialLearningProvider() {
    static const SocialLearningStore store;
    static const SocialLearningProvider provider(store);
    return provider;
}

}  // namespace

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider)
    : CandidateGenerator(lexiconProvider, DefaultMisspellingProvider(),
                         DefaultFrequencyProvider(), DefaultPhraseContextProvider(),
                         DefaultUserLearningProvider()) {}

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider,
                                       const IMisspellingProvider& misspellingProvider)
    : CandidateGenerator(lexiconProvider, misspellingProvider, DefaultFrequencyProvider(),
                         DefaultPhraseContextProvider(), DefaultUserLearningProvider()) {}

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider,
                                       const IFrequencyProvider& frequencyProvider,
                                       const IPhraseContextProvider& phraseProvider)
    : CandidateGenerator(lexiconProvider, DefaultMisspellingProvider(), frequencyProvider,
                         phraseProvider, DefaultUserLearningProvider()) {}

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider,
                                       const IMisspellingProvider& misspellingProvider,
                                       const IFrequencyProvider& frequencyProvider,
                                       const IPhraseContextProvider& phraseProvider,
                                       const IUserLearningProvider& learningProvider)
    : lexiconProvider_(lexiconProvider),
      misspellingProvider_(misspellingProvider),
      frequencyProvider_(frequencyProvider),
      phraseProvider_(phraseProvider),
      learningProvider_(learningProvider) {}

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider,
                                       const ILexiconProvider& supplementaryProvider,
                                       const IMisspellingProvider& misspellingProvider,
                                       const IFrequencyProvider& frequencyProvider,
                                       const IPhraseContextProvider& phraseProvider,
                                       const IUserLearningProvider& learningProvider)
    : CandidateGenerator(lexiconProvider, supplementaryProvider, misspellingProvider,
                         frequencyProvider, phraseProvider, learningProvider,
                         DefaultSocialLearningProvider()) {}

CandidateGenerator::CandidateGenerator(const ILexiconProvider& lexiconProvider,
                                       const ILexiconProvider& supplementaryProvider,
                                       const IMisspellingProvider& misspellingProvider,
                                       const IFrequencyProvider& frequencyProvider,
                                       const IPhraseContextProvider& phraseProvider,
                                       const IUserLearningProvider& learningProvider,
                                       const SocialLearningProvider& socialLearningProvider,
                                       const HomophoneIndex* homophoneIndex,
                                       const PairContext* pairContext)
    : lexiconProvider_(lexiconProvider),
      supplementaryProvider_(&supplementaryProvider),
      misspellingProvider_(misspellingProvider),
      frequencyProvider_(frequencyProvider),
      phraseProvider_(phraseProvider),
      learningProvider_(learningProvider),
      socialLearningProvider_(&socialLearningProvider),
      homophoneIndex_(homophoneIndex),
      pairContext_(pairContext) {}

const TypoChannel* CandidateGenerator::ChannelFor(const IFrequencyProvider& frequencyProvider) {
    return &frequencyProvider == &DefaultFrequencyProvider() ? nullptr : TypoChannel::Default();
}

std::uint32_t CandidateGenerator::Offered(std::wstring_view lowerRaw, std::wstring_view candidate,
                                          std::uint32_t flags) const {
    constexpr std::uint32_t kAutomatic = CandidatePolicyCorrect | CandidatePolicyNormalize;
    if ((flags & kAutomatic) == 0 || !learningProvider_.Undone(lowerRaw, Lower(candidate))) return flags;
    return (flags & ~kAutomatic) | CandidatePolicySuggestOnly;
}

namespace {

// Whether `word`, starting with a capital after `context`, was capitalized
// by the user mid-sentence rather than for starting a sentence.
bool CapitalMidSentence(std::wstring_view word, std::wstring_view context) {
    if (word.empty() || !std::iswupper(word.front())) return false;
    const auto last = context.find_last_not_of(L" \t");
    return last != std::wstring_view::npos && std::wstring_view(L".!?\n").find(context[last]) == std::wstring_view::npos;
}

}  // namespace

std::optional<std::wstring> CandidateGenerator::Recheck(std::wstring_view word, std::wstring_view context,
                                                       std::wstring_view followingContext) const {
    // Written with capitals inside (API, iOS), or with one mid-sentence (a
    // name): as meant.
    if (word.size() < 2 || std::any_of(word.begin() + 1, word.end(), [](wchar_t c) { return std::iswupper(c) != 0; }) ||
        CapitalMidSentence(word, context)) {
        return std::nullopt;
    }
    std::wstring lower = Lower(word);
    for (auto& ch : lower) {
        if (ch == L'\u2019') ch = L'\'';
    }
    if (!std::all_of(lower.begin(), lower.end(),
                     [](wchar_t c) { return (c >= L'a' && c <= L'z') || c == L'\''; })) {
        return std::nullopt;
    }
    const auto previousWords = ContextWords(context);
    const auto followingWords = ContextWords(followingContext);
    const auto mark = followingContext.find_first_not_of(L' ');
    const bool sentenceEnd = followingWords.empty() && mark != std::wstring_view::npos &&
                             std::wstring_view(L".!?").find(followingContext[mark]) != std::wstring_view::npos;
    if (previousWords.empty() || (followingWords.empty() && !sentenceEnd)) return std::nullopt;

    // Fallback path for minimal/mock providers without TotalCount() frequency table.
    const bool hasProbModel = frequencyProvider_.TotalCount() > 0.0;
    if (!hasProbModel) {
        constexpr double kBetterBy = 25.0;
        constexpr double kCommonWord = 3.0;
        constexpr double kCommonerBy = 1.0;
        constexpr double kTypedFitsAt = 10.0;
        if (lower.find(L'\'') != std::wstring::npos) return std::nullopt;
        const auto fit = [&](const std::wstring& candidate) -> std::optional<double> {
            const double before = phraseProvider_.Score(candidate, previousWords.back());
            if (sentenceEnd) return before > 0.0 ? std::optional<double>(2.0 * before) : std::nullopt;
            const double after = phraseProvider_.Score(followingWords.front(), candidate);
            if (before <= 0.0 || after <= 0.0) return std::nullopt;
            return before + after;
        };
        if (phraseProvider_.Score(lower, previousWords.back()) >= kTypedFitsAt ||
            (!sentenceEnd && phraseProvider_.Score(followingWords.front(), lower) >= kTypedFitsAt)) {
            return std::nullopt;
        }
        const double typed = fit(lower).value_or(0.0);
        const double typedFrequency = frequencyProvider_.Score(lower);
        constexpr std::size_t kShortWord = 3;
        const std::size_t last = lower.size() <= kShortWord ? lower.size() : lower.size() - 1;
        std::vector<std::wstring> near;
        for (std::size_t i = 0; i < lower.size(); ++i) {
            for (wchar_t c = L'a'; c <= L'z' && i < last; ++c) {
                if (AreQwertyNeighbors(lower[i], c)) near.push_back(lower.substr(0, i) + c + lower.substr(i + 1));
            }
            if (lower.size() > 2 && i < last) near.push_back(lower.substr(0, i) + lower.substr(i + 1));
            if (i + 1 < lower.size() && lower[i] != lower[i + 1]) {
                auto swapped = lower;
                std::swap(swapped[i], swapped[i + 1]);
                near.push_back(std::move(swapped));
            }
        }
        for (std::size_t i = 0; i <= last; ++i) {
            for (wchar_t c = L'a'; c <= L'z'; ++c) near.push_back(lower.substr(0, i) + c + lower.substr(i));
        }
        std::optional<std::wstring> best;
        constexpr double kCommonBetterBy = 35.0;
        constexpr double kSentenceEndBy = 20.0;
        double bestFit = typed + (typedFrequency >= kCommonWord ? kCommonBetterBy : kBetterBy) +
                         (sentenceEnd ? kSentenceEndBy : 0.0);
        for (const auto& candidate : near) {
            const double frequency = frequencyProvider_.Score(candidate);
            if (candidate == lower || frequency < kCommonWord || frequency < typedFrequency + kCommonerBy) continue;
            if (sentenceEnd && candidate.size() < lower.size()) continue;
            const auto score = fit(candidate);
            if (score && *score > bestFit) {
                bestFit = *score;
                best = candidate;
            }
        }
        if (!best) return std::nullopt;
        if (std::iswupper(word.front())) best->front() = static_cast<wchar_t>(std::towupper(best->front()));
        return best;
    }

    // Joint Kneser-Ney log10-likelihood (decibans: 10 * log10 P) of `cand`
    // given both preceding (up to 2 words) and following (up to 2 words)
    // context, plus semantic word-pair PMI from english-pairs.
    const auto jointScore = [&](const std::wstring& cand) -> double {
        double score = 10.0 * phraseModel_.LogProbability(cand, previousWords);
        if (!sentenceEnd) {
            std::vector<std::wstring> ctx;
            ctx.reserve(2);
            ctx.push_back(previousWords.back());
            ctx.push_back(cand);
            score += 10.0 * phraseModel_.LogProbability(followingWords.front(), ctx);
            if (followingWords.size() > 1) {
                std::vector<std::wstring> ctx2{cand, followingWords[0]};
                score += 10.0 * phraseModel_.LogProbability(followingWords[1], ctx2);
            }
        }
        if (pairContext_ && pairContext_->IsLoaded()) {
            score += 1.5 * pairContext_->ContextTie(cand, previousWords, followingWords);
        }
        return score;
    };

    const double typedScore = jointScore(lower);
    const double typedBefore = phraseProvider_.Score(lower, previousWords.back());
    const double typedAfter = sentenceEnd ? typedBefore : phraseProvider_.Score(followingWords.front(), lower);

    struct RecheckCandidate {
        std::wstring text;
        double requiredMargin;
        bool isHomophoneOrApostrophe{false};
    };
    std::vector<RecheckCandidate> candidates;
    std::unordered_set<std::wstring> seen;
    seen.insert(lower);

    constexpr double kMinCandFreq = 2.6;
    const auto addCand = [&](std::wstring cand, double margin, bool homOrApo = false) {
        if (cand.size() < 2 || !seen.insert(cand).second) return;
        if (frequencyProvider_.Score(cand) < kMinCandFreq) return;
        if (sentenceEnd && cand.size() < lower.size()) return;
        candidates.push_back({std::move(cand), margin, homOrApo});
    };

    // 1. Data-driven homophones (ARPAbet exact + schwa-reduced): their/there/they're,
    //    its/it's, your/you're, weather/whether, brake/break, hear/here, no/know,
    //    peace/piece, plain/plane, right/write, role/roll, threw/through, weak/week,
    //    wood/would, to/too/two, affect/effect, accept/except.
    const double homophoneMargin = sentenceEnd ? 22.0 : 10.5;
    if (homophoneIndex_) {
        for (auto& hom : homophoneIndex_->Homophones(lower)) {
            addCand(std::move(hom), homophoneMargin, true);
        }
    }

    // 2. Apostrophe-toggle variants (cant <-> can't, wont <-> won't, its <-> it's,
    //    were <-> we're, well <-> we'll, etc.).
    const double apostropheMargin = sentenceEnd ? 22.0 : 10.5;
    if (lower.find(L'\'') != std::wstring::npos) {
        std::wstring stripped;
        stripped.reserve(lower.size());
        for (wchar_t ch : lower) {
            if (ch != L'\'') stripped.push_back(ch);
        }
        if (IsWord(stripped)) addCand(std::move(stripped), apostropheMargin, true);
    } else {
        constexpr std::wstring_view kEndings[] = {L"n't", L"'re", L"'ve", L"'ll", L"'d", L"'s", L"'m"};
        for (std::size_t at = 1; at < lower.size(); ++at) {
            std::wstring withApo = lower.substr(0, at) + L"'" + lower.substr(at);
            const bool shaped = std::any_of(std::begin(kEndings), std::end(kEndings), [&](auto ending) {
                return withApo.ends_with(ending) && withApo.size() - ending.size() + ending.find(L'\'') == at;
            });
            if (shaped && IsWord(withApo)) addCand(std::move(withApo), apostropheMargin, true);
        }
    }

    // 3. Edit-distance-1 neighbors via single fast SymSpell Candidate query
    //    (instead of hundreds of individual lexicon lookups).
    if (lower.find(L'\'') == std::wstring::npos) {
        const bool bothTypedSidesFit = typedBefore >= 12.0 && typedAfter >= 12.0;
        const auto d1MarginFor = [&](const std::wstring& cand, const TypoEvidence& ev) {
            double margin = sentenceEnd ? 34.0 : (bothTypedSidesFit ? 28.0 : 16.0);
            if (ev.transposition) {
                margin -= 5.0;  // adjacent swap (form/from, quiet/quite, sign/sing, trial/trail)
            } else if (cand.size() == lower.size() && !ev.qwertyNeighbor) {
                // Non-QWERTY substitution (ship/skip, logs/legs): require a broken side
                // or overwhelming context dominance.
                margin += (typedBefore > 0.0 && typedAfter > 0.0) ? 20.0 : 10.0;
            }
            // Avoid stripping/adding plural 's', past 'd', or comparative 'r' (late/later)
            // unless heavily broken.
            if (cand.size() + 1 == lower.size() &&
                (lower.back() == L's' || lower.back() == L'd' || lower.back() == L'r') &&
                lower.starts_with(cand)) {
                margin += 12.0;
            } else if (lower.size() + 1 == cand.size() &&
                       (cand.back() == L's' || cand.back() == L'd' || cand.back() == L'r') &&
                       cand.starts_with(lower)) {
                margin += 12.0;
            }
            // Guard against rewriting short 2-letter function words into other 2-letter words.
            if (lower.size() == 2 && cand.size() == 2) margin += 14.0;
            return margin;
        };
        lexiconProvider_.Find({LexiconQuery::Kind::Candidate, lower, 128, false, 1}, [&](const LexiconEntry& entry) {
            if (!entry.spellcheckWord || entry.caseSensitive) return;
            const auto cand = Lower(entry.raw);
            if (cand.size() < 2 || cand == lower || cand.find(L'\'') != std::wstring::npos) return;
            const auto ev = typoModel_.Compare(lower, cand);
            if (ev.distance != 1) return;
            addCand(cand, d1MarginFor(cand, ev), false);
        });
    }

    std::optional<std::wstring> best;
    double bestExcess = 0.0;
    for (const auto& cand : candidates) {
        const double candBefore = phraseProvider_.Score(cand.text, previousWords.back());
        const double candAfter = sentenceEnd ? candBefore : phraseProvider_.Score(followingWords.front(), cand.text);
        if (candBefore <= 0.0 && candAfter <= 0.0) continue;
        if (!sentenceEnd && (candBefore <= 0.0 || candAfter <= 0.0)) {
            const bool typedZeroOnMatchedSide = (candBefore > 0.0 && typedBefore <= 0.0) ||
                                                (candAfter > 0.0 && typedAfter <= 0.0);
            const double pmiTie = pairContext_ ? pairContext_->ContextTie(cand.text, previousWords, followingWords) : 0.0;
            if (!cand.isHomophoneOrApostrophe && !typedZeroOnMatchedSide &&
                pmiTie < 2.0 && std::max(candBefore, candAfter) < 25.0) {
                continue;
            }
            if (cand.isHomophoneOrApostrophe && !typedZeroOnMatchedSide && std::max(candBefore, candAfter) < 15.0) {
                continue;
            }
        }
        const double gain = jointScore(cand.text) - typedScore;
        const double excess = gain - cand.requiredMargin;
        if (excess > bestExcess) {
            bestExcess = excess;
            best = cand.text;
        }
    }
    if (!best) return std::nullopt;
    if (std::iswupper(word.front())) best->front() = static_cast<wchar_t>(std::towupper(best->front()));
    return best;
}

std::optional<std::wstring> CandidateGenerator::Revise(std::wstring_view typed, std::wstring_view applied,
                                                      std::wstring_view context,
                                                      std::wstring_view followingContext) const {
    // Another word must fit both sides this much better than the fix (the
    // phrase pack's scores, as in Recheck) and be this common.
    constexpr double kBetterBy = 10.0;
    constexpr double kCommonWord = 3.0;
    if (typed.size() < 2 || std::any_of(typed.begin() + 1, typed.end(), [](wchar_t c) { return std::iswupper(c) != 0; }) ||
        CapitalMidSentence(typed, context)) {
        return std::nullopt;
    }
    const auto lower = Lower(typed);
    const auto fixed = Lower(applied);
    const auto letters = [](std::wstring_view word) {
        return !word.empty() && std::all_of(word.begin(), word.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    };
    if (!letters(lower) || !letters(fixed)) return std::nullopt;
    const auto previousWords = ContextWords(context);
    const auto followingWords = ContextWords(followingContext);
    if (previousWords.empty() || followingWords.empty()) return std::nullopt;
    const auto fit = [&](const std::wstring& candidate) {
        return phraseProvider_.Score(candidate, previousWords.back()) +
               phraseProvider_.Score(followingWords.front(), candidate);
    };
    const auto both = [&](const std::wstring& candidate) {
        return phraseProvider_.Score(candidate, previousWords.back()) > 0.0 &&
               phraseProvider_.Score(followingWords.front(), candidate) > 0.0;
    };
    // The words one slip from what was typed, as Space found them.
    std::vector<std::wstring> near;
    for (std::size_t i = 0; i < lower.size(); ++i) {
        for (wchar_t c = L'a'; c <= L'z'; ++c) {
            if (AreQwertyNeighbors(lower[i], c)) near.push_back(lower.substr(0, i) + c + lower.substr(i + 1));
        }
        if (lower.size() > 2) near.push_back(lower.substr(0, i) + lower.substr(i + 1));
        if (i + 1 < lower.size() && lower[i] != lower[i + 1]) {
            auto swapped = lower;
            std::swap(swapped[i], swapped[i + 1]);
            near.push_back(std::move(swapped));
        }
    }
    for (std::size_t i = 0; i <= lower.size(); ++i) {
        for (wchar_t c = L'a'; c <= L'z'; ++c) near.push_back(lower.substr(0, i) + c + lower.substr(i));
    }
    std::optional<std::wstring> best;
    double bestFit = fit(fixed) + kBetterBy;
    for (const auto& candidate : near) {
        if (candidate == fixed || candidate == lower || frequencyProvider_.Score(candidate) < kCommonWord ||
            !both(candidate)) {
            continue;
        }
        const double score = fit(candidate);
        if (score > bestFit) {
            bestFit = score;
            best = candidate;
        }
    }
    if (!best) return std::nullopt;
    if (std::iswupper(applied.front())) best->front() = static_cast<wchar_t>(std::towupper(best->front()));
    return best;
}

std::vector<Candidate> CandidateGenerator::Generate(std::wstring_view rawText,
                                                    std::wstring_view context,
                                                    std::wstring_view followingContext,
                                                    const ConversionOptions& options) const {
    std::vector<Candidate> output;
    std::unordered_set<std::wstring> seen;
    const auto lower = Lower(rawText);
    const auto previousWords = ContextWords(context);
    const auto followingWords = ContextWords(followingContext);
    const auto contextScore = [&](std::wstring_view word) {
        return phraseModel_.ContextGain(word, previousWords, followingWords);
    };
    const auto rawContextScore = options.contextSuggestionsEnabled
                                     ? contextScore(lower)
                                     : 0.0;

    if (rawText.empty()) return output;

    if (IsProtectedToken(rawText) && !HasTwoInitialCapitals(rawText)) {
        AddOriginal(output, seen, rawText, SemanticLabel::ProperNoun, 100.0, true,
                    CandidatePolicyProtect | CandidatePolicySuggestOnly,
                    CandidateSourceProtectedPattern);
    }

    bool exact = false;
    bool exactHasWeakFrequency = false;
    // The user keeps this word as typed (user dictionary): nothing replaces it.
    bool keptAsTyped = false;
    lexiconProvider_.Find({LexiconQuery::Kind::Exact, rawText}, [&](const auto& entry) {
        exact = true;
        keptAsTyped = keptAsTyped || (policyEngine_.RawFlags(entry) & CandidatePolicyProtect) != 0;
        const auto frequency = frequencyProvider_.Score(entry.raw);
        exactHasWeakFrequency = exactHasWeakFrequency || (frequency > 0.0 && frequency <= 1.0);
        if (entry.originalFirst) {
            const bool isProtected = PolicyEngine::IsTekitoOwnedExpression(entry.rawLabel);
            AddOriginal(output, seen, rawText, entry.rawLabel, 100.0, isProtected,
                        policyEngine_.RawFlags(entry), SourceFlagsFor(entry, entry.rawLabel),
                        DictionaryEntryIdFor(entry, entry.rawLabel));
        }
        const auto candidateFlags = Offered(lower, entry.candidate, policyEngine_.CandidateFlags(entry));
        const bool sameAsRaw = entry.candidate == rawText;
        const bool userProtect = (candidateFlags & CandidatePolicyProtect) != 0;
        if (sameAsRaw && userProtect) keptAsTyped = true;
        AddUnique(output, seen, std::wstring(entry.candidate), entry.candidateLabel, sameAsRaw, 95.0,
                  sameAsRaw && userProtect, candidateFlags,
                  SourceFlagsFor(entry, entry.candidateLabel),
                  DictionaryEntryIdFor(entry, entry.candidateLabel));
        if (!entry.originalFirst) {
            AddOriginal(output, seen, rawText, entry.rawLabel, 90.0, false,
                        policyEngine_.RawFlags(entry), SourceFlagsFor(entry, entry.rawLabel),
                        DictionaryEntryIdFor(entry, entry.rawLabel));
        }
    });
    if (!exactHasWeakFrequency) {
        const auto rawFrequency = frequencyProvider_.Score(rawText);
        exactHasWeakFrequency = rawFrequency > 0.0 && rawFrequency <= 1.0;
    }
    if (exactHasWeakFrequency && !keptAsTyped) {
        // A rare exact lexicon entry may be an obsolete/false-positive spelling.
        // Re-run the general typo search; no word-specific exception is used.
        // What the user's own dictionary gives stays: it is not rare to them.
        std::erase_if(output, [](const Candidate& candidate) {
            return (candidate.sourceFlags & CandidateSourceUserDictionary) == 0;
        });
        seen.clear();
        for (const auto& candidate : output) seen.insert(candidate.text);
    }

    // Words that start with what was typed: the most common and contextually
    // fitting of the first ones the lexicon gives, nine at most.
    const auto addCompletions = [&]() {
        constexpr std::size_t kCompletionPool = 512;
        const std::size_t kContextRerankPool = (!exact && lower.size() >= 3) ? 40u : 24u;
        constexpr std::size_t kPairRerankPool = 8;
        constexpr std::size_t kCompletions = 9;
        struct Completion {
            std::wstring raw;
            std::wstring lowerRaw;
            std::uint32_t sourceFlags;
            std::wstring dictionaryEntryId;
            double rankScore;
            double contextBoost{0.0};
        };
        std::vector<Completion> found;
        found.reserve(64);
        lexiconProvider_.Find({LexiconQuery::Kind::Prefix, rawText, kCompletionPool}, [&](const auto& entry) {
            if (!entry.spellcheckWord || entry.raw.size() <= lower.size()) return;
            const std::wstring_view comparableInput = entry.caseSensitive ? rawText : std::wstring_view(lower);
            bool allLowerAscii = !entry.caseSensitive;
            if (allLowerAscii) {
                for (const wchar_t ch : entry.raw) {
                    if (ch >= L'A' && ch <= L'Z') {
                        allLowerAscii = false;
                        break;
                    }
                }
            }
            if (entry.caseSensitive || allLowerAscii) {
                if (!entry.raw.starts_with(comparableInput)) return;
                const double freq = frequencyProvider_.Score(entry.raw);
                found.push_back({std::wstring(entry.raw),
                                 {},
                                 SourceFlagsFor(entry, SemanticLabel::Original) | CandidateSourceCompletion,
                                 DictionaryEntryIdFor(entry, SemanticLabel::Original),
                                 freq,
                                 0.0});
            } else {
                auto comparableRaw = Lower(entry.raw);
                if (!comparableRaw.starts_with(comparableInput)) return;
                const double freq = frequencyProvider_.Score(entry.raw);
                found.push_back({std::wstring(entry.raw),
                                 std::move(comparableRaw),
                                 SourceFlagsFor(entry, SemanticLabel::Original) | CandidateSourceCompletion,
                                 DictionaryEntryIdFor(entry, SemanticLabel::Original),
                                 freq,
                                 0.0});
            }
        });
        const std::size_t rerankCount = std::min(found.size(), kContextRerankPool);
        if (rerankCount < found.size()) {
            std::partial_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(rerankCount), found.end(),
                              [](const Completion& left, const Completion& right) {
                                  return left.rankScore > right.rankScore;
                              });
            found.resize(rerankCount);
        }
        const bool hasContext = options.contextSuggestionsEnabled && !previousWords.empty();
        for (auto& c : found) {
            const std::wstring_view key = c.lowerRaw.empty() ? std::wstring_view(c.raw) : std::wstring_view(c.lowerRaw);
            const double ctx = hasContext ? contextScore(key) : 0.0;
            const double learn = learningProvider_.Score(lower, key);
            c.contextBoost = std::max(0.0, 0.35 * ctx);
            c.rankScore += 0.35 * ctx + learn;
        }
        std::stable_sort(found.begin(), found.end(), [](const Completion& left, const Completion& right) {
            return left.rankScore > right.rankScore;
        });
        if (hasContext && pairContext_ && pairContext_->IsLoaded()) {
            const std::size_t pairCount = std::min(found.size(), kPairRerankPool);
            for (std::size_t i = 0; i < pairCount; ++i) {
                const std::wstring_view key = found[i].lowerRaw.empty()
                                                  ? std::wstring_view(found[i].raw)
                                                  : std::wstring_view(found[i].lowerRaw);
                const double tie = pairContext_->ContextTie(key, previousWords, followingWords);
                found[i].contextBoost += 0.60 * tie;
                found[i].rankScore += 0.60 * tie;
            }
            std::stable_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(pairCount),
                             [](const Completion& left, const Completion& right) {
                                 return left.rankScore > right.rankScore;
                             });
        }
        // Place top completions on Page 1 for incomplete prefixes (!exact, len >= 3)
        // when supported by context OR high standalone frequency (tomorrow, schedule,
        // important, because, project, document, application), and surface 1 strong
        // completion for valid 3+ letter prefixes (plea -> please, meet -> meeting),
        // always SuggestOnly and placed after any high-confidence 1-edit transposition
        // typo (e.g. fiel -> field, fiel, file before fields).
        const bool promoteIncomplete = !exact && lower.size() >= 3 && !IsProtectedToken(rawText);
        const bool promoteExact = exact && lower.size() >= 3 && !IsProtectedToken(rawText);
        const bool promotePrefix = promoteIncomplete || promoteExact;
        std::size_t insertPos = output.size();
        if (promotePrefix && !output.empty()) {
            insertPos = std::min<std::size_t>(1, output.size());
            if (insertPos < output.size() && output[insertPos].isOriginal) ++insertPos;
            // Keep immediate 1-edit transposition fixes (e.g. fiel -> file) ahead of
            // longer completions (fields, fielders), regardless of whether the fix
            // came from edit-distance or a misspelling/QWERTY source.
            const auto isAdjTransposition = [](std::wstring_view a, std::wstring_view b) {
                if (a.size() != b.size() || a.size() < 2) return false;
                std::size_t i = 0;
                while (i < a.size() && std::towlower(a[i]) == std::towlower(b[i])) ++i;
                return i + 1 < a.size() &&
                       std::towlower(a[i]) == std::towlower(b[i + 1]) &&
                       std::towlower(a[i + 1]) == std::towlower(b[i]) &&
                       std::equal(a.begin() + static_cast<std::ptrdiff_t>(i + 2), a.end(),
                                  b.begin() + static_cast<std::ptrdiff_t>(i + 2),
                                  [](wchar_t x, wchar_t y) { return std::towlower(x) == std::towlower(y); });
            };
            if (promoteIncomplete) {
                while (insertPos < output.size() && insertPos < 3 &&
                       ((output[insertPos].sourceFlags & CandidateSourceTransposition) != 0 ||
                        isAdjTransposition(lower, output[insertPos].text))) {
                    ++insertPos;
                }
            }
        }
        const std::size_t maxPromote = promoteIncomplete ? 2u : 1u;
        std::size_t added = 0;
        std::size_t promoted = 0;
        for (auto& completion : found) {
            if (added >= kCompletions) break;
            const auto sizeBefore = output.size();
            const bool strongContext = hasContext && completion.contextBoost > 1.0;
            const bool strongStandalone = promoteIncomplete ? completion.rankScore >= 3.2 : completion.rankScore >= 3.8;
            const bool promote = promotePrefix && promoted < maxPromote && (strongContext || strongStandalone);
            AddUnique(output, seen, MatchCase(rawText, std::move(completion.raw)), SemanticLabel::None, false, 80.0,
                      false, CandidatePolicySuggestOnly, completion.sourceFlags,
                      std::move(completion.dictionaryEntryId));
            if (output.size() == sizeBefore) continue;
            if (promote && insertPos < output.size() - 1) {
                Candidate moved = std::move(output.back());
                output.pop_back();
                output.insert(output.begin() + static_cast<std::ptrdiff_t>(insertPos), std::move(moved));
                ++insertPos;
                ++promoted;
            }
            ++added;
            if (!HasOriginal(output)) AddOriginal(output, seen, rawText);
        }
    };

    if (options.completionEnabled && lower.size() <= 2 && !exact) addCompletions();

    std::vector<CorrectionCandidate> ranked;
    if (options.correctionEnabled && options.commonMisspellingsEnabled &&
        !IsProtectedToken(rawText)) {
        misspellingProvider_.Find(lower, [&](const auto& misspelling) {
            const auto correction = Lower(misspelling.correction);
            if (correction.empty() || correction == lower) return;

            const auto evidence = typoModel_.Compare(lower, correction);
            LexiconEntry entry{misspelling.correction, {}, SemanticLabel::Original,
                               SemanticLabel::None, true, true};
            entry.sourceFlags = CandidateSourceWikipediaMisspelling;
            const double rawFreq = frequencyProvider_.Score(lower);
            const double corrFreq = frequencyProvider_.Score(misspelling.correction);
            // If the typed form is only a rare/surname lexicon entry (<= 2.2)
            // and is explicitly listed in common misspellings for a much more
            // frequent standard word (e.g. grammer -> grammar), allow auto-fix.
            const bool rareExactMisspelling =
                exact && !exactHasWeakFrequency && !keptAsTyped &&
                rawFreq > 0.0 && rawFreq <= 2.2 && corrFreq >= rawFreq + 0.6;
            ranked.push_back({evidence.distance,
                              evidence.repeatedKey,
                              evidence.transposition,
                              evidence.missingCharacter,
                              evidence.extraCharacter,
                              evidence.qwertyNeighbor,
                              entry,
                              std::wstring(misspelling.correction),
                              // The words just before, as for every other
                              // correction (the whole sentence matches no key).
                              {corrFreq,
                               options.contextSuggestionsEnabled
                                   ? contextScore(misspelling.correction)
                                   : 0.0,
                               learningProvider_.Score(lower, Lower(misspelling.correction)),
                               options.contextSuggestionsEnabled
                                   ? contextScore(misspelling.correction) - rawContextScore
                                   : 0.0},
                              true, rareExactMisspelling, exact && !exactHasWeakFrequency && !rareExactMisspelling,
                              typoModel_.ErrorCost(lower, correction)});
        });
    }

    // A word of four letters or fewer is a slip of a word one edit away:
    // two edits from it reach a large share of the lexicon, which only
    // crowds out the word meant.
    constexpr std::size_t kShortWord = 4;
    const std::size_t maxDistance = lower.size() <= kShortWord ? 1u : 2u;
    std::unordered_set<std::wstring> inspected;
    const auto addRankedEntry = [&](const LexiconEntry& entry, bool weakExactRecovery = false) {
        if (!options.correctionEnabled || !entry.spellcheckWord || entry.caseSensitive) return;
        if (!inspected.insert(std::wstring(entry.raw)).second) return;
        const auto comparableRaw = Lower(entry.raw);
        const auto evidence = typoModel_.Compare(lower, comparableRaw);
        const auto distance = evidence.distance;
        if (distance > 0 && distance <= maxDistance) {
            const auto candidateContextScore = options.contextSuggestionsEnabled
                                                    ? contextScore(entry.raw)
                                                    : 0.0;
            ranked.push_back({distance, evidence.repeatedKey,
                              evidence.transposition, evidence.missingCharacter,
                              evidence.extraCharacter, evidence.qwertyNeighbor, entry,
                              std::wstring(entry.raw),
                              {frequencyProvider_.Score(entry.raw),
                               candidateContextScore,
                               learningProvider_.Score(lower, Lower(entry.raw)),
                               candidateContextScore - rawContextScore},
                              false, weakExactRecovery, exact && !exactHasWeakFrequency,
                              typoModel_.ErrorCost(lower, comparableRaw)});
        }
    };
    const auto candidateSearchLimit = lower.size() <= 2 ? 4096u : 512u;
    if (exactHasWeakFrequency) {
        lexiconProvider_.Find({LexiconQuery::Kind::Candidate, lower, candidateSearchLimit, false, maxDistance},
                              [&](const auto& entry) { addRankedEntry(entry, true); });
    } else {
        lexiconProvider_.Find({LexiconQuery::Kind::Candidate, lower, candidateSearchLimit, false, maxDistance},
                              addRankedEntry);
    }
    for (const auto& prefix : SearchPrefixes(lower)) {
        // Bounded index ranges keep the time per key predictable. Widen this
        // only after measuring missed candidates on the real packs. A
        // provider with a fuzzy index found these in the Candidate query
        // (nearSlip): only the others are searched again.
        lexiconProvider_.Find({LexiconQuery::Kind::Prefix, prefix, 512, lower.size() > 2 || maxDistance < 2},
                              addRankedEntry);
    }
    ranker_.RankCorrections(ranked, lower.size());

    // A word typed right stays first: a word a letter away that fits the
    // context better is only offered. Deciding it from the words before
    // alone rewrote about one word in sixty of real text ("buy them," to
    // "buy the"), far more often than it caught a slip.
    // Exception: when ranked.front() explicitly cleared validWordConflict
    // (weak-frequency exact word like calender, or rare surname/exact word
    // listed in common misspellings like grammer -> grammar).
    if (exact && !ranked.empty() && ranked.front().validWordConflict) {
        AddOriginal(output, seen, rawText);
    }

    // For a valid word typed in context, surface its best context-fitting
    // homophones (their/there, its/it's, your/you're, weather/whether,
    // brake/break, hear/here, peace/piece, right/write) as SuggestOnly right
    // after the original so the user can pick them with one tap even before
    // typing the next word.
    if (exact && !exactHasWeakFrequency && homophoneIndex_ && lower.size() >= 2 &&
        !previousWords.empty() && !IsProtectedToken(rawText)) {
        auto homs = homophoneIndex_->Homophones(lower);
        if (!homs.empty()) {
            AddOriginal(output, seen, rawText);
            std::vector<std::pair<double, std::wstring>> scoredHoms;
            for (auto& h : homs) {
                double s = frequencyProvider_.Score(h);
                if (options.contextSuggestionsEnabled) {
                    s += 0.35 * contextScore(h);
                }
                scoredHoms.emplace_back(s, std::move(h));
            }
            std::stable_sort(scoredHoms.begin(), scoredHoms.end(),
                             [](const auto& a, const auto& b) { return a.first > b.first; });
            std::size_t addedHoms = 0;
            for (auto& [_, h] : scoredHoms) {
                if (addedHoms >= 2) break;
                const auto beforeSize = output.size();
                AddUnique(output, seen, MatchCase(rawText, std::move(h)), SemanticLabel::None, false,
                          92.0, false, CandidatePolicySuggestOnly | CandidatePolicyContext,
                          CandidateSourceNone);
                if (output.size() != beforeSize) ++addedHoms;
            }
        }
    }

    // A word the lexicon lacks but news text writes (backend, onboarding,
    // OAuth) stays as typed when the closest word is not far more common:
    // a slip (teh, occured, thier) is rare next to the word it misses.
    constexpr double kSeenInText = 1.5;
    constexpr double kSlipGap = 1.5;
    if (!exact && !ranked.empty()) {
        const double typedScore = frequencyProvider_.Score(lower);
        // Or, by the slip model, the word as typed is far likelier than the
        // closest word with the slips that make it (signup, not sign with
        // two keys added): kKeptMargin (log10) for how seldom a word typed
        // is a slip at all. 5 to 11 measured the same on the English dev
        // sets; without it, about 180 more slips were kept as typed.
        constexpr double kKeptMargin = 8.0;
        const auto& closest = ranked.front();
        const bool likelierAsTyped = typoModel_.HasChannel() &&
                                     typedScore > closest.signals.frequency - closest.errorCost + kKeptMargin &&
                                     !WrittenApartMoreOften(lower, typedScore);
        const bool seenNonWiki = !closest.sourceBackedCorrection &&
                                 typedScore >= 1.0 &&
                                 (closest.signals.frequency - typedScore < 2.0);
        if ((typedScore >= kSeenInText && (closest.signals.frequency - typedScore < kSlipGap || likelierAsTyped)) ||
            seenNonWiki) {
            keptAsTyped = true;
            AddOriginal(output, seen, rawText);
        }
        // Principled protection for unlisted acronyms, derived words, and
        // compounds (never overriding explicit misspelling catalogs, user
        // entries, or mock dictionary-only engines without frequency data).
        if (!keptAsTyped && !closest.sourceBackedCorrection &&
            (closest.entry.sourceFlags & CandidateSourceUserDictionary) == 0 &&
            frequencyProvider_.TotalCount() > 0.0 &&
            std::all_of(lower.begin(), lower.end(), [](wchar_t ch) { return ch >= L'a' && ch <= L'z'; })) {
            const auto hasVowel = std::any_of(lower.begin(), lower.end(), [](wchar_t ch) {
                return std::wstring_view(L"aeiouy").find(ch) != std::wstring_view::npos;
            });
            bool protectUnlisted = false;
            // 1. All-consonant tokens of 3+ letters are almost always acronyms (tsf, sdk, cli, fzf)
            //    unless the closest correction is an ultra-common missing-vowel word (thnk -> think).
            if (lower.size() >= 3 && !hasVowel &&
                (lower.size() == 3 || closest.signals.frequency < 4.5)) {
                protectUnlisted = true;
            }
            // 2. Productive English prefix or suffix derivation (tokenizer, formatter, reranker, linter).
            if (!protectUnlisted && lower.size() >= 5) {
                constexpr std::wstring_view kPrefixes[] = {L"re", L"un", L"pre", L"sub", L"auto", L"micro", L"mono", L"multi", L"non", L"de"};
                for (const auto p : kPrefixes) {
                    if (lower.size() >= p.size() + 4 && lower.starts_with(p) && IsWord(lower.substr(p.size()))) {
                        protectUnlisted = true;
                        break;
                    }
                }
            }
            if (!protectUnlisted && lower.size() >= 5) {
                const auto checkStem = [&](std::wstring_view suffix, bool allowDoubledConsonant, bool allowDropE) {
                    if (lower.size() <= suffix.size() + 2 || !lower.ends_with(suffix)) return false;
                    const auto stem = lower.substr(0, lower.size() - suffix.size());
                    if (IsWord(stem)) return true;
                    if (allowDropE && IsWord(std::wstring(stem) + L"e")) return true;
                    if (allowDoubledConsonant && stem.size() >= 4 && stem[stem.size() - 1] == stem[stem.size() - 2] &&
                        IsWord(stem.substr(0, stem.size() - 1))) {
                        return true;
                    }
                    return false;
                };
                if (checkStem(L"er", true, true) || checkStem(L"ers", true, true) ||
                    checkStem(L"izer", false, false) || checkStem(L"izers", false, false)) {
                    protectUnlisted = true;
                }
            }
            // 3. Compound of two 3+ letter words that is NOT a frequent split phrase (dotfiles, changelog, safetensors),
            //    unless the token is a 1-edit typo of a very common word (performace -> performance, not perform+ace).
            if (!protectUnlisted && lower.size() >= 7 &&
                !(closest.distance == 1 && closest.signals.frequency >= 4.0)) {
                for (std::size_t at = 3; at + 3 <= lower.size(); ++at) {
                    const auto left = lower.substr(0, at);
                    const auto right = lower.substr(at);
                    if (IsWord(left) && IsWord(right) &&
                        frequencyProvider_.Score(left) >= 3.0 && frequencyProvider_.Score(right) >= 3.0 &&
                        phraseProvider_.Score(right, left) < 12.0) {
                        protectUnlisted = true;
                        break;
                    }
                }
            }
            // 4. Do not auto-replace an unknown word with an obscure target (defiles, franker, bumpy, fsf)
            //    or change the first letter unless the target is common.
            if (!protectUnlisted && !closest.rawText.empty() && closest.signals.frequency > 0.0) {
                const auto targetLower = Lower(closest.rawText);
                const bool firstLetterChanged = !targetLower.empty() && targetLower.front() != lower.front();
                const bool lowFreqTarget = closest.signals.frequency < 2.45;
                const bool riskyFirstLetter = firstLetterChanged && closest.signals.frequency < 3.5;
                if (lowFreqTarget || riskyFirstLetter) {
                    protectUnlisted = true;
                }
            }
            if (protectUnlisted) {
                keptAsTyped = true;
                AddOriginal(output, seen, rawText);
            }
        }
    }
    // A word news text writes with a hyphen, typed without it (usbc:
    // usb-c): either is right, so it stays as typed, not a slip of another
    // word (hsbc), and the hyphen is offered right after it.
    constexpr double kHyphenedWord = 2.5;
    if (!exact && !keptAsTyped && lower.find(L'-') == std::wstring::npos) {
        for (std::size_t at = 1; at < lower.size(); ++at) {
            const std::wstring hyphened = lower.substr(0, at) + L"-" + lower.substr(at);
            if (frequencyProvider_.Score(hyphened) < kHyphenedWord) continue;
            keptAsTyped = true;
            AddOriginal(output, seen, rawText);
            AddUnique(output, seen, MatchCase(rawText, hyphened), SemanticLabel::None, false, 85.0, false,
                      CandidatePolicySuggestOnly, CandidateSourceNone);
            break;
        }
    }
    // A word's possessive (pitcher's) and British spellings of a word
    // (organise, caramelising, familiarisation) are words too.
    if ((!exact || exactHasWeakFrequency) && !keptAsTyped && !ranked.empty() && lower.size() > 4) {
        bool word = false;
        if (lower.ends_with(L"'s") || lower.ends_with(L"’s")) {
            word = IsWord(lower.substr(0, lower.size() - 2));
        }
        constexpr std::pair<std::wstring_view, std::wstring_view> kBritish[] = {
            {L"isation", L"ization"}, {L"ising", L"izing"}, {L"ised", L"ized"}, {L"iser", L"izer"},
            {L"ises", L"izes"},       {L"ise", L"ize"},     {L"yse", L"yze"},   {L"ysing", L"yzing"},
            {L"ysed", L"yzed"}};
        for (const auto& [british, american] : kBritish) {
            if (word) break;
            // In the word or before its possessive or plural ending.
            const auto at = lower.rfind(british);
            if (at == std::wstring::npos || at == 0) continue;
            std::wstring variant = lower;
            variant.replace(at, british.size(), american);
            word = IsWord(variant);
        }
        if (word) {
            keptAsTyped = true;
            AddOriginal(output, seen, rawText);
        }
    }

    bool addedFirstCorrection = false;
    std::size_t addedCorrectionCount = 0;
    for (const auto& correction : ranked) {
        const bool hasTypoShape = correction.repeatedKey || correction.transposition ||
                                  correction.missingCharacter || correction.extraCharacter;
        const bool sameLength = correction.rawText.size() == rawText.size();
        if (!correction.sourceBackedCorrection && correction.distance > 1 &&
            !hasTypoShape && sameLength) {
            continue;
        }

        auto entry = correction.entry;
        if (!correction.rawText.empty()) entry.raw = correction.rawText;
        auto sourceFlags = SourceFlagsFor(entry, SemanticLabel::Original);
        if (!correction.sourceBackedCorrection) {
            sourceFlags |= CandidateSourceGeneratedEditDistance |
                           (correction.distance == 1 ? CandidateSourceSingleEdit
                                                     : CandidateSourceNone) |
                           (correction.repeatedKey ? CandidateSourceRepeatedKey : CandidateSourceNone) |
                           (correction.transposition ? CandidateSourceTransposition : CandidateSourceNone) |
                           (correction.missingCharacter ? CandidateSourceMissingCharacter : CandidateSourceNone) |
                           (correction.extraCharacter ? CandidateSourceExtraCharacter : CandidateSourceNone) |
                           (correction.qwertyNeighbor ? CandidateSourceQwertyNeighbor : CandidateSourceNone);
        }
        const auto policy = correction.validWordConflict || keptAsTyped
                                ? CandidatePolicySuggestOnly | CandidatePolicyContext
                                : Offered(lower, entry.raw, CandidatePolicyCorrect);
        const auto sizeBefore = output.size();
        // A word from the user's dictionary keeps the capitals it was added
        // with (a name stays a name).
        const bool userCapitals = (entry.sourceFlags & CandidateSourceUserDictionary) != 0 &&
                                  std::any_of(entry.candidate.begin(), entry.candidate.end(),
                                              [](wchar_t c) { return std::iswupper(c) != 0; });
        AddUnique(output, seen,
                  userCapitals ? std::wstring(entry.candidate) : MatchCase(rawText, std::wstring(entry.raw)),
                  SemanticLabel::None, false,
                  100.0 - static_cast<double>(correction.distance), false, policy,
                  sourceFlags, DictionaryEntryIdFor(entry, SemanticLabel::Original));
        if (output.size() != sizeBefore) ++addedCorrectionCount;
        if (!addedFirstCorrection) {
            addedFirstCorrection = true;
            if (!HasOriginal(output)) AddOriginal(output, seen, rawText);
        }
        if (addedCorrectionCount >= 64) break;
    }

    if (options.completionEnabled && (lower.size() > 2 || exact)) addCompletions();

    if (supplementaryProvider_) {
        const auto supplementaryStart = output.size();
        std::size_t socialCandidateCount = 0;
        std::size_t socialTextCount = 0;
        std::size_t socialKaomojiCount = 0;
        std::size_t socialEmojiCount = 0;
        const auto isKaomoji = [](std::wstring_view text) {
            // Kaomoji / emoticon: contains Japanese/symbol emoticon punctuation
            // or brackets without being a normal alphabetic English phrase.
            bool hasAlphaWord = false;
            std::size_t alphaRun = 0;
            bool hasKaomojiMark = false;
            for (const wchar_t c : text) {
                if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) {
                    if (++alphaRun >= 2) hasAlphaWord = true;
                } else {
                    alphaRun = 0;
                    if (c == L'(' || c == L')' || c == L'_' || c == L'^' || c == L'´' || c == L'`' ||
                        c == L'∀' || c == L'ﾟ' || c == L'д' || c == L'ω' || c == L'ﾉ' || c == L'･' ||
                        c == L'Σ' || c == L'┐' || c == L'┌' || c == L'ヾ' || (c >= 0xFF01 && c <= 0xFF9F)) {
                        hasKaomojiMark = true;
                    }
                }
            }
            return hasKaomojiMark || !hasAlphaWord;
        };
        const auto socialCandidateLimit = options.socialExpressionRange <= 1 ? 4u :
                                          options.socialExpressionRange == 2 ? 6u :
                                          options.socialExpressionRange == 3 ? 8u : 12u;
        const bool explicitSocial = rawText.size() > 1 && rawText.front() == L':';
        const auto socialQuery = explicitSocial ? rawText.substr(1) : rawText;
        const bool casualInput = explicitSocial || !exact;
        std::vector<std::wstring> curatedMeanings;
        std::size_t meaningIndex = 1;  // right after the typed word, or after its emoji
        const auto emitSupplementary = [&](const auto& entry, std::wstring_view queryText) {
            // TEKITO's own slang and expression lists are curated: a spelling
            // listed there ("brb", "omw") is meant, so it stays first and is
            // never auto-corrected, whether or not its suggestions are shown.
            // Larger external lists (Wiktionary, place names) also contain
            // common typos and only add suggestions.
            constexpr auto kCuratedSources =
                CandidateSourceTekitoOwnedSlang | CandidateSourceSocialExpression;
            const bool emoji = entry.candidateLabel == SemanticLabel::Emoji ||
                               (entry.sourceFlags & CandidateSourceEmoji) != 0;
            const bool kaomoji = !emoji && (entry.sourceFlags & CandidateSourceSocialExpression) != 0 &&
                                 isKaomoji(entry.candidate);
            if (entry.originalFirst && (entry.sourceFlags & kCuratedSources) != 0 &&
                (policyEngine_.RawFlags(entry) & CandidatePolicyProtect) != 0) {
                ProtectOriginal(output, seen, rawText);
                if (!emoji && !kaomoji) {
                    curatedMeanings.emplace_back(entry.candidate);
                }
            }
            const bool social = entry.socialRange != SocialRangeUnspecified;
            const bool phonetic = (entry.sourceFlags & CandidateSourceJapanesePhonetic) != 0;
            if (social && options.socialExpressionRange <= 0) return;
            if (social && !emoji && entry.socialRange > options.socialExpressionRange) return;
            if (phonetic && !options.japanesePhoneticSuggestionsEnabled) return;
            if (social && !explicitSocial) {
                const auto categoryLimit = options.socialExpressionRange <= 1 ? 2u :
                                            options.socialExpressionRange == 2 ? 3u :
                                            options.socialExpressionRange == 3 ? 4u : 6u;
                // Count kaomoji separately from English slang/expansions so
                // kaomoji never starve "I don't know" / "oh my god" / "be right back".
                if (kaomoji) {
                    if (socialKaomojiCount >= categoryLimit) return;
                } else {
                    if (socialCandidateCount >= socialCandidateLimit) return;
                    const auto& categoryCount = emoji ? socialEmojiCount : socialTextCount;
                    if (categoryCount >= categoryLimit) return;
                }
            }
            if (entry.originalFirst) {
                AddOriginal(output, seen, rawText, entry.rawLabel, 70.0,
                            (policyEngine_.RawFlags(entry) & CandidatePolicyProtect) != 0,
                            policyEngine_.RawFlags(entry),
                            SourceFlagsFor(entry, entry.rawLabel),
                            DictionaryEntryIdFor(entry, entry.rawLabel), entry.socialRange);
            }
            const auto before = output.size();
            AddUnique(output, seen, std::wstring(entry.candidate), entry.candidateLabel,
                      false, 65.0 + (emoji && casualInput ? 8.0 : 0.0) +
                                 (social && socialLearningProvider_
                                      ? socialLearningProvider_->Score(queryText, entry.candidate) * 10.0
                                      : 0.0),
                      false, policyEngine_.CandidateFlags(entry),
                      SourceFlagsFor(entry, entry.candidateLabel),
                      DictionaryEntryIdFor(entry, entry.candidateLabel), entry.socialRange);
            if (social && output.size() != before) {
                if (kaomoji) {
                    ++socialKaomojiCount;
                } else {
                    ++socialCandidateCount;
                    if (emoji) {
                        ++socialEmojiCount;
                    } else {
                        ++socialTextCount;
                    }
                }
            }
        };
        supplementaryProvider_->Find({LexiconQuery::Kind::Exact, rawText, 32},
                                     [&](const auto& entry) { emitSupplementary(entry, rawText); });
        if (explicitSocial) {
            supplementaryProvider_->Find({LexiconQuery::Kind::Exact, socialQuery, 32},
                                         [&](const auto& entry) { emitSupplementary(entry, socialQuery); });
        }
        if (options.completionEnabled) {
            supplementaryProvider_->Find({LexiconQuery::Kind::Prefix, rawText, 16},
                                         [&](const auto& entry) {
                if (entry.socialRange != SocialRangeUnspecified ||
                    ((entry.sourceFlags & CandidateSourceJapanesePhonetic) != 0 &&
                     !options.japanesePhoneticSuggestionsEnabled)) return;
                const auto entryRaw = Lower(entry.raw);
                if (entryRaw.size() <= lower.size()) return;
                AddUnique(output, seen, MatchCase(rawText, std::wstring(entry.raw)),
                          SemanticLabel::None, false, 60.0, false,
                          CandidatePolicySuggestOnly,
                          SourceFlagsFor(entry, SemanticLabel::Original) |
                              CandidateSourceCompletion,
                          DictionaryEntryIdFor(entry, SemanticLabel::Original));
            });
        }

        std::vector<std::size_t> socialPositions;
        for (std::size_t index = supplementaryStart; index < output.size(); ++index) {
            if (!output[index].isOriginal && output[index].socialRange != SocialRangeUnspecified) {
                socialPositions.push_back(index);
            }
        }
        std::stable_sort(socialPositions.begin(), socialPositions.end(), [&](std::size_t left,
                                                                                std::size_t right) {
            return output[left].score > output[right].score;
        });
        std::vector<Candidate> sortedSocial;
        sortedSocial.reserve(socialPositions.size());
        for (const auto index : socialPositions) sortedSocial.push_back(output[index]);
        for (std::size_t index = 0; index < socialPositions.size(); ++index) {
            output[socialPositions[index]] = std::move(sortedSocial[index]);
        }

        if (!socialPositions.empty() && !explicitSocial) {
            std::vector<Candidate> promotedEmoji;
            for (std::size_t index = output.size(); index-- > supplementaryStart;) {
                if (output[index].label == SemanticLabel::Emoji) {
                    promotedEmoji.push_back(std::move(output[index]));
                    output.erase(output.begin() + static_cast<std::ptrdiff_t>(index));
                }
            }
            if (!promotedEmoji.empty()) {
                // Right after the word: a word typed right was most likely
                // meant, and its emoji is what is wanted next, before words
                // a slip away (heart: ❤️ before her, year, part).
                // One on the first page (five rows); the others after it,
                // not filling it.
                constexpr std::size_t kPageOneIndex = 1;
                constexpr std::size_t kSecondPage = 5;
                std::reverse(promotedEmoji.begin(), promotedEmoji.end());
                // One emoji before a sequence of them (pizza: 🍕 before 🍄‍🟫).
                std::stable_partition(promotedEmoji.begin(), promotedEmoji.end(), [](const Candidate& candidate) {
                    return candidate.text.find(L'\x200D') == std::wstring::npos;
                });
                const auto insertion = std::min<std::size_t>(kPageOneIndex, output.size());
                output.insert(output.begin() + static_cast<std::ptrdiff_t>(insertion), std::move(promotedEmoji.front()));
                const auto rest = std::min<std::size_t>(std::max(insertion + 1, kSecondPage), output.size());
                output.insert(output.begin() + static_cast<std::ptrdiff_t>(rest),
                              std::make_move_iterator(promotedEmoji.begin() + 1),
                              std::make_move_iterator(promotedEmoji.end()));
                meaningIndex = insertion + 1;
            }
        }

        // What a curated abbreviation stands for ("brb" -> "be right back",
        // "idk" -> "I don't know", "omg" -> "oh my god") comes right after it
        // and its emoji, ahead of spelling look-alikes.
        const auto meaningSlot =
            output.begin() + static_cast<std::ptrdiff_t>(std::min(meaningIndex, output.size()));
        for (auto meaning = curatedMeanings.rbegin(); meaning != curatedMeanings.rend(); ++meaning) {
            const auto found = std::find_if(meaningSlot, output.end(),
                                            [&](const Candidate& candidate) {
                                                return !candidate.isOriginal &&
                                                       candidate.text == *meaning;
                                            });
            if (found != output.end()) std::rotate(meaningSlot, found, found + 1);
        }

        // Keep kaomoji off Page 1 (first 5 rows) unless the user explicitly
        // typed a :trigger, so normal English words ("hi", "thanks", "sorry",
        // "happy", "idk", "omg") show words/expansions and at most 1 emoji on
        // Page 1 while kaomoji stay cleanly reachable starting on Page 2.
        if (!explicitSocial && output.size() > 5) {
            constexpr std::size_t kPageOneSize = 5;
            std::vector<Candidate> movedKaomoji;
            for (std::size_t idx = std::min(output.size(), kPageOneSize); idx-- > 1;) {
                const auto& c = output[idx];
                if (!c.isOriginal && c.label != SemanticLabel::Emoji &&
                    (c.sourceFlags & CandidateSourceSocialExpression) != 0 && isKaomoji(c.text)) {
                    movedKaomoji.push_back(std::move(output[idx]));
                    output.erase(output.begin() + static_cast<std::ptrdiff_t>(idx));
                }
            }
            if (!movedKaomoji.empty()) {
                std::reverse(movedKaomoji.begin(), movedKaomoji.end());
                const auto dest = std::min<std::size_t>(kPageOneSize, output.size());
                output.insert(output.begin() + static_cast<std::ptrdiff_t>(dest),
                              std::make_move_iterator(movedKaomoji.begin()),
                              std::make_move_iterator(movedKaomoji.end()));
            }
        }
    }

    if (!HasOriginal(output)) AddOriginal(output, seen, rawText);
    ApplyWritingRules(output, seen, rawText, lower, exact && !exactHasWeakFrequency, options);
    ApplySpaceShift(output, rawText, lower, context, options);
    if (options.correctionEnabled && options.capitalizedCorrection) ApplyCapitalizedSlip(output, rawText, lower, exact);
    ApplyDoubledWord(output, rawText, lower, context, options);
    // A word in quotes ('hi', 'hi') or a plural's apostrophe (students'):
    // not a slip, so nothing replaces it on its own.
    const auto isQuote = [](wchar_t ch) { return ch == L'\'' || ch == L'\u2019' || ch == L'\u2018'; };
    std::wstring_view inside(lower);
    while (!inside.empty() && isQuote(inside.front())) inside.remove_prefix(1);
    while (!inside.empty() && isQuote(inside.back())) inside.remove_suffix(1);
    if (!inside.empty() && inside.size() != lower.size() && IsWord(inside)) {
        for (auto& candidate : output) {
            if (!candidate.isOriginal &&
                (candidate.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0) {
                candidate.policyFlags = (candidate.policyFlags & ~(CandidatePolicyCorrect | CandidatePolicyNormalize)) |
                                        CandidatePolicySuggestOnly;
            }
        }
    }
    ApplySpellingVariety(output, rawText, lower, options);
    AddPredictions(output, seen, rawText, lower, context, options);
    FinalizeCandidates(output, rawText);
    return output;
}

namespace {

// Whether `a` becomes `b` (compared without case) by one slip: a letter
// changed, left out, added, or two side by side swapped.
bool OneSlipApart(std::wstring_view a, std::wstring_view b) {
    const auto same = [](wchar_t x, wchar_t y) { return std::towlower(x) == std::towlower(y); };
    if (a.size() == b.size()) {
        std::size_t first = 0;
        while (first < a.size() && same(a[first], b[first])) ++first;
        if (first == a.size()) return false;
        if (std::equal(a.begin() + first + 1, a.end(), b.begin() + first + 1, same)) return true;
        return first + 1 < a.size() && same(a[first], b[first + 1]) && same(a[first + 1], b[first]) &&
               std::equal(a.begin() + first + 2, a.end(), b.begin() + first + 2, same);
    }
    const auto& longer = a.size() > b.size() ? a : b;
    const auto& shorter = a.size() > b.size() ? b : a;
    if (longer.size() != shorter.size() + 1) return false;
    std::size_t at = 0;
    while (at < shorter.size() && same(longer[at], shorter[at])) ++at;
    return std::equal(longer.begin() + at + 1, longer.end(), shorter.begin() + at, same);
}

}  // namespace

void CandidateGenerator::ApplyCapitalizedSlip(std::vector<Candidate>& output, std::wstring_view rawText,
                                              std::wstring_view lower, bool exact) const {
    constexpr std::size_t kShortest = 4;
    if (exact || rawText.size() < kShortest || !IsCapitalized(rawText) || HasTwoInitialCapitals(rawText) ||
        IsWord(lower)) {
        return;
    }
    const auto original = std::find_if(output.begin(), output.end(),
                                       [](const Candidate& candidate) { return candidate.isOriginal; });
    // Only a word kept as typed for its capital, not one the user keeps.
    if (original == output.end() || (original->sourceFlags & CandidateSourceProtectedPattern) == 0) return;
    Candidate* meant = nullptr;
    for (auto& candidate : output) {
        if (candidate.isOriginal || candidate.text.empty() || !std::iswupper(candidate.text.front()) ||
            !OneSlipApart(rawText, candidate.text)) {
            continue;
        }
        if (meant) return;  // two such words: the user picks
        meant = &candidate;
    }
    if (!meant) return;
    original->isProtected = false;
    original->policyFlags &= ~(CandidatePolicyProtect | CandidatePolicySuggestOnly);
    for (auto& candidate : output) {
        if (candidate.isOriginal) continue;
        if (&candidate == meant) {
            candidate.policyFlags = (candidate.policyFlags & ~(CandidatePolicySuggestOnly | CandidatePolicyProtect)) |
                                    CandidatePolicyCorrect;
        } else if ((candidate.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0) {
            candidate.policyFlags = (candidate.policyFlags & ~(CandidatePolicyCorrect | CandidatePolicyNormalize)) |
                                    CandidatePolicySuggestOnly;
        }
    }
    // First, as Space takes the first; the word as typed right after it.
    const auto at = static_cast<std::size_t>(meant - output.data());
    std::rotate(output.begin(), output.begin() + static_cast<std::ptrdiff_t>(at),
                output.begin() + static_cast<std::ptrdiff_t>(at) + 1);
    const auto typed = std::find_if(output.begin() + 1, output.end(),
                                    [](const Candidate& candidate) { return candidate.isOriginal; });
    if (typed != output.end()) std::rotate(output.begin() + 1, typed, typed + 1);
}

void CandidateGenerator::ApplySpellingVariety(std::vector<Candidate>& output, std::wstring_view rawText,
                                              std::wstring_view lower, const ConversionOptions& options) const {
    if (options.spelling == EnglishVariety::Either) return;
    const auto& variants = SpellingVariants::Installed();
    if (variants.Empty()) return;
    // The other spelling written as `like` is (Colour: Color, COLOUR: COLOR).
    const auto cased = [](std::wstring_view like, std::wstring word) {
        if (like.size() > 1 && std::all_of(like.begin(), like.end(), [](wchar_t c) { return !std::iswlower(c); })) {
            for (auto& c : word) c = static_cast<wchar_t>(std::towupper(c));
        } else if (!like.empty() && std::iswupper(like.front()) && !word.empty()) {
            word.front() = static_cast<wchar_t>(std::towupper(word.front()));
        }
        return word;
    };
    for (auto& candidate : output) {
        if (candidate.isOriginal || candidate.text.empty()) continue;
        if (auto other = variants.InVariety(Lower(candidate.text), options.spelling)) {
            candidate.text = cased(candidate.text, std::move(*other));
        }
    }
    std::unordered_set<std::wstring> texts;
    std::erase_if(output, [&](const Candidate& candidate) {
        return !texts.insert(candidate.text).second && !candidate.isOriginal;
    });
    // The word typed in the other spelling: this one, put right on Space as
    // the only change, the word as typed still offered.
    if (!options.correctionEnabled) return;
    auto preferred = variants.InVariety(lower, options.spelling);
    if (!preferred) return;
    const std::wstring text = cased(rawText, std::move(*preferred));
    std::erase_if(output, [&](const Candidate& candidate) { return !candidate.isOriginal && candidate.text == text; });
    for (auto& candidate : output) {
        if (!candidate.isOriginal && (candidate.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0) {
            candidate.policyFlags = (candidate.policyFlags & ~(CandidatePolicyCorrect | CandidatePolicyNormalize)) |
                                    CandidatePolicySuggestOnly;
        }
    }
    Candidate spelled;
    spelled.text = text;
    spelled.label = SemanticLabel::Suggestion;
    spelled.score = 100.0;
    spelled.policyFlags = CandidatePolicyNormalize;
    output.insert(output.begin(), std::move(spelled));
}

bool CandidateGenerator::IsWord(std::wstring_view lower) const {
    bool found = false;
    lexiconProvider_.Find({LexiconQuery::Kind::Exact, lower}, [&](const auto& entry) {
        found = found || entry.spellcheckWord;
    });
    return found;
}

bool CandidateGenerator::WrittenApartMoreOften(std::wstring_view lower, double typedScore) const {
    // Ten times as often apart: of the, in fact, is it are slips joined;
    // sign up, follow up are written joined too (signup, followup). The
    // phrase pack scores a pair ten times log10 of its count.
    constexpr double kApart = 1.0;
    constexpr double kPhraseScale = 10.0;
    for (std::size_t at = 1; at < lower.size(); ++at) {
        const auto left = lower.substr(0, at);
        const auto right = lower.substr(at);
        if (phraseProvider_.Score(right, left) / kPhraseScale >= typedScore + kApart && IsWord(left) && IsWord(right)) {
            return true;
        }
    }
    return false;
}

void CandidateGenerator::ApplyWritingRules(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                                           std::wstring_view rawText, std::wstring_view lower, bool exact,
                                           const ConversionOptions& options) const {
    // A word the user keeps as typed, or a name or code they capitalized,
    // stays as it is. Also check if the user registered an explicit spelling
    // for this word in their own dictionary so built-in written-forms never
    // override user-chosen casing (e.g. user registered api -> Api or protected api).
    const auto original = std::find_if(output.begin(), output.end(),
                                       [](const Candidate& candidate) { return candidate.isOriginal; });
    if (original != output.end() &&
        (original->isProtected || (original->policyFlags & CandidatePolicyProtect) != 0)) {
        return;
    }
    const bool hasUserProtect = std::any_of(output.begin(), output.end(), [](const Candidate& candidate) {
        return (candidate.sourceFlags & CandidateSourceUserDictionary) != 0 &&
               (candidate.policyFlags & CandidatePolicyProtect) != 0;
    });
    if (hasUserProtect) return;
    const bool hasUserOverride = std::any_of(output.begin(), output.end(), [](const Candidate& candidate) {
        return !candidate.isOriginal && (candidate.sourceFlags & CandidateSourceUserDictionary) != 0 &&
               (candidate.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0;
    });
    if (std::any_of(rawText.begin(), rawText.end(), [](wchar_t ch) { return std::iswdigit(ch) != 0; })) return;

    struct Rule {
        std::wstring text;
        bool automatic;
    };
    std::optional<Rule> first;   // replaces the word on Space
    std::vector<std::wstring> offered;  // right after the word as typed
    const bool typedSmall = IsAllLower(rawText);

    if (HasTwoInitialCapitals(rawText)) {
        // "THe": one capital was meant, when the word is a common one.
        const bool common = rawText.size() > 3 || frequencyProvider_.Score(lower) >= 5.0;
        if (IsWord(lower) && common) {
            std::wstring text = Lower(rawText);
            text.front() = static_cast<wchar_t>(std::towupper(text.front()));
            first = Rule{std::move(text), true};
        }
    } else if (typedSmall) {
        if (const auto written = WrittenForm(lower)) {
            if (written->second && !hasUserOverride) {
                first = Rule{written->first, true};
            } else {
                offered.push_back(written->first);
            }
        }
    }

    // A contraction without its apostrophe (dont, youre, theyre).
    if (!first && lower.find(L'\'') == std::wstring_view::npos && lower.size() >= 2) {
        constexpr std::wstring_view kEndings[] = {L"n't", L"'re", L"'ve", L"'ll", L"'d", L"'s", L"'m"};
        std::optional<std::wstring> contraction;
        for (std::size_t at = 1; at < lower.size() && !contraction; ++at) {
            std::wstring text = std::wstring(lower.substr(0, at)) + L"'" + std::wstring(lower.substr(at));
            const bool shaped = text == L"y'all" || std::any_of(std::begin(kEndings), std::end(kEndings), [&](auto ending) {
                return text.ends_with(ending) && text.size() - ending.size() + ending.find(L'\'') == at;
            });
            if (shaped && IsWord(text)) contraction = std::move(text);
        }
        if (contraction) {
            if (contraction->starts_with(L"i'")) contraction->front() = L'I';
            auto text = WithCaseOf(rawText, *contraction);
            // Already put first by the word lists ("im" to "I'm"): kept so.
            const bool listed = !output.empty() && !output.front().isOriginal && output.front().text == text &&
                                (output.front().policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0;
            // "'s" after a name or noun is a possessive the user may not mean
            // (heros, churchs): only offered.
            constexpr std::wstring_view kIsWords[] = {L"he's", L"she's", L"it's", L"that's", L"what's", L"where's",
                                                      L"who's", L"there's", L"here's", L"how's", L"when's", L"why's",
                                                      L"let's", L"everyone's", L"someone's", L"nobody's",
                                                      L"everything's", L"something's", L"nothing's"};
            const bool possessive = contraction->ends_with(L"'s") &&
                                    std::find(std::begin(kIsWords), std::end(kIsWords), *contraction) == std::end(kIsWords);
            if (listed || (!exact && !possessive)) {
                first = Rule{std::move(text), true};
            } else if (!exact) {
                offered.push_back(std::move(text));
            } else if (frequencyProvider_.Score(*contraction) >= frequencyProvider_.Score(lower) + 0.7) {
                // A word of its own too (cant, wont, lets, ill): kept in isolation,
                // with the contraction offered first (and Recheck upgrades in context).
                offered.push_back(std::move(text));
            }
        }
    }

    // Two words typed without the space between them (ofthe, alot, thankyou, aswell).
    if (!first && !exact && typedSmall && lower.size() >= 4 &&
        std::all_of(lower.begin(), lower.end(), [](wchar_t ch) { return std::iswalpha(ch) != 0; })) {
        double best = 0.0;
        double bestBigram = 0.0;
        std::wstring split;
        // "a" run into the next word, where that is the usual phrase.
        constexpr std::pair<std::wstring_view, std::wstring_view> kPhrases[] = {
            {L"alot", L"a lot"}, {L"abit", L"a bit"}, {L"alittle", L"a little"}, {L"afew", L"a few"}};
        for (const auto& [typed, phrase] : kPhrases) {
            if (lower == typed) {
                split = std::wstring(phrase);
                best = 9.0;
                bestBigram = 60.0;
            }
        }
        constexpr std::wstring_view kShortWords[] = {L"of", L"in", L"on", L"at", L"to", L"is", L"it", L"be", L"by",
                                                     L"as", L"an", L"or", L"if", L"so", L"no", L"do", L"go", L"he",
                                                     L"me", L"my", L"we", L"up", L"us", L"am"};
        const auto everyday = [&](std::wstring_view half) {
            return half.size() != 2 || std::find(std::begin(kShortWords), std::end(kShortWords), half) != std::end(kShortWords);
        };
        for (std::size_t at = 2; at + 1 < lower.size(); ++at) {
            const auto left = lower.substr(0, at);
            const auto right = lower.substr(at);
            if (!everyday(left) || !everyday(right)) continue;
            if (!IsWord(left) || !IsWord(right)) continue;
            const double score = std::min<double>(frequencyProvider_.Score(left), frequencyProvider_.Score(right));
            const double bigram = phraseProvider_.Score(right, left);
            // Prefer splits supported by actual bigram co-occurrence, falling back to min word frequency.
            const double combined = bigram > 0.0 ? bigram + score : score;
            const double bestCombined = bestBigram > 0.0 ? bestBigram + best : best;
            if (combined > bestCombined) {
                best = score;
                bestBigram = bigram;
                split = (left == L"i" ? std::wstring(L"I") : std::wstring(left)) + L" " + std::wstring(right);
            }
        }
        // Both halves common words; applied when bigram strongly confirms the
        // split (and the joined form is not an established compound like signup/followup).
        constexpr double kCommonWord = 3.5;
        if (!split.empty() && best >= kCommonWord) {
            const auto correction = std::find_if(output.begin(), output.end(), [](const Candidate& candidate) {
                return !candidate.isOriginal && (candidate.policyFlags & CandidatePolicyCorrect) != 0;
            });
            const auto closestText = correction == output.end() ? std::wstring() : Lower(correction->text);
            const bool dropsWord = !closestText.empty() && (split.ends_with(L" " + closestText) ||
                                                            split.starts_with(closestText + L" "));
            const double closestFreq = closestText.empty() ? 0.0 : frequencyProvider_.Score(closestText);
            const double typedFreq = frequencyProvider_.Score(lower);
            const bool strongBigramSplit = bestBigram >= 23.0 &&
                                           (typedFreq < 1.6 || bestBigram / 10.0 >= typedFreq + 1.2) &&
                                           (closestText.empty() || closestFreq < 4.5 || bestBigram / 10.0 >= closestFreq - 1.5);
            if (dropsWord || best >= 9.0 || strongBigramSplit) {
                first = Rule{std::move(split), true};
            } else {
                offered.push_back(std::move(split));
            }
        }
    }

    if (!first && offered.empty()) return;
    const auto automatic = [&](const std::wstring& text) {
        return options.correctionEnabled ? Offered(lower, Lower(text), CandidatePolicyNormalize)
                                         : CandidatePolicySuggestOnly;
    };
    auto originalAt = [&] {
        return std::find_if(output.begin(), output.end(), [](const Candidate& candidate) { return candidate.isOriginal; });
    };
    for (auto it = offered.rbegin(); it != offered.rend(); ++it) {
        auto candidate = TakeOut(output, *it);
        seen.insert(*it);
        candidate.policyFlags = CandidatePolicySuggestOnly;
        const auto at = originalAt();
        output.insert(at == output.end() ? output.begin() : at + 1, std::move(candidate));
    }
    if (first) {
        auto candidate = TakeOut(output, first->text);
        seen.insert(first->text);
        // Only this one is applied: the rest are offered.
        for (auto& other : output) {
            if (!other.isOriginal && (other.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0) {
                other.policyFlags = (other.policyFlags & ~(CandidatePolicyCorrect | CandidatePolicyNormalize)) |
                                        CandidatePolicySuggestOnly;
            }
        }
        candidate.policyFlags = automatic(first->text);
        candidate.sourceFlags |= CandidateSourceSingleEdit;
        if (candidate.label == SemanticLabel::ProperNoun) candidate.label = SemanticLabel::None;
        output.insert(output.begin(), std::move(candidate));
    }
}

void CandidateGenerator::ApplySpaceShift(std::vector<Candidate>& output, std::wstring_view rawText,
                                         std::wstring_view lower, std::wstring_view context,
                                         const ConversionOptions& options) const {
    if (!options.spacelessEnglish || lower.size() < 2 || context.size() < 3 || context.back() != L' ') return;
    if (!std::all_of(lower.begin(), lower.end(), [](wchar_t ch) { return ch >= L'a' && ch <= L'z'; })) return;
    // Extract the word immediately before the single trailing space.
    const std::size_t end = context.size() - 1;
    if (end == 0 || context[end - 1] == L' ') return;
    std::size_t start = end;
    while (start > 0 && std::iswalpha(context[start - 1])) --start;
    if (start > 0 && context[start - 1] != L' ' && context[start - 1] != L'\t' && context[start - 1] != L'\n') return;
    const auto prevWord = context.substr(start, end - start);
    if (prevWord.size() < 2) return;
    // Do not touch mid-sentence capitalized proper nouns or acronyms.
    if (std::any_of(prevWord.begin() + 1, prevWord.end(), [](wchar_t c) { return std::iswupper(c) != 0; })) return;
    const auto prevLower = Lower(prevWord);
    if (!std::all_of(prevLower.begin(), prevLower.end(), [](wchar_t ch) { return ch >= L'a' && ch <= L'z'; })) return;

    constexpr std::wstring_view kShortWords[] = {L"of", L"in", L"on", L"at", L"to", L"is", L"it", L"be", L"by",
                                                 L"as", L"an", L"or", L"if", L"so", L"no", L"do", L"go", L"he",
                                                 L"me", L"my", L"we", L"up", L"us", L"am"};
    const auto validHalf = [&](std::wstring_view w) {
        if (w.size() == 1) return w == L"a" || w == L"i";
        if (w.size() == 2 && std::find(std::begin(kShortWords), std::end(kShortWords), w) == std::end(kShortWords)) {
            return false;
        }
        return IsWord(w) && frequencyProvider_.Score(w) >= 3.0;
    };

    const bool prevValid = IsWord(prevLower) && frequencyProvider_.Score(prevLower) >= 2.5;
    const bool curValid = IsWord(lower) && frequencyProvider_.Score(lower) >= 2.5;
    const double oldBigram = phraseProvider_.Score(lower, prevLower);

    struct ShiftOption {
        std::wstring newLeft;
        std::wstring newRight;
        double bigram{0.0};
    };
    std::optional<ShiftOption> best;
    const auto consider = [&](std::wstring left, std::wstring right) {
        if (!validHalf(left) || !validHalf(right)) return;
        const double bg = phraseProvider_.Score(right, left);
        const bool bothBroken = !prevValid && !curValid;
        const bool oneBroken = !prevValid || !curValid;
        const bool ok = bothBroken ? (bg >= 14.0 && bg >= oldBigram + 10.0)
                        : oneBroken ? (bg >= 26.0 && bg >= oldBigram + 18.0)
                                    : (oldBigram < 8.0 && bg >= 42.0);
        if (!ok) return;
        if (!best || bg > best->bigram) best = ShiftOption{std::move(left), std::move(right), bg};
    };

    // Shift space left by 1 char: "int" + "he" -> "in" + "the"
    if (prevLower.size() >= 3) {
        consider(prevLower.substr(0, prevLower.size() - 1),
                 std::wstring(1, prevLower.back()) + std::wstring(lower));
    }
    // Shift space right by 1 char: "an" + "dthe" -> "and" + "the"
    if (lower.size() >= 3) {
        consider(prevLower + std::wstring(1, lower.front()),
                 std::wstring(lower.substr(1)));
    }
    if (!best) return;

    std::wstring leftOut = best->newLeft == L"i" ? L"I" : best->newLeft;
    if (std::iswupper(prevWord.front()) && !leftOut.empty()) {
        leftOut.front() = static_cast<wchar_t>(std::towupper(leftOut.front()));
    }

    Candidate shifted;
    shifted.text = best->newRight;
    shifted.label = SemanticLabel::Suggestion;
    shifted.score = 105.0;
    shifted.sourceFlags = CandidateSourceWordBefore | CandidateSourceRunTogether;
    shifted.policyFlags = options.correctionEnabled ? CandidatePolicyNormalize : CandidatePolicySuggestOnly;
    shifted.wordBefore = std::wstring(prevWord) + L" ";
    shifted.wordBeforeMeant = leftOut + L" ";

    if (options.correctionEnabled) {
        for (auto& other : output) {
            if (!other.isOriginal && (other.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0) {
                other.policyFlags = (other.policyFlags & ~(CandidatePolicyCorrect | CandidatePolicyNormalize)) |
                                    CandidatePolicySuggestOnly;
            }
        }
        output.insert(output.begin(), std::move(shifted));
    } else {
        const auto orig = std::find_if(output.begin(), output.end(), [](const Candidate& c) { return c.isOriginal; });
        output.insert(orig == output.end() ? output.end() : orig + 1, std::move(shifted));
    }
    (void)rawText;
}

void CandidateGenerator::ApplyDoubledWord(std::vector<Candidate>& output, std::wstring_view rawText,
                                          std::wstring_view lower, std::wstring_view context,
                                          const ConversionOptions& options) const {
    if (!options.doubledWords || lower.empty() ||
        !std::all_of(lower.begin(), lower.end(), [](wchar_t ch) { return std::iswalpha(ch) != 0; })) {
        return;
    }
    const auto original = std::find_if(output.begin(), output.end(),
                                       [](const Candidate& candidate) { return candidate.isOriginal; });
    if (original != output.end() && original->isProtected) return;
    // The word before, with only spaces between.
    auto end = context.size();
    while (end > 0 && (context[end - 1] == L' ' || context[end - 1] == L'\t')) --end;
    if (end == context.size()) return;
    auto start = end;
    while (start > 0 && (std::iswalpha(context[start - 1]) || context[start - 1] == L'\'')) --start;
    if (start == end || Lower(context.substr(start, end - start)) != lower) return;

    // Taking it out is offered right after the word; only the user's choice
    // takes it out, as some are meant twice ("that that", "had had").
    Candidate removal;
    removal.score = 100.0;
    removal.sourceFlags = CandidateSourceDoubledWord;
    removal.policyFlags = CandidatePolicySuggestOnly;
    const auto at = std::find_if(output.begin(), output.end(),
                                 [](const Candidate& candidate) { return candidate.isOriginal; });
    output.insert(at == output.end() ? output.end() : at + 1, std::move(removal));
    (void)rawText;
}

void CandidateGenerator::AddPredictions(std::vector<Candidate>& output, std::unordered_set<std::wstring>& seen,
                                        std::wstring_view rawText, std::wstring_view lower,
                                        std::wstring_view context, const ConversionOptions& options) const {
    if (!options.nextWordPrediction || lower.empty() ||
        !std::all_of(lower.begin(), lower.end(), [](wchar_t ch) { return std::iswalpha(ch) != 0; })) {
        return;
    }
    // Only the words of this sentence say what comes next.
    const auto sentenceEnd = context.find_last_of(L".!?\r\n");
    const auto words = ContextWords(sentenceEnd == std::wstring_view::npos ? context : context.substr(sentenceEnd + 1));
    if (words.empty()) return;

    constexpr std::size_t kPredictions = 3;
    std::vector<std::wstring> predicted;
    const auto collect = [&](const std::wstring& key) {
        for (auto& word : phraseProvider_.Following(key, lower, 12)) {
            if (predicted.size() >= 8) return;
            if (std::find(predicted.begin(), predicted.end(), word) != predicted.end() || !IsWord(word)) continue;
            predicted.push_back(std::move(word));
        }
    };
    if (words.size() >= 2) collect(JoinWords(words, words.size() - 2, 2));
    collect(words.back());
    if (predicted.empty()) return;

    // Rerank collected predictions by trigram/bigram context + semantic word-pair
    // PMI so contextually exact forms win (e.g., "a critical vulnerability" over
    // "vulnerabilities").
    if (predicted.size() > 1) {
        std::vector<std::pair<double, std::wstring>> scored;
        scored.reserve(predicted.size());
        const std::vector<std::wstring> noFollow;
        for (std::size_t i = 0; i < predicted.size(); ++i) {
            const auto& w = predicted[i];
            double s = 10.0 * phraseModel_.LogProbability(w, words);
            if (pairContext_ && pairContext_->IsLoaded()) {
                s += 3.0 * pairContext_->ContextTie(w, words, noFollow);
            }
            s -= 0.1 * static_cast<double>(i);  // preserve tie-order from phrase pack
            scored.emplace_back(s, std::move(predicted[i]));
        }
        std::stable_sort(scored.begin(), scored.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        predicted.clear();
        for (std::size_t i = 0; i < std::min<std::size_t>(kPredictions, scored.size()); ++i) {
            predicted.push_back(std::move(scored[i].second));
        }
    }

    std::vector<Candidate> taken;
    for (const auto& word : predicted) {
        const auto text = MatchCase(rawText, word);
        // Already first (a correction, or the word itself): stays there.
        if (!output.empty() && output.front().text == text) continue;
        auto candidate = TakeOut(output, text);
        seen.insert(text);
        candidate.policyFlags = CandidatePolicySuggestOnly;
        candidate.sourceFlags |= CandidateSourcePrediction;
        taken.push_back(std::move(candidate));
    }
    // After the first candidate and the word as typed.
    std::size_t at = std::min<std::size_t>(1, output.size());
    if (at < output.size() && output[at].isOriginal) ++at;
    output.insert(output.begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(taken.begin()),
                  std::make_move_iterator(taken.end()));
}

}  // namespace tekito
