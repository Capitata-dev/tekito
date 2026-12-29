// Typing Japanese, in Japanese mode and in Mix (their composers share this
// handling): keys, the composition shown, candidates and meanings, commit,
// reconversion. Switching modes is in TextServiceModes.cpp, English typing
// in TextServiceEnglish.cpp.

#include "Tsf/TextService.h"
#include "Tsf/TextServiceShared.h"

#include "Foundation/TextWidth.h"
#include "Japanese/Composition/JapaneseData.h"
#include "Japanese/Dictionary/JapaneseUserDictionary.h"
#include "Japanese/Dictionary/Meanings.h"
#include "Japanese/Dictionary/PostalCodes.h"
#include "Modes/Auto/EnglishKeys.h"
#include "Tsf/JapaneseKeyPress.h"
#include "Tsf/Compartments.h"
#include "Tsf/DisplayAttributes.h"
#include "Tsf/Diagnostics.h"
#include "Tsf/TekitoGuids.h"
#include "UserData/UiLanguage.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>

namespace tekito::tsf {
namespace {

bool KeyDown(int key) { return (GetKeyState(key) & 0x8000) != 0; }

bool IsModifierKey(WPARAM key) {
    switch (key) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
        return true;
    default:
        return false;
    }
}

bool HasCommandModifier() {
    return KeyDown(VK_CONTROL) || KeyDown(VK_MENU) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN);
}

}  // namespace

// The character a key types with the current layout and modifiers, or 0.
wchar_t TypedCharacter(WPARAM wParam) {
    BYTE keyboardState[256]{};
    if (!GetKeyboardState(keyboardState)) return 0;
    wchar_t buffer[8]{};
    const UINT scanCode = MapVirtualKeyW(static_cast<UINT>(wParam), MAPVK_VK_TO_VSC);
    const int count = ToUnicodeEx(static_cast<UINT>(wParam), scanCode, keyboardState, buffer,
                                  static_cast<int>(std::size(buffer)), 4, GetKeyboardLayout(0));
    return count == 1 ? buffer[0] : 0;
}

bool TextService::TranslateEnglishSegmentKey(WPARAM wParam, KeyInput& input) {
    // Mix takes capitals into its chunks itself (I, GitHub).
    if (mode_ == InputMode::Mixed && !englishSegment_) return false;
    if (HasCommandModifier()) {
        if (!englishSegment_ || !TranslateEnglishKey(wParam, input)) return false;
        input.englishSegment = true;
        return true;
    }
    if (!englishSegment_) {
        // Shift+letter with nothing typed starts an English word.
        if (Composer().IsComposing() || !KeyDown(VK_SHIFT)) return false;
        const wchar_t ch = TypedCharacter(wParam);
        if (!(ch >= L'A' && ch <= L'Z')) return false;
        if (!TranslateEnglishKey(wParam, input)) return false;
        input.englishSegment = true;
        return true;
    }
    if (wParam == VK_RETURN) {
        // Enter settles the word and goes back to Japanese; no new line.
        input.type = KeyInput::Type::EnglishSegmentCommit;
        input.englishSegment = true;
        return true;
    }
    // After the word and its space, a letter without Shift is Japanese again.
    const bool afterWord = !english_.Machine().IsActive() || english_.Machine().State() == CompositionState::Boundary ||
                           (english_.Machine().State() == CompositionState::Cycling && !english_.Machine().IsCandidateNavigationActive());
    const wchar_t ch = TypedCharacter(wParam);
    if (afterWord && !KeyDown(VK_SHIFT) && ch > 0x20 && ch < 0x7F) {
        input.type = KeyInput::Type::EnglishSegmentEnd;
        input.character = ch;
        input.englishSegment = true;
        return true;
    }
    if (!TranslateEnglishKey(wParam, input)) return false;
    input.englishSegment = true;
    return true;
}

void TextService::EndEnglishSegment() {
    englishSegment_ = false;
    english_.SetOptions(userdata::EnglishTypingOptionsFor(userSettings_));
    if (TypesJapanese(mode_)) english_.Machine().SetInputMode(InputMode::Direct);
}

HRESULT TextService::HandleEnglishSegmentEnd(ITfContext* context, TfEditCookie editCookie,
                                             const KeyInput& input) {
    candidateWindow_.Hide();
    if (composition_) {
        // The word stays as shown, with any space the user typed after it.
        const HRESULT hr = EndComposition(editCookie);
        if (FAILED(hr)) return hr;
    }
    english_.Reset();
    EndEnglishSegment();
    if (input.type != KeyInput::Type::EnglishSegmentEnd) return S_OK;
    // The letter starts Japanese typing.
    KeyInput typed{};
    typed.type = KeyInput::Type::Printable;
    typed.character = input.character;
    return HandleJapaneseKey(context, editCookie, typed);
}

