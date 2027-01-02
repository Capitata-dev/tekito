#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/ComposerShared.h"

// The sentence check: the sentence model (and the AI) reading the sentence to
// choose each phrase.

namespace tekito::japanese {
namespace {

// Detects inconsistent mixing of Arabic digits and Kanji numerals across
// adjacent date/time units (e.g. "8月一日", "八月1日", "2025年四月", "3時十分").
bool HasMixedNumeralDateStyle(std::wstring_view text) noexcept {
    const auto isArabic = [](wchar_t c) noexcept {
        return (c >= L'0' && c <= L'9') || (c >= 0xFF10 && c <= 0xFF19);
    };
    const auto isKanjiNum = [](wchar_t c) noexcept {
        return std::wstring_view(L"〇零一二三四五六七八九十百千").find(c) != std::wstring_view::npos;
    };
    const auto isDateUnit = [](wchar_t c) noexcept {
        return c == L'年' || c == L'月' || c == L'日' || c == L'時' || c == L'分' || c == L'秒';
    };
    const auto unitPair = [](wchar_t prevUnit, wchar_t nextUnit) noexcept {
        return (prevUnit == L'年' && nextUnit == L'月') ||
               (prevUnit == L'月' && nextUnit == L'日') ||
               (prevUnit == L'時' && nextUnit == L'分') ||
               (prevUnit == L'分' && nextUnit == L'秒');
    };
    int prevStyle = 0;  // 1 = Arabic, 2 = Kanji
    wchar_t prevUnit = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        int style = 0;
        std::size_t j = i;
        while (j < text.size() && (isArabic(text[j]) || isKanjiNum(text[j]))) {
            style |= isArabic(text[j]) ? 1 : 2;
            ++j;
        }
        if (j > i && j < text.size() && isDateUnit(text[j])) {
            const wchar_t unit = text[j];
            if (style == 3) return true;
            if (prevStyle != 0 && unitPair(prevUnit, unit) && prevStyle != style) {
                return true;
            }
            prevStyle = style;
            prevUnit = unit;
            i = j + 1;
            continue;
        }
        prevStyle = 0;
        prevUnit = 0;
        ++i;
    }
    return false;
}

// True when `preferred` already writes a date/time/duration counter in Arabic
// digits (e.g. "3日間", "8月1日", "10時間") and `alt` has the exact same
// ForSentenceModel reading (differing only by converting Arabic digits into
// Kanji numerals like "三日間"), while leaving idiomatic compounds such as
// "1人前 -> 一人前" untouched.
bool HasArabicDateTimeCounter(std::wstring_view text) noexcept {
    const auto isArabic = [](wchar_t c) noexcept {
        return (c >= L'0' && c <= L'9') || (c >= 0xFF10 && c <= 0xFF19);
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (!isArabic(text[i])) continue;
        std::size_t j = i;
        while (j < text.size() && isArabic(text[j])) ++j;
        if (j < text.size()) {
            const wchar_t u = text[j];
            if (u == L'年' || u == L'月' || u == L'日' || u == L'時' || u == L'分' || u == L'秒') {
                return true;
            }
        }
        i = j;
    }
    return false;
}

// Detects ungrammatical transitive suru-verb self-objects where the exact same
// 2+ character kanji compound is repeated across を (e.g. "公開を公開している",
// "後悔を後悔している", "確認を確認する"). Zero occurrences across 19k+ gold
// Japanese sentences; directly counters neural LM copy-head repetition bias.
bool HasRedundantSuruSelfObject(std::wstring_view text) noexcept {
    const auto isKanji = [](wchar_t c) noexcept {
        return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF);
    };
    const auto isSuruStem = [](wchar_t c) noexcept {
        return c == L'し' || c == L'す' || c == L'さ' || c == L'せ' || c == L'で';
    };
    for (std::size_t pos = 2; pos + 3 < text.size(); ++pos) {
        if (text[pos] != L'を') continue;
        std::size_t start = pos;
        while (start > 0 && isKanji(text[start - 1])) --start;
        const std::size_t runLen = pos - start;
        if (runLen < 2) continue;
        // Check suffix of the kanji run before を (length 2..runLen) repeating
        // right after を followed by a suru-verb conjugation stem.
        for (std::size_t len = 2; len <= runLen; ++len) {
            if (pos + 1 + len >= text.size()) break;
            if (!isSuruStem(text[pos + 1 + len])) continue;
            if (text.substr(pos - len, len) == text.substr(pos + 1, len)) return true;
        }
    }
    return false;
}

// True when `a` and `b` differ in a span where BOTH sides contain at least
// one kanji character (a genuine kanji homophone choice such as 病院/病因,
// 資料/試料, 開けて/空けて, rather than a kana<->kanji notation toggle like
// こと/事, 丁寧に/ていねいに, or a prefix/suffix truncation).
bool HasTwoSidedKanjiDiff(std::wstring_view a, std::wstring_view b) noexcept {
    const auto isKanji = [](wchar_t c) noexcept {
        return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || c == 0x3005;
    };
    std::size_t pre = 0;
    const std::size_t minLen = std::min(a.size(), b.size());
    while (pre < minLen && a[pre] == b[pre]) ++pre;
    std::size_t suf = 0;
    while (suf < minLen - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;
    const std::wstring_view da = a.substr(pre, a.size() - pre - suf);
    const std::wstring_view db = b.substr(pre, b.size() - pre - suf);
    if (da.empty() || db.empty()) return false;
    const bool ka = std::any_of(da.begin(), da.end(), isKanji);
    const bool kb = std::any_of(db.begin(), db.end(), isKanji);
    return ka && kb;
}

}  // namespace

// A text as the sentence model reads it: its numbers in kanji, as its text
// mostly writes them; digits in either width, with or without commas between
// their groups (4,980: 四千九百八十, not 四,九百八十, which reads worse than
// the kanji the number style does not write).
std::wstring JapaneseComposer::ForSentenceModel(std::wstring text) {
    for (auto& ch : text) {
        if (ch >= 0xFF10 && ch <= 0xFF19) ch = static_cast<wchar_t>(ch - 0xFEE0);
    }
    const auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    for (std::size_t i = 1; i + 1 < text.size();) {
        if ((text[i] == L',' || text[i] == L'\xFF0C') && digit(text[i - 1]) && digit(text[i + 1])) {
            text.erase(i, 1);
        } else {
            ++i;
        }
    }
    return KanaNumberText(text, NumberStyle::Kanji);
}

// English as the sentence model reads it in a Japanese sentence (it reads
// English poorly): the katakana word Japanese writes for it when that is a
// common loanword (hotel: ホテル, so that ホテルに泊まった reads better than
// ホテルに止まった), else それ, which fits anywhere. A name stays それ (Zoom,
// not ズーム), and so does a less common loanword: every loanword in its
// place did worse. The marks after it stay.
std::wstring JapaneseComposer::EnglishForModel(std::wstring_view english, bool named) const {
    // Loanwords pack scores (Loanwords::Spelling): a common loanword is 6.
    constexpr double kCommonLoanword = 6.0;
    std::wstring word;
    std::wstring marks;
    for (const wchar_t c : english) {
        if (std::wstring_view(L".,!?。、！？").find(c) != std::wstring_view::npos) {
            marks.push_back(c);
        } else if (c != L' ') {
            word.push_back(c);
        }
    }
    std::wstring text = L"それ";
    if (loanwords_ && !word.empty() && !named) {
        const auto spellings = loanwords_->ForEnglish(word, 1);
        if (!spellings.empty() && !spellings.front().katakana.empty() && spellings.front().score >= kCommonLoanword) {
            text = spellings.front().katakana;
        }
    }
    return text + marks;
}

bool JapaneseComposer::WaitsForAi() {
    if (!aiWaiting_) return false;
    if (aiShown_.empty()) {
        aiShown_ = Preedit();
        aiKeys_ = Keys(false);
        aiFocus_ = focus_;
    }
    return true;
}

bool JapaneseComposer::AiAnswerCame() const {
    return aiWaiting_ && (!aiJudge_ || !aiJudge_->Asking());
}

bool JapaneseComposer::TakeAiAnswer() {
    if (!aiWaiting_ || (aiJudge_ && aiJudge_->Asking())) return false;
    aiWaiting_ = false;
    const bool same = !aiShown_.empty() && Preedit() == aiShown_ && Keys(false) == aiKeys_ && focus_ == aiFocus_ &&
                      !listOpen_ && pending_.empty();
    aiShown_.clear();
    if (!same) return false;
    const std::wstring before = Preedit();
    // Converted again as before, the AI's answer now there for the asking.
    if (preview_) {
        if (!RebuildLive(true)) return false;
    } else if (IsConverted()) {
        BuildPhrases(true);
    } else {
        return false;
    }
    return Preedit() != before;
}

