#pragma once

#include "Attribution/ChunkJudge.h"
#include "Japanese/Composition/JapaneseComposer.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tekito {
class EnglishSpelling;
}

namespace tekito::mix {

// Mix: Japanese and English typed together. Space (and Enter) takes what
// was typed as one chunk of English or Japanese (ChunkJudge); the chunks
// of a sentence are held until Enter, judged again as a whole and joined.
// English stays English, written as it is (GitHub), and is committed with
// a space after it; Japanese that follows takes that space back
// (TakeSpaceBefore). Each Japanese chunk is composed as Japanese mode
// composes it. Its code:
//   MixComposer.cpp   typing, committing and what shows, chunk by chunk
//   MixChunks.cpp     judging a chunk, its candidates, settling it
//   MixSentence.cpp   the held sentence judged and committed on Enter
//   MixLive.cpp       what shows while a chunk is typed (letters, live)
class MixComposer final : public japanese::JapaneseComposer {
public:
    using JapaneseComposer::JapaneseComposer;

    // What judges each chunk; Japanese after English reads on from
    // `englishContext`, the part of speech of a noun. nullptr: composed as
    // Japanese mode composes.
    void SetChunkJudge(const japanese::ChunkJudge* judge, std::uint16_t englishContext = 0) noexcept {
        chunkJudge_ = judge;
        englishContext_ = englishContext;
        englishRun_ = 0;
    }
    [[nodiscard]] bool HasChunkJudge() const noexcept { return chunkJudge_ != nullptr; }
    // English Auto's spelling, so English with a slip in it is put right as
    // in English (rveiew: review). nullptr: as typed.
    void SetEnglishSpelling(const EnglishSpelling* spelling) noexcept { englishSpelling_ = spelling; }
    // Space puts a slip in an English word right (MixSettings::correction).
    void SetEnglishCorrection(bool on) noexcept { englishCorrection_ = on; }
    // Converting a chunk judges the chunks held before it again (their
    // language, English as an English sentence writes it); off, a chunk
    // shown stays as shown (MixSettings::rejudgeSettled).
    void SetRejudgeSettled(bool on) noexcept { rejudgeSettled_ = on; }
    // A chunk that reads as either language is English, so Space puts a
    // space after it; off, it is Japanese unless the sentence reads it as
    // English, and Space converts it (MixSettings::englishFirst).
    void SetEnglishFirst(bool on) noexcept {
        englishFirst_ = on;
        judgedKeys_.clear();
    }
    // A chunk converted after others offers the sentence checked again as a
    // whole, as Enter once committed it, on its list's first page
    // (MixSettings::sentenceCandidate).
    void SetSentenceCandidate(bool on) noexcept { sentenceCandidate_ = on; }
    // A word typed twice in an English sentence (the the): taking it out is
    // offered right after it (MixSettings::doubledWordCheck).
    void SetDoubledWordOffer(bool on) noexcept { doubledWordOffer_ = on; }
    // On Enter, a model trained for conversion reads the sentence's texts
    // with other choices of its chunks (MixedSentences) as ways to write the
    // keys typed, and takes the one that reads better by more than `margin`
    // nats. `keepNotation`: not one that only writes the chosen text
    // otherwise. Enter waits for the answer (about 0.1 s on a GPU, 0.4 s on
    // a processor) half a second at most; later, the sentence is committed
    // as the sentence check chose it. `count`: how many texts it reads
    // (fewer answer sooner).
    void SetMixAi(bool on, double margin = 4.0, bool keepNotation = true, std::size_t count = 16) noexcept {
        mixAi_ = on;
        mixAiMargin_ = margin;
        mixAiKeepNotation_ = keepNotation;
        mixAiCount_ = count;
    }
    // Japanese chunks have slips undone with the slips pack too (on by
    // default), as in Japanese mode.
    void SetMixSlips(bool on) noexcept { mixSlips_ = on; }
    // A vowel typed alone (i, a) with no English just before is kana (い)
    // rather than the letter (I); the other comes next.
    void SetSingleVowelKana(bool on) noexcept { singleVowelKana_ = on; }
    // The chunk being typed is shown converted while it is clearly Japanese
    // (kyouha: 今日は); English, or keys that may be either, show as before.
    void SetMixLiveConversion(bool on) noexcept { mixLive_ = on; }
    // For evaluation: on Enter, up to `count` texts of the sentence with
    // other choices of its chunks (MixedSentences), the first as committed,
    // and the keys typed.
    void SetKeepMixedSentences(std::size_t count) noexcept { keepMixed_ = count; }
    [[nodiscard]] const std::vector<std::wstring>& LastMixedSentences() const noexcept { return lastMixed_; }
    [[nodiscard]] const std::wstring& LastMixedKeys() const noexcept { return lastMixedKeys_; }
    // The sentence last committed as its chunks were shown when each
    // settled, before Enter judged them again.
    [[nodiscard]] const std::wstring& LastShownSentence() const noexcept { return lastShown_; }

