#include "English/BuiltinLexicon.h"
#include "English/CandidateRanker.h"
#include "English/CandidateEngine.h"
#include "Foundation/DataPacks.h"
#include "Foundation/KeyboardGeometry.h"
#include "Foundation/KeyboardLayoutParser.h"
#include "Foundation/TextWidth.h"
#include "English/ExternalLexiconProvider.h"
#include "English/ExternalSlangProvider.h"
#include "English/ExternalRankingProviders.h"
#include "English/MisspellingProvider.h"
#include "English/LexiconProvider.h"
#include "English/PhraseModel.h"
#include "English/PolicyEngine.h"
#include "English/RunTogether.h"
#include "English/SpaceBoundaryPolicy.h"
#include "English/SpellingVariants.h"
#include "English/SymSpellIndex.h"
#include "English/UserDictionary.h"
#include "English/UserLexiconProvider.h"
#include "English/UserLearning.h"
#include "English/TypoChannel.h"
#include "English/TypoModel.h"
#include "Dictionary/DictionaryService.h"
#include "Dictionary/ExternalDictionaryProvider.h"
#include "Modes/Auto/EnglishKeys.h"
#include "Modes/Auto/EnglishTyping.h"
#include "Modes/Auto/InputStateMachine.h"
#include "Settings/KeySettings.h"
#include "Settings/LookPresets.h"
#include "Settings/SettingsCode.h"
#include "Settings/SettingsSchema.h"
#include "Settings/UserSettings.h"
#include "UserData/SqliteUserDictionaryRepository.h"
#include "UserData/UserDataEncryption.h"
#include "UserData/UserDictionaryFile.h"
#include "UserData/DataPackValidation.h"
#include "UserData/AiModelInstall.h"
#include "UserData/ImeDictionaryImport.h"
#include "UserData/LiveWords.h"
#include "UserData/PostalCodeImport.h"
#include "sqlite3.h"
#include "UserData/RuntimeModeState.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <cstdlib>
#include <filesystem>
#include <chrono>
#include <ctime>
#include <thread>
#include <iostream>
#include <iterator>
#include <windows.h>
#include <fstream>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

// The phrase pack is too large for the repository and is built locally
// (see docs/data-packs.md). Tests that need it are skipped when it is not
// installed; every other pack is required.
bool OptionalPackInstalled(const wchar_t* packId) {
    const bool installed = std::filesystem::exists(
        tekito::PackDirectory(packId) / L"manifest.json");
    if (!installed) {
        std::wcout << L"skipped: checks that need the " << packId << L" pack\n";
    }
    return installed;
}

bool IsOptionalPack(std::wstring_view packId) {
    return packId == L"phrase";
}

bool HasFlag(std::uint32_t value, std::uint32_t flag) {
    return (value & flag) == flag;
}

std::string NarrowAscii(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (const wchar_t character : value) {
        result.push_back(character >= 0 && character <= 0x7f ?
                             static_cast<char>(character) : '?');
    }
    return result;
}

std::vector<tekito::Candidate> MakeCandidates(std::size_t count) {
    std::vector<tekito::Candidate> result;
    for (std::size_t i = 0; i < count; ++i) {
        result.push_back({L"candidate" + std::to_wstring(i + 1),
                          i == 2 ? tekito::SemanticLabel::Original : tekito::SemanticLabel::None,
                          i == 2});
    }
    return result;
}

void TestRunTogether() {
    const auto score = [](std::wstring_view word) -> double {
        for (const auto& [listed, value] : {std::pair<std::wstring_view, double>{L"see", 5.1}, {L"you", 5.8}, {L"on", 6.3},
                                            {L"monday", 4.8}, {L"mon", 2.6}, {L"day", 5.0}, {L"so", 5.5}}) {
            if (word == listed) return value;
        }
        return 0.0;
    };
    const auto known = [&](std::wstring_view word) { return score(word) >= 2.5; };
    const auto words = tekito::SplitRunTogether(L"seeyouonmonday", known, score);
    Require(words && *words == std::vector<std::wstring>{L"see", L"you", L"on", L"monday"},
            "the fewest words make up English typed without spaces (monday, not mon day)");
    Require(!tekito::SplitRunTogether(L"seeyouxonday", known, score), "nothing when a part is no word");
    Require(!tekito::SplitRunTogether(L"See", known, score), "only lower-case letters");
}

void TestFirstSpaceAndLiveCycle() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"neme", MakeCandidates(4));

    auto action = state.OnTab();
    Require(action.kind == tekito::ActionKind::ReplaceComposition, "first Tab replaces composition");
    Require(action.text == L"candidate1", "first Tab selects candidate 1 without a boundary");
    Require(state.State() == tekito::CompositionState::Cycling, "first Tab enters Cycling");
    Require(state.IsCandidateNavigationActive(), "first Tab enters candidate navigation");

    action = state.OnTab();
    Require(action.text == L"candidate2", "second Tab selects candidate 2");

    action = state.OnTab();
    Require(action.text == L"candidate3", "third Tab reaches original candidate without skipping");
}

void TestSpaceBoundaryAndAutoApplyPolicy() {
    const std::vector<tekito::Candidate> correctionCandidates{
        {L"Hello", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceSingleEdit},
        {L"Hallo", tekito::SemanticLabel::Original, true},
    };

    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    const auto action = state.OnSpace();
    Require(action.text == L"Hello ", "high-confidence correction applies at Space");
    Require(action.showCandidates, "first Space keeps candidates visible for cycling");
    Require(state.IsActive(), "automatic correction remains reversible until next input");
    const auto undo = state.OnBackspace();
    Require(undo.kind == tekito::ActionKind::RestoreOriginal && undo.text == L"Hallo",
            "Backspace restores the raw word after automatic correction");

    const std::vector<tekito::Candidate> validWordCandidates{
        {L"Nice", tekito::SemanticLabel::Original, true, 100.0, false,
         tekito::CandidatePolicyNone, tekito::CandidateSourceEmbeddedLexicon},
        {L"Name", tekito::SemanticLabel::None, false, 98.0, false,
         tekito::CandidatePolicyCorrect, tekito::CandidateSourceGeneratedEditDistance},
    };
    state.BeginOrUpdate(L"Nice", validWordCandidates);
    const auto validWordBoundary = state.OnSpace();
    Require(validWordBoundary.kind == tekito::ActionKind::ReplaceComposition &&
                validWordBoundary.text == L"Nice " && state.State() == tekito::CompositionState::Boundary,
            "valid original word keeps a hidden boundary session after the first Space");
    const auto validWordConversion = state.OnSpace();
    Require(validWordConversion.text == L"Name " && validWordConversion.showCandidates &&
                state.State() == tekito::CompositionState::Cycling,
            "a second immediate Space explicitly enters conversion for a valid word");

    state.BeginOrUpdate(L"alias", {
        {L"target", tekito::SemanticLabel::Standard, false, 100.0, false,
         tekito::CandidatePolicyCorrect, tekito::CandidateSourceUserDictionary},
        {L"alias", tekito::SemanticLabel::Original, true},
    });
    Require(state.OnSpace().text == L"target " && state.IsActive(),
            "User Dictionary correct policy can be accepted at Space");

    // Slang is offered, never put in by itself, even marked as a correction.
    const tekito::AutoApplyPolicy slangPolicy;
    const std::vector<tekito::Candidate> slangCandidates{
        {L"gonna", tekito::SemanticLabel::Slang, false, 100.0, false, tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceSingleEdit},
        {L"goona", tekito::SemanticLabel::Original, true},
    };
    Require(!slangPolicy.SelectForBoundary(L"goona", slangCandidates, std::nullopt),
            "slang is never applied by itself");

    state.BeginOrUpdate(L"protected", {
        {L"target", tekito::SemanticLabel::Standard, false, 100.0, false,
         tekito::CandidatePolicyProtect, tekito::CandidateSourceUserDictionary},
        {L"protected", tekito::SemanticLabel::Original, true},
    });
    const auto protectedUserBoundary = state.OnSpace();
    Require(protectedUserBoundary.kind == tekito::ActionKind::ReplaceComposition &&
                protectedUserBoundary.text == L"protected " && state.State() == tekito::CompositionState::Boundary,
            "User Dictionary protect policy keeps the raw word at the first Space");

    state.BeginOrUpdate(L"them", {
        {L"the", tekito::SemanticLabel::None, false, 100.0, false,
         tekito::CandidatePolicyCorrect, tekito::CandidateSourceGeneratedEditDistance},
        {L"them", tekito::SemanticLabel::Original, true, 90.0, false,
         tekito::CandidatePolicyProtect, tekito::CandidateSourceUserDictionary},
    });
    Require(state.OnSpace().text == L"them ",
            "Space never replaces a word the user keeps as typed, even behind a correction");

    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    Require(state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal).text == L"Hello.",
            "punctuation uses the same auto-apply policy");

    // A top-ranked Wikipedia misspelling (e.g. adress -> address) must not be
    // bypassed on punctuation in favor of a lower-ranked edit neighbor (dress).
    const std::vector<tekito::Candidate> misspellingWithNeighbor{
        {L"address", tekito::SemanticLabel::None, false, 100.0, false,
         tekito::CandidatePolicyCorrect, tekito::CandidateSourceWikipediaMisspelling},
        {L"dress", tekito::SemanticLabel::None, false, 95.0, false,
         tekito::CandidatePolicyCorrect, tekito::CandidateSourceExtraCharacter},
        {L"adress", tekito::SemanticLabel::Original, true},
    };
    state.BeginOrUpdate(L"adress", misspellingWithNeighbor);
    Require(state.OnSpace().text == L"address ",
            "Space picks top-ranked misspelling correction (adress -> address)");
    state.BeginOrUpdate(L"adress", misspellingWithNeighbor);
    Require(state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal).text == L"address.",
            "punctuation picks the same top-ranked misspelling correction as Space (adress. -> address.)");
    state.BeginOrUpdate(L"adress", misspellingWithNeighbor);
    Require(state.OnPunctuation(L',', tekito::PunctuationRole::ClauseSeparator).text == L"address,",
            "comma picks the same top-ranked misspelling correction as Space (adress, -> address,)");

    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    Require(state.OnEnter().text == L"Hallo", "Enter commits the word as shown and adds nothing");

    const std::vector<tekito::Candidate> protectedCandidates{
        {L"Neme", tekito::SemanticLabel::ProperNoun, true, 100.0, true,
         tekito::CandidatePolicyProtect | tekito::CandidatePolicySuggestOnly,
         tekito::CandidateSourceProtectedPattern},
        {L"Name", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceSingleEdit},
    };
    state.BeginOrUpdate(L"Neme", protectedCandidates);
    Require(state.OnSpace().text == L"Neme ",
            "protected proper nouns keep raw input at a boundary");
}

void TestSentenceBoundaryAndCapitalizationProvenance() {
    Require(tekito::IsSentenceStart(L""), "document start is a sentence start");
    Require(tekito::IsSentenceStart(L"Hello.  \""),
            "terminal punctuation before quote starts a sentence");
    Require(tekito::IsSentenceStart(L"Hello\r\n  "), "line start is a sentence start");
    Require(!tekito::IsSentenceStart(L"Hello, "), "clause separator is not a sentence start");
    Require(tekito::IsSentenceStart(L"Hello. \u201C"), "a curly opening quote after a period starts a sentence");
    Require(tekito::IsSentenceStart(L"\u2018"), "a curly opening quote at the start starts a sentence");
    Require(tekito::NeedsTerminalPeriod(L"Hello world "),
            "unterminated line needs a period");
    Require(!tekito::NeedsTerminalPeriod(L"Hello world!  "),
            "terminal punctuation is preserved");
    Require(!tekito::NeedsTerminalPeriod(L"Hello world,  "),
            "auto period does not create malformed double punctuation");
    Require(!tekito::NeedsTerminalPeriod(L"previous\r\n  "),
            "blank line does not receive a period");

    tekito::CandidateEngine engine;
    tekito::ConversionRequest automatic;
    automatic.rawText = L"Neme";
    automatic.context.sentenceStart = true;
    automatic.capitalization.origin = tekito::CapitalizationOrigin::EngineApplied;
    const auto automaticResult = engine.Convert(automatic);
    Require(!automaticResult.candidates.empty() && automaticResult.candidates[0].text == L"Name",
            "engine-applied sentence case does not protect a misspelling");

    tekito::ConversionRequest manual = automatic;
    manual.capitalization.origin = tekito::CapitalizationOrigin::UserTyped;
    const auto manualResult = engine.Convert(manual);
    Require(!manualResult.candidates.empty() && manualResult.candidates[0].text == L"Neme" &&
                manualResult.candidates[0].isProtected,
            "manual capitalization remains protected");
}

void TestSpaceCyclesAndPreservesCandidateSelection() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"he", {
        {L"hello", tekito::SemanticLabel::None, false, 80.0, false,
         tekito::CandidatePolicySuggestOnly, tekito::CandidateSourceCompletion},
        {L"he", tekito::SemanticLabel::Original, true},
        {L"the", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceMissingCharacter},
    });

    auto action = state.OnSpace();
    Require(action.kind == tekito::ActionKind::ReplaceComposition && action.text == L"he " &&
                !action.showCandidates && state.State() == tekito::CompositionState::Boundary,
            "completion-only input uses a hidden normal Space boundary");

    state.BeginOrUpdate(L"neme", {
        {L"name", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceSingleEdit},
        {L"neme", tekito::SemanticLabel::Original, true},
        {L"neume", tekito::SemanticLabel::None, false, 98.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceExtraCharacter},
    });
    action = state.OnSpace();
    Require(action.text == L"name " && action.showCandidates &&
                state.State() == tekito::CompositionState::Cycling,
            "correction candidate is accepted at the first Space boundary");
    action = state.OnSpace();
    Require(action.text == L"neme ", "second Space moves to the next candidate");
    action = state.OnPreviousCandidate();
    Require(action.text == L"name " && state.IsCandidateNavigationActive(),
            "Up after Space cycling keeps candidate navigation open with the boundary Space");
    action = state.OnNextCandidate();
    Require(action.text == L"neme ",
            "Down after Space cycling continues from the same candidate with the boundary Space");
    action = state.OnSpace();
    Require(action.text == L"neme ",
            "Space after arrow navigation confirms the selected candidate with one boundary");

    state.BeginOrUpdate(L"he", {
        {L"hello", tekito::SemanticLabel::None, false, 80.0, false,
         tekito::CandidatePolicySuggestOnly, tekito::CandidateSourceCompletion},
        {L"he", tekito::SemanticLabel::Original, true},
        {L"the", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceMissingCharacter},
    });
    [[maybe_unused]] const auto firstTab = state.OnTab();
    [[maybe_unused]] const auto secondTab = state.OnTab();
    Require(state.SelectedIndex() == 1, "Tab selection updates the shared candidate index");
    Require(state.OnSpace().text == L"he ",
            "Space confirms the candidate selected by Tab without resetting to candidate one");
}

void TestEngineAndAutoApplyPolicyIntegration() {
    const tekito::BuiltinLexiconProvider builtinLexicon;
    const tekito::CandidateEngine engine(builtinLexicon);
    tekito::InputStateMachine state;

    const auto halloCandidates = engine.Generate(L"hallo");
    state.BeginOrUpdate(L"hallo", halloCandidates);
    Require(state.OnSpace().text == L"hello ",
            "engine metadata lets AutoApplyPolicy correct lowercase hallo");

    state.BeginOrUpdate(L"Nice", engine.Generate(L"Nice"));
    Require(state.OnSpace().text == L"Nice ",
            "engine metadata blocks ambiguous Nice correction");

    state.BeginOrUpdate(L"Neme", engine.Generate(L"Neme"));
    Require(state.OnSpace().text == L"Neme ",
            "engine metadata protects manually capitalized Neme");

    for (const auto& word : {std::wstring(L"Name"), std::wstring(L"Nice"),
                             std::wstring(L"meet")}) {
        state.BeginOrUpdate(word, engine.Generate(word));
        const auto boundary = state.OnSpace();
        Require(boundary.kind == tekito::ActionKind::ReplaceComposition &&
                    boundary.text == word + L" " &&
                    state.State() == tekito::CompositionState::Boundary,
                "valid lexical words use a hidden normal Space boundary");
    }

    const auto nemeCandidates = engine.Generate(L"neme");
    state.BeginOrUpdate(L"neme", nemeCandidates);
    const auto firstNemeSpace = state.OnSpace();
    Require(firstNemeSpace.text == L"name " && state.State() == tekito::CompositionState::Cycling,
            "lowercase neme accepts the ranked correction at a Space boundary");
    const auto firstNemeIndex = state.SelectedIndex();
    Require(firstNemeIndex < state.Candidates().size() &&
                state.Candidates()[firstNemeIndex].text + L" " == firstNemeSpace.text,
            "neme first Space text is produced by the selected Candidate");

    const auto secondNemeSpace = state.OnSpace();
    Require(state.SelectedIndex() == (firstNemeIndex + 1) % state.Candidates().size(),
            "neme second Space advances exactly one Candidate");
    Require(state.Candidates()[state.SelectedIndex()].text + L" " == secondNemeSpace.text,
            "neme second Space text remains sourced from the selected Candidate");

    state.BeginOrUpdate(L"neme", nemeCandidates);
    const auto rawPunctuation =
        state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
    Require(rawPunctuation.text == L"name.",
            "punctuation puts in the correction Space would (neme. is name.)");

    state.BeginOrUpdate(L"neme", nemeCandidates);
    const auto rawEnter = state.OnEnter();
    Require(rawEnter.text == L"neme", "Enter keeps neme as typed");

    state.BeginOrUpdate(L"neme", nemeCandidates);
    [[maybe_unused]] const auto accepted = state.OnSpace();
    const auto correctedPunctuation =
        state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
    Require(correctedPunctuation.text == L"name.",
            "punctuation after Space uses the currently selected Candidate");
}

void TestFixedPageSize() {
    tekito::InputStateMachine state;
    state.SetPageSizes(7, 7);
    std::vector<tekito::Candidate> candidates;
    for (int i = 0; i < 20; ++i) candidates.push_back({L"word" + std::to_wstring(i)});
    state.BeginOrUpdate(L"wrod", candidates);
    Require(state.VisibleCount() == 7, "a fixed row count shows that many at first");
    for (int i = 0; i < 8; ++i) (void)state.OnNextCandidate();
    Require(state.PageStart() == 7 && state.VisibleCount() == 7, "and pages by the same count");
}

void TestPagingAndLoop() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"x", MakeCandidates(23));
    [[maybe_unused]] auto firstPageAction = state.OnTab();
    Require(state.VisibleCount() == 5, "initial page has 5 candidates");

    for (int i = 0; i < 5; ++i) {
        [[maybe_unused]] auto ignored = state.OnTab();
    }
    Require(state.SelectedIndex() == 5, "selection reaches candidate 6");
    Require(state.PageStart() == 0 && state.VisibleCount() == 10,
            "candidate 6 expands the first page to 10");

    for (int i = 0; i < 5; ++i) {
        [[maybe_unused]] auto ignored = state.OnTab();
    }
    Require(state.SelectedIndex() == 10, "selection reaches candidate 11");
    Require(state.PageStart() == 10 && state.VisibleCount() == 10,
            "candidate 11 opens the second page");

    while (state.SelectedIndex() != 22) {
        [[maybe_unused]] auto ignored = state.OnTab();
    }
    const auto loopAction = state.OnTab();
    Require(state.SelectedIndex() == 0, "last candidate loops to candidate 1");
    Require(state.PageStart() == 0 && state.VisibleCount() == 5,
            "loop resets display to first 5 candidates");
    Require(loopAction.text == L"candidate1", "loop replaces text with candidate 1");
}

void TestShiftSpaceAndRestore() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(12));
    auto action = state.OnShiftSpace();
    Require(state.SelectedIndex() == 11, "Shift+Space from start reaches last candidate");
    Require(action.text == L"candidate12", "Shift+Space replaces with last candidate");

    action = state.OnBackspace();
    Require(action.kind == tekito::ActionKind::RestoreOriginal, "Backspace restores original");
    Require(action.text == L"raw", "Backspace uses exact raw input");
    Require(state.State() == tekito::CompositionState::Composing, "Backspace returns to composing");
}

// Keys (Article 3): chords as text, the presets, the states, the user's
// changes, and the earlier switch settings carried over as changes.
void TestKeymap() {
    using namespace tekito::keys;
    for (const auto* text : {L"Ctrl+Shift+Space", L"Alt+`", L"Henkan", L"Shift+F7", L"Esc", L"Ctrl+\\", L"LeftAlt",
                             L"Shift", L"LeftShift", L"RightShift", L"LeftCtrl", L"RightCtrl"}) {
        const auto chord = ParseChord(text);
        Require(chord && ChordText(*chord) == text, "a chord reads back as written");
    }
    Require(ParseChord(L"ctrl+space") == ParseChord(L"Ctrl+Space"), "names in any case");
    Require(!ParseChord(L"Ctrl+Nothing"), "no chord for an unknown key");
    Require(KeyTyping(L'a') == Key{'A'} && KeyTyping(L'\\') == Key{'\\'} && KeyTyping(L'あ') == Key::None,
            "the key that types a character");

    for (std::size_t preset = 0; preset < PresetCount(); ++preset) {
        for (const auto layout : {Layout::Japanese, Layout::Us}) {
            const auto& keymap = PresetKeymap(preset, layout);
            std::vector<std::size_t> bad;
            const auto again = Keymap::Parse(keymap.Text(), &bad);
            Require(bad.empty() && again == keymap && !keymap.Rows().empty(), "a preset writes and reads back");
        }
    }
    Require(PresetCount() == 3 && PresetLinesNotRead() == 0, "every line of the three presets reads");
    for (std::size_t preset = 1; preset < PresetCount(); ++preset) {
        for (const auto layout : {Layout::Japanese, Layout::Us}) {
            const auto& own = PresetKeymap(0, layout);
            const auto& other = PresetKeymap(preset, layout);
            for (const auto& row : own.Rows()) {
                if (row.state != KeyState::Any) continue;
                const auto* same = other.Find(KeyState::Any, row.chord);
                Require(same && *same == row, "every preset has TEKITO's mode keys, for the simple rows to change");
            }
        }
    }
    const KeyState converting[] = {KeyState::Conversion, KeyState::Composing, KeyState::Any};
    const auto* atLeft = PresetKeymap(1, Layout::Japanese).Find(converting, {Key::Left, 0});
    const auto* msLeft = PresetKeymap(2, Layout::Japanese).Find(converting, {Key::Left, 0});
    Require(atLeft && atLeft->operation == Operation::Shrink && msLeft &&
                msLeft->operation == Operation::FocusLeft,
            "AT style's Left makes the phrase shorter; MS style's moves to the one before");
    const auto* atCancel = PresetKeymap(1, Layout::Japanese).Find(converting, {Key{']'}, kCtrl});
    const auto* atCancelUs = PresetKeymap(1, Layout::Us).Find(converting, {Key{'['}, kCtrl});
    Require(atCancel && atCancel->operation == Operation::Cancel && atCancelUs &&
                atCancelUs->operation == Operation::Cancel,
            "AT style's Ctrl+[ is the key labelled [ on either keyboard");
    const auto& jis = PresetKeymap(0, Layout::Japanese);
    const auto& us = PresetKeymap(0, Layout::Us);
    Require(jis.Find(KeyState::Idle, {Key::Henkan, 0}) && !us.Find(KeyState::Idle, {Key::Henkan, 0}),
            "Henkan is the Japanese keyboard's");
    Require(us.Find(KeyState::Any, {Key{'`'}, kAlt}) && !jis.Find(KeyState::Any, {Key{'`'}, kAlt}),
            "Alt+` stands in for Hankaku/Zenkaku on a US keyboard");
    const KeyState converted[] = {KeyState::CandidateList, KeyState::Conversion, KeyState::Composing, KeyState::Any};
    const auto* home = jis.Find(converted, {Key::Home, 0});
    Require(home && home->state == KeyState::CandidateList && home->operation == Operation::FirstCandidate,
            "the most particular state with a row decides");
    const auto* enter = jis.Find(converted, {Key::Enter, 0});
    Require(enter && enter->state == KeyState::Composing && enter->operation == Operation::Commit,
            "then the next one that has a row");

    const std::wstring changes = L"+\tComposing\tCtrl+J\tToKatakana\n-\tConversion\tTab\n~\tAny\tHankakuZenkaku\tjapanese,auto\n";
    const auto edited = WithChanges(jis, changes);
    Require(edited.Find(KeyState::Composing, {Key{'J'}, kCtrl}) && !edited.Find(KeyState::Conversion, {Key::Tab, 0}) &&
                edited.Find(KeyState::Any, {Key::HankakuZenkaku, 0})->argument == L"japanese,auto",
            "changes assign, take away and change an argument");
    Require(WithChanges(jis, ChangesFrom(jis, edited)) == edited, "the changes made read back as the same table");
    Require(WithChanges(us, changes).Find(KeyState::Composing, {Key{'J'}, kCtrl}), "and follow another layout's preset");

    Require(ModeRound(L"japanese,mix,auto,direct") ==
                std::vector<tekito::InputMode>{tekito::InputMode::Japanese, tekito::InputMode::Mixed,
                                               tekito::InputMode::Convert, tekito::InputMode::Direct},
            "a round of modes");
    Require(ModeRoundText(ModeRound(L"auto,bogus,japanese")) == L"auto,japanese", "unknown names are left out");

    // The earlier settings: whatever the switch key, round and Alt keys,
    // the table does what they did.
    tekito::userdata::UserSettings settings;
    for (const int toggleKey : {0, 1, 2, 3}) {
        for (const int order : {1234, 3124, 4321, 2143}) {
            for (int modes = 0; modes < 16; ++modes) {
                KeyChoices earlier;
                earlier.toggleKey = toggleKey;
                earlier.switchOrder = order;
                earlier.switchModes = modes;
                settings.switchOrder = order;
                settings.switchModes = modes;
                for (const auto layout : {Layout::Japanese, Layout::Us}) {
                    const auto keymap = WithChanges(PresetKeymap(0, layout), ChangesForChoices(earlier));
                    const KeyChord own = layout == Layout::Japanese ? KeyChord{Key::HankakuZenkaku, 0} : KeyChord{Key{'`'}, kAlt};
                    const KeyChord chord = toggleKey == 1 ? own
                                           : toggleKey == 2 ? KeyChord{Key::Space, kCtrl}
                                                            : KeyChord{Key::Space, static_cast<std::uint8_t>(kCtrl | kShift)};
                    const auto* row = keymap.Find(KeyState::Any, chord);
                    if (toggleKey == 0) {
                        Require(!keymap.Find(KeyState::Any, own) && !keymap.Find(KeyState::Any, {Key::HankakuZenkaku, kAlt}),
                                "no switch key: the keyboard's own is taken away");
                        continue;
                    }
                    Require(row && row->operation == Operation::NextMode, "the switch key switches");
                    const auto round = ModeRound(row->argument);
                    for (const auto mode : {tekito::InputMode::Japanese, tekito::InputMode::Mixed, tekito::InputMode::Convert,
                                            tekito::InputMode::Direct}) {
                        Require(tekito::userdata::NextRoundMode(settings, true, round, mode) ==
                                    tekito::userdata::NextSwitchMode(settings, true, mode),
                                "to the mode the earlier round went to");
                    }
                }
            }
        }
    }
    KeyChoices alts;
    alts.altSwitches = true;
    alts.altLeftMode = 2;
    alts.altRightMode = 4;
    const auto withAlts = WithChanges(jis, ChangesForChoices(alts));
    const auto* left = withAlts.Find(KeyState::Any, {Key::LeftAlt, 0});
    Require(left && left->operation == Operation::ToAuto && !withAlts.Find(KeyState::Any, {Key::RightAlt, 0}),
            "an Alt set to a mode switches to it; one set to none has no row");

    // Custom switch key (toggleKey = 4), including standalone Shift tap.
    Require(tekito::keys::IsModifierTapKey(Key::Shift) && tekito::keys::IsModifierTapKey(Key::LeftShift) &&
                tekito::keys::IsModifierTapKey(Key::RightShift) && tekito::keys::IsModifierTapKey(Key::LeftCtrl) &&
                tekito::keys::IsModifierTapKey(Key::RightCtrl) && !tekito::keys::IsModifierTapKey(Key::Space),
            "standalone modifier tap keys are classified cleanly");
    KeyChoices customShift;
    customShift.toggleKey = 4;
    customShift.customToggleKey = L"Shift";
    customShift.switchModes = 1 | 4;
    const auto withShift = WithChanges(PresetKeymap(0, Layout::Us), ChangesForChoices(customShift));
    const auto* shiftRow = withShift.Find(KeyState::Any, {Key::Shift, 0});
    Require(shiftRow && shiftRow->operation == Operation::NextMode && shiftRow->argument == L"japanese,auto" &&
                !withShift.Find(KeyState::Any, {Key{'`'}, kAlt}),
            "custom Shift switch key replaces Alt+` and cycles the chosen round");
    KeyChoices customChord;
    customChord.toggleKey = 4;
    customChord.customToggleKey = L"alt+space";
    const auto withAltSpace = WithChanges(jis, ChangesForChoices(customChord));
    const auto* altSpaceRow = withAltSpace.Find(KeyState::Any, {Key::Space, kAlt});
    Require(altSpaceRow && altSpaceRow->operation == Operation::NextMode &&
                !withAltSpace.Find(KeyState::Any, {Key::HankakuZenkaku, 0}),
            "custom shortcut switch key normalizes case and replaces Hankaku/Zenkaku");

    // The settings' keymap: the preset, the simple rows' choices, then the
    // user's own changes.
    tekito::userdata::UserSettings chosen;
    Require(tekito::userdata::KeymapFor(chosen, Layout::Japanese) == jis, "by default the keymap is the preset");
    chosen.toggleKey = 2;
    chosen.keyChanges = L"+\tAny\tCtrl+J\tToJapanese\n-\tAny\tCtrl+Space\n";
    const auto keymap = tekito::userdata::KeymapFor(chosen, Layout::Japanese);
    const auto* own = keymap.Find(KeyState::Any, {Key{'J'}, tekito::keys::kCtrl});
    Require(own && own->operation == Operation::ToJapanese, "a key the user set does what they chose");
    Require(!keymap.Find(KeyState::Any, {Key::Space, tekito::keys::kCtrl}) &&
                tekito::userdata::KeymapBase(chosen, Layout::Japanese).Find(KeyState::Any, {Key::Space, tekito::keys::kCtrl}),
            "and the user's changes go over the switch key the simple row chose");
    Require(ChangesFrom(tekito::userdata::KeymapBase(chosen, Layout::Japanese), keymap).find(L"Ctrl+J") != std::wstring::npos,
            "the changes are found again from the edited keymap");

    // A click on the taskbar button or the companion goes as the switch key.
    using tekito::InputMode;
    tekito::userdata::UserSettings clicked;
    clicked.japanese.enabled = true;
    clicked.mix.enabled = true;
    clicked.keyChanges = L"+\tAny\tHankakuZenkaku\tNextMode\tjapanese,direct\n";
    const auto clickKeymap = tekito::userdata::KeymapFor(clicked, Layout::Japanese);
    Require(tekito::userdata::NextKeymapMode(clicked, clickKeymap, true, InputMode::Japanese) == InputMode::Direct &&
                tekito::userdata::NextKeymapMode(clicked, clickKeymap, true, InputMode::Direct) == InputMode::Japanese,
            "a click goes round as the switch key the user changed");
    clicked.toggleKey = 0;
    clicked.keyChanges.clear();
    Require(tekito::userdata::NextKeymapMode(clicked, tekito::userdata::KeymapFor(clicked, Layout::Japanese), true,
                                             InputMode::Japanese) ==
                tekito::userdata::NextSwitchMode(clicked, true, InputMode::Japanese),
            "with no switch key, a click goes round as Settings chose");
}

