// The modes: the ja-JP and en-US profiles, the mode in use and switching it
// (the mode keys through the keymap, an Alt tapped alone, preserved keys),
// and the compartments that tell Windows the mode.

#include "Tsf/TextService.h"
#include "Tsf/TextServiceShared.h"

#include "Japanese/Composition/JapaneseData.h"
#include "Modes/Auto/EnglishKeys.h"
#include "Settings/KeySettings.h"
#include "Tsf/Compartments.h"
#include "Tsf/Diagnostics.h"
#include "Tsf/JapaneseKeyPress.h"
#include "Tsf/TekitoGuids.h"

#include <algorithm>
#include <mutex>
#include <string>

namespace tekito::tsf {
namespace {

bool KeyDown(int key) { return (GetKeyState(key) & 0x8000) != 0; }

// The process's Japanese data for `composer`; what is missing is noted once.
void AttachJapanese(japanese::JapaneseComposer& composer) {
    composer.SetTable(japanese::ProcessRomajiTable());
    japanese::AttachJapaneseData(composer);
    static std::once_flag noted;
    std::call_once(noted, [] {
        for (const auto missing : japanese::MissingJapaneseData()) {
            const std::wstring line = L"Japanese " + std::wstring(missing) + L" unavailable";
            Trace(line.c_str());
        }
    });
}

}  // namespace

InputMode TextService::SharedMode() const noexcept {
    if (!runtimeMode_) return mode_;
    if (!japaneseProfile_) return runtimeMode_->Mode();
    return AvailableMode(runtimeMode_->JapaneseMode());
}

InputMode TextService::AvailableMode(InputMode mode) const noexcept {
    return userdata::AvailableMode(userSettings_, japaneseProfile_, mode);
}

InputMode TextService::ToggledMode() const noexcept {
    // As the switch key goes, and the desktop companion too.
    return userdata::NextKeymapMode(userSettings_, keymap_, japaneseProfile_, mode_);
}

void TextService::UpdateActiveProfile() {
    bool japanese = false;
    ComPtr<ITfInputProcessorProfileMgr> profiles;
    TF_INPUTPROCESSORPROFILE active{};
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(profiles.Put()))) &&
        SUCCEEDED(profiles->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active))) {
        japanese = IsEqualCLSID(active.clsid, CLSID_TekitoTextService) &&
                   IsEqualGUID(active.guidProfile, GUID_TekitoJapaneseProfile);
    } else {
        japanese = PRIMARYLANGID(LOWORD(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(0)))) ==
                   LANG_JAPANESE;
    }
    japaneseProfile_ = japanese;
    if (japanese) {
        ForEachComposer([](auto& composer) { AttachJapanese(composer); });
        mix::AttachMixData(mix_);
        RefreshJapaneseUserWords();
    }
}

void TextService::RefreshJapaneseUserWords() {
    const auto* parts = japanese::ProcessUserParts();
    if (!parts) {
        ForEachComposer([](auto& composer) { composer.SetUserDictionary(nullptr); });
        return;
    }
    if (liveWordsOn_) {
        // The live words are offered, never given first (Article 2).
        auto words = japaneseUserWords_;
        for (const auto& word : liveWords_.Words()) {
            if (word.japanese) {
                words.push_back({word.reading, word.word, japanese::UserWordKind::Noun, japanese::UserWordAction::Suggest});
            }
        }
        japaneseUserDictionary_.Set(words, *parts);
    } else {
        japaneseUserDictionary_.Set(japaneseUserWords_, *parts);
    }
    postalCodes_ = japanese::ProcessPostalCodes();
    ForEachComposer([&](auto& composer) {
        composer.SetPostalCodes(postalCodes_.get());
        composer.SetUserDictionary(japaneseUserDictionary_.Empty() ? nullptr : &japaneseUserDictionary_);
    });
}

