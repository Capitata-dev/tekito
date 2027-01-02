#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/ComposerShared.h"

// Conversion: the reading converted into phrases, and moving between phrases
// and their candidates.

namespace tekito::japanese {

std::vector<Phrase> JapaneseComposer::ConvertReading(const std::wstring& reading, std::size_t from,
                                                    std::uint16_t context,
                                                    const std::vector<std::wstring>& words,
                                                    bool wantWholeSentences) const {
    if (wantWholeSentences) {
        cachedWholeReading_.clear();
        cachedWholeSentences_.clear();
    }
    // Letters typed after a capital are a phrase of their own, kept as
    // typed; the kana around them are converted.
    std::vector<bool> ascii(reading.size(), false);
    for (std::size_t i = 0, at = 0; i < units_.size() && at < reading.size(); at += units_[i].kana.size(), ++i) {
        if (units_[i].ascii) ascii[at] = true;
    }
    std::vector<Phrase> out;
    for (std::size_t begin = from; begin < reading.size();) {
        std::size_t end = begin;
        while (end < reading.size() && ascii[end] == ascii[begin]) ++end;
        const std::wstring piece = reading.substr(begin, end - begin);
        if (ascii[begin]) {
            auto candidates = AsciiCandidates(piece);
            if (letterNames_) {
                std::wstring lower = piece;
                for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
                std::size_t at = 1;
                for (auto& name : letterNames_(lower)) {
                    if (std::any_of(candidates.begin(), candidates.end(), [&](const PhraseCandidate& c) { return c.text == name; })) continue;
                    candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(std::min(at++, candidates.size())),
                                      {std::move(name), 0, PhraseCandidate::Kind::Special, false});
                }
            }
            out.push_back({begin, piece.size(), std::move(candidates)});
        } else {
            SyncConverter();
            const std::uint16_t left = begin == from ? context : begin > 0 && ascii[begin - 1] ? letterContext_ : 0;
            const bool cacheWhole = wantWholeSentences && from == 0 && begin == 0 && end == reading.size() && wholeSentences_ > 0;
            auto phrases = converter_->Convert(piece, {}, left, words, userDictionary_, {},
                                               cacheWhole ? &cachedWholeSentences_ : nullptr,
                                               cacheWhole ? wholeSentences_ : 0);
            if (cacheWhole) {
                cachedWholeReading_ = piece;
                cachedWholeContext_ = left;
            }
            // Every part of the reading has a phrase, or it would drop out of
            // the text: a piece nothing reads stays as typed.
            std::size_t covered = 0;
            for (const auto& phrase : phrases) covered += phrase.candidates.empty() ? 0 : phrase.length;
            if (covered != piece.size()) phrases = {{0, piece.size(), KanaCandidates(piece)}};
            for (auto& phrase : phrases) {
                phrase.begin += begin;
                StyleKanaNumbers(phrase.candidates);
                out.push_back(std::move(phrase));
            }
        }
        begin = end;
    }
    return out;
}

bool JapaneseComposer::HasAscii() const noexcept {
    return std::any_of(units_.begin(), units_.end(), [](const Unit& unit) { return unit.ascii; });
}

std::vector<PhraseCandidate> JapaneseComposer::AsciiCandidates(std::wstring_view text) {
    // As typed first, then the other cases and the full-width form.
    std::vector<PhraseCandidate> out;
    const auto add = [&](std::wstring candidate) {
        if (std::none_of(out.begin(), out.end(), [&](const auto& c) { return c.text == candidate; })) {
            out.push_back({std::move(candidate), 0, PhraseCandidate::Kind::Special, false});
        }
    };
    const std::wstring typed(text);
    add(typed);
    std::wstring lower = typed, upper = typed, title = typed;
    for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(ch));
    for (auto& ch : upper) ch = static_cast<wchar_t>(std::towupper(ch));
    for (std::size_t i = 0; i < title.size(); ++i) {
        title[i] = static_cast<wchar_t>(i == 0 ? std::towupper(title[i]) : std::towlower(title[i]));
    }
    add(title);
    add(lower);
    add(upper);
    add(ToFullWidthAscii(typed));
    return out;
}

void JapaneseComposer::AddOtherWidth(std::vector<PhraseCandidate>& candidates) const {
    if (candidates.empty()) return;
    const auto& first = candidates.front();
    std::wstring other = first.text;
    bool changed = false;
    // Marks alone (！, ？？, ・) get their other width too, and Japanese
    // punctuation the ASCII key it was typed with (・: /).
    const auto japaneseMark = [](wchar_t ch) -> wchar_t {
        switch (ch) {
        case L'\x3001': return L',';
        case L'\x3002': return L'.';
        case L'\x30FB': return L'/';
        case L'\x300C': return L'[';
        case L'\x300D': return L']';
        case L'\x30FC': return L'-';
        case L'\x301C': return L'~';
        default: return L'\0';
        }
    };
    const auto isAlphanumeric = [](wchar_t ch) {
        return (ch >= L'\xFF21' && ch <= L'\xFF3A') || (ch >= L'\xFF41' && ch <= L'\xFF5A') ||
               (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') ||
               // Digits have number forms of their own.
               (ch >= L'\xFF10' && ch <= L'\xFF19') || (ch >= L'0' && ch <= L'9');
    };
    const bool marksOnly = std::all_of(other.begin(), other.end(), [&](wchar_t ch) {
        return !isAlphanumeric(ch) && ((ch >= L'\xFF01' && ch <= L'\xFF5E') || (ch >= L'!' && ch <= L'~') || japaneseMark(ch));
    });
    if (marksOnly) {
        for (auto& ch : other) {
            if (ch >= L'\xFF01' && ch <= L'\xFF5E') {
                ch = static_cast<wchar_t>(ch - 0xFEE0);
            } else if (const wchar_t ascii = japaneseMark(ch)) {
                ch = ascii;
            } else {
                ch = static_cast<wchar_t>(ch + 0xFEE0);
            }
        }
        changed = other != first.text;
    }
    for (auto& ch : other) {
        if (marksOnly) break;
        if ((ch >= L'\xFF21' && ch <= L'\xFF3A') || (ch >= L'\xFF41' && ch <= L'\xFF5A')) {
            ch = static_cast<wchar_t>(ch - 0xFEE0);
            changed = true;
        } else if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')) {
            ch = static_cast<wchar_t>(ch + 0xFEE0);
            changed = true;
        }
    }
    if (!changed) return;
    const bool seen = std::any_of(candidates.begin(), candidates.end(),
                                  [&](const PhraseCandidate& c) { return c.text == other; });
    if (seen) return;
    PhraseCandidate candidate{std::move(other), first.cost, first.kind, false};
    candidate.reading = first.reading;
    candidates.insert(candidates.begin() + 1, std::move(candidate));
}

