#pragma once

#include "Attribution/AttributionWeights.h"
#include "Japanese/Text/WrittenForms.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {
class EnglishSpelling;
class IFrequencyProvider;
class IPhraseContextProvider;
}

namespace tekito::japanese {

class JapaneseConverter;
class KeyConverter;
class Loanwords;
class RomajiTable;
class WrittenForms;
class LetterOdds;

// Mixed typing: Japanese and English typed in chunks, a Space after each.
// Judges whether a chunk of keys is English or Japanese.
//
// English: keys that make no kana and are an English word, or that no slip
// makes Japanese (chatgpt); keys using letters romaji keeps for small kana
// (l, x, v, q, c) that are a known word; a well-known name (API, GitHub);
// and a common English word that reads as Japanese only at a high cost.
// A chunk that reads both ways is English in English (two English chunks
// before it); in Japanese, English only when Japanese text writes it in
// Latin letters often (API, but not take). "push site" is Japanese.
class ChunkJudge final {
public:
    struct Thresholds {
        // log10 scores of the frequency pack.
        double commonWord{4.0};
        double knownWord{2.5};
        double listedWord{0.9};
        // The Japanese reading's cost per kana, in the connection matrix's
        // units, from which a common English word is taken as English.
        std::int64_t costPerKana{2300};
        // A name of the japanese-english pack this well known (log2 of
        // Wikipedia editions) is English even when it reads as romaji.
        double knownName{6.5};
        // Romaji that reads as one dictionary word this cheaply per kana
        // (さけ, かみ, して) is everyday Japanese: the user puts it right
        // to English twice before Mix learns it (EverydayJapanese).
        std::int64_t everydayPerKana{2000};
    };

    ChunkJudge(const RomajiTable& table, const JapaneseConverter& converter, const KeyConverter* slips,
               const IFrequencyProvider& english, const Loanwords* names, Thresholds thresholds) noexcept
        : table_(table), converter_(converter), slips_(slips), english_(english), names_(names),
          thresholds_(thresholds) {}
    // With the default thresholds. (A separate constructor, not "= {}":
    // GCC and Clang cannot use a nested struct's member initializers in a
    // default argument of the class that holds it.)
    ChunkJudge(const RomajiTable& table, const JapaneseConverter& converter, const KeyConverter* slips,
               const IFrequencyProvider& english, const Loanwords* names) noexcept
        : ChunkJudge(table, converter, slips, english, names, Thresholds{}) {}