    [[nodiscard]] std::wstring TypedKeys() const override;
    // English there starts with a capital, and what came before is not the
    // new sentence's English or Japanese.
    void SetSentenceStart(bool start) noexcept override;
    // Japanese mode's live conversion is not Mix's: Space judges and
    // converts each chunk (SetMixLiveConversion shows it as typed).
    [[nodiscard]] bool Live() const noexcept override { return live_ && !chunkJudge_; }
    [[nodiscard]] bool UsesAddressBypass() const noexcept override { return !chunkJudge_; }
    bool RefineLive() override;
    // The chunk being typed, or the sentence's chunks before or after it.
    [[nodiscard]] bool IsComposing() const noexcept override {
        return Typing() || !settled_.empty() || !following_.empty();
    }
    // A chunk converted is held with the sentence; typing goes on.
    [[nodiscard]] bool CommitsBeforeTyping() const noexcept override {
        return IsConverted() && !Live() && !chunkJudge_;
    }
    [[nodiscard]] bool CommitsOnCandidateClick() const noexcept override {
        return settled_.empty() && following_.empty() && phrases_.size() == 1;
    }
    void Insert(wchar_t key) override;
    void Backspace() override;
    void MoveFocus(int delta) override;
    void ForgetContext() noexcept override;
    // Whether the text just committed follows English whose space it takes
    // back (Helloは, not Hello は). The caller removes the space before it;
    // asking clears it.
    [[nodiscard]] bool TakeSpaceBefore() noexcept override {
        const bool drop = dropSpaceBefore_;
        dropSpaceBefore_ = false;
        return drop;
    }
    [[nodiscard]] std::vector<japanese::PreeditSegment> Segments() const override;
    [[nodiscard]] std::wstring Commit() override;
    [[nodiscard]] bool CanCommitToFocus() const noexcept override;
    // The chunks held for Enter go too.
    void Clear() noexcept override;
    [[nodiscard]] std::wstring ReportReading() const override;

protected:
    void ClearChunk() noexcept override;
    // The chunk being typed shown as its letters rather than kana, when the
    // sentence so far is English or the keys make no kana (yourself: not
    // ようrせlf); nothing otherwise.
    [[nodiscard]] std::optional<std::wstring> TypedLetters() const override;
    [[nodiscard]] std::optional<std::wstring> LiveChunkShown() const override { return MixLiveText(); }
    [[nodiscard]] bool ShowsLiveChunk() const override { return !mixKanaShown_ && MixLiveText(); }
    void ShowChunkAsKana() override { mixKanaShown_ = true; }
    void CommittingJapanese(std::size_t keyEnd) override;
    [[nodiscard]] std::optional<std::wstring> CommitAsEnglish() override;
    [[nodiscard]] std::wstring KeysAsTyped(const std::wstring& keys) const override {
        return typedCaseKept_ && typedCase_.size() == keys.size() ? typedCase_ : keys;
    }
    [[nodiscard]] const japanese::ChunkJudge* Splitter() const noexcept override {
        return chunkJudge_ ? chunkJudge_ : splitter_;
    }
    bool TakeChunk(const std::wstring& reading, bool convert) override;
    [[nodiscard]] bool UndoesKanaSlips() const override;
    void AddEnglishTypedIn(bool slipUndone) override;
    bool AfterKanaChunk(const std::wstring& reading, const std::optional<std::wstring>& shownLetters) override;
    [[nodiscard]] bool AiReadsConversions() const noexcept override { return !chunkJudge_; }
    [[nodiscard]] double SlipGate(std::size_t edits) const noexcept override;
    [[nodiscard]] bool MarksEnglish() const noexcept override { return chunkJudge_ != nullptr; }
    [[nodiscard]] bool EnglishChosen() const noexcept override { return chunkJudge_ && ChoseEnglish(); }
    void AfterConversion() override;
    // What typing shows as letters, or as MixSplitShown when it splits.
    [[nodiscard]] std::optional<std::wstring> LettersShown() const override;
    // contextWords_ with the English chunk settled right before
    // settled_[before] (by default, the last one).
    [[nodiscard]] std::vector<std::wstring> WordsWithEnglish(
        std::size_t before = static_cast<std::size_t>(-1)) const override;
    [[nodiscard]] bool AfterEnglishChunk() const noexcept override { return spaceAfterEnglish_; }
    [[nodiscard]] std::uint16_t PostEnglishContext() const noexcept override {
        return englishContext_ != 0 ? englishContext_ : letterContext_;
    }

private:
    // The sentence's chunks before the one being typed, each as English and
    // as Japanese, shown as the whole sentence judges it.
    struct SettledChunk {
        std::wstring typed;     // the keys as typed (capitals, punctuation)
        std::wstring keys;      // lower case, without the punctuation after
        std::wstring english;   // as English
        // As English when it settled, before an English sentence wrote it
        // its own way (Api for API), so that it comes back once the
        // sentence is no English one.
        std::wstring ownEnglish;
        std::wstring japanese;  // as Japanese
        // Its other conversions, for the sentence check (japanese first).
        std::vector<std::wstring> japaneseChoices;
        // Its whole reading broken elsewhere (何|時ですか for 何|児ですか),
        // read beside the others as Japanese mode's check reads them.
        std::vector<std::wstring> japaneseWholes;
        bool isEnglish{false};
        bool marksOnly{false};  // punctuation of its own (a "." after English)
        bool locked{false};     // picked from the list or typed with capitals
        bool picked{false};     // picked from the list, or Japanese taken as typed
        bool sentenceStart{false};  // it began a sentence (English capitalized)
        // Taken as English, made Japanese by the sentence model (demo sore
        // ha: でも); kept so until the model reads it otherwise.
        bool japaneseBySentence{false};
        // How sure its language is (Undecided: data, sake).
        japanese::ChunkJudge::Verdict verdict{japanese::ChunkJudge::Verdict::Japanese};
        [[nodiscard]] bool Either() const noexcept {
            return verdict == japanese::ChunkJudge::Verdict::Undecided || verdict == japanese::ChunkJudge::Verdict::Unknown;
        }
        bool named{false};      // as English it is written with capitals (Zoom, GitHub, API)
        bool capitalized{false};  // a capital only for the start of a sentence (Ticket)
        std::wstring reading;   // Japanese: the kana converted
        std::uint16_t context{0};  // what conversion went on from
    };

