#pragma once

#include "Foundation/InputMode.h"

#include <array>
#include <span>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace tekito::userdata {

// Terminals send keys straight to a shell, where word correction does more
// harm than good. TEKITO always stays off in these.
inline constexpr const wchar_t* kBuiltInExcludedApps[] = {
    L"WindowsTerminal.exe", L"OpenConsole.exe", L"conhost.exe",
    L"cmd.exe",             L"powershell.exe",  L"pwsh.exe",
};

// English Auto's own settings.
struct AutoSettings {
    bool correction{true};
    bool commonMisspellings{true};
    bool contextSuggestions{true};
    bool completion{true};
    bool phoneticSuggestions{true};
    int socialExpressionRange{1};
    // Words that often come next, offered while typing one.
    bool nextWordPrediction{true};
    // A word typed twice in a row ("the the"): taking it out is offered as
    // a candidate, never done by itself.
    bool doubledWordCheck{true};
    // The word before looked at again once the next one is typed: the word
    // it was likely meant as is offered as a candidate, never put in by
    // itself (have to urn the: run the).
    bool wordBeforeCheck{true};
    // 0 = either (as typed), 1 = American, 2 = British (tekito::EnglishVariety).
    int spelling{0};
    // A word typed with a capital mid-sentence is put right too
    // (ConversionOptions::capitalizedCorrection); off keeps it as typed.
    bool capitalizedCorrection{false};
    // Space twice after a word ends the sentence with a period.
    bool doubleSpacePeriod{false};
    // Space and punctuation after a word put a correction in (teh: the).
    // Off, the word stays as typed and the correction is a candidate (Space
    // again, or the list): the two are kept to be compared (Article 2,
    // supplement 8).
    bool correctAtBoundary{true};
    // Curly quotes and apostrophes, and "--" as an em dash.
    bool smartPunctuation{false};
    // An opening bracket comes with its closing one, the caret between.
    bool bracketPairs{false};
    // An English sentence typed without spaces (seeyouonmonday) is offered
    // with its spaces (See you on Monday), and Space puts them in when its
    // words are common ones.
    bool spacelessEnglish{true};
    // Letters, digits, symbols and spaces are all output in full-width.
    bool allFullWidth{false};
    // Down arrow while typing a word enters the candidate list (matching Mix
    // and Japanese). Off: Down ends the word and moves the caret in the app,
    // and Tab enters the candidate list.
    bool downSelectsCandidate{true};
};

