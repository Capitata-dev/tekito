#pragma once

#include "Attribution/ChunkJudge.h"
#include "Japanese/Conversion/JapaneseConverter.h"
#include "Japanese/Text/KanjiSets.h"
#include "Japanese/Conversion/SentenceReranker.h"
#include "Japanese/Conversion/SpanReranker.h"
#include "Special/SpecialConversions.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tekito {
class EnglishSpelling;
}

namespace tekito::japanese {

class ChunkJudge;
class JapaneseLearningStore;
class KeyConverter;
class JapaneseUserDictionary;
class Loanwords;
class PostalCodes;
class RomajiTable;
class AiJudge;
class KanaSlips;

// How a phrase (or the whole text before conversion) is written.
enum class KanaForm : std::uint8_t {
    Hiragana,
    Katakana,
    HalfWidthKatakana,
    FullWidthAlphanumeric,  // the keys as typed, full-width (F9)
    HalfWidthAlphanumeric,  // the keys as typed (F10)
};

// Which marks the 、 and 。 keys write (JapaneseOptions::punctuation).
enum class PunctuationStyle : std::uint8_t {
    ToutenKuten,   // 、。
    CommaPeriod,   // ，．
    CommaKuten,    // ，。
    ToutenPeriod,  // 、．
};

// A run of the text shown while composing, for underlining.
struct PreeditSegment {
    std::wstring text;
    bool converted{false};
    bool focused{false};
    // Mixed typing: chunks before the one being typed, held with it until
    // Enter so the sentence is judged as a whole.
    bool settled{false};
    // Mixed typing: taken as English.
    bool english{false};
    // Shown as kana while the conversion waits (SetDisplayDelays), and to
    // become kanji (or katakana) once it is shown.
    bool pending{false};
    // Mixed typing: it reads as either language, or as neither, so both are
    // offered (ChunkJudge::Verdict Undecided, Unknown).
    bool undecided{false};
};

// The text being typed in Japanese mode, before it is committed.
//
// Keys go through the romaji table as they are typed; keys that may still
// become kana ("k", "n", "ky") stay pending. Space converts the text into
// phrases with the converter (without one, between hiragana and katakana);
// Space again steps through the focused phrase's candidates. F6-F10 and
// Muhenkan write the focused phrase (or, before conversion, the whole text)
// in another form. After any of those, the next key the caller sees commits
// the text, as in Microsoft IME.
// What the sentence check knows of each sentence it chooses among
// (JapaneseComposer::CheckedSentences::features): the sentence model's
// weighted log probability and the prior for its place, whether it is a
// whole text read with other phrase breaks, its rank, the converter's
// cost over the first in thousands, its phrases' PhraseSignal values over
// the first's, how many phrases differ, and whether the topic keeps the
// first over it (KeepsTopic).
enum SentenceFeature : std::size_t {
    kFeatureModel,
    kFeaturePrior,
    kFeatureWhole,
    kFeatureRank,
    kFeatureCost,
    kFeatureSignals,
    kFeatureChanged = kFeatureSignals + 5,
    kFeatureKeepsTopic,
    kFeatureLength,
    kSentenceFeatures
};

// The Japanese composition: keys in, kana, conversion, candidates,
// committed text out. Japanese mode uses it as it is; Mix
// (Modes/Mix/MixComposer) composes the same way chunk by chunk, with the
// virtual functions below where it differs (each one's default is
// Japanese mode's). Its code is split by module:
//   JapaneseComposer.cpp       settings, committing, context, what shows
//   ComposerTyping.cpp         keys to kana, the caret, deleting
//   ComposerLive.cpp           live conversion
//   ComposerPredictions.cpp    predictions, forgetting what was learned
//   ComposerConversion.cpp     reading to phrases, moving between them
//   ComposerCandidates.cpp     what a candidate list holds and its order
//   ComposerSlips.cpp          slips undone
//   ComposerSentenceCheck.cpp  the sentence model and the AI choosing
//   ComposerEnglish.cpp        English typed into Japanese
//   ComposerShared.h           helpers those files share
class JapaneseComposer {
public:
    explicit JapaneseComposer(const RomajiTable* table = nullptr) noexcept : table_(table) {}
    virtual ~JapaneseComposer() = default;
    JapaneseComposer(const JapaneseComposer&) = default;
    JapaneseComposer& operator=(const JapaneseComposer&) = default;

