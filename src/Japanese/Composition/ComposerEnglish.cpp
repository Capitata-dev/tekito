#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Text/Particles.h"

// English typed into Japanese: words run into the kana, English typed
// where romaji leaves letters, and how English is spaced and written.

namespace tekito::japanese {

void JapaneseComposer::AddTypedEnglish() {
    if (!loanwords_ || phrases_.empty() || HasAscii()) return;
    const bool leftover = std::any_of(units_.begin(), units_.end(), [](const Unit& unit) {
        return LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
    });
    const std::wstring keys = Keys(false);
    if (!leftover || keys.size() < 3 ||
        !std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; })) {
        return;
    }
    const auto spellings = loanwords_->ForEnglish(keys, 1);
    if (spellings.empty()) return;
    std::wstring written = loanwords_->WrittenAs(keys).value_or(keys);
    std::vector<PhraseCandidate> words;
    PhraseCandidate english{std::move(written), 0, PhraseCandidate::Kind::English, false};
    english.reading = Reading();
    words.push_back(std::move(english));
    PhraseCandidate katakana{spellings.front().katakana, 0, PhraseCandidate::Kind::Katakana, false};
    katakana.reading = Reading();
    words.push_back(std::move(katakana));
    // Keys romaji leaves letters of (the g of meeting) are the English
    // word's: it comes first.
    auto& candidates = phrases_.front().candidates;
    std::size_t at = 0;
    for (auto& word : words) {
        const bool seen = std::any_of(candidates.begin(), candidates.end(),
                                      [&](const PhraseCandidate& c) { return c.text == word.text; });
        if (!seen) candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(at++), std::move(word));
    }
}

std::optional<std::wstring> JapaneseComposer::RunTogetherEnglish(bool* foreign, std::wstring* modelText) const {
    const ChunkJudge* splitter = Splitter();
    if (!splitter || !converter_ || !table_) return std::nullopt;
    if (foreign) *foreign = false;
    if (modelText) modelText->clear();
    const std::wstring keys = Keys(false);
    const auto kanaOf = [&](std::wstring_view part) -> std::optional<std::wstring> {
        std::wstring kana;
        for (const auto& token : ReadRomaji(*table_, part)) {
            if (token.leftover) return std::nullopt;
            kana += token.kana;
        }
        return ApplyTypingStyle(kana);
    };
    // Each run of keys between punctuation on its own (a post's sentences
    // and clauses: kyounolunchha..., ...). The pieces' choices, and as the
    // sentence model reads them, for the sentence check.
    constexpr std::size_t kChoices = 6;
    const bool check = reranker_ && sentenceCheck_;
    std::vector<std::vector<std::wstring>> choices;
    std::vector<std::vector<std::wstring>> read;
    bool split = false;
    for (std::size_t start = 0; start < keys.size();) {
        std::size_t end = keys.find_first_of(L".,!?", start);
        if (end == std::wstring::npos) end = keys.size();
        const std::uint16_t context = start == 0 ? context_ : 0;
        if (end > start) {
            const std::wstring_view part = std::wstring_view(keys).substr(start, end - start);
            const auto pieces = splitter->Split(part);
            if (pieces) {
                split = true;
            }
            std::vector<ChunkJudge::Piece> whole;
            if (!pieces) {
                const auto kana = kanaOf(part);
                if (!kana) return std::nullopt;
                whole.push_back({false, std::wstring(part), *kana});
            }
            const auto& parts = pieces ? *pieces : whole;
            const bool allEnglish = std::all_of(parts.begin(), parts.end(), [](const ChunkJudge::Piece& p) { return p.english; });
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const auto& piece = parts[i];
                if (piece.english) {
                    if (foreign && ChunkJudge::ForeignLetters(piece.keys)) *foreign = true;
                    choices.push_back({start == 0 && i == 0 && allEnglish ? EnglishAsWritten(piece.text) : piece.text});
                    read.push_back({EnglishForModel(piece.text, HasCapital(piece.text))});
                    continue;
                }
                const std::wstring typedKana = ApplyTypingStyle(piece.text);
                // A standalone 1-kana particle right after an English piece or
                // settled English chunk (GitHub + ni + push, Slack + de) stays
                // hiragana rather than converting at BOS to "2" or "画".
                const bool afterEnglish = (i > 0 && parts[i - 1].english) || (start == 0 && i == 0 && AfterEnglishChunk());
                if (afterEnglish && typedKana.size() == 1 && IsParticle(typedKana.front(), ParticleRole::AfterEnglish)) {
                    choices.push_back({typedKana});
                    read.push_back({typedKana});
                    continue;
                }
                // A piece after another is inside the sentence, not at its start.
                const bool inside = i > 0 || start > 0;
                if (inside && converter_) converter_->SetAtSentenceStart(false);
                const std::uint16_t pieceContext =
                    i == 0 ? context : (parts[i - 1].english ? PostEnglishContext() : 0);
                const auto phrases = ConvertReading(typedKana, 0, pieceContext, WordsWithEnglish());
                if (inside) UpdateJoinedStart();
                if (std::any_of(phrases.begin(), phrases.end(), [](const Phrase& phrase) {
                        return phrase.candidates.empty();
                    })) {
                    return std::nullopt;
                }
                choices.push_back(TopConversions(phrases, check ? kChoices : 1));
                read.push_back(choices.back());
            }
        }
        if (end < keys.size()) {
            const auto mark = kanaOf(std::wstring_view(keys).substr(end, 1));
            if (!mark) return std::nullopt;
            choices.push_back({*mark});
            read.push_back({*mark});
        }
        start = end + 1;
    }
    if (!split) return std::nullopt;
    const auto picks = check ? ReadBest(read) : std::vector<std::size_t>(choices.size(), 0);
    std::wstring text;
    for (std::size_t i = 0; i < choices.size(); ++i) {
        text += choices[i][picks[i]];
        if (modelText) *modelText += read[i][picks[i]];
    }
    return text;
}