void JapaneseComposer::CheckSentence(bool typingOn) {
    lastChecked_.clear();
    lastCheckedSentences_ = {};
    if (phrases_.empty() || (!phrases_.front().candidates.empty() && !phrases_.front().candidates.front().reading.empty())) {
        return;  // the whole input read another way (English run in) stays first
    }
    // An organization as it is written, with its ・ (ドン・キホーテで, not ドンキホーテで),
    // over what differs from it only by the dots.
    for (auto& phrase : phrases_) {
        if (phrase.learned || phrase.selected >= phrase.candidates.size() || phrase.candidates[phrase.selected].organization) {
            continue;
        }
        const auto undotted = [](std::wstring text) {
            std::erase(text, L'・');
            return text;
        };
        const std::wstring shown = undotted(phrase.candidates[phrase.selected].text);
        for (std::size_t c = 0; c < phrase.candidates.size(); ++c) {
            const auto& candidate = phrase.candidates[c];
            if (candidate.organization && candidate.text != phrase.candidates[phrase.selected].text &&
                undotted(candidate.text) == shown) {
                phrase.selected = c;
                break;
            }
        }
    }
    // Each phrase's candidates for part of the input only, each text once.
    // Slips undone are left out: finding them for every phrase would take
    // longer than the conversion itself.
    constexpr std::size_t kListed = 20;
    std::vector<std::vector<std::size_t>> lists;
    for (const auto& phrase : phrases_) {
        if (phrase.candidates.empty()) return;
        // Marks typed as marks stay as typed (リック・ルービン: not /).
        const auto reading = std::wstring_view(conversionReading_).substr(
            std::min(phrase.begin, conversionReading_.size()), phrase.length);
        // Between digits (1/2) the check still reads them.
        const std::size_t end = phrase.begin + phrase.length;
        const bool betweenDigits = phrase.begin > 0 && end < conversionReading_.size() &&
                                   IsDigit(conversionReading_[phrase.begin - 1]) && IsDigit(conversionReading_[end]);
        // Marks typed as marks stay as typed (リック・ルービン: not /, and
        // 、。！？ stay in the user's punctuation style instead of multiplying
        // zero-cost ASCII , . ! ? combinations in the sentence check).
        const bool marks = (!reading.empty() && !betweenDigits && std::none_of(reading.begin(), reading.end(), [](wchar_t c) {
                               return (c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30FA) ||
                                      std::iswalnum(c) != 0 || (c >= 0xFF10 && c <= 0xFF5A);
                           })) ||
                           // A dash between digits stays ー (090ー1234ー5678, not ―).
                           (betweenDigits && reading == L"ー");
        // Digits typed stay in the number style (10/21: not 十): only the
        // words around them may read otherwise (6畳 for 6条).
        const bool typedDigits = std::any_of(reading.begin(), reading.end(), IsDigit);
        const auto numerals = [](const std::wstring& text) {
            std::wstring out;
            for (const wchar_t c : text) {
                if (IsDigit(c) || std::wstring_view(L",.，．〇一二三四五六七八九十百千万億兆").find(c) != std::wstring_view::npos) {
                    out += c;
                }
            }
            return out;
        };
        // A number read in kana stays in the number style (3時: not 三時);
        // another word may still read better (ご縁, not 5円).
        const auto& shown = phrase.candidates[phrase.selected < phrase.candidates.size() ? phrase.selected : 0];
        const auto shape = [](const std::wstring& text) {
            std::wstring out;
            for (const wchar_t c : text) {
                const bool numeral = IsDigit(c) || std::wstring_view(L"〇一二三四五六七八九十百千万億兆").find(c) != std::wstring_view::npos;
                if (!numeral) out += c;
                else if (out.empty() || out.back() != L'#') out += L'#';
            }
            return out;
        };
        const std::wstring numberShape = shown.kanaNumber ? shape(shown.text) : std::wstring{};
        std::vector<std::size_t> list;
        for (std::size_t c = 0; c < phrase.candidates.size() && list.size() < kListed; ++c) {
            const auto& candidate = phrase.candidates[c];
            if (!candidate.reading.empty()) continue;
            // Dates, symbols, emoji, and English loanword alternates (access,
            // site/sight/cite offered after アクセス, サイト) are offered in the
            // candidate list as they are, not read as the sentence's Japanese
            // words: including them crowds real Japanese homophones out of the
            // top-K sentence check beam and wastes reranker compute.
            if ((candidate.kind == PhraseCandidate::Kind::Special ||
                 candidate.kind == PhraseCandidate::Kind::English) &&
                c != phrase.selected) {
                continue;
            }
            if (typedDigits && c != phrase.selected &&
                (betweenDigits || numerals(candidate.text) != numerals(shown.text))) {
                continue;
            }
            if (!numberShape.empty() && c != phrase.selected) {
                // The number another way: in kanji (三時), or left as read
                // (く月, に月: the kana the reading starts with, then the rest).
                std::size_t kana = 0;
                while (kana < candidate.text.size() && kana < reading.size() && candidate.text[kana] == reading[kana]) ++kana;
                const bool asRead = kana > 0 && L"#" + shape(candidate.text.substr(kana)) == numberShape;
                // Or the counter kept with something else for the number
                // (苦月, 区月 for 9月); a word of its own (惨事, ご縁) stays.
                const std::wstring counter = numberShape.substr(numberShape.find(L'#') + 1);
                constexpr std::size_t kNumberRead = 3;
                const bool counterKept = numberShape.starts_with(L'#') && !counter.empty() && candidate.text.ends_with(counter) &&
                                         candidate.text.size() <= counter.size() + kNumberRead;
                if (shape(candidate.text) == numberShape || asRead || counterKept) continue;
            }
            const auto normEndMark = [](std::wstring_view s) {
                std::wstring out(s);
                if (!out.empty()) {
                    switch (out.back()) {
                    case L'?': out.back() = L'？'; break;
                    case L'!': out.back() = L'！'; break;
                    case L'.': out.back() = L'。'; break;
                    case L',': out.back() = L'、'; break;
                    default: break;
                    }
                }
                return out;
            };
            const std::wstring candKey = normEndMark(candidate.text);
            const bool seen = std::any_of(list.begin(), list.end(), [&](std::size_t other) {
                return normEndMark(phrase.candidates[other].text) == candKey;
            });
            if (!seen) list.push_back(c);
            // What learning put first stays, and a set phrase (画竜点睛:
            // the check reads its rare kanji as unlikely).
            if (phrase.learned || marks || shown.setPhrase || shown.name) break;
        }
        if (list.empty() || list.front() != phrase.selected) return;
        lists.push_back(std::move(list));
    }
    std::vector<std::vector<std::wstring>> parts;
    std::vector<std::vector<std::int64_t>> deltas;
    for (std::size_t i = 0; i < lists.size(); ++i) {
        auto& texts = parts.emplace_back();
        for (const std::size_t c : lists[i]) texts.push_back(phrases_[i].candidates[c].text);
        if (sentencesByCost_) deltas.push_back(CostDeltas(phrases_[i].candidates, lists[i]));
    }
    std::vector<std::vector<std::array<float, 5>>> signals;
    if (keepFeatures_ || sentenceWeights_.on) {
        for (std::size_t i = 0; i < lists.size(); ++i) {
            auto& each = signals.emplace_back();
            for (const std::size_t c : lists[i]) each.push_back(phrases_[i].candidates[c].signals);
        }
    }
    // Whole texts that break the reading elsewhere (作成 or 作 成) are
    // read alongside: what was meant is often only among them.
    // Not when learning put a phrase's choice first: that stays.
    std::vector<SentenceGuess> guesses;
    const bool learned = std::any_of(phrases_.begin(), phrases_.end(), [](const PhraseState& p) { return p.learned; });
    if (converter_ && wholeSentences_ > 0 && !learned && !typingOn) {
        if (cachedWholeReading_ == conversionReading_ && cachedWholeContext_ == context_ &&
            !cachedWholeSentences_.empty()) {
            guesses = std::move(cachedWholeSentences_);
            cachedWholeReading_.clear();
        } else {
            SyncConverter();
            guesses = converter_->BestSentences(conversionReading_, wholeSentences_, context_, userDictionary_);
        }
    }
    // A name or set phrase that stays in its phrase stays in them too
    // (コカ・コーラ, not コカコーラ).
    std::vector<std::wstring> kept;
    for (const auto& phrase : phrases_) {
        if (phrase.selected >= phrase.candidates.size()) continue;
        const auto& shown = phrase.candidates[phrase.selected];
        if (shown.name || shown.setPhrase) kept.push_back(shown.text);
    }
    std::vector<std::wstring> wholes;
    std::vector<std::int64_t> wholeCosts;
    const std::int64_t baseWholeCost = guesses.empty() ? 0 : guesses.front().cost;
    for (const auto& guess : guesses) {
        const bool keeps = std::all_of(kept.begin(), kept.end(), [&](const std::wstring& text) {
            return guess.text.find(text) != std::wstring::npos;
        });
        if (keeps && InKanjiRange(guess.text)) {
            wholes.push_back(guess.text);
            wholeCosts.push_back(std::max<std::int64_t>(0, guess.cost - baseWholeCost));
        }
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto& checked = lastChecked_.emplace_back();
        checked.reading = conversionReading_.substr(std::min(phrases_[i].begin, conversionReading_.size()), phrases_[i].length);
        checked.read = parts[i];
        for (const auto& candidate : phrases_[i].candidates) checked.all.push_back(candidate.text);
    }
    std::wstring written;
    const auto picks = ReadBest(parts, sentencesByCost_ ? &deltas : nullptr, !typingOn && AiReadsConversions(), &written,
                                wholes, signals, wholeCosts);
    if (!written.empty()) {
        // One of those: its phrases, where they break.
        const auto guess = std::find_if(guesses.begin(), guesses.end(),
                                        [&](const SentenceGuess& g) { return g.text == written; });
        TakeWritten(written, guess != guesses.end() ? std::span<const std::size_t>(guess->breaks)
                                                    : std::span<const std::size_t>());
        SelectStyledNumbers();
        return;
    }
    for (std::size_t i = 0; i < lists.size(); ++i) phrases_[i].selected = lists[i][picks[i]];
    SelectStyledNumbers();
}

