#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tekito::keys {

// A key, apart from the keyboard layout and from Windows: the keys with a
// name, and the keys that type a character, by the character a US keyboard
// types with them and no Shift ('A'-'Z' in capitals, '0'-'9', '`', '-',
// ...; the key where a US keyboard has ` is "`" on a Japanese one too).
enum class Key : std::uint16_t {
    None = 0,
    // 0x21-0x7E: the keys that type a character, by that character.
    Space = 0x100,
    Enter,
    Backspace,
    Escape,
    Tab,
    Left,
    Right,
    Up,
    Down,
    Home,
    End,
    PageUp,
    PageDown,
    Delete,
    Insert,
    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,
    // A Japanese keyboard's own keys.
    Henkan,
    Muhenkan,
    Hiragana,
    Katakana,
    HankakuZenkaku,
    // The key left of the right Shift on a Japanese keyboard (ろ), and the
    // extra one beside the left Shift elsewhere.
    Oem102,
    // What some keyboards send to turn Japanese on and off.
    ImeOn,
    ImeOff,
    // Modifier keys pressed and let go with nothing else.
    LeftAlt,
    RightAlt,
    Shift,
    LeftShift,
    RightShift,
    LeftCtrl,
    RightCtrl,
};

[[nodiscard]] constexpr bool IsModifierTapKey(Key key) noexcept {
    return key == Key::LeftAlt || key == Key::RightAlt || key == Key::Shift ||
           key == Key::LeftShift || key == Key::RightShift || key == Key::LeftCtrl ||
           key == Key::RightCtrl;
}

enum Modifier : std::uint8_t {
    kShift = 1,
    kCtrl = 2,
    kAlt = 4,
    kWin = 8,
};

struct KeyChord {
    Key key{Key::None};
    std::uint8_t modifiers{0};

    [[nodiscard]] bool Has(Modifier modifier) const noexcept { return (modifiers & modifier) != 0; }
    // Ctrl, Alt or Windows held: a shortcut rather than typing.
    [[nodiscard]] bool IsShortcut() const noexcept { return (modifiers & (kCtrl | kAlt | kWin)) != 0; }
    friend bool operator==(const KeyChord&, const KeyChord&) = default;
};

// The key that types `character` on a US keyboard without Shift (A for a
// and A), or None.
[[nodiscard]] Key KeyTyping(wchar_t character) noexcept;

// "Ctrl+Shift+Space", "Alt+`", "Henkan": the modifiers in the order Ctrl,
// Alt, Shift, Win, then the key.
[[nodiscard]] std::wstring ChordText(KeyChord chord);
// The chord ChordText writes as `text` (names in any case); nothing when
// it is no chord.
[[nodiscard]] std::optional<KeyChord> ParseChord(std::wstring_view text);

}  // namespace tekito::keys
