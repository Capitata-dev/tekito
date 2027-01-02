#include "Attribution/ChunkJudge.h"

#include "English/EnglishSpelling.h"
#include "Japanese/Romaji/RomajiReader.h"
#include "Japanese/Conversion/JapaneseConverter.h"
#include "Japanese/Conversion/EnglishTies.h"
#include "Japanese/Text/KanaText.h"
#include "Japanese/Text/Particles.h"
#include "Japanese/Slips/KeyConverter.h"
#include "Attribution/LetterOdds.h"
#include "Japanese/Dictionary/Loanwords.h"
#include "Japanese/Text/WrittenForms.h"
#include "English/RankingData.h"
#include "English/RunTogether.h"
#include "Foundation/KeyboardGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <limits>
#include <map>

namespace tekito::japanese {

bool ChunkJudge::MayStartEnglishWord(std::wstring_view keys) const noexcept {
    constexpr double kCommon = 3.5;
    return english_.CommonWordStartsWith(keys, kCommon);
}

bool ChunkJudge::EverydayJapanese(std::wstring_view keys) const {
    std::wstring kana;
    for (const auto& token : ReadRomaji(table_, keys)) {
        if (token.leftover) return false;
        kana += token.kana;
    }
    if (kana.empty() || !converter_.IsWord(kana)) return false;
    const auto best = converter_.Best(kana);
    return best && best->cost < thresholds_.everydayPerKana * static_cast<std::int64_t>(kana.size());
}

namespace {

// A chunk this close to either language (|ln odds| below) reads both ways:
// both are offered, and what the user picks is learned.
constexpr double kEitherMargin = 4.0;

// How sure a weighed chunk is, from the ln odds of the language taken
// against the other: Unknown when neither language reads it (romaji does
// not, nor a slip correction; no English word, name, spelling or English
// letters), Undecided when close.
ChunkJudge::Verdict VerdictOf(const ChunkJudge::Evidence& e, bool english, double margin) {
    const bool japanese = e.readable || e.slipMakesJapanese;
    const bool englishSide = e.englishScore > 0 || e.name || e.ownForm || e.spelledAsWord || e.letterOdds > 0;
    if (!japanese && !englishSide) return ChunkJudge::Verdict::Unknown;
    if (std::abs(margin) < kEitherMargin) return ChunkJudge::Verdict::Undecided;
    return english ? ChunkJudge::Verdict::English : ChunkJudge::Verdict::Japanese;
}
// English before with a word this common (log10: is, the, a) is English
// grammar.
constexpr double kGrammarWord = 5.9;
// The phrase pack keeps each count plus one (scores of 10 log10(count +
// 1)): the counts as seen.
PhraseCounts Seen(PhraseCounts counts) noexcept {
    counts.pair = std::max(0.0, counts.pair - 1.0);
    counts.total = std::max(0.0, counts.total - counts.kinds);
    return counts;
}
// What it costs (nats) to take a chunk already shown as the other
// language: the sentence after it must make that this much likelier.
constexpr double kShownChunk = 1.5;

// A step of the whole sentence's likeliest languages (JudgeSentence): the
// cost so far (-ln p), the state before, and the chunk's language.
constexpr double kNoPath = std::numeric_limits<double>::infinity();
struct SentenceStep {
    double cost{kNoPath};
    int from{-1};
    bool english{false};
};

// The particle two keys are one slip from: a neighboring key, or the two
// swapped (dr: de, ow: wo).
std::wstring_view SlipOfParticle(std::wstring_view keys) {
    if (keys.size() != 2) return {};
    for (const auto& row : Particles()) {
        const auto particle = row.typed;
        if (!row.Has(ParticleRole::AfterEnglish) || particle.size() != 2) continue;
        const bool swapped = keys[0] == particle[1] && keys[1] == particle[0];
        const bool first = keys[0] == particle[0] && AreQwertyNeighbors(keys[1], particle[1]);
        const bool second = keys[1] == particle[1] && AreQwertyNeighbors(keys[0], particle[0]);
        if (swapped || first || second) return particle;
    }
    return {};
}

}  // namespace

std::wstring ChunkJudge::WordAsWritten(std::wstring_view word, bool inJapanese) const {
    // A name of its own (OK, GitHub); an acronym a name list has for a
    // common word only when written so (is, we, now: not IS, WE, NOW).
    if (forms_) {
        if (const auto form = OwnForm(word); form && (inJapanese || !form->japaneseOnly)) return form->written;
    }
    const std::wstring named = WrittenAs(word, inJapanese);
    const bool capitals = std::none_of(named.begin(), named.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
    if (capitals && english_.Score(word) >= thresholds_.knownWord) return std::wstring(word);
    return named;
}

std::wstring ChunkJudge::WrittenAs(std::wstring_view word, bool inJapanese) const {
    std::wstring lower(word);
    for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    if (forms_) {
        if (const auto form = OwnForm(lower); form && (inJapanese || !form->japaneseOnly)) return form->written;
    }
    if (names_) {
        if (const auto written = names_->WrittenAs(lower)) return *written;
        for (const auto& spelling : names_->ForEnglish(lower, 1)) {
            const bool capitals = std::any_of(spelling.english.begin() + 1, spelling.english.end(),
                                              [](wchar_t c) { return std::iswupper(c) != 0; });
            if (capitals) return spelling.english;
        }
    }
    return AsName(std::wstring(word), inJapanese);
}

std::wstring ChunkJudge::AsName(std::wstring written, bool inJapanese) const {
    if ((!englishNames_ && !productNames_) || written.size() < 2) return written;
    if (std::any_of(written.begin(), written.end(), [](wchar_t c) { return std::iswupper(c) != 0; })) return written;
    // A form of its own written so on purpose (docomo).
    if (forms_ && OwnForm(written)) return written;
    // A name in english-names with only its first letter a capital
    // (Whisky, Vercel) only when English writes it so too (Kindle) or
    // hardly uses it as a word (vercel; not whisky, 2.97).
    constexpr double kRareWord = 2.5;
    const auto titleOnly = [](const std::wstring& name) {
        return name.size() > 1 && std::iswupper(name.front()) != 0 &&
               std::none_of(name.begin() + 1, name.end(), [](wchar_t c) { return std::iswupper(c) != 0; });
    };
    for (const WrittenForms* names : {englishNames_, productNames_}) {
        if (!names) continue;
        const auto name = names->Find(written);
        if (!name || name->offered || (!inJapanese && name->japaneseOnly) ||
            std::none_of(name->written.begin(), name->written.end(), [](wchar_t c) { return std::iswupper(c) != 0; })) {
            continue;
        }
        if ((names == englishNames_ || !inJapanese) && titleOnly(name->written) && english_.Score(written) >= kRareWord &&
            !(names_ && names_->WrittenAs(written))) {
            continue;
        }
        return name->written;
    }
    return written;
}

std::optional<WrittenForms::Form> ChunkJudge::OwnForm(std::wstring_view lower) const {
    if (!forms_) return std::nullopt;
    auto form = forms_->Find(lower);
    if (form && form->offered) form.reset();
    return form;
}

std::optional<std::wstring> ChunkJudge::OfferedName(std::wstring_view keys) const {
    std::wstring lower(keys);
    for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    if (forms_) {
        if (const auto form = forms_->Find(lower); form && form->offered) return form->written;
    }
    for (const WrittenForms* names : {englishNames_, productNames_}) {
        if (!names) continue;
        if (const auto name = names->Find(lower); name && name->offered) return name->written;
    }
    return std::nullopt;
}

std::optional<std::wstring> ChunkJudge::Hyphenated(std::wstring_view keys) const {
    // A short part after one in capitals is in capitals too (USB-C).
    constexpr std::size_t kShortPart = 2;
    if (keys.find(L'-') != std::wstring_view::npos) return std::nullopt;
    for (std::size_t at = 1; at < keys.size(); ++at) {
        std::wstring first(keys.substr(0, at)), second(keys.substr(at));
        for (auto& c : first) c = static_cast<wchar_t>(std::towlower(c));
        for (auto& c : second) c = static_cast<wchar_t>(std::towlower(c));
        if (english_.Score(first + L'-' + second) < thresholds_.knownWord) continue;
        const auto written = [&](const std::wstring& part) {
            if (const auto form = forms_ ? OwnForm(part) : std::nullopt) return form->written;
            if (const auto named = names_ ? names_->WrittenAs(part) : std::nullopt) return *named;
            return part;
        };
        const auto head = written(first);
        auto tail = written(second);
        const bool capitals = std::none_of(head.begin(), head.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
        if (capitals && tail.size() <= kShortPart) {
            for (auto& c : tail) c = static_cast<wchar_t>(std::towupper(c));
        }
        return head + L'-' + tail;
    }
    return std::nullopt;
}

ChunkJudge::EnglishForm ChunkJudge::FormOf(std::wstring_view keys, double score, bool englishSoFar) const {
    EnglishForm form;
    form.written = std::wstring(keys);
    form.word = score >= thresholds_.knownWord;
    // A well-known name, and how it is written (github: GitHub).
    if (names_) {
        for (const auto& named : names_->ForEnglish(keys, 1)) {
            // Written with capitals inside (GitHub, API, iPhone), or very
            // well known (Google).
            const bool capitals = std::any_of(named.english.begin() + 1, named.english.end(),
                                              [](wchar_t c) { return std::iswupper(c) != 0; });
            form.name = capitals || named.score >= thresholds_.knownName;
            form.word = form.word || form.name;
            // A name English news does not write (Qiita) as the pack does.
            if (capitals && score <= 0.0) form.written = named.english;
        }
        // As English writes it: Google, but nice (Nice is a city too) and
        // it (not IT).
        if (const auto written = names_->WrittenAs(keys)) form.written = *written;
    }
    // Its own name (ram: RAM, nvidia: NVIDIA), over how a name list or
    // English writes it; a word that is plain English too (line, booth)
    // only outside an English sentence.
    if (forms_) {
        if (const auto own = OwnForm(keys); own && (!own->japaneseOnly || !englishSoFar)) {
            form.written = own->written;
            form.word = true;
            form.name = true;
            form.acronym = !own->japaneseOnly && std::none_of(own->written.begin(), own->written.end(),
                                                              [](wchar_t c) { return std::iswlower(c) != 0; });
        }
    }
    return form;
}

std::wstring ChunkJudge::SpelledEnglish(std::wstring_view keys, std::size_t englishBefore, bool japaneseInSentence,
                                        const EnglishSpelling* spelling, std::wstring_view before) const {
    const bool englishSoFar = englishBefore >= 2 || (englishBefore > 0 && !japaneseInSentence);
    const double score = english_.Score(keys);
    auto form = FormOf(keys, score, englishSoFar);
    // Keys that are no known word or name (including 4+ letter rare corpus typos
    // below knownWord that are not known names/acronyms, or ultra-common grammar
    // typos like teh/adn inside an English sentence): as English Auto puts them right.
    const bool spellCandidate = score < thresholds_.listedWord ||
                                (score < thresholds_.knownWord &&
                                 ((keys.size() >= 4 && AsName(std::wstring(keys), true) == keys) || englishSoFar));
    if (spelling && spellCandidate && !form.name) {
        if (const auto result = spelling->Spell(keys, before); result.corrected) {
            std::wstring lower = result.word;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            const double targetScore = english_.Score(lower);
            const bool grammarTypo = englishSoFar && targetScore >= kGrammarWord;
            const bool regularTypo =
                (score < thresholds_.listedWord || (keys.size() >= 4 && AsName(std::wstring(keys), true) == keys)) &&
                targetScore >= thresholds_.knownWord;
            if (grammarTypo || regularTypo) form.written = WrittenAs(result.word, !englishSoFar);
        }
    }
    return AsName(std::move(form.written), !englishSoFar);
}

ChunkJudge::Judgement ChunkJudge::Judge(std::wstring_view keys, std::size_t englishBefore,
                                        bool japaneseInSentence, const EnglishSpelling* spelling,
                                        std::wstring_view before, bool englishSentences, bool englishFirst) const {
    return JudgeKeeping(keys, englishBefore, japaneseInSentence, spelling, before, englishSentences, englishFirst, nullptr);
}

ChunkJudge::Judgement ChunkJudge::JudgeKeeping(std::wstring_view keys, std::size_t englishBefore,
                                               bool japaneseInSentence, const EnglishSpelling* spelling,
                                               std::wstring_view before, bool englishSentences, bool englishFirst,
                                               Evidence* gathered) const {
    auto judgement =
        JudgeLanguage(keys, englishBefore, japaneseInSentence, spelling, before, englishSentences, englishFirst, gathered);
    // Decided by a rule: sure.
    if (!judgement.weighed) judgement.verdict = judgement.english ? Verdict::English : Verdict::Japanese;
    // Among Japanese unless English so far makes an English sentence.
    const bool englishSoFar = englishBefore >= 2 || (englishBefore > 0 && !japaneseInSentence);
    if (judgement.english) judgement.written = AsName(std::move(judgement.written), !englishSoFar);
    return judgement;
}

ChunkJudge::Judgement ChunkJudge::JudgeLanguage(std::wstring_view keys, std::size_t englishBefore,
                                                bool japaneseInSentence, const EnglishSpelling* spelling,
                                                std::wstring_view before, bool englishSentences,
                                                bool englishFirst, Evidence* gathered) const {
    Judgement judgement;
    judgement.written = std::wstring(keys);
    // A word with a number after it (iphone15, gpt4): as the word is, with
    // the number kept.
    std::size_t digits = keys.size();
    while (digits > 0 && keys[digits - 1] >= L'0' && keys[digits - 1] <= L'9') --digits;
    if (digits > 0 && digits < keys.size()) {
        auto word = Judge(keys.substr(0, digits), englishBefore, japaneseInSentence, spelling, before, englishSentences,
                          englishFirst);
        word.written += keys.substr(digits);
        return word;
    }
    const bool letters = !keys.empty() && std::all_of(keys.begin(), keys.end(), [](wchar_t c) {
        return c >= L'a' && c <= L'z';
    });
    if (!letters) {
        // A contraction or possessive (don't, we're, tomorrow's): English
        // when it is a word, or the word before the apostrophe is.
        const auto apostrophe = keys.find(L'\'');
        const bool word = apostrophe != std::wstring_view::npos && apostrophe > 0 && apostrophe + 1 < keys.size() &&
                          std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return (c >= L'a' && c <= L'z') || c == L'\''; });
        if (word && (english_.Score(keys) >= thresholds_.listedWord ||
                     english_.Score(keys.substr(0, apostrophe)) >= thresholds_.knownWord)) {
            judgement.english = true;
            judgement.word = true;
            if (keys.starts_with(L"i'")) judgement.written[0] = L'I';
            return judgement;
        }
        // General lexical rule for ASCII tokens combining letters with non-kana
        // symbols (identifiers, paths, file names, handles, etc.): keep as
        // literal ASCII when it contains technical separators ('/', '\\', '_')
        // or mixes ASCII letters with other symbols in a way romaji cannot read
        // cleanly (while preserving romaji with punctuation like kyouha.ashita
        // and price tags like ringo@100).
        const bool printableAscii = !keys.empty() && std::all_of(keys.begin(), keys.end(), [](wchar_t c) {
            return c >= 0x21 && c <= 0x7E;
        });
        if (printableAscii) {
            bool hasAlpha = false;
            bool hasDigit = false;
            bool hasHyphen = false;
            bool hasTechSep = false;
            bool hasSentencePunct = false;
            bool hasOtherSymbol = false;
            for (std::size_t i = 0; i < keys.size(); ++i) {
                const wchar_t c = keys[i];
                if (c >= L'a' && c <= L'z') {
                    hasAlpha = true;
                } else if (c >= L'0' && c <= L'9') {
                    hasDigit = true;
                } else if (c == L'-') {
                    hasHyphen = true;
                } else if (c == L'/' || c == L'\\' || c == L'_') {
                    hasTechSep = true;
                } else if (c == L'@' && i + 1 < keys.size() && keys[i + 1] >= L'a' && keys[i + 1] <= L'z') {
                    hasTechSep = true;
                } else if (c == L',' || c == L'.' || c == L'!' || c == L'?') {
                    hasSentencePunct = true;
                } else if (c != L'\'') {
                    hasOtherSymbol = true;
                }
            }
            if (hasAlpha && hasTechSep) {
                judgement.english = true;
                judgement.word = true;
                return judgement;
            }
            if (hasAlpha && (hasOtherSymbol || hasSentencePunct || (hasHyphen && hasDigit))) {
                if (hasHyphen && hasDigit && forms_) {
                    if (const auto own = OwnForm(keys); own && !own->japaneseOnly) {
                        judgement.english = true;
                        judgement.word = true;
                        judgement.written = own->written;
                        return judgement;
                    }
                }
                // A run-together Japanese+English sentence containing clause
                // punctuation (e.g. "gijirokuhaslack...,gokakunin...") must
                // leave word=false so MixComposer::TakeChunk hands it to
                // RunTogetherEnglish() instead of committing literal ASCII.
                if (!hasOtherSymbol && hasSentencePunct && !(hasHyphen && hasDigit)) {
                    bool allMixedOrKana = true;
                    bool anySplit = false;
                    std::size_t segStart = 0;
                    while (segStart < keys.size() && allMixedOrKana) {
                        std::size_t segEnd = keys.find_first_of(L".,!?", segStart);
                        if (segEnd == std::wstring_view::npos) segEnd = keys.size();
                        if (segEnd > segStart) {
                            const auto seg = keys.substr(segStart, segEnd - segStart);
                            bool segKana = true;
                            for (const auto& token : ReadRomaji(table_, seg)) {
                                if (token.leftover) {
                                    segKana = false;
                                    break;
                                }
                            }
                            if (!segKana) {
                                if (Split(seg)) {
                                    anySplit = true;
                                } else {
                                    allMixedOrKana = false;
                                }
                            }
                        }
                        segStart = segEnd < keys.size() ? segEnd + 1 : keys.size();
                    }
                    if (allMixedOrKana && anySplit) {
                        judgement.english = true;
                        judgement.word = false;
                        return judgement;
                    }
                }
                bool readableParts = true;
                std::size_t segStart = 0;
                while (segStart < keys.size() && readableParts) {
                    while (segStart < keys.size() && !(keys[segStart] >= L'a' && keys[segStart] <= L'z')) ++segStart;
                    std::size_t segEnd = segStart;
                    while (segEnd < keys.size() && keys[segEnd] >= L'a' && keys[segEnd] <= L'z') ++segEnd;
                    if (segEnd > segStart) {
                        for (const auto& token : ReadRomaji(table_, keys.substr(segStart, segEnd - segStart))) {
                            if (token.leftover) {
                                readableParts = false;
                                break;
                            }
                        }
                    }
                    segStart = segEnd;
                }
                if (!readableParts) {
                    judgement.english = true;
                    judgement.word = true;
                    return judgement;
                }
            }
        }
        return judgement;
    }
    // A first letter typed twice (bbug): no Japanese starts with っ, so the
    // English word, when the rest is one.
    if (keys.size() >= 4 && keys[0] == keys[1] && std::wstring_view(L"aiueon").find(keys[0]) == std::wstring_view::npos) {
        auto rest = Judge(keys.substr(1), englishBefore, japaneseInSentence, spelling, before, englishSentences, englishFirst);
        if (rest.english && rest.word) return rest;
    }

    // How the keys read as romaji.
    std::wstring kana;
    bool readable = true;
    for (const auto& token : ReadRomaji(table_, keys)) {
        readable = readable && !token.leftover;
        kana += token.kana;
    }
    // Letters romaji uses only for small kana and ヴ (la, xtu, vi).
    bool rareLetters = false;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const wchar_t c = keys[i];
        rareLetters = rareLetters || c == L'l' || c == L'q' || c == L'x' || c == L'v' ||
                      (c == L'c' && (i + 1 == keys.size() || keys[i + 1] != L'h'));
    }
    const double score = english_.Score(keys);
    // Keys romaji cannot read that are a word English writes with a hyphen
    // (usbc: USB-C) are that word typed so: English as typed, not a slip
    // of another (HSBC); the hyphen is only offered (Hyphenated).
    if (!readable && score < thresholds_.listedWord && Hyphenated(keys)) {
        judgement.english = true;
        judgement.word = true;
        return judgement;
    }
    // As English writes it (github: GitHub, ram: RAM). An acronym of three
    // letters or more so named is English even when it reads as romaji
    // (uefi, not 上フィ).
    const bool englishSoFar = englishBefore >= 2 || (englishBefore > 0 && !japaneseInSentence);
    const auto form = FormOf(keys, score, englishSoFar);
    judgement.written = form.written;
    judgement.word = form.word;
    const bool name = form.name;
    if (form.acronym && keys.size() >= 3) {
        judgement.english = true;
        return judgement;
    }
    // An English sentence typed without spaces (seeyouonmonday,
    // pleasecheckthegithubpage): known words make up all of it, two or
    // more when romaji cannot read it, three or more when it reads as
    // Japanese only unnaturally; as typed, with the words spaced and a
    // capital to offer (Article 2, 5.3). Not a word
    // the list has (therapist is not the rapist). Japanese that
    // reads naturally stays, and so do English words run into Japanese
    // (meetingde, fixshitanode), which are split.
    constexpr std::size_t kSentenceLetters = 8;
    if (englishSentences && keys.size() >= kSentenceLetters && score < thresholds_.listedWord) {
        // Do not split a single common word with a 1-key typo (e.g. performace ->
        // performance, not "Perform ace").
        bool singleWordTypo = false;
        if (spelling) {
            if (const auto result = spelling->Spell(keys, before); result.corrected) {
                std::wstring lower = result.word;
                for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
                singleWordTypo = english_.Score(lower) >= thresholds_.commonWord;
            }
        }
        if (!singleWordTypo) {
            if (const auto words = EnglishWords(keys); words && words->size() >= (readable ? 3U : 2U) && !Split(keys)) {
                bool natural = false;
                if (readable && !kana.empty()) {
                    const auto cost = converter_.Cost(kana);
                    natural = cost && *cost < thresholds_.costPerKana * static_cast<std::int64_t>(kana.size());
                }
                if (!natural) {
                    judgement.english = true;
                    judgement.word = true;
                    judgement.written = std::wstring(keys);
                    for (const auto& word : *words) judgement.spaced += (judgement.spaced.empty() ? L"" : L" ") + word;
                    judgement.spaced[0] = static_cast<wchar_t>(std::towupper(judgement.spaced[0]));
                    return judgement;
                }
            }
        }
    }
    // "i" alone is I: い alone is hardly ever meant.
    if (keys == L"i") {
        judgement.english = true;
        judgement.written = L"I";
        return judgement;
    }
    // Two letters after English one slip from a particle (dr: で) are the
    // particle, unless written in capitals (PC, OK).
    if (!readable && englishBefore > 0) {
        const bool capitals = std::all_of(judgement.written.begin(), judgement.written.end(),
                                          [](wchar_t c) { return std::iswupper(c) != 0; });
        if (const auto particle = SlipOfParticle(keys); !capitals && !particle.empty()) {
            judgement.meant = std::wstring(particle);
            return judgement;
        }
    }
    // A word English took from Japanese is Japanese among Japanese; English
    // only right after English (I like sake). An English word of three
    // letters or more: a dictionary's meanings also spell readings out (呉:
    // go, as in 呉音), and one English uses (score 2 and more; not yamato,
    // kanban), but no word of English's own (can: 缶 means can; words
    // taken from Japanese are all below a common word's score, anime 3.9).
    // Not a name English writes with a capital (Tokyo): those stay as the
    // weights take them.
    constexpr std::size_t kTakenLetters = 3;
    constexpr double kTakenScore = 2.0;
    const bool capital = std::any_of(judgement.written.begin(), judgement.written.end(),
                                     [](wchar_t c) { return std::iswupper(c) != 0; });
    if (readable && englishBefore == 0 && keys.size() >= kTakenLetters && score >= kTakenScore &&
        score < thresholds_.commonWord && !name && !capital) {
        if (auto taken = TakenFromJapanese(keys, kana)) {
            judgement.taken = std::move(*taken);
            return judgement;
        }
    }
    // A loanword typed as romaji spells its katakana (botan: ボタン,
    // kamera: カメラ): the English it comes from is spelled otherwise
    // (button, camera), so the keys are Japanese, with the English
    // offered. Not keys English writes the same (piano, tempo), nor a word
    // English uses itself, a name or keys with capitals; inside English
    // too (botan is no English word: not botany).
    if (readable && !name && !capital && score < thresholds_.knownWord && LoanwordSpelled(keys, kana)) {
        judgement.written = std::wstring(keys);
        judgement.word = false;
        judgement.verdict = Verdict::Undecided;
        return judgement;
    }
    // The rest is weighed (AttributionWeights): English when the evidence
    // and the chunks before make it likelier; either way when it is close.
    // Not keys romaji cannot read as English outright: slip correction
    // puts more of them right (gatsjmatta: 詰まった) than the evidence's own
    // check finds.
    Evidence evidence = Gather(keys, spelling);
    const double logit = EnglishLogit(spaceWeights_, evidence, englishBefore, japaneseInSentence, GrammarIn(before));
    judgement.weighed = true;
    const bool close = std::abs(logit) < kEitherMargin;
    // Inside an English-only run so far, keys that English Auto puts right to a
    // known English word (e.g. "We shoudl", "meeting tomorow") stay English,
    // even if a 2+ word English run hits a typo that happens to read as odd
    // romaji ("mesage").
    const bool englishTypoInRun =
        englishBefore >= 1 && !japaneseInSentence && evidence.spelledAsWord &&
        evidence.spelledScore >= thresholds_.knownWord &&
        ((!evidence.readable && (close || englishBefore >= 2)) ||
         (englishBefore >= 2 && evidence.englishScore < thresholds_.listedWord && !evidence.japaneseWord &&
          (!evidence.japaneseCostPerKana || *evidence.japaneseCostPerKana >= thresholds_.costPerKana)));
    // Inside a Japanese sentence (not after an English word), a 4+ letter
    // pure-romaji-alphabet chunk ending in a romaji vowel/n with zero English
    // evidence (not listed, not a name, not spell-correctable to English, no
    // foreign letters, no split) is kept Japanese so multi-edit KanaSlips
    // (e.g. shysuei -> 修正) can fix it.
    const bool japaneseMultiSlip =
        slips_ != nullptr && japaneseInSentence && englishBefore == 0 && !evidence.readable &&
        !ForeignLetters(keys, true) && evidence.englishScore == 0.0 && !evidence.name && !evidence.ownForm &&
        !evidence.spelledAsWord && !evidence.splits &&
        (evidence.runTogetherWords == 0 || keys.size() < kSentenceLetters) && keys.size() >= 4;
    judgement.english = !japaneseMultiSlip && (logit > 0 || (englishFirst && close) || englishTypoInRun);
    judgement.margin = judgement.english ? logit : -logit;
    judgement.verdict = japaneseMultiSlip ? Verdict::Unknown : VerdictOf(evidence, judgement.english, logit);
    if (japaneseMultiSlip) judgement.weighed = false;
    if (gathered) *gathered = std::move(evidence);
    if (!judgement.english) {
        judgement.written = std::wstring(keys);
        return judgement;
    }
    // Keys that are no known word or name (including 4+ letter rare corpus typos
    // below knownWord like seperate, recieve, serach that are not known names
    // or 2-3 letter acronyms like GCP/TLS, plus ultra-common grammar typos like
    // teh/adn inside an English sentence): as English Auto puts them right.
    // Do not let English spell-correction hijack a clean English+Japanese split
    // (documentni -> document + ni, not documenting; meetingde -> meeting + de),
    // unless the whole chunk is a 1-edit typo of a common English word inside an
    // English run (featrue -> feature, not フェアtrue).
    const bool englishTypoOverSplit = englishSoFar && evidence.spelledAsWord &&
                                      evidence.spelledScore >= thresholds_.commonWord;
    const bool spellCandidate = (!evidence.splits || englishTypoOverSplit) &&
                                (score < thresholds_.listedWord ||
                                 (score < thresholds_.knownWord &&
                                  ((keys.size() >= 4 && AsName(std::wstring(keys), true) == keys) || englishSoFar)));
    if (spelling && spellCandidate && !name) {
        if (const auto result = spelling->Spell(keys, before); result.corrected) {
            std::wstring lower = result.word;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            const double targetScore = english_.Score(lower);
            const bool grammarTypo = englishSoFar && targetScore >= kGrammarWord;
            const bool regularTypo =
                (score < thresholds_.listedWord || (keys.size() >= 4 && AsName(std::wstring(keys), true) == keys)) &&
                targetScore >= thresholds_.knownWord;
            if (grammarTypo || regularTypo) {
                judgement.word = true;
                judgement.written = WrittenAs(result.word, !englishSoFar);
            }
        }
    }
    return judgement;
}

