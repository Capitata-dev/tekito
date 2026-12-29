#include "Modes/Mix/MixComposer.h"

#include "Foundation/TextWidth.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Composition/JapaneseData.h"

// Mix's composer: typing, committing and what shows, where Mix differs
// from Japanese mode.

namespace tekito::mix {

using namespace tekito::japanese;

void AttachMixData(MixComposer& composer) {
    const auto data = ProcessMixData();
    composer.SetChunkJudge(data.chunks, data.nounContext);
}

void MixComposer::Insert(wchar_t key) {
    if (!chunkJudge_) {
        JapaneseComposer::Insert(key);
        return;
    }
    lastCommit_.reset();
    if (letterDelayMs_ || kanjiDelayMs_) lastKeyAt_ = Now();
    mixKanaShown_ = false;
    key = TakeCapital(key);
    phrases_.clear();
    listOpen_ = false;
    if (!TypeOverCloser(key) && !JoinSoundMark(key) && !FeedAscii(key)) {
        RejoinConsonant(key);
        Feed(key);
    }
    SplitAfterCapitals();
    UpdatePredictions();
}

wchar_t MixComposer::TakeCapital(wchar_t key) {
    // A capital is a letter of the chunk like any other; the chunk keeps it
    // for when it is English.
    // A capital after kana typed without a space (きょうはZ) starts an
    // English word: the kana before it is a Japanese chunk of its own,
    // as if Space had come between, not letters with it (kyouhaZ).
    // Not after a single kana (iPhone, eBay) nor digits alone (100GB), nor
    // in a word shown as letters or with a capital already.
    const auto kanaTyped = [&] {
        const std::wstring reading = Reading();
        return std::count_if(reading.begin(), reading.end(), [](wchar_t c) { return c >= 0x3041 && c <= 0x30FF; }) >= 2;
    };
    if (key >= L'A' && key <= L'Z' && !Live() && Typing() && !IsConverted() && pending_.empty() &&
        units_.size() >= 2 && caret_ == units_.size() && !TypedLetters() && kanaTyped() &&
        std::none_of(typedCase_.begin(), typedCase_.end(), [](wchar_t c) { return c >= L'A' && c <= L'Z'; })) {
        committing_ = true;
        Convert();
        committing_ = false;
    }
    // A converted chunk joins the sentence, and a new one starts.
    if (IsConverted() && !Live()) SettleChunk();
    if (!Typing()) {
        typedCase_.clear();
        typedCaseKept_ = true;
    }
    if (caret_ != units_.size()) typedCaseKept_ = false;
    // Keys taken back since (Backspace) are no longer typed.
    typedCase_.resize(std::min(typedCase_.size(), Keys(true).size()));
    typedCase_.push_back(key);
    if (key >= L'A' && key <= L'Z') key = static_cast<wchar_t>(key - L'A' + L'a');
    return key;
}

void MixComposer::SplitAfterCapitals() {
    if (!chunkJudge_ || !table_ || !Typing() || IsConverted() || caret_ != units_.size() || !typedCaseKept_) return;
    const std::wstring typed = typedCase_;
    const auto upper = [](wchar_t c) { return c >= L'A' && c <= L'Z'; };
    // Typed with a capital in its first letters (NHK, Zoom, iPhone).
    if (typed.size() < 3 || std::none_of(typed.begin(), typed.begin() + 2, upper)) return;
    const auto lowerCase = [](wchar_t c) { return c >= L'a' && c <= L'z'; };
    // Where the English ends: after two capitals or more (NHK, URL, OK), or
    // after a word as it is written (Zoom, GitHub), the longest.
    std::size_t end = 0;
    std::size_t capitals = 0;
    while (capitals < typed.size() && (upper(typed[capitals]) || (capitals > 0 && typed[capitals] >= L'0' && typed[capitals] <= L'9'))) {
        ++capitals;
    }
    const auto countUpper = std::count_if(typed.begin(), typed.begin() + static_cast<std::ptrdiff_t>(capitals), upper);
    std::wstring lower = typed;
    for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    if (countUpper >= 2 && capitals < typed.size()) {
        end = capitals;
    } else {
        for (std::size_t at = typed.size() - 1; at >= 2 && end == 0; --at) {
            const std::wstring word = typed.substr(0, at);
            if (!std::all_of(word.begin(), word.end(), [&](wchar_t c) { return upper(c) || lowerCase(c); }) ||
                std::none_of(word.begin(), word.end(), upper)) {
                continue;
            }
            if (chunkJudge_->EnglishWritten(lower.substr(0, at)) == word) end = at;
        }
        // Not while the keys may still be an English word (Zoomed).
        if (end > 0 && chunkJudge_->MayStartEnglishWord(lower)) end = 0;
    }
    if (end == 0 || end >= typed.size()) return;
    // What follows reads as kana, a whole syllable at least (no, not n).
    const std::wstring rest = typed.substr(end);
    if (!std::all_of(rest.begin(), rest.end(), lowerCase)) return;
    const auto tokens = ReadRomaji(*table_, rest);
    if (tokens.empty() || std::any_of(tokens.begin(), tokens.end(), [](const RomajiToken& t) { return t.leftover; })) return;
    // The English a chunk of its own, as Space settles it; the rest typed
    // again as the next chunk.
    ClearChunk();
    typedCase_.clear();
    for (const wchar_t c : typed.substr(0, end)) Insert(c);
    committing_ = true;
    Convert();
    committing_ = false;
    if (IsConverted()) SettleChunk();
    for (const wchar_t c : rest) Insert(c);
}

std::optional<std::wstring> MixComposer::TypedWithCapitals(std::wstring_view keys) const {
    if (!chunkJudge_ || !typedCaseKept_ || typedCase_.size() < keys.size()) return std::nullopt;
    const std::wstring_view typed = std::wstring_view(typedCase_).substr(0, keys.size());
    bool capital = false;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const bool upper = typed[i] >= L'A' && typed[i] <= L'Z';
        capital = capital || upper;
        if ((upper ? static_cast<wchar_t>(typed[i] - L'A' + L'a') : typed[i]) != keys[i]) return std::nullopt;
    }
    if (!capital) return std::nullopt;
    return std::wstring(typed);
}