    // Typing (MixComposer.cpp).
    // A capital after kana typed without a space starts an English word:
    // the kana before it a chunk of its own. A converted chunk settles.
    // The key in lower case, as the composition takes it.
    wchar_t TakeCapital(wchar_t key);
    // English typed with capitals and Japanese after it without a space
    // (NHKno, Zoomde) become two chunks, as Space would make them.
    void SplitAfterCapitals();
    // The chunk as typed when a capital was typed in it (I, GitHub): it is
    // English, as typed.
    [[nodiscard]] std::optional<std::wstring> TypedWithCapitals(std::wstring_view keys) const;

    // Chunks (MixChunks.cpp).
    // The candidates for a chunk judged English, `written` first, then the
    // keys as typed, katakana and the Japanese.
    [[nodiscard]] std::vector<japanese::PhraseCandidate> EnglishCandidates(const std::wstring& written,
                                                                           const std::wstring& reading) const;
    // Punctuation keys typed after an English word (you.), as English
    // writes them in an English sentence and as Japanese does otherwise.
    // Punctuation typed right after an English word (you., hello,, note:),
    // and as it is written in Japanese text.
    static constexpr std::wstring_view kTypedMarks = L".,!?:;";
    static constexpr std::wstring_view kWrittenMarks = L".,!?:;。、．，！？：；";
    [[nodiscard]] std::wstring MarksAfterEnglish(std::wstring_view keys) const;
    // The chunk being typed joins the settled ones.
    void SettleChunk();
    // The chunk being typed as it would settle, its text as it shows.
    [[nodiscard]] SettledChunk ChunkAsSettled();
    // The chunk judge's judgement of `keys`, with SetSingleVowelKana.
    [[nodiscard]] japanese::ChunkJudge::Judgement JudgeChunk(std::wstring_view keys) const;
    // The language the user put the chunk right to before comes before the
    // judge's (game picked as English over げめ, 褒め over home): once is
    // enough, twice for everyday Japanese (sake) and two letters or fewer.
    // Not a chunk a rule decided (typed with capitals).
    void ApplyLearnedLanguage(japanese::ChunkJudge::Judgement& judged, std::wstring_view keys) const;
    // The chunk committed in `english` when the other language was offered
    // first and the user picked it: learned.
    void LearnLanguage(bool english);
    [[nodiscard]] bool SingleVowelKana(std::wstring_view keys) const noexcept;

