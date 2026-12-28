#include "Modes/Mix/MixComposer.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Text/Particles.h"

// Mix: the sentence held until Enter, judged again as a whole, converted
// again where Japanese chunks run on, and committed.

namespace tekito::mix {

using namespace tekito::japanese;

namespace {

// A katakana word with ー, a particle after it as typed (ニュース, ニュースを).
bool LongKatakana(std::wstring_view text) {
    while (!text.empty() && text.back() >= L'\x3041' && text.back() <= L'\x3096') text.remove_suffix(1);
    return !text.empty() && text.find(L'ー') != std::wstring_view::npos &&
           std::all_of(text.begin(), text.end(), [](wchar_t c) { return (c >= L'\x30A1' && c <= L'\x30F6') || c == L'ー'; });
}

}  // namespace

void MixComposer::LowerSentenceStarts() {
    for (std::size_t first = 0; first < settled_.size();) {
        std::size_t end = first + 1;
        while (end < settled_.size() && !settled_[end].sentenceStart) ++end;
        const bool japanese = std::any_of(settled_.begin() + static_cast<std::ptrdiff_t>(first),
                                          settled_.begin() + static_cast<std::ptrdiff_t>(end),
                                          [](const SettledChunk& c) { return !c.isEnglish && !c.marksOnly; });
        for (std::size_t i = first; japanese && i < end; ++i) {
            auto& chunk = settled_[i];
            if (!chunk.capitalized || !chunk.isEnglish || chunk.english.empty()) continue;
            const auto lower = [](std::wstring& text) {
                if (!text.empty() && text.front() >= L'A' && text.front() <= L'Z') {
                    text.front() = static_cast<wchar_t>(text.front() - L'A' + L'a');
                }
            };
            lower(chunk.english);
            lower(chunk.ownEnglish);
            chunk.capitalized = false;
        }
        first = end;
    }
}

std::wstring MixComposer::SettledText() const {
    return JoinChunks(settled_);
}

std::wstring MixComposer::JoinChunks(const std::vector<SettledChunk>& chunks) {
    std::wstring text;
    bool englishBefore = false;
    for (const auto& chunk : chunks) {
        const bool english = chunk.marksOnly ? englishBefore : chunk.isEnglish;
        // A word taken out (the the): nothing, and no space for it.
        if (english && !chunk.marksOnly && chunk.english.empty()) continue;
        // English words apart; punctuation and Japanese against what is before.
        if (!text.empty() && englishBefore && english && !chunk.marksOnly) text.push_back(L' ');
        text += english ? chunk.english : chunk.japanese;
        englishBefore = english;
    }
    return text;
}

std::vector<std::wstring> MixComposer::WordsWithEnglish(std::size_t before) const {
    // The words before, and the English typed right before what is
    // converted (error を直す): conversion reads that through English. Only
    // that one: English further off is no object of the verb (AI に…を直す).
    auto words = contextWords_;
    if (before > settled_.size()) before = settled_.size();
    if (before > 0 && settled_[before - 1].isEnglish && settled_[before - 1].english.size() >= 2) {
        words.push_back(settled_[before - 1].english);
    }
    return words;
}

void MixComposer::ConvertJapaneseRuns() {
    if (!converter_) return;
    const auto convertible = [](const SettledChunk& chunk) {
        return !chunk.isEnglish && !chunk.marksOnly && !chunk.locked && !chunk.reading.empty() &&
               std::none_of(chunk.reading.begin(), chunk.reading.end(), IsDigit);
    };
    for (std::size_t first = 0; first < settled_.size();) {
        if (!convertible(settled_[first])) {
            ++first;
            continue;
        }
        // A standalone particle chunk right after English (upload + ni + jikan ga,
        // install + ni + shippai, photo + ga + akaruku, test + wo + mouichido) was
        // already converted in post-English noun context as a particle; merging it
        // into the following Japanese run lets the lattice misread "ni jikan" as "2時間".
        if (first > 0 && settled_[first - 1].isEnglish && !settled_[first - 1].marksOnly &&
            settled_[first].reading.size() <= 2 &&
            IsParticle(settled_[first].reading.front(), ParticleRole::AfterEnglish) &&
            settled_[first].japanese == settled_[first].reading) {
            ++first;
            continue;
        }
        std::size_t end = first;
        std::wstring reading;
        std::vector<std::size_t> breaks;
        // A lone kana before a particle is one phrase with it (ha ga: 歯が,
        // not 派 read alone): no break between them.
        std::vector<std::size_t> joined;
        while (end < settled_.size() && convertible(settled_[end])) {
            if (end > first) {
                const auto& previous = settled_[end - 1].reading;
                if (previous.size() == 1 && IsParticle(settled_[end].reading.front(), ParticleRole::EndsPhrase)) {
                    joined.push_back(reading.size());
                } else {
                    breaks.push_back(reading.size());
                }
            }
            reading += settled_[end].reading;
            ++end;
        }
        if (end - first < 2) {
            first = end;
            continue;
        }
        SyncConverter();
        auto phrases =
            converter_->Convert(reading, {}, settled_[first].context, WordsWithEnglish(first), userDictionary_, breaks);
        std::vector<std::pair<std::size_t, std::wstring>> checked;
        // A phrase over a joined chunk end is cut there again: the lone kana
        // gets the writings that end in the particle as typed, the particle
        // itself (歯が: 歯, が).
        for (const auto cut : joined) {
            const auto over = std::find_if(phrases.begin(), phrases.end(), [&](const Phrase& phrase) {
                return phrase.begin < cut && phrase.begin + phrase.length > cut;
            });
            if (over == phrases.end()) continue;
            const std::wstring tail = reading.substr(cut, over->begin + over->length - cut);
            Phrase head{over->begin, cut - over->begin, {}};
            for (const auto& candidate : over->candidates) {
                if (candidate.text.size() <= tail.size() || !candidate.text.ends_with(tail)) continue;
                auto shorter = candidate;
                shorter.text.resize(candidate.text.size() - tail.size());
                if (std::none_of(head.candidates.begin(), head.candidates.end(),
                                 [&](const PhraseCandidate& c) { return c.text == shorter.text; })) {
                    head.candidates.push_back(std::move(shorter));
                }
            }
            if (head.candidates.empty()) continue;
            // First the writing Japanese mode's check reads there (歯が痛い,
            // not 葉 by cost alone).
            if (checked.empty()) checked = ReadAsOne(first, reading, breaks);
            const auto mode = std::find_if(checked.begin(), checked.end(), [&](const auto& phrase) {
                return phrase.first == over->begin && phrase.second.size() > tail.size() && phrase.second.ends_with(tail);
            });
            if (mode != checked.end()) {
                const std::wstring text = mode->second.substr(0, mode->second.size() - tail.size());
                const auto found = std::find_if(head.candidates.begin(), head.candidates.end(),
                                                [&](const PhraseCandidate& c) { return c.text == text; });
                if (found != head.candidates.end()) std::rotate(head.candidates.begin(), found, found + 1);
            }
            PhraseCandidate particle;
            particle.text = tail;
            particle.kind = PhraseCandidate::Kind::Hiragana;
            Phrase rest{cut, tail.size(), {std::move(particle)}};
            const auto at = phrases.erase(over);
            phrases.insert(phrases.insert(at, std::move(rest)), std::move(head));
        }
        // Each chunk's phrases, as the breaks keep them.
        std::size_t p = 0, at = 0;
        bool whole = true;
        std::vector<std::vector<Phrase>> perChunk(end - first);
        for (std::size_t c = first; c < end && whole; ++c) {
            const std::size_t chunkEnd = at + settled_[c].reading.size();
            while (p < phrases.size() && phrases[p].begin + phrases[p].length <= chunkEnd) {
                PhraseState state{phrases[p].begin, phrases[p].length, phrases[p].candidates};
                // As a chunk's own conversion has them (AddPhrases): what the
                // user chose before, loanwords, katakana typed with a vowel
                // for ー (first: nyuusu was shown ニュース).
                const auto phraseReading = std::wstring_view(reading).substr(state.begin, state.length);
                if (learning_) {
                    learning_->Reorder(LearningReading(reading, state.begin, state.length), state.candidates,
                                       StartsWithDigits(reading, state.begin, state.length) ? &AfterNumber : nullptr);
                }
                AddLoanwords(state.candidates, phraseReading);
                AddLongVowelWords(state.candidates, phraseReading, true);
                StyleKanaNumbers(state.candidates);
                KeepKanjiInRange(state, reading);
                perChunk[c - first].push_back({state.begin, state.length, std::move(state.candidates)});
                ++p;
            }
            whole = !perChunk[c - first].empty() && perChunk[c - first].back().begin + perChunk[c - first].back().length == chunkEnd;
            at = chunkEnd;
        }
        if (!whole) {
            first = end;
            continue;
        }
        // Each chunk first as Japanese mode reads the run (sentence check
        // included): kiwo ueta: 木を植えた, ashita ha kujini kite: 9時に,
        // not 気を, くじに by the phrase costs alone.
        if (checked.empty()) checked = ReadAsOne(first, reading, breaks);
        std::vector<std::wstring> modeText(end - first);
        {
            std::size_t chunkStart = 0, k = 0;
            for (std::size_t c = first; c < end; ++c) {
                const std::size_t chunkEnd = chunkStart + settled_[c].reading.size();
                std::wstring text;
                std::size_t covered = chunkStart;
                while (k < checked.size() && checked[k].first < chunkEnd) {
                    if (checked[k].first != covered) break;
                    text += checked[k].second;
                    covered = k + 1 < checked.size() ? checked[k + 1].first : reading.size();
                    ++k;
                }
                if (covered == chunkEnd) modeText[c - first] = std::move(text);
                while (k < checked.size() && checked[k].first < chunkEnd) ++k;
                chunkStart = chunkEnd;
            }
        }
        constexpr std::size_t kChoices = 6;
        for (std::size_t c = first; c < end; ++c) {
            auto& chunk = settled_[c];
            std::wstring text;
            for (const auto& phrase : perChunk[c - first]) {
                if (phrase.candidates.empty()) {
                    text.clear();
                    break;
                }
                text += phrase.candidates.front().text;
            }
            if (text.empty()) continue;
            auto choices = TopConversions(perChunk[c - first], kChoices);
            // Not over a katakana word with ー shown (nyuusu: ニュース, typed
            // with a vowel for ー, which Japanese mode reads 入手).
            if (const auto& mode = modeText[c - first]; !LongKatakana(chunk.japanese) && !mode.empty() && mode != text) {
                std::erase(choices, mode);
                choices.insert(choices.begin(), mode);
                text = mode;
            }
            if (text == chunk.japanese) continue;
            // The chunk as the whole run reads it first; what it was before
            // stays a choice for the sentence check.
            for (const auto& before : chunk.japaneseChoices) {
                if (std::find(choices.begin(), choices.end(), before) == choices.end()) choices.push_back(before);
            }
            chunk.japanese = std::move(text);
            chunk.japaneseChoices = std::move(choices);
        }
        first = end;
    }
}

std::vector<std::pair<std::size_t, std::wstring>> MixComposer::ReadAsOne(std::size_t first, const std::wstring& reading,
                                                                         std::span<const std::size_t> breaks) {
    auto words = WordsWithEnglish(first);
    const auto context = settled_[first].context;
    if (lastRead_ && lastRead_->reading == reading && std::ranges::equal(lastRead_->breaks, breaks) &&
        lastRead_->context == context && lastRead_->words == words) {
        return lastRead_->read;
    }
    SyncConverter();
    auto converted = converter_->Convert(reading, {}, context, words, userDictionary_, breaks);
    // The chunk being typed is kept aside meanwhile.
    std::vector<PhraseState> phrases;
    std::swap(phrases_, phrases);
    std::wstring keptReading = std::exchange(conversionReading_, reading);
    auto keptChecked = std::move(lastChecked_);
    auto keptSentences = std::move(lastCheckedSentences_);
    AddPhrases(std::move(converted), reading);
    // With the whole texts that break it elsewhere, as Space reads it; not
    // the AI, which reads the sentence on Enter.
    const AiJudge* ai = std::exchange(aiJudge_, nullptr);
    if (reranker_) CheckSentence(false);
    aiJudge_ = ai;
    std::vector<std::pair<std::size_t, std::wstring>> read;
    for (const auto& phrase : phrases_) read.emplace_back(phrase.begin, PhraseText(phrase));
    std::swap(phrases_, phrases);
    conversionReading_ = std::move(keptReading);
    lastChecked_ = std::move(keptChecked);
    lastCheckedSentences_ = std::move(keptSentences);
    lastRead_ = ReadRun{reading, {breaks.begin(), breaks.end()}, context, std::move(words), read};
    return read;
}

void MixComposer::CheckMixedSentence() {
    // Each chunk as taken first, then its other conversions when it was
    // taken as Japanese. Picked or typed with capitals stays as it is. The
    // model knows little English: an English chunk is read as a common
    // loanword or それ (EnglishForModel).
    std::vector<std::vector<std::wstring>> parts;
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        const auto& chunk = settled_[i];
        if (chunk.isEnglish && !chunk.marksOnly) {
            parts.push_back({EnglishForModel(chunk.english, chunk.named)});
        } else if (i > 0 && settled_[i - 1].isEnglish && !settled_[i - 1].marksOnly &&
                   !chunk.marksOnly && !chunk.locked && chunk.reading.size() == 1 &&
                   IsParticle(chunk.reading.front(), ParticleRole::AfterEnglish)) {
            // A standalone 1-kana particle right after an English chunk
            // (upload + ni, install + ni, photo + ga, test + wo) stays a
            // hiragana particle rather than turning into "2", "画", or "ヲ".
            settled_[i].japanese = chunk.reading;
            parts.push_back({chunk.reading});
        } else if (chunk.marksOnly || chunk.locked || chunk.japaneseChoices.empty()) {
            parts.push_back({chunk.japanese});
        } else {
            parts.push_back(chunk.japaneseChoices);
        }
    }
    // And the sentence with one chunk's whole reading broken elsewhere,
    // the others as taken first.
    std::vector<std::wstring> wholes;
    std::vector<std::pair<std::size_t, std::wstring>> wholeOf;
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        const auto& chunk = settled_[i];
        if (chunk.isEnglish || chunk.marksOnly || chunk.locked) continue;
        for (const auto& guess : chunk.japaneseWholes) {
            std::wstring text;
            for (std::size_t k = 0; k < parts.size(); ++k) text += k == i ? guess : parts[k].front();
            if (std::find(wholes.begin(), wholes.end(), text) != wholes.end()) continue;
            wholes.push_back(std::move(text));
            wholeOf.emplace_back(i, guess);
        }
    }
    std::wstring written;
    const auto picks = ReadBest(parts, nullptr, false, wholes.empty() ? nullptr : &written, wholes);
    if (const auto whole = std::find(wholes.begin(), wholes.end(), written); !written.empty() && whole != wholes.end()) {
        const auto& [i, guess] = wholeOf[static_cast<std::size_t>(whole - wholes.begin())];
        settled_[i].japanese = guess;
        parts[i] = {guess};
    }
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        if (picks[i] > 0) settled_[i].japanese = parts[i][picks[i]];
    }
    // A chunk taken as Japanese that reads as English too (data: 立たを
    // 更新する) becomes English when the sentence reads clearly better with
    // the word in it, as Japanese writes it in katakana (データを更新する).
    // A word without a katakana form stays (mou: もう); それ would fit any.
    if (!loanwords_) return;
    constexpr double kLanguageMargin = 5.0;
    // Loanwords pack scores (Loanwords::Spelling): a common loanword is 6.
    constexpr double kCommonLoanword = 6.0;
    constexpr double kPerKnown = 8.0;
    std::vector<std::wstring> read(parts.size());
    for (std::size_t i = 0; i < parts.size(); ++i) read[i] = parts[i][picks[i]];
    const auto join = [](const std::vector<std::wstring>& texts) {
        std::wstring text;
        for (const auto& part : texts) text += part;
        return text;
    };
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        auto& chunk = settled_[i];
        if (chunk.isEnglish || !chunk.Either() || chunk.locked || chunk.marksOnly) continue;
        const auto katakana = loanwords_->ForEnglish(chunk.keys, 1);
        if (katakana.empty() || katakana.front().katakana.empty()) continue;
        // With the word in, the other chunks may read better another way
        // too (去年のデータをもとに, not データを下に): the sentence is
        // checked again with it.
        auto withWord = parts;
        for (std::size_t k = 0; k < withWord.size(); ++k) {
            if (k != i && settled_[k].isEnglish && !settled_[k].marksOnly) withWord[k] = {read[k]};
        }
        // The marks after the chunk stay with the word (kite, : カイト、,
        // not カイト), or the sentence reads worse for the comma lost.
        const auto marksAt = [](std::wstring_view text) {
            std::size_t end = text.size();
            while (end > 0 && std::wstring_view(L"、。，．！？!?,.").find(text[end - 1]) != std::wstring_view::npos) --end;
            return end;
        };
        const std::wstring word = katakana.front().katakana + read[i].substr(marksAt(read[i]));
        withWord[i] = {word};
        const auto again = ReadBest(withWord);
        std::vector<std::wstring> english(parts.size());
        for (std::size_t k = 0; k < parts.size(); ++k) english[k] = withWord[k][again[k]];
        const std::wstring both[] = {join(read), join(english)};
        const auto scores = reranker_->LogProbabilities(both, RerankerContext(), &rerankerMemory_);
        // The model reads katakana easily (果てに vs ヘイトに, 当て vs
        // アーテー), so a loanword less well known than a common one
        // (score 6: データ, ゲーム) takes more: ヘイト at 3 needs 29.
        const double margin = kLanguageMargin + kPerKnown * std::max(0.0, kCommonLoanword - katakana.front().score);
        if (scores.size() == 2 && scores[1] - scores[0] > margin) {
            // Its reading spells the word itself (manga: マンガ): Japanese,
            // in katakana.
            const auto reading = ToKatakana(chunk.reading);
            const bool japanese = std::wstring_view(reading).substr(0, marksAt(reading)) == katakana.front().katakana;
            if (japanese) {
                chunk.japanese = word;
            } else {
                chunk.isEnglish = true;
            }
            for (std::size_t k = 0; k < parts.size(); ++k) {
                if (k != i && !settled_[k].isEnglish && !settled_[k].marksOnly) settled_[k].japanese = english[k];
                read[k] = english[k];
            }
            if (!japanese) read[i] = EnglishForModel(chunk.english, chunk.named);
        }
    }
    // The other way: a chunk taken as English that is readable romaji (not
    // typed with capitals, not a proper name/acronym, and not locked) becomes
    // Japanese when the surrounding Japanese sentence reads clearly better with
    // its Japanese reading (demo sore ha -> でもそれは, same ga umi -> 鮫が海,
    // eki made -> 駅まで, due date made ni -> due dateまでに).
    const bool hasJapaneseInSentence = std::any_of(settled_.begin(), settled_.end(), [](const SettledChunk& c) {
        return !c.isEnglish && !c.marksOnly;
    });
    bool flippedAnyToJapanese = false;
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        auto& chunk = settled_[i];
        if (!hasJapaneseInSentence) break;
        if (!(chunk.isEnglish || chunk.japaneseBySentence) || chunk.locked || chunk.marksOnly ||
            chunk.japanese.empty() || chunk.named || TypedWithCapitals(chunk.keys)) {
            continue;
        }
        // Only romaji-readable chunks (no leftover Latin letters in reading).
        if (chunk.reading.empty() || LeftoverLetters(ToFullWidthAscii(chunk.reading)) > 0) continue;
        const auto besideEnglish = [&](std::size_t k) { return settled_[k].isEnglish && !settled_[k].marksOnly; };
        const bool leftEn = i > 0 && besideEnglish(i - 1);
        const bool rightEn = i + 1 < settled_.size() && besideEnglish(i + 1);
        // Never flip a chunk sandwiched between two English chunks.
        if (leftEn && rightEn) continue;
        // If English is right before this chunk (e.g. "due date made ni"), only
        // test flipping when Japanese immediately follows (a particle/clause).
        if (leftEn && (i + 1 >= settled_.size() || settled_[i + 1].isEnglish || settled_[i + 1].marksOnly)) continue;
        // If English is right after this chunk (e.g. "server no", "client karano"),
        // skip unless this chunk is already Undecided.
        if (rightEn && !chunk.Either()) continue;

        const auto katakana = loanwords_->ForEnglish(chunk.keys, 1);
        const bool hasKatakana = !katakana.empty() && !katakana.front().katakana.empty();
        // If the chunk has a strong katakana loanword (score >= 6.0, e.g. data/server/cache),
        // compare against that katakana; otherwise compare against EnglishForModel ("それ").
        const bool strongLoanword = hasKatakana && katakana.front().score >= kCommonLoanword;
        const std::wstring asEnglishPiece = strongLoanword ? katakana.front().katakana
                                                           : EnglishForModel(chunk.english, chunk.named);
        std::vector<std::wstring> jpOptions;
        for (const auto& c : chunk.japaneseChoices) {
            if (!c.empty() && std::find(jpOptions.begin(), jpOptions.end(), c) == jpOptions.end()) {
                jpOptions.push_back(c);
            }
        }
        if (jpOptions.empty()) jpOptions.push_back(chunk.japanese);
        // Always include pure hiragana reading (crucial for function words like "まで", "よう").
        if (!chunk.reading.empty() && std::find(jpOptions.begin(), jpOptions.end(), chunk.reading) == jpOptions.end()) {
            jpOptions.push_back(chunk.reading);
        }

        std::vector<std::wstring> evalSents;
        evalSents.reserve(1 + jpOptions.size());
        auto asEngSent = read;
        asEngSent[i] = asEnglishPiece;
        evalSents.push_back(join(asEngSent));
        for (const auto& opt : jpOptions) {
            auto candSent = read;
            candSent[i] = opt;
            evalSents.push_back(join(candSent));
        }
        const auto scores = reranker_->LogProbabilities(evalSents, RerankerContext(), &rerankerMemory_);
        if (scores.size() != evalSents.size()) continue;
        std::size_t bestIdx = 0;
        double bestJpScore = -1e30;
        for (std::size_t j = 0; j < jpOptions.size(); ++j) {
            if (scores[1 + j] > bestJpScore) {
                bestJpScore = scores[1 + j];
                bestIdx = j;
            }
        }
        // Require a clean margin over English: stricter when chunk was confident
        // English or when comparing against "それ" (which is generic).
        double margin = kLanguageMargin;
        if (!strongLoanword) margin = 7.5;
        if (!chunk.Either()) margin += 1.5;
        if (leftEn) margin += 1.5;
        const bool japanese = (bestJpScore - scores[0]) > margin;
        if (japanese && chunk.isEnglish) flippedAnyToJapanese = true;
        chunk.japaneseBySentence = japanese;
        chunk.isEnglish = !japanese;
        if (japanese) chunk.japanese = jpOptions[bestIdx];
        read[i] = japanese ? chunk.japanese : EnglishForModel(chunk.english, chunk.named);
    }
    if (flippedAnyToJapanese) {
        lastRead_.reset();
        ConvertJapaneseRuns();
    }
}