// What Japanese mode and Mix each have: the same kinds of option, each
// mode with its own values (JapaneseModeSettings, MixSettings).
struct JapaneseOptions {
    // Space outside a composition: 0 = full-width in Japanese and
    // half-width otherwise, 1 = always half-width, 2 = always full-width.
    // Shift+Space writes the other one.
    int spaceWidth{0};
    // The marks for the comma and period keys: 0 = touten and kuten,
    // 1 = full-width comma and period, 2 = comma and kuten, 3 = touten and
    // period (see japanese::PunctuationStyle).
    int punctuation{0};
    // Digits typed: 0 = half-width (123), 1 = full-width (the wide forms),
    // 2 = one digit full-width (３) and longer numbers half-width (15).
    // Converting offers the other one; it follows numberStyle.
    int digitWidth{0};
    // How a number converts first: 1 = half-width, 2 = full-width, 3 = one
    // digit full-width and more half-width, 4 = kanji, 5 = official
    // documents' 1億2,345万 (JapaneseComposer::NumberStyle).
    int numberStyle{1};
    // Rough numbers in kanji: 数10人 is 数十人, 2、3日 is 二、三日.
    bool roughNumbersKanji{true};
    // Kanji candidates may use: 0 = all, 2 = 常用, 3 = 教育
    // (japanese::KanjiRange).
    int kanjiRange{0};
    // With 教育: kanji taught up to this school year (1-6).
    int kanjiGrade{6};
    // With 教育 or 常用: 人名用 kanji too.
    bool kanjiNames{false};
    // Symbols typed (! ? ( )): 0 = full-width, 1 = half-width.
    int symbolWidth{0};
    // Letters typed that stay letters (k, q): 0 = full-width,
    // 1 = half-width. Converting offers the other one.
    int letterWidth{1};
    // Letters, digits, symbols, spaces and half-width katakana are all output
    // in full-width.
    bool allFullWidth{false};
    // How words are written, 1 (more kanji) to 5 (more kana); 3: as official
    // writing does (ください, こと, また).
    int notationLevel{3};
    // Words that start with what is typed, offered while typing.
    bool prediction{true};
    // Shown converted while typing; Space then picks other candidates for
    // the last phrase.
    bool liveConversion{false};
    // Live conversion converts the whole text again, as Enter would, once
    // typing pauses.
    bool liveRefine{true};
    // Converting checks the likeliest sentences as a whole (the
    // japanese-reranker pack) and takes the one that reads best.
    bool sentenceCheck{true};
    // Space may rewrite the reading when keys look like a typing slip
    // (KeyConverter / KanaSlips), then convert; the keys as typed stay a
    // choice. Off: convert as typed; slip readings stay in the list only.
    bool slipAutoApply{true};
    // Kana typed as said convert as the dictionary reads them (とうり: 通り,
    // せんせえ: 先生, わ: the particle は; japanese::ReadingAlternations).
    bool soundReadings{true};
    // The symbol or emoji a reading names on the first page of its list
    // (まる: ○, わらい: 😂); off, with the other symbols at the end.
    bool firstPageSymbol{true};
    // Each list ends with what was typed in every form (kana, half-width
    // katakana, the keys in both widths).
    bool typedForms{true};
    // The list also offers the phrase and the ones after it written another
    // way as a whole (にじがでる: 二次が出る, 虹がでる), after its first.
    bool chunkCandidates{true};
    // The first words' kanji written another way (異体字: 髙橋, 山﨑) after
    // a phrase's words.
    bool kanjiVariants{true};
    // A half-width space between Japanese and an English word when text is
    // committed (今日は GitHub に push した).
    bool englishSpacing{false};
    // An English sentence typed without spaces (seeyouonmonday) is offered
    // with its spaces (See you on Monday), after the keys as typed.
    bool spacelessEnglish{true};
    // Esc steps back one stage at a time (the conversion, the kana, the
    // keys typed, then nothing). Off: Esc goes back to the kana, then drops
    // everything.
    bool escStepsBack{false};
    // The keys typed shown small above the candidates (alone when there are
    // none) while typing.
    bool showTypedKeys{false};
    // Space converts with the last phrase chosen, to put right from the
    // end. Off: the first, as Microsoft IME.
    bool convertFromEnd{false};
    // How long keys show before they turn into kana, and live conversion
    // waits before it shows (milliseconds, 0: at once), counted from the
    // last key; while it waits, the kana that will become kanji are marked
    // in light grey (kanjiMarker).
    int letterDelay{0};
    int kanjiDelay{0};
    bool kanjiMarker{true};
    // Shift+Enter commits the phrases up to the one chosen, the rest
    // staying converted. Off: as Enter.
    bool shiftEnterToFocus{false};
    // Letters typed as if Caps Lock were off.
    bool ignoreCapsLock{true};
    // Digits and marks from the numeric keypad go to the app as typed, in
    // half-width (what is being typed is committed first).
    bool numpadDirect{true};
    // An opening bracket comes with its closing one, the caret between them
    // (「」, ()); typed while typing they go into the text, nothing
    // committed, and the text committed between them puts the caret past the
    // closing one.
    bool bracketPairs{false};
};

// Japanese mode (InputMode::Japanese).
struct JapaneseModeSettings : JapaneseOptions {
    // On when its data is installed. Off, the Japanese profile has only
    // Mix (when on), Auto and Direct.
    bool enabled{true};
    // A word written with a small letter first and a capital inside
    // (iPhone, macOS), typed so, as typed (not いPhone); and after a word
    // with a capital in it as it is written (Zoom, GitHub), kana again
    // (Zoomで).
    bool casedWords{true};
    // かな入力: the keys type the kana printed on a JIS keyboard.
    bool kanaInput{false};
    // Alt+カタカナひらがな turns かな入力 on or off.
    bool kanaInputKey{true};
};