    void SetTable(const RomajiTable* table) noexcept;
    [[nodiscard]] const JapaneseConverter* Converter() const noexcept { return converter_; }
    void SetConverter(const JapaneseConverter* converter) noexcept {
        converter_ = converter;
        if (converter_) converter_->SetNotationLevel(notationLevel_);
        SyncConverter();
        UpdateJoinedStart();
    }
    // Converts the keys as typed, correcting slips in them (tried first on
    // Space; nullptr leaves conversion to the kana as typed).
    void SetKeyConverter(const KeyConverter* keyConverter) noexcept { keyConverter_ = keyConverter; }
    // English words for katakana candidates (ミーティング -> meeting), offered
    // right after them; nullptr offers none.
    void SetLoanwords(const Loanwords* loanwords) noexcept { loanwords_ = loanwords; }
    // How a word in small letters is written, when with capitals (iphone:
    // iPhone); and whether a word written so with a small letter first
    // stays as typed (iPhone, macOS: not いPhone, まcOS).
    void SetWrittenAs(std::function<std::optional<std::wstring>(std::wstring_view)> writtenAs) {
        writtenAs_ = std::move(writtenAs);
    }
    void SetCasedWords(bool on) noexcept { casedWords_ = on; }
    // Japanese mode: the part of speech kana after letters as typed follow
    // (a noun's: NHKの, SNSに), and how letters typed may be written as a
    // name, offered after them (IPS: iPS).
    void SetLetterContext(std::uint16_t context) noexcept { letterContext_ = context; }
    void SetLetterNames(std::function<std::vector<std::wstring>(std::wstring_view)> names) {
        letterNames_ = std::move(names);
    }
    // Candidates use only kanji in `range` (教育, 常用, 人名用 from `sets`).
    void SetKanjiSets(const KanjiSets* sets) noexcept { kanjiSets_ = sets; }
    [[nodiscard]] const KanjiSets* KanjiSetsInUse() const noexcept { return kanjiSets_; }
    void SetKanjiRange(KanjiRange range, int grade = 6, bool names = false) noexcept {
        kanjiRange_ = range;
        kanjiGrade_ = grade;
        kanjiNames_ = names;
    }
    // An English sentence typed without spaces (seeyouonmonday) is written
    // as English with its spaces (JapaneseOptions::spacelessEnglish).
    void SetSpacelessEnglish(bool on) noexcept { spacelessEnglish_ = on; }
    // English words typed into Japanese without spaces (reflectsareta:
    // reflectされた), found with `splitter` in Japanese mode too: first when
    // the keys make no kana, otherwise the next choice. nullptr: off.
    void SetRunTogether(const ChunkJudge* splitter) noexcept { splitter_ = splitter; }
    // Converting checks the likeliest sentences as a whole with `reranker`
    // and takes the one that reads best (not in Mix); nullptr: off.
    void SetSentenceReranker(const SentenceReranker* reranker) noexcept { reranker_ = reranker; }
    // Optional Tier-1 contextual span reranker (cascaded after Tier-0 when the
    // top-2 margin is below its escalation threshold); nullptr: off.
    void SetSpanReranker(const ISpanReranker* spanReranker) noexcept { spanReranker_ = spanReranker; }
    // The user's switch for it (on by default).
    void SetSentenceCheck(bool on) noexcept { sentenceCheck_ = on; }
    // The list also offers the phrase and the ones after it written another
    // way as a whole (AddChunkCandidates).
    void SetChunkCandidates(bool on) noexcept { chunkCandidates_ = on; }
    // How many whole texts that break the reading in other places the
    // sentence check also reads (0: only the phrases' choices).
    void SetWholeSentences(std::size_t count) noexcept { wholeSentences_ = count; }
    // How much less likely the sentence check takes them to be than its
    // last ranked sentence (nats).
    void SetWholePenalty(double penalty) noexcept { wholePenalty_ = penalty; }
    // Whether the AI model is kept from replacing the sentence check's
    // choice with one that only writes it otherwise (kana for kanji,
    // katakana for hiragana, digits for kanji numbers). Off by default: it
    // also kept kana TEKITO had not converted (きどく for 既読), costing more
    // than it saved.
    void SetKeepNotation(bool on) noexcept { keepNotation_ = on; }
    // An AI model that reads the likeliest sentences after the sentence
    // check and takes one that reads clearly better (Japanese mode only);
    // nullptr: the sentence check alone. `waits`: converting waits for its
    // answer; otherwise the sentence check's choice is shown and
    // TakeAiAnswer applies the answer once it comes.
    void SetAiJudge(const AiJudge* judge, bool waits) noexcept {
        aiJudge_ = judge;
        aiWaits_ = waits;
    }
    // The AI's answer to the conversion shown is still to come.
    [[nodiscard]] bool WaitsForAi();
    // The answer WaitsForAi waits for came (or the AI gave none).
    [[nodiscard]] bool AiAnswerCame() const;
    // Once it came (the AI no longer Asking): converts again with it, if
    // nothing was changed since. Whether what is shown changed.
    bool TakeAiAnswer();
    // The sentences it reads are put together by the converter's costs (on
    // by default) or, off, by the sum of each phrase's rank.
    void SetSentencesByCost(bool on) noexcept { sentencesByCost_ = on; }
    // The sentence check searches phrase by phrase instead (0: off, the
    // default): the `width` likeliest starts are kept after each phrase,
    // each read by the sentence model less its converter cost over the
    // first choices' at `costPerNat`; a sentence replaces the first choices
    // when it reads `margin` nats better. Whole texts with other phrase
    // breaks count `wholeCost` over the first choices.
    void SetSentenceBeam(std::size_t width, double costPerNat, double margin, double wholeCost) noexcept {
        beamWidth_ = width;
        beamCostPerNat_ = costPerNat;
        beamMargin_ = margin;
        beamWholeCost_ = wholeCost;
    }
    // How much more each candidate of `list` (indices into `candidates`,
    // best first) costs than the first, rising.
    [[nodiscard]] static std::vector<std::int64_t> CostDeltas(const std::vector<PhraseCandidate>& candidates,
                                                              const std::vector<std::size_t>& list);
    // Where in `candidates` the likeliest slip undone goes: right after the
    // first when it is `likelier`, otherwise further down; never before the
    // chunk in the other language, nor second in a chunk taken as English.
    [[nodiscard]] static std::size_t SlipPosition(const std::vector<PhraseCandidate>& candidates, bool likelier) noexcept;
    // Space (and live refine) may undo typing slips in the keys and convert
    // the reading as meant. Off: convert as typed; slip candidates stay in
    // the list. On by default, as JapaneseOptions::slipAutoApply.
    void SetSlipAutoApply(bool on) noexcept { slipAutoApply_ = on; }
    // Kana typed as said convert as the dictionary reads them (とうり: 通り,
    // せんせえ: 先生, わ: the particle は). On by default, as
    // JapaneseOptions::soundReadings.
    void SetSoundReadings(bool on) noexcept {
        soundReadings_ = on;
        SyncConverter();
    }
    // Esc steps back one stage at a time (JapaneseOptions::escStepsBack): the
    // conversion, then the kana, then the keys typed, then nothing. Off:
    // Esc goes back to the kana, then drops everything.
    void SetEscStepsBack(bool on) noexcept { escStepsBack_ = on; }
    // The keys typed for what is being composed (Mix: its chunks too, apart),
    // for showing them small (JapaneseOptions::showTypedKeys).
    [[nodiscard]] virtual std::wstring TypedKeys() const;
    // Space converts with the last phrase chosen, to put right from the end
    // (JapaneseOptions::convertFromEnd); live conversion always does.
    void SetConvertFromEnd(bool on) noexcept { convertFromEnd_ = on; }
    // How long what is typed waits before it is shown changed (0: at once):
    // keys before they show as kana (`letterMs`), and live conversion before
    // it shows (`kanjiMs`, at least `letterMs`: the keys turn into kana
    // first), counted from the last key. While the conversion waits, the
    // kana that will change are marked (PreeditSegment::pending) when
    // `marker`. Only how the text is shown changes; what Space and Enter do
    // does not. JapaneseOptions::letterDelay, kanjiDelay,
    // kanjiMarker.
    void SetDisplayDelays(std::uint32_t letterMs, std::uint32_t kanjiMs, bool marker) noexcept {
        letterDelayMs_ = letterMs;
        kanjiDelayMs_ = kanjiMs;
        pendingMarker_ = marker;
    }
    // When what is shown next changes by itself (a key turning into kana,
    // the conversion showing), in milliseconds from now; nothing when it
    // will not.
    [[nodiscard]] std::optional<std::uint32_t> NextDisplayChange() const;
    // The clock the delays are counted on, in milliseconds (tests set their
    // own; a steady clock otherwise).
    void SetClock(std::function<std::uint64_t()> clock) { clock_ = std::move(clock); }
    [[nodiscard]] bool SlipAutoApply() const noexcept { return slipAutoApply_; }
    // The first emoji for a reading shown on the first page of its list
    // (off: with the other symbols, last).
    void SetEmojiOnFirstPage(bool on) noexcept { emojiOnFirstPage_ = on; }
    // Candidates a page of the list shows, for what goes on the second
    // (UserSettings::candidateRows).
    void SetPageSize(std::size_t size) noexcept { pageSize_ = size; }
    // The list ends with what was typed in every form (AddTypedForms).
    void SetTypedForms(bool on) noexcept { typedForms_ = on; }
    // The first words' kanji written another way (異体字: 髙橋, 﨑) come
    // after a phrase's words, before the typed forms (AddVariantForms).
    void SetKanjiVariants(bool on) noexcept { kanjiVariants_ = on; }
    // How words are written, from 1 (more kanji: 下さい, 事) to 5 (more kana:
    // かわいい, おいしい); 3 as official writing does (ください, こと). The
    // converter is shared, so the level is the process's.
    void SetNotationLevel(int level) noexcept {
        notationLevel_ = level;
        if (converter_) converter_->SetNotationLevel(level);
    }
    // Live conversion converts again once typing pauses (RefineLive).
    void SetLiveRefine(bool on) noexcept { liveRefine_ = on; }
    // Converting looks for slips in the keys with `slips` (one or two keys
    // dropped, extra, a neighbor or swapped) and converts the keys as
    // meant when they read clearly better (not in Mix); nullptr: off.
    void SetKanaSlips(const KanaSlips* slips) noexcept { slips_ = slips; }
    // What `key` types when it types an opening bracket on its own (「 for
    // [ , in the width set), with the bracket that closes it.
    [[nodiscard]] std::optional<std::pair<std::wstring, std::wstring>> BracketPair(wchar_t key) const;
    // While typing: the opening bracket `key` types and its closing one,
    // both into the text, the caret between them; nothing is committed
    // (JapaneseOptions::bracketPairs). When no key types the closing one, the
    // opening one alone. Whether the pair went in.
    bool InsertBracketPair(wchar_t key);
    // Whether what is typed next starts a sentence (a particle hardly
    // starts one; Mix: English there starts with a capital). The text
    // service says so from the text before the caret; committing keeps it
    // up to date.
    virtual void SetSentenceStart(bool start) noexcept {
        sentenceStart_ = start;
        sentenceStartSure_ = true;
        UpdateJoinedStart();
    }
    // The text service could not read the text before the caret (the app
    // gives none): a sentence start is only taken for one, and nothing that
    // would be wrong in the middle of a sentence is decided by it (Mix: no
    // at a sentence start is English). Committing makes it sure again.
    void SetSentenceStartUnsure() noexcept { sentenceStartSure_ = false; }
    // Whether text ending in `before` has ended its sentence (nothing, a
    // line break, 。 . ! ? and their full-width forms).
    [[nodiscard]] static bool EndsSentence(std::wstring_view before) noexcept;
    // `text` to commit after `before`, with a half-width space between
    // Japanese (kana, kanji) and an English word (letters and digits with a
    // letter: GitHub, iPhone15) on either side, inside it and at its ends
    // against `before`: 今日は GitHub に push した. Not next to digits alone
    // or punctuation; English sentences stay as they are.
    [[nodiscard]] static std::wstring SpacedEnglish(std::wstring_view before, std::wstring_view text);
    // Whether an English word started directly after `before` needs a leading
    // space under the Japanese-English auto-spacing rule.
    [[nodiscard]] static bool NeedsSpaceBeforeEnglish(std::wstring_view before) noexcept;
    // The user's words, for conversion and predictions; null for none.
    void SetUserDictionary(const JapaneseUserDictionary* user) noexcept { userDictionary_ = user; }
    // Dates for "きょう", numbers in kanji, symbols by reading and sums for
    // "1+2=", as far as `options` has them on; null for none.
    void SetSpecialConversions(const SpecialConversions* special, SpecialConversionOptions options = {}) noexcept {
        special_ = special;
        specialOptions_ = options;
    }
    // The addresses a postal code covers, offered for 1000001 or 100-0001
    // along with the numbers; null for none.
    void SetPostalCodes(const PostalCodes* postalCodes) noexcept { postalCodes_ = postalCodes; }
    // What the user chose before puts candidates first; each commit is
    // recorded. nullptr turns learning off.
    void SetLearning(JapaneseLearningStore* learning) noexcept { learning_ = learning; }
    // Words that start with what is typed, offered below it from the second
    // kana (dictionary and learning). Off by default.
    void SetPredictionEnabled(bool enabled) noexcept { predictionEnabled_ = enabled; }
    void SetPunctuationStyle(PunctuationStyle style) noexcept { punctuation_ = style; }
    // Digits typed in Japanese: half-width (123) or, by default, full-width
    // (１２３). A period or comma between digits is a decimal point or a
    // thousands comma of the same width (3.14), not 。 or 、.
    void SetHalfWidthDigits(bool half) noexcept { halfWidthDigits_ = half; }
    // A number of one digit is full-width (３), longer ones half-width.
    void SetSingleDigitFullWidth(bool on) noexcept { singleDigitFull_ = on; }
    // How a number typed alone in a phrase converts first.
    enum class NumberStyle {
        AsTyped,     // in the width digits are typed in
        HalfWidth,   // 15
        FullWidth,   // １５
        Mixed,       // one digit full-width (３), more half-width (15)
        Kanji,       // 十五
        Official,    // 1億2,345万6,789, as official documents write numbers
    };
    void SetNumberStyle(NumberStyle style) noexcept { numberStyle_ = style; }
    // Rough numbers in kanji whatever the style: 数十人, 十数人, 二、三日.
    void SetRoughNumbersInKanji(bool on) noexcept { roughKanji_ = on; }
    // Symbols typed in Japanese that stay as they are (! ? ( )): half-width,
    // or by default full-width. The Japanese marks (、。「」・ー) are not
    // among them.
    void SetHalfWidthSymbols(bool half) noexcept { halfWidthSymbols_ = half; }
    // Letters typed in Japanese that stay letters (k, q): half-width, or by
    // default full-width (Settings makes them half-width). Converting offers
    // the other width next.
    void SetHalfWidthLetters(bool half) noexcept { halfWidthLetters_ = half; }
    // Letters, digits, symbols, spaces and half-width katakana are all output
    // in full-width.
    void SetAllFullWidth(bool on) noexcept { allFullWidth_ = on; }
    [[nodiscard]] bool AllFullWidth() const noexcept { return allFullWidth_; }
    // Hiragana or Katakana: how new text is shown while typing.
    void SetInputForm(KanaForm form) noexcept;
    [[nodiscard]] KanaForm InputForm() const noexcept { return inputForm_; }
    // The kana a field asks for (a katakana field), over InputForm while
    // typing there; nothing follows InputForm.
    void SetFieldForm(std::optional<KanaForm> form) noexcept { fieldForm_ = form; }