// English Auto's keys come from the keymap too: a word's keys while one is
// typed, nothing of ours otherwise.
void TestEnglishKeys() {
    using tekito::EnglishKeyAction;
    using tekito::keys::Key;
    const auto& keymap = tekito::keys::DefaultKeymap();
    tekito::InputStateMachine state;
    const auto action = [&](Key key, std::uint8_t modifiers = 0) {
        return tekito::EnglishKeyActionFor(state, {key, modifiers}, keymap);
    };
    Require(action(Key::Space) == EnglishKeyAction::Application && action(Key::Enter) == EnglishKeyAction::Application &&
                action(Key::Tab) == EnglishKeyAction::Application && action(Key::Left) == EnglishKeyAction::Application,
            "with no word, Space, Enter, Tab and the arrows are the application's");
    Require(action(Key{'A'}) == EnglishKeyAction::Typing, "a letter types");
    Require(action(Key{'C'}, tekito::keys::kCtrl) == EnglishKeyAction::Application, "a shortcut is the application's");
    Require(action(Key::Henkan) == EnglishKeyAction::Application, "a mode key is the text service's");

    state.BeginOrUpdate(L"raw", MakeCandidates(4));
    Require(action(Key::Space) == EnglishKeyAction::Convert, "Space converts the word");
    Require(action(Key::Space, tekito::keys::kShift) == EnglishKeyAction::PreviousCandidate, "Shift+Space goes back");
    Require(action(Key::Tab) == EnglishKeyAction::NextCandidate, "Tab steps through the candidates");
    Require(action(Key::Enter) == EnglishKeyAction::Commit && action(Key::Escape) == EnglishKeyAction::Cancel &&
                action(Key::Backspace) == EnglishKeyAction::Backspace,
            "Enter, Esc and Backspace act on the word");
    Require(action(Key::Down) == EnglishKeyAction::NextCandidate && action(Key::Up) == EnglishKeyAction::EndWord,
            "Down before cycling enters candidates while Up ends the word");
    Require(action(Key{'C'}, tekito::keys::kCtrl) == EnglishKeyAction::EndWord, "so does a shortcut");
    [[maybe_unused]] auto stepped = state.OnTab();
    Require(action(Key::Down) == EnglishKeyAction::NextCandidate && action(Key::Up) == EnglishKeyAction::PreviousCandidate,
            "while cycling, Down and Up go through the candidates");
    const auto changed = tekito::keys::WithChanges(keymap, L"+ EnglishWord Ctrl+N NextCandidate\n- EnglishWord Tab\n");
    Require(tekito::EnglishKeyActionFor(state, {Key{'N'}, tekito::keys::kCtrl}, changed) == EnglishKeyAction::NextCandidate,
            "a changed table gives keys new operations");
    Require(tekito::EnglishKeyActionFor(state, {Key::Tab, 0}, changed) == EnglishKeyAction::EndWord,
            "and a key taken out ends the word as a caret key does");
}

void TestFunctionKeyF9PassThrough() {
    using namespace tekito::keys;
    constexpr std::uint8_t kMods[] = {0, kShift, kCtrl, kAlt};
    constexpr KeyState kPassThroughStates[] = {KeyState::Any, KeyState::Idle, KeyState::EnglishIdle,
                                               KeyState::EnglishWord};
    for (std::size_t preset = 0; preset < PresetCount(); ++preset) {
        for (const Layout layout : {Layout::Japanese, Layout::Us}) {
            const auto& keymap = PresetKeymap(preset, layout);
            for (const std::uint8_t mod : kMods) {
                const KeyChord f9{Key::F9, mod};
                for (const KeyState st : kPassThroughStates) {
                    Require(!keymap.Find(st, f9),
                            "F9 must never be bound in Any/Idle/EnglishIdle/EnglishWord");
                }
                tekito::InputStateMachine idle;
                Require(tekito::EnglishKeyActionFor(idle, f9, keymap) == tekito::EnglishKeyAction::Application,
                        "F9 passes through to application when English Auto is idle");
                tekito::InputStateMachine active;
                active.BeginOrUpdate(L"raw", MakeCandidates(2));
                const auto expectedActive =
                    f9.IsShortcut() ? tekito::EnglishKeyAction::EndWord : tekito::EnglishKeyAction::Application;
                Require(tekito::EnglishKeyActionFor(active, f9, keymap) == expectedActive,
                        "F9 passes through to application when English Auto has a word");
            }
        }
    }
}

// English typing on a document that is a string, the composition after it.
class StringDocument final : public tekito::EnglishDocument {
public:
    std::wstring text;
    std::wstring composition;
    bool composing{false};
    bool listShown{false};
    // Nothing before the word can be read (some applications).
    bool unreadable{false};
    std::wstring recent;

    std::wstring TextBeforeCaret() override { return unreadable ? std::wstring{} : text + composition; }
    std::wstring RecentlyTyped() override { return recent; }
    bool ReadAroundComposition(std::wstring& before, std::wstring& after) override {
        before = unreadable ? std::wstring{} : text;
        after.clear();
        return !unreadable;
    }
    bool HasComposition() override { return composing; }
    bool StartComposition() override { return composing = true; }
    bool StartCompositionBefore(std::size_t count) override {
        if (composing || text.size() < count) return false;
        composition = text.substr(text.size() - count);
        text.erase(text.size() - count);
        return composing = true;
    }
    bool ReplaceComposition(const std::wstring& shown) override {
        composition = shown;
        return composing;
    }
    bool EndComposition() override {
        text += composition;
        composition.clear();
        composing = false;
        return true;
    }
    bool Insert(const std::wstring& inserted) override {
        text += inserted;
        return true;
    }
    bool InsertPair(const std::wstring& open, const std::wstring& close) override { return Insert(open + L"|" + close); }
    bool ReplaceBeforeCaret(std::size_t count, const std::wstring& replaced) override {
        if (text.size() < count) return false;
        text = text.substr(0, text.size() - count) + replaced;
        return true;
    }
    bool RestoreBeforeCaret(const std::wstring& shown, const std::wstring& typed) override {
        if (!text.ends_with(shown)) return false;
        text = text.substr(0, text.size() - shown.size()) + typed;
        return true;
    }
    bool ReplaceBeforeComposition(const std::wstring& shown, const std::wstring& replaced) override {
        if (!composing || !text.ends_with(shown)) return false;
        text = text.substr(0, text.size() - shown.size()) + replaced;
        return true;
    }
    bool ShowCandidates() override { return listShown = true; }
    void HideCandidates() override { listShown = false; }
};

// Offers the word as typed and "fixed".
class FixedEngine final : public tekito::IConversionEngine {
public:
    tekito::ConversionResult Convert(const tekito::ConversionRequest& request) const override {
        tekito::ConversionResult result;
        tekito::Candidate typed;
        typed.text = request.rawText;
        typed.isOriginal = true;
        typed.label = tekito::SemanticLabel::Original;
        result.candidates.push_back(typed);
        tekito::Candidate fixed;
        fixed.text = L"fixed";
        result.candidates.push_back(fixed);
        return result;
    }
    // urn before "the" was meant as run.
    std::optional<std::wstring> Recheck(std::wstring_view word, std::wstring_view, std::wstring_view following) const override {
        if (word == L"urn" && following == L"the") return std::wstring(L"run");
        return std::nullopt;
    }
};

void TestEnglishTyping() {
    using Kind = tekito::EnglishInput::Kind;
    using tekito::keys::Key;
    const FixedEngine engine;
    const auto input = [](Kind kind, wchar_t character = 0) {
        tekito::EnglishInput in;
        in.kind = kind;
        in.character = character;
        return in;
    };
    const auto type = [&](tekito::EnglishTyping& typing, tekito::EnglishDocument& document, std::wstring_view keys) {
        for (const wchar_t key : keys) {
            const auto in = typing.TranslateCharacter(key);
            if (!in) {
                document.Insert(std::wstring(1, key));
                continue;
            }
            const bool through = typing.LetsKeyThrough(*in);
            if (typing.Handle(document, *in) != tekito::EnglishOutcome::Taken || through) {
                document.Insert(std::wstring(1, key));
            }
        }
    };

    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        StringDocument document;
        type(typing, document, L"hi");
        Require(document.composition == L"hi" && document.listShown,
                "a word at the start stays as typed while composing, with the list");
        Require(typing.RawText() == L"hi", "the word is kept as typed");
        Require(typing.Handle(document, input(Kind::Backspace)) == tekito::EnglishOutcome::Taken &&
                    typing.Handle(document, input(Kind::Backspace)) == tekito::EnglishOutcome::Taken,
                "Backspace takes the letters");
        Require(!document.composing && !document.listShown && !typing.Machine().IsActive(),
                "and the word ends once it is empty");
    }
    {
        // Sentence-start capitalization applies at Space/punctuation boundaries
        // rather than on the first keystroke, so emails and URLs at line start
        // stay lowercase without any field-type or address detection (A3).
        const tekito::BuiltinLexiconProvider builtin;
        const tekito::CandidateEngine builtinEngine(builtin);
        tekito::EnglishTyping typing;
        typing.SetEngine(&builtinEngine);

        StringDocument sentenceDoc;
        type(typing, sentenceDoc, L"hello");
        Require(sentenceDoc.composition == L"hello",
                "sentence-start word stays lowercase while composing");
        Require(typing.Handle(sentenceDoc, input(Kind::Convert)) == tekito::EnglishOutcome::Taken &&
                    sentenceDoc.composition == L"Hello ",
                "Space applies sentence-start capitalization");
        Require(typing.Handle(sentenceDoc, input(Kind::Backspace)) == tekito::EnglishOutcome::Taken &&
                    sentenceDoc.composition == L"hello",
                "Backspace restores lowercase after sentence-start capitalization");

        typing.Reset();
        StringDocument emailDoc;
        type(typing, emailDoc, L"kanta@example.com");
        Require(emailDoc.text + emailDoc.composition == L"kanta@example.com",
                "email address at line start stays lowercase");

        typing.Reset();
        StringDocument dottedEmailDoc;
        type(typing, dottedEmailDoc, L"kanta.sekiguchi@example.com");
        Require(dottedEmailDoc.text + dottedEmailDoc.composition == L"kanta.sekiguchi@example.com",
                "dotted email address at line start stays lowercase");

        typing.Reset();
        StringDocument urlDoc;
        type(typing, urlDoc, L"https://example.com/");
        Require(urlDoc.text + urlDoc.composition == L"https://example.com/",
                "URL at line start stays lowercase");
    }
    {
        // User dictionary casing overrides built-in written-forms (e.g. api -> Api,
        // or protected lowercase api) even over built-in API and at sentence start.
        tekito::UserDictionary userDict;
        Require(userDict.Add({1, L"api", L"Api", tekito::CandidatePolicyCorrect}),
                "user dictionary accepts custom casing override");
        Require(userDict.Add({2, L"url", L"url", tekito::CandidatePolicyProtect}),
                "user dictionary accepts protected lowercase word");
        const tekito::CandidateEngine userEngine(userDict);

        tekito::ConversionRequest req;
        req.rawText = L"api";
        req.context.sentenceStart = false;
        auto res = userEngine.Convert(req);
        Require(!res.candidates.empty() && res.candidates.front().text == L"Api",
                "user dictionary casing (Api) takes precedence over built-in written-form (API)");

        req.rawText = L"url";
        req.context.sentenceStart = true;
        res = userEngine.Convert(req);
        Require(!res.candidates.empty() && res.candidates.front().text == L"url",
                "protected user dictionary word (url) stays lowercase at #1 even at sentence start");
    }
    {
        // Reset() must clear markFixShown_ so switching fields after a
        // period-corrected word cannot corrupt unrelated text ending in it.
        const tekito::BuiltinLexiconProvider builtin;
        const tekito::CandidateEngine builtinEngine(builtin);
        tekito::EnglishTyping typing;
        typing.SetEngine(&builtinEngine);
        StringDocument firstField;
        firstField.text = L"see ";
        type(typing, firstField, L"hallo.");
        Require(firstField.text == L"see hello.", "period corrects hallo. to hello.");
        typing.Reset();

        StringDocument secondField;
        secondField.text = L"hello.";
        type(typing, secondField, L"a");
        Require(secondField.text == L"hello.a",
                "Reset clears pending markFixShown_ so unrelated text is never reverted");
    }
    {
        const tekito::BuiltinLexiconProvider builtin;
        const tekito::CandidateEngine builtinEngine(builtin);
        tekito::EnglishTyping typing;
        typing.SetEngine(&builtinEngine);
        StringDocument document;
        document.unreadable = true;
        document.recent = L"See you. ";
        type(typing, document, L"hello");
        Require(typing.Handle(document, input(Kind::Convert)) == tekito::EnglishOutcome::Taken &&
                    document.composition == L"Hello ",
                "what was typed says a sentence starts when nothing can be read");
        StringDocument unknown;
        unknown.unreadable = true;
        tekito::EnglishTyping other;
        other.SetEngine(&builtinEngine);
        type(other, unknown, L"hello");
        Require(other.Handle(unknown, input(Kind::Convert)) == tekito::EnglishOutcome::Taken &&
                    unknown.composition == L"hello ",
                "text that cannot be read is no sentence start");
    }
    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        tekito::EnglishTypingOptions options;
        options.smartPunctuation = true;
        options.bracketPairs = true;
        typing.SetOptions(options);
        StringDocument document;
        document.text = L"so ";
        type(typing, document, L"don't");
        Require(document.composition == L"don\u2019t" && typing.RawText() == L"don't",
                "curly quotes show the apostrophe curled, the word kept as typed");
        Require(typing.Handle(document, input(Kind::Commit)) == tekito::EnglishOutcome::Taken &&
                    document.text == L"so don\u2019t",
                "Enter commits it as shown");
        type(typing, document, L" \"");
        Require(document.text == L"so don\u2019t \u201C", "a quote after a space opens");
        type(typing, document, L"(");
        Require(document.text.ends_with(L"(|)"), "a bracket comes with its closing one");
        StringDocument dash;
        dash.text = L"word-";
        Require(typing.TranslateKey({Key{'-'}, 0}, L'-', tekito::keys::DefaultKeymap(), false)->kind == Kind::SmartPunctuation,
                "a hyphen outside a word may make a dash");
        Require(typing.Handle(dash, input(Kind::SmartPunctuation, L'-')) == tekito::EnglishOutcome::Taken &&
                    dash.text == L"word\u2014",
                "the second hyphen makes an em dash");
    }
    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        StringDocument document;
        document.text = L"see example.";
        type(typing, document, L"com");
        Require(document.text == L"see example.com" && !document.composing, "inside an address letters are typed as they are");
        Require(!typing.TranslateCharacter(L'7'), "a digit with no word is the application's");
        type(typing, document, L" ab");
        Require(typing.TranslateCharacter(L'7')->kind == Kind::EndWord, "and ends a word being typed");
        Require(typing.TranslateCharacter(L'.')->kind == Kind::Punctuation, "a period ends it as punctuation");
        Require(typing.TranslateKey({Key::Space, 0}, L' ', tekito::keys::DefaultKeymap(), true)->kind == Kind::Convert,
                "Space converts");
        Require(typing.LetsKeyThrough(input(Kind::Commit)) && typing.LetsKeyThrough(input(Kind::EndWord)),
                "Enter without the list, and a key ending the word, still reach the application");
        Require(typing.Handle(document, input(Kind::NextCandidate)) == tekito::EnglishOutcome::Taken &&
                    typing.Handle(document, input(Kind::NextCandidate)) == tekito::EnglishOutcome::Taken &&
                    document.composition == L"fixed" && !typing.LetsKeyThrough(input(Kind::Commit)),
                "Tab picks a candidate (the first is the word as typed), and Enter then only commits it");
        Require(typing.Handle(document, input(Kind::Cancel)) == tekito::EnglishOutcome::Taken &&
                    document.composition == L"ab",
                "Esc goes back to the word as typed");
    }
    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        StringDocument document;
        document.text = L"I have to ";
        type(typing, document, L"urn");
        (void)typing.Handle(document, input(Kind::Convert));
        type(typing, document, L"the");
        const auto rows = typing.Rows();
        Require(document.text == L"I have to urn " && rows.size() == 3 && rows[1].text == L"run the" &&
                    typing.Machine().Candidates()[1].text == L"the",
                "the word before, looked at again, is offered put right after the word as typed");
        Require(typing.Handle(document, input(Kind::Convert)) == tekito::EnglishOutcome::Taken &&
                    document.text == L"I have to urn ",
                "Space never takes it");
        tekito::EnglishInput pick = input(Kind::CandidateSelection);
        pick.candidateIndex = 1;
        Require(typing.Handle(document, pick) == tekito::EnglishOutcome::Taken && document.text == L"I have to run " &&
                    document.composition == L"the",
                "choosing it puts the word before right");
        Require(typing.Handle(document, input(Kind::Cancel)) == tekito::EnglishOutcome::Taken &&
                    document.text == L"I have to urn ",
                "Esc puts it back");
        (void)typing.Handle(document, pick);
        Require(typing.Handle(document, input(Kind::Commit)) == tekito::EnglishOutcome::Taken &&
                    document.text == L"I have to run the",
                "and Enter keeps it");

        // Second click on the already-highlighted candidate commits it with space.
        StringDocument clicked;
        clicked.text = L"I have to ";
        type(typing, clicked, L"urn");
        (void)typing.Handle(clicked, input(Kind::Convert));
        type(typing, clicked, L"the");
        Require(typing.Handle(clicked, pick) == tekito::EnglishOutcome::Taken &&
                    clicked.text == L"I have to run " && clicked.composition == L"the",
                "first click previews the candidate");
        Require(typing.Handle(clicked, pick) == tekito::EnglishOutcome::Taken &&
                    clicked.composition.empty() && clicked.text == L"I have to run the ",
                "second click on the highlighted candidate commits it with space");

        tekito::EnglishTyping off;
        off.SetEngine(&engine);
        tekito::EnglishTypingOptions options;
        options.wordBefore = false;
        off.SetOptions(options);
        StringDocument plain;
        plain.text = L"I have to ";
        type(off, plain, L"urn");
        (void)off.Handle(plain, input(Kind::Convert));
        type(off, plain, L"the");
        Require(off.Rows().size() == 2, "off, the word before is not offered");
    }
    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        tekito::UserLearningStore learned;
        typing.SetLearning(&learned, nullptr);
        StringDocument document;
        document.text = L"so ";
        type(typing, document, L"ab.");
        const auto counted = [&] {
            double mass = 0.0;
            for (const auto& preference : learned.Preferences()) mass += preference.alpha + preference.beta;
            return mass;
        };
        Require(counted() == 0.0, "a word left as it was shown teaches no choice");
        document.text += L" ";
        type(typing, document, L"cd");
        (void)typing.Handle(document, input(Kind::NextCandidate));
        (void)typing.Handle(document, input(Kind::NextCandidate));
        type(typing, document, L".");
        Require(document.text.ends_with(L"fixed.") && learned.Score(L"cd") == 0.0 && learned.Score(L"fixed") > 0.0 &&
                    counted() > 0.0,
                "a candidate the user picks is learned");
        StringDocument cycled;
        cycled.text = L"so ";
        type(typing, cycled, L"ef");
        (void)typing.Handle(cycled, input(Kind::Convert));
        (void)typing.Handle(cycled, input(Kind::Convert));
        type(typing, cycled, L"g");
        Require(cycled.text == L"so fixed " && learned.Score(L"ef", L"fixed") >= 0.0 &&
                    std::any_of(learned.Preferences().begin(), learned.Preferences().end(),
                                [](const auto& preference) { return preference.rawText == L"ef" && preference.alpha > 0.0; }),
                "so is one reached by pressing Space again");
    }
}

void TestFullWidthTyping() {
    using Kind = tekito::EnglishInput::Kind;
    using tekito::keys::Key;
    const FixedEngine engine;
    const auto input = [](Kind kind, wchar_t character = 0) {
        tekito::EnglishInput in;
        in.kind = kind;
        in.character = character;
        return in;
    };

    // TextWidth helpers: ASCII, space, half-width katakana with voiced marks,
    // and round-trip normalization back to ASCII.
    Require(tekito::ToFullWidth(L"Abc 123!?") == L"\xFF21\xFF42\xFF43\x3000\xFF11\xFF12\xFF13\xFF01\xFF1F",
            "ToFullWidth widens ASCII letters, digits, symbols and space");
    Require(tekito::ToFullWidth(L"\xFF71\xFF76\xFF9E\xFF8A\xFF9F\xFF73\xFF9E\xFF70\xFF61\xFF62\xFF63\xFF64\xFF65") ==
                L"\x30A2\x30AC\x30D1\x30F4\x30FC\x3002\x300C\x300D\x3001\x30FB",
            "ToFullWidth widens half-width katakana and combines voiced marks");
    Require(tekito::ToFullWidth(L"日本語abc") == L"日本語\xFF41\xFF42\xFF43",
            "ToFullWidth leaves kanji and kana unchanged");
    Require(tekito::ToHalfWidthAsciiText(L"\xFF21\xFF42\x3000\xFF11\xFF01日本語") == L"Ab 1!日本語",
            "ToHalfWidthAsciiText normalizes full-width ASCII and space back to ASCII");

    // English Auto mode with allFullWidth: words, candidates, boundaries,
    // idle digits/symbols/spaces, and word-before revision all stay full-width.
    {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        tekito::EnglishTypingOptions options;
        options.allFullWidth = true;
        typing.SetOptions(options);
        StringDocument document;
        const auto typeKeys = [&](std::wstring_view keys) {
            for (const wchar_t key : keys) {
                const auto in = typing.TranslateCharacter(key);
                Require(in.has_value(), "allFullWidth intercepts printable ASCII keys");
                Require(typing.Handle(document, *in) == tekito::EnglishOutcome::Taken,
                        "allFullWidth handles typed keys");
            }
        };

        typeKeys(L"hi");
        Require(document.composition == L"\xFF48\xFF49", "English word shows in full-width as typed");
        const auto rows = typing.Rows();
        Require(rows.size() == 2 && rows[0].text == L"\xFF48\xFF49" && rows[1].text == L"\xFF46\xFF49\xFF58\xFF45\xFF44",
                "English candidate rows show in full-width");
        Require(typing.Machine().Candidates()[0].text == L"hi",
                "internal candidates remain ASCII for lookups and learning");

        Require(typing.Handle(document, input(Kind::Convert)) == tekito::EnglishOutcome::Taken &&
                    document.composition == L"\xFF48\xFF49\x3000",
                "Space adds a full-width space after the word");
        typeKeys(L"7");
        Require(!document.composing && document.text == L"\xFF48\xFF49\x3000\xFF17",
                "a digit after a word finishes the word and inserts full-width");
        const auto idleSpace = typing.TranslateKey({Key::Space, 0}, L' ', tekito::keys::DefaultKeymap(), true);
        Require(idleSpace && idleSpace->kind == Kind::FullWidthChar &&
                    typing.Handle(document, *idleSpace) == tekito::EnglishOutcome::Taken,
                "idle Space inserts a full-width space");
        Require(document.text == L"\xFF48\xFF49\x3000\xFF17\x3000", "document holds full-width space");
        const auto idleDot = typing.TranslateCharacter(L'.');
        Require(idleDot && idleDot->kind == Kind::FullWidthChar &&
                    typing.Handle(document, *idleDot) == tekito::EnglishOutcome::Taken,
                "idle punctuation inserts full-width");
        Require(document.text == L"\xFF48\xFF49\x3000\xFF17\x3000\xFF0E", "document holds full-width period");

        // Word-before revision still matches full-width text in the document.
        StringDocument beforeDoc;
        beforeDoc.text = tekito::ToFullWidth(L"I have to ");
        tekito::EnglishTyping beforeTyping;
        beforeTyping.SetEngine(&engine);
        beforeTyping.SetOptions(options);
        for (const wchar_t key : std::wstring_view(L"urn")) {
            (void)beforeTyping.Handle(beforeDoc, *beforeTyping.TranslateCharacter(key));
        }
        (void)beforeTyping.Handle(beforeDoc, input(Kind::Convert));
        for (const wchar_t key : std::wstring_view(L"the")) {
            (void)beforeTyping.Handle(beforeDoc, *beforeTyping.TranslateCharacter(key));
        }
        const auto revisedRows = beforeTyping.Rows();
        Require(revisedRows.size() == 3 && revisedRows[1].text == tekito::ToFullWidth(L"run the"),
                "word-before revision works over full-width document text");
        tekito::EnglishInput pick = input(Kind::CandidateSelection);
        pick.candidateIndex = 1;
        Require(beforeTyping.Handle(beforeDoc, pick) == tekito::EnglishOutcome::Taken &&
                    beforeDoc.text == tekito::ToFullWidth(L"I have to run ") &&
                    beforeDoc.composition == tekito::ToFullWidth(L"the"),
                "picking word-before revision replaces the previous full-width word");

        // Direct mode never intercepts keys even when allFullWidth is enabled.
        typing.Reset();
        typing.Machine().SetInputMode(tekito::InputMode::Direct);
        Require(!typing.TranslateKey({Key::Space, 0}, L' ', tekito::keys::DefaultKeymap(), true),
                "Direct mode passes Space through untouched");
    }

    // Settings schema and SQLite persistence keep each mode's toggle separate.
    {
        const auto path = std::filesystem::temp_directory_path() / L"tekito-all-full-width-settings.db";
        std::error_code error;
        std::filesystem::remove(path, error);
        tekito::userdata::UserSettings saved;
        Require(!saved.english.allFullWidth && !saved.japanese.allFullWidth && !saved.mix.allFullWidth,
                "allFullWidth defaults to off in every mode");
        tekito::userdata::FindSetting(L"englishAllFullWidth")->set(saved, 1);
        tekito::userdata::FindSetting(L"japaneseAllFullWidth")->set(saved, 1);
        Require(saved.english.allFullWidth && saved.japanese.allFullWidth && !saved.mix.allFullWidth,
                "allFullWidth settings are independent per mode");
        {
            tekito::userdata::SqliteUserDictionaryRepository repo(path);
            Require(repo.Open() && repo.SaveSettings(saved), "allFullWidth settings save to SQLite");
        }
        tekito::userdata::UserSettings loaded;
        {
            tekito::userdata::SqliteUserDictionaryRepository repo(path);
            Require(repo.Open() && repo.LoadSettings(loaded), "allFullWidth settings load from SQLite");
        }
        Require(loaded.english.allFullWidth && loaded.japanese.allFullWidth && !loaded.mix.allFullWidth,
                "allFullWidth settings round-trip through SQLite");
        std::filesystem::remove(path, error);
    }

    // Issue #51: Auto Down arrow toggle + Plan A 1-9 candidate quick selection.
    {
        tekito::userdata::UserSettings defaults;
        Require(defaults.english.downSelectsCandidate && defaults.candidateNumberKeys,
                "Auto Down-enters-candidates and candidate number keys default to on");
        const auto onKeymap = tekito::userdata::KeymapFor(defaults, tekito::keys::Layout::Us);
        defaults.english.downSelectsCandidate = false;
        const auto offKeymap = tekito::userdata::KeymapFor(defaults, tekito::keys::Layout::Us);
        const auto typeWord = [](tekito::EnglishTyping& typing, StringDocument& document, std::wstring_view keys) {
            for (const wchar_t key : keys) {
                const auto in = typing.TranslateCharacter(key);
                Require(in.has_value() && typing.Handle(document, *in) == tekito::EnglishOutcome::Taken,
                        "typing letters succeeds");
            }
        };

        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        StringDocument doc;
        typeWord(typing, doc, L"teh");
        Require(!typing.Machine().IsCandidateNavigationActive(),
                "typing a word starts outside candidate navigation");
        // Digit while passively typing must not hijack candidate selection (e.g. gpt4).
        const auto passiveDigit = typing.TranslateKey({tekito::keys::Key::None, 0}, L'1', onKeymap, true);
        Require(passiveDigit && passiveDigit->kind == tekito::EnglishInput::Kind::EndWord,
                "digit while passively typing ends word instead of picking candidate");
        // Down with toggle OFF ends word; with toggle ON enters candidate navigation.
        const auto downOff = typing.TranslateKey({Key::Down, 0}, 0, offKeymap, true);
        Require(downOff && downOff->kind == tekito::EnglishInput::Kind::EndWord,
                "Down with toggle off ends the word for app cursor movement");
        const auto downOn = typing.TranslateKey({Key::Down, 0}, 0, onKeymap, true);
        Require(downOn && downOn->kind == tekito::EnglishInput::Kind::NextCandidate,
                "Down with toggle on enters the candidate list");
        Require(typing.Handle(doc, *downOn) == tekito::EnglishOutcome::Taken &&
                    typing.Machine().IsCandidateNavigationActive(),
                "Down activates candidate navigation in Auto");
        // Now 1-9 quickly select and commit the numbered candidate.
        const auto pick2 = typing.TranslateKey({tekito::keys::Key::None, 0}, L'2', onKeymap, true);
        Require(pick2 && pick2->kind == tekito::EnglishInput::Kind::CandidateSelection &&
                    pick2->commitCandidate && pick2->candidateIndex == 1u,
                "digit 2 during candidate navigation targets the second candidate to commit");
        const std::wstring expected = typing.Machine().Candidates()[1].text;
        Require(typing.Handle(doc, *pick2) == tekito::EnglishOutcome::Taken && !typing.Machine().IsActive() &&
                    doc.text == expected,
                "digit 2 immediately commits the second candidate in Auto");

        // After Space boundary (NOT candidate navigation), digits must stay digits ("teh 3").
        StringDocument spaceDoc;
        typeWord(typing, spaceDoc, L"teh");
        tekito::EnglishInput spaceInput;
        spaceInput.kind = tekito::EnglishInput::Kind::Convert;
        Require(typing.Handle(spaceDoc, spaceInput) == tekito::EnglishOutcome::Taken &&
                    !typing.Machine().IsCandidateNavigationActive(),
                "Space does not enter candidate navigation");
        const auto afterSpaceDigit = typing.TranslateKey({tekito::keys::Key::None, 0}, L'1', onKeymap, true);
        Require(afterSpaceDigit && afterSpaceDigit->kind == tekito::EnglishInput::Kind::EndWord,
                "digit after Space types the digit instead of picking a candidate");

        // With candidateNumberKeys OFF, digits do not select even during candidate navigation.
        tekito::EnglishTyping noNumTyping;
        tekito::EnglishTypingOptions noNumOpts;
        noNumOpts.numberKeys = false;
        noNumTyping.SetOptions(noNumOpts);
        noNumTyping.SetEngine(&engine);
        StringDocument noNumDoc;
        typeWord(noNumTyping, noNumDoc, L"teh");
        Require(noNumTyping.Handle(noNumDoc, *downOn) == tekito::EnglishOutcome::Taken &&
                    noNumTyping.Machine().IsCandidateNavigationActive(),
                "Down still enters candidate navigation with numberKeys off");
        const auto disabledDigit = noNumTyping.TranslateKey({tekito::keys::Key::None, 0}, L'1', onKeymap, true);
        Require(disabledDigit && disabledDigit->kind == tekito::EnglishInput::Kind::EndWord,
                "digit does not select a candidate when candidateNumberKeys is off");
    }
}