    // The sentence (MixSentence.cpp).
    // English that begins a sentence with Japanese in it, as Japanese text
    // writes it: in small letters (ticketはスマホで買える).
    void LowerSentenceStarts();
    // The settled chunks as one text, and the whole sentence committed.
    [[nodiscard]] std::wstring SettledText() const;
    [[nodiscard]] static std::wstring JoinChunks(const std::vector<SettledChunk>& chunks);
    // The settled chunks as segments, before what is being typed, and the
    // following chunks after the active chunk while navigating back with <-.
    [[nodiscard]] std::vector<japanese::PreeditSegment> HeldSegments() const;
    [[nodiscard]] std::vector<japanese::PreeditSegment> FollowingSegments(bool activeEnglish) const;
    // Snapshot the active chunk for <- / -> chunk navigation without
    // committing it to learning or recentText_.
    [[nodiscard]] SettledChunk SnapshotActiveChunk();
    // Unpack a settled/following chunk back into the active editing state
    // so the user can inspect or re-pick its candidates without deleting.
    void RestoreChunkForEdit(const SettledChunk& chunk, bool focusEnd);
    // On Enter: runs of Japanese chunks converted again as one reading, each
    // chunk still its own phrases, so a word reads on from the ones after it
    // (sake wo nomu: 酒を飲む, not 避けを飲む).
    void ConvertJapaneseRuns();
    // Each settled chunk as English or as one of its conversions, as the
    // sentence model reads the whole sentence best.
    void CheckMixedSentence();
    [[nodiscard]] std::wstring CommitSentence();
    // The sentence's English and Japanese so far, from the settled chunks.
    void RecountSentence();
    // The settled chunks and `current` (the chunk being typed, judged)
    // judged again as a whole sentence.
    void JudgeWholeSentence(std::optional<japanese::ChunkJudge::Judgement>& current, std::wstring_view currentKeys);
    // Settled chunk `index`, shown as English and taken as Japanese by the
    // sentence: keys romaji cannot read (gennihna) read again with the slip
    // put right, as Japanese mode reads them (原因は).
    void RereadWithSlip(std::size_t index);
    // A chunk converted as Japanese reads the Japanese chunks just before it
    // again with it (MixSettings::rejudgeSettled).
    void ReadRunAgain();
    // A run of Japanese chunks' reading converted and checked as Japanese
    // mode does keys typed as one; each phrase's text by where it starts.
    std::vector<std::pair<std::size_t, std::wstring>> ReadAsOne(std::size_t first, const std::wstring& reading,
                                                                std::span<const std::size_t> breaks);
    // The last run ReadAsOne read in this Space (AfterConversion reads the
    // same run twice): its reading, breaks and context, and what it read.
    struct ReadRun {
        std::wstring reading;
        std::vector<std::size_t> breaks;
        std::uint16_t context{0};
        std::vector<std::wstring> words;
        std::vector<std::pair<std::size_t, std::wstring>> read;
    };
    std::optional<ReadRun> lastRead_;
    // The settled chunks' texts with other choices of theirs (a Japanese
    // chunk's other conversions, a chunk that reads both ways in the other
    // language), by the sum of their ranks, each text once; the first as
    // they stand. With `picks`, which choice of each chunk.
    struct MixedOption {
        bool english;
        std::wstring text;
    };
    [[nodiscard]] std::vector<std::vector<MixedOption>> MixedOptions() const;
    [[nodiscard]] std::vector<std::wstring> MixedSentences(std::size_t count,
                                                           std::vector<std::vector<std::size_t>>* picks = nullptr) const;
    // On Enter: the AI's choice among MixedSentences (SetMixAi).
    void CheckMixedByAi();
    // The sentence checked again (sentenceChunks_), when it is chosen in
    // the chunk's list.
    [[nodiscard]] bool SentenceChosen() const noexcept;
    // The sentence chosen: the chunks as it has them, the chunk being typed
    // the last of them.
    void TakeSentence();
    // The keys of the settled chunks as typed, a space between chunks.
    [[nodiscard]] std::wstring SettledKeys() const;