void MixComposer::Backspace() {
    if (chunkJudge_ && !Typing()) {
        if (!settled_.empty()) {
            const auto chunk = settled_.back();
            settled_.pop_back();
            RecountSentence();
            for (const wchar_t key : chunk.typed) Insert(key);
            return;
        }
        if (!following_.empty()) {
            const auto chunk = following_.front();
            following_.erase(following_.begin());
            RestoreChunkForEdit(chunk, false);
            return;
        }
    }
    // What was typed after the caret is kept no longer.
    if (chunkJudge_ && caret_ != units_.size()) typedCaseKept_ = false;
    JapaneseComposer::Backspace();
    if (chunkJudge_ && !Typing() && settled_.empty() && !following_.empty()) {
        const auto chunk = following_.front();
        following_.erase(following_.begin());
        RestoreChunkForEdit(chunk, false);
    }
}

void MixComposer::MoveFocus(int delta) {
    if (!chunkJudge_ || !IsConverted() || delta == 0) {
        JapaneseComposer::MoveFocus(delta);
        return;
    }
    if (SentenceChosen()) DropWholeChoice();
    const bool stepWithin = (delta < 0 && focus_ > 0) || (delta > 0 && focus_ + 1 < phrases_.size());
    if (stepWithin) {
        JapaneseComposer::MoveFocus(delta);
        return;
    }
    if (delta < 0 && focus_ == 0 && !settled_.empty()) {
        if (!preview_) TakeLongerWord();
        listOpen_ = false;
        if (phrases_.size() > 1) DropWholeChoice();
        SettledChunk current = SnapshotActiveChunk();
        following_.insert(following_.begin(), std::move(current));
        SettledChunk prev = std::move(settled_.back());
        settled_.pop_back();
        RestoreChunkForEdit(prev, /*focusEnd=*/true);
        return;
    }
    if (delta > 0 && focus_ + 1 >= phrases_.size() && !following_.empty()) {
        if (!preview_) TakeLongerWord();
        listOpen_ = false;
        if (phrases_.size() > 1) DropWholeChoice();
        SettledChunk current = SnapshotActiveChunk();
        settled_.push_back(std::move(current));
        LowerSentenceStarts();
        SettledChunk next = std::move(following_.front());
        following_.erase(following_.begin());
        RestoreChunkForEdit(next, /*focusEnd=*/false);
        return;
    }
    JapaneseComposer::MoveFocus(delta);
}

