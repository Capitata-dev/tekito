#include "Modes/Mix/MixComposer.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Text/Particles.h"

// Mix: each chunk judged English or Japanese, its candidates, and the
// chunk settled into the sentence held for Enter.

namespace tekito::mix {

using namespace tekito::japanese;

bool MixComposer::TakeChunk(const std::wstring& reading, bool convert) {
    judged_.reset();
    // Committed as it showed in letters (CommitChunk).
    if (const auto shown = std::exchange(committedAsShown_, std::nullopt); shown && convert) {
        const bool japanese = std::exchange(committedAsShownJapanese_, false);
        phrases_.push_back({0, reading.size(),
                            {{*shown, 0, japanese ? PhraseCandidate::Kind::Dictionary : PhraseCandidate::Kind::English, false}}});
        return true;
    }
    // The chunk may be English, with punctuation typed after
    // it (you., hello,), or be only punctuation after English.
    auto& chunk = judged_;
    if (convert && chunkJudge_ && !HasAscii()) {
        std::wstring keys = Keys(false);
        std::size_t word = keys.size();
        while (word > 0 && kTypedMarks.find(keys[word - 1]) != std::wstring_view::npos) --word;
        const auto marks = MarksAfterEnglish(std::wstring_view(keys).substr(word));
        if (word == 0 && spaceAfterEnglish_) {
            phrases_.push_back({0, reading.size(), {{marks, 0, PhraseCandidate::Kind::English, false}}});
            return true;
        }
        if (word > 0) {
            chunk = JudgeChunk(std::wstring_view(keys).substr(0, word));
            if (!navigatingChunks_) {
                JudgeWholeSentence(chunk, std::wstring_view(keys).substr(0, word));
            } else if (navigatingEnglish_) {
                chunk->english = *navigatingEnglish_;
            }
            // A capital typed in it: English, as typed (I, Have), or as the
            // name is written when only its first letter was (Github: GitHub).
            // Skip when the chunk is a run-together mixed clause with sentence
            // punctuation (e.g. "noshiyoushowo,shiyounoPCdeshiyoushita.") that
            // splits cleanly into Japanese + English.
            bool userFormApplied = false;
            const auto wordKeys = std::wstring_view(keys).substr(0, word);
            const bool mixedClauseWithPunct =
                chunk->english && !chunk->word && wordKeys.find_first_of(L".,!?") != std::wstring_view::npos;
            if (const auto typed = !mixedClauseWithPunct ? TypedWithCapitals(wordKeys) : std::nullopt) {
                const bool firstOnly = std::none_of(typed->begin() + 1, typed->end(),
                                                    [](wchar_t c) { return c >= L'A' && c <= L'Z'; });
                const bool named = chunk->english && std::any_of(chunk->written.begin() + 1, chunk->written.end(),
                                                                 [](wchar_t c) { return c >= L'A' && c <= L'Z'; });
                if (!(firstOnly && named)) chunk->written = *typed;
                chunk->english = true;
                chunk->word = true;
                chunk->meant.clear();
            } else if (englishSpelling_) {
                // User dictionary casing overrides built-in written-forms (e.g. api -> Api or protected api).
                if (const auto userForm = englishSpelling_->UserForm(wordKeys)) {
                    chunk->written = *userForm;
                    chunk->english = true;
                    chunk->word = true;
                    chunk->meant.clear();
                    userFormApplied = true;
                }
            }
            // A slip of a particle (dr): the particle, then the keys as typed.
            if (!chunk->english && !chunk->meant.empty() && table_ && converter_) {
                std::wstring kana;
                for (const auto& token : ReadRomaji(*table_, chunk->meant)) kana += token.kana;
                std::vector<PhraseCandidate> candidates;
                for (const auto& phrase : ConvertReading(ApplyTypingStyle(kana) + marks, 0, context_, WordsWithEnglish())) {
                    if (!phrase.candidates.empty()) {
                        candidates.push_back({phrase.candidates.front().text, 0, PhraseCandidate::Kind::Dictionary, false});
                    }
                }
                if (candidates.size() == 1) {
                    candidates.push_back({keys, 0, PhraseCandidate::Kind::English, false});
                    phrases_.push_back({0, reading.size(), std::move(candidates)});
                    return true;
                }
            }
            // Keys that are no word may be Japanese run into one (korehagithub),
            // with punctuation after it too (bugwofixshita.).
            if (chunk->english && !chunk->word) {
                if (const auto split = RunTogetherEnglish()) {
                    std::vector<PhraseCandidate> candidates{{*split, 0, PhraseCandidate::Kind::Dictionary, false}};
                    candidates.push_back({keys, 0, PhraseCandidate::Kind::English, false});
                    candidates.push_back({reading, 0, PhraseCandidate::Kind::Hiragana, false});
                    phrases_.push_back({0, reading.size(), std::move(candidates)});
                    return true;
                }
            }
            if (chunk->english) {
                // Marks as the sentence now reads (judged again just above).
                const auto after = MarksAfterEnglish(std::wstring_view(keys).substr(word));
                const std::wstring base = userFormApplied ? chunk->written : EnglishAsWritten(chunk->written);
                auto candidates = EnglishCandidates(base + after, reading);
                // With its spaces, offered right after it as typed.
                if (!chunk->spaced.empty()) {
                    PhraseCandidate spaced{chunk->spaced + after, 0, PhraseCandidate::Kind::English, false};
                    candidates.insert(candidates.begin() + (candidates.empty() ? 0 : 1), std::move(spaced));
                }
                phrases_.push_back({0, reading.size(), std::move(candidates)});
                return true;
            }
        }
    }
    return false;
}

bool MixComposer::UndoesKanaSlips() const {
    // A chunk taken as Japanese that reads as no English (not undecided, no
    // word) is Japanese with a slip as in Japanese mode (ktouno: 今日の), as
    // are keys nothing reads (Unknown: apuriwotsjkuru); English-looking keys
    // are left to the English.
    return !chunkJudge_ || (judged_ && !judged_->english && judged_->verdict != ChunkJudge::Verdict::Undecided &&
                            !judged_->word && mixSlips_);
}

double MixComposer::SlipGate(std::size_t edits) const noexcept {
    if (!chunkJudge_) return JapaneseComposer::SlipGate(edits);
    // Broken romaji with leftover letters (shysuei, kaiktestu) or multi-edit
    // gibberish that is not a single dictionary word (sakuise) can safely use
    // the standard 2-edit gate; intact single words keep the stricter 8.0.
    if (edits >= 2) {
        const std::wstring reading = Reading();
        if (LeftoverLetters(ToFullWidthAscii(reading)) > 0 || (converter_ && !converter_->IsWord(reading))) {
            return 3.0;
        }
    }
    return 8.0;
}

void MixComposer::AddEnglishTypedIn(bool slipUndone) {
    if (!chunkJudge_) {
        JapaneseComposer::AddEnglishTypedIn(slipUndone);
        return;
    }
    const auto& chunk = judged_;
    if (chunk && !chunk->english && !phrases_.empty()) {
        bool foreign = false;
        if (auto split = RunTogetherEnglish(&foreign)) {
            // Letters romaji cannot read (the l of mailwo), or hardly uses
            // (the g of bugwo, ぶぐぉ), are the English word's own: the slip
            // undone to read them as kana comes second.
            const bool leftover = foreign || std::any_of(units_.begin(), units_.end(), [](const Unit& unit) {
                return !unit.ascii && LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
            });
            PhraseCandidate whole{std::move(*split), 0, PhraseCandidate::Kind::Dictionary, false};
            whole.reading = Reading();
            auto& candidates = phrases_.front().candidates;
            candidates.insert(candidates.begin() + (slipUndone && !leftover && !candidates.empty() ? 1 : 0),
                              std::move(whole));
        }
    }
}

bool MixComposer::AfterKanaChunk(const std::wstring& reading, const std::optional<std::wstring>& shownLetters) {
    const auto& chunk = judged_;
    // A standalone 1-kana particle typed right after an English chunk
    // (upload + ni, install + ni, photo + ga, test + wo): keep the hiragana
    // particle first and skip CheckSentence() so the Japanese reranker does not
    // misread it against the dangling pre-English recentText_ as "2", "画", or "ヲ".
    if (chunk && !chunk->english && spaceAfterEnglish_ && reading.size() == 1 &&
        IsParticle(reading.front(), ParticleRole::AfterEnglish) && phrases_.size() == 1 &&
        !phrases_.front().candidates.empty()) {
        auto& candidates = phrases_.front().candidates;
        const auto hira = std::find_if(candidates.begin(), candidates.end(),
                                       [&](const PhraseCandidate& c) { return c.text == reading; });
        if (hira != candidates.end() && hira != candidates.begin()) {
            std::rotate(candidates.begin(), hira, hira + 1);
        }
        phrases_.front().selected = 0;
        AddTypedForms();
        TidyFirstPage(phrases_.front());
        return true;
    }
    // Japanese, but it reads as English too: the English for the whole
    // chunk is the next choice.
    if (chunk && chunk->Either() && !phrases_.front().candidates.empty()) {
        auto& candidates = phrases_.front().candidates;
        PhraseCandidate english{EnglishAsWritten(chunk->written), candidates.front().cost,
                                PhraseCandidate::Kind::English, false};
        english.reading = conversionReading_;
        english.otherLanguage = true;
        candidates.insert(candidates.begin() + 1, std::move(english));
    }
    // Letters shown as typed that convert only to kana or kanji
    // with letters left in them (3abc: 3亜bc) stay letters first, as Enter
    // commits them.
    if (shownLetters && chunk && !chunk->english && !phrases_.empty()) {
        std::wstring text;
        for (const auto& phrase : phrases_) text += PhraseText(phrase);
        const bool latin = std::any_of(text.begin(), text.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        });
        const bool japanese = std::any_of(text.begin(), text.end(), [](wchar_t c) { return c >= 0x3041; });
        // English run into Japanese as one reading (meetingで) is meant so.
        const bool wholeRead = std::any_of(phrases_.begin(), phrases_.end(), [](const PhraseState& phrase) {
            return !phrase.form && phrase.selected < phrase.candidates.size() &&
                   !phrase.candidates[phrase.selected].reading.empty();
        });
        if (latin && japanese && !wholeRead) {
            conversionReading_ = reading;
            phrases_.clear();
            phrases_.push_back({0, reading.size(), EnglishCandidates(*shownLetters, reading)});
            return true;
        }
    }
    return false;
}