void JapaneseComposer::AddEnglishTypedIn(bool slipUndone) {
    AddTypedEnglish();
    // Japanese mode: English typed into it without spaces, first when the
    // keys make no kana.
    if (splitter_ && !HasAscii() && !phrases_.empty()) {
        bool foreign = false;
        std::wstring splitModel;
        if (auto split = RunTogetherEnglish(&foreign, &splitModel)) {
            const bool leftover = std::any_of(units_.begin(), units_.end(), [](const Unit& unit) {
                return !unit.ascii && LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
            });
            auto& candidates = phrases_.front().candidates;
            bool putFirst = leftover || candidates.empty();
            // When FixSlips already repaired a Japanese typo in the keys
            // (e.g. kyouhagkkou -> 今日は学校が, karapopda -> 空っぽだ), do
            // not let a spurious short English splice (Hag, tote, neat, pop,
            // beta) hijack slot #1 unless it actually reads more naturally
            // than the repaired Japanese sentence under the sentence model.
            if (slipUndone && putFirst && !candidates.empty() && reranker_ && !splitModel.empty()) {
                std::wstring jaText;
                for (const auto& phrase : phrases_) jaText += PhraseText(phrase);
                const std::wstring pair[2] = {ForSentenceModel(jaText), ForSentenceModel(splitModel)};
                const auto scores = reranker_->LogProbabilities(pair, RerankerContext());
                if (scores.size() == 2) {
                    const double margin = foreign ? 0.0 : 1.0;
                    if (scores[1] <= scores[0] + margin) putFirst = false;
                }
            }
            PhraseCandidate whole{std::move(*split), 0, PhraseCandidate::Kind::Dictionary, false};
            whole.reading = Reading();
            // First when romaji leaves letters of the keys and either no slip
            // repair beat it or English reads clearly better (meetingsimasyou).
            candidates.insert(candidates.begin() + (putFirst ? 0 : 1), std::move(whole));
        }
    }
    // Japanese mode: an English word typed with letters romaji keeps for
    // small kana or cannot read (lol, love: not お or ぉで, with the letters taken for slips).
    if (splitter_ && !HasAscii() && !phrases_.empty()) {
        std::wstring keys = Keys(false);
        const bool letters = keys.size() >= 3 &&
                             std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
        const bool leftover = std::any_of(units_.begin(), units_.end(), [](const Unit& unit) {
            return !unit.ascii && LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
        });
        if (letters && (leftover || ChunkJudge::ForeignLetters(keys, false))) {
            const auto judged = splitter_->Judge(keys, 0, true, nullptr, {}, spacelessEnglish_);
            auto& candidates = phrases_.front().candidates;
            if (judged.english && judged.word && !judged.written.empty()) {
                std::erase_if(candidates, [&](const PhraseCandidate& c) { return c.text == judged.written; });
                PhraseCandidate english{judged.written, 0, PhraseCandidate::Kind::English, false};
                english.reading = Reading();
                candidates.insert(candidates.begin(), std::move(english));
                // With its spaces, offered right after it as typed.
                if (!judged.spaced.empty()) {
                    PhraseCandidate spaced{judged.spaced, 0, PhraseCandidate::Kind::English, false};
                    spaced.reading = Reading();
                    candidates.insert(candidates.begin() + 1, std::move(spaced));
                }
            }
        }
    }
}

