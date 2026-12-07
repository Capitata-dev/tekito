#include "Japanese/Text/ReadingAlternations.h"

#include "Japanese/Text/KanaText.h"

#include <charconv>
#include <string_view>

namespace tekito::japanese {
namespace {

constexpr std::string_view kNames[kReadingAlternationKinds] = {"particle", "long-o", "long-e", "voiced", "after-n"};

}  // namespace

bool ReadingAlternationCosts::Set(std::string_view assignment) {
    const auto equals = assignment.find('=');
    if (equals == std::string_view::npos) return false;
    const auto name = assignment.substr(0, equals);
    const auto number = assignment.substr(equals + 1);
    for (std::size_t k = 0; k < kReadingAlternationKinds; ++k) {
        if (kNames[k] != name) continue;
        std::int64_t value = 0;
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (error != std::errc{} || end != number.data() + number.size()) return false;
        cost[k] = value;
        return true;
    }
    return false;
}

void ReadingAlternationsAt(std::wstring_view reading, std::size_t at, std::vector<ReadingAlternation>& out) {
    using Kind = ReadingAlternationKind;
    if (at >= reading.size()) return;
    const wchar_t c = reading[at];
    if (c == L'わ') out.push_back({L'は', Kind::Particle});
    if (c == L'え') out.push_back({L'へ', Kind::Particle});
    if (at == 0) return;
    const wchar_t before = reading[at - 1];
    const wchar_t vowel = KanaVowel(before);
    if (vowel == L'お' && c == L'う') out.push_back({L'お', Kind::LongO});
    if (vowel == L'お' && c == L'お') out.push_back({L'う', Kind::LongO});
    if (vowel == L'え' && c == L'い') out.push_back({L'え', Kind::LongE});
    if (vowel == L'え' && c == L'え') out.push_back({L'い', Kind::LongE});
    if (c == L'ず') out.push_back({L'づ', Kind::Voiced});
    if (c == L'じ') out.push_back({L'ぢ', Kind::Voiced});
    if (before == L'ん') {
        constexpr std::wstring_view kVowels = L"あいうえお";
        constexpr std::wstring_view kNa = L"なにぬねの";
        if (const auto k = kVowels.find(c); k != std::wstring_view::npos) out.push_back({kNa[k], Kind::AfterN});
    }
}

}  // namespace tekito::japanese