bool TextService::TranslateJapaneseKey(WPARAM wParam, LPARAM lParam, KeyInput& input) {
    // The numeric keypad types its digits and marks as they are, half-width:
    // the application gets the key, after what is being typed is committed.
    // With the candidate list open its digits still choose.
    const bool keypad = (wParam >= VK_NUMPAD0 && wParam <= VK_DIVIDE) && wParam != VK_SEPARATOR;
    const auto& modeOptions = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed);
    const bool numberSelectActive =
        userSettings_.candidateNumberKeys &&
        (Composer().IsCandidateListOpen() || Composer().ChosenPrediction().has_value());
    if (modeOptions.numpadDirect && !modeOptions.allFullWidth && keypad && !HasCommandModifier() && !numberSelectActive) {
        if (!Composer().IsComposing()) return false;
        input.type = KeyInput::Type::EndComposition;
        return true;
    }
    japanese::KeyOptions options = userdata::JapaneseKeyOptions(userSettings_, mode_ == InputMode::Mixed);
    options.pageSize = japanesePage_;
    options.vertical = verticalWriting_;
    options.keymap = &keymap_;
    auto press = JapaneseKeyPressFor(wParam, modeOptions.ignoreCapsLock,
                                     userSettings_.japanese.kanaInput && mode_ == InputMode::Japanese);
    press.repeat = (lParam & (1 << 30)) != 0;
    const auto command = japanese::TranslateKey(Composer(), press, options);
    if (!command) {
        // Any other key ends the chance to take the last commit back.
        if (!IsModifierKey(wParam)) ForEachComposer([](auto& composer) { composer.ForgetCommit(); });
        return false;
    }
    // A key that only ends the text goes on to the application (LetsKeyThrough).
    input.type = command->letKeyThrough ? KeyInput::Type::EndComposition : KeyInput::Type::JapaneseKey;
    input.japaneseKey = *command;
    return true;
}

HRESULT TextService::HandleJapaneseKey(ITfContext* context, TfEditCookie editCookie,
                                       const KeyInput& input) {
    using Action = japanese::KeyCommand::Action;
    // Mix spells English as English Auto does, once its data is loaded.
    if (mode_ == InputMode::Mixed) (void)EnsureEngine();
    japanese::KeyCommand command;
    switch (input.type) {
    case KeyInput::Type::JapaneseKey:
        command = input.japaneseKey;
        break;
    case KeyInput::Type::CandidateSelection:
        command.action = Action::ChooseRow;
        command.index = input.candidateIndex;
        break;
    case KeyInput::Type::Enter:
    case KeyInput::Type::JapaneseCommit:
    case KeyInput::Type::EndComposition:
        command.action = Action::Commit;
        break;
    default:
        return S_FALSE;
    }
    if (command.action == Action::UndoCommit) return UndoJapaneseCommit(context, editCookie);
    if (command.action == Action::Reconvert) return ReconvertJapanese(context, editCookie);
    if (command.action == Action::Commit) {
        const HRESULT hr = CommitJapanese(context, editCookie);
        // An English word left from before a switch ends as typed.
        candidateWindow_.Hide();
        english_.Reset();
        return hr;
    }
    // An opening bracket with its closing one, the caret between. While
    // typing, both go into the text and nothing is committed; after a
    // conversion, typing on commits it as any key does.
    if (command.action == Action::Insert && userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).bracketPairs) {
        if (const auto pair = Composer().BracketPair(command.character)) {
            if (Composer().IsComposing() && !Composer().CommitsBeforeTyping()) {
                (void)Composer().InsertBracketPair(command.character);
                return ShowJapanesePreedit(context, editCookie);
            }
            if (Composer().IsComposing()) {
                const HRESULT hr = CommitJapanese(context, editCookie);
                if (FAILED(hr)) return hr;
            }
            candidateWindow_.Hide();
            const bool wide = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).allFullWidth;
            return InsertPairAtSelection(context, editCookie, wide ? ToFullWidth(pair->first) : pair->first,
                                         wide ? ToFullWidth(pair->second) : pair->second);
        }
    }
    if (command.action == Action::Insert) {
        // After a conversion, typing on commits it and starts anew (live
        // conversion types on).
        if (Composer().CommitsBeforeTyping()) {
            const HRESULT hr = CommitJapanese(context, editCookie);
            if (FAILED(hr)) return hr;
        }
        if (!Composer().IsComposing()) CheckJapaneseContext(context, editCookie);
        const HRESULT hr = EnsureComposition(context, editCookie);
        if (FAILED(hr)) return hr;
    }
    if (TraceEnabled()) {
        wchar_t line[96]{};
        swprintf_s(line, L"Japanese key action=%d delta=%d converted=%d", static_cast<int>(command.action), command.delta,
                   Composer().IsConverted() ? 1 : 0);
        Trace(line);
    }
    const std::wstring readingBefore = Composer().ReportReading();
    if (readingBefore.size() > peakJapaneseReading_.size()) peakJapaneseReading_ = readingBefore;
    const auto outcome = japanese::ApplyKey(Composer(), command);
    if (outcome.hidden) HideJapaneseWord(outcome.hidden->first, outcome.hidden->second);
    if (!outcome.outside.empty()) {
        const bool wide = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).allFullWidth;
        return InsertAtSelection(context, editCookie, wide ? ToFullWidth(outcome.outside) : outcome.outside);
    }
    if (outcome.committed) {
        // A prediction chosen with a click.
        candidateWindow_.Hide();
        // Shift+Enter: the rest stays to convert, in a composition of its own.
        const bool rest = Composer().IsComposing();
        if (!rest) {
            NoteConversion(readingBefore, *outcome.committed);
            if (userSettings_.learningEnabled && !(runtimeMode_ && runtimeMode_->Secret()) && !privateField_) {
                if (const auto learned = reconstructLearner_.OnCommit(readingBefore, *outcome.committed, GetTickCount64())) {
                    LearnJapaneseUserWord(learned->reading, learned->surface);
                }
            }
            peakJapaneseReading_.clear();
        }
        const HRESULT hr = WriteJapaneseCommit(context, editCookie, *outcome.committed);
        if (FAILED(hr) || !rest) return hr;
        const HRESULT started = EnsureComposition(context, editCookie);
        if (FAILED(started)) return started;
    } else if (Composer().IsComposing()) {
        const std::wstring readingNow = Composer().ReportReading();
        if (readingNow.size() > peakJapaneseReading_.size()) peakJapaneseReading_ = readingNow;
    } else if (!peakJapaneseReading_.empty()) {
        if (userSettings_.learningEnabled && !(runtimeMode_ && runtimeMode_->Secret()) && !privateField_) {
            reconstructLearner_.OnCancelComposition(peakJapaneseReading_, GetTickCount64());
        }
        peakJapaneseReading_.clear();
    }
    return ShowJapanesePreedit(context, editCookie);
}