void TestTabAndShiftTabCandidateSelection() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(4));

    auto action = state.OnTab();
    Require(action.kind == tekito::ActionKind::ReplaceComposition, "Tab replaces composition");
    Require(action.text == L"candidate1", "Tab selects candidate 1");

    action = state.OnTab();
    Require(action.text == L"candidate2", "second Tab selects candidate 2");

    action = state.OnShiftTab();
    Require(action.text == L"candidate1", "Shift+Tab returns to candidate 1");

    action = state.OnSpace();
    Require(action.kind == tekito::ActionKind::CommitAndStartNext &&
                action.text == L"candidate1 " && !state.IsActive(),
            "Space confirms the current navigation candidate with one word boundary");
}

void TestCandidateClickAndArrowNavigationState() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(23));
    Require(!state.IsCandidateNavigationActive(),
            "normal composition does not start in candidate navigation");

    auto action = state.OnCandidateSelected(10);
    Require(action.text == L"candidate11" && state.IsCandidateNavigationActive(),
            "candidate click enters navigation at the clicked candidate");
    Require(state.SelectedIndex() == 10 && state.PageStart() == 10 &&
                state.VisibleCount() == 10,
            "clicked candidate and paging share the same selected index");

    action = state.OnNextCandidate();
    Require(action.text == L"candidate12" && state.SelectedIndex() == 11,
            "Down or Tab continues after the clicked candidate");
    action = state.OnPreviousCandidate();
    Require(action.text == L"candidate11" && state.SelectedIndex() == 10,
            "Up or Shift+Tab returns to the previous candidate");

    action = state.OnEnter();
    Require(action.kind == tekito::ActionKind::EndComposition &&
                action.text == L"candidate11" && !state.IsActive(),
            "Enter confirms the current clicked candidate without a newline");
}

void TestSemanticCandidateActions() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(3));

    auto action = state.OnNextCandidate();
    Require(action.text == L"candidate1",
            "semantic next-candidate action selects candidate 1");
    action = state.OnPreviousCandidate();
    Require(action.text == L"candidate3",
            "semantic previous-candidate action loops to the last candidate");
}

void TestInputModeDirectPassThrough() {
    tekito::InputStateMachine state;
    Require(state.Mode() == tekito::InputMode::Convert,
            "input core defaults to Convert mode");

    state.SetInputMode(tekito::InputMode::Direct);
    Require(state.Mode() == tekito::InputMode::Direct,
            "input core can enter Direct mode");
    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    Require(!state.IsActive(), "Direct mode does not start a composition");
    Require(state.OnNextCandidate().kind == tekito::ActionKind::None,
            "Direct mode does not handle candidate navigation");

    state.SetInputMode(tekito::InputMode::Convert);
    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    Require(state.IsActive(), "Convert mode restores composition handling");
}

void TestEnterCandidateNavigation() {
    tekito::InputStateMachine composing;
    composing.BeginOrUpdate(L"hello", MakeCandidates(3));
    auto action = composing.OnEnter();
    Require(action.kind == tekito::ActionKind::CommitBeforeNewline,
            "composing Enter commits and lets the newline through");
    Require(action.text == L"hello", "composing Enter commits the raw input as typed");
    Require(!composing.IsActive(), "composing Enter closes candidate session");

    tekito::InputStateMachine cycling;
    cycling.BeginOrUpdate(L"hello", MakeCandidates(3));
    [[maybe_unused]] auto selected = cycling.OnTab();
    action = cycling.OnEnter();
    Require(action.kind == tekito::ActionKind::EndComposition,
            "candidate-navigation Enter commits without inserting newline");
    Require(action.text == L"candidate1", "candidate-navigation Enter commits selected candidate only");
    Require(!cycling.IsActive(), "cycling Enter closes candidate session");

    // Space pressed again moves in the list: that is a choice too.
    tekito::InputStateMachine spaced;
    spaced.BeginOrUpdate(L"hello", MakeCandidates(3));
    [[maybe_unused]] auto first = spaced.OnSpace();
    [[maybe_unused]] auto second = spaced.OnSpace();
    Require(spaced.UserChose(), "Space pressed again is the user's choice");
    action = spaced.OnEnter();
    Require(action.kind == tekito::ActionKind::EndComposition,
            "Enter after choosing with Space commits without a newline");

    // Enter keeps the word as shown, even with a sure fix for it.
    std::vector<tekito::Candidate> fixes(2);
    fixes[0].text = L"teh";
    fixes[0].isOriginal = true;
    fixes[1].text = L"the";
    fixes[1].policyFlags = tekito::CandidatePolicyNormalize;
    tekito::InputStateMachine fixing;
    fixing.BeginOrUpdate(L"teh", fixes);
    Require(fixing.OnEnter().text == L"teh", "Enter keeps the word as typed; the fix stays a candidate");
}


void TestNoSkippedCandidatesAcrossFullCycle() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(37));

    for (std::size_t expected = 0; expected < 37; ++expected) {
        const auto action = state.OnTab();
        Require(state.SelectedIndex() == expected, "Space must visit every candidate in order");
        Require(action.text == L"candidate" + std::to_wstring(expected + 1),
                "live replacement must match selected candidate");
    }

    const auto loop = state.OnTab();
    Require(state.SelectedIndex() == 0, "full cycle loops to first candidate");
    Require(loop.text == L"candidate1", "loop text is candidate 1");
}

void TestPrintableAfterCyclingStartsCleanNextSession() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"old", MakeCandidates(3));
    [[maybe_unused]] auto selected = state.OnTab();
    const auto action = state.OnPrintable();
    Require(action.kind == tekito::ActionKind::CommitAndStartNext,
            "printable key after cycling commits previous candidate");
    Require(!state.IsActive(), "previous candidate session is reset before next word");
}

// Supplement 8 comparison: with boundary correction off, Space and
// punctuation keep what was typed; a second Space still converts.
void TestCorrectAtBoundaryOff() {
    const std::vector<tekito::Candidate> correctionCandidates{
        {L"Hello", tekito::SemanticLabel::None, false, 99.0, false,
         tekito::CandidatePolicyCorrect,
         tekito::CandidateSourceGeneratedEditDistance | tekito::CandidateSourceSingleEdit},
        {L"Hallo", tekito::SemanticLabel::Original, true},
    };
    tekito::InputStateMachine state;
    state.SetCorrectAtBoundary(false);
    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    const auto first = state.OnSpace();
    Require(first.text == L"Hallo " && state.State() == tekito::CompositionState::Boundary,
            "boundary correction off: Space keeps the typed word");
    const auto second = state.OnSpace();
    Require(second.text == L"Hello " && state.State() == tekito::CompositionState::Cycling,
            "boundary correction off: a second Space converts to the correction");

    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    const auto period = state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
    Require(period.text == L"Hallo.", "boundary correction off: punctuation keeps the typed word");

    state.BeginOrUpdate(L"Hallo", correctionCandidates);
    (void)state.OnSpace();
    (void)state.OnSpace();
    const auto picked = state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
    Require(picked.text.rfind(L"Hello", 0) == 0, "boundary correction off: a picked candidate is kept");
}

void TestPunctuationCommitsCurrentCandidateWithoutSpace() {
    for (const wchar_t punctuation : {L'.', L'!', L'?'}) {
        tekito::InputStateMachine composing;
        composing.BeginOrUpdate(L"neme", MakeCandidates(3));
        const auto rawPunctuation =
            composing.OnPunctuation(punctuation, tekito::PunctuationRole::SentenceTerminal);
        Require(rawPunctuation.kind == tekito::ActionKind::ReplaceComposition,
                "composing sentence punctuation replaces current composition");
        Require(rawPunctuation.text == std::wstring(L"neme") + punctuation,
                "composing sentence punctuation preserves raw input");
        Require(rawPunctuation.punctuationRole == tekito::PunctuationRole::SentenceTerminal,
                "sentence punctuation keeps its role");
        Require(!composing.IsActive(), "sentence punctuation closes candidate session");
    }

    for (const wchar_t punctuation : {L',', L':', L';'}) {
        tekito::InputStateMachine composing;
        composing.BeginOrUpdate(L"neme", MakeCandidates(3));
        const auto rawPunctuation =
            composing.OnPunctuation(punctuation, tekito::PunctuationRole::ClauseSeparator);
        Require(rawPunctuation.kind == tekito::ActionKind::ReplaceComposition,
                "composing separator punctuation replaces current composition");
        Require(rawPunctuation.text == std::wstring(L"neme") + punctuation,
                "composing separator punctuation preserves raw input");
        Require(rawPunctuation.punctuationRole == tekito::PunctuationRole::ClauseSeparator,
                "separator punctuation keeps its role");
        Require(!composing.IsActive(), "separator punctuation closes candidate session");
    }

    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    [[maybe_unused]] auto selected = state.OnTab();
    const auto action = state.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
    Require(action.kind == tekito::ActionKind::ReplaceComposition,
            "punctuation replaces current composition");
    Require(action.text == L"candidate1.", "punctuation commits selected candidate without space");
    Require(action.punctuationRole == tekito::PunctuationRole::SentenceTerminal,
            "sentence punctuation keeps its role");
    Require(!state.IsActive(), "punctuation closes candidate session");

    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    selected = state.OnTab();
    const auto separator = state.OnPunctuation(L',', tekito::PunctuationRole::ClauseSeparator);
    Require(separator.text == L"candidate1,", "separator commits without space");
    Require(separator.punctuationRole == tekito::PunctuationRole::ClauseSeparator,
            "separator punctuation keeps its role");
}

void TestCancelRestoresRawInput() {
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    [[maybe_unused]] auto selected = state.OnTab();
    const auto action = state.OnCancel();
    Require(action.kind == tekito::ActionKind::RestoreOriginal,
            "candidate-navigation Esc restores current composition");
    Require(action.text == L"raw", "cancel restores exact raw input");
    Require(state.IsActive() && !state.IsCandidateNavigationActive(),
            "candidate-navigation Esc returns to normal composition");

    const auto secondCancel = state.OnCancel();
    Require(secondCancel.kind == tekito::ActionKind::ReplaceComposition && !state.IsActive(),
            "Esc outside candidate navigation closes the composition");

    // "teh " corrected on Space, then Esc: "teh " as typed, space and all.
    state.BeginOrUpdate(L"raw", MakeCandidates(3));
    [[maybe_unused]] const auto spaced = state.OnSpace();
    const auto afterSpace = state.OnCancel();
    Require(afterSpace.kind == tekito::ActionKind::ReplaceComposition && !state.IsActive(),
            "Esc after Space closes the composition");
    Require(afterSpace.text == L"raw ", "Esc after Space keeps the space that was typed");
}

void TestConversionEngineBoundary() {
    const auto engine = tekito::CreateDefaultConversionEngine();
    Require(engine != nullptr, "default conversion engine is available");
    const auto result = engine->Convert({L"Neme"});
    Require(!result.candidates.empty(), "conversion result returns candidates");
    Require(result.candidates.front().text == L"Neme",
            "conversion boundary preserves the Phase 0 original candidate");
}

void TestCandidateEngine() {
    const tekito::BuiltinLexiconProvider builtinLexicon;
    tekito::CandidateEngine engine(builtinLexicon);
    const auto candidates = engine.Generate(L"Neme");
    Require(candidates.size() >= 5, "demo engine produces enough candidates");
    Require(candidates[0].id == 1 && candidates[1].id == 2, "candidate ids follow display order");
    Require(candidates[0].replaceSpan.start == 0 && candidates[0].replaceSpan.length == 4,
            "candidate replace span covers current input block");
    Require(candidates[0].text == L"Neme" && candidates[0].isOriginal,
            "capitalized unknown token is protected as original");
    Require(candidates[0].isProtected &&
                HasFlag(candidates[0].policyFlags, tekito::CandidatePolicyProtect),
            "protected original carries protect policy");
    Require(candidates[1].text == L"Name", "Name remains selectable after protected original");
    Require(candidates[1].dictionaryEntryId == L"embedded:name",
            "generated correction points at embedded dictionary entry");

    const auto lowerCandidates = engine.Generate(L"neme");
    Require(lowerCandidates[0].text == L"name", "lowercase neme stays lowercase");
    Require(lowerCandidates[1].text == L"neme" && lowerCandidates[1].isOriginal,
            "generated correction keeps original candidate near the top");

    tekito::ConversionRequest runTogether;
    runTogether.rawText = L"seeyouonmonday";
    (void)engine.Convert(runTogether);  // An engine with a dictionary alone has no frequencies: no split, no crash.

    tekito::ConversionRequest todayRequest;
    todayRequest.rawText = L"today";
    const auto today = engine.Convert(todayRequest).candidates;
    const auto firstDate = std::find_if(today.begin(), today.end(), [](const auto& candidate) {
        return candidate.text.find(L"-") != std::wstring::npos;  // 2026-09-29
    });
    Require(firstDate != today.end() && firstDate != today.begin() && today.front().text == L"today",
            "today offers the date after the word as typed");
    Require(tekito::SpaceBoundaryPolicy{}.SelectCorrection(L"today", today) != std::optional<std::size_t>(
                static_cast<std::size_t>(firstDate - today.begin())),
            "a date is never put in by Space");
    todayRequest.options.special.dates = false;
    const auto plainToday = engine.Convert(todayRequest).candidates;
    Require(std::none_of(plainToday.begin(), plainToday.end(),
                         [](const auto& candidate) { return candidate.text.find(L"-") != std::wstring::npos; }),
            "with dates off, today is only the word");

    const auto heCandidates = engine.Generate(L"he");
    Require(heCandidates.size() > 1 && heCandidates.front().text == L"he" &&
                heCandidates.front().isOriginal,
            "valid he remains the first original while suggestions stay available");
    Require(std::none_of(heCandidates.begin(), heCandidates.end(), [](const auto& candidate) {
                return !candidate.isOriginal &&
                       HasFlag(candidate.policyFlags, tekito::CandidatePolicyCorrect);
            }),
            "valid he suggestions are not promoted to automatic corrections without context");
    Require(HasFlag(lowerCandidates[0].policyFlags, tekito::CandidatePolicyCorrect) &&
                HasFlag(lowerCandidates[0].sourceFlags, tekito::CandidateSourceGeneratedEditDistance),
            "lowercase neme is a generated correction candidate");

    const auto halloCandidates = engine.Generate(L"Hallo");
    Require(std::any_of(halloCandidates.begin(), halloCandidates.end(),
                        [](const auto& candidate) { return candidate.text == L"Hello"; }),
            "one-edit correction keeps Hallo -> Hello");

    const auto niceCandidates = engine.Generate(L"Nice");
    Require(std::none_of(niceCandidates.begin(), niceCandidates.end(),
                         [](const auto& candidate) { return candidate.text == L"Name"; }),
             "two generic substitutions do not turn Nice into Name");

    const auto acronymCandidates = engine.Generate(L"NASA");
    Require(acronymCandidates[0].text == L"NASA" && acronymCandidates[0].isOriginal,
            "all caps token is protected");

    const auto mixedCandidates = engine.Generate(L"iPhone");
    Require(mixedCandidates[0].text == L"iPhone" && mixedCandidates[0].isOriginal,
            "mixed case token is protected");

    const auto codeLikeCandidates = engine.Generate(L"ESP32-C6");
    Require(codeLikeCandidates[0].text == L"ESP32-C6" && codeLikeCandidates[0].isOriginal,
            "code-like token is protected");

    const auto iCandidates = engine.Generate(L"i");
    Require(iCandidates[0].text == L"I", "i normalizes to I");
    Require(iCandidates[0].dictionaryEntryId == L"embedded:i",
            "normalization candidate points at embedded dictionary entry");
    Require(HasFlag(iCandidates[0].policyFlags, tekito::CandidatePolicyNormalize),
            "i correction is marked as normalization");
    Require(iCandidates[1].isOriginal, "i original remains selectable");

    const auto imCandidates = engine.Generate(L"im");
    Require(imCandidates[0].text == L"I'm", "im normalizes to I'm");

    const auto iveCandidates = engine.Generate(L"ive");
    Require(iveCandidates[0].text == L"I've", "ive normalizes to I've");
    Require(iveCandidates[1].text == L"ive" && iveCandidates[1].isOriginal,
            "ive original remains selectable");

    const auto transposedCandidates = engine.Generate(L"hte");
    Require(transposedCandidates[0].text == L"the", "transposed letters correct through edit distance");
    Require(transposedCandidates[0].score == 99.0, "transposition counts as one edit");
    Require(HasFlag(transposedCandidates[0].sourceFlags, tekito::CandidateSourceTransposition),
            "transposition correction carries source flag");
    Require(transposedCandidates[1].text == L"hte" && transposedCandidates[1].isOriginal,
            "transposition keeps original candidate near the top");

    const auto repeatedKeyCandidates = engine.Generate(L"meeet");
    Require(repeatedKeyCandidates[0].text == L"meet", "repeated key typo corrects to lexicon word");
    Require(HasFlag(repeatedKeyCandidates[0].sourceFlags, tekito::CandidateSourceRepeatedKey),
            "repeated key correction carries source flag");
    Require(repeatedKeyCandidates[1].text == L"meeet" && repeatedKeyCandidates[1].isOriginal,
            "repeated key correction keeps original candidate near the top");

    const auto missingCharacterCandidates = engine.Generate(L"thnk");
    Require(missingCharacterCandidates[0].text == L"think", "missing character typo corrects to lexicon word");
    Require(HasFlag(missingCharacterCandidates[0].sourceFlags, tekito::CandidateSourceMissingCharacter),
            "missing character correction carries source flag");
    Require(missingCharacterCandidates[1].text == L"thnk" && missingCharacterCandidates[1].isOriginal,
            "missing character correction keeps original candidate near the top");

    const auto extraCharacterCandidates = engine.Generate(L"becausee");
    Require(extraCharacterCandidates[0].text == L"because", "extra character typo corrects to lexicon word");
    Require(HasFlag(extraCharacterCandidates[0].sourceFlags, tekito::CandidateSourceExtraCharacter),
            "extra character correction carries source flag");
    Require(extraCharacterCandidates[1].text == L"becausee" && extraCharacterCandidates[1].isOriginal,
            "extra character correction keeps original candidate near the top");

    const auto prefixCandidates = engine.Generate(L"n");
    Require(prefixCandidates[0].text == L"name", "one-letter prefix exposes lexicon completion");
    Require(prefixCandidates[1].text == L"n" && prefixCandidates[1].isOriginal,
            "prefix completion keeps original candidate near the top");
    Require(HasFlag(prefixCandidates[0].policyFlags, tekito::CandidatePolicySuggestOnly),
            "prefix completion is suggest-only");
    Require(HasFlag(prefixCandidates[0].sourceFlags, tekito::CandidateSourceCompletion),
            "prefix completion carries source flag");

    const auto susCandidates = engine.Generate(L"sus");
    Require(susCandidates[0].text == L"sus" && susCandidates[0].isOriginal,
            "slang remains original candidate 1");
    Require(susCandidates[0].dictionaryEntryId == L"tekito-owned:sus",
            "slang original points at TEKITO-owned entry");
    Require(susCandidates[0].isProtected &&
                HasFlag(susCandidates[0].sourceFlags, tekito::CandidateSourceTekitoOwnedSlang),
            "slang original is TEKITO-owned protected data");
    Require(susCandidates.size() > 1 && susCandidates[1].text == L"suspicious",
            "slang standard form remains optional");
    Require(HasFlag(susCandidates[1].policyFlags, tekito::CandidatePolicyExpand),
            "slang standard form is an expansion candidate");

    const auto lolCandidates = engine.Generate(L"lol");
    Require(lolCandidates[0].text == L"lol" && lolCandidates[0].isOriginal,
            "lol remains original candidate 1");
    Require(lolCandidates.size() > 1 && lolCandidates[1].text == L"laughing out loud",
            "lol expansion remains optional");

    const auto nocapCandidates = engine.Generate(L"nocap");
    Require(nocapCandidates[0].text == L"nocap" && nocapCandidates[0].isOriginal,
            "nocap remains original candidate 1");
    Require(nocapCandidates.size() > 1 && nocapCandidates[1].text == L"no cap",
            "nocap standard form remains optional");

    const auto idkCandidates = engine.Generate(L"idk");
    Require(idkCandidates[0].text == L"idk" && idkCandidates[0].isOriginal,
            "idk remains original candidate 1");
    Require(idkCandidates.size() > 1 && idkCandidates[1].text == L"I don't know",
            "idk expansion remains optional");

    const auto happyCandidates = engine.Generate(L"Happy");
    Require(happyCandidates[0].text == L"Happy" && happyCandidates[0].isOriginal,
            "correct emotion word remains candidate 1");
    Require(happyCandidates.size() > 1 && happyCandidates[1].label == tekito::SemanticLabel::Emoji,
            "emotion word exposes emoji as optional candidate");
    Require(happyCandidates[1].dictionaryEntryId == L"emoji:happy",
            "emoji candidate points at emoji entry");
    Require(HasFlag(happyCandidates[1].policyFlags, tekito::CandidatePolicyEmoji) &&
                HasFlag(happyCandidates[1].sourceFlags, tekito::CandidateSourceEmoji),
            "emoji candidate carries emoji policy and source");
}

void TestBuiltinLexiconData() {
    std::unordered_set<std::wstring> rawEntries;

    for (const auto& entry : tekito::BuiltinLexicon()) {
        Require(!entry.raw.empty(), "builtin lexicon raw text is not empty");
        Require(rawEntries.insert(std::wstring(entry.raw)).second,
                "builtin lexicon raw entries are unique");

        for (const wchar_t ch : entry.raw) {
            Require(!std::iswalpha(ch) || !std::iswupper(ch),
                    "builtin lexicon raw text is lowercase-normalized");
        }
    }
}

void TestBuiltinLexiconProvider() {
    const tekito::BuiltinLexiconProvider provider;
    const auto entries = provider.Entries();
    Require(entries.size() == tekito::BuiltinLexicon().size(),
            "builtin provider exposes the existing lexicon data");
    Require(!entries.empty(), "builtin provider exposes at least one entry");

    tekito::CandidateGenerator generator(provider);
    const auto candidates = generator.Generate(L"Neme");
    Require(!candidates.empty() && candidates.front().text == L"Neme",
            "candidate generator can consume an injected lexicon provider");

    tekito::CandidateEngine engine(provider);
    Require(engine.Generate(L"Neme").front().text == L"Neme",
            "conversion engine keeps the generator compatibility wrapper");
}

void TestExternalLexiconProvider() {
    const auto path = std::filesystem::temp_directory_path() /
                      L"tekito-external-lexicon-test.txt";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "# generated ESDB word-list\n"
               << "60 A: example <n>\n"
               << "he\n"
               << "Hello\n"
               << "hello\n"
               << "not-a-word!\n"
               << "there\tmetadata\n"
               ;
    }

    Require(tekito::ExternalLexiconProvider::BuildIndex(path),
            "external lexicon builds its local search index");
    const tekito::ExternalLexiconProvider provider(path);
    Require(provider.IsLoaded(), "external lexicon reports an indexed data pack");
    Require(tekito::ExternalLexiconProvider::DefaultPath().is_absolute(),
            "external lexicon default path is absolute");
    Require(provider.IndexEntryCount() > 0 && provider.DataPath().is_absolute() &&
                provider.DataIndexPath().is_absolute(),
            "external lexicon exposes indexed diagnostics without materializing the word list");
    std::vector<std::wstring> words;
    bool hasExternalSource = false;
    provider.Visit([&](const auto& entry) {
        words.emplace_back(entry.raw);
        hasExternalSource = hasExternalSource ||
                            HasFlag(entry.sourceFlags,
                                    tekito::CandidateSourceExternalLexicon);
    });
    std::sort(words.begin(), words.end());
    words.erase(std::unique(words.begin(), words.end()), words.end());
    Require(provider.Entries().empty(),
            "external lexicon does not materialize the full pack in Entries");
    Require(words.size() == 4,
            "external lexicon normalizes and de-duplicates word-list rows");
    Require(std::find(words.begin(), words.end(), L"he") != words.end(),
            "external lexicon normalizes words to lowercase");
    Require(hasExternalSource, "external lexicon preserves source metadata");

    std::vector<std::wstring> exactWords;
    provider.Find({tekito::LexiconQuery::Kind::Exact, L"HELLO"}, [&](const auto& entry) {
        exactWords.emplace_back(entry.raw);
    });
    Require(exactWords.size() == 2,
            "external exact query uses the indexed word range");

    std::vector<std::wstring> prefixWords;
    provider.Find({tekito::LexiconQuery::Kind::Prefix, L"he"}, [&](const auto& entry) {
        prefixWords.emplace_back(entry.raw);
    });
    Require(std::find(prefixWords.begin(), prefixWords.end(), L"he") != prefixWords.end() &&
                std::find(prefixWords.begin(), prefixWords.end(), L"hello") != prefixWords.end(),
            "external prefix query returns only matching indexed rows");

    const tekito::CandidateGenerator generator(provider);
    const auto candidates = generator.Generate(L"helo");
    Require(std::any_of(candidates.begin(), candidates.end(),
                        [](const auto& candidate) {
                            return candidate.text == L"helo" && candidate.isOriginal;
                        }),
            "candidate generator can consume an external lexicon");
    Require(std::any_of(candidates.begin(), candidates.end(),
                        [](const auto& candidate) {
                            return candidate.text == L"hello" &&
                                   HasFlag(candidate.sourceFlags,
                                           tekito::CandidateSourceExternalLexicon);
                        }),
            "external lexicon correction carries its source metadata");

    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(tekito::ExternalLexiconProvider::IndexPath(path), error);
}

void TestWikipediaCommonMisspellingsProvider() {
    const auto path = std::filesystem::temp_directory_path() /
                      L"tekito-wikipedia-common-misspellings-test.tsv";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "definately\tdefinitely\n"
               << "occured\toccurred\n"
               << "seperate\tseparate\n";
    }

    Require(tekito::WikipediaCommonMisspellingsProvider::BuildIndex(path),
            "Wikipedia misspelling pack builds its local index");
    const tekito::WikipediaCommonMisspellingsProvider provider(path);
    Require(provider.IsLoaded(), "Wikipedia misspelling pack loads its indexed data");
    Require(tekito::WikipediaCommonMisspellingsProvider::DefaultPath().is_absolute(),
            "Wikipedia misspelling default path is absolute");

    std::vector<std::wstring> corrections;
    provider.Find(L"DEFINATELY", [&](const auto& entry) {
        corrections.emplace_back(entry.correction);
    });
    Require(corrections.size() == 1 && corrections.front() == L"definitely",
            "Wikipedia provider performs case-insensitive indexed lookup");
    Require(provider.IndexPath(path).extension() == L".idx",
            "Wikipedia provider uses a sidecar index");

    const tekito::BuiltinLexiconProvider lexicon;
    const tekito::CandidateGenerator generator(lexicon, provider);
    for (const auto& pair : {std::pair{L"definately", L"definitely"},
                             std::pair{L"seperate", L"separate"},
                             std::pair{L"occured", L"occurred"}}) {
        const auto candidates = generator.Generate(pair.first);
        const auto it = std::find_if(candidates.begin(), candidates.end(),
                                     [&](const auto& candidate) {
                                         return candidate.text == pair.second;
                                     });
        Require(it != candidates.end(),
                "Wikipedia-derived spelling correction is generated as a candidate");
        Require(HasFlag(it->sourceFlags,
                        tekito::CandidateSourceWikipediaMisspelling),
                "Wikipedia correction keeps its independent source metadata");
        Require(HasFlag(it->policyFlags, tekito::CandidatePolicyCorrect),
                "Wikipedia correction uses the normal correction policy");
    }

    const auto correct = generator.Generate(L"definitely");
    Require(std::none_of(correct.begin(), correct.end(), [](const auto& candidate) {
                return HasFlag(candidate.sourceFlags,
                               tekito::CandidateSourceWikipediaMisspelling);
            }),
            "a correct word does not receive a Wikipedia misspelling mapping");

    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(tekito::WikipediaCommonMisspellingsProvider::IndexPath(path), error);
}

