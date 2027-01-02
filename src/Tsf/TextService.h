#pragma once

#include "English/ConversionEngine.h"
#include "English/EnglishSpelling.h"
#include "Modes/Auto/EnglishTyping.h"
#include "Modes/Mix/MixComposer.h"
#include "English/UserLearning.h"
#include "Japanese/Learning/ReconstructLearner.h"
#include "Keys/Keymap.h"
#include "Tsf/CandidateListElement.h"
#include "Tsf/CandidateWindow.h"
#include "Tsf/CatSounds.h"
#include "Tsf/ComPtr.h"
#include "Tsf/DisplayAttributes.h"
#include "Tsf/EditSession.h"
#include "Tsf/TekitoGuids.h"
#include "Tsf/ModeLangBarItem.h"
#include "Settings/ModeSettings.h"
#include "UserData/UserDataRepository.h"
#include "UserData/RuntimeModeState.h"
#include "UserData/LiveWords.h"

#include <ctfutb.h>
#include <msctf.h>
#include <windows.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace tekito::japanese {
enum class MeaningLanguage;
}  // namespace tekito::japanese

namespace tekito::tsf {

// TEKITO's text input processor. Its code is split by area:
//   TextService.cpp             COM, activation, settings, sinks
//   TextServiceModes.cpp        profiles, the mode, the mode keys and their keymap
//   TextServiceKeys.cpp         which keys it takes, the key edit session
//   TextServiceEnglish.cpp      English input and words looked at again
//   TextServiceJapanese.cpp     Japanese and Mix input
//   TextServiceComposition.cpp  the composition in the document
//   TextServiceCandidates.cpp   the candidate list and the mode badge
//   TextServiceShared.h         helpers those files share
class TextService final : public ITfTextInputProcessorEx,
                          public ITfKeyEventSink,
                          public ITfCompositionSink,
                          public ITfDisplayAttributeProvider,
                          public ITfDisplayAttributeInfo,
                          public ITfThreadMgrEventSink,
                          public ITfTextEditSink,
                          public ITfTextLayoutSink,
                          public ITfCompartmentEventSink,
                          public ITfInputProcessorProfileActivationSink {
public:
    TextService();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* threadManager, TfClientId clientId) override;
    HRESULT STDMETHODCALLTYPE Deactivate() override;
    HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr* threadManager, TfClientId clientId,
                                         DWORD flags) override;

    HRESULT STDMETHODCALLTYPE OnSetFocus(BOOL foreground) override;
    HRESULT STDMETHODCALLTYPE OnTestKeyDown(ITfContext* context, WPARAM wParam, LPARAM lParam,
                                            BOOL* eaten) override;
    HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* context, WPARAM wParam, LPARAM lParam,
                                        BOOL* eaten) override;
    HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext* context, WPARAM wParam, LPARAM lParam,
                                          BOOL* eaten) override;
    HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext* context, WPARAM wParam, LPARAM lParam,
                                      BOOL* eaten) override;
    HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext* context, REFGUID guid,
                                              BOOL* eaten) override;
    HRESULT STDMETHODCALLTYPE OnCompositionTerminated(TfEditCookie editCookie,
                                                      ITfComposition* composition) override;
    HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** enumInfo) override;
    HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(REFGUID guid,
                                                      ITfDisplayAttributeInfo** info) override;
    HRESULT STDMETHODCALLTYPE GetGUID(GUID* guid) override;
    HRESULT STDMETHODCALLTYPE GetDescription(BSTR* description) override;
    HRESULT STDMETHODCALLTYPE GetAttributeInfo(TF_DISPLAYATTRIBUTE* attribute) override;
    HRESULT STDMETHODCALLTYPE SetAttributeInfo(const TF_DISPLAYATTRIBUTE* attribute) override;
    HRESULT STDMETHODCALLTYPE Reset() override;

    // ITfThreadMgrEventSink
    HRESULT STDMETHODCALLTYPE OnInitDocumentMgr(ITfDocumentMgr* documentManager) override;
    HRESULT STDMETHODCALLTYPE OnUninitDocumentMgr(ITfDocumentMgr* documentManager) override;
    HRESULT STDMETHODCALLTYPE OnSetFocus(ITfDocumentMgr* focus,
                                         ITfDocumentMgr* previousFocus) override;
    HRESULT STDMETHODCALLTYPE OnPushContext(ITfContext* context) override;
    HRESULT STDMETHODCALLTYPE OnPopContext(ITfContext* context) override;

    // ITfTextEditSink
    HRESULT STDMETHODCALLTYPE OnEndEdit(ITfContext* context, TfEditCookie readOnlyCookie,
                                        ITfEditRecord* editRecord) override;

    // ITfTextLayoutSink
    HRESULT STDMETHODCALLTYPE OnLayoutChange(ITfContext* context, TfLayoutCode code,
                                             ITfContextView* view) override;

    // ITfCompartmentEventSink
    HRESULT STDMETHODCALLTYPE OnChange(REFGUID compartment) override;

    // ITfInputProcessorProfileActivationSink: switching between TEKITO's
    // English and Japanese profiles does not always reactivate the service.
    HRESULT STDMETHODCALLTYPE OnActivated(DWORD profileType, LANGID langid, REFCLSID clsid,
                                          REFGUID category, REFGUID profile, HKL layout,
                                          DWORD flags) override;

    HRESULT HandleKeyInEditSession(ITfContext* context, TfEditCookie editCookie,
                                   const KeyInput& input);
    HRESULT HandleKeyInEditSessionCore(ITfContext* context, TfEditCookie editCookie,
                                       const KeyInput& input);