std::vector<PhraseCandidate> MixComposer::EnglishCandidates(const std::wstring& written,
                                                                 const std::wstring& reading) const {
    std::vector<PhraseCandidate> candidates;
    const auto add = [&](std::wstring text, PhraseCandidate::Kind kind) {
        if (text.empty()) return;
        const bool seen = std::any_of(candidates.begin(), candidates.end(),
                                      [&](const PhraseCandidate& c) { return c.text == text; });
        if (!seen) candidates.push_back({std::move(text), 0, kind, false});
    };
    add(written, PhraseCandidate::Kind::English);
    // What English Auto offers for the word.
    std::optional<EnglishSpelling::Result> spelled;
    if (englishSpelling_) {
        std::wstring lower = Keys(false);
        for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
        spelled = englishSpelling_->Spell(lower, englishText_);
    }
    // The word typed twice in an English sentence (the the), with nothing
    // after it: taking it out, offered right after it. Not where Japanese
    // is in the sentence.
    if (doubledWordOffer_ && spelled && spelled->repeated && !japaneseInSentence_ && !written.empty() &&
        std::all_of(written.begin(), written.end(), [](wchar_t c) { return std::iswalpha(c) != 0 || c == L'\''; })) {
        PhraseCandidate removal{L"", 0, PhraseCandidate::Kind::English, false};
        removal.repeat = true;
        candidates.push_back(std::move(removal));
    }
    // A chunk that also reads cleanly as Japanese (e.g. me -> め, hi -> ひ,
    // take -> たけ): put Japanese conversions right after the English word
    // forms, ahead of English emoji and katakana loanwords (so "me" offers
    // me, 目, め, 芽 instead of me, 🙋, メー, ミー).
    const std::wstring typedLower = [&] {
        std::wstring s = Keys(false);
        for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
        return s;
    }();
    // LeftoverLetters checks full-width Latin; widen ASCII first so half-width
    // leftovers (heart -> へあrt, meeting -> めえちんg) are never mistaken for
    // valid Japanese readings.
    const bool readableJapanese =
        converter_ && !reading.empty() && LeftoverLetters(ToFullWidthAscii(reading)) == 0;
    const auto isEmojiText = [](std::wstring_view text) {
        return !text.empty() &&
               std::none_of(text.begin(), text.end(), [](wchar_t c) { return std::iswalnum(c) != 0; }) &&
               std::any_of(text.begin(), text.end(), [](wchar_t c) { return c >= 0x2190; });
    };
    const auto hasSkinToneModifier = [](std::wstring_view text) {
        for (std::size_t i = 0; i + 1 < text.size(); ++i) {
            if (text[i] == 0xD83C && text[i + 1] >= 0xDFFB && text[i + 1] <= 0xDFFF) return true;
        }
        return false;
    };
    const auto addEmoji = [&] {
        if (!spelled || !emojiOnFirstPage_) return;
        // Skip promoting English emoji for short 1-2 letter dual-language keys (me -> 🙋).
        if (readableJapanese && typedLower.size() < 3) return;
        for (const auto& other : spelled->others) {
            if (!isEmojiText(other) || hasSkinToneModifier(other)) continue;
            add(other, PhraseCandidate::Kind::Special);
            return;
        }
    };
    // Pure English (not readable as romaji): keep emoji right after the word
    // as English Auto offers it (heart -> ❤️).
    if (!readableJapanese) addEmoji();
    add(Keys(false), PhraseCandidate::Kind::English);
    // How a little-known name is written, after the keys as typed (meetin,
    // then MEETin).
    if (chunkJudge_) {
        if (auto name = chunkJudge_->OfferedName(Keys(false))) add(std::move(*name), PhraseCandidate::Kind::English);
    }
    // The word written with a hyphen it was typed without (usbc: USB-C).
    if (chunkJudge_) {
        if (const auto hyphened = chunkJudge_->Hyphenated(Keys(false))) add(*hyphened, PhraseCandidate::Kind::English);
    }
    // Surface English Auto's top spelling alternatives (e.g. fiel -> file,
    // calender -> calendar). When Auto corrected the word, place alternatives
    // right after the typed form; otherwise offer them after katakana loanwords
    // so clean English words (heart -> ❤️, ハート; meeting -> ミーティング)
    // are not crowded by unrelated neighbors like her/year or seeing.
    const auto addSpellingAlts = [&] {
        if (!spelled || readableJapanese) return;
        std::size_t altCount = 0;
        for (const auto& other : spelled->others) {
            if (altCount >= 2) break;
            if (other.empty() || isEmojiText(other)) continue;
            const bool isWord = std::all_of(other.begin(), other.end(), [](wchar_t c) {
                return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'\'' || c == L'-';
            });
            if (!isWord) continue;
            const std::size_t diff = other.size() > typedLower.size() ? other.size() - typedLower.size()
                                                                      : typedLower.size() - other.size();
            if (diff > 2) continue;
            const std::size_t before = candidates.size();
            add(other, PhraseCandidate::Kind::English);
            if (candidates.size() > before) ++altCount;
        }
    };
    if (spelled && spelled->corrected) addSpellingAlts();
    // When the keys also read cleanly as Japanese, offer the Japanese words
    // next before slang, katakana loanwords, and English symbols/emoji.
    if (readableJapanese) {
        auto phrases = ConvertReading(reading, 0, context_, WordsWithEnglish());
        std::wstring japanese;
        for (const auto& phrase : phrases) {
            if (phrase.candidates.empty()) {
                japanese.clear();
                break;
            }
            japanese += phrase.candidates.front().text;
        }
        add(std::move(japanese), PhraseCandidate::Kind::Dictionary);
        // A reading of one phrase: its dictionary words in natural order (目, め, 芽).
        if (phrases.size() == 1) {
            for (auto& candidate : phrases.front().candidates) add(std::move(candidate.text), candidate.kind);
        }
        for (auto& kana : KanaCandidates(reading)) add(std::move(kana.text), kana.kind);
    }
    // Slang offered for it and slang written out, as English Auto offers
    // them (sus: suspicious); never first.
    if (spelled) {
        for (const auto& offer : spelled->slang) {
            const std::size_t before = candidates.size();
            add(offer.text, PhraseCandidate::Kind::English);
            if (candidates.size() > before) candidates.back().slang = offer.slang;
        }
    }
    // How it is written in katakana (ギットハブ), after Japanese words when the
    // keys read as Japanese. Skip noisy 1-2 letter English katakana entries
    // (me -> メー, ミー) when the keys already read as Japanese.
    if (loanwords_ && (!readableJapanese || typedLower.size() >= 3)) {
        std::wstring lower = written;
        for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
        for (const auto& word : {lower, Keys(false)}) {
            for (const auto& spelling : loanwords_->ForEnglish(word, 2)) {
                add(spelling.katakana, PhraseCandidate::Kind::Katakana);
            }
        }
    }
    // Symbols by its name, after its katakana (heart: the outlined and
    // filled hearts).
    if (special_ && specialOptions_.symbols) {
        for (auto& symbol : special_->SymbolsNamed(typedLower)) add(std::move(symbol), PhraseCandidate::Kind::Special);
    }
    if (spelled && !spelled->corrected) addSpellingAlts();
    if (readableJapanese) addEmoji();
    // The word spelled otherwise than typed, its letters not only their case
    // or a hyphen (recieve: receive; not iphone: iPhone, usbc: USB-C): a
    // "maybe", and the keys as typed beside it.
    const auto letters = [](std::wstring_view text) {
        std::wstring out;
        for (const wchar_t c : text) {
            if (std::iswalnum(c)) out.push_back(static_cast<wchar_t>(std::towlower(c)));
        }
        return out;
    };
    const std::wstring typed = Keys(false);
    if (!candidates.empty() && candidates.front().kind == PhraseCandidate::Kind::English &&
        letters(candidates.front().text) != letters(typed)) {
        const auto asTyped = std::find_if(candidates.begin() + 1, candidates.end(),
                                          [&](const PhraseCandidate& c) { return c.text == typed; });
        if (asTyped != candidates.end()) {
            candidates.front().englishCorrection = true;
            asTyped->asTyped = true;
        }
    }
    return candidates;
}

