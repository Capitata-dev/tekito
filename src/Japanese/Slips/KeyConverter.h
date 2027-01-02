#pragma once

#include "Japanese/Conversion/JapaneseConverter.h"
#include "Japanese/Slips/KeySlips.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::japanese {

class ConnectionMatrix;
class JapaneseDictionary;
class RomajiTable;

// What the keys typed become when a slip in them was corrected.
struct KeyConversion {
    struct Alternative {
        std::wstring reading;
        std::vector<std::size_t> keyAt;
        double slipCostNats{0.0};
        std::int64_t latticeCost{0};
    };
    // The kana the phrases index, as corrected.
    std::wstring reading;
    std::vector<Phrase> phrases;
    // For each position in `reading` (and its end), the key position it
    // was read from, or npos inside a word.
    std::vector<std::size_t> keyAt;
    // Total slip cost in nats of the slips undone on the winning path.
    double slipCostNats{0.0};
    std::int64_t latticeCost{0};
    // Up to 3 additional distinct corrected readings close to `reading` in the
    // Pass-2 slip lattice (empty when none are within margin).
    std::vector<Alternative> alternatives;
};

// Converts the keys as typed, not the kana they made while typing: Japanese
// words (the keys read as romaji from any position) and Japanese words one
// slip away from the keys (KeySlipsAt: a neighboring key, a key dropped or
// added, two keys swapped) go into one lattice over the key positions, and
// the likeliest reading of the whole wins ("arigayou" -> ありがとう).
class KeyConverter final {
public:
    struct Costs {
        // What a slip of each kind costs (KeySlips.h), and the connection
        // matrix's units per nat of it: a word read through a slip costs
        // that much more than the word (a neighboring key 6000). Tuned with
        // tekito_ja_eval; 0 turns the correction off.
        KeySlipCosts slips{};
        std::int64_t perNat{870};
        // The slip's cost at the first key and at the last, in percent, in
        // between in proportion: a slip late in what is typed is likelier,
        // after more keys went by (tekito_ja_eval: 70% at the end corrects
        // more slips and no sentence typed right).
        std::int64_t earlyPercent{100};
        std::int64_t latePercent{70};
        // The first key typed twice (kkouenni: っ公園に), in nats, when at
        // least `doubledFirstKeys` keys are typed: a phrase hardly starts
        // with っ, but a short one may be meant so (kka: っか, put into text
        // being edited).
        double doubledFirstNats{1.4};
        std::size_t doubledFirstKeys{6};
        // The keys as typed and the likeliest reading with a slip undone
        // are both converted with the language model and the text before
        // them, and the slip is undone when that costs, with the slips,
        // `keepTypedBy` less than the keys as typed (誰おん: 誰の).
        // Off: the key lattice alone decides.
        bool contextDecides{true};
        std::int64_t keepTypedBy{0};
    };

    KeyConverter(const JapaneseDictionary& dictionary, const ConnectionMatrix& matrix,
                 const JapaneseConverter& converter, const RomajiTable& table, Costs costs) noexcept
        : dictionary_(dictionary), matrix_(matrix), converter_(converter), table_(table), costs_(costs) {}
    // With the default costs (not "= {}", which GCC and Clang reject for a
    // nested struct with member initializers).
    KeyConverter(const JapaneseDictionary& dictionary, const ConnectionMatrix& matrix,
                 const JapaneseConverter& converter, const RomajiTable& table) noexcept
        : KeyConverter(dictionary, matrix, converter, table, Costs{}) {}

    // The conversion when the likeliest reading has a corrected slip in it;
    // nothing when it is the keys as typed (the usual conversion handles
    // that) or when keys stay unreadable.
    // `context` and `contextWords`: as for JapaneseConverter::Convert.
    // `phrases` false: the reading only, its phrases left empty.
    [[nodiscard]] std::optional<KeyConversion> Convert(std::wstring_view keys, std::uint16_t context = 0,
                                                       std::span<const std::wstring> contextWords = {},
                                                       const JapaneseUserDictionary* user = nullptr,
                                                       bool phrases = true) const;

    [[nodiscard]] const KeySlipCosts& SlipCosts() const noexcept { return costs_.slips; }
    // What a slip of `kind` costs in the connection matrix's units.
    [[nodiscard]] std::int64_t SlipCost(KeySlipKind kind) const noexcept {
        return static_cast<std::int64_t>(static_cast<double>(costs_.perNat) * costs_.slips.Cost(kind));
    }

private:
    const JapaneseDictionary& dictionary_;
    const ConnectionMatrix& matrix_;
    const JapaneseConverter& converter_;
    const RomajiTable& table_;
    Costs costs_;
};

}  // namespace tekito::japanese