private:
    ~TextService();

    bool TranslateKey(WPARAM wParam, LPARAM lParam, KeyInput& input);
    // The English typing keys, whatever the mode (EnglishTyping::TranslateKey).
    bool TranslateEnglishKey(WPARAM wParam, KeyInput& input);
    // A SpecialEnd key stays one only when the text before the caret, with
    // it, ends in a spelling or sum; otherwise it becomes the key it would
    // have been. False: the key goes on to the application untouched.
    bool ResolveSpecialKey(ITfContext* context, KeyInput& input);
    // English typing's document: the edit session's context
    // (TextServiceEnglish.cpp).
    class EnglishEdit;
    // Starts the composition over the `count` characters before the caret.
    HRESULT StartCompositionBefore(ITfContext* context, TfEditCookie editCookie, std::size_t count);
    // Japanese mode: Shift+letter with nothing typed starts an English word
    // that works like English Auto (TextServiceJapanese.cpp).
    bool TranslateEnglishSegmentKey(WPARAM wParam, KeyInput& input);
    HRESULT HandleEnglishSegmentEnd(ITfContext* context, TfEditCookie editCookie, const KeyInput& input);
    void EndEnglishSegment();
    bool EnsureEngine();
    HRESULT EnsureComposition(ITfContext* context, TfEditCookie editCookie);
    HRESULT ReplaceComposition(ITfContext* context, TfEditCookie editCookie,
                               const std::wstring& text);
    HRESULT ApplyDisplayAttribute(ITfContext* context, TfEditCookie editCookie, ITfRange* range,
                                  REFGUID attribute = GUID_TekitoDisplayAttribute);
    HRESULT EndComposition(TfEditCookie editCookie);
    // Whether the caret is in the composition (or that cannot be told): a
    // caret the user put elsewhere (a click) is not moved back to it.
    bool CaretInComposition(ITfContext* context, TfEditCookie editCookie) const;
    // Takes the display attribute off the composition's text.
    void ClearCompositionUnderline(TfEditCookie editCookie);
    HRESULT InsertAtSelection(ITfContext* context, TfEditCookie editCookie,
                              const std::wstring& text);
    // The English candidate list; whether it is shown (Settings may turn it off).
    bool ShowCandidates(ITfContext* context, TfEditCookie editCookie);
    RECT GetCandidateAnchor(ITfContext* context, TfEditCookie editCookie, bool* resolved = nullptr) const;
    // The caret (or the selection) outside a composition, the composition
    // inside one.
    RECT CaretAnchor(ITfContext* context, TfEditCookie editCookie) const;
    void RefreshVerticalWriting(ITfContext* context, TfEditCookie editCookie);
    // After the user switched modes: the new mode by the caret, if Settings
    // shows it. `context` may be null (the taskbar button).
    void ShowModeIndicator(ITfContext* context);
    void ShowModeBadge(const RECT& caret);
    HRESULT RequestKeyEditSession(ITfContext* context, const KeyInput& input);
    // A key that ends the word and goes on to the application: in an older
    // edit control TSF only bridges to (CUAS), the key would reach it before
    // the word, so the key is held back and sent again after it. Whether it
    // was.
    bool SendKeyAfterWord(ITfContext* context, WPARAM wParam, LPARAM lParam);
    void OnCandidateSelected(std::size_t index);
    void SyncRuntimeState();
    void SetInputMode(InputMode mode);
    // Switches the mode for every TEKITO client (shared runtime state).
    void ChangeInputMode(InputMode mode);
    void FinishCompositionLater();
    void AdviseThreadManagerSinks();
    void UnadviseThreadManagerSinks();
    void AdviseContextSinks(ITfContext* context);
    void UnadviseContextSinks();
    // The mode keys with Ctrl or Alt, preserved with TSF (they reach a text
    // service no other way), each under one of kModeKeyGuids; none when off.
    struct PreservedKey {
        keys::KeyChord chord;
        TF_PRESERVEDKEY key{};
        friend bool operator==(const PreservedKey& a, const PreservedKey& b) noexcept {
            return a.chord == b.chord && a.key.uVKey == b.key.uVKey && a.key.uModifiers == b.key.uModifiers;
        }
    };
    void UpdatePreservedKeys(bool on = true);
    std::vector<PreservedKey> preservedKeys_;
    // Alt+カタカナひらがな turns かな入力 on or off, as in Microsoft IME
    // (UserSettings::japaneseKanaInputKey).
    void UpdateKanaInputKey(bool on);
    void ToggleKanaInput(ITfContext* context);
    bool kanaInputKeyPreserved_{false};
    // Ctrl+F7: open quick word registration with selected text.
    void UpdateQuickRegisterKey(bool on);
    void OpenQuickRegister(ITfContext* context);
    bool quickRegisterKeyPreserved_{false};
    // Mirrors the mode in the open/close compartment, and in the Japanese
    // profile also in the conversion-mode compartment.
    void SyncModeCompartments();
    void ApplySettings();

    // The mode keys (TextServiceModes.cpp).
    struct ModeKey {
        InputMode mode{InputMode::Direct};
        bool setsInputForm{false};
        japanese::KanaForm inputForm{japanese::KanaForm::Hiragana};
        // Taken without doing anything (Hankaku/Zenkaku when it is not the
        // switch key).
        bool ignored{false};
    };
    // The keymap for the keyboard in use, with the user's changes; whether
    // it has an Alt pressed alone.
    void RebuildKeymap();
    bool altKeys_{false};
    // A key that switches modes: its row's operation in the states that
    // hold now (Hankaku/Zenkaku without one is taken and does nothing).
    bool TranslateModeKey(WPARAM wParam, ModeKey& key) const;
    // What `chord` does to the mode now; nothing when it is not a mode key.
    std::optional<ModeKey> ModeKeyFor(keys::KeyChord chord) const;
    std::optional<ModeKey> ModifierTapModeKey(keys::Key exact) const;
    ModeKey ModeKeyOf(keys::Operation operation, std::wstring_view argument) const;
    // TSF does not pass standalone modifier taps to text services: a keyboard
    // hook on this thread (the application's own) sees them while a modifier
    // pressed alone (Alt, Shift, Ctrl) has a row in the keymap.
    void UpdateAltHook(bool on);
    // A key the hook saw (its virtual key and flags, as the keyboard hook gives
    // them): whether it is taken from the application (Alt let go after a
    // tap, so that no menu opens).
    bool OnAltHookKey(WPARAM key, LPARAM flags);
    static LRESULT CALLBACK AltHookProc(int code, WPARAM wParam, LPARAM lParam);
    static void CALLBACK OnAltTapTimer(HWND, UINT, UINT_PTR id, DWORD);
    HHOOK altHook_{nullptr};
    // Standalone modifier pressed, alone so far.
    std::optional<keys::Key> altTap_;
    ULONGLONG altDownAt_{0};
    // A modifier tap to switch with once the hook has returned.
    std::optional<keys::Key> altTapped_;
    UINT_PTR altTimer_{0};
    void ApplyModeKey(ITfContext* context, const ModeKey& key);
    // The mode the switch key (and a click on the mode button) goes to.
    InputMode ToggledMode() const noexcept;
    // Whether Japanese is a mode here: the Japanese profile, with Japanese
    // input turned on in Settings.
    bool JapaneseModeAvailable() const noexcept { return japaneseProfile_ && userSettings_.japanese.enabled; }
    // Whether Mixed is a mode here: Japanese, with mixed typing on in Settings.
    bool MixedModeAvailable() const noexcept { return japaneseProfile_ && userSettings_.mix.enabled; }
    // Japanese is typed in some mode here (Japanese or Mix).
    bool JapaneseTypingAvailable() const noexcept { return JapaneseModeAvailable() || MixedModeAvailable(); }
    // `mode`, or the one that stands in for it when it is off (Japanese and
    // Mix for each other, then Auto).
    InputMode AvailableMode(InputMode mode) const noexcept;
    SpecialConversionOptions SpecialOptions() const noexcept { return userdata::SpecialOptionsFor(userSettings_); }
    bool TranslateJapaneseKey(WPARAM wParam, LPARAM lParam, KeyInput& input);
    HRESULT HandleJapaneseKey(ITfContext* context, TfEditCookie editCookie, const KeyInput& input);
    // Puts committed Japanese `text` in place of the composition and ends it.
    HRESULT WriteJapaneseCommit(ITfContext* context, TfEditCookie editCookie, const std::wstring& text);
    HRESULT ShowJapanesePreedit(ITfContext* context, TfEditCookie editCookie);
    // Live conversion: once typing pauses, what is shown is converted again
    // as Enter would convert it.
    // Shows the text again when it changes by itself (display delays).
    void ScheduleJapaneseRedisplay();
    void StopJapaneseRedisplay();
    static void CALLBACK OnJapaneseRedisplayTimer(HWND, UINT, UINT_PTR id, DWORD);
    UINT_PTR redisplayTimer_{0};
    void ScheduleJapaneseRefine();
    void CancelJapaneseRefine();
    static void CALLBACK OnJapaneseRefineTimer(HWND, UINT, UINT_PTR id, DWORD);
    // While the AI's answer to the conversion shown is to come, a timer
    // looks for it, and applies it when it came.
    void WatchAiAnswer();
    void StopWatchingAiAnswer();
    static void CALLBACK OnAiAnswerTimer(HWND, UINT, UINT_PTR id, DWORD);
    // The composition text as the composer's segments, each underlined by
    // what it is.
    HRESULT ReplaceJapaneseComposition(ITfContext* context, TfEditCookie editCookie);
    void ShowJapaneseCandidates(ITfContext* context, TfEditCookie editCookie);
    // Before new Japanese typing: the composer goes on from what it
    // committed last only when the caret is still right after that text.
    void CheckJapaneseContext(ITfContext* context, TfEditCookie editCookie);
    // Mix: removes the space right before the composition (or the caret),
    // the one English was committed with, when it is there.
    void TakeBackSpaceBefore(ITfContext* context, TfEditCookie editCookie);
    // Puts `typed` in place of `shown` right before the caret, when it is there,
    // collapsing the selection to the end of `typed`. Returns true on replacement.
    bool ReplaceBeforeCaret(ITfContext* context, TfEditCookie editCookie, const std::wstring& shown,
                            const std::wstring& typed);
    // Puts `text` in place of `shown` right before the composition, when it
    // is there; whether it was.
    bool ReplaceBeforeComposition(TfEditCookie editCookie, const std::wstring& shown, const std::wstring& text);
    // Inserts `open` and `close` at the selection with the caret between.
    HRESULT InsertPairAtSelection(ITfContext* context, TfEditCookie editCookie, const std::wstring& open,
                                  const std::wstring& close);
    // After a commit: the caret past the closing bracket of the pair just
    // put in, when it is right before it (Japanese and Mix).
    void StepOutOfPair(ITfContext* context, TfEditCookie editCookie);
    // Backspace with the caret between the pair InsertPairAtSelection just
    // put in, nothing between them: whether it is so, and with `drop`, both
    // brackets taken out (in every typing mode).
    bool EmptyPairBackspace(ITfContext* context, WPARAM key, bool drop);
    // The closing bracket InsertPairAtSelection put in last, and its text and
    // its opening bracket's. Forgotten when the caret is moved by a key.
    ComPtr<ITfRange> pairClose_;
    std::wstring pairCloseText_;
    std::wstring pairOpenText_;
    // The text before the composition, or before the caret without one.
    std::wstring CommitContext(ITfContext* context, TfEditCookie editCookie) const;
    // Ctrl+Backspace right after a Japanese commit: the text back in the composition.
    HRESULT UndoJapaneseCommit(ITfContext* context, TfEditCookie editCookie);
    // Henkan with nothing typed: the selection (or the text just committed) converted again.
    HRESULT ReconvertJapanese(ITfContext* context, TfEditCookie editCookie);
    // What the candidate means, for the pane beside the list; empty when
    // meanings are off or unknown.
    // The language meanings are shown in (UserSettings::meaningsInUiLanguage).
    [[nodiscard]] japanese::MeaningLanguage MeaningLanguage() const;
    CandidateDetail MeaningFor(std::wstring_view text, std::wstring_view reading = {}) const;
    CandidateDetail SelectedEnglishMeaning() const;
    // Marks the candidates of the page shown that have a meaning (the
    // dictionary sign), when meanings are on.
    void MarkMeanings(std::vector<Candidate>& candidates, std::size_t first, std::size_t count,
                      std::wstring_view reading = {}) const;
    [[nodiscard]] std::vector<Candidate> EnglishRows() const;
    RECT JapaneseCandidateAnchor(ITfContext* context, TfEditCookie editCookie, bool* resolved = nullptr) const;
    HRESULT CommitJapanese(ITfContext* context, TfEditCookie editCookie);
    // The mode shared for the active profile.
    InputMode SharedMode() const noexcept;
    void UpdateActiveProfile();
    // Puts japaneseUserWords_ (and the live words) into the composer's
    // user dictionary.
    void RefreshJapaneseUserWords();
    // The user's dictionaries with the live words, while they are on.
    void ApplyLiveWords();
    void SetJapaneseProfile(bool japanese);
    bool ProcessPassesThrough() const noexcept;
    bool LetsKeyThrough(const KeyInput& input) const noexcept;
    void OpenSettings();
    // TEKITO.exe beside the DLL, with `arguments`.
    void RunApp(const wchar_t* arguments);
    // The desktop companion shown, or put away for now (the mode menu).
    void ShowCompanion(bool on);
    // What was typed and what it became, kept for Settings' list of recent
    // conversions (UserSettings::keepRecentConversions), not from private
    // fields.
    void NoteConversion(std::wstring reading, std::wstring text);
    bool privateField_{false};
    // The mode icon shows typing in a private window, where nothing is learned.
    bool privateWindowShown_{false};
    void RegisterLangBarItem();
    void UnregisterLangBarItem();

    std::atomic<ULONG> refCount_{1};
    ITfThreadMgr* threadManager_{nullptr};
    TfClientId clientId_{TF_CLIENTID_NULL};
    ITfComposition* composition_{nullptr};
    ITfContext* compositionContext_{nullptr};
    DWORD activateFlags_{0};

    // What the composition shows now, and the end of what was typed here
    // since focus or the caret last moved: some applications show TSF only
    // the text since the last composition, so a sentence start is judged
    // from this when nothing before the word can be read.
    std::wstring compositionText_;
    std::wstring typedTail_;
    void NoteTyped(std::wstring_view text);
    void NotePassedKey(WPARAM key);
    // English typing: English Auto, and an English word typed with Shift
    // in Japanese.
    EnglishTyping english_;
    // The English words as stored, and with the live words (what the
    // engine reads).
    UserDictionary storedDictionary_;
    UserDictionary userDictionary_;
    // The words of the user's TSV files, and whether they are in use.
    userdata::LiveWordFiles liveWords_;
    bool liveWordsOn_{false};
    UserLearningStore userLearning_;
    UserLearningProvider userLearningProvider_;
    SocialLearningStore socialLearning_;
    SocialLearningProvider socialLearningProvider_;
    std::unique_ptr<IConversionEngine> candidateEngine_;
    // Mix: English Auto's spelling for English typed among Japanese.
    std::unique_ptr<EnglishSpelling> englishSpelling_;
    // Drops the English engine, and what Mix borrows of it.
    void ResetEngine();
    std::unique_ptr<userdata::IUserDataRepository> settingsRepository_;
    std::unique_ptr<userdata::RuntimeModeState> runtimeMode_;
    userdata::UserSettings userSettings_{};
    // Which key does what (Article 3).
    keys::Keymap keymap_{keys::DefaultKeymap()};
    bool settingsLoaded_{false};
    std::uint32_t runtimeModeGeneration_{0};
    std::uint32_t runtimeSettingsGeneration_{0};
    std::uint32_t runtimeDictionaryGeneration_{0};
    std::uint32_t runtimeLearningGeneration_{0};
    // Atoms of the English underline and the JapaneseUnderline ones
    // (TF_INVALID_GUIDATOM, 0, until registered).
    TfGuidAtom displayAttributeAtoms_[1 + kJapaneseUnderlineCount]{};
    // Focus moved to another document: the first key typed there shows the
    // mode by the caret (UserSettings::modeBadgeOnFocus).
    bool badgeOnNextKey_{false};
    bool processIsElevated_{false};
    bool processPrefersPassThrough_{false};
    bool processExcludedByUser_{false};
    std::wstring processName_;
    DWORD threadManagerSinkCookie_{TF_INVALID_COOKIE};
    DWORD openCloseSinkCookie_{TF_INVALID_COOKIE};
    DWORD conversionSinkCookie_{TF_INVALID_COOKIE};
    DWORD profileSinkCookie_{TF_INVALID_COOKIE};
    ComPtr<ITfContext> sinkContext_;
    DWORD textEditSinkCookie_{TF_INVALID_COOKIE};
    DWORD textLayoutSinkCookie_{TF_INVALID_COOKIE};
    bool updatingCompartments_{false};

    // The mode in effect: Convert or Direct, or Japanese in the ja-JP
    // profile. English typing's state machine holds Convert only while English
    // Auto is on.
    InputMode mode_{InputMode::Convert};
    bool japaneseProfile_{false};
    // Windows closes a ja-JP profile right after it activates; until the
    // first key, compartment changes are answered with TEKITO's own mode
    // rather than followed.
    bool activationSettling_{false};
    // An English word typed with Shift in Japanese is being typed; English
    // typing's state machine runs in Convert meanwhile.
    bool englishSegment_{false};
    // Japanese mode's composer and Mix's, each with its own settings.
    japanese::JapaneseComposer japanese_;
    mix::MixComposer mix_;
    // The composer typing goes to: the one holding a composition (until it
    // is committed, even when the mode changed meanwhile), else the mode's.
    [[nodiscard]] japanese::JapaneseComposer& Composer() noexcept;
    [[nodiscard]] const japanese::JapaneseComposer& Composer() const noexcept {
        return const_cast<TextService*>(this)->Composer();
    }
    // For what follows the document or the user rather than the mode (the
    // text before the caret, the user's words, the kana form).
    template <typename F>
    void ForEachComposer(F&& apply) {
        apply(static_cast<japanese::JapaneseComposer&>(japanese_));
        apply(static_cast<japanese::JapaneseComposer&>(mix_));
    }
    UINT_PTR refineTimer_{0};
    UINT_PTR aiTimer_{0};
    // The key OnTestKeyDown finished the word for and let through (Enter in
    // English), so that it is not handled a second time.
    std::optional<std::pair<WPARAM, LPARAM>> keyFinishedInTest_;
    // That key was held back and sent again after the word (see
    // SendKeyAfterWord); the one sent again goes straight through.
    bool keyFinishedInTestResent_{false};
    std::optional<WPARAM> keyResent_;
    // The text the composer committed last (see CheckJapaneseContext).
    std::wstring lastJapaneseCommit_;
    japanese::JapaneseLearningStore japaneseLearning_;
    japanese::ReconstructLearner reconstructLearner_;
    std::wstring peakJapaneseReading_;
    // Recent conversions buffered in memory on Enter commit and flushed on
    // focus loss / deactivation so Enter never blocks the UI thread on SQLite.
    std::vector<userdata::RecentConversion> pendingRecentConversions_;
    void FlushPendingConversions();
    // The words the user added for Japanese, as stored and as looked up.
    std::vector<japanese::UserWord> japaneseUserWords_;
    japanese::JapaneseUserDictionary japaneseUserDictionary_;
    // Ctrl+Delete hid a word: kept in the user's words as not shown.
    void HideJapaneseWord(const std::wstring& reading, const std::wstring& surface);
    // Silently stores a reconstructed word as an auto-learned contextual entry.
    void LearnJapaneseUserWord(const std::wstring& reading, const std::wstring& surface);
    void FinalizeReconstructBoundary();
    // The postal codes the user added in Settings, if any (reopened with the
    // user's words).
    std::shared_ptr<const japanese::PostalCodes> postalCodes_;
    // Candidates per page of the Japanese list (UserSettings::candidateRows).
    std::size_t japanesePage_{12};
    RECT candidateAnchor_{};
    bool hasCandidateAnchor_{false};
    bool verticalWriting_{false};
    CandidateWindow candidateWindow_;
    CatSounds catSounds_;
    // The list as a TSF UI element, for applications that draw it themselves.
    CandidateListElement* candidateElement_{nullptr};
    ComPtr<ITfLangBarItemMgr> langBarItemMgr_;
    ComPtr<ModeLangBarItem> modeLangBarItem_;
};

}  // namespace tekito::tsf