std::vector<PhraseCandidate> JapaneseComposer::KanaCandidates(std::wstring_view reading) const {
    PhraseCandidate hiragana{std::wstring(reading), 0, PhraseCandidate::Kind::Hiragana, false};
    PhraseCandidate katakana{ToKatakana(reading), 0, PhraseCandidate::Kind::Katakana, false};
    // Space gives the other kana than the one being typed.
    if (TypingForm() == KanaForm::Katakana) return {hiragana, katakana};
    return {katakana, hiragana};
}

void JapaneseComposer::BuildPhrases(bool convert) {
    BuildPhrasesFor(convert);
    if (!convert) return;
    for (auto& phrase : phrases_) KeepKanjiInRange(phrase);
    AfterConversion();
}

bool JapaneseComposer::InKanjiRange(std::wstring_view text) const {
    return !kanjiSets_ || kanjiRange_ == KanjiRange::All || kanjiSets_->Allows(text, kanjiRange_, kanjiGrade_, kanjiNames_);
}

void JapaneseComposer::KeepKanjiInRange(PhraseState& phrase, std::wstring_view reading) const {
    if (!kanjiSets_ || kanjiRange_ == KanjiRange::All || phrase.candidates.empty()) return;
    auto& candidates = phrase.candidates;
    const std::wstring chosen = phrase.selected < candidates.size() ? candidates[phrase.selected].text : std::wstring{};
    const bool firstOut = !kanjiSets_->Allows(candidates.front().text, kanjiRange_, kanjiGrade_, kanjiNames_);
    std::erase_if(candidates, [&](const PhraseCandidate& c) { return !kanjiSets_->Allows(c.text, kanjiRange_, kanjiGrade_, kanjiNames_); });
    // A word with kanji outside the range is written in kana first, not as
    // another word that happens to fit (差して is さして, not さし手).
    if ((firstOut || candidates.empty()) && phrase.begin + phrase.length <= reading.size()) {
        PhraseCandidate hiragana{std::wstring(reading.substr(phrase.begin, phrase.length)), 0, PhraseCandidate::Kind::Hiragana, false};
        std::erase_if(candidates, [&](const PhraseCandidate& c) { return c.text == hiragana.text; });
        candidates.insert(candidates.begin(), std::move(hiragana));
    }
    const auto kept = std::find_if(candidates.begin(), candidates.end(),
                                   [&](const PhraseCandidate& c) { return c.text == chosen; });
    phrase.selected = kept == candidates.end() ? 0 : static_cast<std::size_t>(kept - candidates.begin());
}