void TestUserDataRoot() {
    // One folder holds the user's data and, unless TEKITO_DATA_PACK_DIR
    // says otherwise, the Data Packs.
    const auto saved = tekito::EnvironmentPath("TEKITO_DATA_PACK_DIR");
    const auto root = tekito::UserDataRoot();
    Require(!root.empty() && root.filename() == L"TEKITO", "the user's data is in a TEKITO folder");
    Require(tekito::userdata::DefaultUserDatabasePath() == root / L"user.db", "user.db is in it");
    _wputenv_s(L"TEKITO_DATA_PACK_DIR", L"");
    Require(tekito::DataPackRoot() == root / L"data", "the Data Packs are in its data folder");
    _wputenv_s(L"TEKITO_DATA_PACK_DIR", saved.c_str());
    Require(tekito::DataPackRoot() == tekito::AbsolutePath(saved) || saved.empty(),
            "TEKITO_DATA_PACK_DIR moves only the Data Packs");
}

// The user's TSV files: words read again as soon as a file changes.
void TestLiveWords() {
    using tekito::userdata::LiveWord;
    const auto words = tekito::userdata::ParseLiveWords(
        "\xEF\xBB\xBF# weather\n"
        "てんき\t晴れ 18℃\ta note\n"
        "テンキ\t曇り\r\n"
        "weather\tSunny, 18°C\n"
        "no tab here\n"
        "かな漢字\tx\n"
        "ok\t\n");
    Require(words.size() == 3 && words[0] == LiveWord{L"てんき", L"晴れ 18℃", true} &&
                words[1] == LiveWord{L"てんき", L"曇り", true} && words[2] == LiveWord{L"weather", L"Sunny, 18°C", false},
            "a kana reading is a Japanese word, letters an English one; the rest is passed over");

    const auto folder = std::filesystem::temp_directory_path() / L"tekito-live-words-test";
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    tekito::userdata::LiveWordFiles files(folder);
    auto now = std::chrono::steady_clock::now();
    Require(!files.Refresh(now) && files.Words().empty(), "no folder: no words");
    std::filesystem::create_directories(folder);
    const auto write = [&](const wchar_t* name, std::string_view text) {
        std::ofstream output(folder / name, std::ios::binary | std::ios::trunc);
        output << text;
    };
    write(L"weather.tsv", "てんき\t晴れ\n");
    Require(!files.Refresh(now + std::chrono::milliseconds(10)), "looked at no more often than asked");
    now += std::chrono::seconds(2);
    Require(files.Refresh(now) && files.Words().size() == 1 && files.Words()[0].word == L"晴れ", "a new file is read");
    write(L"weather.tsv", "てんき\t雨のち晴れ\n");
    write(L"other.txt", "てんき\tx\n");
    now += std::chrono::seconds(2);
    Require(files.Refresh(now) && files.Words().size() == 1 && files.Words()[0].word == L"雨のち晴れ",
            "a changed file is read again; files that are not .tsv are not");
    now += std::chrono::seconds(2);
    Require(!files.Refresh(now), "nothing changed: nothing read");
    std::filesystem::remove(folder / L"weather.tsv", ignored);
    now += std::chrono::seconds(2);
    Require(files.Refresh(now) && files.Words().empty(), "a file taken away takes its words");
    std::filesystem::remove_all(folder, ignored);
}

void TestInstalledDataPacks() {
    Require(std::filesystem::exists(tekito::ExternalLexiconProvider::DefaultPath()),
            "installed Standard English Data Pack file exists at the default path");
    Require(std::filesystem::exists(tekito::ExternalLexiconProvider::IndexPath(
                tekito::ExternalLexiconProvider::DefaultPath())),
            "installed Standard English Data Pack index exists at the default path");
    const tekito::ExternalLexiconProvider lexicon(
        tekito::ExternalLexiconProvider::DefaultPath());
    Require(lexicon.IsLoaded(),
            "installed Standard English Data Pack loads through the default path");
    for (const auto& word : {L"world", L"tomorrow", L"yesterday", L"definitely",
                             L"received", L"message", L"separate", L"address",
                             L"anthropomorphization", L"archimedean", L"cellpadding",
                             L"compatibilities", L"correctors", L"differentiations",
                             L"disputandum", L"drumless", L"endoliths", L"extremophile",
                             L"futhark", L"futhorc", L"geometers", L"hydrophile",
                             L"hydrophobe", L"interpretor", L"johannine", L"mccarthyist",
                             L"milieux", L"millennialism", L"octahedra", L"papanicolaou",
                             L"parallelly", L"premillennial", L"premonstratensians",
                             L"prolegomena", L"repartition", L"resignment",
                             L"unmaneuverable", L"unmanoeuvrable"}) {
        bool found = false;
        lexicon.Find({tekito::LexiconQuery::Kind::Exact, word},
                     [&](const auto&) { found = true; });
        Require(found, "Standard English Data Pack serves required words through its index");
    }

    const tekito::WikipediaCommonMisspellingsProvider wikipedia(
        tekito::WikipediaCommonMisspellingsProvider::DefaultPath());
    Require(wikipedia.IsLoaded(),
            "installed Wikipedia correction Data Pack loads through the default path");
    std::vector<std::wstring> apenninesCorrections;
    wikipedia.Find(L"apenines", [&](const auto& entry) {
        apenninesCorrections.emplace_back(entry.correction);
    });
    Require(apenninesCorrections.size() == 1 && apenninesCorrections.front() == L"Apennines",
            "Wikipedia correction index deduplicates case-only source rows");
    std::vector<std::wstring> semanticCorrections;
    wikipedia.Find(L"muhammadan", [&](const auto& entry) {
        semanticCorrections.emplace_back(entry.correction);
    });
    Require(semanticCorrections.empty(),
            "Wikipedia correction pack excludes semantic replacement rows");
    const tekito::CandidateEngine engine;
    for (const auto& pair : {std::pair{L"definately", L"definitely"},
                             std::pair{L"recieved", L"received"},
                             std::pair{L"seperate", L"separate"},
                             std::pair{L"adress", L"address"}}) {
        const auto candidates = engine.Generate(pair.first);
        Require(std::any_of(candidates.begin(), candidates.end(), [&](const auto& candidate) {
                    return candidate.text == pair.second &&
                           HasFlag(candidate.sourceFlags,
                                   tekito::CandidateSourceWikipediaMisspelling);
                }),
                "default conversion engine uses the installed Wikipedia Provider");
    }

    const tekito::ExternalSlangProvider social(
        tekito::PackDirectory(L"social-expression") / L"entries.tsv",
        tekito::CandidateSourceSocialExpression);
    Require(social.IsLoaded(), "Social Expressions Data Pack loads through its index");
    bool socialFound = false;
    social.Find({tekito::LexiconQuery::Kind::Exact, L"lol"}, [&](const auto& entry) {
        socialFound = socialFound ||
            (HasFlag(entry.sourceFlags, tekito::CandidateSourceSocialExpression) &&
             entry.socialRange >= tekito::SocialRangeFamiliar &&
             (entry.candidateLabel == tekito::SemanticLabel::Reaction ||
              entry.candidateLabel == tekito::SemanticLabel::Emoji));
    });
    Require(socialFound, "Social Expressions provider serves chat candidates without auto policy");

    const tekito::ExternalSlangProvider phonetic(
        tekito::PackDirectory(L"japanese-phonetic") / L"entries.tsv",
        tekito::CandidateSourceJapanesePhonetic);
    Require(phonetic.IsLoaded(), "Japanese Phonetic Data Pack loads through its index");
    bool phoneticFound = false;
    phonetic.Find({tekito::LexiconQuery::Kind::Exact, L"konpyuutaa"}, [&](const auto& entry) {
        phoneticFound = entry.candidate == L"computer" &&
                        HasFlag(entry.candidatePolicyFlags, tekito::CandidatePolicySuggestOnly);
    });
    Require(phoneticFound, "Japanese phonetic provider serves suggestion-only candidates");
}

void TestChatAbbreviationsStayAsTyped() {
    // Spellings in TEKITO's own slang list are meant, even when they are one
    // edit away from a common word (brb/bob, omw/bmw, thx/the).
    const auto engine = tekito::CreateDefaultConversionEngine();
    for (const int range : {0, 1}) {
        for (const auto* raw : {L"brb", L"cya", L"omw", L"thx", L"ngl", L"tbh", L"smh",
                                L"pls", L"ttyl", L"yall", L"gonna", L"idk"}) {
            tekito::ConversionRequest request;
            request.rawText = raw;
            request.options.socialExpressionRange = range;
            const auto candidates = engine->Convert(request).candidates;
            tekito::InputStateMachine state;
            state.BeginOrUpdate(raw, candidates);
            if (state.OnSpace().text != std::wstring(raw) + L" ") {
                std::wcerr << L"[chat abbreviation] " << raw << L" range " << range << L"\n";
            }
            Require(!candidates.empty() && candidates.front().text == raw &&
                        candidates.front().isProtected,
                    "a listed chat abbreviation is kept as typed");
        }
    }

    const auto brb = engine->Convert({L"brb"}).candidates;
    const auto meaning = std::find_if(brb.begin(), brb.end(), [](const auto& candidate) {
        return candidate.text == L"be right back";
    });
    const auto lookAlike = std::find_if(brb.begin(), brb.end(), [](const auto& candidate) {
        return candidate.text == L"bob";
    });
    Require(meaning != brb.end() && (lookAlike == brb.end() || meaning < lookAlike),
            "an abbreviation's meaning is offered ahead of spelling look-alikes");

    // Wiktionary lists "teh" too, but only TEKITO's own lists protect a word.
    tekito::InputStateMachine typo;
    typo.BeginOrUpdate(L"teh", engine->Convert({L"teh"}).candidates);
    Require(typo.OnSpace().text == L"the ",
            "a common typo that an external slang list contains is still corrected");
}

void TestTypoChannel() {
    // The slip table is read from its rows; a key that is no letter costs
    // the dearest of its kind.
    const auto path = std::filesystem::temp_directory_path() / L"tekito-typo-channel-test.tsv";
    {
        std::ofstream file(path, std::ios::binary);
        file << "sub\ta\ts\t2.5\nsub\ta\tp\t4.0\ndel-double\tl\t\t1.0\ndel-single\tl\t\t2.0\n"
                "ins-repeat\t\t\t2.0\nins-near\t\t\t3.0\nins-other\t\t\t3.5\ntrans\th\tt\t1.5\n"
                "trans-default\t\t\t1.8\nfirst-sub\t\t\t0.5\nnot a row\n";
    }
    tekito::TypoChannel channel;
    const bool loaded = channel.Load(path);
    std::filesystem::remove(path);
    const auto costs = [](double value, double expected) { return std::abs(value - expected) < 1e-9; };
    Require(loaded && costs(channel.Substitution(L'a', L's', false), 2.5) &&
                costs(channel.Substitution(L'A', L's', true), 3.0) && channel.Substitution(L'a', L'1', false) >= 4.0,
            "a key for another costs its rate, more in the first letter");
    Require(costs(channel.Missing(L'l', L'l', false), 1.0) && costs(channel.Missing(L'e', L'l', false), 2.0),
            "a letter left out costs less where it is doubled");
    Require(costs(channel.Extra(L'l', L'l', L'o', false), 2.0) && costs(channel.Extra(L'e', L'r', L'x', false), 3.0) &&
                costs(channel.Extra(L'a', L'p', L'b', false), 3.5),
            "a key added costs by whether it repeats or neighbors a key around it");
    Require(costs(channel.Transposition(L'h', L't', false), 1.5) && costs(channel.Transposition(L'x', L'q', false), 1.8),
            "two letters swapped cost their pair's rate, or the usual one");
    Require(!tekito::TypoChannel().Load(std::filesystem::temp_directory_path() / L"tekito-no-such-table.tsv"),
            "a missing slip table is not read");

    const tekito::TypoModel model(&channel);
    Require(model.HasChannel() && !tekito::TypoModel().HasChannel() && model.ErrorCost(L"sat", L"sat") == 0.0 &&
                model.ErrorCost(L"sst", L"sat") < model.ErrorCost(L"set", L"sat") &&
                model.ErrorCost(L"hello", L"hello") == 0.0 && model.ErrorCost(L"helo", L"hello") < model.ErrorCost(L"heo", L"hello"),
            "the channel costs a typed word by the slips that make it");

    // With the pack: a word news text writes stays as typed when the
    // closest word would need unlikely slips (signup is not sign with two
    // keys added), and a common slip is still put right.
    if (tekito::TypoChannel::Default() != nullptr) {
        const auto engine = tekito::CreateDefaultConversionEngine();
        for (const auto& [typed, meant] : {std::pair{L"signup", L"signup "}, {L"teh", L"the "}, {L"recieve", L"receive "}}) {
            tekito::InputStateMachine state;
            state.BeginOrUpdate(typed, engine->Convert({typed}).candidates);
            const auto written = state.OnSpace().text;
            if (written != meant) std::wcerr << L"[typo channel] " << typed << L" -> " << written << L"\n";
            Require(written == meant, "slips are put right by how likely they are");
        }
    }
}

void TestTypoModelBoundary() {
    const tekito::TypoModel model;
    const auto repeated = model.Compare(L"meeet", L"meet");
    Require(repeated.repeatedKey && repeated.distance == 1,
            "typo model detects repeated-key evidence generically");

    const auto transposition = model.Compare(L"hte", L"the");
    Require(transposition.transposition && transposition.distance == 1,
            "typo model detects transposition evidence generically");

    const auto neighbor = model.Compare(L"gopd", L"good");
    Require(neighbor.qwertyNeighbor && neighbor.distance == 1,
            "typo model detects QWERTY-neighbor evidence generically");

    // Slips a hand makes, and words the dictionary lacks typed as meant.
    for (const auto& [typed, word] : {std::pair{L"teh", L"the"}, {L"wiht", L"with"}, {L"gopd", L"good"},
                                      {L"helllo", L"hello"}, {L"recieve", L"receive"}, {L"tommorow", L"tomorrow"},
                                      {L"problme", L"problem"}, {L"jsut", L"just"}}) {
        Require(tekito::IsPlausibleSlip(typed, word), "a slip a hand makes reads as the word");
    }
    for (const auto& [typed, word] : {std::pair{L"kaggle", L"gaggle"}, {L"pixiv", L"pixie"}, {L"linpeas", L"linear"},
                                      {L"nginx", L"nine"}, {L"fcitx5", L"city5"}}) {
        Require(!tekito::IsPlausibleSlip(typed, word), "a word the dictionary lacks is not taken for another");
    }

    // A doubled letter typed once costs what one typed twice does.
    Require(std::abs(model.WeightedCost(L"bok", L"book") - model.WeightedCost(L"book", L"bok")) < 1e-9 &&
                model.WeightedCost(L"bok", L"book") < model.WeightedCost(L"bok", L"bock"),
            "a doubled letter typed once is a cheap slip");

    // Two letters swapped are one edit, also in the fuzzy index.
    Require(tekito::BoundedEditDistance("teh", "the", 2) == 1 && tekito::BoundedEditDistance("bacx", "abcd", 2) == 2 &&
                tekito::BoundedEditDistance("abc", "xyz", 1) == 2,
            "edit distance counts a swap of two letters as one");
    tekito::SymSpellIndex index;
    index.Build({"the", "abcd", "then"});
    const auto finds = [&](std::string_view query, std::size_t distance, std::string_view word) {
        const auto found = index.Lookup(query, distance);
        return std::find(found.begin(), found.end(), word) != found.end();
    };
    Require(finds("teh", 1, "the") && finds("bacx", 2, "abcd") && !finds("bacx", 1, "abcd"),
            "the fuzzy index finds a word with two letters swapped");

    // Binary serialization and read-only memory mapping round-trip.
    const auto binPath = std::filesystem::temp_directory_path() / L"tekito-symspell-test.bin";
    constexpr std::uint64_t kTag = 0x123456789ABCDEF0ULL;
    Require(index.SaveBinary(binPath, kTag), "SymSpellIndex saves its binary cache");
    {
        tekito::SymSpellIndex mapped;
        Require(!mapped.OpenMapped(binPath, kTag ^ 1ULL),
                "SymSpellIndex rejects a binary cache with a mismatched source tag");
        Require(mapped.OpenMapped(binPath, kTag) && mapped.IsBuilt() && mapped.IsMapped(),
                "SymSpellIndex opens a matching binary cache read-only");
        Require(mapped.Contains("the") && mapped.Contains("then") && !mapped.Contains("missing"),
                "mapped SymSpellIndex answers exact queries");
        std::vector<std::string> prefixes;
        mapped.ForEachPrefix("th", 10, [&](std::string_view w) { prefixes.emplace_back(w); });
        Require(prefixes.size() == 2 && prefixes[0] == "the" && prefixes[1] == "then",
                "mapped SymSpellIndex enumerates prefixes in sorted order");
        const auto mFound = mapped.Lookup("teh", 1);
        Require(std::find(mFound.begin(), mFound.end(), "the") != mFound.end(),
                "mapped SymSpellIndex finds fuzzy matches identically to owned index");
    }
    std::error_code rmEc;
    std::filesystem::remove(binPath, rmEc);
}

void TestTargetTextCandidateDiagnostics() {
    struct Case {
        std::wstring_view raw;
        std::wstring_view target;
    };
    constexpr Case cases[] = {
        {L"wrold", L"world"},
        {L"tommorrow", L"tomorrow"},
        {L"yestaday", L"yesterday"},
        {L"definately", L"definitely"},
        {L"recieved", L"received"},
        {L"mesage", L"message"},
        {L"seperate", L"separate"},
        {L"adress", L"address"},
    };

    const tekito::ExternalLexiconProvider external(
        tekito::ExternalLexiconProvider::DefaultPath());
    const tekito::BuiltinLexiconProvider builtin;
    const tekito::CompositeLexiconProvider lexicon(external, builtin);
    const tekito::CandidateEngine engine;
    const tekito::TypoModel typoModel;
    const tekito::SpaceBoundaryPolicy spacePolicy;

    std::cout << "[diagnostic] Candidate generation / lexicon / typo / SpaceBoundary\n";
    for (const auto& testCase : cases) {
        bool targetInLexicon = false;
        lexicon.Find({tekito::LexiconQuery::Kind::Exact, testCase.target},
                     [&](const auto&) { targetInLexicon = true; });

        const auto evidence = typoModel.Compare(testCase.raw, testCase.target);
        const auto candidates = engine.Generate(testCase.raw);
        const auto targetIt = std::find_if(
            candidates.begin(), candidates.end(), [&](const auto& candidate) {
                return candidate.text == testCase.target;
            });
        const auto accepted = spacePolicy.SelectCorrection(testCase.raw, candidates);

        std::cout << "  " << NarrowAscii(testCase.raw) << " -> "
                  << NarrowAscii(testCase.target) << "\n"
                  << "    lexicon_exact=" << (targetInLexicon ? "yes" : "no")
                  << " typo_distance=" << evidence.distance
                  << " repeated=" << (evidence.repeatedKey ? "yes" : "no")
                  << " transposition=" << (evidence.transposition ? "yes" : "no")
                  << " missing=" << (evidence.missingCharacter ? "yes" : "no")
                  << " extra=" << (evidence.extraCharacter ? "yes" : "no")
                  << " qwerty=" << (evidence.qwertyNeighbor ? "yes" : "no") << "\n";
        std::cout << "    candidates=" << candidates.size() << "\n";
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const auto& candidate = candidates[index];
            std::cout << "      [" << index << "] " << NarrowAscii(candidate.text)
                      << " original=" << (candidate.isOriginal ? "yes" : "no")
                      << " policy=" << candidate.policyFlags
                      << " source=" << candidate.sourceFlags << "\n";
        }

        Require(!candidates.empty(), "diagnostic case produces a candidate list");
        if (targetIt == candidates.end()) {
            std::cout << "    diagnosis=candidate_not_generated\n";
            Require(false, "target text correction candidate is generated");
        } else if (targetIt != candidates.begin()) {
            std::cout << "    diagnosis=candidate_generated_lower_rank\n";
            Require(false, "target text correction ranks first");
        } else if (!accepted.has_value()) {
            std::cout << "    diagnosis=space_boundary_rejected\n";
            Require(false, "target text correction is accepted at Space boundary");
        } else {
            std::cout << "    diagnosis=space_boundary_accepts_target\n";
        }

        // Punctuation must apply the same top-ranked correction as Space (e.g. adress. -> address., not dress.).
        tekito::InputStateMachine punctState;
        punctState.BeginOrUpdate(std::wstring(testCase.raw), candidates);
        const auto periodResult = punctState.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal);
        Require(periodResult.text == std::wstring(testCase.target) + L".",
                "punctuation applies the same correction as Space for diagnostic target");
    }

    // Real-context punctuation cases: "the adress." and "my adress,".
    {
        tekito::ConversionRequest req;
        req.rawText = L"adress";
        req.context.precedingText = L"the ";
        auto res = engine.Convert(req);
        tekito::InputStateMachine st;
        st.BeginOrUpdate(L"adress", std::move(res.candidates));
        Require(st.OnPunctuation(L'.', tekito::PunctuationRole::SentenceTerminal).text == L"address.",
                "the adress. corrects to address., not dress.");

        req.context.precedingText = L"my ";
        res = engine.Convert(req);
        st.BeginOrUpdate(L"adress", std::move(res.candidates));
        Require(st.OnPunctuation(L',', tekito::PunctuationRole::ClauseSeparator).text == L"address,",
                "my adress, corrects to address,, not dress,");
    }

    constexpr std::wstring_view protectedWords[] = {
        L"meet", L"met", L"tomorrow", L"yesterday", L"Nice", L"Neme", L"OpenAI"};
    for (const auto raw : protectedWords) {
        const auto candidates = engine.Generate(raw);
        Require(!candidates.empty() && candidates.front().text == raw,
                "target text keeps a correct or protected word as the first candidate");
        std::cout << "  preserve " << NarrowAscii(raw) << " -> "
                  << NarrowAscii(candidates.front().text) << "\n";
    }
}

// How English is written, whatever the spelling search finds: "I",
// contractions without the apostrophe, two words run together, names
// written with capitals, a second capital by mistake.
void TestEnglishWritingRules() {
    const auto engine = tekito::CreateDefaultConversionEngine();
    const tekito::SpaceBoundaryPolicy space;
    const auto spaceGives = [&](std::wstring_view raw, std::wstring_view context = L"so ") {
        tekito::ConversionRequest request;
        request.rawText = std::wstring(raw);
        request.context.precedingText = std::wstring(context);
        const auto candidates = engine->Convert(request).candidates;
        const auto selected = space.SelectCorrection(raw, candidates);
        return selected ? candidates[*selected].text : std::wstring(raw);
    };
    const auto offers = [&](std::wstring_view raw, std::wstring_view text) {
        tekito::ConversionRequest request;
        request.rawText = std::wstring(raw);
        request.context.precedingText = L"so ";
        const auto candidates = engine->Convert(request).candidates;
        return candidates.size() > 1 && candidates[1].text == text;
    };
    Require(spaceGives(L"i") == L"I", "i is written I");
    Require(spaceGives(L"dont") == L"don't", "dont gets its apostrophe");
    Require(spaceGives(L"youre") == L"you're", "youre is you're, not your");
    Require(spaceGives(L"theyre") == L"they're", "theyre is they're, not there");
    Require(spaceGives(L"thats") == L"that's", "thats is that's");
    Require(spaceGives(L"im") == L"I'm", "im is I'm");
    Require(spaceGives(L"cant") == L"cant" && offers(L"cant", L"can't"),
            "cant is a word too: kept, with can't offered first");
    Require(spaceGives(L"heros") != L"hero's", "a plural typo is not made a possessive");
    // Whether ofthe is written apart more often than joined is read from the
    // phrase pack; without it, the word stays as typed.
    if (OptionalPackInstalled(L"phrase")) Require(spaceGives(L"ofthe") == L"of the", "ofthe keeps both words");
    Require(spaceGives(L"alot") == L"a lot", "alot is a lot");
    Require(spaceGives(L"powerfull") != L"power full", "a typo is not split into two words");
    Require(spaceGives(L"monday") == L"Monday", "days are written with a capital");
    Require(spaceGives(L"japanese") == L"Japanese", "languages are written with a capital");
    Require(spaceGives(L"iphone") == L"iPhone", "a product name keeps its capitals");
    Require(spaceGives(L"march") == L"march" && offers(L"march", L"March"),
            "march is a word too: kept, with March offered");
    Require(spaceGives(L"THe") == L"The", "a second capital by mistake is taken back");
    Require(spaceGives(L"NASA") == L"NASA", "an acronym stays as typed");
    Require(spaceGives(L"backend") == L"backend", "a word news writes, that the lexicon lacks, stays");
    Require(spaceGives(L"onboarding") == L"onboarding", "onboarding is not boarding");
    Require(spaceGives(L"teh") == L"the", "a slip news also has is still corrected");
    Require(spaceGives(L"organiser") == L"organiser", "a British spelling stays");
    Require(spaceGives(L"pitcher's") == L"pitcher's", "a word's possessive stays");
    Require(spaceGives(L"hi'", L"Say '") == L"hi'", "a quoted word keeps its closing quote");
    Require(spaceGives(L"'hi'", L"Say ") == L"'hi'", "a word typed with both quotes stays");
    Require(spaceGives(L"hi'") == L"hi'","a closing quote is not turned into a letter (hi' is not his)");
    Require(spaceGives(L"students'") == L"students'", "a plural's apostrophe stays");
}

// American or British spelling.
void TestEnglishSpelling() {
    tekito::SpellingVariants variants;
    variants.Add(L"color", L"colour");
    Require(variants.InVariety(L"colour", tekito::EnglishVariety::American) == L"color" &&
                variants.InVariety(L"color", tekito::EnglishVariety::British) == L"colour" &&
                !variants.InVariety(L"color", tekito::EnglishVariety::American) &&
                !variants.InVariety(L"colour", tekito::EnglishVariety::Either),
            "a spelling in the other variety, and nothing for its own");
    if (tekito::SpellingVariants::Installed().Empty()) return;  // the pack is not installed

    const auto engine = tekito::CreateDefaultConversionEngine();
    const tekito::SpaceBoundaryPolicy space;
    const auto spaceGives = [&](std::wstring_view raw, tekito::EnglishVariety variety) {
        tekito::ConversionRequest request;
        request.rawText = std::wstring(raw);
        request.options.spelling = variety;
        const auto candidates = engine->Convert(request).candidates;
        const auto selected = space.SelectCorrection(raw, candidates);
        return selected ? candidates[*selected].text : std::wstring(raw);
    };
    using tekito::EnglishVariety;
    Require(spaceGives(L"colour", EnglishVariety::Either) == L"colour" &&
                spaceGives(L"color", EnglishVariety::Either) == L"color",
            "either spelling is kept as typed");
    Require(spaceGives(L"color", EnglishVariety::British) == L"colour", "British: color is written colour");
    Require(spaceGives(L"colour", EnglishVariety::American) == L"color", "American: colour is written color");
    Require(spaceGives(L"colour", EnglishVariety::British) == L"colour", "a word in the chosen spelling stays");
    Require(spaceGives(L"organized", EnglishVariety::British) == L"organised", "and its other forms");
    Require(spaceGives(L"favorit", EnglishVariety::British) == L"favourite" && spaceGives(L"neighbr", EnglishVariety::British) == L"neighbour", "a slip is put right in the chosen spelling");
    Require(spaceGives(L"check", EnglishVariety::British) == L"check", "a word British English also writes stays");
}

// A word English writes with a hyphen, typed without it: either is right,
// so it stays as typed (usbc, not HSBC for a slip) and the hyphen is
// offered (usb-c).
void TestHyphenTypedWithout() {
    const auto engine = tekito::CreateDefaultConversionEngine();
    const tekito::SpaceBoundaryPolicy space;
    tekito::ConversionRequest request;
    request.rawText = L"usbc";
    const auto candidates = engine->Convert(request).candidates;
    const auto selected = space.SelectCorrection(L"usbc", candidates);
    Require(!selected || candidates[*selected].text == L"usbc", "usbc stays as typed");
    Require(std::any_of(candidates.begin(), candidates.end(), [](const auto& c) { return c.text == L"usb-c"; }),
            "and usb-c is offered");
}