void TextService::ApplyLiveWords() {
    // In English, as the user's own words to suggest: offered, not put in.
    constexpr UserDictionaryEntryId kFirstLiveWord = 1ull << 62;
    userDictionary_ = storedDictionary_;
    if (liveWordsOn_) {
        auto id = kFirstLiveWord;
        for (const auto& word : liveWords_.Words()) {
            if (!word.japanese) (void)userDictionary_.Add({id++, word.reading, word.word, CandidatePolicySuggestOnly});
        }
    }
    if (candidateEngine_) candidateEngine_->RefreshUserDictionary();
    if (japaneseProfile_) RefreshJapaneseUserWords();
}

void TextService::HideJapaneseWord(const std::wstring& reading, const std::wstring& surface) {
    // If the hidden entry was auto-learned, simply forget it rather than
    // keeping a permanent Suppress rule behind it.
    const auto autoIt = std::find_if(japaneseUserWords_.begin(), japaneseUserWords_.end(),
                                     [&](const japanese::UserWord& w) {
                                         return w.reading == reading && w.surface == surface &&
                                                w.action == japanese::UserWordAction::Auto;
                                     });
    if (autoIt != japaneseUserWords_.end()) {
        japaneseUserWords_.erase(autoIt);
    } else {
        japanese::UserWord word{reading, surface, japanese::UserWordKind::Noun, japanese::UserWordAction::Suppress};
        if (std::find(japaneseUserWords_.begin(), japaneseUserWords_.end(), word) != japaneseUserWords_.end()) return;
        japaneseUserWords_.push_back(std::move(word));
    }
    RefreshJapaneseUserWords();
    // Kept with the user's words (Settings lists it as not shown), and the
    // other apps typing with TEKITO read them again.
    if (settingsRepository_ && settingsRepository_->SaveJapaneseUserWords(japaneseUserWords_) && runtimeMode_) {
        runtimeMode_->NotifyDictionaryChanged();
    }
}

void TextService::LearnJapaneseUserWord(const std::wstring& reading, const std::wstring& surface) {
    if (!userSettings_.learningEnabled || (runtimeMode_ && runtimeMode_->Secret()) || privateField_ || reading.empty() || surface.empty()) {
        return;
    }
    const bool exists = std::any_of(japaneseUserWords_.begin(), japaneseUserWords_.end(),
                                    [&](const japanese::UserWord& w) {
                                        return w.reading == reading && w.surface == surface;
                                    });
    if (exists) return;
    japaneseUserWords_.push_back({reading, surface, japanese::UserWordKind::Noun, japanese::UserWordAction::Auto});
    RefreshJapaneseUserWords();
    if (settingsRepository_ && settingsRepository_->SaveJapaneseUserWords(japaneseUserWords_) && runtimeMode_) {
        runtimeMode_->NotifyDictionaryChanged();
    }
}

void TextService::FinalizeReconstructBoundary() {
    peakJapaneseReading_.clear();
    if (!userSettings_.learningEnabled || (runtimeMode_ && runtimeMode_->Secret()) || privateField_) {
        reconstructLearner_.Reset();
        return;
    }
    if (const auto learned = reconstructLearner_.OnBoundary(GetTickCount64())) {
        LearnJapaneseUserWord(learned->reading, learned->surface);
    }
}

void TextService::SetJapaneseProfile(bool japanese) {
    if (japanese == japaneseProfile_) return;
    Trace(japanese ? L"Profile Japanese" : L"Profile English");
    if (Composer().IsComposing() || english_.Machine().IsActive()) FinishCompositionLater();
    japaneseProfile_ = japanese;
    activationSettling_ = japanese;
    if (japanese) {
        ForEachComposer([](auto& composer) { AttachJapanese(composer); });
        mix::AttachMixData(mix_);
        RefreshJapaneseUserWords();
    }
    UpdateQuickRegisterKey(JapaneseModeAvailable());
    SetInputMode(SharedMode());
}