std::optional<std::wstring> ChunkJudge::TakenFromJapanese(std::wstring_view keys, std::wstring_view kana) const {
    const auto* ties = converter_.Ties();
    if (!ties || kana.empty()) return std::nullopt;
    std::string english;
    english.reserve(keys.size());
    for (const wchar_t ch : keys) {
        if (ch < 0 || ch > 0x7F) return std::nullopt;
        english.push_back(static_cast<char>(ch));
    }
    // Common words only (cost up to kCommonWord): not a rare one read the
    // same (go: 碁, which would take Go the language). Not first among them:
    // forms of verbs come before (さけ: 咲け, 裂け, then 酒).
    constexpr std::int64_t kCommonWord = 5500;
    // Only the word's own reading, as Japanese is typed (toufu: 豆腐,
    // sumou: 相撲): an English spelling without the long vowel (tofu, sumo)
    // is not read as the Japanese word.
    for (const auto& word : converter_.Words(std::wstring(kana))) {
        const auto& text = word.text;
        if (word.cost > kCommonWord) continue;
        const bool katakana = std::all_of(text.begin(), text.end(), [](wchar_t c) {
            return (c >= L'\x30A1' && c <= L'\x30FA') || c == L'\x30FC' || c == L'\x30FB';
        });
        if (katakana) continue;
        const auto meanings = ties->Meanings(text);
        if (std::find(meanings.begin(), meanings.end(), english) != meanings.end()) return text;
    }
    return std::nullopt;
}

