#include "Modes/Auto/EnglishTyping.h"

#include "English/UserLearning.h"
#include "Foundation/TextWidth.h"
#include "Modes/Auto/EnglishKeys.h"
#include "Modes/Auto/EnglishText.h"

#include <algorithm>
#include <cwctype>
#include <utility>
#include <vector>

namespace tekito {

namespace {

using Kind = EnglishInput::Kind;

EnglishInput Of(Kind kind, wchar_t character = 0) {
    EnglishInput input;
    input.kind = kind;
    input.character = character;
    return input;
}

EnglishOutcome Done(bool worked) { return worked ? EnglishOutcome::Taken : EnglishOutcome::Failed; }

bool PutsWordBeforeRight(const Candidate& candidate) { return !candidate.wordBeforeMeant.empty(); }

// Adapts an EnglishDocument for full-width output while keeping internal
// spelling, context lookup, and undo logic operating on normal ASCII.
class FullWidthEnglishDocument final : public EnglishDocument {
public:
    explicit FullWidthEnglishDocument(EnglishDocument& inner) : inner_(inner) {}

    std::wstring TextBeforeCaret() override { return ToHalfWidthAsciiText(inner_.TextBeforeCaret()); }
    std::wstring RecentlyTyped() override { return ToHalfWidthAsciiText(inner_.RecentlyTyped()); }
    bool ReadAroundComposition(std::wstring& before, std::wstring& after) override {
        const bool ok = inner_.ReadAroundComposition(before, after);
        before = ToHalfWidthAsciiText(before);
        after = ToHalfWidthAsciiText(after);
        return ok;
    }
    bool HasComposition() override { return inner_.HasComposition(); }
    bool StartComposition() override { return inner_.StartComposition(); }
    bool StartCompositionBefore(std::size_t count) override { return inner_.StartCompositionBefore(count); }
    bool ReplaceComposition(const std::wstring& text) override { return inner_.ReplaceComposition(ToFullWidth(text)); }
    bool EndComposition() override { return inner_.EndComposition(); }
    void ClearCompositionUnderline() override { inner_.ClearCompositionUnderline(); }
    bool Insert(const std::wstring& text) override { return inner_.Insert(ToFullWidth(text)); }
    bool InsertPair(const std::wstring& open, const std::wstring& close) override {
        return inner_.InsertPair(ToFullWidth(open), ToFullWidth(close));
    }
    bool ReplaceBeforeCaret(std::size_t count, const std::wstring& text) override {
        return inner_.ReplaceBeforeCaret(count, ToFullWidth(text));
    }
    bool RestoreBeforeCaret(const std::wstring& shown, const std::wstring& typed) override {
        return inner_.RestoreBeforeCaret(ToFullWidth(shown), ToFullWidth(typed));
    }
    bool ReplaceBeforeComposition(const std::wstring& shown, const std::wstring& text) override {
        return inner_.ReplaceBeforeComposition(ToFullWidth(shown), ToFullWidth(text));
    }
    bool ShowCandidates() override { return inner_.ShowCandidates(); }
    void HideCandidates() override { inner_.HideCandidates(); }

private:
    EnglishDocument& inner_;
};

}  // namespace

std::optional<EnglishInput> EnglishTyping::TranslateKey(keys::KeyChord chord, wchar_t typed,
                                                        const keys::Keymap& keymap, bool specialEnds,
                                                        bool vertical) const {
    switch (EnglishKeyActionFor(machine_, chord, keymap, vertical)) {
    case EnglishKeyAction::Application:
        if (options_.allFullWidth && machine_.Mode() != InputMode::Direct && !machine_.IsActive() &&
            !chord.IsShortcut() && typed >= 0x20 && typed <= 0x7E) {
            return Of(Kind::FullWidthChar, typed);
        }
        return std::nullopt;
    case EnglishKeyAction::Typing: break;
    case EnglishKeyAction::Convert: return Of(Kind::Convert);
    case EnglishKeyAction::NextCandidate: return Of(Kind::NextCandidate);
    case EnglishKeyAction::PreviousCandidate: return Of(Kind::PreviousCandidate);
    case EnglishKeyAction::Backspace: return Of(Kind::Backspace);
    case EnglishKeyAction::Cancel: return Of(Kind::Cancel);
    case EnglishKeyAction::Commit: return Of(Kind::Commit);
    case EnglishKeyAction::EndWord: return Of(Kind::EndWord);
    }
    if (typed < 0x20 || typed == 0x7f) return std::nullopt;
    // While actively navigating the candidate list (after Down / Tab), 1-9
    // immediately pick and commit the numbered candidate on the current page.
    if (options_.numberKeys && machine_.IsCandidateNavigationActive() && !chord.IsShortcut() &&
        !chord.Has(keys::kShift) && typed >= L'1' && typed <= L'9') {
        const std::size_t row = static_cast<std::size_t>(typed - L'1');
        if (row < machine_.VisibleCount() && machine_.PageStart() + row < machine_.Candidates().size()) {
            EnglishInput pick = Of(Kind::CandidateSelection);
            pick.candidateIndex = machine_.PageStart() + row;
            pick.commitCandidate = true;
            return pick;
        }
    }
    // "--" becomes a dash; a hyphen inside a word still ends it as typed.
    if (options_.smartPunctuation && typed == L'-' &&
        !(machine_.IsActive() && machine_.State() == CompositionState::Composing)) {
        return Of(Kind::SmartPunctuation, typed);
    }
    if (specialEnds && SpecialConversions::Installed().MayEndEnglish(typed, options_.conversion.special)) {
        return Of(Kind::SpecialEnd, typed);
    }
    return TranslateCharacter(typed);
}

std::optional<EnglishInput> EnglishTyping::TranslateCharacter(wchar_t character) const {
    if (options_.bracketPairs && std::wstring_view(L"([{").find(character) != std::wstring_view::npos) {
        return Of(Kind::BracketPair, character);
    }
    if (options_.smartPunctuation && (character == L'"' || character == L'\'')) {
        const bool inWord = machine_.IsActive() && machine_.State() == CompositionState::Composing;
        if (inWord && character == L'"') {
            auto input = Of(Kind::Punctuation, L'”');
            input.punctuationRole = PunctuationRole::ClauseSeparator;
            return input;
        }
        if (!inWord) return Of(Kind::SmartPunctuation, character);
    }
    // Right after a word a mark put right: a letter or digit (or @ _ / %)
    // goes on with it, as typed (Printable undoes the fix).
    if (!machine_.IsActive() && !markFixShown_.empty() &&
        (std::iswalnum(character) || std::wstring_view(L"@_/%:").find(character) != std::wstring_view::npos)) {
        return Of(Kind::Printable, character);
    }
    PunctuationRole role{};
    if (TryClassifyPunctuation(character, role)) {
        if (!machine_.IsActive()) {
            return options_.allFullWidth && character >= 0x20 && character <= 0x7E
                       ? std::optional<EnglishInput>(Of(Kind::FullWidthChar, character))
                       : std::nullopt;
        }
        auto input = Of(Kind::Punctuation, character);
        input.punctuationRole = role;
        return input;
    }
    if (!IsWordCharacter(character)) {
        // Digits and symbols are not part of a word: finish the word being
        // typed as it stands and let the character through (or emit full-width).
        if (options_.allFullWidth && character >= 0x20 && character <= 0x7E) {
            return Of(Kind::FullWidthChar, character);
        }
        if (!machine_.IsActive()) return std::nullopt;
        return Of(Kind::EndWord);
    }
    if (!machine_.IsActive() && !std::iswalpha(character)) {
        return options_.allFullWidth && character >= 0x20 && character <= 0x7E
                   ? std::optional<EnglishInput>(Of(Kind::FullWidthChar, character))
                   : std::nullopt;  // no word starts with '
    }
    return Of(Kind::Printable, character);
}

std::optional<EnglishInput> EnglishTyping::ResolveSpecial(const EnglishInput& input,
                                                          std::wstring_view preceding) const {
    const std::wstring normalized = options_.allFullWidth ? ToHalfWidthAsciiText(preceding) : std::wstring{};
    const std::wstring_view context = options_.allFullWidth ? std::wstring_view(normalized) : preceding;
    if (input.kind != Kind::SpecialEnd || SpecialEnding(context, input.character)) return input;
    return TranslateCharacter(input.character);
}

bool EnglishTyping::LetsKeyThrough(const EnglishInput& input) const noexcept {
    return input.kind == Kind::EndWord || (input.kind == Kind::Commit && !machine_.UserChose());
}

std::optional<SpecialConversions::Ending> EnglishTyping::SpecialEnding(std::wstring_view preceding,
                                                                      wchar_t character) const {
    std::wstring text(preceding);
    text.push_back(character);
    auto ending = SpecialConversions::Installed().EnglishEnding(text, options_.conversion.special);
    // What was typed before the key must be in the document: at least one
    // character of it.
    if (ending && ending->length < 2) ending.reset();
    return ending;
}

void EnglishTyping::Reset() noexcept {
    machine_.Reset();
    raw_.clear();
    symbol_ = false;
    leftTyped_.clear();
    leftShown_.clear();
    beforeShown_.clear();
    beforeMeant_.clear();
    markFixShown_.clear();
    markFixTyped_.clear();
}

bool EnglishTyping::EndComposition(EnglishDocument& document) {
    symbol_ = false;
    // The word before stays as the candidate taken left it.
    beforeShown_.clear();
    beforeMeant_.clear();
    return document.EndComposition();
}

std::vector<Candidate> EnglishTyping::Rows() const {
    auto rows = machine_.Candidates();
    for (auto& row : rows) {
        if (PutsWordBeforeRight(row)) row.text = row.wordBeforeMeant + row.text;
        if (options_.allFullWidth) row.text = ToFullWidth(row.text);
    }
    return rows;
}

void EnglishTyping::LeaveWord(const std::wstring& typed, const std::wstring& shown) {
    leftTyped_.clear();
    leftShown_.clear();
    // One word and its one space.
    if (shown.size() < 2 || shown.back() != L' ' || shown.find(L' ') != shown.size() - 1) return;
    leftTyped_ = typed;
    leftShown_ = shown.substr(0, shown.size() - 1);
}

void EnglishTyping::OfferWordBefore(const std::wstring& preceding, std::vector<Candidate>& candidates) const {
    if (!options_.wordBefore || !engine_ || leftShown_.empty() || candidates.empty()) return;
    // The word before is still there, with its space, right before this one.
    const std::wstring ending = leftShown_ + L" ";
    if (!preceding.ends_with(ending)) return;
    const std::wstring_view before(preceding.data(), preceding.size() - ending.size());
    // As typed, it is looked at as it is; put right by Space, the fix is.
    const auto meant = leftTyped_ == leftShown_ ? engine_->Recheck(leftShown_, before, raw_)
                                                : engine_->Revise(leftTyped_, leftShown_, before, raw_);
    if (!meant || *meant == leftShown_) return;
    // This word as typed, after it in the list: Space never takes it.
    const auto original = std::find_if(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
        return candidate.isOriginal || candidate.text == raw_;
    });
    Candidate offer;
    offer.text = original != candidates.end() ? original->text : raw_;
    offer.label = SemanticLabel::Suggestion;
    offer.policyFlags = CandidatePolicySuggestOnly;
    offer.sourceFlags = CandidateSourceWordBefore;
    offer.wordBefore = ending;
    offer.wordBeforeMeant = *meant + L" ";
    const std::size_t at = original != candidates.end()
                               ? static_cast<std::size_t>(std::distance(candidates.begin(), original)) + 1
                               : 1;
    candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(std::min(at, candidates.size())),
                      std::move(offer));
}