void JapaneseComposer::BuildPhrasesFor(bool convert) {
    // Mixed typing: shown as letters while typed (3abc), the keys still
    // pending as they showed.
    const auto shownLetters = convert ? TypedLetters() : std::nullopt;
    FlushAll();
    predictions_.clear();
    chosenPrediction_.reset();
    // Back from a conversion, typing goes on at the end (between a pair
    // just put in, before its closing bracket).
    caret_ = units_.size() - AutoClosers();
    const std::wstring reading = Reading();
    conversionReading_ = reading;
    readingKeys_.assign(reading.size() + 1, std::wstring::npos);
    for (std::size_t offset = 0, key = 0, i = 0;; ++i) {
        if (offset < readingKeys_.size()) readingKeys_[offset] = key;
        if (i == units_.size()) break;
        offset += units_[i].kana.size();
        key += units_[i].keys.size();
    }
    phrases_.clear();
    focus_ = 0;
    listOpen_ = false;
    if (reading.empty()) return;
    // A URL, address, path or mention stays as typed (Japanese mode).
    if (convert && !HasAscii() && UsesAddressBypass()) {
        const std::wstring keys = Keys(false);
        if (IsAddressTyping(keys)) {
            // Mix: with the capitals typed (C:\Users).
            const std::wstring typed = KeysAsTyped(keys);
            std::vector<PhraseCandidate> candidates{{typed, 0, PhraseCandidate::Kind::English, false}};
            candidates.push_back({ToFullWidthAscii(keys), 0, PhraseCandidate::Kind::Hiragana, false});
            candidates.push_back({reading, 0, PhraseCandidate::Kind::Hiragana, false});
            phrases_.push_back({0, reading.size(), std::move(candidates)});
            return;
        }
    }
    // Mix: English, punctuation after it, or letters as they showed.
    if (TakeChunk(reading, convert)) return;
    if (convert) {
        if (auto sum = SumCandidates(reading); !sum.empty()) {
            phrases_.push_back({0, reading.size(), std::move(sum)});
            return;
        }
        if (auto postal = PostalCandidates(reading); !postal.empty()) {
            phrases_.push_back({0, reading.size(), std::move(postal)});
            return;
        }
        if (auto decorated = DecoratedNumberCandidates(reading); !decorated.empty()) {
            phrases_.push_back({0, reading.size(), std::move(decorated)});
            return;
        }
    }
    // A slip in the keys was undone: English typed into it comes second.
    bool slipUndone = false;
    slipUndone_ = false;
    // Keep intentional trailing slang/single letters (おk, ありがとうk, っk, 草w,
    // or short <=10-key inputs with no earlier leftover letters), while still
    // allowing multi-phrase typo sentences ending in a stray consonant (e.g.
    // okureur, arattat, okureter) to be corrected.
    const bool lastHasLeftover = !units_.empty() && !units_.back().ascii &&
                                 LeftoverLetters(ToFullWidthAscii(units_.back().kana)) > 0;
    std::size_t earlierLeftoverUnits = 0;
    for (std::size_t ui = 0; ui + 1 < units_.size(); ++ui) {
        if (!units_[ui].ascii && LeftoverLetters(ToFullWidthAscii(units_[ui].kana)) > 0) {
            ++earlierLeftoverUnits;
        }
    }
    const std::wstring rawKeys = Keys(false);
    const wchar_t lastKey = rawKeys.empty() ? L'\0' : rawKeys.back();
    const bool endsInLetters =
        lastHasLeftover &&
        (MarksEnglish() || earlierLeftoverUnits >= 2 ||
         (earlierLeftoverUnits == 0 && (lastKey == L'k' || lastKey == L'w' || rawKeys.size() <= 10)));
    cachedWholeReading_.clear();
    cachedWholeSentences_.clear();
    if (convert && converter_) {
        // A slip in the keys: converted from the keys as meant when the
        // user allows auto-apply. Esc still goes back to what was typed.
        const bool wantWhole = reranker_ && (sentenceCheck_ || (AiReadsConversions() && aiJudge_)) && !reconverted_ &&
                               wholeSentences_ > 0;
        double kcSlipCostNats = 0.0;
        const bool typedClean = LeftoverLetters(ToFullWidthAscii(reading)) == 0;
        auto typedReadingKeys = readingKeys_;
        if (auto conversion = slipAutoApply_ && keyConverter_ && !HasAscii() && !KanaTyped() && !endsInLetters
                                  ? keyConverter_->Convert(rawKeys, context_, WordsWithEnglish(), userDictionary_)
                                            : std::nullopt) {
            slipUndone = true;
            kcSlipCostNats = conversion->slipCostNats;
            conversionReading_ = ApplyTypingStyle(std::move(conversion->reading));
            readingKeys_ = std::move(conversion->keyAt);
            for (auto& phrase : conversion->phrases) StyleKanaNumbers(phrase.candidates);
            // Rerank KeyConverter's top-K distinct slip readings with Tier-0
            // (+ Tier-1 on close ties) when KeyConverter already fired.
            // When the typed input already reads 100% cleanly as kana, include
            // the original typed reading as Candidate 0 so KeyConverter cannot
            // silently overwrite a clean sentence without sentence-LM evidence.
            if (reranker_ && reranker_->IsOpen() && (typedClean || !conversion->alternatives.empty())) {
                struct KcCand {
                    std::wstring reading;
                    std::vector<std::size_t> keyAt;
                    std::vector<Phrase> phrases;
                    double slipCostNats{0.0};
                    std::wstring sentence;
                    bool isTyped{false};
                };
                const auto sentenceTextOf = [](const std::vector<Phrase>& phr) {
                    std::wstring text;
                    for (const auto& p : phr) {
                        if (!p.candidates.empty()) text += p.candidates.front().text;
                    }
                    return text;
                };
                std::vector<KcCand> cands;
                std::vector<std::wstring> modelTexts;
                std::vector<std::wstring> rawTexts;
                cands.reserve((typedClean ? 2 : 1) + conversion->alternatives.size());
                if (typedClean) {
                    auto typedPhrases = ConvertReading(reading, 0, context_, WordsWithEnglish(), wantWhole);
                    std::wstring typedSent = sentenceTextOf(typedPhrases);
                    if (!typedSent.empty()) {
                        rawTexts.push_back(typedSent);
                        modelTexts.push_back(ForSentenceModel(typedSent));
                        cands.push_back({reading, std::move(typedReadingKeys), std::move(typedPhrases), 0.0,
                                         std::move(typedSent), true});
                    }
                }
                std::wstring baseSent = sentenceTextOf(conversion->phrases);
                if (!baseSent.empty() &&
                    std::find(rawTexts.begin(), rawTexts.end(), baseSent) == rawTexts.end()) {
                    rawTexts.push_back(baseSent);
                    modelTexts.push_back(ForSentenceModel(baseSent));
                    cands.push_back({conversionReading_, readingKeys_, std::move(conversion->phrases),
                                     kcSlipCostNats, std::move(baseSent), false});
                }
                for (auto& alt : conversion->alternatives) {
                    std::wstring altReading = ApplyTypingStyle(std::move(alt.reading));
                    auto altPhrases = ConvertReading(altReading, 0, context_, WordsWithEnglish(), false);
                    std::wstring altSent = sentenceTextOf(altPhrases);
                    if (altSent.empty() ||
                        std::find(rawTexts.begin(), rawTexts.end(), altSent) != rawTexts.end()) {
                        continue;
                    }
                    rawTexts.push_back(altSent);
                    modelTexts.push_back(ForSentenceModel(altSent));
                    cands.push_back({std::move(altReading), std::move(alt.keyAt), std::move(altPhrases),
                                     alt.slipCostNats, std::move(altSent), false});
                }
                if (cands.size() >= 2) {
                    const bool hasTypedBase = typedClean && cands[0].isTyped;
                    const std::wstring ctx = RerankerContext();
                    const auto lps = reranker_->LogProbabilities(modelTexts, ctx, &rerankerMemory_);
                    if (lps.size() == cands.size()) {
                        const std::size_t firstSlip = hasTypedBase ? 1 : 0;
                        std::vector<double> scores(cands.size(), 0.0);
                        std::vector<std::size_t> slipOrder;
                        slipOrder.reserve(cands.size() - firstSlip);
                        for (std::size_t i = firstSlip; i < cands.size(); ++i) {
                            scores[i] = lps[i] - 1.0 * cands[i].slipCostNats + (i == firstSlip ? 0.5 : 0.0);
                            slipOrder.push_back(i);
                        }
                        std::stable_sort(slipOrder.begin(), slipOrder.end(),
                                         [&](std::size_t a, std::size_t b) { return scores[a] > scores[b]; });
                        if (slipOrder.size() >= 2 && spanReranker_ && spanReranker_->IsOpen() &&
                            scores[slipOrder[0]] - scores[slipOrder[1]] < 2.0) {
                            const std::wstring spanTexts[2] = {cands[slipOrder[0]].sentence,
                                                               cands[slipOrder[1]].sentence};
                            const auto span = spanReranker_->ScoreCandidates(spanTexts, ctx);
                            if (span.ran && span.scores.size() == 2) {
                                scores[slipOrder[0]] += 0.8 * span.scores[0];
                                scores[slipOrder[1]] += 0.8 * span.scores[1];
                            }
                        }
                        std::size_t bestSlip = slipOrder[0];
                        for (std::size_t i = firstSlip; i < cands.size(); ++i) {
                            if (scores[i] > scores[bestSlip]) bestSlip = i;
                        }
                        std::size_t bestIdx = bestSlip;
                        if (hasTypedBase) {
                            // KeyConverter already paid slipCostNats + keepTypedBy;
                            // compare against clean Candidate 0 without double-charging.
                            const double dT0 = lps[bestSlip] - lps[0];
                            if (dT0 < 2.2) {
                                bestIdx = 0;
                            } else if (dT0 < 4.5 && spanReranker_ && spanReranker_->IsOpen()) {
                                const std::wstring confirmTexts[2] = {cands[0].sentence, cands[bestSlip].sentence};
                                const auto confirm = spanReranker_->ScoreCandidates(confirmTexts, ctx);
                                bestIdx = (confirm.ran && confirm.scores.size() == 2 && confirm.scores[1] >= 0.5)
                                              ? bestSlip
                                              : 0;
                            }
                        }
                        if (hasTypedBase && bestIdx == 0) {
                            slipUndone = false;
                            kcSlipCostNats = 0.0;
                        } else {
                            kcSlipCostNats = cands[bestIdx].slipCostNats;
                        }
                        conversionReading_ = std::move(cands[bestIdx].reading);
                        readingKeys_ = std::move(cands[bestIdx].keyAt);
                        AddPhrases(std::move(cands[bestIdx].phrases), conversionReading_);
                    } else if (hasTypedBase) {
                        slipUndone = false;
                        kcSlipCostNats = 0.0;
                        conversionReading_ = std::move(cands[0].reading);
                        readingKeys_ = std::move(cands[0].keyAt);
                        AddPhrases(std::move(cands[0].phrases), conversionReading_);
                    } else {
                        AddPhrases(std::move(cands[0].phrases), conversionReading_);
                    }
                } else if (!cands.empty()) {
                    if (cands[0].isTyped) {
                        slipUndone = false;
                        kcSlipCostNats = 0.0;
                        conversionReading_ = std::move(cands[0].reading);
                        readingKeys_ = std::move(cands[0].keyAt);
                    }
                    AddPhrases(std::move(cands[0].phrases), conversionReading_);
                }
            } else {
                AddPhrases(std::move(conversion->phrases), conversionReading_);
            }
        } else {
            AddPhrases(ConvertReading(reading, 0, context_, WordsWithEnglish(), wantWhole), reading);
        }
        if (slipAutoApply_ && slips_ && table_ && UndoesKanaSlips() && !HasAscii() && !KanaTyped() && !reconverted_ &&
            !endsInLetters && !phrases_.empty() && FixSlips(kcSlipCostNats)) {
            slipUndone = true;
            // Put right in the kana, not in its reading: Enter keeps it.
            slipUndone_ = true;
        }
        // A slip undone: the keys as typed stay a choice, after what was
        // meant (konpyu-ra-: コンピューラー after コンピューター), for a short input
        // that reads as kana.
        constexpr std::size_t kTypedChoiceLength = 16;
        if (slipUndone && !phrases_.empty() && reading.size() <= kTypedChoiceLength &&
            LeftoverLetters(ToFullWidthAscii(reading)) == 0) {
            std::wstring typed;
            for (const auto& phrase : ConvertReading(reading, 0, context_, WordsWithEnglish())) {
                if (phrase.candidates.empty()) {
                    typed.clear();
                    break;
                }
                typed += phrase.candidates.front().text;
            }
            std::wstring shown;
            for (const auto& phrase : phrases_) shown += PhraseText(phrase);
            auto& candidates = phrases_.front().candidates;
            if (!typed.empty() && typed != shown &&
                std::none_of(candidates.begin(), candidates.end(), [&](const PhraseCandidate& c) { return c.text == typed; })) {
                PhraseCandidate asTyped{typed, candidates.empty() ? 0 : candidates.front().cost,
                                        PhraseCandidate::Kind::Dictionary, false};
                asTyped.reading = std::wstring(reading);
                candidates.insert(candidates.begin() + std::min<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(candidates.size())),
                                  std::move(asTyped));
            }
        }
    }
    if (phrases_.empty()) {
        phrases_.push_back({0, reading.size(),
                            convert ? KanaCandidates(reading) : std::vector<PhraseCandidate>{}});
        if (convert) {
            AddOtherWidth(phrases_.back().candidates);
            AddSpecial(reading, phrases_.back().candidates);
        }
    }
    if (convert) AddEnglishTypedIn(slipUndone);
    // A slip undone read the keys another way (nyuusu: にゅうしゅ, 入手); the
    // keys as typed may be a katakana word with a vowel for ー (ニュース).
    if (slipUndone && phrases_.size() == 1 && Reading() != conversionReading_) {
        AddLongVowelWords(phrases_.front().candidates, Reading(), true);
    }
    if (AfterKanaChunk(reading, shownLetters)) return;
    if (convert) JoinEllipsis();
    // An AI model chosen reads the sentence check's choices, with it on or off.
    // Mix's Japanese chunks too, by the sentence model alone (its AI reads
    // the whole sentence on Enter), so that what Space shows is checked as
    // Japanese mode's is (何時ですか, not 何児ですか).
    if (convert && reranker_ && (sentenceCheck_ || (AiReadsConversions() && aiJudge_)) && !reconverted_) {
        CheckSentence();
        if (slipAutoApply_ && UndoesKanaSlips() && !HasAscii() && !KanaTyped() && !endsInLetters &&
            spanReranker_ && spanReranker_->IsOpen() && table_ && phrases_.size() >= 2 &&
            conversionReading_.size() <= 80 && TryNeuralSlipFix()) {
            slipUndone_ = true;
            CheckSentence();
        }
    }
    if (convert) ApplyNumberStyle();
    // What the sentence check, a whole text or the AI chose shows first in
    // its list, the others as they came: Space goes on from it.
    if (convert) PutShownFirst();
    if (convert) AddVariantForms();
    if (convert) AddTypedForms();
    if (convert) {
        for (auto& phrase : phrases_) TidyFirstPage(phrase);
    }
}