void JapaneseComposer::TakeWritten(const std::wstring& text, std::span<const std::size_t> breaks) {
    if (SelectWritten(text)) return;
    // Else the reading split where the text's phrases break, when that
    // makes it.
    if (!breaks.empty() && converter_) {
        SyncConverter();
        auto rebuilt = converter_->Convert(conversionReading_, {}, context_, WordsWithEnglish(), userDictionary_, breaks);
        // Numbers as the number style writes them, as the first conversion's.
        for (auto& phrase : rebuilt) StyleKanaNumbers(phrase.candidates);
        if (!rebuilt.empty()) {
            auto before = std::move(phrases_);
            phrases_.clear();
            AddPhrases(std::move(rebuilt), conversionReading_);
            for (auto& phrase : phrases_) KeepKanjiInRange(phrase);
            if (SelectWritten(text)) {
                focus_ = std::min(focus_, phrases_.size() - 1);
                return;
            }
            phrases_ = std::move(before);
        }
    }
    // Otherwise the whole text, as one choice for all of the input; and
    // its words in the phrases they fall in, first among their candidates,
    // so moving to a phrase to change it keeps the others as written.
    PhraseCandidate whole{text, 0, PhraseCandidate::Kind::Dictionary, false};
    whole.reading = Reading();
    auto& first = phrases_.front();
    first.candidates.insert(first.candidates.begin(), std::move(whole));
    first.selected = 0;
    const auto places = converter_ ? converter_->Align(conversionReading_, text) : std::nullopt;
    if (!places) return;
    // Numbers read in kana are written as the number style says (二十二 or
    // 22), as the converter's are, wherever the writing has one on its own.
    const auto styled = [&](std::size_t from, std::size_t to) {
        std::wstring out;
        std::size_t k = from;
        while (k < to) {
            // The longest run of places from k that writes a number read in kana.
            std::size_t run = k;
            for (std::size_t next = k + 1; next <= to; ++next) {
                const auto [readFrom, textFrom] = (*places)[k];
                const auto [readTo, textTo] = (*places)[next];
                const auto read = std::wstring_view(conversionReading_).substr(readFrom, readTo - readFrom);
                if (std::any_of(read.begin(), read.end(), IsDigit) ||
                    !NumeralDigits(std::wstring_view(text).substr(textFrom, textTo - textFrom))) {
                    break;
                }
                run = next;
            }
            if (run > k) {
                const auto written = std::wstring_view(text).substr((*places)[k].second, (*places)[run].second - (*places)[k].second);
                out += KanaNumberText(*NumeralDigits(written), numberStyle_);
                k = run;
            } else {
                const auto [readFrom, textFrom] = (*places)[k];
                const auto [readTo, textTo] = (*places)[k + 1];
                // A letter, digit or mark written in the other width (Ａ for
                // A, ，for ,) is as the reading has it: the width and
                // punctuation settings made it so; the model knows nothing
                // of them.
                const bool otherWidth = readTo - readFrom == 1 && textTo - textFrom == 1 &&
                                        text[textFrom] != conversionReading_[readFrom] &&
                                        ToHalfWidthAscii(std::wstring(1, text[textFrom])) ==
                                            ToHalfWidthAscii(std::wstring(1, conversionReading_[readFrom]));
                const auto read = std::wstring_view(conversionReading_).substr(readFrom, readTo - readFrom);
                const auto piece = std::wstring_view(text).substr(textFrom, textTo - textFrom);
                // A word that starts with digits for a number read in kana
                // (22人, 100円): the number as the style writes it, the rest as
                // written. Kanji that start like a number (十分, 一緒) stay.
                const auto number = std::none_of(read.begin(), read.end(), IsDigit) &&
                                             std::any_of(piece.begin(), piece.end(), IsDigit)
                                         ? LeadingNumber(piece)
                                         : std::nullopt;
                if (otherWidth) {
                    out += read;
                } else if (number) {
                    out += KanaNumberText(number->first, numberStyle_) + number->second;
                } else {
                    out += piece;
                }
                ++k;
            }
        }
        return out;
    };
    phrases_.front().candidates.front().text = styled(0, places->size() - 1);
    const auto textAt = [&](std::size_t reading) -> std::optional<std::size_t> {
        const auto found = std::find_if(places->begin(), places->end(),
                                        [&](const auto& place) { return place.first == reading; });
        return found == places->end() ? std::nullopt : std::optional<std::size_t>(found->second);
    };
    for (std::size_t i = 0; i < phrases_.size(); ++i) {
        auto& phrase = phrases_[i];
        const auto start = textAt(phrase.begin);
        const auto end = textAt(phrase.begin + phrase.length);
        if (!start || !end || *end <= *start) continue;
        const auto placeOf = [&](std::size_t reading) {
            return static_cast<std::size_t>(std::find_if(places->begin(), places->end(),
                                                         [&](const auto& place) { return place.first == reading; }) -
                                            places->begin());
        };
        std::wstring piece = styled(placeOf(phrase.begin), placeOf(phrase.begin + phrase.length));
        // After the whole text in the first phrase: dropping it shows this.
        const std::size_t at = i == 0 ? 1 : 0;
        auto& candidates = phrase.candidates;
        const auto listed = std::find_if(candidates.begin() + static_cast<std::ptrdiff_t>(at), candidates.end(),
                                         [&](const PhraseCandidate& c) { return c.text == piece && c.reading.empty(); });
        PhraseCandidate word = listed != candidates.end() ? *listed
                                                          : PhraseCandidate{piece, 0, PhraseCandidate::Kind::Dictionary, false};
        if (listed != candidates.end()) candidates.erase(listed);
        candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(at), std::move(word));
        if (i > 0) phrase.selected = 0;
    }
}

bool JapaneseComposer::SelectWritten(const std::wstring& text) {
    // The phrases' own candidates, when they make the text: each phrase
    // keeps its list and can be changed on its own.
    std::vector<std::size_t> choice(phrases_.size(), 0);
    const std::function<bool(std::size_t, std::size_t)> fit = [&](std::size_t phrase, std::size_t at) {
        if (phrase == phrases_.size()) return at == text.size();
        const auto& candidates = phrases_[phrase].candidates;
        for (std::size_t c = 0; c < candidates.size(); ++c) {
            const auto& written = candidates[c].text;
            if (written.empty() || !candidates[c].reading.empty() || text.compare(at, written.size(), written) != 0) {
                continue;
            }
            choice[phrase] = c;
            if (fit(phrase + 1, at + written.size())) return true;
        }
        return false;
    };
    if (!fit(0, 0)) return false;
    for (std::size_t i = 0; i < phrases_.size(); ++i) phrases_[i].selected = choice[i];
    return true;
}

std::vector<std::int64_t> JapaneseComposer::CostDeltas(const std::vector<PhraseCandidate>& candidates,
                                                       const std::vector<std::size_t>& list) {
    // Kana, typed forms, English and the like have no cost of their own:
    // kUncostedDelta over the first. The list's order stays (each at least
    // the one before), as learning and the user's words set it.
    constexpr std::int64_t kUncostedDelta = 3000;
    std::vector<std::int64_t> deltas;
    std::int64_t first = 0;
    for (const std::size_t c : list) {
        const auto& candidate = candidates[c];
        const bool costed = candidate.kind == PhraseCandidate::Kind::Dictionary && candidate.cost > 0 &&
                            candidate.cost < (std::int64_t{1} << 30);
        if (deltas.empty()) {
            first = costed ? candidate.cost : 0;
            deltas.push_back(0);
            continue;
        }
        const std::int64_t delta = costed ? candidate.cost - first : kUncostedDelta;
        deltas.push_back(std::max(delta, deltas.back()));
    }
    return deltas;
}