bool ChunkJudge::LoanwordSpelled(std::wstring_view keys, std::wstring_view kana) const {
    if (!names_ || kana.empty()) return false;
    std::wstring katakana(kana);
    for (auto& c : katakana) {
        if (c >= L'\x3041' && c <= L'\x3096') c = static_cast<wchar_t>(c + 0x60);
    }
    // A common word the dictionary writes in this katakana (as
    // TakenFromJapanese).
    constexpr std::int64_t kCommonWord = 5500;
    const auto words = converter_.Words(std::wstring(kana));
    if (std::none_of(words.begin(), words.end(), [&](const auto& word) { return word.text == katakana && word.cost <= kCommonWord; })) {
        return false;
    }
    constexpr std::size_t kEnglishWords = 3;
    const auto english = names_->Words(katakana, kEnglishWords);
    if (english.empty()) return false;
    for (const auto& word : english) {
        std::wstring letters;
        for (const wchar_t c : word) {
            if (std::iswalpha(c)) letters += static_cast<wchar_t>(std::towlower(c));
        }
        if (letters == keys) return false;
    }
    return true;
}

bool ChunkJudge::GrammarIn(std::wstring_view text) const {
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = at;
        while (end < text.size() && std::iswalpha(text[end])) ++end;
        if (end > at) {
            std::wstring word(text.substr(at, end - at));
            for (auto& c : word) c = static_cast<wchar_t>(std::towlower(c));
            if (english_.Score(word) >= kGrammarWord) return true;
        }
        at = end + 1;
    }
    return false;
}

double ChunkJudge::EnglishLogit(const AttributionWeights& w, const Evidence& e, std::size_t englishBefore,
                                bool japaneseInSentence, bool grammarBefore, const Ahead& ahead) const {
    const auto on = [](bool b) { return b ? 1.0 : 0.0; };
    const bool before = englishBefore > 0;
    const double written = e.inJapaneseText.value_or(0.0);
    constexpr double kOddsLimit = 15.0;
    double logit = w.bias;
    logit += w.readable * on(e.readable) + w.rareLetters * on(e.rareLetters) + w.englishScore * e.englishScore;
    logit += w.commonWord * on(e.englishScore >= thresholds_.commonWord) + w.knownWord * on(e.englishScore >= thresholds_.knownWord);
    logit += w.name * on(e.name) + w.ownForm * on(e.ownForm) + w.acronym * on(e.acronym);
    logit += w.writtenInJapanese * on(e.inJapaneseText.has_value()) + w.inJapaneseText * written;
    logit += w.letterOdds * std::clamp(e.letterOdds, -kOddsLimit, kOddsLimit) / 5.0;
    // The cost per kana tells less of two kana or fewer.
    constexpr std::size_t kShortKana = 2;
    const double cost = e.japaneseCostPerKana.value_or(0.0) / 1000.0;
    logit += w.noJapanese * on(!e.japaneseCostPerKana);
    logit += e.kana.size() <= kShortKana ? w.japaneseCostShort * cost : w.japaneseCost * cost;
    logit += w.japaneseWord * on(e.japaneseWord) + w.katakana * on(e.katakana) + w.ownKatakana * on(e.ownKatakana);
    logit += w.englishThenJapanese * on(e.englishThenJapanese) + w.slipMakesJapanese * on(e.slipMakesJapanese);
    logit += w.spelledAsWord * on(e.spelledAsWord) + w.runTogether * on(e.runTogetherWords >= 2);
    constexpr std::size_t kLongKeys = 12;
    logit += w.shortKeys * on(e.length <= 2) + w.longKeys * on(e.length >= kLongKeys);
    logit += w.particle * on(e.particle);
    logit += w.englishBefore * on(before) + w.englishRun * on(englishBefore >= 2);
    logit += w.japaneseInSentence * on(japaneseInSentence) + w.sentenceStart * on(!before && !japaneseInSentence);
    logit += w.grammarBefore * on(grammarBefore) + w.englishBeforeScore * on(before) * e.englishScore / 4.0;
    logit += w.japaneseInSentenceWritten * on(japaneseInSentence) * written;
    logit += w.spelledScore * e.spelledScore + w.englishBeforeSpelled * on(before) * e.spelledScore / 4.0;
    logit += w.nextParticle * on(ahead.nextParticle) + w.nextWo * on(ahead.nextWo);
    logit += w.nextJapanese * on(ahead.nextJapanese) + w.particleThenJapanese * on(e.particle && ahead.japaneseAfter);
    logit += w.particleBeforeParticle * on(e.particle && ahead.particleAfterNext);
    logit += w.japaneseAfter * on(ahead.japaneseAfter);
    return logit;
}

