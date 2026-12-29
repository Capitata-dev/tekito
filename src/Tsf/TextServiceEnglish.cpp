#include "Tsf/TextService.h"
#include "Tsf/JapaneseKeyPress.h"
#include "Tsf/TextServiceShared.h"

// English input: keys turned into EnglishTyping's inputs, the document it
// types into (EnglishEdit), and the edit session every key is carried out in.

namespace tekito::tsf {

namespace {

KeyInput KeyInputFor(const EnglishInput& english) {
    using Kind = EnglishInput::Kind;
    using Type = KeyInput::Type;
    KeyInput input{};
    switch (english.kind) {
    case Kind::Printable: input.type = Type::Printable; break;
    case Kind::Convert: input.type = Type::Space; break;
    case Kind::NextCandidate: input.type = Type::NextCandidate; break;
    case Kind::PreviousCandidate: input.type = Type::PreviousCandidate; break;
    case Kind::CandidateSelection: input.type = Type::CandidateSelection; break;
    case Kind::Backspace: input.type = Type::Backspace; break;
    case Kind::Punctuation: input.type = Type::Punctuation; break;
    case Kind::Cancel: input.type = Type::Cancel; break;
    case Kind::Commit: input.type = Type::Enter; break;
    case Kind::EndWord: input.type = Type::EndComposition; break;
    case Kind::SpecialEnd: input.type = Type::SpecialEnd; break;
    case Kind::SmartPunctuation: input.type = Type::SmartPunctuation; break;
    case Kind::BracketPair: input.type = Type::BracketPair; break;
    case Kind::FullWidthChar: input.type = Type::FullWidthChar; break;
    }
    input.character = english.character;
    input.punctuationRole = english.punctuationRole;
    input.candidateIndex = english.candidateIndex;
    input.commitCandidate = english.commitCandidate;
    return input;
}

std::optional<EnglishInput> EnglishInputFor(const KeyInput& input) {
    using Kind = EnglishInput::Kind;
    using Type = KeyInput::Type;
    EnglishInput english;
    switch (input.type) {
    case Type::Printable: english.kind = Kind::Printable; break;
    case Type::Space: english.kind = Kind::Convert; break;
    case Type::NextCandidate: english.kind = Kind::NextCandidate; break;
    case Type::PreviousCandidate: english.kind = Kind::PreviousCandidate; break;
    case Type::CandidateSelection: english.kind = Kind::CandidateSelection; break;
    case Type::Backspace: english.kind = Kind::Backspace; break;
    case Type::Punctuation: english.kind = Kind::Punctuation; break;
    case Type::Cancel: english.kind = Kind::Cancel; break;
    case Type::Enter: english.kind = Kind::Commit; break;
    case Type::EndComposition: english.kind = Kind::EndWord; break;
    case Type::SpecialEnd: english.kind = Kind::SpecialEnd; break;
    case Type::SmartPunctuation: english.kind = Kind::SmartPunctuation; break;
    case Type::BracketPair: english.kind = Kind::BracketPair; break;
    case Type::FullWidthChar: english.kind = Kind::FullWidthChar; break;
    default: return std::nullopt;
    }
    english.character = input.character;
    english.punctuationRole = input.punctuationRole;
    english.candidateIndex = input.candidateIndex;
    english.commitCandidate = input.commitCandidate;
    return english;
}

}  // namespace

// The document English types into, within one edit session. The first edit
// that fails is kept, for the session to return.
class TextService::EnglishEdit final : public EnglishDocument {
public:
    EnglishEdit(TextService& service, ITfContext* context, TfEditCookie editCookie)
        : service_(service), context_(context), cookie_(editCookie) {}

    [[nodiscard]] HRESULT Failure() const noexcept { return FAILED(failure_) ? failure_ : E_FAIL; }