std::wstring JapaneseComposer::EnglishAsWritten(std::wstring written) const {
    // Only plain lowercase English words (letters and contractions) receive
    // sentence-start capitalization; tokens with digits, symbols, or built-in
    // capitals stay as written.
    const bool plainLower = !written.empty() &&
                            std::all_of(written.begin(), written.end(), [](wchar_t c) {
                                return (c >= L'a' && c <= L'z') || c == L'\'' || c == L'\u2019';
                            });
    if (sentenceStart_ && plainLower && written.front() >= L'a' && written.front() <= L'z') {
        written.front() = static_cast<wchar_t>(written.front() - L'a' + L'A');
    }
    return written;
}

bool JapaneseComposer::ChoseEnglish() const noexcept {
    if (!IsConverted() || preview_) return false;
    if (const auto* whole = WholeChoice()) return whole->kind == PhraseCandidate::Kind::English;
    return std::all_of(phrases_.begin(), phrases_.end(), [](const PhraseState& phrase) {
        return !phrase.form && phrase.selected < phrase.candidates.size() &&
               phrase.candidates[phrase.selected].kind == PhraseCandidate::Kind::English;
    });
}

std::optional<std::wstring> JapaneseComposer::AddressShown() const {
    if (!UsesAddressBypass() || !Typing() || IsConverted() || caret_ != units_.size() || HasAscii()) return std::nullopt;
    std::wstring keys = Keys(true);
    if (!IsAddressTyping(keys)) return std::nullopt;
    return KeysAsTyped(keys);
}

void JapaneseComposer::UpdateJoinedStart() const noexcept {
    if (!converter_) return;
    bool unlikely = sentenceStart_;
    if (!unlikely && !precedingText_.empty()) {
        const wchar_t last = precedingText_.back();
        unlikely = last >= 0x3041 && last <= 0x309F;  // hiragana
    }
    converter_->SetAtSentenceStart(unlikely);
}

bool JapaneseComposer::NeedsSpaceBeforeEnglish(std::wstring_view before) noexcept {
    return !before.empty() && IsJapaneseLetter(before.back());
}

std::wstring JapaneseComposer::SpacedEnglish(std::wstring_view before, std::wstring_view text) {
    // Keep the trailing ASCII word run from `before` (e.g. "Windows11",
    // "iPhone15") plus its preceding char so cross-commit boundaries recognize
    // alphanumeric words ending in digits, not just a single trailing char.
    std::wstring all;
    if (!before.empty()) {
        constexpr std::size_t kMaxBeforeContext = 64;
        std::size_t take = before.size();
        while (take > 0 && before.size() - take < kMaxBeforeContext && IsAsciiWordChar(before[take - 1])) --take;
        if (take == before.size()) {
            all.push_back(before.back());
        } else {
            all.append(before.substr(take));
        }
    }
    const std::size_t offset = all.size();
    all += text;
    // Whether the run of letters and digits around `i` has a letter.
    const auto wordHasLetter = [&](std::size_t i) {
        std::size_t begin = i, end = i;
        while (begin > 0 && IsAsciiWordChar(all[begin - 1])) --begin;
        while (end < all.size() && IsAsciiWordChar(all[end])) ++end;
        for (std::size_t k = begin; k < end; ++k) {
            if ((all[k] >= L'a' && all[k] <= L'z') || (all[k] >= L'A' && all[k] <= L'Z')) return true;
        }
        return false;
    };
    std::wstring out;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (i > 0 && i >= offset) {
            const wchar_t left = all[i - 1];
            const wchar_t right = all[i];
            const bool japaneseThenEnglish = IsJapaneseLetter(left) && IsAsciiWordChar(right) && wordHasLetter(i);
            const bool englishThenJapanese = IsAsciiWordChar(left) && IsJapaneseLetter(right) && wordHasLetter(i - 1);
            if (japaneseThenEnglish || englishThenJapanese) out.push_back(L' ');
        }
        if (i >= offset) out.push_back(all[i]);
    }
    return out;
}

}  // namespace tekito::japanese