void JapaneseComposer::AddPhrases(std::vector<Phrase> phrases, const std::wstring& reading, bool livePreview) {
    for (auto& phrase : phrases) {
        if (phrase.candidates.empty()) continue;
        const auto phraseReading = std::wstring_view(reading).substr(phrase.begin, phrase.length);
        const bool hasDigits = std::any_of(phraseReading.begin(), phraseReading.end(), IsDigit);
        if (!hasDigits) PutDigitsAfterWords(phrase.candidates);
        const std::wstring first = phrase.candidates.front().text;
        if (learning_) {
            learning_->Reorder(LearningReading(reading, phrase.begin, phrase.length), phrase.candidates,
                               StartsWithDigits(reading, phrase.begin, phrase.length) ? &AfterNumber : nullptr);
        }
        const bool learned = phrase.candidates.front().text != first;
        if (!learned) PreferWordsWritten(phrase.candidates);
        bool extrasAdded = true;
        if (!livePreview) {
            AddLoanwords(phrase.candidates, phraseReading);
            AddLongVowelWords(phrase.candidates, phraseReading);
            AddOtherWidth(phrase.candidates);
            AddSpecial(phraseReading, phrase.candidates);
        } else {
            // Live preview only displays the top choice; defer loanword,
            // emoji/symbol, and alternate-width expansion until StartPicking.
            // Keep number forms so ApplyNumberStyle stays exact on digit input.
            if (hasDigits) AddSpecial(phraseReading, phrase.candidates);
            extrasAdded = false;
        }
        phrases_.push_back({phrase.begin, phrase.length, std::move(phrase.candidates)});
        phrases_.back().learned = learned;
        phrases_.back().extrasAdded = extrasAdded;
    }
}