ChunkJudge::Evidence ChunkJudge::Glance(std::wstring_view keys) const {
    Evidence e;
    e.length = keys.size();
    const auto end = std::find_if(keys.begin(), keys.end(), [](wchar_t c) { return c < L'a' || c > L'z'; });
    const auto head = keys.substr(0, static_cast<std::size_t>(end - keys.begin()));
    e.letters = !keys.empty() && head.size() == keys.size();
    if (head.empty()) return e;
    e.readable = true;
    std::wstring start;  // the kana before the first letters romaji cannot read
    for (const auto& token : ReadRomaji(table_, head)) {
        e.readable = e.readable && !token.leftover;
        e.kana += token.kana;
        if (e.readable) start += token.kana;
    }
    e.englishScore = english_.Score(head);
    if (e.kana.empty()) return e;
    std::optional<PhraseCandidate> best;
    if (e.readable) {
        best = converter_.Best(e.kana);
        if (!best) return e;
        e.japaneseCostPerKana = static_cast<double>(best->cost) / static_cast<double>(e.kana.size());
        e.katakana = !best->text.empty() && std::all_of(best->text.begin(), best->text.end(), [](wchar_t c) {
            return (c >= L'\x30A1' && c <= L'\x30FA') || c == L'\x30FC' || c == L'\x30FB';
        });
        e.ownKatakana = e.katakana && best->text == ToKatakana(e.kana);
    }
    // A particle as the conversion reads it (をひかくする: を比較する), not
    // a word starting with its kana (やきつけて: 焼き付けて); with a slip
    // later in the keys, as the kana before it read (wonaoshiat: を直しあ).
    constexpr std::size_t kStartKana = 2;
    const auto particleStarts = [&](const Particle& particle) {
        return (particle.Has(ParticleRole::AfterEnglish) || particle.Has(ParticleRole::EndsPhrase)) &&
               head.starts_with(particle.typed);
    };
    if (!std::any_of(Particles().begin(), Particles().end(), particleStarts)) return e;
    if (!e.readable && start.size() >= kStartKana) best = converter_.Best(start);
    if (!best) return e;
    for (const auto& particle : Particles()) {
        if (particleStarts(particle) && best->text.starts_with(particle.kana)) {
            e.startsWithParticle = true;
            e.startsWithWo = e.startsWithWo || particle.typed == L"wo";
        }
    }
    return e;
}

ChunkJudge::Evidence ChunkJudge::Gather(std::wstring_view keys, const EnglishSpelling* spelling) const {
    Evidence e = Glance(keys);
    if (!e.letters) return e;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const wchar_t c = keys[i];
        e.rareLetters = e.rareLetters || c == L'l' || c == L'q' || c == L'x' || c == L'v' ||
                        (c == L'c' && (i + 1 == keys.size() || keys[i + 1] != L'h'));
    }
    if (names_) {
        for (const auto& named : names_->ForEnglish(keys, 1)) {
            const bool capitals = std::any_of(named.english.begin() + 1, named.english.end(),
                                              [](wchar_t c) { return std::iswupper(c) != 0; });
            e.name = e.name || capitals || named.score >= thresholds_.knownName;
        }
        if (names_->HasJapaneseTextCounts()) e.inJapaneseText = names_->InJapaneseText(keys);
    }
    if (const auto form = OwnForm(keys); form && !form->japaneseOnly) {
        e.ownForm = true;
        e.acronym = std::none_of(form->written.begin(), form->written.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
    }
    if (letterOdds_) e.letterOdds = letterOdds_->Score(keys);
    if (e.readable && !e.kana.empty()) e.japaneseWord = converter_.IsWord(e.kana);
    e.englishThenJapanese = EnglishThenJapanese(keys);
    e.splits = Split(keys).has_value();
    // Keys romaji cannot read, or non-English keys whose literal romaji reading
    // is unnatural gibberish (e.g. mondia -> もんぢあ): check whether Japanese
    // 1-slip correction recovers natural Japanese (eigawomietnaite, mondai).
    const bool checkReadableSlip =
        e.readable && e.englishScore < thresholds_.listedWord && !e.name && !e.ownForm &&
        (!e.japaneseCostPerKana || *e.japaneseCostPerKana >= thresholds_.costPerKana);
    if ((!e.readable || checkReadableSlip) && slips_) {
        if (const auto corrected = slips_->Convert(keys, 0, {}, nullptr, false)) {
            if (!corrected->reading.empty()) {
                if (const auto cost = converter_.Cost(corrected->reading)) {
                    const double perKana = static_cast<double>(*cost) / static_cast<double>(corrected->reading.size());
                    if (!e.readable) {
                        e.slipMakesJapanese = true;
                        e.japaneseCostPerKana = perKana;
                    } else if (perKana < thresholds_.costPerKana &&
                               (!e.japaneseCostPerKana || perKana + 800.0 < *e.japaneseCostPerKana)) {
                        e.slipMakesJapanese = true;
                        e.japaneseCostPerKana = perKana;
                    }
                }
            } else if (!e.readable) {
                e.slipMakesJapanese = true;
            }
        }
    }
    if (spelling) {
        if (const auto result = spelling->Spell(keys, {}); result.corrected) {
            std::wstring lower = result.word;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            const double targetScore = english_.Score(lower);
            // Ignore spell-corrections to ultra-rare words (e.g. mondia -> mondrian)
            // so readable romaji slips are not hijacked as obscure English words.
            if (targetScore >= thresholds_.knownWord) {
                e.spelledAsWord = true;
                e.spelledScore = targetScore;
            }
        }
    }
    if (const auto words = EnglishWords(keys)) e.runTogetherWords = words->size();
    e.particle = IsTypedParticle(keys, ParticleRole::AfterEnglish) || IsTypedParticle(keys, ParticleRole::EndsPhrase);
    return e;
}

