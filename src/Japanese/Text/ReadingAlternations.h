#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace tekito::japanese {

// Kana typed as a word is said, or as people often spell it, where the
// dictionary reads another: とうり for とおり (通り), せんせえ for せんせい,
// わ for the particle は. Not slips: the keys are the ones meant. Each is one
// kana for another, so a word read this way covers the same kana typed.
enum class ReadingAlternationKind : std::uint8_t {
    // わ and え typed for the particles は and へ (not お for を: お starts
    // too many words, おめでとう).
    Particle,
    // おう and おお for each other (とうり: とおり, がっこお: がっこう).
    LongO,
    // えい and ええ for each other (せんせえ: せんせい, ねいさん: ねえさん).
    LongE,
    // ず for づ, じ for ぢ (きずく: きづく, てじか: てぢか); not the other way:
    // du and di are typed for づ and ぢ.
    Voiced,
    // A vowel after ん for the な row (こんいちわ: こんにちわ, typed konnichiwa).
    AfterN,
    // Loanword / phonological multi-kana variants (うえ: うぇ, ち: てぃ,
    // うぃ: い, ば: ゔぁ, adjacent palatal glide metathesis).
    Loanword,
};
inline constexpr std::size_t kReadingAlternationKinds = 6;

// What each costs in the converter's units, over the word read the way the
// dictionary reads it.
struct ReadingAlternationCosts {
    std::array<std::int64_t, kReadingAlternationKinds> cost{2500, 2500, 2500, 2000, 3000, 1800};
    [[nodiscard]] std::int64_t Cost(ReadingAlternationKind kind) const noexcept {
        return cost[static_cast<std::size_t>(kind)];
    }
    // "long-o=2500"; false if the name or number is not known.
    bool Set(std::string_view assignment);
};

struct ReadingAlternation {
    wchar_t with{0};
    ReadingAlternationKind kind{ReadingAlternationKind::LongO};
};

struct ReadingSpanAlternation {
    std::size_t consume{1};
    std::wstring_view with;
    ReadingAlternationKind kind{ReadingAlternationKind::Loanword};
};

// The kana the dictionary may read in place of `reading[at]`, added to `out`.
// Particle ones stand for a word of that one kana alone; the others need the
// kana before in the same word.
void ReadingAlternationsAt(std::wstring_view reading, std::size_t at, std::vector<ReadingAlternation>& out);

// Variable-length phonological alternations starting at `reading[at]` (1..3
// kana replaced by 1..3 kana), added to `out`.
void ReadingSpanAlternationsAt(std::wstring_view reading, std::size_t at, std::vector<ReadingSpanAlternation>& out);

}  // namespace tekito::japanese