MixComposer::SettledChunk MixComposer::SnapshotActiveChunk() {
    SettledChunk chunk = ChunkAsSettled();
    chunk.isEnglish = ChoseEnglish();
    std::wstring text = Preedit();
    while (!text.empty() && text.back() == L' ') text.pop_back();
    const bool edited = std::any_of(phrases_.begin(), phrases_.end(), [](const PhraseState& p) {
        return p.userEdited || p.form.has_value() || p.selected != 0;
    });
    if (edited) chunk.locked = chunk.picked = true;
    if (!chunk.isEnglish && slipUndone_) chunk.locked = true;
    if (!chunk.isEnglish && std::any_of(text.begin(), text.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        })) {
        chunk.locked = true;
    }
    (chunk.isEnglish ? chunk.english : chunk.japanese) = text;
    std::erase(chunk.japaneseChoices, chunk.japanese);
    chunk.japaneseChoices.insert(chunk.japaneseChoices.begin(), chunk.japanese);
    chunk.ownEnglish = chunk.english;
    return chunk;
}

void MixComposer::RestoreChunkForEdit(const SettledChunk& chunk, bool focusEnd) {
    ClearChunk();
    typedCase_.clear();
    typedCaseKept_ = true;
    RecountSentence();
    sentenceStart_ = chunk.sentenceStart;
    context_ = chunk.context;
    spaceAfterEnglish_ = false;
    for (const auto& s : settled_) {
        if (!s.marksOnly) spaceAfterEnglish_ = s.isEnglish;
    }
    // Re-feed the chunk's raw keys directly without triggering SettleChunk or SplitAfterCapitals.
    for (wchar_t key : chunk.typed) {
        typedCase_.push_back(key);
        if (key >= L'A' && key <= L'Z') key = static_cast<wchar_t>(key - L'A' + L'a');
        if (!TypeOverCloser(key) && !JoinSoundMark(key) && !FeedAscii(key)) {
            RejoinConsonant(key);
            Feed(key);
        }
    }
    committing_ = true;
    navigatingChunks_ = true;
    navigatingEnglish_ = chunk.marksOnly ? std::nullopt : std::optional<bool>(chunk.isEnglish);
    BuildPhrases(true);
    navigatingEnglish_.reset();
    navigatingChunks_ = false;
    committing_ = false;
    // Preserve the chunk's currently displayed text at index 0 so browsing
    // across chunks with <- / -> never causes text to flicker or revert.
    const std::wstring target = chunk.isEnglish ? chunk.english : chunk.japanese;
    if (!target.empty() && !phrases_.empty()) {
        std::wstring current = Preedit();
        while (!current.empty() && current.back() == L' ') current.pop_back();
        if (current != target) {
            if (phrases_.size() == 1) {
                auto& candidates = phrases_.front().candidates;
                const auto found = std::find_if(candidates.begin(), candidates.end(),
                                                [&](const PhraseCandidate& c) { return c.text == target; });
                if (found != candidates.end()) {
                    std::rotate(candidates.begin(), found, found + 1);
                } else {
                    candidates.insert(candidates.begin(),
                                      {target, 0,
                                       chunk.isEnglish ? PhraseCandidate::Kind::English : PhraseCandidate::Kind::Dictionary,
                                       false});
                }
                phrases_.front().selected = 0;
            } else if (SelectWritten(target)) {
                PutShownFirst();
            }
        }
    }
    focus_ = phrases_.empty() ? 0 : (focusEnd ? phrases_.size() - 1 : 0);
    listOpen_ = false;
}

