#include "Modes/Mix/MixComposer.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Text/Particles.h"

#include <unordered_map>

// Mix: what shows while a chunk is typed: its letters, English run into
// Japanese as Space will split it, and the live conversion.

namespace tekito::mix {

using namespace tekito::japanese;

std::optional<std::wstring> MixComposer::TypedLetters() const {
    // Only with the caret at the end, where the letters and kana agree.
    if (!chunkJudge_ || !Typing() || IsConverted() || caret_ != units_.size() || HasAscii()) return std::nullopt;
    const bool englishSoFar = !settled_.empty() && std::none_of(settled_.begin(), settled_.end(), [](const SettledChunk& c) {
                                  return !c.marksOnly && !c.isEnglish;
                              });
    // Letters no kana took, in either width.
    const bool leftover = std::any_of(units_.begin(), units_.end(), [](const Unit& unit) {
        return !unit.ascii && LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
    });
    // Letters romaji keeps for small kana in what reads as English (lol,
    // not ぉl).
    const auto foreignWord = [&] {
        std::wstring keys = Keys(true);
        for (auto& c : keys) c = static_cast<wchar_t>(std::towlower(c));
        if (keys.empty() || !ChunkJudge::ForeignLetters(keys, false) ||
            !std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; })) {
            return false;
        }
        return chunkJudge_->MayStartEnglishWord(keys) || JudgeChunk(keys).english;
    };
    const std::wstring keys = Keys(true);
    // A capital typed in it makes it English as typed (Kikai, GitHub): its
    // letters from the start, not kana that Space turns into them.
    const bool asTyped = typedCaseKept_ && typedCase_.size() == keys.size();
    const bool capital = asTyped && std::any_of(typedCase_.begin(), typedCase_.end(),
                                                [](wchar_t c) { return c >= L'A' && c <= L'Z'; });
    // After English alone, letters while they may be English too (see you
    // on); keys no English word starts with that read clearly as Japanese
    // (SNS, then nitoukoushita) show as Japanese, and Enter commits them so.
    // The keys still pending are left out (nit is に and t); once shown so,
    // the chunk stays Japanese while it is typed on. A particle right after
    // one English chunk too (NHKの, SNS に), not in an English sentence (see
    // you on mo...).
    const auto clearlyJapanese = [&] {
        if (japaneseAfterEnglish_) return true;
        std::wstring lower = keys;
        for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
        if (pending_.size() < lower.size()) lower.resize(lower.size() - pending_.size());
        if (lower.size() < 2 ||
            !std::all_of(lower.begin(), lower.end(), [](wchar_t c) { return (c >= L'a' && c <= L'z') || c == L'-'; })) {
            return false;
        }
        if (lower.size() <= 2) {
            const auto english = std::count_if(settled_.begin(), settled_.end(), [](const SettledChunk& c) { return c.isEnglish; });
            return english == 1 && IsTypedParticle(lower, ParticleRole::EndsPhrase) &&
                   !JudgeChunk(lower).english;
        }
        if (chunkJudge_->MayStartEnglishWord(lower)) return false;
        const auto judged = JudgeChunk(lower);
        japaneseAfterEnglish_ = !judged.english && !judged.Either();
        return japaneseAfterEnglish_;
    };
    if (!capital && !(englishSoFar && !clearlyJapanese()) && !leftover && !foreignWord()) return std::nullopt;
    if (asTyped) return typedCase_;
    return keys;
}

std::optional<std::wstring> MixComposer::LettersShown() const {
    const auto letters = TypedLetters();
    if (!letters) return std::nullopt;
    if (const auto split = MixSplitShown(false)) return split;
    return letters;
}