void EnglishTyping::MatchWordBefore(EnglishDocument& document, const Candidate* shown) {
    const bool wanted = shown && PutsWordBeforeRight(*shown);
    if (!beforeMeant_.empty()) {
        if (wanted && shown->wordBeforeMeant == beforeMeant_) return;
        (void)document.ReplaceBeforeComposition(beforeMeant_, beforeShown_);
        beforeShown_.clear();
        beforeMeant_.clear();
    }
    if (wanted && document.ReplaceBeforeComposition(shown->wordBefore, shown->wordBeforeMeant)) {
        beforeShown_ = shown->wordBefore;
        beforeMeant_ = shown->wordBeforeMeant;
    }
}

const Candidate* EnglishTyping::ShownCandidate() const noexcept {
    const auto& candidates = machine_.Candidates();
    if (machine_.State() != CompositionState::Cycling || machine_.SelectedIndex() >= candidates.size()) return nullptr;
    return &candidates[machine_.SelectedIndex()];
}

bool EnglishTyping::FinishWord(EnglishDocument& document) {
    symbol_ = false;
    if (document.HasComposition() && !EndComposition(document)) return false;
    document.HideCandidates();
    machine_.Reset();
    raw_.clear();
    return true;
}

bool EnglishTyping::Show(EnglishDocument& document, const std::wstring& text) {
    shown_ = text;
    if (!options_.smartPunctuation) return document.ReplaceComposition(text);
    std::wstring shown = text;
    std::replace(shown.begin(), shown.end(), L'\'', L'’');
    return document.ReplaceComposition(shown);
}

