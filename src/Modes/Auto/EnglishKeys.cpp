#include "Modes/Auto/EnglishKeys.h"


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

bool Cycling(const InputStateMachine& state) {
    return state.IsCandidateNavigationActive() || state.State() == CompositionState::Cycling;
}

}  // namespace

keys::KeyStates EnglishKeyStates(const InputStateMachine& state) {
    keys::KeyStates states;
    if (state.IsActive() || Cycling(state)) {
        if (Cycling(state)) states.Add(KeyState::EnglishCandidates);
        states.Add(KeyState::EnglishWord);
    } else {
        states.Add(KeyState::EnglishIdle);
    }
    states.Add(KeyState::Any);
    return states;
}

EnglishKeyAction EnglishKeyActionFor(const InputStateMachine& state, keys::KeyChord chord,
                                     const keys::Keymap& keymap, bool vertical) {
    const bool word = state.IsActive();
    const bool cycling = Cycling(state);
    if (vertical && (word || cycling) && !chord.IsShortcut()) {
        switch (chord.key) {
        case Key::Up: chord.key = Key::Left; break;
        case Key::Down: chord.key = Key::Right; break;
        case Key::Left: chord.key = Key::Down; break;
        case Key::Right: chord.key = Key::Up; break;
        default: break;
        }
    }
    const auto keyStates = EnglishKeyStates(state);
    for (const auto keyState : keyStates.Span()) {
        const auto* row = keymap.Find(keyState, chord);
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