std::optional<std::wstring> MixComposer::MixSplitShown(bool convert) const {
    if (!chunkJudge_) return std::nullopt;
    // Typed with a capital, or an English word still being typed (meetin):
    // the letters.
    std::wstring keys = Keys(true);
    if (TypedWithCapitals(keys)) return std::nullopt;
    for (auto& c : keys) c = static_cast<wchar_t>(std::towlower(c));
    if (keys.empty() || chunkJudge_->MayStartEnglishWord(keys)) return std::nullopt;
    // The letters of a syllable still being typed stay as typed: the keys
    // still pending, and letters no kana took at the end (full-width in the
    // reading, ｋ).
    const std::wstring reading = Reading();
    std::size_t pending = pending_.size();
    const std::size_t pendingKeys = pending;
    std::size_t at = reading.size();
    for (; at > 0 && pending < keys.size(); --at) {
        const wchar_t c = reading[at - 1];
        const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= 0xFF21 && c <= 0xFF3A) ||
                            (c >= 0xFF41 && c <= 0xFF5A);
        if (!letter) break;
        ++pending;
    }
    // Letters no kana took are in what is still being typed (github's b).
    const bool leftoverAtEnd = pending > pendingKeys;
    // A small tsu at the end waits for its kana too (app: あっp).
    if (at > 0 && reading[at - 1] == L'\u3063' && pending == pendingKeys && pending < keys.size()) ++pending;
    std::wstring core = keys.substr(0, keys.size() - pending);
    std::wstring marks;
    while (!core.empty() && kTypedMarks.find(core.back()) != std::wstring_view::npos) {
        marks.insert(marks.begin(), core.back());
        core.pop_back();
    }
    if (core.empty()) return std::nullopt;
    std::size_t& tailTaken = liveSplitTailTaken_;
    if (core != liveSplitKeys_ || convert != liveSplitConverted_ || pending != liveSplitPending_) {
        liveSplitPending_ = pending;
        liveSplitKeys_ = core;
        liveSplitConverted_ = convert;
        liveSplitText_.reset();
        // An n at the end of what is shown is ん when a key came after it
        // (kakunin then s: かくにん), as the reading has it.
        const bool nTaken = pending > 0 || !marks.empty();
        std::unordered_map<std::wstring, std::optional<std::wstring>> kanaMemo;
        std::unordered_map<std::wstring, std::optional<std::vector<ChunkJudge::Piece>>> splitMemo;
        const auto kanaOf = [&](std::wstring_view part, bool atEnd = false) -> std::optional<std::wstring> {
            std::wstring memoKey;
            memoKey.reserve(part.size() + 1);
            memoKey.push_back(atEnd ? L'1' : L'0');
            memoKey.append(part);
            if (const auto it = kanaMemo.find(memoKey); it != kanaMemo.end()) return it->second;
            std::wstring kana;
            const auto tokens = ReadRomaji(*table_, part);
            for (std::size_t t = 0; t < tokens.size(); ++t) {
                const auto& token = tokens[t];
                if (token.leftover) {
                    if (atEnd && nTaken && t + 1 == tokens.size() && token.kana == L"n") {
                        kana += L'\u3093';
                        continue;
                    }
                    kanaMemo.emplace(std::move(memoKey), std::nullopt);
                    return std::nullopt;
                }
                kana += token.kana;
            }
            auto styled = ApplyTypingStyle(kana);
            kanaMemo.emplace(std::move(memoKey), styled);
            return styled;
        };
        const auto splitOf = [&](std::wstring_view part) -> const std::optional<std::vector<ChunkJudge::Piece>>& {
            std::wstring memoKey(part);
            if (const auto it = splitMemo.find(memoKey); it != splitMemo.end()) return it->second;
            return splitMemo.emplace(std::move(memoKey), chunkJudge_->Split(part)).first->second;
        };
        std::wstring text;
        bool english = false, japanese = false, ok = true;
        tailTaken = 0;
        // English run into Japanese, as Space splits it (meetinghananiji:
        // meetingは何時), each run between punctuation on its own: first how
        // each run splits, then, when English and Japanese are both in them,
        // the Japanese converted (Japanese alone shows otherwise).
        struct Run {
            std::size_t start, end;
            std::vector<ChunkJudge::Piece> parts;
        };
        std::vector<Run> runs;
        for (std::size_t start = 0; start < core.size();) {
            std::size_t end = core.find_first_of(kTypedMarks, start);
            if (end == std::wstring::npos) end = core.size();
            runs.push_back({start, end, {}});
            if (end > start) {
                const std::wstring_view run = std::wstring_view(core).substr(start, end - start);
                constexpr std::size_t kTyping = 16;
                constexpr std::size_t kShortest = 4;
                const bool last = end == core.size();
                // An English word being typed at the end (...github,
                // ...slac): it as typed, after what splits or reads as kana;
                // the longest such word.
                const auto englishAtEnd = [&]() -> std::vector<ChunkJudge::Piece> {
                    std::vector<ChunkJudge::Piece> found;
                    const std::size_t from = std::max(kShortest, run.size() > kTyping ? run.size() - kTyping : 0);
                    for (std::size_t cut = from; found.empty() && cut + 2 <= run.size(); ++cut) {
                        const std::wstring rest(run.substr(cut));
                        // A common English word's start (sla: slack).
                        const std::wstring tail = last && marks.empty() ? keys.substr(keys.size() - pending) : std::wstring{};
                        if (!chunkJudge_->MayStartEnglishWord(rest + tail)) continue;
                        const std::wstring_view head = run.substr(0, cut);
                        if (const auto& pieces = splitOf(head)) {
                            found = *pieces;
                        } else if (const auto kana = kanaOf(head)) {
                            found.push_back({false, std::wstring(head), *kana});
                        } else {
                            continue;
                        }
                        found.push_back({true, rest, rest});
                    }
                    // Else the fewest letters at the end no kana takes
                    // (slac: not wo too), after what splits or reads as kana.
                    for (std::size_t cut = run.size() - 2; found.empty() && cut >= from && cut < run.size(); --cut) {
                        const std::wstring rest(run.substr(cut));
                        if (kanaOf(rest)) continue;
                        const std::wstring_view head = run.substr(0, cut);
                        if (const auto& headPieces = splitOf(head)) {
                            found = *headPieces;
                        } else if (const auto kana = kanaOf(head)) {
                            found.push_back({false, std::wstring(head), *kana});
                        } else {
                            continue;
                        }
                        found.push_back({true, rest, rest});
                    }
                    return found;
                };
                std::vector<ChunkJudge::Piece> parts;
                // An English word that ends in keys still pending (github's
                // b, then n): split with them, as Space will once they are
                // taken.
                if (last && marks.empty() && leftoverAtEnd) {
                    const std::wstring tail = keys.substr(keys.size() - pending);
                    for (std::size_t k = tail.size(); k > 0 && parts.empty(); --k) {
                        const auto& pieces = splitOf(std::wstring(run) + tail.substr(0, k));
                        if (!pieces || pieces->empty() || !pieces->back().english) continue;
                        parts = *pieces;
                        tailTaken = k;
                    }
                }
                if (!parts.empty()) {
                } else if (const auto& pieces = splitOf(run)) {
                    parts = *pieces;
                } else if (last && leftoverAtEnd && !(parts = englishAtEnd()).empty()) {
                } else if (const auto kana = kanaOf(run, last)) {
                    parts.push_back({false, std::wstring(run), *kana});
                } else {
                    // Still being typed (urlwokakunins): split as far as it
                    // splits, the rest as kana; else an English word at the
                    // end; else this run as letters, the runs before it as
                    // they split.
                    for (std::size_t cut = run.size() - 1; cut >= kShortest && cut + kTyping >= run.size(); --cut) {
                        const auto rest = kanaOf(run.substr(cut), last);
                        if (!rest) continue;
                        if (const auto& cutPieces = splitOf(run.substr(0, cut))) {
                            parts = *cutPieces;
                            parts.push_back({false, std::wstring(run.substr(cut)), *rest});
                            break;
                        }
                    }
                    if (parts.empty()) parts = englishAtEnd();
                    // Else letters no kana takes at the start with a
                    // particle after them (pcwoka: pc, then をか), the fewest
                    // of them; not an English word still being typed (docke).
                    const std::wstring typedTail = last && marks.empty() ? keys.substr(keys.size() - pending) : std::wstring{};
                    const bool englishGoingOn = chunkJudge_->MayStartEnglishWord(std::wstring(run) + typedTail);
                    for (std::size_t cut = 2; !englishGoingOn && parts.empty() && cut < run.size() && cut <= kTyping; ++cut) {
                        if (kanaOf(run.substr(0, cut))) continue;
                        const std::wstring_view after = run.substr(cut);
                        if (!StartsWithTypedParticle(after, ParticleRole::SplitsLetters)) {
                            continue;
                        }
                        const auto rest = kanaOf(after, last);
                        if (!rest) continue;
                        parts.push_back({true, std::wstring(run.substr(0, cut)), std::wstring(run.substr(0, cut))});
                        parts.push_back({false, std::wstring(run.substr(cut)), *rest});
                    }
                    if (parts.empty()) parts.push_back({true, std::wstring(run), std::wstring(run)});
                }
                runs.back().parts = std::move(parts);
            }
            start = end + 1;
        }
        const auto hasPiece = [&](bool inEnglish) {
            return std::any_of(runs.begin(), runs.end(), [&](const Run& r) {
                return std::any_of(r.parts.begin(), r.parts.end(), [&](const ChunkJudge::Piece& p) { return p.english == inEnglish; });
            });
        };
        if (!hasPiece(true) || !hasPiece(false)) runs.clear();
        for (const auto& [start, end, parts] : runs) {
            if (!ok) break;
            if (end > start) {
                // English with Japanese stays in small letters at the start
                // of a sentence too (LowerSentenceStarts).
                const bool allEnglish = std::all_of(parts.begin(), parts.end(), [](const ChunkJudge::Piece& p) { return p.english; });
                for (std::size_t i = 0; i < parts.size() && ok; ++i) {
                    const auto& piece = parts[i];
                    if (piece.english) {
                        english = true;
                        text += !convert ? piece.keys : start == 0 && i == 0 && allEnglish ? EnglishAsWritten(piece.text) : piece.text;
                        continue;
                    }
                    japanese = true;
                    const std::wstring typedKana = ApplyTypingStyle(piece.text);
                    if (!convert) {
                        text += typedKana;
                        continue;
                    }
                    const bool afterEnglish =
                        (i > 0 && parts[i - 1].english) || (start == 0 && i == 0 && spaceAfterEnglish_);
                    if (afterEnglish && typedKana.size() == 1 &&
                        IsParticle(typedKana.front(), ParticleRole::AfterEnglish)) {
                        text += typedKana;
                        continue;
                    }
                    // A piece after another is inside the sentence, not at its start.
                    const bool inside = i > 0 || start > 0;
                    if (inside && converter_) converter_->SetAtSentenceStart(false);
                    const std::uint16_t pieceContext =
                        inside ? (i > 0 && parts[i - 1].english ? PostEnglishContext() : 0) : context_;
                    const auto piecePhrases = ConvertReading(typedKana, 0, pieceContext, WordsWithEnglish());
                    if (inside) UpdateJoinedStart();
                    for (const auto& phrase : piecePhrases) {
                        if (phrase.candidates.empty()) {
                            ok = false;
                            break;
                        }
                        text += phrase.candidates.front().text;
                    }
                }
            }
            if (end < core.size()) {
                const auto mark = kanaOf(std::wstring_view(core).substr(end, 1));
                text += mark ? *mark : std::wstring(1, core[end]);
            }
        }
        if (ok && english && japanese) liveSplitText_ = std::move(text);
    }
    if (!liveSplitText_) return std::nullopt;
    return *liveSplitText_ + MarksAfterEnglish(marks) + keys.substr(keys.size() - pending + tailTaken);
}

