#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Composition/ComposerShared.h"
#include "Japanese/Conversion/SpanReranker.h"
#include "Japanese/Text/Particles.h"
#include <unordered_set>

// Slips: keys read with a slip undone, offered in the list or put right.

namespace tekito::japanese {

bool JapaneseComposer::FixSlips(double currentSlipCostNats) {
    auto fix = BestSlipFix(Keys(false), phrases_, context_, WordsWithEnglish(), RerankerContext(), &rerankerMemory_,
                           currentSlipCostNats);
    if (!fix) return false;
    phrases_ = std::move(fix->phrases);
    conversionReading_ = std::move(fix->reading);
    readingKeys_ = std::move(fix->keyAt);
    return true;
}

std::optional<JapaneseComposer::SlipFix> JapaneseComposer::BestSlipFix(const std::wstring& keys,
                                                                       const std::vector<PhraseState>& current,
                                                                       std::uint16_t context,
                                                                       const std::vector<std::wstring>& words,
                                                                       const std::wstring& preceding,
                                                                       SentenceReranker::Memory* memory,
                                                                       double currentSlipCostNats) {
    // Each reading with slips undone must beat the keys as typed by a gate
    // (SlipGate: nats, kana LSTM less what the slips cost, KeySlips.h) to
    // be converted at all; one that fails does not stop a later one with
    // more slips and a lower gate. Gates chosen on dev sets only, one slip
    // and two a sentence, with the slips' costs as they are: two slips
    // undone 3 (higher lost sentences with two slips); one slip
    // undone 8, as the key lattice undoes one slip with the words in view
    // (5 already changed sentences typed right: 借りた傘 to から高さ, 索引 to
    // 作品). A Mix chunk is shorter than a sentence and has less to go on:
    // 8 for both (3 changed chunks typed right).
    // The conversions are then weighed as a noisy channel: ln p of the kana
    // (kana LSTM) + ln p of the sentence (sentence model) - what the slips
    // cost, the keys as typed winning by kSlipChannelMargin nats. Two models weigh
    // the words against one cost, so the cost counts kSlipCostWeight times.
    // Chosen on dev sets only, none typed right changed: at 1 readings with
    // a kana dropped won (あるよ to ある), at 2 slips were left in; the three
    // best readings tried (Space p95 on sentences with slips ~175 -> ~195 ms),
    // five no better and slower.
    constexpr double kSlipChannelMargin = 3.0;
    const bool kcFixed = currentSlipCostNats > 0.0;
    constexpr std::size_t slipTries = 3;
    constexpr double kSlipCostWeight = 1.5;
    const auto found = slips_->Find(keys, *table_, slipTries, keyConverter_ ? keyConverter_->SlipCosts() : KeySlipCosts{});
    const auto passes = [&](const KanaSlips::Reading& reading) {
        const double gate = kcFixed ? 3.5 : SlipGate(reading.edits.size());
        return reading.score - found[0].score > gate;
    };
    if (found.size() < 2) return std::nullopt;

    struct Converted {
        std::vector<PhraseState> phrases;
        std::wstring reading;
        std::vector<std::size_t> keyAt;
        double kana{0};  // ln p by the kana LSTM
        double cost{0};  // what the slips cost, nats
    };
    // Corrected keys converted, their key positions taken back to the typed
    // keys (none inside what was put in). The likeliest as typed keys are,
    // so the key lattice may undo one more slip; the others as their kana
    // only: the key lattice is most of the time (17 of 20 ms a reading), and
    // on dev sets it changed 7 of 1800 sentences with slips for them.
    const auto convert = [&](const KanaSlips::Reading& fixed, bool searchKeys) {
        Converted out;
        out.kana = fixed.score + fixed.cost;
        out.cost = fixed.cost;
        std::vector<Phrase> converted;
        if (auto conversion = keyConverter_ && searchKeys
                                  ? keyConverter_->Convert(fixed.keys, context, words, userDictionary_)
                                  : std::nullopt) {
            out.reading = ApplyTypingStyle(std::move(conversion->reading));
            out.keyAt = std::move(conversion->keyAt);
            converted = std::move(conversion->phrases);
            for (auto& phrase : converted) StyleKanaNumbers(phrase.candidates);
        } else {
            std::wstring kana;
            std::vector<std::pair<std::size_t, std::size_t>> units;  // kana offset, key offset
            std::size_t key = 0;
            for (const auto& token : ReadRomaji(*table_, fixed.keys)) {
                units.emplace_back(kana.size(), key);
                kana += ToFullWidthAscii(token.kana);
                key += token.keys;
            }
            out.reading = ApplyTypingStyle(std::move(kana));
            out.keyAt.assign(out.reading.size() + 1, std::wstring::npos);
            for (const auto& [offset, at] : units) out.keyAt[offset] = at;
            out.keyAt[out.reading.size()] = key;
            converted = ConvertReading(out.reading, 0, context, words);
        }
        for (auto& at : out.keyAt) {
            if (at == std::wstring::npos) continue;
            std::ptrdiff_t shift = 0;
            bool inside = false;
            for (const auto& edit : fixed.edits) {
                const std::size_t begin = edit.begin + shift;
                if (at <= begin) break;
                if (at < begin + edit.with.size()) {
                    inside = true;
                    break;
                }
                shift += static_cast<std::ptrdiff_t>(edit.with.size()) - static_cast<std::ptrdiff_t>(edit.end - edit.begin);
            }
            at = inside ? std::wstring::npos : static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) - shift);
        }
        std::swap(phrases_, out.phrases);
        phrases_.clear();
        AddPhrases(std::move(converted), out.reading);
        std::swap(phrases_, out.phrases);
        return out;
    };
    std::vector<Converted> tried;
    for (std::size_t i = 1; i < found.size() && i <= slipTries; ++i) {
        if (!passes(found[i])) continue;
        auto converted = convert(found[i], tried.empty());
        if (!converted.phrases.empty()) tried.push_back(std::move(converted));
    }
    if (tried.empty()) return std::nullopt;
    std::size_t chosen = 0;
    if (reranker_) {
        const auto sentenceOf = [](const std::vector<PhraseState>& phrases) {
            std::wstring text;
            for (const auto& phrase : phrases) {
                if (!phrase.candidates.empty()) text += phrase.candidates[std::min(phrase.selected, phrase.candidates.size() - 1)].text;
            }
            return text;
        };
        std::vector<std::wstring> sentences{sentenceOf(current)};
        for (const auto& t : tried) sentences.push_back(sentenceOf(t.phrases));
        const auto logProbabilities = reranker_->LogProbabilities(sentences, preceding, memory);
        // When KeyConverter already undid a slip in `current`, score `current`'s
        // actual repaired kana with the LSTM and charge its slip cost fairly
        // instead of comparing against the unfixed raw keys' score.
        double currentKanaScore = found[0].score;
        if (kcFixed) {
            std::wstring curKana = conversionReading_;
            for (wchar_t& c : curKana) {
                if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
            }
            const auto curLstm = slips_->NeuralLogProbabilities(std::span<const std::wstring>(&curKana, 1));
            if (!curLstm.empty()) currentKanaScore = curLstm[0];
        }
        const bool cleanTyped = !kcFixed && LeftoverLetters(ToFullWidthAscii(conversionReading_)) == 0;
        double best = kcFixed
                          ? (currentKanaScore + logProbabilities[0] - kSlipCostWeight * currentSlipCostNats + 3.0)
                          : (found[0].score + logProbabilities[0] + kSlipChannelMargin);
        chosen = tried.size();
        for (std::size_t i = 0; i < tried.size(); ++i) {
            if (kcFixed && logProbabilities[i + 1] <= logProbabilities[0] + 2.0) continue;
            if (cleanTyped && logProbabilities[i + 1] <= logProbabilities[0] + 2.5) continue;
            const double score = tried[i].kana + logProbabilities[i + 1] - kSlipCostWeight * tried[i].cost;
            if (score > best) {
                best = score;
                chosen = i;
            }
        }
        if (chosen == tried.size()) return std::nullopt;
        if (cleanTyped && spanReranker_ && spanReranker_->IsOpen() &&
            logProbabilities[chosen + 1] - logProbabilities[0] < 5.5) {
            const std::wstring pair[2] = {sentences[0], sentences[chosen + 1]};
            const auto span = spanReranker_->ScoreCandidates(pair, preceding);
            if (!span.ran || span.scores.size() != 2 || span.scores[1] < 0.5) return std::nullopt;
        }
    }
    return SlipFix{std::move(tried[chosen].phrases), std::move(tried[chosen].reading), std::move(tried[chosen].keyAt)};
}

