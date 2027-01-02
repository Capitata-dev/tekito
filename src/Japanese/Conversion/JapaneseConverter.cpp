#include "Japanese/Conversion/JapaneseConverter.h"

#include "Japanese/Conversion/Collocations.h"
#include "Japanese/Conversion/EnglishTies.h"
#include "Japanese/Conversion/Homophones.h"

#include "Japanese/Conversion/EdgeScorer.h"

#include "Japanese/Conversion/Compounds.h"
#include "Japanese/Conversion/Counters.h"
#include "Japanese/Dictionary/JapaneseDictionary.h"
#include "Japanese/Dictionary/JapaneseUserDictionary.h"
#include "Japanese/Text/KanaText.h"
#include "Japanese/Conversion/LanguageModel.h"
#include "Japanese/Dictionary/UnusualReadings.h"

#include <fstream>
#include "Japanese/Text/Notation.h"
#include "Japanese/Text/Particles.h"
#include "Japanese/Text/ReadingAlternations.h"
#include "Japanese/Conversion/TopicVectors.h"

#include <algorithm>
#include <iterator>
#include <cstdlib>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <queue>

namespace tekito::japanese {
namespace {

bool IsKanaChar(wchar_t c) {
    return (c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30F6) || c == 0x30FC;
}

bool IsIdeograph(wchar_t c) { return (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || c == 0x3005; }

// A character no word covers, and a run of characters the dictionary never
// uses (letters, full-width digits): costly, so words win when they can.
constexpr std::int64_t kUnknownCharacterCost = 10000;
constexpr std::int64_t kUnknownRunCost = 8000;
// Kana shaped like a borrowed word read as one katakana word, up to this
// many characters: dearer the longer, so words still win a long stretch.
constexpr std::int64_t kLoanwordCost = 4000;
constexpr std::int64_t kLoanwordCharacterCost = 1200;
constexpr std::size_t kLongestLoanword = 6;
// Spelling-correction entries are offered, not chosen.
constexpr std::int64_t kSpellingCorrectionPenalty = 5000;
// Transliterations come after every dictionary candidate.
constexpr std::int64_t kTransliterationCost = std::numeric_limits<std::int32_t>::max();
constexpr std::size_t kBestPaths = 12;
constexpr std::int64_t kInfinity = std::numeric_limits<std::int64_t>::max() / 4;
// How far the language model moves a pair, in nats.
constexpr double kPmiFloor = -5.0;
constexpr double kPmiCeiling = 8.0;
// The sentence model reorders only this many of a phrase's candidates.
constexpr std::size_t kTopicCandidates = 8;

bool IsKanjiChar(wchar_t c) noexcept {
    return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005;
}

struct Node {
    std::uint32_t begin{0};
    std::uint32_t end{0};
    std::uint16_t left{0};
    std::uint16_t right{0};
    std::int64_t cost{0};
    bool known{false};
    DictionaryWord word;
    // A word the user added, and how it is written; or a number read in
    // kana (numeral) with its digits.
    bool user{false};
    bool numeral{false};
    // Letters read by their names that are a known abbreviation (USJ): a
    // name the sentence check leaves.
    bool abbreviation{false};
    std::wstring text;
    // A word of the dictionary read otherwise than typed (ReadingAlternations:
    // とおり for とうり typed): that reading; empty when read as typed.
    std::wstring read;
    // A word of the dictionary that is a number read in kana and its counter
    // (三時 for さんじ): the number, and how many characters write it.
    std::uint64_t numberValue{0};
    std::size_t numberPrefix{0};
    // For the language model, when it has the word: ln(count), the pair
    // hash the word starts, and its text to end a pair.
    std::optional<double> logCount;
    std::uint64_t pairStart{0};
    std::wstring surface;
    // Kanji-boundary sub-compound stems (length 2..3) present in japanese-lm
    // for compound cohesion across splits (e.g. 特殊[作戦]|群, 被|[本塁打]率).
    std::uint64_t kanjiTailPairStart{0};
    double kanjiTailLogCount{0.0};
    std::wstring kanjiHead;
    double kanjiHeadLogCount{0.0};
    // For compounds put together: a single kanji's compounds it ends and
    // starts (japanese-compounds), and whether a longer word ends or starts
    // in kanji.
    std::uint32_t compoundEnds{0};
    std::uint32_t compoundStarts{0};
    bool kanjiLast{false};
    bool kanjiFirst{false};
};

struct Lattice {
    std::vector<Node> nodes;
    // JapaneseConverter::SetCompounds's costPerNat; 0: off.
    std::int64_t compoundCost{0};
    std::vector<std::vector<int>> beginningAt;
    std::vector<std::vector<int>> endingAt;
};

bool IsDigit(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'\xFF10' && c <= L'\xFF19');
}

// What a number read in kana costs over digits typed: words the
// dictionary has for it stay first (二重, 十八番), counters take it (20円).
constexpr std::int64_t kKanaNumberCost = 1000;
// A number of one part before a counter: less than the dictionary's
// numbers left in kana (に, さん: 2歳, not に歳), more than its words (一番).
constexpr std::int64_t kCountedNumberCost = -2000;
// And when a word without a number reads the same (ご縁, 誤解).
constexpr std::int64_t kHomophoneCost = 1500;
// A word with no number in it comes before a number and its counter read the
// same only when it is seen this often (ln count in japanese-lm): 虹 (6.4)
// over 2時, not 惨事 (5.2) over 3時 nor 給餌 (3.6) over 9時.
constexpr double kCommonerWordCount = 6.0;

// A decimal point or thousands comma, as typed in Japanese.
bool IsNumberMark(wchar_t c) {
    return c == L'.' || c == L',' || c == L'\xFF0E' || c == L'\xFF0C';
}

// Letters by their names in kana, as Japanese reads them out (ぴー: P,
// えいち and えっち: H, だぶりゅー: W), long vowels typed with う too (ゆう).
constexpr std::pair<std::wstring_view, wchar_t> kLetterNames[] = {
    {L"えー", L'A'}, {L"えい", L'A'}, {L"びー", L'B'}, {L"しー", L'C'}, {L"でぃー", L'D'}, {L"でー", L'D'},
    {L"いー", L'E'}, {L"えふ", L'F'}, {L"じー", L'G'}, {L"えいち", L'H'}, {L"えっち", L'H'}, {L"えーち", L'H'},
    {L"あい", L'I'}, {L"じぇー", L'J'}, {L"じぇい", L'J'}, {L"けー", L'K'}, {L"けい", L'K'}, {L"える", L'L'},
    {L"えむ", L'M'}, {L"えぬ", L'N'}, {L"おー", L'O'}, {L"ぴー", L'P'}, {L"きゅー", L'Q'}, {L"きゅう", L'Q'}, {L"あーる", L'R'},
    {L"えす", L'S'}, {L"てぃー", L'T'}, {L"ゆー", L'U'}, {L"ゆう", L'U'}, {L"ぶい", L'V'}, {L"ぶいー", L'V'}, {L"だぶりゅー", L'W'},
    {L"だぶりゅ", L'W'}, {L"だぶる", L'W'}, {L"えっくす", L'X'}, {L"わい", L'Y'}, {L"ぜっと", L'Z'}, {L"ずぃー", L'Z'},
};
// Two letters or more read by their names from the start of `reading`:
// each length that ends after a letter, and the letters (ぴーしー: 4, PC).
std::vector<std::pair<std::size_t, std::wstring>> LetterWords(std::wstring_view reading) {
    constexpr std::size_t kMostLetters = 8;
    std::vector<std::pair<std::size_t, std::wstring>> found;
    std::vector<std::pair<std::size_t, std::wstring>> open{{0, L""}};
    while (!open.empty()) {
        auto [at, letters] = std::move(open.back());
        open.pop_back();
        if (letters.size() >= 2) found.push_back({at, letters});
        if (letters.size() >= kMostLetters) continue;
        for (const auto& [name, letter] : kLetterNames) {
            if (reading.substr(at).starts_with(name)) open.push_back({at + name.size(), letters + letter});
        }
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first == b.first; }),
                found.end());
    return found;
}

std::wstring NodeText(const JapaneseDictionary& dictionary, const Node& node, std::wstring_view reading);

// Whether `node` is a counter after a number (にじ: 2時; にけん: 2件): a
// counter of the dictionary, or a word starting with one (時半). The number
// may be digits typed too (6じょう: 6畳).
bool CountsAfterNumber(const Counters& counters, const JapaneseDictionary& dictionary, const Node& before,
                       const Node& node, std::wstring_view reading) {
    const auto typed = reading.substr(before.begin, before.end - before.begin);
    // Digits typed: the dictionary's (３, a number) or the number word's.
    const bool digits = !before.user && (!before.known || counters.IsNumber(before.left)) && !typed.empty() &&
                        IsDigit(typed.front()) &&
                        std::all_of(typed.begin(), typed.end(), [](wchar_t c) { return IsDigit(c) || IsNumberMark(c); });
    if (!before.numeral && before.numberValue == 0 && !digits) return false;
    if (node.known && !node.user && node.word.added == 0 && counters.IsCounter(node.left)) return true;
    return StartsWithCounter(reading.substr(node.begin, node.end - node.begin), NodeText(dictionary, node, reading));
}