    // How a word is written by its own name (ram: RAM, asrock: ASRock);
    // nullptr: off.
    void SetWrittenForms(const WrittenForms* forms) noexcept { forms_ = forms; }
    // Names from Wikidata (the english-names pack, plain English words left
    // out): how English taken as English is written when it is a name with
    // capitals (csv: CSV, deepl: DeepL, redis: Redis); nullptr: off. It
    // writes words, never decides their language.
    void SetEnglishNames(const WrittenForms* names) noexcept { englishNames_ = names; }
    // Names of software, services, companies and brands from Wikidata (the
    // product-names pack: zapier: Zapier; safari: Safari only among
    // Japanese), written the same way; nullptr: off.
    void SetProductNames(const WrittenForms* names) noexcept { productNames_ = names; }
    // How `keys` are written as English in Japanese text, whatever language
    // they were taken as (jira: Jira, csv: CSV, data: data).
    [[nodiscard]] std::wstring EnglishWritten(std::wstring_view keys) const { return WordAsWritten(keys, true); }
    // Keys taken as English after these chunks (as Judge's arguments), as
    // Judge writes English: by their name, or put right as English Auto
    // does (safati: Safari); for a chunk the sentence takes as English
    // after all.
    [[nodiscard]] std::wstring SpelledEnglish(std::wstring_view keys, std::size_t englishBefore, bool japaneseInSentence,
                                              const EnglishSpelling* spelling, std::wstring_view before) const;
    // How English the letters are against romaji (cappuccino against
    // kyouha), for English no list has; nullptr: off.
    void SetLetterOdds(const LetterOdds* odds) noexcept { letterOdds_ = odds; }
    // How often English puts one word after another, asked for when first
    // needed (a Japanese particle that is an English word too, after
    // English: api to, want to).
    void SetEnglishPhrases(std::function<const IPhraseContextProvider*()> phrases) { phrases_ = std::move(phrases); }
    // The weights a chunk is weighed by, as Space judges it and in a whole
    // sentence (AttributionWeights.h's fitted ones by default; tests set
    // weights of known values).
    void SetWeights(const AttributionWeights& space, const AttributionWeights& sentence) noexcept {
        spaceWeights_ = space;
        sentenceWeights_ = sentence;
    }
    // `keys` may be the start of a common English word (meetin: meeting), so
    // Mix's live conversion leaves them as typed.
    [[nodiscard]] bool MayStartEnglishWord(std::wstring_view keys) const noexcept;
    // `keys` read as one everyday Japanese word (Thresholds::everydayPerKana).
    [[nodiscard]] bool EverydayJapanese(std::wstring_view keys) const;
    // How sure the language of a chunk is (Article 5's four kinds): sure
    // either way; close, so both are offered (Undecided); or nothing reads
    // it as either language (Unknown), both offered too.
    enum class Verdict : std::uint8_t { Japanese, English, Undecided, Unknown };
    struct Judgement {
        bool english{false};
        // The English as it is written (GitHub, API), or the keys.
        std::wstring written;
        Verdict verdict{Verdict::Japanese};
        // ln odds of the language taken against the other, the best reading
        // with the other one against it (0: decided by a rule).
        double margin{0};
        // It reads as either language: the other one is offered too.
        [[nodiscard]] bool Either() const noexcept {
            return verdict == Verdict::Undecided || verdict == Verdict::Unknown;
        }
        // A known English word or name (not just keys that make no kana).
        bool word{false};
        // Japanese: the keys as meant, when they are a slip of a particle
        // (dr: de), too short for slip correction.
        std::wstring meant;
        // Japanese: the word English took from Japanese the keys are (sake:
        // 酒), to come first.
        std::wstring taken;
        // English: a sentence typed without spaces, with its spaces (See you
        // on Monday), offered after the keys as typed (Article 2, 5.3).
        std::wstring spaced;
        // Decided by the weights (AttributionWeights), not by a rule.
        bool weighed{false};
    };
    // `keys`: lower-case letters. `englishBefore`: English chunks right
    // before this one. `japaneseInSentence`: the sentence so far has
    // Japanese in it; without, English chunks before make it an English
    // sentence (do you, nice to). `spelling`: English Auto's spelling, to
    // take keys that are no word as the English word with a slip in it
    // (rveiew: review), with `before` the English typed before them;
    // keys a slip correction makes Japanese of stay Japanese.
    // `englishSentences`: an English sentence typed without spaces
    // (seeyouonmonday) is English, written as typed, with its spaces to
    // offer (`spaced`; JapaneseOptions::spacelessEnglish). `englishFirst`: keys that read as either language
    // are English (MixSettings::englishFirst); otherwise as the sentence
    // goes, Japanese unless it reads as English.
    [[nodiscard]] Judgement Judge(std::wstring_view keys, std::size_t englishBefore,
                                  bool japaneseInSentence = true, const EnglishSpelling* spelling = nullptr,
                                  std::wstring_view before = {}, bool englishSentences = true,
                                  bool englishFirst = false) const;
    // The word English writes with a hyphen that `keys` (letters, no
    // hyphen) are typed without one, as it is written (usbc: USB-C), to
    // offer; nothing when there is none.
    [[nodiscard]] std::optional<std::wstring> Hyphenated(std::wstring_view keys) const;
    // Keys that are a word English took from Japanese (sake: 酒, sushi:
    // 寿司, tsunami: 津波): a common word `kana` reads as, not
    // in katakana (English's own words Japanese took, デモ, メモ, are), has
    // the keys among its English meanings (the converter's EnglishTies).
    [[nodiscard]] std::optional<std::wstring> TakenFromJapanese(std::wstring_view keys, std::wstring_view kana) const;
    // A little-known name the keys are written as (meetin: MEETin), only
    // offered as a candidate after the keys as typed.
    [[nodiscard]] std::optional<std::wstring> OfferedName(std::wstring_view keys) const;
    // A written form of its own (always, or among Japanese), not one only
    // offered as a candidate.
    [[nodiscard]] std::optional<WrittenForms::Form> OwnForm(std::wstring_view lower) const;

    // Japanese with English words typed into it without spaces
    // (reflectsareta: reflect + sareta, kyouhameetinggaarimasu: kyouha +
    // meeting + gaarimasu): the pieces, when the keys do not read as
    // natural Japanese and the pieces do. Only English spelled right (a
    // known word or name) is taken; one or two of them.
    struct Piece {
        bool english{false};
        std::wstring keys;
        // English: as written (GitHub); Japanese: the kana.
        std::wstring text;
    };
    [[nodiscard]] std::optional<std::vector<Piece>> Split(std::wstring_view keys) const;
    // Letters romaji typing hardly uses (l, q, x, v, c without h, and with
    // `lastConsonant` a word ending in a consonant other than n): `word` is
    // English, not kana.
    [[nodiscard]] static bool ForeignLetters(std::wstring_view word, bool lastConsonant = true) noexcept;