void JapaneseComposer::Convert() {
    if (!Typing()) return;
    if (Live() && preview_) {
        // Live: the text converted as Space converts it without live
        // conversion (it may have been shown as typed so far), then the
        // next candidate: the whole input read another way (English run in)
        // when there is one, else the last phrase's. The next Space opens
        // the list.
        // Keys still pending (100en: 100絵n) are first read as Space reads
        // them (100円), which is shown before any other candidate.
        const std::wstring typedShown = Preedit();
        const bool flushed = !pending_.empty();
        if (flushed) {
            FlushAll();
            UpdateLive();
        }
        const std::wstring shown = Preedit();
        const bool rebuilt = RebuildLive();
        StartPicking();
        if (!IsConverted()) return;
        // The last word's, not the punctuation after it (今日は雨。: 雨).
        const auto marksOnly = [](const std::wstring& text) {
            return !text.empty() && std::all_of(text.begin(), text.end(), [](wchar_t c) {
                return std::wstring_view(L"。、．，.,！？!?…‥・").find(c) != std::wstring_view::npos;
            });
        };
        while (focus_ > 0 && marksOnly(PhraseText(phrases_[focus_]))) --focus_;
        // An address stays as typed; the next Space goes on to its other forms.
        if (phrases_[focus_].address) return;
        bool codeBefore = false;
        // So do the digits of a code (090-1234-5678): another width or
        // kanji numerals for its last group are no other reading.
        {
            std::wstring before;
            for (std::size_t i = 0; i < focus_; ++i) before += PhraseText(phrases_[i]);
            const std::wstring text = PhraseText(phrases_[focus_]);
            constexpr std::wstring_view kJoins = L"-\xFF0D\x30FC:\xFF1A/\xFF0F\x30FB";
            const bool codeMarks = std::all_of(text.begin(), text.end(), [&](wchar_t c) {
                return IsDigit(c) || kJoins.find(c) != std::wstring_view::npos || std::wstring_view(L".\xFF0E").find(c) != std::wstring_view::npos;
            });
            const bool joined = text.find_first_of(kJoins) != std::wstring::npos ||
                                (before.size() >= 2 && kJoins.find(before.back()) != std::wstring_view::npos &&
                                 IsDigit(before[before.size() - 2]));
            if (!text.empty() && IsDigit(text.back()) && codeMarks && joined) return;
            // A number, or the word read after one (3時30分, 1,000円, 1・2年生):
            // what the number makes of it stays; the next Space opens the list.
            if (!text.empty() && (IsDigit(text.front()) || (!before.empty() && IsDigit(before.back())))) return;
            codeBefore = before.size() >= 2 && kJoins.find(before.back()) != std::wstring_view::npos &&
                         IsDigit(before[before.size() - 2]);
            codeBefore = codeBefore || (!text.empty() && IsDigit(text.front()) && before.size() >= 2 &&
                                        IsDigit(before.back()) && text.find_first_of(kJoins) != std::wstring::npos);
        }
        if (flushed && Preedit() != typedShown) return;
        // What was shown changed (English run in, a slip undone): that comes
        // first, as Space shows it without live conversion.
        // A whole-input reading shown: Space and its list are that phrase's.
        bool showingWhole = false;
        for (std::size_t i = 0; i < phrases_.size(); ++i) {
            const auto& phrase = phrases_[i];
            if (!phrase.form && phrase.selected < phrase.candidates.size() &&
                !phrase.candidates[phrase.selected].reading.empty()) {
                focus_ = i;
                showingWhole = true;
                break;
            }
        }
        if (rebuilt && Preedit() != shown) return;
        std::optional<std::wstring> whole;
        for (std::size_t i = 0; i < phrases_.size() && !whole && !showingWhole; ++i) {
            const auto& candidates = phrases_[i].candidates;
            if (phrases_[i].selected == 0 && candidates.size() > 1 && !candidates[1].reading.empty() &&
                !candidates[1].slip) {
                focus_ = i;
                whole = candidates[1].text;
            }
        }
        AddChunkCandidates(focus_);
        AddLongerWords(focus_);
        auto& phrase = phrases_[focus_];
        AddSlipCandidates(phrase);
        // Its first page for words again, with what joined it.
        TidyFirstPage(phrase);
        phrase.form.reset();
        if (phrase.candidates.empty()) return;
        // The slips just added may come before the whole input's reading.
        const auto at = whole ? std::find_if(phrase.candidates.begin(), phrase.candidates.end(),
                                             [&](const PhraseCandidate& c) { return c.text == *whole; })
                              : phrase.candidates.end();
        const std::size_t was = phrase.selected;
        phrase.selected = at != phrase.candidates.end() ? static_cast<std::size_t>(at - phrase.candidates.begin())
                                                        : (phrase.selected + 1) % phrase.candidates.size();
        // After the digits of a code (090-1234-5678です), its digits stay:
        // the same with other widths or commas, or with the digits in kanji,
        // is no other reading. The next one that keeps them, if any.
        if (codeBefore && at == phrase.candidates.end()) {
            const auto narrow = [](std::wstring text) {
                for (auto& c : text) {
                    if (c >= L'\xFF01' && c <= L'\xFF5E') c = static_cast<wchar_t>(c - 0xFEE0);
                }
                std::erase(text, L',');
                return text;
            };
            const auto digits = [](const std::wstring& text) {
                std::wstring out;
                for (const wchar_t c : text) {
                    if (c >= L'0' && c <= L'9') out += c;
                }
                return out;
            };
            const std::wstring current = narrow(phrase.candidates[was].text);
            const auto same = [&](std::size_t index) {
                const std::wstring text = narrow(phrase.candidates[index].text);
                return text == current || digits(text) != digits(current);
            };
            while (phrase.selected != was && same(phrase.selected)) {
                phrase.selected = (phrase.selected + 1) % phrase.candidates.size();
            }
        }
        return;
    }
    if (!IsConverted()) {
        BuildPhrases(true);
        const auto marksOnly = [](const std::wstring& text) {
            return !text.empty() && std::all_of(text.begin(), text.end(), [](wchar_t c) {
                return std::wstring_view(L"。、．，.,！？!?…‥・").find(c) != std::wstring_view::npos;
            });
        };
        if (!phrases_.empty() && !WholeChoice()) {
            if (convertFromEnd_) {
                // From the end: the last word, not the punctuation after it.
                focus_ = phrases_.size() - 1;
                while (focus_ > 0 && marksOnly(PhraseText(phrases_[focus_]))) --focus_;
            } else {
                // Skip leading punctuation (e.g. "。明日の天気は" focuses
                // "明日の天気は" instead of cycling "。" into "." or "…").
                while (focus_ + 1 < phrases_.size() && marksOnly(PhraseText(phrases_[focus_]))) ++focus_;
            }
        }
        return;
    }
    NextCandidate();
}

