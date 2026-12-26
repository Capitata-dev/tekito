#include "Keys/KeyChord.h"

#include <array>
#include <cwctype>
#include <utility>

namespace tekito::keys {
namespace {

constexpr std::pair<Key, std::wstring_view> kNames[] = {
    {Key::Space, L"Space"},
    {Key::Enter, L"Enter"},
    {Key::Backspace, L"Backspace"},
    {Key::Escape, L"Esc"},
    {Key::Tab, L"Tab"},
    {Key::Left, L"Left"},
    {Key::Right, L"Right"},
    {Key::Up, L"Up"},
    {Key::Down, L"Down"},
    {Key::Home, L"Home"},
    {Key::End, L"End"},
    {Key::PageUp, L"PageUp"},
    {Key::PageDown, L"PageDown"},
    {Key::Delete, L"Delete"},
    {Key::Insert, L"Insert"},
    {Key::F1, L"F1"},
    {Key::F2, L"F2"},
    {Key::F3, L"F3"},
    {Key::F4, L"F4"},
    {Key::F5, L"F5"},
    {Key::F6, L"F6"},
    {Key::F7, L"F7"},
    {Key::F8, L"F8"},
    {Key::F9, L"F9"},
    {Key::F10, L"F10"},
    {Key::F11, L"F11"},
    {Key::F12, L"F12"},
    {Key::Henkan, L"Henkan"},
    {Key::Muhenkan, L"Muhenkan"},
    {Key::Hiragana, L"Hiragana"},
    {Key::Katakana, L"Katakana"},
    {Key::HankakuZenkaku, L"HankakuZenkaku"},
    {Key::Oem102, L"Oem102"},
    {Key::ImeOn, L"ImeOn"},
    {Key::ImeOff, L"ImeOff"},
    {Key::LeftAlt, L"LeftAlt"},
    {Key::RightAlt, L"RightAlt"},
    {Key::Shift, L"Shift"},
    {Key::LeftShift, L"LeftShift"},
    {Key::RightShift, L"RightShift"},
    {Key::LeftCtrl, L"LeftCtrl"},
    {Key::RightCtrl, L"RightCtrl"},
};

constexpr std::pair<Modifier, std::wstring_view> kModifiers[] = {
    {kCtrl, L"Ctrl"},
    {kAlt, L"Alt"},
    {kShift, L"Shift"},
    {kWin, L"Win"},
};

bool SameName(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

std::optional<Key> ParseKey(std::wstring_view text) {
    for (const auto& [key, name] : kNames) {
        if (SameName(text, name)) return key;
    }
    if (text.size() == 1) {
        const Key key = KeyTyping(text[0]);
        if (key != Key::None) return key;
    }
    return std::nullopt;
}

}  // namespace

Key KeyTyping(wchar_t character) noexcept {
    if (character >= L'a' && character <= L'z') character = static_cast<wchar_t>(character - L'a' + L'A');
    if ((character >= L'A' && character <= L'Z') || (character >= L'0' && character <= L'9')) {
        return static_cast<Key>(character);
    }
    if (std::wstring_view(L"`-=[]\\;',./").find(character) != std::wstring_view::npos) return static_cast<Key>(character);
    return Key::None;
}

std::wstring ChordText(KeyChord chord) {
    std::wstring text;
    for (const auto& [modifier, name] : kModifiers) {
        if (!chord.Has(modifier)) continue;
        text += name;
        text.push_back(L'+');
    }
    for (const auto& [key, name] : kNames) {
        if (key == chord.key) return text + std::wstring(name);
    }
    const auto code = static_cast<std::uint16_t>(chord.key);
    if (code > 0x20 && code < 0x7F) {
        text.push_back(static_cast<wchar_t>(code));
        return text;
    }
    return text + L"None";
}

std::optional<KeyChord> ParseChord(std::wstring_view text) {
    KeyChord chord;
    while (true) {
        // The last part is the key ("Ctrl++" is no chord: no key types +
        // without Shift).
        const std::size_t plus = text.find(L'+');
        if (plus == std::wstring_view::npos || plus + 1 == text.size()) break;
        const std::wstring_view part = text.substr(0, plus);
        bool found = false;
        for (const auto& [modifier, name] : kModifiers) {
            if (!SameName(part, name)) continue;
            chord.modifiers |= modifier;
            found = true;
        }
        if (!found) return std::nullopt;
        text.remove_prefix(plus + 1);
    }
    const auto key = ParseKey(text);
    if (!key) return std::nullopt;
    chord.key = *key;
    return chord;
}

}  // namespace tekito::keys