Lattice BuildLattice(const JapaneseDictionary& dictionary, const ReadingCodes& codes,
                     const std::vector<bool>& fixedBoundary, std::wstring_view reading,
                     const LanguageModel* model, const JapaneseUserDictionary* user,
                     const JapaneseConverter::NumberWord* number, const Counters* counters,
                     const JapaneseConverter::NumberWord* letters, const Compounds* compounds, std::int64_t compoundCost,
                     const Notation* notation = nullptr, int notationLevel = Notation::kDefault,
                     std::int64_t notationCost = 0, const UnusualReadings* unusual = nullptr,
                     std::int64_t unusualCost = 0, std::int64_t archaicCost = 0,
                     const ReadingAlternationCosts* alternations = nullptr, bool coreOnly = false,
                     bool includeUnknown = true) {
    const std::size_t n = codes.size();
    Lattice lattice;
    if (compounds && compoundCost > 0) lattice.compoundCost = compoundCost;
    lattice.beginningAt.resize(n + 1);
    lattice.endingAt.resize(n + 1);
    const auto crosses = [&](std::size_t begin, std::size_t end) {
        for (std::size_t p = begin + 1; p < end; ++p) {
            if (fixedBoundary[p]) return true;
        }
        return false;
    };
    const auto add = [&](Node node) {
        // How the level writes the word: kanji or kana (下さい, ください).
        if (notation && node.known && !node.user && notation->Has(node.left)) {
            node.cost += notation->Cost(node.left, NodeText(dictionary, node, reading), notationLevel, notationCost);
        }
        const int index = static_cast<int>(lattice.nodes.size());
        lattice.beginningAt[node.begin].push_back(index);
        lattice.endingAt[node.end].push_back(index);
        lattice.nodes.push_back(std::move(node));
    };
    const std::uint16_t unknown = dictionary.UnknownId();
    // Numbers read in kana, by where they start; none starts inside a
    // longer one (にせんご is not に and せんご).
    std::vector<std::vector<std::pair<std::size_t, std::uint64_t>>> numerals(n);
    // And numbers of one part before a counter, costing more (一番, 一度
    // stay words).
    std::vector<std::vector<CountedNumber>> counted(n);
    // For each, the words read the same as the number and its counter:
    // whether one has no number in it (ごえん: ご縁, ごかい: 誤解, にじ: 虹) or
    // a number but not this counter after it (いっさい: 一切), which makes our
    // number cost more; and whether one with no number in it is a commoner
    // word to the dictionary than the number and counter written in kanji
    // (虹 over 二時, 誤解 over 五回; not 二界 over 二階), which makes the
    // dictionary's number before the counter cost more too. The words
    // around then decide.
    std::vector<std::vector<bool>> countedHomophones(n);
    std::vector<std::vector<bool>> countedCommonerWords(n);
    if (number) {
        std::size_t covered = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (i < covered) continue;
            const auto here = ReadingCodesView(codes).substr(i);
            numerals[i] = KanaNumbers(*counters, dictionary, here, reading.substr(i));
            counted[i] = CountedNumbers(*counters, dictionary, here, reading.substr(i));
            // A unit alone after なん is no number of its own: 何十件, 何百人,
            // not 何10件.
            if (i >= 2 && reading.substr(i - 2, 2) == L"なん") {
                const auto unit = [&](std::size_t length) {
                    constexpr std::wstring_view kUnits[] = {L"じゅう", L"じゅっ", L"ひゃく", L"びゃく", L"ぴゃく", L"せん",
                                                            L"ぜん",   L"まん",   L"おく",   L"ちょう"};
                    const auto number = reading.substr(i, length);
                    return std::find(std::begin(kUnits), std::end(kUnits), number) != std::end(kUnits);
                };
                std::erase_if(numerals[i], [&](const auto& numeral) { return unit(numeral.first); });
                std::erase_if(counted[i], [&](const CountedNumber& one) { return unit(one.length); });
            }
            for (const auto& [length, value] : numerals[i]) covered = std::max(covered, i + length);
            for (const auto& one : counted[i]) {
                const std::size_t length = one.length;
                const std::size_t counterLength = one.CounterLength();
                bool homophone = false;
                std::int64_t plainCost = kInfinity;
                std::int64_t numberedCost = kInfinity;
                if (const auto record = dictionary.Find(ReadingCodesView(codes).substr(i, length + counterLength))) {
                    const auto part = reading.substr(i, length + counterLength);
                    dictionary.ForEachWord(*record, [&](const DictionaryWord& word) {
                        const std::wstring surface = dictionary.Surface(word, part);
                        const auto numberEnd = std::find_if(surface.begin(), surface.end(), [](wchar_t c) {
                            return !IsDigit(c) && std::wstring_view(L"〇一二三四五六七八九十百千万").find(c) == std::wstring_view::npos;
                        });
                        const auto digits = static_cast<std::size_t>(numberEnd - surface.begin());
                        const bool numbered = digits > 0 && one.CounterOf(counterLength) &&
                                              counters->Counts(*one.CounterOf(counterLength), std::wstring_view(surface).substr(digits), word.left);
                        homophone = homophone || !numbered;
                        if (numbered) numberedCost = std::min<std::int64_t>(numberedCost, word.cost);
                        const bool common = !model || model->LogCount(surface).value_or(0.0) >= kCommonerWordCount;
                        if (digits == 0 && common) plainCost = std::min<std::int64_t>(plainCost, word.cost);
                    });
                }
                countedHomophones[i].push_back(homophone);
                countedCommonerWords[i].push_back(plainCost < numberedCost);
            }
        }
    }
    // A word of the dictionary over the kana typed from `i`, `length` of
    // them, read `part`: as typed (`alternation` < 0), or otherwise for
    // `alternation` more.
    const auto addWord = [&](std::size_t i, std::size_t length, const DictionaryWord& word, std::wstring_view part,
                             std::int64_t alternation) {
        if (user && user->HasSuppressed()) {
            const auto typed = reading.substr(i, length);
            if (user->Suppresses(typed, dictionary.Surface(word, part))) return;
        }
        Node node;
        node.begin = static_cast<std::uint32_t>(i);
        node.end = static_cast<std::uint32_t>(i + length);
        node.left = word.left;
        node.right = word.right;
        node.cost = word.cost + (word.spellingCorrection ? kSpellingCorrectionPenalty : 0) +
                    std::max<std::int64_t>(alternation, 0);
        if (alternation >= 0) node.read = std::wstring(part);
        // A word read as its kanji are hardly read (餌 read え), or as
        // only old Japanese read it (天 read あめ).
        if (unusual && unusual->HasReading(part)) {
            if (const auto kind = unusual->Find(part, dictionary.Surface(word, part))) {
                node.cost += *kind == UnusualReadings::Kind::Archaic ? archaicCost : unusualCost;
            }
        }
        node.known = true;
        node.word = word;
        // A number and its counter the dictionary writes in kanji
        // (三時, not 一切 for いっさい): its number, for the number
        // style.
        // So too its number alone before the counter (三 then 時; に,
        // a number the dictionary leaves in kana, then 歳).
        bool commonerWord = false;
        // Not for words read otherwise.
        for (std::size_t c = 0; alternation < 0 && c < counted[i].size(); ++c) {
            const auto& counter = counted[i][c];
            const std::size_t numberLength = counter.length;
            const std::uint64_t value = counter.value;
            const auto surface = dictionary.Surface(word, part);
            const auto kanji = SmallKanji(value);
            if (kanji.empty()) continue;
            const auto digits = std::to_wstring(value);
            const std::size_t prefix = surface.starts_with(kanji) ? kanji.size() : surface.starts_with(digits) ? digits.size() : 0;
            const auto* read = length > numberLength ? counter.CounterOf(length - numberLength) : nullptr;
            if (read && prefix > 0 && counters->Counts(*read, std::wstring_view(surface).substr(prefix), word.left)) {
                node.numberValue = value;
                node.numberPrefix = prefix;
            } else if (numberLength == length &&
                       (surface == kanji || surface == std::to_wstring(value) ||
                        (number && word.left == number->left && surface == part))) {
                node.numberValue = value;
                node.numberPrefix = surface.size();
                // Only when they are all that is typed (にじ: 虹; にじに: 2時に).
                commonerWord = commonerWord || (i == 0 && numberLength + counter.CounterLength() == n && countedCommonerWords[i][c]);
            }
        }
        if (commonerWord) node.cost += kHomophoneCost;
        if (lattice.compoundCost > 0 && !word.spellingCorrection) {
            const auto surface = dictionary.Surface(word, part);
            const auto kanji = [](wchar_t c) { return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005; };
            if (surface.size() == 1 && kanji(surface.front())) {
                const auto counts = compounds->Find(surface, part);
                node.compoundEnds = counts.ends;
                node.compoundStarts = counts.starts;
            } else if (surface.size() >= 2) {
                node.kanjiLast = kanji(surface.back());
                node.kanjiFirst = kanji(surface.front());
            }
        }
        if (model) {
            auto surface = dictionary.Surface(word, part);
            node.logCount = model->LogCount(surface);
            if (!surface.empty()) {
                node.kanjiFirst = IsKanjiChar(surface.front());
                node.kanjiLast = IsKanjiChar(surface.back());
                if (surface.size() >= 3) {
                    if (node.kanjiLast && IsKanjiChar(surface[surface.size() - 2])) {
                        const std::size_t maxLen =
                            (surface.size() >= 4 && IsKanjiChar(surface[surface.size() - 3])) ? 3 : 2;
                        for (std::size_t len = maxLen; len >= 2; --len) {
                            const auto tail = std::wstring_view(surface).substr(surface.size() - len);
                            if (const auto lc = model->LogCount(tail)) {
                                node.kanjiTailPairStart = LanguageModel::PairStart(tail);
                                node.kanjiTailLogCount = *lc;
                                break;
                            }
                        }
                    }
                    if (node.kanjiFirst && IsKanjiChar(surface[1])) {
                        const std::size_t maxLen = (surface.size() >= 4 && IsKanjiChar(surface[2])) ? 3 : 2;
                        for (std::size_t len = maxLen; len >= 2; --len) {
                            const auto head = std::wstring_view(surface).substr(0, len);
                            if (const auto lc = model->LogCount(head)) {
                                node.kanjiHead = std::wstring(head);
                                node.kanjiHeadLogCount = *lc;
                                break;
                            }
                        }
                    }
                }
            }
            if (node.logCount) {
                node.pairStart = LanguageModel::PairStart(surface);
                node.surface = std::move(surface);
            }
        }
        add(std::move(node));
    };
    // Words read with one or two kana typed as said or as often spelled
    // (とうり: 通り, こんいちわ: こんにちわ), each costing more; the particles
    // は and へ typed わ and え, alone.
    std::vector<std::vector<ReadingAlternation>> alternationsAt(alternations ? n : 0);
    std::vector<std::vector<ReadingSpanAlternation>> spanAlternationsAt(alternations ? n : 0);
    for (std::size_t p = 0; p < alternationsAt.size(); ++p) {
        ReadingAlternationsAt(reading, p, alternationsAt[p]);
        ReadingSpanAlternationsAt(reading, p, spanAlternationsAt[p]);
    }
    const auto alternationCode = [&](wchar_t with) {
        const auto code = dictionary.Encode(std::wstring_view(&with, 1));
        return code.size() == 1 ? std::optional<std::uint8_t>(code[0]) : std::nullopt;
    };
    const auto hasKatakana = [](std::wstring_view s) {
        return std::any_of(s.begin(), s.end(), [](wchar_t c) { return c >= 0x30A1 && c <= 0x30FA; });
    };
    const auto addAlternated = [&](std::size_t i) {
        // Within the longest a word read so may be.
        constexpr std::size_t kWordKana = 14;
        constexpr std::size_t kMaxVariants = 16;
        const std::size_t last = std::min(n, i + kWordKana);
        struct Variant {
            ReadingCodes codes;
            std::wstring reading;
            std::size_t after{0};
            std::int64_t cost{0};
            int changed{0};
        };
        std::vector<Variant> variants;
        variants.push_back({ReadingCodes(ReadingCodesView(codes).substr(i, last - i)), std::wstring(reading.substr(i, last - i))});
        for (std::size_t p = i + 1; p < last; ++p) {
            const std::size_t count = variants.size();
            for (std::size_t v = 0; v < count; ++v) {
                if (variants[v].changed >= 2 || variants.size() >= kMaxVariants) continue;
                for (const auto& alternation : alternationsAt[p]) {
                    if (alternation.kind == ReadingAlternationKind::Particle) continue;
                    const auto code = alternationCode(alternation.with);
                    if (!code) continue;
                    Variant changed = variants[v];
                    changed.codes[p - i] = *code;
                    changed.reading[p - i] = alternation.with;
                    changed.after = p - i + 1;
                    changed.cost += alternations->Cost(alternation.kind);
                    ++changed.changed;
                    variants.push_back(std::move(changed));
                    if (variants.size() >= kMaxVariants) break;
                }
            }
        }
        const auto searchPrefixes = [&](ReadingCodesView view, auto&& onHit) {
            if (coreOnly) {
                dictionary.ForEachCommonPrefixBase(view, 1, onHit);
            } else {
                dictionary.ForEachCommonPrefix(view, onHit);
            }
        };
        for (std::size_t v = 1; v < variants.size(); ++v) {
            const auto& variant = variants[v];
            searchPrefixes(variant.codes, [&](std::size_t length, std::uint32_t, auto&& visitWords) {
                if (length < variant.after || crosses(i, i + length)) return;
                const auto part = std::wstring_view(variant.reading).substr(0, length);
                visitWords([&](const DictionaryWord& word) {
                    addWord(i, length, word, part, variant.cost);
                });
            });
        }
        // Variable-length phonological / loanword alternations starting within [i, last).
        // Each span variant maps alternated prefix length back to the exact source kana length.
        for (std::size_t p = i; p < last; ++p) {
            for (const auto& alt : spanAlternationsAt[p]) {
                if (p + alt.consume > last) continue;
                const auto replCodes = dictionary.Encode(alt.with);
                if (replCodes.size() != alt.with.size()) continue;
                const std::size_t prefixLen = p - i;
                const std::size_t suffixStart = p + alt.consume;
                const std::size_t suffixLen = last - suffixStart;
                ReadingCodes altCodes;
                altCodes.reserve(prefixLen + replCodes.size() + suffixLen);
                altCodes.append(ReadingCodesView(codes).substr(i, prefixLen));
                altCodes.append(replCodes);
                altCodes.append(ReadingCodesView(codes).substr(suffixStart, suffixLen));

                std::wstring altReading;
                altReading.reserve(prefixLen + alt.with.size() + suffixLen);
                altReading.append(reading.substr(i, prefixLen));
                altReading.append(alt.with);
                altReading.append(reading.substr(suffixStart, suffixLen));

                const std::size_t minAltLen = prefixLen + alt.with.size();
                const std::int64_t altCost = alternations->Cost(alt.kind);
                searchPrefixes(altCodes, [&](std::size_t length, std::uint32_t, auto&& visitWords) {
                    if (length < minAltLen) return;
                    const std::size_t origLen = length - alt.with.size() + alt.consume;
                    if (origLen < 2 || i + origLen > n || crosses(i, i + origLen)) return;
                    const auto part = std::wstring_view(altReading).substr(0, length);
                    visitWords([&](const DictionaryWord& word) {
                        const auto surface = dictionary.Surface(word, part);
                        // Loanword span alternations target katakana words (length >= 2)
                        // so they never hijack ordinary kanji/hiragana words.
                        if (surface.size() < 2 || !hasKatakana(surface)) return;
                        addWord(i, origLen, word, part, altCost);
                    });
                });
            }
        }
        for (const auto& alternation : alternationsAt[i]) {
            if (alternation.kind != ReadingAlternationKind::Particle) continue;
            const auto code = alternationCode(alternation.with);
            if (!code) continue;
            const ReadingCodes one(1, *code);
            const std::wstring part(1, alternation.with);
            if (const auto record = dictionary.Find(one)) {
                dictionary.ForEachWord(*record, [&](const DictionaryWord& word) {
                    if (dictionary.Surface(word, part) == part) addWord(i, 1, word, part, alternations->Cost(alternation.kind));
                });
            }
        }
    };
    for (std::size_t i = 0; i < n; ++i) {
        const auto onBaseHit = [&](std::size_t length, std::uint32_t, auto&& visitWords) {
            if (crosses(i, i + length)) return;
            const auto part = reading.substr(i, length);
            visitWords([&](const DictionaryWord& word) {
                addWord(i, length, word, part, -1);
            });
        };
        if (coreOnly) {
            dictionary.ForEachCommonPrefixBase(ReadingCodesView(codes).substr(i), 1, onBaseHit);
        } else {
            dictionary.ForEachCommonPrefix(ReadingCodesView(codes).substr(i), onBaseHit);
        }
        if (alternations) addAlternated(i);
        if (user) {
            user->ForEachPrefixOf(reading.substr(i), [&](std::size_t length, const JapaneseUserDictionary::Entry& entry) {
                if (crosses(i, i + length)) return;
                Node node;
                node.begin = static_cast<std::uint32_t>(i);
                node.end = static_cast<std::uint32_t>(i + length);
                node.left = entry.left;
                node.right = entry.right;
                node.cost = entry.cost;
                node.user = true;
                node.text = entry.surface;
                if (model) {
                    node.logCount = model->LogCount(entry.surface);
                    if (node.logCount) {
                        node.pairStart = LanguageModel::PairStart(entry.surface);
                        node.surface = entry.surface;
                    }
                }
                add(std::move(node));
            });
        }
        // A number: the digits from here, with the marks between them.
        if (number && IsDigit(reading[i]) && (i == 0 || !IsDigit(reading[i - 1]))) {
            std::size_t end = i;
            while (end < n && (end == i || !fixedBoundary[end]) &&
                   (IsDigit(reading[end]) || (IsNumberMark(reading[end]) && end + 1 < n && IsDigit(reading[end + 1])))) {
                ++end;
            }
            Node digits;
            digits.begin = static_cast<std::uint32_t>(i);
            digits.end = static_cast<std::uint32_t>(end);
            digits.left = number->left;
            digits.right = number->right;
            digits.cost = number->cost;
            add(std::move(digits));
        }
        // Letters read by their names (ぴーしー: PC), a word of their own.
        if (letters) {
            for (const auto& [length, text] : LetterWords(reading.substr(i))) {
                if (crosses(i, i + length)) continue;
                Node word;
                word.begin = static_cast<std::uint32_t>(i);
                word.end = static_cast<std::uint32_t>(i + length);
                word.left = letters->left;
                word.right = letters->right;
                word.cost = letters->cost;
                // A word of the dictionary read the same (えいえいおー:
                // エイエイオー) comes first, unless the letters are a known
                // abbreviation (USJ over ユーエスジェイ): the letters cost as
                // much more as they are cheaper than a name.
                const bool known = letters->known && (*letters->known)(text);
                word.abbreviation = known;
                if (const auto record = known ? std::nullopt : dictionary.Find(ReadingCodesView(codes).substr(i, length))) {
                    bool ordinary = false;
                    dictionary.ForEachWord(*record, [&](const DictionaryWord& entry) {
                        const auto surface = dictionary.Surface(entry, reading.substr(i, length));
                        ordinary = ordinary || std::any_of(surface.begin(), surface.end(), [](wchar_t c) {
                                   return !((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
                                            (c >= L'Ａ' && c <= L'Ｚ') || (c >= L'ａ' && c <= L'ｚ'));
                               });
                    });
                    constexpr std::int64_t kWordFirst = 3500;
                    if (ordinary) word.cost += kWordFirst;
                }
                word.user = true;
                word.text = text;
                add(std::move(word));
            }
        }
        // A number read in kana, written in digits as a number word
        // (にせんごねん: 2005年); the number style is the composer's.
        if (number) {
            for (std::size_t c = 0; c < counted[i].size(); ++c) {
                const std::size_t length = counted[i][c].length;
                const std::uint64_t value = counted[i][c].value;
                if (crosses(i, i + length)) continue;
                // Also where the dictionary has the number and counter in
                // kanji: that word may be another one (十時, a surname).
                const bool homophone = countedHomophones[i][c];
                Node numeral;
                numeral.begin = static_cast<std::uint32_t>(i);
                numeral.end = static_cast<std::uint32_t>(i + length);
                numeral.left = number->left;
                numeral.right = number->right;
                numeral.cost = number->cost + kCountedNumberCost + (homophone ? kHomophoneCost : 0);
                numeral.user = true;
                numeral.numeral = true;
                numeral.text = std::to_wstring(value);
                add(std::move(numeral));
            }
            for (const auto& [length, value] : numerals[i]) {
                if (crosses(i, i + length)) continue;
                Node numeral;
                numeral.begin = static_cast<std::uint32_t>(i);
                numeral.end = static_cast<std::uint32_t>(i + length);
                numeral.left = number->left;
                numeral.right = number->right;
                numeral.cost = number->cost + kKanaNumberCost;
                numeral.user = true;
                numeral.numeral = true;
                numeral.text = std::to_wstring(value);
                add(std::move(numeral));
            }
        }
        if (includeUnknown) {
            Node single;
            single.begin = static_cast<std::uint32_t>(i);
            single.end = static_cast<std::uint32_t>(i + 1);
            single.left = single.right = unknown;
            single.cost = kUnknownCharacterCost;
            add(std::move(single));
            if (codes[i] == 0 && (i == 0 || codes[i - 1] != 0)) {
                std::size_t end = i;
                while (end < n && codes[end] == 0 && (end == i || !fixedBoundary[end])) ++end;
                if (end - i > 1) {
                    Node run;
                    run.begin = static_cast<std::uint32_t>(i);
                    run.end = static_cast<std::uint32_t>(end);
                    run.left = run.right = unknown;
                    run.cost = kUnknownRunCost;
                    add(std::move(run));
                }
            }
        }
    }
    // Kana shaped like a word from another language, ending in っく, っと and
    // the like (ぐろっく, ぴあっつ): one katakana word too, dearer than the
    // dictionary's words, so a name it lacks (グロック) converts as typed, not
    // as other words or a slip undone (ブロック).
    const auto kana = [](wchar_t c) { return c >= L'\x3041' && c <= L'\x3096'; };
    constexpr std::wstring_view kNoStart = L"っんーぁぃぅぇぉゃゅょゎ";
    constexpr std::wstring_view kAfterSmallTsu = L"くとぷちつすどぐじずぶ";
    for (std::size_t i = 0; i < n; ++i) {
        if (!kana(reading[i]) || kNoStart.find(reading[i]) != std::wstring_view::npos) continue;
        for (std::size_t end = i + 1; end <= n && end - i <= kLongestLoanword; ++end) {
            if (!kana(reading[end - 1]) || crosses(i, end)) break;
            // Not over a particle (脇のハッチ: not ワキノハッチ); one may start it
            // (トップ) or end it after っ (グロット).
            if (end - 1 > i && IsParticle(reading[end - 1], ParticleRole::EndsPhrase) &&
                reading[end - 2] != L'っ') {
                break;
            }
            const std::size_t length = end - i;
            const bool smallTsuEnd = length >= 3 && reading[end - 2] == L'っ' &&
                                     kAfterSmallTsu.find(reading[end - 1]) != std::wstring_view::npos;
            if (!smallTsuEnd) continue;
            Node loanword;
            loanword.begin = static_cast<std::uint32_t>(i);
            loanword.end = static_cast<std::uint32_t>(end);
            loanword.left = loanword.right = unknown;
            loanword.cost = kLoanwordCost + kLoanwordCharacterCost * static_cast<std::int64_t>(length);
            loanword.user = true;
            loanword.text = ToKatakana(reading.substr(i, length));
            add(std::move(loanword));
        }
        // Unlisted foreign name after a middle dot (デニース・マクネーアが):
        // allow a longer katakana span containing ー or small kana so it does
        // not split mid-name into hiragana + katakana.
        if (i > 0 && reading[i - 1] == L'・') {
            constexpr std::size_t kLongestAfterDot = 10;
            constexpr std::int64_t kAfterDotCost = 3000;
            constexpr std::int64_t kAfterDotCharCost = 800;
            const auto dotKana = [&](wchar_t c) { return kana(c) || c == L'ー'; };
            for (std::size_t end = i + 2; end <= n && end - i <= kLongestAfterDot; ++end) {
                if (!dotKana(reading[end - 1]) || crosses(i, end)) break;
                const std::size_t length = end - i;
                // Do not swallow a trailing case particle (マクネーアが -> マクネーア + が).
                if (length >= 3 && IsParticle(reading[end - 1], ParticleRole::EndsPhrase) &&
                    reading[end - 2] != L'っ') {
                    break;
                }
                // Only add spans that end before a particle or end-of-reading,
                // or contain ー / small foreign kana, to avoid polluting normal words.
                const auto span = reading.substr(i, length);
                const bool foreignShape =
                    span.find(L'ー') != std::wstring_view::npos ||
                    std::any_of(span.begin(), span.end(), [](wchar_t c) {
                        return std::wstring_view(L"ぁぃぅぇぉ").find(c) != std::wstring_view::npos;
                    });
                const bool endsAtBoundary =
                    end == n || IsParticle(reading[end], ParticleRole::EndsPhrase) || !dotKana(reading[end]);
                if (!foreignShape && !endsAtBoundary) continue;
                Node nameNode;
                nameNode.begin = static_cast<std::uint32_t>(i);
                nameNode.end = static_cast<std::uint32_t>(end);
                nameNode.left = nameNode.right = unknown;
                nameNode.cost = kAfterDotCost + kAfterDotCharCost * static_cast<std::int64_t>(length);
                nameNode.user = true;
                nameNode.text = ToKatakana(span);
                add(std::move(nameNode));
            }
        }
    }
    return lattice;
}

