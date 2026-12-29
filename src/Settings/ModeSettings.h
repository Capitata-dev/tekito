#pragma once

#include "Ai/AiJudge.h"
#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/JapaneseData.h"
#include "Japanese/Composition/JapaneseKeys.h"
#include "Modes/Auto/EnglishTyping.h"
#include "Modes/Mix/MixComposer.h"
#include "Settings/UserSettings.h"
#include "Special/SpecialConversions.h"

#include <algorithm>
#include <cstddef>

namespace tekito::japanese {
class JapaneseLearningStore;
}

namespace tekito::userdata {

// The user's settings as English Auto, Japanese mode and Mix take them,
// shared by the text service, the testbed and the tools so all type alike.
// Each mode reads only its own options (UserSettings::english,
// UserSettings::japanese, UserSettings::mix).

// The special conversions the user turned on.
[[nodiscard]] inline SpecialConversionOptions SpecialOptionsFor(const UserSettings& settings) noexcept {
    return {settings.dateConversion, settings.numberConversion, settings.symbolConversion,
            settings.calculatorEnabled};
}

// Rows a page of the Japanese candidate list shows.
[[nodiscard]] inline std::size_t JapanesePageSize(const UserSettings& settings) noexcept {
    const auto rows = static_cast<std::size_t>(settings.candidateRows);
    return rows ? rows : 12;
}

// The options of Japanese mode, or Mix's (`mixed`).
[[nodiscard]] inline const JapaneseOptions& ModeOptions(const UserSettings& settings, bool mixed) noexcept {
    return mixed ? static_cast<const JapaneseOptions&>(settings.mix) : static_cast<const JapaneseOptions&>(settings.japanese);
}

// What keys do that depends on the settings (japanese::TranslateKey).
[[nodiscard]] inline japanese::KeyOptions JapaneseKeyOptions(const UserSettings& settings, bool mixed = false) noexcept {
    const auto& options = ModeOptions(settings, mixed);
    japanese::KeyOptions keys;
    keys.fullWidthSpace = options.allFullWidth || options.spaceWidth != 1;
    keys.pageSize = JapanesePageSize(settings);
    keys.shiftEnterToFocus = options.shiftEnterToFocus;
    keys.numberKeys = settings.candidateNumberKeys;
    return keys;
}

// What Japanese mode or Mix (`mixed`) chooses for itself, on that mode's
// composer.
inline void ApplyModeSettings(japanese::JapaneseComposer& composer, const UserSettings& settings, bool mixed) {
    const auto& options = ModeOptions(settings, mixed);
    composer.SetPredictionEnabled(options.prediction);
    composer.SetEmojiOnFirstPage(options.firstPageSymbol);
    composer.SetPageSize(JapanesePageSize(settings));
    composer.SetPunctuationStyle(static_cast<japanese::PunctuationStyle>(std::clamp(options.punctuation, 0, 3)));
    composer.SetAllFullWidth(options.allFullWidth);
    composer.SetHalfWidthDigits(!options.allFullWidth && options.digitWidth != 1);
    composer.SetSingleDigitFullWidth(!options.allFullWidth && options.digitWidth == 2);
    composer.SetKanjiRange(static_cast<japanese::KanjiRange>(std::clamp(options.kanjiRange, 0, 3)),
                           std::clamp(options.kanjiGrade, 1, 6), options.kanjiNames);
    composer.SetRoughNumbersInKanji(options.roughNumbersKanji);
    composer.SetNumberStyle(static_cast<japanese::JapaneseComposer::NumberStyle>(std::clamp(options.numberStyle, 0, 5)));
    composer.SetHalfWidthSymbols(!options.allFullWidth && options.symbolWidth == 1);
    composer.SetHalfWidthLetters(!options.allFullWidth && options.letterWidth == 1);
    composer.SetSentenceCheck(options.sentenceCheck);
    composer.SetSlipAutoApply(options.slipAutoApply);
    composer.SetSoundReadings(options.soundReadings);
    // Japanese mode's own: Mix keeps a chunk typed with a capital as typed
    // anyway.
    composer.SetCasedWords(!mixed && settings.japanese.casedWords);
    composer.SetSpacelessEnglish(options.spacelessEnglish);
    composer.SetEscStepsBack(options.escStepsBack);
    composer.SetConvertFromEnd(options.convertFromEnd);
    composer.SetDisplayDelays(static_cast<std::uint32_t>(std::clamp(options.letterDelay, 0, 2000)),
                              static_cast<std::uint32_t>(std::clamp(options.kanjiDelay, 0, 3000)), options.kanjiMarker);
    composer.SetTypedForms(options.typedForms);
    composer.SetChunkCandidates(options.chunkCandidates);
    composer.SetKanjiVariants(options.kanjiVariants);
    composer.SetNotationLevel(std::clamp(options.notationLevel, 1, 5));
    composer.SetLiveRefine(options.liveRefine);
}

// Japanese is spaced from English next to it when it is committed.
[[nodiscard]] inline bool SpacesEnglish(const UserSettings& settings, bool mixed) noexcept {
    return ModeOptions(settings, mixed).englishSpacing;
}

// What both modes' composers take alike: learning, the AI model and the
// special conversions.
inline void ApplyComposerSettings(japanese::JapaneseComposer& composer, const UserSettings& settings,
                                  japanese::JapaneseLearningStore* learning) {
    composer.SetLearning(settings.learningEnabled ? learning : nullptr);
    // The text service applies the AI's answer once it comes (TakeAiAnswer).
    composer.SetAiJudge(japanese::ProcessAiJudge(static_cast<japanese::AiModel>(std::clamp(settings.aiModel, 0, 2)),
                                                 static_cast<japanese::AiDevice>(std::clamp(settings.aiDevice, 0, 3)),
                                                 static_cast<std::uint32_t>(settings.aiGpu)),
                        false);
    composer.SetSpecialConversions(&SpecialConversions::Installed(), SpecialOptionsFor(settings));
}

// The user's settings on Japanese mode's composer; `learning` is used only
// while learning is on.
inline void ApplyJapaneseSettings(japanese::JapaneseComposer& composer, const UserSettings& settings,
                                  japanese::JapaneseLearningStore* learning) {
    ApplyComposerSettings(composer, settings, learning);
    composer.SetLiveConversion(settings.japanese.liveConversion);
    ApplyModeSettings(composer, settings, false);
}

// The user's settings on Mix's composer.
inline void ApplyMixSettings(mix::MixComposer& composer, const UserSettings& settings,
                             japanese::JapaneseLearningStore* learning) {
    ApplyComposerSettings(composer, settings, learning);
    // Mix's live conversion, chunk by chunk (and as Japanese mode's, should
    // the English word scores be missing).
    composer.SetLiveConversion(settings.mix.liveConversion);
    composer.SetMixLiveConversion(settings.mix.liveConversion);
    composer.SetSingleVowelKana(settings.mix.singleVowelKana);
    composer.SetEnglishCorrection(settings.mix.correction);
    composer.SetRejudgeSettled(settings.mix.rejudgeSettled);
    composer.SetEnglishFirst(settings.mix.englishFirst);
    composer.SetSentenceCandidate(settings.mix.sentenceCandidate);
    composer.SetDoubledWordOffer(settings.mix.doubledWordCheck);
    composer.SetMixAi(settings.mix.ai, 2.0);
    ApplyModeSettings(composer, settings, true);
}

// English typing's options (EnglishTyping).
[[nodiscard]] inline EnglishTypingOptions EnglishTypingOptionsFor(const UserSettings& settings) noexcept {
    const auto& english = settings.english;
    EnglishTypingOptions options;
    options.smartPunctuation = english.smartPunctuation;
    options.bracketPairs = english.bracketPairs;
    options.wordBefore = english.wordBeforeCheck;
    options.allFullWidth = english.allFullWidth;
    options.numberKeys = settings.candidateNumberKeys;
    auto& conversion = options.conversion;
    conversion.correctionEnabled = english.correction;
    conversion.capitalizedCorrection = english.capitalizedCorrection;
    conversion.commonMisspellingsEnabled = english.commonMisspellings;
    conversion.contextSuggestionsEnabled = english.contextSuggestions;
    conversion.completionEnabled = english.completion;
    conversion.japanesePhoneticSuggestionsEnabled = english.phoneticSuggestions;
    conversion.socialExpressionRange = english.socialExpressionRange;
    conversion.nextWordPrediction = english.nextWordPrediction;
    conversion.doubledWords = english.doubledWordCheck;
    conversion.spacelessEnglish = english.spacelessEnglish;
    conversion.spelling = static_cast<EnglishVariety>(std::clamp(english.spelling, 0, 2));
    conversion.special = SpecialOptionsFor(settings);
    return options;
}

// The user's settings on English typing.
inline void ApplyEnglishSettings(EnglishTyping& typing, const UserSettings& settings) {
    typing.SetOptions(EnglishTypingOptionsFor(settings));
    auto& machine = typing.Machine();
    const auto rows = static_cast<std::size_t>(settings.candidateRows);
    machine.SetPageSizes(rows ? rows : 5, rows ? rows : 10);
    machine.SetDoubleSpacePeriod(settings.english.doubleSpacePeriod);
    machine.SetCorrectAtBoundary(settings.english.correctAtBoundary);
}

}  // namespace tekito::userdata