void EnglishTyping::Refresh(EnglishDocument& document) {
    if (!engine_) {
        machine_.Reset();
        document.HideCandidates();
        return;
    }
    ConversionRequest request;
    (void)document.ReadAroundComposition(request.context.precedingText, request.context.followingText);
    request.rawText = raw_;
    request.context.sentenceStart = sentenceStart_;
    request.capitalization.origin = capitalization_;
    request.options = options_.conversion;
    auto result = engine_->Convert(request);
    OfferWordBefore(request.context.precedingText, result.candidates);
    machine_.BeginOrUpdate(raw_, std::move(result.candidates));
    ShowCandidates(document);
}

void EnglishTyping::ShowCandidates(EnglishDocument& document) {
    if (!document.ShowCandidates() || !social_) return;
    // Social expressions the user saw, chosen or not.
    for (const auto& candidate : machine_.Candidates()) {
        if (candidate.socialRange != SocialRangeUnspecified) social_->RecordExposure(SocialTrigger(), candidate.text);
    }
}

std::wstring_view EnglishTyping::SocialTrigger() const noexcept {
    const std::wstring_view raw(raw_);
    return raw.starts_with(L':') ? raw.substr(1) : raw;
}

void EnglishTyping::LearnSocialSelection(const Candidate& candidate) {
    if (!Learns() || !social_ || candidate.socialRange == SocialRangeUnspecified) return;
    social_->RecordSelection(SocialTrigger(), candidate.text);
    for (const auto& other : machine_.Candidates()) {
        if (&other != &candidate && other.socialRange != SocialRangeUnspecified) {
            social_->RecordNonSelection(SocialTrigger(), other.text);
        }
    }
}