bool IsContentChar(wchar_t c) noexcept {
    return (c >= 0x3400 && c <= 0x9FFF) || c == 0x3005 || (c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC;
}
// A particle japanese-collocations counted words across (映画を見る).
bool IsPairParticle(wchar_t c) noexcept { return IsParticle(c, ParticleRole::Collocation); }
// The run of kanji and katakana a text starts with, and the one it ends with
// (as japanese-collocations counts words: 直 of 直した).
std::wstring_view LeadingContent(std::wstring_view text) noexcept {
    std::size_t end = 0;
    while (end < text.size() && end < 8 && IsContentChar(text[end])) ++end;
    return end < text.size() && end == 8 && IsContentChar(text[end]) ? std::wstring_view{} : text.substr(0, end);
}
// What follows a particle as japanese-collocations counts it: a run of
// kanji and katakana, or else the first two kana (つけ of つけた).
std::wstring_view AfterParticle(std::wstring_view text) noexcept {
    const auto lead = LeadingContent(text);
    if (!lead.empty() || text.size() < 2) return lead;
    const auto kana = [](wchar_t c) { return c >= 0x3041 && c <= 0x3096; };
    return kana(text[0]) && kana(text[1]) ? text.substr(0, 2) : std::wstring_view{};
}
std::wstring_view TrailingContent(std::wstring_view text) noexcept {
    std::size_t begin = text.size();
    while (begin > 0 && text.size() - begin < 8 && IsContentChar(text[begin - 1])) --begin;
    return begin > 0 && text.size() - begin == 8 && IsContentChar(text[begin - 1]) ? std::wstring_view{} : text.substr(begin);
}

// What the language model takes off for `right` following `left`.
// A pair never seen is as if seen half a time: negative for words common
// enough that they would have met; no evidence either way otherwise.
std::int64_t PairBonus(const LanguageModel* model, const JapaneseConverter::ModelWeights& weights, const Node& left,
                       const Node& right) {
    if (!model) return 0;
    if (left.logCount && right.logCount) {
        if (const auto seen = model->PairPmi(left.pairStart, right.surface)) {
            const double thresh = (left.kanjiLast && right.kanjiFirst &&
                                   (left.surface.size() == 1 || right.surface.size() == 1))
                                      ? 0.25
                                      : weights.threshold;
            double pmi = *seen >= thresh ? *seen - thresh : std::min(0.0, *seen);
            pmi = std::clamp(pmi, kPmiFloor, kPmiCeiling);
            return std::llround(pmi * static_cast<double>(pmi >= 0 ? weights.costPerNat : weights.penaltyPerNat));
        }
    }
    // Kanji-boundary sub-compound PMI backoff: when a kanji-ending word meets
    // a kanji-starting word and their full-word pair was not seen in lm.bin,
    // check the boundary kanji stems (e.g. 特殊[作戦]|群, 被|[本塁打]率).
    if (left.kanjiLast && right.kanjiFirst) {
        std::optional<double> bestBackoff;
        const auto consider = [&](std::optional<double> v) {
            if (v && (!bestBackoff || *v > *bestBackoff)) bestBackoff = v;
        };
        if (left.kanjiTailPairStart != 0 && right.logCount) {
            consider(model->PairPmi(left.kanjiTailPairStart, right.surface));
        }
        if (left.logCount && !right.kanjiHead.empty()) {
            consider(model->PairPmi(left.pairStart, right.kanjiHead));
        }
        if (left.kanjiTailPairStart != 0 && !right.kanjiHead.empty()) {
            consider(model->PairPmi(left.kanjiTailPairStart, right.kanjiHead));
        }
        if (bestBackoff && *bestBackoff >= 0.5) {
            const double pmi = std::clamp((*bestBackoff - 0.5) * 0.85, 0.0, kPmiCeiling);
            return std::llround(pmi * static_cast<double>(weights.costPerNat));
        }
    }
    if (!left.logCount || !right.logCount) return 0;
    double pmi = std::min(0.0, std::log(0.5) + model->LogTokens() - *left.logCount - *right.logCount);
    pmi = std::clamp(pmi, kPmiFloor, kPmiCeiling);
    return std::llround(pmi * static_cast<double>(pmi >= 0 ? weights.costPerNat : weights.penaltyPerNat));
}

// What a compound put together takes off for `right` following `left`: a
// word ending in kanji and a kanji that often ends compounds (燃焼 筒), a
// kanji that often starts them and a word starting in kanji (再 利用), or
// two such kanji (皇 妃).
std::int64_t CompoundBonus(const Lattice& lattice, const Node& left, const Node& right) {
    if (lattice.compoundCost <= 0) return 0;
    std::uint32_t count = 0;
    if (right.compoundEnds > 0 && left.kanjiLast) count = right.compoundEnds;
    if (left.compoundStarts > 0 && right.kanjiFirst) count = std::max(count, left.compoundStarts);
    if (left.compoundStarts > 0 && right.compoundEnds > 0) count = std::max(count, std::min(left.compoundStarts, right.compoundEnds));
    if (count == 0) return 0;
    // Only where the dictionary has no word for the two together (礼服
    // stays, not 霊 服).
    for (const int k : lattice.beginningAt[left.begin]) {
        if (lattice.nodes[k].end == right.end && lattice.nodes[k].known) return 0;
    }
    return count == 0 ? 0 : std::llround(std::log1p(static_cast<double>(count)) * static_cast<double>(lattice.compoundCost));
}

// The likeliest path through `lattice` for a reading of `n` characters
// after `context`, and its cost.
// At the start of what is typed, with nothing before it, a one-kana word that
// joins the word before it (a particle: へ, と) is unlikely to come first
// (へいき: 平気, not へ行き): it costs `penalty` more. Whether a word joins
// is read from the matrix: no phrase starts between `content` (a noun's
// right id) and it.
void PenalizeJoinedStart(Lattice& lattice, std::uint16_t context, const ConnectionMatrix& matrix,
                         std::uint16_t content, std::int64_t penalty, std::int64_t dependentPenalty = 0,
                         const std::vector<bool>* dependentParts = nullptr) {
    if (context != 0 || (penalty <= 0 && dependentPenalty <= 0) || content == 0 || lattice.beginningAt.empty()) return;
    // A suffix or dependent noun (化, 下 as in 近代化, 年下: Mozc puts a
    // phrase break before them, and their own cost is low for following
    // words), when the dictionary has the word as nothing else there (not
    // 日, 目, 間, nouns too).
    const auto dependent = [&](const Node& node) {
        return !node.user && dependentParts && node.left < dependentParts->size() && (*dependentParts)[node.left];
    };
    std::vector<int> joined, dependents;
    for (const int k : lattice.beginningAt[0]) {
        const auto& node = lattice.nodes[static_cast<std::size_t>(k)];
        // One kana (へ, と, で): longer ones (ため, から) may well start one.
        if (node.end - node.begin != 1) continue;
        if (!matrix.IsBoundary(content, node.left)) joined.push_back(k);
        else if (dependent(node)) dependents.push_back(k);
    }
    for (const int k : joined) lattice.nodes[static_cast<std::size_t>(k)].cost += penalty;
    if (dependentPenalty <= 0) return;
    for (const int k : dependents) {
        auto& node = lattice.nodes[static_cast<std::size_t>(k)];
        // The same written word (surfaces are pooled once per file).
        const bool alsoOther = std::any_of(lattice.beginningAt[0].begin(), lattice.beginningAt[0].end(), [&](int other) {
            const auto& o = lattice.nodes[static_cast<std::size_t>(other)];
            return other != k && o.end == node.end && !o.user && !dependent(o) && o.word.surface == node.word.surface &&
                   o.word.surfaceOffset == node.word.surfaceOffset && o.word.added == node.word.added &&
                   o.read == node.read;
        });
        if (!alsoOther) node.cost += dependentPenalty;
    }
}

struct Searched {
    std::vector<int> path;
    std::vector<std::int64_t> best;
    std::int64_t cost{kInfinity};
};

// The most PairBonus and CompoundBonus can take off a link in `lattice`: a
// link that costs this much more than the best so far without them is no
// better with them, and they are not worked out for it.
std::int64_t MostBonus(const Lattice& lattice, const LanguageModel* model, const JapaneseConverter::ModelWeights& weights) {
    std::int64_t most = 0;
    if (model) {
        most = std::max({most, std::llround(kPmiCeiling * static_cast<double>(weights.costPerNat)),
                         std::llround(kPmiFloor * static_cast<double>(weights.penaltyPerNat))});
    }
    if (lattice.compoundCost > 0) {
        std::uint32_t count = 0;
        for (const auto& node : lattice.nodes) count = std::max({count, node.compoundEnds, node.compoundStarts});
        if (count > 0) most += std::llround(std::log1p(static_cast<double>(count)) * static_cast<double>(lattice.compoundCost));
    }
    return most;
}
// `phraseCost`: what each phrase after the first costs (a link the matrix
// puts a phrase break at).
Searched SearchPath(const Lattice& lattice, std::size_t n, std::uint16_t context, const ConnectionMatrix& matrix,
                    const LanguageModel* model, const JapaneseConverter::ModelWeights& weights,
                    std::int64_t phraseCost = 0) {
    const auto& nodes = lattice.nodes;
    std::vector<std::int64_t> best(nodes.size(), kInfinity);
    std::vector<int> previous(nodes.size(), -1);
    const std::int64_t mostBonus = MostBonus(lattice, model, weights);
    for (std::size_t i = 0; i < n; ++i) {
        for (const int k : lattice.beginningAt[i]) {
            const Node& node = nodes[k];
            if (i == 0) {
                best[k] = node.cost + matrix.Cost(context, node.left);
                continue;
            }
            for (const int p : lattice.endingAt[i]) {
                if (best[p] >= kInfinity) continue;
                std::int64_t plain = best[p] + matrix.Cost(nodes[p].right, node.left) + node.cost;
                if (phraseCost != 0 && matrix.IsBoundary(nodes[p].right, node.left)) plain += phraseCost;
                if (plain - mostBonus >= best[k]) continue;
                const std::int64_t cost = plain - PairBonus(model, weights, nodes[p], node) - CompoundBonus(lattice, nodes[p], node);
                if (cost < best[k]) {
                    best[k] = cost;
                    previous[k] = p;
                }
            }
        }
    }
    Searched searched;
    int last = -1;
    for (const int p : lattice.endingAt[n]) {
        if (best[p] >= kInfinity) continue;
        const std::int64_t cost = best[p] + matrix.Cost(nodes[p].right, 0);
        if (cost < searched.cost) {
            searched.cost = cost;
            last = p;
        }
    }
    for (int k = last; k >= 0; k = previous[k]) searched.path.push_back(k);
    std::reverse(searched.path.begin(), searched.path.end());
    searched.best = std::move(best);
    return searched;
}

// Extract top `count` distinct whole-sentence strings from `lattice` using
// backward A* guided by the exact forward Viterbi costs `best` (computed with
// phraseCost = 0). Avoids rebuilding the lattice or running K-best forward DP
// across every node.
std::vector<SentenceGuess> ExtractBestSentencesAStar(const Lattice& lattice, std::wstring_view reading, std::size_t count,
                                                     const std::vector<std::int64_t>& best,
                                                     const JapaneseDictionary& dictionary, const ConnectionMatrix& matrix,
                                                     const LanguageModel* model,
                                                     const JapaneseConverter::ModelWeights& weights,
                                                     const Counters& counters) {
    const std::size_t n = reading.size();
    std::vector<SentenceGuess> sentences;
    if (n == 0 || count == 0 || best.empty()) return sentences;
    const auto& nodes = lattice.nodes;

    struct ArenaNode {
        int node{-1};
        int next{-1};  // next index in suffix toward EOS (-1 at last word)
        std::int64_t g{0};
        std::int64_t f{kInfinity};
    };
    std::vector<ArenaNode> arena;
    arena.reserve(count * 32 + 64);

    struct QueueItem {
        std::int64_t f;
        int idx;
        bool operator>(const QueueItem& other) const noexcept { return f > other.f; }
    };
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> pq;

    for (const int k : lattice.endingAt[n]) {
        if (best[k] >= kInfinity) continue;
        const std::int64_t g = matrix.Cost(nodes[k].right, 0);
        const std::int64_t f = best[k] + g;
        if (f >= kInfinity) continue;
        const int idx = static_cast<int>(arena.size());
        arena.push_back({k, -1, g, f});
        pq.push({f, idx});
    }

    const std::size_t maxPops = count * 48 + 256;
    std::size_t pops = 0;
    while (!pq.empty() && sentences.size() < count && pops < maxPops) {
        const auto [curF, curIdx] = pq.top();
        pq.pop();
        ++pops;
        const int curNode = arena[curIdx].node;
        const std::int64_t curG = arena[curIdx].g;
        if (nodes[curNode].begin == 0) {
            SentenceGuess guess;
            guess.cost = curF;
            int prev = -1;
            for (int at = curIdx; at >= 0; at = arena[at].next) {
                const int k = arena[at].node;
                const Node& node = nodes[k];
                if (prev >= 0) {
                    const Node& before = nodes[prev];
                    const bool counted = CountsAfterNumber(counters, dictionary, before, node, reading);
                    if (!counted && matrix.IsBoundary(before.right, node.left)) guess.breaks.push_back(node.begin);
                }
                guess.text += NodeText(dictionary, node, reading);
                prev = k;
            }
            if (std::none_of(sentences.begin(), sentences.end(),
                             [&](const SentenceGuess& other) { return other.text == guess.text; })) {
                sentences.push_back(std::move(guess));
            }
            continue;
        }
        const std::size_t pos = nodes[curNode].begin;
        const std::int64_t baseSuffix = curG + nodes[curNode].cost;
        for (const int p : lattice.endingAt[pos]) {
            if (best[p] >= kInfinity) continue;
            const std::int64_t edge = matrix.Cost(nodes[p].right, nodes[curNode].left) -
                                      PairBonus(model, weights, nodes[p], nodes[curNode]) -
                                      CompoundBonus(lattice, nodes[p], nodes[curNode]);
            const std::int64_t nextG = baseSuffix + edge;
            const std::int64_t nextF = best[p] + nextG;
            if (nextF >= kInfinity) continue;
            const int idx = static_cast<int>(arena.size());
            arena.push_back({p, curIdx, nextG, nextF});
            pq.push({nextF, idx});
        }
    }
    return sentences;
}

struct PathEntry {
    std::int64_t cost{kInfinity};
    int previous{-1};
    int previousRank{-1};
};

// What `node` writes its part of `reading` as.
std::wstring NodeText(const JapaneseDictionary& dictionary, const Node& node, std::wstring_view reading) {
    const auto part = node.read.empty() ? reading.substr(node.begin, node.end - node.begin) : std::wstring_view(node.read);
    if (node.numberPrefix > 0) {
        // In digits, for the number style (三時: 3時).
        return std::to_wstring(node.numberValue) + dictionary.Surface(node.word, part).substr(node.numberPrefix);
    }
    return node.user ? node.text : node.known ? dictionary.Surface(node.word, part) : std::wstring(part);
}

// The edge scorer's scores taken off the costs of the words on a path within
// `margin` of the cheapest (as the scorer was trained on them).
void ScoreEdges(Lattice& lattice, std::wstring_view reading, std::uint16_t context, const JapaneseDictionary& dictionary,
                const ConnectionMatrix& matrix, const LanguageModel* model, const JapaneseConverter::ModelWeights& weights,
                const EdgeScorer& scorer, std::wstring_view before, std::int64_t margin, float weight) {
    const std::size_t n = reading.size();
    auto& nodes = lattice.nodes;
    const auto searched = SearchPath(lattice, n, context, matrix, model, weights);
    if (searched.path.empty()) return;
    std::wstring draft;
    for (const int k : searched.path) draft += NodeText(dictionary, nodes[k], reading);
    const std::int64_t mostBonus = MostBonus(lattice, model, weights);
    std::vector<std::int64_t> to(nodes.size(), kInfinity), from(nodes.size(), kInfinity);
    for (std::size_t i = 0; i < n; ++i) {
        for (const int k : lattice.beginningAt[i]) {
            if (i == 0) {
                to[k] = nodes[k].cost + matrix.Cost(context, nodes[k].left);
                continue;
            }
            for (const int p : lattice.endingAt[i]) {
                if (to[p] >= kInfinity) continue;
                const std::int64_t plain = to[p] + matrix.Cost(nodes[p].right, nodes[k].left) + nodes[k].cost;
                if (plain - mostBonus >= to[k]) continue;
                const std::int64_t cost = plain - PairBonus(model, weights, nodes[p], nodes[k]) -
                                          CompoundBonus(lattice, nodes[p], nodes[k]);
                if (cost < to[k]) to[k] = cost;
            }
        }
    }
    for (std::size_t i = n + 1; i-- > 1;) {
        for (const int k : lattice.endingAt[i]) {
            if (i == n) {
                from[k] = matrix.Cost(nodes[k].right, 0);
                continue;
            }
            for (const int r : lattice.beginningAt[i]) {
                if (from[r] >= kInfinity) continue;
                const std::int64_t plain = matrix.Cost(nodes[k].right, nodes[r].left) + nodes[r].cost + from[r];
                if (plain - mostBonus >= from[k]) continue;
                const std::int64_t cost = plain - PairBonus(model, weights, nodes[k], nodes[r]) -
                                          CompoundBonus(lattice, nodes[k], nodes[r]);
                if (cost < from[k]) from[k] = cost;
            }
        }
    }
    std::vector<int> kept;
    std::vector<std::wstring> texts;
    std::vector<EdgeScorer::Word> words;
    for (int k = 0; k < static_cast<int>(nodes.size()); ++k) {
        if (to[k] < kInfinity && from[k] < kInfinity && to[k] + from[k] <= searched.cost + margin) kept.push_back(k);
    }
    texts.reserve(kept.size());
    for (const int k : kept) texts.push_back(NodeText(dictionary, nodes[k], reading));
    for (std::size_t j = 0; j < kept.size(); ++j) {
        const Node& node = nodes[kept[j]];
        words.push_back({node.begin, node.end, node.left, node.right, node.cost, node.known, texts[j]});
    }
    const auto scores = scorer.Score(before, reading, draft, words);
    const float scale = scorer.CostScale();
    if (scale <= 0) return;
    for (std::size_t j = 0; j < kept.size(); ++j) nodes[kept[j]].cost -= std::llround(weight * scores[j] / scale);
}

}  // namespace