namespace {
// How long typing stops before live conversion converts the text again.
constexpr UINT kRefinePauseMs = 200;
// The text service whose pause timer runs on this thread.
thread_local TextService* refineOwner = nullptr;
}  // namespace

namespace {
// The text service whose redisplay timer runs on this thread.
thread_local TextService* redisplayOwner = nullptr;
}  // namespace

void TextService::ScheduleJapaneseRedisplay() {
    const auto next = Composer().IsComposing() ? Composer().NextDisplayChange() : std::nullopt;
    if (!next) {
        StopJapaneseRedisplay();
        return;
    }
    redisplayOwner = this;
    redisplayTimer_ = SetTimer(nullptr, redisplayTimer_, std::max<UINT>(*next, USER_TIMER_MINIMUM), &TextService::OnJapaneseRedisplayTimer);
}

// The timer stops with the text service: a thread timer outlives it, and its
// callback would reach a text service that is gone.
void TextService::StopJapaneseRedisplay() {
    if (redisplayTimer_) KillTimer(nullptr, redisplayTimer_);
    redisplayTimer_ = 0;
    if (redisplayOwner == this) redisplayOwner = nullptr;
}

void CALLBACK TextService::OnJapaneseRedisplayTimer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    TextService* self = redisplayOwner;
    if (!self || id != self->redisplayTimer_) return;
    self->redisplayTimer_ = 0;
    if (!self->compositionContext_) return;
    KeyInput input{};
    input.type = KeyInput::Type::JapaneseRedisplay;
    auto* session = new (std::nothrow) KeyEditSession(self, self->compositionContext_, input);
    if (!session) return;
    HRESULT sessionResult = E_FAIL;
    (void)self->compositionContext_->RequestEditSession(self->clientId_, session, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
                                                         &sessionResult);
    session->Release();
}

void TextService::ScheduleJapaneseRefine() {
    refineOwner = this;
    // SetTimer with the same id restarts the wait.
    refineTimer_ = SetTimer(nullptr, refineTimer_, kRefinePauseMs, &TextService::OnJapaneseRefineTimer);
}

void TextService::CancelJapaneseRefine() {
    if (refineTimer_) KillTimer(nullptr, refineTimer_);
    refineTimer_ = 0;
    if (refineOwner == this) refineOwner = nullptr;
}

namespace {
// How often the timer looks for the AI's answer.
constexpr UINT kAiLookMs = 30;
thread_local TextService* aiOwner = nullptr;
}  // namespace

void TextService::WatchAiAnswer() {
    if (aiTimer_ && aiOwner == this) return;
    aiOwner = this;
    aiTimer_ = SetTimer(nullptr, aiTimer_, kAiLookMs, &TextService::OnAiAnswerTimer);
}

void TextService::StopWatchingAiAnswer() {
    if (aiTimer_) KillTimer(nullptr, aiTimer_);
    aiTimer_ = 0;
    if (aiOwner == this) aiOwner = nullptr;
}

