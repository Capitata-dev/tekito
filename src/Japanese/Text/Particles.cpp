#include "Japanese/Text/Particles.h"

#include <algorithm>
#include <iterator>

namespace tekito::japanese {
namespace {

constexpr std::uint8_t kPhrase = static_cast<std::uint8_t>(ParticleRole::EndsPhrase);
constexpr std::uint8_t kPairs = static_cast<std::uint8_t>(ParticleRole::Collocation);
constexpr std::uint8_t kEnglish = static_cast<std::uint8_t>(ParticleRole::AfterEnglish);
constexpr std::uint8_t kSplits = static_cast<std::uint8_t>(ParticleRole::SplitsLetters);
constexpr std::uint8_t kOpens = static_cast<std::uint8_t>(ParticleRole::OpensSentence);

constexpr Particle kParticles[] = {
    {L"で", L"de", kPhrase | kPairs | kEnglish | kSplits | kOpens},
    {L"が", L"ga", kPhrase | kPairs | kEnglish | kSplits | kOpens},
    {L"に", L"ni", kPhrase | kPairs | kEnglish | kSplits},
    {L"を", L"wo", kPhrase | kPairs | kEnglish | kSplits},
    {L"は", L"ha", kPhrase | kEnglish | kSplits},
    {L"は", L"wa", kPhrase | kEnglish | kSplits},
    {L"の", L"no", kPhrase | kPairs | kEnglish | kSplits},
    {L"も", L"mo", kPhrase | kEnglish | kSplits},
    {L"か", L"ka", kEnglish},
    {L"や", L"ya", kPhrase | kEnglish},
    {L"ね", L"ne", kEnglish | kOpens},
    {L"よ", L"yo", kEnglish},
    {L"な", L"na", kEnglish},
    {L"だ", L"da", kEnglish},
    {L"へ", L"e", kPhrase | kPairs | kEnglish},
    {L"へ", L"he", kPhrase | kPairs | kEnglish},
    {L"て", L"te", kEnglish},
    {L"と", L"to", kPhrase | kPairs | kSplits | kOpens},
};

}  // namespace

std::span<const Particle> Particles() noexcept { return kParticles; }

bool IsParticle(wchar_t c, ParticleRole role) noexcept {
    return std::any_of(std::begin(kParticles), std::end(kParticles), [&](const Particle& particle) {
        return particle.Has(role) && particle.kana.size() == 1 && particle.kana.front() == c;
    });
}

bool IsTypedParticle(std::wstring_view typed, ParticleRole role) noexcept {
    return std::any_of(std::begin(kParticles), std::end(kParticles),
                       [&](const Particle& particle) { return particle.Has(role) && particle.typed == typed; });
}

bool StartsWithTypedParticle(std::wstring_view text, ParticleRole role) noexcept {
    return std::any_of(std::begin(kParticles), std::end(kParticles),
                       [&](const Particle& particle) { return particle.Has(role) && text.starts_with(particle.typed); });
}

}  // namespace tekito::japanese