bool JapaneseComposer::TryNeuralSlipFix() {
    if (!reranker_ || !spanReranker_ || !spanReranker_->IsOpen() || !table_ || phrases_.size() < 2) return false;
    const std::wstring typedKeys = Keys(false);
    if (typedKeys.empty() || conversionReading_.empty()) return false;

    std::wstring baseSentence;
    std::vector<std::pair<std::size_t, std::size_t>> modelSpans;
    modelSpans.reserve(phrases_.size());
    std::size_t modelPos = 0;
    for (const auto& phrase : phrases_) {
        const std::wstring text = PhraseText(phrase);
        baseSentence += text;
        const std::wstring mt = ForSentenceModel(text);
        std::size_t visible = 0;
        for (const wchar_t c : mt) {
            if (c != L' ' && c != L'\t' && c != L'\n' && c != L'\r') ++visible;
        }
        modelSpans.emplace_back(modelPos, modelPos + visible);
        modelPos += visible;
    }
    const std::wstring baseModelText = ForSentenceModel(baseSentence);
    const std::wstring ctx = RerankerContext();
    const auto surprisals = reranker_->PieceSurprisals(baseModelText, ctx, &rerankerMemory_);
    std::vector<double> phraseWorst(phrases_.size(), 0.0);
    for (std::size_t pi = 0; pi < phrases_.size(); ++pi) {
        const auto [ms, me] = modelSpans[pi];
        double worst = 0.0;
        for (const auto& [charEnd, lp] : surprisals) {
            if (charEnd > ms && charEnd <= me + 1) {
                if (lp < worst) worst = lp;
            }
        }
        phraseWorst[pi] = worst;
    }

    const auto isAsciiLower = [](wchar_t c) noexcept { return c >= L'a' && c <= L'z'; };
    const auto isPunctOnly = [](std::wstring_view s) noexcept {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](wchar_t c) {
            return std::wstring_view(L"。、．，.,！？!?…‥・「」『』（）()[]【】").find(c) != std::wstring_view::npos;
        });
    };
    const auto isVowelKana = [](wchar_t c) noexcept {
        return c == L'あ' || c == L'い' || c == L'う' || c == L'え' || c == L'お';
    };
    const auto vowelOfKana = [](wchar_t c) noexcept -> wchar_t {
        if (std::wstring_view(L"あかさたなはまやらわがざだばぱぁゃ").find(c) != std::wstring_view::npos) return L'あ';
        if (std::wstring_view(L"いきしちにひみりぎじぢびぴぃ").find(c) != std::wstring_view::npos) return L'い';
        if (std::wstring_view(L"うくすつぬふむゆるぐずづぶぷぅゅ").find(c) != std::wstring_view::npos) return L'う';
        if (std::wstring_view(L"えけせてねへめれげぜでべぺぇ").find(c) != std::wstring_view::npos) return L'え';
        if (std::wstring_view(L"おこそとのほもよろをごぞどぼぽぉょ").find(c) != std::wstring_view::npos) return L'お';
        return 0;
    };
    const auto isKatakana = [](wchar_t c) noexcept { return c >= 0x30A1 && c <= 0x30FA; };
    const auto isVoicedNasalLiquid = [](wchar_t c) noexcept {
        return std::wstring_view(L"がぎぐげござじずぜぞだぢづでどばびぶべぼなにぬねのまみむめもらりるれろわ").find(c) !=
               std::wstring_view::npos;
    };
    const auto mapKeyBound = [&](std::size_t rPos) -> std::size_t {
        if (rPos < readingKeys_.size()) return readingKeys_[rPos];
        return std::wstring::npos;
    };
    const auto isLearnedAt = [&](std::size_t rPos) noexcept {
        for (const auto& p : phrases_) {
            if (rPos >= p.begin && rPos < p.begin + p.length) return p.learned;
        }
        return false;
    };
    const auto touchesBoundary = [&](std::size_t rPos) noexcept {
        for (const auto& p : phrases_) {
            if (p.learned || p.length == 0) continue;
            if (rPos == p.begin || rPos + 1 == p.begin + p.length) return true;
        }
        return false;
    };
    const auto isSuspiciousVowelBoundary = [&](std::size_t rPos) noexcept {
        for (std::size_t pi = 0; pi < phrases_.size(); ++pi) {
            const auto& p = phrases_[pi];
            if (p.learned || p.length == 0) continue;
            if ((rPos >= p.begin && rPos < p.begin + p.length) ||
                (rPos > 0 && rPos - 1 >= p.begin && rPos - 1 < p.begin + p.length)) {
                if (p.length == 1 || phraseWorst[pi] < -5.5) return true;
            }
        }
        return false;
    };

    const auto toHalfNfkc = [](std::wstring s) {
        for (wchar_t& c : s) {
            if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
        }
        return s;
    };
    const KeySlipCosts defaults{};
    const KeySlipCosts& costs = keyConverter_ ? keyConverter_->SlipCosts() : defaults;
    const double repCost = costs.Cost(KeySlipKind::Repeated);

    // Track 1: Direct single-kana structural smell edits (zero KeySlipsAt, zero Best()).
    std::vector<std::size_t> dropPositions;
    const auto addDrop = [&](std::size_t pos) {
        if (dropPositions.size() >= 2 || pos >= conversionReading_.size() || isLearnedAt(pos)) return;
        if (std::find(dropPositions.begin(), dropPositions.end(), pos) == dropPositions.end()) {
            dropPositions.push_back(pos);
        }
    };
    for (std::size_t i = 0; i < conversionReading_.size() && dropPositions.size() < 2; ++i) {
        const wchar_t c = conversionReading_[i];
        if (c == L'っ') {
            if (isLearnedAt(i)) continue;
            bool bad = (i + 1 < conversionReading_.size() && isVoicedNasalLiquid(conversionReading_[i + 1]));
            if (!bad && i + 1 < conversionReading_.size()) {
                for (std::size_t pi = 0; pi < phrases_.size(); ++pi) {
                    const auto& p = phrases_[pi];
                    if (p.begin == i + 1) {
                        const std::wstring nt = PhraseText(p);
                        if (!nt.empty() && isKatakana(nt.front())) bad = true;
                        break;
                    }
                    if (i >= p.begin && i < p.begin + p.length) {
                        const std::wstring pt = PhraseText(p);
                        for (std::size_t k = 0; k + 1 < pt.size(); ++k) {
                            if (pt[k] == L'っ' && isKatakana(pt[k + 1])) {
                                bad = true;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            if (bad) addDrop(i);
            continue;
        }
        if (i > 0 && isVowelKana(c) && vowelOfKana(conversionReading_[i - 1]) == c && touchesBoundary(i) &&
            isSuspiciousVowelBoundary(i)) {
            std::size_t kPos = mapKeyBound(i);
            if (kPos == std::wstring::npos) {
                const std::size_t kNext = mapKeyBound(i + 1);
                if (kNext != std::wstring::npos && kNext >= 1) kPos = kNext - 1;
            }
            if (kPos != std::wstring::npos && kPos > 0 && kPos < typedKeys.size() &&
                isAsciiLower(typedKeys[kPos]) && typedKeys[kPos - 1] == typedKeys[kPos]) {
                addDrop(i);
            }
        }
    }

    if (!dropPositions.empty()) {
        struct SmellCand {
            std::size_t dropPos{0};
            std::wstring reading;
            std::wstring exactSentence;
            std::vector<Phrase> phrases;
        };
        std::vector<SmellCand> smellCands;
        std::vector<std::wstring> smellModel{baseModelText};
        for (const std::size_t dp : dropPositions) {
            std::wstring fullReading = conversionReading_.substr(0, dp) + conversionReading_.substr(dp + 1);
            if (fullReading.empty()) continue;
            auto phr = ConvertReading(fullReading, 0, context_, WordsWithEnglish());
            std::wstring exactSent;
            for (const auto& p : phr) {
                if (!p.candidates.empty()) exactSent += p.candidates.front().text;
            }
            if (exactSent.empty() || exactSent == baseSentence) continue;
            smellModel.push_back(ForSentenceModel(exactSent));
            smellCands.push_back({dp, std::move(fullReading), std::move(exactSent), std::move(phr)});
        }
        if (!smellCands.empty()) {
            const auto lps = reranker_->LogProbabilities(smellModel, ctx, &rerankerMemory_);
            if (lps.size() == smellModel.size()) {
                const double baseLp = lps[0];
                std::vector<std::size_t> surv;
                std::vector<double> survDT0;
                for (std::size_t i = 0; i < smellCands.size(); ++i) {
                    const double dT0 = lps[i + 1] - baseLp;
                    if (dT0 >= 3.5) {
                        surv.push_back(i);
                        survDT0.push_back(dT0);
                    }
                }
                if (!surv.empty()) {
                    std::vector<std::wstring> spanTexts{baseSentence};
                    for (const std::size_t idx : surv) spanTexts.push_back(smellCands[idx].exactSentence);
                    const auto span = spanReranker_->ScoreCandidates(spanTexts, ctx);
                    if (span.ran && span.scores.size() == spanTexts.size()) {
                        std::size_t bestIdx = surv.size();
                        double bestComb = -1e9;
                        for (std::size_t si = 0; si < surv.size(); ++si) {
                            const double dT0 = survDT0[si];
                            const double d70 = span.scores[si + 1];
                            const double comb = 0.5 * dT0 + 0.5 * d70;
                            if (dT0 >= 3.5 && d70 >= 3.5 && comb >= 6.8 && comb > bestComb) {
                                bestComb = comb;
                                bestIdx = si;
                            }
                        }
                        if (bestIdx < surv.size()) {
                            auto& win = smellCands[surv[bestIdx]];
                            std::vector<std::size_t> newKeys(win.reading.size() + 1, std::wstring::npos);
                            for (std::size_t i = 0; i < win.dropPos && i < readingKeys_.size(); ++i) {
                                newKeys[i] = readingKeys_[i];
                            }
                            for (std::size_t i = win.dropPos + 1; i < readingKeys_.size(); ++i) {
                                const std::size_t dst = i - 1;
                                if (dst < newKeys.size()) newKeys[dst] = readingKeys_[i];
                            }
                            phrases_.clear();
                            conversionReading_ = std::move(win.reading);
                            readingKeys_ = std::move(newKeys);
                            AddPhrases(std::move(win.phrases), conversionReading_);
                            focus_ = std::min(focus_, phrases_.size() - 1);
                            return true;
                        }
                    }
                }
            }
        }
    }

    // Track 2: Tight-trigger, local-n-gram-prefiltered surprisal recovery.
    bool foundSuspect = false;
    std::size_t susPhrase = 0;
    double susWorst = 0.0;
    for (std::size_t pi = 0; pi < phrases_.size(); ++pi) {
        const auto& p = phrases_[pi];
        if (p.learned || p.candidates.empty() || p.begin + p.length > conversionReading_.size()) continue;
        const std::wstring_view pRead = std::wstring_view(conversionReading_).substr(p.begin, p.length);
        if (pRead.empty() || isPunctOnly(pRead)) continue;
        if (std::any_of(pRead.begin(), pRead.end(), IsDigit)) continue;
        const double worst = phraseWorst[pi];
        const std::wstring pText = PhraseText(p);
        const bool isShortKatakana = p.length <= 3 && !pText.empty() && isKatakana(pText.front());
        const bool trigger = worst < -12.5 || (p.length <= 2 && worst < -9.5) || (isShortKatakana && worst < -8.5);
        if (trigger && (!foundSuspect || worst < susWorst)) {
            foundSuspect = true;
            susPhrase = pi;
            susWorst = worst;
        }
    }
    if (!foundSuspect) return false;

    std::size_t pLo = susPhrase;
    std::size_t pHi = susPhrase;
    if (pLo > 0 && phrases_[pLo - 1].length <= 2 && !phrases_[pLo - 1].learned) --pLo;
    if (pHi + 1 < phrases_.size() && phrases_[pHi + 1].length <= 2 && !phrases_[pHi + 1].learned) ++pHi;

    const std::size_t kBegin0 = mapKeyBound(phrases_[pLo].begin);
    const std::size_t kEnd0 = mapKeyBound(phrases_[pHi].begin + phrases_[pHi].length);
    if (kBegin0 == std::wstring::npos || kEnd0 == std::wstring::npos || kBegin0 >= kEnd0 || kEnd0 > typedKeys.size() ||
        kEnd0 - kBegin0 > 10) {
        pLo = pHi = susPhrase;
        const std::size_t kb2 = mapKeyBound(phrases_[pLo].begin);
        const std::size_t ke2 = mapKeyBound(phrases_[pHi].begin + phrases_[pHi].length);
        if (kb2 == std::wstring::npos || ke2 == std::wstring::npos || kb2 >= ke2 || ke2 > typedKeys.size() ||
            ke2 - kb2 > 12) {
            return false;
        }
    }
    const std::size_t wRBegin = phrases_[pLo].begin;
    const std::size_t wREnd = phrases_[pHi].begin + phrases_[pHi].length;
    const std::size_t wKBegin = mapKeyBound(wRBegin);
    const std::size_t wKEnd = mapKeyBound(wREnd);
    const std::wstring_view winKeys(typedKeys.data() + wKBegin, wKEnd - wKBegin);
    if (std::any_of(winKeys.begin(), winKeys.end(), [&](wchar_t c) { return !isAsciiLower(c) && c != L'-'; })) {
        return false;
    }

    const std::wstring_view baseWinKana(conversionReading_.data() + wRBegin, wREnd - wRBegin);
    const std::size_t lStart = wRBegin > 3 ? wRBegin - 3 : 0;
    const std::size_t rEnd = std::min(conversionReading_.size(), wREnd + 3);
    const std::wstring leftCtx3 = toHalfNfkc(conversionReading_.substr(lStart, wRBegin - lStart));
    const std::wstring rightCtx3 = toHalfNfkc(conversionReading_.substr(wREnd, rEnd - wREnd));
    const double baseLocalNgram =
        slips_ ? slips_->NgramLogProbability(leftCtx3 + toHalfNfkc(std::wstring(baseWinKana)) + rightCtx3) : 0.0;

    std::vector<KeySlipEdit> edits;
    std::wstring editedWin, kanaBuf;
    struct LocalEdit {
        std::wstring winKana;
        double slipCostNats{0.0};
        double ngramPre{0.0};
    };
    std::unordered_map<std::wstring, LocalEdit> localBest;
    for (std::size_t at = 0; at <= winKeys.size(); ++at) {
        edits.clear();
        KeySlipsAt(winKeys, at, costs, /*otherKeys=*/false, edits);
        for (const auto& edit : edits) {
            editedWin.assign(winKeys, 0, edit.begin);
            editedWin.append(edit.with);
            editedWin.append(winKeys, edit.end, std::wstring::npos);
            if (editedWin.empty()) continue;
            kanaBuf.clear();
            std::size_t consumed = 0;
            ReadRomajiReadable(*table_, editedWin, [&](std::size_t keyCount, std::wstring_view tokKana) {
                consumed += keyCount;
                kanaBuf.append(tokKana);
            });
            if (consumed != editedWin.size()) continue;
            kanaBuf = ApplyTypingStyle(std::move(kanaBuf));
            if (kanaBuf.empty() || kanaBuf == baseWinKana) continue;
            const double cNats = std::max(costs.Cost(edit.kind), 6.5);
            auto it = localBest.find(kanaBuf);
            if (it == localBest.end()) {
                localBest.emplace(kanaBuf, LocalEdit{kanaBuf, cNats, 0.0});
            } else if (cNats < it->second.slipCostNats) {
                it->second.slipCostNats = cNats;
            }
        }
    }
    if (localBest.empty()) return false;

    std::vector<LocalEdit> preRanked;
    preRanked.reserve(localBest.size());
    for (auto& kv : localBest) {
        double pre = -0.5 * kv.second.slipCostNats;
        if (slips_) {
            pre = (slips_->NgramLogProbability(leftCtx3 + toHalfNfkc(kv.second.winKana) + rightCtx3) - baseLocalNgram) -
                  0.5 * kv.second.slipCostNats;
        }
        kv.second.ngramPre = pre;
        preRanked.push_back(std::move(kv.second));
    }
    const std::size_t kKeepNgram = std::min<std::size_t>(10, preRanked.size());
    std::partial_sort(preRanked.begin(), preRanked.begin() + static_cast<std::ptrdiff_t>(kKeepNgram), preRanked.end(),
                      [](const LocalEdit& a, const LocalEdit& b) { return a.ngramPre > b.ngramPre; });
    preRanked.resize(kKeepNgram);

    const std::uint16_t leftCtx =
        (pLo > 0 && !phrases_[pLo - 1].candidates.empty())
            ? phrases_[pLo - 1].candidates[std::min(phrases_[pLo - 1].selected, phrases_[pLo - 1].candidates.size() - 1)].rightId
            : context_;
    JapaneseConverter::BestScratch bestScratch;
    const auto baseBest =
        converter_ ? converter_->Best(baseWinKana, leftCtx, userDictionary_, bestScratch, /*coreOnly=*/true)
                   : std::nullopt;
    const std::int64_t baseWinCost = baseBest ? baseBest->cost : 30000;

    std::wstring prefixShown, suffixShown;
    for (std::size_t pi = 0; pi < pLo; ++pi) prefixShown += PhraseText(phrases_[pi]);
    for (std::size_t pi = pHi + 1; pi < phrases_.size(); ++pi) suffixShown += PhraseText(phrases_[pi]);

    struct CandReading {
        std::wstring reading;
        std::wstring winKana;
        double slipCostNats{0.0};
        double localPreScore{0.0};
        std::wstring splicedSentence;
    };
    std::vector<CandReading> ranked;
    ranked.reserve(preRanked.size());
    for (auto& le : preRanked) {
        auto candBest =
            converter_ ? converter_->Best(le.winKana, leftCtx, userDictionary_, bestScratch, /*coreOnly=*/true)
                       : std::nullopt;
        if (!candBest || candBest->spellingCorrection) continue;
        const double pre = static_cast<double>(baseWinCost - candBest->cost) / 870.0 - 0.5 * le.slipCostNats;
        std::wstring fullReading = conversionReading_.substr(0, wRBegin) + le.winKana +
                                   conversionReading_.substr(wREnd);
        std::wstring spliced = prefixShown + candBest->text + suffixShown;
        ranked.push_back({std::move(fullReading), std::move(le.winKana), le.slipCostNats, pre, std::move(spliced)});
    }
    if (ranked.empty()) return false;
    std::sort(ranked.begin(), ranked.end(), [](const CandReading& a, const CandReading& b) {
        return a.localPreScore > b.localPreScore;
    });

    std::vector<CandReading> pool;
    std::unordered_set<std::wstring> seenSpliced{baseSentence};
    for (auto& cr : ranked) {
        if (pool.size() >= 3) break;
        if (!seenSpliced.insert(cr.splicedSentence).second) continue;
        pool.push_back(std::move(cr));
    }
    if (pool.empty()) return false;
    (void)repCost;

    // Zero-ConvertReading Tier-0 screening via spliced text.
    std::vector<std::wstring> modelTexts{baseModelText};
    modelTexts.reserve(1 + pool.size());
    for (const auto& cr : pool) modelTexts.push_back(ForSentenceModel(cr.splicedSentence));
    const auto lps = reranker_->LogProbabilities(modelTexts, ctx, &rerankerMemory_);
    if (lps.size() != modelTexts.size()) return false;
    const double baseLp = lps[0];

    struct Survivor {
        std::size_t idx{0};
        double deltaT0{0.0};
        double score{0.0};
    };
    std::vector<Survivor> survivors;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const double dT0 = lps[i + 1] - baseLp;
        const double cost = pool[i].slipCostNats;
        if (dT0 >= std::max(4.5, 0.75 * cost)) {
            survivors.push_back({i, dT0, dT0 - cost});
        }
    }
    if (survivors.empty()) return false;
    std::sort(survivors.begin(), survivors.end(), [](const Survivor& a, const Survivor& b) {
        return a.score > b.score;
    });
    if (survivors.size() > 2) survivors.resize(2);

    // Exact ConvertReading + 70M SpanReranker confirmation on the 1-2 survivors.
    struct FinalCand {
        std::size_t survIdx{0};
        std::wstring exactSentence;
        std::vector<Phrase> phrases;
    };
    std::vector<FinalCand> finals;
    std::vector<std::wstring> spanTexts{baseSentence};
    for (std::size_t si = 0; si < survivors.size(); ++si) {
        const auto& cr = pool[survivors[si].idx];
        auto phr = ConvertReading(cr.reading, 0, context_, WordsWithEnglish());
        std::wstring exactSent;
        for (const auto& p : phr) {
            if (!p.candidates.empty()) exactSent += p.candidates.front().text;
        }
        if (exactSent.empty() || exactSent == baseSentence) continue;
        spanTexts.push_back(exactSent);
        finals.push_back({si, std::move(exactSent), std::move(phr)});
    }
    if (finals.empty()) return false;

    const auto span = spanReranker_->ScoreCandidates(spanTexts, ctx);
    if (!span.ran || span.scores.size() != spanTexts.size()) return false;

    std::size_t bestFinal = finals.size();
    double bestNet = -1e9;
    for (std::size_t fi = 0; fi < finals.size(); ++fi) {
        const auto& sv = survivors[finals[fi].survIdx];
        const auto& cr = pool[sv.idx];
        const double dT0 = sv.deltaT0;
        const double d70 = span.scores[fi + 1];
        const double cost = cr.slipCostNats;
        const double net = 0.5 * dT0 + 0.5 * d70 - 1.0 * cost;
        if (dT0 >= 4.0 && d70 >= 4.0 && net >= 2.8 && net > bestNet) {
            bestNet = net;
            bestFinal = fi;
        }
    }
    if (bestFinal == finals.size()) return false;

    const auto& win = pool[survivors[finals[bestFinal].survIdx].idx];
    auto newPhrases = std::move(finals[bestFinal].phrases);
    if (newPhrases.empty()) return false;

    std::vector<std::size_t> newKeys(win.reading.size() + 1, std::wstring::npos);
    for (std::size_t i = 0; i <= wRBegin && i < readingKeys_.size(); ++i) {
        newKeys[i] = readingKeys_[i];
    }
    const std::size_t newWinEnd = wRBegin + win.winKana.size();
    for (std::size_t i = wREnd; i < readingKeys_.size(); ++i) {
        const std::size_t dst = newWinEnd + (i - wREnd);
        if (dst < newKeys.size()) newKeys[dst] = readingKeys_[i];
    }
    phrases_.clear();
    conversionReading_ = win.reading;
    readingKeys_ = std::move(newKeys);
    AddPhrases(std::move(newPhrases), conversionReading_);
    focus_ = std::min(focus_, phrases_.size() - 1);
    return true;
}

std::vector<std::pair<PhraseCandidate, std::wstring>> JapaneseComposer::SlipReadings(
    const std::wstring& keys, std::set<std::wstring> skip, std::int64_t typedCost) const {
    // Every slip the first choice may undo, and what it costs (the
    // connection matrix's units).
    const KeySlipCosts defaults{};
    const KeySlipCosts& costs = keyConverter_ ? keyConverter_->SlipCosts() : defaults;
    const auto slipCost = [&](KeySlipKind kind) {
        return keyConverter_ ? keyConverter_->SlipCost(kind)
                             : static_cast<std::int64_t>(static_cast<double>(KeyConverter::Costs{}.perNat) * costs.Cost(kind));
    };
    std::unordered_map<std::wstring, std::int64_t> kanaCost;
    kanaCost.reserve(keys.size() * 10 + 16);
    std::vector<KeySlipEdit> edits;
    std::wstring variant;
    std::wstring kana;
    for (std::size_t at = 0; at <= keys.size(); ++at) {
        edits.clear();
        KeySlipsAt(keys, at, costs, false, edits);
        for (const auto& edit : edits) {
            variant.assign(keys, 0, edit.begin);
            variant.append(edit.with);
            variant.append(keys, edit.end, std::wstring::npos);
            if (variant.empty()) continue;
            kana.clear();
            std::size_t consumed = 0;
            ReadRomajiReadable(*table_, variant, [&](std::size_t keyCount, std::wstring_view tokKana) {
                consumed += keyCount;
                kana.append(tokKana);
            });
            if (consumed != variant.size()) continue;
            kana = ApplyTypingStyle(std::move(kana));
            if (skip.find(kana) != skip.end()) continue;
            const std::int64_t c = slipCost(edit.kind);
            const auto [it, inserted] = kanaCost.emplace(std::move(kana), c);
            if (!inserted && c < it->second) it->second = c;
        }
    }
    std::vector<std::pair<std::wstring, std::int64_t>> uniqueKana;
    uniqueKana.reserve(kanaCost.size());
    for (auto& kv : kanaCost) uniqueKana.emplace_back(std::move(kv.first), kv.second);
    // Each reading at its likeliest slip.
    std::stable_sort(uniqueKana.begin(), uniqueKana.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    std::vector<std::pair<PhraseCandidate, std::wstring>> found;  // with its kana
    std::vector<std::int64_t> slipCosts;
    JapaneseConverter::BestScratch scratch;
    for (const auto& [candKana, cost] : uniqueKana) {
        auto candidate = converter_->Best(candKana, 0, userDictionary_, scratch, /*coreOnly=*/true);
        if (candidate && !candidate->spellingCorrection && candidate->cost <= typedCost + kSlipMargin) {
            found.emplace_back(std::move(*candidate), candKana);
            slipCosts.push_back(cost);
        }
    }
    // The words' cost and the slip's: how likely it was meant and slipped.
    std::vector<std::size_t> order(found.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return found[a].first.cost + slipCosts[a] < found[b].first.cost + slipCosts[b];
    });
    std::vector<std::pair<PhraseCandidate, std::wstring>> ranked;
    ranked.reserve(found.size());
    for (const std::size_t i : order) ranked.push_back(std::move(found[i]));
    return ranked;
}

void JapaneseComposer::AddSlipCandidates(PhraseState& phrase) const {
    if (phrase.slipsAdded) return;
    AddSlipCandidatesFor(phrase);
    KeepKanjiInRange(phrase);
}

void JapaneseComposer::AddSlipCandidatesFor(PhraseState& phrase) const {
    phrase.slipsAdded = true;
    if (!converter_ || !table_ || HasAscii() || reconverted_) return;
    const auto lettersOnly = [](const std::wstring& keys) {
        return std::all_of(keys.begin(), keys.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    };
    const auto typedKanaOf = [&](const std::wstring& keys) {
        std::wstring kana;
        for (const auto& token : ReadRomaji(*table_, keys)) kana += token.kana;
        return ApplyTypingStyle(ToFullWidthAscii(kana));
    };
    const auto costOf = [&](const std::optional<PhraseCandidate>& candidate) {
        return candidate ? candidate->cost : std::numeric_limits<std::int64_t>::max() / 4;
    };

    std::vector<PhraseCandidate> added;
    bool likelier = false;
    const auto offer = [&](PhraseCandidate candidate) {
        const auto same = [&](const PhraseCandidate& c) { return c.text == candidate.text; };
        if (std::any_of(phrase.candidates.begin(), phrase.candidates.end(), same) ||
            std::any_of(added.begin(), added.end(), same)) {
            return false;
        }
        candidate.slip = true;
        added.push_back(std::move(candidate));
        return true;
    };

    // A short input split into phrases: the whole input with a slip undone,
    // when the slip is what made the phrases (はじめまして typed hahimemashite
    // is は|秘めまして). A slip inside one phrase is left to that phrase's
    // own list below. These go after the phrase's own candidates.
    const std::wstring allKeys = Keys(false);
    std::vector<PhraseCandidate> wholeInput;
    // A whole-input slip reads better than what is shown: the sentences the
    // check read for the chunk candidates were of the slip.
    bool wholeSlipBetter = false;
    // So much better that it is likely what was meant (ありがとうございます
    // for ありがようございます): right after the first choice, the next
    // Space; not when what was typed reads nearly as well (介護, 会議).
    bool wholeSlipLikely = false;
    if (phrases_.size() > 1 && phrase.begin == 0 && allKeys.size() <= kWholeSlipKeys && lettersOnly(allKeys)) {
        const std::wstring typedAll = typedKanaOf(allKeys);
        const std::int64_t typedCost = costOf(converter_->Best(typedAll, 0, userDictionary_));
        std::vector<std::size_t> starts;
        for (const auto& p : phrases_) starts.push_back(p.begin);
        std::size_t examined = 0;
        for (auto& [candidate, kana] : SlipReadings(allKeys, {typedAll, conversionReading_}, typedCost)) {
            if (wholeInput.size() >= kWholeSlipCandidates || examined++ >= kWholeSlipExamined) break;
            if (SamePhrasing(conversionReading_, starts, kana)) continue;
            // Not with the start of the input taken away: what was typed first
            // was meant (igaitai is not が痛い).
            if (kana.size() < typedAll.size() && typedAll.ends_with(kana)) continue;
            candidate.reading = kana;
            candidate.slip = true;
            wholeInput.push_back(std::move(candidate));
        }
        if (!wholeInput.empty()) {
            if (reranker_ && sentenceCheck_) {
                std::wstring shown;
                for (const auto& p : phrases_) shown += PhraseText(p);
                std::vector<std::wstring> sentences{shown};
                for (const auto& c : wholeInput) sentences.push_back(c.text);
                const auto scores = reranker_->LogProbabilities(sentences, RerankerContext(), &rerankerMemory_);
                // ln p: ありがとうございます over ありがようございます by 10 and
                // more; 会議 over 介護 by a few.
                constexpr double kWholeSlipLikely = 6.0;
                for (std::size_t i = 1; i < scores.size(); ++i) {
                    wholeSlipBetter = wholeSlipBetter || scores[i] > scores[0];
                    if (i == 1) wholeSlipLikely = scores[i] > scores[0] + kWholeSlipLikely;
                }
            } else {
                for (const auto& c : wholeInput) wholeSlipBetter = wholeSlipBetter || c.cost + kSlipLikelier < typedCost;
                wholeSlipLikely = wholeInput.front().cost + 2 * kSlipLikelier < typedCost;
            }
        }
        // The whole input split another way inside its first phrase, when
        // that reads nearly as likely: いがい|たい is 以外帯, い|がいたい is
        // 胃が痛い. Not a slip: what was typed is kept.
        const auto& first = phrases_.front();
        const std::wstring& reading = conversionReading_;
        const std::int64_t shownCost = costOf(converter_->Best(reading, 0, userDictionary_));
        std::size_t resplits = 0;
        std::wstring shownText;
        for (const auto& p : phrases_) shownText += PhraseText(p);
        for (std::size_t split = 1; split < first.length && split < reading.size(); ++split) {
            if (resplits >= kWholeSlipCandidates) break;
            const auto left = converter_->Best(reading.substr(0, split), 0, userDictionary_);
            if (!left) continue;
            const auto right = converter_->Best(reading.substr(split), left->rightId, userDictionary_);
            if (!right || left->cost + right->cost > shownCost + kSlipMargin) continue;
            // Converted as a sentence that breaks there; the first phrase
            // the one the sentence model reads best (い: 胃, not 位).
            const std::size_t breaks[] = {split};
            SyncConverter();
            const auto parts = converter_->Convert(reading, {}, context_, WordsWithEnglish(), userDictionary_, breaks);
            if (parts.empty() || parts.front().length != split || parts.front().candidates.empty()) continue;
            std::wstring rest;
            for (std::size_t i = 1; i < parts.size(); ++i) {
                if (!parts[i].candidates.empty()) rest += parts[i].candidates.front().text;
            }
            const auto& heads = parts.front().candidates;
            std::size_t head = 0;
            if (reranker_ && sentenceCheck_) {
                // Offered only when it reads better than what is shown
                // (はしをわたる split as は|しをわたる is no sentence).
                constexpr std::size_t kHeads = 6;
                constexpr double kResplitNats = 0.0;
                std::vector<std::wstring> sentences{shownText};
                for (std::size_t i = 0; i < heads.size() && i < kHeads; ++i) sentences.push_back(heads[i].text + rest);
                const auto scores = reranker_->LogProbabilities(sentences, RerankerContext(), &rerankerMemory_);
                for (std::size_t i = 2; i < scores.size(); ++i) {
                    if (scores[i] > scores[head + 1]) head = i - 1;
                }
                if (scores[head + 1] < scores[0] - kResplitNats) continue;
            }
            if (heads[head].text + rest == shownText) continue;
            PhraseCandidate candidate = heads[head];
            candidate.text += rest;
            candidate.cost = left->cost + right->cost;
            candidate.reading = reading;
            candidate.slip = false;
            const bool shown = std::any_of(wholeInput.begin(), wholeInput.end(), [&](const PhraseCandidate& c) { return c.text == candidate.text; });
            // Before the slips: these keep what was typed.
            if (!shown) wholeInput.insert(wholeInput.begin() + static_cast<std::ptrdiff_t>(resplits++), std::move(candidate));
        }
    }

    // The keys the phrase was read from (when it starts and ends between
    // units or words).
    if (phrase.begin + phrase.length >= readingKeys_.size()) return;
    const std::size_t firstKey = readingKeys_[phrase.begin];
    const std::size_t endKey = readingKeys_[phrase.begin + phrase.length];
    std::optional<PhraseCandidate> asTyped;
    const std::wstring keys = firstKey == std::wstring::npos || endKey == std::wstring::npos || endKey <= firstKey
                                  ? std::wstring{}
                                  : allKeys.substr(firstKey, endKey - firstKey);
    if (keys.size() >= kShortestSlipKeys && keys.size() <= kSlipPhraseKeys && lettersOnly(keys)) {
        // The kana as typed; when a slip was corrected for the first choice,
        // they are not the phrase's reading, and what they convert to is
        // offered right after it.
        const std::wstring shown = conversionReading_.substr(phrase.begin, phrase.length);
        const std::wstring typedKana = typedKanaOf(keys);
        // Skip Japanese romaji slips when the chunk is already a recognized
        // English word with leftover non-romaji letters (e.g. meeting,
        // calender, fiel -> avoid 明珍[sl]/科ぇんで[sl]/フィぇ[sl]) or a
        // resolved mixed English+Japanese split (e.g. GitHubに -> avoid
        // 技テュに[sl]). Unknown non-words like Shysuei (only 2 forms) still
        // receive Japanese slips.
        if (!phrase.candidates.empty()) {
            const auto& front = phrase.candidates.front();
            const bool knownEnglishChunk = front.kind == PhraseCandidate::Kind::English &&
                                           LeftoverLetters(ToFullWidthAscii(typedKana)) > 0 &&
                                           phrase.candidates.size() >= 3;
            const bool resolvedMixedSplit =
                std::any_of(front.text.begin(), front.text.end(),
                            [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }) &&
                std::any_of(front.text.begin(), front.text.end(), [](wchar_t c) { return c >= 0x3040; });
            if (knownEnglishChunk || resolvedMixedSplit) return;
        }
        auto typed = converter_->Best(typedKana, 0, userDictionary_);
        if (typed && typed->spellingCorrection) typed.reset();
        const std::int64_t typedCost = costOf(typed);
        if (typedKana != shown) {
            asTyped = typed ? std::move(typed) : std::optional<PhraseCandidate>{KanaCandidates(typedKana).back()};
        }
        // Keys that are a clean word (or word + 1-kana particle, e.g. 日程が,
        // 来週に) are not taken for a slip unless a slip reading is dramatically
        // cheaper (e.g. rare 酒精 vs common 修正): otherwise slips wait on Page 2
        // instead of crowding real homophones on Page 1. For ultra-common clean
        // phrases (low dictionary cost) with a full Page 1 and no slip already
        // applied, skip the expensive 100+ Viterbi SlipReadings probe entirely.
        const bool cleanTypedPhrase =
            converter_->IsWord(typedKana) ||
            (typedKana.size() >= 2 && IsParticle(typedKana.back(), ParticleRole::EndsPhrase) &&
             converter_->IsWord(typedKana.substr(0, typedKana.size() - 1)));
        const bool skipCheapCleanSlips =
            cleanTypedPhrase && typedKana == shown && !asTyped && !wholeSlipBetter &&
            phrase.candidates.size() >= pageSize_ && typedCost < 2 * kSlipLikelier + 1500;
        // The likeliest readings with a slip undone, each with its likeliest
        // spellings (きかいが: 機会が, 機械が), then the next readings.
        const auto found = skipCheapCleanSlips
                               ? std::vector<std::pair<PhraseCandidate, std::wstring>>{}
                               : SlipReadings(keys, {typedKana, shown}, typedCost);
        bool strongSlip = false;
        std::size_t offered = 0;
        for (std::size_t i = 0; i < found.size() && offered < kSlipCandidates; ++i) {
            likelier = likelier || (i == 0 && !cleanTypedPhrase && found[i].first.cost + kSlipLikelier < typedCost);
            strongSlip = strongSlip || (i == 0 && found[i].first.cost + 2 * kSlipLikelier < typedCost);
            if (i >= kSlipSpelledReadings) {
                if (offer(found[i].first)) ++offered;
                continue;
            }
            const std::size_t whole[] = {found[i].second.size()};
            SyncConverter();
            const auto phrases = converter_->Convert(found[i].second, whole, 0, {}, userDictionary_);
            std::size_t spellings = 0;
            for (std::size_t c = 0; phrases.size() == 1 && c < phrases.front().candidates.size() &&
                                    spellings < kSlipSpellings && offered < kSlipCandidates;
                 ++c) {
                const auto& candidate = phrases.front().candidates[c];
                if (candidate.kind != PhraseCandidate::Kind::Dictionary || candidate.spellingCorrection) continue;
                if (offer(candidate)) ++offered;
                ++spellings;
            }
        }
        if (cleanTypedPhrase && !likelier && !strongSlip && !asTyped && !wholeSlipBetter) {
            // Defer low-confidence slips on clean words/phrases to Page 2.
            const std::size_t afterPage1 = std::min(phrase.candidates.size(), pageSize_);
            phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(afterPage1),
                                     std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
            if (phrase.selected >= afterPage1) phrase.selected += added.size();
            added.clear();
        }
    }
    // Right after the first choice when a slip reads much more likely (or
    // the first choice is already a correction), otherwise after the first
    // few candidates.
    if (asTyped && std::none_of(phrase.candidates.begin(), phrase.candidates.end(),
                                [&](const PhraseCandidate& c) { return c.text == asTyped->text; })) {
        added.insert(added.begin(), std::move(*asTyped));
        likelier = true;
    }
    // Whole-input readings never come right after the first choice (the
    // next Space would show them): after the phrase's own when those do,
    // otherwise first at kSlipPosition, as the likelier sign of a slip.
    std::erase_if(wholeInput, [&](const PhraseCandidate& candidate) {
        const auto same = [&](const PhraseCandidate& c) { return c.text == candidate.text; };
        return std::any_of(phrase.candidates.begin(), phrase.candidates.end(), same) ||
               std::any_of(added.begin(), added.end(), same);
    });
    if (wholeSlipBetter) {
        for (std::size_t k = phrase.candidates.size(); k-- > 0;) {
            if (!phrase.candidates[k].chunk) continue;
            phrase.candidates.erase(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(k));
            if (phrase.selected > k) --phrase.selected;
        }
    }
    if (wholeSlipLikely && !wholeInput.empty()) {
        added.insert(added.begin(), std::make_move_iterator(wholeInput.begin()), std::make_move_iterator(wholeInput.end()));
        likelier = true;
    } else if (likelier) {
        added.insert(added.end(), std::make_move_iterator(wholeInput.begin()), std::make_move_iterator(wholeInput.end()));
    } else {
        added.insert(added.begin(), std::make_move_iterator(wholeInput.begin()), std::make_move_iterator(wholeInput.end()));
    }
    if (added.empty()) return;
    // Only the likeliest on the first page, with the words read the same
    // and the emoji; the rest after the first page, not filling it.
    const std::size_t firstPage = pageSize_;
    const std::size_t at = SlipPosition(phrase.candidates, likelier);
    phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(at), std::move(added.front()));
    if (phrase.selected >= at) ++phrase.selected;
    const std::size_t rest = std::min(phrase.candidates.size(), std::max(at + 1, firstPage));
    phrase.candidates.insert(phrase.candidates.begin() + static_cast<std::ptrdiff_t>(rest),
                             std::make_move_iterator(added.begin() + 1), std::make_move_iterator(added.end()));
    if (phrase.selected >= rest) phrase.selected += added.size() - 1;
}

std::size_t JapaneseComposer::SlipPosition(const std::vector<PhraseCandidate>& candidates, bool likelier) noexcept {
    // A chunk Mix took as English is not a slip of Japanese: Japanese read
    // from its keys (online: 鬼ね) waits further down.
    if (!candidates.empty() && candidates.front().kind == PhraseCandidate::Kind::English) likelier = false;
    // Nor are keys that spell a word in both languages (sake: 避け, Sake,
    // then 酒, not だけ): their own words come before a slip undone.
    if (std::any_of(candidates.begin(), candidates.end(), [](const PhraseCandidate& c) { return c.otherLanguage; })) {
        likelier = false;
    }
    std::size_t at = std::min(candidates.size(), likelier ? std::size_t{1} : kSlipPosition);
    // The chunk in the other language keeps its place right after the
    // first (data: 立た, data, then だった).
    while (at < candidates.size() && at > 0 && candidates[at].otherLanguage) ++at;
    return at;
}

bool JapaneseComposer::SamePhrasing(const std::wstring& reading, const std::vector<std::size_t>& starts,
                                    const std::wstring& corrected) const {
    // Where the two readings differ, and the phrases the corrected one makes.
    std::size_t prefix = 0;
    while (prefix < reading.size() && prefix < corrected.size() && reading[prefix] == corrected[prefix]) ++prefix;
    std::size_t suffix = 0;
    while (suffix < reading.size() - prefix && suffix < corrected.size() - prefix &&
           reading[reading.size() - 1 - suffix] == corrected[corrected.size() - 1 - suffix]) {
        ++suffix;
    }
    std::vector<std::size_t> correctedStarts;
    SyncConverter();
    for (const auto& phrase : converter_->Convert(corrected, {}, 0, {}, userDictionary_)) correctedStarts.push_back(phrase.begin);
    // Phrase starts outside the difference, in the reading's positions; one
    // inside it is phrased differently.
    const auto mapped = [&](const std::vector<std::size_t>& list, std::size_t size) {
        std::vector<std::size_t> out;
        for (const std::size_t start : list) {
            if (start > prefix && start < size - suffix) return std::optional<std::vector<std::size_t>>{};
            out.push_back(start <= prefix ? start : start - size + reading.size());
        }
        return std::optional<std::vector<std::size_t>>{out};
    };
    const auto before = mapped(starts, reading.size());
    const auto after = mapped(correctedStarts, corrected.size());
    return before && after && *before == *after;
}

}  // namespace tekito::japanese