std::optional<std::vector<std::wstring>> ChunkJudge::EnglishWords(std::wstring_view keys) const {
    // Words of three letters or more this well known in English, and
    // shorter ones common (a, to, on).
    constexpr std::size_t kShortWord = 2;
    // Not a particle (no, de): those make it Japanese with English in it.
    // Nor a name or an acronym (Kara, NIH) unless common, but a product
    // written with a capital inside (GitHub).
    const auto known = [&](std::wstring_view word) {
        if (IsTypedParticle(word, ParticleRole::AfterEnglish)) return false;
        const double score = english_.Score(word);
        if (word.size() <= kShortWord || score >= thresholds_.commonWord) return score >= thresholds_.commonWord;
        if (score < thresholds_.knownWord) return false;
        const std::wstring written = WrittenAs(word, false);
        const bool lower = std::none_of(written.begin(), written.end(), [](wchar_t c) { return std::iswupper(c) != 0; });
        const bool inside = std::any_of(written.begin() + 1, written.end(), [](wchar_t c) { return std::iswupper(c) != 0; }) &&
                            std::any_of(written.begin(), written.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
        return lower || inside;
    };
    auto words = SplitRunTogether(keys, known, [&](std::wstring_view word) { return english_.Score(word); });
    if (!words) return std::nullopt;
    // A letter alone other than a and i is no word (s or a hai i teen kid
    // a: Japanese with a slip, not English).
    if (std::any_of(words->begin(), words->end(), [](const std::wstring& w) { return w.size() == 1 && w != L"a" && w != L"i"; })) {
        return std::nullopt;
    }
    for (auto& word : *words) word = WordAsWritten(word, false);
    return words;
}

bool ChunkJudge::ForeignLetters(std::wstring_view word, bool lastConsonant) noexcept {
    for (std::size_t i = 0; i < word.size(); ++i) {
        const wchar_t c = word[i];
        if (c == L'l' || c == L'q' || c == L'x' || c == L'v') return true;
        if (c == L'c' && (i + 1 == word.size() || word[i + 1] != L'h')) return true;
    }
    if (!lastConsonant || word.empty()) return false;
    return std::wstring_view(L"aeioun").find(word.back()) == std::wstring_view::npos;
}

std::optional<std::vector<ChunkJudge::Piece>> ChunkJudge::Split(std::wstring_view keys) const {
    // An English word costs this many kana of ordinary Japanese, a common
    // one or a name written by its own name (page, Figma) this many tenths;
    // shorter than this many letters
    // only names written with capitals (API).
    constexpr std::int64_t kEnglishKana = 2;
    constexpr std::int64_t kCommonEnglishTenths = 15;
    constexpr std::size_t kShortestWord = 4;
    constexpr std::size_t kMostWords = 64;
    constexpr std::size_t kLongestKeys = 120;
    // Letters, digits (for Japanese numbers like 3zikaradesu), and - for ー (to-suto).
    // Minimum length 4 allows 2-letter acronyms or 3-letter words followed by a
    // 2-letter particle (pcwo, bugha, fixwo). At least one letter is required.
    const auto isAllowed = [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-';
    };
    const bool hasLetter = std::any_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    if (keys.size() < 4 || keys.size() > kLongestKeys || !hasLetter ||
        !std::all_of(keys.begin(), keys.end(), isAllowed)) {
        return std::nullopt;
    }
    const auto kanaOf = [&](std::wstring_view part) -> std::optional<std::wstring> {
        std::wstring kana;
        for (const auto& token : ReadRomaji(table_, part)) {
            if (token.leftover) return std::nullopt;
            kana += token.kana;
        }
        return kana;
    };
    const auto hasKanaChar = [](std::wstring_view s) {
        return std::any_of(s.begin(), s.end(), [](wchar_t c) {
            return (c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30F6);
        });
    };
    // Bounded Levenshtein edit distance between two short strings (used to
    // measure real slip edits rather than trusting leftover count alone).
    const auto editDistance = [](std::wstring_view a, std::wstring_view b) -> std::size_t {
        const std::size_t m = a.size();
        const std::size_t n = b.size();
        if (m == 0) return n;
        if (n == 0) return m;
        std::vector<std::size_t> prev(n + 1), cur(n + 1);
        for (std::size_t j = 0; j <= n; ++j) prev[j] = j;
        for (std::size_t i = 1; i <= m; ++i) {
            cur[0] = i;
            for (std::size_t j = 1; j <= n; ++j) {
                const std::size_t sub = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
                cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, sub});
            }
            std::swap(prev, cur);
        }
        return prev[n];
    };
    // What a run of keys costs as Japanese, nothing when it is not natural.
    std::map<std::pair<std::size_t, std::size_t>, std::optional<std::int64_t>> costs;
    std::map<std::pair<std::size_t, std::size_t>, std::optional<std::int64_t>> slipCosts;
    std::map<std::pair<std::size_t, std::size_t>, std::wstring> slipReadings;
    // Two keys or fewer are a particle (githubni) or nothing (plugin: not
    // plug + in).
    constexpr std::size_t kShortPiece = 2;
    const auto japaneseCost = [&](std::size_t begin, std::size_t end, bool allowSlips) -> std::optional<std::int64_t> {
        if (begin == end) return 0;
        const auto span = keys.substr(begin, end - begin);
        if (end - begin <= kShortPiece && !IsTypedParticle(span, ParticleRole::AfterEnglish)) {
            return std::nullopt;
        }
        // Romaji spans inside a mixed split never use foreign English letters
        // (l, q, x, v, c without ch: "mace" in "performace" is not "ませ").
        if (ForeignLetters(span, false)) return std::nullopt;
        const auto key = std::make_pair(begin, end);
        std::optional<std::int64_t> exactCost;
        if (const auto found = costs.find(key); found != costs.end()) {
            exactCost = found->second;
        } else {
            if (const auto kana = kanaOf(span); kana && !kana->empty() && hasKanaChar(*kana)) {
                const auto jpFound = converter_.Cost(*kana);
                if (jpFound && *jpFound < thresholds_.costPerKana * static_cast<std::int64_t>(kana->size())) {
                    exactCost = jpFound;
                } else if (begin > 0 && end - begin == kShortPiece &&
                           IsTypedParticle(span, ParticleRole::AfterEnglish)) {
                    // A 2-letter 1-kana particle after an English word (teamto -> team + と)
                    // carries a large BOS penalty when scored at context=0, even
                    // though it attaches naturally after an English noun.
                    // Never accept 1-letter vowels ("e" -> へ) that chop English typos
                    // like "seperate" or "servre".
                    exactCost = thresholds_.costPerKana / 2;
                }
            }
            costs.emplace(key, exactCost);
        }
        if (exactCost || !allowSlips || !slips_ || end - begin < 4) return exactCost;
        if (const auto found = slipCosts.find(key); found != slipCosts.end()) return found->second;
        std::optional<std::int64_t> recovered;
        std::wstring rawStream;
        std::size_t leftovers = 0;
        for (const auto& tok : ReadRomaji(table_, span)) {
            if (tok.leftover) leftovers += tok.kana.size();
            rawStream += tok.kana;
        }
        // Only recover small Japanese typing slips (1-2 leftover chars, e.g.
        // "okurimsau" -> "おくります"), never arbitrary consonant clusters.
        if (leftovers >= 1 && leftovers <= 2) {
            if (const auto corrected = slips_->Convert(span, 0, {}, nullptr, false);
                corrected && !corrected->reading.empty() && hasKanaChar(corrected->reading)) {
                if (editDistance(rawStream, corrected->reading) <= 3) {
                    if (const auto jpFound = converter_.Cost(corrected->reading);
                        jpFound && *jpFound < thresholds_.costPerKana * static_cast<std::int64_t>(corrected->reading.size())) {
                        recovered = *jpFound + thresholds_.costPerKana * 2;
                        slipReadings.insert_or_assign(key, corrected->reading);
                    }
                }
            }
        }
        slipCosts.emplace(key, recovered);
        return recovered;
    };
    // The keys as Japanese, when they read as kana.
    std::optional<std::int64_t> whole;
    if (const auto kana = kanaOf(keys); kana && !kana->empty() && hasKanaChar(*kana)) whole = converter_.Cost(*kana);
    // The English words in the keys, longest first.
    struct Word {
        std::size_t begin, end;
        std::wstring written;  // non-empty when typo-recovered
        bool corrected{false};
    };
    std::vector<Word> words;
    for (std::size_t length = keys.size() - 1; length >= 2; --length) {
        for (std::size_t begin = 0; begin + length <= keys.size() && words.size() < kMostWords; ++begin) {
            const auto word = keys.substr(begin, length);
            const bool hasDigit = std::any_of(word.begin(), word.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
            // Two letters: only an acronym written by its own name that
            // reads as no romaji (okdesu: OKです, pcwo: PCを; not ai).
            if (length == 2) {
                const auto form = forms_ ? OwnForm(std::wstring(word)) : std::nullopt;
                if (form && !form->japaneseOnly && !kanaOf(word)) words.push_back({begin, begin + length, {}, false});
                continue;
            }
            if (hasDigit) {
                if (forms_ && OwnForm(std::wstring(word))) words.push_back({begin, begin + length, {}, false});
                continue;
            }
            // Letters romaji hardly uses make a rarer word (docker, json)
            // and a shorter one (bug, fix, git, app) English enough.
            // A 3-letter word that romaji cannot read (ends in a consonant other
            // than n, e.g. bug, fix, git, web, app) is also an English candidate
            // when it is a well-known word.
            constexpr double kForeignBy = 0.6;
            const bool foreign = ForeignLetters(word, false);
            const bool unreadableShort = length == 3 && !kanaOf(word) && english_.Score(word) >= thresholds_.knownWord;
            bool known = (length >= kShortestWord && english_.Score(word) >= thresholds_.knownWord) ||
                         (foreign && english_.Score(word) >= thresholds_.knownWord - kForeignBy) ||
                         unreadableShort;
            // A name written by its own name (Figma, Qiita, JSON), or a known
            // product/software name (Prometheus, Terraform) that romaji cannot read.
            if (!known && forms_ && word.size() >= 3 && OwnForm(std::wstring(word))) known = true;
            if (!known && productNames_ && word.size() >= 4 && !kanaOf(word)) {
                if (const auto prod = productNames_->Find(word); prod && !prod->offered) known = true;
            }
            if (!known && names_) {
                for (const auto& spelling : names_->ForEnglish(word, 1)) {
                    const bool capitals = std::any_of(spelling.english.begin() + 1, spelling.english.end(),
                                                      [](wchar_t c) { return std::iswupper(c) != 0; });
                    known = capitals || (length >= kShortestWord && spelling.score >= thresholds_.knownName);
                }
            }
            if (known) words.push_back({begin, begin + length, {}, false});
        }
    }
    const std::int64_t wordCost = thresholds_.costPerKana * kEnglishKana;
    const auto costOf = [&](const Word& w) {
        if (w.corrected) {
            // Corrected common English word: penalize by 1 extra kana so exact
            // words always win over typo-recovered candidates.
            return thresholds_.costPerKana * kCommonEnglishTenths / 10 + thresholds_.costPerKana;
        }
        const auto word = keys.substr(w.begin, w.end - w.begin);
        const bool common = english_.Score(word) >= thresholds_.commonWord || (forms_ && OwnForm(std::wstring(word)));
        return common ? thresholds_.costPerKana * kCommonEnglishTenths / 10 : wordCost;
    };
    // Optimal sequence of English words separated by natural Japanese spans
    // via DP (handles arbitrarily many English tokens in a joined sentence
    // cleanly in O(N*W) instead of capping at 3 words). Consecutive English
    // words are only allowed when both are 4+ letters (pull+request), never
    // short 3-letter fragments (preventing "performace" -> "per"+"for").
    const std::size_t len = keys.size();
    constexpr std::int64_t kInf = std::numeric_limits<std::int64_t>::max() / 4;
    // lastEn state: 0 = not English, 1 = short (<4) English word, 2 = 4+ letter English word
    struct DpCell {
        std::int64_t cost{std::numeric_limits<std::int64_t>::max() / 4};
        std::size_t prevPos{0};
        int prevHasEn{0};
        int prevHasJa{0};
        int prevLastEn{0};
        int wordIdx{-1};  // >=0 if transition used words[wordIdx], -1 if Japanese span
    };

    const auto runDp = [&](bool allowSlips) -> std::pair<std::optional<std::int64_t>, std::vector<Word>> {
        std::vector<std::array<std::array<std::array<DpCell, 3>, 2>, 2>> dp(len + 1);
        dp[0][0][0][0].cost = 0;

        std::vector<std::vector<std::size_t>> wordsAt(len);
        for (std::size_t idx = 0; idx < words.size(); ++idx) {
            wordsAt[words[idx].begin].push_back(idx);
        }

        for (std::size_t pos = 0; pos < len; ++pos) {
            for (int hasEn = 0; hasEn < 2; ++hasEn) {
                for (int hasJa = 0; hasJa < 2; ++hasJa) {
                    for (int lastEn = 0; lastEn < 3; ++lastEn) {
                        const std::int64_t cur = dp[pos][hasEn][hasJa][lastEn].cost;
                        if (cur >= kInf) continue;
                        // Transition 1: take an English word starting at pos.
                        if (lastEn != 1) {
                            for (const std::size_t idx : wordsAt[pos]) {
                                const auto& w = words[idx];
                                const std::size_t wlen = w.end - w.begin;
                                if (lastEn == 2 && wlen < 4) continue;
                                const int nextLastEn = wlen >= 4 ? 2 : 1;
                                const std::int64_t nextCost = cur + costOf(w);
                                auto& dst = dp[w.end][1][hasJa][nextLastEn];
                                if (nextCost < dst.cost) {
                                    dst = {nextCost, pos, hasEn, hasJa, lastEn, static_cast<int>(idx)};
                                }
                            }
                        }
                        // Transition 2: take a Japanese span [pos, end) ending at len or at an English word start.
                        if (lastEn == 0 && hasJa == 1) continue;
                        for (std::size_t end = pos + 1; end <= len; ++end) {
                            if (end < len && wordsAt[end].empty()) continue;
                            const auto jp = japaneseCost(pos, end, allowSlips);
                            if (!jp) continue;
                            const std::int64_t nextCost = cur + *jp;
                            auto& dst = dp[end][hasEn][1][0];
                            if (nextCost < dst.cost) {
                                dst = {nextCost, pos, hasEn, hasJa, lastEn, -1};
                            }
                        }
                    }
                }
            }
        }

        std::optional<std::int64_t> bestCost;
        std::vector<Word> picked;
        int endLastEn = -1;
        for (int le = 0; le < 3; ++le) {
            if (dp[len][1][1][le].cost < kInf && (!bestCost || dp[len][1][1][le].cost < *bestCost)) {
                bestCost = dp[len][1][1][le].cost;
                endLastEn = le;
            }
        }
        if (bestCost && endLastEn >= 0) {
            std::size_t pos = len;
            int hasEn = 1, hasJa = 1, lastEn = endLastEn;
            while (pos > 0) {
                const auto& cell = dp[pos][hasEn][hasJa][lastEn];
                if (cell.wordIdx >= 0) picked.push_back(words[static_cast<std::size_t>(cell.wordIdx)]);
                pos = cell.prevPos;
                hasEn = cell.prevHasEn;
                hasJa = cell.prevHasJa;
                lastEn = cell.prevLastEn;
            }
            std::reverse(picked.begin(), picked.end());
        }
        return {bestCost, std::move(picked)};
    };

    // Pass 1: exact English words + exact Japanese spans (fast path).
    auto [best, chosen] = runDp(false);

    // Pass 2: run when exact split failed OR only matched tiny 2-3 letter
    // fragments (e.g. "meetinng" matching 2-letter "NG" inside "asitanomeetinng").
    // Stage 2a tries 1-key typo recovery in embedded English words with exact
    // Japanese spans first (fast, no slips_->Convert); Stage 2b enables 1-key
    // Japanese span slip recovery only if Stage 2a still found no split.
    const bool onlyTinyEnglish = best && !chosen.empty() && std::all_of(chosen.begin(), chosen.end(), [](const Word& w) {
        return w.end - w.begin <= 3;
    });
    if (!best || onlyTinyEnglish) {
        std::vector<bool> anchor(len, false);
        std::size_t atKey = 0;
        for (const auto& tok : ReadRomaji(table_, keys)) {
            if (tok.leftover) {
                for (std::size_t k = atKey; k < std::min(len, atKey + tok.keys); ++k) anchor[k] = true;
            }
            atKey += tok.keys;
        }
        for (std::size_t i = 0; i < len; ++i) {
            const wchar_t c = keys[i];
            if (c == L'l' || c == L'q' || c == L'x' || c == L'v' || (c == L'c' && (i + 1 == len || keys[i + 1] != L'h'))) {
                anchor[i] = true;
            }
        }
        const bool hasAnchor = std::any_of(anchor.begin(), anchor.end(), [](bool a) { return a; });
        const std::size_t exactWordCount = words.size();
        if (hasAnchor && words.size() < kMostWords) {
            std::vector<bool> hasWordEnd(len + 1, false), hasWordStart(len + 1, false);
            for (const auto& w : words) {
                hasWordStart[w.begin] = true;
                hasWordEnd[w.end] = true;
            }
            const auto isJaBoundaryEnd = [](wchar_t c) {
                return c == L'a' || c == L'i' || c == L'u' || c == L'e' || c == L'o' || c == L'n' ||
                       (c >= L'0' && c <= L'9') || c == L'-';
            };
            const auto hasExactSpan = [&](std::size_t b, std::size_t e) {
                return std::any_of(words.begin(), words.end(), [&](const Word& w) { return w.begin == b && w.end == e; });
            };
            constexpr std::size_t kMinTypoSpan = 5;
            constexpr std::size_t kMaxTypoSpan = 15;
            // Everyday 5+ letter words like schedule (3.97), deadline (3.87),
            // presentation (3.60), python (3.03) sit slightly below commonWord (4.0).
            constexpr double kTypoWordScoreShort = 3.5;
            constexpr double kTypoWordScoreLong = 3.0;
            for (std::size_t b = 0; b + kMinTypoSpan <= len && words.size() < kMostWords; ++b) {
                if (b > 0 && !hasWordEnd[b] && !isJaBoundaryEnd(keys[b - 1])) continue;
                for (std::size_t e = b + kMinTypoSpan; e <= std::min(len, b + kMaxTypoSpan) && words.size() < kMostWords; ++e) {
                    if (b == 0 && e == len) continue;  // whole string needs a Japanese part too
                    if (e < len && !hasWordStart[e]) {
                        const wchar_t nextC = keys[e];
                        if (nextC == L'l' || nextC == L'q' || nextC == L'x' || nextC == L'v') continue;
                        if (!(nextC >= L'0' && nextC <= L'9') && nextC != L'-') {
                            const auto peek = ReadRomaji(table_, keys.substr(e, std::min<std::size_t>(3, len - e)));
                            if (peek.empty() || peek.front().leftover) continue;
                        }
                    }
                    const auto span = keys.substr(b, e - b);
                    if (!std::all_of(span.begin(), span.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; })) continue;
                    bool overlapsAnchor = false;
                    for (std::size_t k = b; k < e && !overlapsAnchor; ++k) overlapsAnchor = anchor[k];
                    if (!overlapsAnchor || hasExactSpan(b, e)) continue;

                    std::wstring bestCand;
                    double bestScore = -1.0;
                    const auto consider = [&](const std::wstring& cand) {
                        if (cand.size() < kMinTypoSpan) return;
                        const double minScore = cand.size() >= 6 ? kTypoWordScoreLong : kTypoWordScoreShort;
                        double sc = english_.Score(cand);
                        const bool isOwn = forms_ && OwnForm(cand).has_value();
                        if (sc < minScore && !isOwn) return;
                        if (isOwn && sc < minScore) sc = minScore;
                        if (sc > bestScore) {
                            bestScore = sc;
                            bestCand = cand;
                        }
                    };
                    // 1) Adjacent transposition (meetnig -> meeting, scheduel -> schedule).
                    for (std::size_t k = 0; k + 1 < span.size(); ++k) {
                        if (span[k] == span[k + 1]) continue;
                        std::wstring cand(span);
                        std::swap(cand[k], cand[k + 1]);
                        consider(cand);
                    }
                    // 2) Single-char deletion (meetinng -> meeting).
                    if (span.size() >= kMinTypoSpan + 1) {
                        for (std::size_t k = 0; k < span.size(); ++k) {
                            if (k > 0 && span[k] == span[k - 1]) continue;
                            std::wstring cand;
                            cand.reserve(span.size() - 1);
                            cand.append(span.substr(0, k));
                            cand.append(span.substr(k + 1));
                            consider(cand);
                        }
                    }
                    // 3) Doubled-letter insertion (meting -> meeting).
                    for (std::size_t k = 0; k < span.size(); ++k) {
                        if (k > 0 && span[k] == span[k - 1]) continue;
                        std::wstring cand;
                        cand.reserve(span.size() + 1);
                        cand.append(span.substr(0, k + 1));
                        cand.push_back(span[k]);
                        cand.append(span.substr(k + 1));
                        consider(cand);
                    }
                    // 4) Near-key substitution around anchor positions (meetimg -> meeting).
                    for (std::size_t k = 0; k < span.size(); ++k) {
                        const bool nearAnchor = anchor[b + k] || (k > 0 && anchor[b + k - 1]) ||
                                                (k + 1 < span.size() && anchor[b + k + 1]);
                        if (!nearAnchor) continue;
                        for (wchar_t alt = L'a'; alt <= L'z'; ++alt) {
                            if (alt == span[k] || !tekito::AreQwertyNeighbors(span[k], alt)) continue;
                            std::wstring cand(span);
                            cand[k] = alt;
                            consider(cand);
                        }
                    }
                    if (!bestCand.empty()) {
                        words.push_back({b, e, WordAsWritten(bestCand, true), true});
                    }
                }
            }
        }
        // Stage 2a: exact Japanese spans + typo-recovered English words.
        if (words.size() > exactWordCount) {
            auto [best2a, chosen2a] = runDp(false);
            if (best2a && (!best || *best2a < *best)) {
                best = best2a;
                chosen = std::move(chosen2a);
            }
        }
        // Stage 2b: enable 1-slip Japanese span recovery only when still unsplit.
        if (!best) {
            std::tie(best, chosen) = runDp(true);
        }
    }

    // Better than the keys as Japanese by this many kana of it.
    constexpr std::int64_t kBetterByKana = 1;
    if (!best || (whole && *best + thresholds_.costPerKana * kBetterByKana >= *whole)) return std::nullopt;

    // Check whether the split used any Japanese span slip or English typo correction,
    // and whether it contains an exact 3+ letter English word that romaji cannot read.
    bool usedJapaneseSlip = false;
    std::size_t checkAt = 0;
    for (const auto& w : chosen) {
        if (checkAt < w.begin && slipReadings.contains({checkAt, w.begin})) usedJapaneseSlip = true;
        checkAt = w.end;
    }
    if (checkAt < len && slipReadings.contains({checkAt, len})) usedJapaneseSlip = true;
    // Never let a Japanese-slip tail combine with only short (<4-letter)
    // non-acronym English fragments (cal + ender -> Calえんでる,
    // sai + kdiou -> Sai起動), which hijacks intact English/Japanese typos.
    if (usedJapaneseSlip) {
        const bool hasSolidEnglish = std::any_of(chosen.begin(), chosen.end(), [&](const Word& w) {
            if (w.end - w.begin >= 4) return true;
            const auto typed = keys.substr(w.begin, w.end - w.begin);
            const auto form = forms_ ? OwnForm(std::wstring(typed)) : std::nullopt;
            return form && !form->japaneseOnly &&
                   std::none_of(form->written.begin(), form->written.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
        });
        if (!hasSolidEnglish) return std::nullopt;
    }
    const bool hasExactUnreadableEnglish = std::any_of(chosen.begin(), chosen.end(), [&](const Word& w) {
        if (w.corrected || w.end - w.begin < 3) return false;
        const auto typed = keys.substr(w.begin, w.end - w.begin);
        if (!kanaOf(typed) || ForeignLetters(typed, false)) return true;
        return typed.size() >= 5 && english_.Score(typed) >= thresholds_.commonWord;
    });

    // Nor than the keys read as Japanese with a slip undone, scaled by true
    // edit distance so forced multi-char gibberish ("databaseno" -> "だ田橋の",
    // "meetnig" -> "みぎてに") or single-char mangling of an exact unreadable
    // English word ("fixshitanode" -> "ふぃんしたので", "figmade" -> "ふぃんまで")
    // does not suppress a clean English+Japanese split.
    const std::int64_t slipCost = slips_ ? slips_->SlipCost(KeySlipKind::NearKey) : 0;
    if (slips_ && !(hasExactUnreadableEnglish && !usedJapaneseSlip)) {
        if (const auto corrected = slips_->Convert(keys, 0, {}, nullptr, false)) {
            if (const auto cost = converter_.Cost(corrected->reading)) {
                std::wstring rawStream;
                std::size_t leftovers = 0;
                for (const auto& tok : ReadRomaji(table_, keys)) {
                    if (tok.leftover) leftovers += tok.kana.size();
                    rawStream += tok.kana;
                }
                const std::size_t edits = std::max({std::size_t{1}, leftovers, editDistance(rawStream, corrected->reading)});
                if (edits < 3 && *best >= *cost + static_cast<std::int64_t>(edits) * slipCost) {
                    return std::nullopt;
                }
            }
        }
    }
    std::vector<Piece> pieces;
    std::size_t at = 0;
    const auto japanese = [&](std::size_t begin, std::size_t end) {
        if (begin >= end) return;
        const auto span = keys.substr(begin, end - begin);
        if (const auto it = slipReadings.find({begin, end}); it != slipReadings.end()) {
            pieces.push_back({false, std::wstring(span), it->second});
        } else {
            pieces.push_back({false, std::wstring(span), *kanaOf(span)});
        }
    };
    for (const auto& word : chosen) {
        japanese(at, word.begin);
        const auto typed = keys.substr(word.begin, word.end - word.begin);
        pieces.push_back({true, std::wstring(typed), word.corrected ? word.written : WordAsWritten(typed, true)});
        at = word.end;
    }
    japanese(at, keys.size());
    return pieces;
}