HRESULT TextService::OnActivated(DWORD profileType, LANGID, REFCLSID clsid, REFGUID, REFGUID profile,
                                 HKL, DWORD flags) {
    if (profileType != TF_PROFILETYPE_INPUTPROCESSOR || !IsEqualCLSID(clsid, CLSID_TekitoTextService) ||
        (flags & TF_IPSINK_FLAG_ACTIVE) == 0) {
        return S_OK;
    }
    SetJapaneseProfile(IsEqualGUID(profile, GUID_TekitoJapaneseProfile));
    return S_OK;
}

void TextService::SyncModeCompartments() {
    if (!threadManager_ || clientId_ == TF_CLIENTID_NULL) return;
    updatingCompartments_ = true;
    WriteCompartment(ThreadCompartment(threadManager_, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE).Get(),
                     clientId_, mode_ == InputMode::Direct ? 0 : 1);
    if (japaneseProfile_ && mode_ != InputMode::Direct) {
        LONG conversion = TF_CONVERSIONMODE_ALPHANUMERIC;
        if (TypesJapanese(mode_)) {
            conversion = TF_CONVERSIONMODE_NATIVE | TF_CONVERSIONMODE_FULLSHAPE | TF_CONVERSIONMODE_ROMAN;
            if (Composer().InputForm() == japanese::KanaForm::Katakana) {
                conversion |= TF_CONVERSIONMODE_KATAKANA;
            }
        }
        WriteCompartment(
            ThreadCompartment(threadManager_, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION).Get(),
            clientId_, conversion);
    }
    updatingCompartments_ = false;
}

// Applications (and Windows) turn the input method on and off through the
// compartments: follow them.
HRESULT TextService::OnChange(REFGUID compartment) {
    if (updatingCompartments_) return S_OK;
    const bool openCloseChanged = IsEqualGUID(compartment, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE);
    const bool conversionChanged =
        IsEqualGUID(compartment, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION);
    if (!openCloseChanged && !conversionChanged) return S_OK;

    LONG open = 0;
    if (!ReadCompartment(ThreadCompartment(threadManager_, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE).Get(),
                         open)) {
        return S_OK;
    }
    if (!JapaneseTypingAvailable()) {
        if (!openCloseChanged) return S_OK;
        const auto mode = open != 0 ? InputMode::Convert : InputMode::Direct;
        if (mode != mode_) ChangeInputMode(mode);
        return S_OK;
    }
    if (activationSettling_) {
        // Windows' own reset after activation: keep TEKITO's mode.
        SyncModeCompartments();
        return S_OK;
    }

    InputMode target = mode_;
    if (open == 0) {
        target = InputMode::Direct;
    } else if (openCloseChanged) {
        if (mode_ == InputMode::Direct) target = InputMode::Japanese;
    } else {
        LONG conversion = 0;
        if (!ReadCompartment(
                ThreadCompartment(threadManager_, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION).Get(),
                conversion)) {
            return S_OK;
        }
        if ((conversion & TF_CONVERSIONMODE_NATIVE) != 0) {
            target = TypesJapanese(mode_) ? mode_ : InputMode::Japanese;
            const auto form = (conversion & TF_CONVERSIONMODE_KATAKANA) != 0 ? japanese::KanaForm::Katakana
                                                                              : japanese::KanaForm::Hiragana;
            ForEachComposer([&](auto& composer) { composer.SetInputForm(form); });
        } else {
            target = InputMode::Convert;
        }
    }
    if (target != mode_) ChangeInputMode(target);
    return S_OK;
}

bool TextService::TranslateModeKey(WPARAM wParam, ModeKey& key) const {
    if (ProcessPassesThrough()) return false;
    const auto chord = KeyChordFor(wParam);
    if (const auto found = ModeKeyFor(chord)) {
        key = *found;
        return true;
    }
    // Hankaku/Zenkaku without a row is taken and does nothing, so no other
    // key is heard as one.
    if (chord.key == keys::Key::HankakuZenkaku) {
        key.mode = mode_;
        key.ignored = true;
        return true;
    }
    return false;
}

