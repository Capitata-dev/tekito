#pragma once

#include "Japanese/Composition/JapaneseKeys.h"

#include <windows.h>

namespace tekito::tsf {

// The key `virtualKey` is, by name (the keys that type a character by where
// they are on a US keyboard), and the modifiers held now.
[[nodiscard]] keys::KeyChord KeyChordFor(WPARAM virtualKey);
// The virtual key of `key` with the keyboard layout now; 0 for the keys
// that arrive as more than one (Hankaku/Zenkaku, Hiragana/Katakana, the
// IME keys, an Alt alone).
[[nodiscard]] UINT VirtualKeyFor(keys::Key key);

// A virtual key and the keyboard state now, as the Japanese composer's key
// handling reads it (japanese::TranslateKey). Shared by the text service
// and the testbed. `ignoreCapsLock` types letters as if Caps Lock were off.
// `kanaInput`: the keys type the kana printed on a JIS keyboard (かな入力),
// by where they are, so a US keyboard types them from the same places.
[[nodiscard]] japanese::KeyPress JapaneseKeyPressFor(WPARAM virtualKey, bool ignoreCapsLock, bool kanaInput = false);

}  // namespace tekito::tsf