bool ChunkJudge::SeldomNoun(std::wstring_view word) const {
    const IPhraseContextProvider* phrases = phrases_ ? phrases_() : nullptr;
    const double all = english_.TotalCount();
    if (!phrases || all <= 0) return false;
    const PhraseCounts counts = Seen(phrases->Counts(word, L"the"));
    // As often after "the" as anywhere would be this many; fewer than
    // this tells nothing, and a noun is seldom below this share of it.
    const double expected = counts.total * std::pow(10.0, english_.Score(word)) / all;
    constexpr double kExpected = 4.0;
    constexpr double kNounShare = 0.25;
    return expected >= kExpected && counts.pair <= kNounShare * expected;
}

std::optional<double> ChunkJudge::ShareAfter(std::wstring_view word, std::wstring_view context) const {
    const IPhraseContextProvider* phrases = phrases_ ? phrases_() : nullptr;
    const double all = english_.TotalCount();
    if (!phrases || all <= 0) return std::nullopt;
    const PhraseCounts counts = Seen(phrases->Counts(word, context));
    const double expected = counts.total * std::pow(10.0, english_.Score(word)) / all;
    // Fewer expected than this tells nothing (as SeldomNoun).
    constexpr double kExpected = 4.0;
    if (expected < kExpected) return std::nullopt;
    return counts.pair / expected;
}

bool ChunkJudge::EnglishAcross(std::wstring_view before, std::wstring_view particle, std::wstring_view after) const {
    if (before.empty() || after.empty() || english_.Score(after) < thresholds_.commonWord) return false;
    // The particle joins a word with another; with itself, the English
    // (face to face, back to back).
    if (before == after) return true;
    // How much more often English writes a word after the particle than
    // after "the": a verb's is high (to go, to run), a noun's low (coffee).
    const auto lean = [&](std::wstring_view word) -> std::optional<double> {
        const auto afterParticle = ShareAfter(word, particle);
        const auto afterThe = ShareAfter(word, L"the");
        if (!afterParticle || !afterThe) return std::nullopt;
        constexpr double kFloor = 0.01;
        return *afterParticle / std::max(*afterThe, kFloor);
    };
    constexpr double kVerbLean = 5.0;
    constexpr double kNounLean = 1.0;
    constexpr double kCollocation = 5.0;
    const auto afterLean = lean(after);
    if (!(afterLean && *afterLean >= kVerbLean) && !SeldomNoun(after)) return false;
    const auto beforeLean = lean(before);
    const auto collocation = ShareAfter(particle, before);
    return (beforeLean && *beforeLean < kNounLean) || (collocation && *collocation >= kCollocation);
}

