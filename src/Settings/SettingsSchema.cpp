#include "Settings/SettingsSchema.h"

#include <algorithm>
#include <optional>

namespace tekito::userdata {
namespace {

// A switch and a number kept in `field`, in `group`.
#define TEKITO_SWITCH(group, stored, name, field, older)                                              \
    Setting{stored, name, SettingGroup::group, true, 0, 1,                                            \
            [](const UserSettings& s) { return s.field ? 1 : 0; },                                    \
            [](UserSettings& s, int value) { s.field = value != 0; }, older}
#define TEKITO_NUMBER(group, stored, name, field, low, high, older)                                   \
    Setting{stored, name, SettingGroup::group, false, low, high,                                      \
            [](const UserSettings& s) { return static_cast<int>(s.field); },                          \
            [](UserSettings& s, int value) { s.field = std::clamp(value, low, high); }, older}
// One of the options Japanese mode and Mix each have (JapaneseOptions):
// its key and name in each, and the keys older versions read it from.
#define TEKITO_BOTH_SWITCH(field, japaneseStored, japaneseName, mixStored, mixName, japaneseOlder, mixOlder) \
    TEKITO_SWITCH(Japanese, japaneseStored, japaneseName, japanese.field, japaneseOlder),                     \
    TEKITO_SWITCH(Mix, mixStored, mixName, mix.field, mixOlder)
#define TEKITO_BOTH_NUMBER(field, low, high, japaneseStored, japaneseName, mixStored, mixName, japaneseOlder, mixOlder) \
    TEKITO_NUMBER(Japanese, japaneseStored, japaneseName, japanese.field, low, high, japaneseOlder),                      \
    TEKITO_NUMBER(Mix, mixStored, mixName, mix.field, low, high, mixOlder)

// The mode user.db keeps as InputMode's number: Direct or Convert.
InputMode EnglishMode(int value) noexcept {
    return value == static_cast<int>(InputMode::Direct) ? InputMode::Direct : InputMode::Convert;
}

const Setting kSettings[] = {
    // All modes'.
    TEKITO_NUMBER(Common, "start_mode", L"startMode", startMode, 0, 4, nullptr),
    Setting{"switch_order", L"switchOrder", SettingGroup::Common, false, 1234, 4321,
            [](const UserSettings& s) { return ValidSwitchOrder(s.switchOrder) ? s.switchOrder : 1234; },
            [](UserSettings& s, int value) { if (ValidSwitchOrder(value)) s.switchOrder = value; }, nullptr},
    TEKITO_NUMBER(Common, "switch_modes", L"switchModes", switchModes, 0, 15, nullptr),
    TEKITO_NUMBER(Common, "key_preset", L"keyPreset", keyPreset, 0, 2, nullptr),
    TEKITO_NUMBER(Common, "toggle_key", L"toggleKey", toggleKey, 0, 4, nullptr),
    TEKITO_NUMBER(Common, "keyboard_type", L"keyboardType", keyboardType, 0, 2, nullptr),
    TEKITO_SWITCH(Common, "alt_switches", L"altSwitches", altSwitches, nullptr),
    TEKITO_NUMBER(Common, "alt_left_mode", L"altLeftMode", altLeftMode, 0, 4, nullptr),
    TEKITO_NUMBER(Common, "alt_right_mode", L"altRightMode", altRightMode, 0, 4, nullptr),
    TEKITO_SWITCH(Common, "mode_indicator_enabled", L"modeIndicatorEnabled", modeIndicatorEnabled, nullptr),
    TEKITO_SWITCH(Common, "mode_underline_colors", L"modeUnderlineColors", modeUnderlineColors, nullptr),
    TEKITO_SWITCH(Common, "taskbar_mode_text", L"taskbarModeText", taskbarModeText, nullptr),
    TEKITO_SWITCH(Common, "mode_badge_on_focus", L"modeBadgeOnFocus", modeBadgeOnFocus, nullptr),
    TEKITO_SWITCH(Common, "mode_per_app", L"modePerApp", modePerApp, nullptr),
    TEKITO_SWITCH(Common, "learning_enabled", L"learningEnabled", learningEnabled, nullptr),
    TEKITO_NUMBER(Common, "social_personalization", L"socialPersonalization", socialPersonalization, 0, 2, nullptr),
    TEKITO_SWITCH(Common, "no_learning_in_private", L"noLearningInPrivate", noLearningInPrivate, nullptr),
    TEKITO_SWITCH(Common, "keep_recent_conversions", L"keepRecentConversions", keepRecentConversions, nullptr),
    TEKITO_SWITCH(Common, "live_words", L"liveWords", liveWords, nullptr),
    TEKITO_SWITCH(Common, "candidate_window_enabled", L"candidateWindowEnabled", candidateWindowEnabled, nullptr),
    TEKITO_NUMBER(Common, "candidate_window_style", L"candidateWindowStyle", candidateWindowStyle, 0, 1, nullptr),
    TEKITO_NUMBER(Common, "candidate_window_scale", L"candidateWindowScale", candidateWindowScale, 50, 200, nullptr),
    Setting{"candidate_rows", L"candidateRows", SettingGroup::Common, false, 0, UserSettings::kMaxCandidateRows,
            [](const UserSettings& s) { return s.candidateRows; },
            [](UserSettings& s, int value) { s.candidateRows = UserSettings::ValidCandidateRows(value); }, nullptr},
    TEKITO_SWITCH(Common, "candidate_number_keys", L"candidateNumberKeys", candidateNumberKeys, nullptr),
    TEKITO_SWITCH(Common, "meanings_enabled", L"meaningsEnabled", meaningsEnabled, nullptr),
    TEKITO_SWITCH(Common, "meanings_in_ui_language", L"meaningsInUiLanguage", meaningsInUiLanguage, nullptr),
    TEKITO_SWITCH(Common, "date_conversion", L"dateConversion", dateConversion, nullptr),
    TEKITO_SWITCH(Common, "number_conversion", L"numberConversion", numberConversion, nullptr),
    TEKITO_SWITCH(Common, "symbol_conversion", L"symbolConversion", symbolConversion, nullptr),
    TEKITO_SWITCH(Common, "calculator_enabled", L"calculatorEnabled", calculatorEnabled, nullptr),
    TEKITO_NUMBER(Common, "japanese_sentence_model", L"aiModel", aiModel, 0, 2, nullptr),
    TEKITO_NUMBER(Common, "japanese_ai_device", L"aiDevice", aiDevice, 0, 3, nullptr),
    Setting{"japanese_ai_gpu", L"aiGpu", SettingGroup::Common, false, 0, 0,
            [](const UserSettings& s) { return s.aiGpu; }, [](UserSettings& s, int value) { s.aiGpu = value; }, nullptr},
    TEKITO_SWITCH(Common, "advanced_settings", L"advancedSettings", advancedSettings, nullptr),
    TEKITO_SWITCH(Common, "rainbow_accent", L"rainbowAccent", rainbowAccent, nullptr),
    TEKITO_SWITCH(Common, "cat_sounds", L"catSounds", catSounds, nullptr),
    TEKITO_SWITCH(Common, "desktop_companion", L"desktopCompanion", desktopCompanion, nullptr),
    TEKITO_SWITCH(Common, "desktop_companion_shown", nullptr, companionShown, nullptr),
    TEKITO_SWITCH(Common, "desktop_companion_hide_elsewhere", L"companionHideElsewhere", companionHideElsewhere, nullptr),
    TEKITO_SWITCH(Common, "desktop_companion_locked", L"companionLocked", companionLocked, nullptr),
    TEKITO_NUMBER(Common, "desktop_companion_look", L"companionLook", companionLook, 0, 1, nullptr),
    TEKITO_NUMBER(Common, "desktop_companion_size", L"companionSize", companionSize, 0, 2, nullptr),
    TEKITO_NUMBER(Common, "ui_language", L"uiLanguage", uiLanguage, 0, 2, nullptr),
    // Kept by TEKITO itself: the modes last used.
    Setting{"default_input_mode", nullptr, SettingGroup::Common, false, 0, 0,
            [](const UserSettings& s) { return static_cast<int>(s.defaultInputMode); },
            [](UserSettings& s, int value) { s.defaultInputMode = EnglishMode(value); }, nullptr},
    Setting{"last_input_mode", nullptr, SettingGroup::Common, false, 0, 0,
            [](const UserSettings& s) { return static_cast<int>(s.lastInputMode); },
            [](UserSettings& s, int value) { s.lastInputMode = EnglishMode(value); }, nullptr},
    Setting{"last_japanese_profile_mode", nullptr, SettingGroup::Common, false, 0, 0,
            [](const UserSettings& s) { return static_cast<int>(s.lastJapaneseProfileMode); },
            [](UserSettings& s, int value) {
                s.lastJapaneseProfileMode = value == static_cast<int>(InputMode::Direct)    ? InputMode::Direct
                                            : value == static_cast<int>(InputMode::Convert) ? InputMode::Convert
                                            : value == static_cast<int>(InputMode::Mixed)   ? InputMode::Mixed
                                                                                            : InputMode::Japanese;
            }, nullptr},
    Setting{"japanese_profile_english_mode", nullptr, SettingGroup::Common, false, 0, 0,
            [](const UserSettings& s) { return static_cast<int>(EnglishMode(static_cast<int>(s.japaneseProfileEnglishMode))); },
            [](UserSettings& s, int value) { s.japaneseProfileEnglishMode = EnglishMode(value); }, nullptr},

    // English Auto's.
    TEKITO_SWITCH(Auto, "correction_enabled", L"correctionEnabled", english.correction, nullptr),
    TEKITO_SWITCH(Auto, "capitalized_correction", L"capitalizedCorrection", english.capitalizedCorrection, nullptr),
    TEKITO_SWITCH(Auto, "common_misspellings_enabled", L"commonMisspellingsEnabled", english.commonMisspellings, nullptr),
    TEKITO_SWITCH(Auto, "context_suggestions_enabled", L"contextSuggestionsEnabled", english.contextSuggestions, nullptr),
    TEKITO_SWITCH(Auto, "completion_enabled", L"completionEnabled", english.completion, nullptr),
    TEKITO_SWITCH(Auto, "japanese_phonetic_suggestions_enabled", L"japanesePhoneticSuggestionsEnabled",
                  english.phoneticSuggestions, nullptr),
    TEKITO_NUMBER(Auto, "social_expression_range", L"socialExpressionRange", english.socialExpressionRange, 0, 4, nullptr),
    TEKITO_SWITCH(Auto, "next_word_prediction", L"nextWordPrediction", english.nextWordPrediction, nullptr),
    TEKITO_SWITCH(Auto, "doubled_word_check", L"doubledWordCheck", english.doubledWordCheck, nullptr),
    TEKITO_SWITCH(Auto, "word_before_check", L"wordBeforeCheck", english.wordBeforeCheck, nullptr),
    TEKITO_NUMBER(Auto, "english_spelling", L"englishSpelling", english.spelling, 0, 2, nullptr),
    TEKITO_SWITCH(Auto, "double_space_period", L"doubleSpacePeriod", english.doubleSpacePeriod, nullptr),
    TEKITO_SWITCH(Auto, "correct_at_boundary", L"correctAtBoundary", english.correctAtBoundary, nullptr),
    TEKITO_SWITCH(Auto, "smart_punctuation", L"smartPunctuation", english.smartPunctuation, nullptr),
    TEKITO_SWITCH(Auto, "bracket_pairs", L"bracketPairs", english.bracketPairs, nullptr),
    TEKITO_SWITCH(Auto, "spaceless_english", L"spacelessEnglish", english.spacelessEnglish, nullptr),
    TEKITO_SWITCH(Auto, "english_all_full_width", L"englishAllFullWidth", english.allFullWidth, nullptr),
    TEKITO_SWITCH(Auto, "english_down_selects_candidate", L"englishDownSelectsCandidate",
                  english.downSelectsCandidate, nullptr),

    // Japanese mode's own.
    TEKITO_SWITCH(Japanese, "japanese_enabled", L"japaneseEnabled", japanese.enabled, nullptr),
    TEKITO_SWITCH(Japanese, "japanese_cased_words", L"japaneseCasedWords", japanese.casedWords, nullptr),
    TEKITO_SWITCH(Japanese, "japanese_kana_input", L"japaneseKanaInput", japanese.kanaInput, nullptr),
    TEKITO_SWITCH(Japanese, "japanese_kana_input_key", L"japaneseKanaInputKey", japanese.kanaInputKey, nullptr),

    // Mix's own.
    TEKITO_SWITCH(Mix, "mixed_typing_enabled", L"mixedTypingEnabled", mix.enabled, nullptr),
    TEKITO_SWITCH(Mix, "mix_single_vowel_kana", L"mixSingleVowelKana", mix.singleVowelKana, nullptr),
    TEKITO_SWITCH(Mix, "mix_correction", L"mixCorrection", mix.correction, nullptr),
    TEKITO_SWITCH(Mix, "mix_rejudge_settled", L"mixRejudgeSettled", mix.rejudgeSettled, nullptr),
    TEKITO_SWITCH(Mix, "mix_english_first", L"mixEnglishFirst", mix.englishFirst, nullptr),
    TEKITO_SWITCH(Mix, "mix_sentence_candidate", L"mixSentenceCandidate", mix.sentenceCandidate, nullptr),
    TEKITO_NUMBER(Mix, "mix_english_spelling", L"mixEnglishSpelling", mix.englishSpelling, 0, 2, "english_spelling"),
    TEKITO_SWITCH(Mix, "mix_doubled_word_check", L"mixDoubledWordCheck", mix.doubledWordCheck, "doubled_word_check"),
    TEKITO_SWITCH(Mix, "mix_ai", L"mixAi", mix.ai, nullptr),
    TEKITO_SWITCH(Mix, "mix_settled_marker", L"mixSettledMarker", mix.settledMarker, nullptr),
    TEKITO_SWITCH(Mix, "mix_english_underline", L"mixEnglishUnderline", mix.englishUnderline, nullptr),

    // What Japanese mode and Mix each have. Mix's took Japanese mode's
    // until it had its own; what both shared has a key in each now.
    TEKITO_BOTH_NUMBER(spaceWidth, 0, 2, "japanese_space_width", L"japaneseSpaceWidth", "mix_space_width", L"mixSpaceWidth",
                       nullptr, "japanese_space_width"),
    TEKITO_BOTH_NUMBER(punctuation, 0, 3, "japanese_punctuation", L"japanesePunctuation", "mix_punctuation", L"mixPunctuation",
                       nullptr, "japanese_punctuation"),
    TEKITO_BOTH_NUMBER(digitWidth, 0, 2, "japanese_digit_width", L"japaneseDigitWidth", "mix_digit_width", L"mixDigitWidth",
                       nullptr, "japanese_digit_width"),
    TEKITO_BOTH_NUMBER(numberStyle, 1, 5, "japanese_number_style", L"japaneseNumberStyle", "mix_number_style", L"mixNumberStyle",
                       nullptr, "japanese_number_style"),
    TEKITO_BOTH_SWITCH(roughNumbersKanji, "japanese_rough_numbers_kanji", L"japaneseRoughNumbersKanji",
                       "mix_rough_numbers_kanji", L"mixRoughNumbersKanji", nullptr, "japanese_rough_numbers_kanji"),
    TEKITO_BOTH_NUMBER(kanjiRange, 0, 3, "japanese_kanji_range", L"japaneseKanjiRange", "mix_kanji_range", L"mixKanjiRange",
                       nullptr, "japanese_kanji_range"),
    TEKITO_BOTH_NUMBER(kanjiGrade, 1, 6, "japanese_kanji_grade", L"japaneseKanjiGrade", "mix_kanji_grade", L"mixKanjiGrade",
                       nullptr, "japanese_kanji_grade"),
    TEKITO_BOTH_SWITCH(kanjiNames, "japanese_kanji_names", L"japaneseKanjiNames", "mix_kanji_names", L"mixKanjiNames",
                       nullptr, "japanese_kanji_names"),
    TEKITO_BOTH_NUMBER(symbolWidth, 0, 1, "japanese_symbol_width", L"japaneseSymbolWidth", "mix_symbol_width", L"mixSymbolWidth",
                       nullptr, "japanese_symbol_width"),
    TEKITO_BOTH_NUMBER(letterWidth, 0, 1, "japanese_letter_width", L"japaneseLetterWidth", "mix_letter_width", L"mixLetterWidth",
                       nullptr, "japanese_letter_width"),
    TEKITO_BOTH_SWITCH(allFullWidth, "japanese_all_full_width", L"japaneseAllFullWidth", "mix_all_full_width",
                       L"mixAllFullWidth", nullptr, nullptr),
    TEKITO_BOTH_NUMBER(notationLevel, 1, 5, "japanese_notation_level", L"japaneseNotationLevel", "mix_notation_level",
                       L"mixNotationLevel", nullptr, "japanese_notation_level"),
    TEKITO_BOTH_SWITCH(prediction, "japanese_prediction_enabled", L"japanesePredictionEnabled", "mix_prediction",
                       L"mixPredictionEnabled", nullptr, nullptr),
    TEKITO_BOTH_SWITCH(liveConversion, "japanese_live_conversion", L"japaneseLiveConversion", "mix_live_conversion",
                       L"mixLiveConversion", nullptr, nullptr),
    TEKITO_BOTH_SWITCH(liveRefine, "japanese_live_refine", L"japaneseLiveRefine", "mix_live_refine", L"mixLiveRefine",
                       nullptr, "japanese_live_refine"),
    TEKITO_BOTH_SWITCH(sentenceCheck, "japanese_sentence_check", L"japaneseSentenceCheck", "mix_sentence_check",
                       L"mixSentenceCheck", nullptr, "japanese_sentence_check"),
    TEKITO_BOTH_SWITCH(slipAutoApply, "japanese_slip_auto_apply", L"japaneseSlipAutoApply", "mix_slip_auto_apply",
                       L"mixSlipAutoApply", nullptr, "japanese_slip_auto_apply"),
    TEKITO_BOTH_SWITCH(soundReadings, "japanese_sound_readings", L"japaneseSoundReadings", "mix_sound_readings",
                       L"mixSoundReadings", nullptr, "japanese_sound_readings"),
    TEKITO_BOTH_SWITCH(firstPageSymbol, "japanese_first_page_symbol", L"japaneseFirstPageSymbol", "mix_first_page_symbol",
                       L"mixFirstPageSymbol", nullptr, nullptr),
    TEKITO_BOTH_SWITCH(typedForms, "japanese_typed_forms", L"japaneseTypedForms", "mix_typed_forms", L"mixTypedForms",
                       nullptr, "japanese_typed_forms"),
    TEKITO_BOTH_SWITCH(chunkCandidates, "japanese_chunk_candidates", L"japaneseChunkCandidates", "mix_chunk_candidates",
                       L"mixChunkCandidates", nullptr, "japanese_chunk_candidates"),
    TEKITO_BOTH_SWITCH(kanjiVariants, "japanese_kanji_variants", L"japaneseKanjiVariants", "mix_kanji_variants",
                       L"mixKanjiVariants", nullptr, "japanese_kanji_variants"),
    TEKITO_BOTH_SWITCH(englishSpacing, "japanese_english_spacing", L"japaneseEnglishSpacing", "mix_english_spacing",
                       L"mixEnglishSpacing", nullptr, "japanese_english_spacing"),
    TEKITO_BOTH_SWITCH(spacelessEnglish, "japanese_spaceless_english", L"japaneseSpacelessEnglish", "mix_spaceless_english",
                       L"mixSpacelessEnglish", "spaceless_english", "spaceless_english"),
    TEKITO_BOTH_SWITCH(escStepsBack, "japanese_esc_steps_back", L"japaneseEscStepsBack", "mix_esc_steps_back",
                       L"mixEscStepsBack", "esc_steps_back", "esc_steps_back"),
    TEKITO_BOTH_SWITCH(showTypedKeys, "japanese_show_typed_keys", L"japaneseShowTypedKeys", "mix_show_typed_keys",
                       L"mixShowTypedKeys", "show_typed_keys", "show_typed_keys"),
    TEKITO_BOTH_SWITCH(convertFromEnd, "japanese_convert_from_end", L"japaneseConvertFromEnd", "mix_convert_from_end",
                       L"mixConvertFromEnd", "convert_from_end", "convert_from_end"),
    TEKITO_BOTH_NUMBER(letterDelay, 0, 2000, "japanese_letter_delay", L"japaneseLetterDelay", "mix_letter_delay",
                       L"mixLetterDelay", nullptr, "japanese_letter_delay"),
    TEKITO_BOTH_NUMBER(kanjiDelay, 0, 3000, "japanese_kanji_delay", L"japaneseKanjiDelay", "mix_kanji_delay",
                       L"mixKanjiDelay", nullptr, "japanese_kanji_delay"),
    TEKITO_BOTH_SWITCH(kanjiMarker, "japanese_kanji_marker", L"japaneseKanjiMarker", "mix_kanji_marker", L"mixKanjiMarker",
                       nullptr, "japanese_kanji_marker"),
    TEKITO_BOTH_SWITCH(shiftEnterToFocus, "japanese_shift_enter_to_focus", L"japaneseShiftEnterToFocus",
                       "mix_shift_enter_to_focus", L"mixShiftEnterToFocus", "shift_enter_commits_to_focus",
                       "shift_enter_commits_to_focus"),
    TEKITO_BOTH_SWITCH(ignoreCapsLock, "japanese_ignore_caps_lock", L"japaneseIgnoreCapsLock", "mix_ignore_caps_lock",
                       L"mixIgnoreCapsLock", nullptr, "japanese_ignore_caps_lock"),
    TEKITO_BOTH_SWITCH(numpadDirect, "japanese_numpad_direct", L"japaneseNumpadDirect", "mix_numpad_direct",
                       L"mixNumpadDirect", nullptr, "japanese_numpad_direct"),
    TEKITO_BOTH_SWITCH(bracketPairs, "japanese_bracket_pairs", L"japaneseBracketPairs", "mix_bracket_pairs",
                       L"mixBracketPairs", "bracket_pairs", "bracket_pairs"),
};

#undef TEKITO_SWITCH
#undef TEKITO_NUMBER
#undef TEKITO_BOTH_SWITCH
#undef TEKITO_BOTH_NUMBER

}  // namespace

std::span<const Setting> AllSettings() noexcept { return kSettings; }

const Setting* FindSetting(std::wstring_view name) noexcept {
    for (const auto& setting : kSettings) {
        if (setting.name && name == setting.name) return &setting;
    }
    return nullptr;
}

UserSettings SettingsFromStored(const std::map<std::string, int, std::less<>>& stored) {
    const auto value = [&](const char* key) -> std::optional<int> {
        if (!key) return std::nullopt;
        const auto found = stored.find(std::string_view(key));
        if (found == stored.end()) return std::nullopt;
        return found->second;
    };
    // As saved, or as an older version saved it.
    const auto saved = [&](const Setting& setting) {
        auto found = value(setting.stored);
        return found ? found : value(setting.older);
    };
    UserSettings settings;
    for (const auto& setting : kSettings) {
        if (const auto found = saved(setting)) setting.set(settings, *found);
    }

    // restore_last_input_mode off (before start_mode) meant Japanese mode.
    if (!value("start_mode") && value("restore_last_input_mode") == 0) settings.startMode = 1;
    // japanese_switch_order (before switch_modes): Japanese and Mix with
    // Auto, with Direct, or with both.
    if (const auto order = value("japanese_switch_order"); order && !value("switch_modes")) {
        constexpr int kModes[] = {1 | 2 | 4, 1 | 2 | 8, 1 | 2 | 4 | 8};
        settings.switchModes = kModes[std::clamp(*order, 0, 2)];
    }
    for (const auto mode : {SettingGroup::Japanese, SettingGroup::Mix}) {
        JapaneseOptions& options = mode == SettingGroup::Japanese ? static_cast<JapaneseOptions&>(settings.japanese)
                                                                  : static_cast<JapaneseOptions&>(settings.mix);
        // 常用 and 人名用 is 常用 with the 人名用 kanji.
        if (options.kanjiRange == 1) {
            options.kanjiRange = 2;
            options.kanjiNames = true;
        }
        // A number style of 0 (as typed, in older versions) is the one the digit
        // width gives.
        auto style = value(mode == SettingGroup::Japanese ? "japanese_number_style" : "mix_number_style");
        if (!style && mode == SettingGroup::Mix) style = value("japanese_number_style");
        if (style == 0) options.numberStyle = options.digitWidth + 1;
        // Digits are typed as the number style writes them, as Settings
        // sets the two together.
        options.digitWidth = options.numberStyle >= 1 && options.numberStyle <= 3 ? options.numberStyle - 1 : 0;
    }
    return settings;
}

std::wstring SettingsJsonMembers(const UserSettings& settings) {
    std::wstring json;
    for (const auto& setting : kSettings) {
        if (!setting.name) continue;
        if (!json.empty()) json += L',';
        json += L'"';
        json += setting.name;
        json += L"\":";
        const int value = setting.get(settings);
        json += setting.isSwitch ? (value ? L"true" : L"false") : std::to_wstring(value);
    }
    return json;
}

}  // namespace tekito::userdata