void EnglishTyping::LearnDecision(std::size_t selectedIndex) {
    const auto& candidates = machine_.Candidates();
    if (!Learns() || raw_.empty() || selectedIndex >= candidates.size()) return;
    const auto& selected = candidates[selectedIndex];
    // The word before put right says nothing about this one, which it
    // leaves as typed.
    if (selected.text.empty() || PutsWordBeforeRight(selected)) return;
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& candidate = candidates[index];
        if (candidate.text.empty() || PutsWordBeforeRight(candidate)) continue;
        words_->RecordExposure(raw_, candidate.text);
        if (index != selectedIndex) words_->RecordNonSelection(raw_, candidate.text);
    }
    words_->RecordSelection(raw_, selected.text);
}

void EnglishTyping::LearnChoice() {
    if (machine_.UserChose()) LearnDecision(machine_.SelectedIndex());
}

void EnglishTyping::LearnKept(const std::wstring& raw, const std::wstring& committed, bool chose) {
    if (!Learns()) return;
    if (committed == raw) {
        words_->RecordRawKeep(raw);
    } else if (chose && !committed.empty()) {
        words_->RecordCandidateSelection(committed);
    }
}

std::wstring EnglishTyping::ShownWord() const {
    const auto& candidates = machine_.Candidates();
    const auto selected = machine_.SelectedIndex();
    return machine_.State() == CompositionState::Cycling && selected < candidates.size() ? candidates[selected].text
                                                                                         : raw_;
}