std::vector<std::vector<MixComposer::MixedOption>> MixComposer::MixedOptions() const {
    std::vector<std::vector<MixedOption>> options;
    for (const auto& chunk : settled_) {
        std::vector<MixedOption> own{{chunk.isEnglish, chunk.isEnglish ? chunk.english : chunk.japanese}};
        const auto add = [&](bool english, const std::wstring& text) {
            if (text.empty()) return;
            const bool listed = std::any_of(own.begin(), own.end(),
                                            [&](const MixedOption& o) { return o.english == english && o.text == text; });
            if (!listed) own.push_back({english, text});
        };
        if (!chunk.marksOnly && !chunk.locked) {
            if (chunk.Either() && !chunk.isEnglish) add(true, chunk.english);
            for (const auto& choice : chunk.japaneseChoices) add(false, choice);
            if (chunk.Either() && chunk.isEnglish) add(false, chunk.japanese);
        }
        options.push_back(std::move(own));
    }
    return options;
}

std::vector<std::wstring> MixComposer::MixedSentences(std::size_t count,
                                                           std::vector<std::vector<std::size_t>>* picks) const {
    std::vector<std::wstring> texts;
    if (settled_.empty() || count == 0) return texts;
    const auto options = MixedOptions();
    std::vector<std::size_t> sizes;
    for (const auto& own : options) sizes.push_back(own.size());
    ForPicksByRank(sizes, [&](const std::vector<std::size_t>& chosen) {
        auto chunks = settled_;
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            const auto& option = options[i][chosen[i]];
            chunks[i].isEnglish = option.english && !chunks[i].marksOnly;
            (option.english ? chunks[i].english : chunks[i].japanese) = option.text;
        }
        auto text = JoinChunks(chunks);
        if (std::find(texts.begin(), texts.end(), text) == texts.end()) {
            texts.push_back(std::move(text));
            if (picks) picks->push_back(chosen);
        }
        return texts.size() < count;
    });
    return texts;
}

