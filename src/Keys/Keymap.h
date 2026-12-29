#pragma once

#include "Foundation/InputMode.h"
#include "Keys/KeyChord.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::keys {

// What a key does, apart from which key it is (Article 3). The modes'
// own code carries each one out; a key without one types its character,
// or goes on to the application.
enum class Operation : std::uint8_t {
    // The text being typed.
    Convert,             // convert, or the next candidate once converted
    NextCandidate,
    PreviousCandidate,
    NextPage,            // the candidate list a page on
    PreviousPage,
    FirstCandidate,
    LastCandidate,
    NextColumn,          // into the list's columns, else the next candidate
    PreviousColumn,      // back to the list's top from its columns, else the previous candidate
    FocusLeft,           // the phrase before
    FocusRight,
    FocusFirst,
    FocusLast,
    Shrink,              // the focused phrase a character shorter
    Grow,
    CaretLeft,           // before conversion: the caret in the typed text
    CaretRight,
    CaretStart,
    CaretEnd,
    DeleteForward,
    Backspace,
    Cancel,              // back to what was typed, or nothing
    Commit,
    CommitToFocus,       // the phrases up to the focused one (commits all when that is off)
    ShowCandidates,
    NextPrediction,
    PreviousPrediction,
    ClearPrediction,
    CycleKana,           // hiragana, katakana, half-width katakana in turn
    ToHiragana,
    ToKatakana,
    ToHalfKatakana,
    ToWideAlphanumeric,
    ToHalfAlphanumeric,
    UndoCommit,          // the text just committed back to typing
    Forget,              // the chosen prediction or candidate unlearned
    Reconvert,           // the selected text converted again
    InsertSpace,         // the space chosen in Settings (full- or half-width)
    InsertOtherSpace,    // the other one
    Nothing,             // the key is taken and does nothing
    // The mode.
    NextMode,            // the next mode of its round (the argument: japanese,mix,auto,direct)
    ToJapanese,
    ToMix,
    ToAuto,
    ToDirect,
    ToEnglish,           // from Japanese or Mix to English; in English, between Auto and Direct
    JapaneseOn,          // Japanese, where there is Japanese; Auto otherwise
    JapaneseOff,         // English; Direct where there is no Japanese
    InputHiragana,       // Japanese, typing hiragana
    InputKatakana,       // Japanese, typing katakana
};

// Whether `operation` changes the mode rather than the text being typed.
[[nodiscard]] constexpr bool IsModeOperation(Operation operation) noexcept {
    return operation >= Operation::NextMode;
}

[[nodiscard]] std::wstring_view OperationName(Operation operation) noexcept;
[[nodiscard]] std::optional<Operation> ParseOperation(std::wstring_view name) noexcept;

// When a row applies. The caller says which hold now, the most particular
// first (StatesNow); the first of them with a row for the key decides.
enum class KeyState : std::uint8_t {
    Any,                // always, last
    // Japanese and Mix.
    Idle,               // nothing being typed
    Composing,          // anything being typed (before the states below)
    Composition,        // typed, not converted
    Suggestion,         // typed, with predictions shown
    Prediction,         // a prediction chosen
    LiveConversion,     // typed, shown converted as typed
    Conversion,         // converted
    CandidateList,      // converted, with the list open
    // English Auto (and Direct, for the mode keys).
    EnglishIdle,
    EnglishWord,        // a word being typed
    EnglishCandidates,  // its candidates being gone through
};

// The states that hold now, the most particular first, as a mode works
// them out (japanese::KeyStatesNow, EnglishKeyStates).
struct KeyStates {
    std::array<KeyState, 8> list{};
    std::size_t count{0};
    void Add(KeyState state) noexcept {
        if (count < list.size()) list[count++] = state;
    }
    [[nodiscard]] std::span<const KeyState> Span() const& noexcept { return {list.data(), count}; }
    // Not of a temporary: `for (state : KeyStatesNow(...).Span())` would go
    // through its list after it is gone.
    std::span<const KeyState> Span() const&& = delete;
};

