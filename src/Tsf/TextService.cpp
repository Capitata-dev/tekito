#include "Tsf/TextService.h"
#include "Tsf/TextServiceShared.h"
#include "Foundation/KeyboardGeometry.h"

// The text service itself: COM, activation, settings, input modes, the sinks
// it advises, the language bar and display attributes. Keys, English input,
// the composition and the candidate list are in the TextService*.cpp files by
// area.

namespace tekito::tsf {
namespace {

// Whether the window in front, or the one the keys go to (another
// process's in WebView2 apps), is this process's.
bool ProcessInFront() {
    const DWORD self = GetCurrentProcessId();
    DWORD process = 0;
    if (const HWND front = GetForegroundWindow(); front && GetWindowThreadProcessId(front, &process) && process == self) {
        return true;
    }
    GUITHREADINFO info{sizeof(info)};
    return GetGUIThreadInfo(0, &info) && info.hwndFocus && GetWindowThreadProcessId(info.hwndFocus, &process) &&
           process == self;
}

// Whether this thread has the window in front or the one the keys go to.
bool ThreadInFront() {
    const DWORD self = GetCurrentThreadId();
    if (const HWND front = GetForegroundWindow(); front && GetWindowThreadProcessId(front, nullptr) == self) return true;
    GUITHREADINFO info{sizeof(info)};
    return GetGUIThreadInfo(0, &info) && info.hwndFocus && GetWindowThreadProcessId(info.hwndFocus, nullptr) == self;
}

}  // namespace

TextService::TextService()
    : userLearningProvider_(userLearning_),
      socialLearningProvider_(socialLearning_),
      settingsRepository_(userdata::CreateDefaultUserDataRepository()),
      processIsElevated_(CurrentProcessIsElevated()),
      processName_(CurrentProcessName()) {
    processPrefersPassThrough_ = IsBuiltInPassThroughProcess(processName_);
    ++g_objectCount;
    Trace(L"TextService ctor");
}

TextService::~TextService() {
    Trace(L"TextService dtor");
    Deactivate();
    --g_objectCount;
}

HRESULT TextService::QueryInterface(REFIID riid, void** object) {
    if (!object) return E_INVALIDARG;
    *object = nullptr;

    if (riid == IID_IUnknown || riid == IID_ITfTextInputProcessor) {
        *object = static_cast<ITfTextInputProcessor*>(this);
    } else if (riid == IID_ITfTextInputProcessorEx) {
        *object = static_cast<ITfTextInputProcessorEx*>(this);
    } else if (riid == IID_ITfKeyEventSink) {
        *object = static_cast<ITfKeyEventSink*>(this);
    } else if (riid == IID_ITfCompositionSink) {
        *object = static_cast<ITfCompositionSink*>(this);
    } else if (riid == IID_ITfDisplayAttributeProvider) {
        *object = static_cast<ITfDisplayAttributeProvider*>(this);
    } else if (riid == IID_ITfDisplayAttributeInfo) {
        *object = static_cast<ITfDisplayAttributeInfo*>(this);
    } else if (riid == IID_ITfThreadMgrEventSink) {
        *object = static_cast<ITfThreadMgrEventSink*>(this);
    } else if (riid == IID_ITfTextEditSink) {
        *object = static_cast<ITfTextEditSink*>(this);
    } else if (riid == IID_ITfTextLayoutSink) {
        *object = static_cast<ITfTextLayoutSink*>(this);
    } else if (riid == IID_ITfCompartmentEventSink) {
        *object = static_cast<ITfCompartmentEventSink*>(this);
    } else if (riid == IID_ITfInputProcessorProfileActivationSink) {
        *object = static_cast<ITfInputProcessorProfileActivationSink*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

ULONG TextService::AddRef() { return ++refCount_; }

ULONG TextService::Release() {
    const ULONG value = --refCount_;
    if (value == 0) delete this;
    return value;
}

HRESULT TextService::Activate(ITfThreadMgr* threadManager, TfClientId clientId) {
    return ActivateEx(threadManager, clientId, 0);
}

HRESULT TextService::ActivateEx(ITfThreadMgr* threadManager, TfClientId clientId, DWORD flags) {
    Trace(L"ActivateEx");
    if (!threadManager) return E_INVALIDARG;
    Deactivate();

    threadManager_ = threadManager;
    threadManager_->AddRef();
    clientId_ = clientId;
    activateFlags_ = flags;

    ResetEngine();
    runtimeMode_.reset();
    storedDictionary_ = {};
    userDictionary_ = {};
    liveWordsOn_ = false;
    userLearning_ = {};
    socialLearning_ = {};
    japaneseLearning_.Clear();
    japaneseLearning_.ClearDirty();
    pendingRecentConversions_.clear();
    userSettings_ = {};
    userLearningProvider_.SetEnabled(true);

    if (settingsRepository_ && settingsRepository_->Open()) {
        if (settingsRepository_->Load(storedDictionary_)) {
            userDictionary_ = storedDictionary_;
            if (!settingsRepository_->LoadLearning(userLearning_)) {
                Trace(L"ActivateEx UserLearning load skipped");
            }
            if (!settingsRepository_->LoadSocialLearning(socialLearning_)) {
                Trace(L"ActivateEx SocialLearning load skipped");
            }
            if (!settingsRepository_->LoadJapaneseLearning(japaneseLearning_)) {
                Trace(L"ActivateEx JapaneseLearning load skipped");
            }
            userLearning_.ClearDirty();
            socialLearning_.ClearDirty();
            japaneseLearning_.ClearDirty();
            if (!settingsRepository_->LoadJapaneseUserWords(japaneseUserWords_)) {
                Trace(L"ActivateEx Japanese user words load skipped");
            }
            Trace(L"ActivateEx UserDictionary loaded");
        } else {
            Trace(L"ActivateEx UserDictionary load skipped");
        }

        if (settingsRepository_->LoadSettings(userSettings_)) {
            settingsLoaded_ = true;
            ApplySettings();
        } else {
            settingsRepository_->Close();
            Trace(L"ActivateEx UserSettings load skipped");
        }
    } else {
        Trace(L"ActivateEx UserData repository open skipped");
    }

    // The English profile has only Auto and Direct.
    auto startupMode = userdata::StartMode(userSettings_, userSettings_.lastInputMode);
    if (startupMode != InputMode::Direct) startupMode = InputMode::Convert;
    const auto japaneseStartupMode = userdata::StartMode(userSettings_, userSettings_.lastJapaneseProfileMode);
    runtimeMode_ = std::make_unique<userdata::RuntimeModeState>(
        startupMode, userdata::kRuntimeStateName, japaneseStartupMode);
    UpdateActiveProfile();
    activationSettling_ = japaneseProfile_;
    mode_ = SharedMode();
    english_.Machine().SetInputMode(mode_ == InputMode::Convert ? InputMode::Convert : InputMode::Direct);
    runtimeModeGeneration_ = runtimeMode_->ModeGeneration();
    runtimeSettingsGeneration_ = runtimeMode_->SettingsGeneration();
    runtimeDictionaryGeneration_ = runtimeMode_->DictionaryGeneration();
    runtimeLearningGeneration_ = runtimeMode_->LearningGeneration();

    // Loading the language data takes seconds; never do it on the host
    // application's thread. Until it is ready, keys pass through untouched.
    ResetEngine();
    if (IsDefaultEngineDataLoaded()) {
        EnsureEngine();
    } else {
        StartEngineDataPreload();
    }

    ComPtr<ITfKeystrokeMgr> keystrokeManager;
    HRESULT hr = threadManager_->QueryInterface(IID_PPV_ARGS(keystrokeManager.Put()));
    if (FAILED(hr)) {
        Trace(L"ActivateEx QueryInterface ITfKeystrokeMgr failed");
        // Not left half active: what was set up is undone.
        (void)Deactivate();
        return hr;
    }

    hr = keystrokeManager->AdviseKeyEventSink(clientId_, this, TRUE);
    if (FAILED(hr)) {
        Trace(L"ActivateEx AdviseKeyEventSink failed");
        (void)Deactivate();
        return hr;
    }

    UpdatePreservedKeys();
    UpdateKanaInputKey(userSettings_.japanese.kanaInputKey && JapaneseModeAvailable());
    UpdateQuickRegisterKey(JapaneseModeAvailable());
    UpdateAltHook(altKeys_);
    AdviseThreadManagerSinks();
    SyncModeCompartments();

    RegisterLangBarItem();
    candidateWindow_.Initialize(g_moduleInstance, [this](std::size_t index) {
        OnCandidateSelected(index);
    });
    candidateElement_ = new (std::nothrow) CandidateListElement(threadManager_, [this](std::size_t index) {
        OnCandidateSelected(index);
    });
    candidateWindow_.SetListObserver(
        [this](const std::vector<Candidate>& candidates, std::size_t selected, std::size_t pageStart,
               std::size_t visible) {
            return !candidateElement_ || candidateElement_->OnListShown(candidates, selected, pageStart, visible);
        },
        [this]() {
            if (candidateElement_) candidateElement_->OnListHidden();
        });
    // Chosen in the app in front: TEKITO types there (the desktop companion
    // shows).
    if (runtimeMode_ && ProcessInFront()) runtimeMode_->SetActiveProcess(GetCurrentProcessId());
    Trace(L"ActivateEx ready");
    return S_OK;
}

HRESULT TextService::Deactivate() {
    Trace(L"Deactivate");
    CancelJapaneseRefine();
    StopWatchingAiAnswer();
    StopJapaneseRedisplay();
    // A composition still open is committed as it stands (and its underline
    // taken off) before the text service goes, rather than left behind.
    if (composition_ && compositionContext_ && clientId_ != TF_CLIENTID_NULL) {
        KeyInput input{};
        input.type = Composer().IsComposing() ? KeyInput::Type::JapaneseCommit : KeyInput::Type::EndComposition;
        if (auto* session = new (std::nothrow) KeyEditSession(this, compositionContext_, input)) {
            HRESULT sessionResult = E_FAIL;
            (void)compositionContext_->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READWRITE,
                                                          &sessionResult);
            session->Release();
        }
    }
    pairClose_.Reset();
    pairCloseText_.clear();
    if (settingsLoaded_) SyncRuntimeState();
    FlushPendingConversions();
    if (settingsLoaded_) {
        userdata::UserSettings latestSettings = userSettings_;
        if (settingsRepository_) (void)settingsRepository_->LoadSettings(latestSettings);
        const auto nextInputMode = runtimeMode_ ? runtimeMode_->Mode() : english_.Machine().Mode();
        const auto nextJaMode = runtimeMode_ ? runtimeMode_->JapaneseMode() : latestSettings.lastJapaneseProfileMode;
        const bool settingsChanged =
            latestSettings.lastInputMode != nextInputMode ||
            latestSettings.lastJapaneseProfileMode != nextJaMode ||
            latestSettings.japaneseProfileEnglishMode != userSettings_.japaneseProfileEnglishMode;
        latestSettings.lastInputMode = nextInputMode;
        latestSettings.lastJapaneseProfileMode = nextJaMode;
        latestSettings.japaneseProfileEnglishMode = userSettings_.japaneseProfileEnglishMode;
        userSettings_ = latestSettings;
        constexpr const char* kModeKeys[] = {"last_input_mode", "last_japanese_profile_mode",
                                               "japanese_profile_english_mode"};
        if (settingsChanged && (!settingsRepository_ || !settingsRepository_->SaveSettingValues(latestSettings, kModeKeys))) {
            Trace(L"Deactivate UserSettings save failed");
        }
        if (userLearning_.Dirty()) {
            if (!settingsRepository_ || !settingsRepository_->SaveLearning(userLearning_)) {
                Trace(L"Deactivate UserLearning save failed");
            } else {
                userLearning_.ClearDirty();
            }
        }
        if (socialLearning_.Dirty()) {
            if (!settingsRepository_ || !settingsRepository_->SaveSocialLearning(socialLearning_)) {
                Trace(L"Deactivate SocialLearning save failed");
            } else {
                socialLearning_.ClearDirty();
            }
        }
        if (japaneseLearning_.Dirty()) {
            if (!settingsRepository_ || !settingsRepository_->SaveJapaneseLearning(japaneseLearning_)) {
                Trace(L"Deactivate JapaneseLearning save failed");
            } else {
                japaneseLearning_.ClearDirty();
            }
        }
        if (settingsRepository_) settingsRepository_->Close();
        settingsLoaded_ = false;
    }
    candidateWindow_.Hide();
    hasCandidateAnchor_ = false;
    verticalWriting_ = false;
    candidateWindow_.SetListObserver(nullptr, nullptr);
    if (candidateElement_) {
        candidateElement_->Detach();
        candidateElement_->Release();
        candidateElement_ = nullptr;
    }
    english_.Reset();
    ForEachComposer([](auto& composer) { composer.Clear(); });
    UnregisterLangBarItem();
    UnadviseContextSinks();
    UnadviseThreadManagerSinks();
    UpdatePreservedKeys(false);
    UpdateKanaInputKey(false);
    UpdateQuickRegisterKey(false);
    UpdateAltHook(false);

    if (threadManager_ && clientId_ != TF_CLIENTID_NULL) {
        ComPtr<ITfKeystrokeMgr> keystrokeManager;
        if (SUCCEEDED(threadManager_->QueryInterface(IID_PPV_ARGS(keystrokeManager.Put())))) {
            keystrokeManager->UnadviseKeyEventSink(clientId_);
        }
    }

    if (composition_) {
        composition_->Release();
        composition_ = nullptr;
    }
    if (compositionContext_) {
        compositionContext_->Release();
        compositionContext_ = nullptr;
    }
    if (threadManager_) {
        threadManager_->Release();
        threadManager_ = nullptr;
    }
    clientId_ = TF_CLIENTID_NULL;
    activateFlags_ = 0;
    // Put away in the app in front (another keyboard chosen, or it closed).
    if (runtimeMode_ && ThreadInFront()) runtimeMode_->ClearActiveProcess(GetCurrentProcessId());
    runtimeMode_.reset();
    runtimeModeGeneration_ = 0;
    runtimeSettingsGeneration_ = 0;
    runtimeDictionaryGeneration_ = 0;
    runtimeLearningGeneration_ = 0;
    return S_OK;
}

void TextService::SyncRuntimeState() {
    if (!runtimeMode_) return;
    const auto settingsGeneration = runtimeMode_->SettingsGeneration();
    if (settingsGeneration != runtimeSettingsGeneration_ && settingsLoaded_ &&
        settingsRepository_) {
        userdata::UserSettings loadedSettings;
        if (settingsRepository_->LoadSettings(loadedSettings)) {
            userSettings_ = std::move(loadedSettings);
            ApplySettings();
            // Japanese, or mixed typing, was turned off in Settings.
            if (const auto available = AvailableMode(mode_); available != mode_) ChangeInputMode(available);
            // The button's icon or text may have changed with them.
            if (modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
        }
        runtimeSettingsGeneration_ = settingsGeneration;
    }

    const auto dictionaryGeneration = runtimeMode_->DictionaryGeneration();
    if (dictionaryGeneration != runtimeDictionaryGeneration_ && settingsLoaded_ &&
        settingsRepository_) {
        UserDictionary loadedDictionary;
        if (settingsRepository_->Load(loadedDictionary)) {
            // The engine reads userDictionary_ by reference; refresh it in
            // place rather than rebuilding (a rebuild reloads every Data
            // Pack and stalls typing for seconds).
            storedDictionary_ = std::move(loadedDictionary);
            ApplyLiveWords();
        }
        std::vector<japanese::UserWord> loadedWords;
        if (settingsRepository_->LoadJapaneseUserWords(loadedWords)) {
            japaneseUserWords_ = std::move(loadedWords);
            if (japaneseProfile_) RefreshJapaneseUserWords();
        }
        // The romaji table's changes are kept with the user's words.
        if (japaneseProfile_) japanese::ReloadUserRomaji();
        runtimeDictionaryGeneration_ = dictionaryGeneration;
    }

    // The user's TSV files: a script of theirs may have just rewritten one.
    if (liveWordsOn_ && liveWords_.Refresh(std::chrono::steady_clock::now())) ApplyLiveWords();

    const auto learningGeneration = runtimeMode_->LearningGeneration();
    if (learningGeneration != runtimeLearningGeneration_ && settingsLoaded_ &&
        settingsRepository_) {
        // The learning providers read these stores by reference, so
        // replacing their contents is enough; no engine rebuild.
        UserLearningStore loadedLearning;
        if (settingsRepository_->LoadLearning(loadedLearning)) {
            userLearning_ = std::move(loadedLearning);
        }
        SocialLearningStore loadedSocialLearning;
        if (settingsRepository_->LoadSocialLearning(loadedSocialLearning)) {
            socialLearning_ = std::move(loadedSocialLearning);
        }
        japanese::JapaneseLearningStore loadedJapaneseLearning;
        if (settingsRepository_->LoadJapaneseLearning(loadedJapaneseLearning)) {
            japaneseLearning_ = std::move(loadedJapaneseLearning);
        }
        userLearning_.ClearDirty();
        socialLearning_.ClearDirty();
        japaneseLearning_.ClearDirty();
        runtimeLearningGeneration_ = learningGeneration;
    }

    const auto modeGeneration = runtimeMode_->ModeGeneration();
    if (modeGeneration != runtimeModeGeneration_) {
        // Each app keeps the mode it was left in, if Settings says so; a mode
        // changed here is still shared, for apps that start next.
        if (!userSettings_.modePerApp) SetInputMode(SharedMode());
        // Secret mode turned on or off shows on the button too.
        if (modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
        runtimeModeGeneration_ = modeGeneration;
    }
}

bool TextService::EnsureEngine() {
    if (candidateEngine_) return true;
    if (!IsDefaultEngineDataLoaded()) return false;
    candidateEngine_ = CreateDefaultConversionEngine(userDictionary_, userLearningProvider_,
                                                     socialLearningProvider_);
    if (!candidateEngine_) {
        Trace(L"Engine creation failed");
        return false;
    }
    // Mix's English, spelt as Mix's own setting says.
    englishSpelling_ = std::make_unique<EnglishSpelling>(*candidateEngine_);
    englishSpelling_->SetVariety(static_cast<EnglishVariety>(std::clamp(userSettings_.mix.englishSpelling, 0, 2)));
    mix_.SetEnglishSpelling(englishSpelling_.get());
    english_.SetEngine(candidateEngine_.get());
    return true;
}

void TextService::ResetEngine() {
    mix_.SetEnglishSpelling(nullptr);
    english_.SetEngine(nullptr);
    englishSpelling_.reset();
    candidateEngine_.reset();
}

void TextService::ApplySettings() {
    ReloadActiveKeyboardLayout();
    RebuildKeymap();
    if (userSettings_.liveWords != liveWordsOn_) {
        liveWordsOn_ = userSettings_.liveWords;
        if (liveWordsOn_) (void)liveWords_.Refresh(std::chrono::steady_clock::now(), {});
        ApplyLiveWords();
    }
    UpdateAltHook(altKeys_);
    userLearningProvider_.SetEnabled(userSettings_.learningEnabled);
    socialLearningProvider_.SetProfile(userSettings_.english.socialExpressionRange,
                                       userSettings_.socialPersonalization);
    const bool wasPassingThrough = ProcessPassesThrough();
    processExcludedByUser_ = std::any_of(
        userSettings_.excludedApps.begin(), userSettings_.excludedApps.end(),
        [&](const std::wstring& name) { return _wcsicmp(name.c_str(), processName_.c_str()) == 0; });
    if (!wasPassingThrough && ProcessPassesThrough() && english_.Machine().IsActive()) {
        FinishCompositionLater();
    }
    if (threadManager_) {
        UpdatePreservedKeys();
        UpdateKanaInputKey(userSettings_.japanese.kanaInputKey && JapaneseModeAvailable());
        UpdateQuickRegisterKey(JapaneseModeAvailable());
    }
    userdata::ApplyJapaneseSettings(japanese_, userSettings_, &japaneseLearning_);
    userdata::ApplyMixSettings(mix_, userSettings_, &japaneseLearning_);
    if (englishSpelling_) {
        englishSpelling_->SetVariety(static_cast<EnglishVariety>(std::clamp(userSettings_.mix.englishSpelling, 0, 2)));
    }
    userdata::ApplyEnglishSettings(english_, userSettings_);
    japanesePage_ = userdata::JapanesePageSize(userSettings_);
}

japanese::JapaneseComposer& TextService::Composer() noexcept {
    if (japanese_.IsComposing()) return japanese_;
    if (mix_.IsComposing()) return mix_;
    if (mode_ == InputMode::Mixed) return mix_;
    return japanese_;
}

void TextService::AdviseThreadManagerSinks() {
    if (!threadManager_) return;
    if (threadManagerSinkCookie_ == TF_INVALID_COOKIE) {
        (void)AdviseSink(threadManager_, IID_ITfThreadMgrEventSink,
                         static_cast<ITfThreadMgrEventSink*>(this), threadManagerSinkCookie_);
    }
    if (openCloseSinkCookie_ == TF_INVALID_COOKIE) {
        if (auto compartment = OpenCloseCompartment(threadManager_)) {
            (void)AdviseSink(compartment.Get(), IID_ITfCompartmentEventSink,
                             static_cast<ITfCompartmentEventSink*>(this), openCloseSinkCookie_);
        }
    }
    if (conversionSinkCookie_ == TF_INVALID_COOKIE) {
        if (auto compartment = ConversionCompartment(threadManager_)) {
            (void)AdviseSink(compartment.Get(), IID_ITfCompartmentEventSink,
                             static_cast<ITfCompartmentEventSink*>(this), conversionSinkCookie_);
        }
    }
    if (profileSinkCookie_ == TF_INVALID_COOKIE) {
        (void)AdviseSink(threadManager_, IID_ITfInputProcessorProfileActivationSink,
                         static_cast<ITfInputProcessorProfileActivationSink*>(this),
                         profileSinkCookie_);
    }

    ComPtr<ITfDocumentMgr> focus;
    ComPtr<ITfContext> top;
    if (SUCCEEDED(threadManager_->GetFocus(focus.Put())) && focus &&
        SUCCEEDED(focus->GetTop(top.Put())) && top) {
        AdviseContextSinks(top.Get());
    }
}

void TextService::UnadviseThreadManagerSinks() {
    UnadviseSink(threadManager_, threadManagerSinkCookie_);
    UnadviseSink(threadManager_, profileSinkCookie_);
    auto compartment = OpenCloseCompartment(threadManager_);
    UnadviseSink(compartment.Get(), openCloseSinkCookie_);
    auto conversion = ConversionCompartment(threadManager_);
    UnadviseSink(conversion.Get(), conversionSinkCookie_);
}

void TextService::AdviseContextSinks(ITfContext* context) {
    if (!context || sinkContext_.Get() == context) return;
    UnadviseContextSinks();
    context->AddRef();
    sinkContext_.Attach(context);
    (void)AdviseSink(context, IID_ITfTextEditSink, static_cast<ITfTextEditSink*>(this),
                     textEditSinkCookie_);
    (void)AdviseSink(context, IID_ITfTextLayoutSink, static_cast<ITfTextLayoutSink*>(this),
                     textLayoutSinkCookie_);
}

void TextService::UnadviseContextSinks() {
    UnadviseSink(sinkContext_.Get(), textEditSinkCookie_);
    UnadviseSink(sinkContext_.Get(), textLayoutSinkCookie_);
    sinkContext_.Reset();
}

void TextService::NoteConversion(std::wstring reading, std::wstring text) {
    constexpr std::size_t kKept = 30;
    if (!userSettings_.keepRecentConversions || privateField_ || reading.empty() || text.empty() || !settingsRepository_) {
        return;
    }
    userdata::RecentConversion conversion;
    conversion.reading = std::move(reading);
    conversion.text = std::move(text);
    conversion.mode = mode_ == InputMode::Mixed ? L"Mix" : L"Japanese";
    conversion.time = static_cast<std::int64_t>(std::time(nullptr));
    pendingRecentConversions_.push_back(std::move(conversion));
    if (pendingRecentConversions_.size() > kKept) {
        pendingRecentConversions_.erase(pendingRecentConversions_.begin(),
                                        pendingRecentConversions_.begin() +
                                            static_cast<std::ptrdiff_t>(pendingRecentConversions_.size() - kKept));
    }
}

void TextService::FlushPendingConversions() {
    constexpr std::size_t kKept = 30;
    if (pendingRecentConversions_.empty() || !settingsRepository_) {
        pendingRecentConversions_.clear();
        return;
    }
    for (const auto& conversion : pendingRecentConversions_) {
        (void)settingsRepository_->AddRecentConversion(conversion, kKept);
    }
    pendingRecentConversions_.clear();
}

void TextService::OpenSettings() { RunApp(L"--settings"); }

void TextService::RunApp(const wchar_t* arguments) {
    wchar_t modulePath[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_moduleInstance, modulePath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        Trace(L"RunApp could not resolve the TSF module path");
        return;
    }
    // TEKITO.exe sits beside the DLL, both installed and in a build folder.
    const auto app = std::filesystem::path(modulePath, modulePath + length).parent_path() / L"TEKITO.exe";
    const auto result = ShellExecuteW(nullptr, L"open", app.c_str(), arguments, app.parent_path().c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        Trace(L"RunApp ShellExecute failed");
    }
}

void TextService::ShowCompanion(bool on) {
    // Kept as the companion reads it; every app reads the settings again.
    userdata::UserSettings latest = userSettings_;
    if (settingsRepository_) (void)settingsRepository_->LoadSettings(latest);
    if (!latest.desktopCompanion) return;
    latest.companionShown = on;
    constexpr const char* kKeys[] = {"desktop_companion_shown"};
    if (!settingsRepository_ || !settingsRepository_->SaveSettingValues(latest, kKeys)) return;
    userSettings_.companionShown = on;
    if (runtimeMode_) runtimeMode_->NotifySettingsChanged();
    // Started again if it was closed (it runs once only).
    if (on) RunApp(L"--companion");
}

void TextService::RegisterLangBarItem() {
    if (langBarItemMgr_) return;

    ComPtr<ITfLangBarItemMgr> manager;
    if (!threadManager_ ||
        FAILED(threadManager_->QueryInterface(IID_PPV_ARGS(manager.Put())))) {
        Trace(L"RegisterLangBarItem manager query failed");
        return;
    }

    auto* item = new (std::nothrow) ModeLangBarItem(
        g_moduleInstance,
        [this]() { return mode_; },
        [this](InputMode mode) {
            ChangeInputMode(mode);
            ShowModeIndicator(nullptr);
        },
        [this]() { return ToggledMode(); },
        [this]() { return JapaneseModeAvailable(); },
        [this]() { OpenSettings(); },
        [this]() { return userdata::UseJapaneseUi(userSettings_.uiLanguage); },
        [this]() { return MixedModeAvailable(); },
        [this]() { return runtimeMode_ && runtimeMode_->Secret(); },
        [this](bool on) {
            if (runtimeMode_) runtimeMode_->SetSecret(on);
        },
        [this]() { return privateWindowShown_; },
        [this]() { return userSettings_.desktopCompanion; },
        [this]() { return userSettings_.companionShown; },
        [this](bool on) { ShowCompanion(on); },
        [this]() { return userSettings_.taskbarModeText; });
    if (!item) return;

    ComPtr<ModeLangBarItem> ownedItem(item);
    if (FAILED(manager->AddItem(ownedItem.Get()))) {
        Trace(L"RegisterLangBarItem AddItem failed");
        return;
    }

    Trace(L"RegisterLangBarItem AddItem succeeded");
    langBarItemMgr_ = std::move(manager);
    modeLangBarItem_ = std::move(ownedItem);
}

void TextService::UnregisterLangBarItem() {
    if (langBarItemMgr_ && modeLangBarItem_) {
        langBarItemMgr_->RemoveItem(modeLangBarItem_.Get());
    }
    modeLangBarItem_.Reset();
    langBarItemMgr_.Reset();
}

HRESULT TextService::OnSetFocus(BOOL foreground) {
    if (foreground) {
        SyncRuntimeState();
        if (runtimeMode_) runtimeMode_->SetActiveProcess(GetCurrentProcessId());
    }
    if (!foreground) {
        altTap_.reset();
        FinalizeReconstructBoundary();
        FlushPendingConversions();
        candidateWindow_.Hide();
    }
    return S_OK;
}

HRESULT TextService::OnInitDocumentMgr(ITfDocumentMgr*) { return S_OK; }

HRESULT TextService::OnUninitDocumentMgr(ITfDocumentMgr*) { return S_OK; }

HRESULT TextService::OnPushContext(ITfContext*) { return S_OK; }

HRESULT TextService::OnPopContext(ITfContext* context) {
    if (context && context == sinkContext_.Get()) UnadviseContextSinks();
    // The context the composition is in goes away: nothing more can be
    // written there, and the typing and its list go with it.
    if (context && context == compositionContext_) {
        if (composition_) {
            composition_->Release();
            composition_ = nullptr;
        }
        compositionContext_->Release();
        compositionContext_ = nullptr;
        compositionText_.clear();
        hasCandidateAnchor_ = false;
        verticalWriting_ = false;
        candidateWindow_.Hide();
        english_.Reset();
        ForEachComposer([](auto& composer) { composer.Clear(); });
    }
    return S_OK;
}

HRESULT TextService::OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr*) {
    ForEachComposer([](auto& composer) {
        composer.ForgetCommit();
        composer.ForgetContext();
    });
    FinalizeReconstructBoundary();
    lastJapaneseCommit_.clear();
    altTap_.reset();
    keyResent_.reset();
    // Another field: whether it is private is seen as it is typed in.
    privateField_ = runtimeMode_ && runtimeMode_->Secret();
    if (std::exchange(privateWindowShown_, false) && modeLangBarItem_) modeLangBarItem_->NotifyUpdate();
    typedTail_.clear();
    hasCandidateAnchor_ = false;
    verticalWriting_ = false;
    // Light or dark taskbar: the mode icon follows when focus moves.
    if (modeLangBarItem_) modeLangBarItem_->RefreshTheme();
    ComPtr<ITfContext> top;
    if (focus && SUCCEEDED(focus->GetTop(top.Put())) && top) {
        AdviseContextSinks(top.Get());
    } else {
        UnadviseContextSinks();
    }
    badgeOnNextKey_ = top && !IsReadOnly(top.Get());

    // A word left behind in a document that lost focus is committed as typed.
    if (compositionContext_) {
        ComPtr<ITfDocumentMgr> owner;
        if (FAILED(compositionContext_->GetDocumentMgr(owner.Put())) || owner.Get() != focus) {
            FinishCompositionLater();
        }
    } else {
        candidateWindow_.Hide();
    }
    return S_OK;
}

HRESULT TextService::OnEndEdit(ITfContext* context, TfEditCookie readOnlyCookie,
                               ITfEditRecord* editRecord) {
    if (!composition_ || !editRecord || context != compositionContext_) return S_OK;
    BOOL selectionChanged = FALSE;
    if (FAILED(editRecord->GetSelectionStatus(&selectionChanged)) || !selectionChanged) {
        return S_OK;
    }

    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(readOnlyCookie, TF_DEFAULT_SELECTION, 1, &selection,
                                     &fetched)) ||
        fetched != 1 || !selection.range) {
        return S_OK;
    }
    ComPtr<ITfRange> selectionRange(selection.range);
    ComPtr<ITfRange> compositionRange;
    if (FAILED(composition_->GetRange(compositionRange.Put()))) return S_OK;

    // A click or another edit moved the caret out of the word.
    LONG startOrder = 0;
    LONG endOrder = 0;
    if (SUCCEEDED(selectionRange->CompareStart(readOnlyCookie, compositionRange.Get(),
                                               TF_ANCHOR_START, &startOrder)) &&
        SUCCEEDED(selectionRange->CompareEnd(readOnlyCookie, compositionRange.Get(),
                                             TF_ANCHOR_END, &endOrder)) &&
        (startOrder < 0 || endOrder > 0)) {
        FinishCompositionLater();
    }
    return S_OK;
}

HRESULT TextService::OnLayoutChange(ITfContext* context, TfLayoutCode code, ITfContextView*) {
    if (!context || context != compositionContext_ || !candidateWindow_.IsShown()) return S_OK;
    if (code == TF_LC_DESTROY) {
        candidateWindow_.Hide();
        return S_OK;
    }
    KeyInput input{};
    input.type = KeyInput::Type::Reposition;
    auto* session = new (std::nothrow) KeyEditSession(this, context, input);
    if (!session) return S_OK;
    HRESULT sessionResult = E_FAIL;
    (void)context->RequestEditSession(clientId_, session, TF_ES_ASYNCDONTCARE | TF_ES_READ,
                                      &sessionResult);
    session->Release();
    return S_OK;
}

HRESULT TextService::OnCompositionTerminated(TfEditCookie, ITfComposition* composition) {
    Trace(L"OnCompositionTerminated");
    // An earlier composition ending while another one goes on leaves the
    // one that goes on alone.
    if (composition_ && composition && composition_ != composition) return S_OK;
    if (composition_ == composition) {
        composition_->Release();
        composition_ = nullptr;
        NoteTyped(compositionText_);
        compositionText_.clear();
    }
    if (compositionContext_) {
        compositionContext_->Release();
        compositionContext_ = nullptr;
    }
    candidateWindow_.Hide();
    hasCandidateAnchor_ = false;
    english_.Reset();
    ForEachComposer([](auto& composer) { composer.Clear(); });
    return S_OK;
}

HRESULT TextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** enumInfo) {
    if (!enumInfo) return E_INVALIDARG;
    std::vector<ITfDisplayAttributeInfo*> infos{static_cast<ITfDisplayAttributeInfo*>(this)};
    for (int i = 0; i < kJapaneseUnderlineCount; ++i) {
        if (auto* info = CreateJapaneseUnderline(static_cast<JapaneseUnderline>(i))) infos.push_back(info);
    }
    *enumInfo = new (std::nothrow) DisplayAttributeInfoEnum(infos);
    // The enumerator holds its own references to the underlines made here.
    for (std::size_t i = 1; i < infos.size(); ++i) infos[i]->Release();
    return *enumInfo ? S_OK : E_OUTOFMEMORY;
}