// A word typed twice, the next words, and Space twice for a period.
void TestEnglishWritingOptions() {
    const auto engine = tekito::CreateDefaultConversionEngine();
    const tekito::SpaceBoundaryPolicy space;
    const auto convert = [&](std::wstring_view raw, std::wstring_view context, bool options = true) {
        tekito::ConversionRequest request;
        request.rawText = std::wstring(raw);
        request.context.precedingText = std::wstring(context);
        request.options.doubledWords = options;
        request.options.nextWordPrediction = options;
        return engine->Convert(request).candidates;
    };
    const auto spaceGives = [&](std::wstring_view raw, std::wstring_view context, bool options = true) {
        const auto candidates = convert(raw, context, options);
        const auto selected = space.SelectCorrection(raw, candidates);
        return selected ? candidates[*selected].text : std::wstring(raw);
    };
    // A word typed twice: taking it out is offered, never done by Space.
    const auto offersRemoval = [&](std::wstring_view raw, std::wstring_view context, bool options = true) {
        const auto candidates = convert(raw, context, options);
        return std::any_of(candidates.begin(), candidates.end(), [](const tekito::Candidate& candidate) {
            return candidate.text.empty() && (candidate.sourceFlags & tekito::CandidateSourceDoubledWord) != 0;
        });
    };
    Require(spaceGives(L"the", L"I saw the ") == L"the" && offersRemoval(L"the", L"I saw the "),
            "the the: Space keeps it; taking it out is offered");
    Require(!offersRemoval(L"the", L"I saw the ", false), "the offer can be turned off");
    Require(spaceGives(L"that", L"I said that ") == L"that" && offersRemoval(L"that", L"I said that "),
            "that that: kept, taking one out offered");
    Require(offersRemoval(L"the", L"the end. Then the "), "doubled across a sentence too");
    Require(!offersRemoval(L"the", L"the. "), "not doubled across punctuation");

    const auto next = convert(L"t", L"I want ");
    const auto to = std::find_if(next.begin(), next.end(), [](const tekito::Candidate& candidate) {
        return candidate.text == L"to" && (candidate.sourceFlags & tekito::CandidateSourcePrediction) != 0;
    });
    // Next-word predictions come from the phrase pack, built locally (not in
    // the repository): checked where it is there.
    std::error_code noPhrase;
    if (std::filesystem::is_directory(tekito::PackDirectory(L"phrase"), noPhrase)) {
        Require(to != next.end() && to - next.begin() <= 3, "I want t: to is predicted on the first page");
    }
    Require(!next.empty() && (next.front().sourceFlags & tekito::CandidateSourcePrediction) == 0,
            "a prediction is never put first");
    const auto off = convert(L"t", L"I want ", false);
    Require(std::none_of(off.begin(), off.end(), [](const tekito::Candidate& candidate) {
                return (candidate.sourceFlags & tekito::CandidateSourcePrediction) != 0;
            }),
            "predictions can be turned off");

    // The empty candidate leaves the space already typed.
    std::vector<tekito::Candidate> removal{
        {L"", tekito::SemanticLabel::None, false, 100.0, false, tekito::CandidatePolicyNormalize,
         tekito::CandidateSourceDoubledWord},
        {L"the", tekito::SemanticLabel::Original, true},
    };
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"the", removal);
    auto action = state.OnSpace();
    Require(action.kind == tekito::ActionKind::ReplaceComposition && action.text.empty(),
            "Space takes the doubled word out, adding no space");
    action = state.OnBackspace();
    Require(action.kind == tekito::ActionKind::RestoreOriginal && action.text == L"the",
            "Backspace brings the doubled word back");
    const tekito::AutoApplyPolicy autoApply;
    Require(!autoApply.SelectForBoundary(L"the", removal, std::nullopt),
            "punctuation does not take a doubled word out");

    std::vector<tekito::Candidate> kept{
        {L"hello", tekito::SemanticLabel::Original, true},
        {L"hallo", tekito::SemanticLabel::None, false, 90.0, false, tekito::CandidatePolicySuggestOnly},
    };
    state.SetDoubleSpacePeriod(true);
    state.BeginOrUpdate(L"hello", kept);
    action = state.OnSpace();
    Require(action.text == L"hello ", "first Space ends the word");
    action = state.OnSpace();
    Require(action.kind == tekito::ActionKind::CommitAndStartNext && action.text == L"hello. ",
            "second Space puts a period");
    state.BeginOrUpdate(L"hello", kept);
    (void)state.OnSpace();
    (void)state.OnTab();
    action = state.OnSpace();
    Require(action.text != L"hello. ", "Space after Tab does not put a period");
    state.SetDoubleSpacePeriod(false);
    state.BeginOrUpdate(L"hello", kept);
    (void)state.OnSpace();
    action = state.OnSpace();
    Require(action.kind == tekito::ActionKind::ReplaceComposition, "with it off, Space twice goes to the next choice");
}

class TestDictionaryProvider final : public tekito::dictionary::IDictionaryProvider {
public:
    [[nodiscard]] std::optional<tekito::dictionary::DictionaryEntry> Find(
        std::wstring_view entryId) const override {
        if (entryId != L"external:hello") return std::nullopt;
        return tekito::dictionary::DictionaryEntry{
            L"external:hello", L"hello", L"/huh-loh/", L"interjection",
            L"a greeting", L"Hello, world."};
    }
};

class TestPronunciationProvider final : public tekito::dictionary::IPronunciationProvider {
public:
    [[nodiscard]] std::wstring Find(std::wstring_view headword) const override {
        return headword == L"hello" ? L"HH AH0 L OW1" : L"";
    }
};

void TestDictionaryServiceBoundary() {
    TestDictionaryProvider provider;
    const tekito::dictionary::DictionaryService service(provider);
    const tekito::Candidate candidate{
        L"hello", tekito::SemanticLabel::None, false, 1.0, false,
        tekito::CandidatePolicyNone, tekito::CandidateSourceExternalLexicon,
        L"external:hello"};
    const auto entry = service.Lookup(candidate);
    Require(entry.has_value() && entry->headword == L"hello" &&
                entry->partOfSpeech == L"interjection",
            "dictionary service resolves candidate metadata through a separate provider");

    const tekito::Candidate withoutDictionaryId{L"hello"};
    Require(!service.Lookup(withoutDictionaryId).has_value(),
            "dictionary service does not perform a raw text lookup without an entry ID");

    TestPronunciationProvider pronunciation;
    const tekito::dictionary::DictionaryService enriched(provider, pronunciation);
    const auto pronounced = enriched.Lookup(candidate);
    Require(pronounced && pronounced->pronunciation == L"/huh-loh/",
            "dictionary pronunciation already present is not overwritten");
}

void TestLocalDataPackProviders() {
    const tekito::dictionary::ExternalDictionaryProvider dictionaryProvider(
        tekito::dictionary::ExternalDictionaryProvider::DefaultPath());
    Require(dictionaryProvider.IsLoaded(),
            "dictionary display pack is loaded from the configured data root");
    const auto world = dictionaryProvider.Find(L"external:world");
    const auto address = dictionaryProvider.Find(L"external:address");
    Require(world && world->headword == L"world" && !world->definition.empty() &&
                address && address->partOfSpeech == L"noun",
            "dictionary provider resolves display data by candidate entry ID");

    const tekito::ExternalFrequencyProvider frequency(
        tekito::ExternalFrequencyProvider::DefaultPath());
    Require(frequency.IsLoaded() && frequency.Score(L"wald") > 0.0 &&
                frequency.Score(L"world") > frequency.Score(L"wald"),
            "frequency provider reads local indexed scores without treating them as validity");

    const tekito::ExternalLexiconProvider lexicon(tekito::ExternalLexiconProvider::DefaultPath());
    bool nearWorld = false;
    lexicon.Find({tekito::LexiconQuery::Kind::Candidate, L"wald", 512}, [&](const auto& entry) {
        nearWorld = nearWorld || entry.raw == L"world";
    });
    Require(nearWorld, "external lexicon candidate query finds a bounded near word");
    const tekito::ExternalPhraseContextProvider phrase(
        tekito::ExternalPhraseContextProvider::DefaultPath());
    if (OptionalPackInstalled(L"phrase")) {
        Require(phrase.IsLoaded() && phrase.Score(L"again", L"met him") > 0.0,
                "phrase provider reads an exact local context score");
        Require(phrase.Score(L"to", L"I want") > phrase.Score(L"too", L"I want") &&
                    phrase.Score(L"to", L"Me") > 0.0 && phrase.Score(L"too", L"Me") > 0.0,
                "phrase provider exposes real valid-word context alternatives to the ranker");
    }
    const tekito::ExternalSlangProvider slang(tekito::ExternalSlangProvider::DefaultPath());
    bool foundSlang = false;
    slang.Find({tekito::LexiconQuery::Kind::Exact, L"gonna"}, [&](const auto& entry) {
        foundSlang = entry.sourceFlags == tekito::CandidateSourceTekitoOwnedSlang &&
                     entry.candidate == L"going to";
    });
    Require(slang.IsLoaded(), "TEKITO-owned slang pack is loaded from the data root");
    Require(foundSlang, "TEKITO-owned slang provider returns the expected expansion metadata");

    const auto dataRoot = tekito::DataPackRoot();
    const tekito::ExternalSlangProvider wiktionary(
        tekito::FindDataPack(dataRoot, L"wiktionary-slang") / L"entries.tsv",
        tekito::CandidateSourceWiktionary);
    bool foundAbbreviation = false;
    wiktionary.Find({tekito::LexiconQuery::Kind::Exact, L"brb"}, [&](const auto& entry) {
        foundAbbreviation = foundAbbreviation ||
                            entry.sourceFlags == tekito::CandidateSourceWiktionary;
    });
    Require(wiktionary.IsLoaded() && foundAbbreviation,
            "Wiktionary slang pack is queried through its independent local provider");

    {
        const tekito::ExternalSlangProvider proper(
            tekito::FindDataPack(dataRoot, L"proper-nouns") / L"entries.tsv",
            tekito::CandidateSourceProperNoun);
        bool foundTokyo = false;
        proper.Find({tekito::LexiconQuery::Kind::Exact, L"tokyo"}, [&](const auto& entry) {
            foundTokyo = entry.candidate == L"Tokyo" &&
                         HasFlag(entry.candidatePolicyFlags, tekito::CandidatePolicySuggestOnly);
        });
        Require(proper.IsLoaded() && foundTokyo,
                "GeoNames proper noun pack preserves display spelling without forced replacement");
    }

    const tekito::ExternalSlangProvider emoji(
        tekito::FindDataPack(dataRoot, L"emoji") / L"entries.tsv", tekito::CandidateSourceEmoji);
    bool foundEmoji = false;
    emoji.Find({tekito::LexiconQuery::Kind::Exact, L"grinning"}, [&](const auto& entry) {
        foundEmoji = foundEmoji ||
                     HasFlag(entry.candidatePolicyFlags, tekito::CandidatePolicyEmoji) &&
                     HasFlag(entry.candidatePolicyFlags, tekito::CandidatePolicySuggestOnly);
    });
    Require(emoji.IsLoaded() && foundEmoji,
            "CLDR emoji pack returns suggest-only emoji candidates through its provider");
    bool foundNonEmojiAnnotation = false;
    emoji.Find({tekito::LexiconQuery::Kind::Exact, L"accent"}, [&](const auto&) {
        foundNonEmojiAnnotation = true;
    });
    Require(!foundNonEmojiAnnotation,
            "CLDR symbol annotations are not mislabeled as emoji candidates");

    const tekito::dictionary::ExternalPronunciationProvider pronunciation(
        tekito::dictionary::ExternalPronunciationProvider::DefaultPath());
    Require(pronunciation.IsLoaded() && pronunciation.Find(L"hello").find(L"HH") != std::wstring::npos,
            "CMUdict pronunciation pack is resolved by indexed headword lookup");
    const tekito::BuiltinLexiconProvider builtin;
    const tekito::CompositeLexiconProvider composite(lexicon, builtin);
    const tekito::CandidateGenerator weakGenerator(composite, frequency,
                                                    phrase);
    const auto weakCandidates = weakGenerator.Generate(L"wrold");
    Require(std::any_of(weakCandidates.begin(), weakCandidates.end(), [](const auto& candidate) {
                return candidate.text == L"world";
            }),
            "candidate generator consumes the bounded near-word query");

    const auto engine = tekito::CreateDefaultConversionEngine();
    const auto result = engine->Convert({L"yestaday", {false, L"I met him"}});
    Require(std::any_of(result.candidates.begin(), result.candidates.end(), [](const auto& candidate) {
                return candidate.text == L"yesterday";
            }),
            "default engine keeps local phrase provider connected to candidate generation");

    tekito::ConversionRequest socialRequest;
    socialRequest.rawText = L"lol";
    socialRequest.options.socialExpressionRange = 4;
    const auto socialCandidates = engine->Convert(socialRequest).candidates;
    const auto hasSocialText = std::any_of(
        socialCandidates.begin(), socialCandidates.end(), [](const auto& candidate) {
            return candidate.text == L"XD" || candidate.text == L"( ´艸｀)";
        });
    const auto hasSocialEmoji = std::any_of(
        socialCandidates.begin(), socialCandidates.end(), [](const auto& candidate) {
            return candidate.label == tekito::SemanticLabel::Emoji &&
                   (candidate.text == L"\U0001F602" || candidate.text == L"\U0001F923");
        });
    Require(hasSocialText && hasSocialEmoji,
            "expanded social range exposes LOL emoticon, kaomoji, and emoji candidates");

    tekito::ConversionRequest arrowRequest;
    arrowRequest.rawText = L"->";
    arrowRequest.options.socialExpressionRange = 3;
    const auto arrowCandidates = engine->Convert(arrowRequest).candidates;
    const auto arrow = std::find_if(arrowCandidates.begin(), arrowCandidates.end(),
                                    [](const auto& candidate) {
                                        return candidate.text == L"\u2192";
                                    });
    Require(arrow != arrowCandidates.end() && !arrow->isOriginal &&
                HasFlag(arrow->policyFlags, tekito::CandidatePolicySuggestOnly) &&
                HasFlag(arrow->sourceFlags, tekito::CandidateSourceSocialExpression),
            "ASCII arrow shorthand exposes a reversible Unicode arrow candidate");

    tekito::ConversionRequest kaomojiRequest;
    kaomojiRequest.rawText = L":shrug";
    kaomojiRequest.options.socialExpressionRange = 2;
    const auto kaomojiCandidates = engine->Convert(kaomojiRequest).candidates;
    const auto shrug = std::find_if(kaomojiCandidates.begin(), kaomojiCandidates.end(),
                                    [](const auto& candidate) {
                                        return candidate.text == L"\u00AF\\_(\u30C4)_/\u00AF";
                                    });
    Require(shrug != kaomojiCandidates.end() &&
                HasFlag(shrug->policyFlags, tekito::CandidatePolicySuggestOnly) &&
                shrug->socialRange == tekito::SocialRangeFamiliar,
            "explicit social syntax exposes a bounded suggestion-only kaomoji");

    const auto firstEmoji = std::find_if(socialCandidates.begin(), socialCandidates.end(),
                                         [](const auto& candidate) {
                                             return candidate.label == tekito::SemanticLabel::Emoji;
                                         });
    const auto firstSocialText = std::find_if(socialCandidates.begin(), socialCandidates.end(),
                                              [](const auto& candidate) {
                                                  return !candidate.isOriginal &&
                                                         candidate.socialRange !=
                                                             tekito::SocialRangeUnspecified &&
                                                         candidate.label !=
                                                             tekito::SemanticLabel::Emoji;
                                              });
    Require(firstEmoji != socialCandidates.end() &&
                (firstSocialText == socialCandidates.end() || firstEmoji < firstSocialText),
            "casual social input prioritizes emoji candidates");

    tekito::ConversionRequest happyRequest;
    happyRequest.rawText = L"happy";
    happyRequest.options.socialExpressionRange = 1;
    const auto happyCandidates = engine->Convert(happyRequest).candidates;
    const auto happyEmoji = std::find_if(happyCandidates.begin(), happyCandidates.end(),
                                         [](const auto& candidate) {
                                             return candidate.label == tekito::SemanticLabel::Emoji;
                                         });
    Require(happyEmoji != happyCandidates.end() &&
                static_cast<std::size_t>(happyEmoji - happyCandidates.begin()) < 5,
            "normal words keep a relevant emoji on the first candidate page");

    const auto validExact = engine->Convert({L"wald"});
    Require(!validExact.candidates.empty() && validExact.candidates.front().text == L"wald",
            "a valid SCOWL word remains raw without a strong context advantage");
    const auto transposedWorld = engine->Convert({L"wrold"});
    Require(!transposedWorld.candidates.empty() &&
                transposedWorld.candidates.front().text == L"world",
            "general transposition evidence corrects a non-word without a word exception");

    const auto hallo = engine->Convert({L"hallo"});
    // hallo is a key typed twice (halo) or one hit for another (hello): both
    // are offered at the top.
    const auto helloAt = std::find_if(hallo.candidates.begin(), hallo.candidates.end(),
                                      [](const tekito::Candidate& candidate) { return candidate.text == L"hello"; });
    Require(helloAt != hallo.candidates.end() && helloAt - hallo.candidates.begin() <= 2,
            "default engine offers frequent hello for hallo on the first page");
    tekito::InputStateMachine contextualBoundary;
    if (OptionalPackInstalled(L"phrase")) {
        // The words before alone do not replace a word typed right: they
        // rewrote real text ("buy them," to "buy the") far more often than
        // they caught a slip. The word that fits is offered instead.
        const auto tooInWant = engine->Convert({L"too", {false, L"I want", L""}});
        Require(!tooInWant.candidates.empty() && tooInWant.candidates.front().text == L"too" &&
                    std::any_of(tooInWant.candidates.begin(), tooInWant.candidates.end(),
                                [](const auto& candidate) { return candidate.text == L"to"; }),
                "after I want, too stays first and to is offered");
        contextualBoundary.BeginOrUpdate(L"too", tooInWant.candidates);
        Require(contextualBoundary.OnSpace().text == L"too ",
                "Space keeps a valid word even when context favors one a letter away");
        const auto themAfterBuy = engine->Convert({L"them", {false, L"But people want to buy", L""}});
        contextualBoundary.BeginOrUpdate(L"them", themAfterBuy.candidates);
        Require(contextualBoundary.OnSpace().text == L"them ", "Space keeps them after buy");
    }
    const auto tooAfterMe = engine->Convert({L"too", {false, L"Me", L""}});
    Require(!tooAfterMe.candidates.empty() && tooAfterMe.candidates.front().text == L"too" &&
                std::none_of(tooAfterMe.candidates.begin(), tooAfterMe.candidates.end(),
                             [](const auto& candidate) {
                                 return HasFlag(candidate.policyFlags,
                                                tekito::CandidatePolicyCorrect);
                             }),
            "raw too remains primary after Me without an accepted correction");
    contextualBoundary.BeginOrUpdate(L"too", tooAfterMe.candidates);
    Require(contextualBoundary.OnSpace().text == L"too ",
            "Space keeps a valid raw word when context does not favor a correction");
    const auto tooBeforeExpensive =
        engine->Convert({L"too", {false, L"This is", L"expensive"}});
    Require(!tooBeforeExpensive.candidates.empty() &&
                tooBeforeExpensive.candidates.front().text == L"too",
            "raw too remains primary in This is too expensive context");
    contextualBoundary.BeginOrUpdate(L"too", tooBeforeExpensive.candidates);
    Require(contextualBoundary.OnSpace().text == L"too ",
            "following context keeps too at the Space boundary");
    const auto tooWithoutContext = engine->Convert({L"too"});
    Require(!tooWithoutContext.candidates.empty() &&
                tooWithoutContext.candidates.front().text == L"too",
            "Frequency alone does not promote a valid-word correction");

    const auto h = engine->Convert({L"h"});
    Require(h.candidates.size() > 1 && h.candidates.front().text == L"h",
            "one typed character keeps raw while showing suggestions");

    const auto ha = engine->Convert({L"ha"});
    Require(ha.candidates.size() > 1 && ha.candidates.front().text == L"ha",
            "a valid short prefix keeps raw first while still offering candidates");
    const bool hasCompletion = std::any_of(
        ha.candidates.begin(), ha.candidates.end(), [](const auto& candidate) {
        return HasFlag(candidate.sourceFlags, tekito::CandidateSourceCompletion);
    });
    Require(hasCompletion,
            "a short prefix offers completion candidates without fixing a product ranking");
    contextualBoundary.BeginOrUpdate(L"ha", ha.candidates);
    Require(contextualBoundary.OnSpace().text == L"ha ",
            "short valid-word suggestions do not replace raw at the Space boundary");

    const auto hall = engine->Convert({L"hall"});
    Require(hall.candidates.size() > 1 && hall.candidates.front().text == L"hall",
            "a valid longer prefix keeps raw first while still offering candidates");
    // A word this short is offered the words one edit away (hello is two).
    const bool hasHell = std::any_of(hall.candidates.begin(), hall.candidates.end(), [](const auto& candidate) {
        return candidate.text == L"hell";
    });
    if (!hasHell) {
        std::wcerr << L"[hall candidates]";
        for (const auto& candidate : hall.candidates) std::wcerr << L" " << candidate.text;
        std::wcerr << L"\n";
    }
    Require(hasHell,
            "fuzzy candidate generation offers hell for hall without auto-applying it");
    contextualBoundary.BeginOrUpdate(L"hall", hall.candidates);
    Require(contextualBoundary.OnSpace().text == L"hall ",
            "fuzzy suggestions for a valid word remain opt-in");

    struct ContextCase {
        const wchar_t* raw;
        const wchar_t* previous;
        const wchar_t* following;
    };
    for (const auto& item : {
             ContextCase{L"met", L"I", L"him yesterday"},
             ContextCase{L"meet", L"I will", L"him tomorrow"},
             ContextCase{L"form", L"Fill out the", L""},
             ContextCase{L"from", L"I came", L"Tokyo"},
         }) {
        const auto preserved = engine->Convert(
            {item.raw, {false, item.previous, item.following}});
        if (preserved.candidates.empty() || preserved.candidates.front().text != item.raw) {
            std::wcerr << L"[context diagnostic] " << item.previous << L" [" << item.raw
                       << L"] " << item.following << L":";
            for (const auto& candidate : preserved.candidates) {
                std::wcerr << L" " << candidate.text << L"(" << candidate.policyFlags << L")";
            }
            std::wcerr << L"\n";
        }
        Require(!preserved.candidates.empty() &&
                    preserved.candidates.front().text == item.raw,
                "valid contextual words remain unchanged without candidate advantage");
    }

    tekito::ConversionRequest disabledRequest;
    disabledRequest.rawText = L"neme";
    disabledRequest.options.correctionEnabled = false;
    disabledRequest.options.completionEnabled = false;
    const auto disabled = engine->Convert(disabledRequest);
    Require(!disabled.candidates.empty() && disabled.candidates.front().text == L"neme" &&
                std::none_of(disabled.candidates.begin(), disabled.candidates.end(),
                             [](const auto& candidate) {
                                 return HasFlag(candidate.policyFlags,
                                                tekito::CandidatePolicyCorrect);
                             }),
            "Input settings can disable correction without changing the key contract");
}

void TestUserDictionaryImportExport() {
    const auto path = std::filesystem::temp_directory_path() / L"tekito-user-dictionary-v1.tsv";
    std::error_code error;
    std::filesystem::remove(path, error);

    tekito::UserDictionary source;
    Require(source.Add({7, L"na\tme", L"N\u0061me", tekito::CandidatePolicyProtect,
                        true, false}),
            "user dictionary export accepts a structured entry");
    Require(tekito::userdata::ExportUserDictionary(source, path),
            "user dictionary export writes the explicit versioned format");

    tekito::UserDictionary loaded;
    Require(tekito::userdata::ImportUserDictionary(path, loaded),
            "user dictionary import reads the explicit versioned format");
    const auto* entry = loaded.Find(7);
    Require(entry && entry->raw == L"na\tme" && entry->candidate == L"Name" &&
                HasFlag(entry->policyFlags, tekito::CandidatePolicyProtect) &&
                entry->caseSensitive && !entry->enabled,
            "user dictionary import preserves escaped text and policy metadata");
    auto partial = path;
    partial += L".partial";
    Require(!std::filesystem::exists(partial), "an export leaves nothing beside the file");
    // A flag that is neither 0 nor 1 turns the file away; Windows' line
    // endings are read.
    const auto writeFile = [&](const std::string& body) {
        std::ofstream(path, std::ios::binary) << body;
    };
    const std::string head = "TEKITO_USER_DICTIONARY_V1\r\nid\traw_hex\tcandidate_hex\tpolicy_flags\tcase_sensitive\tenabled\r\n";
    writeFile(head + "3\t0061\t0062\t0\t0\t1\r\n");
    tekito::UserDictionary crlf;
    Require(tekito::userdata::ImportUserDictionary(path, crlf) && crlf.Find(3) && crlf.Find(3)->enabled,
            "user dictionary import reads Windows line endings");
    writeFile(head + "3\t0061\t0062\t0\t0\tyes\r\n");
    tekito::UserDictionary badFlag;
    Require(!tekito::userdata::ImportUserDictionary(path, badFlag), "a flag that is not 0 or 1 is turned away");
    std::string many = head;
    for (int i = 1; i <= 20000; ++i) many += std::to_string(i) + "\t0061\t0062\t0\t0\t1\n";
    writeFile(many);
    tekito::UserDictionary big;
    const auto start = std::chrono::steady_clock::now();
    Require(tekito::userdata::ImportUserDictionary(path, big) && big.Entries().size() == 20000 &&
                std::chrono::steady_clock::now() - start < std::chrono::seconds(5),
            "many words are imported without looking through all of them for each");
    std::filesystem::remove(path, error);
}

// The phrase pack as probabilities: a word the context has seen beats one it
// has not, and a context never seen leaves the word as likely as alone.
void TestPhraseModel() {
    class Words final : public tekito::IFrequencyProvider {
    public:
        double Score(std::wstring_view word) const noexcept override {
            return word == L"run" ? 4.0 : word == L"urn" ? 2.0 : word == L"the" ? 5.0 : 0.0;
        }
        double TotalCount() const noexcept override { return 1e6; }
    } words;
    class Phrases final : public tekito::IPhraseContextProvider {
    public:
        double Score(std::wstring_view, std::wstring_view) const noexcept override { return 0.0; }
        tekito::PhraseCounts Counts(std::wstring_view word, std::wstring_view context) const noexcept override {
            if (context == L"to") return {word == L"run" ? 40.0 : 0.0, 1000.0, 200.0};
            if (context == L"run") return {word == L"the" ? 30.0 : 0.0, 300.0, 50.0};
            return {};
        }
    } phrases;
    const tekito::PhraseModel model(phrases, words);
    const std::vector<std::wstring> before{L"have", L"to"};
    const std::vector<std::wstring> after{L"the"};
    Require(model.ContextGain(L"run", before, after) > 0.0 &&
                model.ContextGain(L"run", before, after) > model.ContextGain(L"urn", before, after),
            "a word seen in its context is likelier there than one never seen");
    Require(std::abs(model.ContextGain(L"run", {L"zzz"}, {})) < 1e-9, "a context never seen changes nothing");
    Require(model.LogProbability(L"run", before) > model.LogProbability(L"urn", before) &&
                model.LogProbability(L"run", before) < 0.0,
            "and its probability stays a probability");
}

void TestUserLearningStore() {
    tekito::UserLearningStore learning;
    {
        // Settings forgets one thing learned at a time.
        tekito::UserLearningStore forgetting;
        forgetting.RecordSelection(L"teh", L"the");
        forgetting.RecordSelection(L"recieve", L"receive");
        forgetting.RecordRawKeep(L"tekito");
        Require(forgetting.Forget(L"teh", L"the") && forgetting.PreferenceCount() == 1, "one choice is forgotten");
        Require(!forgetting.Forget(L"teh", L"the"), "forgetting it again does nothing");
        Require(forgetting.ForgetWord(L"tekito") && forgetting.Entries().empty(), "a word is forgotten");
    }
    learning.RecordCandidateSelection(L"tomorrow");
    learning.RecordCandidateSelection(L"tomorrow");
    learning.RecordUndo(L"tomorrow");
    learning.RecordRawKeep(L"meet");
    Require(learning.Score(L"tomorrow") > learning.Score(L"meet") &&
                learning.Score(L"unknown") == 0.0,
            "user learning exposes candidate preference without storing input text");
    Require(learning.Entries().size() == 2 && learning.Entries()[0].word == L"meet" &&
                learning.Entries()[1].word == L"tomorrow",
            "user learning stays sorted for allocation-free binary score lookup");

    tekito::UserLearningProvider provider(learning);
    Require(provider.Score(L"tomorrow") == learning.Score(L"tomorrow"),
            "user learning provider reads the in-memory store");
    provider.SetEnabled(false);
    Require(provider.Score(L"tomorrow") == 0.0,
            "disabled user learning provider contributes no ranking signal");
    provider.SetEnabled(true);
    Require(provider.Score(L"tomorrow") > 0.0,
            "user learning provider can be re-enabled without losing stored data");

    for (int count = 0; count < 6; ++count) {
        learning.RecordExposure(L"hte", L"the");
        learning.RecordSelection(L"hte", L"the");
    }
    learning.RecordExposure(L"hte", L"thy");
    learning.RecordNonSelection(L"hte", L"thy");
    Require(provider.Score(L"hte", L"the") > provider.Score(L"hte", L"thy") &&
                provider.Score(L"hte", L"the") > 0.20,
            "pairwise online learning promotes a repeatedly selected correction");
    const auto scoreBeforeUndo = provider.Score(L"hte", L"the");
    learning.RecordUndo(L"hte", L"the");
    Require(provider.Score(L"hte", L"the") < scoreBeforeUndo,
            "pairwise online learning reduces a correction after undo");
    Require(!provider.Undone(L"hte", L"the"),
            "one undo of a correction taken many times does not stop it");
    learning.RecordUndo(L"teh", L"the");
    Require(provider.Undone(L"teh", L"the") && provider.Undone(L"TEH", L"The"),
            "one undo of a correction never taken stops it, whatever the case");
    provider.SetEnabled(false);
    Require(!provider.Undone(L"teh", L"the"), "disabled user learning stops nothing");

    {
        // Choices count less as time passes.
        static tekito::LearningTime now = 1'000'000'000;
        tekito::UserLearningStore aging;
        aging.SetClock([] { return now; });
        for (int count = 0; count < 6; ++count) aging.RecordSelection(L"hte", L"the");
        const double fresh = aging.Score(L"hte", L"the");
        now += tekito::kLearningHalfLife;
        const double older = aging.Score(L"hte", L"the");
        now += 4 * tekito::kLearningHalfLife;
        Require(fresh > older && older > aging.Score(L"hte", L"the") && aging.Score(L"hte", L"the") >= 0.0,
                "a choice made long ago counts less, and less again");
        aging.RecordUndo(L"teh", L"the");
        Require(aging.Undone(L"teh", L"the"), "an undo stops a correction");
        now += 2 * tekito::kLearningHalfLife;
        Require(!aging.Undone(L"teh", L"the"), "until it is long past");
        for (int count = 0; count < 6; ++count) aging.RecordSelection(L"hte", L"the");
        Require(aging.Score(L"hte", L"the") > older, "new choices count in full");
    }
}

void TestSqliteUserLearningRepository() {
    const auto path = std::filesystem::temp_directory_path() / L"tekito-user-learning-test.db";
    std::error_code error;
    std::filesystem::remove(path, error);

    tekito::UserLearningStore source;
    source.RecordCandidateSelection(L"tomorrow");
    source.RecordUndo(L"tomorrow");
    source.RecordExposure(L"hte", L"the");
    source.RecordSelection(L"hte", L"the");
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open() && repository.SaveLearning(source),
                "sqlite repository saves user learning aggregates");
    }
    tekito::UserLearningStore loaded;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open() && repository.LoadLearning(loaded),
                "sqlite repository loads user learning aggregates");
    }
    Require(loaded.Entries().size() == 1 && loaded.Score(L"tomorrow") == 0.5 &&
                loaded.Preferences().size() == 1 && loaded.Score(L"hte", L"the") == 0.0,
            "sqlite repository restores learning counts");
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open() && repository.ResetLearning(),
                "sqlite repository resets learning independently");
        tekito::UserLearningStore reset;
        Require(repository.LoadLearning(reset) && reset.Entries().empty() &&
                    reset.Preferences().empty(),
            "learning reset is immediately observable as an empty snapshot");
    }
    std::filesystem::remove(path, error);
}