EnglishOutcome EnglishTyping::SpecialEnd(EnglishDocument& document, wchar_t character) {
    const std::wstring preceding = document.TextBeforeCaret();
    const auto ending = SpecialEnding(preceding, character);
    // A word being typed ends as it stands.
    if (!FinishWord(document)) return EnglishOutcome::Failed;
    // The document changed since the key was looked at: type it as it is.
    const std::wstring typed(1, character);
    if (!ending || !document.StartCompositionBefore(ending->length - 1)) return Done(document.Insert(typed));
    raw_ = preceding.substr(preceding.size() - (ending->length - 1));
    raw_.push_back(character);
    if (!Show(document, raw_)) return EnglishOutcome::Failed;
    // What was typed stays first; the symbols or the sum are only offered.
    std::vector<Candidate> candidates;
    Candidate original;
    original.text = raw_;
    original.label = SemanticLabel::Original;
    original.isOriginal = true;
    original.isProtected = true;
    original.policyFlags = CandidatePolicyProtect;
    candidates.push_back(std::move(original));
    for (const auto& offer : ending->offers) {
        if (offer == raw_) continue;
        Candidate candidate;
        candidate.text = offer;
        candidate.isProtected = true;
        candidate.policyFlags = CandidatePolicySuggestOnly;
        candidates.push_back(std::move(candidate));
    }
    symbol_ = true;
    machine_.BeginOrUpdate(raw_, std::move(candidates));
    ShowCandidates(document);
    return EnglishOutcome::Taken;
}

EnglishOutcome EnglishTyping::SmartPunctuation(EnglishDocument& document, wchar_t character) {
    // A word ended by Space stays as it is shown.
    if (!FinishWord(document)) return EnglishOutcome::Failed;
    const auto preceding = document.TextBeforeCaret();
    if (character == L'-') {
        if (MakesEmDash(preceding)) return Done(document.ReplaceBeforeCaret(1, L"—"));
        if (SpecialEnding(preceding, character)) return SpecialEnd(document, character);
        return Done(document.Insert(L"-"));
    }
    return Done(document.Insert(std::wstring(1, SmartQuote(character, preceding))));
}