std::wstring MixComposer::MarksAfterEnglish(std::wstring_view keys) const {
    std::wstring marks(keys);
    if (!japaneseInSentence_) return marks;
    for (auto& c : marks) {
        c = c == L'.' ? L'。' : c == L',' ? L'、' : c == L'!' ? L'！' : c == L':' ? L'：' : c == L';' ? L'；' : L'？';
    }
    return ApplyTypingStyle(std::move(marks));
}

void MixComposer::SettleChunk() {
    if (!Typing()) return;
    if (SentenceChosen()) {
        TakeSentence();
        return;
    }
    SettledChunk chunk = ChunkAsSettled();
    const bool asTyped = !IsConverted();
    auto text = CommitChunk();
    while (!text.empty() && text.back() == L' ') text.pop_back();
    chunk.isEnglish = lastChunkEnglish_;
    lastChunkEnglish_ = false;
    // Japanese settled as typed (Enter) stays as typed, as do English tokens
    // containing non-letter ASCII symbols or digits.
    if (asTyped && !chunk.isEnglish) chunk.locked = chunk.picked = true;
    if (chunk.isEnglish && std::any_of(chunk.keys.begin(), chunk.keys.end(), [](wchar_t c) {
            return !((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'\'' || c == L'\u2019');
        })) {
        chunk.locked = chunk.picked = true;
    }
    // A slip put right in its kana: Enter, which reads the chunk's reading
    // again, would take it back.
    if (!chunk.isEnglish && !asTyped && slipUndone_) chunk.locked = true;
    // English run into the Japanese (meetingde: meetingで) was split off
    // as it is: the sentence check and the run converted again on Enter,
    // which read only kana, leave it.
    if (!chunk.isEnglish && std::any_of(text.begin(), text.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        })) {
        chunk.locked = true;
    }
    // As it was taken (a candidate picked stays).
    (chunk.isEnglish ? chunk.english : chunk.japanese) = text;
    // What was taken comes first.
    const auto taken = std::find(chunk.japaneseChoices.begin(), chunk.japaneseChoices.end(), chunk.japanese);
    if (taken != chunk.japaneseChoices.end()) chunk.japaneseChoices.erase(taken);
    chunk.japaneseChoices.insert(chunk.japaneseChoices.begin(), chunk.japanese);
    chunk.ownEnglish = chunk.english;
    lastCommit_.reset();
    settled_.push_back(std::move(chunk));
    LowerSentenceStarts();
}