    // What a chunk's keys tell of each language, nothing decided: the same
    // keys give the same evidence wherever they are (Article 5's evidence
    // layer; the context is the sequence's).
    struct Evidence {
        std::size_t length{0};
        bool letters{false};   // a to z only
        bool readable{false};  // romaji reads all of it
        std::wstring kana;
        // Letters romaji uses only for small kana and ヴ (l, q, x, v, c
        // without h).
        bool rareLetters{false};
        // log10 score of the frequency pack (0: not listed).
        double englishScore{0};
        // A well-known name, or one written with capitals inside (GitHub).
        bool name{false};
        // A written form of its own (RAM), and one all in capitals.
        bool ownForm{false};
        bool acronym{false};
        // How often Japanese text writes it in Latin letters (log10 per
        // million sentences); none when it does not or the counts are
        // missing.
        std::optional<double> inJapaneseText;
        // ln odds of English letters against romaji (LetterOdds; 0: none).
        double letterOdds{0};
        // The best Japanese conversion's cost per kana (connection matrix
        // units), of the reading a slip correction makes when romaji cannot
        // read the keys; none when the keys make no kana or nothing
        // converts.
        std::optional<double> japaneseCostPerKana;
        bool japaneseWord{false};  // one dictionary word
        bool katakana{false};      // the best conversion is all katakana
        // A loanword written in katakana as the romaji spells it (anime).
        bool ownKatakana{false};
        // English run into Japanese after it (pcwotukau), and Japanese with
        // English typed into it that splits (meetingde).
        bool englishThenJapanese{false};
        bool splits{false};
        // Keys romaji cannot read that a slip correction makes Japanese of.
        bool slipMakesJapanese{false};
        // English Auto puts the keys right to another word (rveiew: review).
        bool spelledAsWord{false};
        // ... and how well known the word is (log10 score; 0: none).
        double spelledScore{0};
        // Known English words that make up all of it (seeyouonmonday).
        std::size_t runTogetherWords{0};
        // A particle (ni, de, ga, to), and keys that start with one as the
        // conversion reads them, as a chunk after English does (ninikki
        // after note: に日記; not yakitsukete: 焼き付けて).
        bool particle{false};
        bool startsWithParticle{false};
        bool startsWithWo{false};  // を, which starts no word
    };
    [[nodiscard]] Evidence Gather(std::wstring_view keys, const EnglishSpelling* spelling = nullptr) const;
    // What the start of a chunk tells to the chunks before it: the letters
    // up to the first mark, how romaji reads them, their English score,
    // their conversion and the particle it starts with (the rest of the
    // evidence left out).
    [[nodiscard]] Evidence Glance(std::wstring_view keys) const;