std::optional<TextService::ModeKey> TextService::ModeKeyFor(keys::KeyChord chord) const {
    const auto states = TypesJapanese(mode_) ? japanese::KeyStatesNow(Composer()) : EnglishKeyStates(english_.Machine());
    for (const auto state : states.Span()) {
        const auto* row = keymap_.Find(state, chord);
        if (!row) continue;
        // The first row decides: a key that acts on the text is not a mode key here.
        if (!keys::IsModeOperation(row->operation)) return std::nullopt;
        return ModeKeyOf(row->operation, row->argument);
    }
    return std::nullopt;
}

TextService::ModeKey TextService::ModeKeyOf(keys::Operation operation, std::wstring_view argument) const {
    using keys::Operation;
    ModeKey key;
    key.mode = mode_;
    const bool typing = JapaneseTypingAvailable();
    // English, as last used in the Japanese profile; Direct where there is no Japanese.
    const auto english = !typing || userSettings_.japaneseProfileEnglishMode == InputMode::Direct ? InputMode::Direct
                                                                                                   : InputMode::Convert;
    // The mode asked for, or the nearest one there is (Japanese for Mix when
    // Mix is off; Auto when there is no Japanese).
    const auto to = [&](InputMode wanted) {
        return TypesJapanese(wanted) && !typing ? InputMode::Convert : AvailableMode(wanted);
    };
    switch (operation) {
    case Operation::NextMode: {
        const auto round = keys::ModeRound(argument);
        key.mode = userdata::NextRoundMode(userSettings_, japaneseProfile_, round, mode_);
        break;
    }
    case Operation::ToJapanese: key.mode = to(InputMode::Japanese); break;
    case Operation::ToMix: key.mode = to(InputMode::Mixed); break;
    case Operation::ToAuto: key.mode = InputMode::Convert; break;
    case Operation::ToDirect: key.mode = InputMode::Direct; break;
    case Operation::ToEnglish:
        // To English; in English, between Auto and Direct.
        key.mode = TypesJapanese(mode_) ? english : mode_ == InputMode::Convert ? InputMode::Direct : InputMode::Convert;
        break;
    case Operation::JapaneseOn:
        key.mode = !typing ? InputMode::Convert : TypesJapanese(mode_) ? mode_ : to(InputMode::Japanese);
        break;
    case Operation::JapaneseOff: key.mode = english; break;
    case Operation::InputHiragana:
    case Operation::InputKatakana:
        key.mode = TypesJapanese(mode_) ? mode_ : to(InputMode::Japanese);
        key.setsInputForm = true;
        key.inputForm = operation == Operation::InputKatakana ? japanese::KanaForm::Katakana : japanese::KanaForm::Hiragana;
        break;
    default:
        break;
    }
    return key;
}

namespace {
// The text service whose Alt hook runs on this thread.
thread_local TextService* altHookOwner = nullptr;
}  // namespace

void TextService::UpdateAltHook(bool on) {
    const bool wanted = on && clientId_ != TF_CLIENTID_NULL;
    if (wanted && !altHook_) {
        altHookOwner = this;
        // The one keyboard hook (scripts/verify.ps1 allows it by this mark):
        // this thread only, while the left and right Alt switch is on; it
        // keeps no key. verify-allow
        altHook_ = SetWindowsHookExW(WH_KEYBOARD, &TextService::AltHookProc, nullptr, GetCurrentThreadId());
        if (!altHook_) altHookOwner = nullptr;
    } else if (!wanted && altHook_) {
        UnhookWindowsHookEx(altHook_);
        altHook_ = nullptr;
        if (altHookOwner == this) altHookOwner = nullptr;
        if (altTimer_) KillTimer(nullptr, altTimer_);
        altTimer_ = 0;
        altTap_.reset();
        altTapped_.reset();
    }
}