HRESULT TextService::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** info) {
    if (!info) return E_INVALIDARG;
    *info = nullptr;
    if (guid == GUID_TekitoDisplayAttribute) {
        *info = static_cast<ITfDisplayAttributeInfo*>(this);
        AddRef();
        return S_OK;
    }
    for (int i = 0; i < kJapaneseUnderlineCount; ++i) {
        const auto underline = static_cast<JapaneseUnderline>(i);
        if (guid == JapaneseUnderlineGuid(underline)) {
            *info = CreateJapaneseUnderline(underline);
            return *info ? S_OK : E_OUTOFMEMORY;
        }
    }
    return E_INVALIDARG;
}

HRESULT TextService::GetGUID(GUID* guid) {
    if (!guid) return E_INVALIDARG;
    *guid = GUID_TekitoDisplayAttribute;
    return S_OK;
}

HRESULT TextService::GetDescription(BSTR* description) {
    if (!description) return E_INVALIDARG;
    *description = SysAllocString(L"TEKITO composing underline");
    return *description ? S_OK : E_OUTOFMEMORY;
}

HRESULT TextService::GetAttributeInfo(TF_DISPLAYATTRIBUTE* attribute) {
    if (!attribute) return E_INVALIDARG;
    *attribute = {};
    attribute->crText.type = TF_CT_NONE;
    attribute->crBk.type = TF_CT_NONE;
    attribute->lsStyle = TF_LS_DOT;
    attribute->fBoldLine = FALSE;
    attribute->crLine.type = TF_CT_SYSCOLOR;
    attribute->crLine.nIndex = COLOR_WINDOWTEXT;
    attribute->bAttr = TF_ATTR_INPUT;
    return S_OK;
}

HRESULT TextService::SetAttributeInfo(const TF_DISPLAYATTRIBUTE*) {
    return E_NOTIMPL;
}

HRESULT TextService::Reset() {
    return S_OK;
}

}  // namespace tekito::tsf