    std::wstring TextBeforeCaret() override { return ReadSelectionContext(context_, cookie_); }
    std::wstring RecentlyTyped() override { return service_.typedTail_; }
    bool ReadAroundComposition(std::wstring& before, std::wstring& after) override {
        return ReadCompositionContext(service_.composition_, cookie_, before, after);
    }
    bool HasComposition() override { return service_.composition_ != nullptr; }
    bool StartComposition() override { return Worked(service_.EnsureComposition(context_, cookie_)); }
    bool StartCompositionBefore(std::size_t count) override {
        return Worked(service_.StartCompositionBefore(context_, cookie_, count));
    }
    bool ReplaceComposition(const std::wstring& text) override {
        return Worked(service_.ReplaceComposition(context_, cookie_, text));
    }
    bool EndComposition() override { return Worked(service_.EndComposition(cookie_)); }
    void ClearCompositionUnderline() override { service_.ClearCompositionUnderline(cookie_); }
    bool Insert(const std::wstring& text) override {
        return Worked(service_.InsertAtSelection(context_, cookie_, text));
    }
    bool InsertPair(const std::wstring& open, const std::wstring& close) override {
        return Worked(service_.InsertPairAtSelection(context_, cookie_, open, close));
    }
    bool ReplaceBeforeCaret(std::size_t count, const std::wstring& text) override {
        return Worked(ReplaceTrailingWhitespaceAtSelection(context_, cookie_, count, text));
    }
    bool RestoreBeforeCaret(const std::wstring& shown, const std::wstring& typed) override {
        return service_.ReplaceBeforeCaret(context_, cookie_, shown, typed);
    }
    bool ReplaceBeforeComposition(const std::wstring& shown, const std::wstring& text) override {
        return service_.ReplaceBeforeComposition(cookie_, shown, text);
    }
    bool ShowCandidates() override { return service_.ShowCandidates(context_, cookie_); }
    void HideCandidates() override { service_.candidateWindow_.Hide(); }

private:
    bool Worked(HRESULT hr) {
        if (FAILED(hr) && SUCCEEDED(failure_)) failure_ = hr;
        return SUCCEEDED(hr);
    }

    TextService& service_;
    ITfContext* context_;
    TfEditCookie cookie_;
    HRESULT failure_{S_OK};
};

bool TextService::TranslateEnglishKey(WPARAM wParam, KeyInput& input) {
    if (!EnsureEngine()) return false;  // language data still loading

    wchar_t typed = 0;
    BYTE keyboardState[256]{};
    if (GetKeyboardState(keyboardState)) {
        wchar_t buffer[8]{};
        const UINT scanCode = MapVirtualKeyW(static_cast<UINT>(wParam), MAPVK_VK_TO_VSC);
        // Flag 4: the keyboard state (dead keys) is left as it is.
        const int count = ToUnicodeEx(static_cast<UINT>(wParam), scanCode, keyboardState, buffer,
                                      static_cast<int>(std::size(buffer)), 4, GetKeyboardLayout(0));
        if (count == 1) typed = buffer[0];
    }
    // Symbols' spellings and sums do not end an English word typed inside
    // Japanese, which ends on its own keys.
    const auto english =
        english_.TranslateKey(KeyChordFor(wParam), typed, keymap_, !TypesJapanese(mode_), verticalWriting_);
    if (!english) return false;
    input = KeyInputFor(*english);
    return true;
}

bool TextService::ResolveSpecialKey(ITfContext* context, KeyInput& input) {
    if (input.type != KeyInput::Type::SpecialEnd) return true;
    std::wstring preceding;
    if (context) {
        auto* session = new (std::nothrow) ReadEditSession([&](TfEditCookie editCookie) {
            preceding = ReadSelectionContext(context, editCookie);
        });
        if (session) {
            HRESULT result = E_FAIL;
            [[maybe_unused]] const HRESULT hr =
                context->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READ, &result);
            session->Release();
        }
    }
    const auto resolved = english_.ResolveSpecial(*EnglishInputFor(input), preceding);
    if (!resolved) return false;
    input = KeyInputFor(*resolved);
    return true;
}