void MixComposer::CheckMixedByAi() {
    if (!aiJudge_ || !mixAi_ || !aiJudge_->Writes() || settled_.empty()) return;
    std::vector<std::vector<std::size_t>> picks;
    const auto texts = MixedSentences(std::min(mixAiCount_, aihelper::kMaxSentences), &picks);
    if (texts.size() < 2) return;
    const std::wstring keys = SettledKeys();
    if (keys.size() > aihelper::kMaxCharacters) return;
    // As the model writes the text: no space after the last English word.
    std::vector<std::wstring> asked;
    for (auto text : texts) {
        while (!text.empty() && text.back() == L' ') text.pop_back();
        asked.push_back(std::move(text));
    }
    // Only the scores: the model's own writings are not offered here. Enter
    // waits for them, as an answer after the text is committed is too late,
    // but only briefly: the application waits with it, and a late answer
    // leaves the sentence as the sentence check chose it. (The evaluation,
    // which waits for every answer, waits for this one too.)
    constexpr std::chrono::milliseconds kEnterWait{500};
    const auto answer = aiWaits_ ? aiJudge_->Convert(keys, asked, mixContext_, false)
                                 : aiJudge_->ConvertWithin(keys, asked, mixContext_, false, kEnterWait);
    if (!answer || answer->scores.size() != asked.size()) return;
    std::size_t best = 0;
    for (std::size_t i = 1; i < asked.size(); ++i) {
        if (mixAiKeepNotation_ && OnlyNotationDiffers(asked[0], asked[i]) && !LanguageDiffers(asked[0], asked[i])) continue;
        if (answer->scores[i] > answer->scores[best]) best = i;
    }
    if (best == 0 || answer->scores[best] - answer->scores[0] <= mixAiMargin_) return;
    const auto options = MixedOptions();
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        auto& chunk = settled_[i];
        if (chunk.marksOnly) continue;
        const auto& option = options[i][picks[best][i]];
        chunk.isEnglish = option.english;
        (option.english ? chunk.english : chunk.japanese) = option.text;
    }
}