LRESULT CALLBACK TextService::AltHookProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && altHookOwner && altHookOwner->OnAltHookKey(wParam, lParam)) return 1;
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

std::optional<TextService::ModeKey> TextService::ModifierTapModeKey(keys::Key exact) const {
    if (auto found = ModeKeyFor({exact, 0})) return found;
    if (exact == keys::Key::LeftShift || exact == keys::Key::RightShift) {
        return ModeKeyFor({keys::Key::Shift, 0});
    }
    return std::nullopt;
}

bool TextService::OnAltHookKey(WPARAM key, LPARAM flags) {
    constexpr ULONGLONG kTapMs = 600;
    const bool up = (static_cast<ULONG_PTR>(flags) & 0x80000000u) != 0;
    const bool isAlt = key == VK_MENU || key == VK_LMENU || key == VK_RMENU;
    const bool isShift = key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT;
    const bool isCtrl = key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL;
    if (!isAlt && !isShift && !isCtrl) {
        // Any other key pressed with it: modifier is used for typing or a shortcut.
        if (!up) altTap_.reset();
        return false;
    }
    keys::Key exact = keys::Key::None;
    bool others = false;
    if (isAlt) {
        const bool right = key == VK_RMENU || (flags & (1 << 24)) != 0;
        exact = right ? keys::Key::RightAlt : keys::Key::LeftAlt;
        others = KeyDown(VK_CONTROL) || KeyDown(VK_SHIFT) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN) ||
                 KeyDown(right ? VK_LMENU : VK_RMENU) || KeyDown(VK_LBUTTON) || KeyDown(VK_RBUTTON) ||
                 KeyDown(VK_MBUTTON);
    } else if (isShift) {
        const UINT scan = static_cast<UINT>((flags >> 16) & 0xFF);
        const bool right = key == VK_RSHIFT || MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT;
        exact = right ? keys::Key::RightShift : keys::Key::LeftShift;
        others = KeyDown(VK_CONTROL) || KeyDown(VK_MENU) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN) ||
                 KeyDown(right ? VK_LSHIFT : VK_RSHIFT) || KeyDown(VK_LBUTTON) || KeyDown(VK_RBUTTON) ||
                 KeyDown(VK_MBUTTON);
    } else {
        const bool right = key == VK_RCONTROL || (flags & (1 << 24)) != 0;
        exact = right ? keys::Key::RightCtrl : keys::Key::LeftCtrl;
        others = KeyDown(VK_SHIFT) || KeyDown(VK_MENU) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN) ||
                 KeyDown(right ? VK_LCONTROL : VK_RCONTROL) || KeyDown(VK_LBUTTON) || KeyDown(VK_RBUTTON) ||
                 KeyDown(VK_MBUTTON);
    }
    if (!up) {
        // Held down (auto-repeat): keep as it was; holding Shift still types uppercase.
        if ((flags & (1 << 30)) != 0) return false;
        if (altKeys_ && !others && !ProcessPassesThrough() && ModifierTapModeKey(exact)) {
            // Clear the click-since-last-check latch so fast Shift/Ctrl/Alt+clicks
            // that press and release the mouse before modifier-up are rejected.
            (void)GetAsyncKeyState(VK_LBUTTON);
            (void)GetAsyncKeyState(VK_RBUTTON);
            (void)GetAsyncKeyState(VK_MBUTTON);
            altTap_ = exact;
            altDownAt_ = GetTickCount64();
        } else {
            altTap_.reset();
        }
        return false;
    }
    const bool mouseUsed = ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) |
                             GetAsyncKeyState(VK_MBUTTON)) & 0x8001) != 0;
    const bool tapped = altTap_ && *altTap_ == exact && GetTickCount64() - altDownAt_ <= kTapMs && !mouseUsed;
    altTap_.reset();
    if (!tapped || !altKeys_) return false;
    if (TraceEnabled()) Trace(L"Modifier tapped");
    // Switched once the hook has returned (committing may edit the text).
    altTapped_ = exact;
    altTimer_ = SetTimer(nullptr, altTimer_, 0, &TextService::OnAltTapTimer);
    if (isAlt) {
        // Taken from the application, so that its menu does not open; its
        // keyboard state lets go of Alt all the same.
        BYTE state[256]{};
        if (GetKeyboardState(state)) {
            state[VK_MENU] &= 0x7F;
            state[VK_LMENU] &= 0x7F;
            state[VK_RMENU] &= 0x7F;
            SetKeyboardState(state);
        }
        return true;
    }
    // Let Shift/Ctrl key-up reach the app so modifiers never stick.
    return false;
}