std::vector<PreeditSegment> MixComposer::Segments() const {
    // The sentence checked again, chosen: it shows whole, in place of the
    // chunks before.
    if (SentenceChosen()) return JapaneseComposer::Segments();
    auto segments = HeldSegments();
    // The chunk converted, not sure of its language (both offered).
    const bool undecided = chunkJudge_ && IsConverted() && judged_ && judged_->Either() &&
                           std::none_of(phrases_.begin(), phrases_.end(), [](const PhraseState& p) { return p.selected != 0; });
    for (auto& segment : JapaneseComposer::Segments()) {
        segment.undecided = undecided;
        segments.push_back(std::move(segment));
    }
    // English converted with Space shows the space it will be followed by,
    // so what is typed next is seen as a word of its own — except right before
    // a following Japanese or punctuation chunk when navigating back with <-.
    const bool activeEnglish = chunkJudge_ && ChoseEnglish();
    const bool japaneseFollows = !following_.empty() && !following_.front().marksOnly && !following_.front().isEnglish;
    const bool markFollows = !following_.empty() && following_.front().marksOnly;
    if (activeEnglish && !segments.empty() && !japaneseFollows && !markFollows) {
        const auto& last = segments.back().text;
        const wchar_t tail = last.empty() ? L'\0' : (allFullWidth_ ? ToHalfWidthAsciiText(last).back() : last.back());
        if (tail && tail < 0x3000 && tail != L' ') segments.push_back({L" ", false, false});
    }
    for (auto& seg : FollowingSegments(activeEnglish)) segments.push_back(std::move(seg));
    if (allFullWidth_) {
        for (auto& segment : segments) segment.text = ToFullWidth(segment.text);
    }
    return segments;
}

std::vector<PreeditSegment> MixComposer::FollowingSegments(bool activeEnglish) const {
    std::vector<PreeditSegment> segments;
    if (following_.empty()) return segments;
    bool englishBefore = activeEnglish;
    for (std::size_t i = 0; i < following_.size(); ++i) {
        const auto& chunk = following_[i];
        const bool english = chunk.marksOnly ? englishBefore : chunk.isEnglish;
        if (english && !chunk.marksOnly && chunk.english.empty()) continue;
        std::wstring text;
        // Space between consecutive following English chunks (the space after
        // the active English chunk was already emitted above).
        if (i > 0 && englishBefore && english && !chunk.marksOnly) text.push_back(L' ');
        text += english ? chunk.english : chunk.japanese;
        const bool undecided = !chunk.marksOnly && !chunk.locked && chunk.Either();
        if (!segments.empty() && segments.back().english == english && segments.back().undecided == undecided) {
            segments.back().text += text;
        } else {
            segments.push_back({std::move(text), true, false, true, english, false, undecided});
        }
        englishBefore = english;
    }
    return segments;
}

std::vector<PreeditSegment> MixComposer::HeldSegments() const {
    std::vector<PreeditSegment> segments;
    if (settled_.empty()) return segments;
    // Japanese next: converted, or typed and shown as kana (このfileを as
    // it will be committed; while only a key or letters show, the space
    // stays, so that they do not read as part of the word).
    const bool kanaTyped = !IsConverted() && !units_.empty() && !TypedLetters();
    const bool japaneseNext = (IsConverted() && !ChoseEnglish()) || kanaTyped;
    // Japanese next in the same sentence: English capitalized only for
    // starting it shows in lower case, as it is committed
    // (LowerSentenceStarts).
    std::size_t lowerFrom = settled_.size();
    if (japaneseNext && !sentenceStart_) {
        lowerFrom = 0;
        for (std::size_t i = settled_.size(); i > 0; --i) {
            if (settled_[i - 1].sentenceStart) {
                lowerFrom = i - 1;
                break;
            }
        }
    }
    // One segment for each run of English or Japanese chunks, joined as
    // SettledText joins them (English words apart).
    bool englishBefore = false;
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        const auto& chunk = settled_[i];
        const bool english = chunk.marksOnly ? englishBefore : chunk.isEnglish;
        // A word taken out (the the) shows nothing.
        if (english && !chunk.marksOnly && chunk.english.empty()) continue;
        std::wstring text;
        if (!segments.empty() && englishBefore && english && !chunk.marksOnly) text.push_back(L' ');
        std::wstring written = english ? chunk.english : chunk.japanese;
        if (i >= lowerFrom && chunk.isEnglish && chunk.capitalized && !written.empty() && written.front() >= L'A' &&
            written.front() <= L'Z') {
            written.front() = static_cast<wchar_t>(written.front() - L'A' + L'a');
        }
        text += written;
        // Chunks not sure of their language apart, to be marked.
        const bool undecided = !chunk.marksOnly && !chunk.locked && chunk.Either();
        if (!segments.empty() && segments.back().english == english && segments.back().undecided == undecided) {
            segments.back().text += text;
        } else {
            segments.push_back({std::move(text), true, false, true, english, false, undecided});
        }
        englishBefore = english;
    }
    // English settled last keeps its space before what is typed next,
    // unless that is Japanese.
    bool englishLast = false;
    for (const auto& chunk : settled_) {
        if (!chunk.marksOnly) englishLast = chunk.isEnglish;
    }
    if (!segments.empty()) {
        auto& last = segments.back().text;
        if (englishLast && Typing() && !japaneseNext && !last.empty() && last.back() < 0x3000) last.push_back(L' ');
    }
    return segments;
}