MixComposer::SettledChunk MixComposer::ChunkAsSettled() {
    SettledChunk chunk;
    chunk.typed = typedCaseKept_ && !typedCase_.empty() ? typedCase_ : Keys(false);
    const std::wstring keys = Keys(false);
    std::size_t word = keys.size();
    while (word > 0 && kTypedMarks.find(keys[word - 1]) != std::wstring_view::npos) --word;
    chunk.keys = keys.substr(0, word);
    chunk.marksOnly = word == 0;
    chunk.picked = PredictionChosen() || std::any_of(phrases_.begin(), phrases_.end(), [](const PhraseState& p) {
                       return p.selected != 0 || p.chosenByCheck;
                   });
    chunk.locked = chunk.picked || TypedWithCapitals(chunk.keys).has_value();
    chunk.sentenceStart = sentenceStart_;
    // Both ways, for when the sentence judges the chunk again.
    const std::wstring marks = MarksAfterEnglish(std::wstring_view(keys).substr(word));
    if (word > 0) {
        const auto judged = JudgeChunk(chunk.keys);
        const auto userForm = (!TypedWithCapitals(chunk.keys) && englishSpelling_)
                                  ? englishSpelling_->UserForm(chunk.keys)
                                  : std::nullopt;
        // Taken as Japanese, as English writes it all the same, for when the
        // sentence takes it as English after all (jira: Jira, safati: Safari).
        const std::wstring written = TypedWithCapitals(chunk.keys).value_or(
            userForm.value_or(
                judged.english || !chunkJudge_
                    ? judged.written
                    : chunkJudge_->SpelledEnglish(chunk.keys, englishRun_, japaneseInSentence_,
                                                  englishCorrection_ ? englishSpelling_ : nullptr, englishText_)));
        chunk.named = HasCapital(written) || userForm.has_value();
        const std::wstring asWritten = userForm ? written : EnglishAsWritten(written);
        chunk.capitalized = asWritten != written;
        chunk.english = asWritten + marks;
        chunk.verdict = judged.verdict;
        if (userForm) chunk.locked = true;
    } else {
        chunk.english = marks;
    }
    if (converter_ && word > 0) {
        // The reading as converted: with a slip undone (hirzite: ひらいて),
        // so that Enter reads the chunk again as it was put right.
        const std::wstring typedReading = ApplyTypingStyle(Reading());
        const bool slipUndone = IsConverted() && !conversionReading_.empty() && conversionReading_ != typedReading &&
                                conversionReading_.size() + 2 >= typedReading.size();
        chunk.reading = slipUndone ? conversionReading_ : typedReading;
        chunk.context = context_;
        auto phrases = ConvertReading(chunk.reading, 0, context_, WordsWithEnglish());
        // Only kanji in the range set, as the chunk showed (れんらく, not 連らく).
        for (auto& phrase : phrases) {
            PhraseState state{phrase.begin, phrase.length, std::move(phrase.candidates)};
            KeepKanjiInRange(state, chunk.reading);
            phrase.candidates = std::move(state.candidates);
        }
        for (const auto& phrase : phrases) {
            if (!phrase.candidates.empty()) chunk.japanese += phrase.candidates.front().text;
        }
        // Its next conversions, for the sentence check on Enter.
        constexpr std::size_t kChoices = 6;
        if (reranker_ && sentenceCheck_) {
            chunk.japaneseChoices = TopConversions(phrases, kChoices);
            // And whole texts that break the reading elsewhere (何|時ですか
            // for 何|児ですか), read apart as Japanese mode's check reads
            // them; not those with a number, which the number style writes.
            if (converter_ && wholeSentences_ > 0) {
                SyncConverter();
                for (const auto& guess : converter_->BestSentences(chunk.reading, wholeSentences_, context_, userDictionary_)) {
                    const bool number = std::any_of(guess.text.begin(), guess.text.end(), [](wchar_t c) {
                        return IsDigit(c) || std::wstring_view(L"〇一二三四五六七八九十百千万億兆").find(c) != std::wstring_view::npos;
                    });
                    if (number || !InKanjiRange(guess.text)) continue;
                    if (std::find(chunk.japaneseChoices.begin(), chunk.japaneseChoices.end(), guess.text) == chunk.japaneseChoices.end()) {
                        chunk.japaneseWholes.push_back(guess.text);
                    }
                }
            }
        }
    }
    if (chunk.japanese.empty()) chunk.japanese = ApplyTypingStyle(Reading());
    if (settled_.empty()) {
        spaceBeforeSentence_ = spaceAfterEnglish_;
        // What was written before the sentence: its chunks are added to the
        // recent text as they settle.
        mixContext_ = recentText_;
    }
    return chunk;
}