// Mix (InputMode::Mixed): Japanese and English typed in chunks, a Space
// after each, with no switching between them.
struct MixSettings : JapaneseOptions {
    // On, it comes right after Japanese when the switch key goes round.
    bool enabled{false};
    // A vowel typed alone (i) is kana (い) first, not the letter (I).
    bool singleVowelKana{true};
    // Space puts a slip in an English word right (teh: the), as Auto does.
    bool correction{true};
    // Converting a chunk judges the chunks before it again with it (their
    // language, English written as an English sentence writes it, and the
    // Japanese just before read again with it: kinou sake, 昨日酒).
    // Off, a chunk shown stays as shown: the two are kept to be compared
    // (Article 2, supplement 8).
    bool rejudgeSettled{true};
    // Keys that read as either language (take: 竹 or take) are English, and
    // Space puts a space after them; off (Japanese first), Space converts
    // them unless the sentence reads them as English (Article 9).
    bool englishFirst{false};
    // A chunk converted after others offers the sentence checked again as a
    // whole on its list's first page.
    bool sentenceCandidate{true};
    // English spelling: 0 = either (as typed), 1 = American, 2 = British.
    int englishSpelling{0};
    // A word typed twice in an English sentence ("the the"): taking it out
    // is offered as a candidate.
    bool doubledWordCheck{true};
    // With an AI model chosen (UserSettings::aiModel): on Enter, the model
    // chooses among the sentence's ways to be written.
    bool ai{true};
    // The sentence held until Enter has a marker in a light tint of Mix's
    // orange; off, it is underlined in light grey.
    bool settledMarker{false};
    // What is taken as English is underlined in English Auto's blue.
    bool englishUnderline{false};
};

