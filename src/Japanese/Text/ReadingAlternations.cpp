#include "Japanese/Text/ReadingAlternations.h"

#include "Japanese/Text/KanaText.h"

#include <charconv>
#include <string_view>

namespace tekito::japanese {
namespace {

constexpr std::string_view kNames[kReadingAlternationKinds] = {"particle", "long-o", "long-e",
                                                              "voiced",   "after-n", "loanword"};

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

void ReadingSpanAlternationsAt(std::wstring_view reading, std::size_t at, std::vector<ReadingSpanAlternation>& out) {
    using Kind = ReadingAlternationKind;
    if (at >= reading.size()) return;
    const std::wstring_view tail = reading.substr(at);

    // 1. Large-vowel -> small-kana loanword glides (うえ->うぇ, うい->うぃ, etc.).
    static constexpr std::pair<std::wstring_view, std::wstring_view> kTwoToTwo[] = {
        {L"うえ", L"うぇ"}, {L"うい", L"うぃ"}, {L"うお", L"うぉ"},
        {L"ふあ", L"ふぁ"}, {L"ふい", L"ふぃ"}, {L"ふえ", L"ふぇ"}, {L"ふお", L"ふぉ"},
        {L"てい", L"てぃ"}, {L"でい", L"でぃ"},
        // Common loanword palatal-glide metathesis (しゅみ<->しみゅ, みにゅ<->みゅに).
        {L"しゅみ", L"しみゅ"}, {L"しみゅ", L"しゅみ"},
        {L"みにゅ", L"みゅに"}, {L"みゅに", L"みにゅ"},
    };
    for (const auto& [src, dst] : kTwoToTwo) {
        if (tail.starts_with(src)) out.push_back({src.size(), dst, Kind::Loanword});
    }

    // 2. Variable-length loanword phonology (ち<->てぃ, うぃ<->い, ば行<->ゔ行).
    static constexpr std::pair<std::wstring_view, std::wstring_view> kVarPairs[] = {
        {L"ち", L"てぃ"},   {L"てぃ", L"ち"},
        {L"うぃ", L"い"},
        {L"ば", L"ゔぁ"},   {L"ゔぁ", L"ば"},   {L"う゛ぁ", L"ゔぁ"}, {L"う゛ぁ", L"ば"},
        {L"び", L"ゔぃ"},   {L"ゔぃ", L"び"},   {L"う゛ぃ", L"ゔぃ"}, {L"う゛ぃ", L"び"},
        {L"ぶ", L"ゔ"},     {L"ゔ", L"ぶ"},     {L"う゛", L"ゔ"},     {L"う゛", L"ぶ"},
        {L"べ", L"ゔぇ"},   {L"ゔぇ", L"べ"},   {L"う゛ぇ", L"ゔぇ"}, {L"う゛ぇ", L"べ"},
        {L"ぼ", L"ゔぉ"},   {L"ゔぉ", L"ぼ"},   {L"う゛ぉ", L"ゔぉ"}, {L"う゛ぉ", L"ぼ"},
    };
    for (const auto& [src, dst] : kVarPairs) {
        if (tail.starts_with(src)) out.push_back({src.size(), dst, Kind::Loanword});
    }

    // 3. い -> うぃ after consonants that commonly drop the glide (サンドイッチ -> サンドウィッチ).
    if (tail.starts_with(L"い") && at > 0) {
        if (std::wstring_view(L"どとすくろ").find(reading[at - 1]) != std::wstring_view::npos) {
            out.push_back({1, L"うぃ", Kind::Loanword});
        }
    }
}

}  // namespace tekito::japanese
