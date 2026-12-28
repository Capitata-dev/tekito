#include "English/EnglishSpelling.h"

#include "English/ConversionEngine.h"
#include "English/SpaceBoundaryPolicy.h"

#include <cwctype>

namespace tekito {

namespace {

bool SameIgnoringCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

}  // namespace

EnglishSpelling::Result EnglishSpelling::Spell(std::wstring_view typed, std::wstring_view before) const {
    Result result;
    result.word = std::wstring(typed);
    ConversionRequest request;
    request.rawText = std::wstring(typed);
    // Mix puts the capital at a sentence start itself.
    request.context.sentenceStart = false;
    request.context.precedingText = std::wstring(before);
    request.capitalization.origin = CapitalizationOrigin::UserTyped;
    request.options.spelling = variety_;
    // Mix finds English typed without spaces itself (ChunkJudge).
    request.options.spacelessEnglish = false;
    auto candidates = engine_.Convert(request).candidates;
    for (const auto& candidate : candidates) {
        if ((candidate.sourceFlags & CandidateSourceDoubledWord) != 0) result.repeated = true;
        if (candidate.text.empty() || SameIgnoringCase(candidate.text, typed)) continue;
        if (result.others.size() < 8) result.others.push_back(candidate.text);
        const bool slang = candidate.label == SemanticLabel::Slang;
        if (!candidate.isOriginal && (slang || (candidate.policyFlags & CandidatePolicyExpand) != 0)) {
            result.slang.push_back({candidate.text, slang});
        }
    }
    // Space decides as it does in English Auto.
    if (typed.empty() || candidates.empty()) return result;
    const auto selected = SpaceBoundaryPolicy().SelectCorrection(typed, candidates);
    if (!selected) return result;
    std::wstring word = candidates[*selected].text;
    while (!word.empty() && word.back() == L' ') word.pop_back();
    if (word.empty() || SameIgnoringCase(word, typed)) return result;
    std::erase(result.others, word);
    result.word = std::move(word);
    result.corrected = true;
    return result;
}

std::optional<std::wstring> EnglishSpelling::Recheck(std::wstring_view word, std::wstring_view before,
                                                     std::wstring_view after) const {
    return engine_.Recheck(word, before, after);
}

std::optional<std::wstring> EnglishSpelling::UserForm(std::wstring_view typed) const {
    if (typed.empty()) return std::nullopt;
    ConversionRequest request;
    request.rawText = std::wstring(typed);
    request.context.sentenceStart = false;
    request.capitalization.origin = CapitalizationOrigin::UserTyped;
    request.options.spelling = variety_;
    request.options.correctionEnabled = false;
    request.options.commonMisspellingsEnabled = false;
    request.options.spacelessEnglish = false;
    request.options.completionEnabled = false;
    request.options.contextSuggestionsEnabled = false;
    const auto candidates = engine_.Convert(request).candidates;
    for (const auto& candidate : candidates) {
        if ((candidate.sourceFlags & CandidateSourceUserDictionary) == 0) continue;
        if (candidate.text.empty() || !SameIgnoringCase(candidate.text, typed)) continue;
        const bool isOverride = !candidate.isOriginal &&
                                (candidate.policyFlags & (CandidatePolicyCorrect | CandidatePolicyNormalize)) != 0;
        const bool isProtected = candidate.isProtected || (candidate.policyFlags & CandidatePolicyProtect) != 0;
        if (isOverride || isProtected) return candidate.text;
    }
    return std::nullopt;
}

}  // namespace tekito
