#include "Modes/Auto/EnglishKeys.h"

#include <array>
#include <cstddef>

namespace tekito {
namespace {

using keys::Key;
using keys::KeyState;
using keys::Operation;

// Keys that move the caret or focus: without a row they end the word and
// go on to the application.
bool IsCaretKey(Key key) {
    switch (key) {
    case Key::Left: case Key::Right: case Key::Up: case Key::Down:
    case Key::Home: case Key::End: case Key::PageUp: case Key::PageDown:
    case Key::Delete: case Key::Insert: case Key::Tab:
        return true;
    default:
        return false;
    }
}

}  // namespace

EnglishKeyAction EnglishKeyActionFor(const InputStateMachine& state, keys::KeyChord chord, const keys::Keymap& keymap) {
    const bool word = state.IsActive();
    const bool cycling = state.IsCandidateNavigationActive() || state.State() == CompositionState::Cycling;
    std::array<KeyState, 3> states{};
    std::size_t count = 0;
    if (word || cycling) {
        if (cycling) states[count++] = KeyState::EnglishCandidates;
        states[count++] = KeyState::EnglishWord;
    } else {
        states[count++] = KeyState::EnglishIdle;
    }
    states[count++] = KeyState::Any;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* row = keymap.Find(states[i], chord);
        if (!row) continue;
        switch (row->operation) {
        case Operation::Convert:
            if (word) return EnglishKeyAction::Convert;
            break;
        case Operation::NextCandidate:
            if (word || cycling) return EnglishKeyAction::NextCandidate;
            break;
        case Operation::PreviousCandidate:
            if (word || cycling) return EnglishKeyAction::PreviousCandidate;
            break;
        case Operation::Backspace:
            if (word) return EnglishKeyAction::Backspace;
            break;
        case Operation::Cancel:
            if (word) return EnglishKeyAction::Cancel;
            break;
        case Operation::Commit:
            if (word) return EnglishKeyAction::Commit;
            break;
        default:
            // A mode key is the text service's; Japanese's own do nothing here.
            if (keys::IsModeOperation(row->operation)) return EnglishKeyAction::Application;
            break;
        }
    }
    if (chord.IsShortcut()) return word ? EnglishKeyAction::EndWord : EnglishKeyAction::Application;
    if (chord.key >= Key::Space) {
        return word && IsCaretKey(chord.key) ? EnglishKeyAction::EndWord : EnglishKeyAction::Application;
    }
    return EnglishKeyAction::Typing;
}

}  // namespace tekito