void MixComposer::ReadRunAgain() {
    if (!rejudgeSettled_ || committing_ || settled_.empty() || !IsConverted() || ChoseEnglish() ||
        conversionReading_.empty() || phrases_.empty() || phrases_.front().candidates.empty()) {
        return;
    }
    // A chunk already resolved as a whole-input English+Japanese split or slip
    // recovery (e.g. presentationの, scheduleが, Pythonで, fixしたので) must not
    // be re-merged through raw romaji kana conversion with the previous chunk.
    if (WholeChoice() || slipUndone_) return;
    const std::wstring preedit = Preedit();
    if (std::any_of(preedit.begin(), preedit.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        })) {
        return;
    }
    const auto& last = settled_.back();
    if (last.marksOnly || last.locked) return;
    // Allow re-reading when the previous chunk is a lowercase, non-named,
    // romaji-readable English chunk (e.g. "ちょっと mate よ", "due date made に")
    // so CheckMixedSentence can flip it to Japanese as soon as Japanese follows.
    if (last.isEnglish) {
        if (last.named || last.reading.empty() || TypedWithCapitals(last.keys) ||
            LeftoverLetters(ToFullWidthAscii(last.reading)) > 0) {
            return;
        }
    }
    // The chunks before it converted together with it and checked as a
    // sentence, as Japanese mode reads the keys as one (kinou sake: 昨日酒,
    // not 機能 read alone); the chunk being converted stays as its own
    // conversion shows it.
    auto chunk = ChunkAsSettled();
    if (chunk.locked) return;
    chunk.isEnglish = false;
    chunk.japanese = Preedit();
    auto chunks = settled_;
    chunks.push_back(std::move(chunk));
    std::swap(settled_, chunks);
    ConvertJapaneseRuns();
    if (reranker_ && sentenceCheck_) CheckMixedSentence();
    std::swap(settled_, chunks);
    // A chunk the sentence model made Japanese, or English again.
    for (std::size_t k = 0; k < settled_.size(); ++k) {
        auto& kept = settled_[k];
        if (kept.locked || chunks[k].japaneseBySentence == kept.japaneseBySentence) continue;
        kept.japaneseBySentence = chunks[k].japaneseBySentence;
        kept.isEnglish = chunks[k].isEnglish;
        if (!kept.isEnglish && !chunks[k].japanese.empty()) {
            kept.japanese = chunks[k].japanese;
            kept.japaneseChoices = chunks[k].japaneseChoices;
            kept.japaneseWholes = chunks[k].japaneseWholes;
        }
    }
    // The chunk being converted first as the run reads it (memowo
    // doukisuru: 同期する, not 動悸する read alone), where its phrases have
    // that writing; not where a form, a pick or learning put one first.
    if (const auto& run = chunks.back(); !LongKatakana(Preedit()) && !run.isEnglish && !run.japanese.empty()) {
        std::vector<std::size_t> picks;
        const auto match = [&](const auto& self, std::size_t p, std::size_t at) -> bool {
            if (p == phrases_.size()) return at == run.japanese.size();
            const auto& phrase = phrases_[p];
            if (phrase.form || phrase.selected != 0 || phrase.learned) {
                const std::wstring shown = PhraseText(phrase);
                if (run.japanese.compare(at, shown.size(), shown) != 0) return false;
                picks.push_back(0);
                if (self(self, p + 1, at + shown.size())) return true;
                picks.pop_back();
                return false;
            }
            for (std::size_t c = 0; c < phrase.candidates.size(); ++c) {
                const auto& text = phrase.candidates[c].text;
                if (text.empty() || run.japanese.compare(at, text.size(), text) != 0) continue;
                picks.push_back(c);
                if (self(self, p + 1, at + text.size())) return true;
                picks.pop_back();
            }
            return false;
        };
        if (match(match, 0, 0)) {
            for (std::size_t p = 0; p < phrases_.size(); ++p) {
                auto& list = phrases_[p].candidates;
                if (picks[p] > 0) std::rotate(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(picks[p]),
                                              list.begin() + static_cast<std::ptrdiff_t>(picks[p]) + 1);
            }
        }
    }
    // A lone kana is shown as kana until enough is typed after it to tell
    // its word (ha ga itai: 歯が痛い, no ni saku hana: 野に咲く花); with
    // only a particle after it, it stays (i ga: い, not 位 guessed from が).
    constexpr std::size_t kTellsLoneKana = 3;
    std::size_t after = conversionReading_.size();
    for (std::size_t i = settled_.size(); i-- > 0;) {
        auto& before = settled_[i];
        if (before.isEnglish || before.marksOnly) break;
        const std::size_t kana = before.reading.size();
        const bool told = kana >= 2 || after >= kTellsLoneKana;
        after += kana;
        if (before.locked || !told) continue;
        before.japanese = chunks[i].japanese;
        before.japaneseChoices = chunks[i].japaneseChoices;
        before.japaneseWholes = chunks[i].japaneseWholes;
    }
}