    // What shows while typing (MixLive.cpp).
    // Live conversion: the chunk being typed, converted, while it is clearly
    // Japanese (SetMixLiveConversion).
    [[nodiscard]] std::optional<std::wstring> MixLiveText() const;
    // English run into Japanese as Space splits it (meetingは何), for the
    // keys it was worked out for.
    [[nodiscard]] std::optional<std::wstring> MixLiveSplit() const { return MixSplitShown(true); }
    // English run into Japanese shown as Space will split it, each run
    // between punctuation on its own as Space takes them; the Japanese
    // converted (live) or as kana, with the English as written or as typed
    // (あたらしいapiのしようしょをgithubに), not all of it as letters.
    [[nodiscard]] std::optional<std::wstring> MixSplitShown(bool convert) const;

    const japanese::ChunkJudge* chunkJudge_{nullptr};
    const EnglishSpelling* englishSpelling_{nullptr};
    bool englishCorrection_{true};
    bool rejudgeSettled_{true};
    bool englishFirst_{false};
    bool sentenceCandidate_{true};
    // The settled chunks and the one being converted, checked again as a
    // whole (AfterConversion), for the list's sentence candidate.
    std::vector<SettledChunk> sentenceChunks_;
    // Enter or a capital commits or settles the chunk: no sentence
    // candidate is worked out for it.
    bool committing_{false};
    bool doubledWordOffer_{true};
    std::vector<SettledChunk> settled_;
    // Chunks to the right of the active chunk when the user navigates back
    // with <- into earlier settled chunks before pressing Enter.
    std::vector<SettledChunk> following_;
    // True while RestoreChunkForEdit re-converts a previously settled chunk
    // during <- / -> navigation (skips re-judging the rest of the sentence).
    bool navigatingChunks_{false};
    std::optional<bool> navigatingEnglish_;
    // The chunk being converted, as judged (BuildPhrases: TakeChunk, then
    // AddEnglishTypedIn and AfterKanaChunk); nothing when it was not.
    std::optional<japanese::ChunkJudge::Judgement> judged_;
    // English was committed just before the sentence, with its space after.
    bool spaceBeforeSentence_{false};
    // English was committed last; the next English committed takes a space
    // before it (none is left after text on Enter).
    bool spaceOwed_{false};
    // The chunk CommitChunk took last was English.
    bool lastChunkEnglish_{false};
    // The chunk's keys as typed, capitals kept (they go into the composer in
    // lower case); empty once the caret moved inside it.
    std::wstring typedCase_;
    bool typedCaseKept_{true};
    // The chunk judge's last judgements, by all it was given: the text and
    // the caret shown after a key each ask for the same keys, and judging
    // long keys costs much.
    struct JudgedKeys {
        std::wstring keys;
        std::size_t englishRun;
        bool japaneseInSentence;
        const EnglishSpelling* spelling;
        std::wstring englishText;
        bool spaceless;
        const japanese::ChunkJudge* judge;
        japanese::ChunkJudge::Judgement judged;
    };
    mutable std::vector<JudgedKeys> judgedKeys_;
    std::uint16_t englishContext_{0};
    // English chunks committed in a row, just before, and their text
    // (context for English Auto's spelling).
    std::size_t englishRun_{0};
    std::wstring englishText_;
    // English was committed last, with its space after it.
    bool spaceAfterEnglish_{false};
    // Japanese was committed in this sentence: punctuation after English is
    // Japanese (、。) then, English (, .) in an English sentence.
    bool japaneseInSentence_{false};
    bool dropSpaceBefore_{false};
    // Letters Enter commits as they showed (CommitChunk, BuildPhrases);
    // Japanese when what showed was the live conversion.
    std::optional<std::wstring> committedAsShown_;
    bool committedAsShownJapanese_{false};
    bool mixSlips_{true};
    bool singleVowelKana_{true};
    bool mixLive_{false};
    // MixLiveText's last conversion, by the reading it was for.
    mutable std::wstring mixLiveReading_;
    mutable std::wstring mixLiveText_;
    // Its phrases, and the context it was converted after: typed on, the
    // phrases before the last few stay (MixLiveText).
    mutable std::vector<japanese::Phrase> mixLivePhrases_;
    mutable std::uint16_t mixLiveContext_{0};
    // The chunk being typed after English alone read clearly as Japanese
    // (TypedLetters): it stays so while it is typed on.
    mutable bool japaneseAfterEnglish_{false};
    std::size_t keepMixed_{0};
    std::vector<std::wstring> lastMixed_;
    std::wstring lastMixedKeys_;
    std::wstring lastShown_;
    mutable std::wstring liveSplitKeys_;
    mutable bool liveSplitConverted_{false};
    mutable std::size_t liveSplitPending_{0};
    mutable std::size_t liveSplitTailTaken_{0};
    mutable std::optional<std::wstring> liveSplitText_;
    bool mixAi_{false};
    double mixAiMargin_{4.0};
    bool mixAiKeepNotation_{true};
    std::size_t mixAiCount_{16};
    // The recent text when the sentence's first chunk settled.
    std::wstring mixContext_;
    // StepBack showed the kana for the live conversion: typing brings the
    // conversion back.
    bool mixKanaShown_{false};
};

// Gives `composer` Mix's chunk judge (japanese::ProcessMixData), after
// japanese::AttachJapaneseData; without the English word scores it composes
// as Japanese mode does.
void AttachMixData(MixComposer& composer);

}  // namespace tekito::mix
