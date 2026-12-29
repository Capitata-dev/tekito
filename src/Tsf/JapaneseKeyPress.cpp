#include "Tsf/JapaneseKeyPress.h"

#include <iterator>
#include <utility>

namespace tekito::tsf {
namespace {

bool KeyDown(int key) { return (GetKeyState(key) & 0x8000) != 0; }

// The kana a JIS keyboard has on the key at `scanCode`, with Shift or not;
// 0 for a key without one.
wchar_t KanaAt(UINT scanCode, bool shift) {
    struct KanaKey {
        UINT scan;
        wchar_t plain;
        wchar_t shifted;
    };
    static constexpr KanaKey kKeys[] = {
        {0x02, L'ぬ', 0}, {0x03, L'ふ', 0}, {0x04, L'あ', L'ぁ'}, {0x05, L'う', L'ぅ'}, {0x06, L'え', L'ぇ'},
        {0x07, L'お', L'ぉ'}, {0x08, L'や', L'ゃ'}, {0x09, L'ゆ', L'ゅ'}, {0x0A, L'よ', L'ょ'}, {0x0B, L'わ', L'を'},
        {0x0C, L'ほ', 0}, {0x0D, L'へ', 0}, {0x7D, L'ー', 0},
        {0x10, L'た', 0}, {0x11, L'て', 0}, {0x12, L'い', L'ぃ'}, {0x13, L'す', 0}, {0x14, L'か', 0},
        {0x15, L'ん', 0}, {0x16, L'な', 0}, {0x17, L'に', 0}, {0x18, L'ら', 0}, {0x19, L'せ', 0},
        {0x1A, L'゛', 0}, {0x1B, L'゜', L'「'},
        {0x1E, L'ち', 0}, {0x1F, L'と', 0}, {0x20, L'し', 0}, {0x21, L'は', 0}, {0x22, L'き', 0},
        {0x23, L'く', 0}, {0x24, L'ま', 0}, {0x25, L'の', 0}, {0x26, L'り', 0}, {0x27, L'れ', 0},
        {0x28, L'け', 0}, {0x2B, L'む', L'」'},
        {0x2C, L'つ', L'っ'}, {0x2D, L'さ', 0}, {0x2E, L'そ', 0}, {0x2F, L'ひ', 0}, {0x30, L'こ', 0},
        {0x31, L'み', 0}, {0x32, L'も', 0}, {0x33, L'ね', L'、'}, {0x34, L'る', L'。'}, {0x35, L'め', L'・'},
        {0x73, L'ろ', 0},
    };
    for (const auto& key : kKeys) {
        if (key.scan == scanCode) return shift && key.shifted ? key.shifted : key.plain;
    }
    return 0;
}

// The key a scan code is where a US keyboard has a key that types a mark;
// a Japanese keyboard's ろ, and the extra key beside the left Shift, as
// Oem102.
keys::Key MarkKeyAt(UINT scanCode) {
    struct MarkKey {
        UINT scan;
        keys::Key key;
    };
    static constexpr MarkKey kKeys[] = {
        {0x0C, keys::Key{'-'}}, {0x0D, keys::Key{'='}}, {0x1A, keys::Key{'['}}, {0x1B, keys::Key{']'}},
        {0x27, keys::Key{';'}}, {0x28, keys::Key{'\''}}, {0x29, keys::Key{'`'}}, {0x2B, keys::Key{'\\'}},
        {0x33, keys::Key{','}}, {0x34, keys::Key{'.'}}, {0x35, keys::Key{'/'}},
        {0x56, keys::Key::Oem102}, {0x73, keys::Key::Oem102},
    };
    for (const auto& key : kKeys) {
        if (key.scan == scanCode) return key.key;
    }
    return keys::Key::None;
}

keys::Key NamedKey(WPARAM virtualKey) {
    using keys::Key;
    switch (virtualKey) {
    case VK_SPACE: return Key::Space;
    case VK_RETURN: return Key::Enter;
    case VK_BACK: return Key::Backspace;
    case VK_ESCAPE: return Key::Escape;
    case VK_TAB: return Key::Tab;
    case VK_LEFT: return Key::Left;
    case VK_RIGHT: return Key::Right;
    case VK_UP: return Key::Up;
    case VK_DOWN: return Key::Down;
    case VK_HOME: return Key::Home;
    case VK_END: return Key::End;
    case VK_PRIOR: return Key::PageUp;
    case VK_NEXT: return Key::PageDown;
    case VK_DELETE: return Key::Delete;
    case VK_INSERT: return Key::Insert;
    case VK_CONVERT: return Key::Henkan;
    case VK_NONCONVERT: return Key::Muhenkan;
    // Hankaku/Zenkaku sends 0xF3 and 0xF4 in turn (VK_KANJI with Alt);
    // Hiragana/Katakana 0xF2, or 0xF1 with Shift.
    case 0xF3: case 0xF4: case VK_KANJI: return Key::HankakuZenkaku;
    case 0xF2: return Key::Hiragana;
    case 0xF1: return Key::Katakana;
    case 0x16: return Key::ImeOn;
    case 0x1A: return Key::ImeOff;
    default: break;
    }
    if (virtualKey >= VK_F1 && virtualKey <= VK_F12) {
        return static_cast<Key>(static_cast<int>(Key::F1) + static_cast<int>(virtualKey - VK_F1));
    }
    return Key::None;
}

}  // namespace

keys::KeyChord KeyChordFor(WPARAM virtualKey) {
    keys::KeyChord chord;
    if (KeyDown(VK_SHIFT)) chord.modifiers |= keys::kShift;
    if (KeyDown(VK_CONTROL)) chord.modifiers |= keys::kCtrl;
    if (KeyDown(VK_MENU)) chord.modifiers |= keys::kAlt;
    if (KeyDown(VK_LWIN) || KeyDown(VK_RWIN)) chord.modifiers |= keys::kWin;
    chord.key = NamedKey(virtualKey);
    if (chord.key != keys::Key::None) return chord;
    if ((virtualKey >= 'A' && virtualKey <= 'Z') || (virtualKey >= '0' && virtualKey <= '9')) {
        chord.key = static_cast<keys::Key>(virtualKey);
        return chord;
    }
    chord.key = MarkKeyAt(MapVirtualKeyW(static_cast<UINT>(virtualKey), MAPVK_VK_TO_VSC));
    return chord;
}

UINT VirtualKeyFor(keys::Key key) {
    using keys::Key;
    const auto code = static_cast<unsigned>(key);
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return code;
    if (key >= Key::F1 && key <= Key::F12) return VK_F1 + (code - static_cast<unsigned>(Key::F1));
    switch (key) {
    case Key::Space: return VK_SPACE;
    case Key::Enter: return VK_RETURN;
    case Key::Backspace: return VK_BACK;
    case Key::Escape: return VK_ESCAPE;
    case Key::Tab: return VK_TAB;
    case Key::Left: return VK_LEFT;
    case Key::Right: return VK_RIGHT;
    case Key::Up: return VK_UP;
    case Key::Down: return VK_DOWN;
    case Key::Home: return VK_HOME;
    case Key::End: return VK_END;
    case Key::PageUp: return VK_PRIOR;
    case Key::PageDown: return VK_NEXT;
    case Key::Delete: return VK_DELETE;
    case Key::Insert: return VK_INSERT;
    case Key::Henkan: return VK_CONVERT;
    case Key::Muhenkan: return VK_NONCONVERT;
    default: break;
    }
    // A mark: the key where it is on a US keyboard (Oem102 tries ISO 0x56 then JIS 0x73).
    for (const UINT scan : {0x0Cu, 0x0Du, 0x1Au, 0x1Bu, 0x27u, 0x28u, 0x29u, 0x2Bu, 0x33u, 0x34u, 0x35u, 0x56u, 0x73u}) {
        if (MarkKeyAt(scan) == key) {
            if (const UINT vk = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK); vk != 0) return vk;
        }
    }
    return 0;
}