void CALLBACK TextService::OnAiAnswerTimer(HWND, UINT, UINT_PTR id, DWORD) {
    TextService* self = aiOwner;
    if (!self || id != self->aiTimer_) {
        KillTimer(nullptr, id);
        return;
    }
    if (!self->Composer().AiAnswerCame()) return;
    self->StopWatchingAiAnswer();
    if (!self->compositionContext_) return;
    KeyInput input{};
    input.type = KeyInput::Type::JapaneseAiAnswer;
    auto* session = new (std::nothrow) KeyEditSession(self, self->compositionContext_, input);
    if (!session) return;
    HRESULT sessionResult = E_FAIL;
    (void)self->compositionContext_->RequestEditSession(self->clientId_, session, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
                                                         &sessionResult);
    session->Release();
}

void CALLBACK TextService::OnJapaneseRefineTimer(HWND, UINT, UINT_PTR id, DWORD) {
    TextService* self = refineOwner;
    if (!self || id != self->refineTimer_) {
        KillTimer(nullptr, id);
        return;
    }
    self->CancelJapaneseRefine();
    if (!self->compositionContext_ || !self->Composer().RefinesOnPause()) return;
    KeyInput input{};
    input.type = KeyInput::Type::JapaneseRefine;
    auto* session = new (std::nothrow) KeyEditSession(self, self->compositionContext_, input);
    if (!session) return;
    HRESULT sessionResult = E_FAIL;
    (void)self->compositionContext_->RequestEditSession(self->clientId_, session, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
                                                         &sessionResult);
    session->Release();
}

HRESULT TextService::ShowJapanesePreedit(ITfContext* context, TfEditCookie editCookie) {
    if (!Composer().IsComposing()) {
        candidateWindow_.Hide();
        if (composition_) {
            // The underline off while it still has text to come off: once
            // the text is gone, some browsers keep drawing it.
            ClearCompositionUnderline(editCookie);
            const HRESULT hr = ReplaceComposition(context, editCookie, std::wstring{});
            if (FAILED(hr)) return hr;
        }
        return EndComposition(editCookie);
    }
    HRESULT hr = EnsureComposition(context, editCookie);
    if (FAILED(hr)) return hr;
    hr = ReplaceJapaneseComposition(context, editCookie);
    if (FAILED(hr)) return hr;
    RefreshVerticalWriting(context, editCookie);
    ShowJapaneseCandidates(context, editCookie);
    ScheduleJapaneseRedisplay();
    return S_OK;
}

HRESULT TextService::ReplaceJapaneseComposition(ITfContext* context, TfEditCookie editCookie) {
    if (!composition_) return E_UNEXPECTED;
    ComPtr<ITfRange> range;
    HRESULT hr = composition_->GetRange(range.Put());
    if (FAILED(hr)) return hr;
    const auto segments = Composer().Segments();
    std::wstring text;
    for (const auto& segment : segments) text += segment.text;
    const bool caretHere = CaretInComposition(context, editCookie);
    hr = range->SetText(editCookie, 0, text.c_str(), static_cast<LONG>(text.size()));
    if (FAILED(hr)) return hr;
    compositionText_ = text;
    // Its length only: the log never holds what is typed.
    if (TraceEnabled()) Trace((L"Japanese composition length=" + std::to_wstring(text.size())).c_str());

    LONG offset = 0;
    for (const auto& segment : segments) {
        const auto length = static_cast<LONG>(segment.text.size());
        ComPtr<ITfRange> part;
        LONG moved = 0;
        if (length > 0 && SUCCEEDED(range->Clone(part.Put())) &&
            SUCCEEDED(part->Collapse(editCookie, TF_ANCHOR_START)) &&
            SUCCEEDED(part->ShiftEnd(editCookie, offset + length, &moved, nullptr)) &&
            SUCCEEDED(part->ShiftStart(editCookie, offset, &moved, nullptr))) {
            const bool mix = mode_ == InputMode::Mixed && userSettings_.modeUnderlineColors;
            // The held sentence: marked, or (mixSettledMarker off) underlined
            // in light grey.
            const bool marked = segment.settled && userSettings_.mix.settledMarker;
            auto underline = segment.pending     ? JapaneseUnderline::Pending
                             : marked              ? JapaneseUnderline::Settled
                             : segment.settled  ? JapaneseUnderline::Held
                             : !segment.converted ? (mix ? JapaneseUnderline::MixInput : JapaneseUnderline::Input)
                             : segment.focused  ? (mix ? JapaneseUnderline::MixFocused : JapaneseUnderline::Focused)
                                                : (mix ? JapaneseUnderline::MixConverted : JapaneseUnderline::Converted);
            // What Mix took as English, in English Auto's colour.
            if (segment.english && mode_ == InputMode::Mixed && userSettings_.mix.englishUnderline) {
                underline = marked            ? JapaneseUnderline::SettledEnglish
                            : segment.focused ? JapaneseUnderline::MixEnglishFocused
                                              : JapaneseUnderline::MixEnglish;
            }
            // What it is not sure of (both languages offered), dashed.
            if (segment.undecided && segment.converted && mode_ == InputMode::Mixed &&
                userSettings_.mix.englishUnderline) {
                underline = marked            ? JapaneseUnderline::SettledUndecided
                            : segment.focused ? JapaneseUnderline::MixUndecidedFocused
                                              : JapaneseUnderline::MixUndecided;
            }
            (void)ApplyDisplayAttribute(context, editCookie, part.Get(), JapaneseUnderlineGuid(underline));
        }
        offset += length;
    }

    // The caret: where typing goes before conversion, the end after; left
    // where a click put it outside the text.
    if (!caretHere) return S_OK;
    hr = range->Collapse(editCookie, TF_ANCHOR_START);
    if (FAILED(hr)) return hr;
    LONG moved = 0;
    hr = range->ShiftStart(editCookie, static_cast<LONG>(Composer().CaretOffset()), &moved, nullptr);
    if (FAILED(hr)) return hr;
    hr = range->Collapse(editCookie, TF_ANCHOR_START);
    if (FAILED(hr)) return hr;
    TF_SELECTION selection{};
    selection.range = range.Get();
    selection.style.ase = TF_AE_END;
    selection.style.fInterimChar = FALSE;
    return context->SetSelection(editCookie, 1, &selection);
}