// The user's settings: what all modes share, then each mode's own
// (english: English Auto, japanese: Japanese mode, mix: Mix). Each one is
// defined once in SettingsSchema.cpp, which loads, saves and names them.
struct UserSettings {
    InputMode defaultInputMode{InputMode::Convert};
    InputMode lastInputMode{InputMode::Convert};
    // The mode TEKITO starts in: 0 = the one last used, 1 = Japanese,
    // 2 = Mix, 3 = Auto, 4 = Direct. A mode that is off or not installed
    // falls back as AvailableMode does (Japanese and Mix to Auto in the
    // English profile).
    int startMode{0};
    bool learningEnabled{true};
    int socialPersonalization{1};
    bool candidateWindowEnabled{true};
    // 0 = glass (frosted, with light under the selection), 1 = simple
    // (opaque panel with a flat selection row).
    int candidateWindowStyle{0};
    // The candidate list's size, in percent of the usual (90, 100, 120, 145
    // in Settings).
    int candidateWindowScale{100};
    // Rows in the candidate list: 0 = automatic (English shows 5, then 10
    // once paged; Japanese and Mix 12), or a fixed number from kMinCandidateRows to
    // kMaxCandidateRows (Settings offers 5, 7 and 9; the rest by number).
    // The number keys choose the first nine.
    static constexpr int kMinCandidateRows = 3;
    static constexpr int kMaxCandidateRows = 20;
    int candidateRows{0};
    // Number keys 1-9 choose a candidate while navigating the candidate list
    // (and show 1-9 beside those candidates). Off hides the numbers and leaves
    // digit keys to type digits.
    bool candidateNumberKeys{true};
    // The candidate list shows what the highlighted word means, in a pane
    // beside it (the japanese-slang, japanese-wiktionary, japanese-wordnet
    // and dictionary-display packs).
    bool meaningsEnabled{true};
    // Meanings are in the language Settings is shown in when one is known
    // (an English word in Japanese, a Japanese word in English).
    bool meaningsInUiLanguage{true};
    // Which key does what (Article 3): the preset (keys::PresetKeymap: 0
    // TEKITO's own), the mode keys chosen below over it, then the user's
    // own changes to single keys (keys::WithChanges text), kept in user.db
    // as text (KeymapFor).
    int keyPreset{0};
    std::wstring keyChanges;
    // Key that switches the mode: 0 = none, 1 = the keyboard's own
    // (Hankaku/Zenkaku on a Japanese keyboard, Alt+` on a US one),
    // 2 = Ctrl+Space, 3 = Ctrl+Shift+Space, 4 = customToggleKey.
    int toggleKey{1};
    std::wstring customToggleKey;
    // The physical keyboard: 0 = as Windows reports it, 1 = Japanese (JIS,
    // 106/109 keys), 2 = US (101/102 keys). Decides the switch keys and the
    // layout the English profile uses. See KeyboardLayout.h.
    int keyboardType{0};
    // Alt pressed alone: the left one to English, the right one to
    // Japanese, for keyboards without the Japanese keys. Off by default.
    bool altSwitches{false};
    // Where each Alt goes: 0 = Japanese, 1 = Mix, 2 = Auto, 3 = Direct,
    // 4 = nowhere (that Alt stays the application's).
    int altLeftMode{2};
    int altRightMode{0};
    // The ja-JP profile's mode (Japanese, Mixed, Convert or Direct), and which of
    // Convert and Direct its switch key goes to from Japanese.
    InputMode lastJapaneseProfileMode{InputMode::Japanese};
    InputMode japaneseProfileEnglishMode{InputMode::Convert};
    // After the user switches modes, the new mode's icon shows by the caret
    // for a moment.
    bool modeIndicatorEnabled{true};
    // The word being typed underlined in its mode's colour (Mix orange, Auto
    // blue; Japanese as the text).
    bool modeUnderlineColors{true};
    // The taskbar's mode button shows the mode as text (JA, Mix, EN) in
    // place of its icon.
    bool taskbarModeText{false};
    // The mode shown by the caret on the first key typed after focus moves
    // (with modeIndicatorEnabled).
    bool modeBadgeOnFocus{true};
    // Each app keeps the mode last used in it, instead of following a mode
    // changed in another app.
    bool modePerApp{false};
    // The modes the switch key goes round, in the order Japanese, Mix, Auto,
    // Direct: 1 Japanese, 2 Mix, 4 Auto, 8 Direct (those that are on).
    int switchModes{1 | 2 | 4};
    // The order the switch key goes round them, as the digits 1 Japanese,
    // 2 Mix, 3 Auto, 4 Direct (1234: Japanese, Mix, Auto, Direct).
    int switchOrder{1234};
    // The AI model the sentence check reads with (japanese::AiModel):
    // 0 = the sentence check alone, 1 = the light model, 2 = the strong one.
    // A model not installed counts as 0. One for both modes: it is a
    // download, not a way of typing.
    int aiModel{0};
    // Where the AI model runs (japanese::AiDevice): 0 = automatic (the
    // processor); 1 = the processor; 2 = the GPU; 3 = the NPU.
    int aiDevice{0};
    // Which GPU, when there are several (japanese::GpuId, kept as its bits):
    // 0 = the one with the most memory of its own.
    int aiGpu{0};
    // Nothing is learned from what is typed in a private browser window
    // (a field marked IS_PRIVATE).
    bool noLearningInPrivate{true};
    // Special conversions, in English and Japanese (the special-conversions
    // pack): dates and times for "today" and "kyou", a number's other forms,
    // symbols by reading or ASCII spelling, and the sum for "1+2=".
    bool dateConversion{true};
    bool numberConversion{true};
    bool symbolConversion{true};
    bool calculatorEnabled{true};
    // Settings shows its finer options; off, only what most people change.
    bool advancedSettings{false};
    // Found by searching Settings for them: the accent colour goes round the
    // rainbow (Settings and the candidate list), and each key typed meows.
    bool rainbowAccent{false};
    bool catSounds{false};
    // The companion on the desktop (TEKITO.exe --companion, started with
    // Windows while on).
    bool desktopCompanion{false};
    // While it is on: shown, or put away for now (its own menu and the
    // taskbar mode button's); turning it on shows it.
    bool companionShown{true};
    // Hidden while the app in front types with a keyboard other than
    // TEKITO's.
    bool companionHideElsewhere{true};
    // Dragging leaves it where it is.
    bool companionLocked{false};
    // 0 = the character; 1 = the mode's name as text, in the Windows theme,
    // still.
    int companionLook{0};
    // 0 = small, 1 = medium, 2 = large.
    int companionSize{1};
    // The last Japanese conversions are kept (in user.db, the newest 30,
    // none from private windows) for Settings to list and report.
    bool keepRecentConversions{true};
    // The words of the user's TSV files (UserDataRoot()/live-words), read
    // again as soon as a file changes, offered as candidates in every mode.
    bool liveWords{true};
    // Language of TEKITO's own windows: 0 = the Windows display language,
    // 1 = English, 2 = Japanese. See UiLanguage.h.
    int uiLanguage{0};
    // Executable names (e.g. "code.exe") where TEKITO passes every key
    // through, in addition to the built-in terminal list.
    std::vector<std::wstring> excludedApps;

    AutoSettings english;
    JapaneseModeSettings japanese;
    MixSettings mix;

    [[nodiscard]] static constexpr int ValidCandidateRows(int rows) noexcept {
        return rows >= kMinCandidateRows && rows <= kMaxCandidateRows ? rows : 0;
    }
};

