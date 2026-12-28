#pragma once

#include "English/SpellingVariants.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

class IConversionEngine;

// English typed among Japanese (Mix), spelled as English Auto spells it
// when Space ends the word: rveiew is review there too.
class EnglishSpelling final {
public:
    explicit EnglishSpelling(const IConversionEngine& engine) noexcept : engine_(engine) {}

    struct Result {
        // What Space leaves: the correction, or the word as typed.
        std::wstring word;
        // Space put a slip right.
        bool corrected{false};
        // The engine's other choices, best first.
        std::vector<std::wstring> others;
        // Slang offered for the word and slang written out (sus:
        // suspicious), as English Auto offers them; `slang`: a slang word.
        struct Offer {
            std::wstring text;
            bool slang{false};
        };
        std::vector<Offer> slang;
        // The word is the one before it typed again (the the): English Auto
        // offers to take it out.
        bool repeated{false};
    };
    // `typed`: lower-case letters. `before`: the English typed just before
    // it in the sentence, as context.
    [[nodiscard]] Result Spell(std::wstring_view typed, std::wstring_view before) const;
    // A word looked at again with the word after it known, as English Auto
    // does (enough tim to: time): the word meant, or nothing when it fits.
    [[nodiscard]] std::optional<std::wstring> Recheck(std::wstring_view word, std::wstring_view before,
                                                      std::wstring_view after) const;
    // Returns the user's explicitly registered spelling/casing for `typed`
    // from the English User Dictionary when present (so user-defined casing
    // takes precedence over built-in written-forms in Mix as well as Auto).
    [[nodiscard]] std::optional<std::wstring> UserForm(std::wstring_view typed) const;
    // American or British, as English Auto spells (AutoSettings::spelling, MixSettings::englishSpelling).
    void SetVariety(EnglishVariety variety) noexcept { variety_ = variety; }

private:
    const IConversionEngine& engine_;
    EnglishVariety variety_{EnglishVariety::Either};
};

}  // namespace tekito