RECT TextService::JapaneseCandidateAnchor(ITfContext* context, TfEditCookie editCookie, bool* resolved) const {
    // Under the phrase being converted.
    LONG offset = 0;
    LONG length = 0;
    for (const auto& segment : Composer().Segments()) {
        if (segment.focused) {
            length = static_cast<LONG>(segment.text.size());
            break;
        }
        offset += static_cast<LONG>(segment.text.size());
    }
    ComPtr<ITfContextView> view;
    ComPtr<ITfRange> range;
    ComPtr<ITfRange> part;
    RECT rect{};
    BOOL clipped = FALSE;
    LONG moved = 0;
    if (context && composition_ && length > 0 && SUCCEEDED(context->GetActiveView(view.Put())) &&
        SUCCEEDED(composition_->GetRange(range.Put())) && SUCCEEDED(range->Clone(part.Put())) &&
        SUCCEEDED(part->Collapse(editCookie, TF_ANCHOR_START)) &&
        SUCCEEDED(part->ShiftEnd(editCookie, offset + length, &moved, nullptr)) &&
        SUCCEEDED(part->ShiftStart(editCookie, offset, &moved, nullptr)) &&
        SUCCEEDED(view->GetTextExt(editCookie, part.Get(), &rect, &clipped)) &&
        (rect.right > rect.left || rect.bottom > rect.top)) {
        if (resolved) *resolved = true;
        return rect;
    }
    return GetCandidateAnchor(context, editCookie, resolved);
}

japanese::MeaningLanguage TextService::MeaningLanguage() const {
    if (!userSettings_.meaningsInUiLanguage) return japanese::MeaningLanguage::Word;
    return userdata::UseJapaneseUi(userSettings_.uiLanguage) ? japanese::MeaningLanguage::Japanese
                                                             : japanese::MeaningLanguage::English;
}

namespace {
// What form of `base` an English word is, in the language of Settings
// (english-forms' kinds).
std::wstring FormLabel(const std::wstring& form, const std::wstring& base, bool japanese) {
    struct Label {
        std::wstring_view form;
        std::wstring_view japanese;
        std::wstring_view english;
    };
    static constexpr Label kLabels[] = {
        {L"past", L"\u306e\u904e\u53bb\u5f62", L"past tense of "},
        {L"past-participle", L"\u306e\u904e\u53bb\u5206\u8a5e", L"past participle of "},
        {L"past+past-participle", L"\u306e\u904e\u53bb\u5f62\u30fb\u904e\u53bb\u5206\u8a5e",
         L"past tense and past participle of "},
        {L"present-participle", L"\u306e\u73fe\u5728\u5206\u8a5e\u30fb\u52d5\u540d\u8a5e", L"-ing form of "},
        {L"third-person", L"\u306e\u4e09\u4eba\u79f0\u5358\u6570\u73fe\u5728\u5f62", L"third person singular of "},
        {L"plural", L"\u306e\u8907\u6570\u5f62", L"plural of "},
        {L"plural+third-person", L"\u306e\u8907\u6570\u5f62\u30fb\u4e09\u4eba\u79f0\u5358\u6570\u73fe\u5728\u5f62",
         L"plural or third person singular of "},
        {L"comparative", L"\u306e\u6bd4\u8f03\u7d1a", L"comparative of "},
        {L"superlative", L"\u306e\u6700\u4e0a\u7d1a", L"superlative of "},
    };
    const auto* label = std::find_if(std::begin(kLabels), std::end(kLabels), [&](const Label& l) { return l.form == form; });
    // Any other form: "a form of".
    if (label == std::end(kLabels)) {
        return japanese ? base + L" \u306e\u5909\u5316\u5f62" : L"a form of " + base;
    }
    return japanese ? base + L" " + std::wstring(label->japanese) : std::wstring(label->english) + base;
}
}  // namespace