HRESULT TextService::StartCompositionBefore(ITfContext* context, TfEditCookie editCookie, std::size_t count) {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    HRESULT hr = context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
    if (FAILED(hr) || fetched != 1 || !selection.range) return FAILED(hr) ? hr : E_FAIL;
    ComPtr<ITfRange> range;
    range.Attach(selection.range);
    hr = range->Collapse(editCookie, TF_ANCHOR_START);
    if (FAILED(hr)) return hr;
    LONG moved = 0;
    hr = range->ShiftStart(editCookie, -static_cast<LONG>(count), &moved, nullptr);
    if (FAILED(hr)) return hr;
    if (moved != -static_cast<LONG>(count)) return E_FAIL;

    ComPtr<ITfContextComposition> compositionContext;
    hr = context->QueryInterface(IID_PPV_ARGS(compositionContext.Put()));
    if (FAILED(hr)) return hr;
    hr = compositionContext->StartComposition(editCookie, range.Get(), this, &composition_);
    if (FAILED(hr) || !composition_) {
        TraceHr(L"StartCompositionBefore StartComposition failed", hr);
        return FAILED(hr) ? hr : E_FAIL;
    }
    compositionContext_ = context;
    compositionContext_->AddRef();
    AdviseContextSinks(context);
    return S_OK;
}