std::optional<std::wstring> MixComposer::MixLiveText() const {
    if (!mixLive_ || !chunkJudge_ || !converter_ || !Typing() || IsConverted() || !AtTypingEnd() ||
        mixKanaShown_ || HasAscii() || KanaTyped() || AddressShown()) {
        return std::nullopt;
    }
    // English run into Japanese shows as Space will split it.
    if (const auto split = MixLiveSplit()) return split;
    if (TypedLetters()) return std::nullopt;
    // The letters of a syllable still being typed (kyouhas) stay as typed.
    const std::wstring reading = Reading();
    std::size_t end = reading.size();
    const auto letter = [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'\xFF21' && c <= L'\xFF3A') ||
               (c >= L'\xFF41' && c <= L'\xFF5A');
    };
    while (end > 0 && letter(reading[end - 1])) --end;
    if (end == 0 || LeftoverLetters(std::wstring_view(reading).substr(0, end)) > 0) return std::nullopt;
    // Clearly Japanese: the chunk judge takes the keys for Japanese and not
    // as English too (me, to may be either: they stay as typed).
    // The keys still being typed count (push is not ぷ).
    std::wstring keys = Keys(true);
    for (auto& c : keys) c = static_cast<wchar_t>(std::towlower(c));
    while (!keys.empty() && kTypedMarks.find(keys.back()) != std::wstring_view::npos) keys.pop_back();
    if (keys.empty()) return std::nullopt;
    // Long keys are judged without the syllable still being typed (...k):
    // with it they read as no kana, and undoing a slip in all of them at
    // each key costs much; the keys before it are judged once.
    constexpr std::size_t kLongKeys = 20;
    std::wstring_view judgedKeys = keys;
    if (keys.size() >= kLongKeys && pending_.size() < keys.size()) judgedKeys.remove_suffix(pending_.size());
    const auto judged = JudgeChunk(judgedKeys);
    if (judged.english || judged.Either() || TypedWithCapitals(keys)) return std::nullopt;
    // Keys an English word may still be typed from (meetin) stay as typed,
    // so the display does not turn Japanese, then English.
    if (chunkJudge_->MayStartEnglishWord(keys)) return std::nullopt;
    const std::wstring kana = reading.substr(0, end);
    if (kana != mixLiveReading_ || mixLiveContext_ != context_) {
        // Typed on from what showed: the phrases before the last few stay as
        // they showed and the rest is converted after them, as Japanese
        // mode's live conversion does, so a key costs the same however long
        // the sentence; typed otherwise, all of it.
        std::vector<Phrase> phrases;
        std::size_t from = 0;
        std::uint16_t context = context_;
        std::vector<std::wstring> words = WordsWithEnglish();
        if (mixLiveContext_ == context_ && kana.size() > mixLiveReading_.size() && kana.starts_with(mixLiveReading_) &&
            mixLivePhrases_.size() > liveOpenPhrases_) {
            phrases.assign(mixLivePhrases_.begin(), mixLivePhrases_.end() - static_cast<std::ptrdiff_t>(liveOpenPhrases_));
            from = phrases.back().begin + phrases.back().length;
            std::wstring settled;
            for (const auto& phrase : phrases) settled += phrase.candidates.front().text;
            context = ContextAfter(settled, phrases.back().candidates.front().rightId);
            AddContentWords(settled, words);
        }
        for (auto& phrase : ConvertReading(kana, from, context, words)) {
            if (phrase.candidates.empty()) return std::nullopt;
            phrases.push_back(std::move(phrase));
        }
        std::wstring text;
        for (const auto& phrase : phrases) text += phrase.candidates.front().text;
        mixLiveReading_ = kana;
        mixLiveContext_ = context_;
        mixLiveText_ = std::move(text);
        mixLivePhrases_ = std::move(phrases);
    }
    // The keys still pending follow, as typed (3時 then k), as in Japanese
    // mode's live conversion.
    return mixLiveText_ + reading.substr(end) + PendingText();
}

bool MixComposer::RefineLive() {
    // The live conversion: all of it converted again, as one, once phrases
    // stayed while typing on (MixLiveText).
    if (chunkJudge_ && mixLive_ && !IsConverted()) {
        if (!liveRefine_ || !pending_.empty()) return false;
        const std::wstring before = Preedit();
        if (mixLivePhrases_.size() <= liveOpenPhrases_) return false;
        mixLiveReading_.clear();
        mixLivePhrases_.clear();
        return Preedit() != before;
    }
    return JapaneseComposer::RefineLive();
}

}  // namespace tekito::mix