void MixComposer::AfterConversion() {
    sentenceChunks_.clear();
    lastRead_.reset();
    // A word English took from Japanese (sake): the word it is first (酒,
    // not 避け read alone).
    if (judged_ && !judged_->english && !judged_->taken.empty() && phrases_.size() == 1) {
        auto& candidates = phrases_.front().candidates;
        const auto at = std::find_if(candidates.begin(), candidates.end(),
                                     [&](const PhraseCandidate& c) { return c.text == judged_->taken; });
        if (at != candidates.end()) {
            std::rotate(candidates.begin(), at, at + 1);
        } else {
            // Not among the phrase's candidates: put in, read the same.
            PhraseCandidate taken{judged_->taken, candidates.empty() ? 0 : candidates.front().cost,
                                  PhraseCandidate::Kind::Dictionary, false};
            candidates.insert(candidates.begin(), std::move(taken));
        }
    }
    ReadRunAgain();
    if (!chunkJudge_ || !sentenceCandidate_ || committing_ || settled_.empty() || !IsConverted() ||
        conversionReading_.empty() || phrases_.empty() || phrases_.front().candidates.empty()) {
        return;
    }
    // The chunk as it shows, settled as Space settles it.
    auto chunk = ChunkAsSettled();
    chunk.isEnglish = ChoseEnglish();
    std::wstring text = Preedit();
    while (!text.empty() && text.back() == L' ') text.pop_back();
    if (!chunk.isEnglish) {
        if (slipUndone_) chunk.locked = true;
        if (std::any_of(text.begin(), text.end(), [](wchar_t c) {
                return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
            })) {
            chunk.locked = true;
        }
    }
    (chunk.isEnglish ? chunk.english : chunk.japanese) = text;
    std::erase(chunk.japaneseChoices, chunk.japanese);
    chunk.japaneseChoices.insert(chunk.japaneseChoices.begin(), chunk.japanese);
    chunk.ownEnglish = chunk.english;
    // The sentence checked again as Enter once checked it: its runs of
    // Japanese converted together, then the sentence model's choice.
    auto chunks = settled_;
    chunks.push_back(std::move(chunk));
    std::swap(settled_, chunks);
    LowerSentenceStarts();
    const std::wstring shown = SettledText();
    ConvertJapaneseRuns();
    if (reranker_ && sentenceCheck_) CheckMixedSentence();
    LowerSentenceStarts();
    const std::wstring checked = SettledText();
    std::swap(settled_, chunks);
    if (checked == shown) return;
    // The last of the list's first page, so Space goes through the chunk's
    // own candidates first.
    PhraseCandidate sentence{checked, 0, PhraseCandidate::Kind::Dictionary, false};
    sentence.reading = conversionReading_;
    sentence.sentence = true;
    auto& candidates = phrases_.front().candidates;
    const std::size_t at = std::min(candidates.size(), std::max<std::size_t>(pageSize_, 2) - 1);
    candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(at), std::move(sentence));
    sentenceChunks_ = std::move(chunks);
}