    // Live conversion: the text is converted as it is typed and shown so
    // (phrases more than kOpenPhrases back stay as they are); Space then
    // picks another candidate for the last phrase, typing on after it keeps
    // the choice, Enter commits what is shown and Esc shows the kana. Off,
    // Space converts as in Microsoft IME.
    void SetLiveConversion(bool on);
    [[nodiscard]] bool LiveConversion() const noexcept { return live_; }
    // Live conversion as it applies (Mix has its own, for the chunk being
    // typed: Space judges and converts each chunk).
    [[nodiscard]] virtual bool Live() const noexcept { return live_; }
    static constexpr std::size_t kOpenPhrases = 4;
    // How many phrases live conversion keeps open (for measuring).
    void SetLiveOpenPhrases(std::size_t count) noexcept { liveOpenPhrases_ = count; }
    // Live conversion, once typing pauses: the whole text converted as Enter
    // converts it (slips undone, checked as a sentence), shown until the
    // next key; Enter then takes it as shown. Whether what is shown changed.
    virtual bool RefineLive();
    // Whether a pause in typing converts the text again (RefineLive).
    [[nodiscard]] bool RefinesOnPause() const noexcept { return liveRefine_ && Live() && IsComposing(); }

    // Text is held: what is being typed (Mix: and the sentence's chunks
    // before it).
    [[nodiscard]] virtual bool IsComposing() const noexcept { return Typing(); }
    // True once converted (Space, Muhenkan, F6-F10), and while live
    // conversion shows the text converted.
    [[nodiscard]] bool IsConverted() const noexcept { return !phrases_.empty(); }
    // Live conversion is showing the text converted as typed, with no
    // phrase picked.
    [[nodiscard]] bool IsLivePreview() const noexcept { return preview_ && !phrases_.empty(); }
    // Typing, rather than picking candidates: before conversion, or while
    // the live conversion is shown.
    [[nodiscard]] bool IsTyping() const noexcept { return Typing() && (!IsConverted() || preview_); }
    // A prediction was picked (Tab) for the text being typed.
    [[nodiscard]] bool PredictionChosen() const noexcept {
        return chosenPrediction_ && *chosenPrediction_ < predictions_.size() && IsTyping();
    }
    // Whether typing a key commits the conversion first (Microsoft IME);
    // live conversion types on instead, and Mix holds the chunk until Enter.
    [[nodiscard]] virtual bool CommitsBeforeTyping() const noexcept { return IsConverted() && !Live(); }
    // Clicking a conversion candidate commits right away when there is only
    // one phrase (no other phrases or settled Mix chunks left to edit).
    [[nodiscard]] virtual bool CommitsOnCandidateClick() const noexcept { return phrases_.size() == 1; }