// Postal codes added in Settings: Japan Post's CSV becomes a sorted pack.
void TestImeDictionaryImport() {
    using tekito::japanese::UserWordAction;
    using tekito::japanese::UserWordKind;
    // Microsoft IME's export: UTF-16 with a byte order mark and "!" headers.
    const std::wstring microsoft =
        L"!Microsoft IME Dictionary Tool\r\n!Version:\r\n!Format:WORDLIST\r\n\r\n"
        L"てきと\tTEKITO\t固有名詞\r\n"
        L"やまだ\t山田\t姓\r\n"
        L"たろう\t太郎\t名\r\n"
        L"ヘンカン\t返還\t抑制単語\r\n"
        L"abc\tABC\t名詞\r\n";
    std::string bytes = "\xFF\xFE";
    for (const wchar_t c : microsoft) {
        bytes.push_back(static_cast<char>(c & 0xFF));
        bytes.push_back(static_cast<char>(c >> 8));
    }
    const auto ms = tekito::userdata::ParseImeDictionary(bytes);
    Require(ms && ms->words.size() == 4 && ms->skipped == 1, "Microsoft IME's export is read, its headers skipped");
    Require(ms->words[0].reading == L"てきと" && ms->words[0].surface == L"TEKITO" &&
                ms->words[0].kind == UserWordKind::ProperNoun,
            "a proper noun");
    Require(ms->words[1].kind == UserWordKind::Surname && ms->words[2].kind == UserWordKind::GivenName,
            "surnames and given names");
    Require(ms->words[3].reading == L"へんかん" && ms->words[3].action == UserWordAction::Suppress,
            "a katakana reading becomes hiragana; a suppressed word stays suppressed");

    // Google Japanese Input's export: UTF-8, with a comment column.
    const std::string google = "とうきょうえき\t東京駅\t地名\tメモ\nかおもじ\t(^^)\t顔文字\n";
    const auto g = tekito::userdata::ParseImeDictionary(google);
    Require(g && g->words.size() == 2 && g->words[0].kind == UserWordKind::Place &&
                g->words[1].kind == UserWordKind::Symbol,
            "Google Japanese Input's export is read");

    // ATOK's parts of speech end in "*".
    const auto atok = tekito::userdata::ParseImeDictionary("!!ATOK_TANGO_TEXT_HEADER_1\nさとう\t佐藤\t固有人名*\n");
    Require(atok && atok->words.size() == 1 && atok->words[0].kind == UserWordKind::Person, "ATOK's export is read");

    Require(!tekito::userdata::ParseImeDictionary("not a dictionary"), "other files give nothing");

    std::vector<tekito::japanese::UserWord> words{{L"てきと", L"TEKITO", UserWordKind::Noun, UserWordAction::First}};
    Require(tekito::userdata::MergeImeWords(words, ms->words) == 3 && words.size() == 4,
            "words already there are not added twice");

    // Written as Microsoft IME's list, read back the same.
    const std::vector<tekito::japanese::UserWord> mine{
        {L"てきとう", L"TEKITO", UserWordKind::ProperNoun, UserWordAction::First},
        {L"かんた", L"寛太", UserWordKind::GivenName, UserWordAction::First},
        {L"べんきょう", L"勉強", UserWordKind::SuruNoun, UserWordAction::First},
        {L"きしゃ", L"汽車", UserWordKind::Noun, UserWordAction::Suppress}};
    const auto written = tekito::userdata::FormatImeDictionary(mine);
    const auto back = tekito::userdata::ParseImeDictionary(written);
    Require(written.size() > 2 && static_cast<unsigned char>(written[0]) == 0xFF && static_cast<unsigned char>(written[1]) == 0xFE,
            "the word list is UTF-16 with a byte order mark");
    Require(back && back->words == mine, "a written word list reads back the same");
}

void TestPostalCodeImport() {
    using tekito::userdata::PostalCodeImportError;
    const auto directory = std::filesystem::temp_directory_path() / L"tekito-postal-test";
    std::error_code error;
    std::filesystem::remove_all(directory, error);

    // Japan Post's rows: code in the third field, prefecture, city and town
    // in the seventh to ninth (the Japanese text as UTF-8 bytes).
    const std::string tokyo = "\xE6\x9D\xB1\xE4\xBA\xAC\xE9\x83\xBD";                   // Tokyo-to
    const std::string chiyoda = "\xE5\x8D\x83\xE4\xBB\xA3\xE7\x94\xB0\xE5\x8C\xBA";     // Chiyoda-ku
    const std::string town = "\xE5\x8D\x83\xE4\xBB\xA3\xE7\x94\xB0";                    // Chiyoda
    const std::string note = "\xEF\xBC\x88\xE6\xB3\xA8\xEF\xBC\x89";                    // (note), full-width
    std::string csv = "\xEF\xBB\xBF";
    for (int code = 1000000; code < 1060000; ++code) {
        csv += "13101,\"100  \",\"" + std::to_string(code) + "\",\"a\",\"b\",\"c\",\"" + tokyo + "\",\"" + chiyoda +
               "\",\"" + town + (code == 1000001 ? note : "") + "\",0,0,0,0,0,0\r\n";
    }
    PostalCodeImportError failure{};
    const auto built = tekito::userdata::BuildPostalCodePack(csv, L"2026.09", directory, failure);
    Require(built && built->count == 60000 && failure == PostalCodeImportError::None,
            "Japan Post's rows become the postal code pack");
    std::ifstream data(directory / L"zipcodes.tsv", std::ios::binary);
    std::string first, second;
    std::getline(data, first);
    std::getline(data, second);
    Require(first == "1000000\t" + tokyo + chiyoda + town && second == "1000001\t" + tokyo + chiyoda + town,
            "rows are code and address, in order, without notes in parentheses");
    data.close();
    const auto installed = tekito::userdata::InstalledPostalCodes(directory);
    Require(installed && installed->count == 60000 && installed->version == L"2026.09",
            "the added pack validates and says what it holds");

    Require(!tekito::userdata::BuildPostalCodePack("\x93\x8C\x8B\x9E", L"x", directory, failure) &&
                failure == PostalCodeImportError::ShiftJis,
            "Japan Post's Shift_JIS download is told apart");
    Require(!tekito::userdata::BuildPostalCodePack("a,b,c\n", L"x", directory, failure) &&
                failure == PostalCodeImportError::NotPostalCodes,
            "other files are not taken");
    Require(tekito::userdata::InstalledPostalCodes(directory).has_value(), "a failed import keeps what was there");

    Require(tekito::userdata::RemovePostalCodes(directory) && !tekito::userdata::InstalledPostalCodes(directory),
            "the postal codes can be removed");

    // From Japan Post's ZIP, unpacked with tar.exe: its CSV inside the
    // folder unpacked into is read.
    {
        const auto work = std::filesystem::temp_directory_path() / L"tekito-postal-zip-test";
        std::filesystem::remove_all(work, error);
        std::filesystem::create_directories(work, error);
        {
            std::ofstream out(work / L"utf_ken_all.csv", std::ios::binary);
            out << csv;
        }
        const wchar_t* windows = _wgetenv(L"SystemRoot");
        const auto tar = std::filesystem::path(windows ? windows : L"C:\\Windows") / L"System32" / L"tar.exe";
        const std::wstring command = L"\"\"" + tar.wstring() + L"\" -a -c -f \"" +
                                     (work / L"utf_ken_all.zip").wstring() + L"\" -C \"" + work.wstring() +
                                     L"\" utf_ken_all.csv\"";
        Require(_wsystem(command.c_str()) == 0, "tar.exe makes the test ZIP");
        const auto zipped = tekito::userdata::ImportPostalCodes(work / L"utf_ken_all.zip", directory, failure);
        Require(zipped && zipped->count == 60000, "Japan Post's ZIP is read through its CSV");
        (void)tekito::userdata::RemovePostalCodes(directory);
        std::filesystem::remove_all(work, error);
    }
    std::filesystem::remove_all(directory, error);
}

void TestDataPackValidation() {
    Require(tekito::userdata::IsPlainPackId(L"japanese-core") && tekito::userdata::IsPlainPackId(L"ai-runtime"),
            "pack names are plain folder names");
    Require(!tekito::userdata::IsPlainPackId(L"") && !tekito::userdata::IsPlainPackId(L"..") &&
                !tekito::userdata::IsPlainPackId(L"../outside") && !tekito::userdata::IsPlainPackId(L"a\\b") &&
                !tekito::userdata::IsPlainPackId(L"C:") && !tekito::userdata::IsPlainPackId(L"Japanese-Core"),
            "a pack name is never a path");
    const auto dataRoot = tekito::DataPackRoot();
    for (const auto& pack : {L"standard-english", L"wikipedia-common-misspellings",
                             L"dictionary-display", L"frequency", L"phrase", L"slang",
                             L"wiktionary-slang", L"proper-nouns", L"pronunciation",
                             L"emoji", L"social-expression", L"japanese-phonetic",
                             L"qwerty-typo-catalog", L"typo-channel", L"special-conversions", L"kaomoji"}) {
        if (IsOptionalPack(pack) && !OptionalPackInstalled(pack)) continue;
        tekito::userdata::DataPackStatus status;
        const bool valid = tekito::userdata::ValidateDataPack(tekito::FindDataPack(dataRoot, pack), status);
        if (!valid) std::wcerr << L"[pack validation] " << pack << L": " << status.reason << L"\n";
        Require(valid &&
                    status.valid && !status.packId.empty() && !status.version.empty(),
                "data pack manifest, notice, index, and checksums validate");
    }

    const auto invalidRoot = std::filesystem::temp_directory_path() / L"tekito-invalid-pack";
    std::error_code error;
    std::filesystem::remove_all(invalidRoot, error);
    std::filesystem::create_directories(invalidRoot);
    std::ofstream(invalidRoot / L"NOTICE") << "invalid test pack\n";
    std::ofstream(invalidRoot / L"entries.tsv") << "word\n";
    std::ofstream(invalidRoot / L"entries.tsv.idx") << "index\n";
    std::ofstream(invalidRoot / L"manifest.json")
        << R"({"pack_id":"invalid","version":"0.0.0","language":"en-US",)"
           R"("type":"test","file":"entries.tsv","index_file":"entries.tsv.idx",)"
           R"("sha256":{"file":"00","index":"00"},"license":"TEST",)"
           R"("notice_file":"NOTICE"})";
    tekito::userdata::DataPackStatus invalidStatus;
    Require(!tekito::userdata::ValidateDataPack(invalidRoot, invalidStatus) &&
                !invalidStatus.valid,
            "checksum mismatch rejects an invalid optional data pack");
    std::filesystem::remove_all(invalidRoot, error);
}

void TestDataPackInstall() {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto work = fs::temp_directory_path() / L"tekito-pack-install";
    fs::remove_all(work, error);
    const auto root = work / L"data";
    fs::create_directories(root / L"test-pack");
    std::ofstream(root / L"test-pack" / L"model.data") << "old";
    const wchar_t* windows = _wgetenv(L"SystemRoot");
    const auto tar = fs::path(windows ? windows : L"C:\\Windows") / L"System32" / L"tar.exe";
    // A zip of test-pack, its model.data's hash in the manifest right or not.
    const auto makeZip = [&](const std::string& data, bool rightHash, const std::wstring& name) {
        const auto source = work / (name + L".src");
        const auto pack = source / L"test-pack";
        fs::create_directories(pack);
        std::ofstream(pack / L"NOTICE") << "test pack\n";
        std::ofstream(pack / L"model.onnx") << "graph";
        std::ofstream(pack / L"model.data") << data;
        const auto dataHash = rightHash ? tekito::userdata::FileSha256(pack / L"model.data") : std::string(64, '0');
        std::ofstream(pack / L"manifest.json")
            << R"({"pack_id":"test-pack","version":"1","language":"ja-JP","type":"test","file":"model.onnx",)"
            << R"("sha256":{"file":")" << tekito::userdata::FileSha256(pack / L"model.onnx") << R"(","model.data":")"
            << dataHash << R"("},"license":"TEST","notice_file":"NOTICE"})";
        const auto zip = work / (name + L".zip");
        const std::wstring command = L"\"\"" + tar.wstring() + L"\" -a -c -f \"" + zip.wstring() + L"\" -C \"" +
                                     source.wstring() + L"\" test-pack\"";
        Require(_wsystem(command.c_str()) == 0, "tar.exe makes the test pack's ZIP");
        return zip;
    };
    const auto readData = [&] {
        std::ifstream in(root / L"test-pack" / L"model.data", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    const auto good = makeZip("new", true, L"good");
    Require(tekito::userdata::InstallDataPacks(good, tekito::userdata::FileSha256(good), {L"test-pack"}, root) ==
                    tekito::userdata::AiModelInstallError::None &&
                readData() == "new" && !fs::exists(root / L"test-pack.old") &&
                !fs::exists(root / L"japanese-data.download"),
            "a pack is put in place of the one there, and nothing is left beside it");
    const auto bad = makeZip("changed", false, L"bad");
    Require(tekito::userdata::InstallDataPacks(bad, tekito::userdata::FileSha256(bad), {L"test-pack"}, root) ==
                    tekito::userdata::AiModelInstallError::Invalid &&
                readData() == "new",
            "a pack whose files do not match its manifest is turned away, and the one there kept");
    Require(tekito::userdata::InstallDataPacks(good, std::string(64, '0'), {L"test-pack"}, root) ==
                tekito::userdata::AiModelInstallError::Checksum,
            "a zip that is not the one expected is turned away");
    Require(tekito::userdata::AiPackVersion(L"test-pack", root) == L"1" &&
                tekito::userdata::AiPackVersion(L"no-such-pack", root).empty(),
            "a pack's version is read from its manifest");
    fs::remove_all(work, error);
    using tekito::userdata::OlderVersion;
    Require(OlderVersion(L"2026.11", L"2026.12") && OlderVersion(L"2026.11", L"2026.11.2") &&
                OlderVersion(L"2026.9", L"2026.11") && OlderVersion(L"", L"2026.11") && OlderVersion(L"x", L"2026.11"),
            "an older version is found older, part by part as numbers");
    Require(!OlderVersion(L"2026.11", L"2026.11") && !OlderVersion(L"2026.11.0", L"2026.11") &&
                !OlderVersion(L"2026.12", L"2026.11") && !OlderVersion(L"2026.11", L"bad"),
            "the same or a newer version is not offered to be replaced");
}

class TestFrequencyProvider final : public tekito::IFrequencyProvider {
public:
    [[nodiscard]] double Score(std::wstring_view word) const noexcept override {
        ++calls;
        return word == L"neume" ? 10.0 : 1.0;
    }
    [[nodiscard]] double TotalCount() const noexcept override { return 1e12; }

    mutable int calls{0};
};

class TestPhraseProvider final : public tekito::IPhraseContextProvider {
public:
    [[nodiscard]] double Score(std::wstring_view word,
                               std::wstring_view context) const noexcept override {
        ++calls;
        return word == L"neume" && context == L"context" ? 5.0 : 0.0;
    }
    [[nodiscard]] tekito::PhraseCounts Counts(std::wstring_view word,
                                              std::wstring_view context) const noexcept override {
        ++calls;
        return context == L"context" ? tekito::PhraseCounts{word == L"neume" ? 3.0 : 0.0, 10.0, 2.0}
                                     : tekito::PhraseCounts{};
    }

    mutable int calls{0};
};

void TestRankingDataBoundaries() {
    const tekito::BuiltinLexiconProvider lexicon;
    TestFrequencyProvider frequency;
    TestPhraseProvider phrase;
    tekito::CandidateGenerator generator(lexicon, frequency, phrase);
    const auto candidates = generator.Generate(L"neme", L"context");
    Require(std::any_of(candidates.begin(), candidates.end(), [](const auto& candidate) {
                return candidate.text == L"neume";
            }) &&
                frequency.calls > 0 && phrase.calls > 0,
            "frequency and phrase providers are queried independently");

    const tekito::BuiltinLexiconEntry lowEntry{
        L"name", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
    const tekito::BuiltinLexiconEntry highEntry{
        L"meme", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
    std::vector<tekito::CorrectionCandidate> ranked{
        {1, false, false, false, false, false, lowEntry, L"name", {1.0, 0.0, 0.0}},
        {1, false, false, false, false, false, highEntry, L"meme", {10.0, 0.0, 0.0}},
    };
    const tekito::CandidateRanker ranker;
    ranker.RankCorrections(ranked, 4);
    Require(ranked.front().entry.raw == L"meme",
            "candidate ranker can consume independent frequency signals");

    std::vector<tekito::CorrectionCandidate> personalized{
        {1, false, false, false, false, false, lowEntry, L"neme", {1.0, 0.0, 0.0}},
        {1, false, false, false, false, false, highEntry, L"neme", {1.0, 0.0, 0.35}},
    };
    ranker.RankCorrections(personalized, 4);
    Require(personalized.front().entry.raw == L"meme",
            "candidate ranker applies a bounded learned preference among similar candidates");

    {
        // Learning past a threshold and the combined score could make a
        // circle (A before B before C before A); the order is the same
        // whatever order the candidates came in.
        const tekito::BuiltinLexiconEntry a{L"aaaa", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
        const tekito::BuiltinLexiconEntry b{L"bbbb", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
        const tekito::BuiltinLexiconEntry c{L"cccc", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
        std::vector<tekito::CorrectionCandidate> base{
            {1, false, false, false, false, false, a, L"aaaa", {9.82, 0.0, -0.14}},
            {1, false, false, false, false, false, b, L"bbbb", {6.31, 0.0, 0.18}},
            {1, false, false, false, false, false, c, L"cccc", {0.19, 0.0, 0.20}},
        };
        std::vector<std::wstring> first;
        std::sort(base.begin(), base.end(), [](const auto& l, const auto& r) { return l.entry.raw < r.entry.raw; });
        bool same = true;
        do {
            auto ranked = base;
            ranker.RankCorrections(ranked, 4);
            std::vector<std::wstring> order;
            for (const auto& candidate : ranked) order.emplace_back(candidate.entry.raw);
            if (first.empty()) first = order;
            same = same && order == first;
        } while (std::next_permutation(base.begin(), base.end(),
                                       [](const auto& l, const auto& r) { return l.entry.raw < r.entry.raw; }));
        Require(same, "the ranker's order does not depend on the order candidates came in");
    }
}

void TestCompositeLexiconProvider() {
    tekito::UserDictionary dictionary;
    Require(dictionary.Add({1, L"ammotrack", L"AMMOTRACK", tekito::CandidatePolicyProtect}),
            "composite provider test accepts a user entry");

    const tekito::UserLexiconProvider userProvider(dictionary);
    const tekito::BuiltinLexiconProvider builtinProvider;
    const tekito::CompositeLexiconProvider provider(userProvider, builtinProvider);
    Require(provider.Entries().size() == userProvider.Entries().size() +
                                             builtinProvider.Entries().size(),
            "composite provider exposes primary and fallback entries");

    const tekito::CandidateGenerator generator(provider);
    const auto candidates = generator.Generate(L"ammotrack");
    Require(!candidates.empty() && candidates.front().text == L"AMMOTRACK",
            "user dictionary entry has priority over fallback lexicon");
    Require(HasFlag(candidates.front().sourceFlags,
                    tekito::CandidateSourceUserDictionary),
            "composite provider preserves user dictionary source metadata");

    // A live word (from the user's TSV files) is offered, never applied.
    tekito::UserDictionary live;
    Require(live.Add({1ull << 62, L"weather", L"Sunny, 18°C", tekito::CandidatePolicySuggestOnly}), "a live word is added");
    const tekito::UserLexiconProvider liveProvider(live);
    const tekito::CompositeLexiconProvider withLive(liveProvider, builtinProvider);
    const auto offered = tekito::CandidateGenerator(withLive).Generate(L"weather");
    const auto liveWord = std::find_if(offered.begin(), offered.end(), [](const auto& c) { return c.text == L"Sunny, 18°C"; });
    Require(liveWord != offered.end() && HasFlag(liveWord->policyFlags, tekito::CandidatePolicySuggestOnly),
            "a live word is among the candidates, only to choose");
}

void TestPolicyEngineBoundary() {
    const tekito::PolicyEngine policy;
    const tekito::BuiltinLexiconEntry slang{
        L"sus", L"suspicious", tekito::SemanticLabel::Slang,
        tekito::SemanticLabel::Standard, true, false};
    Require(policy.RawFlags(slang) == tekito::CandidatePolicyProtect,
            "policy engine protects TEKITO-owned expressions");
    Require(policy.CandidateFlags(slang) ==
                (tekito::CandidatePolicyExpand | tekito::CandidatePolicySuggestOnly),
            "policy engine marks standard expansions as suggest-only");
}

void TestCandidateRankerBoundary() {
    const tekito::BuiltinLexiconEntry shortEntry{
        L"hello", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
    const tekito::BuiltinLexiconEntry longEntry{
        L"environment", {}, tekito::SemanticLabel::Original, tekito::SemanticLabel::None, true, true};
    std::vector<tekito::CorrectionCandidate> candidates{
        {2, false, false, false, false, false, longEntry},
        {1, false, false, false, false, false, shortEntry},
    };

    const tekito::CandidateRanker ranker;
    ranker.RankCorrections(candidates, 7);
    Require(candidates.front().distance == 1,
            "candidate ranker prioritizes lower edit distance");
}

void TestUserDictionaryBoundary() {
    tekito::UserDictionary dictionary;
    Require(dictionary.Add({1, L"ammotrack", L"AMMOTRACK"}),
            "user dictionary accepts a valid entry");
    Require(!dictionary.Add({1, L"other", L"OTHER"}),
            "user dictionary rejects duplicate IDs");
    Require(!dictionary.Add({2, L"", L"EMPTY"}),
            "user dictionary rejects an empty raw key");
    Require(dictionary.Find(1) != nullptr && dictionary.Find(1)->candidate == L"AMMOTRACK",
            "user dictionary finds an entry by ID");
    Require(dictionary.Entries().size() == 1,
            "user dictionary exposes only accepted entries");
    Require(dictionary.Remove(1), "user dictionary removes an entry");
    Require(dictionary.Find(1) == nullptr && dictionary.Entries().empty(),
            "user dictionary is empty after removal");
}

void TestUserLexiconProviderBoundary() {
    tekito::UserDictionary dictionary;
    Require(dictionary.Add({1, L"ammotrack", L"AMMOTRACK", tekito::CandidatePolicyProtect}),
            "user lexicon test accepts a dictionary entry");

    const tekito::UserLexiconProvider provider(dictionary);
    Require(provider.Entries().size() == 1,
            "user lexicon provider exposes enabled entries");
    Require(HasFlag(provider.Entries().front().sourceFlags,
                    tekito::CandidateSourceUserDictionary),
            "user lexicon provider marks its source");

    const tekito::CandidateGenerator generator(provider);
    const auto candidates = generator.Generate(L"ammotrack");
    Require(!candidates.empty() && candidates.front().text == L"AMMOTRACK",
            "user dictionary candidate is generated first");
    Require(HasFlag(candidates.front().sourceFlags,
                    tekito::CandidateSourceUserDictionary),
            "user dictionary candidate preserves its source metadata");
    Require(candidates.front().dictionaryEntryId == L"user:ammotrack",
            "user dictionary candidate has a user entry ID");

    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"ammotrack", candidates);
    const auto boundary = state.OnSpace();
    Require(boundary.text == L"ammotrack " && !boundary.showCandidates &&
                state.State() == tekito::CompositionState::Boundary,
            "User Dictionary protect policy keeps raw text at the first Space boundary");

    tekito::UserDictionary correctionDictionary;
    Require(correctionDictionary.Add({2, L"neme", L"name", tekito::CandidatePolicyCorrect}),
            "User Dictionary correct policy accepts a correction entry");
    const tekito::UserLexiconProvider correctionProvider(correctionDictionary);
    const tekito::CandidateGenerator correctionGenerator(correctionProvider);
    state.BeginOrUpdate(L"neme", correctionGenerator.Generate(L"neme"));
    const auto correctionBoundary = state.OnSpace();
    Require(correctionBoundary.text == L"name " && state.IsActive(),
            "User Dictionary correct policy accepts its candidate at Space");

    // A slip in a word the user added is put right to it, in its capitals;
    // a mapping's typed side (neme) is not a word to put slips right to.
    tekito::UserDictionary words;
    Require(words.Add({3, L"ammotrack", L"ammotrack"}) && words.Add({4, L"zentrix", L"Zentrix"}) &&
                words.Add({5, L"neme", L"name", tekito::CandidatePolicyCorrect}),
            "user words are added");
    const tekito::UserLexiconProvider wordProvider(words);
    const tekito::CandidateGenerator wordGenerator(wordProvider);
    const auto offers = [&](std::wstring_view typed, std::wstring_view word) {
        const auto found = wordGenerator.Generate(typed);
        return std::any_of(found.begin(), found.end(), [&](const auto& candidate) { return candidate.text == word; });
    };
    Require(offers(L"ammotrak", L"ammotrack") && offers(L"zentirx", L"Zentrix") && !offers(L"nemo", L"neme"),
            "a slip in a user word offers the word");
}

void TestUserDictionaryEngineConnection() {
    const auto path = std::filesystem::temp_directory_path() /
                      L"tekito-user-dictionary-engine-test.db";
    std::error_code error;
    std::filesystem::remove(path, error);

    tekito::UserDictionary source;
    Require(source.Add({1, L"ammotrack", L"AMMOTRACK",
                         tekito::CandidatePolicyProtect, true, true}),
            "engine connection test accepts a user dictionary entry");

    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "engine connection test opens SQLite");
        Require(repository.Save(source), "engine connection test saves SQLite data");
    }

    tekito::UserDictionary dictionary;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "engine connection test reopens SQLite");
        Require(repository.Load(dictionary), "engine connection test loads SQLite data");
    }

    const auto engine = tekito::CreateDefaultConversionEngine(dictionary);
    Require(engine != nullptr, "default engine factory accepts a user dictionary");
    const auto result = engine->Convert({L"ammotrack"});
    Require(!result.candidates.empty() && result.candidates.front().text == L"AMMOTRACK",
            "loaded user dictionary candidate is generated first by the default engine");
    Require(HasFlag(result.candidates.front().sourceFlags,
                    tekito::CandidateSourceUserDictionary),
            "default engine preserves user dictionary source metadata");
    Require(result.candidates.front().dictionaryEntryId == L"user:ammotrack",
            "default engine preserves the user dictionary entry ID");

    std::filesystem::remove(path, error);
}

void TestUserDictionaryRefreshInPlace() {
    // The TSF edits the dictionary it gave the engine and asks the engine to
    // refresh, instead of rebuilding it (which reloads every Data Pack).
    tekito::UserDictionary dictionary;
    const auto engine = tekito::CreateDefaultConversionEngine(dictionary);
    Require(engine != nullptr, "refresh test creates the default engine");
    const auto before = engine->Convert({L"cpta"});
    Require(before.candidates.empty() || before.candidates.front().text != L"Capitata",
            "refresh test starts without the user entry");

    tekito::UserDictionary updated;
    Require(updated.Add({1, L"cpta", L"Capitata", tekito::CandidatePolicyCorrect, false, true}),
            "refresh test accepts a user dictionary entry");
    dictionary = std::move(updated);
    engine->RefreshUserDictionary();
    const auto added = engine->Convert({L"cpta"});
    Require(!added.candidates.empty() && added.candidates.front().text == L"Capitata",
            "refreshed engine offers a user entry added after it was created");

    dictionary = {};
    engine->RefreshUserDictionary();
    const auto removed = engine->Convert({L"cpta"});
    Require(std::none_of(removed.candidates.begin(), removed.candidates.end(),
                         [](const tekito::Candidate& candidate) {
                             return candidate.text == L"Capitata";
                         }),
            "refreshed engine drops a user entry removed after it was created");
}

void TestUndoneCorrectionIsOnlyOffered() {
    // Undoing an automatic correction (Backspace) keeps the word as typed
    // from then on; the correction is still in the list.
    tekito::UserDictionary dictionary;
    tekito::UserLearningStore learning;
    tekito::UserLearningProvider provider(learning);
    const auto engine = tekito::CreateDefaultConversionEngine(dictionary, provider);
    tekito::InputStateMachine state;
    state.BeginOrUpdate(L"teh", engine->Convert({L"teh"}).candidates);
    Require(state.OnSpace().text == L"the ", "undo test starts with teh corrected at Space");
    state.Reset();

    learning.RecordExposure(L"teh", L"the");
    learning.RecordUndo(L"teh", L"the");
    const auto after = engine->Convert({L"teh"}).candidates;
    state.BeginOrUpdate(L"teh", after);
    Require(state.OnSpace().text == L"teh ", "an undone correction is not applied again at Space");
    Require(std::any_of(after.begin(), after.end(), [](const auto& candidate) { return candidate.text == L"the"; }),
            "an undone correction is still offered");
}

void TestSqliteUserDictionaryRepository() {
    const auto path = std::filesystem::temp_directory_path() /
                      L"tekito-user-dictionary-repository-test.db";
    std::error_code error;
    std::filesystem::remove(path, error);

    tekito::UserDictionary source;
    Require(source.Add({1, L"ammotrack", L"AMMOTRACK", tekito::CandidatePolicyProtect,
                        true, true}),
            "sqlite test accepts enabled user entry");
    Require(source.Add({2, L"draft", L"Draft", tekito::CandidatePolicySuggestOnly,
                        false, false}),
            "sqlite test accepts disabled user entry");

    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "sqlite repository opens and creates its schema");
        Require(repository.IsOpen(), "sqlite repository reports open state");
        Require(repository.Save(source), "sqlite repository saves user dictionary entries");
    }

    tekito::UserDictionary loaded;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "sqlite repository reopens its database");
        Require(repository.Load(loaded), "sqlite repository loads user dictionary entries");
    }
    Require(loaded.Entries().size() == 2, "sqlite repository restores all entries");
    const auto* enabled = loaded.Find(1);
    const auto* disabled = loaded.Find(2);
    Require(enabled && enabled->candidate == L"AMMOTRACK" && enabled->caseSensitive,
            "sqlite repository restores candidate text and case sensitivity");
    Require(disabled && !disabled->enabled &&
                HasFlag(disabled->policyFlags, tekito::CandidatePolicySuggestOnly),
            "sqlite repository restores disabled state and policy flags");

    std::filesystem::remove(path, error);
}