std::vector<std::size_t> JapaneseComposer::ReadBest(const std::vector<std::vector<std::wstring>>& parts,
                                                    const std::vector<std::vector<std::int64_t>>* deltas, bool ai,
                                                    std::wstring* written, std::span<const std::wstring> wholes,
                                                    std::span<const std::vector<std::array<float, 5>>> signals,
                                                    std::span<const std::int64_t> wholeCosts) const {
    std::vector<std::size_t> keep(parts.size(), 0);
    std::vector<std::size_t> sizes;
    for (const auto& part : parts) {
        if (part.empty()) return keep;
        sizes.push_back(part.size());
    }
    const AiJudge* judge = ai ? aiJudge_ : nullptr;
    // The sentences by the sum of their choices' ranks, each text once.
    std::vector<std::wstring> sentences;
    std::vector<std::vector<std::size_t>> picked;
    ForPicksByRank(sizes, [&](const std::vector<std::size_t>& picks) {
        std::wstring text;
        for (std::size_t i = 0; i < parts.size(); ++i) text += parts[i][picks[i]];
        if (std::find(sentences.begin(), sentences.end(), text) == sentences.end()) {
            sentences.push_back(std::move(text));
            picked.push_back(picks);
        }
        return sentences.size() < std::max(reranker_->Top(), judge ? judge->Top() : 0);
    }, deltas);
    // In longer multi-phrase sentences, low-cost notation toggles or noisy
    // homophones in early phrases can crowd out single-phrase content
    // homophones (e.g. doukun-iji verbs and compound nouns) in other phrases.
    // Ensure each phrase's best uncovered single-phrase alternates (especially
    // kanji-bearing homophones up to rank 12, capped per phrase for fairness)
    // also enter the v2 tree-batched reranker pool so pass-1, pass-2
    // recombination, and Tier-1 SpanReranker can see them.
    if (reranker_->FormatVersion() >= 2 && parts.size() >= 2) {
        const std::size_t kExtraSingleCap = (!sentences.empty() && sentences[0].size() > 28) ? 10u : 16u;
        constexpr std::size_t kPerPhraseCap = 4;
        constexpr std::size_t kKanaMaxPick = 3;
        constexpr std::size_t kKanjiMaxPick = 8;
        constexpr std::int64_t kMaxExtraDelta = 5000;
        const auto hasKanji = [](std::wstring_view s) noexcept {
            for (const wchar_t c : s) {
                if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || c == 0x3005) return true;
            }
            return false;
        };
        const auto extractKanji = [](std::wstring_view s) {
            std::wstring out;
            for (const wchar_t c : s) {
                if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || c == 0x3005) out.push_back(c);
            }
            return out;
        };
        struct SingleEdit {
            std::int64_t delta;
            std::size_t phrase;
            std::size_t pick;
            bool distinctKanji;
        };
        std::vector<SingleEdit> singles;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const bool baseKanji = hasKanji(parts[i][0]);
            const std::wstring baseKanjiStr = baseKanji ? extractKanji(parts[i][0]) : std::wstring{};
            const std::size_t maxPick = std::min<std::size_t>(parts[i].size(), kKanjiMaxPick);
            for (std::size_t p = 1; p < maxPick; ++p) {
                // Beyond rank 2, reserve extra single-phrase slots for genuine
                // kanji-bearing homophones rather than pure-kana fallbacks.
                const bool candKanji = hasKanji(parts[i][p]);
                if (p >= kKanaMaxPick && baseKanji && !candKanji) continue;
                const std::int64_t d = deltas ? (*deltas)[i][p] : static_cast<std::int64_t>(1000 * p);
                const bool distinct = baseKanji && candKanji && extractKanji(parts[i][p]) != baseKanjiStr;
                if (d <= kMaxExtraDelta) singles.push_back({d, i, p, distinct});
            }
        }
        std::stable_sort(singles.begin(), singles.end(), [](const SingleEdit& a, const SingleEdit& b) {
            if (a.distinctKanji != b.distinctKanji) return a.distinctKanji;
            return a.delta < b.delta;
        });
        std::vector<std::size_t> perPhraseAdded(parts.size(), 0);
        std::size_t extraAdded = 0;
        for (const auto& se : singles) {
            if (extraAdded >= kExtraSingleCap) break;
            if (perPhraseAdded[se.phrase] >= kPerPhraseCap) continue;
            std::vector<std::size_t> picks(parts.size(), 0);
            picks[se.phrase] = se.pick;
            std::wstring text;
            for (std::size_t i = 0; i < parts.size(); ++i) text += parts[i][picks[i]];
            if (std::find(sentences.begin(), sentences.end(), text) == sentences.end()) {
                sentences.push_back(std::move(text));
                picked.push_back(std::move(picks));
                ++perPhraseAdded[se.phrase];
                ++extraAdded;
            }
        }
        // Same-stem repeated-homophone pairing: when the exact same 2+-kanji
        // word appears in two phrases (e.g. 音量...音量 or 講師...講師) and
        // both phrases offer the same alternative 2+-kanji homophone (e.g.
        // 怨霊...怨霊), add a joint candidate swapping both together.
        std::vector<std::wstring> baseK(parts.size());
        for (std::size_t i = 0; i < parts.size(); ++i) baseK[i] = extractKanji(parts[i][0]);
        std::size_t pairedAdded = 0;
        for (std::size_t i = 0; i < parts.size() && pairedAdded < 2; ++i) {
            if (baseK[i].size() < 2) continue;
            for (std::size_t j = i + 1; j < parts.size() && pairedAdded < 2; ++j) {
                if (baseK[j] != baseK[i]) continue;
                const std::size_t maxPi = std::min<std::size_t>(parts[i].size(), 5);
                const std::size_t maxPj = std::min<std::size_t>(parts[j].size(), 5);
                for (std::size_t pi = 1; pi < maxPi && pairedAdded < 2; ++pi) {
                    const std::wstring ki = extractKanji(parts[i][pi]);
                    if (ki.size() < 2 || ki == baseK[i]) continue;
                    for (std::size_t pj = 1; pj < maxPj && pairedAdded < 2; ++pj) {
                        if (extractKanji(parts[j][pj]) != ki) continue;
                        std::vector<std::size_t> picks(parts.size(), 0);
                        picks[i] = pi;
                        picks[j] = pj;
                        std::wstring text;
                        for (std::size_t k = 0; k < parts.size(); ++k) text += parts[k][picks[k]];
                        if (std::find(sentences.begin(), sentences.end(), text) == sentences.end()) {
                            sentences.push_back(std::move(text));
                            picked.push_back(std::move(picks));
                            ++pairedAdded;
                        }
                        break;
                    }
                }
            }
        }
    }
    // With the costs and an AI model: the first by rank too, those the
    // costs left out after them, for the AI alone (it more often finds what
    // was meant among both).
    std::size_t byCost = sentences.size();
    const auto among = [](const auto& texts, std::size_t from, std::size_t to, const std::wstring& text) {
        return std::find(texts.begin() + static_cast<std::ptrdiff_t>(from),
                         texts.begin() + static_cast<std::ptrdiff_t>(to), text) != texts.begin() + static_cast<std::ptrdiff_t>(to);
    };
    if (deltas && judge) {
        // Not one of the whole texts: those stay where the sentence check reads them.
        std::vector<std::wstring> ranked;
        ForPicksByRank(sizes, [&](const std::vector<std::size_t>& picks) {
            std::wstring text;
            for (std::size_t i = 0; i < parts.size(); ++i) text += parts[i][picks[i]];
            if (among(ranked, 0, ranked.size(), text)) return true;
            ranked.push_back(text);
            const bool whole = written && std::find(wholes.begin(), wholes.end(), text) != wholes.end();
            if (!whole && !among(sentences, 0, sentences.size(), text)) {
                sentences.push_back(std::move(text));
                picked.push_back(picks);
            }
            return ranked.size() < judge->Top();
        });
    }
    // Then the whole texts read with other phrase breaks, taken as written.
    std::size_t combined = sentences.size();
    std::vector<std::int64_t> keptWholeCosts;
    for (std::size_t w = 0; w < wholes.size(); ++w) {
        const auto& whole = wholes[w];
        if (written && !among(sentences, 0, byCost, whole) && !among(sentences, combined, sentences.size(), whole)) {
            sentences.push_back(whole);
            keptWholeCosts.push_back(w < wholeCosts.size() ? wholeCosts[w] : 0);
        }
    }
    // Numbers are read by the sentence model in kanji, as its text mostly
    // writes them (2時間 read as 二時間, not beaten by 似時間).
    auto read = sentences;
    for (auto& text : read) text = ForSentenceModel(std::move(text));
    // The sentence check reads those by cost and the whole ones.
    std::vector<std::wstring> checked(read.begin(), read.begin() + static_cast<std::ptrdiff_t>(byCost));
    checked.insert(checked.end(), read.begin() + static_cast<std::ptrdiff_t>(combined), read.end());
    // A conversion's sentences (with what its phrases' candidates say) by
    // the learned weights; others by the sentence model and the prior.
    const SentenceWeights activeWeights = EffectiveSentenceWeights();
    const bool weighed = activeWeights.on && !signals.empty();
    std::vector<std::pair<double, double>> scored;
    std::size_t chosen = reranker_->Choose(checked, byCost, wholePenalty_, RerankerContext(),
                                           keepFeatures_ || weighed ? &scored : nullptr, &rerankerMemory_);
    if (!weighed && !checked.empty()) {
        const auto textAt = [&](std::size_t idx) -> const std::wstring& {
            return idx < byCost ? sentences[idx] : sentences[combined + idx - byCost];
        };
        if (chosen < checked.size() && HasRedundantSuruSelfObject(textAt(chosen))) {
            std::vector<std::pair<double, double>> unweighedScores;
            if (scored.empty()) {
                (void)reranker_->Choose(checked, byCost, wholePenalty_, RerankerContext(), &unweighedScores,
                                        &rerankerMemory_);
            }
            const auto& sc = scored.empty() ? unweighedScores : scored;
            if (sc.size() == checked.size()) {
                double bestS = -std::numeric_limits<double>::infinity();
                std::size_t bestIdx = chosen;
                for (std::size_t k = 0; k < checked.size(); ++k) {
                    if (HasRedundantSuruSelfObject(textAt(k))) continue;
                    const double s = sc[k].first + sc[k].second;
                    if (s > bestS) {
                        bestS = s;
                        bestIdx = k;
                    }
                }
                chosen = bestIdx;
            }
        }
    }
    if (!weighed && chosen != 0 && chosen < checked.size()) {
        const auto& pick = chosen < byCost ? sentences[chosen] : sentences[combined + chosen - byCost];
        if (KeepsTopic(sentences[0], pick)) chosen = 0;
    }
    lastCheckedSentences_.shown.assign(sentences.begin(), sentences.begin() + static_cast<std::ptrdiff_t>(byCost));
    lastCheckedSentences_.shown.insert(lastCheckedSentences_.shown.end(), sentences.begin() + static_cast<std::ptrdiff_t>(combined),
                                       sentences.end());
    lastCheckedSentences_.reading = conversionReading_;
    lastCheckedSentences_.read = checked;
    lastCheckedSentences_.scores.clear();
    if (scored.size() == checked.size()) {
        for (const auto& [model, prior] : scored) lastCheckedSentences_.scores.push_back(static_cast<float>(model));
    }
    lastCheckedSentences_.ranked = byCost;
    lastCheckedSentences_.chosen = chosen;
    lastCheckedSentences_.serial = ++checks_;
    lastCheckedSentences_.features.clear();
    if ((keepFeatures_ || weighed) && scored.size() == checked.size()) {
        auto& features = lastCheckedSentences_.features;
        features.assign(checked.size(), {});
        for (std::size_t k = 0; k < checked.size(); ++k) {
            auto& f = features[k];
            if (k < scored.size()) {
                f[kFeatureModel] = static_cast<float>(scored[k].first);
                f[kFeaturePrior] = static_cast<float>(scored[k].second);
            }
            const bool whole = k >= byCost;
            const auto& text = whole ? sentences[combined + k - byCost] : sentences[k];
            f[kFeatureWhole] = whole ? 1.0f : 0.0f;
            f[kFeatureRank] = whole ? -1.0f : static_cast<float>(k);
            f[kFeatureLength] = static_cast<float>(sentences[0].size());
            if (k > 0 && KeepsTopic(sentences[0], text)) f[kFeatureKeepsTopic] = 1.0f;
            if (whole) {
                if (reranker_->FormatVersion() >= 2) {
                    const std::size_t wi = k - byCost;
                    if (wi < keptWholeCosts.size()) {
                        f[kFeatureCost] = static_cast<float>(static_cast<double>(keptWholeCosts[wi]) / 1000.0);
                    }
                }
                continue;
            }
            double cost = 0.0;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const std::size_t pick = picked[k][i];
                if (pick == 0) continue;
                f[kFeatureChanged] += 1.0f;
                if (deltas) cost += static_cast<double>((*deltas)[i][pick]);
                if (i < signals.size() && pick < signals[i].size()) {
                    for (std::size_t s = 0; s < 5; ++s) f[kFeatureSignals + s] += signals[i][pick][s] - signals[i][0][s];
                }
            }
            f[kFeatureCost] = static_cast<float>(cost / 1000.0);
        }
        if (weighed) {
            const auto& w = activeWeights;
            const auto sum = [&](const std::array<float, kSentenceFeatures>& f) {
                // Each weighed feature in float, as the weights were fitted;
                // the sum of the signals in double.
                const float base = w.model * f[kFeatureModel] + w.prior * f[kFeaturePrior] +
                                   w.whole * f[kFeatureWhole] + w.cost * std::clamp(f[kFeatureCost], 0.0f, 10.0f) +
                                   w.changed * f[kFeatureChanged] + w.keepsTopic * f[kFeatureKeepsTopic];
                double total = base;
                for (std::size_t s = 0; s < 5; ++s) {
                    const float signal = w.signals[s] * f[kFeatureSignals + s];
                    total += signal;
                }
                return total;
            };
            const double first = sum(features[0]);
            double best = first + w.margin;
            chosen = 0;
            for (std::size_t k = 1; k < features.size(); ++k) {
                if (const double total = sum(features[k]); total > best) {
                    best = total;
                    chosen = k;
                }
            }
            // Second-pass recombination: when multiple distinct phrases have
            // competitive single-phrase edits, score their joint combinations
            // (reusing the cached KV prefix trie) so mutually reinforcing
            // multi-homophone fixes enter both Tier-0 and Tier-1.
            if (reranker_->FormatVersion() >= 2 && byCost > 1 && parts.size() >= 2 && reranker_->IsOpen() &&
                reranker_->Top() >= 2) {
                constexpr double kMinSecondaryGain = -1.5;
                constexpr double kMinPrimaryGain = -0.3;
                struct PhraseWin {
                    std::size_t phrase{0};
                    std::size_t pick{0};
                    double gain{-std::numeric_limits<double>::infinity()};
                };
                std::vector<PhraseWin> byPhrase(parts.size());
                for (std::size_t k = 1; k < byCost && k < features.size(); ++k) {
                    if (features[k][kFeatureChanged] != 1.0f) continue;
                    const double gain = sum(features[k]) - first;
                    if (gain <= kMinSecondaryGain) continue;
                    for (std::size_t i = 0; i < parts.size(); ++i) {
                        if (picked[k][i] != 0) {
                            if (gain > byPhrase[i].gain) byPhrase[i] = {i, picked[k][i], gain};
                            break;
                        }
                    }
                }
                std::vector<PhraseWin> wins;
                for (const auto& pw : byPhrase) {
                    if (pw.gain > kMinSecondaryGain) wins.push_back(pw);
                }
                std::sort(wins.begin(), wins.end(),
                          [](const PhraseWin& a, const PhraseWin& b) { return a.gain > b.gain; });
                if (wins.size() >= 2 && wins[0].gain > kMinPrimaryGain) {
                    if (wins.size() > 4) wins.resize(4);
                    std::vector<std::vector<std::size_t>> extraPicks;
                    std::vector<std::wstring> extraTexts;
                    auto addCombo = [&](const std::vector<std::size_t>& idxs) {
                        std::vector<std::size_t> comb(parts.size(), 0);
                        for (const std::size_t wi : idxs) comb[wins[wi].phrase] = wins[wi].pick;
                        std::wstring text;
                        for (std::size_t i = 0; i < parts.size(); ++i) text += parts[i][comb[i]];
                        if (among(sentences, 0, byCost, text) || among(extraTexts, 0, extraTexts.size(), text)) return;
                        extraPicks.push_back(std::move(comb));
                        extraTexts.push_back(std::move(text));
                    };
                    // All pairs with the strongest phrase edit, plus greedy 3/4-way prefixes.
                    for (std::size_t j = 1; j < wins.size(); ++j) addCombo({0, j});
                    for (std::size_t m = 3; m <= wins.size(); ++m) {
                        std::vector<std::size_t> idxs(m);
                        for (std::size_t j = 0; j < m; ++j) idxs[j] = j;
                        addCombo(idxs);
                    }
                    const std::size_t maxExtra = std::min<std::size_t>(4, reranker_->Top() - 1);
                    if (extraTexts.size() > maxExtra) {
                        extraTexts.resize(maxExtra);
                        extraPicks.resize(maxExtra);
                    }
                    if (!extraTexts.empty()) {
                        std::vector<std::wstring> evalRead;
                        evalRead.reserve(1 + extraTexts.size());
                        evalRead.push_back(read[0]);
                        for (const auto& t : extraTexts) evalRead.push_back(ForSentenceModel(t));
                        std::vector<std::pair<double, double>> extraScored;
                        (void)reranker_->Choose(evalRead, evalRead.size(), wholePenalty_, RerankerContext(),
                                                &extraScored, &rerankerMemory_);
                        if (extraScored.size() == evalRead.size()) {
                            struct ExtraCand {
                                std::size_t idx{0};
                                double total{-std::numeric_limits<double>::infinity()};
                                std::array<float, kSentenceFeatures> feat{};
                            };
                            std::vector<ExtraCand> extras;
                            extras.reserve(extraTexts.size());
                            for (std::size_t e = 0; e < extraTexts.size(); ++e) {
                                std::array<float, kSentenceFeatures> ef{};
                                ef[kFeatureModel] = features[0][kFeatureModel] +
                                                    static_cast<float>(extraScored[e + 1].first - extraScored[0].first);
                                ef[kFeaturePrior] = features[byCost - 1][kFeaturePrior];
                                ef[kFeatureWhole] = 0.0f;
                                ef[kFeatureRank] = static_cast<float>(byCost + e);
                                ef[kFeatureLength] = static_cast<float>(sentences[0].size());
                                if (KeepsTopic(sentences[0], extraTexts[e])) ef[kFeatureKeepsTopic] = 1.0f;
                                double cost = 0.0;
                                for (std::size_t i = 0; i < parts.size(); ++i) {
                                    const std::size_t pick = extraPicks[e][i];
                                    if (pick == 0) continue;
                                    ef[kFeatureChanged] += 1.0f;
                                    if (deltas) cost += static_cast<double>((*deltas)[i][pick]);
                                    if (i < signals.size() && pick < signals[i].size()) {
                                        for (std::size_t s = 0; s < 5; ++s) {
                                            ef[kFeatureSignals + s] += signals[i][pick][s] - signals[i][0][s];
                                        }
                                    }
                                }
                                ef[kFeatureCost] = static_cast<float>(cost / 1000.0);
                                extras.push_back({e, sum(ef), ef});
                            }
                            std::stable_sort(extras.begin(), extras.end(),
                                             [](const ExtraCand& a, const ExtraCand& b) { return a.total > b.total; });
                            const bool hasSpan = ai && spanReranker_ && spanReranker_->IsOpen();
                            const double spanKeepFloor =
                                hasSpan ? (best - static_cast<double>(spanReranker_->CandidateScoreCap()))
                                        : std::numeric_limits<double>::infinity();
                            std::size_t inserted = 0;
                            for (const auto& ec : extras) {
                                const bool beatsTier0 = ec.total > best;
                                const bool keepForSpan = hasSpan && inserted < 2 && ec.total >= spanKeepFloor;
                                if (!beatsTier0 && !keepForSpan) break;
                                const std::size_t insertAt = byCost;
                                sentences.insert(sentences.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                                 extraTexts[ec.idx]);
                                picked.insert(picked.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                              extraPicks[ec.idx]);
                                lastCheckedSentences_.shown.insert(
                                    lastCheckedSentences_.shown.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                    extraTexts[ec.idx]);
                                lastCheckedSentences_.read.insert(
                                    lastCheckedSentences_.read.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                    evalRead[ec.idx + 1]);
                                if (lastCheckedSentences_.scores.size() == features.size()) {
                                    lastCheckedSentences_.scores.insert(
                                        lastCheckedSentences_.scores.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                        static_cast<float>(ec.total));
                                }
                                features.insert(features.begin() + static_cast<std::ptrdiff_t>(insertAt), ec.feat);
                                ++byCost;
                                ++combined;
                                lastCheckedSentences_.ranked = byCost;
                                if (beatsTier0) {
                                    best = ec.total;
                                    chosen = insertAt;
                                } else if (chosen >= insertAt) {
                                    ++chosen;
                                }
                                ++inserted;
                            }
                        }
                    }
                }
            }
            // Post-Tier-0 neighborhood: when Tier-0 already overturned Viterbi's
            // top-0 sentence (e.g. fixing phrase A from 3歳 -> 山菜 or 解消 -> 改称),
            // probe uncovered 1-phrase kanji homophone edits around Tier-0's
            // winner so mutually-dependent multi-phrase fixes (山菜を採った,
            // 保健科に改称, 高官…議政官, 有性世代) reach both Tier-0 and 70M.
            if (reranker_->FormatVersion() >= 2 && chosen > 0 && chosen < byCost && parts.size() >= 2 &&
                reranker_->IsOpen() && reranker_->Top() >= 2) {
                constexpr std::size_t kNeighCap = 8;
                constexpr std::size_t kNeighMaxPick = 10;
                constexpr std::int64_t kNeighMaxDelta = 5000;
                const auto hasKanji = [](std::wstring_view s) noexcept {
                    for (const wchar_t c : s) {
                        if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || c == 0x3005) return true;
                    }
                    return false;
                };
                const auto basePick = picked[chosen];
                struct NeighEdit {
                    std::int64_t delta;
                    std::size_t phrase;
                    std::size_t pick;
                };
                std::vector<NeighEdit> neigh;
                for (std::size_t i = 0; i < parts.size(); ++i) {
                    if (basePick[i] != 0) continue;
                    const bool baseKanji = hasKanji(parts[i][0]);
                    const std::size_t maxP = std::min<std::size_t>(parts[i].size(), kNeighMaxPick);
                    for (std::size_t p = 1; p < maxP; ++p) {
                        if (baseKanji && !hasKanji(parts[i][p])) continue;
                        const std::int64_t d = deltas ? (*deltas)[i][p] : static_cast<std::int64_t>(1000 * p);
                        if (d <= kNeighMaxDelta) neigh.push_back({d, i, p});
                    }
                }
                std::stable_sort(neigh.begin(), neigh.end(),
                                 [](const NeighEdit& a, const NeighEdit& b) { return a.delta < b.delta; });
                std::vector<std::vector<std::size_t>> nPicks;
                std::vector<std::wstring> nTexts;
                for (const auto& ne : neigh) {
                    if (nTexts.size() >= kNeighCap) break;
                    auto comb = basePick;
                    comb[ne.phrase] = ne.pick;
                    std::wstring text;
                    for (std::size_t i = 0; i < parts.size(); ++i) text += parts[i][comb[i]];
                    if (among(sentences, 0, byCost, text) || among(nTexts, 0, nTexts.size(), text)) continue;
                    nPicks.push_back(std::move(comb));
                    nTexts.push_back(std::move(text));
                }
                if (!nTexts.empty()) {
                    std::vector<std::wstring> evalRead;
                    evalRead.reserve(1 + nTexts.size());
                    evalRead.push_back(read[0]);
                    for (const auto& t : nTexts) evalRead.push_back(ForSentenceModel(t));
                    std::vector<std::pair<double, double>> nScored;
                    (void)reranker_->Choose(evalRead, evalRead.size(), wholePenalty_, RerankerContext(),
                                            &nScored, &rerankerMemory_);
                    if (nScored.size() == evalRead.size()) {
                        struct NeighCand {
                            std::size_t idx{0};
                            double total{-std::numeric_limits<double>::infinity()};
                            std::array<float, kSentenceFeatures> feat{};
                        };
                        std::vector<NeighCand> cands;
                        cands.reserve(nTexts.size());
                        for (std::size_t e = 0; e < nTexts.size(); ++e) {
                            std::array<float, kSentenceFeatures> ef{};
                            ef[kFeatureModel] = features[0][kFeatureModel] +
                                                static_cast<float>(nScored[e + 1].first - nScored[0].first);
                            ef[kFeaturePrior] = features[byCost - 1][kFeaturePrior];
                            ef[kFeatureWhole] = 0.0f;
                            ef[kFeatureRank] = static_cast<float>(byCost + e);
                            ef[kFeatureLength] = static_cast<float>(sentences[0].size());
                            if (KeepsTopic(sentences[0], nTexts[e])) ef[kFeatureKeepsTopic] = 1.0f;
                            double cost = 0.0;
                            for (std::size_t i = 0; i < parts.size(); ++i) {
                                const std::size_t pick = nPicks[e][i];
                                if (pick == 0) continue;
                                ef[kFeatureChanged] += 1.0f;
                                if (deltas) cost += static_cast<double>((*deltas)[i][pick]);
                                if (i < signals.size() && pick < signals[i].size()) {
                                    for (std::size_t s = 0; s < 5; ++s) {
                                        ef[kFeatureSignals + s] += signals[i][pick][s] - signals[i][0][s];
                                    }
                                }
                            }
                            ef[kFeatureCost] = static_cast<float>(cost / 1000.0);
                            cands.push_back({e, sum(ef), ef});
                        }
                        std::stable_sort(cands.begin(), cands.end(),
                                         [](const NeighCand& a, const NeighCand& b) { return a.total > b.total; });
                        const bool hasSpan = ai && spanReranker_ && spanReranker_->IsOpen();
                        const double spanKeepFloor =
                            hasSpan ? (best - static_cast<double>(spanReranker_->CandidateScoreCap()))
                                    : std::numeric_limits<double>::infinity();
                        std::size_t inserted = 0;
                        for (const auto& nc : cands) {
                            const bool beatsTier0 = nc.total > best;
                            const bool keepForSpan = hasSpan && inserted < 3 && nc.total >= spanKeepFloor;
                            if (!beatsTier0 && !keepForSpan) break;
                            const std::size_t insertAt = byCost;
                            sentences.insert(sentences.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                             nTexts[nc.idx]);
                            picked.insert(picked.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                          nPicks[nc.idx]);
                            lastCheckedSentences_.shown.insert(
                                lastCheckedSentences_.shown.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                nTexts[nc.idx]);
                            lastCheckedSentences_.read.insert(
                                lastCheckedSentences_.read.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                evalRead[nc.idx + 1]);
                            if (lastCheckedSentences_.scores.size() == features.size()) {
                                lastCheckedSentences_.scores.insert(
                                    lastCheckedSentences_.scores.begin() + static_cast<std::ptrdiff_t>(insertAt),
                                    static_cast<float>(nc.total));
                            }
                            features.insert(features.begin() + static_cast<std::ptrdiff_t>(insertAt), nc.feat);
                            ++byCost;
                            ++combined;
                            lastCheckedSentences_.ranked = byCost;
                            if (beatsTier0) {
                                best = nc.total;
                                chosen = insertAt;
                            } else if (chosen >= insertAt) {
                                ++chosen;
                            }
                            ++inserted;
                        }
                    }
                }
            }
            // The scores the chunk candidates are measured by: what the
            // check chose by.
            const bool baseHasMixedDate = !lastCheckedSentences_.shown.empty() &&
                                          HasMixedNumeralDateStyle(lastCheckedSentences_.shown[0]);
            const bool anyNonRedundantSuru =
                std::any_of(lastCheckedSentences_.shown.begin(), lastCheckedSentences_.shown.end(),
                            [](const std::wstring& s) { return !HasRedundantSuruSelfObject(s); });
            std::vector<double> tier0Scores(features.size(), 0.0);
            double top1 = -std::numeric_limits<double>::infinity();
            double top2 = -std::numeric_limits<double>::infinity();
            for (std::size_t k = 0; k < features.size(); ++k) {
                double s = sum(features[k]);
                if (!baseHasMixedDate && k < lastCheckedSentences_.shown.size() &&
                    HasMixedNumeralDateStyle(lastCheckedSentences_.shown[k])) {
                    s -= 6.0;
                }
                if (anyNonRedundantSuru && k < lastCheckedSentences_.shown.size() &&
                    HasRedundantSuruSelfObject(lastCheckedSentences_.shown[k])) {
                    s -= 6.0;
                }
                tier0Scores[k] = s;
                if (s > top1) {
                    top2 = top1;
                    top1 = s;
                } else if (s > top2) {
                    top2 = s;
                }
            }
            // Re-evaluate Tier-0 winner after structural penalties (e.g. when
            // candidate 0 itself had a redundant XをXしている self-object).
            if (anyNonRedundantSuru && !lastCheckedSentences_.shown.empty() &&
                HasRedundantSuruSelfObject(lastCheckedSentences_.shown[0])) {
                double adjBest = tier0Scores[0] + w.margin;
                chosen = 0;
                for (std::size_t k = 1; k < features.size(); ++k) {
                    if (tier0Scores[k] > adjBest) {
                        adjBest = tier0Scores[k];
                        chosen = k;
                    }
                }
            }
            // Tier-1 contextual span reranker cascade: invoked when Tier-0's
            // top-2 margin is below the escalation gate, OR when preceding
            // context is present and a competitive alternate has a stronger
            // (or near-tied) pure contextual LM score hidden behind static
            // dictionary frequency cost (e.g. 変更 vs 偏向, 対象 vs 対称).
            if (ai && spanReranker_ && spanReranker_->IsOpen() && features.size() >= 2 &&
                lastCheckedSentences_.shown.size() == features.size()) {
                const std::size_t maxSpanCands = std::max<std::size_t>(2, spanReranker_->MaxCandidates());
                const double spanScoreCap = static_cast<double>(spanReranker_->CandidateScoreCap());
                std::vector<std::size_t> order(features.size());
                for (std::size_t k = 0; k < features.size(); ++k) order[k] = k;
                std::stable_sort(order.begin(), order.end(),
                                 [&](std::size_t a, std::size_t b) { return tier0Scores[a] > tier0Scores[b]; });
                const double bestTier0 = tier0Scores[order[0]];
                bool baseEscalate = (top1 - top2) < static_cast<double>(spanReranker_->EscalateMargin());
                if (!baseEscalate) {
                    const bool noCtx = RerankerContext().empty();
                    const float topLm = features[order[0]][kFeatureModel];
                    const float lmFloor = noCtx ? (topLm + 1.2f) : (topLm - 0.4f);
                    const auto extractKanji = [](std::wstring_view s) {
                        std::wstring out;
                        for (const wchar_t c : s) {
                            if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || c == 0x3005) {
                                out.push_back(c);
                            }
                        }
                        return out;
                    };
                    const std::wstring topKanji = noCtx ? extractKanji(lastCheckedSentences_.shown[order[0]]) : std::wstring{};
                    for (std::size_t i = 1; i < order.size() && i < maxSpanCands + 2; ++i) {
                        const std::size_t candIdx = order[i];
                        if (bestTier0 - tier0Scores[candIdx] > spanScoreCap) break;
                        if (features[candIdx][kFeatureModel] >= lmFloor) {
                            if (noCtx && extractKanji(lastCheckedSentences_.shown[candIdx]) == topKanji) continue;
                            baseEscalate = true;
                            break;
                        }
                    }
                }
                bool ctxHomophoneEscalate = false;
                if (!baseEscalate && RerankerContext().size() >= 4 && (top1 - top2) < 5.0) {
                    for (std::size_t i = 1; i < order.size() && i < maxSpanCands + 2; ++i) {
                        const std::size_t candIdx = order[i];
                        if (bestTier0 - tier0Scores[candIdx] > spanScoreCap) break;
                        if (HasTwoSidedKanjiDiff(lastCheckedSentences_.shown[order[0]],
                                                 lastCheckedSentences_.shown[candIdx])) {
                            ctxHomophoneEscalate = true;
                            break;
                        }
                    }
                }
                if (baseEscalate || ctxHomophoneEscalate) {
                std::vector<std::size_t> selected;
                selected.reserve(std::min(features.size(), maxSpanCands));
                selected.push_back(order[0]);
                const bool topHasMixedDate = HasMixedNumeralDateStyle(lastCheckedSentences_.shown[order[0]]);
                const bool topHasRedundantSuru = HasRedundantSuruSelfObject(lastCheckedSentences_.shown[order[0]]);
                const bool topHasArabicDateTime = HasArabicDateTimeCounter(lastCheckedSentences_.shown[order[0]]);
                const std::wstring& topRead = lastCheckedSentences_.read[order[0]];
                for (std::size_t i = 1; i < order.size() && selected.size() < maxSpanCands; ++i) {
                    const std::size_t candIdx = order[i];
                    if (!baseEscalate &&
                        !HasTwoSidedKanjiDiff(lastCheckedSentences_.shown[order[0]],
                                              lastCheckedSentences_.shown[candIdx])) {
                        continue;
                    }
                    if (!topHasMixedDate && HasMixedNumeralDateStyle(lastCheckedSentences_.shown[candIdx])) {
                        continue;
                    }
                    if (!topHasRedundantSuru && HasRedundantSuruSelfObject(lastCheckedSentences_.shown[candIdx])) {
                        continue;
                    }
                    // Keep Tier-0's Arabic date/time counter (e.g. 3日間, 8月1日)
                    // from being flipped to Kanji (三日間, 8月一日) by 1-token vs
                    // 2-token SpanReranker tokenization bias.
                    if (topHasArabicDateTime && candIdx < lastCheckedSentences_.read.size() &&
                        lastCheckedSentences_.read[candIdx] == topRead &&
                        !HasArabicDateTimeCounter(lastCheckedSentences_.shown[candIdx])) {
                        continue;
                    }
                    if (bestTier0 - tier0Scores[candIdx] <= spanScoreCap) {
                        selected.push_back(candIdx);
                    }
                }
                if (selected.size() >= 2) {
                    std::vector<std::wstring> selectedTexts;
                    selectedTexts.reserve(selected.size());
                    for (const std::size_t idx : selected) selectedTexts.push_back(lastCheckedSentences_.shown[idx]);
                    const auto span = spanReranker_->ScoreCandidates(selectedTexts, RerankerContext());
                    if (span.ran && span.scores.size() == selected.size()) {
                        const double sw = static_cast<double>(spanReranker_->BlendWeight());
                        for (std::size_t j = 0; j < selected.size(); ++j) {
                            if (!baseEscalate && j > 0) {
                                if (span.scores[j] <= 0.0) continue;
                                tier0Scores[selected[j]] += sw * span.scores[j] - 1.5;
                            } else {
                                tier0Scores[selected[j]] += sw * span.scores[j];
                            }
                        }
                        double spanBest = tier0Scores[0] + w.margin;
                        chosen = 0;
                        for (std::size_t k = 1; k < features.size(); ++k) {
                            if (tier0Scores[k] > spanBest) {
                                spanBest = tier0Scores[k];
                                chosen = k;
                            }
                        }
                    }
                }
                }
            }
            lastCheckedSentences_.chosen = chosen;
            auto& scores = lastCheckedSentences_.scores;
            if (scores.size() == features.size()) {
                for (std::size_t k = 0; k < features.size(); ++k) scores[k] = static_cast<float>(tier0Scores[k]);
            }
        }
        if (!keepFeatures_) features.clear();
    }
    if (chosen >= byCost) chosen += combined - byCost;
    if (beamWidth_ > 0 && deltas && reranker_->IsOpen()) {
        // Phrase by phrase: each start read once, the likeliest kept.
        SentenceReranker::Reader reader(*reranker_, RerankerContext());
        const auto asRead = [](std::wstring text) { return ForSentenceModel(std::move(text)); };
        struct Start {
            std::vector<std::size_t> picks;
            std::wstring text;
            std::int64_t cost{0};
            double score{0};
        };
        std::vector<Start> beam(1);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const bool last = i + 1 == parts.size();
            std::vector<Start> next;
            for (const auto& start : beam) {
                for (std::size_t k = 0; k < parts[i].size(); ++k) {
                    Start longer{start.picks, start.text + parts[i][k], start.cost + (*deltas)[i][k], 0};
                    longer.picks.push_back(k);
                    longer.score = reader.LogProbability(asRead(longer.text), last) -
                                   static_cast<double>(longer.cost) / beamCostPerNat_;
                    const auto same = std::find_if(next.begin(), next.end(),
                                                   [&](const Start& other) { return other.text == longer.text; });
                    if (same == next.end()) next.push_back(std::move(longer));
                    else if (longer.score > same->score) *same = std::move(longer);
                }
            }
            std::stable_sort(next.begin(), next.end(), [](const Start& a, const Start& b) { return a.score > b.score; });
            if (next.size() > beamWidth_) next.resize(beamWidth_);
            beam = std::move(next);
            reader.Forget();
        }
        std::wstring first;
        for (const auto& part : parts) first += part.front();
        const double firstScore = reader.LogProbability(asRead(first), true);
        double bestScore = firstScore + beamMargin_;
        std::optional<std::wstring> best;
        std::vector<std::size_t> bestPicks;
        if (!beam.empty() && beam.front().score > bestScore) {
            bestScore = beam.front().score;
            best = beam.front().text;
            bestPicks = beam.front().picks;
        }
        if (written) {
            for (std::size_t i = combined; i < sentences.size(); ++i) {
                const double score = reader.LogProbability(read[i], true) - beamWholeCost_ / beamCostPerNat_;
                if (score > bestScore) {
                    bestScore = score;
                    best = sentences[i];
                    bestPicks.clear();
                }
            }
        }
        chosen = 0;
        if (best && *best != first) {
            const auto at = std::find(sentences.begin(), sentences.end(), *best);
            if (at != sentences.end() && (static_cast<std::size_t>(at - sentences.begin()) >= combined || !bestPicks.empty())) {
                chosen = static_cast<std::size_t>(at - sentences.begin());
                if (chosen < combined && !bestPicks.empty()) picked[chosen] = bestPicks;
            } else if (!bestPicks.empty()) {
                sentences.insert(sentences.begin() + static_cast<std::ptrdiff_t>(combined), *best);
                picked.push_back(bestPicks);
                chosen = combined++;
            }
        }
    }
    if (judge && !sentences.empty()) {
        // The AI reads the first few of the phrases' sentences, those by
        // rank, and all the whole ones.
        std::vector<std::size_t> order;
        for (std::size_t i = 0; i < sentences.size(); ++i) {
            if (i < std::min(byCost, judge->Top()) || i >= byCost) order.push_back(i);
        }
        if (order.size() > aihelper::kMaxSentences) order.resize(aihelper::kMaxSentences);
        // Numbers read in kana in half-width digits, as the model's text
        // writes them (the number style is applied to the choice
        // afterwards); digits typed stay as typed, as the reading has them.
        const bool typedWide = std::any_of(conversionReading_.begin(), conversionReading_.end(),
                                           [](wchar_t c) { return c >= 0xFF10 && c <= 0xFF19; });
        std::vector<std::wstring> asked;
        for (const std::size_t i : order) {
            std::wstring text = sentences[i];
            for (auto& ch : text) {
                if (!typedWide && ch >= 0xFF10 && ch <= 0xFF19) ch = static_cast<wchar_t>(ch - 0xFEE0);
            }
            asked.push_back(std::move(text));
        }
        const auto answer = aiWaits_ ? judge->Convert(conversionReading_, asked, recentText_)
                                     : judge->Ask(conversionReading_, asked, recentText_);
        aiWaiting_ = !answer && !aiWaits_ && judge->Asking();
        aiShown_.clear();
        const auto at = std::find(order.begin(), order.end(), chosen);
        if (answer && at != order.end()) {
            const auto& scores = answer->scores;
            const std::size_t mine = static_cast<std::size_t>(at - order.begin());
            std::size_t best = mine;
            std::optional<std::wstring> own;
            double bestScore = scores[mine];
            // What the model makes of the choice: its score, or that of the
            // choice written otherwise when it reads that better (三時 for
            // 3時): the words are what it rates, the notation stays.
            double mineScore = scores[mine];
            if (keepNotation_ && judge->Writes()) {
                for (std::size_t i = 0; i < order.size(); ++i) {
                    if (OnlyNotationDiffers(sentences[chosen], asked[i])) mineScore = std::max(mineScore, scores[i]);
                }
                for (const auto& [text, score] : answer->written) {
                    if (OnlyNotationDiffers(sentences[chosen], text)) mineScore = std::max(mineScore, score);
                }
                bestScore = mineScore;
            }
            if (judge->Writes()) {
                // A model trained for conversion: the likeliest of the
                // sentences and its own writings that write the reading;
                // not one that only writes the sentence check's choice
                // otherwise (お代わり for おかわり, 1日 for 一日): the
                // dictionary's notation, or the user's, stays.
                for (std::size_t i = 0; i < order.size(); ++i) {
                    if (scores[i] > bestScore && !(keepNotation_ && OnlyNotationDiffers(sentences[chosen], asked[i]))) {
                        bestScore = scores[i];
                        best = i;
                    }
                }
                for (const auto& [text, score] : answer->written) {
                    const bool listed = std::find(asked.begin(), asked.end(), text) != asked.end();
                    if (score > bestScore && !listed && written && converter_ && InKanjiRange(text) &&
                        !(keepNotation_ && OnlyNotationDiffers(sentences[chosen], text)) &&
                        converter_->CanWrite(conversionReading_, text)) {
                        bestScore = score;
                        own = text;
                    }
                }
            } else {
                // A model that reads sentences alone: not one with fewer
                // kanji, as it reads a sentence that starts in kana
                // (あしたは) as likelier than in kanji (明日は).
                const auto kanji = [](const std::wstring& text) {
                    return std::count_if(text.begin(), text.end(),
                                         [](wchar_t c) { return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005; });
                };
                const auto least = kanji(sentences[chosen]);
                for (std::size_t i = 0; i < order.size(); ++i) {
                    if (scores[i] > bestScore && kanji(asked[i]) >= least) {
                        bestScore = scores[i];
                        best = i;
                    }
                }
            }
            // Only a clearly better reading replaces the sentence check's.
            if (bestScore - mineScore > judge->Margin()) {
                if (own) {
                    *written = std::move(*own);
                    return keep;
                }
                chosen = order[best];
            }
        }
    }
    // What was chosen at last (the beam or the AI may have read another),
    // as the sentences kept count it, so the chunk candidates measure by it.
    if (chosen < sentences.size()) {
        auto& last = lastCheckedSentences_;
        const auto at = std::find(last.shown.begin(), last.shown.end(), sentences[chosen]);
        if (at != last.shown.end()) last.chosen = static_cast<std::size_t>(at - last.shown.begin());
    }
    if (chosen >= combined) {
        *written = sentences[chosen];
        return keep;
    }
    return chosen == 0 ? keep : picked[chosen];
}