bool MixComposer::SingleVowelKana(std::wstring_view keys) const noexcept {
    return singleVowelKana_ && englishRun_ == 0 && keys.size() == 1 && std::wstring_view(L"aiueo").find(keys[0]) != std::wstring_view::npos;
}

ChunkJudge::Judgement MixComposer::JudgeChunk(std::wstring_view keys) const {
    const EnglishSpelling* spelling = englishCorrection_ ? englishSpelling_ : nullptr;
    const auto same = [&](const JudgedKeys& j) {
        return j.judge == chunkJudge_ && j.keys == keys && j.englishRun == englishRun_ &&
               j.japaneseInSentence == japaneseInSentence_ && j.spelling == spelling && j.englishText == englishText_ &&
               j.spaceless == spacelessEnglish_;
    };
    ChunkJudge::Judgement judged;
    if (const auto found = std::find_if(judgedKeys_.begin(), judgedKeys_.end(), same); found != judgedKeys_.end()) {
        judged = found->judged;
    } else {
        judged = chunkJudge_->Judge(keys, englishRun_, japaneseInSentence_, spelling, englishText_, spacelessEnglish_,
                                    englishFirst_);
        constexpr std::size_t kRemembered = 8;
        if (judgedKeys_.size() >= kRemembered) judgedKeys_.erase(judgedKeys_.begin());
        judgedKeys_.push_back({std::wstring(keys), englishRun_, japaneseInSentence_, spelling, englishText_, spacelessEnglish_,
                               chunkJudge_, judged});
    }
    // A sentence does not start with a particle: no starting one is English
    // first (no code), the Japanese offered (野: no ni saku hana), until the
    // chunk after it tells (JudgeSentence).
    if (!judged.english && sentenceStart_ && sentenceStartSure_ && chunkJudge_->NoSentenceOpener(keys)) {
        judged.english = true;
        judged.word = true;
        judged.written = chunkJudge_->EnglishWritten(keys);
        judged.verdict = ChunkJudge::Verdict::Undecided;
    }
    if (judged.english && SingleVowelKana(keys)) {
        // The letter is the next choice (either).
        judged.english = false;
        judged.verdict = ChunkJudge::Verdict::Undecided;
        judged.word = false;
        judged.written = std::wstring(keys);
        judged.written[0] = static_cast<wchar_t>(std::towupper(judged.written[0]));
    }
    ApplyLearnedLanguage(judged, keys);
    return judged;
}