    // Types a key at the caret.
    virtual void Insert(wchar_t key);
    // Before conversion: removes the key or kana before the caret. After:
    // back to kana.
    virtual void Backspace();
    // Before conversion: removes the kana after the caret.
    void Delete();
    // Before conversion: moves the caret by kana (Left, Right; Home and End
    // move by a large amount).
    void MoveCaret(int delta);
    // Where the caret is in Preedit(), in characters.
    [[nodiscard]] std::size_t CaretOffset() const;
    // Back to the typed kana after a conversion; otherwise drops everything.
    void Cancel();
    // Esc: Cancel, or with SetEscStepsBack one stage back (a stage that
    // would look the same is skipped).
    void StepBack();
    // What was committed last (its last word's part of speech) is where the
    // next conversion starts from, so it reads as the sentence going on.
    // The text service forgets it when the caret is no longer right after
    // that text.
    // The content words of what was committed lately (runs of kanji or
    // katakana) go on as the sentence's other words for the language model.
    // The text just before the caret, as the app has it (not from a
    // private field): the sentence check reads on from it. Kept in memory
    // only; ForgetContext drops it. TEKITO's own commits add to it.
    void SetPrecedingText(std::wstring_view text);
    virtual void ForgetContext() noexcept {
        precedingText_.clear();
        rerankerPreceding_.clear();
        context_ = 0;
        textContext_ = 0;
        contextWords_.clear();
        recentText_.clear();
    }
    // Whether the text just committed follows English whose space it takes
    // back (Mix: Helloは, not Hello は). The caller removes the space before
    // it; asking clears it.
    [[nodiscard]] virtual bool TakeSpaceBefore() noexcept { return false; }
    [[nodiscard]] std::uint16_t Context() const noexcept { return context_; }
    // What was committed lately, as the AI model reads it before the
    // sentence (SetAiJudge); in memory only, and gone with ForgetContext.
    [[nodiscard]] const std::wstring& RecentText() const noexcept { return recentText_; }
    // The text before the caret as read from the app, or what TEKITO just
    // committed when the app gave none.
    [[nodiscard]] const std::wstring& RerankerContext() const noexcept {
        return rerankerPreceding_.empty() ? recentText_ : rerankerPreceding_;
    }
    // Evaluations: what the writer wrote just before, as if committed.
    void SetRecentText(std::wstring text) { recentText_ = std::move(text); }
    // The text before the caret in the document, read as typing starts: it
    // is what the sentence follows, for the AI model (RecentText).
    void SetTextBefore(std::wstring_view text);
    // Whether an AI model reads the conversions (SetAiJudge).
    [[nodiscard]] bool UsesAi() const noexcept { return aiJudge_ != nullptr; }
    // Whether any contextual reranker (Tier-1 span reranker or Tier-2 AI judge)
    // benefits from reading preceding document text before the caret.
    [[nodiscard]] bool UsesContext() const noexcept {
        return aiJudge_ != nullptr || (spanReranker_ != nullptr && spanReranker_->IsOpen());
    }
    // Space and Henkan: converts, then steps through the candidates.
    void Convert();
    void NextCandidate();
    // Converted, if it was not, with the focused phrase's list open (Tab).
    void ShowCandidates();
    void PreviousCandidate();
    void SelectCandidate(std::size_t index);
    // Left and Right: which phrase the candidates are for.
    virtual void MoveFocus(int delta);
    // Shift+Left and Shift+Right: the focused phrase takes one character
    // less or more, and what follows is converted again.
    void ResizeFocus(int delta);
    // Muhenkan: hiragana -> katakana -> half-width katakana -> hiragana.
    void CycleKana();
    // F6-F10. Pressing F9 or F10 again changes the letter case.
    void Transliterate(KanaForm form);

    // What to show in the document while composing.
    [[nodiscard]] std::wstring Preedit() const;
    // The kana typed so far as the converter reads them, without the keys
    // still pending.
    [[nodiscard]] std::wstring TypedReading() const { return Reading(); }
    [[nodiscard]] virtual std::vector<PreeditSegment> Segments() const;
    // The focused phrase's candidates, and whether the list is open (from
    // the second Space, or an arrow key).
    [[nodiscard]] const std::vector<PhraseCandidate>* FocusedCandidates() const noexcept;
    [[nodiscard]] std::size_t FocusedSelection() const noexcept;
    // The reading the focused phrase was converted from.
    [[nodiscard]] std::wstring FocusedReading() const;
    // The keys each phrase was read from (empty for a phrase that starts or
    // ends inside a romaji unit).
    [[nodiscard]] std::vector<std::wstring> PhraseKeys() const;
    // The phrases the sentence check last read, for the evaluation: each
    // one's reading, the candidates it read and all it had.
    struct CheckedPhrase {
        std::wstring reading;
        std::vector<std::wstring> read;
        std::vector<std::wstring> all;
    };
    [[nodiscard]] const std::vector<CheckedPhrase>& LastChecked() const noexcept { return lastChecked_; }
    // The sentences the sentence check last chose among, for the
    // evaluation and its training lists: as shown, as the model read them
    // (numbers in kanji), and how many came by rank before the whole texts.
    struct CheckedSentences {
        // The reading checked.
        std::wstring reading;
        std::vector<std::wstring> shown;
        std::vector<std::wstring> read;
        // Each one's score as the check weighed it (SentenceWeights; the
        // sentence model's alone when off), when it scored them.
        std::vector<float> scores;
        std::size_t ranked{0};
        std::size_t chosen{0};
        // Each one's SentenceFeature values; counts the checks made.
        std::vector<std::array<float, kSentenceFeatures>> features;
        std::uint64_t serial{0};
    };
    [[nodiscard]] const CheckedSentences& LastCheckedSentences() const noexcept { return lastCheckedSentences_; }
    // How the sentence check weighs what it knows of each sentence of a
    // conversion (SentenceFeature), learned from typed text
    // (zenz text no pack counted): a sentence is taken over the first when its sum is
    // more than `margin` above the first's. Off: the sentence model and
    // the prior alone, with the topic keeping the first (KeepsTopic).
    // Default values match the v1 LSTM pack; v2 Transformer packs use
    // V2Default() automatically unless SetSentenceWeights() was called.
    struct SentenceWeights {
        bool on{true};
        float model{1.018f}, prior{0.163f}, whole{-0.753f}, cost{-0.333f};
        std::array<float, 5> signals{-0.006f, 0.034f, 0.197f, 0.0f, 0.033f};
        float changed{-0.294f}, keepsTopic{-0.306f};
        float margin{0.5f};

        [[nodiscard]] static constexpr SentenceWeights V1Default() noexcept { return {}; }
        [[nodiscard]] static constexpr SentenceWeights V2Default() noexcept {
            return {true, 1.000f, 0.230f, -0.057f, -0.457f, {0.152f, 0.282f, 0.122f, 0.000f, 0.006f},
                    -0.514f, -0.025f, 0.287f};
        }
    };
    void SetSentenceWeights(const SentenceWeights& weights) noexcept {
        sentenceWeights_ = weights;
        customSentenceWeights_ = true;
    }
    [[nodiscard]] SentenceWeights EffectiveSentenceWeights() const noexcept {
        if (customSentenceWeights_) return sentenceWeights_;
        return reranker_ && reranker_->FormatVersion() >= 2 ? SentenceWeights::V2Default()
                                                            : SentenceWeights::V1Default();
    }
    // For evaluation: CheckedSentences::features kept too.
    void SetKeepCheckedFeatures(bool on) noexcept { keepFeatures_ = on; }
    [[nodiscard]] bool IsCandidateListOpen() const noexcept { return listOpen_ && IsConverted(); }

    // Predictions for what is typed (empty once converted), and which one
    // is chosen (Tab, Down and Up step through them; nothing is chosen until
    // then).
    [[nodiscard]] const std::vector<Prediction>& Predictions() const noexcept { return predictions_; }
    [[nodiscard]] std::optional<std::size_t> ChosenPrediction() const noexcept { return chosenPrediction_; }
    void NextPrediction();
    void PreviousPrediction();
    void ChoosePrediction(std::size_t index);
    void ClearPredictionChoice() noexcept { chosenPrediction_.reset(); }
    // Ctrl+Delete: the chosen prediction, or the candidate chosen in the
    // open list, is no longer offered from learning (a prediction leaves
    // the list). Only what was learned can be forgotten.
    [[nodiscard]] bool CanForgetChosen() const;
    bool ForgetChosen();
    // Ctrl+Delete on a candidate of the open list that was not learned (a
    // word of the dictionary): it is shown no more. Taken out of the list;
    // the word to hide from now on, its reading and how it is written (the
    // kana after it both share left off: らいしゅうの 来襲の is らいしゅう 来襲),
    // for the caller to keep in the user's words.
    [[nodiscard]] bool CanHideChosen() const;
    std::optional<std::pair<std::wstring, std::wstring>> HideChosen();