CandidateDetail TextService::MeaningFor(std::wstring_view text, std::wstring_view reading) const {
    if (!userSettings_.meaningsEnabled || text.empty()) return {};
    const auto meaning = japanese::ProcessMeanings().Lookup(text, reading, MeaningLanguage());
    if (!meaning) return {};
    CandidateDetail detail{meaning->headword, meaning->senses};
    // Another form of an English word (went, called): which, after it.
    if (!meaning->base.empty()) {
        detail.form = FormLabel(meaning->form, meaning->base, userdata::UseJapaneseUi(userSettings_.uiLanguage));
    }
    return detail;
}

void TextService::MarkMeanings(std::vector<Candidate>& candidates, std::size_t first, std::size_t count,
                               std::wstring_view reading) const {
    if (!userSettings_.meaningsEnabled) return;
    const auto& meanings = japanese::ProcessMeanings();
    const auto language = MeaningLanguage();
    for (std::size_t i = first; i < candidates.size() && i < first + count; ++i) {
        const std::wstring lookup = english_.Options().allFullWidth ? ToHalfWidthAsciiText(candidates[i].text) : candidates[i].text;
        candidates[i].hasMeaning = meanings.Lookup(lookup, reading, language).has_value();
    }
}

std::vector<Candidate> TextService::EnglishRows() const {
    auto rows = english_.Rows();
    MarkMeanings(rows, english_.Machine().PageStart(), english_.Machine().VisibleCount());
    return rows;
}

CandidateDetail TextService::SelectedEnglishMeaning() const {
    const auto& candidates = english_.Machine().Candidates();
    const std::size_t selected = english_.Machine().SelectedIndex();
    return selected < candidates.size() ? MeaningFor(candidates[selected].text) : CandidateDetail{};
}

void TextService::ShowJapaneseCandidates(ITfContext* context, TfEditCookie editCookie) {
    using Kind = japanese::CandidateList::Kind;
    const auto list = japanese::CandidateListFor(Composer(), japanesePage_, userSettings_.candidateNumberKeys);
    if (TraceEnabled()) {
        wchar_t line[96]{};
        swprintf_s(line, L"Japanese list converted=%d open=%d predictions=%zu", Composer().IsConverted() ? 1 : 0,
                   Composer().IsCandidateListOpen() ? 1 : 0, Composer().Predictions().size());
        Trace(line);
    }
    // The keys typed, small above the list, or alone (JapaneseOptions::showTypedKeys).
    const std::wstring caption = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).showTypedKeys && Composer().IsComposing() ? Composer().TypedKeys() : std::wstring{};
    if (!userSettings_.candidateWindowEnabled || (list.kind == Kind::None && caption.empty())) {
        candidateWindow_.Hide();
        return;
    }
    if (list.kind == Kind::None) {
        candidateWindow_.SetStyle(userSettings_.candidateWindowStyle);
        candidateWindow_.SetZoom(userSettings_.candidateWindowScale);
        candidateWindow_.SetVertical(verticalWriting_);
        candidateWindow_.Show(JapaneseCandidateAnchor(context, editCookie), {}, CandidateWindow::kNoSelection, 0, 0, {},
                              caption);
        return;
    }
    const auto& selected = list.selected;
    const auto lookupWord = [&](const std::wstring& w) {
        return Composer().AllFullWidth() ? ToHalfWidthAsciiText(w) : w;
    };
    const CandidateDetail detail = selected && *selected < list.rows.size()
                                       ? MeaningFor(lookupWord(list.rows[*selected].text), list.rows[*selected].reading)
                                       : CandidateDetail{};
    std::vector<Candidate> rows;
    rows.reserve(list.rows.size());
    for (std::size_t i = 0; i < list.rows.size(); ++i) {
        Candidate row;
        row.text = list.rows[i].text;
        row.id = list.rows[i].number;
        // One tag a row: a "maybe", what was typed, then its width.
        using Width = japanese::CandidateList::Row::Width;
        if (list.rows[i].repeat) {
            row.sourceFlags |= CandidateSourceDoubledWord;
        } else if (list.rows[i].suggestion) {
            row.label = SemanticLabel::Suggestion;
        } else if (list.rows[i].asTyped) {
            row.isOriginal = true;
        } else if (list.rows[i].slang) {
            row.label = SemanticLabel::Slang;
        } else if (list.rows[i].oldForm) {
            row.label = SemanticLabel::OldForm;
        } else if (list.rows[i].variantForm) {
            row.label = SemanticLabel::VariantForm;
        } else if (list.rows[i].width != Width::None) {
            row.label = list.rows[i].width == Width::Full ? SemanticLabel::FullWidth : SemanticLabel::HalfWidth;
        }
        row.groupStart = list.rows[i].groupStart;
        // Only the rows on the page shown are looked up; reuse `detail` for the selected row.
        if (userSettings_.meaningsEnabled && i >= list.pageStart && i < list.pageStart + list.count) {
            row.hasMeaning = (selected && i == *selected)
                                 ? !detail.senses.empty()
                                 : japanese::ProcessMeanings()
                                       .Lookup(lookupWord(list.rows[i].text), list.rows[i].reading, MeaningLanguage())
                                       .has_value();
        }
        rows.push_back(std::move(row));
    }
    // Predictions follow the caret; candidates go under their phrase.
    bool resolved = false;
    const RECT anchor = list.kind == Kind::Predictions ? GetCandidateAnchor(context, editCookie, &resolved)
                                                       : JapaneseCandidateAnchor(context, editCookie, &resolved);
    if (resolved) {
        candidateAnchor_ = anchor;
        hasCandidateAnchor_ = true;
    }
    candidateWindow_.SetStyle(userSettings_.candidateWindowStyle);
    candidateWindow_.SetZoom(userSettings_.candidateWindowScale);
    candidateWindow_.SetRainbow(userSettings_.rainbowAccent);
    candidateWindow_.SetJapanese(userdata::UseJapaneseUi(userSettings_.uiLanguage));
    candidateWindow_.SetVertical(verticalWriting_);
    const bool showNumbers = userSettings_.candidateNumberKeys &&
                             (list.kind == Kind::Candidates || (list.kind == Kind::Predictions && selected.has_value()));
    candidateWindow_.Show(anchor, rows, selected ? *selected : CandidateWindow::kNoSelection, list.pageStart,
                          list.count, detail, caption, list.columnRows, list.page, list.pages, showNumbers);
}

