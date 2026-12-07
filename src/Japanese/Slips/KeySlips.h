#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::japanese {

// One slip of the hands in romaji keys. The kinds are those that change how
// likely a slip is: the Japanese ones (ん, っ, a long vowel, a vowel for
// another) apart from the slips any typing has.
enum class KeySlipKind : std::uint8_t {
    NearKey,           // a neighboring key for the one meant (kure: kire)
    OtherVowel,        // a vowel for another, neighbors or not (miro: miru)
    OtherKey,          // any other key for the one meant
    DroppedVowel,      // a vowel left out (kta: kita)
    DroppedN,          // the n of ん left out before a consonant (katan: kantan)
    DroppedNn,         // the second n of nn left out before a vowel (kakunino: kakuninno)
    DroppedConsonant,  // a consonant left out (nomiai: nomitai)
    DroppedDouble,     // the doubled consonant of っ left out (mota: motta)
    DroppedLong,       // the u or i of a long vowel left out (kyo: kyou)
    Repeated,          // a key typed again right after itself (ookuru: okuru)
    ExtraNear,         // an extra key, a neighbor of the key beside it
    ExtraOther,        // any other extra key
    Swapped,           // two keys swapped (kaer: kare)
};
inline constexpr std::size_t kKeySlipKinds = 13;

// What each kind costs, in nats: -ln of how likely the slip is where it
// could happen, against the kana or words it makes (a neighboring key about
// one key in a thousand). The kinds' order was checked against JWTD v2
// (Wikipedia edits, kana only, read as romaji keys and aligned key by key:
// scripts/ja/key-slip-rates.py); the costs were tuned with tekito_ja_eval
// on dev sets, one slip and two a sentence. Published text only shows
// slips that still read as kana: it has few swaps, many more for keys as
// typed; the vowels and ん it finds likelier changed sentences typed right
// when made cheaper.
struct KeySlipCosts {
    std::array<double, kKeySlipKinds> nats{
        6.9,   // NearKey
        6.9,   // OtherVowel
        13.8,  // OtherKey
        5.5,   // DroppedVowel
        6.9,   // DroppedN
        6.9,   // DroppedNn: nn before a vowel reads two ways (確認お願い, 確認の願い)
        5.5,   // DroppedConsonant
        5.5,   // DroppedDouble
        5.5,   // DroppedLong
        6.9,   // Repeated
        6.9,   // ExtraNear
        6.9,   // ExtraOther
        4.1,   // Swapped
    };
    // Which slips are looked for at all: a consonant left out (as well as
    // a vowel or n), a vowel for another (as well as a neighboring key).
    bool consonantsDropped{true};
    bool vowelsReplaced{true};

    [[nodiscard]] double Cost(KeySlipKind kind) const noexcept { return nats[static_cast<std::size_t>(kind)]; }
    // "near-key=6.9" and the like (tekito_ja_eval --slip-cost); false when
    // the name or number is not one.
    bool Set(std::string_view assignment);
};

// One slip undone: typed keys [begin, end) were meant as `with`.
struct KeySlipEdit {
    std::size_t begin{0}, end{0};
    std::wstring with;
    KeySlipKind kind{KeySlipKind::NearKey};
};

// The slips that may have turned keys as meant into `typed`, each undone,
// at typed key `at`: the key there replaced, a key left out before it (at
// the end: left out last), the key there extra, it and the next swapped.
// Any other key for the one typed only with `otherKeys`: there are many of
// them and they are rare (a cheap model can afford them, a lattice cannot).
void KeySlipsAt(std::wstring_view typed, std::size_t at, const KeySlipCosts& costs, bool otherKeys,
                std::vector<KeySlipEdit>& out);

// The kind of a slip: `typed` with [begin, end) as `with` is what was meant.
// Nothing for edits that are not one slip.
[[nodiscard]] std::optional<KeySlipKind> ClassifyKeySlip(std::wstring_view typed, std::size_t begin, std::size_t end,
                                                         std::wstring_view with);

}  // namespace tekito::japanese