    // The text to commit (pending keys are resolved first, and a chosen
    // prediction replaces what is typed); clears the composition.
    [[nodiscard]] virtual std::wstring Commit();
    // Shift+Enter (JapaneseOptions::shiftEnterToFocus): the phrases up to
    // the focused one are committed, the rest stays converted as it was.
    [[nodiscard]] virtual bool CanCommitToFocus() const noexcept;
    [[nodiscard]] std::wstring CommitToFocus();
    // Drops the whole composition (Mix: the chunks held for Enter too).
    virtual void Clear() noexcept;
    // Ctrl+Backspace right after committing: the text committed last comes
    // back as it was before Enter (the caller takes it out of the
    // document). Typing forgets it.
    [[nodiscard]] const std::wstring* LastCommit() const noexcept {
        return lastCommit_ ? &lastCommit_->text : nullptr;
    }
    bool UndoCommit();
    // Reconversion: written `text` back in the composition, converted, with
    // the text itself chosen (false when its reading is not known).
    bool Reconvert(std::wstring_view text);
    void ForgetCommit() noexcept { lastCommit_.reset(); }
    // The reading of the text being written (Mix: every chunk, spaced;
    // English as typed), for a report of what it became.
    [[nodiscard]] virtual std::wstring ReportReading() const;

protected:
    struct Unit {
        std::wstring keys;  // what was typed
        std::wstring kana;  // what the table wrote for it
        bool ascii{false};  // typed after a capital: letters as typed, half-width
        std::uint64_t typedAt{0};  // Now() when its kana came (0: long ago)
    };
    struct PhraseState {
        std::size_t begin{0};
        std::size_t length{0};
        std::vector<PhraseCandidate> candidates;
        std::size_t selected{0};
        // Set by F6-F10 and Muhenkan; wins over the selected candidate.
        std::optional<KanaForm> form;
        // F9/F10 pressed again: 0 as typed, 1 upper case, 2 capitalized,
        // 3 lower case.
        int letterCase{0};
        // The list has been given what the keys mean with a slip undone.
        bool slipsAdded{false};
        // Loanwords, long-vowel words, other widths, and special candidates
        // (dates/emoji/symbols) were added; deferred during live typing until
        // the user starts picking candidates.
        bool extrasAdded{true};
        // The sentence check or the AI chose a candidate further down, now
        // first (PutShownFirst): a Mix chunk keeps it on Enter, as one picked.
        bool chosenByCheck{false};
        // The chunk candidates were looked for, as the list opened: not again
        // for each candidate picked after (the sentence shown then is another).
        bool chunksTried{false};
        // The user explicitly changed this phrase (candidate, kana form, or
        // resize); whole-sentence and cross-phrase [C] candidates covering it
        // are now stale and must not overwrite the user's edit.
        bool userEdited{false};
        // Learning put another candidate first: the sentence check keeps it.
        bool learned{false};
        // Live: an address (name@example.com) or URL, kept as typed.
        bool address{false};
    };