void CALLBACK TextService::OnAltTapTimer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    TextService* self = altHookOwner;
    if (!self || id != self->altTimer_) return;
    self->altTimer_ = 0;
    const auto tapped = std::exchange(self->altTapped_, std::nullopt);
    if (!tapped) return;
    self->SyncRuntimeState();
    if (const auto key = self->ModifierTapModeKey(*tapped)) {
        ITfContext* context = self->compositionContext_ ? self->compositionContext_ : self->sinkContext_.Get();
        self->ApplyModeKey(context, *key);
    }
}

void TextService::ApplyModeKey(ITfContext* context, const ModeKey& key) {
    if (key.ignored) return;
    // What is being typed is committed as it stands before the switch.
    if (context && (Composer().IsComposing() || english_.Machine().IsActive())) {
        KeyInput commit{};
        commit.type = Composer().IsComposing() ? KeyInput::Type::JapaneseCommit
                                              : KeyInput::Type::EndComposition;
        [[maybe_unused]] const auto ignored = RequestKeyEditSession(context, commit);
    }
    if (key.setsInputForm) ForEachComposer([&](auto& composer) { composer.SetInputForm(key.inputForm); });
    if (key.mode != mode_) {
        ChangeInputMode(key.mode);
    } else {
        activationSettling_ = false;
        SyncModeCompartments();
        if (modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
    }
    ShowModeIndicator(context);
}

void TextService::RebuildKeymap() {
    const auto layout = userdata::UsesJapaneseKeyboard(userSettings_.keyboardType) ? keys::Layout::Japanese : keys::Layout::Us;
    keymap_ = userdata::KeymapFor(userSettings_, layout);
    altKeys_ = std::any_of(keymap_.Rows().begin(), keymap_.Rows().end(), [](const keys::Assignment& row) {
        return keys::IsModifierTapKey(row.chord.key);
    });
}

void TextService::SetInputMode(InputMode mode) {
    // Only the Japanese profile has Japanese and Mix, each when it is on.
    mode = AvailableMode(mode);
    englishSegment_ = false;
    const bool finishWord = (mode != InputMode::Convert && english_.Machine().IsActive()) ||
                            (mode != mode_ && Composer().IsComposing());
    mode_ = mode;
    if (mode == InputMode::Mixed) mix::AttachMixData(mix_);
    english_.Machine().SetInputMode(mode == InputMode::Convert ? InputMode::Convert : InputMode::Direct);
    if (japaneseProfile_) {
        userSettings_.lastJapaneseProfileMode = mode;
        if (!TypesJapanese(mode)) userSettings_.japaneseProfileEnglishMode = mode;
    } else {
        userSettings_.lastInputMode = mode;
    }
    if (finishWord) FinishCompositionLater();
    SyncModeCompartments();
    if (modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
}

void TextService::ChangeInputMode(InputMode mode) {
    activationSettling_ = false;
    if (runtimeMode_) {
        if (japaneseProfile_) {
            runtimeMode_->SetJapaneseMode(mode);
        } else {
            runtimeMode_->SetMode(mode == InputMode::Direct ? InputMode::Direct : InputMode::Convert);
        }
        runtimeModeGeneration_ = runtimeMode_->ModeGeneration();
    }
    SetInputMode(mode);
}

void TextService::UpdatePreservedKeys(bool on) {
    if (!threadManager_ || clientId_ == TF_CLIENTID_NULL) return;
    std::vector<PreservedKey> wanted;
    TF_PRESERVEDKEY preserved{};
    if (on && !ProcessPassesThrough()) {
        for (const auto& row : keymap_.Rows()) {
            if (!keys::IsModeOperation(row.operation) || !PreservedKeyFor(row.chord, preserved)) continue;
            const PreservedKey entry{row.chord, preserved};
            if (wanted.size() < kModeKeyGuidCount && std::find(wanted.begin(), wanted.end(), entry) == wanted.end()) {
                wanted.push_back(entry);
            }
        }
    }
    if (wanted == preservedKeys_) return;
    ComPtr<ITfKeystrokeMgr> keystrokeManager;
    if (FAILED(threadManager_->QueryInterface(IID_PPV_ARGS(keystrokeManager.Put())))) return;
    for (std::size_t i = 0; i < preservedKeys_.size(); ++i) {
        keystrokeManager->UnpreserveKey(kModeKeyGuids[i], &preservedKeys_[i].key);
    }
    preservedKeys_.clear();
    for (const auto& entry : wanted) {
        constexpr wchar_t kDescription[] = L"Switch TEKITO's mode";
        const HRESULT hr = keystrokeManager->PreserveKey(clientId_, kModeKeyGuids[preservedKeys_.size()], &entry.key,
                                                         kDescription, static_cast<ULONG>(std::size(kDescription) - 1));
        if (SUCCEEDED(hr)) {
            preservedKeys_.push_back(entry);
        } else {
            TraceHr(L"PreserveKey failed", hr);
        }
    }
}

void TextService::UpdateKanaInputKey(bool on) {
    if (ProcessPassesThrough() || !japaneseProfile_) on = false;
    if (on == kanaInputKeyPreserved_ || !threadManager_ || clientId_ == TF_CLIENTID_NULL) return;
    ComPtr<ITfKeystrokeMgr> keystrokeManager;
    if (FAILED(threadManager_->QueryInterface(IID_PPV_ARGS(keystrokeManager.Put())))) return;
    for (const auto& key : kKanaInputKeys) {
        if (on) {
            constexpr wchar_t kDescription[] = L"Kana input on or off";
            (void)keystrokeManager->PreserveKey(clientId_, GUID_TekitoKanaInputKey, &key, kDescription,
                                                static_cast<ULONG>(std::size(kDescription) - 1));
        } else {
            (void)keystrokeManager->UnpreserveKey(GUID_TekitoKanaInputKey, &key);
        }
    }
    kanaInputKeyPreserved_ = on;
}

void TextService::ToggleKanaInput(ITfContext* context) {
    // What is being typed is committed as it stands first, as a mode key does.
    if (context && Composer().IsComposing()) {
        KeyInput commit{};
        commit.type = KeyInput::Type::JapaneseCommit;
        [[maybe_unused]] const auto ignored = RequestKeyEditSession(context, commit);
    }
    userSettings_.japanese.kanaInput = !userSettings_.japanese.kanaInput;
    // Kept, and every app told: they read the settings again.
    constexpr const char* kKeys[] = {"japanese_kana_input"};
    if (settingsRepository_ && settingsRepository_->SaveSettingValues(userSettings_, kKeys) && runtimeMode_) {
        runtimeMode_->NotifySettingsChanged();
        runtimeSettingsGeneration_ = runtimeMode_->SettingsGeneration();
    }
}

namespace {

constexpr TF_PRESERVEDKEY kQuickRegisterKey{VK_F7, TF_MOD_CONTROL};

class SelectionReadSession final : public ITfEditSession {
public:
    SelectionReadSession(ITfContext* context, std::wstring& out) : context_(context), out_(out) {
        if (context_) context_->AddRef();
    }
    ~SelectionReadSession() {
        if (context_) context_->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** obj) override {
        if (!obj) return E_INVALIDARG;
        *obj = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
            *obj = static_cast<ITfEditSession*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --refCount_;
        if (count == 0) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie ec) override {
        if (!context_ || IsReadOnly(context_) || FocusIsClassicPasswordEdit() || ContextIsPrivate(context_, ec)) {
            return S_OK;
        }
        const auto scopes = ContextInputScopes(context_, ec);
        for (const auto scope : scopes) {
            if (scope == IS_PASSWORD || scope == IS_NUMERIC_PASSWORD || scope == IS_NUMERIC_PIN ||
                scope == IS_ALPHANUMERIC_PIN || scope == IS_ALPHANUMERIC_PIN_SET) {
                return S_OK;
            }
        }
        TF_SELECTION sel{};
        ULONG fetched = 0;
        if (FAILED(context_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched)) || fetched != 1 || !sel.range) {
            return S_OK;
        }
        ComPtr<ITfRange> range;
        range.Attach(sel.range);
        wchar_t buffer[65]{};
        ULONG chars = 0;
        if (SUCCEEDED(range->GetText(ec, 0, buffer, 64, &chars)) && chars > 0) {
            out_.assign(buffer, chars);
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
    ITfContext* context_{nullptr};
    std::wstring& out_;
};

std::wstring QuoteCommandLineArg(std::wstring_view arg) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'"' || c == L'\r' || c == L'\n') continue;
        if (c == L'\\') {
            ++backslashes;
            out.push_back(c);
        } else {
            backslashes = 0;
            out.push_back(c);
        }
    }
    // Windows CommandLineToArgvW treats backslashes immediately before the
    // closing quote as escapes; double them so trailing '\' stays literal.
    out.append(backslashes, L'\\');
    out.push_back(L'"');
    return out;
}

}  // namespace