std::vector<Phrase> JapaneseConverter::Convert(std::wstring_view reading,
                                               std::span<const std::size_t> fixedLengths,
                                               std::uint16_t context,
                                               std::span<const std::wstring> contextWords,
                                               const JapaneseUserDictionary* user,
                                               std::span<const std::size_t> breaks,
                                               std::vector<SentenceGuess>* outBestSentences,
                                               std::size_t bestSentenceCount) const {
    if (outBestSentences) outBestSentences->clear();
    const std::size_t n = reading.size();
    if (n == 0) return {};
    const ReadingCodes codes = dictionary_.Encode(reading);

    std::vector<bool> fixedBoundary(n + 1, false);
    std::size_t fixedEnd = 0;
    for (const std::size_t length : fixedLengths) {
        if (length == 0 || fixedEnd + length > n) break;
        fixedEnd += length;
        fixedBoundary[fixedEnd] = true;
    }
    for (const std::size_t at : breaks) {
        if (at > 0 && at < n) fixedBoundary[at] = true;
    }
    const bool pairs = model_ && (weights_.costPerNat > 0 || weights_.penaltyPerNat > 0);
    Lattice lattice = BuildLattice(dictionary_, codes, fixedBoundary, reading, pairs ? model_ : nullptr, user,
                                         number_ ? &*number_ : nullptr, &counters_, letters_ ? &*letters_ : nullptr, compounds_, compoundCost_,
                                         notation_, notationLevel_, notationCost_, unusualReadings_, unusualCost_, archaicCost_,
                                         alternations_ && alternationsOn_ ? &*alternations_ : nullptr);
    PenalizeJoinedStart(lattice, context, matrix_, startContent_, atSentenceStart_ ? startPenalty_ : 0,
                        atSentenceStart_ ? dependentStartPenalty_ : 0, &dependentParts_);
    if (edgeScorer_) {
        ScoreEdges(lattice, reading, context, dictionary_, matrix_, model_, weights_, *edgeScorer_, edgeContext_, edgeMargin_, edgeWeight_);
    }
    const auto& nodes = lattice.nodes;

    // The most likely words for the whole reading.
    Searched searched = SearchPath(lattice, n, context, matrix_, model_, weights_, phraseCost_);
    std::vector<int> path = std::move(searched.path);
    if (path.empty()) return {};
    if (outBestSentences && bestSentenceCount > 0 && fixedLengths.empty() && breaks.empty()) {
        if (phraseCost_ == 0) {
            *outBestSentences = ExtractBestSentencesAStar(lattice, reading, bestSentenceCount, searched.best,
                                                          dictionary_, matrix_, model_, weights_, counters_);
        } else {
            const auto plain = SearchPath(lattice, n, context, matrix_, model_, weights_, 0);
            *outBestSentences = ExtractBestSentencesAStar(lattice, reading, bestSentenceCount, plain.best,
                                                          dictionary_, matrix_, model_, weights_, counters_);
        }
    }
    // A word typed alone: every word on the path starts a phrase (no
    // particle, auxiliary or ending joins one), and none is punctuation.
    const auto wordAlone = [&](const std::vector<int>& words) {
        if (std::any_of(reading.begin(), reading.end(), [](wchar_t c) { return !IsKanaChar(c); })) return false;
        // Nor does the first word join one before it (は in は|手).
        if (startContent_ != 0 && !matrix_.IsBoundary(startContent_, nodes[words.front()].left)) return false;
        for (std::size_t k = 1; k < words.size(); ++k) {
            if (!matrix_.IsBoundary(nodes[words[k - 1]].right, nodes[words[k]].left)) return false;
        }
        return true;
    };
    const auto unknownWord = [&](const Node& node) { return !node.known && !node.user && !node.numeral; };
    const bool alone = fixedLengths.empty() && breaks.empty() && wordAlone(path);
    if (alone && wordPhraseCost_ > 0 && path.size() > 1) {
        // Fewer phrases, each costing more the longer the word, when they
        // are words alone too.
        auto fewer = SearchPath(lattice, n, context, matrix_, model_, weights_,
                                phraseCost_ + wordPhraseCost_ * static_cast<std::int64_t>(n)).path;
        if (!fewer.empty() && fewer.size() < path.size() && wordAlone(fewer)) path = std::move(fewer);
    }
    // Phrases: fixed ones as given, then wherever the rules put a boundary.
    std::vector<std::pair<std::size_t, std::size_t>> spans;  // path index ranges
    std::size_t start = 0;
    for (std::size_t k = 1; k < path.size(); ++k) {
        const Node& before = nodes[path[k - 1]];
        const Node& node = nodes[path[k]];
        // A number read in kana and its counter stay one phrase (にじ: 2時,
        // with 虹 among its candidates, not 2 then 時).
        const bool counted = CountsAfterNumber(counters_, dictionary_, before, node, reading);
        // Typed alone, kana the dictionary lacks stay one phrase.
        const bool unknownRun = alone && unknownWord(before) && unknownWord(node);
        const bool split = fixedBoundary[node.begin] ||
                           (node.begin >= fixedEnd && !counted && !unknownRun && matrix_.IsBoundary(before.right, node.left));
        if (split) {
            spans.emplace_back(start, k);
            start = k;
        }
    }
    spans.emplace_back(start, path.size());

    const auto textOf = [&](const Node& node) { return NodeText(dictionary_, node, reading); };
    // The content words of the likeliest reading, by phrase, for the
    // sentence model: each phrase's candidates meet the others' words.
    const bool topics = (model_ && weights_.costPerTopic > 0) || (vectors_ && weights_.costPerVector > 0);
    std::vector<std::pair<std::size_t, std::wstring>> sentenceWords;  // (span index, word)
    // Each span's text on the likeliest path, for the words across particles.
    std::vector<std::wstring> spanTexts;
    if (collocations_ || homophones_) {
        for (const auto& [from, to] : spans) {
            std::wstring text;
            for (std::size_t k = from; k < to; ++k) text += textOf(nodes[path[k]]);
            spanTexts.push_back(std::move(text));
        }
    }
    // The runs of kanji and katakana of each span and of the words before,
    // as the homophone contexts were counted.
    std::vector<std::vector<std::wstring>> spanRuns(spanTexts.size());
    std::vector<std::wstring> beforeRuns;
    if (homophones_) {
        const auto runsOf = [](std::wstring_view text, std::vector<std::wstring>& runs) {
            for (std::size_t i = 0; i < text.size();) {
                if (!IsContentChar(text[i])) {
                    ++i;
                    continue;
                }
                std::size_t end = i;
                while (end < text.size() && IsContentChar(text[end])) ++end;
                if (end - i >= 2) runs.emplace_back(text.substr(i, end - i));
                i = end;
            }
        };
        for (std::size_t s = 0; s < spanTexts.size(); ++s) runsOf(spanTexts[s], spanRuns[s]);
        for (const auto& word : contextWords) runsOf(word, beforeRuns);
    }
    // Each word's English meanings, looked up once.
    std::map<std::wstring, std::vector<std::string>> english;
    const auto englishOf = [&](const std::wstring& word) -> const std::vector<std::string>& {
        auto found = english.find(word);
        if (found == english.end()) found = english.emplace(word, englishTies_->Meanings(word)).first;
        return found->second;
    };
    if (topics) {
        // A compound the language model does not know (みずほ銀行, 缶ビール)
        // meets the others as the last word of it the model knows too
        // (銀行, ビール): a Japanese compound is mostly what its end is.
        const auto add = [&](std::size_t s, std::wstring word) {
            if (model_ && !model_->LogCount(word)) {
                for (std::size_t from = 1; from + 2 <= word.size(); ++from) {
                    std::wstring tail = word.substr(from);
                    if (LanguageModel::IsContentWord(tail) && model_->LogCount(tail)) {
                        sentenceWords.emplace_back(s, std::move(tail));
                        break;
                    }
                }
            }
            sentenceWords.emplace_back(s, std::move(word));
        };
        // Words written just before belong to no phrase here.
        for (const auto& word : contextWords) add(spans.size(), word);
        for (std::size_t s = 0; s < spans.size(); ++s) {
            for (std::size_t k = spans[s].first; k < spans[s].second; ++k) {
                if (!nodes[path[k]].known && !nodes[path[k]].user) continue;
                auto word = textOf(nodes[path[k]]);
                if (LanguageModel::IsContentWord(word)) add(s, std::move(word));
            }
        }
    }

    std::vector<Phrase> phrases;
    std::vector<std::vector<PathEntry>> entries(nodes.size());
    const std::int64_t mostBonus = MostBonus(lattice, model_, weights_);
    for (std::size_t spanIndex = 0; spanIndex < spans.size(); ++spanIndex) {
        const auto [first, end] = spans[spanIndex];
        const std::uint32_t begin = nodes[path[first]].begin;
        const std::uint32_t finish = nodes[path[end - 1]].end;
        const std::uint16_t leftContext = first == 0 ? context : nodes[path[first - 1]].right;
        const std::uint16_t rightContext = end == path.size() ? 0 : nodes[path[end]].left;

        // The likeliest ways to write this phrase between its neighbors.
        for (std::uint32_t i = begin; i < finish; ++i) {
            for (const int k : lattice.beginningAt[i]) {
                const Node& node = nodes[k];
                auto& list = entries[k];
                list.clear();
                if (node.end > finish) continue;
                if (i == begin) {
                    // The word before the phrase counts as within it does
                    // (併用 | 橋に: 橋 goes with 併用, 強 does not).
                    std::int64_t join = matrix_.Cost(leftContext, node.left);
                    if (first > 0) {
                        const Node& before = nodes[path[first - 1]];
                        join -= PairBonus(model_, weights_, before, node) + CompoundBonus(lattice, before, node);
                    }
                    list.push_back({node.cost + join, -1, -1});
                } else {
                    std::int64_t cutoff = kInfinity;
                    for (const int p : lattice.endingAt[i]) {
                        if (nodes[p].begin < begin || entries[p].empty()) continue;
                        const std::int64_t plainBase = matrix_.Cost(nodes[p].right, node.left) + node.cost;
                        if (entries[p][0].cost + plainBase - mostBonus >= cutoff) continue;
                        const std::int64_t base =
                            plainBase - PairBonus(model_, weights_, nodes[p], node) -
                            CompoundBonus(lattice, nodes[p], node);
                        if (entries[p][0].cost + base >= cutoff) continue;
                        for (std::size_t r = 0; r < entries[p].size(); ++r) {
                            const std::int64_t total = entries[p][r].cost + base;
                            if (total >= cutoff) break;
                            PathEntry entry{total, p, static_cast<int>(r)};
                            const auto pos = std::upper_bound(
                                list.begin(), list.end(), total,
                                [](std::int64_t c, const PathEntry& e) { return c < e.cost; });
                            if (list.size() < kBestPaths) {
                                list.insert(pos, entry);
                                if (list.size() == kBestPaths) cutoff = list.back().cost;
                            } else if (pos != list.end()) {
                                list.insert(pos, entry);
                                list.pop_back();
                                cutoff = list.back().cost;
                            }
                        }
                    }
                }
            }
        }
        struct Ending {
            std::int64_t cost;
            int node;
            int rank;
        };
        std::vector<Ending> endings;
        for (const int k : lattice.endingAt[finish]) {
            if (nodes[k].begin < begin) continue;
            const int connection = matrix_.Cost(nodes[k].right, rightContext);
            for (std::size_t r = 0; r < entries[k].size(); ++r) {
                endings.push_back({entries[k][r].cost + connection, k, static_cast<int>(r)});
            }
        }
        std::sort(endings.begin(), endings.end(),
                  [](const Ending& a, const Ending& b) { return a.cost < b.cost; });

        Phrase phrase;
        phrase.begin = begin;
        phrase.length = finish - begin;
        const auto has = [&](const std::wstring& text) {
            return std::any_of(phrase.candidates.begin(), phrase.candidates.end(),
                               [&](const PhraseCandidate& c) { return c.text == text; });
        };
        // The content word each candidate stands on (its longest), for the
        // sentence model.
        std::vector<std::wstring> heads;
        // And the counter it has after a number (畳 of 6畳です), if any, for
        // the words the sentence has besides (部屋が6畳, not 6条).
        std::vector<std::wstring> counters;
        // A word some entry of the same reading and writing has as a common
        // name (コカ・コーラ is a noun in one added pack, an organization in
        // Mozc); not a rare one (京都 as a proper noun at 8080, a place first).
        constexpr std::int64_t kCommonName = 5000;
        const auto withTwin = [&](int k, const auto& part) {
            if (part(nodes[k].word.left)) return true;
            const std::wstring text = textOf(nodes[k]);
            for (const int other : lattice.endingAt[nodes[k].end]) {
                if (other != k && nodes[other].known && nodes[other].begin == nodes[k].begin &&
                    nodes[other].word.cost <= kCommonName && part(nodes[other].word.left) &&
                    textOf(nodes[other]) == text) {
                    return true;
                }
            }
            return false;
        };
        const auto namedWord = [&](int k) {
            return !nameParts_.empty() && withTwin(k, [&](std::uint16_t left) { return IsNamePart(left); });
        };
        // And as an organization (コカ・コーラ: a proper noun and an organization).
        const auto organizationWord = [&](int k) {
            return organizationPart_ != 0 &&
                   withTwin(k, [&](std::uint16_t left) { return left == organizationPart_; });
        };
        for (const auto& ending : endings) {
            if (phrase.candidates.size() >= kBestPaths) break;
            std::wstring text;
            std::wstring head;
            bool spelling = false;
            bool kanaNumber = false;
            bool setPhrase = false;
            bool name = false;
            bool organization = false;
            std::vector<int> parts;
            for (int k = ending.node, r = ending.rank; k >= 0;) {
                parts.push_back(k);
                const PathEntry& entry = entries[k][static_cast<std::size_t>(r)];
                k = entry.previous;
                r = entry.previousRank;
            }
            std::wstring counter;
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                auto part = textOf(nodes[*it]);
                if (topics && (nodes[*it].known || nodes[*it].user) && part.size() > head.size() &&
                    LanguageModel::IsContentWord(part)) {
                    head = part;
                }
                if (topics && counter.empty() && homophones_ && homophones_->HasCounters()) {
                    const Node& node = nodes[*it];
                    if (node.numberValue > 0 && node.numberPrefix < part.size()) {
                        counter = LeadingContent(std::wstring_view(part).substr(node.numberPrefix));
                    } else if (it != parts.rbegin() && CountsAfterNumber(counters_, dictionary_, nodes[*std::prev(it)], node, reading)) {
                        counter = LeadingContent(part);
                    }
                }
                text += part;
                spelling = spelling || (nodes[*it].known && nodes[*it].word.spellingCorrection);
                kanaNumber = kanaNumber || nodes[*it].numeral || nodes[*it].numberPrefix > 0;
                setPhrase = setPhrase || (nodes[*it].known && nodes[*it].word.setPhrase);
                name = name || (nodes[*it].known && namedWord(*it)) || nodes[*it].abbreviation;
                organization = organization || (nodes[*it].known && organizationWord(*it));
            }
            if (!has(text)) {
                PhraseCandidate candidate{std::move(text), ending.cost, PhraseCandidate::Kind::Dictionary, spelling};
                candidate.rightId = nodes[ending.node].right;
                candidate.kanaNumber = kanaNumber;
                candidate.setPhrase = setPhrase;
                candidate.name = name;
                candidate.organization = organization;
                phrase.candidates.push_back(std::move(candidate));
                heads.push_back(std::move(head));
                counters.push_back(std::move(counter));
            }
        }
        // An organization as it is written, with its ・ (ドン・キホーテ, not ドンキホーテ):
        // first when the first differs from it only by the dots.
        if (!phrase.candidates.empty() && !phrase.candidates.front().organization) {
            const auto undotted = [](std::wstring text) {
                std::erase(text, L'・');
                return text;
            };
            const std::wstring undottedFirst = undotted(phrase.candidates.front().text);
            for (std::size_t c = 1; c < phrase.candidates.size(); ++c) {
                const auto& candidate = phrase.candidates[c];
                if (candidate.organization && candidate.text != phrase.candidates.front().text &&
                    undotted(candidate.text) == undottedFirst) {
                    std::rotate(phrase.candidates.begin(), phrase.candidates.begin() + static_cast<std::ptrdiff_t>(c),
                                phrase.candidates.begin() + static_cast<std::ptrdiff_t>(c) + 1);
                    std::rotate(heads.begin(), heads.begin() + static_cast<std::ptrdiff_t>(c),
                                heads.begin() + static_cast<std::ptrdiff_t>(c) + 1);
                    std::rotate(counters.begin(), counters.begin() + static_cast<std::ptrdiff_t>(c),
                                counters.begin() + static_cast<std::ptrdiff_t>(c) + 1);
                    break;
                }
            }
        }

        // Every word read exactly like the phrase (homophones), by likelihood.
        // Reuse the lattice's already-built nodes for [begin, finish) so
        // notation/unusual/archaic costs and kana-number metadata (十時 -> 10時)
        // stay consistent with BuildLattice without redundant dictionary lookups.
        const auto phraseReading = reading.substr(begin, finish - begin);
        {
            std::vector<PhraseCandidate> words;
            for (const int k : lattice.beginningAt[begin]) {
                const Node& node = nodes[k];
                if (!node.known || node.end != finish || !node.read.empty()) continue;
                const std::int64_t cost = matrix_.Cost(leftContext, node.left) + node.cost +
                                          matrix_.Cost(node.right, rightContext);
                PhraseCandidate candidate{textOf(node), cost, PhraseCandidate::Kind::Dictionary,
                                          node.word.spellingCorrection};
                candidate.rightId = node.right;
                candidate.kanaNumber = node.numeral || node.numberPrefix > 0;
                candidate.setPhrase = node.word.setPhrase;
                words.push_back(std::move(candidate));
            }
            std::stable_sort(words.begin(), words.end(),
                             [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
            for (auto& word : words) {
                if (phrase.candidates.size() >= kMaxCandidates) break;
                if (!has(word.text)) {
                    heads.push_back(topics && LanguageModel::IsContentWord(word.text) ? word.text : std::wstring{});
                    counters.emplace_back();
                    phrase.candidates.push_back(std::move(word));
                }
            }
        }

        // A word and the kana after it (こうそうが): every word read like
        // that word, with the same kana, after the ways found (紅藻が, which
        // they leave out for 構想画 and the like).
        if (headWords_ && end - first >= 2 && phrase.candidates.size() < kMaxCandidates) {
            const Node& head = nodes[path[first]];
            std::wstring tailText;
            std::int64_t tailCost = matrix_.Cost(nodes[path[end - 1]].right, rightContext);
            for (std::size_t k = first + 1; k < end; ++k) {
                const Node& node = nodes[path[k]];
                tailText += textOf(node);
                tailCost += node.cost;
                if (k > first + 1) tailCost += matrix_.Cost(nodes[path[k - 1]].right, node.left);
            }
            const bool kanaTail = std::all_of(tailText.begin(), tailText.end(), [](wchar_t c) { return c >= 0x3041 && c <= 0x3096; });
            const auto headReading = reading.substr(head.begin, head.end - head.begin);
            if (head.known && !head.numeral && head.numberPrefix == 0 && kanaTail) {
                const std::uint16_t tailLeft = nodes[path[first + 1]].left;
                std::vector<PhraseCandidate> words;
                for (const int k : lattice.beginningAt[head.begin]) {
                    const Node& node = nodes[k];
                    if (!node.known || node.end != head.end || !node.read.empty() || node.word.spellingCorrection) continue;
                    const std::int64_t cost = matrix_.Cost(leftContext, node.left) + node.cost +
                                              matrix_.Cost(node.right, tailLeft) + tailCost;
                    PhraseCandidate candidate{textOf(node) + tailText, cost, PhraseCandidate::Kind::Dictionary, false};
                    candidate.rightId = nodes[path[end - 1]].right;
                    candidate.kanaNumber = node.numeral || node.numberPrefix > 0;
                    words.push_back(std::move(candidate));
                }
                std::stable_sort(words.begin(), words.end(),
                                 [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
                for (auto& word : words) {
                    if (phrase.candidates.size() >= kMaxCandidates) break;
                    if (!has(word.text)) {
                        const auto stem = word.text.substr(0, word.text.size() - tailText.size());
                        heads.push_back(topics && LanguageModel::IsContentWord(stem) ? stem : std::wstring{});
                        counters.emplace_back();
                        phrase.candidates.push_back(std::move(word));
                    }
                }
            }
            if (kanaTail && user) {
                const std::uint16_t tailLeft = nodes[path[first + 1]].left;
                const auto addUserHead = [&](const std::vector<JapaneseUserDictionary::Entry>* list, bool contextual) {
                    if (!list) return;
                    std::size_t at = std::min<std::size_t>(1, phrase.candidates.size());
                    for (const auto& word : *list) {
                        const std::wstring text = word.surface + tailText;
                        if (has(text)) continue;
                        std::int64_t cost = matrix_.Cost(leftContext, word.left) + word.cost +
                                            matrix_.Cost(word.right, tailLeft) + tailCost;
                        if (contextual && !phrase.candidates.empty()) {
                            cost = std::min(cost, phrase.candidates.front().cost + 800);
                        }
                        PhraseCandidate candidate{text, cost, PhraseCandidate::Kind::Dictionary, false};
                        candidate.rightId = nodes[path[end - 1]].right;
                        const auto pos = contextual ? std::min(at++, phrase.candidates.size()) : 0;
                        heads.insert(heads.begin() + static_cast<std::ptrdiff_t>(pos),
                                     topics && LanguageModel::IsContentWord(word.surface) ? word.surface : std::wstring{});
                        counters.insert(counters.begin() + static_cast<std::ptrdiff_t>(pos), std::wstring{});
                        phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(pos),
                                                 std::move(candidate));
                    }
                };
                addUserHead(user->Contextual(headReading), true);
            }
            // Multi-morpheme compound phrases (e.g. 複合+性+を, 遮光+化,
            // 専用+運用+感, 表面+版+に, 気道+併用+橋+に): expand homophones of
            // each individual content/kanji morpheme inside the phrase so
            // compound-internal or suffix-kanji homophones enter the candidate
            // list for the sentence reranker.
            if (!kanaTail && phrase.candidates.size() < kMaxCandidates) {
                const std::size_t count = end - first;
                std::vector<std::wstring> partsText(count);
                std::vector<std::int64_t> prefixCost(count + 1, 0);
                std::vector<std::int64_t> suffixCost(count + 1, 0);
                for (std::size_t j = 0; j < count; ++j) {
                    const Node& nd = nodes[path[first + j]];
                    partsText[j] = textOf(nd);
                    const std::uint16_t prevR = j == 0 ? leftContext : nodes[path[first + j - 1]].right;
                    prefixCost[j + 1] = prefixCost[j] + matrix_.Cost(prevR, nd.left) + nd.cost;
                }
                suffixCost[count] = 0;
                for (std::size_t j = count; j-- > 0;) {
                    const Node& nd = nodes[path[first + j]];
                    const std::uint16_t nextL = j + 1 == count ? rightContext : nodes[path[first + j + 1]].left;
                    suffixCost[j] = nd.cost + matrix_.Cost(nd.right, nextL) + suffixCost[j + 1];
                }
                const auto hasKanjiOrKata = [](std::wstring_view s) {
                    return std::any_of(s.begin(), s.end(), [](wchar_t c) {
                        return IsIdeograph(c) || (c >= 0x30A1 && c <= 0x30FA);
                    });
                };
                std::vector<PhraseCandidate> compoundAlts;
                constexpr std::size_t kPerMorphemeAlts = 6;
                for (std::size_t j = 0; j < count; ++j) {
                    const Node& orig = nodes[path[first + j]];
                    if (!orig.known || orig.numeral || orig.numberPrefix > 0) continue;
                    if (!hasKanjiOrKata(partsText[j])) continue;
                    const std::uint16_t prevR = j == 0 ? leftContext : nodes[path[first + j - 1]].right;
                    const std::uint16_t nextL = j + 1 == count ? rightContext : nodes[path[first + j + 1]].left;
                    const std::int64_t fixedAround = prefixCost[j] + (j + 1 < count ? suffixCost[j + 1] : 0);
                    std::wstring beforeStr, afterStr;
                    for (std::size_t a = 0; a < j; ++a) beforeStr += partsText[a];
                    for (std::size_t a = j + 1; a < count; ++a) afterStr += partsText[a];

                    std::vector<PhraseCandidate> alts;
                    for (const int k : lattice.beginningAt[orig.begin]) {
                        const Node& cand = nodes[k];
                        if (!cand.known || cand.end != orig.end || !cand.read.empty() || cand.word.spellingCorrection) continue;
                        const std::wstring rep = textOf(cand);
                        if (rep == partsText[j]) continue;
                        const std::int64_t cost =
                            fixedAround + matrix_.Cost(prevR, cand.left) + cand.cost + matrix_.Cost(cand.right, nextL);
                        PhraseCandidate pc{beforeStr + rep + afterStr, cost, PhraseCandidate::Kind::Dictionary, false};
                        pc.rightId = j + 1 == count ? cand.right : nodes[path[end - 1]].right;
                        alts.push_back(std::move(pc));
                    }
                    std::stable_sort(alts.begin(), alts.end(),
                                     [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
                    std::size_t kept = 0;
                    for (auto& alt : alts) {
                        if (kept >= kPerMorphemeAlts) break;
                        const bool dup = has(alt.text) || std::any_of(compoundAlts.begin(), compoundAlts.end(),
                                                                      [&](const PhraseCandidate& c) { return c.text == alt.text; });
                        if (!dup) {
                            compoundAlts.push_back(std::move(alt));
                            ++kept;
                        }
                    }
                }
                std::stable_sort(compoundAlts.begin(), compoundAlts.end(),
                                 [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
                for (auto& alt : compoundAlts) {
                    if (phrase.candidates.size() >= kMaxCandidates) break;
                    if (!has(alt.text)) {
                        heads.push_back(topics && LanguageModel::IsContentWord(alt.text) ? alt.text : std::wstring{});
                        counters.emplace_back();
                        phrase.candidates.push_back(std::move(alt));
                    }
                }
            }
        }
        if (topics && !heads.empty() && (!heads.front().empty() || !counters.front().empty())) {
            // When the first choice stands on a content word, the candidates
            // that do too are put in order again with each one's strongest
            // tie to the other phrases' words taken off its cost; the rest
            // keep their places (kana and particles are not told apart so).
            // So too when it is a number and a counter, by the counter.
            std::vector<std::size_t> places;
            std::vector<std::pair<std::int64_t, PhraseCandidate>> ranked;
            // How much closer to the topic a candidate must be than the first.
            constexpr double kTopicMargin = 0.1;
            TopicVectors::Topic around;
            constexpr std::size_t kTopicWindowPhrases = 6;
            const auto inTopicWindow = [&](std::size_t where) noexcept {
                if (where == spans.size()) return true;  // preceding sentence context
                if (where == spanIndex) return false;
                const std::size_t dist = where > spanIndex ? where - spanIndex : spanIndex - where;
                return dist <= kTopicWindowPhrases;
            };
            if (vectors_ && weights_.costPerVector > 0) {
                for (const auto& [where, word] : sentenceWords) {
                    if (inTopicWindow(where)) vectors_->Add(around, word);
                }
            }
            for (std::size_t c = 0; c < phrase.candidates.size() && c < heads.size() && c < kTopicCandidates; ++c) {
                if (heads[c].empty() && counters[c].empty()) continue;
                double strongest = 0.0;
                if (model_ && weights_.costPerTopic > 0 && !heads[c].empty()) {
                    // A compound the model does not know (少年誌) meets the
                    // others as the longest start of it the model knows
                    // (少年), as the same written in parts (少年 師) does:
                    // else the parts would win for being known.
                    std::wstring head = heads[c];
                    if (!model_->LogCount(head)) {
                        for (std::size_t length = head.size(); length-- > 2;) {
                            if (model_->LogCount(std::wstring_view(head).substr(0, length))) {
                                head.resize(length);
                                break;
                            }
                        }
                    }
                    for (const auto& [where, word] : sentenceWords) {
                        if (!inTopicWindow(where) || word == head) continue;
                        if (where < spans.size() &&
                            (word.find(head) != std::wstring::npos || head.find(word) != std::wstring::npos)) {
                            continue;
                        }
                        if (const auto tie = model_->Topic(head, word)) strongest = std::max(strongest, *tie);
                    }
                }
                // Through English: the words of the phrases next to it and
                // those before (English typed among Japanese among them).
                double inEnglish = 0.0;
                double japaneseInEnglish = 0.0;
                if (englishTies_ && !heads[c].empty() && (weights_.costPerEnglish > 0 || weights_.costPerEnglishJapanese > 0)) {
                    const auto& mine = englishOf(heads[c]);
                    if (!mine.empty()) {
                        for (const auto& [where, word] : sentenceWords) {
                            if (where == spanIndex || word.empty() || word == heads[c]) continue;
                            const bool latin = std::all_of(word.begin(), word.end(), [](wchar_t ch) {
                                return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
                            });
                            // English before the reading: the phrase right after it.
                            if (latin && weights_.costPerEnglish > 0 && spanIndex <= 1) {
                                inEnglish = std::max(inEnglish, englishTies_->Tie(mine, englishOf(word)));
                            } else if (!latin && weights_.costPerEnglishJapanese > 0 &&
                                       (where == spans.size() || where + 1 == spanIndex || where == spanIndex + 1)) {
                                japaneseInEnglish = std::max(japaneseInEnglish, englishTies_->Tie(mine, englishOf(word)));
                            }
                        }
                    }
                }
                // With the word across the particle before it and after it.
                double fit = 0.0;
                if (collocations_ && weights_.costPerCollocation > 0) {
                    const auto& text = phrase.candidates[c].text;
                    const auto lead = AfterParticle(text);
                    if (spanIndex > 0 && !lead.empty()) {
                        const auto& before = spanTexts[spanIndex - 1];
                        if (!before.empty() && IsPairParticle(before.back())) {
                            const auto x = TrailingContent(std::wstring_view(before).substr(0, before.size() - 1));
                            if (const auto f = collocations_->Fit(x, before.back(), lead)) fit += std::clamp(*f, -4.0, weights_.collocationCeiling);
                        }
                    }
                    if (spanIndex + 1 < spans.size() && !text.empty() && IsPairParticle(text.back())) {
                        const auto x = TrailingContent(std::wstring_view(text).substr(0, text.size() - 1));
                        const auto y = AfterParticle(spanTexts[spanIndex + 1]);
                        if (const auto f = collocations_->Fit(x, text.back(), y)) fit += std::clamp(*f, -4.0, weights_.collocationCeiling);
                    }
                }
                // By what else the sentence says, if its word has homophones.
                double homophone = 0.0;
                if (homophones_ && weights_.costPerHomophone > 0) {
                    const auto lead = LeadingContent(phrase.candidates[c].text);
                    for (std::size_t length = std::min<std::size_t>(4, lead.size()); length >= 2; --length) {
                        const auto word = lead.substr(0, length);
                        double topHomophone = 0.0, second = 0.0;
                        const auto weigh = [&](const std::wstring& context) {
                            if (context.find(word) != std::wstring::npos) return;
                            if (const auto w = homophones_->Weight(word, context)) {
                                if (*w > topHomophone) {
                                    second = topHomophone;
                                    topHomophone = *w;
                                } else if (*w > second) {
                                    second = *w;
                                }
                            }
                        };
                        for (std::size_t s = 0; s < spanRuns.size(); ++s) {
                            if (!inTopicWindow(s)) continue;
                            for (const auto& run : spanRuns[s]) weigh(run);
                        }
                        for (const auto& run : beforeRuns) weigh(run);
                        homophone = std::max(homophone, std::min(8.0, topHomophone + second));
                    }
                }
                // A counter after a number, by what else the sentence says
                // (畳 with 部屋, 条 with 憲法): its longest start the pack has.
                if (homophones_ && weights_.costPerHomophone > 0 && !counters[c].empty()) {
                    const std::wstring_view counter = counters[c];
                    for (std::size_t length = std::min<std::size_t>(3, counter.size()); length >= 1; --length) {
                        const auto word = counter.substr(0, length);
                        double best = 0.0, next = 0.0;
                        bool known = false;
                        const auto weigh = [&](const std::wstring& context) {
                            if (const auto w = homophones_->CounterWeight(word, context)) {
                                known = true;
                                if (*w > best) {
                                    next = best;
                                    best = *w;
                                } else if (*w > next) {
                                    next = *w;
                                }
                            }
                        };
                        for (std::size_t s = 0; s < spanRuns.size(); ++s) {
                            if (!inTopicWindow(s)) continue;
                            for (const auto& run : spanRuns[s]) weigh(run);
                        }
                        for (const auto& run : beforeRuns) weigh(run);
                        homophone = std::max(homophone, std::min(8.0, best + next));
                        if (known) break;
                    }
                }
                // Only a clearly better fit than the first choice counts:
                // small differences are the other models' to settle. Exclude
                // self-occurrences of the candidate from `around` so a word
                // repeated from another phrase never receives a fake self-dot
                // similarity over a distinct homophone (紹介/照会, 橋/端).
                // Never shatter a longer single-word head (e.g. 格子戸) into a
                // shorter multi-word fragment (行使 + 度) via topic similarity.
                double close = 0.0;
                if (vectors_ && weights_.costPerVector > 0 && around.words >= 2 && c > 0 && !heads[c].empty() &&
                    !heads.front().empty()) {
                    const auto closenessWithoutSelf = [&](const std::wstring& target) -> std::optional<double> {
                        const auto overlaps = [&](std::size_t where, const std::wstring& word) {
                            if (word == target) return true;
                            if (where < spans.size()) {
                                return word.find(target) != std::wstring::npos ||
                                       target.find(word) != std::wstring::npos;
                            }
                            return false;
                        };
                        const bool selfPresent = std::any_of(sentenceWords.begin(), sentenceWords.end(), [&](const auto& sw) {
                            return inTopicWindow(sw.first) && overlaps(sw.first, sw.second);
                        });
                        if (!selfPresent) return vectors_->Closeness(around, target);
                        TopicVectors::Topic without;
                        for (const auto& [where, word] : sentenceWords) {
                            if (inTopicWindow(where) && !overlaps(where, word)) vectors_->Add(without, word);
                        }
                        return without.words >= 2 ? vectors_->Closeness(without, target) : std::nullopt;
                    };
                    const auto mine = closenessWithoutSelf(heads[c]);
                    const auto firstClose = closenessWithoutSelf(heads.front());
                    if (mine && firstClose) close = std::max(0.0, *mine - *firstClose - kTopicMargin);
                }
                phrase.candidates[c].signals = {static_cast<float>(strongest), static_cast<float>(fit),
                                                static_cast<float>(homophone),
                                                static_cast<float>(inEnglish + japaneseInEnglish), static_cast<float>(close)};
                places.push_back(c);
                ranked.emplace_back(phrase.candidates[c].cost -
                                        std::llround(strongest * static_cast<double>(weights_.costPerTopic)) -
                                        std::llround(fit * static_cast<double>(weights_.costPerCollocation)) -
                                        std::llround(homophone * static_cast<double>(weights_.costPerHomophone)) -
                                        std::llround(inEnglish * static_cast<double>(weights_.costPerEnglish)) -
                                        std::llround(japaneseInEnglish * static_cast<double>(weights_.costPerEnglishJapanese)) -
                                        std::llround(close * static_cast<double>(weights_.costPerVector)),
                                    phrase.candidates[c]);
            }
            std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (std::size_t r = 0; r < ranked.size(); ++r) phrase.candidates[places[r]] = std::move(ranked[r].second);
        }

        // The user's words read like the phrase come first.
        if (const auto* words = user ? user->Exact(phraseReading) : nullptr) {
            std::vector<PhraseCandidate> userFirst;
            for (const auto& word : *words) {
                PhraseCandidate candidate{word.surface,
                                          matrix_.Cost(leftContext, word.left) + word.cost +
                                              matrix_.Cost(word.right, rightContext),
                                          PhraseCandidate::Kind::Dictionary, false};
                candidate.rightId = word.right;
                userFirst.push_back(std::move(candidate));
            }
            std::stable_sort(userFirst.begin(), userFirst.end(),
                             [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
            std::erase_if(phrase.candidates, [&](const PhraseCandidate& c) {
                return std::any_of(userFirst.begin(), userFirst.end(), [&](const PhraseCandidate& f) { return f.text == c.text; });
            });
            phrase.candidates.insert(phrase.candidates.begin(), std::make_move_iterator(userFirst.begin()),
                                     std::make_move_iterator(userFirst.end()));
        }

        // Auto-learned contextual words enter near the top with a modest cost
        // margin so the neural sentence reranker can choose them when context
        // fits without blindly overriding everyday homophones.
        if (const auto* words = user ? user->Contextual(phraseReading) : nullptr) {
            std::size_t at = std::min<std::size_t>(1, phrase.candidates.size());
            const std::int64_t frontCost = phrase.candidates.empty() ? 0 : phrase.candidates.front().cost;
            for (const auto& word : *words) {
                const auto found = std::find_if(phrase.candidates.begin(), phrase.candidates.end(),
                                                [&](const PhraseCandidate& c) { return c.text == word.surface; });
                const auto index = static_cast<std::size_t>(found - phrase.candidates.begin());
                if (found != phrase.candidates.end() && index < at) continue;
                std::int64_t cost = matrix_.Cost(leftContext, word.left) + word.cost +
                                    matrix_.Cost(word.right, rightContext);
                if (!phrase.candidates.empty()) cost = std::min(cost, frontCost + 800);
                PhraseCandidate candidate{word.surface, cost, PhraseCandidate::Kind::Dictionary, false};
                candidate.rightId = word.right;
                if (found != phrase.candidates.end()) phrase.candidates.erase(found);
                phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(at++),
                                         std::move(candidate));
            }
        }

        // The words only to offer come second (moved there if the
        // dictionary has them further down), after the first choice.
        if (const auto* words = user ? user->Suggested(phraseReading) : nullptr) {
            std::size_t at = std::min<std::size_t>(1, phrase.candidates.size());
            for (const auto& word : *words) {
                const auto found = std::find_if(phrase.candidates.begin(), phrase.candidates.end(),
                                                [&](const PhraseCandidate& c) { return c.text == word.surface; });
                const auto index = static_cast<std::size_t>(found - phrase.candidates.begin());
                if (found != phrase.candidates.end() && index < at) continue;  // already first
                PhraseCandidate candidate{word.surface,
                                          matrix_.Cost(leftContext, word.left) + word.cost +
                                              matrix_.Cost(word.right, rightContext),
                                          PhraseCandidate::Kind::Dictionary, false};
                candidate.rightId = word.right;
                if (found != phrase.candidates.end()) phrase.candidates.erase(found);
                phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(at++),
                                         std::move(candidate));
            }
        }

        const std::wstring hiragana(phraseReading);
        const std::wstring katakana = ToKatakana(phraseReading);
        if (!has(hiragana)) {
            phrase.candidates.push_back({hiragana, kTransliterationCost, PhraseCandidate::Kind::Hiragana, false});
        }
        if (!has(katakana)) {
            phrase.candidates.push_back({katakana, kTransliterationCost, PhraseCandidate::Kind::Katakana, false});
        }
        // What the user never wants for this reading goes; the kana stay if
        // nothing else would.
        if (user && user->HasSuppressed()) {
            std::erase_if(phrase.candidates,
                          [&](const PhraseCandidate& c) { return user->Suppresses(phraseReading, c.text); });
            if (phrase.candidates.empty()) {
                phrase.candidates.push_back({hiragana, kTransliterationCost, PhraseCandidate::Kind::Hiragana, false});
            }
        }
        phrases.push_back(std::move(phrase));
    }
    return phrases;
}

std::vector<SentenceGuess> JapaneseConverter::BestSentences(std::wstring_view reading, std::size_t count,
                                                            std::uint16_t context,
                                                            const JapaneseUserDictionary* user) const {
    const std::size_t n = reading.size();
    if (n == 0 || count == 0) return {};
    const ReadingCodes codes = dictionary_.Encode(reading);
    const std::vector<bool> noBoundary(n + 1, false);
    const bool pairs = model_ && (weights_.costPerNat > 0 || weights_.penaltyPerNat > 0);
    Lattice lattice = BuildLattice(dictionary_, codes, noBoundary, reading, pairs ? model_ : nullptr, user,
                                   number_ ? &*number_ : nullptr, &counters_, letters_ ? &*letters_ : nullptr, compounds_, compoundCost_,
                                   notation_, notationLevel_, notationCost_, unusualReadings_, unusualCost_, archaicCost_,
                                   alternations_ && alternationsOn_ ? &*alternations_ : nullptr);
    PenalizeJoinedStart(lattice, context, matrix_, startContent_, atSentenceStart_ ? startPenalty_ : 0,
                        atSentenceStart_ ? dependentStartPenalty_ : 0, &dependentParts_);
    if (edgeScorer_) {
        ScoreEdges(lattice, reading, context, dictionary_, matrix_, model_, weights_, *edgeScorer_, edgeContext_, edgeMargin_, edgeWeight_);
    }
    const auto searched = SearchPath(lattice, n, context, matrix_, model_, weights_, 0);
    return ExtractBestSentencesAStar(lattice, reading, count, searched.best, dictionary_, matrix_, model_, weights_,
                                     counters_);
}

std::vector<PhraseCandidate> JapaneseConverter::Words(std::wstring_view reading) const {
    std::vector<PhraseCandidate> words;
    if (reading.empty()) return words;
    const ReadingCodes codes = dictionary_.Encode(reading);
    const auto record = dictionary_.Find(ReadingCodesView(codes));
    if (!record) return words;
    dictionary_.ForEachWord(*record, [&](const DictionaryWord& word) {
        if (word.spellingCorrection) return;
        PhraseCandidate candidate{dictionary_.Surface(word, reading), word.cost, PhraseCandidate::Kind::Dictionary};
        candidate.rightId = word.right;
        if (std::none_of(words.begin(), words.end(), [&](const PhraseCandidate& c) { return c.text == candidate.text; })) {
            words.push_back(std::move(candidate));
        }
    });
    std::stable_sort(words.begin(), words.end(),
                     [](const PhraseCandidate& a, const PhraseCandidate& b) { return a.cost < b.cost; });
    return words;
}

std::optional<double> JapaneseConverter::PairFit(std::wstring_view before, std::wstring_view word) const {
    if (!model_ || before.empty() || word.empty()) return std::nullopt;
    for (std::size_t from = 0; from < before.size(); ++from) {
        const auto left = before.substr(from);
        if (!model_->LogCount(left)) continue;
        return model_->PairPmi(LanguageModel::PairStart(left), word);
    }
    return std::nullopt;
}

bool JapaneseConverter::LoadDependentParts(const std::filesystem::path& file, std::int64_t penalty) {
    dependentParts_.clear();
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        const auto id = static_cast<std::size_t>(std::strtoul(line.c_str(), nullptr, 10));
        if (id >= 1 << 16) continue;
        if (id >= dependentParts_.size()) dependentParts_.resize(id + 1, false);
        dependentParts_[id] = true;
    }
    dependentStartPenalty_ = dependentParts_.empty() ? 0 : penalty;
    return !dependentParts_.empty();
}

std::optional<double> JapaneseConverter::WordCount(std::wstring_view text) const {
    if (!model_ || text.empty()) return std::nullopt;
    return model_->LogCount(text);
}

std::size_t JapaneseConverter::KnownLength(std::wstring_view text) const {
    if (!model_) return 0;
    constexpr std::size_t kLongest = 8;
    for (std::size_t length = std::min(kLongest, text.size()); length > 0; --length) {
        if (model_->LogCount(text.substr(0, length))) return length;
    }
    return 0;
}

std::optional<double> JapaneseConverter::TopicTie(std::wstring_view text, std::span<const std::wstring> others) const {
    if (!model_ || text.empty()) return std::nullopt;
    const auto content = [](wchar_t c) {
        return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005 || (c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC;
    };
    std::size_t stem = 0;
    while (stem < text.size() && content(text[stem])) ++stem;
    if (stem == 0) return std::nullopt;
    std::size_t kana = stem;
    while (kana < text.size() && kana - stem < 3 && text[kana] >= 0x3041 && text[kana] <= 0x3093) ++kana;
    // As written, the stem alone, and the dictionary forms its kana may be
    // of (売っ: 売る, 売う, 売つ...; 食べ: 食べる).
    std::vector<std::wstring> forms{std::wstring(text.substr(0, kana)), std::wstring(text.substr(0, stem))};
    // And the words a longer run starts with (館長考案: 館長).
    for (std::size_t length = 2; length < stem; ++length) forms.push_back(std::wstring(text.substr(0, length)));
    for (const wchar_t* ending : {L"る", L"う", L"つ", L"く", L"ぐ", L"す", L"む", L"ぶ", L"ぬ", L"い", L"しい"}) {
        forms.push_back(std::wstring(text.substr(0, stem)) + ending);
        if (kana > stem) forms.push_back(std::wstring(text.substr(0, stem + 1)) + ending);
    }
    // The others as written, and a compound the model does not know as its
    // last word it knows (オープンカー: カー), as conversion reads them.
    std::vector<std::wstring> words(others.begin(), others.end());
    for (const auto& other : others) {
        if (model_->LogCount(other)) continue;
        for (std::size_t from = 1; from + 2 <= other.size(); ++from) {
            std::wstring tail = other.substr(from);
            if (model_->LogCount(tail)) {
                words.push_back(std::move(tail));
                break;
            }
        }
    }
    if (std::none_of(forms.begin(), forms.end(), [&](const std::wstring& form) { return model_->LogCount(form).has_value(); })) {
        return std::nullopt;
    }
    double strongest = 0.0;
    for (const auto& form : forms) {
        for (const auto& other : words) {
            if (other == form) continue;
            if (const auto tie = model_->Topic(form, other)) strongest = std::max(strongest, *tie);
        }
    }
    return strongest;
}

bool JapaneseConverter::IsWord(std::wstring_view reading) const {
    if (reading.empty()) return false;
    bool found = false;
    dictionary_.CommonPrefixSearch(dictionary_.Encode(reading), [&](std::size_t length, std::uint32_t) {
        found = found || length == reading.size();
    });
    return found;
}

std::optional<std::int64_t> JapaneseConverter::Cost(std::wstring_view reading, std::uint16_t context,
                                                   const JapaneseUserDictionary* user) const {
    const std::size_t n = reading.size();
    if (n == 0) return std::nullopt;
    const ReadingCodes codes = dictionary_.Encode(reading);
    const std::vector<bool> noBoundary(n + 1, false);
    const bool pairs = model_ && (weights_.costPerNat > 0 || weights_.penaltyPerNat > 0);
    Lattice lattice = BuildLattice(dictionary_, codes, noBoundary, reading, pairs ? model_ : nullptr, user,
                                         number_ ? &*number_ : nullptr, &counters_, letters_ ? &*letters_ : nullptr, compounds_, compoundCost_,
                                         notation_, notationLevel_, notationCost_, unusualReadings_, unusualCost_, archaicCost_,
                                         alternations_ && alternationsOn_ ? &*alternations_ : nullptr);
    const auto searched = SearchPath(lattice, n, context, matrix_, model_, weights_);
    if (searched.path.empty()) return std::nullopt;
    return searched.cost;
}

JapaneseConverter::LatticeExport JapaneseConverter::ExportLattice(std::wstring_view reading, std::uint16_t context) const {
    LatticeExport exported;
    const std::size_t n = reading.size();
    if (n == 0) return exported;
    const ReadingCodes codes = dictionary_.Encode(reading);
    const std::vector<bool> noBoundary(n + 1, false);
    const bool pairs = model_ && (weights_.costPerNat > 0 || weights_.penaltyPerNat > 0);
    const Lattice lattice = BuildLattice(dictionary_, codes, noBoundary, reading, pairs ? model_ : nullptr, nullptr,
                                         number_ ? &*number_ : nullptr, &counters_, letters_ ? &*letters_ : nullptr, compounds_, compoundCost_,
                                         notation_, notationLevel_, notationCost_, unusualReadings_, unusualCost_, archaicCost_,
                                         alternations_ && alternationsOn_ ? &*alternations_ : nullptr);
    exported.words.reserve(lattice.nodes.size());
    for (const Node& node : lattice.nodes) {
        exported.words.push_back({node.begin, node.end, node.left, node.right, node.cost, node.known,
                                  NodeText(dictionary_, node, reading)});
    }
    for (std::size_t i = 1; i < n; ++i) {
        for (const int k : lattice.beginningAt[i]) {
            for (const int p : lattice.endingAt[i]) {
                const std::int64_t cost = -PairBonus(pairs ? model_ : nullptr, weights_, lattice.nodes[p], lattice.nodes[k]) -
                                          CompoundBonus(lattice, lattice.nodes[p], lattice.nodes[k]);
                if (cost != 0) exported.joins.push_back({p, k, cost});
            }
        }
    }
    auto searched = SearchPath(lattice, n, context, matrix_, pairs ? model_ : nullptr, weights_);
    exported.best = std::move(searched.path);
    exported.bestCost = searched.cost;
    return exported;
}

std::optional<PhraseCandidate> JapaneseConverter::Best(std::wstring_view reading, std::uint16_t context,
                                                      const JapaneseUserDictionary* user) const {
    BestScratch scratch;
    return Best(reading, context, user, scratch);
}

std::optional<PhraseCandidate> JapaneseConverter::Best(std::wstring_view reading, std::uint16_t context,
                                                      const JapaneseUserDictionary* user, BestScratch& scratch,
                                                      bool coreOnly) const {
    const std::size_t n = reading.size();
    if (n == 0) return std::nullopt;
    dictionary_.EncodeInto(reading, scratch.codes);
    scratch.noBoundary.assign(n + 1, false);
    // Quick on purpose: the language model, compound bonuses and unknown
    // character nodes are left out (Best uses known/user words with connection
    // + node costs only).
    Lattice lattice = BuildLattice(dictionary_, scratch.codes, scratch.noBoundary, reading, nullptr, user,
                                   number_ ? &*number_ : nullptr, &counters_, letters_ ? &*letters_ : nullptr, nullptr, 0,
                                   notation_, notationLevel_, notationCost_, unusualReadings_, unusualCost_, archaicCost_,
                                   alternations_ && alternationsOn_ ? &*alternations_ : nullptr, coreOnly,
                                   /*includeUnknown=*/false);
    const auto& nodes = lattice.nodes;
    scratch.best.assign(nodes.size(), kInfinity);
    scratch.previous.assign(nodes.size(), -1);
    std::size_t maxReach = 0;
    for (const int k : lattice.beginningAt[0]) {
        const Node& node = nodes[k];
        if (!node.known && !node.user) continue;
        scratch.best[k] = node.cost + matrix_.Cost(context, node.left);
        if (node.end > maxReach) maxReach = node.end;
    }
    if (maxReach == 0) return std::nullopt;
    // Because Best() has no language-model pair terms, transitions depend only
    // on (nodes[p].right, nodes[k].left). Collapse endingAt[i] by rightId,
    // prune dominated predecessors, and scan connection.bin row-by-row.
    const std::uint32_t matrixDim = matrix_.Size();
    const std::size_t matrixSize = std::max<std::size_t>(matrixDim, static_cast<std::size_t>(dictionary_.UnknownId()) + 1);
    const std::int64_t maxConnCost = matrix_.MaxInBoundsCost();
    const int connScale = matrix_.Scale();
    if (scratch.rightGen.size() < matrixSize || scratch.gen > 0xFFFF0000u) {
        scratch.rightGen.assign(matrixSize, 0);
        scratch.leftGen.assign(matrixSize, 0);
        scratch.rightSlot.assign(matrixSize, 0);
        scratch.leftBestCost.assign(matrixSize, kInfinity);
        scratch.leftBestPrev.assign(matrixSize, -1);
        scratch.gen = 0;
    }
    auto& best = scratch.best;
    auto& previous = scratch.previous;
    auto& bestRight = scratch.bestRight;
    auto& rightGen = scratch.rightGen;
    auto& leftGen = scratch.leftGen;
    auto& rightSlot = scratch.rightSlot;
    auto& leftBestCost = scratch.leftBestCost;
    auto& leftBestPrev = scratch.leftBestPrev;
    auto& uniqueLefts = scratch.uniqueLefts;
    auto& gen = scratch.gen;
    for (std::size_t i = 1; i < n; ++i) {
        if (i > maxReach) return std::nullopt;
        if (lattice.beginningAt[i].empty() || lattice.endingAt[i].empty()) continue;
        bestRight.clear();
        ++gen;
        std::int64_t minInBounds = kInfinity;
        for (const int p : lattice.endingAt[i]) {
            const std::int64_t bp = best[p];
            if (bp >= kInfinity) continue;
            const std::uint16_t r = nodes[p].right;
            if (r < matrixDim && bp < minInBounds) minInBounds = bp;
            if (r < matrixSize) {
                if (rightGen[r] == gen) {
                    auto& e = bestRight[rightSlot[r]];
                    if (bp < e.cost) {
                        e.cost = bp;
                        e.node = p;
                    }
                } else {
                    rightGen[r] = gen;
                    rightSlot[r] = static_cast<std::uint32_t>(bestRight.size());
                    bestRight.push_back({r, bp, p});
                }
            } else {
                bool found = false;
                for (auto& e : bestRight) {
                    if (e.right == r) {
                        if (bp < e.cost) {
                            e.cost = bp;
                            e.node = p;
                        }
                        found = true;
                        break;
                    }
                }
                if (!found) bestRight.push_back({r, bp, p});
            }
        }
        if (bestRight.empty()) continue;
        const bool hasOobRight =
            std::any_of(bestRight.begin(), bestRight.end(), [&](const BestScratch::BestRight& e) { return e.right >= matrixDim; });
        if (minInBounds < kInfinity && !hasOobRight) {
            const std::int64_t cutoff = minInBounds + maxConnCost;
            std::size_t write = 0;
            for (std::size_t ri = 0; ri < bestRight.size(); ++ri) {
                if (bestRight[ri].cost <= cutoff) bestRight[write++] = bestRight[ri];
            }
            bestRight.resize(write);
        }
        ++gen;
        uniqueLefts.clear();
        bool anyOobLeft = false;
        for (const int k : lattice.beginningAt[i]) {
            const Node& node = nodes[k];
            if (!node.known && !node.user) continue;
            if (node.left < matrixDim) {
                if (leftGen[node.left] != gen) {
                    leftGen[node.left] = gen;
                    leftBestCost[node.left] = kInfinity;
                    leftBestPrev[node.left] = -1;
                    uniqueLefts.push_back(node.left);
                }
            } else {
                anyOobLeft = true;
            }
        }
        if (!uniqueLefts.empty()) {
            for (const auto& e : bestRight) {
                if (const std::uint8_t* row = matrix_.CostRow(e.right)) {
                    const std::int64_t base = e.cost;
                    for (const std::uint16_t left : uniqueLefts) {
                        const std::int64_t c = base + static_cast<std::int64_t>(row[left]) * connScale;
                        if (c < leftBestCost[left]) {
                            leftBestCost[left] = c;
                            leftBestPrev[left] = e.node;
                        }
                    }
                } else {
                    const std::int64_t c = e.cost + ConnectionMatrix::kUnknownCost;
                    for (const std::uint16_t left : uniqueLefts) {
                        if (c < leftBestCost[left]) {
                            leftBestCost[left] = c;
                            leftBestPrev[left] = e.node;
                        }
                    }
                }
            }
        }
        std::int64_t oobBest = kInfinity;
        int oobPrev = -1;
        if (anyOobLeft) {
            for (const auto& e : bestRight) {
                const std::int64_t c = e.cost + ConnectionMatrix::kUnknownCost;
                if (c < oobBest) {
                    oobBest = c;
                    oobPrev = e.node;
                }
            }
        }
        for (const int k : lattice.beginningAt[i]) {
            const Node& node = nodes[k];
            if (!node.known && !node.user) continue;
            const std::int64_t inBest = node.left < matrixDim ? leftBestCost[node.left] : oobBest;
            const int inPrev = node.left < matrixDim ? leftBestPrev[node.left] : oobPrev;
            if (inBest < kInfinity) {
                best[k] = inBest + node.cost;
                previous[k] = inPrev;
                if (node.end > maxReach) maxReach = node.end;
            }
        }
    }
    int last = -1;
    std::int64_t lastCost = kInfinity;
    for (const int p : lattice.endingAt[n]) {
        if (best[p] >= kInfinity) continue;
        const std::int64_t cost = best[p] + matrix_.Cost(nodes[p].right, 0);
        if (cost < lastCost) {
            lastCost = cost;
            last = p;
        }
    }
    if (last < 0) return std::nullopt;
    std::vector<int> path;
    for (int k = last; k >= 0; k = previous[k]) path.push_back(k);
    PhraseCandidate result{{}, lastCost, PhraseCandidate::Kind::Dictionary, false};
    result.rightId = nodes[last].right;
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        const Node& node = nodes[*it];
        result.text += node.user ? node.text
                                 : dictionary_.Surface(node.word, node.read.empty()
                                                                      ? reading.substr(node.begin, node.end - node.begin)
                                                                      : std::wstring_view(node.read));
        result.spellingCorrection = result.spellingCorrection || node.word.spellingCorrection;
    }
    // A text the user never wants for this reading is not the likeliest.
    if (user && user->Suppresses(reading, result.text)) return std::nullopt;
    return result;
}

std::vector<Prediction> JapaneseConverter::Predict(std::wstring_view reading, std::size_t limit,
                                                  const JapaneseUserDictionary* user, bool includeExact) const {
    // Always scan the core dictionary's prefix range (ranges[0]) so common
    // 2-kana prefixes (あり, かく, かい, きょ, あし, いま, ...) never drop to
    // empty just because optional extension packs (Wikimedia/names/places)
    // expand the total key count past the added-pack budget.
    constexpr std::uint32_t kMaxCoreKeys = 16000;
    constexpr std::uint32_t kMaxAddedKeys = 4000;
    constexpr std::size_t kWordsPerRecord = 4;
    std::vector<Prediction> predictions;
    if (reading.empty() || limit == 0) return predictions;
    if (user) {
        for (const auto* entry : user->StartingWith(reading)) {
            if (predictions.size() >= limit) break;
            predictions.push_back({entry->reading, entry->surface, entry->cost});
        }
    }
    const ReadingCodes codes = dictionary_.Encode(reading);
    auto ranges = dictionary_.PrefixRanges(codes);
    if (!ranges.empty()) {
        // Keep core range (ranges[0]) up to kMaxCoreKeys; include added packs
        // only while the cumulative added key count stays within kMaxAddedKeys.
        const auto coreSize = ranges[0].second - ranges[0].first;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> kept;
        if (coreSize <= kMaxCoreKeys) kept.push_back(ranges[0]);
        std::size_t addedKeys = 0;
        for (std::size_t r = 1; r < ranges.size(); ++r) {
            const std::size_t count = ranges[r].second - ranges[r].first;
            if (addedKeys + count <= kMaxAddedKeys) {
                kept.push_back(ranges[r]);
                addedKeys += count;
            }
        }
        ranges = std::move(kept);
    }

    struct Found {
        std::int64_t cost;
        std::uint32_t record;
        DictionaryWord word;
    };
    std::vector<Found> found;
    for (const auto& [first, end] : ranges) {
        for (std::uint32_t record = first; record < end; ++record) {
            // Rank by standalone cost (BOS -> word -> EOS) across the top few
            // words of each record so complete standalone words (よろしく,
            // データ, 楽しい) naturally outrank bound stems (よろしゅう,
            // よろしから, でーし, 楽し) whose raw word cost happens to be low.
            bool hasBest = false;
            std::int64_t bestCost = 0;
            DictionaryWord bestWord{};
            std::size_t seenWords = 0;
            dictionary_.ForEachStoredWord(record, [&](const DictionaryWord& word) {
                if (word.spellingCorrection) return true;
                const std::int64_t standalone = static_cast<std::int64_t>(word.cost) +
                                                static_cast<std::int64_t>(matrix_.Cost(0, word.left)) +
                                                static_cast<std::int64_t>(matrix_.Cost(word.right, 0));
                if (!hasBest || standalone < bestCost) {
                    hasBest = true;
                    bestCost = standalone;
                    bestWord = word;
                }
                return ++seenWords < kWordsPerRecord;
            });
            if (hasBest) found.push_back({bestCost, record, bestWord});
        }
    }
    // Sort by cost incrementally before decoding strings so we only materialize
    // KeyText/Surface for the cheapest candidates instead of all 2,000 hits.
    // Preserves identical filtering (dropping けれ/かろ/っ/ゃ endings) and order.
    const auto cheaper = [](const Found& a, const Found& b) { return a.cost < b.cost; };
    const auto incompleteEnding = [](std::wstring_view text) {
        return text.ends_with(L"けれ") || text.ends_with(L"かろ") || text.ends_with(L"っ") || text.ends_with(L"ゃ");
    };
    std::size_t cursor = 0;
    std::size_t batch = std::min(found.size(), std::max<std::size_t>(limit * 8, 32));
    while (cursor < found.size() && predictions.size() < limit * 2) {
        const std::size_t nextEnd = std::min(found.size(), cursor + batch);
        if (nextEnd < found.size()) {
            std::partial_sort(found.begin() + static_cast<std::ptrdiff_t>(cursor),
                              found.begin() + static_cast<std::ptrdiff_t>(nextEnd), found.end(), cheaper);
        } else {
            std::sort(found.begin() + static_cast<std::ptrdiff_t>(cursor), found.end(), cheaper);
        }
        for (std::size_t idx = cursor; idx < nextEnd; ++idx) {
            const auto& item = found[idx];
            std::wstring key = dictionary_.KeyText(item.record);
            if (includeExact ? key.size() < reading.size() : key.size() <= reading.size()) continue;
            std::wstring text = dictionary_.Surface(item.word, key);
            if (incompleteEnding(text)) continue;
            if (user && user->Suppresses(key, text)) continue;
            const bool seen = std::any_of(predictions.begin(), predictions.end(),
                                          [&](const Prediction& p) { return p.text == text; });
            if (seen) continue;
            // Twice as many, for the other endings to go after (below).
            if (predictions.size() >= limit * 2) break;
            predictions.push_back({std::move(key), std::move(text), item.cost});
        }
        cursor = nextEnd;
        batch *= 2;
    }
    // Other endings of a word already there (借りたかっ, 借りたく after
    // 借りたい) come after the other words.
    {
        const auto stem = [](const std::wstring& text) {
            std::size_t end = text.size();
            while (end > 0 && ((text[end - 1] >= L'\x3041' && text[end - 1] <= L'\x3096') || text[end - 1] == L'ー')) --end;
            return end == 0 ? text : text.substr(0, end);
        };
        // Of each word, the ending a sentence can stop on (面白い, not
        // 面白かっ) stays where the word's first ending was.
        constexpr std::wstring_view kFinal = L"うくすつぬふむゆるぐずぶぷい";
        const auto final = [&](const std::wstring& text) {
            return !text.empty() && kFinal.find(text.back()) != std::wstring_view::npos;
        };
        std::vector<std::wstring> stems(predictions.size());
        for (std::size_t i = 0; i < predictions.size(); ++i) stems[i] = stem(predictions[i].text);
        std::vector<bool> front(predictions.size(), false);
        for (std::size_t i = 0; i < predictions.size(); ++i) {
            if (stems[i] == predictions[i].text) {
                front[i] = true;
                continue;
            }
            const auto seen = [&](std::size_t j) { return stems[j] == stems[i]; };
            bool earlier = false;
            for (std::size_t j = 0; j < i && !earlier; ++j) earlier = seen(j);
            if (earlier) continue;
            // The word's first: it or a later ending of it that can stop.
            std::size_t pick = i;
            for (std::size_t j = i; j < predictions.size(); ++j) {
                if (seen(j) && final(predictions[j].text)) {
                    pick = j;
                    break;
                }
            }
            if (pick != i) {
                std::swap(predictions[i], predictions[pick]);
                std::swap(stems[i], stems[pick]);
            }
            front[i] = true;
        }
        std::vector<Prediction> first, later;
        for (std::size_t i = 0; i < predictions.size(); ++i) (front[i] ? first : later).push_back(std::move(predictions[i]));
        first.insert(first.end(), std::make_move_iterator(later.begin()), std::make_move_iterator(later.end()));
        predictions = std::move(first);
        if (predictions.size() > limit) predictions.resize(limit);
    }
    // The words only to offer come second.
    if (user) {
        std::size_t at = std::min<std::size_t>(1, predictions.size());
        for (const auto* entry : user->StartingWith(reading, true)) {
            const auto existing = std::find_if(predictions.begin(), predictions.end(),
                                               [&](const Prediction& p) { return p.text == entry->surface; });
            if (existing != predictions.end() && static_cast<std::size_t>(existing - predictions.begin()) < at) continue;
            if (existing != predictions.end()) predictions.erase(existing);
            predictions.insert(predictions.begin() + static_cast<std::ptrdiff_t>(at++),
                               {entry->reading, entry->surface, entry->cost});
        }
        if (predictions.size() > limit) predictions.resize(limit);
    }
    return predictions;
}

bool JapaneseConverter::CanWrite(std::wstring_view reading, std::wstring_view text) const {
    return Align(reading, text).has_value();
}

std::optional<std::vector<std::pair<std::size_t, std::size_t>>> JapaneseConverter::Align(std::wstring_view reading,
                                                                                         std::wstring_view text) const {
    const std::size_t n = reading.size();
    const std::size_t m = text.size();
    if (n == 0 || m == 0 || n > 256 || m > 256) return std::nullopt;
    // The words that can start at each place in the reading, as written.
    const ReadingCodes codes = dictionary_.Encode(reading);
    std::vector<std::vector<std::pair<std::size_t, std::wstring>>> words(n);
    for (std::size_t at = 0; at < n && at < codes.size(); ++at) {
        dictionary_.CommonPrefixSearch(ReadingCodesView(codes).substr(at), [&](std::size_t length, std::uint32_t record) {
            if (at + length > n) return;
            const auto part = reading.substr(at, length);
            dictionary_.ForEachWord(record, [&](const DictionaryWord& word) {
                if (!word.spellingCorrection) words[at].emplace_back(length, dictionary_.Surface(word, part));
            });
        });
    }
    const auto same = [](wchar_t written, wchar_t read) {
        if (written == read) return true;
        // Katakana for hiragana, wide for narrow letters and digits.
        if (written >= 0x30A1 && written <= 0x30F6 && written - 0x60 == read) return true;
        if (written >= 0xFF01 && written <= 0xFF5E && written - 0xFEE0 == read) return true;
        if (read >= 0xFF01 && read <= 0xFF5E && read - 0xFEE0 == written) return true;
        return false;
    };
    // Places reached: (reading, text), breadth first, each with the place
    // it was reached from.
    constexpr std::size_t kNone = static_cast<std::size_t>(-1);
    std::vector<std::size_t> from((n + 1) * (m + 1), kNone);
    std::vector<std::pair<std::size_t, std::size_t>> queue{{0, 0}};
    from[0] = 0;
    for (std::size_t q = 0; q < queue.size(); ++q) {
        const auto [i, j] = queue[q];
        if (i == n && j == m) {
            // Back from the end: the places passed, first to last.
            std::vector<std::pair<std::size_t, std::size_t>> places{{n, m}};
            for (std::size_t at = n * (m + 1) + m; at != 0;) {
                at = from[at];
                places.emplace_back(at / (m + 1), at % (m + 1));
            }
            std::reverse(places.begin(), places.end());
            return places;
        }
        if (i == n || j == m) continue;
        const auto reach = [&](std::size_t ni, std::size_t nj) {
            const std::size_t at = ni * (m + 1) + nj;
            if (from[at] == kNone) {
                from[at] = i * (m + 1) + j;
                queue.emplace_back(ni, nj);
            }
        };
        if (same(text[j], reading[i])) reach(i + 1, j + 1);
        for (const auto& [length, surface] : words[i]) {
            if (!surface.empty() && text.substr(j).starts_with(surface)) reach(i + length, j + surface.size());
        }
    }
    return std::nullopt;
}

std::optional<ReadingGuess> JapaneseConverter::ReadingOf(std::wstring_view text, bool endOfSentence) const {
    const std::size_t n = text.size();
    if (n == 0 || n > 256) return std::nullopt;
    struct Word {
        std::size_t length;
        std::wstring reading;
        std::uint16_t left;
        std::uint16_t right;
        std::int64_t cost;
    };
    std::vector<std::vector<Word>> words(n);
    std::vector<bool> present(0x10000, false);
    bool written = false;
    for (const wchar_t c : text) {
        present[static_cast<std::uint16_t>(c)] = true;
        written = written || !IsKanaChar(c);
    }
    // Words written with kanji: one pass over the dictionary.
    if (written) {
        for (std::uint32_t record = 0; record < dictionary_.KeyCount(); ++record) {
            std::wstring reading;
            dictionary_.ForEachStoredWord(record, [&](const DictionaryWord& word) {
                if (word.spellingCorrection) return true;
                const std::size_t length = dictionary_.PoolSurfaceLength(word);
                if (length == 0 || length > n) return true;
                const wchar_t first = dictionary_.PoolSurfaceChar(word, 0);
                if (!present[static_cast<std::uint16_t>(first)]) return true;
                for (std::size_t at = 0; at + length <= n; ++at) {
                    if (text[at] != first) continue;
                    std::size_t i = 1;
                    while (i < length && text[at + i] == dictionary_.PoolSurfaceChar(word, i)) ++i;
                    if (i < length) continue;
                    if (reading.empty()) reading = dictionary_.KeyText(record);
                    if (reading.empty()) return false;
                    words[at].push_back({length, reading, word.left, word.right, word.cost});
                }
                return true;
            });
        }
    }
    // Words written in kana: looked up by their reading.
    const std::wstring hiragana = ToHiragana(text);
    const ReadingCodes codes = dictionary_.Encode(hiragana);
    for (std::size_t at = 0; at < n; ++at) {
        if (!IsKanaChar(text[at])) continue;
        dictionary_.CommonPrefixSearch(ReadingCodesView(codes).substr(at), [&](std::size_t length, std::uint32_t record) {
            if (at + length > n) return;
            const std::wstring_view written(text.data() + at, length);
            const std::wstring reading = hiragana.substr(at, length);
            dictionary_.ForEachWord(record, [&](const DictionaryWord& word) {
                if (word.spellingCorrection || word.surface == DictionaryWord::Surface::Pool) return;
                if (dictionary_.Surface(word, reading) != written) return;
                words[at].push_back({length, reading, word.left, word.right, word.cost});
            });
        });
    }
    // Anything else reads as itself, at a price.
    constexpr std::int64_t kUnknownKana = 6000;
    constexpr std::int64_t kUnknownOther = 12000;
    for (std::size_t at = 0; at < n; ++at) {
        const wchar_t c = text[at];
        if (IsIdeograph(c)) continue;
        words[at].push_back({1, IsKanaChar(c) ? ToHiragana(std::wstring(1, c)) : std::wstring(1, c),
                             dictionary_.UnknownId(), dictionary_.UnknownId(),
                             IsKanaChar(c) ? kUnknownKana : kUnknownOther});
    }
    // The cheapest path, with the words' connection costs.
    struct State {
        std::int64_t cost;
        std::size_t from;     // position the word starts at
        std::uint16_t prior;  // right id before it
        std::size_t word;     // index in words[from]
    };
    std::vector<std::map<std::uint16_t, State>> best(n + 1);
    best[0][0] = {0, 0, 0, 0};
    for (std::size_t at = 0; at < n; ++at) {
        for (const auto& [right, state] : best[at]) {
            for (std::size_t w = 0; w < words[at].size(); ++w) {
                const auto& word = words[at][w];
                const std::int64_t cost = state.cost + matrix_.Cost(right, word.left) + word.cost;
                auto& slot = best[at + word.length];
                const auto found = slot.find(word.right);
                if (found == slot.end() || cost < found->second.cost) slot[word.right] = {cost, at, right, w};
            }
        }
    }
    if (best[n].empty()) return std::nullopt;
    std::uint16_t right = 0;
    std::int64_t total = std::numeric_limits<std::int64_t>::max();
    for (const auto& [id, state] : best[n]) {
        const std::int64_t cost = endOfSentence ? (state.cost + matrix_.Cost(id, 0)) : state.cost;
        if (cost < total) {
            total = cost;
            right = id;
        }
    }
    const std::uint16_t lastRight = right;
    std::vector<const Word*> path;
    for (std::size_t at = n; at > 0;) {
        const State& state = best[at].at(right);
        path.push_back(&words[state.from][state.word]);
        right = state.prior;
        at = state.from;
    }
    std::reverse(path.begin(), path.end());
    ReadingGuess guess;
    for (const auto* word : path) {
        guess.reading += word->reading;
        guess.pieces.emplace_back(word->length, word->reading.size());
    }
    guess.right = lastRight == dictionary_.UnknownId() ? 0 : lastRight;
    return guess;
}

}  // namespace tekito::japanese