    void Feed(wchar_t key);
    // Letters after a capital stay letters; whether `key` was taken so.
    bool FeedAscii(wchar_t key);
    void TakeCasedWord();
    // Each phrase's candidate shown first in its list (after the sentence
    // check or the AI chose it).
    void PutShownFirst();
    // A list's first page for words (TidyFirstPage's own comment says how).
    void TidyFirstPage(PhraseState& phrase) const;
    // Whether letters typed after a capital end the word they spell as it is
    // written, `key` starting no English word after it (Zoom then d).
    [[nodiscard]] bool LettersWordDone(wchar_t key) const;
    [[nodiscard]] static std::wstring ForSentenceModel(std::wstring text);
    [[nodiscard]] bool HasAscii() const noexcept;
    // reading from `from` on, converted (letters after a capital as typed).
    [[nodiscard]] std::vector<Phrase> ConvertReading(const std::wstring& reading, std::size_t from,
                                                     std::uint16_t context,
                                                     const std::vector<std::wstring>& words,
                                                     bool wantWholeSentences = false) const;
    [[nodiscard]] static std::vector<PhraseCandidate> AsciiCandidates(std::wstring_view text);
    // Splits the unit around reading position `offset` so a unit boundary
    // falls there; returns the index of the unit that starts there.
    std::size_t SplitAt(std::size_t offset);
    [[nodiscard]] std::size_t ReadingOffset(std::size_t units) const;
    void FlushAll();
    // A consonant left on its own right before the caret, taken back into
    // the pending keys when `key` goes on from it.
    void RejoinConsonant(wchar_t key);
    // かな入力: a sound mark (゛ ゜) joined to the kana before it; whether it was.
    bool JoinSoundMark(wchar_t key);
    // Some kana were typed as kana (かな入力), not as romaji keys: the romaji
    // slip corrections do not apply.
    [[nodiscard]] bool KanaTyped() const;
    void Emit(std::wstring keys, std::wstring kana);
    // The typed kana as the converter reads it.
    [[nodiscard]] std::wstring Reading() const;
    [[nodiscard]] std::wstring Keys(bool includePending) const;
    // The keys typed for the reading from `begin`, `length` long.
    [[nodiscard]] std::wstring KeysFor(std::size_t begin, std::size_t length) const;
    // The punctuation style and the digits' width.
    [[nodiscard]] std::wstring ApplyTypingStyle(std::wstring text) const;
    // What `key` alone types, in the widths set; empty when it types no
    // whole character on its own.
    [[nodiscard]] std::wstring TypedAlone(wchar_t key) const;
    [[nodiscard]] std::wstring RenderTyping(bool includePending) const;
    [[nodiscard]] std::wstring PhraseText(const PhraseState& phrase) const;
    [[nodiscard]] std::wstring FormText(KanaForm form, std::size_t begin, std::size_t length,
                                        int letterCase) const;
    // Phrases from the converter, or one phrase for the whole text.
    // BuildPhrasesFor, then KeepKanjiInRange.
    void BuildPhrases(bool convert);
    void BuildPhrasesFor(bool convert);
    // Candidates with kanji outside SetKanjiRange taken out (the phrase's
    // kana when none is left).
    void KeepKanjiInRange(PhraseState& phrase) const { KeepKanjiInRange(phrase, conversionReading_); }
    // `reading`: what the phrase's begin and length are in (a settled run's).
    void KeepKanjiInRange(PhraseState& phrase, std::wstring_view reading) const;
    // Whether every kanji of `text` is in SetKanjiRange's range.
    [[nodiscard]] bool InKanjiRange(std::wstring_view text) const;
    // The likeliest sentences the phrases' candidates make, checked as a
    // whole (SetSentenceReranker); the one taken is selected.
    // `typingOn`: while typing on, without the AI and without whole texts
    // read with other breaks (those take longest).
    void CheckSentence(bool typingOn = false);
    // Live: the sentence so far checked before phrases stay as they show;
    // whether it reads it otherwise than shown.
    bool CheckBeforeSettling();
    // Each phrase's list ends with what was typed in every form: hiragana,
    // katakana, half-width katakana and the keys in full and half width
    // (what F6-F10 give), for people who look for them there.
    void AddTypedForms();
    void AddVariantForms();
    // A sentence in parts, each with its choices (best first): the choice
    // of each part the sentence model reads best, all 0 to keep the first.
    // The phrases of a conversion, the chunks of a mixed sentence and the
    // pieces of English run into Japanese are checked with it alike.
    // `ai`: the AI model (SetAiJudge) has the last word; when it chooses a
    // writing of its own, that is put in `written` and the picks keep the
    // first. `wholes`: texts for the whole input read alongside (with
    // `written`), put there when chosen. `deltas` (CostDeltas for each
    // part) puts the sentences it reads in order by the converter's costs;
    // without, by the sum of the ranks.
    [[nodiscard]] std::vector<std::size_t> ReadBest(const std::vector<std::vector<std::wstring>>& parts,
                                                    const std::vector<std::vector<std::int64_t>>* deltas = nullptr,
                                                    bool ai = false, std::wstring* written = nullptr,
                                                    std::span<const std::wstring> wholes = {},
                                                    std::span<const std::vector<std::array<float, 5>>> signals = {},
                                                    std::span<const std::int64_t> wholeCosts = {}) const;
    // A writing of the whole input taken (the AI model's own, or a text
    // that breaks the reading elsewhere): the phrases' candidates that make
    // it selected; else the reading split at `breaks` if that makes it;
    // else it as one choice.
    void TakeWritten(const std::wstring& text, std::span<const std::size_t> breaks = {});
    // Selects the phrases' candidates that make `text`; false when none do.
    bool SelectWritten(const std::wstring& text);
    // Phrases whose choice is a number not written by the number style (a
    // dictionary word 二十, or a writing's 22) take the converter's number.
    void SelectStyledNumbers();
    // A katakana word typed with a vowel for ー (にゅうす: ニュース), into the
    // phrase's list.
    void AddLongVowelWords(std::vector<PhraseCandidate>& candidates, std::wstring_view reading,
                           bool overSlip = false) const;
    // The keys with their likeliest slips undone (SetKanaSlips), converted
    // in place of the phrases when that reads better; whether it did.
    // `currentSlipCostNats` > 0 when KeyConverter already undid a slip.
    bool FixSlips(double currentSlipCostNats = 0.0);
    // Surprisal-guided neural + bidirectional 70M slip recovery after
    // CheckSentence() for clean-looking 1-slip typos missed by n-grams.
    bool TryNeuralSlipFix();
    // `keys`, converted now to `current`, with their likeliest slips undone
    // when that reads better (FixSlips), converted with `context` and
    // `words`, after `preceding` text (`memory`: the sentence check's for
    // it; nullptr: none); nothing when none does.
    struct SlipFix {
        std::vector<PhraseState> phrases;
        std::wstring reading;
        std::vector<std::size_t> keyAt;
    };
    [[nodiscard]] std::optional<SlipFix> BestSlipFix(const std::wstring& keys, const std::vector<PhraseState>& current,
                                                     std::uint16_t context, const std::vector<std::wstring>& words,
                                                     const std::wstring& preceding, SentenceReranker::Memory* memory,
                                                     double currentSlipCostNats = 0.0);
    // `written`, with a capital when it starts a sentence (hello: Hello;
    // GitHub stays).
    [[nodiscard]] std::wstring EnglishAsWritten(std::wstring written) const;
    // Japanese mode bypasses kana conversion for typed URLs/addresses; Mix
    // disables this bypass and relies on general lexical token handling so it
    // never switches capitalization rules by email/URL pattern matching.
    [[nodiscard]] virtual bool UsesAddressBypass() const noexcept { return true; }
    [[nodiscard]] std::wstring EnglishForModel(std::wstring_view english, bool named) const;
    // Words of the dictionary over phrase `i` and the next ones, offered in
    // its list when the list opens.
    void AddLongerWords(std::size_t i);
    // The phrase `i` and the ones after it written another way as a whole
    // (sentences the check read), after the phrase's first candidate.
    void AddChunkCandidates(std::size_t i);
    // A longer word chosen: the focused phrase takes its length.
    void TakeLongerWord();
    // Whether what is typed next may hardly start with a one-kana particle:
    // at a sentence start, or after kana (ハンドルネームも | へいき), not after
    // a word in kanji or katakana (東京 | へいく). Tells the converter.
    void UpdateJoinedStart() const noexcept;
    // The part of speech of the last word of written `text` (not TEKITO's
    // commit), from the dictionary; 0 when not known.
    [[nodiscard]] std::uint16_t ContextOf(std::wstring_view text) const;
    // Japanese keys run into an English word with no Space (kyouhagoogle,
    // korehagithub), split by Splitter(): the Japanese converted and the
    // word, when the keys leave letters romaji cannot read.
    // `foreign`: an English word in it has letters romaji hardly uses.
    // `modelText`: the same sentence as the sentence model reads it.
    [[nodiscard]] std::optional<std::wstring> RunTogetherEnglish(bool* foreign = nullptr,
                                                                 std::wstring* modelText = nullptr) const;
    // Keys that leave letters romaji cannot read and spell an English word
    // (mix, which may come out みん): the word and its katakana, offered
    // right after the first candidate for the whole input.
    void AddTypedEnglish();
    // Whether what is chosen is English (Mix: to space it and read on
    // from it).
    [[nodiscard]] bool ChoseEnglish() const noexcept;
    [[nodiscard]] std::vector<PhraseCandidate> KanaCandidates(std::wstring_view reading) const;
    // Letters in the first candidate in the other width, right after it
    // (k: ｋ, ｋ: k).
    void AddOtherWidth(std::vector<PhraseCandidate>& candidates) const;
    // Pending keys as shown: letters and symbols in their widths.
    [[nodiscard]] std::wstring PendingText() const;
    void AddPhrases(std::vector<Phrase> phrases, const std::wstring& reading, bool livePreview = false);
    void UpdatePredictions();
    // The English word after the first candidate that starts in katakana.
    // `reading`: the phrase's kana, looked up too when the dictionary did
    // not know the word (ぐうぐるで: Googleで).
    void AddLoanwords(std::vector<PhraseCandidate>& candidates, std::wstring_view reading) const;
    // A candidate written in the text before (precedingText_) goes first.
    void PreferWordsWritten(std::vector<PhraseCandidate>& candidates) const;
    // Dates, number forms and symbols for a phrase read as `reading`.
    void AddSpecial(std::wstring_view reading, std::vector<PhraseCandidate>& candidates) const;
    // The sum for arithmetic ending in "=" ("1+2=" -> 3, 1+2=3), or nothing.
    [[nodiscard]] std::vector<PhraseCandidate> SumCandidates(std::wstring_view reading) const;
    // The addresses for a postal code (1000001 -> 東京都千代田区千代田), or nothing.
    [[nodiscard]] std::vector<PhraseCandidate> PostalCandidates(std::wstring_view reading) const;
    // Prefixed number forms ("まる1" -> ①, "くろまる1" -> ❶, "かっこ1" -> ⑴).
    [[nodiscard]] std::vector<PhraseCandidate> DecoratedNumberCandidates(std::wstring_view reading) const;
    // When the list opens: the phrase's keys with one slip undone, as more
    // candidates, so a slip the first choice kept is one pick away; for a
    // short input split into phrases, the whole input too ("hahimemashite":
    // は|秘めまして, and はじめまして).
    void AddSlipCandidates(PhraseState& phrase) const;
    void AddSlipCandidatesFor(PhraseState& phrase) const;
    // The readings of `keys` with one slip undone (KeySlipsAt) that read as
    // known words at most kSlipMargin less likely than `typedCost`, each with
    // its likeliest text, likeliest first with what the slip costs;
    // readings in `skip` are left out.
    [[nodiscard]] std::vector<std::pair<PhraseCandidate, std::wstring>> SlipReadings(
        const std::wstring& keys, std::set<std::wstring> skip, std::int64_t typedCost) const;
    // Whether `corrected` splits into phrases where `reading` did (phrases
    // starting at `starts`), apart from where the two differ.
    [[nodiscard]] bool SamePhrasing(const std::wstring& reading, const std::vector<std::size_t>& starts,
                                    const std::wstring& corrected) const;
    // The chosen candidate (of the focused phrase, else any) when it is the whole input read
    // again: it is then shown, and committed, in place of every phrase.
    [[nodiscard]] const PhraseCandidate* WholeChoice() const noexcept;
    // A whole-input reading chosen in any phrase goes back to that phrase's
    // own first candidate, so the phrases are shown one by one again.
    void DropWholeChoice() noexcept;
    // After the user edits `editedPhrase`, mark it user-edited and strip stale
    // [WHOLE] candidates from other phrases and overlapping [C] candidates so
    // moving back to an earlier phrase cannot revert the user's edit.
    void InvalidateStaleWholeAndChunks(std::size_t editedPhrase) noexcept;
    // The context after committing `text` whose last word is `rightId`.
    [[nodiscard]] static std::uint16_t ContextAfter(std::wstring_view text, std::uint16_t rightId) noexcept;
    // Keeps the content words of committed `text` for the next conversions.
    void RememberWords(std::wstring_view text);
    // Adds the content words of `text` (runs of kanji or katakana) to `words`.
    static void AddContentWords(std::wstring_view text, std::vector<std::wstring>& words);
    // Whether the sentence check's pick puts a word with no tie to the
    // sentence's other words (打った) in place of the first choice's word
    // that has one (メルカリで…売った): the first choice is kept then.
    [[nodiscard]] bool KeepsTopic(const std::wstring& first, const std::wstring& pick) const;
    // The words conversion reads on from: contextWords_ (Mix: with the
    // English chunk settled right before chunk `before`, by default the last).
    [[nodiscard]] virtual std::vector<std::wstring> WordsWithEnglish(
        std::size_t before = static_cast<std::size_t>(-1)) const {
        (void)before;
        return contextWords_;
    }
    // Whether an English chunk was settled right before the current typing
    // buffer (Mix: `spaceAfterEnglish_`), and the noun right-ID to pass as
    // left context to Japanese pieces following English.
    [[nodiscard]] virtual bool AfterEnglishChunk() const noexcept { return false; }
    [[nodiscard]] virtual std::uint16_t PostEnglishContext() const noexcept { return letterContext_; }