std::wstring MixComposer::Commit() {
    if (!chunkJudge_) return CommitChunk();
    committing_ = true;
    // Enter commits what is shown, and converts nothing: Japanese typed
    // without Space stays kana, unless live conversion shows it converted;
    // English is taken as Space takes it (CommitChunk); a prediction picked
    // with Tab as it is.
    if (Typing() && !IsConverted() && !PredictionChosen()) {
        // The live conversion as it shows.
        if (const auto live = MixLiveText()) {
            committedAsShown_ = *live;
            committedAsShownJapanese_ = true;
            BuildPhrases(true);
        }
    }
    std::wstring text;
    if (settled_.empty() && following_.empty()) {
        text = CommitChunk();
    } else {
        // Then the sentence (including any following chunks held while navigating back).
        if (Typing()) SettleChunk();
        for (auto& chunk : following_) settled_.push_back(std::move(chunk));
        following_.clear();
        text = CommitSentence();
    }
    // No space is left after the text (Hello, nice to meet you.); English
    // committed next takes one before it, Japanese none.
    const bool owed = spaceOwed_;
    spaceOwed_ = false;
    while (!text.empty() && (text.back() == L' ' || (allFullWidth_ && text.back() == L'　'))) {
        text.pop_back();
        spaceOwed_ = true;
    }
    const wchar_t first = text.empty() ? L'\0' : (allFullWidth_ ? ToHalfWidthAsciiText(text.substr(0, 1)).front() : text.front());
    const bool english = (first >= L'a' && first <= L'z') || (first >= L'A' && first <= L'Z') ||
                         (first >= L'0' && first <= L'9');
    if (owed && english) text.insert(0, 1, L' ');
    if (allFullWidth_) {
        text = ToFullWidth(text);
        if (lastCommit_) lastCommit_->text = text;
    }
    dropSpaceBefore_ = false;
    committing_ = false;
    return text;
}

std::optional<std::wstring> MixComposer::CommitAsEnglish() {
    // Enter before Space commits letters as they are shown,
    // not put right.
    if (chunkJudge_ && Typing() && !IsConverted() && !HasAscii() && !chosenPrediction_) {
        if (const auto letters = LettersShown()) {
            committedAsShown_ = *letters;
            BuildPhrases(true);
        }
    }
    if (!chunkJudge_) return std::nullopt;
    const bool english = ChoseEnglish();
    LearnLanguage(english);
    lastChunkEnglish_ = english;
    englishRun_ = english ? englishRun_ + 1 : 0;
    if (!english) englishText_.clear();
    if (english) {
        auto text = Preedit();
        englishText_ += text;
        englishText_.push_back(L' ');
        if (learning_ && IsConverted()) {
            const auto& phrase = phrases_[focus_];
            if (!phrase.form && phrase.selected < phrase.candidates.size() &&
                phrase.candidates[phrase.selected].kind != PhraseCandidate::Kind::Special) {
                learning_->RecordChoice(conversionReading_, phrase.candidates[phrase.selected].text,
                                        phrase.candidates.front().text);
            }
        }
        // A Japanese mark after English (you。) takes no space; English
        // punctuation (you.) is spaced like a word.
        const bool japaneseMark = !text.empty() && text.back() >= 0x3000;
        if (!japaneseMark) text.push_back(L' ');
        context_ = englishContext_;
        // Only punctuation after English (a "." of its own) goes in
        // place of the space after it; ./src does not.
        const auto marks = std::wstring_view(text).substr(0, text.find_last_not_of(L' ') + 1);
        dropSpaceBefore_ = spaceAfterEnglish_ && !marks.empty() && marks.find_first_not_of(kWrittenMarks) == std::wstring_view::npos;
        spaceAfterEnglish_ = !japaneseMark;
        SetSentenceStart(EndsSentence(text));
        ClearChunk();
        lastCommit_.reset();
        return text;
    }
    // Japanese after English takes its space back.
    dropSpaceBefore_ = spaceAfterEnglish_;
    spaceAfterEnglish_ = false;
    japaneseInSentence_ = true;
    return std::nullopt;
}