bool MixComposer::SentenceChosen() const noexcept {
    const auto* whole = WholeChoice();
    return whole && whole->sentence && !sentenceChunks_.empty();
}

void MixComposer::TakeSentence() {
    settled_ = std::move(sentenceChunks_);
    sentenceChunks_.clear();
    // Chosen by the user: Space and Enter leave it as it is.
    for (auto& chunk : settled_) chunk.locked = chunk.picked = true;
    const auto& last = settled_.back();
    const std::wstring text = last.isEnglish ? last.english : last.japanese;
    if (last.isEnglish) {
        context_ = englishContext_;
        spaceAfterEnglish_ = !(!text.empty() && text.back() >= 0x3000);
    } else {
        context_ = ContextAfter(text, 0);
        spaceAfterEnglish_ = false;
        RememberWords(text);
    }
    lastChunkEnglish_ = false;
    SetSentenceStart(EndsSentence(text));
    ClearChunk();
    lastCommit_.reset();
    RecountSentence();
}

std::wstring MixComposer::SettledKeys() const {
    std::wstring keys;
    for (const auto& chunk : settled_) {
        if (!keys.empty() && !chunk.marksOnly) keys.push_back(L' ');
        keys += chunk.typed;
    }
    return keys;
}

std::wstring MixComposer::CommitSentence() {
    // As the chunks were shown when each settled, before Enter judges them again.
    lastShown_ = SettledText();
    // Enter commits the chunks as they were shown, not judged or converted
    // again.
    LowerSentenceStarts();
    if (keepMixed_ > 0) {
        lastMixed_ = MixedSentences(keepMixed_);
        lastMixedKeys_ = SettledKeys();
    }
    std::wstring text = SettledText();
    const bool firstJapanese = !settled_.front().marksOnly && !settled_.front().isEnglish;
    bool lastEnglish = false;
    for (const auto& chunk : settled_) {
        if (!chunk.marksOnly) lastEnglish = chunk.isEnglish;
    }
    const bool japaneseMark = !text.empty() && text.back() >= 0x3000;
    // As a chunk of its own would be: a space after English, taken back
    // when Japanese follows; the space before the sentence taken back when
    // it starts with Japanese.
    if (lastEnglish && !japaneseMark) text.push_back(L' ');
    dropSpaceBefore_ = spaceBeforeSentence_ && firstJapanese;
    spaceAfterEnglish_ = lastEnglish && !japaneseMark;
    settled_.clear();
    spaceBeforeSentence_ = false;
    SetSentenceStart(EndsSentence(text));
    lastCommit_.reset();
    return text;
}