HRESULT TextService::CommitJapanese(ITfContext* context, TfEditCookie editCookie) {
    candidateWindow_.Hide();
    if (!Composer().IsComposing()) return EndComposition(editCookie);
    std::wstring reading = Composer().ReportReading();
    std::wstring text = Composer().Commit();
    peakJapaneseReading_.clear();
    if (userSettings_.learningEnabled && !(runtimeMode_ && runtimeMode_->Secret()) && !privateField_) {
        if (const auto learned = reconstructLearner_.OnCommit(reading, text, GetTickCount64())) {
            LearnJapaneseUserWord(learned->reading, learned->surface);
        }
    }
    NoteConversion(std::move(reading), text);
    return WriteJapaneseCommit(context, editCookie, text);
}

HRESULT TextService::WriteJapaneseCommit(ITfContext* context, TfEditCookie editCookie, const std::wstring& committed) {
    std::wstring text = committed;
    // Mix: Japanese after English takes back the space typed after it,
    // unless Settings spaces English from Japanese.
    const bool takeSpace = Composer().TakeSpaceBefore();
    const bool allWide = userdata::ModeOptions(userSettings_, mode_ == InputMode::Mixed).allFullWidth;
    if (userdata::SpacesEnglish(userSettings_, mode_ == InputMode::Mixed) && !text.empty()) {
        if (allWide) {
            const std::wstring spaced = japanese::JapaneseComposer::SpacedEnglish(
                ToHalfWidthAsciiText(CommitContext(context, editCookie)), ToHalfWidthAsciiText(text));
            if (spaced.size() > text.size() && spaced.front() == L' ') text.insert(text.begin(), L'\u3000');
        } else {
            text = japanese::JapaneseComposer::SpacedEnglish(CommitContext(context, editCookie), text);
        }
    } else if (takeSpace && !text.empty()) {
        TakeBackSpaceBefore(context, editCookie);
    }
    if (allWide && !text.empty()) {
        text = ToFullWidth(text);
    }
    if (privateField_) {
        lastJapaneseCommit_.clear();
    } else {
        lastJapaneseCommit_ = text;
    }
    HRESULT hr = S_OK;
    if (!composition_) {
        if (!text.empty()) {
            hr = InsertAtSelection(context, editCookie, text);
            if (SUCCEEDED(hr)) NoteTyped(text);
        }
    } else {
        hr = ReplaceComposition(context, editCookie, text);
        if (SUCCEEDED(hr)) hr = EndComposition(editCookie);
    }
    // Committed between a bracket pair just put in: the caret past its
    // closing bracket. Not with the rest still to convert (Shift+Enter).
    if (SUCCEEDED(hr) && !Composer().IsComposing()) StepOutOfPair(context, editCookie);
    return hr;
}