japanese::KeyPress JapaneseKeyPressFor(WPARAM virtualKey, bool ignoreCapsLock, bool kanaInput) {
    japanese::KeyPress press;
    press.chord = KeyChordFor(virtualKey);
    if (virtualKey >= '1' && virtualKey <= '9') press.digit = static_cast<int>(virtualKey - '0');
    if (virtualKey >= VK_NUMPAD1 && virtualKey <= VK_NUMPAD9) press.digit = static_cast<int>(virtualKey - VK_NUMPAD0);
    // A named key types nothing; with Ctrl, Alt or Windows held a key is a
    // shortcut (Ctrl+U to Ctrl+T are the table's, as F6 to F10).
    if (press.chord.key >= keys::Key::Space || press.chord.IsShortcut()) return press;
    const bool shift = press.chord.Has(keys::kShift);
    if (kanaInput) {
        const UINT scan = MapVirtualKeyW(static_cast<UINT>(virtualKey), MAPVK_VK_TO_VSC);
        if (const wchar_t kana = KanaAt(scan, shift)) {
            press.character = kana;
            press.digit = 0;
            return press;
        }
    }
    // What the key types with the keyboard layout and state now.
    BYTE keyboardState[256]{};
    if (!GetKeyboardState(keyboardState)) return press;
    if (ignoreCapsLock) keyboardState[VK_CAPITAL] &= static_cast<BYTE>(~1u);
    wchar_t buffer[8]{};
    const UINT scanCode = MapVirtualKeyW(static_cast<UINT>(virtualKey), MAPVK_VK_TO_VSC);
    // Flag 4: the keyboard's state is left as it is, so a dead key (` ^ ~
    // on US-International) still works on the next key, though the key is
    // read twice (when tested, then when pressed).
    const int count = ToUnicodeEx(static_cast<UINT>(virtualKey), scanCode, keyboardState, buffer,
                                  static_cast<int>(std::size(buffer)), 4, GetKeyboardLayout(0));
    if (count == 1) press.character = buffer[0];
    return press;
}

}  // namespace tekito::tsf