EnglishOutcome EnglishTyping::Printable(EnglishDocument& document, wchar_t character, const std::wstring& markFixShown,
                                        const std::wstring& markFixTyped) {
    if (!document.HasComposition() && !machine_.IsActive() && !CanStartWordAfter(document.TextBeforeCaret())) {
        // Inside a URL, address, path or identifier: type it as is, and restore
        // any word a period or colon just changed (Example. -> example.c,
        // Http: -> http:/) in a single atomic replacement so hosts like Chrome
        // (whose TSF SetText selects the replaced span) never overwrite the
        // restored word with the newly typed character.
        if (!markFixShown.empty() &&
            document.RestoreBeforeCaret(markFixShown, markFixTyped + std::wstring(1, character))) {
            return EnglishOutcome::Taken;
        }
        return Done(document.Insert(std::wstring(1, character)));
    }
    // The word Space left ends: what the user chose there is learned.
    const bool chose = machine_.UserChose();
    const std::wstring shownWord = ShownWord();
    if (machine_.IsActive() && machine_.State() != CompositionState::Composing) LearnChoice();
    if (machine_.OnPrintable().kind == ActionKind::CommitAndStartNext) {
        LearnKept(raw_, shownWord, chose);
        LeaveWord(raw_, shown_);
        if (!EndComposition(document)) return EnglishOutcome::Failed;
        document.HideCandidates();
        raw_.clear();
    }
    // The text before the word, read from the caret before the composition
    // starts: right after one ends, some applications show the new
    // composition's range nothing before it.
    const std::wstring atCaret = raw_.empty() ? document.TextBeforeCaret() : std::wstring{};
    if (!document.StartComposition()) return EnglishOutcome::Failed;
    if (raw_.empty()) {
        std::wstring preceding;
        std::wstring following;
        const bool read = document.ReadAroundComposition(preceding, following);
        // Nothing read before the word: what was typed here says what is
        // before it, when anything was.
        const std::wstring before = !preceding.empty() ? preceding : !atCaret.empty() ? atCaret : document.RecentlyTyped();
        // Text that could not be read is no sentence start: a capital put in
        // mid-sentence is worse than one left out. Keep the typed letter as
        // typed while composing; sentence-start capitalization applies only on
        // word boundary (Space or punctuation) via the candidate list.
        sentenceStart_ = (read || !before.empty()) && IsSentenceStart(before);
        capitalization_ = CapitalizationOrigin::UserTyped;
    }
    raw_.push_back(character);
    if (!Show(document, raw_)) return EnglishOutcome::Failed;
    Refresh(document);
    return EnglishOutcome::Taken;
}