// The options of the typing mode `mode` (Mix's for Mix, Japanese mode's
// otherwise).
[[nodiscard]] inline const JapaneseOptions& OptionsFor(const UserSettings& settings, InputMode mode) noexcept {
    if (mode == InputMode::Mixed) return settings.mix;
    return settings.japanese;
}

// UserSettings::switchOrder holds each of the digits 1-4 once.
[[nodiscard]] inline bool ValidSwitchOrder(int order) noexcept {
    if (order < 1234 || order > 4321) return false;
    int seen = 0;
    for (int i = 0; i < 4; ++i, order /= 10) {
        const int digit = order % 10;
        if (digit < 1 || digit > 4 || (seen & (1 << digit)) != 0) return false;
        seen |= 1 << digit;
    }
    return true;
}

// The modes of UserSettings::switchOrder, first to last, each with its
// UserSettings::switchModes bit.
[[nodiscard]] inline std::array<std::pair<InputMode, int>, 4> SwitchOrderModes(int order) noexcept {
    constexpr std::pair<InputMode, int> kModes[] = {
        {InputMode::Japanese, 1}, {InputMode::Mixed, 2}, {InputMode::Convert, 4}, {InputMode::Direct, 8}};
    if (!ValidSwitchOrder(order)) order = 1234;
    std::array<std::pair<InputMode, int>, 4> modes{};
    for (int i = 3; i >= 0; --i, order /= 10) modes[static_cast<std::size_t>(i)] = kModes[order % 10 - 1];
    return modes;
}

// `mode`, or the one that stands in for it when it is off here: Japanese
// and Mix for each other, then Auto. `japaneseProfile`: TEKITO is the
// Japanese keyboard (where Japanese and Mix can be modes at all).
[[nodiscard]] inline InputMode AvailableMode(const UserSettings& settings, bool japaneseProfile, InputMode mode) noexcept {
    const bool japanese = japaneseProfile && settings.japanese.enabled;
    const bool mixed = japaneseProfile && settings.mix.enabled;
    if (mode == InputMode::Japanese && !japanese) return mixed ? InputMode::Mixed : InputMode::Convert;
    if (mode == InputMode::Mixed && !mixed) return japanese ? InputMode::Japanese : InputMode::Convert;
    return mode;
}

// The mode a switch key goes to from `current`: the next of `round` that
// is on, in its order; with fewer than two, a typing mode and Auto.
// Without Japanese typing, Auto and Direct.
[[nodiscard]] inline InputMode NextRoundMode(const UserSettings& settings, bool japaneseProfile,
                                             std::span<const InputMode> round, InputMode current) noexcept {
    const bool typing = japaneseProfile && (settings.japanese.enabled || settings.mix.enabled);
    if (!typing) return current == InputMode::Convert ? InputMode::Direct : InputMode::Convert;
    std::array<InputMode, 4> on{};
    std::size_t count = 0;
    for (const auto mode : round) {
        if (count < on.size() && AvailableMode(settings, japaneseProfile, mode) == mode) on[count++] = mode;
    }
    if (count < 2) {
        const auto typingMode = AvailableMode(settings, japaneseProfile, InputMode::Japanese);
        return current == typingMode ? InputMode::Convert : typingMode;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (on[i] == current) return i + 1 == count ? on[0] : on[i + 1];
    }
    return on[0];
}

// The mode the switch key goes to from `current`: the round of the modes
// chosen to go round (switchModes), in the order chosen (switchOrder).
[[nodiscard]] inline InputMode NextSwitchMode(const UserSettings& settings, bool japaneseProfile, InputMode current) noexcept {
    std::array<InputMode, 4> round{};
    std::size_t count = 0;
    for (const auto& [mode, bit] : SwitchOrderModes(settings.switchOrder)) {
        if ((settings.switchModes & bit) != 0) round[count++] = mode;
    }
    return NextRoundMode(settings, japaneseProfile, std::span<const InputMode>(round.data(), count), current);
}

// The mode UserSettings::startMode names; `last` for 0.
[[nodiscard]] inline InputMode StartMode(const UserSettings& settings, InputMode last) noexcept {
    switch (settings.startMode) {
    case 1: return InputMode::Japanese;
    case 2: return InputMode::Mixed;
    case 3: return InputMode::Convert;
    case 4: return InputMode::Direct;
    default: return last;
    }
}

}  // namespace tekito::userdata