void MixComposer::RecountSentence() {
    englishRun_ = 0;
    englishText_.clear();
    japaneseInSentence_ = false;
    for (const auto& chunk : settled_) {
        if (chunk.marksOnly) continue;
        if (chunk.isEnglish) {
            ++englishRun_;
            englishText_ += chunk.english + L" ";
        } else {
            englishRun_ = 0;
            englishText_.clear();
            japaneseInSentence_ = true;
        }
    }
    LowerSentenceStarts();
}

void MixComposer::RereadWithSlip(std::size_t index) {
    auto& chunk = settled_[index];
    if (!slipAutoApply_ || !keyConverter_ || !converter_ || chunk.keys.empty() ||
        LeftoverLetters(ToFullWidthAscii(chunk.reading)) == 0) {
        return;
    }
    // The marks typed after it go with it, as the chunk's own reading has them.
    std::wstring keys = chunk.keys;
    if (chunk.typed.size() > chunk.keys.size()) keys += chunk.typed.substr(chunk.keys.size());
    SyncConverter();
    const auto words = WordsWithEnglish(index);
    auto conversion = keyConverter_->Convert(keys, chunk.context, words, userDictionary_);
    if (!conversion || conversion->phrases.empty()) return;
    // As the chunk being typed is converted (ComposerConversion): the key
    // lattice's reading, then the likeliest slips weighed against it.
    std::wstring reading = ApplyTypingStyle(std::move(conversion->reading));
    std::vector<PhraseState> phrases;
    std::swap(phrases_, phrases);
    AddPhrases(std::move(conversion->phrases), reading);
    std::swap(phrases_, phrases);
    if (slips_ && table_) {
        const std::wstring preceding =
            RerankerContext() + JoinChunks({settled_.begin(), settled_.begin() + static_cast<std::ptrdiff_t>(index)});
        if (auto fix = BestSlipFix(keys, phrases, chunk.context, words, preceding, nullptr)) {
            phrases = std::move(fix->phrases);
            reading = std::move(fix->reading);
        }
    }
    std::wstring text;
    for (const auto& phrase : phrases) {
        if (phrase.candidates.empty()) return;
        text += PhraseText(phrase);
    }
    // As the keys read before stays a choice.
    std::erase(chunk.japaneseChoices, text);
    chunk.japaneseChoices.insert(chunk.japaneseChoices.begin(), text);
    chunk.japanese = std::move(text);
    chunk.reading = std::move(reading);
}