void TextService::UpdateQuickRegisterKey(bool on) {
    if (ProcessPassesThrough() || !japaneseProfile_) on = false;
    if (on == quickRegisterKeyPreserved_ || !threadManager_ || clientId_ == TF_CLIENTID_NULL) return;
    ComPtr<ITfKeystrokeMgr> keystrokeManager;
    if (FAILED(threadManager_->QueryInterface(IID_PPV_ARGS(keystrokeManager.Put())))) return;
    if (on) {
        constexpr wchar_t kDescription[] = L"Register word in TEKITO";
        (void)keystrokeManager->PreserveKey(clientId_, GUID_TekitoQuickRegisterKey, &kQuickRegisterKey, kDescription,
                                            static_cast<ULONG>(std::size(kDescription) - 1));
    } else {
        (void)keystrokeManager->UnpreserveKey(GUID_TekitoQuickRegisterKey, &kQuickRegisterKey);
    }
    quickRegisterKeyPreserved_ = on;
}

void TextService::OpenQuickRegister(ITfContext* context) {
    std::wstring selected;
    if (context && clientId_ != TF_CLIENTID_NULL && !privateField_) {
        auto* session = new (std::nothrow) SelectionReadSession(context, selected);
        if (session) {
            HRESULT hrSession = S_OK;
            (void)context->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READ, &hrSession);
            session->Release();
        }
    }
    while (!selected.empty() && (selected.front() == L' ' || selected.front() == L'\t' || selected.front() == L'\r' || selected.front() == L'\n')) {
        selected.erase(selected.begin());
    }
    while (!selected.empty() && (selected.back() == L' ' || selected.back() == L'\t' || selected.back() == L'\r' || selected.back() == L'\n')) {
        selected.pop_back();
    }
    if (selected.empty() && !privateField_ && !lastJapaneseCommit_.empty() && lastJapaneseCommit_.size() <= 64) {
        selected = lastJapaneseCommit_;
    }
    if (selected.empty()) {
        RunApp(L"--register");
    } else {
        const std::wstring args = L"--register " + QuoteCommandLineArg(selected);
        RunApp(args.c_str());
    }
}

}  // namespace tekito::tsf