void TestSqliteUserSettingsRepository() {
    const auto path = std::filesystem::temp_directory_path() /
                      L"tekito-user-settings-repository-test.db";
    std::error_code error;
    std::filesystem::remove(path, error);

    tekito::userdata::UserSettings source;
    source.defaultInputMode = tekito::InputMode::Direct;
    source.lastInputMode = tekito::InputMode::Direct;
    source.startMode = 2;
    source.switchOrder = 3142;
    source.keyPreset = 1;
    source.keyChanges = L"+\tAny\tCtrl+J\tToJapanese\n";
    source.japanese.kanjiRange = 3;
    source.japanese.kanjiGrade = 4;
    source.japanese.kanjiNames = true;
    source.japanese.numberStyle = 4;
    source.japanese.numpadDirect = false;
    source.mix.correction = false;
    source.english.spacelessEnglish = false;
    source.mix.settledMarker = true;
    source.learningEnabled = false;
    source.english.correction = false;
    source.english.commonMisspellings = false;
    source.english.contextSuggestions = false;
    source.english.completion = false;
    source.candidateWindowEnabled = false;
    source.english.phoneticSuggestions = false;
    source.english.socialExpressionRange = 4;
    source.socialPersonalization = 2;
    source.candidateWindowStyle = 1;
    source.toggleKey = 4;
    source.customToggleKey = L"Shift";
    source.uiLanguage = 2;
    source.keyboardType = 1;
    source.lastJapaneseProfileMode = tekito::InputMode::Convert;
    source.japaneseProfileEnglishMode = tekito::InputMode::Direct;
    source.japanese.spaceWidth = 2;
    source.japanese.punctuation = 3;
    source.japanese.digitWidth = 1;
    source.japanese.symbolWidth = 1;
    source.advancedSettings = true;
    source.japanese.prediction = false;
    source.candidateRows = 15;
    source.mix.punctuation = 2;
    source.mix.kanjiVariants = false;
    source.meaningsEnabled = false;
    source.japanese.enabled = false;
    source.modeIndicatorEnabled = false;
    source.dateConversion = false;
    source.numberConversion = false;
    source.symbolConversion = false;
    source.calculatorEnabled = false;
    source.excludedApps = {L"Code.exe", L"code.exe", L"game.exe"};
    {
        const tekito::userdata::UserSettings defaults;
        Require(defaults.lastJapaneseProfileMode == tekito::InputMode::Japanese &&
                    defaults.japaneseProfileEnglishMode == tekito::InputMode::Convert &&
                    defaults.keyboardType == 0,
                "the Japanese profile starts in Japanese, with Auto as its English mode");
    }
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "settings repository opens its database");
        Require(repository.SaveSettings(source), "settings repository saves input mode settings");
    }

    tekito::userdata::UserSettings loaded;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "settings repository reopens its database");
        Require(repository.LoadSettings(loaded), "settings repository loads input mode settings");
    }
    Require(loaded.defaultInputMode == tekito::InputMode::Direct &&
                loaded.lastInputMode == tekito::InputMode::Direct && loaded.startMode == 2 &&
                loaded.switchOrder == 3142,
            "settings repository restores all input mode settings");
    Require(loaded.japanese.kanjiRange == 3 && loaded.japanese.kanjiGrade == 4 && loaded.japanese.kanjiNames &&
                loaded.japanese.numberStyle == 4 && !loaded.japanese.numpadDirect && loaded.mix.numpadDirect && !loaded.mix.correction && !loaded.english.spacelessEnglish &&
                loaded.mix.settledMarker,
            "settings repository restores kanji, numbers, the keypad and Mix correction");
    {
        const auto modes = tekito::userdata::SwitchOrderModes(3142);
        Require(modes[0].first == tekito::InputMode::Convert && modes[1].first == tekito::InputMode::Japanese &&
                    modes[2].first == tekito::InputMode::Direct && modes[3].first == tekito::InputMode::Mixed &&
                    !tekito::userdata::ValidSwitchOrder(1224) && !tekito::userdata::ValidSwitchOrder(12345),
                "the switch order lists each mode once, in the order chosen");
        // The switch key's next mode, as the companion's click goes too.
        using tekito::InputMode;
        tekito::userdata::UserSettings round;
        round.japanese.enabled = true;
        round.mix.enabled = true;
        round.switchOrder = 1234;
        round.switchModes = 1 | 2 | 4;
        const auto next = [&](InputMode mode, bool japanese = true) {
            return tekito::userdata::NextSwitchMode(round, japanese, mode);
        };
        Require(next(InputMode::Japanese) == InputMode::Mixed && next(InputMode::Mixed) == InputMode::Convert &&
                    next(InputMode::Convert) == InputMode::Japanese && next(InputMode::Direct) == InputMode::Japanese,
                "the switch key goes round the chosen modes in order");
        Require(next(InputMode::Convert, false) == InputMode::Direct && next(InputMode::Direct, false) == InputMode::Convert,
                "on the English keyboard, Auto and Direct");
        round.mix.enabled = false;
        Require(next(InputMode::Japanese) == InputMode::Convert && next(InputMode::Convert) == InputMode::Japanese &&
                    tekito::userdata::AvailableMode(round, true, InputMode::Mixed) == InputMode::Japanese,
                "a mode turned off is left out, Mix standing for Japanese");
    }
    {
        // Older values: 常用 and 人名用, and numbers as typed.
        tekito::userdata::UserSettings older;
        older.japanese.kanjiRange = 1;
        older.japanese.numberStyle = 0;
        older.japanese.digitWidth = 2;
        tekito::userdata::UserSettings read;
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(path);
            Require(repository.Open() && repository.SaveSettings(older) && repository.LoadSettings(read),
                    "settings repository saves and loads older values");
        }
        Require(read.japanese.kanjiRange == 2 && read.japanese.kanjiNames && read.japanese.numberStyle == 3,
                "older kanji and number settings are read as the new ones");
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open() && repository.SaveSettings(source), "settings repository saves the settings again");
    }
    Require(loaded.keyPreset == 1 && loaded.keyChanges == source.keyChanges,
            "the key preset and the user's own key changes are kept");
    Require(!loaded.learningEnabled && !loaded.english.correction &&
                !loaded.english.commonMisspellings &&
                !loaded.english.contextSuggestions && !loaded.english.completion &&
                !loaded.candidateWindowEnabled && !loaded.english.phoneticSuggestions &&
                loaded.english.socialExpressionRange == 4 && loaded.socialPersonalization == 2,
            "settings repository restores Input and Learning settings");
    Require(loaded.candidateWindowStyle == 1 && loaded.toggleKey == 4 &&
                loaded.customToggleKey == L"Shift" &&
                loaded.uiLanguage == 2,
            "settings repository restores the candidate style and toggle key");
    Require(loaded.keyboardType == 1 &&
                loaded.lastJapaneseProfileMode == tekito::InputMode::Convert &&
                loaded.japaneseProfileEnglishMode == tekito::InputMode::Direct &&
                loaded.japanese.spaceWidth == 2 && loaded.japanese.punctuation == 3 && loaded.japanese.digitWidth == 0 /* as kanji numbers (style 4) start from */ && loaded.japanese.symbolWidth == 1 && loaded.advancedSettings &&
                !loaded.japanese.prediction &&
                loaded.candidateRows == 15 && loaded.mix.punctuation == 2 && !loaded.mix.kanjiVariants && !loaded.meaningsEnabled &&
                    !loaded.japanese.enabled && !loaded.modeIndicatorEnabled,
            "settings repository restores the keyboard and Japanese settings");
    Require(!loaded.dateConversion && !loaded.numberConversion && !loaded.symbolConversion &&
                !loaded.calculatorEnabled,
            "settings repository restores the special conversions");
    Require(loaded.excludedApps.size() == 2 && loaded.excludedApps[0] == L"Code.exe" &&
                loaded.excludedApps[1] == L"game.exe",
            "settings repository keeps excluded apps once each, ignoring case");

    {
        // Partial settings save: updating runtime mode fields from a stale
        // snapshot must never clobber toggleKey, customToggleKey, keyChanges,
        // or excludedApps.
        tekito::userdata::UserSettings stale;
        stale.toggleKey = 3;
        stale.customToggleKey.clear();
        stale.keyChanges.clear();
        stale.excludedApps.clear();
        stale.lastJapaneseProfileMode = tekito::InputMode::Mixed;
        stale.japaneseProfileEnglishMode = tekito::InputMode::Convert;
        tekito::userdata::UserSettings afterPartial;
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(path);
            constexpr const char* kModeKeys[] = {"last_japanese_profile_mode", "japanese_profile_english_mode"};
            constexpr const char* kBadKeys[] = {"no_such_setting_key"};
            Require(repository.Open() && repository.SaveSettingValues(stale, kModeKeys),
                    "partial settings save updates only the named keys");
            Require(!repository.SaveSettingValues(stale, kBadKeys),
                    "partial settings save refuses unknown keys");
            Require(repository.LoadSettings(afterPartial), "settings reload after partial save");
        }
        Require(afterPartial.lastJapaneseProfileMode == tekito::InputMode::Mixed &&
                    afterPartial.japaneseProfileEnglishMode == tekito::InputMode::Convert,
                "partial settings save persists the updated mode fields");
        Require(afterPartial.toggleKey == 4 && afterPartial.customToggleKey == L"Shift" &&
                    afterPartial.keyChanges == source.keyChanges && afterPartial.excludedApps.size() == 2,
                "partial settings save leaves unrelated settings untouched");
    }

    const std::vector<tekito::japanese::UserWord> sourceWords{
        {L"なかの", L"中埜", tekito::japanese::UserWordKind::Surname},
        {L"てきとう", L"TEKITO", tekito::japanese::UserWordKind::ProperNoun},
        {L"かお", L"(^^)", tekito::japanese::UserWordKind::Symbol, tekito::japanese::UserWordAction::Suggest},
        {L"きしゃ", L"汽車", tekito::japanese::UserWordKind::Noun, tekito::japanese::UserWordAction::Suppress}};
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "Japanese user words repository opens its database");
        Require(repository.SaveJapaneseUserWords(sourceWords), "Japanese user words are saved");
    }
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        std::vector<tekito::japanese::UserWord> loadedWords;
        Require(repository.Open() && repository.LoadJapaneseUserWords(loadedWords),
                "Japanese user words load");
        Require(loadedWords == sourceWords, "Japanese user words come back as saved, in order");
        Require(repository.SaveJapaneseUserWords({}) && repository.LoadJapaneseUserWords(loadedWords) &&
                    loadedWords.empty(),
                "saving no words empties the table");
    }
    {
        // A table from before the action column gets it, words given first.
        const auto oldPath = std::filesystem::temp_directory_path() / L"tekito-old-japanese-words.db";
        std::filesystem::remove(oldPath);
        sqlite3* database = nullptr;
        Require(sqlite3_open16(oldPath.c_str(), &database) == SQLITE_OK &&
                    sqlite3_exec(database,
                                 "CREATE TABLE japanese_user_words (reading TEXT NOT NULL, surface TEXT NOT NULL, "
                                 "kind TEXT NOT NULL, PRIMARY KEY (reading, surface));"
                                 "INSERT INTO japanese_user_words VALUES ('\xE3\x81\xAA', '\xE8\x8F\x9C', 'noun');",
                                 nullptr, nullptr, nullptr) == SQLITE_OK,
                "an old Japanese words table is made");
        sqlite3_close(database);
        std::vector<tekito::japanese::UserWord> migrated;
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(oldPath);
            Require(repository.Open() && repository.LoadJapaneseUserWords(migrated),
                    "an old Japanese words table opens");
        }
        Require(migrated.size() == 1 && migrated.front().surface == L"菜" &&
                    migrated.front().action == tekito::japanese::UserWordAction::First,
                "its words are given first");
        std::filesystem::remove(oldPath);
    }

    {
        // Settings saved by older versions: Mix takes Japanese mode's ways
        // of writing where it had none of its own, and what the two modes
        // (and Auto) shared is each one's own now, as it was.
        const auto oldPath = std::filesystem::temp_directory_path() / L"tekito-old-mix-style.db";
        std::filesystem::remove(oldPath);
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(oldPath);
            Require(repository.Open() && repository.SaveSettings({}), "settings for the older-settings test are saved");
        }
        sqlite3* database = nullptr;
        Require(sqlite3_open16(oldPath.c_str(), &database) == SQLITE_OK &&
                    sqlite3_exec(database,
                                 "DELETE FROM settings;"
                                 "INSERT INTO settings (key, value) VALUES ('japanese_punctuation', 3),"
                                 "('japanese_kanji_variants', 0), ('esc_steps_back', 1), ('bracket_pairs', 1),"
                                 "('spaceless_english', 0), ('shift_enter_commits_to_focus', 1),"
                                 "('japanese_letter_delay', 500), ('japanese_ignore_caps_lock', 0),"
                                 "('english_spelling', 2), ('doubled_word_check', 0), ('japanese_switch_order', 2),"
                                 "('restore_last_input_mode', 0);",
                                 nullptr, nullptr, nullptr) == SQLITE_OK,
                "settings as an older version saved them");
        sqlite3_close(database);
        tekito::userdata::UserSettings migrated;
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(oldPath);
            Require(repository.Open() && repository.LoadSettings(migrated), "the older settings load");
        }
        Require(migrated.japanese.punctuation == 3 && migrated.mix.punctuation == 3 && !migrated.japanese.kanjiVariants &&
                    !migrated.mix.kanjiVariants,
                "Mix writes as Japanese mode did");
        Require(migrated.japanese.escStepsBack && migrated.mix.escStepsBack && migrated.english.bracketPairs &&
                    migrated.japanese.bracketPairs && migrated.mix.bracketPairs && !migrated.english.spacelessEnglish &&
                    !migrated.japanese.spacelessEnglish && !migrated.mix.spacelessEnglish &&
                    migrated.japanese.shiftEnterToFocus && migrated.mix.shiftEnterToFocus &&
                    migrated.japanese.letterDelay == 500 && migrated.mix.letterDelay == 500 &&
                    !migrated.japanese.ignoreCapsLock && !migrated.mix.ignoreCapsLock,
                "what the modes shared is each mode's own, as it was");
        Require(migrated.english.spelling == 2 && migrated.mix.englishSpelling == 2 && !migrated.english.doubledWordCheck &&
                    !migrated.mix.doubledWordCheck,
                "English Auto's spelling and repeated words are Mix's too, as they were");
        Require(migrated.switchModes == (1 | 2 | 4 | 8) && migrated.startMode == 1,
                "the older switch order and start mode are read as the new ones");
        // Each mode's own from then on.
        migrated.mix.punctuation = 1;
        migrated.mix.escStepsBack = false;
        {
            tekito::userdata::SqliteUserDictionaryRepository repository(oldPath);
            tekito::userdata::UserSettings again;
            Require(repository.Open() && repository.SaveSettings(migrated) && repository.LoadSettings(again) &&
                        again.japanese.punctuation == 3 && again.mix.punctuation == 1 && again.japanese.escStepsBack &&
                        !again.mix.escStepsBack,
                    "Japanese mode and Mix each keep their own");
        }
        std::filesystem::remove(oldPath);
    }
    {
        // Every setting defined once: one key and one name each, and what is
        // set is what is read.
        std::set<std::string> keys;
        std::set<std::wstring> names;
        bool unique = true;
        bool roundTrips = true;
        for (const auto& setting : tekito::userdata::AllSettings()) {
            unique = unique && keys.insert(setting.stored).second && (!setting.name || names.insert(setting.name).second);
            if (!setting.name) continue;
            tekito::userdata::UserSettings settings;
            const int value = setting.isSwitch ? 1 - setting.get(settings) : setting.max;
            setting.set(settings, value);
            roundTrips = roundTrips && (setting.max <= setting.min || setting.get(settings) == value ||
                                        std::wstring_view(setting.name) == L"switchOrder" ||
                                        std::wstring_view(setting.name) == L"candidateRows");
            roundTrips = roundTrips && tekito::userdata::FindSetting(setting.name) == &setting;
        }
        Require(unique, "each setting has its own key and name");
        Require(roundTrips, "each setting reads back what is set, by its name");
        // Japanese mode's and Mix's options are apart: setting one leaves the other.
        tekito::userdata::UserSettings apart;
        tekito::userdata::FindSetting(L"mixPunctuation")->set(apart, 2);
        tekito::userdata::FindSetting(L"japaneseEscStepsBack")->set(apart, 1);
        Require(apart.mix.punctuation == 2 && apart.japanese.punctuation == 0 && apart.japanese.escStepsBack &&
                    !apart.mix.escStepsBack,
                "Japanese mode and Mix are set apart");
        // Look presets: the defaults are the standard one; a preset puts its
        // look settings and keeps the rest; one look setting changed after
        // leaves no preset.
        using tekito::userdata::LookPreset;
        tekito::userdata::UserSettings look;
        look.mix.punctuation = 2;
        Require(tekito::userdata::MatchingLookPreset(look) == LookPreset::Standard, "the defaults look standard");
        tekito::userdata::ApplyLookPreset(look, LookPreset::Quiet);
        Require(tekito::userdata::MatchingLookPreset(look) == LookPreset::Quiet && !look.modeUnderlineColors &&
                    !look.modeIndicatorEnabled && look.mix.punctuation == 2,
                "a look preset puts its look settings and keeps the rest");
        tekito::userdata::ApplyLookPreset(look, LookPreset::Clear);
        Require(tekito::userdata::MatchingLookPreset(look) == LookPreset::Clear && look.mix.settledMarker &&
                    look.mix.englishUnderline && look.candidateWindowScale == 120,
                "the clear preset shows every mark");
        look.candidateWindowScale = 145;
        Require(!tekito::userdata::MatchingLookPreset(look), "a look setting changed after leaves no preset");
        Require(tekito::userdata::LookPresetsJson().starts_with(L"[{\"modeUnderlineColors\":true,"),
                "the look presets are sent by their settings' names");
    }

    tekito::SocialLearningStore sourceSocial;
    sourceSocial.RecordExposure(L"lol", L"😂");
    sourceSocial.RecordSelection(L"lol", L"😂");
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "social learning repository opens its database");
        Require(repository.SaveSocialLearning(sourceSocial), "social learning repository saves events");
    }
    tekito::SocialLearningStore loadedSocial;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "social learning repository reopens its database");
        Require(repository.LoadSocialLearning(loadedSocial), "social learning repository loads events");
    }
    Require(loadedSocial.Entries().size() == 1 && loadedSocial.Entries()[0].exposure == 1,
            "social learning roundtrip keeps local event data");

    tekito::japanese::JapaneseLearningStore sourceJapanese;
    sourceJapanese.RecordChoice(L"きかい", L"機械", L"機会");
    sourceJapanese.RecordLanguage(L"sake", true);
    sourceJapanese.RecordLanguage(L"sake", true);
    sourceJapanese.RecordLanguage(L"home", true);
    sourceJapanese.RecordLanguage(L"home", false);
    Require(sourceJapanese.Language(L"home")->toJapanese == 1 && sourceJapanese.Language(L"home")->toEnglish == 0,
            "a language correction the other way starts again");
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "Japanese learning repository opens its database");
        Require(repository.SaveJapaneseLearning(sourceJapanese), "Japanese learning saves");
    }
    tekito::japanese::JapaneseLearningStore loadedJapanese;
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "Japanese learning repository reopens its database");
        Require(repository.LoadJapaneseLearning(loadedJapanese), "Japanese learning loads");
        Require(loadedJapanese.Preference(L"きかい", L"機械") == 1.0,
                "Japanese learning keeps what was chosen");
        Require(loadedJapanese.Language(L"sake") && loadedJapanese.Language(L"sake")->toEnglish == 2 &&
                    loadedJapanese.Language(L"home") && loadedJapanese.Language(L"home")->toJapanese == 1,
                "and the chunks put right to the other language (Mix)");
        Require(repository.ResetJapaneseLearning(), "Japanese learning resets");
        Require(repository.LoadJapaneseLearning(loadedJapanese) && loadedJapanese.Empty(),
                "resetting Japanese learning empties it");
    }

    // Learning by time: what was learned or changed since a time goes, what
    // was learned before and left as it was stays.
    {
        tekito::userdata::SqliteUserDictionaryRepository repository(path);
        Require(repository.Open(), "the repository opens for learning by time");
        tekito::japanese::JapaneseLearningStore older;
        older.RecordChoice(L"きかい", L"機械", L"機会");
        Require(repository.SaveJapaneseLearning(older), "the older learning saves");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const auto since = static_cast<std::int64_t>(std::time(nullptr));
        auto newer = older;
        newer.RecordChoice(L"こうえん", L"講演", L"公園");
        Require(repository.SaveJapaneseLearning(newer), "the newer learning saves");
        Require(repository.DeleteLearningSince(since), "learning since a time is deleted");
        tekito::japanese::JapaneseLearningStore left;
        Require(repository.LoadJapaneseLearning(left), "what is left loads");
        Require(left.Contains(L"きかい", L"機械") && !left.Contains(L"こうえん", L"講演"),
                "what was learned before stays; what was learned since goes");
        Require(repository.DeleteLearningSince(0) && repository.LoadJapaneseLearning(left) && left.Empty(),
                "since the start, everything goes");
    }

    std::filesystem::remove(path, error);
}

void TestRuntimeModeState() {
    constexpr wchar_t mappingName[] = L"Local\\TEKITO.RuntimeState.CoreTests.V4";
    tekito::userdata::RuntimeModeState first(tekito::InputMode::Convert, mappingName);
    tekito::userdata::RuntimeModeState second(tekito::InputMode::Convert, mappingName);
    Require(first.IsAvailable() && second.IsAvailable(),
            "runtime mode state opens a shared local mapping");
    Require(second.JapaneseMode() == tekito::InputMode::Japanese,
            "the Japanese profile starts in Japanese");
    const auto modeGeneration = second.ModeGeneration();
    first.SetMode(tekito::InputMode::Direct);
    Require(second.Mode() == tekito::InputMode::Direct &&
                second.ModeGeneration() > modeGeneration,
            "runtime mode changes are immediately visible across clients");
    const auto japaneseGeneration = second.ModeGeneration();
    first.SetJapaneseMode(tekito::InputMode::Convert);
    Require(second.JapaneseMode() == tekito::InputMode::Convert &&
                second.Mode() == tekito::InputMode::Direct &&
                second.ModeGeneration() > japaneseGeneration,
            "the Japanese profile's mode is shared on its own");
    const auto settingsGeneration = second.SettingsGeneration();
    first.NotifySettingsChanged();
    Require(second.SettingsGeneration() > settingsGeneration,
            "runtime settings notification is visible across clients");
    const auto dictionaryGeneration = second.DictionaryGeneration();
    first.NotifyDictionaryChanged();
    Require(second.DictionaryGeneration() > dictionaryGeneration,
            "runtime dictionary notification is visible across clients");
    const auto learningGeneration = second.LearningGeneration();
    first.NotifyLearningChanged();
    Require(second.LearningGeneration() > learningGeneration,
            "runtime learning notification is visible across clients");
    Require(!second.Secret(), "secret mode starts off");
    const auto secretGeneration = second.ModeGeneration();
    first.SetSecret(true);
    Require(second.Secret() && second.ModeGeneration() > secretGeneration,
            "secret mode is shared by every client, as a mode change");
    first.SetSecret(false);
    Require(!second.Secret(), "and turned off for all");
    Require(second.ActiveProcess() == 0, "no process types with TEKITO at first");
    first.SetActiveProcess(40);
    Require(second.ActiveProcess() == 40, "the process TEKITO types in is shared");
    second.ClearActiveProcess(41);
    Require(first.ActiveProcess() == 40, "put away in another process, it stays");
    second.ClearActiveProcess(40);
    Require(first.ActiveProcess() == 0, "put away there, none");
}

}  // namespace


// The user's database encrypted, read back, rescued with the recovery code,
// and back to plain; never changed while another connection has it open.
void TestUserDataEncryption() {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / ("tekito-encryption-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code error;
    fs::remove_all(folder, error);
    fs::create_directories(folder);
    const auto database = folder / L"user.db";
    const auto contains = [](const fs::path& file, std::string_view text) {
        std::ifstream in(file, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return bytes.find(text) != std::string::npos;
    };
    const auto remember = [&](const wchar_t* text) {
        tekito::userdata::SqliteUserDictionaryRepository repository(database);
        Require(repository.Open(), "the database opens");
        tekito::userdata::RecentConversion conversion{0, L"himitsu", text, L"Japanese", 1};
        Require(repository.AddRecentConversion(conversion, 30), "a conversion is kept");
    };
    const auto recalled = [&](const wchar_t* text) {
        tekito::userdata::SqliteUserDictionaryRepository repository(database);
        std::vector<tekito::userdata::RecentConversion> conversions;
        return repository.Open() && repository.LoadRecentConversions(conversions) &&
               std::any_of(conversions.begin(), conversions.end(), [&](const auto& c) { return c.text == text; });
    };
    remember(L"SECRETWORDONE");
    Require(!tekito::userdata::DatabaseEncrypted(database), "a new database is plain");

    const auto code = tekito::userdata::EnableEncryption(database);
    Require(code && code->size() == 29, "turning encryption on gives a recovery code (24 symbols in groups of four)");
    Require(tekito::userdata::DatabaseEncrypted(database), "with nothing else holding it, the database is encrypted at once");
    Require(recalled(L"SECRETWORDONE"), "what was kept reads back through the system's key");
    remember(L"SECRETWORDTWO");
    Require(recalled(L"SECRETWORDTWO"), "and new things are kept encrypted too");
    auto wal = database;
    wal += L"-wal";
    Require(!contains(database, "SECRETWORD") && !contains(wal, "SECRETWORD"), "the text is nowhere in the files");

    const auto plain = folder / L"rescued.db";
    Require(!tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), "0000-0000-0000-0000-0000-0000",
                                              plain),
            "a wrong recovery code opens nothing");
    std::string lower = *code;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    Require(tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), lower, plain),
            "the recovery code (in any case) rescues the database");
    Require(!tekito::userdata::DatabaseEncrypted(plain), "into a plain database");
    {
        tekito::userdata::SqliteUserDictionaryRepository rescued(plain);
        std::vector<tekito::userdata::RecentConversion> conversions;
        Require(rescued.Open() && rescued.LoadRecentConversions(conversions) && conversions.size() == 2,
                "with everything that was kept");
    }
    Require(!tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), "0000-0000-0000-0000-0000-0000",
                                              plain) &&
                fs::exists(plain) && !tekito::userdata::DatabaseEncrypted(plain),
            "a rescue that fails leaves the earlier rescue as it was");
    Require(!tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), lower, database) &&
                tekito::userdata::DatabaseEncrypted(database) && recalled(L"SECRETWORDTWO"),
            "a rescue never writes over the database it reads");
    Require(!tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), lower,
                                              tekito::userdata::UserKeyPath(database)) &&
                recalled(L"SECRETWORDTWO"),
            "nor over its key");

    {
        // A new recovery code while another connection has the database: a
        // new key waits; the new code opens it all along, and once nothing
        // holds it the database changes to the new key, which the old code
        // with an old copy of user.key does not open.
        const auto oldKey = folder / L"old-user.key";
        fs::copy_file(tekito::userdata::UserKeyPath(database), oldKey, fs::copy_options::overwrite_existing, error);
        std::optional<std::string> renewed;
        {
            tekito::userdata::SqliteUserDictionaryRepository holder(database);
            Require(holder.Open(), "a second process holds it");
            renewed = tekito::userdata::RenewRecoveryCode(database);
            Require(renewed && *renewed != *code, "a new recovery code is made");
            Require(tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), *renewed, plain),
                    "the new code rescues the database before it changes to the new key");
        }
        Require(recalled(L"SECRETWORDTWO"), "the next to open it alone changes it to the new key and reads it");
        Require(!tekito::userdata::RescueDatabase(database, oldKey, *code, plain),
                "then the old code with an old copy of user.key opens nothing");
        Require(tekito::userdata::RescueDatabase(database, tekito::userdata::UserKeyPath(database), *renewed, plain),
                "and the new code still rescues it");
        renewed = tekito::userdata::RenewRecoveryCode(database);
        Require(renewed && recalled(L"SECRETWORDTWO"), "renewed with nothing holding it, it changes key at once");
    }

    {
        // Turned off while another connection has it: it stays encrypted
        // until nothing does.
        tekito::userdata::SqliteUserDictionaryRepository holder(database);
        Require(holder.Open(), "a second process holds it");
        Require(tekito::userdata::DisableEncryption(database), "encryption is turned off");
        Require(tekito::userdata::DatabaseEncrypted(database), "but the database is not changed while it is held");
    }
    Require(recalled(L"SECRETWORDTWO"), "the next to open it alone makes it plain and reads it");
    Require(!tekito::userdata::DatabaseEncrypted(database), "and it is plain");
    fs::remove_all(folder, error);
}