void MixComposer::ApplyLearnedLanguage(ChunkJudge::Judgement& judged, std::wstring_view keys) const {
    if (!learning_ || !chunkJudge_ || keys.empty() || (!judged.weighed && !judged.Either())) return;
    const auto* learned = learning_->Language(keys);
    if (!learned) return;
    const double net = learned->toEnglish - learned->toJapanese;
    constexpr std::size_t kShort = 2;
    const bool shortKeys = keys.size() <= kShort;
    const double needed = net > 0 && (shortKeys || chunkJudge_->EverydayJapanese(keys)) ? 2.0
                          : net < 0 && shortKeys                                          ? 2.0
                                                                                          : 1.0;
    if (std::abs(net) < needed) return;
    const bool english = net > 0;
    if (english != judged.english) {
        judged.written = english ? chunkJudge_->EnglishWritten(keys) : std::wstring(keys);
        judged.english = english;
        judged.word = english;
        judged.meant.clear();
    }
    judged.verdict = english ? ChunkJudge::Verdict::English : ChunkJudge::Verdict::Japanese;
}

void MixComposer::LearnLanguage(bool english) {
    if (!learning_ || !judged_ || english == judged_->english || !IsConverted()) return;
    const bool picked = std::any_of(phrases_.begin(), phrases_.end(), [](const PhraseState& p) { return p.selected != 0; });
    if (!picked) return;
    std::wstring keys = Keys(false);
    while (!keys.empty() && kTypedMarks.find(keys.back()) != std::wstring_view::npos) keys.pop_back();
    if (keys.empty() || TypedWithCapitals(keys)) return;
    learning_->RecordLanguage(keys, english);
}

}  // namespace tekito::mix