void TextService::StepOutOfPair(ITfContext* context, TfEditCookie editCookie) {
    ComPtr<ITfRange> close = std::move(pairClose_);
    const std::wstring closeText = std::exchange(pairCloseText_, std::wstring{});
    if (!close || closeText.empty() || ReadRangeText(close.Get(), editCookie) != closeText) return;
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) || fetched != 1 ||
        !selection.range) {
        return;
    }
    ComPtr<ITfRange> caret;
    caret.Attach(selection.range);
    BOOL empty = FALSE;
    LONG order = 1;
    if (FAILED(caret->IsEmpty(editCookie, &empty)) || !empty ||
        FAILED(caret->CompareStart(editCookie, close.Get(), TF_ANCHOR_START, &order)) || order != 0) {
        return;
    }
    ComPtr<ITfRange> after;
    if (FAILED(close->Clone(after.Put())) || FAILED(after->Collapse(editCookie, TF_ANCHOR_END))) return;
    TF_SELECTION moved{};
    moved.range = after.Get();
    moved.style.ase = TF_AE_END;
    moved.style.fInterimChar = FALSE;
    (void)context->SetSelection(editCookie, 1, &moved);
}


void TextService::CheckJapaneseContext(ITfContext* context, TfEditCookie editCookie) {
    bool read = false;
    const std::wstring before = ReadSelectionContext(context, editCookie, &read);
    // When the app exposes surrounding text (`read`), trust it directly.
    // When an app gives no text (`!read`, e.g., terminals or custom editors),
    // fall back to what TEKITO itself typed in this field (`typedTail_`),
    // which is cleared on focus changes and caret-moving keys.
    const std::wstring_view effective = read ? std::wstring_view(before) : std::wstring_view(typedTail_);
    // Mix: English there starts with a capital when a sentence starts.
    // Both modes' composers, so that either reads on from the document (and
    // shares recent commits across Japanese <-> Mix mode switches).
    const bool forget =
        lastJapaneseCommit_.empty() || !effective.ends_with(lastJapaneseCommit_);
    ForEachComposer([&](auto& composer) {
        composer.SetSentenceStart(japanese::JapaneseComposer::EndsSentence(effective));
        if (!read && typedTail_.empty()) composer.SetSentenceStartUnsure();
        if (forget) composer.ForgetContext();
        // The text before the caret, for conversion and the sentence check
        // to read on from; kept in memory only, and not read in a private
        // field.
        if (!privateField_) composer.SetPrecedingText(effective);
    });
}

HRESULT TextService::ReconvertJapanese(ITfContext* context, TfEditCookie editCookie) {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) || fetched != 1 ||
        !selection.range) {
        return S_OK;
    }
    ComPtr<ITfRange> range;
    range.Attach(selection.range);
    std::wstring text = ReadRangeText(range.Get(), editCookie);
    // Nothing selected: the text just committed, while the caret is after it.
    const bool committed = text.empty();
    if (committed) {
        if (lastJapaneseCommit_.empty() || !ReadSelectionContext(context, editCookie).ends_with(lastJapaneseCommit_)) {
            return S_OK;
        }
        text = lastJapaneseCommit_;
    }
    // A short piece of one line only (a longer selection may not be read whole).
    constexpr std::size_t kLongest = 64;
    // An embedded object (a picture in Word) shows as U+FFFC: never replaced.
    if (text.size() > kLongest || text.find_first_of(L"\r\n\t\xFFFC") != std::wstring::npos) return S_OK;
    if (!Composer().Reconvert(text)) return S_OK;
    ForEachComposer([](auto& composer) { composer.ForgetCommit(); });
    lastJapaneseCommit_.clear();
    const HRESULT hr = committed ? StartCompositionBefore(context, editCookie, text.size())
                                 : EnsureComposition(context, editCookie);
    if (FAILED(hr)) {
        ForEachComposer([](auto& composer) { composer.Clear(); });
        return hr;
    }
    return ShowJapanesePreedit(context, editCookie);
}

HRESULT TextService::UndoJapaneseCommit(ITfContext* context, TfEditCookie editCookie) {
    // Only when the selection is a collapsed caret still right after the text.
    TF_SELECTION selection{};
    ULONG fetched = 0;
    BOOL empty = FALSE;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) || fetched != 1 ||
        !selection.range) {
        return S_OK;
    }
    ComPtr<ITfRange> caret;
    caret.Attach(selection.range);
    if (FAILED(caret->IsEmpty(editCookie, &empty)) || !empty) {
        ForEachComposer([](auto& composer) { composer.ForgetCommit(); });
        return S_OK;
    }
    const auto* last = Composer().LastCommit();
    if (!last || !ReadSelectionContext(context, editCookie).ends_with(*last)) {
        ForEachComposer([](auto& composer) { composer.ForgetCommit(); });
        return S_OK;
    }
    const std::wstring text = *last;
    HRESULT hr = ReplaceTrailingWhitespaceAtSelection(context, editCookie, text.size(), std::wstring{});
    if (FAILED(hr)) return hr;
    Composer().UndoCommit();
    reconstructLearner_.Reset();
    lastJapaneseCommit_.clear();
    hr = EnsureComposition(context, editCookie);
    if (FAILED(hr)) return hr;
    return ShowJapanesePreedit(context, editCookie);
}

}  // namespace tekito::tsf