bool ChunkJudge::SeldomAfter(std::wstring_view word, std::wstring_view particle) const {
    const IPhraseContextProvider* phrases = phrases_ ? phrases_() : nullptr;
    const double all = english_.TotalCount();
    if (!phrases || all <= 0) return false;
    const PhraseCounts counts = Seen(phrases->Counts(particle, word));
    // Seen after fewer words than this, the word is too rare to tell.
    constexpr double kSeen = 50;
    if (counts.total < kSeen) return true;
    constexpr double kTwice = 2.0;
    const double anywhere = std::pow(10.0, english_.Score(particle)) / all;
    // Seen together once or twice tells nothing (face de: a name).
    constexpr double kFew = 2.0;
    return counts.pair <= std::max(kFew, kTwice * anywhere * counts.total);
}

bool ChunkJudge::NoSentenceOpener(std::wstring_view keys) const {
    constexpr std::size_t kLetters = 2;
    const bool particle =
        IsTypedParticle(keys, ParticleRole::AfterEnglish) || IsTypedParticle(keys, ParticleRole::EndsPhrase);
    return keys.size() >= kLetters && particle && !IsTypedParticle(keys, ParticleRole::OpensSentence) &&
           english_.Score(keys) >= thresholds_.commonWord;
}

std::vector<ChunkJudge::Judgement> ChunkJudge::JudgeSentence(const std::vector<std::wstring>& chunks,
                                                             const EnglishSpelling* spelling,
                                                             bool englishSentences,
                                                             const std::vector<bool>& sentenceStarts) const {
    const std::size_t n = chunks.size();
    // Each chunk as typed, left to right: what a rule decides stays; the
    // weighed chunks are weighed again together below.
    std::vector<Judgement> judged;
    judged.reserve(n);
    std::vector<std::optional<Evidence>> evidence(n);
    {
        std::size_t run = 0;
        bool japanese = false;
        std::wstring englishText;
        for (std::size_t i = 0; i < n; ++i) {
            Evidence gathered;
            auto judgement = JudgeKeeping(chunks[i], run, japanese, spelling, englishText, englishSentences, false, &gathered);
            if (judgement.weighed && gathered.letters) evidence[i] = std::move(gathered);
            if (judgement.english) {
                ++run;
                englishText += judgement.written + L" ";
            } else {
                run = 0;
                japanese = true;
                englishText.clear();
            }
            judged.push_back(std::move(judgement));
        }
    }
    // What each chunk tells of the ones before it: it starts with a
    // particle, it is plainly Japanese (romaji, four kana or more, no
    // English word).
    std::vector<Ahead> ahead(n);
    {
        constexpr std::size_t kJapaneseKana = 4;
        bool japaneseAfter = false;
        for (std::size_t i = n; i-- > 1;) {
            const Evidence e = evidence[i] ? *evidence[i] : Glance(chunks[i]);
            const bool japanese = e.readable && e.kana.size() >= kJapaneseKana && e.englishScore < thresholds_.knownWord;
            japaneseAfter = japaneseAfter || japanese;
            ahead[i - 1].nextParticle = e.startsWithParticle && !e.startsWithWo;
            ahead[i - 1].nextWo = e.startsWithWo;
            ahead[i - 1].nextJapanese = japanese;
            ahead[i - 1].japaneseAfter = japaneseAfter;
            if (i >= 2) ahead[i - 2].particleAfterNext = e.startsWithParticle;
        }
    }
    // A sentence does not start with a particle: no starting one is English
    // (no code) or a word of its own (野, then a particle: no ni saku hana),
    // never の. Before a particle it is left as weighed; otherwise English,
    // with the Japanese offered (Undecided).
    for (std::size_t i = 0; i < n && i < sentenceStarts.size(); ++i) {
        if (!sentenceStarts[i] || judged[i].english || !NoSentenceOpener(chunks[i])) continue;
        if (i + 1 < n && (ahead[i].nextParticle || ahead[i].nextWo)) continue;
        evidence[i].reset();
        judged[i].english = true;
        judged[i].word = true;
        judged[i].written = EnglishWritten(chunks[i]);
        judged[i].verdict = Verdict::Undecided;
        judged[i].margin = 0;
        judged[i].weighed = false;
    }
    // A particle that is an English word too after English, before a word
    // English or weighed, that read as English across it (coffee to go,
    // back to the future, face to face: EnglishAcross) is English, and so
    // is the word after it, both with the Japanese offered; the particles
    // after it is judged here. Not after a chunk still weighed (face to
    // face at the start).
    const auto lowered = [](std::wstring text) {
        for (auto& c : text) c = static_cast<wchar_t>(std::towlower(c));
        return text;
    };
    const auto letters = [](std::wstring_view text) {
        return !text.empty() && std::all_of(text.begin(), text.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    };
    for (std::size_t i = 1; i + 1 < n; ++i) {
        // Weighed (either language) or taken as the particle by a rule.
        if ((judged[i].english && !evidence[i]) || english_.Score(chunks[i]) < thresholds_.commonWord) continue;
        if (!(evidence[i] ? evidence[i]->particle : Glance(chunks[i]).particle)) continue;
        const auto englishOrWeighed = [&](std::size_t k) { return judged[k].english || evidence[k].has_value(); };
        if (!englishOrWeighed(i + 1)) continue;
        // After Japanese ending in a particle (kyou no to do: の), the
        // particle cannot join a word before it: English when the word after
        // reads as English after it (to do), whatever came before.
        const auto& previous = chunks[i - 1];
        const bool afterParticle = !judged[i - 1].english && previous.size() > 2 &&
                                   IsTypedParticle(std::wstring_view(previous).substr(previous.size() - 2), ParticleRole::EndsPhrase);
        if (afterParticle) {
            const std::wstring after = lowered(chunks[i + 1]);
            if (!letters(after) || english_.Score(after) < thresholds_.commonWord || !SeldomNoun(after)) continue;
        } else if (!englishOrWeighed(i - 1)) {
            continue;
        }
        std::wstring before = afterParticle ? std::wstring() : judged[i - 1].english ? judged[i - 1].written : chunks[i - 1];
        if (const auto space = before.find_last_of(L' '); space != std::wstring::npos) before.erase(0, space + 1);
        before = lowered(std::move(before));
        const std::wstring after = lowered(chunks[i + 1]);
        if (!afterParticle && (!letters(before) || !letters(after) || !EnglishAcross(before, lowered(chunks[i]), after))) continue;
        evidence[i].reset();
        judged[i].english = true;
        judged[i].word = true;
        judged[i].written = EnglishWritten(chunks[i]);
        judged[i].verdict = Verdict::Undecided;
        judged[i].margin = 0;
        judged[i].weighed = false;
        if (!judged[i + 1].english || evidence[i + 1]) {
            evidence[i + 1].reset();
            judged[i + 1].english = true;
            judged[i + 1].word = true;
            judged[i + 1].written = EnglishWritten(chunks[i + 1]);
            judged[i + 1].verdict = Verdict::Undecided;
            judged[i + 1].margin = 0;
            judged[i + 1].weighed = false;
        }
        // A particle right after, one English seldom puts after that word,
        // is the particle (face to face de: で), and so is a word English
        // hardly uses whose letters are no likelier English than Japanese
        // (ready to go datta: だった; not convennience, a slip of English):
        // Japanese around the English, whether or not the rest reads
        // plainly Japanese.
        constexpr double kEnglishLetters = 5.0;
        const auto japaneseAfter = [&](const Evidence& e) {
            return (e.particle && SeldomAfter(after, chunks[i + 2])) ||
                   (e.readable && !e.name && e.englishScore < thresholds_.knownWord && e.letterOdds < kEnglishLetters);
        };
        if (i + 2 < n && evidence[i + 2] && japaneseAfter(*evidence[i + 2])) {
            evidence[i + 2].reset();
            judged[i + 2].english = false;
            judged[i + 2].verdict = Verdict::Japanese;
            judged[i + 2].margin = 0;
            judged[i + 2].weighed = false;
        }
    }
    // English in a Japanese sentence is mostly a noun or a name (API, Slack,
    // coffee); English puts to and no after verbs and the like (want to,
    // have no). A particle that is an English word too, after an English
    // word English seldom puts it after, is the particle when the sentence
    // has Japanese in it (raishuu rest api to graphql wo: と, graphql no
    // hanashi: の). Without Japanese it is left to the weights (nothing to
    // listen to, no excuse).
    const auto plainlyJapanese = [&](std::size_t k) {
        const Evidence e = evidence[k] ? *evidence[k] : Glance(chunks[k]);
        constexpr std::size_t kJapaneseKana = 4;
        return e.readable && e.englishScore < thresholds_.knownWord && (e.kana.size() >= kJapaneseKana || e.particle);
    };
    for (std::size_t i = 1; i < n; ++i) {
        // Weighed, or taken as the particle by a rule (for the English
        // below).
        const bool weighed = evidence[i].has_value();
        if (!judged[i - 1].english || !(weighed ? evidence[i]->particle : Glance(chunks[i]).particle)) continue;
        std::wstring before = judged[i - 1].written;
        if (const auto space = before.find_last_of(L' '); space != std::wstring::npos) before.erase(0, space + 1);
        for (auto& c : before) c = static_cast<wchar_t>(std::towlower(c));
        if (before.empty()) continue;
        const bool seldom = SeldomAfter(before, chunks[i]);
        bool japanese = false;
        for (std::size_t k = 0; k < n && !japanese; ++k) japanese = k != i && !judged[k].english && plainlyJapanese(k);
        // A particle seldom English itself (ga, wo, ni; not to, no, de) is
        // the particle after any English (want to ga: が), when the
        // sentence has Japanese; to and no only after a word English seldom
        // puts them after.
        const bool englishToo = english_.Score(chunks[i]) >= thresholds_.commonWord;
        if (weighed && japanese && ((english_.Score(before) < kGrammarWord && seldom) || !englishToo)) {
            evidence[i].reset();
            judged[i].english = false;
            judged[i].verdict = Verdict::Japanese;
            judged[i].margin = 0;
            judged[i].weighed = false;
            continue;
        }
        // The particle needs a noun before it: after a word English seldom
        // uses as one (how, want) and often puts it after, it is the
        // English (kore ha how to douga: How to, not howと), the
        // particle offered.
        if (!judged[i].english && !seldom && SeldomNoun(before)) {
            evidence[i].reset();
            judged[i].english = true;
            judged[i].word = true;
            judged[i].written = EnglishWritten(chunks[i]);
            judged[i].verdict = Verdict::Undecided;
            judged[i].margin = 0;
            judged[i].weighed = false;
        }
    }
    // Before a case particle a word is a noun or a name (目が, UIを); an
    // English word English seldom writes as a noun (me, he: SeldomNoun)
    // that reads as a Japanese word is that word there, the English
    // offered (me ga itai: 目が, ki wo kiru: 木を), when the sentence has
    // Japanese in it. Not a name, an acronym or a word written by its own
    // name (UI, OK), nor one typed with capitals, nor one right after
    // English (love me ga suki: the English it is part of).
    for (std::size_t i = 0; i + 1 < n; ++i) {
        // English, or weighed (the weights may yet take it as English:
        // sore ha at the start).
        if (!(judged[i].english || evidence[i]) || judged[i + 1].english || (i > 0 && judged[i - 1].english) ||
            !IsTypedParticle(chunks[i + 1], ParticleRole::EndsPhrase)) {
            continue;
        }
        const auto& keys = chunks[i];
        if (keys.empty() || !std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; })) continue;
        // Japanese other than the particle: a word no English reads (itai,
        // kiru), however short, or a Japanese word English seldom uses
        // (ii: いい, not II).
        bool japanese = false;
        for (std::size_t k = 0; k < n && !japanese; ++k) {
            if (k == i || k == i + 1 || judged[k].english) continue;
            const Evidence other = evidence[k] ? *evidence[k] : Glance(chunks[k]);
            japanese = other.readable && (other.englishScore < thresholds_.knownWord ||
                                          (other.englishScore < thresholds_.commonWord && converter_.IsWord(other.kana)));
        }
        if (!japanese) continue;
        const Evidence e = Gather(keys);
        if (!e.readable || !e.japaneseWord || e.name || e.ownForm || e.acronym || !SeldomNoun(keys)) continue;
        evidence[i].reset();
        judged[i].english = false;
        judged[i].word = false;
        judged[i].written = keys;
        judged[i].verdict = Verdict::Undecided;
        judged[i].margin = 0;
        judged[i].weighed = false;
    }
    // The weighed chunks' languages together, the likeliest sequence
    // (Viterbi): a state is the English run before (none, one, two or
    // more), whether Japanese came before, and whether the run has an
    // English grammar word in it; each chunk weighed with the chunks after
    // it too.
    constexpr int kStates = 12;
    const auto stateOf = [](std::size_t run, bool japanese, bool grammar) {
        return static_cast<int>(std::min<std::size_t>(run, 2) * 4 + (japanese ? 2 : 0) + (grammar ? 1 : 0));
    };
    // Each chunk's ln odds of English in each state.
    std::vector<std::array<double, kStates>> logits(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!evidence[i]) continue;
        // The last chunk, the one being typed, has nothing after it yet: as
        // Space weighs it.
        const AttributionWeights& weights = i + 1 < n ? sentenceWeights_ : spaceWeights_;
        for (int s = 0; s < kStates; ++s) {
            logits[i][s] = EnglishLogit(weights, *evidence[i], static_cast<std::size_t>(s / 4), (s & 2) != 0, (s & 1) != 0,
                                        ahead[i]);
        }
    }
    // Chunk i in state s taken as `english`: what it costs (-ln p) and the
    // state after it; none when a rule decided the other language.
    struct Move {
        double cost;
        int next;
    };
    const auto move = [&](std::size_t i, int s, bool english) -> std::optional<Move> {
        double cost = 0;
        if (evidence[i]) {
            const double logit = logits[i][s];
            cost = std::log1p(std::exp(english ? -logit : logit));
            // A chunk already shown changes only when the sentence says so
            // plainly.
            if (i + 1 < n && english != judged[i].english) cost += kShownChunk;
        } else if (english != judged[i].english) {
            return std::nullopt;
        }
        const double score = evidence[i] ? evidence[i]->englishScore : english_.Score(chunks[i]);
        const std::size_t run = static_cast<std::size_t>(s / 4);
        const bool japanese = (s & 2) != 0;
        const bool grammar = (s & 1) != 0;
        return Move{cost, english ? stateOf(run + 1, japanese, grammar || score >= kGrammarWord) : stateOf(0, true, false)};
    };
    std::vector<std::array<SentenceStep, kStates>> steps(n + 1);
    steps[0][stateOf(0, false, false)].cost = 0;
    for (std::size_t i = 0; i < n; ++i) {
        for (int s = 0; s < kStates; ++s) {
            const SentenceStep& at = steps[i][s];
            if (at.cost == kNoPath) continue;
            for (const bool english : {false, true}) {
                const auto m = move(i, s, english);
                if (!m) continue;
                SentenceStep& to = steps[i + 1][m->next];
                if (at.cost + m->cost < to.cost) to = {at.cost + m->cost, s, english};
            }
        }
    }
    // The least cost from each state to the end, for each chunk's best
    // reading with the other language (its margin).
    std::vector<std::array<double, kStates>> rest(n + 1);
    rest[n].fill(0);
    for (std::size_t i = n; i-- > 0;) {
        rest[i].fill(kNoPath);
        for (int s = 0; s < kStates; ++s) {
            for (const bool english : {false, true}) {
                if (const auto m = move(i, s, english)) rest[i][s] = std::min(rest[i][s], m->cost + rest[i + 1][m->next]);
            }
        }
    }
    const auto bestWith = [&](std::size_t i, bool english) {
        double best = kNoPath;
        for (int s = 0; s < kStates; ++s) {
            if (steps[i][s].cost == kNoPath) continue;
            if (const auto m = move(i, s, english)) best = std::min(best, steps[i][s].cost + m->cost + rest[i + 1][m->next]);
        }
        return best;
    };
    int state = 0;
    for (int s = 1; s < kStates; ++s) {
        if (steps[n][s].cost < steps[n][state].cost) state = s;
    }
    std::vector<bool> path(n);
    for (std::size_t i = n; i-- > 0;) {
        const SentenceStep& step = steps[i + 1][state];
        path[i] = step.english;
        state = step.from;
    }
    std::wstring run;
    std::size_t englishBefore = 0;
    bool japaneseBefore = false;
    for (std::size_t i = 0; i < n; ++i) {
        auto& j = judged[i];
        if (evidence[i]) {
            const bool english = path[i];
            j.margin = bestWith(i, !english) - bestWith(i, english);
            j.verdict = VerdictOf(*evidence[i], english, j.margin);
            if (english && !j.english) {
                j.written = SpelledEnglish(chunks[i], englishBefore, japaneseBefore, spelling, run);
            } else if (!english) {
                j.written = chunks[i];
            }
            j.english = english;
        }
        if (j.english) {
            run += j.written + L" ";
            ++englishBefore;
        } else {
            run.clear();
            englishBefore = 0;
            japaneseBefore = true;
        }
    }
    // Where English ends and Japanese follows: the last chunk the weights
    // took as English, after English and before Japanese (or the end), is
    // Japanese when it is a particle English seldom puts after the word
    // before it (how to de shiraberu: で, face to face no renshuu: の), or
    // a word English hardly uses whose letters are no likelier English
    // (by the way tte iikata: って, step by step nara: なら); not a name.
    // Only when the sentence has Japanese other than it.
    for (std::size_t i = 1; i < n; ++i) {
        if (!evidence[i] || !judged[i].english || !judged[i - 1].english) continue;
        if (i + 1 < n && judged[i + 1].english) continue;
        bool japanese = false;
        for (std::size_t k = 0; k < n && !japanese; ++k) japanese = k != i && !judged[k].english;
        if (!japanese) continue;
        const Evidence& e = *evidence[i];
        std::wstring before = judged[i - 1].written;
        if (const auto space = before.find_last_of(L' '); space != std::wstring::npos) before.erase(0, space + 1);
        before = lowered(std::move(before));
        constexpr double kEnglishLetters = 5.0;
        const bool particle = e.particle && SeldomAfter(before, chunks[i]);
        const bool word = e.readable && !e.name && e.englishScore < thresholds_.knownWord && e.letterOdds < kEnglishLetters;
        if (!particle && !word) continue;
        judged[i].english = false;
        judged[i].written = chunks[i];
        judged[i].verdict = Verdict::Undecided;
        judged[i].margin = 0;
    }
    const auto isLetters = [](std::wstring_view keys) {
        return !keys.empty() && std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    };
    // An isolated non-particle chunk sandwiched inside an otherwise all-English
    // grammatical sentence (4+ English words including English grammar) is an
    // English term or typo (e.g. "They use nano or vim...", "Make srue the
    // backup..."), not a stray Japanese word.
    if (n >= 5) {
        std::size_t jpCount = 0;
        std::size_t jpAt = 0;
        bool hasGrammar = false;
        for (std::size_t i = 0; i < n; ++i) {
            if (!judged[i].english) {
                ++jpCount;
                jpAt = i;
            } else {
                const double sc = evidence[i] ? evidence[i]->englishScore : english_.Score(chunks[i]);
                if (sc >= kGrammarWord) hasGrammar = true;
            }
        }
        if (jpCount == 1 && hasGrammar && jpAt > 0 && jpAt + 1 < n && isLetters(chunks[jpAt]) &&
            !IsTypedParticle(chunks[jpAt], ParticleRole::EndsPhrase)) {
            judged[jpAt].english = true;
            judged[jpAt].word = true;
            judged[jpAt].written = chunks[jpAt];
            judged[jpAt].verdict = Verdict::Undecided;
            judged[jpAt].margin = 0;
        }
    }
    // An English sentence (every chunk English): written as English Auto
    // writes it.
    const bool englishSentence = n > 0 && std::all_of(judged.begin(), judged.end(), [](const Judgement& j) { return j.english; });
    if (englishSentence) {
    // Written as English Auto writes it: slips put right with the
    // English before (meetin: meeting) and looked at again with the word
    // after (enough tim to: time); names only with capitals inside
    // (GitHub), not words a name list also has (cup, apple).
    if (spelling) {
        // All capitals (API) only for no English word (it: not IT).
        const auto asEnglish = [&](const std::wstring& word) {
            const auto named = WrittenAs(word, false);
            const bool inside = named.size() > 1 && std::any_of(named.begin() + 1, named.end(),
                                                                [](wchar_t c) { return std::iswupper(c) != 0; });
            const bool allCapitals = std::none_of(named.begin(), named.end(), [](wchar_t c) { return std::iswlower(c) != 0; });
            std::wstring lower = word;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            const bool acronym = allCapitals && english_.Score(lower) < thresholds_.knownWord;
            return inside && (!allCapitals || acronym) ? named : word;
        };
        std::wstring before;
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            if (isLetters(chunks[i])) {
                const auto spelled = spelling->Spell(chunks[i], before);
                std::wstring word = spelled.word;
                // Only auto-rewrite via Recheck on low-frequency / unlikely words
                // (e.g. "enough tim to" -> "time"); never silently overwrite ordinary
                // real English words (cafe, gate, tag, bake, onto, node, late) or
                // known product/tool names (vim).
                if (!spelled.corrected && i + 1 < chunks.size() &&
                    english_.Score(chunks[i]) < thresholds_.knownWord &&
                    AsName(chunks[i], true) == chunks[i]) {
                    if (const auto meant = spelling->Recheck(chunks[i], before, chunks[i + 1])) word = *meant;
                }
                judged[i].written = asEnglish(word);
            }
            before += judged[i].written + L" ";
        }
    }
    }
    return judged;
}

bool ChunkJudge::EnglishThenJapanese(std::wstring_view keys) const {
    if (english_.Score(keys) >= thresholds_.knownWord) return false;
    if (names_ && !names_->ForEnglish(keys, 1).empty()) return false;
    constexpr std::wstring_view kStarts[] = {L"wo", L"ga", L"ni", L"de", L"ha", L"wa", L"mo", L"no", L"to"};
    for (std::size_t at = 1; at + 2 <= keys.size(); ++at) {
        const auto rest = keys.substr(at);
        if (std::none_of(std::begin(kStarts), std::end(kStarts),
                         [&](std::wstring_view particle) { return rest.starts_with(particle); })) {
            continue;
        }
        bool readable = true;
        for (const auto& token : ReadRomaji(table_, rest)) readable = readable && !token.leftover;
        bool englishReadable = true;
        for (const auto& token : ReadRomaji(table_, keys.substr(0, at))) {
            englishReadable = englishReadable && !token.leftover;
        }
        if (readable && !englishReadable) return true;
    }
    return false;
}

}  // namespace tekito::japanese