bool JapaneseComposer::KeepsTopic(const std::wstring& first, const std::wstring& pick) const {
    // A tie this strong keeps the word, against one under the other.
    constexpr double kKept = 2.0;
    constexpr double kNone = 1.0;
    if (!converter_ || first == pick) return false;
    // Where they part: from the first character that differs.
    std::size_t at = 0;
    while (at < first.size() && at < pick.size() && first[at] == pick[at]) ++at;
    if (at >= first.size() || at >= pick.size()) return false;
    // Only one word put in for another of its shape (売った, 打った): the
    // same length, and the rest of the sentence as it was; where the check
    // changed more, the rest may be what it put right.
    std::size_t end = 0;
    while (end < first.size() - at && end < pick.size() - at && first[first.size() - 1 - end] == pick[pick.size() - 1 - end]) ++end;
    if (first.size() != pick.size()) return false;
    const auto content = [](wchar_t c) {
        return (c >= 0x4E00 && c <= 0x9FFF) || c == 0x3005 || (c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC;
    };
    std::size_t run = at;
    while (run < first.size() && content(first[run]) && content(pick[run])) ++run;
    if (run == at || first.size() - end > run) return false;
    // Nor where the pick makes a longer word the model knows (差し支え, not
    // 指し支え): that is a word, the first choice's run was not.
    if (converter_->KnownLength(std::wstring_view(pick).substr(at)) >
        converter_->KnownLength(std::wstring_view(first).substr(at))) {
        return false;
    }
    // Nor where the pick goes with the word before it as one, clearly more
    // than the first choice's word does (映画界, not 映画会).
    constexpr double kBetterPair = 1.0;
    std::size_t left = at;
    while (left > 0 && content(first[left - 1])) --left;
    if (left < at) {
        const auto before = std::wstring_view(first).substr(left, at - left);
        const auto mine = converter_->PairFit(before, std::wstring_view(first).substr(at, run - at));
        const auto theirs = converter_->PairFit(before, std::wstring_view(pick).substr(at, run - at));
        if (theirs && *theirs > mine.value_or(0.0) + kBetterPair) return false;
    }
    std::vector<std::wstring> others = contextWords_;
    AddContentWords(first, others);
    const auto kept = converter_->TopicTie(std::wstring_view(first).substr(at), others);
    if (!kept || *kept < kKept) return false;
    // A word the model does not know may well belong: only one it knows
    // and finds no tie for is put back.
    std::vector<std::wstring> theirs = contextWords_;
    AddContentWords(pick, theirs);
    const auto put = converter_->TopicTie(std::wstring_view(pick).substr(at), theirs);
    return put && *put < kNone;
}

}  // namespace tekito::japanese