HRESULT TextService::HandleKeyInEditSessionCore(ITfContext* context, TfEditCookie editCookie,
                                                const KeyInput& input) {
    Trace(L"HandleKeyInEditSession");
    if (!context) return E_INVALIDARG;
    // Nothing is learned from what is typed in a private window, nor
    // anywhere in secret mode (which also keeps nothing, as a private
    // window does whatever the settings say).
    const bool secret = runtimeMode_ && runtimeMode_->Secret();
    const bool privateWindow = ContextIsPrivate(context, editCookie);
    privateField_ = privateWindow || secret;
    if (privateField_) typedTail_.clear();
    RefreshVerticalWriting(context, editCookie);
    // The mode icon shows a private window where nothing is learned.
    const bool shown = privateWindow && userSettings_.noLearningInPrivate && userSettings_.learningEnabled;
    if (shown != privateWindowShown_) {
        privateWindowShown_ = shown;
        if (modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
    }
    const bool privateField = (userSettings_.noLearningInPrivate && privateField_) || secret;
    Composer().SetLearning(userSettings_.learningEnabled && !privateField ? &japaneseLearning_ : nullptr);
    // Secret mode uses nothing learned before either: no word typed earlier
    // shows among the English candidates while others can see the screen.
    userLearningProvider_.SetEnabled(userSettings_.learningEnabled && !secret);
    socialLearningProvider_.SetProfile(userSettings_.english.socialExpressionRange, secret ? 0 : userSettings_.socialPersonalization);
    if (input.type == KeyInput::Type::ShowModeIndicator) {
        ShowModeBadge(CaretAnchor(context, editCookie));
        return S_OK;
    }
    if (input.type == KeyInput::Type::Reposition) {
        if (!composition_ || !candidateWindow_.IsShown()) return S_OK;
        // Japanese conversion candidates and predictions follow the text too.
        if (Composer().IsComposing()) {
            ShowJapaneseCandidates(context, editCookie);
            return S_OK;
        }
        bool resolved = false;
        const RECT anchor = GetCandidateAnchor(context, editCookie, &resolved);
        if (resolved && (!hasCandidateAnchor_ || !EqualRect(&anchor, &candidateAnchor_))) {
            candidateAnchor_ = anchor;
            hasCandidateAnchor_ = true;
            candidateWindow_.SetVertical(verticalWriting_);
            const bool showNumbers = userSettings_.candidateNumberKeys && english_.Machine().IsCandidateNavigationActive();
            candidateWindow_.Show(anchor, EnglishRows(), english_.Machine().SelectedIndex(), english_.Machine().PageStart(),
                                  english_.Machine().VisibleCount(), SelectedEnglishMeaning(), {}, 0, english_.Machine().PageIndex(),
                                  english_.Machine().PageCount(), showNumbers);
        }
        return S_OK;
    }
    if (input.type == KeyInput::Type::EnglishSegmentEnd ||
        input.type == KeyInput::Type::EnglishSegmentCommit) {
        return HandleEnglishSegmentEnd(context, editCookie, input);
    }
    if (input.englishSegment && !englishSegment_ && TypesJapanese(mode_)) {
        if (userdata::SpacesEnglish(userSettings_, mode_ == InputMode::Mixed)) {
            const std::wstring before = CommitContext(context, editCookie);
            if (japanese::JapaneseComposer::NeedsSpaceBeforeEnglish(before)) {
                if (SUCCEEDED(InsertAtSelection(context, editCookie, L" "))) NoteTyped(L" ");
            }
        }
        englishSegment_ = true;
        auto englishOptions = userdata::EnglishTypingOptionsFor(userSettings_);
        englishOptions.allFullWidth = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).allFullWidth;
        english_.SetOptions(englishOptions);
        english_.Machine().SetInputMode(InputMode::Convert);
    }
    if (input.type == KeyInput::Type::JapaneseRefine) {
        if (context != compositionContext_ || !composition_ || !Composer().RefineLive()) return S_OK;
        return ShowJapanesePreedit(context, editCookie);
    }
    if (input.type == KeyInput::Type::JapaneseRedisplay) {
        if (context != compositionContext_ || !composition_ || !Composer().IsComposing()) return S_OK;
        return ShowJapanesePreedit(context, editCookie);
    }
    if (input.type == KeyInput::Type::JapaneseAiAnswer) {
        if (context != compositionContext_ || !composition_ || !Composer().TakeAiAnswer()) return S_OK;
        return ShowJapanesePreedit(context, editCookie);
    }
    // Japanese typing, and committing it after the mode or focus changed.
    if ((TypesJapanese(mode_) && !englishSegment_) ||
        input.type == KeyInput::Type::JapaneseCommit || Composer().IsComposing()) {
        if (input.type != KeyInput::Type::JapaneseCommit &&
            (IsReadOnly(context) || ContextHasJapanesePassThroughInputScope(context, editCookie) ||
             FocusIsClassicPasswordEdit() || ProcessPassesThrough())) {
            const HRESULT hr = CommitJapanese(context, editCookie);
            return SUCCEEDED(hr) ? S_FALSE : hr;
        }
        if (!Composer().IsComposing()) {
            Composer().SetFieldForm(FieldKanaForm(context, editCookie));
            // The AI model reads the text before the caret as what the
            // sentence follows (it does not change while typing): kept in
            // memory only, and not read in a private window.
            if (Composer().UsesContext() && !privateField_) {
                const std::wstring before = ReadSelectionContext(context, editCookie);
                if (!before.empty()) Composer().SetTextBefore(before);
            }
        }
        return HandleJapaneseKey(context, editCookie, input);
    }
    if (english_.Machine().Mode() == InputMode::Direct) {
        candidateWindow_.Hide();
        english_.Reset();
        const HRESULT hr = EndComposition(editCookie);
        return SUCCEEDED(hr) ? S_FALSE : hr;
    }
    if (IsReadOnly(context) || ContextHasPassThroughInputScope(context, editCookie) ||
        FocusIsClassicPasswordEdit() || ProcessPassesThrough()) {
        candidateWindow_.Hide();
        english_.Reset();
        HRESULT hr = EndComposition(editCookie);
        return SUCCEEDED(hr) ? S_FALSE : hr;
    }
    const auto english = EnglishInputFor(input);
    if (!english) return E_UNEXPECTED;
    // Social learning keeps nothing either where nothing is learned (secret
    // mode, a private window, learning off).
    const bool learns = userSettings_.learningEnabled && !privateField;
    english_.SetLearning(learns ? &userLearning_ : nullptr,
                         learns && userSettings_.socialPersonalization > 0 ? &socialLearning_ : nullptr);
    ScopedTraceDuration duration(L"Perf EnglishKey");
    EnglishEdit edit(*this, context, editCookie);
    switch (english_.Handle(edit, *english)) {
    case EnglishOutcome::Taken: return S_OK;
    case EnglishOutcome::NotTaken: return S_FALSE;
    case EnglishOutcome::Failed: return edit.Failure();
    }
    return E_UNEXPECTED;
}

std::wstring TextService::CommitContext(ITfContext* context, TfEditCookie editCookie) const {
    if (!composition_) {
        bool read = false;
        std::wstring before = ReadSelectionContext(context, editCookie, &read);
        return read ? before : typedTail_;
    }
    std::wstring preceding;
    std::wstring following;
    if (ReadCompositionContext(composition_, editCookie, preceding, following)) return preceding;
    return typedTail_;
}

