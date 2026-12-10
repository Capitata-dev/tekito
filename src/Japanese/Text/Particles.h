#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace tekito::japanese {

// The particles (助詞) the input method tells phrases and languages apart by,
// in one table: each as written in kana, as typed, and where it counts.
enum class ParticleRole : std::uint8_t {
    // A case or binding particle a phrase ends with (の, は, が, を, に, で,
    // と, も, へ, や): no word runs over one, and Mix splits letters before it
    // after an English word.
    EndsPhrase = 1,
    // One japanese-collocations counted words across (を, に, が, で, へ,
    // と, の: 映画を見る).
    Collocation = 2,
    // One that follows an English word typed in Mix (GitHubに, Stack
    // Overflowで), sentence ends (ね, よ) among them.
    AfterEnglish = 4,
    // One letters typed in Mix are cut before (pcwoka: pc, then をか); not
    // へ and や, which too many English words end in.
    SplitsLetters = 8,
    // One a sentence may start with, as a conjunction or a call (で、 が、
    // と思ったら, ね、); no sentence starts with the others (の, を, に, は).
    OpensSentence = 16,
};

struct Particle {
    std::wstring_view kana;
    std::wstring_view typed;  // in romaji, one row for each way (は: ha, wa)
    std::uint8_t roles;
    [[nodiscard]] constexpr bool Has(ParticleRole role) const noexcept {
        return (roles & static_cast<std::uint8_t>(role)) != 0;
    }
};

// Every row, in a fixed order (the one slips are matched in).
[[nodiscard]] std::span<const Particle> Particles() noexcept;
// Whether the kana `c` is a particle of this role.
[[nodiscard]] bool IsParticle(wchar_t c, ParticleRole role) noexcept;
// Whether `typed` is the romaji of a particle of this role.
[[nodiscard]] bool IsTypedParticle(std::wstring_view typed, ParticleRole role) noexcept;
// Whether `text` starts with the romaji of a particle of this role.
[[nodiscard]] bool StartsWithTypedParticle(std::wstring_view text, ParticleRole role) noexcept;

}  // namespace tekito::japanese