void MixComposer::JudgeWholeSentence(std::optional<ChunkJudge::Judgement>& current, std::wstring_view currentKeys) {
    if (!chunkJudge_ || settled_.empty()) return;
    std::vector<std::wstring> keys;
    std::vector<std::size_t> at;  // the settled chunk each key is from
    for (std::size_t i = 0; i < settled_.size(); ++i) {
        if (settled_[i].marksOnly) continue;
        keys.push_back(settled_[i].keys);
        at.push_back(i);
    }
    keys.emplace_back(currentKeys);
    // Where a sentence surely starts (not when the app gave no text before).
    std::vector<bool> starts;
    for (const auto k : at) starts.push_back(settled_[k].sentenceStart && sentenceStartSure_);
    starts.push_back(sentenceStart_ && sentenceStartSure_);
    auto whole = chunkJudge_->JudgeSentence(keys, englishCorrection_ ? englishSpelling_ : nullptr, spacelessEnglish_, starts);
    for (std::size_t k = 0; k < whole.size(); ++k) ApplyLearnedLanguage(whole[k], keys[k]);
    // A vowel typed alone stays kana (SetSingleVowelKana) unless an English
    // word other than such a vowel is beside it: i ga itai is い, i think so
    // is I, a i u e o stays kana.
    const auto vowel = [](std::wstring_view typed) {
        return typed.size() == 1 && std::wstring_view(L"aiueo").find(typed[0]) != std::wstring_view::npos;
    };
    const auto englishWord = [&](std::size_t k) { return k < whole.size() && whole[k].english && !vowel(keys[k]); };
    // An English sentence (every chunk English): the chunks taken as
    // Japanese are written as English, and its punctuation stays as typed
    // (to, home, morning.; not と, 褒め, morning。).
    const bool englishSentence =
        std::all_of(whole.begin(), whole.end(), [](const ChunkJudge::Judgement& j) { return j.english; });
    // Off (SetRejudgeSettled): the chunks shown stay as they are shown; only
    // the chunk being converted takes the sentence's judgement.
    const auto takeCurrent = [&] {
        if (current && !TypedWithCapitals(currentKeys) && whole.back().english != current->english &&
            !(SingleVowelKana(currentKeys) && whole.back().english)) {
            current = whole.back();
        }
        RecountSentence();
    };
    if (!rejudgeSettled_) {
        takeCurrent();
        return;
    }
    // No English sentence (any more): each chunk's English as it was taken.
    if (!englishSentence) {
        for (auto& chunk : settled_) {
            if (!chunk.ownEnglish.empty()) chunk.english = chunk.ownEnglish;
        }
    }
    const auto typedMarks = [](const std::wstring& typed) {
        std::size_t end = typed.size();
        while (end > 0 && kTypedMarks.find(typed[end - 1]) != std::wstring_view::npos) --end;
        return typed.substr(end);
    };
    const auto withoutMarks = [](std::wstring text) {
        while (!text.empty() && kWrittenMarks.find(text.back()) != std::wstring_view::npos) text.pop_back();
        return text;
    };
    for (std::size_t k = 0; k < at.size(); ++k) {
        auto& chunk = settled_[at[k]];
        if (chunk.locked) {
            if (englishSentence && chunk.isEnglish) {
                // Typed with a capital (Monda, GtiHub), not picked: a slip
                // is put right in its capitals.
                std::wstring lower = whole[k].written;
                for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
                std::wstring text = withoutMarks(chunk.english);
                if (!chunk.picked && lower != chunk.keys && !whole[k].written.empty()) {
                    text = whole[k].written;
                    if (chunk.typed.size() > 0 && std::iswupper(chunk.typed[0]) && text[0] >= L'a' && text[0] <= L'z') {
                        text[0] = static_cast<wchar_t>(text[0] - L'a' + L'A');
                    }
                }
                chunk.english = text + typedMarks(chunk.typed);
            }
            continue;
        }
        bool english = whole[k].english && !chunk.japaneseBySentence;
        if (english && singleVowelKana_ && vowel(chunk.keys)) english = (k > 0 && englishWord(k - 1)) || englishWord(k + 1);
        if (englishSentence && english) {
            // As English Auto writes it in the sentence (slips put right;
            // i is I wherever it is).
            std::wstring written = withoutMarks(whole[k].written);
            if (written == L"i") written = L"I";
            if (chunk.sentenceStart && !written.empty() && written.front() >= L'a' && written.front() <= L'z') {
                written.front() = static_cast<wchar_t>(written.front() - L'a' + L'A');
            }
            chunk.english = written + typedMarks(chunk.typed);
        }
        const bool flippedToJapanese = chunk.isEnglish && !english;
        chunk.isEnglish = english;
        // As sure as the whole sentence makes it.
        chunk.verdict = whole[k].verdict;
        if (flippedToJapanese) RereadWithSlip(at[k]);
    }
    if (englishSentence) {
        for (auto& chunk : settled_) {
            if (chunk.marksOnly) chunk.english = typedMarks(chunk.typed);
        }
    }
    takeCurrent();
}

}  // namespace tekito::mix