void JapaneseComposer::ShowCandidates() {
    if (!IsConverted()) Convert();
    if (!IsConverted()) return;
    StartPicking();
    const std::size_t beforeCount = phrases_[focus_].candidates.size();
    AddChunkCandidates(focus_);
    AddLongerWords(focus_);
    auto& phrase = phrases_[focus_];
    AddSlipCandidates(phrase);
    if (phrase.candidates.size() != beforeCount) TidyFirstPage(phrase);
    if (phrase.candidates.empty()) {
        phrase.candidates = KanaCandidates(conversionReading_.substr(phrase.begin, phrase.length));
    }
    listOpen_ = true;
}

void JapaneseComposer::NextCandidate() {
    if (!IsConverted()) {
        Convert();
        return;
    }
    StartPicking();
    const std::size_t beforeCount = phrases_[focus_].candidates.size();
    AddChunkCandidates(focus_);
    AddLongerWords(focus_);
    auto& phrase = phrases_[focus_];
    AddSlipCandidates(phrase);
    if (phrase.candidates.size() != beforeCount) TidyFirstPage(phrase);
    if (phrase.candidates.empty()) {
        phrase.candidates = KanaCandidates(conversionReading_.substr(phrase.begin, phrase.length));
    }
    if (!phrase.form) phrase.selected = (phrase.selected + 1) % phrase.candidates.size();
    phrase.form.reset();
    listOpen_ = true;
}

