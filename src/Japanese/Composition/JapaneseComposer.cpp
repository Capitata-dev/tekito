#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/ComposerShared.h"

#include "Foundation/TextWidth.h"

// The composer itself: settings, committing, the context after what was
// committed, and what the composition shows. The rest is in the Composer*.cpp
// files by module.

namespace tekito::japanese {

void JapaneseComposer::SetTable(const RomajiTable* table) noexcept {
    table_ = table;
    ClearChunk();
}

void JapaneseComposer::SetInputForm(KanaForm form) noexcept {
    inputForm_ = form == KanaForm::Katakana ? KanaForm::Katakana : KanaForm::Hiragana;
}

std::wstring JapaneseComposer::FormText(KanaForm form, std::size_t begin, std::size_t length,
                                        int letterCase) const {
    std::wstring reading = conversionReading_.substr(begin, length);
    if (table_ && HasAscii() && form != KanaForm::FullWidthAlphanumeric &&
        form != KanaForm::HalfWidthAlphanumeric) {
        // Letters typed after a capital: F6-F8 read the keys as romaji.
        std::wstring keys = KeysFor(begin, length);
        for (auto& ch : keys) ch = static_cast<wchar_t>(std::towlower(ch));
        std::wstring kana;
        for (const auto& token : ReadRomaji(*table_, keys)) kana += token.kana;
        reading = ApplyTypingStyle(ToFullWidthAscii(kana));
    }
    switch (form) {
    case KanaForm::Hiragana: return ToHiragana(reading);
    case KanaForm::Katakana: return ToKatakana(reading);
    case KanaForm::HalfWidthKatakana: return ToHalfWidthKatakana(reading);
    case KanaForm::FullWidthAlphanumeric:
        return ToFullWidthAscii(ChangeCase(KeysFor(begin, length), letterCase));
    case KanaForm::HalfWidthAlphanumeric:
        return ChangeCase(KeysFor(begin, length), letterCase);
    }
    return reading;
}

std::wstring JapaneseComposer::PhraseText(const PhraseState& phrase) const {
    if (phrase.form) return FormText(*phrase.form, phrase.begin, phrase.length, phrase.letterCase);
    if (phrase.selected < phrase.candidates.size()) return phrase.candidates[phrase.selected].text;
    return conversionReading_.substr(phrase.begin, phrase.length);
}

std::wstring JapaneseComposer::Preedit() const {
    if (!IsConverted()) return AddressShown().value_or(RenderTyping(true));
    if (const auto* whole = WholeChoice()) return whole->text;
    std::wstring text;
    std::size_t skipUntil = 0;
    for (const auto& phrase : phrases_) {
        if (phrase.begin + phrase.length <= skipUntil) continue;
        text += PhraseText(phrase);
        if (!phrase.form && phrase.selected < phrase.candidates.size() &&
            phrase.candidates[phrase.selected].length > phrase.length) {
            skipUntil = phrase.begin + phrase.candidates[phrase.selected].length;
        }
    }
    if (preview_) text += PendingText();
    return text;
}

std::vector<PreeditSegment> JapaneseComposer::Segments() const {
    const auto finish = [&](std::vector<PreeditSegment> segments) {
        if (allFullWidth_) {
            for (auto& segment : segments) segment.text = ToFullWidth(segment.text);
        }
        return segments;
    };
    std::vector<PreeditSegment> segments;
    if (!IsConverted()) {
        if (const auto address = AddressShown()) {
            segments.push_back({*address, false, false});
        } else if (const auto live = LiveChunkShown()) {
            if (ConversionWaits()) {
                // The conversion waits: the kana, marked when it will change.
                const std::wstring kana = DisplayTyping();
                segments.push_back({kana, false, false, false, false, pendingMarker_ && *live != RenderTyping(true)});
            } else {
                segments.push_back({*live, true, false});
            }
        } else if (Typing()) {
            // Not taken as anything yet, even shown as letters.
            segments.push_back({LettersShown().value_or(DisplayTyping()), false, false});
        }
        return finish(std::move(segments));
    }
    // Live conversion waiting to show: each phrase as its kana, marked when
    // it will change, then the keys still pending.
    if (preview_ && !WholeChoice() && ConversionWaits()) {
        const bool katakana = TypingForm() == KanaForm::Katakana;
        for (const auto& phrase : phrases_) {
            if (phrase.begin + phrase.length > conversionReading_.size()) continue;
            std::wstring kana = conversionReading_.substr(phrase.begin, phrase.length);
            if (katakana) kana = ToKatakana(kana);
            const bool changes = PhraseText(phrase) != kana;
            segments.push_back({std::move(kana), false, false, false, false, pendingMarker_ && changes});
        }
        if (!pending_.empty()) segments.push_back({PendingText(), false, false});
        // The units still shown as their keys, at the end.
        if (const std::size_t fresh = FreshUnits(); fresh > 0) {
            std::size_t kana = 0;
            std::wstring keys;
            for (std::size_t i = units_.size() - fresh; i < units_.size(); ++i) {
                kana += units_[i].kana.size();
                keys += units_[i].keys;
            }
            const bool pendingLast = !pending_.empty();
            std::wstring tailPending = pendingLast ? segments.back().text : std::wstring{};
            if (pendingLast) segments.pop_back();
            while (kana > 0 && !segments.empty()) {
                auto& last = segments.back().text;
                const std::size_t take = std::min(kana, last.size());
                last.resize(last.size() - take);
                kana -= take;
                if (last.empty()) segments.pop_back();
            }
            segments.push_back({keys + tailPending, false, false});
        }
        return finish(std::move(segments));
    }
    const auto english = [](const PhraseCandidate& candidate) { return candidate.kind == PhraseCandidate::Kind::English; };
    if (const auto* whole = WholeChoice()) {
        segments.push_back({whole->text, true, true, false, MarksEnglish() && english(*whole)});
    } else {
        std::size_t skipUntil = 0;
        for (std::size_t i = 0; i < phrases_.size(); ++i) {
            const auto& phrase = phrases_[i];
            if (phrase.begin + phrase.length <= skipUntil) continue;
            const bool isEnglish = MarksEnglish() && !phrase.form && phrase.selected < phrase.candidates.size() &&
                                   english(phrase.candidates[phrase.selected]);
            segments.push_back({PhraseText(phrase), true, !preview_ && i == focus_, false, isEnglish});
            if (!phrase.form && phrase.selected < phrase.candidates.size() &&
                phrase.candidates[phrase.selected].length > phrase.length) {
                skipUntil = phrase.begin + phrase.candidates[phrase.selected].length;
            }
        }
    }
    // Live: the keys still pending follow, as typed.
    if (preview_ && !pending_.empty()) segments.push_back({PendingText(), false, false});
    return finish(std::move(segments));
}

const std::vector<PhraseCandidate>* JapaneseComposer::FocusedCandidates() const noexcept {
    if (!IsConverted()) return nullptr;
    return &phrases_[focus_].candidates;
}

std::size_t JapaneseComposer::FocusedSelection() const noexcept {
    return IsConverted() ? phrases_[focus_].selected : 0;
}

std::wstring JapaneseComposer::FocusedReading() const {
    if (!IsConverted()) return {};
    const auto& phrase = phrases_[focus_];
    if (phrase.begin >= conversionReading_.size()) return {};
    return conversionReading_.substr(phrase.begin, phrase.length);
}

std::vector<std::wstring> JapaneseComposer::PhraseKeys() const {
    std::vector<std::wstring> keys;
    const std::wstring typed = Keys(false);
    for (const auto& phrase : phrases_) {
        const std::size_t end = phrase.begin + phrase.length;
        if (end >= readingKeys_.size() || readingKeys_[phrase.begin] == std::wstring::npos ||
            readingKeys_[end] == std::wstring::npos || readingKeys_[end] < readingKeys_[phrase.begin]) {
            keys.emplace_back();
            continue;
        }
        keys.push_back(typed.substr(readingKeys_[phrase.begin], readingKeys_[end] - readingKeys_[phrase.begin]));
    }
    return keys;
}

std::wstring JapaneseComposer::Commit() { return CommitChunk(); }

std::wstring JapaneseComposer::CommitChunk() {
    FlushAll();
    if (IsConverted() && !preview_) TakeLongerWord();
    // Live: Enter commits the conversion as it shows; only the keys still
    // pending are read too.
    if (Live() && preview_ && !LiveRefined()) UpdateLive();
    // A URL, address, path or mention is committed as typed on Enter too (Japanese mode).
    if (UsesAddressBypass() && Typing() && !IsConverted() && !HasAscii() && !chosenPrediction_ &&
        IsAddressTyping(Keys(false))) {
        BuildPhrases(true);
    }
    // Mix: the chunk taken as English.
    if (auto english = CommitAsEnglish()) return *english;
    CommitRecord record{{}, units_, phrases_, conversionReading_, readingKeys_, context_, contextWords_, focus_,
                        preview_, asciiMode_, capitals_, settledPhrases_, settledLength_};
    const auto keep = [&](const std::wstring& text) {
        lastCommit_.reset();
        if (text.empty()) return;
        record.text = text;
        lastCommit_ = std::move(record);
    };
    if (chosenPrediction_ && *chosenPrediction_ < predictions_.size() && IsTyping()) {
        const auto prediction = predictions_[*chosenPrediction_];
        if (learning_) learning_->RecordChoice(prediction.reading, prediction.text, prediction.text);
        // A prediction's part of speech is not known here.
        context_ = 0;
        RememberWords(prediction.text);
        ClearChunk();
        std::wstring out = allFullWidth_ ? ToFullWidth(prediction.text) : prediction.text;
        keep(out);
        return out;
    }
    if (const auto* whole = WholeChoice()) {
        if (learning_) learning_->RecordChoice(whole->reading, whole->text, whole->text);
        auto text = whole->text;
        context_ = ContextAfter(text, whole->rightId);
        SetSentenceStart(EndsSentence(text));
        RememberWords(text);
        ClearChunk();
        if (allFullWidth_) text = ToFullWidth(text);
        keep(text);
        return text;
    }
    if (learning_ && IsConverted()) {
        const std::wstring& reading = conversionReading_;
        for (const auto& phrase : phrases_) {
            // Dates and sums change; they are not learned.
            if (!phrase.form && phrase.selected < phrase.candidates.size() &&
                phrase.candidates[phrase.selected].kind == PhraseCandidate::Kind::Special) {
                continue;
            }
            const std::wstring chosen = PhraseText(phrase);
            const std::wstring first = phrase.candidates.empty() ? chosen : phrase.candidates.front().text;
            learning_->RecordChoice(LearningReading(reading, phrase.begin, phrase.length),
                                    LearningText(reading, phrase.begin, phrase.length, chosen),
                                    LearningText(reading, phrase.begin, phrase.length, first));
        }
    }
    std::uint16_t last = 0;
    if (IsConverted()) {
        const auto& phrase = phrases_.back();
        if (!phrase.form && phrase.selected < phrase.candidates.size()) last = phrase.candidates[phrase.selected].rightId;
    } else if (converter_ && !units_.empty() && pending_.empty() && !HasAscii()) {
        // Kana committed as typed (こんにちは) goes on as the words it reads
        // as, not as a sentence start (こんにちは, then にじがでる: 虹が出る,
        // not に地が出る).
        if (const auto best = converter_->Best(Reading(), context_)) last = best->rightId;
    }
    auto text = IsConverted() ? Preedit() : RenderTyping(false);
    context_ = ContextAfter(text, last);
    if (!text.empty()) SetSentenceStart(EndsSentence(text));
    RememberWords(text);
    ClearChunk();
    if (allFullWidth_) text = ToFullWidth(text);
    keep(text);
    return text;
}

bool JapaneseComposer::CanCommitToFocus() const noexcept {
    if (!IsConverted() || preview_ || !pending_.empty() || WholeChoice()) return false;
    const auto& phrase = phrases_[focus_];
    const std::size_t len = (!phrase.form && phrase.selected < phrase.candidates.size() &&
                             phrase.candidates[phrase.selected].length > phrase.length)
                                ? phrase.candidates[phrase.selected].length
                                : phrase.length;
    const std::size_t end = phrase.begin + len;
    if (end >= conversionReading_.size()) return false;
    return end < readingKeys_.size() && readingKeys_[end] != std::wstring::npos;
}

std::wstring JapaneseComposer::CommitToFocus() {
    if (IsConverted() && !preview_) TakeLongerWord();
    if (!CanCommitToFocus()) return Commit();
    const std::size_t end = phrases_[focus_].begin + phrases_[focus_].length;
    const std::size_t keyEnd = readingKeys_[end];
    // The units the committed keys were typed as; a unit split in two
    // (a slip undone across it) commits everything.
    std::size_t units = 0;
    for (std::size_t keys = 0; keys < keyEnd && units < units_.size(); ++units) keys += units_[units].keys.size();
    std::size_t typed = 0;
    for (std::size_t i = 0; i < units; ++i) typed += units_[i].keys.size();
    if (typed != keyEnd || units == 0 || units >= units_.size()) return Commit();

    std::wstring text;
    for (std::size_t i = 0; i <= focus_; ++i) {
        const auto& phrase = phrases_[i];
        const std::wstring chosen = PhraseText(phrase);
        text += chosen;
        if (!learning_) continue;
        // Dates and sums change; they are not learned.
        if (!phrase.form && phrase.selected < phrase.candidates.size() &&
            phrase.candidates[phrase.selected].kind == PhraseCandidate::Kind::Special) {
            continue;
        }
        const std::wstring first = phrase.candidates.empty() ? chosen : phrase.candidates.front().text;
        learning_->RecordChoice(LearningReading(conversionReading_, phrase.begin, phrase.length),
                                LearningText(conversionReading_, phrase.begin, phrase.length, chosen),
                                LearningText(conversionReading_, phrase.begin, phrase.length, first));
    }
    const auto& last = phrases_[focus_];
    const std::uint16_t rightId =
        !last.form && last.selected < last.candidates.size() ? last.candidates[last.selected].rightId : 0;

    // The rest, as it was converted.
    std::vector<PhraseState> rest(phrases_.begin() + static_cast<std::ptrdiff_t>(focus_) + 1, phrases_.end());
    for (auto& phrase : rest) phrase.begin -= end;
    std::vector<std::size_t> restKeys;
    for (std::size_t i = end; i < readingKeys_.size(); ++i) {
        restKeys.push_back(readingKeys_[i] == std::wstring::npos ? std::wstring::npos : readingKeys_[i] - keyEnd);
    }
    const std::wstring restReading = conversionReading_.substr(end);
    std::vector<Unit> restUnits(units_.begin() + static_cast<std::ptrdiff_t>(units), units_.end());

    CommittingJapanese(keyEnd);
    context_ = ContextAfter(text, rightId);
    SetSentenceStart(EndsSentence(text));
    RememberWords(text);
    const bool ascii = asciiMode_;
    const int capitals = capitals_;
    ClearChunk();
    lastCommit_.reset();
    units_ = std::move(restUnits);
    caret_ = units_.size();
    asciiMode_ = ascii;
    capitals_ = capitals;
    conversionReading_ = restReading;
    readingKeys_ = std::move(restKeys);
    phrases_ = std::move(rest);
    focus_ = 0;
    return allFullWidth_ ? ToFullWidth(text) : text;
}

bool JapaneseComposer::Reconvert(std::wstring_view text) {
    if (!converter_ || text.empty() || IsComposing()) return false;
    const auto guess = converter_->ReadingOf(text);
    if (!guess || guess->reading.empty()) return false;
    ClearChunk();
    lastCommit_.reset();
    // Units as if typed: two kana together where the table has them (きょ).
    const std::wstring& reading = guess->reading;
    for (std::size_t at = 0; at < reading.size();) {
        const wchar_t c = reading[at];
        Unit unit{std::wstring(1, c), std::wstring(1, c), c < 0x80};
        if (table_ && !unit.ascii) {
            for (std::size_t size = std::min<std::size_t>(2, reading.size() - at); size > 0; --size) {
                auto keys = table_->KeysFor(std::wstring_view(reading).substr(at, size));
                if (keys.empty()) continue;
                unit.kana = reading.substr(at, size);
                unit.keys = std::move(keys);
                break;
            }
        }
        at += unit.kana.size();
        units_.push_back(std::move(unit));
    }
    caret_ = units_.size();
    reconverted_ = true;
    const auto* slips = keyConverter_;
    keyConverter_ = nullptr;
    BuildPhrases(true);
    keyConverter_ = slips;
    if (phrases_.empty()) {
        ClearChunk();
        return false;
    }
    // Where each word ends, in the reading and in the text: a phrase that
    // starts and ends there shows the text as it was written.
    std::map<std::size_t, std::size_t> ends{{0, 0}};
    for (std::size_t inText = 0, inReading = 0, i = 0; i < guess->pieces.size(); ++i) {
        inText += guess->pieces[i].first;
        inReading += guess->pieces[i].second;
        ends[inReading] = inText;
    }
    for (auto& phrase : phrases_) {
        const auto begin = ends.find(phrase.begin);
        const auto end = ends.find(phrase.begin + phrase.length);
        if (begin == ends.end() || end == ends.end()) continue;
        const std::wstring written(text.substr(begin->second, end->second - begin->second));
        const auto found = std::find_if(phrase.candidates.begin(), phrase.candidates.end(),
                                        [&](const PhraseCandidate& c) { return c.text == written; });
        if (found == phrase.candidates.end()) {
            phrase.candidates.insert(phrase.candidates.begin(), {written, 0, PhraseCandidate::Kind::Dictionary, false});
            phrase.selected = 0;
        } else {
            phrase.selected = static_cast<std::size_t>(found - phrase.candidates.begin());
        }
    }
    if (Preedit() != text) {
        // The phrases do not line up with the words: the text as one phrase.
        auto candidates = KanaCandidates(conversionReading_);
        candidates.insert(candidates.begin(), {std::wstring(text), 0, PhraseCandidate::Kind::Dictionary, false});
        phrases_.clear();
        phrases_.push_back({0, conversionReading_.size(), std::move(candidates)});
    }
    focus_ = 0;
    listOpen_ = false;
    return true;
}

bool JapaneseComposer::UndoCommit() {
    if (!lastCommit_ || IsComposing()) return false;
    auto record = std::move(*lastCommit_);
    lastCommit_.reset();
    units_ = std::move(record.units);
    caret_ = units_.size();
    pending_.clear();
    phrases_ = std::move(record.phrases);
    conversionReading_ = std::move(record.conversionReading);
    readingKeys_ = std::move(record.readingKeys);
    // The sentence goes on from before the text, as it did then.
    context_ = record.context;
    contextWords_ = std::move(record.contextWords);
    focus_ = phrases_.empty() ? 0 : std::min(record.focus, phrases_.size() - 1);
    listOpen_ = false;
    preview_ = record.preview;
    kanaView_ = false;
    asciiMode_ = record.asciiMode;
    capitals_ = record.capitals;
    settledPhrases_ = record.settledPhrases;
    settledLength_ = record.settledLength;
    UpdatePredictions();
    return true;
}

void JapaneseComposer::AddContentWords(std::wstring_view text, std::vector<std::wstring>& words) {
    const auto content = [](wchar_t c) {
        return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005 || (c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC;
    };
    for (std::size_t i = 0; i < text.size();) {
        if (!content(text[i])) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && content(text[end])) ++end;
        if (end - i >= 2) words.emplace_back(text.substr(i, end - i));
        i = end;
    }
}

void JapaneseComposer::SetTextBefore(std::wstring_view text) {
    if (text.size() > kRecentCharacters) text.remove_prefix(text.size() - kRecentCharacters);
    recentText_.assign(text);
}

std::uint16_t JapaneseComposer::ContextOf(std::wstring_view text) const {
    if (!converter_ || text.empty() || EndsSentence(text)) return 0;
    // Only after Japanese: English and numbers have contexts of their own.
    const wchar_t last = text.back();
    const bool japanese = (last >= 0x3041 && last <= 0x30FF) || (last >= 0x3400 && last <= 0x9FFF) ||
                          (last >= 0xF900 && last <= 0xFAFF) || last == 0x3005 || last == L'、' || last == L'，';
    if (!japanese) return 0;
    // The end of the sentence it is in, as much as its last words need.
    constexpr std::size_t kTailChars = 12;
    std::size_t begin = text.size() > kTailChars ? text.size() - kTailChars : 0;
    for (std::size_t at = text.size(); at > begin; --at) {
        if (std::wstring_view(L"。．.！!？?\r\n \x3000\t「『（(").find(text[at - 1]) != std::wstring_view::npos) {
            begin = at;
            break;
        }
    }
    const auto tail = text.substr(begin);
    if (tail == contextOfText_) return contextOfRight_;
    const auto guess = converter_->ReadingOf(tail, false);
    contextOfText_ = std::wstring(tail);
    contextOfRight_ = guess ? guess->right : 0;
    return contextOfRight_;
}

void JapaneseComposer::SetPrecedingText(std::wstring_view text) {
    // The end of it: up to 200 chars for the neural sentence check, and the
    // last 60 chars for content-word / repeated-word heuristics.
    constexpr std::size_t kRerankerPrecedingChars = 200;
    constexpr std::size_t kPrecedingChars = 60;
    rerankerPreceding_ =
        std::wstring(text.size() > kRerankerPrecedingChars ? text.substr(text.size() - kRerankerPrecedingChars) : text);
    precedingText_ = std::wstring(text.size() > kPrecedingChars ? text.substr(text.size() - kPrecedingChars) : text);
    // Text TEKITO did not just commit (the caret moved, or it was typed
    // otherwise): it is as written, so its last word's part of speech is
    // where the conversion goes on from (住所を + へいき: 併記).
    // (Its own, from a commit, stays: that knows the words as converted.)
    if (context_ == 0 || context_ == textContext_) {
        context_ = ContextOf(precedingText_);
        textContext_ = context_;
    }
    UpdateJoinedStart();
    contextWords_.clear();
    AddContentWords(precedingText_, contextWords_);
    if (contextWords_.size() > kContextWords) {
        contextWords_.erase(contextWords_.begin(),
                            contextWords_.end() - static_cast<std::ptrdiff_t>(kContextWords));
    }
}

void JapaneseComposer::SyncConverter() const {
    if (!converter_) return;
    converter_->SetEdgeContext(RerankerContext());
    converter_->UseReadingAlternations(soundReadings_);
}

void JapaneseComposer::RememberWords(std::wstring_view text) {
    recentText_ += text;
    if (recentText_.size() > kRecentCharacters) recentText_.erase(0, recentText_.size() - kRecentCharacters);
    AddContentWords(text, contextWords_);
    if (contextWords_.size() > kContextWords) {
        contextWords_.erase(contextWords_.begin(),
                            contextWords_.end() - static_cast<std::ptrdiff_t>(kContextWords));
    }
}

bool JapaneseComposer::EndsSentence(std::wstring_view before) noexcept {
    std::size_t end = before.size();
    while (end > 0 && (before[end - 1] == L' ' || before[end - 1] == L'\x3000' || before[end - 1] == L'\t')) --end;
    return end == 0 || std::wstring_view(L"。．.！!？?\r\n").find(before[end - 1]) != std::wstring_view::npos;
}

std::uint16_t JapaneseComposer::ContextAfter(std::wstring_view text, std::uint16_t rightId) noexcept {
    // A sentence that ended starts the next one afresh.
    if (text.empty() || std::wstring_view(L"。．.！!？?\n").find(text.back()) != std::wstring_view::npos) return 0;
    return rightId;
}

void JapaneseComposer::ClearChunk() noexcept {
    predictions_.clear();
    chosenPrediction_.reset();
    units_.clear();
    conversionReading_.clear();
    readingKeys_.clear();
    caret_ = 0;
    autoClosers_ = 0;
    pending_.clear();
    phrases_.clear();
    focus_ = 0;
    listOpen_ = false;
    asciiMode_ = false;
    capitals_ = 0;
    reconverted_ = false;
    keysShown_ = false;
    ResetLive();
}

void JapaneseComposer::Clear() noexcept {
    ClearChunk();
    rerankerMemory_.Clear();
}

}  // namespace tekito::japanese
