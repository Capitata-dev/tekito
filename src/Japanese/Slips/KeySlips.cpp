#include "Japanese/Slips/KeySlips.h"

#include "Foundation/KeyboardGeometry.h"

#include <charconv>

namespace tekito::japanese {
namespace {

constexpr std::wstring_view kVowels = L"aiueo";
// Keys a slip may have left out: a vowel, the n of ん, and with
// KeySlipCosts::consonantsDropped the consonants of romaji (not l, x, q or
// v, which spell small or rare kana), besides the key after it (っ).
constexpr std::wstring_view kDroppedVowelsAndN = L"aiueon";
constexpr std::wstring_view kDroppedConsonants = L"kgsztdhbpmyrwjfc";
constexpr std::string_view kNames[kKeySlipKinds] = {
    "near-key",          "other-vowel",       "other-key",  "dropped-vowel", "dropped-n",
    "dropped-nn",        "dropped-consonant", "dropped-double", "dropped-long", "repeated",
    "extra-near",        "extra-other",       "swapped",
};

bool IsLetter(wchar_t c) noexcept { return c >= L'a' && c <= L'z'; }
bool IsVowel(wchar_t c) noexcept { return c != 0 && kVowels.find(c) != std::wstring_view::npos; }
wchar_t At(std::wstring_view keys, std::size_t at) noexcept { return at < keys.size() ? keys[at] : L'\0'; }

std::optional<KeySlipKind> Replaced(wchar_t typed, wchar_t meant, bool vowelsReplaced, bool otherKeys) {
    if (typed == meant || !IsLetter(meant)) return std::nullopt;
    if (vowelsReplaced && IsVowel(typed) && IsVowel(meant)) return KeySlipKind::OtherVowel;
    if (AreQwertyNeighbors(typed, meant)) return KeySlipKind::NearKey;
    if (otherKeys) return KeySlipKind::OtherKey;
    return std::nullopt;
}

// `missing` left out before typed key `at`.
KeySlipKind Dropped(std::wstring_view typed, std::size_t at, wchar_t missing) {
    const wchar_t before = at > 0 ? typed[at - 1] : L'\0';
    const wchar_t next = At(typed, at);
    if (IsVowel(missing)) {
        const bool longVowel = (missing == L'u' && (before == L'o' || before == L'u')) || (missing == L'i' && before == L'e');
        return longVowel ? KeySlipKind::DroppedLong : KeySlipKind::DroppedVowel;
    }
    if (missing == L'n') {
        if (next == L'n' || (before == L'n' && (IsVowel(next) || next == L'y'))) return KeySlipKind::DroppedNn;
        if (next == 0 || (!IsVowel(next) && next != L'y')) return KeySlipKind::DroppedN;
        return KeySlipKind::DroppedConsonant;
    }
    // Either side of the key it doubles: the same keys as meant.
    return missing == next || missing == before ? KeySlipKind::DroppedDouble : KeySlipKind::DroppedConsonant;
}

// The typed key `at` extra.
KeySlipKind Extra(std::wstring_view typed, std::size_t at) {
    const wchar_t key = typed[at];
    const wchar_t before = at > 0 ? typed[at - 1] : L'\0';
    const wchar_t after = At(typed, at + 1);
    if (before == key || after == key) return KeySlipKind::Repeated;
    if ((before != 0 && AreQwertyNeighbors(before, key)) || (after != 0 && AreQwertyNeighbors(after, key))) {
        return KeySlipKind::ExtraNear;
    }
    return KeySlipKind::ExtraOther;
}

}  // namespace

bool KeySlipCosts::Set(std::string_view assignment) {
    const auto equals = assignment.find('=');
    if (equals == std::string_view::npos) return false;
    const std::string_view name = assignment.substr(0, equals);
    const std::string_view number = assignment.substr(equals + 1);
    double value = 0;
    const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (error != std::errc{} || end != number.data() + number.size()) return false;
    for (std::size_t k = 0; k < kKeySlipKinds; ++k) {
        if (kNames[k] != name) continue;
        nats[k] = value;
        return true;
    }
    return false;
}

void KeySlipsAt(std::wstring_view typed, std::size_t at, const KeySlipCosts& costs, bool otherKeys,
                std::vector<KeySlipEdit>& out) {
    const wchar_t key = At(typed, at);
    const bool letter = IsLetter(key);
    if (letter) {
        for (wchar_t other = L'a'; other <= L'z'; ++other) {
            if (const auto kind = Replaced(key, other, costs.vowelsReplaced, otherKeys)) {
                out.push_back({at, at + 1, std::wstring(1, other), *kind});
            }
        }
        out.push_back({at, at + 1, L"", Extra(typed, at)});
    }
    std::wstring dropped(kDroppedVowelsAndN);
    if (costs.consonantsDropped) dropped += kDroppedConsonants;
    if (letter && dropped.find(key) == std::wstring::npos) dropped += key;
    for (const wchar_t missing : dropped) out.push_back({at, at, std::wstring(1, missing), Dropped(typed, at, missing)});
    const wchar_t next = At(typed, at + 1);
    if (letter && IsLetter(next) && next != key) out.push_back({at, at + 2, std::wstring{next, key}, KeySlipKind::Swapped});
}

std::optional<KeySlipKind> ClassifyKeySlip(std::wstring_view typed, std::size_t begin, std::size_t end,
                                           std::wstring_view with) {
    if (begin > end || end > typed.size()) return std::nullopt;
    if (end == begin + 1 && with.size() == 1) return Replaced(typed[begin], with[0], true, true);
    if (end == begin && with.size() == 1) return Dropped(typed, begin, with[0]);
    if (end == begin + 1 && with.empty()) return Extra(typed, begin);
    if (end == begin + 2 && with.size() == 2 && with[0] == typed[begin + 1] && with[1] == typed[begin] &&
        with[0] != with[1]) {
        return KeySlipKind::Swapped;
    }
    return std::nullopt;
}

}  // namespace tekito::japanese