// The uninstaller erases the database while apps still have it open: what
// they hold from before is not written back.
void TestEraseKeepsEarlierWritersOut() {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / ("tekito-erase-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code error;
    fs::remove_all(folder, error);
    fs::create_directories(folder);
    const auto database = folder / L"user.db";
    const tekito::userdata::RecentConversion conversion{0, L"himitsu", L"SECRETWORD", L"Japanese", 1};
    {
        tekito::userdata::SqliteUserDictionaryRepository before(database);
        Require(before.Open() && before.AddRecentConversion(conversion, 30), "an app keeps a conversion");
        {
            tekito::userdata::SqliteUserDictionaryRepository uninstaller(database);
            Require(uninstaller.Open() && uninstaller.EraseAll(), "the uninstaller erases the database");
        }
        Require(!before.AddRecentConversion(conversion, 30), "an app that opened it before writes nothing back");
        Require(!before.SaveSettings(tekito::userdata::UserSettings{}), "not its settings either");
        tekito::userdata::SqliteUserDictionaryRepository after(database);
        std::vector<tekito::userdata::RecentConversion> conversions;
        Require(after.Open() && after.LoadRecentConversions(conversions) && conversions.empty(), "the database stays empty");
        Require(after.AddRecentConversion(conversion, 30), "one that opens it after the erase writes as usual");
    }
    fs::remove_all(folder, error);
}

void TestSettingsCodeDecode() {
    // Base64url of {"japaneseLiveConversion":true,"candidateRows":9,"customToggleKey":"LeftShift","aiModel":2,"secretMode":true}
    const std::string v2 =
        "TEKITO-SETTINGS-2.eyJqYXBhbmVzZUxpdmVDb252ZXJzaW9uIjp0cnVlLCJjYW5kaWRhdGVSb3dzIjo5LCJjdXN0b21Ub2dnbGVLZXkiOiJMZWZ0U2hpZnQiLCJhaU1vZGVsIjoyLCJzZWNyZXRNb2RlIjp0cnVlfQ";
    tekito::userdata::UserSettings settings;
    const auto res = tekito::userdata::ApplySettingsCode(v2, settings);
    Require(res.has_value() && res->applied == 3, "v2 settings code applies recognized entries and skips PC-specific ones");
    Require(settings.japanese.liveConversion, "v2 settings code enables japanese live conversion");
    Require(settings.candidateRows == 9, "v2 settings code updates candidate rows");
    Require(res->customToggleKey && *res->customToggleKey == L"LeftShift", "v2 settings code returns customToggleKey");
    Require(settings.aiModel == 0, "v2 settings code ignores aiModel");

    // Legacy v1 mapping: {"escStepsBack":true} -> both japaneseEscStepsBack and mixEscStepsBack
    const std::string v1 = "TEKITO-SETTINGS-1.eyJlc2NTdGVwc0JhY2siOnRydWV9";
    tekito::userdata::UserSettings legacy;
    const auto r1 = tekito::userdata::ApplySettingsCode(v1, legacy);
    Require(r1.has_value() && r1->applied == 2, "v1 settings code maps shared option to both japanese and mix");
    Require(legacy.japanese.escStepsBack && legacy.mix.escStepsBack, "v1 settings code updates both modes");

    tekito::userdata::UserSettings untouched;
    Require(!tekito::userdata::ApplySettingsCode("not-a-code", untouched).has_value(),
            "invalid settings code is rejected");
}

void TestEnglishAutoBoost() {
    // Installed-pack integration tests for space-shift, bigram splits,
    // domain safety, data-driven homophone/PMI Recheck, and context completions.
    const auto dataRoot = tekito::DataPackRoot();
    if (dataRoot.empty() ||
        !std::filesystem::exists(tekito::FindDataPack(dataRoot, L"standard-english") / L"lexicon.txt")) {
        return;
    }
    tekito::CandidateEngine engine;
    tekito::SpaceBoundaryPolicy spacePolicy;

    const auto spaceResult = [&](std::wstring_view typed, std::wstring_view left = {},
                                 std::wstring_view right = {}) {
        tekito::ConversionRequest req;
        req.rawText = std::wstring(typed);
        req.context.precedingText = std::wstring(left);
        req.context.followingText = std::wstring(right);
        const auto res = engine.Convert(req);
        const auto pick = spacePolicy.SelectCorrection(typed, res.candidates);
        return pick ? (res.candidates[*pick].wordBeforeMeant + res.candidates[*pick].text)
                    : std::wstring(typed);
    };

    // Safety checks that hold regardless of whether the local phrase pack is installed
    for (const auto* safe : {L"safetensors", L"dotfiles", L"changelog", L"tokenizer", L"tsf", L"simd", L"wip", L"cannot", L"signup"}) {
        Require(spaceResult(safe, L"Use ") == safe, "technical term/compound/acronym stays untouched on Space");
    }
    Require(!engine.Recheck(L"send", L"I will ", L" you the report").has_value(),
            "Recheck leaves clean English sentence untouched");
    Require(!engine.Recheck(L"logs", L"Let me check the ", L" and get back to you").has_value(),
            "Recheck does not rewrite valid noun logs -> legs");

    if (!OptionalPackInstalled(L"phrase")) {
        return;
    }

    // Space-position shift
    Require(spaceResult(L"he", L"Saved int ") == L"in the", "space shift fixes int he -> in the");
    Require(spaceResult(L"dthe", L"Fast an ") == L"and the", "space shift fixes an dthe -> and the");
    Require(spaceResult(L"dbe", L"That woul ") == L"would be", "space shift fixes woul dbe -> would be");
    Require(spaceResult(L"efile", L"Open th ") == L"the file", "space shift fixes th efile -> the file");

    // Bigram 2-word and 3-word splits
    Require(spaceResult(L"thankyou", L"Please say ") == L"thank you", "bigram split fixes thankyou -> thank you");
    Require(spaceResult(L"aswell", L"We tested release ") == L"as well", "bigram split fixes aswell -> as well");
    Require(spaceResult(L"asfaras", L"Good ") == L"as far as", "3-word run-together fixes asfaras -> as far as");

    // Data-driven Homophone + Apostrophe + PMI Recheck
    Require(engine.Recheck(L"there", L"We visited ", L" office yesterday") == L"their",
            "Recheck catches there -> their");
    Require(engine.Recheck(L"its", L"I think ", L" going to rain today") == L"it's",
            "Recheck catches its -> it's");
    Require(engine.Recheck(L"it's", L"The dog wagged ", L" tail happily") == L"its",
            "Recheck catches it's -> its");
    Require(engine.Recheck(L"then", L"This build is faster ", L" the old one") == L"than",
            "Recheck catches then -> than");
    Require(engine.Recheck(L"desert", L"We ordered cake for ", L" tonight") == L"dessert",
            "Recheck catches desert -> dessert using PMI tie");
    Require(engine.Recheck(L"break", L"Press the ", L" pedal gently") == L"brake",
            "Recheck catches break -> brake using homophone + PMI");
    Require(engine.Recheck(L"weather", L"Tell me ", L" you can attend") == L"whether",
            "Recheck catches weather -> whether");
    Require(engine.Recheck(L"cant", L"I ", L" believe how fast it is") == L"can't",
            "Recheck catches cant -> can't");

    // Context-ranked completion
    tekito::ConversionRequest compReq;
    compReq.rawText = L"vul";
    compReq.context.precedingText = L"We fixed a critical ";
    compReq.options.completionEnabled = true;
    compReq.options.nextWordPrediction = true;
    const auto compRes = engine.Convert(compReq);
    bool foundVulTop3 = false;
    std::size_t rank = 0;
    for (const auto& c : compRes.candidates) {
        if (c.isOriginal || c.text == L"vul") continue;
        if (c.text == L"vulnerability" && rank < 3) foundVulTop3 = true;
        ++rank;
    }
    Require(foundVulTop3, "context completion promotes vulnerability after 'We fixed a critical '");
}

void TestCustomKeyboardLayouts() {
    struct ResetGuard {
        ~ResetGuard() { tekito::ResetKeyboardLayoutToDefault(); }
    } guard;

    // 1. Default QWERTY baseline remains unchanged.
    tekito::ResetKeyboardLayoutToDefault();
    Require(tekito::IsDefaultKeyboardLayout(), "default keyboard layout is QWERTY");
    Require(tekito::AreQwertyNeighbors(L'q', L'w') && tekito::AreQwertyNeighbors(L'g', L'h'),
            "default QWERTY preserves legacy neighbor pairs");
    Require(!tekito::AreQwertyNeighbors(L'q', L'l'), "default QWERTY keeps distant keys non-adjacent");

    // 2. Plain-text 3-row web diagram (Oonishi with `|` split divider).
    tekito::KeyboardLayoutDefinition oonishi;
    std::wstring format;
    const std::string oonishiText =
        "q l u , . | f w r y p\n"
        "e i a o - | k t n s h\n"
        "z x c v ; | g d m j b\n";
    Require(tekito::ParseKeyboardLayoutText(oonishiText, tekito::KeyboardFormFactor::Staggered, oonishi, &format),
            "plain-text 3-row Oonishi diagram parses");
    Require(format == L"text", "plain-text diagram detected as text format");
    Require(oonishi.form == tekito::KeyboardFormFactor::Split, "`|` divider auto-detects split keyboard");

    tekito::SetActiveKeyboardLayout(oonishi);
    Require(!tekito::IsDefaultKeyboardLayout(), "activating Oonishi switches away from default QWERTY");
    Require(tekito::AreQwertyNeighbors(L'q', L'l') && tekito::AreQwertyNeighbors(L'e', L'i') &&
                tekito::AreQwertyNeighbors(L'k', L't') && tekito::AreQwertyNeighbors(L't', L'n'),
            "Oonishi neighbors reflect actual key placement");
    Require(!tekito::AreQwertyNeighbors(L'q', L'w'), "QWERTY-only neighbor pair q-w is NOT adjacent on Oonishi");
    Require(!tekito::AreQwertyNeighbors(L'-', L'k') && !tekito::AreQwertyNeighbors(L'o', L'k'),
            "split Oonishi isolates left and right halves");

    // 3. TypoChannel adapts substitution costs to the active non-QWERTY geometry.
    tekito::TypoChannel channel;
    Require(channel.Load(tekito::PackDirectory(L"typo-channel") / L"channel.tsv"),
            "typo-channel loads for custom layout cost check");
    const double oonishiNear = channel.Substitution(L'k', L't', false);
    const double oonishiFar = channel.Substitution(L'q', L'w', false);
    Require(oonishiNear < oonishiFar,
            "TypoChannel scores active-layout neighbors (k-t on Oonishi) cheaper than distant keys (q-w)");

    // 4. Form factor toggle via ApplyKeyboardFormFactor.
    tekito::ApplyKeyboardFormFactor(oonishi, tekito::KeyboardFormFactor::Staggered);
    tekito::SetActiveKeyboardLayout(oonishi);
    Require(tekito::AreQwertyNeighbors(L'-', L'k'),
            "switching Oonishi from Split to Staggered reconnects center keys");
    tekito::ApplyKeyboardFormFactor(oonishi, tekito::KeyboardFormFactor::Split);
    tekito::SetActiveKeyboardLayout(oonishi);
    Require(!tekito::AreQwertyNeighbors(L'-', L'k'),
            "switching Oonishi back to Split isolates center keys again");

    // 5. Compact 3-row text & Markdown full-width table.
    tekito::KeyboardLayoutDefinition colemak;
    Require(tekito::ParseKeyboardLayoutText("qwfpgjluy;\narstdhneio\nzxcvbkm,./\n",
                                            tekito::KeyboardFormFactor::Staggered, colemak, &format),
            "compact 3-row Colemak parses");
    tekito::SetActiveKeyboardLayout(colemak);
    Require(tekito::AreQwertyNeighbors(L't', L'd') && tekito::AreQwertyNeighbors(L'n', L'e') &&
                !tekito::AreQwertyNeighbors(L'f', L'g'),
            "Colemak neighbors match physical positions");

    tekito::KeyboardLayoutDefinition mdLayout;
    const std::string mdText =
        "| Ｑ | Ｗ | Ｆ | Ｐ | Ｇ | Ｊ | Ｌ | Ｕ | Ｙ | ； |\n"
        "|----|----|----|----|----|----|----|----|----|----|\n"
        "| Ａ | Ｒ | Ｓ | Ｔ | Ｄ | Ｈ | Ｎ | Ｅ | Ｉ | Ｏ |\n"
        "| Ｚ | Ｘ | Ｃ | Ｖ | Ｂ | Ｋ | Ｍ | ， | ． | ／ |\n";
    Require(tekito::ParseKeyboardLayoutText(mdText, tekito::KeyboardFormFactor::Ortho, mdLayout, &format),
            "Markdown full-width table parses cleanly");

    // 6. Vial .vil 2D stacked split matrix with Home Row Mods & Layer-Tap wrappers.
    tekito::KeyboardLayoutDefinition vial;
    const std::string vialJson = R"JSON({
      "layout": [[
        ["KC_Q", "KC_W", "KC_F", "KC_P", "KC_B"],
        ["LGUI_T(KC_A)", "LALT_T(KC_R)", "LCTL_T(KC_S)", "LSFT_T(KC_T)", "KC_G"],
        ["KC_Z", "KC_X", "KC_C", "KC_D", "KC_V"],
        ["KC_J", "KC_L", "KC_U", "KC_Y", "KC_SCLN"],
        ["KC_M", "MT(MOD_RSFT, KC_N)", "LT(1, KC_E)", "RALT_T(KC_I)", "RGUI_T(KC_O)"],
        ["KC_K", "KC_H", "KC_COMM", "KC_DOT", "KC_SLSH"]
      ]]
    })JSON";
    Require(tekito::ParseKeyboardLayoutText(vialJson, tekito::KeyboardFormFactor::Ortho, vial, &format),
            "Vial .vil stacked split matrix with Home Row Mods parses");
    Require(format == L"vial" && vial.form == tekito::KeyboardFormFactor::Split,
            "Vial stacked matrix auto-detects vial format and Split form factor");
    tekito::SetActiveKeyboardLayout(vial);
    Require(tekito::AreQwertyNeighbors(L's', L't') && tekito::AreQwertyNeighbors(L'n', L'e'),
            "Vial unwraps LCTL_T/LSFT_T/MT/LT tap keycodes");
    Require(!tekito::AreQwertyNeighbors(L'g', L'm'),
            "Vial stacked split isolates left G from right M");

    // 7. QMK keymap.json + info.json with exact physical switch coordinates.
    tekito::KeyboardLayoutDefinition qmkPair;
    const std::string kmJson = R"({
      "keyboard": "corne",
      "layout": "LAYOUT_split_3x5",
      "layers": [[
        "KC_Q","KC_L","KC_U","KC_COMM","KC_DOT",  "KC_F","KC_W","KC_R","KC_Y","KC_P",
        "KC_E","KC_I","KC_A","KC_O","KC_MINS",    "KC_K","KC_T","KC_N","KC_S","KC_H",
        "KC_Z","KC_X","KC_C","KC_V","KC_SCLN",    "KC_G","KC_D","KC_M","KC_J","KC_B"
      ]]
    })";
    const std::string infoJson = R"({
      "keyboard_name": "Corne Split",
      "layouts": {
        "LAYOUT_split_3x5": {
          "layout": [
            {"x":0,"y":0},{"x":1,"y":0},{"x":2,"y":0},{"x":3,"y":0},{"x":4,"y":0},
            {"x":7,"y":0},{"x":8,"y":0},{"x":9,"y":0},{"x":10,"y":0},{"x":11,"y":0},
            {"x":0,"y":1},{"x":1,"y":1},{"x":2,"y":1},{"x":3,"y":1},{"x":4,"y":1},
            {"x":7,"y":1},{"x":8,"y":1},{"x":9,"y":1},{"x":10,"y":1},{"x":11,"y":1},
            {"x":0,"y":2},{"x":1,"y":2},{"x":2,"y":2},{"x":3,"y":2},{"x":4,"y":2},
            {"x":7,"y":2},{"x":8,"y":2},{"x":9,"y":2},{"x":10,"y":2},{"x":11,"y":2}
          ]
        }
      }
    })";
    Require(tekito::ParseQmkKeymapWithInfo(kmJson, infoJson, qmkPair),
            "QMK keymap.json paired with info.json parses with exact switch coordinates");
    Require(qmkPair.name == L"Corne Split" && qmkPair.form == tekito::KeyboardFormFactor::Split,
            "QMK info.json preserves keyboard name and detects physical split gap");

    // 8. KLE raw JSON (without outer brackets, with {x:2} split gap and shifted legends).
    tekito::KeyboardLayoutDefinition kle;
    const std::string kleRaw =
        "[\"Q\",\"W\",\"F\",\"P\",\"G\",{\"x\":2},\"J\",\"L\",\"U\",\"Y\",\":\\n;\"],\n"
        "[\"A\",\"R\",\"S\",\"T\",\"D\",{\"x\":2},\"H\",\"N\",\"E\",\"I\",\"O\"],\n"
        "[\"Z\",\"X\",\"C\",\"V\",\"B\",{\"x\":2},\"K\",\"M\",\"<\\n,\",\">\\n.\",\"?\\n/\"]\n";
    Require(tekito::ParseKeyboardLayoutText(kleRaw, tekito::KeyboardFormFactor::Staggered, kle, &format),
            "KLE raw JSON without outer brackets parses");
    Require(format == L"kle" && kle.form == tekito::KeyboardFormFactor::Split,
            "KLE parser detects kle format and {x:2} split gap");

    // 9. QMK keymap.c LAYOUT(...) snippet with comments.
    tekito::KeyboardLayoutDefinition keymapC;
    const std::string cSnippet = R"(
      // Base layer
      [0] = LAYOUT_split_3x5_3(
        KC_Q, KC_W, KC_F, KC_P, KC_B,   /* right */ KC_J, KC_L, KC_U, KC_Y, KC_SCLN,
        LGUI_T(KC_A), KC_R, KC_S, KC_T, KC_G,       KC_M, KC_N, KC_E, KC_I, KC_O,
        KC_Z, KC_X, KC_C, KC_D, KC_V,               KC_K, KC_H, KC_COMM, KC_DOT, KC_SLSH,
        KC_SPC, KC_ENT, KC_TAB,                     KC_BSPC, KC_ESC, KC_DEL
      ),
    )";
    Require(tekito::ParseKeyboardLayoutText(cSnippet, tekito::KeyboardFormFactor::Ortho, keymapC, &format),
            "QMK keymap.c LAYOUT(...) snippet with comments parses");
    Require(format == L"keymap-c", "QMK C snippet detected as keymap-c");

    // 10. Save / Load TSV round-trip.
    const auto tempFile = std::filesystem::temp_directory_path() / L"tekito-layout-roundtrip.tsv";
    Require(tekito::SaveKeyboardLayoutFile(tempFile, qmkPair), "SaveKeyboardLayoutFile writes TSV");
    tekito::KeyboardLayoutDefinition reloaded;
    Require(tekito::LoadKeyboardLayoutFile(tempFile, reloaded), "LoadKeyboardLayoutFile reads saved TSV");
    Require(reloaded.name == qmkPair.name && reloaded.form == qmkPair.form &&
                reloaded.keys.size() == qmkPair.keys.size(),
            "keyboard layout TSV round-trips name, form factor, and all key placements");
    std::error_code ec;
    std::filesystem::remove(tempFile, ec);

    // 11. Built optional keyboard-layouts Data Pack validates and all 12 presets load.
    const auto optionalPack = tekito::DataPackRoot() / L"optional" / L"keyboard-layouts";
    if (std::filesystem::exists(optionalPack / L"manifest.json", ec)) {
        tekito::userdata::DataPackStatus status;
        Require(tekito::userdata::ValidateDataPack(optionalPack, status) && status.packId == L"keyboard-layouts",
                "optional keyboard-layouts Data Pack passes ValidateDataPack");
        std::ifstream index(optionalPack / L"presets.tsv", std::ios::binary);
        std::size_t presetCount = 0;
        std::string line;
        while (std::getline(index, line)) {
            if (line.empty() || line[0] == '#') continue;
            const auto tab = line.find('\t');
            Require(tab != std::string::npos, "presets.tsv row has id and filename");
            auto file = line.substr(tab + 1);
            while (!file.empty() && (file.back() == '\r' || file.back() == '\n')) file.pop_back();
            tekito::KeyboardLayoutDefinition preset;
            Require(tekito::LoadKeyboardLayoutFile(optionalPack / std::filesystem::path(file), preset),
                    "each keyboard-layouts preset TSV loads");
            std::set<wchar_t> letters;
            for (const auto& k : preset.keys) {
                if (k.key >= L'a' && k.key <= L'z') letters.insert(k.key);
            }
            Require(letters.size() == 26, "every preset places all 26 unique letters a..z");
            ++presetCount;
        }
        Require(presetCount == 12, "keyboard-layouts pack contains all 12 verified presets");
    }

    // 12. Reset back to default QWERTY cleanly.
    tekito::ResetKeyboardLayoutToDefault();
    Require(tekito::IsDefaultKeyboardLayout(), "ResetKeyboardLayoutToDefault restores default QWERTY");
}

void TestEnglishVerticalKeys() {
    using tekito::EnglishKeyAction;
    using tekito::EnglishKeyActionFor;
    using tekito::keys::Key;
    using tekito::keys::KeyChord;

    const auto& keymap = tekito::keys::DefaultKeymap();
    tekito::InputStateMachine state;

    // Idle: vertical mode leaves arrows to the application.
    Require(EnglishKeyActionFor(state, KeyChord{Key::Left, 0}, keymap, true) == EnglishKeyAction::Application &&
                EnglishKeyActionFor(state, KeyChord{Key::Up, 0}, keymap, true) == EnglishKeyAction::Application,
            "English vertical mode leaves idle arrow keys to the application");

    // Active word with candidates: Left/Right step candidates across vertical columns,
    // while Up/Down end the word along the vertical text line.
    const auto cand = [](const wchar_t* text, bool orig = false) {
        tekito::Candidate c;
        c.text = text;
        c.isOriginal = orig;
        return c;
    };
    // Before cycling in vertical writing: Left (rotated Down) enters candidates,
    // while Down and Up end the word along the vertical text line.
    state.BeginOrUpdate(L"wrold", {cand(L"wrold", true), cand(L"world"), cand(L"would")});
    Require(EnglishKeyActionFor(state, KeyChord{Key::Left, 0}, keymap, true) == EnglishKeyAction::NextCandidate &&
                EnglishKeyActionFor(state, KeyChord{Key::Down, 0}, keymap, true) == EnglishKeyAction::EndWord &&
                EnglishKeyActionFor(state, KeyChord{Key::Up, 0}, keymap, true) == EnglishKeyAction::EndWord,
            "English vertical Left before cycling enters candidates while Up/Down end the word");

    // While cycling: Left/Right step candidates across vertical columns,
    // while Up/Down end the word along the vertical text line.
    [[maybe_unused]] auto stepped = state.OnTab();
    Require(EnglishKeyActionFor(state, KeyChord{Key::Left, 0}, keymap, true) == EnglishKeyAction::NextCandidate,
            "English vertical Left steps to next candidate");
    Require(EnglishKeyActionFor(state, KeyChord{Key::Right, 0}, keymap, true) == EnglishKeyAction::PreviousCandidate,
            "English vertical Right steps to previous candidate");
    Require(EnglishKeyActionFor(state, KeyChord{Key::Up, 0}, keymap, true) == EnglishKeyAction::EndWord,
            "English vertical Up ends word and passes through");
    Require(EnglishKeyActionFor(state, KeyChord{Key::Down, 0}, keymap, true) == EnglishKeyAction::EndWord,
            "English vertical Down ends word and passes through");

    // Horizontal (default): Down/Up step candidates, Left/Right end word.
    Require(EnglishKeyActionFor(state, KeyChord{Key::Down, 0}, keymap, false) == EnglishKeyAction::NextCandidate &&
                EnglishKeyActionFor(state, KeyChord{Key::Up, 0}, keymap, false) == EnglishKeyAction::PreviousCandidate &&
                EnglishKeyActionFor(state, KeyChord{Key::Left, 0}, keymap, false) == EnglishKeyAction::EndWord,
            "English horizontal arrow mapping stays unchanged");
}

void TestChromeDotColonAtomicRestore() {
    // Simulate a Chromium-like TSF document where RestoreBeforeCaret must
    // atomically restore the word before '.' or ':' AND append the next
    // character in one edit (if Insert were called afterward on a selected
    // span, Chromium's TSFTextStore would delete the restored word!).
    struct ChromiumLikeDoc final : tekito::EnglishDocument {
        std::wstring text;
        std::wstring composition;
        bool composing{false};
        bool restoredSpanSelected{false};
        int restoreCalls{0};
        int insertCallsAfterRestore{0};

        std::wstring TextBeforeCaret() override { return text + composition; }
        bool ReadAroundComposition(std::wstring& before, std::wstring& after) override {
            before = text;
            after.clear();
            return true;
        }
        bool HasComposition() override { return composing; }
        bool StartComposition() override {
            if (!composing) {
                composing = true;
                composition.clear();
            }
            return true;
        }
        bool StartCompositionBefore(std::size_t count) override {
            if (text.size() < count) return false;
            composition = text.substr(text.size() - count);
            text.erase(text.size() - count);
            composing = true;
            return true;
        }
        bool ReplaceComposition(const std::wstring& t) override {
            composition = t;
            return composing;
        }
        bool EndComposition() override {
            text += composition;
            composition.clear();
            composing = false;
            return true;
        }
        bool Insert(const std::wstring& inserted) override {
            if (restoredSpanSelected) {
                ++insertCallsAfterRestore;
                text = inserted;  // Mimics Chromium overwriting selected span!
                restoredSpanSelected = false;
                return true;
            }
            text += inserted;
            return true;
        }
        bool InsertPair(const std::wstring& open, const std::wstring& close) override { return Insert(open + close); }
        bool ReplaceBeforeCaret(std::size_t count, const std::wstring& replaced) override {
            if (text.size() < count) return false;
            text = text.substr(0, text.size() - count) + replaced;
            return true;
        }
        bool RestoreBeforeCaret(const std::wstring& shown, const std::wstring& typed) override {
            if (!text.ends_with(shown)) return false;
            ++restoreCalls;
            text = text.substr(0, text.size() - shown.size()) + typed;
            // Even if a host left the span selected, EnglishTyping must not
            // follow up with a separate Insert() call in the same keystroke.
            restoredSpanSelected = true;
            return true;
        }
        bool ShowCandidates() override { return true; }
        void HideCandidates() override {}
    };

    // Sentence-start capitalization engine: capitalizes the first letter on boundary.
    struct CapEngine final : tekito::IConversionEngine {
        tekito::ConversionResult Convert(const tekito::ConversionRequest& request) const override {
            tekito::ConversionResult result;
            if (request.context.sentenceStart && !request.rawText.empty() && std::iswlower(request.rawText.front())) {
                tekito::Candidate cap;
                cap.text = request.rawText;
                cap.text.front() = static_cast<wchar_t>(std::towupper(cap.text.front()));
                cap.policyFlags = tekito::CandidatePolicyNormalize;
                result.candidates.push_back(std::move(cap));
            }
            tekito::Candidate orig;
            orig.text = request.rawText;
            orig.isOriginal = true;
            orig.label = tekito::SemanticLabel::Original;
            result.candidates.push_back(std::move(orig));
            return result;
        }
    } engine;

    const auto typeAll = [&](ChromiumLikeDoc& doc, std::wstring_view keys) {
        tekito::EnglishTyping typing;
        typing.SetEngine(&engine);
        for (const wchar_t key : keys) {
            const auto in = typing.TranslateCharacter(key);
            if (!in) {
                doc.restoredSpanSelected = false;
                doc.Insert(std::wstring(1, key));
                continue;
            }
            const bool through = typing.LetsKeyThrough(*in);
            if (typing.Handle(doc, *in) != tekito::EnglishOutcome::Taken || through) {
                doc.restoredSpanSelected = false;
                doc.Insert(std::wstring(1, key));
            } else {
                // Next keystroke begins with collapsed caret after atomic SetSelection.
                doc.restoredSpanSelected = false;
            }
        }
    };

    {
        ChromiumLikeDoc doc;
        typeAll(doc, L"example.com");
        Require(doc.text == L"example.com" && doc.restoreCalls == 1 && doc.insertCallsAfterRestore == 0,
                "typing example.com at sentence start restores Example. -> example.c atomically without losing word");
    }
    {
        ChromiumLikeDoc doc;
        typeAll(doc, L"http://localhost:3000");
        Require(doc.text == L"http://localhost:3000" && doc.restoreCalls == 1 && doc.insertCallsAfterRestore == 0,
                "typing http:// at sentence start restores Http: -> http:/ atomically without losing word");
    }
}

int main() {
    TestKeymap();
    TestRunTogether();
    TestFirstSpaceAndLiveCycle();
    TestSpaceBoundaryAndAutoApplyPolicy();
    TestCorrectAtBoundaryOff();
    TestSentenceBoundaryAndCapitalizationProvenance();
    TestSpaceCyclesAndPreservesCandidateSelection();
    TestEngineAndAutoApplyPolicyIntegration();
    TestPagingAndLoop();
    TestFixedPageSize();
    TestShiftSpaceAndRestore();
    TestEnglishKeys();
    TestFunctionKeyF9PassThrough();
    TestEnglishTyping();
    TestFullWidthTyping();
    TestUserDataRoot();
    TestLiveWords();
    TestTabAndShiftTabCandidateSelection();
    TestSemanticCandidateActions();
    TestInputModeDirectPassThrough();
    TestEnterCandidateNavigation();
    TestCandidateClickAndArrowNavigationState();
    TestNoSkippedCandidatesAcrossFullCycle();
    TestPrintableAfterCyclingStartsCleanNextSession();
    TestPunctuationCommitsCurrentCandidateWithoutSpace();
    TestCancelRestoresRawInput();
    TestConversionEngineBoundary();
    TestCandidateEngine();
    TestBuiltinLexiconData();
    TestBuiltinLexiconProvider();
    TestExternalLexiconProvider();
    TestWikipediaCommonMisspellingsProvider();
    TestInstalledDataPacks();
    TestChatAbbreviationsStayAsTyped();
    TestTypoModelBoundary();
    TestTypoChannel();
    TestTargetTextCandidateDiagnostics();
    TestDictionaryServiceBoundary();
    TestUserDataEncryption();
    TestEraseKeepsEarlierWritersOut();
    TestLocalDataPackProviders();
    TestUserDictionaryImportExport();
    TestPhraseModel();
    TestUserLearningStore();
    TestSqliteUserLearningRepository();
    TestDataPackValidation();
    TestDataPackInstall();
    TestPostalCodeImport();
    TestImeDictionaryImport();
    TestEnglishWritingRules();
    TestEnglishWritingOptions();
    TestHyphenTypedWithout();
    TestEnglishSpelling();
    TestRankingDataBoundaries();
    TestCompositeLexiconProvider();
    TestPolicyEngineBoundary();
    TestCandidateRankerBoundary();
    TestUserDictionaryBoundary();
    TestUserLexiconProviderBoundary();
    TestUserDictionaryEngineConnection();
    TestUserDictionaryRefreshInPlace();
    TestUndoneCorrectionIsOnlyOffered();
    TestSqliteUserDictionaryRepository();
    TestSqliteUserSettingsRepository();
    TestSettingsCodeDecode();
    TestEnglishAutoBoost();
    TestCustomKeyboardLayouts();
    TestEnglishVerticalKeys();
    TestRuntimeModeState();
    TestChromeDotColonAtomicRestore();
    std::cout << "All TEKITO core tests passed.\n";
    return 0;
}