    // Live conversion: the typed kana converted again, the settled phrases
    // kept as they are, and all but the last kOpenPhrases settled.
    void UpdateLive();
    // Back to typing after picking: every phrase stays as picked.
    void SettleAll();
    // From the live conversion to picking, on the last phrase.
    void StartPicking();
    void ResetLive() noexcept;
    // Live: what UpdateLive shows from now on is held to (KeepLiveSteady).
    void RememberLiveShown();
    // Live: the text already shown is not rewritten by the kana just typed
    // (きょうは: 今日は, then きょうはい: 今日はい, not 向背, until いい):
    // while the new conversion would change it, it stays, the new kana
    // after it as typed, for a few keys at most.
    void KeepLiveSteady(const std::wstring& reading);
    // Live: the converted text left for the typed kana (the caret moves in
    // it), and the conversion shown again once the caret is at the end.
    void LeaveLivePreview();
    void ShowLiveAtEnd();
    // The closing brackets a pair put in (InsertBracketPair) that are still
    // right after the caret, at the end of the text.
    [[nodiscard]] std::size_t AutoClosers() const noexcept {
        return autoClosers_ > 0 && caret_ + autoClosers_ == units_.size() ? autoClosers_ : 0;
    }
    // Typing at the end of the text: the caret there, or before only the
    // closing brackets a pair put in.
    [[nodiscard]] bool AtTypingEnd() const noexcept { return caret_ + AutoClosers() == units_.size(); }
    // How many characters those closing brackets take in the text shown.
    [[nodiscard]] std::size_t ClosersShown() const;
    // The key of a pair's closing bracket typed right before it: the caret
    // steps over it, as an editor does. Whether it did.
    bool TypeOverCloser(wchar_t key);
    // Backspace right after an opening bracket whose pair put its closing
    // one right after it: both go. Whether they did.
    bool DropEmptyPair();
    // What is shown is RefineLive's for the keys typed.
    [[nodiscard]] bool LiveRefined() const;
    // Live: the whole text converted again as Space converts it before live
    // conversion (slips undone, English run in, the whole input read at
    // once), unless something was picked while typing (`again`: what it
    // picked itself is redone). True when it ran.
    bool RebuildLive(bool again = false);

    // What Commit cleared, for UndoCommit.
    struct CommitRecord {
        std::wstring text;
        std::vector<Unit> units;
        std::vector<PhraseState> phrases;
        std::wstring conversionReading;
        std::vector<std::size_t> readingKeys;
        std::uint16_t context{0};
        std::vector<std::wstring> contextWords;
        std::size_t focus{0};
        bool preview{false};
        bool asciiMode{false};
        int capitals{0};
        std::size_t settledPhrases{0};
        std::size_t settledLength{0};
    };