    // A whole sentence typed in chunks (keys without the punctuation after
    // them), judged as a whole: first left to right as typed, then each
    // chunk again with the English and Japanese on both sides of it (my
    // name is tanaka, ここに急に English wo).
    // `sentenceStarts`: for each chunk, it surely starts a sentence
    // (NoSentenceOpener); none when not given.
    [[nodiscard]] std::vector<Judgement> JudgeSentence(const std::vector<std::wstring>& chunks,
                                                       const EnglishSpelling* spelling = nullptr,
                                                       bool englishSentences = true,
                                                       const std::vector<bool>& sentenceStarts = {}) const;
    // Keys that are a particle no sentence starts with and a common English
    // word (no code: not の; he): at the start of a sentence they are the
    // English word. Not a word of one kana a sentence may start with (ha:
    // 歯, ne: 根), nor a vowel alone (MixSettings::singleVowelKana).
    [[nodiscard]] bool NoSentenceOpener(std::wstring_view keys) const;
    // Whether English seldom writes `word` after "the", against how common
    // it is: a pronoun, verb or the like (me, he, make), not a noun or a
    // name (UI, game, AI); by the phrase pack.
    [[nodiscard]] bool SeldomNoun(std::wstring_view word) const;

private:
    // Judge, keeping the evidence of a chunk weighed in `gathered` (for
    // JudgeSentence).
    [[nodiscard]] Judgement JudgeKeeping(std::wstring_view keys, std::size_t englishBefore, bool japaneseInSentence,
                                         const EnglishSpelling* spelling, std::wstring_view before,
                                         bool englishSentences, bool englishFirst, Evidence* gathered) const;
    [[nodiscard]] Judgement JudgeLanguage(std::wstring_view keys, std::size_t englishBefore, bool japaneseInSentence,
                                          const EnglishSpelling* spelling, std::wstring_view before,
                                          bool englishSentences, bool englishFirst, Evidence* gathered) const;
    // `written` in small letters as a name writes it (CSV), or as it is.
    // `inJapanese`: among Japanese, where a name that is a word too is
    // written as the name (safari: Safari).
    [[nodiscard]] std::wstring AsName(std::wstring written, bool inJapanese = true) const;
    // How English writes `word` (GitHub, Google, nice); `inJapanese`: in a
    // Japanese sentence, where a word that is plain English too is written
    // by its name (line: LINE).
    // A word split off as English, written by its own name, but a common
    // word not as a name list's acronym (is, not IS).
    [[nodiscard]] std::wstring WordAsWritten(std::wstring_view word, bool inJapanese) const;
    [[nodiscard]] std::wstring WrittenAs(std::wstring_view word, bool inJapanese = true) const;
    // How English writes keys (github: GitHub, ram: RAM): a name, a word,
    // and a written form of its own all in capitals; `englishSoFar`: in an
    // English sentence, where a word that is plain English too (line) is
    // not written by its own name.
    struct EnglishForm {
        std::wstring written;
        bool name{false};
        bool word{false};
        bool acronym{false};
    };
    [[nodiscard]] EnglishForm FormOf(std::wstring_view keys, double score, bool englishSoFar) const;
    // What the chunks after a chunk tell of it, for a whole sentence: the
    // next starts with a particle (meeting dehanasu; wo apart), the next is
    // plainly Japanese, one after it is.
    struct Ahead {
        bool nextParticle{false};  // other than wo
        bool nextWo{false};
        bool nextJapanese{false};
        bool japaneseAfter{false};
        // The chunk after the next starts with a particle (rest api to
        // graphql wohikaku: と).
        bool particleAfterNext{false};
    };
    // ln odds of English for a chunk with this evidence among these chunks
    // (AttributionWeights).
    [[nodiscard]] double EnglishLogit(const AttributionWeights& weights, const Evidence& evidence,
                                      std::size_t englishBefore, bool japaneseInSentence, bool grammarBefore,
                                      const Ahead& ahead = {}) const;
    // English text with a grammar word in it (is, the, a).
    [[nodiscard]] bool GrammarIn(std::wstring_view text) const;
    // An English word run into Japanese after it, starting with a particle
    // (pcwotukau: pcを使う); not when the keys are an English word.
    [[nodiscard]] bool EnglishThenJapanese(std::wstring_view keys) const;
    // English typed without spaces (seeyouonmonday): the fewest known words
    // that make up all the keys, as English writes them (See, you, on,
    // Monday); nothing when no such words do.
    [[nodiscard]] std::optional<std::vector<std::wstring>> EnglishWords(std::wstring_view keys) const;

    const RomajiTable& table_;
    const JapaneseConverter& converter_;
    const KeyConverter* slips_;
    const IFrequencyProvider& english_;
    const Loanwords* names_;
    const WrittenForms* forms_{nullptr};
    const WrittenForms* englishNames_{nullptr};
    const WrittenForms* productNames_{nullptr};
    const LetterOdds* letterOdds_{nullptr};
    std::function<const IPhraseContextProvider*()> phrases_;
    // English puts `particle` (to, no) after `word` no more than twice as
    // often as after any word (coffee to, api no; not want to, have no). A
    // word the phrases have seen too seldom to tell is a name (graphql).
    [[nodiscard]] bool SeldomAfter(std::wstring_view word, std::wstring_view particle) const;
    // `keys` (lower case) read as `kana` are a common katakana loanword
    // spelled as romaji, the English it comes from spelled otherwise
    // (botan: ボタン, button; not piano).
    [[nodiscard]] bool LoanwordSpelled(std::wstring_view keys, std::wstring_view kana) const;
    // How often English writes `word` right after `context`, against how
    // often its frequency alone would put it there (want to: 24, coffee to:
    // 0.4); none when that would be too few to tell.
    [[nodiscard]] std::optional<double> ShareAfter(std::wstring_view word, std::wstring_view context) const;
    // English after `before` + `particle` (to, no) + `after` rather than
    // the particle joining two nouns: the same word again (face to face),
    // or a word English writes after the particle far more than as a noun
    // (to go, to the) after one it writes more as a noun (coffee) or puts
    // the particle after (welcome to). Not two verbs (push to pull, start
    // to stop: と).
    [[nodiscard]] bool EnglishAcross(std::wstring_view before, std::wstring_view particle, std::wstring_view after) const;
    Thresholds thresholds_;
    AttributionWeights spaceWeights_{kSpaceWeights};
    AttributionWeights sentenceWeights_{kSentenceWeights};
};

}  // namespace tekito::japanese