bool TextService::ReplaceBeforeCaret(ITfContext* context, TfEditCookie editCookie, const std::wstring& shown,
                                     const std::wstring& typed) {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) || fetched != 1 ||
        !selection.range) {
        return false;
    }
    ComPtr<ITfRange> range;
    range.Attach(selection.range);
    LONG moved = 0;
    const LONG length = static_cast<LONG>(shown.size());
    if (FAILED(range->Collapse(editCookie, TF_ANCHOR_START)) ||
        FAILED(range->ShiftStart(editCookie, -length, &moved, nullptr)) || moved != -length ||
        ReadRangeText(range.Get(), editCookie) != shown) {
        return false;
    }
    if (FAILED(range->SetText(editCookie, 0, typed.c_str(), static_cast<LONG>(typed.size())))) {
        return false;
    }
    // Collapse and explicitly update the selection to the end of `typed`:
    // Chromium's TSFTextStore::SetText leaves the replaced span selected, so
    // failing to collapse would cause subsequent typing to overwrite it.
    if (SUCCEEDED(range->Collapse(editCookie, TF_ANCHOR_END))) {
        TF_SELECTION nextSelection{};
        nextSelection.range = range.Get();
        nextSelection.style.ase = TF_AE_END;
        nextSelection.style.fInterimChar = FALSE;
        (void)context->SetSelection(editCookie, 1, &nextSelection);
    }
    if (!privateField_) {
        if (typedTail_.ends_with(shown)) {
            typedTail_.erase(typedTail_.size() - shown.size());
        }
        NoteTyped(typed);
    }
    return true;
}

bool TextService::ReplaceBeforeComposition(TfEditCookie editCookie, const std::wstring& shown,
                                           const std::wstring& text) {
    if (!composition_ || shown.empty()) return false;
    ComPtr<ITfRange> range;
    ComPtr<ITfRange> before;
    if (FAILED(composition_->GetRange(range.Put())) || FAILED(range->Clone(before.Put()))) return false;
    LONG moved = 0;
    const LONG length = static_cast<LONG>(shown.size());
    if (FAILED(before->Collapse(editCookie, TF_ANCHOR_START)) ||
        FAILED(before->ShiftStart(editCookie, -length, &moved, nullptr)) || moved != -length ||
        ReadRangeText(before.Get(), editCookie) != shown) {
        return false;
    }
    if (FAILED(before->SetText(editCookie, 0, text.c_str(), static_cast<LONG>(text.size())))) return false;
    // Restore selection to the end of the active composition so Chromium's
    // TSFTextStore::SetText does not leave `before` selected.
    ComPtr<ITfContext> context;
    if (SUCCEEDED(composition_->GetRange(range.Put())) && SUCCEEDED(range->GetContext(context.Put())) &&
        SUCCEEDED(range->Collapse(editCookie, TF_ANCHOR_END))) {
        TF_SELECTION selection{};
        selection.range = range.Get();
        selection.style.ase = TF_AE_END;
        selection.style.fInterimChar = FALSE;
        (void)context->SetSelection(editCookie, 1, &selection);
    }
    return true;
}

void TextService::TakeBackSpaceBefore(ITfContext* context, TfEditCookie editCookie) {
    ComPtr<ITfRange> space;
    if (composition_) {
        ComPtr<ITfRange> range;
        if (FAILED(composition_->GetRange(range.Put())) || FAILED(range->Clone(space.Put()))) return;
    } else {
        TF_SELECTION selection{};
        ULONG fetched = 0;
        if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
            fetched != 1 || !selection.range) {
            return;
        }
        space.Attach(selection.range);
    }
    LONG moved = 0;
    if (FAILED(space->Collapse(editCookie, TF_ANCHOR_START)) ||
        FAILED(space->ShiftStart(editCookie, -1, &moved, nullptr)) || moved != -1) {
        return;
    }
    const std::wstring before = ReadRangeText(space.Get(), editCookie);
    if (before != L" " && !(userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).allFullWidth && before == L"　")) {
        return;
    }
    if (SUCCEEDED(space->SetText(editCookie, 0, L"", 0)) && !composition_ &&
        SUCCEEDED(space->Collapse(editCookie, TF_ANCHOR_END))) {
        TF_SELECTION nextSelection{};
        nextSelection.range = space.Get();
        nextSelection.style.ase = TF_AE_END;
        nextSelection.style.fInterimChar = FALSE;
        (void)context->SetSelection(editCookie, 1, &nextSelection);
    }
}

}  // namespace tekito::tsf