void JapaneseComposer::PreviousCandidate() {
    if (!IsConverted()) {
        Convert();
        return;
    }
    StartPicking();
    const std::size_t beforeCount = phrases_[focus_].candidates.size();
    AddChunkCandidates(focus_);
    AddLongerWords(focus_);
    auto& phrase = phrases_[focus_];
    AddSlipCandidates(phrase);
    if (phrase.candidates.size() != beforeCount) TidyFirstPage(phrase);
    if (phrase.candidates.empty()) {
        phrase.candidates = KanaCandidates(conversionReading_.substr(phrase.begin, phrase.length));
    }
    const std::size_t count = phrase.candidates.size();
    if (!phrase.form) phrase.selected = (phrase.selected + count - 1) % count;
    phrase.form.reset();
    listOpen_ = true;
}

void JapaneseComposer::SelectCandidate(std::size_t index) {
    if (!IsConverted()) return;
    auto& phrase = phrases_[focus_];
    if (index >= phrase.candidates.size()) return;
    const bool changed = phrase.selected != index || phrase.form.has_value();
    phrase.selected = index;
    phrase.form.reset();
    listOpen_ = false;
    TakeLongerWord();
    if (changed && focus_ < phrases_.size() && !WholeChoice()) {
        InvalidateStaleWholeAndChunks(focus_);
    }
}

void JapaneseComposer::MoveFocus(int delta) {
    if (!IsConverted()) return;
    if (!preview_) TakeLongerWord();
    listOpen_ = false;
    // From the live conversion the caret is after the last phrase (picking
    // may change the phrases: the pending keys become kana first).
    const bool fromLive = preview_;
    StartPicking();
    if (phrases_.empty()) return;
    // The whole input read at once is one piece: moving shows the phrases.
    if (phrases_.size() > 1) DropWholeChoice();
    // Leaving a phrase the user changed (e.g. via Down/Space) marks it edited
    // so moving back to an earlier phrase will not show stale [WHOLE]/[C].
    if (!fromLive && focus_ < phrases_.size() &&
        (phrases_[focus_].selected != 0 || phrases_[focus_].form.has_value())) {
        InvalidateStaleWholeAndChunks(focus_);
    }
    const auto count = static_cast<int>(phrases_.size());
    const int from = fromLive ? count : static_cast<int>(focus_);
    focus_ = static_cast<std::size_t>(std::clamp(from + delta, 0, count - 1));
}

void JapaneseComposer::ResizeFocus(int delta) {
    if (!IsConverted() || !converter_) return;
    StartPicking();
    DropWholeChoice();
    const std::wstring reading = conversionReading_;
    const auto& focused = phrases_[focus_];
    const auto length = static_cast<long long>(focused.length) + delta;
    if (length < 1 || focused.begin + static_cast<std::size_t>(length) > reading.size()) return;

    // Phrases before the focus keep their length and choice; the focused one
    // takes its new length; the rest is split and converted again.
    std::vector<std::size_t> fixed;
    for (std::size_t i = 0; i < focus_; ++i) fixed.push_back(phrases_[i].length);
    fixed.push_back(static_cast<std::size_t>(length));
    std::vector<PhraseState> kept(phrases_.begin(), phrases_.begin() + static_cast<long long>(focus_));

    phrases_.clear();
    SyncConverter();
    AddPhrases(converter_->Convert(reading, fixed, context_, WordsWithEnglish(), userDictionary_), reading);
    if (phrases_.size() <= focus_) {
        BuildPhrases(true);
        return;
    }
    for (std::size_t i = 0; i < kept.size(); ++i) phrases_[i] = std::move(kept[i]);
    // Run the same display-candidate pipeline on the resized phrase and tail
    // (Mozc ResizeSegment parity): number styling, kanji variants, typed-forms
    // tail (so Up reaches hira/kata/keys), and Page-1 curation.
    ApplyNumberStyle(focus_);
    AddVariantForms();
    AddTypedForms();
    for (std::size_t i = focus_; i < phrases_.size(); ++i) TidyFirstPage(phrases_[i]);
    InvalidateStaleWholeAndChunks(focus_);
    listOpen_ = false;
}

