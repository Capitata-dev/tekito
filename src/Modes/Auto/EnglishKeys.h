#pragma once

#include "Keys/Keymap.h"
#include "Modes/Auto/InputStateMachine.h"

#include <cstdint>

namespace tekito {

// What a key does in English Auto, and to an English word typed inside
// Japanese, apart from the text service: the TSF text service and the
// testbed both read it here, then do it.
enum class EnglishKeyAction : std::uint8_t {
    Application,        // not ours: the application's (a mode key: the text service's)
    Typing,             // what the key types decides
    Convert,            // the word converted, then the next candidate
    NextCandidate,
    PreviousCandidate,
    Backspace,
    Cancel,
    Commit,
    EndWord,            // the word committed as it stands; the key goes on to the application
};

// The keymap's states that hold now, the most particular first.
[[nodiscard]] keys::KeyStates EnglishKeyStates(const InputStateMachine& state);

// The keymap's row for `chord` in the states that hold now decides; without
// one, a shortcut or a key that moves the caret ends the word, another
// named key is the application's, and a key that types types.
// When `vertical` is true (vertical writing), arrows rotate 90 degrees
// clockwise while active so Left/Right step candidates and Up/Down end the word.
[[nodiscard]] EnglishKeyAction EnglishKeyActionFor(const InputStateMachine& state, keys::KeyChord chord,
                                                   const keys::Keymap& keymap, bool vertical = false);

}  // namespace tekito