EnglishOutcome EnglishTyping::Handle(EnglishDocument& rawDocument, const EnglishInput& input) {
    FullWidthEnglishDocument fullWidthDoc(rawDocument);
    EnglishDocument& document = options_.allFullWidth ? static_cast<EnglishDocument&>(fullWidthDoc) : rawDocument;
    const std::wstring markFixShown = std::exchange(markFixShown_, {});
    const std::wstring markFixTyped = std::exchange(markFixTyped_, {});
    switch (input.kind) {
    case Kind::SpecialEnd: return SpecialEnd(document, input.character);
    case Kind::SmartPunctuation: return SmartPunctuation(document, input.character);
    case Kind::FullWidthChar:
        if (!FinishWord(document)) return EnglishOutcome::Failed;
        return Done(document.Insert(std::wstring(1, input.character)));
    case Kind::BracketPair: {
        // The word being typed ends as it is shown.
        if (!FinishWord(document)) return EnglishOutcome::Failed;
        constexpr std::wstring_view kOpen = L"([{";
        constexpr std::wstring_view kClose = L")]}";
        const auto at = kOpen.find(input.character);
        if (at == std::wstring_view::npos) return EnglishOutcome::NotTaken;
        return Done(document.InsertPair(std::wstring(1, input.character), std::wstring(1, kClose[at])));
    }
    default: break;
    }
    // A spelling or a sum: typing on keeps it as typed; Backspace takes its
    // last character and keeps the rest.
    if (symbol_ && machine_.State() == CompositionState::Composing) {
        if (input.kind == Kind::Backspace) {
            if (!raw_.empty()) raw_.pop_back();
            if (!Show(document, raw_)) return EnglishOutcome::Failed;
            document.HideCandidates();
            machine_.Reset();
            raw_.clear();
            return Done(EndComposition(document));
        }
        if (input.kind == Kind::Printable && !FinishWord(document)) return EnglishOutcome::Failed;
    }

    const auto& candidates = machine_.Candidates();
    const auto selectedText = [&](std::size_t index) {
        return index < candidates.size() ? candidates[index].text : std::wstring{};
    };
    const auto learnUndo = [&](const std::wstring& undone) {
        if (!Learns() || undone.empty()) return;
        words_->RecordExposure(raw_, undone);
        words_->RecordUndo(raw_, undone);
    };

    switch (input.kind) {
    case Kind::Printable: return Printable(document, input.character, markFixShown, markFixTyped);

    case Kind::Convert: {
        const auto rawBefore = raw_;
        const auto selectedBefore = machine_.SelectedIndex();
        const bool explicitSelection = machine_.IsCandidateNavigationActive();
        const bool chose = machine_.UserChose();
        const std::wstring shownWord = ShownWord();
        if (explicitSelection && selectedBefore < candidates.size()) {
            LearnDecision(selectedBefore);
            LearnSocialSelection(candidates[selectedBefore]);
        }
        const auto action = machine_.OnSpace();
        if (action.kind == ActionKind::CommitAndStartNext) {
            LearnKept(rawBefore, shownWord, chose);
            LeaveWord(rawBefore, action.text);
            if (!Show(document, action.text) || !EndComposition(document)) return EnglishOutcome::Failed;
            document.HideCandidates();
            raw_.clear();
            return EnglishOutcome::Taken;
        }
        if (action.kind != ActionKind::ReplaceComposition) return EnglishOutcome::NotTaken;
        const auto selectedAfter = machine_.SelectedIndex();
        if (explicitSelection && selectedAfter < candidates.size()) LearnSocialSelection(candidates[selectedAfter]);
        if (!Show(document, action.text)) return EnglishOutcome::Failed;
        MatchWordBefore(document, ShownCandidate());
        if (action.showCandidates) {
            ShowCandidates(document);
        } else {
            document.HideCandidates();
        }
        return EnglishOutcome::Taken;
    }

    case Kind::NextCandidate:
    case Kind::PreviousCandidate:
    case Kind::CandidateSelection: {
        // Number-key quick selection: immediately select, learn, and commit.
        if (input.kind == Kind::CandidateSelection && input.commitCandidate &&
            input.candidateIndex < candidates.size()) {
            const auto rawBefore = raw_;
            LearnDecision(input.candidateIndex);
            LearnSocialSelection(candidates[input.candidateIndex]);
            MatchWordBefore(document, &candidates[input.candidateIndex]);
            (void)machine_.OnCandidateSelected(input.candidateIndex);
            const auto action = machine_.OnEnter();
            if (action.kind == ActionKind::EndComposition || action.kind == ActionKind::CommitBeforeNewline) {
                LearnKept(rawBefore, action.text, true);
                LeaveWord({}, {});
                if (!Show(document, action.text) || !EndComposition(document)) return EnglishOutcome::Failed;
                document.HideCandidates();
                raw_.clear();
                return EnglishOutcome::Taken;
            }
            return EnglishOutcome::NotTaken;
        }
        // Clicking an already-highlighted candidate commits it immediately (matching
        // mouse-only expectations while preserving single-click preview and Esc undo).
        if (input.kind == Kind::CandidateSelection && machine_.IsCandidateNavigationActive() &&
            machine_.SelectedIndex() == input.candidateIndex && input.candidateIndex < candidates.size()) {
            const auto rawBefore = raw_;
            const std::wstring shownWord = ShownWord();
            LearnDecision(input.candidateIndex);
            LearnSocialSelection(candidates[input.candidateIndex]);
            const auto action = machine_.OnSpace();
            if (action.kind == ActionKind::CommitAndStartNext) {
                LearnKept(rawBefore, shownWord, true);
                LeaveWord(rawBefore, action.text);
                if (!Show(document, action.text) || !EndComposition(document)) return EnglishOutcome::Failed;
                document.HideCandidates();
                raw_.clear();
                return EnglishOutcome::Taken;
            }
        }
        InputAction action;
        if (input.kind == Kind::CandidateSelection) {
            if (input.candidateIndex < candidates.size()) LearnSocialSelection(candidates[input.candidateIndex]);
            action = machine_.OnCandidateSelected(input.candidateIndex);
        } else if (input.kind == Kind::PreviousCandidate) {
            action = machine_.OnPreviousCandidate();
        } else {
            action = machine_.OnNextCandidate();
        }
        if (action.kind != ActionKind::ReplaceComposition) return EnglishOutcome::NotTaken;
        if (!Show(document, action.text)) return EnglishOutcome::Failed;
        MatchWordBefore(document, ShownCandidate());
        ShowCandidates(document);
        return EnglishOutcome::Taken;
    }

    case Kind::Backspace: {
        const auto selectedBefore = machine_.SelectedIndex();
        const auto candidateBefore = selectedText(selectedBefore);
        const bool socialBefore =
            selectedBefore < candidates.size() && candidates[selectedBefore].socialRange != SocialRangeUnspecified;
        const auto action = machine_.OnBackspace();
        if (action.kind == ActionKind::RestoreOriginal) {
            if (Learns() && !candidateBefore.empty()) words_->RecordUndo(candidateBefore);
            learnUndo(candidateBefore);
            if (Learns() && socialBefore && social_) social_->RecordUndo(SocialTrigger(), candidateBefore);
            raw_ = action.text;
            if (!Show(document, raw_)) return EnglishOutcome::Failed;
            MatchWordBefore(document, nullptr);
            ShowCandidates(document);
            return EnglishOutcome::Taken;
        }
        if (!raw_.empty()) raw_.pop_back();
        if (raw_.empty()) {
            document.ClearCompositionUnderline();
            if (!Show(document, raw_)) return EnglishOutcome::Failed;
            machine_.Reset();
            document.HideCandidates();
            return Done(EndComposition(document));
        }
        if (!Show(document, raw_)) return EnglishOutcome::Failed;
        Refresh(document);
        return EnglishOutcome::Taken;
    }

    case Kind::Punctuation: {
        const auto rawBefore = raw_;
        const bool chose = machine_.UserChose();
        LearnChoice();
        const auto action = machine_.OnPunctuation(input.character, input.punctuationRole);
        if (action.kind != ActionKind::ReplaceComposition) return EnglishOutcome::NotTaken;
        LearnKept(rawBefore, action.text.substr(0, action.text.size() - 1), chose);
        LeaveWord({}, {});
        if (!Show(document, action.text) || !EndComposition(document)) return EnglishOutcome::Failed;
        document.HideCandidates();
        raw_.clear();
        // A word a period or colon put right, until the next key.
        if ((input.character == L'.' || input.character == L':') && action.text != rawBefore + input.character) {
            markFixShown_ = action.text;
            markFixTyped_ = rawBefore + input.character;
        }
        return EnglishOutcome::Taken;
    }

    case Kind::Cancel: {
        const auto candidateBefore = selectedText(machine_.SelectedIndex());
        const auto action = machine_.OnCancel();
        if (action.kind != ActionKind::ReplaceComposition && action.kind != ActionKind::RestoreOriginal) {
            return EnglishOutcome::NotTaken;
        }
        if (!Show(document, action.text)) return EnglishOutcome::Failed;
        MatchWordBefore(document, nullptr);
        if (action.kind == ActionKind::RestoreOriginal) {
            learnUndo(candidateBefore);
            raw_ = action.text;
            ShowCandidates(document);
            return EnglishOutcome::Taken;
        }
        if (!EndComposition(document)) return EnglishOutcome::Failed;
        document.HideCandidates();
        raw_.clear();
        return EnglishOutcome::Taken;
    }

    case Kind::Commit: {
        if (!machine_.IsActive()) return EnglishOutcome::NotTaken;
        const auto rawBefore = raw_;
        const bool chose = machine_.UserChose();
        LearnChoice();
        const auto action = machine_.OnEnter();
        if (action.kind != ActionKind::CommitBeforeNewline && action.kind != ActionKind::EndComposition) {
            return EnglishOutcome::NotTaken;
        }
        LearnKept(rawBefore, action.text, chose);
        LeaveWord({}, {});
        if (!Show(document, action.text) || !EndComposition(document)) return EnglishOutcome::Failed;
        document.HideCandidates();
        raw_.clear();
        return EnglishOutcome::Taken;
    }

    case Kind::EndWord:
        LeaveWord({}, {});
        if (!EndComposition(document)) return EnglishOutcome::Failed;
        document.HideCandidates();
        machine_.Reset();
        raw_.clear();
        return EnglishOutcome::Taken;

    default: return EnglishOutcome::NotTaken;
    }
}

}  // namespace tekito