[[nodiscard]] std::wstring_view StateName(KeyState state) noexcept;
[[nodiscard]] std::optional<KeyState> ParseState(std::wstring_view name) noexcept;

// One row: in `state`, `chord` does `operation`.
struct Assignment {
    KeyState state{KeyState::Any};
    KeyChord chord;
    Operation operation{Operation::Nothing};
    // NextMode: its round.
    std::wstring argument;

    friend bool operator==(const Assignment&, const Assignment&) = default;
};

// Which key does what: rows, as a preset has them or the user changed
// them. One row for a key in a state.
class Keymap {
public:
    // Rows of text, one a line: state, key, operation and an argument,
    // tab-separated; # starts a comment. Lines that do not read are left
    // out, their numbers (from 1) in `bad`.
    [[nodiscard]] static Keymap Parse(std::wstring_view text, std::vector<std::size_t>* bad = nullptr);
    [[nodiscard]] std::wstring Text() const;

    // The row for `chord` in the first of `states` that has one.
    [[nodiscard]] const Assignment* Find(std::span<const KeyState> states, KeyChord chord) const noexcept;
    [[nodiscard]] const Assignment* Find(KeyState state, KeyChord chord) const noexcept;
    // Puts `row` in, in place of one for the same state and key.
    void Assign(Assignment row);
    bool Remove(KeyState state, KeyChord chord);
    [[nodiscard]] const std::vector<Assignment>& Rows() const noexcept { return rows_; }

    friend bool operator==(const Keymap&, const Keymap&) = default;

private:
    std::vector<Assignment> rows_;
};

// The user's changes to a preset, as text, a line each:
//   + state key operation [argument]   assigned (in place of the preset's row)
//   - state key                        taken away
//   ~ state key argument               the argument, where the key has a row
// So they follow the preset of the layout in use.
[[nodiscard]] Keymap WithChanges(Keymap keymap, std::wstring_view changes);
// The changes that make `edited` of `preset`.
[[nodiscard]] std::wstring ChangesFrom(const Keymap& preset, const Keymap& edited);

// The keyboard a table is for: a Japanese one (JIS) has Henkan, Muhenkan
// and Hankaku/Zenkaku; a US one does not.
enum class Layout : std::uint8_t { Japanese, Us };

// The presets, each with a table for each layout: 0 TEKITO's own, 1 AT style,
// 2 MS style (the keys that differ as Mozc's keymaps have them).
[[nodiscard]] std::size_t PresetCount() noexcept;
[[nodiscard]] std::wstring_view PresetId(std::size_t preset) noexcept;
[[nodiscard]] const Keymap& PresetKeymap(std::size_t preset, Layout layout);
// Lines of the preset files that did not read (tests).
[[nodiscard]] std::size_t PresetLinesNotRead();
// TEKITO's own for a Japanese keyboard (tests, tools).
[[nodiscard]] const Keymap& DefaultKeymap();

// The modes of a NextMode round ("japanese,mix,auto"), in order; unknown
// names are left out.
[[nodiscard]] std::vector<InputMode> ModeRound(std::wstring_view argument);
[[nodiscard]] std::wstring ModeRoundText(std::span<const InputMode> modes);

// The mode keys as Settings' simple rows choose them (UserSettings): the
// switch key, the Alt keys and the switch round. The keymap is the preset,
// these choices over it, then the user's own changes (KeymapFor).
struct KeyChoices {
    int toggleKey{1};     // 0 none, 1 the keyboard's own, 2 Ctrl+Space, 3 Ctrl+Shift+Space, 4 custom
    std::wstring customToggleKey;
    bool altSwitches{false};
    int altLeftMode{2};   // 0 Japanese, 1 Mix, 2 Auto, 3 Direct, 4 none
    int altRightMode{0};
    int switchModes{1 | 2 | 4};
    int switchOrder{1234};
    // Down arrow while typing a word in English Auto enters the candidate list.
    bool englishDownSelectsCandidate{true};
};
// The changes to a preset that make its mode keys do what `choices` say.
[[nodiscard]] std::wstring ChangesForChoices(const KeyChoices& choices);

}  // namespace tekito::keys