void JapaneseComposer::CycleKana() {
    if (!Typing()) return;
    // From the live conversion: the whole text, as before conversion.
    if (preview_) {
        phrases_.clear();
        ResetLive();
    }
    if (!IsConverted()) BuildPhrases(false);
    else if (!preview_) TakeLongerWord();
    auto& phrase = phrases_[focus_];
    if (!phrase.form || IsAlphanumeric(*phrase.form)) {
        // First press: the other kana than the one being typed.
        phrase.form = TypingForm() == KanaForm::Katakana ? KanaForm::Hiragana : KanaForm::Katakana;
    } else if (*phrase.form == KanaForm::Hiragana) {
        phrase.form = KanaForm::Katakana;
    } else if (*phrase.form == KanaForm::Katakana) {
        phrase.form = KanaForm::HalfWidthKatakana;
    } else {
        phrase.form = KanaForm::Hiragana;
    }
    listOpen_ = false;
    InvalidateStaleWholeAndChunks(focus_);
}

void JapaneseComposer::Transliterate(KanaForm form) {
    if (!Typing()) return;
    // From the live conversion: the whole text, as before conversion.
    if (preview_) {
        phrases_.clear();
        ResetLive();
    }
    if (!IsConverted()) BuildPhrases(false);
    else if (!preview_) TakeLongerWord();
    auto& phrase = phrases_[focus_];
    phrase.letterCase = IsAlphanumeric(form) && phrase.form == form ? (phrase.letterCase + 1) % 4 : 0;
    phrase.form = form;
    listOpen_ = false;
    InvalidateStaleWholeAndChunks(focus_);
}

const PhraseCandidate* JapaneseComposer::WholeChoice() const noexcept {
    // Live: only once the text was converted again after a pause (the
    // phrases typed on hold no reading of the whole input).
    if (!IsConverted() || (preview_ && pending_.size() > 0)) return nullptr;
    // A phrase's list may hold readings of the whole input: chosen in any
    // phrase, that reading is the text (the focused phrase first).
    const auto chosen = [](const PhraseState& phrase) -> const PhraseCandidate* {
        if (phrase.form || phrase.selected >= phrase.candidates.size()) return nullptr;
        const auto& candidate = phrase.candidates[phrase.selected];
        return candidate.reading.empty() ? nullptr : &candidate;
    };
    if (const auto* whole = chosen(phrases_[focus_])) return whole;
    for (const auto& phrase : phrases_) {
        if (const auto* whole = chosen(phrase)) return whole;
    }
    return nullptr;
}

void JapaneseComposer::DropWholeChoice() noexcept {
    if (preview_) return;
    for (auto& phrase : phrases_) {
        if (phrase.form || phrase.selected >= phrase.candidates.size() ||
            phrase.candidates[phrase.selected].reading.empty()) {
            continue;
        }
        const auto own = std::find_if(phrase.candidates.begin(), phrase.candidates.end(),
                                      [](const PhraseCandidate& c) { return c.reading.empty(); });
        phrase.selected = own == phrase.candidates.end() ? 0 : static_cast<std::size_t>(own - phrase.candidates.begin());
    }
}

void JapaneseComposer::InvalidateStaleWholeAndChunks(std::size_t editedPhrase) noexcept {
    if (preview_ || editedPhrase >= phrases_.size()) return;
    phrases_[editedPhrase].userEdited = true;
    if (phrases_.size() <= 1) return;
    const std::size_t editedBegin = phrases_[editedPhrase].begin;
    for (std::size_t k = 0; k < phrases_.size(); ++k) {
        if (k == editedPhrase) continue;
        auto& phrase = phrases_[k];
        auto& candidates = phrase.candidates;
        const std::wstring keptText =
            phrase.selected < candidates.size() ? candidates[phrase.selected].text : std::wstring{};
        const auto keptGroup =
            phrase.selected < candidates.size() ? candidates[phrase.selected].group : PhraseCandidate::Group::Word;
        bool removed = false;
        for (std::size_t c = candidates.size(); c-- > 0;) {
            const bool staleWhole = !candidates[c].reading.empty();
            const bool staleChunk =
                candidates[c].chunk && k < editedPhrase && phrase.begin + candidates[c].length > editedBegin;
            if (!staleWhole && !staleChunk) continue;
            candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(c));
            removed = true;
        }
        if (removed && !candidates.empty()) {
            auto found = std::find_if(candidates.begin(), candidates.end(), [&](const PhraseCandidate& c) {
                return c.text == keptText && c.group == keptGroup;
            });
            if (found == candidates.end()) {
                found = std::find_if(candidates.begin(), candidates.end(),
                                     [&](const PhraseCandidate& c) { return c.text == keptText; });
            }
            phrase.selected = found == candidates.end() ? 0 : static_cast<std::size_t>(found - candidates.begin());
        }
    }
}

}  // namespace tekito::japanese