    const RomajiTable* table_{nullptr};
    const JapaneseConverter* converter_{nullptr};
    int notationLevel_{3};
    const KeyConverter* keyConverter_{nullptr};
    const Loanwords* loanwords_{nullptr};
    std::function<std::optional<std::wstring>(std::wstring_view)> writtenAs_;
    bool casedWords_{false};
    std::uint16_t letterContext_{0};
    std::function<std::vector<std::wstring>(std::wstring_view)> letterNames_;
    bool spacelessEnglish_{true};
    const ChunkJudge* splitter_{nullptr};
    // Drops what is being typed (Mix: the settled chunks stay).
    virtual void ClearChunk() noexcept;
    // The text being typed, committed (Mix: one chunk of its sentence).
    [[nodiscard]] std::wstring CommitChunk();
    // The chunk being typed (not the settled ones).
    [[nodiscard]] bool Typing() const noexcept { return !units_.empty() || !pending_.empty(); }
    // Mix: the chunk being typed shown as its letters rather than kana;
    // nothing in Japanese mode.
    [[nodiscard]] virtual std::optional<std::wstring> TypedLetters() const { return std::nullopt; }
    // Mix's live conversion of the chunk being typed; nothing in Japanese
    // mode (its live conversion is phrases_).
    [[nodiscard]] virtual std::optional<std::wstring> LiveChunkShown() const { return std::nullopt; }
    // Esc: whether Mix's live conversion shows, to show the kana instead
    // (ShowChunkAsKana).
    [[nodiscard]] virtual bool ShowsLiveChunk() const { return false; }
    virtual void ShowChunkAsKana() {}
    // Japanese is being committed: Mix takes back the space after English
    // before it. `keyEnd`: the keys committed (Shift+Enter commits up to
    // the focus; the rest stays).
    virtual void CommittingJapanese(std::size_t keyEnd) { (void)keyEnd; }
    // Mix: the chunk committed as English (its text, spaced), after letters
    // shown are taken as they show; nothing to commit it as Japanese.
    [[nodiscard]] virtual std::optional<std::wstring> CommitAsEnglish() { return std::nullopt; }
    // `keys` as typed, with the capitals Mix keeps (C:\Users).
    [[nodiscard]] virtual std::wstring KeysAsTyped(const std::wstring& keys) const { return keys; }
    // What splits English run into Japanese (RunTogetherEnglish).
    [[nodiscard]] virtual const ChunkJudge* Splitter() const noexcept { return splitter_; }
    // Mix: the chunk's phrases when it is no Japanese to convert (English,
    // punctuation after English, letters as shown); whether it built them.
    virtual bool TakeChunk(const std::wstring& reading, bool convert) {
        (void)reading;
        (void)convert;
        return false;
    }
    // Whether slips in the kana are undone (Mix: not in English-looking keys).
    [[nodiscard]] virtual bool UndoesKanaSlips() const { return true; }
    // English typed into the Japanese, as candidates once converted
    // (Japanese mode's), or as Mix splits it.
    virtual void AddEnglishTypedIn(bool slipUndone);
    // Mix: a Japanese chunk's English, and letters kept as shown, after its
    // slips; whether the phrases are done.
    virtual bool AfterKanaChunk(const std::wstring& reading, const std::optional<std::wstring>& shownLetters) {
        (void)reading;
        (void)shownLetters;
        return false;
    }
    // After the phrases are built for a conversion (Mix offers the whole
    // sentence checked again).
    virtual void AfterConversion() {}
    // Whether the AI model reads conversions as Space makes them (Mix's
    // reads the whole sentence on Enter).
    [[nodiscard]] virtual bool AiReadsConversions() const noexcept { return true; }
    // How much likelier keys with `edits` slips undone must read
    // (ComposerSlips::FixSlips).
    [[nodiscard]] virtual double SlipGate(std::size_t edits) const noexcept {
        if (edits >= 2) return 3.0;
        // Double ん (んん from triple-n typing like unntennn) never occurs in
        // Japanese words, so a lighter 1-edit gate safely removes the extra n.
        return Reading().find(L"\u3093\u3093") != std::wstring::npos ? 1.5 : 4.0;
    }
    // Whether the segments mark English (Mix underlines it).
    [[nodiscard]] virtual bool MarksEnglish() const noexcept { return false; }
    // Whether a chunk of English is chosen (Mix): no kanji variants or
    // typed forms for it.
    [[nodiscard]] virtual bool EnglishChosen() const noexcept { return false; }
    // What typing shows as letters (Mix); nothing otherwise.
    [[nodiscard]] virtual std::optional<std::wstring> LettersShown() const { return std::nullopt; }
    // What the sentence check read of this sentence so far: read again at
    // each pause, its start is not read again.
    mutable SentenceReranker::Memory rerankerMemory_;
    // Gives the shared converter what it reads for this composer: the text
    // before the caret, for its edge scorer, and whether kana typed as said
    // are read (SetSoundReadings).
    void SyncConverter() const;
    // Digits in a phrase with other words: the width the number style asks
    // for, in the candidate shown.
    void WidenDigits(PhraseState& phrase, std::wstring_view reading) const;
    // Phrases that are only digits: the form SetNumberStyle asks for first;
    // from phrase `from` on (live conversion's new phrases).
    void ApplyNumberStyle(std::size_t from = 0);
    // A run of 。 typed as ... is one phrase, … first.
    void JoinEllipsis();
    // Numbers read in kana in the number style, the other way next.
    void StyleKanaNumbers(std::vector<PhraseCandidate>& candidates) const;
    [[nodiscard]] static std::wstring KanaNumberText(const std::wstring& text, NumberStyle style);
    bool sentenceStart_{true};
    bool sentenceStartSure_{true};
    const JapaneseUserDictionary* userDictionary_{nullptr};
    const SpecialConversions* special_{nullptr};
    std::size_t pageSize_{12};
    const PostalCodes* postalCodes_{nullptr};
    SpecialConversionOptions specialOptions_;
    JapaneseLearningStore* learning_{nullptr};
    const SentenceReranker* reranker_{nullptr};
    const ISpanReranker* spanReranker_{nullptr};
    const AiJudge* aiJudge_{nullptr};
    // How many texts read with other phrase breaks (BestSentences) the
    // sentence check reads too (SetWholeSentences).
    std::size_t wholeSentences_{10};
    double wholePenalty_{0.0};
    bool keepNotation_{false};
    bool aiWaits_{true};
    // The conversion shown waits for the AI's answer (WaitsForAi), and what
    // it showed then, for TakeAiAnswer to see nothing changed.
    mutable bool aiWaiting_{false};
    mutable std::wstring aiShown_;
    std::wstring aiKeys_;
    std::size_t aiFocus_{0};
    bool sentenceCheck_{true};
    bool chunkCandidates_{true};
    bool sentencesByCost_{true};
    std::size_t beamWidth_{0};
    double beamCostPerNat_{1000.0}, beamMargin_{0.0}, beamWholeCost_{0.0};
    bool slipAutoApply_{true};
    bool soundReadings_{true};
    bool emojiOnFirstPage_{true};
    bool typedForms_{true};
    bool kanjiVariants_{true};
    bool liveRefine_{true};
    const KanaSlips* slips_{nullptr};
    std::vector<Unit> units_;
    // Units before the caret; pending keys belong at the caret.
    std::size_t caret_{0};
    std::wstring pending_;
    KanaForm inputForm_{KanaForm::Hiragana};
    std::optional<KanaForm> fieldForm_;
    [[nodiscard]] KanaForm TypingForm() const noexcept { return fieldForm_.value_or(inputForm_); }
    PunctuationStyle punctuation_{PunctuationStyle::ToutenKuten};
    bool halfWidthDigits_{false};
    bool singleDigitFull_{false};
    const KanjiSets* kanjiSets_{nullptr};
    KanjiRange kanjiRange_{KanjiRange::All};
    int kanjiGrade_{6};
    bool kanjiNames_{false};
    NumberStyle numberStyle_{NumberStyle::AsTyped};
    bool roughKanji_{true};
    bool halfWidthSymbols_{false};
    bool halfWidthLetters_{false};
    bool allFullWidth_{false};
    // A capital started letters as typed (Google Japanese Input's "Shift
    // for alphanumeric"); the capitals typed in a row.
    bool asciiMode_{false};
    int capitals_{0};
    std::vector<PhraseState> phrases_;
    // The reading the phrases were converted from: the typed one, or the
    // corrected one after a romaji correction (Esc still goes back to what
    // was typed).
    std::wstring conversionReading_;
    mutable std::wstring cachedWholeReading_;
    mutable std::uint16_t cachedWholeContext_{0};
    mutable std::vector<SentenceGuess> cachedWholeSentences_;
    std::vector<CheckedPhrase> lastChecked_;
    mutable CheckedSentences lastCheckedSentences_;
    mutable std::uint64_t checks_{0};
    bool keepFeatures_{false};
    SentenceWeights sentenceWeights_;
    bool customSentenceWeights_{false};
    // An address or URL being typed (name@, https://), shown as typed: the
    // keys, as Space and Enter will commit them.
    [[nodiscard]] std::optional<std::wstring> AddressShown() const;
    // The chunk converted last had a slip put right in its kana (FixSlips).
    bool slipUndone_{false};
    // For each position in conversionReading_ (and its end), the key it
    // was read from, or npos inside a word or unit.
    std::vector<std::size_t> readingKeys_;
    std::uint16_t context_{0};
    // ContextOf's last answer, as the same text comes again.
    mutable std::wstring contextOfText_;
    mutable std::uint16_t contextOfRight_{0};
    // The context ContextOf gave, so that other text before the caret
    // gives it again (and a commit's own is kept).
    std::uint16_t textContext_{0};
    std::vector<std::wstring> contextWords_;
    std::wstring recentText_;
    std::wstring precedingText_;
    std::wstring rerankerPreceding_;
    std::size_t focus_{0};
    bool listOpen_{false};
    bool live_{false};
    std::size_t liveOpenPhrases_{kOpenPhrases};
    // phrases_ is the live conversion shown while typing.
    bool preview_{false};
    bool escStepsBack_{false};
    bool convertFromEnd_{false};
    std::uint32_t letterDelayMs_{0};
    std::uint32_t kanjiDelayMs_{0};
    bool pendingMarker_{true};
    std::function<std::uint64_t()> clock_;
    // Now(), at the last key typed.
    std::uint64_t lastKeyAt_{0};
    [[nodiscard]] std::uint64_t Now() const;
    // The units at the end still shown as their keys (letterDelayMs_), and
    // how long their kana make.
    [[nodiscard]] std::size_t FreshUnits() const;
    // The live conversion (Japanese or Mix) waits to show (kanjiDelayMs_).
    [[nodiscard]] bool ConversionWaits() const;
    // The text as typed with the fresh units as their keys (RenderTyping
    // with the letter delay).
    [[nodiscard]] std::wstring DisplayTyping() const;
    // StepBack showed the keys typed: Esc again drops everything.
    bool keysShown_{false};
    // Esc showed the kana: typing brings the live conversion back.
    bool kanaView_{false};
    // How many closing brackets a pair put in after the caret (AutoClosers).
    std::size_t autoClosers_{0};
    // The first phrases, and the reading they cover, that stay as they are.
    std::size_t settledPhrases_{0};
    std::size_t settledLength_{0};
    // Live: where typing went on after picking (Space), in the reading: an
    // address typed after it is one of its own.
    std::vector<std::size_t> liveBreaks_;
    // Live: the phrases last shown as converted, the reading they covered
    // and how many units had been typed (KeepLiveSteady).
    std::vector<PhraseState> liveShown_;
    // And the ones shown before those.
    std::vector<PhraseState> liveShownBefore_;
    std::wstring liveShownReading_;
    std::size_t liveShownUnits_{0};
    // The keys RefineLive converted last.
    std::wstring refinedKeys_;
    bool predictionEnabled_{false};
    std::vector<Prediction> predictions_;
    std::optional<std::size_t> chosenPrediction_;
    std::optional<CommitRecord> lastCommit_;
    // The keys were made up from a reading (Reconvert): no slips in them.
    bool reconverted_{false};
};

}  // namespace tekito::japanese