void MixComposer::CommittingJapanese(std::size_t keyEnd) {
    if (chunkJudge_) {
        // Japanese after English takes its space back, as Enter does.
        dropSpaceBefore_ = spaceAfterEnglish_;
        spaceAfterEnglish_ = false;
        japaneseInSentence_ = true;
        lastChunkEnglish_ = false;
    }
    // The keys left keep the capitals they were typed with.
    if (typedCase_.size() >= keyEnd) typedCase_ = typedCase_.substr(keyEnd);
}

bool MixComposer::CanCommitToFocus() const noexcept {
    if (!settled_.empty() || !following_.empty() || (chunkJudge_ && ChoseEnglish())) return false;
    return JapaneseComposer::CanCommitToFocus();
}

void MixComposer::ClearChunk() noexcept {
    JapaneseComposer::ClearChunk();
    mixKanaShown_ = false;
    mixLiveReading_.clear();
    mixLivePhrases_.clear();
    japaneseAfterEnglish_ = false;
    sentenceChunks_.clear();
}

void MixComposer::Clear() noexcept {
    JapaneseComposer::Clear();
    // The chunks held for Enter go too, so they do not come back with what
    // is typed next.
    if (!settled_.empty() || !following_.empty()) {
        settled_.clear();
        following_.clear();
        RecountSentence();
    }
    spaceBeforeSentence_ = false;
    lastChunkEnglish_ = false;
}

void MixComposer::ForgetContext() noexcept {
    JapaneseComposer::ForgetContext();
    mixContext_.clear();
    lastShown_.clear();
    englishRun_ = 0;
    englishText_.clear();
    spaceAfterEnglish_ = false;
    dropSpaceBefore_ = false;
    spaceOwed_ = false;
}

void MixComposer::SetSentenceStart(bool start) noexcept {
    JapaneseComposer::SetSentenceStart(start);
    // A new sentence: what came before is not its English or Japanese.
    if (start) {
        japaneseInSentence_ = false;
        englishRun_ = 0;
        englishText_.clear();
    }
}

std::wstring MixComposer::TypedKeys() const {
    std::wstring keys;
    for (const auto& chunk : settled_) keys += chunk.typed + L" ";
    const std::wstring active = JapaneseComposer::TypedKeys();
    if (!active.empty()) keys += active + L" ";
    for (const auto& chunk : following_) keys += chunk.typed + L" ";
    while (!keys.empty() && keys.back() == L' ') keys.pop_back();
    return keys;
}

std::wstring MixComposer::ReportReading() const {
    const auto chunkReading = [&](const SettledChunk& chunk) {
        std::wstring kana;
        if (!chunk.isEnglish && table_) {
            for (const auto& token : ReadRomaji(*table_, chunk.keys)) kana += token.kana;
        }
        return (kana.empty() ? chunk.typed : ToHiragana(kana)) + L" ";
    };
    std::wstring reading;
    for (const auto& chunk : settled_) reading += chunkReading(chunk);
    reading += JapaneseComposer::ReportReading();
    if (!following_.empty()) {
        if (!reading.empty() && reading.back() != L' ') reading.push_back(L' ');
        for (const auto& chunk : following_) reading += chunkReading(chunk);
        while (!reading.empty() && reading.back() == L' ') reading.pop_back();
    }
    return reading;
}

}  // namespace tekito::mix
