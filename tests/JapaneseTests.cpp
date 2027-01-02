#include "Foundation/DataPacks.h"
#include "Japanese/Text/Notation.h"
#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Conversion/JapaneseConverter.h"
#include "Japanese/Composition/JapaneseKeys.h"
#include "Modes/Mix/MixComposer.h"
#include "Japanese/Dictionary/JapaneseDictionary.h"
#include "Japanese/Learning/JapaneseLearning.h"
#include "Japanese/Learning/ReconstructLearner.h"
#include "Japanese/Dictionary/JapaneseUserDictionary.h"
#include "Japanese/Slips/KeyConverter.h"
#include "Japanese/Conversion/LanguageModel.h"
#include "Japanese/Conversion/Homophones.h"
#include "Japanese/Dictionary/Loanwords.h"
#include "Ai/AiJudge.h"
#include "Attribution/ChunkJudge.h"
#include "Japanese/Conversion/EnglishTies.h"
#include "English/CandidateEngine.h"
#include "English/EnglishSpelling.h"
#include "English/RankingData.h"
#include "English/UserDictionary.h"
#include "Japanese/Text/KanaText.h"
#include "Japanese/Text/KanjiSets.h"
#include "Japanese/Dictionary/Meanings.h"
#include "Japanese/Dictionary/PostalCodes.h"
#include "Japanese/Romaji/RomajiReader.h"
#include "Japanese/Romaji/RomajiTable.h"
#include "Japanese/Conversion/SentenceReranker.h"
#include "Foundation/NeuralMath.h"
#include "Japanese/Slips/KanaSlips.h"
#include "Foundation/SortedTsv.h"
#include "Special/SpecialConversions.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <set>
#include <string>
#include <string_view>

#include "English/ConversionEngine.h"
#include "English/EnglishSpelling.h"
#include "English/ExternalRankingProviders.h"
#include "Japanese/Text/WrittenForms.h"
#include "Japanese/Dictionary/UnusualReadings.h"
#include "Foundation/Utf8.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

using tekito::japanese::JapaneseComposer;
using tekito::mix::MixComposer;
using tekito::japanese::KanaForm;
using tekito::japanese::PunctuationStyle;
using tekito::japanese::RomajiTable;

std::string Utf8(std::wstring_view text) {
#if defined(_WIN32)
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr,
                                           0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length,
                        nullptr, nullptr);
    return out;
#else
    return tekito::utf8::Encode(text);
#endif
}

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

// Weights of known values for Mix's judge (ChunkJudge::SetWeights): the
// fitted ones weigh evidence these tests' small packs do not have, so what
// the tests expect follows from these instead.
tekito::japanese::AttributionWeights TestWeights(bool sentence) {
    tekito::japanese::AttributionWeights w;
    w.bias = -1;
    w.readable = -4;
    w.englishScore = 1;
    w.noJapanese = 4;
    w.ownForm = 3;
    w.englishThenJapanese = -6;
    w.slipMakesJapanese = -1;
    w.spelledScore = 1;
    w.englishBeforeSpelled = 1;
    w.particle = -6;
    w.englishRun = 4.5;
    w.japaneseInSentence = -1;
    w.grammarBefore = 3;
    w.englishBeforeScore = 1;
    if (sentence) {
        w.nextParticle = 3;
        w.nextWo = 3;
        w.japaneseAfter = -1;
        w.particleBeforeParticle = -6;
    }
    return w;
}

void UseTestWeights(tekito::japanese::ChunkJudge& judge) {
    judge.SetWeights(TestWeights(false), TestWeights(true));
}

void RequireText(std::wstring_view actual, std::wstring_view expected, const char* message) {
    if (actual != expected) {
        std::cerr << "FAILED: " << message << "\n  expected: " << Utf8(expected)
                  << "\n  actual:   " << Utf8(actual) << '\n';
        std::exit(1);
    }
}

std::unique_ptr<RomajiTable> LoadTable() {
    auto table = RomajiTable::Load(tekito::PackDirectory(L"japanese-romaji"));
    Require(table != nullptr, "the japanese-romaji pack loads");
    return table;
}

std::wstring Type(JapaneseComposer& composer, std::wstring_view keys) {
    for (wchar_t key : keys) composer.Insert(key);
    return composer.Preedit();
}

std::wstring Committed(const RomajiTable& table, std::wstring_view keys) {
    JapaneseComposer composer(&table);
    Type(composer, keys);
    return composer.Commit();
}

void TestKanaText() {
    using namespace tekito::japanese;
    RequireText(ToKatakana(L"がっこう、ゔぁ"), L"ガッコウ、ヴァ", "hiragana to katakana");
    RequireText(ToHiragana(L"ガッコウヴヵ"), L"がっこうゔゕ", "katakana to hiragana");
    RequireText(ToHalfWidthKatakana(L"がっこう"), L"ｶﾞｯｺｳ", "voiced kana become base plus mark");
    RequireText(ToHalfWidthKatakana(L"パーティー。"), L"ﾊﾟｰﾃｨｰ｡", "semi-voiced kana and punctuation");
    RequireText(ToHalfWidthKatakana(L"ヴＡ１"), L"ｳﾞA1", "vu and full-width ASCII");
    RequireText(ToFullWidthAscii(L"Ab 1!"), L"Ａｂ　１！", "ASCII to full-width");
    RequireText(ToHalfWidthAscii(L"Ａｂ　１！"), L"Ab 1!", "full-width back to ASCII");
    RequireText(ToKatakana(L"漢字abc"), L"漢字abc", "other text is left alone");
}

void TestRomajiChanges() {
    // The user's changes over the pack's rows, kept in a file.
    auto table = LoadTable();
    const std::vector<RomajiTable::Change> changes{{L"la", L"ら", L""}, {L"nn", L"", L""}, {L";", L"っ", L""}};
    table->ApplyChanges(changes);
    Require(table->Find(L"la") && table->Find(L"la")->output == L"ら", "a changed row types its kana");
    Require(!table->Find(L"nn"), "a row taken out is not used");
    Require(table->Find(L";") && table->Find(L";")->output == L"っ", "an added row types its kana");
    Require(table->PackRule(L"la") && table->PackRule(L"la")->output == L"ぁ", "the pack's own row is still known");
    const auto file = std::filesystem::temp_directory_path() / L"tekito-test-romaji.tsv";
    Require(RomajiTable::WriteChanges(file, changes), "changes are written");
    const auto read = RomajiTable::ReadChanges(file);
    Require(read.size() == 3 && read[1].input == L"nn" && read[1].output.empty(), "and read back, a taken-out row too");
    table->ApplyChanges({});
    Require(table->Find(L"nn") && table->Find(L"la")->output == L"ぁ", "no changes: the pack's table again");
    // Another IME's whole table: its differences, and what it leaves out.
    std::vector<RomajiTable::Change> other;
    for (const wchar_t* row : {L"ka", L"ki", L"ku", L"ke", L"ko"}) other.push_back({row, table->Find(row)->output, L""});
    other.push_back({L"la", L"ら", L""});
    const auto few = table->ChangesFor(other);
    Require(few.size() == 1 && few[0].input == L"la", "a few rows: only what differs");
    std::filesystem::remove(file);
}

void TestRomajiTable(const RomajiTable& table) {
    Require(table.Size() > 300, "the romaji table has the usual rows");
    const auto* ka = table.Find(L"ka");
    Require(ka && ka->output == L"か" && ka->pending.empty(), "ka is か");
    const auto* kk = table.Find(L"kk");
    Require(kk && kk->output == L"っ" && kk->pending == L"k", "kk is っ with k pending");
    Require(table.HasLongerInput(L"n") && table.HasLongerInput(L"ky"), "n and ky can continue");
    Require(!table.HasLongerInput(L"ka"), "ka is complete");
    RequireText(table.KeysFor(L"か"), L"ka", "か is typed ka, not ca");
    RequireText(table.KeysFor(L"し"), L"si", "し is typed with the shortest keys");

    // Flat ASCII trie Lookup() matches Find() + HasLongerInput(), including
    // after copy/move and non-ASCII fallback.
    for (const wchar_t* probe : {L"", L"k", L"ka", L"kk", L"ky", L"kya", L"n", L"nn", L"ltsu", L"zzz", L"あ"}) {
        const auto hit = table.Lookup(probe);
        Require(hit.rule == table.Find(probe), "Lookup().rule matches Find()");
        Require(hit.hasLonger == table.HasLongerInput(probe), "Lookup().hasLonger matches HasLongerInput()");
    }
    RomajiTable copied(table);
    RomajiTable moved(std::move(copied));
    Require(moved.Lookup(L"ka").rule && moved.Lookup(L"ka").rule->output == L"か" && !moved.Lookup(L"ka").hasLonger,
            "RomajiTable trie remains valid after copy and move");
    moved.ApplyChanges({{L"あ", L"い", L""}});
    Require(moved.Lookup(L"あ").rule && moved.Lookup(L"あ").rule->output == L"い",
            "RomajiTable falls back cleanly for non-ASCII keys");
    Require(moved.Lookup(L"ka").rule && moved.Lookup(L"ka").rule->output == L"か",
            "ASCII keys still resolve under non-ASCII fallback");
}

void TestRomajiConversion(const RomajiTable& table) {
    RequireText(Committed(table, L"konnnichiha"), L"こんにちは", "nn then ni");
    RequireText(Committed(table, L"shinbun"), L"しんぶん", "n before a consonant");
    RequireText(Committed(table, L"kanji"), L"かんじ", "n before j");
    RequireText(Committed(table, L"n'a"), L"んあ", "n' ends the n");
    RequireText(Committed(table, L"kitte"), L"きって", "doubled consonant");
    RequireText(Committed(table, L"matcha"), L"まっちゃ", "tch");
    RequireText(Committed(table, L"nyuusu"), L"にゅうす", "nyu");
    RequireText(Committed(table, L"fairu"), L"ふぁいる", "fa");
    RequireText(Committed(table, L"vaiorin"), L"ゔぁいおりん", "va and a final n");
    RequireText(Committed(table, L"desu."), L"です。", "period");
    RequireText(Committed(table, L"ra-men"), L"らーめん", "long vowel mark");
    RequireText(Committed(table, L"[a]"), L"「あ」", "brackets");
    RequireText(Committed(table, L"123"), L"１２３", "digits are full-width");
    RequireText(Committed(table, L"#"), L"＃", "the # row is a key, not a comment");
    RequireText(Committed(table, L"xtu"), L"っ", "small tsu");
    RequireText(Committed(table, L"kyk"), L"ｋｙｋ", "keys that never become kana stay as typed");

    JapaneseComposer composer(&table);
    RequireText(Type(composer, L"k"), L"ｋ", "a pending key shows full-width");
    RequireText(Type(composer, L"y"), L"ｋｙ", "two pending keys");
    RequireText(Type(composer, L"a"), L"きゃ", "kya");
    RequireText(Type(composer, L"n"), L"きゃｎ", "a final n waits");
    RequireText(composer.Commit(), L"きゃん", "commit settles the n");
    Require(!composer.IsComposing(), "commit clears the composition");
}

void TestEditing(const RomajiTable& table) {
    JapaneseComposer composer(&table);
    Type(composer, L"kya");
    composer.Backspace();
    RequireText(composer.Preedit(), L"き", "backspace removes one kana");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"ki", "the remaining kana keeps its keys");
    composer.Backspace();
    RequireText(composer.Preedit(), L"き", "backspace after F10 returns to kana");
    composer.Backspace();
    Require(!composer.IsComposing(), "deleting the last kana ends the composition");

    Type(composer, L"sh");
    composer.Backspace();
    RequireText(composer.Preedit(), L"ｓ", "backspace removes a pending key");
    composer.Cancel();
    Require(!composer.IsComposing(), "Esc drops typed text");
}

void TestCaret(const RomajiTable& table) {
    JapaneseComposer composer(&table);
    Type(composer, L"kyouha");
    Require(composer.CaretOffset() == 4, "the caret follows typing");
    composer.MoveCaret(-2);
    Require(composer.CaretOffset() == 2, "Left moves by kana");
    RequireText(Type(composer, L"ka"), L"きょかうは", "typing goes in at the caret");
    Require(composer.CaretOffset() == 3, "the caret is after what was typed");
    composer.Insert(L'k');
    RequireText(composer.Preedit(), L"きょかｋうは", "pending keys show at the caret");
    composer.Backspace();
    composer.Backspace();
    RequireText(composer.Preedit(), L"きょうは", "Backspace removes before the caret");
    composer.MoveCaret(-1);
    RequireText(Type(composer, L"a"), L"きあょうは", "the caret can stop inside きょ");
    composer.MoveCaret(-100);
    Require(composer.CaretOffset() == 0, "Home goes to the start");
    composer.Delete();
    RequireText(composer.Preedit(), L"あょうは", "Delete removes after the caret");
    composer.MoveCaret(100);
    Require(composer.CaretOffset() == 4, "End goes to the end");
    composer.Convert();
    composer.Cancel();
    RequireText(Type(composer, L"ne"), L"あょうはね", "after a conversion, typing goes on at the end");

    composer.Clear();
    RequireText(Type(composer, L"ktoba"), L"ｋとば", "a consonant without its vowel stays as typed");
    composer.MoveCaret(-2);
    RequireText(Type(composer, L"o"), L"ことば", "a vowel typed right after it later joins it");
    composer.Clear();
    RequireText(Type(composer, L"zhzjzkzl"), L"←↓↑→", "z and h, j, k, l type arrows");
    RequireText(Type(composer, L"z.z/"), L"←↓↑→…・", "and z with marks, marks");
    composer.Clear();
    // かな入力: kana come as kana, and the sound marks join the kana before them.
    RequireText(Type(composer, L"か゛き"), L"がき", "か then ゛ is が");
    RequireText(Type(composer, L"は゜"), L"がきぱ", "は then ゜ is ぱ");
    RequireText(Type(composer, L"う゛"), L"がきぱゔ", "う then ゛ is ゔ");
    RequireText(Type(composer, L"あ゛"), L"がきぱゔあ゛", "a mark that joins nothing stays");
    composer.Clear();
}

void TestConversionForms(const RomajiTable& table) {
    JapaneseComposer composer(&table);
    {
        // Up from the first candidate goes round to the forms of what was
        // typed: katakana, half-width katakana, the keys in both widths and
        // cases, small kana.
        JapaneseComposer one(&table);
        Type(one, L"a");
        one.Convert();
        std::wstring reached;
        for (int i = 0; i < 8; ++i) {
            one.PreviousCandidate();
            reached += one.Preedit() + L" ";
        }
        RequireText(reached, L"あ ア ｱ ａ Ａ a A ぁ ", "Up reaches the complete typed forms tail of a");
    }
    {
        // How a number converts first.
        using Style = JapaneseComposer::NumberStyle;
        JapaneseComposer number(&table);
        number.SetHalfWidthDigits(true);
        const auto converted = [&](std::wstring_view keys, Style style) {
            number.Clear();
            number.SetNumberStyle(style);
            Type(number, keys);
            number.Convert();
            return number.Preedit();
        };
        RequireText(converted(L"15", Style::AsTyped), L"15", "as typed: in the width digits are typed in");
        RequireText(converted(L"15", Style::FullWidth), L"１５", "full-width");
        RequireText(converted(L"3", Style::Mixed), L"３", "mixed: one digit full-width");
        RequireText(converted(L"15", Style::Mixed), L"15", "and more half-width");
        RequireText(converted(L"006", Style::Official), L"006", "digits from 0 are a code: none dropped");
        RequireText(converted(L"0120", Style::Kanji), L"0120", "nor written in kanji");
        number.SetHalfWidthDigits(false);
        RequireText(converted(L"15", Style::HalfWidth), L"15", "half-width, even typed full-width");
        // The marks between them follow: 1.1.1, not 1．1．1.
        RequireText(converted(L"1.1.1", Style::HalfWidth), L"1.1.1", "a decimal point as wide as the digits the style writes");
        RequireText(converted(L"3.14", Style::Official), L"3.14", "official documents' too");
        number.SetHalfWidthDigits(true);
        RequireText(converted(L"1.5", Style::FullWidth), L"１．５", "and full-width with full-width digits");
        number.SetHalfWidthDigits(false);
        // Typed with one digit full-width: as it shows before conversion.
        number.SetHalfWidthDigits(true);
        number.SetSingleDigitFullWidth(true);
        const auto typed = [&](std::wstring_view keys) {
            number.Clear();
            Type(number, keys);
            return number.Preedit();
        };
        RequireText(typed(L"3"), L"３", "one digit typed is full-width");
        RequireText(typed(L"15"), L"15", "two are half-width");
        RequireText(typed(L"1.5"), L"1.5", "a decimal is one number");
        RequireText(typed(L"3ko"), L"３こ", "a digit before kana too");
        RequireText(converted(L"3", Style::AsTyped), L"３", "and it converts as typed");
        number.SetSingleDigitFullWidth(false);
    }
    Type(composer, L"katakana");
    composer.Convert();
    Require(composer.IsConverted(), "Space converts");
    RequireText(composer.Preedit(), L"カタカナ", "Space gives katakana before the dictionary");
    composer.PreviousCandidate();
    RequireText(composer.Preedit(), L"かたかな", "Up goes round to hiragana");
    composer.Cancel();
    Require(!composer.IsConverted() && composer.IsComposing(), "Esc returns to the typed kana");
    RequireText(composer.Preedit(), L"かたかな", "the typed kana is kept");
    composer.Convert();
    {
        const auto* list = composer.FocusedCandidates();
        const auto has = [&](std::wstring_view text) {
            return list && std::any_of(list->begin(), list->end(), [&](const auto& c) { return c.text == text; });
        };
        Require(has(L"ｶﾀｶﾅ") && has(L"ｋａｔａｋａｎａ") && has(L"katakana"),
                "the list ends with half-width katakana and the keys in both widths");
        RequireText(list ? list->front().text : L"", L"カタカナ", "they come after the rest");
    }
    composer.Cancel();
    composer.SetTypedForms(false);
    composer.Convert();
    {
        const auto* list = composer.FocusedCandidates();
        Require(list && std::none_of(list->begin(), list->end(), [](const auto& c) { return c.text == L"katakana"; }),
                "with the typed forms off, the list does not end with them");
    }
    composer.Cancel();
    composer.SetTypedForms(true);

    composer.CycleKana();
    RequireText(composer.Preedit(), L"カタカナ", "Muhenkan: katakana");
    composer.CycleKana();
    RequireText(composer.Preedit(), L"ｶﾀｶﾅ", "Muhenkan: half-width katakana");
    composer.CycleKana();
    RequireText(composer.Preedit(), L"かたかな", "Muhenkan: back to hiragana");

    composer.Clear();
    Type(composer, L"Tekito");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"Tekito", "F10: as typed");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"TEKITO", "F10 again: upper case");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"Tekito", "F10 again: capitalized");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"tekito", "F10 again: lower case");
    composer.Transliterate(KanaForm::FullWidthAlphanumeric);
    RequireText(composer.Preedit(), L"Ｔｅｋｉｔｏ", "F9: full-width, as typed");
    composer.Transliterate(KanaForm::Katakana);
    RequireText(composer.Commit(), L"テキト", "F7: katakana, read from the keys");

    composer.SetFieldForm(KanaForm::Katakana);
    RequireText(Type(composer, L"furigana"), L"フリガナ", "a katakana field types katakana");
    composer.Clear();
    composer.SetFieldForm(std::nullopt);
    RequireText(Type(composer, L"furigana"), L"ふりがな", "other fields follow the input mode");
    composer.Clear();
}

void TestInputFormAndPunctuation(const RomajiTable& table) {
    JapaneseComposer composer(&table);
    composer.SetInputForm(KanaForm::Katakana);
    RequireText(Type(composer, L"tesuto"), L"テスト", "katakana input");
    composer.Convert();
    RequireText(composer.Preedit(), L"てすと", "Space from katakana input gives hiragana");
    composer.Clear();

    composer.SetInputForm(KanaForm::Hiragana);
    composer.SetPunctuationStyle(PunctuationStyle::CommaPeriod);
    RequireText(Committed(table, L"a,i."), L"あ、い。", "default marks");
    Type(composer, L"a,i.");
    RequireText(composer.Commit(), L"あ，い．", "comma and period");
    composer.SetPunctuationStyle(PunctuationStyle::CommaKuten);
    Type(composer, L"a,i.");
    RequireText(composer.Commit(), L"あ，い。", "comma and kuten");
}

struct MiniPack {
    tekito::japanese::JapaneseDictionary dictionary;
    tekito::japanese::ConnectionMatrix matrix;
};

std::unique_ptr<MiniPack> LoadMiniPack() {
    auto pack = std::make_unique<MiniPack>();
    const std::filesystem::path root = tekito::FindDataPack(TEKITO_TEST_DATA_DIR, L"japanese-mini");
    Require(pack->dictionary.Open(root / L"dictionary.bin"), "the test dictionary opens");
    Require(pack->matrix.Open(root / L"connection.bin"), "the test connection matrix opens");
    return pack;
}

std::wstring Joined(const std::vector<tekito::japanese::Phrase>& phrases, bool markPhrases) {
    std::wstring out;
    for (const auto& phrase : phrases) {
        if (markPhrases && !out.empty()) out += L'|';
        if (!phrase.candidates.empty()) out += phrase.candidates.front().text;
    }
    return out;
}

void DumpConversions(const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    for (const wchar_t* reading : {L"わたしのなまえはなかのです", L"きょうはいいてんきですね",
                                   L"にほんごをにゅうりょくする", L"かんじにへんかんします",
                                   L"あしたはあめがふるでしょう", L"とうきょうにすんでいます",
                                   L"ここではきものをぬぐ", L"きかいがとまる"}) {
        const auto phrases = converter.Convert(reading);
        std::cout << Utf8(reading) << " -> " << Utf8(Joined(phrases, true)) << '\n';
        for (const auto& phrase : phrases) {
            std::cout << "   ";
            for (std::size_t i = 0; i < phrase.candidates.size() && i < 8; ++i) {
                std::cout << ' ' << Utf8(phrase.candidates[i].text);
            }
            std::cout << '\n';
        }
    }
}

bool HasCandidate(const tekito::japanese::Phrase& phrase, std::wstring_view text, std::size_t within) {
    for (std::size_t i = 0; i < phrase.candidates.size() && i < within; ++i) {
        if (phrase.candidates[i].text == text) return true;
    }
    return false;
}

// Words added from a pack of their own (japanese-wikimedia), looked up with
// the dictionary's as one.
void TestAddedWords(const MiniPack& pack) {
    using tekito::japanese::DictionaryWord;
    const std::filesystem::path data(TEKITO_TEST_DATA_DIR);
    tekito::japanese::JapaneseDictionary dictionary;
    Require(dictionary.Open(data / L"japanese-mini" / L"dictionary.bin"), "the test dictionary opens again");
    Require(!dictionary.AddWords(data / L"japanese-mini" / L"connection.bin") && !dictionary.HasAddedWords(),
            "a file that is not a dictionary adds nothing");
    Require(dictionary.AddWords(data / L"japanese-mini-wikimedia" / L"dictionary.bin"), "the added words open");

    // A reading only the added words have.
    const auto added = dictionary.Find(dictionary.Encode(L"てんきなかの"));
    Require(added.has_value() && *added >= pack.dictionary.KeyCount(), "a reading of the added words is found after the dictionary's");
    std::wstring surfaces;
    dictionary.ForEachWord(*added, [&](const DictionaryWord& word) { surfaces += dictionary.Surface(word, L"てんきなかの"); });
    RequireText(surfaces, L"天気中野", "its word is written as added");
    RequireText(dictionary.KeyText(*added), L"てんきなかの", "and its key reads so");

    // A reading both have: one record, the words cheapest first.
    const auto shared = dictionary.Find(dictionary.Encode(L"きかい"));
    Require(shared.has_value() && *shared < pack.dictionary.KeyCount(), "a reading both have is the dictionary's record");
    bool machine = false, addedWord = false, sorted = true;
    int previousCost = -1;
    dictionary.ForEachWord(*shared, [&](const DictionaryWord& word) {
        const auto text = dictionary.Surface(word, L"きかい");
        machine = machine || text == L"機械";
        addedWord = addedWord || (text == L"奇械" && word.added);
        sorted = sorted && static_cast<int>(word.cost) >= previousCost;
        previousCost = word.cost;
    });
    Require(machine && addedWord && sorted, "it has the dictionary's words and the added one, cheapest first");
    std::size_t stored = 0;
    dictionary.ForEachStoredWord(*shared, [&](const DictionaryWord& word) { stored += word.added ? 100 : 1; });
    Require(stored > 0 && stored < 100, "the record holds only the dictionary's own words");

    // Prefixes from both, shortest first, a shared key once.
    std::vector<std::size_t> lengths;
    dictionary.CommonPrefixSearch(dictionary.Encode(L"てんきなかのです"),
                                  [&](std::size_t length, std::uint32_t) { lengths.push_back(length); });
    Require(std::is_sorted(lengths.begin(), lengths.end()) &&
                std::adjacent_find(lengths.begin(), lengths.end()) == lengths.end() &&
                std::find(lengths.begin(), lengths.end(), 6) != lengths.end(),
            "prefixes come shortest first, each once, the added word among them");
    const auto ranges = dictionary.PrefixRanges(dictionary.Encode(L"てんき"));
    Require(ranges[1].second > ranges[1].first, "the added words have keys from てんき on");

    tekito::japanese::JapaneseConverter converter(dictionary, pack.matrix);
    const auto predictions = converter.Predict(L"てんきな", 10);
    Require(std::any_of(predictions.begin(), predictions.end(), [](const auto& p) { return p.text == L"天気中野"; }),
            "an added word is predicted");

    // A second file added after the first (the same words stand in for
    // another pack's): its records come after, its words are its own.
    Require(dictionary.AddWords(data / L"japanese-mini-wikimedia" / L"dictionary.bin"), "a second file adds too");
    Require(dictionary.KeyCount() > *added + 1 && dictionary.PrefixRanges(dictionary.Encode(L"てんき")).size() == 3,
            "the second file's records come after the first's");
    std::size_t second = 0;
    std::wstring written;
    dictionary.ForEachWord(*added, [&](const DictionaryWord& word) {
        second += word.added == 2;
        written += dictionary.Surface(word, L"てんきなかの");
    });
    Require(second == 1, "a key both added files have holds both their words");
    RequireText(written, L"天気中野天気中野", "each written as its file has it");

    // Pre-narrowed PrefixCursor & Base-only prefix search parity.
    tekito::japanese::ReadingCodes fullCodes;
    dictionary.EncodeInto(L"てんきなかのです", fullCodes);
    const auto prefixCodes = dictionary.Encode(L"てんき");
    const auto cursor = dictionary.NarrowPrefix(prefixCodes);
    Require(cursor.hasLonger, "NarrowPrefix finds longer keys in added files");
    std::vector<std::size_t> fromLengths;
    dictionary.ForEachCommonPrefixFrom(cursor, fullCodes, 4, [&](std::size_t length, std::uint32_t, auto&&) {
        fromLengths.push_back(length);
    });
    Require(std::find(fromLengths.begin(), fromLengths.end(), 6) != fromLengths.end(),
            "ForEachCommonPrefixFrom finds added key longer than prefix");
    const auto baseCursor = dictionary.NarrowPrefixBase(prefixCodes);
    std::vector<std::size_t> baseFromLengths;
    dictionary.ForEachCommonPrefixBaseFrom(baseCursor, fullCodes, 4, [&](std::size_t length, std::uint32_t, auto&&) {
        baseFromLengths.push_back(length);
    });
    Require(std::find(baseFromLengths.begin(), baseFromLengths.end(), 6) == baseFromLengths.end(),
            "ForEachCommonPrefixBaseFrom skips added-only keys");
}

void TestDictionary(const MiniPack& pack) {
    const auto& dictionary = pack.dictionary;
    const auto record = dictionary.Find(dictionary.Encode(L"きかい"));
    Require(record.has_value(), "the dictionary has きかい");
    bool machine = false, chance = false;
    int previousCost = -1;
    bool sorted = true;
    dictionary.ForEachWord(*record, [&](const tekito::japanese::DictionaryWord& word) {
        const auto text = dictionary.Surface(word, L"きかい");
        machine = machine || text == L"機械";
        chance = chance || text == L"機会";
        sorted = sorted && static_cast<int>(word.cost) >= previousCost;
        previousCost = word.cost;
    });
    Require(machine && chance, "きかい has both 機械 and 機会");
    Require(sorted, "words come cheapest first");
    Require(!dictionary.Find(dictionary.Encode(L"きかいがとまるよ")), "an unknown reading is not found");

    std::size_t prefixes = 0;
    dictionary.CommonPrefixSearch(dictionary.Encode(L"きかいが"), [&](std::size_t length, std::uint32_t) {
        Require(length >= 1 && length <= 4, "prefix lengths stay within the reading");
        ++prefixes;
    });
    Require(prefixes >= 2, "き and きかい are prefixes of きかいが");

    Require(pack.matrix.IsBoundary(0, 1) && pack.matrix.Cost(0, 0) >= 0,
            "the start of the text is a phrase boundary");
}

// The homophones pack's words and its counters (counters.tsv: 畳 with 部屋),
// each looked up apart; a pack without counters.tsv has none.
void TestHomophoneCounters() {
    const auto pack = std::filesystem::temp_directory_path() / L"tekito-test-homophones";
    std::filesystem::create_directories(pack);
    std::ofstream(pack / L"contexts.tsv", std::ios::binary) << "信任 内閣\t3.50\n";
    {
        tekito::japanese::Homophones homophones;
        Require(homophones.Open(pack) && !homophones.HasCounters(), "a homophones pack without counters opens");
        Require(homophones.Weight(L"信任", L"内閣") == 3.5 && !homophones.CounterWeight(L"畳", L"部屋"),
                "its words have weights, counters none");
    }
    std::ofstream(pack / L"counters.tsv", std::ios::binary) << "条 憲法\t5.90\n畳 和室\t6.74\n畳 部屋\t4.02\n";
    {
        tekito::japanese::Homophones homophones;
        Require(homophones.Open(pack) && homophones.HasCounters(), "and with counters.tsv");
        Require(homophones.CounterWeight(L"畳", L"部屋") == 4.02 && !homophones.CounterWeight(L"条", L"部屋") &&
                    !homophones.Weight(L"畳", L"部屋"),
                "a counter's words are its own (畳 with 部屋, not 条)");
    }
    std::error_code ignored;
    std::filesystem::remove_all(pack, ignored);
}

void TestDamagedPacks() {
    const auto source = std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-mini" / L"dictionary.bin";
    const auto damaged = std::filesystem::temp_directory_path() / L"tekito-damaged-dictionary.bin";
    std::error_code error;
    std::filesystem::copy_file(source, damaged, std::filesystem::copy_options::overwrite_existing, error);
    Require(!error, "the test dictionary copies");
    std::filesystem::resize_file(damaged, std::filesystem::file_size(damaged) / 2, error);
    tekito::japanese::JapaneseDictionary dictionary;
    Require(!dictionary.Open(damaged), "a truncated dictionary does not open");
    {
        std::ofstream garbage(damaged, std::ios::binary | std::ios::trunc);
        garbage << std::string(4096, 'x');
    }
    Require(!dictionary.Open(damaged), "a file that is not a dictionary does not open");
    tekito::japanese::ConnectionMatrix matrix;
    Require(!matrix.Open(damaged), "a file that is not a matrix does not open");
    Require(!dictionary.Open(std::filesystem::temp_directory_path() / L"tekito-missing.bin"),
            "a missing dictionary does not open");
    std::filesystem::remove(damaged, error);
}

void TestConversion(const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    RequireText(Joined(converter.Convert(L"わたしのなまえはなかのです"), true), L"私の|名前は|中野です",
                "a sentence splits into phrases and converts");
    RequireText(Joined(converter.Convert(L"ここではきものをぬぐ"), true), L"ここでは|着物を|脱ぐ",
                "the likelier split wins");

    // A word the dictionary lacks, shaped like a borrowed one: katakana.
    const auto borrowed = converter.Convert(L"ぐろっくです");
    Require(!borrowed.empty() && !borrowed[0].candidates.empty() &&
                borrowed[0].candidates.front().text.starts_with(L"グロック"),
            "kana ending like a borrowed word (っく) convert to one katakana word");

    const auto kanji = converter.Convert(L"かんじにへんかんします");
    Require(kanji.size() == 2 && HasCandidate(kanji[0], L"漢字に", 3),
            "漢字に is among the first candidates of かんじに");
    const auto machine = converter.Convert(L"きかいがとまる");
    Require(HasCandidate(machine[0], L"機械が", 3) && HasCandidate(machine[0], L"機会が", 3),
            "homophones are offered for the phrase");
    for (const auto& phrase : machine) {
        const auto reading = std::wstring_view(L"きかいがとまる").substr(phrase.begin, phrase.length);
        Require(HasCandidate(phrase, reading, 100) &&
                    HasCandidate(phrase, tekito::japanese::ToKatakana(reading), 100),
                "every phrase can stay in hiragana or katakana");
    }

    const std::size_t fixed[] = {5};
    const auto resized = converter.Convert(L"きかいがとまる", fixed);
    Require(!resized.empty() && resized[0].begin == 0 && resized[0].length == 5,
            "a fixed phrase length is kept");
    Require(resized.size() == 2 && resized[1].begin == 5 && resized[1].length == 2,
            "the rest is converted after the fixed phrase");

    RequireText(Joined(converter.Convert(L"ＴＥＫＩＴＯです"), false).substr(0, 6), L"ＴＥＫＩＴＯ",
                "letters the dictionary does not know stay as typed");
    Require(converter.Convert(L"").empty(), "nothing to convert gives no phrases");
}

void TestReadingAlternationsInConversion(const MiniPack& pack) {
    tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    converter.SetReadingAlternations(tekito::japanese::ReadingAlternationCosts{});
    RequireText(Joined(converter.Convert(L"わたしのなまえわなかのです"), true), L"私の|名前は|中野です",
                "わ typed for the particle は reads as it");
    RequireText(Joined(converter.Convert(L"わたしのなまえはなかのです"), true), L"私の|名前は|中野です",
                "kana typed as the dictionary reads them convert as before");
    converter.UseReadingAlternations(false);
    Require(Joined(converter.Convert(L"わたしのなまえわなかのです"), true) != L"私の|名前は|中野です",
            "with them off, わ stays わ");
}

void TestReadingAlternations() {
    using tekito::japanese::ReadingAlternationKind;
    const auto has = [](std::wstring_view reading, std::size_t at, wchar_t with, ReadingAlternationKind kind) {
        std::vector<tekito::japanese::ReadingAlternation> found;
        tekito::japanese::ReadingAlternationsAt(reading, at, found);
        return std::any_of(found.begin(), found.end(), [&](const auto& a) { return a.with == with && a.kind == kind; });
    };
    Require(has(L"とうり", 1, L'お', ReadingAlternationKind::LongO) && has(L"がっこお", 3, L'う', ReadingAlternationKind::LongO),
            "おう and おお for each other");
    Require(has(L"せんせえ", 3, L'い', ReadingAlternationKind::LongE) && has(L"ねいさん", 1, L'え', ReadingAlternationKind::LongE),
            "えい and ええ for each other");
    Require(has(L"きずく", 1, L'づ', ReadingAlternationKind::Voiced) && has(L"てじか", 1, L'ぢ', ReadingAlternationKind::Voiced),
            "ず and じ for づ and ぢ");
    Require(has(L"こんいちわ", 2, L'に', ReadingAlternationKind::AfterN), "a vowel after ん for the な row (konnichiwa)");
    Require(has(L"なまえわ", 3, L'は', ReadingAlternationKind::Particle) && has(L"がっこうえ", 4, L'へ', ReadingAlternationKind::Particle),
            "わ and え for the particles");
    Require(!has(L"ほんお", 2, L'を', ReadingAlternationKind::Particle), "not お for を (おめでとう)");
    Require(!has(L"かう", 1, L'お', ReadingAlternationKind::LongO) && !has(L"う", 0, L'お', ReadingAlternationKind::LongO),
            "no long vowel without the vowel before");
    Require(tekito::japanese::KanaVowel(L'ょ') == L'お' && tekito::japanese::KanaVowel(L'ん') == 0, "the vowel a kana ends in");

    tekito::japanese::ReadingAlternationCosts costs;
    Require(costs.Set("long-o=1234") && costs.Cost(ReadingAlternationKind::LongO) == 1234, "a cost set by name");
    Require(costs.Set("loanword=1500") && costs.Cost(ReadingAlternationKind::Loanword) == 1500, "loanword cost set by name");
    Require(!costs.Set("long-x=1") && !costs.Set("long-o=") && !costs.Set("long-o"), "unknown names and numbers refused");

    const auto hasSpan = [](std::wstring_view reading, std::size_t at, std::size_t consume, std::wstring_view with) {
        std::vector<tekito::japanese::ReadingSpanAlternation> found;
        tekito::japanese::ReadingSpanAlternationsAt(reading, at, found);
        return std::any_of(found.begin(), found.end(), [&](const auto& a) {
            return a.consume == consume && a.with == with && a.kind == ReadingAlternationKind::Loanword;
        });
    };
    Require(hasSpan(L"うえぶさいと", 0, 2, L"うぇ"), "large-vowel loanword glide (うえ -> うぇ)");
    Require(hasSpan(L"ちっしゅ", 0, 1, L"てぃ") && hasSpan(L"てぃっしゅ", 0, 2, L"ち"), "variable-length ち <-> てぃ");
    Require(hasSpan(L"ばいおりん", 0, 1, L"ゔぁ") && hasSpan(L"ゔぁいおりん", 0, 2, L"ば"), "ば行 <-> ゔ行");
    Require(hasSpan(L"しゅみれーしょん", 0, 3, L"しみゅ"), "palatal-glide metathesis (しゅみ -> しみゅ)");
    Require(hasSpan(L"さんどいっち", 3, 1, L"うぃ") && !hasSpan(L"あおい", 2, 1, L"うぃ"), "context-gated い -> うぃ");
}

std::wstring SegmentsText(const JapaneseComposer& composer) {
    std::wstring out;
    for (const auto& segment : composer.Segments()) {
        if (!out.empty()) out += L'|';
        if (segment.focused) out += L'*';
        out += segment.text;
    }
    return out;
}

void TestComposerConversion(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);

    Type(composer, L"watashinonamaehanakanodesu");
    composer.Convert();
    RequireText(SegmentsText(composer), L"*私の|名前は|中野です", "Space converts into phrases");
    Require(!composer.IsCandidateListOpen(), "the first Space does not open the list");
    composer.Convert();
    Require(composer.IsCandidateListOpen(), "the second Space opens the list");
    Require(composer.FocusedSelection() == 1, "the second Space picks the next candidate");
    composer.PreviousCandidate();
    RequireText(SegmentsText(composer), L"*私の|名前は|中野です", "Shift+Space goes back");
    composer.SelectCandidate(0);
    Require(!composer.IsCandidateListOpen(), "choosing a candidate closes the list");

    composer.MoveFocus(1);
    RequireText(SegmentsText(composer), L"私の|*名前は|中野です", "Right moves to the next phrase");
    composer.Transliterate(KanaForm::Katakana);
    RequireText(SegmentsText(composer), L"私の|*ナマエハ|中野です", "F7 writes the focused phrase in katakana");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(SegmentsText(composer), L"私の|*namaeha|中野です", "F10 gives the keys typed for the phrase");
    composer.MoveFocus(5);
    RequireText(SegmentsText(composer), L"私の|namaeha|*中野です", "focus stops at the last phrase");

    composer.MoveFocus(-5);
    composer.ResizeFocus(-1);
    const auto resized = SegmentsText(composer);
    Require(resized.starts_with(L"*私|の"), "Shift+Left shortens the focused phrase to わたし");
    composer.ResizeFocus(-10);
    RequireText(SegmentsText(composer), resized, "a phrase cannot shrink below one character");
    composer.ResizeFocus(1);
    Require(SegmentsText(composer).starts_with(L"*私の|"), "Shift+Right gives the character back");

    composer.Cancel();
    Require(composer.IsComposing() && !composer.IsConverted(), "Esc goes back to the kana");
    composer.Convert();
    RequireText(composer.Commit(), L"私の名前は中野です", "Enter commits every phrase");
    Require(!composer.IsComposing(), "committing clears the composition");

    Type(composer, L"kikaigatomaru");
    composer.Convert();
    const auto* candidates = composer.FocusedCandidates();
    Require(candidates && candidates->size() >= 3, "the focused phrase has candidates");
    composer.Insert(L'a');
    Require(!composer.IsConverted(), "typing after a conversion starts typing again");
}

// Rows the same but for width take its tag; the usual kana forms none.
void TestWidthMarks() {
    using Row = tekito::japanese::CandidateList::Row;
    using Width = Row::Width;
    std::vector<Row> rows;
    for (const wchar_t* text : {L"公園", L"KOUEN", L"\xFF2B\xFF2F\xFF35\xFF25\xFF2E", L"\xFF7A\xFF73\xFF74\xFF9D",
                                L"\x30B3\x30A6\x30A8\x30F3", L"\x3053\x3046\x3048\x3093", L"Kouen"}) {
        Row row;
        row.text = text;
        rows.push_back(std::move(row));
    }
    tekito::japanese::MarkWidths(rows);
    Require(rows[0].width == Width::None, "a word with no twin takes no tag");
    Require(rows[1].width == Width::Half && rows[2].width == Width::Full, "KOUEN and its full-width twin");
    Require(rows[3].width == Width::Half, "half-width katakana beside its usual form");
    Require(rows[4].width == Width::None && rows[5].width == Width::None, "katakana and hiragana as usually written");
    Require(rows[6].width == Width::None, "another case is no twin");
}

// A punctuation mark is typed like any other key: nothing commits until
// the user commits (Enter, or typing on after a conversion).
void TestMarksDoNotCommit(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyPress;
    using Key = tekito::keys::Key;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    const tekito::japanese::KeyOptions options;
    std::wstring committed;
    for (const wchar_t key : std::wstring_view(L"watashinonamaehanakanodesu.")) {
        const KeyPress p = KeyPress::Typing(key);
        const auto command = tekito::japanese::TranslateKey(composer, p, options);
        if (!command) continue;
        const auto outcome = tekito::japanese::ApplyKey(composer, *command);
        if (outcome.committed) committed += *outcome.committed;
    }
    Require(committed.empty() && composer.IsComposing() && composer.Preedit().ends_with(L"\x3002"),
            "。 is typed on; nothing is committed");
    for (const bool live : {false, true}) {
        JapaneseComposer typed(&table);
        typed.SetConverter(&converter);
        typed.SetLiveConversion(live);
        Type(typed, L"watashi.ha");
        Require(typed.IsComposing() && typed.Preedit().find(L'\x3002') != std::wstring::npos,
                "typing on after 。 keeps it in the text");
    }
}

// The list's pages: the first in one column, numbered; the pages after it
// in columns, down then across, with the keys going by them.
void TestListColumns(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyPress;
    using tekito::japanese::ListPageOf;
    using Key = tekito::keys::Key;
    const auto first = ListPageOf(3, 50, 12);
    Require(first.start == 0 && first.count == 12 && !first.columns, "the first page: twelve in one column");
    const auto second = ListPageOf(12, 50, 12);
    Require(second.start == 12 && second.count == 36 && second.columns, "the second: three columns of twelve");
    const auto third = ListPageOf(48, 50, 12);
    Require(third.start == 48 && third.count == 2 && third.columns, "the third: what is left");

    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    tekito::japanese::KeyOptions options;
    options.pageSize = 2;
    const auto press = [](Key key, bool shift = false) {
        return KeyPress::Of(key, shift ? tekito::keys::kShift : 0);
    };
    const auto hit = [&](const KeyPress& key) {
        const auto command = tekito::japanese::TranslateKey(composer, key, options);
        if (!command) return false;
        (void)tekito::japanese::ApplyKey(composer, *command);
        return true;
    };
    for (const wchar_t key : std::wstring_view(L"nakano")) {
        const KeyPress p = KeyPress::Typing(key);
        hit(p);
    }
    hit(press(Key::Space));
    hit(press(Key::Space));
    const auto* candidates = composer.FocusedCandidates();
    Require(composer.IsCandidateListOpen() && candidates && candidates->size() >= 5, "なかの has a long list");
    const std::size_t size = candidates->size();
    Require(hit(press(Key::Tab)) && composer.FocusedSelection() == 2, "Tab goes into the columns");
    auto list = tekito::japanese::CandidateListFor(composer, options.pageSize);
    Require(list.pageStart == 2 && list.columnRows == 2 && list.count == std::min<std::size_t>(6, size - 2) &&
                list.rows[2].number == 0 && list.rows[0].number == 1,
            "the columns unnumbered, the first page numbered");
    // On a multi-column page, Left and Right step across columns (Shift still
    // resizes); on the first page, Left and Right move between phrases.
    const auto actionOf = [&](const KeyPress& key) {
        const auto command = tekito::japanese::TranslateKey(composer, key, options);
        return command ? command->action : tekito::japanese::KeyCommand::Action::Nothing;
    };
    using Action = tekito::japanese::KeyCommand::Action;
    Require(actionOf(press(Key::Right)) == Action::NextCandidate &&
                actionOf(press(Key::Left)) == Action::PreviousCandidate &&
                actionOf(press(Key::Right, true)) == Action::Resize,
            "on a multi-column page, Left and Right step columns and Shift resizes");
    Require(hit(press(Key::Up)) && hit(press(Key::Up)) && composer.FocusedSelection() == 0, "Up back to the top");
    Require(actionOf(press(Key::Right)) == Action::MoveFocus && actionOf(press(Key::Left)) == Action::MoveFocus &&
                actionOf(press(Key::Right, true)) == Action::Resize,
            "on the first page, Left and Right move between phrases and Shift resizes");
    const KeyPress digit = KeyPress::Typing(L'2');
    Require(hit(press(Key::Tab)) && composer.FocusedSelection() == 2, "Tab again");
    Require(hit(press(Key::Tab, true)) && composer.FocusedSelection() == 0, "Shift+Tab back to the top");
    Require(hit(press(Key::PageDown)) && composer.FocusedSelection() == 2, "PageDown: the columns");
    Require(hit(press(Key::PageUp)) && composer.FocusedSelection() == 0, "PageUp: the first page");
    Require(hit(press(Key::Down)) && hit(press(Key::Down)) && composer.FocusedSelection() == 2,
            "Down from the first page's last row goes on into the columns");
    Require(hit(digit) && composer.IsCandidateListOpen() && composer.FocusedSelection() == 2,
            "a digit in the columns stays with the list");
    Require(hit(press(Key::Up)) && composer.FocusedSelection() == 1, "Up from the columns' top: the first page");
    // The ends of the list go round, as Space does, and the text stays.
    Require(hit(press(Key::End)) && composer.IsCandidateListOpen() && composer.FocusedSelection() == size - 1,
            "End: the last candidate");
    Require(hit(press(Key::Tab)) && composer.IsCandidateListOpen() && composer.FocusedSelection() == 0,
            "Tab from the last candidate: round to the first");
    Require(hit(press(Key::Home)) && composer.IsCandidateListOpen() && composer.FocusedSelection() == 0,
            "Home: the first candidate");
    const auto lastPage = tekito::japanese::ListPageOf(size - 1, size, options.pageSize);
    Require(hit(press(Key::PageUp)) && composer.IsCandidateListOpen() && composer.FocusedSelection() == lastPage.start,
            "PageUp from the first page: the last page");
    Require(hit(press(Key::PageDown)) && composer.IsCandidateListOpen() && composer.FocusedSelection() == 0,
            "PageDown from the last page: the first");
}

// What each key does in Japanese mode (JapaneseKeys.h), as the text service
// and the testbed carry it out.
void TestKeys(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyPress;
    using Action = KeyCommand::Action;
    using Key = tekito::keys::Key;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    const tekito::japanese::KeyOptions options;
    const auto press = [](Key key, bool shift = false) {
        return KeyPress::Of(key, shift ? tekito::keys::kShift : 0);
    };
    const auto type = [](wchar_t character) {
        return KeyPress::Typing(character);
    };
    // Carries out what `key` does; whether it did anything.
    const auto hit = [&](const KeyPress& key, tekito::japanese::KeyOutcome* outcome = nullptr) {
        const auto command = tekito::japanese::TranslateKey(composer, key, options);
        if (!command) return false;
        const auto result = tekito::japanese::ApplyKey(composer, *command);
        if (outcome) *outcome = result;
        return true;
    };
    const auto action = [&](const KeyPress& key) {
        const auto command = tekito::japanese::TranslateKey(composer, key, options);
        return command ? std::optional<Action>(command->action) : std::nullopt;
    };

    Require(!action(press(Key::Tab)), "Tab with nothing typed is the application's");
    Type(composer, L"kana");
    Require(action(press(Key::Tab)) == Action::ShowCandidates, "Tab while typing shows the candidates");
    hit(press(Key::Tab));
    Require(composer.IsConverted() && composer.IsCandidateListOpen(), "converted, with the list open");
    Require(action(press(Key::Tab)) == Action::NextCandidate, "Tab then steps through them");
    Require(action(press(Key::Tab, true)) == Action::PreviousCandidate, "Shift+Tab goes back");
    composer.Clear();
    Require(!action(press(Key::Enter)), "Enter with nothing typed is the application's");
    Require(!action(press(Key::Backspace)), "so is Backspace");
    Require(action(press(Key::Space)) == Action::InsertOutside, "Space with nothing typed types a full-width space");
    Require(!action(press(Key::Space, true)), "Shift+Space types the application's half-width one");
    tekito::japanese::KeyOutcome outcome;
    Require(hit(press(Key::Space), &outcome) && outcome.outside == L"\x3000", "the space is full-width");

    for (const wchar_t key : std::wstring_view(L"watashinonamaehanakanodesu")) Require(hit(type(key)), "letters type");
    RequireText(composer.Preedit(), L"わたしのなまえはなかのです", "letters become kana");
    Require(action(press(Key::Left)) == Action::MoveCaret, "Left moves the caret before conversion");
    KeyPress shortcut = type(L'c');
    shortcut.chord.modifiers |= tekito::keys::kCtrl;
    const auto commitAndPass = tekito::japanese::TranslateKey(composer, shortcut, options);
    Require(commitAndPass && commitAndPass->action == Action::Commit && commitAndPass->letKeyThrough,
            "a shortcut commits the text and goes on to the application");

    Require(hit(press(Key::Space)), "Space converts");
    RequireText(SegmentsText(composer), L"*私の|名前は|中野です", "into phrases");
    Require(tekito::japanese::CandidateListFor(composer, 9).kind == tekito::japanese::CandidateList::Kind::None,
            "the first Space shows no list");
    Require(action(press(Key::Left)) == Action::MoveFocus, "Left moves between phrases once converted");
    Require(action(press(Key::Left, true)) == Action::Resize, "Shift+Left resizes the phrase");
    Require(action(press(Key::Space, true)) == Action::PreviousCandidate, "Shift+Space goes back");
    Require(hit(press(Key::Space)), "Space again");
    const auto list = tekito::japanese::CandidateListFor(composer, 9);
    Require(list.kind == tekito::japanese::CandidateList::Kind::Candidates && list.selected == 1u &&
                list.pageStart == 0 && list.count == std::min<std::size_t>(9, list.rows.size()) &&
                list.rows.front().number == 1,
            "the second Space opens the list on the next candidate");
    Require(hit(type(L'1')), "1 chooses from the list");
    Require(!composer.IsCandidateListOpen() && composer.FocusedSelection() == 0, "the first row");
    Require(hit(type(L'k'), &outcome) && outcome.committed == L"私の名前は中野です",
            "typing on commits the conversion");
    RequireText(composer.Preedit(), L"ｋ", "and starts anew");
    Require(hit(press(Key::Escape)) && !composer.IsComposing(), "Esc drops what was typed");

    for (const wchar_t key : std::wstring_view(L"nakano")) hit(type(key));
    Require(action(press(Key::Up)) == Action::Commit, "Up before conversion commits");
    Require(tekito::japanese::TranslateKey(composer, press(Key::Up), options)->letKeyThrough,
            "and moves on in the application");
    Require(hit(press(Key::Enter), &outcome) && outcome.committed == L"なかの" && !composer.IsComposing(),
            "Enter commits the kana");

    composer.SetPredictionEnabled(true);
    for (const wchar_t key : std::wstring_view(L"ariga")) hit(type(key));
    // Plan A: predictions shown while typing carry no numbers and digits still type digits.
    const auto passivePredictions = tekito::japanese::CandidateListFor(composer, 9, true);
    Require(passivePredictions.kind == tekito::japanese::CandidateList::Kind::Predictions &&
                !passivePredictions.selected.has_value() && passivePredictions.rows.front().number == 0u,
            "passive predictions hide numbers before stepping into the list");
    Require(action(type(L'1')) == Action::Insert,
            "digit 1 types a digit before stepping into predictions");
    Require(action(press(Key::Tab)) == Action::NextPrediction, "Tab steps into the predictions");
    hit(press(Key::Tab));
    const auto predictions = tekito::japanese::CandidateListFor(composer, 9, true);
    Require(predictions.kind == tekito::japanese::CandidateList::Kind::Predictions && predictions.selected == 0u &&
                predictions.rows.front().number == 1u,
            "stepping into predictions shows numbers 1-9");
    Require(action(press(Key::Escape)) == Action::ClearPrediction, "Esc steps out of the predictions first");
    // With numberKeys off, predictions show no numbers and digits do not pick.
    const auto hiddenPredNums = tekito::japanese::CandidateListFor(composer, 9, false);
    Require(hiddenPredNums.rows.front().number == 0u, "numberKeys off hides prediction numbers");
    {
        auto noNums = options;
        noNums.numberKeys = false;
        const auto cmd = tekito::japanese::TranslateKey(composer, type(L'1'), noNums);
        Require(cmd && cmd->action == Action::Insert, "numberKeys off leaves digits as Insert in predictions");
    }
    // Pressing 1 while navigating predictions picks and commits the first prediction.
    Require(hit(type(L'1'), &outcome) && outcome.committed == predictions.rows.front().text && !composer.IsComposing(),
            "digit 1 commits the first prediction once stepped into predictions");

    // Converted list with numberKeys off hides numbers and does not intercept digits.
    Type(composer, L"watashinonamaehanakanodesu");
    hit(press(Key::Space));
    hit(press(Key::Space));
    Require(composer.IsCandidateListOpen(), "candidate list is open");
    const auto noNumCandidates = tekito::japanese::CandidateListFor(composer, 12, false);
    Require(noNumCandidates.rows.front().number == 0u, "numberKeys off hides candidate numbers");
    {
        auto noNums = options;
        noNums.numberKeys = false;
        const auto cmd = tekito::japanese::TranslateKey(composer, type(L'1'), noNums);
        Require(cmd && cmd->action == Action::Insert, "numberKeys off leaves digits as Insert in candidate list");
    }
    composer.Clear();

    // The keys' table decides: Ctrl+U to Ctrl+T as F6 to F10 while typing,
    // the application's otherwise; a changed table changes what they do.
    const auto ctrl = [](wchar_t letter) { return KeyPress::Of(tekito::keys::KeyTyping(letter), tekito::keys::kCtrl); };
    Require(!action(ctrl(L'i')), "Ctrl+I with nothing typed is the application's");
    Type(composer, L"kana");
    const auto katakana = tekito::japanese::TranslateKey(composer, ctrl(L'i'), options);
    Require(katakana && katakana->action == Action::Transliterate &&
                katakana->form == tekito::japanese::KanaForm::Katakana,
            "Ctrl+I makes it katakana, as F7");
    const auto changed = tekito::keys::WithChanges(tekito::keys::DefaultKeymap(),
                                                   L"+ Composing Ctrl+J ToKatakana\n"
                                                   L"- Composing Ctrl+I\n"
                                                   L"+ Composition Enter Convert\n");
    auto remapped = options;
    remapped.keymap = &changed;
    const auto with = [&](const KeyPress& key) {
        const auto command = tekito::japanese::TranslateKey(composer, key, remapped);
        return command ? std::optional<Action>(command->action) : std::nullopt;
    };
    Require(with(ctrl(L'j')) == Action::Transliterate, "a key given an operation does it");
    const auto passed = tekito::japanese::TranslateKey(composer, ctrl(L'i'), remapped);
    Require(passed && passed->action == Action::Commit && passed->letKeyThrough,
            "a key taken out is a shortcut again: the text is committed");
    Require(with(press(Key::Enter)) == Action::Convert, "a row in a particular state comes first");
    hit(press(Key::Space));
    Require(with(press(Key::Enter)) == Action::Commit, "and holds only in that state");
    composer.Clear();
}

// Live conversion (Settings): the text is shown converted while typing.
void TestLiveConversion(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyPress;
    using Action = KeyCommand::Action;
    using Key = tekito::keys::Key;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetLiveConversion(true);
    const tekito::japanese::KeyOptions options;
    const auto press = [](Key key) {
        return KeyPress::Of(key);
    };
    const auto action = [&](const KeyPress& key) {
        const auto command = tekito::japanese::TranslateKey(composer, key, options);
        return command ? std::optional<Action>(command->action) : std::nullopt;
    };

    RequireText(Type(composer, L"watashinonamaehanakanodesu"), L"私の名前は中野です", "typing shows the conversion");
    Require(composer.IsLivePreview() && composer.IsTyping() && !composer.CommitsBeforeTyping(),
            "it is still being typed");
    RequireText(SegmentsText(composer), L"私の|名前は|中野です", "no phrase is focused while typing");
    RequireText(Type(composer, L"k"), L"私の名前は中野ですｋ", "a pending key shows as typed");
    composer.Backspace();
    RequireText(composer.Preedit(), L"私の名前は中野です", "Backspace drops the pending key");
    composer.Backspace();
    RequireText(composer.Preedit().substr(0, 5), L"私の名前は", "Backspace drops a kana and converts again");
    Type(composer, L"su");
    RequireText(composer.Preedit(), L"私の名前は中野です", "and typing it back gives the same");

    Require(action(press(Key::Left)) == Action::MoveCaret, "Left moves the caret in the typed text");
    composer.MoveCaret(-2);
    RequireText(composer.Preedit(), L"わたしのなまえはなかのです", "the kana show while the caret is inside");
    Require(composer.CaretOffset() == 11, "with the caret where it moved");
    RequireText(Type(composer, L"ra"), L"わたしのなまえはなかのらです", "typing goes in at the caret");
    composer.Backspace();
    composer.MoveCaret(100);
    RequireText(composer.Preedit(), L"私の名前は中野です", "the conversion shows again at the end");
    composer.MoveFocus(-1);
    RequireText(SegmentsText(composer), L"私の|名前は|*中野です", "picking starts from the last phrase");
    Require(action(press(Key::Left)) == Action::MoveFocus, "then Left steps through the phrases");
    composer.MoveFocus(-1);
    RequireText(SegmentsText(composer), L"私の|*名前は|中野です", "and moving on");
    composer.Cancel();
    RequireText(composer.Preedit(), L"わたしのなまえはなかのです", "Esc shows the kana");
    Require(composer.IsComposing() && !composer.IsConverted(), "and keeps the text");
    composer.Cancel();
    Require(!composer.IsComposing(), "a second Esc drops it");

    Type(composer, L"kikaigatomaru");
    const std::wstring shown = composer.Preedit();
    composer.Convert();
    Require(!composer.IsLivePreview() && composer.IsConverted(), "Space starts picking");
    const auto* candidates = composer.FocusedCandidates();
    Require(candidates && candidates->size() >= 2, "the last phrase has candidates");
    Require(composer.FocusedSelection() == 1, "Space picks its next candidate");
    Require(!composer.IsCandidateListOpen(), "without the list");
    const std::wstring picked = composer.Preedit();
    Require(picked != shown, "the shown text changes");
    composer.Convert();
    Require(composer.IsCandidateListOpen(), "the second Space opens the list");
    composer.PreviousCandidate();
    composer.SelectCandidate(composer.FocusedSelection());
    RequireText(composer.Preedit(), picked, "back to the picked one");
    Require(action(press(Key::Escape)) == Action::Cancel, "Esc while picking");

    const KeyPress letter = KeyPress::Typing(L'n');
    const auto typed = tekito::japanese::ApplyKey(composer, *tekito::japanese::TranslateKey(composer, letter, options));
    Require(!typed.committed, "typing after Space does not commit");
    Type(composer, L"o");
    Require(composer.Preedit().starts_with(picked), "and keeps what was picked");
    Require(composer.IsLivePreview(), "the rest is shown converted");
    const std::wstring before = composer.Preedit();
    RequireText(composer.Commit(), before, "Enter commits what is shown");
    Require(!composer.IsComposing(), "and clears it");

    // Left with a key still pending: it becomes kana first, and the focus
    // lands on a phrase that exists.
    Type(composer, L"nakanon");
    composer.MoveFocus(-1);
    Require(composer.IsConverted() && !composer.IsLivePreview(), "Left with a pending key starts picking");
    const auto segments = composer.Segments();
    Require(std::count_if(segments.begin(), segments.end(), [](const auto& s) { return s.focused; }) == 1,
            "one phrase is focused");
    composer.Clear();

    // Space with a key still pending (the last n of henkan) shows what
    // Space shows without live conversion, not the candidate after it.
    JapaneseComposer plain(&table);
    plain.SetConverter(&converter);
    Type(plain, L"kanjinihenkan");
    plain.Convert();
    Type(composer, L"kanjinihenkan");
    composer.Convert();
    RequireText(composer.Preedit(), plain.Preedit(), "Space after a pending key shows the conversion first");
    Require(composer.FocusedSelection() == 0, "its first candidate");
    composer.Clear();

    // A bracket pair put in while typing: typing between the brackets is
    // typing at the end, so it is converted, not left as kana.
    {
        JapaneseComposer typing(&table);
        typing.SetConverter(&converter);
        typing.SetLiveConversion(true);
        Type(typing, L"watashino");
        Require(typing.InsertBracketPair(L'('), "the pair goes in");
        Type(typing, L"namae");
        RequireText(typing.Preedit(), L"私の（名前）", "typed between the brackets, converted");
        Require(typing.CaretOffset() == 5, "the caret before the closing bracket");
        Type(typing, L")");
        RequireText(typing.ReportReading(), L"わたしの（なまえ）", "its key steps over the closing bracket");
        Require(typing.CaretOffset() == 6, "the caret after it");
        Type(typing, L"ha");
        RequireText(typing.Preedit(), L"私の（名前）は", "typing goes on after it");
        RequireText(typing.Commit(), L"私の（名前）は", "committed converted");

        // Backspace right after the opening bracket takes the pair out.
        Type(typing, L"namae");
        (void)typing.InsertBracketPair(L'(');
        typing.Backspace();
        RequireText(typing.ReportReading(), L"なまえ", "Backspace takes an empty pair out");
        typing.Clear();

        // The caret moved: the closing bracket is plain text, typed again.
        Type(typing, L"namae");
        (void)typing.InsertBracketPair(L'(');
        typing.MoveCaret(-1);
        typing.MoveCaret(1);
        Type(typing, L")");
        RequireText(typing.ReportReading(), L"なまえ（））", "after the caret moved, its key types one more");
        typing.Clear();
    }
}

// Shift+letter: letters as typed, in half-width, until committed.
void TestAddresses(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    for (const bool live : {false, true}) {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetLiveConversion(live);
        // As typed from its @ on, not kana (かんた。せきぐち＠かぴ).
        RequireText(Type(composer, L"kanta.sekiguchi@capi"), L"kanta.sekiguchi@capi", "an address shows as typed while typed");
        RequireText(SegmentsText(composer), L"kanta.sekiguchi@capi", "in the composition too");
        Require(composer.CaretOffset() == 20, "with the caret at its end");
        Type(composer, L"tata.dev");
        RequireText(composer.Commit(), L"kanta.sekiguchi@capitata.dev", "and committed as typed");
        RequireText(Type(composer, L"https://capi"), L"https://capi", "a URL after its ://");
        composer.Clear();
        // A price (りんご＠100) is no address.
        Require(Type(composer, L"ringo@100") != L"ringo@100", "an @ before digits is not an address");
        composer.Clear();
    }
    // Digits joined by marks are a code: hyphens (not ー), a colon, a date's
    // slashes, typed or converted.
    for (const bool live : {false, true}) {
        JapaneseComposer codes(&table);
        codes.SetConverter(&converter);
        codes.SetLiveConversion(live);
        codes.SetHalfWidthDigits(true);
        codes.SetHalfWidthSymbols(true);
        RequireText(Type(codes, L"090-1234-5678"), L"090-1234-5678", "a phone number shows with hyphens");
        RequireText(codes.Commit(), L"090-1234-5678", "and is committed so");
        Type(codes, L"12:30");
        codes.Convert();
        RequireText(codes.Commit(), L"12:30", "a time keeps its colon as wide as its digits");
        Type(codes, L"2026/11/13");
        codes.Convert();
        RequireText(codes.Commit(), L"2026/11/13", "a date keeps its slashes");
        Require(Type(codes, L"1/2") == L"1\x30FB" L"2", "1/2 is no date: 1・2");
        codes.Clear();
    }
    // Enter commits what is shown: live conversion as it shows.
    {
        JapaneseComposer shown(&table);
        shown.SetConverter(&converter);
        shown.SetLiveConversion(true);
        for (const wchar_t* keys : {L"watashinonamaehanakanodesu", L"kyouhaamedesu", L"nihongo"}) {
            const std::wstring before = Type(shown, keys);
            RequireText(shown.Commit(), before, "Enter as shown commits the live conversion as it shows");
        }
    }
    // Delays: keys before they show as kana, live conversion before it
    // shows, the kana that will change marked meanwhile.
    {
        std::uint64_t now = 1000;
        const auto joined = [](const JapaneseComposer& c) {
            std::wstring text;
            for (const auto& segment : c.Segments()) text += segment.text;
            return text;
        };
        JapaneseComposer letters(&table);
        letters.SetConverter(&converter);
        letters.SetClock([&] { return now; });
        letters.SetDisplayDelays(300, 0, true);
        Type(letters, L"waka");
        RequireText(joined(letters), L"waka", "the keys show for a while");
        Require(letters.NextDisplayChange() == 300u, "and turn into kana when the time is up");
        Require(letters.CaretOffset() == 4, "the caret after the keys shown");
        now += 301;
        RequireText(joined(letters), L"わか", "then the kana");
        Require(!letters.NextDisplayChange(), "nothing more to change");

        JapaneseComposer kanji(&table);
        kanji.SetConverter(&converter);
        kanji.SetLiveConversion(true);
        kanji.SetClock([&] { return now; });
        kanji.SetDisplayDelays(0, 500, true);
        Type(kanji, L"watashi");
        RequireText(joined(kanji), L"わたし", "live conversion waits: the kana");
        const auto waiting = kanji.Segments();
        Require(std::any_of(waiting.begin(), waiting.end(), [](const auto& s) { return s.pending; }),
                "the kana that will become kanji are marked");
        now += 501;
        RequireText(joined(kanji), L"私", "then the conversion");
        const auto shown = kanji.Segments();
        Require(std::none_of(shown.begin(), shown.end(), [](const auto& s) { return s.pending; }), "and no mark once it shows");
        kanji.SetDisplayDelays(0, 500, false);
        Type(kanji, L"no");
        const auto unmarked = kanji.Segments();
        Require(std::none_of(unmarked.begin(), unmarked.end(), [](const auto& s) { return s.pending; }),
                "no mark when the marker is off");
        RequireText(kanji.Commit(), L"私の", "Enter commits the conversion as before");
    }
    // Esc steps back: the conversion, the kana, the keys typed, nothing.
    for (const bool live : {false, true}) {
        JapaneseComposer back(&table);
        back.SetConverter(&converter);
        back.SetLiveConversion(live);
        back.SetEscStepsBack(true);
        Type(back, L"watashi");
        if (!live) back.Convert();
        Require(back.Preedit() != L"わたし", "converted before Esc");
        back.StepBack();
        RequireText(back.Preedit(), L"わたし", "Esc: the kana");
        back.StepBack();
        RequireText(back.Preedit(), L"watashi", "Esc again: the keys typed");
        back.StepBack();
        Require(!back.IsComposing(), "Esc a third time: nothing");
        // Backspace after the keys shown goes on as before.
        Type(back, L"watashi");
        if (!live) back.Convert();
        back.StepBack();
        back.StepBack();
        back.Backspace();
        Require(back.IsComposing(), "Backspace does not drop everything");
    }
    {
        JapaneseComposer off(&table);
        off.SetConverter(&converter);
        Type(off, L"watashi");
        off.Convert();
        off.StepBack();
        RequireText(off.Preedit(), L"わたし", "off: Esc shows the kana");
        off.StepBack();
        Require(!off.IsComposing(), "off: Esc again drops everything");
    }
    // From the end: Space converts with the last word chosen (not 。).
    {
        JapaneseComposer end(&table);
        end.SetConverter(&converter);
        end.SetConvertFromEnd(true);
        Type(end, L"kyouhaamedesu.");
        end.Convert();
        const std::wstring first = end.Preedit();
        end.Convert();
        const std::wstring second = end.Preedit();
        Require(second != first && second.starts_with(L"今日は") && second.ends_with(L"。"),
                "the next candidate is the last word's");
        end.Clear();
    }
    // Versions and ordinals stay as typed.
    for (const wchar_t* keys : {L"v1.3.1-pre.3", L"ver1.2", L"1.0.0-beta", L"2nd", L"21st", L"10th"}) {
        JapaneseComposer typed(&table);
        typed.SetConverter(&converter);
        Type(typed, keys);
        typed.Convert();
        RequireText(typed.Commit(), keys, "a version or an ordinal as typed");
    }
    // Shift+Enter: up to the focused phrase; the rest stays as converted.
    for (const bool live : {false, true}) {
        JapaneseComposer part(&table);
        part.SetConverter(&converter);
        part.SetLiveConversion(live);
        Type(part, L"watashinonamaehanakanodesu");
        part.Convert();
        const std::wstring whole = part.Preedit();
        Require(part.Segments().size() >= 3, "several phrases to commit part of");
        part.MoveFocus(-100);
        Require(part.CanCommitToFocus(), "Shift+Enter can commit the first phrase");
        const std::wstring first = part.CommitToFocus();
        Require(!first.empty() && whole.starts_with(first), "the first phrase as shown");
        Require(part.IsConverted(), "the rest stays converted");
        RequireText(first + part.Preedit(), whole, "the rest as it was shown");
        RequireText(part.Commit(), whole.substr(first.size()), "Enter commits the rest");
    }
    // Live: an address typed after a conversion (Space) is one of its own.
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetLiveConversion(true);
    Type(composer, L"watashino");
    composer.Convert();
    const std::wstring before = composer.Preedit();
    RequireText(Type(composer, L"kanta@example.com"), before + L"kanta@example.com", "an address after converted text");
    composer.Convert();
    RequireText(composer.Preedit(), before + L"kanta@example.com", "Space leaves it as typed");
    RequireText(composer.Commit(), before + L"kanta@example.com", "Enter too");
}

void TestCapitals(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    RequireText(Type(composer, L"Google"), L"Google", "letters after a capital stay letters");
    composer.Convert();
    const auto* candidates = composer.FocusedCandidates();
    Require(candidates && candidates->size() >= 3, "Space offers the other forms");
    RequireText(composer.Preedit(), L"Google", "as typed first");
    RequireText(composer.Commit(), L"Google", "and commits as typed");
    RequireText(Type(composer, L"ka"), L"か", "committing goes back to kana");
    composer.Clear();
    RequireText(Type(composer, L"NHKno"), L"NHKの", "a small letter after two capitals goes back to kana");
    composer.Convert();
    Require(composer.Segments().front().text == L"NHK", "the letters are one phrase");
    composer.Clear();
    RequireText(Type(composer, L"Windows11"), L"Windows11", "digits after a capital stay half-width");
    composer.Clear();
    RequireText(Type(composer, L"kyouhaMac"), L"きょうはMac", "a capital in the middle starts letters there");
    composer.Clear();
    RequireText(Type(composer, L"kA"), L"ｋA", "a pending key settles before the capital");
    composer.Clear();
    // A word written with a small letter first, typed as it is written.
    composer.SetWrittenAs([](std::wstring_view lower) -> std::optional<std::wstring> {
        if (lower == L"iphone") return std::wstring(L"iPhone");
        if (lower == L"macos") return std::wstring(L"macOS");
        return std::nullopt;
    });
    composer.SetCasedWords(true);
    RequireText(Type(composer, L"iPhone"), L"iPhone", "iPhone stays as typed, its i too");
    RequireText(composer.Commit(), L"iPhone", "and commits so");
    RequireText(Type(composer, L"macOS"), L"macOS", "the small letters before the capital, pending ones too");
    composer.Clear();
    RequireText(Type(composer, L"iiPC"), L"いいPC", "not when the keys spell no such word");
    composer.Clear();
    composer.SetCasedWords(false);
    RequireText(Type(composer, L"iPhone"), L"いPhone", "off: as other input methods type it");
    composer.Clear();
    composer.SetLiveConversion(true);
    RequireText(Type(composer, L"Google"), L"Google", "live conversion shows them as typed");
    RequireText(composer.Commit(), L"Google", "and commits them");
}

// Ctrl+Backspace right after committing takes the text back.
void TestUndoCommit(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyPress;
    using Key = tekito::keys::Key;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    const tekito::japanese::KeyOptions options;
    const KeyPress undo = KeyPress::Of(Key::Backspace, tekito::keys::kCtrl);

    Require(!tekito::japanese::TranslateKey(composer, undo, options), "nothing to take back at first");
    Type(composer, L"watashinonamaehanakanodesu");
    composer.Convert();
    composer.MoveFocus(2);
    composer.NextCandidate();
    const std::wstring shown = composer.Preedit();
    RequireText(composer.Commit(), shown, "Enter commits");
    const auto command = tekito::japanese::TranslateKey(composer, undo, options);
    Require(command && command->action == KeyCommand::Action::UndoCommit, "Ctrl+Backspace takes it back");
    const auto outcome = tekito::japanese::ApplyKey(composer, *command);
    Require(outcome.uncommitted == shown, "the text to take out of the document");
    Require(composer.IsConverted(), "back to the conversion");
    RequireText(composer.Preedit(), shown, "with the candidates as chosen");
    RequireText(SegmentsText(composer).substr(SegmentsText(composer).rfind(L'|') + 1, 1), L"*", "and the focus where it was");
    Require(!composer.LastCommit(), "only once");

    (void)composer.Commit();
    Type(composer, L"a");
    Require(!composer.LastCommit(), "typing forgets it");
    composer.Clear();
    Type(composer, L"nakano");
    (void)composer.Commit();
    Require(composer.UndoCommit() && composer.Preedit() == L"なかの" && !composer.IsConverted(),
            "kana committed as typed come back as typed");
}

// Reconversion: written text back in the composition.
void TestReconvert(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const auto guess = converter.ReadingOf(L"私の名前は中野です");
    Require(guess && guess->reading == L"わたしのなまえはなかのです", "the reading of written text");
    Require(!converter.ReadingOf(L"鬱"), "nothing for a kanji in no word");
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    Require(composer.Reconvert(L"私の名前は中野です"), "reconverts");
    Require(composer.IsConverted(), "as a conversion");
    RequireText(composer.Preedit(), L"私の名前は中野です", "showing the text as written");
    composer.Cancel();
    RequireText(composer.Preedit(), L"わたしのなまえはなかのです", "Esc gives its kana");
    composer.Clear();
    Require(composer.Reconvert(L"なかの") && composer.IsConverted(), "kana reconvert too");
    composer.Clear();
    const auto henkan = tekito::japanese::KeyPress::Of(tekito::keys::Key::Henkan);
    const auto command = tekito::japanese::TranslateKey(composer, henkan, {});
    Require(command && command->action == tekito::japanese::KeyCommand::Action::Reconvert,
            "Henkan with nothing typed asks for reconversion");
}

std::vector<tekito::japanese::PhraseCandidate> Candidates(std::initializer_list<const wchar_t*> texts) {
    std::vector<tekito::japanese::PhraseCandidate> out;
    for (const auto* text : texts) out.push_back({text, 0, tekito::japanese::PhraseCandidate::Kind::Dictionary, false});
    return out;
}

void TestLearningStore() {
    tekito::japanese::JapaneseLearningStore learning;
    auto candidates = Candidates({L"機会", L"機械", L"器械"});
    learning.Reorder(L"きかい", candidates);
    RequireText(candidates[0].text, L"機会", "nothing learned keeps the order");

    learning.RecordChoice(L"きかい", L"機械", L"機会");
    learning.Reorder(L"きかい", candidates);
    RequireText(candidates[0].text, L"機械", "a choice moves to the top");
    RequireText(candidates[1].text, L"機会", "the rest keep their order");

    for (int i = 0; i < 4; ++i) learning.RecordChoice(L"きかい", L"機械", L"機械");
    learning.RecordChoice(L"きかい", L"器械", L"機械");
    learning.Reorder(L"きかい", candidates);
    RequireText(candidates[0].text, L"機械", "one different choice does not displace a habit");
    RequireText(candidates[1].text, L"器械", "the new choice comes second");

    auto other = Candidates({L"機会", L"機械"});
    learning.Reorder(L"きかいが", other);
    RequireText(other[0].text, L"機会", "learning is per reading");

    tekito::japanese::JapaneseLearningStore copy;
    for (auto entry : learning.Entries()) Require(copy.Add(entry), "entries load back");
    Require(copy.Preference(L"きかい", L"機械") == learning.Preference(L"きかい", L"機械"),
            "loaded entries keep their preference");
    Require(!copy.Add({L"", L"x", 1, 0, 1}), "an entry without a reading is refused");
    copy.Clear();
    Require(copy.Empty(), "clearing forgets everything");
}

void TestLoanwords(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::LoanwordKey;
    RequireText(LoanwordKey(L"ミーティング"), L"みいちんぐ", "long vowels are written out, ティ is チ");
    RequireText(LoanwordKey(L"ファイル"), L"ふあいる", "small vowels are full size");

    tekito::japanese::Loanwords loanwords;
    Require(loanwords.Open(tekito::PackDirectory(L"japanese-loanwords")),
            "the loanwords pack opens");
    const auto meeting = loanwords.Words(L"ミーティング", 2);
    Require(!meeting.empty() && meeting.front() == L"meeting", "ミーティング is meeting");
    Require(loanwords.Words(L"キカイ", 2).empty(), "katakana that is no English word has none");

    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetLoanwords(&loanwords);
    Type(composer, L"mi-thingugahajimaru");
    composer.Convert();
    const auto* candidates = composer.FocusedCandidates();
    Require(candidates && candidates->front().text == L"ミーティングが", "katakana stays the first choice");
    Require(candidates->size() > 1 && (*candidates)[1].text == L"meetingが" &&
                (*candidates)[1].kind == tekito::japanese::PhraseCandidate::Kind::English,
            "the English word comes right after it, with what follows");
    composer.Clear();

    // Romaji that happens to spell English stays Japanese: keys are not
    // read as English.
    Type(composer, L"kikaigatomaru");
    composer.Convert();
    for (const auto& segment : composer.Segments()) {
        Require(std::none_of(segment.text.begin(), segment.text.end(), [](wchar_t c) { return c < 0x80; }),
                "no English in a Japanese sentence");
    }
}

// Mixed typing: each chunk before Space is English or Japanese.
void TestMixedTyping(const RomajiTable& table, const MiniPack& pack) {
    struct WordScores final : tekito::IFrequencyProvider {
        double Score(std::wstring_view word) const noexcept override {
            for (const auto& [listed, score] : {std::pair<std::wstring_view, double>{L"github", 2.7},
                                                {L"push", 4.2}, {L"to", 6.7}, {L"take", 5.1}, {L"is", 6.3}, {L"i", 7.5},
                                                {L"don't", 4.6}, {L"home", 4.5}, {L"sake", 3.4}}) {
                if (word == listed) return score;
            }
            return 0.0;
        }
    } scores;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    tekito::japanese::ChunkJudge judge(table, converter, nullptr, scores, nullptr);
    UseTestWeights(judge);
    Require(judge.Judge(L"github", 0).english, "keys that make no kana and are a word are English");
    Require(judge.Judge(L"push", 0).english, "push is English");
    Require(judge.Judge(L"chatgpt", 0).english, "keys that make no kana and no Japanese are English");
    Require(!judge.Judge(L"to", 0).english, "two letters are a particle");
    Require(!judge.Judge(L"to", 1).english, "after one English part too (github ni)");
    Require(judge.Judge(L"to", 2).english, "in an English sentence, to is English");
    Require(!judge.Judge(L"kikai", 0).english, "romaji that is no English word is Japanese");
    Require(judge.Judge(L"kikai", 2, false, nullptr, L"push is ").english,
            "an English sentence with grammar in it goes on in English");
    Require(!judge.Judge(L"kikai", 2, false, nullptr, L"github push ").english,
            "English nouns and verbs alone do not make one");
    Require(!judge.Judge(L"pcwotukau", 0).english, "English run into Japanese after a particle is Japanese");
    const auto numbered = judge.Judge(L"github15", 0);
    Require(numbered.english && numbered.written == L"github15", "a number after a word keeps the word English");
    const auto particle = judge.Judge(L"dr", 1);
    Require(!particle.english && particle.meant == L"de", "two keys after English one slip from a particle are it");
    Require(judge.Judge(L"ggithub", 0).english, "a first letter typed twice is a slip of the English word");
    Require(judge.Judge(L"don't", 0).english, "a contraction is English");
    {
        // Keys that read as either language: Japanese first by default,
        // English with englishFirst (MixSettings::englishFirst).
        const auto japaneseFirst = judge.Judge(L"sake", 0);
        Require(japaneseFirst.Either() && !japaneseFirst.english, "sake reads either way and is Japanese first");
        const auto englishFirst = judge.Judge(L"sake", 0, true, nullptr, {}, true, true);
        Require(englishFirst.Either() && englishFirst.english && englishFirst.written == L"sake", "and English with English first");
    }
    {
        // A word English took from Japanese (its meanings have the keys): the
        // Japanese word, also with English first; English only after English.
        const auto root = std::filesystem::temp_directory_path() / L"tekito-taken-test";
        std::filesystem::create_directories(root / L"pairs");
        std::filesystem::create_directories(root / L"senses");
        std::ofstream(root / L"pairs" / L"pairs.tsv", std::ios::binary) << "drink\tsake\t1\n";
        std::ofstream(root / L"senses" / L"senses.tsv", std::ios::binary) << "\xE9\x85\x92\talcohol,sake,drink\n";  // 酒
        tekito::japanese::EnglishTies ties;
        Require(ties.Open(root / L"pairs", root / L"senses"), "the test English ties open");
        tekito::japanese::JapaneseConverter withTies(pack.dictionary, pack.matrix);
        withTies.SetEnglishTies(&ties);
        tekito::japanese::ChunkJudge takenJudge(table, withTies, nullptr, scores, nullptr);
        UseTestWeights(takenJudge);
        const auto taken = takenJudge.Judge(L"sake", 0, true, nullptr, {}, true, true);
        Require(!taken.english && taken.taken == L"酒" && taken.verdict == tekito::japanese::ChunkJudge::Verdict::Japanese,
                "a word English took from Japanese is that Japanese word");
        Require(takenJudge.Judge(L"sake", 1).taken.empty(), "but not right after English");
        Require(takenJudge.Judge(L"push", 0).taken.empty(), "an English word no Japanese word means stays English");
    }
    {
        // A particle that is an English word too, after an English word
        // English seldom puts it after, is the particle in a sentence with
        // Japanese (github to slack wo tsunagu: と); after a word English
        // often puts it after (want to), it is left as weighed, and so is a
        // sentence with no Japanese.
        struct Counted final : tekito::IFrequencyProvider {
            const tekito::IFrequencyProvider& words;
            explicit Counted(const tekito::IFrequencyProvider& w) : words(w) {}
            double Score(std::wstring_view word) const noexcept override { return words.Score(word); }
            double TotalCount() const noexcept override { return 1e8; }  // to: 10^6.7 of it, 5%
        } counted(scores);
        struct Phrases final : tekito::IPhraseContextProvider {
            double Score(std::wstring_view, std::wstring_view) const noexcept override { return 0; }
            tekito::PhraseCounts Counts(std::wstring_view word, std::wstring_view context) const noexcept override {
                if (word != L"to") return {};
                if (context == L"github") return {1, 100, 50};
                if (context == L"push") return {60, 100, 20};
                return {};
            }
        } phrases;
        tekito::japanese::ChunkJudge plain(table, converter, nullptr, counted, nullptr);
        UseTestWeights(plain);
        tekito::japanese::ChunkJudge withPhrases(table, converter, nullptr, counted, nullptr);
        UseTestWeights(withPhrases);
        withPhrases.SetEnglishPhrases([&] { return &phrases; });
        const std::vector<std::wstring> joined{L"github", L"to", L"push", L"wo", L"kikaini"};
        const auto taken = withPhrases.JudgeSentence(joined);
        Require(taken.size() == 5 && taken[0].english && !taken[1].english,
                "to after a name in a Japanese sentence is と");
        const std::vector<std::wstring> governed{L"push", L"to", L"github", L"wo", L"kikaini"};
        Require(withPhrases.JudgeSentence(governed)[1].english == plain.JudgeSentence(governed)[1].english,
                "after a word English puts to after, it is as weighed");
        // Before a particle a word is a noun: one English seldom writes
        // after "the" (me) is not one; UI is; a rare word tells nothing.
        struct Nouns final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                return word == L"me" ? 5.17 : word == L"ui" ? 3.12 : word == L"how" ? 5.34 : word == L"to" ? 6.7 : 1.0;
            }
            double TotalCount() const noexcept override { return 1e8; }
        } nouns;
        struct AfterThe final : tekito::IPhraseContextProvider {
            double Score(std::wstring_view, std::wstring_view) const noexcept override { return 0; }
            tekito::PhraseCounts Counts(std::wstring_view word, std::wstring_view context) const noexcept override {
                if (context == L"how" && word == L"to") return {4000, 20000, 500};
                if (context != L"the") return {};
                return {word == L"me" ? 12.0 : word == L"ui" ? 22.0 : word == L"how" ? 21.0 : 0.0, 1e6, 1e4};
            }
        } afterThe;
        tekito::japanese::ChunkJudge nounJudge(table, converter, nullptr, nouns, nullptr);
        nounJudge.SetEnglishPhrases([&] { return &afterThe; });
        Require(nounJudge.SeldomNoun(L"me") && !nounJudge.SeldomNoun(L"ui") && !nounJudge.SeldomNoun(L"zq"),
                "me is seldom a noun; UI is one; a rare word tells nothing");
        UseTestWeights(nounJudge);
        const auto howTo = nounJudge.JudgeSentence({L"kore", L"ha", L"how", L"to", L"douga", L"desu"});
        Require(!howTo[2].english || howTo[3].english, "to after how, no noun, often English: How to, not と");
        const std::vector<std::wstring> english{L"github", L"to", L"push"};
        Require(withPhrases.JudgeSentence(english)[1].english == plain.JudgeSentence(english)[1].english,
                "without Japanese in the sentence, it is as weighed");
        // Across to: a word English writes after to far more than after
        // "the" (go), after one written more as a noun (coffee), is English
        // (coffee to go); two nouns are joined by と (tea to coffee).
        struct AcrossWords final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                return word == L"go" ? 5.0 : word == L"coffee" || word == L"tea" ? 4.0 : word == L"to" ? 6.7 : 1.0;
            }
            double TotalCount() const noexcept override { return 1e8; }
        } acrossWords;
        struct AcrossPhrases final : tekito::IPhraseContextProvider {
            double Score(std::wstring_view, std::wstring_view) const noexcept override { return 0; }
            tekito::PhraseCounts Counts(std::wstring_view word, std::wstring_view context) const noexcept override {
                if (context == L"to") return {word == L"go" ? 10000.0 : word == L"coffee" || word == L"tea" ? 10.0 : 0.0, 1e6, 1e4};
                if (context == L"the") return {word == L"go" ? 300.0 : word == L"coffee" || word == L"tea" ? 150.0 : 0.0, 1e6, 1e4};
                return {};
            }
        } acrossPhrases;
        tekito::japanese::ChunkJudge acrossJudge(table, converter, nullptr, acrossWords, nullptr);
        UseTestWeights(acrossJudge);
        tekito::japanese::ChunkJudge acrossPlain(table, converter, nullptr, acrossWords, nullptr);
        UseTestWeights(acrossPlain);
        acrossJudge.SetEnglishPhrases([&] { return &acrossPhrases; });
        const auto toGo = acrossJudge.JudgeSentence({L"kyou", L"ha", L"coffee", L"to", L"go", L"wo", L"katta"});
        Require(!toGo[2].english || (toGo[3].english && toGo[4].english), "coffee to go is English across to");
        const std::vector<std::wstring> nounsJoined{L"kyou", L"ha", L"tea", L"to", L"coffee", L"wo", L"nonda"};
        Require(acrossJudge.JudgeSentence(nounsJoined)[3].english == acrossPlain.JudgeSentence(nounsJoined)[3].english,
                "to between two nouns is as weighed");
    }
    {
        // A sentence does not start with a particle: no, a common English
        // word, starting one surely is English (no code); not to, which may
        // start one (と思ったら), nor ha (歯), and not where the start is
        // not sure.
        struct Openers final : tekito::IFrequencyProvider {
            const tekito::IFrequencyProvider& words;
            explicit Openers(const tekito::IFrequencyProvider& w) : words(w) {}
            double Score(std::wstring_view word) const noexcept override {
                if (word == L"no") return 5.4;
                if (word == L"code") return 4.5;
                if (word == L"ha") return 2.7;
                return words.Score(word);
            }
        } openers(scores);
        tekito::japanese::ChunkJudge opening(table, converter, nullptr, openers, nullptr);
        UseTestWeights(opening);
        Require(opening.NoSentenceOpener(L"no") && !opening.NoSentenceOpener(L"to") && !opening.NoSentenceOpener(L"ha"),
                "no starts no sentence as の; to may, and ha is a word (歯)");
        const std::vector<std::wstring> chunks{L"no", L"code", L"wo", L"kikaini"};
        const auto started = opening.JudgeSentence(chunks, nullptr, true, {true, false, false, false});
        Require(started[0].english && started[0].written == L"no" && started[0].Either(),
                "no starting a sentence is English, the Japanese offered");
        const auto noun = opening.JudgeSentence({L"no", L"ni", L"kikaini"}, nullptr, true, {true, false, false});
        const auto nounPlain = opening.JudgeSentence({L"no", L"ni", L"kikaini"});
        Require(noun[0].english == nounPlain[0].english, "before a particle it may be a word (野に): as weighed");
        const auto inside = opening.JudgeSentence({L"github", L"no", L"kikaini"}, nullptr, true, {false, true, false});
        Require(inside[1].english, "and so after a sentence ended inside the chunks");
        const auto unsure = opening.JudgeSentence(chunks);
        const auto plainStart = opening.JudgeSentence(chunks, nullptr, true, {false, false, false, false});
        Require(unsure[0].english == plainStart[0].english, "where no start is given, it is as weighed");

        MixComposer typing(&table);
        typing.SetConverter(&converter);
        typing.SetChunkJudge(&opening);
        const auto first = [&](bool sure) {
            typing.ForgetContext();
            typing.SetSentenceStart(true);
            if (!sure) typing.SetSentenceStartUnsure();
            Type(typing, L"no");
            typing.Convert();
            const auto shown = typing.Segments();
            typing.Clear();
            return shown.empty() ? std::wstring() : shown.front().text;
        };
        RequireText(first(true), L"No", "Space on no starting a sentence leaves it English, with a capital");
        const auto unsureText = first(false);
        Require(unsureText != L"No" && unsureText != L"no",
                "not when the text before the caret could not be read (it may be the middle of a sentence)");
    }
    {
        const auto english = judge.JudgeSentence({L"i", L"push", L"to", L"home"});
        Require(std::all_of(english.begin(), english.end(), [](const auto& j) { return j.english; }),
                "an English sentence is English throughout (to, home: not と, 褒め)");
        const auto mixed = judge.JudgeSentence({L"kikai", L"to", L"push", L"home"});
        Require(!mixed.front().english, "a chunk that is only Japanese keeps the sentence as judged");
        const auto before = judge.JudgeSentence({L"take", L"wo", L"kau"});
        Require(before.size() == 3 && before[0].english && !before[1].english,
                "a chunk that reads both ways before a chunk that starts with a particle is English (take | wo)");
        const auto words = judge.JudgeSentence({L"take", L"home", L"take"});
        Require(std::all_of(words.begin(), words.end(), [](const auto& j) { return j.english; }),
                "three chunks that are all English words, each romaji too, are an English sentence");
        // An isolated non-particle chunk sandwiched inside a grammatical English
        // sentence stays English rather than flipping to stray Japanese.
        const auto sandwiched = judge.JudgeSentence({L"i", L"take", L"kikai", L"home", L"to", L"push"});
        Require(std::all_of(sandwiched.begin(), sandwiched.end(), [](const auto& j) { return j.english; }),
                "isolated non-particle chunk inside an all-English grammatical sentence stays English");
    }
    const auto pieces = judge.Split(L"pushsimasita");
    Require(pieces && pieces->size() == 2 && (*pieces)[0].english && (*pieces)[0].text == L"push" && !(*pieces)[1].english,
            "English run into Japanese without a space is split off");
    Require(!judge.Split(L"pushin"), "two keys after it that are no particle are not Japanese");
    {
        // Mix live conversion shows English run into Japanese as Space splits it.
        MixComposer live(&table);
        live.SetConverter(&converter);
        live.SetChunkJudge(&judge);
        live.SetMixLiveConversion(true);
        Type(live, L"pushsimasita");
        std::wstring shown;
        for (const auto& segment : live.Segments()) shown += segment.text;
        Require((shown.starts_with(L"push") || shown.starts_with(L"Push")) && shown.size() < std::wstring(L"pushsimasita").size(),
                "live conversion shows the English word and the Japanese after it converted, not all letters");
        // Between a bracket pair put in while typing, still converted.
        live.Clear();
        Type(live, L"watashino");
        Require(live.InsertBracketPair(L'('), "the pair goes in");
        Type(live, L"namae");
        RequireText(SegmentsText(live).find(L"\xFF08") != std::wstring::npos && SegmentsText(live).find(L"\x540D") != std::wstring::npos
                        ? L"converted"
                        : SegmentsText(live),
                    L"converted", "Mix live conversion converts between a bracket pair");
        Type(live, L")ha");
        RequireText(live.ReportReading(), L"わたしの（なまえ）は", "its key steps over the closing bracket in Mix");
        // A key still pending shows after the conversion (変換 then k), as in
        // Japanese mode; it is not hidden until it makes kana.
        live.Clear();
        Type(live, L"kanjinihenkank");
        shown.clear();
        for (const auto& segment : live.Segments()) shown += segment.text;
        Require(shown.ends_with(L"k") || shown.ends_with(L"ｋ"), "Mix live conversion shows the key still pending");
    }
    {
        // Without live conversion, English run into Japanese shows as Space
        // will split it, with the Japanese as kana, not all of it as letters;
        // each run between punctuation on its own, and an English word still
        // being typed at the end as typed.
        MixComposer typing(&table);
        typing.SetConverter(&converter);
        typing.SetChunkJudge(&judge);
        const auto shown = [&] {
            std::wstring text;
            for (const auto& segment : typing.Segments()) text += segment.text;
            return text;
        };
        Type(typing, L"pushsimasita");
        Require(shown().starts_with(L"push") && shown().find(L"し") != std::wstring::npos,
                "English run into Japanese shows its Japanese as kana while typed");
        Require(typing.CaretOffset() == shown().size(), "with the caret after what shows");
        typing.Clear();
        Type(typing, L"pushsimasita,pushsimasita");
        Require(shown().find(L"、") != std::wstring::npos && shown().ends_with(L"た"),
                "after punctuation too, each run on its own");
        typing.Clear();
        Type(typing, L"pushsimasita,push");
        Require(!shown().starts_with(L"pushsimasita") && shown().find(L"し") != std::wstring::npos,
                "English typed after punctuation leaves the kana before it as kana");
    }
    {
        const auto sentence = judge.Judge(L"ipushtohome", 0);
        Require(sentence.english && sentence.written == L"ipushtohome" && sentence.spaced == L"I push to home",
                "an English sentence typed without spaces stays as typed, its spaces offered");
        Require(judge.Judge(L"ipushtohome", 0, true, nullptr, {}, false).spaced.empty(), "not with the setting off");
    }
    {
        JapaneseComposer brackets(&table);
        const auto pair = brackets.BracketPair(L'[');
        Require(pair && pair->first == L"「" && pair->second == L"」", "[ opens 「 and is closed by 」");
        Require(!brackets.BracketPair(L'a'), "a letter opens no bracket");
        // While typing, the pair goes into the text: nothing is committed.
        for (const int way : {0, 1, 2}) {
            MixComposer typing(&table);
            typing.SetConverter(&converter);
            typing.SetLiveConversion(way == 1);
            if (way == 2) typing.SetChunkJudge(&judge);
            Type(typing, L"kaigi");
            Require(typing.InsertBracketPair(L'['), "the pair goes in while typing");
            Type(typing, L"naiyou");
            RequireText(typing.ReportReading(), L"かいぎ「ないよう」", "typed between the brackets, still in the text");
            Require(typing.IsComposing(), "nothing committed");
        }
    }

    MixComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetChunkJudge(&judge);
    Type(composer, L"push");
    composer.Convert();
    RequireText(composer.Commit(), L"Push", "English that starts a sentence gets a capital, and no space after");
    composer.ForgetContext();
    composer.SetSentenceStart(false);
    Type(composer, L"Kikai");
    {
        std::wstring shown;
        for (const auto& segment : composer.Segments()) shown += segment.text;
        RequireText(shown, L"Kikai", "and its letters show while it is typed, not kana");
    }
    composer.Convert();
    RequireText(composer.Commit(), L"Kikai", "a capital typed in a chunk makes it English, as typed");
    Type(composer, L"push.");
    composer.Convert();
    RequireText(composer.Commit(), L" push.", "punctuation after English stays English; English after English is spaced");
    Type(composer, L"push.");
    RequireText(composer.Commit(), L" push.", "Enter commits it as shown, spaced after English");
    composer.ForgetContext();
    composer.SetSentenceStart(true);
    Type(composer, L"push");
    composer.Convert();
    const auto converted = composer.Segments();
    Require(converted.size() == 2 && converted.back().text == L" " &&
                composer.CaretOffset() == converted.front().text.size() + 1,
            "English converted with Space shows the space after it, the caret past it");
    Require(converted.front().english && !converted.back().english, "the English phrase is marked English, its space not");
    Type(composer, L"kikai");
    const auto held = composer.Segments();
    Require(held.size() == 2 && held.front().settled && held.front().text == L"push",
            "Mix holds the chunks before the one typed until Enter; with Japanese after it, the sentence's first "
            "English shows in lower case, as it is committed");
    RequireText(held.back().text, L"きかい",
                "keys that read clearly as Japanese show as Japanese after English, with no space before them");
    Require(held.front().english && !held.back().english, "the held English chunk is English, the kana typed after it not");
    composer.Convert();
    const auto sentence = composer.Commit();
    Require(sentence.starts_with(L"push") && sentence.size() > 4 && sentence[4] >= 0x3000,
            "Enter commits the whole sentence, Japanese right after English, which starts a Japanese "
            "sentence in small letters (pushきかい, not Push)");
    // English typed with capitals, then Japanese without a space.
    Type(composer, L"NHKnonyu-su");
    {
        const auto split = composer.Segments();
        Require(split.size() == 2 && split.front().settled && split.front().text == L"NHK" &&
                    split.back().text.starts_with(L"の"),
                "two capitals, then a syllable: the English a chunk of its own, the kana typed after it the next");
    }
    composer.Clear();
    Type(composer, L"APIs");
    {
        std::wstring shown;
        for (const auto& segment : composer.Segments()) shown += segment.text;
        RequireText(shown, L"APIs", "letters that make no syllable stay with the English");
    }
    composer.Clear();
    {
        // Mix omits IsAddressTyping bypasses and relies on general lexical token
        // rules: emails and URLs stay lowercase at sentence start while plain
        // English words capitalize at sentence start.
        composer.ForgetContext();
        composer.SetSentenceStart(true);
        Type(composer, L"kanta@example.com");
        composer.Convert();
        RequireText(composer.Commit(), L"kanta@example.com",
                    "Mix keeps email address lowercase at sentence start without IsAddressTyping bypass");

        composer.ForgetContext();
        composer.SetSentenceStart(true);
        Type(composer, L"https://example.com/");
        composer.Convert();
        RequireText(composer.Commit(), L"https://example.com/",
                    "Mix keeps URL lowercase at sentence start without IsAddressTyping bypass");

        // User dictionary casing overrides built-in written-forms in Mix too.
        tekito::UserDictionary mixUserDict;
        Require(mixUserDict.Add({1, L"api", L"Api", tekito::CandidatePolicyCorrect}),
                "Mix user dictionary accepts custom casing override");
        Require(mixUserDict.Add({2, L"url", L"url", tekito::CandidatePolicyProtect}),
                "Mix user dictionary accepts protected lowercase override");
        const tekito::CandidateEngine mixUserEngine(mixUserDict);
        const tekito::EnglishSpelling mixUserSpelling(mixUserEngine);
        composer.SetEnglishSpelling(&mixUserSpelling);

        composer.ForgetContext();
        composer.SetSentenceStart(true);
        Type(composer, L"api");
        composer.Convert();
        RequireText(composer.Commit(), L"Api",
                    "Mix prefers English user dictionary casing (Api) over built-in written-form (API)");

        composer.ForgetContext();
        composer.SetSentenceStart(true);
        Type(composer, L"url");
        composer.Convert();
        RequireText(composer.Commit(), L"url",
                    "Mix respects protected lowercase English user dictionary entry (url) at sentence start");
        composer.SetEnglishSpelling(nullptr);
    }
    composer.Clear();
    {
        // Mix AI on: Enter still commits the sentence as shown; the model
        // does not choose another text for it.
        struct PickSecond final : tekito::japanese::AiJudge {
            std::size_t Top() const noexcept override { return 10; }
            double Margin() const noexcept override { return 2.0; }
            bool Writes() const noexcept override { return true; }
            std::optional<tekito::japanese::AiConversion> Convert(std::wstring_view, std::span<const std::wstring> sentences,
                                                                 std::wstring_view, bool) const override {
                asked.assign(sentences.begin(), sentences.end());
                tekito::japanese::AiConversion answer;
                for (std::size_t i = 0; i < sentences.size(); ++i) answer.scores.push_back(i == 1 ? 0.0 : -10.0);
                return answer;
            }
            mutable std::vector<std::wstring> asked;
        } picker;
        MixComposer mixed(&table);
        mixed.SetConverter(&converter);
        mixed.SetChunkJudge(&judge);
        mixed.SetRecentText(L"前の文。");
        mixed.SetAiJudge(&picker, false);
        mixed.SetMixAi(true, 2.0);
        Type(mixed, L"take");
        mixed.Convert();
        Type(mixed, L"wo");
        mixed.Convert();
        std::wstring shown;
        for (const auto& segment : mixed.Segments()) shown += segment.text;
        const auto committed = mixed.Commit();
        Require(picker.asked.empty(), "Enter does not ask the model to judge the sentence again");
        RequireText(committed, shown, "Mix commits the sentence as shown on Enter");
    }
    composer.ForgetContext();
    composer.SetSentenceStart(false);
    Type(composer, L"github");
    composer.Convert();
    const auto* candidates = composer.FocusedCandidates();
    Require(candidates && candidates->front().text == L"github" &&
                candidates->front().kind == tekito::japanese::PhraseCandidate::Kind::English,
            "an English chunk converts to itself");
    RequireText(composer.Commit(), L"github", "and is committed so");
    Type(composer, L"push");
    composer.Convert();
    RequireText(composer.Commit(), L" push", "English after English takes a space before it");
    Type(composer, L"kikai");
    composer.Convert();
    const auto japanese = composer.Commit();
    Require(!japanese.empty() && japanese.front() >= 0x3000 && !composer.TakeSpaceBefore(),
            "Japanese after English takes none, and no space is left to take back");
    Type(composer, L"push");
    RequireText(composer.Commit(), L"push", "Enter takes an English chunk as Space would");
    composer.ForgetContext();
    Type(composer, L"kikai");
    RequireText(composer.Commit(), L"きかい", "Enter converts nothing: a Japanese chunk is committed as typed");
    {
        // Mix live conversion: Japanese shows converted as it is typed;
        // English stays as typed.
        composer.ForgetContext();
        composer.SetMixLiveConversion(true);
        Type(composer, L"kikai");
        const std::wstring live = SegmentsText(composer);
        composer.Cancel();
        composer.Clear();
        Type(composer, L"push");
        const std::wstring english = SegmentsText(composer);
        composer.Clear();
        composer.SetMixLiveConversion(false);
        Type(composer, L"kikai");
        const std::wstring off = SegmentsText(composer);
        composer.Clear();
        Type(composer, L"push");
        const std::wstring englishOff = SegmentsText(composer);
        composer.Clear();
        Require(!live.empty() && live.front() >= 0x4E00 && english == englishOff && off == L"きかい",
                "Mix live conversion shows Japanese converted, English as typed, and is off by default");
    }
    {
        // Clear drops the chunks held for Enter (the text service clears a
        // composition that ended); Escape still drops only the chunk typed.
        const auto alone = [&] {
            composer.ForgetContext();
            composer.SetSentenceStart(false);
            Type(composer, L"kikai");
            composer.Convert();
            return composer.Commit();
        };
        const std::wstring expected = alone();
        composer.ForgetContext();
        composer.SetSentenceStart(false);
        Type(composer, L"watasiha");
        composer.Convert();
        Type(composer, L"kikai");
        composer.Cancel();
        Require(composer.IsComposing() && !composer.Segments().empty() && composer.Segments().front().settled,
                "Escape on a chunk typed keeps the chunks held before it");
        Type(composer, L"kikai");
        composer.Convert();
        composer.Clear();
        Require(!composer.IsComposing() && composer.Segments().empty(), "Clear drops the chunks held for Enter");
        RequireText(alone(), expected, "what is typed after Clear is committed without the chunks dropped");
    }

    {
        // A vowel typed alone stays kana when the sentence is read again,
        // unless an English word is beside it.
        const auto typed = [&](std::initializer_list<std::wstring_view> chunks) {
            composer.ForgetContext();
            composer.SetSentenceStart(true);
            for (const auto chunk : chunks) {
                Type(composer, chunk);
                composer.Convert();
            }
            Type(composer, L"kikai");
            const auto shown = composer.Segments();
            (void)composer.Commit();
            composer.ForgetContext();
            return shown.empty() ? std::wstring() : shown.front().text;
        };
        const auto kana = typed({L"i", L"ga"});
        const auto letter = typed({L"i", L"push"});
        composer.SetSingleVowelKana(false);
        const auto letterOff = typed({L"i", L"push"});
        composer.SetSingleVowelKana(true);
        Require(kana.starts_with(L"い"), "i before Japanese stays い");
        Require(!letter.empty() && letter == letterOff, "i before an English word is read as the sentence reads it");
    }

    using tekito::japanese::JapaneseComposer;
    RequireText(JapaneseComposer::SpacedEnglish(L"", L"\u4ECA\u65E5\u306FGitHub\u306Bpush\u3057\u305F"),
                L"\u4ECA\u65E5\u306F GitHub \u306B push \u3057\u305F", "spaces between Japanese and English");
    RequireText(JapaneseComposer::SpacedEnglish(L"GitHub", L"\u306B"), L" \u306B", "and against the text before");
    RequireText(JapaneseComposer::SpacedEnglish(L"", L"3\u6642\u3001iPhone15\u3092"), L"3\u6642\u3001iPhone15 \u3092",
                "not by digits alone or punctuation");
    RequireText(JapaneseComposer::SpacedEnglish(L"iPhone15", L"\u3092"), L" \u3092",
                "alphanumeric English ending in digits still spaces before Japanese across commits");
    RequireText(JapaneseComposer::SpacedEnglish(L"Windows11", L"\u6A19\u6E96\u306E"), L" \u6A19\u6E96\u306E",
                "Windows11 before Japanese across commits");
    RequireText(JapaneseComposer::SpacedEnglish(L"\u305D\u308C\u306F", L"OS"), L" OS",
                "Japanese before English across commits");
    RequireText(JapaneseComposer::SpacedEnglish(L"2026", L"\u5E74"), L"\u5E74",
                "pure digits before Japanese stay unspaced across commits");
    RequireText(JapaneseComposer::SpacedEnglish(L"\uFA11", L"OS"), L" OS",
                "CJK compatibility ideograph before English spaces");
    Require(JapaneseComposer::NeedsSpaceBeforeEnglish(L"\u305D\u308C\u306F") &&
                !JapaneseComposer::NeedsSpaceBeforeEnglish(L"\u305D\u308C\u306F ") &&
                !JapaneseComposer::NeedsSpaceBeforeEnglish(L"\u300C") &&
                !JapaneseComposer::NeedsSpaceBeforeEnglish(L""),
            "NeedsSpaceBeforeEnglish detects trailing Japanese letter");
    RequireText(JapaneseComposer::SpacedEnglish(L"", L"I want to go"), L"I want to go", "English stays");
    {
        // A chunk that reads both ways, Japanese in a Japanese sentence
        // (kikai, here an English word too): the English picked is first the
        // next time (picked twice for an everyday Japanese word), and
        // Japanese again once that is picked.
        struct BothWays final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override { return word == L"kikai" ? 3.0 : 0.0; }
        } both;
        const tekito::japanese::ChunkJudge bothJudge(table, converter, nullptr, both, nullptr);
        tekito::japanese::JapaneseLearningStore learning;
        MixComposer learner(&table);
        learner.SetConverter(&converter);
        learner.SetChunkJudge(&bothJudge);
        learner.SetLearning(&learning);
        const auto typed = [&] {
            learner.ForgetContext();
            learner.SetSentenceStart(false);
            Type(learner, L"watasiha");
            learner.Convert();
            Type(learner, L"kikai");
            learner.Convert();
            std::wstring text;
            for (const auto& s : learner.Segments()) text += s.text;
            return text;
        };
        const auto pickEnglish = [&] {
            bool picked = false;
            for (int i = 0; i < 12 && !picked; ++i) {
                learner.NextCandidate();
                std::wstring text;
                for (const auto& s : learner.Segments()) text += s.text;
                picked = text.find(L"kikai") != std::wstring::npos;
            }
            learner.Commit();
            return picked;
        };
        const auto first = typed();
        Require(first.find(L"kikai") == std::wstring::npos, "the second kikai is Japanese at first");
        Require(pickEnglish(), "and its English is among the choices");
        Require(learning.Language(L"kikai") && learning.Language(L"kikai")->toEnglish == 1, "the pick is learned");
        if (bothJudge.EverydayJapanese(L"kikai")) {
            Require(typed().find(L"kikai") == std::wstring::npos, "everyday Japanese stays first after one pick");
            Require(pickEnglish(), "and is picked again");
        }
        Require(typed().find(L"kikai") != std::wstring::npos, "then the English comes first");
        learner.Clear();
        for (int round = 0; round < 2; ++round) {
            const bool english = typed().find(L"kikai") != std::wstring::npos;
            bool japanese = !english;
            for (int i = 0; i < 12 && !japanese; ++i) {
                learner.NextCandidate();
                std::wstring text;
                for (const auto& s : learner.Segments()) text += s.text;
                japanese = text.find(L"kikai") == std::wstring::npos;
            }
            learner.Commit();
        }
        Require(typed().find(L"kikai") == std::wstring::npos, "and Japanese again once Japanese is picked over it");
        learner.Clear();
    }
    composer.SetChunkJudge(nullptr);
    Type(composer, L"push");
    composer.Convert();
    Require(composer.Preedit() != L"push", "without mixed typing the keys are romaji");
    composer.Clear();
}

void TestRomajiCorrection(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    // Slips are corrected in the key lattice, English words or not.
    const tekito::japanese::KeyConverter keyConverter(pack.dictionary, pack.matrix, converter, table);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetKeyConverter(&keyConverter);

    RequireText(Type(composer, L"arigatpu"), L"ありがｔぷ", "a slipped key leaves a letter");
    composer.Convert();
    const auto fixed = composer.Preedit();
    Require(fixed.find(L'ｔ') == std::wstring::npos && fixed.find(L"ありがと") != std::wstring::npos,
            "Space converts the corrected reading ありがとう");
    composer.Cancel();
    RequireText(composer.Preedit(), L"ありがｔぷ", "Esc goes back to what was typed");
    composer.Clear();

    Type(composer, L"sjigoto");
    composer.Convert();
    Require(composer.Preedit().find(L"仕事") != std::wstring::npos, "sjigoto converts as しごと");
    composer.Clear();

    // A letter left last is meant: no slip drops or changes it.
    for (const auto* keys : {L"ok", L"arigatouk", L"kk"}) {
        Type(composer, keys);
        const auto typed = composer.Preedit();
        composer.Convert();
        Require(!typed.empty() && composer.Preedit().ends_with(typed.back()), "Space keeps a letter typed last");
        composer.Clear();
    }

    // Slips that still read as kana: a neighboring key, a key dropped, an
    // extra key, two keys swapped.
    for (const auto* keys : {L"arigayougozaimasu", L"arigtougozaimasu", L"arigatouggozaimasu",
                             L"arigatougozaimsau"}) {
        RequireText(Type(composer, keys).substr(0, 2), L"あり", "the slip is typed as it is");
        composer.Convert();
        RequireText(composer.Preedit(), L"ありがとうございます", "Space converts what was meant");
        composer.Clear();
    }
    // The keys as typed stay a choice, second.
    Type(composer, L"arigayougozaimasu");
    composer.Convert();
    {
        const auto* list = composer.FocusedCandidates();
        Require(list && list->size() > 1 && (*list)[1].reading == L"ありがようございます",
                "after a slip undone, the keys as typed are the second choice");
    }
    composer.Clear();
    Type(composer, L"shigotogaowatta");
    composer.Convert();
    const std::wstring meant = composer.Preedit();
    composer.Clear();
    Type(composer, L"shigotogaowqtta");
    composer.Convert();
    RequireText(composer.Preedit(), meant, "a slip inside a sentence");
    composer.Clear();
    // The first key typed twice: a phrase does not start with っ, but a
    // short input may be meant so.
    Type(composer, L"sshigotoga");
    composer.Convert();
    RequireText(composer.Preedit().substr(0, 2), L"仕事", "sshigotoga converts as しごとが");
    composer.Clear();
    Type(composer, L"kka");
    composer.Convert();
    RequireText(composer.Preedit().substr(0, 1), L"っ", "kka stays っか");
    composer.Clear();

    // A dropped consonant (ikaiga: kikaiga) is undone when the words read
    // better so; the other spelling is one pick away.
    Type(composer, L"ikaigatomaru");
    composer.Convert();
    const std::wstring first = composer.Preedit();
    composer.NextCandidate();
    const auto* listed = composer.FocusedCandidates();
    Require(first.starts_with(L"\u6A5F"), "ikaiga converts as きかいが");
    Require(std::any_of(listed->begin(), listed->end(),
                        [](const tekito::japanese::PhraseCandidate& c) { return c.text.starts_with(L"機械が"); }),
            "the list offers 機械が for ikaiga");
    composer.Clear();

    // A slip that split a short input into phrases: the whole input read
    // again is in the list, and choosing it makes one phrase of it.
    Type(composer, L"hahimemashite");
    composer.Convert();
    Require(composer.Segments().size() > 1, "the slip splits hahimemashite into phrases");
    composer.NextCandidate();
    const auto* phraseList = composer.FocusedCandidates();
    const auto whole = std::find_if(phraseList->begin(), phraseList->end(),
                                    [](const tekito::japanese::PhraseCandidate& c) { return c.text == L"はじめまして"; });
    Require(whole != phraseList->end() && whole->slip && whole->reading == L"はじめまして",
            "the first phrase's list has the whole input read again");
    Require(whole - phraseList->begin() < 9, "on the list's first page");
    const auto wholeAt = static_cast<std::size_t>(whole - phraseList->begin());
    composer.SelectCandidate(wholeAt);
    composer.MoveFocus(1);
    Require(composer.Segments().size() > 1 && composer.Preedit().find(L"はじめまして") == std::wstring::npos,
            "Right from the whole input shows the phrases, not the whole input and the phrases after it");
    composer.MoveFocus(-1);
    composer.SelectCandidate(wholeAt);
    RequireText(composer.Preedit(), L"はじめまして", "choosing it shows the whole input as it");
    Require(composer.Segments().size() == 1, "as one phrase");
    RequireText(composer.Commit(), L"はじめまして", "and commits it");
    composer.Clear();

    Type(composer, L"thnaks");
    composer.Convert();
    Require(composer.Preedit().find(L'ｔ') != std::wstring::npos, "many unreadable letters stay as typed");
    composer.Clear();

    Type(composer, L"kikai");
    composer.Convert();
    Require(composer.Preedit().find(L"機") != std::wstring::npos, "correct romaji is not touched");
    composer.Clear();

    // Off: Space keeps the reading as typed; the list may still offer the fix.
    composer.SetSlipAutoApply(false);
    Type(composer, L"arigatpu");
    composer.Convert();
    Require(composer.Preedit().find(L'ｔ') != std::wstring::npos,
            "with slip auto-apply off, Space keeps the typed reading");
    composer.Clear();
    composer.SetSlipAutoApply(true);

    // After a slip is undone, F10 and typed forms still expose the keys typed.
    Type(composer, L"arigatpu");
    composer.Convert();
    Require(composer.Preedit().find(L'ｔ') == std::wstring::npos, "Space undoes the slip");
    composer.Transliterate(KanaForm::HalfWidthAlphanumeric);
    RequireText(composer.Preedit(), L"arigatpu", "F10 after a slip shows the keys typed");
    composer.Clear();
    Type(composer, L"arigatpu");
    composer.Convert();
    composer.NextCandidate();
    const auto* afterSlip = composer.FocusedCandidates();
    Require(afterSlip && std::any_of(afterSlip->begin(), afterSlip->end(),
                                     [](const tekito::japanese::PhraseCandidate& c) { return c.text == L"arigatpu"; }),
            "typed forms still list the keys after a slip");
    composer.Clear();
}

void TestPrediction(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const auto predicted = converter.Predict(L"ありが", 5);
    Require(!predicted.empty() && predicted.front().reading.starts_with(L"ありが") &&
                predicted.front().reading.size() > 3,
            "words that start with ありが are predicted");

    tekito::japanese::JapaneseLearningStore learning;
    MixComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetLearning(&learning);
    Type(composer, L"a");
    Require(composer.Predictions().empty(), "prediction is off by default");
    composer.Clear();

    composer.SetPredictionEnabled(true);
    Type(composer, L"a");
    Require(composer.Predictions().empty(), "one kana predicts nothing");
    Type(composer, L"riga");
    Require(!composer.Predictions().empty(), "ありが predicts words");
    Require(!composer.ChosenPrediction(), "nothing is chosen until Tab");
    RequireText(composer.Preedit(), L"ありが", "predictions do not change the text");
    composer.NextPrediction();
    Require(composer.ChosenPrediction() == 0u, "Tab chooses the first prediction");
    composer.PreviousPrediction();
    Require(composer.ChosenPrediction() == composer.Predictions().size() - 1, "Up wraps to the last");
    composer.ChoosePrediction(0);
    const auto chosen = composer.Predictions().front().text;
    RequireText(composer.Commit(), chosen, "Enter commits the chosen prediction");

    Type(composer, L"ariga");
    RequireText(composer.Predictions().front().text, chosen, "a prediction chosen before comes first");
    Type(composer, L"k");
    Require(composer.Predictions().empty(), "a pending key hides predictions");
    composer.Backspace();
    Require(!composer.Predictions().empty(), "Backspace brings them back");
    composer.Convert();
    Require(composer.Predictions().empty(), "converting puts predictions away");
    composer.Clear();

    // Live: a pause converts again but keeps the predictions for Tab.
    composer.SetLiveConversion(true);
    Type(composer, L"ariga");
    Require(!composer.Predictions().empty(), "live: ありが predicts words");
    (void)composer.RefineLive();
    Require(!composer.Predictions().empty(), "live: a pause keeps the predictions");
    composer.NextPrediction();
    const auto pickedLive = composer.Predictions()[*composer.ChosenPrediction()].text;
    RequireText(composer.Commit(), pickedLive, "live: Enter commits the prediction Tab picked after the pause");
    composer.SetLiveConversion(false);

    // Mix: Enter takes the prediction picked with Tab, not a conversion.
    struct NoWords final : tekito::IFrequencyProvider {
        double Score(std::wstring_view) const noexcept override { return 0.0; }
    } noWords;
    const tekito::japanese::ChunkJudge judge(table, converter, nullptr, noWords, nullptr);
    composer.SetChunkJudge(&judge, 0);
    Type(composer, L"ariga");
    composer.NextPrediction();
    const auto picked = composer.Predictions()[*composer.ChosenPrediction()].text;
    RequireText(composer.Commit(), picked, "Mix: Enter commits the prediction chosen with Tab");
    Type(composer, L"ariga");
    composer.Convert();
    Type(composer, L"ariga");
    composer.NextPrediction();
    const auto second = composer.Predictions()[*composer.ChosenPrediction()].text;
    const auto sentence = composer.Commit();
    Require(sentence.ends_with(second), "after another chunk too");
    composer.SetChunkJudge(nullptr, 0);
}

void TestUserWords(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::JapaneseUserDictionary;
    using tekito::japanese::UserPartsOfSpeech;
    using tekito::japanese::UserWordKind;

    const auto parsed = UserPartsOfSpeech::Parse("# kind\tleft\tright\tcost\nnoun\t12\t13\t4000\r\nbogus\t1\t1\t1\nplace\tx\t1\t1\n");
    Require(parsed.For(UserWordKind::Noun).has_value() && parsed.For(UserWordKind::Noun)->left == 12 &&
                parsed.For(UserWordKind::Noun)->right == 13 && !parsed.For(UserWordKind::Place),
            "pos.tsv rows are read; unknown kinds and bad numbers are skipped");
    Require(tekito::japanese::KindFromName(tekito::japanese::KindName(UserWordKind::GivenName)) ==
                UserWordKind::GivenName,
            "a kind's name reads back as the kind");

    const auto parts = UserPartsOfSpeech::Load(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-mini" / L"pos.tsv");
    Require(parts.For(UserWordKind::Surname).has_value() && parts.For(UserWordKind::Symbol).has_value(),
            "the test pack has a part of speech for each kind");

    JapaneseUserDictionary none;
    none.Set({{L"なかの", L"中埜", UserWordKind::Surname}}, UserPartsOfSpeech{});
    Require(none.Empty(), "without parts of speech no user word is used");

    JapaneseUserDictionary user;
    user.Set({{L"なかの", L"中埜", UserWordKind::Surname},
              {L"てきとう", L"TEKITO", UserWordKind::ProperNoun},
              {L"てきとう", L"TEKITO", UserWordKind::ProperNoun}},
             parts);
    Require(user.Size() == 2, "a word added twice is kept once");

    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const auto plain = converter.Convert(L"なかの");
    Require(!plain.empty() && plain.front().candidates.front().text != L"中埜",
            "without the user's word なかの converts as the dictionary has it");
    const auto withUser = converter.Convert(L"なかの", {}, 0, {}, &user);
    Require(withUser.size() == 1, "なかの stays one phrase");
    RequireText(withUser.front().candidates.front().text, L"中埜", "the user's word comes first for its reading");
    Require(HasCandidate(withUser.front(), plain.front().candidates.front().text, 8),
            "the dictionary's words are still offered");

    const auto best = converter.Best(L"てきとう", 0, &user);
    Require(best && best->text == L"TEKITO", "a word the dictionary lacks converts from the user's words");
    const auto predicted = converter.Predict(L"てき", 5, &user);
    Require(!predicted.empty() && predicted.front().text == L"TEKITO", "the user's words are predicted first");

    // Offered, not first; and never offered.
    const auto dictionaryFirst = plain.front().candidates.front().text;
    JapaneseUserDictionary offered;
    offered.Set({{L"なかの", L"中埜", UserWordKind::Surname, tekito::japanese::UserWordAction::Suggest}}, parts);
    const auto withOffer = converter.Convert(L"なかの", {}, 0, {}, &offered);
    Require(withOffer.front().candidates.size() > 1 && withOffer.front().candidates[0].text == dictionaryFirst &&
                withOffer.front().candidates[1].text == L"中埜",
            "a word only to offer comes second and the conversion stays");
    const auto offeredPredictions = converter.Predict(L"なか", 5, &offered);
    Require(std::any_of(offeredPredictions.begin(), offeredPredictions.end(),
                        [](const tekito::japanese::Prediction& p) { return p.text == L"中埜"; }),
            "a word only to offer is predicted too");

    JapaneseUserDictionary hidden;
    hidden.Set({{L"なかの", dictionaryFirst, UserWordKind::Noun, tekito::japanese::UserWordAction::Suppress}}, parts);
    const auto withHidden = converter.Convert(L"なかの", {}, 0, {}, &hidden);
    Require(!withHidden.empty() && !HasCandidate(withHidden.front(), dictionaryFirst, 40),
            "a suppressed word is never offered for its reading");
    const auto hiddenBest = converter.Best(L"なかの", 0, &hidden);
    Require(!hiddenBest || hiddenBest->text != dictionaryFirst, "nor chosen as the likeliest");

    // Ctrl+Delete on a word never learned hides it: out of the list, and the
    // word (the particle left off) for the user's words.
    {
        JapaneseComposer hide(&table);
        hide.SetConverter(&converter);
        Type(hide, L"nakanoha");
        hide.Convert();
        hide.ShowCandidates();
        Require(hide.IsCandidateListOpen(), "the list is open");
        const auto* listed = hide.FocusedCandidates();
        std::size_t index = 0;
        while (index < listed->size() && (*listed)[index].kind != tekito::japanese::PhraseCandidate::Kind::Dictionary) ++index;
        Require(index < listed->size(), "a word of the dictionary in the list");
        hide.SelectCandidate(index);
        hide.ShowCandidates();
        const std::wstring chosen = (*hide.FocusedCandidates())[hide.FocusedSelection()].text;
        Require(hide.CanHideChosen(), "a word never learned can be hidden");
        const auto word = hide.HideChosen();
        Require(word && !word->second.empty() && chosen.starts_with(word->second), "the word hidden");
        Require(word->first.size() < 5 || !word->second.ends_with(L"は"), "the particle left off");
        const auto* after = hide.FocusedCandidates();
        Require(std::none_of(after->begin(), after->end(), [&](const auto& c) { return c.text == chosen; }),
                "out of the list");
        hide.Clear();
    }

    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetUserDictionary(&user);
    Type(composer, L"tekitou");
    composer.Convert();
    RequireText(composer.Preedit(), L"TEKITO", "the composer converts to the user's word");
    composer.Clear();
    composer.SetUserDictionary(nullptr);
    Type(composer, L"nakano");
    composer.Convert();
    Require(composer.Preedit() != L"中埜", "without the user dictionary the word is gone");
}

void TestContext(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    Require(composer.Context() == 0, "typing starts at the start of a sentence");
    Type(composer, L"watashino");
    composer.Convert();
    RequireText(composer.Commit(), L"私の", "the first phrase commits");
    Require(composer.Context() != 0, "what was committed is where the next conversion starts");
    const auto after = composer.Context();
    Type(composer, L"namaeha");
    composer.Convert();
    const auto* candidates = composer.FocusedCandidates();
    const auto alone = converter.Convert(L"なまえは");
    const auto followed = converter.Convert(L"なまえは", {}, after);
    Require(candidates && !alone.empty() && !followed.empty() &&
                candidates->front().cost == followed.front().candidates.front().cost,
            "the next phrase is converted as following it");
    (void)composer.Commit();
    composer.ForgetContext();
    Require(composer.Context() == 0, "forgetting starts afresh");
    Type(composer, L"kikai.");
    composer.Convert();
    (void)composer.Commit();
    Require(composer.Context() == 0, "a sentence that ended starts the next afresh");

    // Text written otherwise (the caret moved): its last word, from the
    // dictionary, is where the next conversion starts.
    composer.ForgetContext();
    composer.SetPrecedingText(L"私の");
    Require(composer.Context() == after, "written text goes on as the same text committed");
    composer.SetPrecedingText(L"天気です。");
    Require(composer.Context() == 0, "but not after a sentence that ended");
    composer.SetPrecedingText(L"私の");
    Type(composer, L"namae");
    composer.Convert();
    (void)composer.Commit();
    const auto own = composer.Context();
    composer.SetPrecedingText(L"私の名前");
    Require(composer.Context() == own, "a commit's own context stays");
    composer.ForgetContext();
    composer.SetPrecedingText(L"hello");
    Require(composer.Context() == 0, "nor after English");
}

void TestLanguageModel(const MiniPack& pack) {
    using tekito::japanese::LanguageModel;
    LanguageModel model;
    Require(model.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-lm-mini"), "the model opens");
    // The builder's hashes and these meet (scripts/ja/build-japanese-lm.py --mini).
    const auto count = model.LogCount(L"麻酔");
    Require(count && std::abs(*count - std::log(1000.0)) < 0.06, "word counts are read back");
    Require(!model.LogCount(L"xyz"), "a word the model lacks has none");
    const auto pmi = model.PairPmi(LanguageModel::PairStart(L"よろしく"), L"お願い");
    Require(pmi && std::abs(*pmi - 5.0) < 0.06, "pairs are read back");
    Require(!model.PairPmi(LanguageModel::PairStart(L"お願い"), L"よろしく"), "pairs have an order");
    const auto tie = model.Topic(L"麻酔", L"注射");
    Require(tie && std::abs(*tie - std::log(41.0)) < 0.06 && model.Topic(L"注射", L"麻酔") == tie,
            "sentence ties are read back, either way round");
    Require(!model.Topic(L"麻酔", L"駐車"), "words that do not share sentences have none");
    Require(LanguageModel::IsContentWord(L"注射") && !LanguageModel::IsContentWord(L"を") &&
                !LanguageModel::IsContentWord(L"する"),
            "content words have kanji or katakana");

    tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    converter.SetLanguageModel(&model);
    const std::vector<std::wstring> others{L"麻酔"};
    Require(std::abs(converter.TopicTie(L"注射する", others).value_or(0) - std::log(41.0)) < 0.06,
            "a word with the kana after it meets the others as its stem");
    Require(std::abs(converter.TopicTie(L"注射液", others).value_or(0) - std::log(41.0)) < 0.06,
            "and as a word a longer run starts with");
    Require(converter.TopicTie(L"駐車する", others).value_or(0) == 0.0, "a word that shares no sentences has no tie");
    Require(!converter.TopicTie(L"する", others), "kana alone is no word to tie");
    const auto phrases = converter.Convert(L"ますいをちゅうしゃする");
    Require(!phrases.empty(), "the sentence converts");
    std::wstring first;
    for (const auto& phrase : phrases) first += phrase.candidates.front().text;
    RequireText(first, L"麻酔を注射する", "the sentence's other words pick 注射 over 駐車");

    // Typed phrase by phrase: what was committed before counts too.
    const auto table = LoadTable();
    JapaneseComposer composer(table.get());
    composer.SetConverter(&converter);
    Type(composer, L"masuiwo");
    composer.Convert();
    RequireText(composer.Commit(), L"麻酔を", "the first phrase commits");
    Type(composer, L"chuushasuru");
    composer.Convert();
    RequireText(composer.Preedit(), L"注射する", "the committed 麻酔 picks 注射 for the next phrase");
    composer.Clear();
    composer.ForgetContext();
    Type(composer, L"chuushasuru");
    composer.Convert();
    Require(composer.FocusedCandidates() != nullptr, "without it the phrase still converts");

    LanguageModel damaged;
    Require(!damaged.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-mini"),
            "a folder without the model opens nothing");
}

void TestComposerLearning(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    tekito::japanese::JapaneseLearningStore learning;
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetLearning(&learning);

    Type(composer, L"kikaigatomaru");
    composer.Convert();
    const auto first = composer.Segments().front().text;
    const auto* candidates = composer.FocusedCandidates();
    std::size_t other = 1;
    while (other < candidates->size() && (*candidates)[other].text == first) ++other;
    const auto chosen = (*candidates)[other].text;
    composer.SelectCandidate(other);
    (void)composer.Commit();

    Type(composer, L"kikaigatomaru");
    composer.Convert();
    RequireText(composer.Segments().front().text, chosen, "the phrase chosen last time comes first");
    Require(!composer.CanForgetChosen(), "Ctrl+Delete needs the list open");
    composer.Convert();
    composer.PreviousCandidate();
    Require(composer.CanForgetChosen(), "a learned candidate can be forgotten");
    const auto forget = tekito::japanese::KeyPress::Of(tekito::keys::Key::Delete, tekito::keys::kCtrl);
    const auto command = tekito::japanese::TranslateKey(composer, forget, {});
    Require(command && command->action == tekito::japanese::KeyCommand::Action::ForgetChosen, "with Ctrl+Delete");
    (void)tekito::japanese::ApplyKey(composer, *command);
    composer.Cancel();
    composer.Clear();
    Type(composer, L"kikaigatomaru");
    composer.Convert();
    RequireText(composer.Segments().front().text, first, "forgotten, the converter's order is back");
    composer.Cancel();
    composer.Clear();

    learning.RecordChoice(L"なかのです", L"中野デス", L"中野です");
    composer.SetPredictionEnabled(true);
    Type(composer, L"nakano");
    composer.NextPrediction();
    Require(composer.Predictions().front().text == L"中野デス" && composer.CanForgetChosen(), "a learned prediction");
    Require(composer.ForgetChosen(), "Ctrl+Delete forgets it");
    Require(composer.Predictions().empty() || composer.Predictions().front().text != L"中野デス", "and it leaves the list");
    Require(!learning.Contains(L"なかのです", L"中野デス"), "and the learning");
    composer.SetPredictionEnabled(false);
    composer.Clear();

    composer.SetLearning(nullptr);
    Type(composer, L"kikaigatomaru");
    composer.Convert();
    RequireText(composer.Segments().front().text, first, "without learning the order is the converter's");

    tekito::japanese::KanjiSets variants;
    variants.AddVariants(U'機', U"机");
    composer.SetKanjiSets(&variants);
    composer.Clear();
    Type(composer, L"kikai");
    composer.Convert();
    const auto has = [&](std::wstring_view text) {
        const auto* list = composer.FocusedCandidates();
        return list && std::any_of(list->begin(), list->end(), [&](const auto& c) { return c.text == text; });
    };
    Require(has(L"机械") && composer.FocusedCandidates()->front().text != L"机械",
            "a word's kanji variants come in the list, after its words");
    composer.Clear();
    composer.SetKanjiVariants(false);
    Type(composer, L"kikai");
    composer.Convert();
    Require(!has(L"机械"), "with variants off, none");
    composer.SetKanjiVariants(true);
    composer.SetKanjiSets(nullptr);
    composer.Clear();
}

void TestKanjiSets() {
    using tekito::japanese::KanjiRange;
    {
        // A damaged line is passed over, never thrown at load time.
        const auto file = std::filesystem::temp_directory_path() / L"tekito-kanji-sets-test.tsv";
        {
            std::ofstream out(file, std::ios::binary);
            out << "\xE6\x9C\xAC\t1\r\n\xE9\xAC\xB1\tabc\n\xE6\xA1\x9C\t99999999999999999999\n";
        }
        tekito::japanese::KanjiSets loaded;
        bool threw = false;
        try {
            Require(loaded.Load(file), "kanji sets load the good lines");
        } catch (...) {
            threw = true;
        }
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        Require(!threw && loaded.Allows(L"本", KanjiRange::Kyoiku) && !loaded.Allows(L"鬱", KanjiRange::Joyo),
                "a level that is not a number is passed over, not thrown");
    }
    tekito::japanese::KanjiSets sets;
    sets.Add(U'本', 1);  // 教育, 1年
    sets.Add(U'鬱', 8);  // 常用
    sets.Add(U'桜', 5);  // 教育, 5年
    sets.Add(U'櫻', 9);  // 人名用
    Require(sets.Allows(L"薔薇", KanjiRange::All), "all: any kanji");
    Require(!sets.Allows(L"薔薇", KanjiRange::JoyoAndJinmei) && sets.Allows(L"櫻", KanjiRange::JoyoAndJinmei),
            "常用・人名用: 人名用 kanji, not others");
    Require(!sets.Allows(L"櫻", KanjiRange::Joyo) && sets.Allows(L"憂鬱", KanjiRange::Joyo) == false &&
                sets.Allows(L"鬱", KanjiRange::Joyo),
            "常用: not 人名用, nor kanji outside the sets");
    Require(!sets.Allows(L"鬱", KanjiRange::Kyoiku) && sets.Allows(L"本を読むゆううつ", KanjiRange::Kyoiku) == false &&
                sets.Allows(L"本をよむ、ホン abc", KanjiRange::Kyoiku),
            "教育: only 教育 kanji; kana, letters and marks always");
    Require(!sets.Allows(L"𠮟", KanjiRange::JoyoAndJinmei), "kanji outside the BMP are checked too");
    Require(sets.Allows(L"本", KanjiRange::Kyoiku, 1) && !sets.Allows(L"桜", KanjiRange::Kyoiku, 4) &&
                sets.Allows(L"桜", KanjiRange::Kyoiku, 5),
            "教育: up to a school year");
    Require(sets.Allows(L"本櫻", KanjiRange::Kyoiku, 1, true) && !sets.Allows(L"鬱", KanjiRange::Kyoiku, 6, true) &&
                sets.Allows(L"鬱櫻", KanjiRange::Joyo, 6, true),
            "人名用 kanji added to 教育 or 常用");

    sets.AddVariants(U'高', U"髙");
    sets.AddVariants(U'崎', U"﨑嵜");
    sets.AddVariants(U'吉', U"𠮷");
    const auto forms = sets.VariantForms(L"高崎", 6);
    Require(forms == std::vector<std::wstring>{L"髙崎", L"高﨑", L"高嵜"}, "one kanji written another way at a time");
    Require(sets.VariantForms(L"高崎", 2).size() == 2, "at most as many as asked");
    Require(sets.VariantForms(L"吉野", 6) == std::vector<std::wstring>{L"𠮷野"}, "variants outside the BMP");
    Require(sets.VariantForms(L"たかはし", 6).empty(), "kana has none");

    // 旧字体 and the other variants (異体字), told apart for the list's tags.
    using Kind = tekito::japanese::KanjiSets::VariantKind;
    sets.Add(U'国', 2);
    sets.Add(U'高', 2);
    sets.Add(U'崎', 4);
    sets.AddVariants(U'国', U"國圀");
    sets.AddVariants(U'國', U"国");
    sets.AddVariants(U'圀', U"国");
    sets.AddVariants(U'髙', U"高");
    sets.AddVariants(U'﨑', U"崎");
    sets.AddOldForms(U'国', U"國");
    sets.AddOldForms(U'桜', U"櫻");
    const auto standard = [&](std::wstring_view text) {
        const auto form = sets.StandardForm(text);
        return form ? form->text + (form->kind == Kind::Old ? L":old" : L":other") : std::wstring(L"-");
    };
    RequireText(standard(L"國"), L"国:old", "國 is 国's old form");
    RequireText(standard(L"櫻井"), L"桜井:old", "an old form that is 人名用 too");
    RequireText(standard(L"圀"), L"国:other", "圀 is another variant");
    RequireText(standard(L"髙﨑"), L"高崎:other", "髙 and 﨑 are other variants");
    RequireText(standard(L"高崎"), L"-", "常用 kanji stay");

    using Row = tekito::japanese::CandidateList::Row;
    std::vector<Row> rows(4);
    rows[0].text = L"国";
    rows[1].text = L"國";
    rows[2].text = L"圀";
    rows[3].text = L"櫻";
    tekito::japanese::MarkVariantForms(rows, &sets);
    Require(!rows[0].oldForm && !rows[0].variantForm && rows[1].oldForm && rows[2].variantForm,
            "the list tags 國 旧字体 and 圀 異体字 beside 国");
    Require(!rows[3].oldForm && !rows[3].variantForm, "but not 櫻 with no 桜 in the list");
}

void TestMeanings() {
    tekito::japanese::MeaningDictionary meanings;
    Require(meanings.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"meanings-mini"), "the meaning packs open");
    const auto first = [&](std::wstring_view text, std::wstring_view reading) {
        const auto meaning = meanings.Lookup(text, reading);
        return meaning ? meaning->headword + L":" + meaning->senses.front() : std::wstring(L"-");
    };
    RequireText(first(L"私", L"わたし"), L"私:自分自身のことを指す一人称。", "the reading picks the row");
    RequireText(first(L"私", L""), L"私:一人称。", "without a reading, the row that names none");
    RequireText(first(L"私の", L"わたしの"), L"私:自分自身のことを指す一人称。", "particles come off");
    RequireText(first(L"会った", L"あった"), L"会う:人と同じ場所で時間を共有する。",
                "an inflected verb finds its dictionary form, not the single kanji");
    RequireText(first(L"食べました", L"たべました"), L"食べる:口から嚙んで飲み込む。", "longer inflections too");
    RequireText(first(L"行った", L"いった"), L"行く:ある場所へ移動する。", "the reading tells 行く from 行う");
    RequireText(first(L"機械", L"きかい"), L"機械:仕事をする装置。", "WordNet fills in for Wiktionary");
    RequireText(first(L"はし", L"はし"), L"はし:川に渡した構築物。", "kana words are found as they are");
    RequireText(first(L"はしった", L"はしった"), L"-", "but kana is never cut into another word");
    // Wiktionary's pointers to other entries are never shown as meanings.
    RequireText(first(L"10代", L""), L"10代:年齢が十歳から十九歳までの間。", "a pointer is the entry it points to");
    RequireText(first(L"お下がり", L""), L"お下がり:目上の人から譲られた使い古しの物。", "written without brackets too");
    RequireText(first(L"あかぎ", L""), L"あかぎ:姓や地名のなのり。", "a last sentence that only points goes");
    RequireText(first(L"ボタン", L""), L"ボタン:衣服の合わせ目に用いる留め具。", "whatever it names");
    RequireText(first(L"ゲール語", L""), L"ゲール語:ケルト系の言語。", "and a pointer in brackets");
    RequireText(first(L"おおたか", L""), L"おおたか:鳥の名", "an entry not there: what came before it");
    RequireText(first(L"どら焼き", L""), L"-", "a pointer to nothing is no meaning");
    RequireText(first(L"何故", L""), L"何故:どうして。なぜ。", "a row pointing to nothing gives way to the next row");
    RequireText(first(L"盛り土", L""), L"盛り土:土を盛り上げること。", "each entry a pointer names, without its reading");
    RequireText(first(L"かの", L""), L"かの:（すでに話題に出た事項を参照する）あの。その。",
                "参照 in an explanation stays");
    const auto english = meanings.Lookup(L"Meeting");
    Require(english && english->senses.size() == 2 && english->senses[1] == L"the act of coming together",
            "English meanings are split into senses");
    Require(!meanings.Lookup(L"xyzzy") && !meanings.Lookup(L"犬"), "unknown words have no meaning");

    using tekito::japanese::MeaningLanguage;
    const auto in = [&](std::wstring_view text, std::wstring_view reading, MeaningLanguage language) {
        const auto meaning = meanings.Lookup(text, reading, language);
        return meaning ? meaning->headword + L":" + meaning->senses.front() : std::wstring(L"-");
    };
    RequireText(in(L"Meeting", L"", MeaningLanguage::Japanese), L"meeting:会議、ミーティング：公式に準備された集まり",
                "an English word in Japanese");
    RequireText(in(L"会った", L"あった", MeaningLanguage::English), L"会う:meet: come together",
                "a Japanese word in English, from its dictionary form");
    RequireText(in(L"私", L"わたし", MeaningLanguage::English), L"-",
                "English UI does not fall back to Japanese glosses when no English meaning exists");
    RequireText(in(L"Meeting", L"", MeaningLanguage::English), first(L"Meeting", L""),
                "an English word in English is as before");
    // Single kana and single Latin letters suppress noisy popups; single kanji stays.
    Require(!meanings.Lookup(L"あ", L"あ") && !meanings.Lookup(L"ア", L"あ") &&
                !meanings.Lookup(L"a", L"", MeaningLanguage::Japanese) &&
                !meanings.Lookup(L"x", L"", MeaningLanguage::Word),
            "single kana and single Latin letters return no meaning");
    Require(meanings.Lookup(L"私", L"わたし", MeaningLanguage::Japanese).has_value(),
            "single kanji still shows its meaning for homophone disambiguation");

    // Another form of an English word: that word's meaning, with the form.
    const auto form = [&](std::wstring_view text, MeaningLanguage language) {
        const auto meaning = meanings.Lookup(text, L"", language);
        return meaning ? meaning->headword + L"|" + meaning->base + L"|" + meaning->form + L"|" + meaning->senses.front()
                       : std::wstring(L"-");
    };
    RequireText(form(L"meetings", MeaningLanguage::Japanese), L"meetings|meeting|plural+third-person|会議、ミーティング：公式に準備された集まり",
                "a plural (meeting is a noun and a verb) in Japanese");
    RequireText(form(L"ran", MeaningLanguage::Word), L"ran|run|past|a score in baseball", "an irregular past tense");
    RequireText(form(L"running", MeaningLanguage::Word), L"running|run|present-participle|a score in baseball",
                "a doubled consonant before -ing");
    const auto asIs = meanings.Lookup(L"meeting");
    Require(asIs && asIs->base.empty() && asIs->form.empty(), "a word as it is has no form");
    Require(!meanings.Lookup(L"xyzzys"), "an unknown word's endings make no word");

    tekito::japanese::MeaningDictionary missing;
    Require(!missing.Open(L"Z:/no-such-folder") && !missing.Lookup(L"私"), "missing packs just mean no meanings");
}

}  // namespace

bool Contains(const std::vector<std::wstring>& list, std::wstring_view text) {
    return std::find(list.begin(), list.end(), text) != list.end();
}

void TestSpecialConversions(const RomajiTable& table, const MiniPack& pack) {
    using tekito::LocalTime;
    using tekito::SpecialConversions;
    using Language = SpecialConversions::Language;
    SpecialConversions special;
    Require(special.Load(tekito::PackDirectory(L"special-conversions") / L"rules.tsv"),
            "the special-conversions pack loads");

    const LocalTime morning{2026, 9, 29, 6, 5};  // a Tuesday
    const auto today = special.Dates(Language::English, L"today", morning);
    Require(today.size() >= 3, "today has several formats");
    RequireText(today[0], L"September 29, 2026", "today, written out");
    Require(Contains(today, L"2026-09-29") && Contains(today, L"Tuesday, September 29"), "today as ISO and with the weekday");
    Require(Contains(special.Dates(Language::English, L"now", morning), L"6:05 AM"), "now, in the morning");
    RequireText(special.Dates(Language::English, L"tomorrow", morning)[0], L"September 30, 2026", "tomorrow");
    Require(special.Dates(Language::English, L"table", morning).empty(), "other words have no date");
    const auto heart = special.SymbolsNamed(L"heart");
    Require(heart.size() == 2 && heart[0] == L"\x2661" && heart[1] == L"\x2665", "heart names its symbols, the outline first");
    Require(special.SymbolsNamed(L"table").empty(), "other words name no symbol");

    const auto kyou = special.Dates(Language::Japanese, L"きょう", morning);
    RequireText(kyou[0], L"2026/09/29", "きょう, with slashes");
    Require(Contains(kyou, L"2026年9月29日") && Contains(kyou, L"9月29日(火)") && Contains(kyou, L"令和8年9月29日") &&
                Contains(kyou, L"火曜日"),
            "きょう in kanji, with the weekday and the era");
    RequireText(special.Dates(Language::Japanese, L"あした", {2026, 9, 30, 0, 0})[0], L"2026/10/01",
                "あした goes into the next month");
    Require(Contains(special.Dates(Language::Japanese, L"らいげつ", {2026, 1, 31, 0, 0}), L"2026年2月"),
            "らいげつ from the end of January");
    Require(Contains(special.Dates(Language::Japanese, L"いま", {2026, 9, 29, 13, 5}), L"午後1時5分"),
            "いま in the afternoon");
    Require(Contains(special.Dates(Language::Japanese, L"ことし", {2019, 6, 1, 0, 0}), L"令和元年"),
            "the first year of an era is 元年");
    // Weekdays: the next one (today's included), or that of a week from Monday.
    RequireText(special.Dates(Language::Japanese, L"きんよう", morning)[0], L"10/2(金)", "きんよう: the next Friday");
    RequireText(special.Dates(Language::Japanese, L"かようび", morning)[0], L"9/29(火)", "かようび: today, a Tuesday");
    RequireText(special.Dates(Language::Japanese, L"らいしゅうのげつよう", morning)[0], L"10/5(月)", "next week's Monday");
    RequireText(special.Dates(Language::Japanese, L"せんしゅうにちようび", morning)[0], L"9/27(日)",
                "last week's Sunday, its week from Monday");
    RequireText(special.Dates(Language::English, L"friday", morning)[0], L"Friday, October 2", "friday");
    // Eight digits that are a date.
    const auto digits = special.DigitDates(Language::Japanese, L"20261115");
    Require(!digits.empty() && digits[0] == L"2026/11/15" && Contains(digits, L"2026年11月15日") &&
                !Contains(digits, L"日曜日"),
            "20261115 as a date, not its weekday alone");
    Require(special.DigitDates(Language::Japanese, L"20261131").empty() &&
                special.DigitDates(Language::Japanese, L"12345678").empty(),
            "no date for digits that are none");

    const auto numbers = special.Numbers(L"1234");
    Require(Contains(numbers, L"１２３４") && Contains(numbers, L"1,234") && Contains(numbers, L"千二百三十四") &&
                Contains(numbers, L"一二三四") && Contains(numbers, L"壱阡弐百参拾四"),
            "a number with commas and in kanji");
    Require(Contains(numbers, L"\x216F\x216D\x216D\x2169\x2169\x2169\x2160\x2164"), "a number in Roman numerals");
    Require(Contains(special.Numbers(L"１２"), L"十二") && Contains(special.Numbers(L"12"), L"\x216B") &&
                Contains(special.Numbers(L"12"), L"\x246B") && Contains(special.Numbers(L"12"), L"\x24EC") &&
                Contains(special.Numbers(L"12"), L"\x247F"),
            "twelve in kanji, as one Roman numeral, circled, black-circled and parenthesized");
    Require(Contains(special.Numbers(L"0"), L"\x24EA") && Contains(special.Numbers(L"0"), L"\x24FF") &&
                Contains(special.Numbers(L"1"), L"\x2776") && Contains(special.Numbers(L"1"), L"\x2474"),
            "zero and one include black-circled and parenthesized forms");
    {
        const auto m0 = SpecialConversions::DecoratedNumbers(L"まる0");
        Require(m0.size() >= 3 && m0[0] == L"\x24EA" && m0[1] == L"\x24FF" && m0[2] == L"丸0", "まる0 -> ⓪, ⓿, 丸0");
        const auto m1 = SpecialConversions::DecoratedNumbers(L"まる1");
        Require(m1.size() >= 3 && m1[0] == L"\x2460" && m1[1] == L"\x2776" && m1[2] == L"丸1", "まる1 -> ①, ❶, 丸1");
        const auto mi = SpecialConversions::DecoratedNumbers(L"まるいち");
        Require(!mi.empty() && mi[0] == L"\x2460", "まるいち -> ①");
        const auto m50 = SpecialConversions::DecoratedNumbers(L"まる50");
        Require(!m50.empty() && m50[0] == L"\x32BF", "まる50 -> ㊿");
        const auto bm1 = SpecialConversions::DecoratedNumbers(L"くろまる1");
        Require(bm1.size() >= 3 && bm1[0] == L"\x2776" && bm1[1] == L"\x2460" && bm1[2] == L"黒丸1",
                "くろまる1 -> ❶, ①, 黒丸1");
        const auto k1 = SpecialConversions::DecoratedNumbers(L"かっこ1");
        Require(k1.size() >= 3 && k1[0] == L"\x2474" && k1[1] == L"(1)" && k1[2] == L"（1）", "かっこ1 -> ⑴, (1), （1）");
        const auto k21 = SpecialConversions::DecoratedNumbers(L"かっこ21");
        Require(k21.size() >= 2 && k21[0] == L"(21)" && k21[1] == L"（21）", "かっこ21 -> (21), （21）");
        Require(SpecialConversions::DecoratedNumbers(L"まるいちにち").empty() &&
                    SpecialConversions::DecoratedNumbers(L"かっこいい").empty() &&
                    SpecialConversions::DecoratedNumbers(L"ろーま1").empty() &&
                    SpecialConversions::DecoratedNumbers(L"まる51").empty() &&
                    SpecialConversions::DecoratedNumbers(L"くろまる21").empty(),
                "decorated numbers do not match ordinary words, Roman prefix, or out-of-range values");
    }
    Require(Contains(special.Numbers(L"10000"), L"一万") && Contains(special.Numbers(L"120000000"), L"一億二千万"),
            "large numbers in kanji");
    {
        const auto code = special.Numbers(L"0120");
        Require(code.size() == 3 && Contains(code, L"０１２０") && Contains(code, L"〇一二〇"),
                "a number that starts with 0 changes width or is written a digit at a time, none dropped");
    }
    using tekito::SpecialConversions;
    RequireText(SpecialConversions::Official(L"123456789"), L"1億2,345万6,789", "official style: 億 and 万 with commas");
    RequireText(SpecialConversions::Official(L"120000"), L"12万", "empty groups are left out");
    RequireText(SpecialConversions::Official(L"100002345"), L"1億2,345", "even in the middle");
    RequireText(SpecialConversions::Official(L"1234"), L"1,234", "under 万: commas only");
    Require(Contains(special.Numbers(L"123456789"), L"1億2,345万6,789"), "and it is offered");
    Require(special.Numbers(L"12a").empty(), "not a number");
    // English number words, for their forms in English typing.
    RequireText(SpecialConversions::EnglishNumber(L"three").value_or(L""), L"3", "three is 3");
    RequireText(SpecialConversions::EnglishNumber(L"Twenty-one").value_or(L""), L"21", "twenty-one is 21");
    RequireText(SpecialConversions::EnglishNumber(L"two-hundred-fifty").value_or(L""), L"250", "two-hundred-fifty is 250");
    Require(!SpecialConversions::EnglishNumber(L"tree") && !SpecialConversions::EnglishNumber(L"one-") &&
                !SpecialConversions::EnglishNumber(L""),
            "other words are no number");

    RequireText(SpecialConversions::Calculate(L"1+2=").value_or(L""), L"3", "a sum");
    RequireText(SpecialConversions::Calculate(L"（３＋４）＊２＝").value_or(L""), L"14", "full-width arithmetic");
    RequireText(SpecialConversions::Calculate(L"10・4=").value_or(L""), L"2.5", "・ divides, as Japanese input types /");
    RequireText(SpecialConversions::Calculate(L"5ー8＝").value_or(L""), L"-3", "ー subtracts, as Japanese input types -");
    RequireText(SpecialConversions::Calculate(L"2*-3=").value_or(L""), L"-6", "a negative number");
    Require(!SpecialConversions::Calculate(L"1/0=") && !SpecialConversions::Calculate(L"123=") &&
                !SpecialConversions::Calculate(L"1+=") && !SpecialConversions::Calculate(L"1+2"),
            "no sum for dividing by zero, no operator, a missing number or no =");

    Require(Contains(special.Symbols(Language::Japanese, L"やじるし"), L"→"), "やじるし is an arrow");
    Require(Contains(special.Symbols(Language::Japanese, L"ー＞"), L"→"), "-> typed in Japanese is an arrow");
    Require(Contains(special.Symbols(Language::English, L"(c)"), L"©"), "(c) is ©");
    Require(Contains(special.Emoticons(L"にこにこ"), L"(^^)") && special.Emoticons(L"かおもじ").size() > 100,
            "emoticons by reading, and all of them for かおもじ");
    // The kaomoji pack adds to them, after Mozc's, each face once.
    const auto mozcSmiles = special.Emoticons(L"にこにこ");
    Require(special.Load(tekito::PackDirectory(L"kaomoji") / L"rules.tsv"),
            "the kaomoji pack loads after it");
    const auto smiles = special.Emoticons(L"にこにこ");
    Require(smiles.size() > mozcSmiles.size() && std::equal(mozcSmiles.begin(), mozcSmiles.end(), smiles.begin()) &&
                std::set<std::wstring>(smiles.begin(), smiles.end()).size() == smiles.size(),
            "more faces for a reading, after Mozc's, none twice");
    Require(Contains(special.Emoticons(L"ちゃぶだい"), L"(╯°□°）╯︵ ┻━┻") &&
                special.Emoticons(L"あすきーあーと").size() > 50,
            "ASCII art by reading, and all of it for あすきーあーと");
    Require(Contains(special.SymbolsNamed(L"shrug"), L"¯\\_(ツ)_/¯") && Contains(special.SymbolsNamed(L"cry"), L"(T_T)") &&
                special.SymbolsNamed(L"kaomoji").size() > 200 && Contains(special.SymbolsNamed(L"heart"), L"♡"),
            "English names give them too (English typing and Mix), beside the symbols");
    Require(!Contains(special.Symbols(Language::Japanese, L"こ"), L"\U0001B038"), "hentaigana only by their name");
    Require(Contains(special.SingleKanji(L"こ"), L"己") && Contains(special.SingleKanji(L"こ"), L"琥"),
            "single kanji by reading, one each");

    // English, typed outside words.
    const tekito::SpecialConversionOptions all;
    const auto ending = [&](std::wstring_view text) { return special.EnglishEnding(text, all); };
    Require(special.MayEndEnglish(L')', all) && special.MayEndEnglish(L'=', all) && !special.MayEndEnglish(L'a', all),
            "keys that may finish a spelling or a sum");
    Require(ending(L"see (c)") && ending(L"see (c)")->length == 3 && Contains(ending(L"see (c)")->offers, L"©"),
            "(c) at the end of the text is ©");
    Require(ending(L"a <->") && ending(L"a <->")->length == 3, "the longest spelling that fits");
    Require(ending(L"1/2") && !ending(L"11/2") && !ending(L"3/1/2"), "1/2, but not inside a longer number");
    const auto sum = ending(L"I have 3 1 + 2 =");
    Require(sum && sum->length == 7 && sum->offers.size() == 2 && sum->offers[0] == L"3" &&
                sum->offers[1] == L"1 + 2 = 3",
            "a spaced sum, clear of the number before it");
    Require(!ending(L"x=") && !ending(L"a+b=") && !ending(L"hello"), "nothing to offer");
    tekito::SpecialConversionOptions none;
    none.symbols = none.calculator = false;
    Require(!special.EnglishEnding(L"(c)", none) && !special.EnglishEnding(L"1+2=", none) &&
                !special.MayEndEnglish(L')', none),
            "with symbols and the calculator off, nothing");

    // In the composer.
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetSpecialConversions(&special);
    Type(composer, L"1+2=");
    composer.Convert();
    RequireText(composer.Preedit(), L"3", "1+2= converts to the sum");
    Require(composer.FocusedCandidates()->size() >= 2 && (*composer.FocusedCandidates())[1].text == L"1+2=3",
            "and to the arithmetic with the sum");
    composer.Clear();

    // A time for いま with a particle after it, not in います.
    {
        const auto hasTime = [&](const wchar_t* keys) {
            Type(composer, keys);
            composer.Convert();
            const auto* list = composer.FocusedCandidates();
            const bool time = list && std::any_of(list->begin(), list->end(), [](const auto& c) {
                return c.text.find(L':') != std::wstring::npos;
            });
            composer.Clear();
            return time;
        };
        Require(hasTime(L"imaha"), "いまは offers the time");
        Require(!hasTime(L"imasu") && !hasTime(L"imasuga"), "います offers none: いま is part of another word");
    }

    Type(composer, L"1234");
    composer.Convert();
    const auto* forms = composer.FocusedCandidates();
    Require(forms && std::any_of(forms->begin(), forms->end(), [](const auto& c) { return c.text == L"千二百三十四"; }),
            "a number's candidates have it in kanji");
    composer.Clear();

    // Unit symbols (cm, 50cm) come right after their katakana forms.
    {
        JapaneseComposer unitOnly(&table);
        unitOnly.SetSpecialConversions(&special);
        Type(unitOnly, L"sentime-toru");
        unitOnly.Convert();
        const auto* unitList = unitOnly.FocusedCandidates();
        Require(unitList && std::any_of(unitList->begin(), unitList->end(), [](const auto& c) { return c.text == L"cm"; }),
                "せんちめーとる offers cm");
        unitOnly.Clear();

        unitOnly.SetHalfWidthDigits(true);
        Type(unitOnly, L"50sentime-toru");
        unitOnly.Convert();
        const auto* numUnitList = unitOnly.FocusedCandidates();
        Require(numUnitList &&
                    std::any_of(numUnitList->begin(), numUnitList->end(), [](const auto& c) { return c.text == L"50cm"; }),
                "50せんちめーとる offers 50cm");
        unitOnly.Clear();
    }

    Type(composer, L"yajirusi");
    composer.Convert();
    const auto* arrows = composer.FocusedCandidates();
    Require(arrows && std::any_of(arrows->begin(), arrows->end(), [](const auto& c) { return c.text == L"→"; }),
            "やじるし's candidates have the arrows");
    {
        // The reading's first symbol on the first page; its next ones start
        // the second when the words fill the first.
        const auto arrow = std::find_if(arrows->begin(), arrows->end(), [](const auto& c) { return c.text == L"→"; });
        Require(arrow - arrows->begin() <= 3, "the symbol a reading names is on the first page");
    }
    composer.Clear();
    {
        // With pages of five, the first has the words and one symbol, the
        // second starts with the next three.
        composer.SetPageSize(5);
        Type(composer, L"yajirusi");
        composer.Convert();
        const auto* paged = composer.FocusedCandidates();
        const auto special = [](const auto& c) { return c.kind == tekito::japanese::PhraseCandidate::Kind::Special; };
        const auto words = std::count_if(paged->begin(), paged->end(), [&](const auto& c) { return !special(c); });
        Require(words >= 6, "the test reading has words for more than a page");
        Require(std::count_if(paged->begin(), paged->begin() + 5, special) == 1, "one symbol on the first page");
        Require(std::all_of(paged->begin() + 5, paged->begin() + 8, special) && !special((*paged)[8]),
                "three symbols start the second page");
        composer.SetPageSize(9);
        composer.Clear();
    }
    {
        // Single-hiragana readings (e.g. め) must not promote combining-dakuten
        // symbols (め゙) onto the first page ahead of normal kanji/kana words.
        Type(composer, L"me");
        composer.Convert();
        const auto* meList = composer.FocusedCandidates();
        Require(meList && !meList->empty(), "め converts to candidates");
        const auto dakuten = std::find_if(meList->begin(), meList->end(),
                                          [](const auto& c) { return c.text == L"\u3081\u3099"; });
        Require(dakuten != meList->end() && static_cast<std::size_t>(dakuten - meList->begin()) >= 4,
                "め゙ stays in the symbol tail instead of jumping to candidate #4");
        composer.Clear();
    }

    // Digits: half-width when asked, decimal points and commas between them,
    // and read as a number with its part of speech, so counters join them.
    {
        JapaneseComposer digits(&table);
        digits.SetHalfWidthDigits(true);
        Type(digits, L"3.14 1,000");
        RequireText(digits.Commit(), L"3.14\x3000" L"1,000", "half-width digits, with a decimal point and a comma");
        RequireText(Committed(table, L"3.14"), L"\xFF13\xFF0E\xFF11\xFF14", "full-width digits by default");
        RequireText(Committed(table, L"3."), L"\xFF13\x3002", "a period after a number ends the sentence");
        JapaneseComposer symbols(&table);
        symbols.SetHalfWidthSymbols(true);
        symbols.SetPunctuationStyle(PunctuationStyle::CommaPeriod);
        Type(symbols, L"(q)!,");
        RequireText(symbols.Commit(), L"(\xFF51)!\xFF0C", "half-width symbols; the comma key keeps its style");
        symbols.SetHalfWidthLetters(true);
        Type(symbols, L"(q)!,");
        RequireText(symbols.Commit(), L"(q)!\xFF0C", "half-width letters are a setting of their own");
        symbols.SetHalfWidthSymbols(false);
        Type(symbols, L"q");
        symbols.Convert();
        const auto* widths = symbols.FocusedCandidates();
        Require(widths && widths->size() > 1 && widths->front().text == L"q" && (*widths)[1].text == L"\xFF51",
                "a letter converts to itself, then to the other width");
        symbols.Clear();
        symbols.SetHalfWidthLetters(false);
        Type(symbols, L"q");
        symbols.Convert();
        widths = symbols.FocusedCandidates();
        Require(widths && widths->size() > 1 && widths->front().text == L"\xFF51" && (*widths)[1].text == L"q",
                "full-width first when letters are full-width");
        symbols.Clear();
        const auto has = [&](const std::wstring& text) {
            const auto* list = symbols.FocusedCandidates();
            return list && std::any_of(list->begin(), list->end(), [&](const auto& c) { return c.text == text; });
        };
        Type(symbols, L"!");
        symbols.Convert();
        Require(has(L"\xFF01") && has(L"!"), "a symbol alone converts to both widths");
        symbols.Clear();
        Type(symbols, L"/");
        symbols.Convert();
        Require(has(L"/"), "a Japanese mark alone converts to the key it was typed with");
        symbols.Clear();
        RequireText(Committed(table, L"!?"), L"\xFF01\xFF1F", "full-width symbols by default");
    }
    {
        auto numbered = converter;
        const auto parts = tekito::japanese::UserPartsOfSpeech::Load(std::filesystem::path(TEKITO_TEST_DATA_DIR) /
                                                                     L"japanese-mini" / L"pos.tsv");
        Require(parts.Number().has_value(), "the test pack has a part of speech for numbers");
        numbered.SetNumberWord(tekito::japanese::JapaneseConverter::NumberWord{parts.Number()->left, parts.Number()->right,
                                                                              parts.Number()->cost});
        const auto phrases = numbered.Convert(L"12345");
        Require(phrases.size() == 1 && phrases[0].candidates.front().text == L"12345", "digits are one number");
        JapaneseComposer half(&table);
        half.SetConverter(&numbered);
        half.SetSpecialConversions(&special);
        half.SetHalfWidthDigits(true);
        Type(half, L"2026");
        half.Convert();
        Require(half.Preedit() == L"2026" && (*half.FocusedCandidates())[1].text == L"\xFF12\xFF10\xFF12\xFF16" &&
                    std::any_of(half.FocusedCandidates()->begin(), half.FocusedCandidates()->end(),
                                [](const auto& c) { return c.text == L"二千二十六"; }),
                "half-width first, then full-width and kanji");
        half.Clear();
        // Digits with a point between them: half-width, full-width and with 。.
        Type(half, L"3.14");
        half.Convert();
        const auto* pointed = half.FocusedCandidates();
        const auto offers = [&](std::wstring_view text) {
            return std::any_of(pointed->begin(), pointed->end(), [&](const auto& c) { return c.text == text; });
        };
        Require(half.Preedit() == L"3.14" && offers(L"\xFF13\xFF0E\xFF11\xFF14") && offers(L"3\x3002" L"14"),
                "a number with a point has its full-width form and 。 too");
        half.Clear();
        // A number typed in kana has the same forms (じゅうご: ⅩⅤ, ⑮).
        Type(half, L"juugo");
        half.Convert();
        const auto* kana = half.FocusedCandidates();
        Require(kana && std::any_of(kana->begin(), kana->end(), [](const auto& c) { return c.text == L"\x2169\x2164"; }) &&
                    std::any_of(kana->begin(), kana->end(), [](const auto& c) { return c.text == L"\x246E"; }),
                "a number read in kana has its Roman and circled forms");
        half.Clear();
        // 兆 is a unit as 万 and 億 are, larger first (さんちょうごせんおく).
        const auto readsAs = [&](const wchar_t* keys, std::wstring_view text) {
            Type(half, keys);
            half.Convert();
            const auto* list = half.FocusedCandidates();
            const bool found = list && std::any_of(list->begin(), list->end(), [&](const auto& c) { return c.text == text; });
            half.Clear();
            return found;
        };
        Require(readsAs(L"ittyou", L"一兆") && readsAs(L"zyuttyou", L"十兆") &&
                    readsAs(L"santyougosennoku", L"三兆五千億") && readsAs(L"ittyou", L"1000000000000"),
                "兆 reads as a number unit");
    }
    {
        // Letters read by their names are offered as the letters.
        auto lettered = converter;
        lettered.SetLetterWord(tekito::japanese::JapaneseConverter::NumberWord{1, 1, 3000});
        const auto phrases = lettered.Convert(L"ぴーしー");
        Require(!phrases.empty() && std::any_of(phrases[0].candidates.begin(), phrases[0].candidates.end(),
                                                [](const auto& c) { return c.text == L"PC"; }),
                "ぴーしー offers PC");
        const auto typedU = lettered.Convert(L"ゆうえすじぇい");
        Require(!typedU.empty() && std::any_of(typedU[0].candidates.begin(), typedU[0].candidates.end(),
                                               [](const auto& c) { return c.text == L"USJ"; }),
                "a long vowel typed with う reads as the letter too (ゆう: U)");
        const auto plain = converter.Convert(L"ぴーしー");
        Require(plain.empty() || std::none_of(plain[0].candidates.begin(), plain[0].candidates.end(),
                                              [](const auto& c) { return c.text == L"PC"; }),
                "not without the letter word");
    }

    // After digits, a phrase is learned apart: こ learned as 子 on its own
    // leaves 3こ as 3個.
    {
        auto numbered = converter;
        const auto parts = tekito::japanese::UserPartsOfSpeech::Load(std::filesystem::path(TEKITO_TEST_DATA_DIR) /
                                                                     L"japanese-mini" / L"pos.tsv");
        numbered.SetNumberWord(tekito::japanese::JapaneseConverter::NumberWord{parts.Number()->left, parts.Number()->right,
                                                                              parts.Number()->cost});
        tekito::japanese::JapaneseLearningStore learning;
        for (int i = 0; i < 3; ++i) learning.RecordChoice(L"こ", L"子", L"子");
        JapaneseComposer counted(&table);
        counted.SetConverter(&numbered);
        counted.SetLearning(&learning);
        counted.SetHalfWidthDigits(true);
        Type(counted, L"3ko");
        counted.Convert();
        const auto withCounter = counted.Preedit();
        RequireText(withCounter, L"3個", "what こ alone was learned as does not follow a number");
        RequireText(counted.Commit(), L"3個", "3個 is committed");
        Require(learning.Preference(L"#こ", withCounter.substr(1)) > 0 && learning.Preference(L"こ", L"子") == 3,
                "the counter is learned apart from こ alone");
    }

    // A word with a number in kanji but not a counter after it is not a
    // number: いっさい is 一切, never 1切 (1歳 is).
    {
        auto numbered = converter;
        const auto parts = tekito::japanese::UserPartsOfSpeech::Load(std::filesystem::path(TEKITO_TEST_DATA_DIR) /
                                                                     L"japanese-mini" / L"pos.tsv");
        numbered.SetNumberWord(tekito::japanese::JapaneseConverter::NumberWord{parts.Number()->left, parts.Number()->right,
                                                                              parts.Number()->cost});
        const auto phrases = numbered.Convert(L"いっさいしない");
        Require(!phrases.empty() && std::none_of(phrases[0].candidates.begin(), phrases[0].candidates.end(),
                                                 [](const auto& c) { return c.text.starts_with(L"1切"); }),
                "一切 is not written 1切");
        Require(!phrases.empty() && std::any_of(phrases[0].candidates.begin(), phrases[0].candidates.end(),
                                                [](const auto& c) { return c.text.starts_with(L"一切"); }),
                "一切 is offered");
    }

    // Counters from the dictionary (the pack's counter-ids.txt and
    // number-ids.txt): a number read in kana before any of them is a number
    // (にけん: 2件, にひき: 2匹), but a word written as a number and a counter
    // that the dictionary does not have as a number stays (十分, 九州).
    {
        auto numbered = converter;
        const auto miniPack = std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-mini";
        const auto parts = tekito::japanese::UserPartsOfSpeech::Load(miniPack / L"pos.tsv");
        numbered.SetNumberWord(tekito::japanese::JapaneseConverter::NumberWord{parts.Number()->left, parts.Number()->right,
                                                                              parts.Number()->cost});
        const auto first = [&](const auto& with, std::wstring_view reading) {
            const auto phrases = with.Convert(reading);
            return phrases.empty() || phrases[0].candidates.empty() ? std::wstring() : phrases[0].candidates[0].text;
        };
        Require(first(numbered, L"にけん") != L"2件", "without the lists only the fixed counters count (件 is not one)");
        Require(numbered.LoadCounterParts(miniPack), "the test pack's counter lists load");
        RequireText(first(numbered, L"にけん"), L"2件", "にけん is 2件");
        RequireText(first(numbered, L"にひき"), L"2匹", "にひき is 2匹");
        {
            const auto typed = numbered.Convert(L"2けん");
            Require(typed.size() == 1 && !typed[0].candidates.empty() && typed[0].candidates[0].text == L"2件",
                    "digits typed and their counter are one phrase (2件)");
        }
        RequireText(first(numbered, L"じゅうぶん"), L"十分", "じゅうぶん stays 十分 (enough)");
        {
            // 九州 is a place: the number style leaves it (9州 is only 9 and
            // the counter 州, after it).
            const auto phrases = numbered.Convert(L"きゅうしゅう");
            Require(!phrases.empty(), "きゅうしゅう converts");
            const auto& list = phrases[0].candidates;
            const auto at = [&](std::wstring_view text) {
                return std::find_if(list.begin(), list.end(), [&](const auto& c) { return c.text == text; }) - list.begin();
            };
            Require(at(L"九州") < at(L"9州"), "九州 stays 九州");
        }
        auto missing = converter;
        Require(!missing.LoadCounterParts(miniPack / L"missing"), "a pack without the lists keeps the fixed counters");
    }

    // A word typed alone: with a cost for each phrase growing with its
    // length, fewer phrases come first; a sentence keeps its phrases.
    {
        auto alone = converter;
        const auto parts = tekito::japanese::UserPartsOfSpeech::Load(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-mini" / L"pos.tsv");
        alone.SetJoinedStart(parts.For(tekito::japanese::UserWordKind::Noun)->right, 1000);
        auto plain = alone;
        alone.SetPhraseCost(0, 1000);
        Require(plain.Convert(L"じまる").size() == 2 && alone.Convert(L"じまる").size() == 1,
                "two words typed alone become one phrase");
        Require(alone.Convert(L"がお").size() == plain.Convert(L"がお").size(), "a particle first is no word alone");
        Require(alone.Convert(L"きかいがとまる").size() == plain.Convert(L"きかいがとまる").size(),
                "a sentence keeps its phrases");
    }

    // Postal codes: the addresses they cover, from the japanese-zipcode pack.
    {
        using tekito::japanese::PostalCodeDigits;
        Require(PostalCodeDigits(L"1000001") == L"1000001" && PostalCodeDigits(L"\xFF11\xFF10\xFF10\x30FC\xFF10\xFF10\xFF10\xFF11") == L"1000001",
                "seven digits, with or without the hyphen, in either width");
        Require(!PostalCodeDigits(L"100001") && !PostalCodeDigits(L"1000-001") && !PostalCodeDigits(L"100a001"),
                "anything else is not a postal code");
        const auto directory = std::filesystem::temp_directory_path() / L"tekito-zipcode-test";
        std::filesystem::create_directories(directory);
        std::ofstream(directory / L"zipcodes.tsv", std::ios::binary)
            << "1000001\t" << Utf8(L"東京都千代田区千代田") << "\n1500001\t" << Utf8(L"東京都渋谷区神宮前") << "\n";
        auto postal = std::make_unique<tekito::japanese::PostalCodes>();
        Require(postal->Open(directory), "the postal codes open");
        RequireText(postal->Addresses(L"1500001", 9).at(0), L"東京都渋谷区神宮前", "an address by its code");
        JapaneseComposer typing(&table);
        typing.SetConverter(&converter);
        typing.SetSpecialConversions(&special);
        typing.SetPostalCodes(postal.get());
        typing.SetHalfWidthDigits(true);
        Type(typing, L"100-0001");
        typing.Convert();
        const auto* offered = typing.FocusedCandidates();
        Require(offered && offered->size() >= 3 && (*offered)[0].text == L"100-0001" &&
                    (*offered)[1].text == L"東京都千代田区千代田" && (*offered)[2].text == L"\x3012" L"100-0001",
                "a postal code offers its address and its mark after it");
        typing.Clear();
        Type(typing, L"1234567");
        typing.Convert();
        Require(typing.FocusedCandidates() && std::none_of(typing.FocusedCandidates()->begin(), typing.FocusedCandidates()->end(),
                                                            [](const auto& c) { return c.text.starts_with(L"\x3012"); }),
                "seven digits no address covers are only a number");
        typing.Clear();
        typing.SetPostalCodes(nullptr);
        postal.reset();  // unmaps the file
        std::filesystem::remove_all(directory);
    }

    // A short input brings no other words as slips.
    {
        JapaneseComposer quiet(&table);
        quiet.SetConverter(&converter);
        Type(quiet, L"ko");
        quiet.Convert();
        quiet.Convert();
        const auto* list = quiet.FocusedCandidates();
        Require(list && std::none_of(list->begin(), list->end(), [](const auto& c) { return c.slip; }),
                "ko is not read as other keys");
    }

    tekito::SpecialConversionOptions off;
    off.calculator = off.numbers = off.symbols = off.dates = false;
    composer.SetSpecialConversions(&special, off);
    Type(composer, L"1+2=");
    composer.Convert();
    Require(composer.Preedit() != L"3", "with the calculator off, 1+2= is not summed");
    composer.Clear();
}

// The sentence check (japanese-reranker): pieces as SentencePiece reads
// them and ln p as the float model gives it (tests/data/ja/
// make-japanese-reranker-mini.py wrote both), the choice, and the composer.
void TestSentenceReranker(const RomajiTable& table, const MiniPack& pack) {
    tekito::japanese::SentenceReranker reranker;
    Require(!reranker.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"no-such-pack"), "a missing pack does not open");
    const auto root = std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-reranker-mini";
    Require(reranker.Open(root), "the test reranker opens");
    std::ifstream expected(root / L"expected.tsv", std::ios::binary);
    std::size_t rows = 0;
    for (std::string line; std::getline(expected, line); ++rows) {
        const std::size_t tab = line.find('\t'), second = line.find('\t', tab + 1);
        const std::wstring text = tekito::FromUtf8(std::string_view(line).substr(0, tab));
        std::vector<std::uint32_t> ids;
        std::istringstream pieces(line.substr(tab + 1, second - tab - 1));
        for (std::uint32_t id = 0; pieces >> id;) ids.push_back(id);
        Require(reranker.Pieces(text) == ids, ("the pieces of " + Utf8(text)).c_str());
        const std::wstring sentence[] = {text};
        const double logProbability = reranker.LogProbabilities(sentence).front();
        Require(std::abs(logProbability - std::stod(line.substr(second + 1))) < 0.1, ("ln p of " + Utf8(text)).c_str());
    }
    Require(rows == 8, "every expected row is read");

    // ln p: abc 12 -22.5, 今日は☃ -35.4; the prior: 0, -0.5, -1; no margin.
    const std::wstring worseFirst[] = {L"今日は☃", L"abc 12"};
    Require(reranker.Choose(worseFirst) == 1, "a sentence that reads much better is taken");
    const std::wstring betterFirst[] = {L"abc 12", L"今日は☃"};
    Require(reranker.Choose(betterFirst) == 0, "the first stays when it reads best");
    const std::wstring alone[] = {L"今日は☃"};
    Require(reranker.Choose(alone) == 0, "one sentence is kept");

    // Relative Choose() skips scoring the shared prefix and agrees with full
    // LogProbabilities() on score differences, even when Memory is reused
    // across calls with different common-prefix depths.
    {
        tekito::japanese::SentenceReranker::Memory memory;
        const std::wstring sharedLong[] = {L"abc 12 今日は☃", L"abc 12 abc 12"};
        const std::wstring sharedShort[] = {L"abc 12 今日は☃", L"今日は☃"};
        const auto fullLong = reranker.LogProbabilities(sharedLong, L"abc", nullptr);
        std::vector<std::pair<double, double>> relLong;
        const std::size_t pickLong = reranker.Choose(sharedLong, 2, 0.0, L"abc", &relLong, &memory);
        Require(relLong.size() == 2, "relative Choose fills scores");
        Require(std::abs((relLong[1].first - relLong[0].first) - (fullLong[1] - fullLong[0])) < 1e-6,
                "relative score delta matches full log probabilities on shared prefix");
        Require(pickLong == reranker.Choose(sharedLong, 2, 0.0, L"abc", nullptr, nullptr),
                "Choice with memory matches stateless Choice");
        // Now call with a shallower common prefix on the same Memory, then
        // full LogProbabilities() on the same Memory to verify unscored cached
        // prefix edges are filled in on demand.
        std::vector<std::pair<double, double>> relShort;
        const std::size_t pickShort = reranker.Choose(sharedShort, 2, 0.0, L"abc", &relShort, &memory);
        const auto fullShort = reranker.LogProbabilities(sharedShort, L"abc", &memory);
        const auto fullShortFresh = reranker.LogProbabilities(sharedShort, L"abc", nullptr);
        Require(pickShort == reranker.Choose(sharedShort, 2, 0.0, L"abc", nullptr, nullptr),
                "Choice with shallower prefix matches stateless Choice");
        Require(std::abs((relShort[1].first - relShort[0].first) - (fullShortFresh[1] - fullShortFresh[0])) < 1e-6,
                "relative score delta matches after shallower prefix");
        Require(std::abs(fullShort[0] - fullShortFresh[0]) < 1e-6 &&
                    std::abs(fullShort[1] - fullShortFresh[1]) < 1e-6,
                "full LogProbabilities fills unscored cached prefix edges");
    }

    // RerankerContext falls back to recentText_ when precedingText_ is empty.
    {
        JapaneseComposer ctx(&table);
        RequireText(ctx.RerankerContext(), L"", "context starts empty");
        ctx.SetRecentText(L"直前の文");
        RequireText(ctx.RerankerContext(), L"直前の文", "falls back to recent committed text");
        ctx.SetPrecedingText(L"アプリの文");
        RequireText(ctx.RerankerContext(), L"アプリの文", "prefers preceding text from the app");
        ctx.SetPrecedingText(L"");
        RequireText(ctx.RerankerContext(), L"直前の文", "falls back again when app text is empty");
        ctx.ForgetContext();
        RequireText(ctx.RerankerContext(), L"", "ForgetContext clears both");
    }

    // TKRR v2 (self-normalized causal Transformer with KV-cache prefix trie):
    // verifies C++ matches PyTorch scores with and without context, and that
    // Memory reuse, relative Choose(), and Reader agree with stateless calls.
    {
        tekito::japanese::SentenceReranker v2;
        const auto v2Root = std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-reranker-v2-mini";
        Require(v2.Open(v2Root), "the v2 transformer test reranker opens");
        Require(reranker.FormatVersion() == 1 && v2.FormatVersion() == 2, "reranker reports its pack format version");
        {
            JapaneseComposer weighted(&table);
            weighted.SetSentenceReranker(&reranker);
            const auto w1 = weighted.EffectiveSentenceWeights();
            Require(w1.margin == JapaneseComposer::SentenceWeights::V1Default().margin &&
                        w1.whole == JapaneseComposer::SentenceWeights::V1Default().whole,
                    "v1 reranker uses v1 default sentence weights");
            weighted.SetSentenceReranker(&v2);
            const auto w2 = weighted.EffectiveSentenceWeights();
            Require(w2.margin == JapaneseComposer::SentenceWeights::V2Default().margin &&
                        w2.whole == JapaneseComposer::SentenceWeights::V2Default().whole,
                    "v2 reranker uses v2 default sentence weights");
            JapaneseComposer::SentenceWeights custom;
            custom.margin = 0.9f;
            weighted.SetSentenceWeights(custom);
            Require(weighted.EffectiveSentenceWeights().margin == 0.9f,
                    "explicit SetSentenceWeights overrides automatic v1/v2 defaults");
        }
        std::ifstream v2Expected(v2Root / L"expected.tsv", std::ios::binary);
        std::size_t v2Rows = 0;
        for (std::string line; std::getline(v2Expected, line); ++v2Rows) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::size_t tab = line.find('\t'), second = line.find('\t', tab + 1);
            const std::wstring ctx = tekito::FromUtf8(std::string_view(line).substr(0, tab));
            const std::wstring text = tekito::FromUtf8(std::string_view(line).substr(tab + 1, second - tab - 1));
            const double ref = std::stod(line.substr(second + 1));
            const std::wstring single[] = {text};
            const double got = v2.LogProbabilities(single, ctx).front();
            Require(std::abs(got - ref) < 0.15, ("v2 score of " + Utf8(text)).c_str());
            tekito::japanese::SentenceReranker::Reader reader(v2, ctx);
            const double fromReader = reader.LogProbability(text, true);
            Require(std::abs(fromReader - got) < 1e-5, ("v2 Reader matches LogProbabilities for " + Utf8(text)).c_str());
        }
        Require(v2Rows == 5, "every v2 expected row is read");

        Require(v2.ContextContrast() > 0.0f && reranker.ContextContrast() == 0.0f,
                "v2 enables Context-Aware Decoding by default while v1 keeps it off");
        v2.SetContextContrast(0.0f);
        tekito::japanese::SentenceReranker::Memory v2Mem;
        const std::wstring batch1[] = {L"今日は晴れです。", L"今日は雨です。"};
        const std::wstring batch2[] = {L"今日は晴れです。", L"abc 12"};
        const auto full1 = v2.LogProbabilities(batch1, L"今日は天気です。", nullptr);
        std::vector<std::pair<double, double>> rel1;
        const std::size_t pick1 = v2.Choose(batch1, 2, 0.0, L"今日は天気です。", &rel1, &v2Mem);
        Require(pick1 == v2.Choose(batch1, 2, 0.0, L"今日は天気です。", nullptr, nullptr),
                "v2 Choice with memory matches stateless Choice");
        Require(std::abs((rel1[1].first - rel1[0].first) - (full1[1] - full1[0])) < 1e-5,
                "v2 relative delta matches full scores");

        // Context-Aware Decoding (CAD): adds beta * ctxRamp * relative PMI when
        // context has >= 4 code points, and leaves empty-context scores untouched.
        {
            const std::wstring longCtx = L"明日の天気予報を確認している。";
            const auto ctxFull = v2.LogProbabilities(batch1, longCtx, nullptr);
            const auto noCtxFull = v2.LogProbabilities(batch1, L"", nullptr);
            v2.SetContextContrast(1.5f);
            std::vector<std::pair<double, double>> cadScored;
            (void)v2.Choose(batch1, 2, 0.0, longCtx, &cadScored, nullptr);
            const double expectedPmi = (ctxFull[1] - ctxFull[0]) - (noCtxFull[1] - noCtxFull[0]);
            const double expectedDelta = (ctxFull[1] - ctxFull[0]) + 1.5 * expectedPmi;
            Require(std::abs((cadScored[1].first - cadScored[0].first) - expectedDelta) < 1e-4,
                    "CAD adjusts relative score by beta * relative context PMI");
            std::vector<std::pair<double, double>> noCtxCad;
            (void)v2.Choose(batch1, 2, 0.0, L"", &noCtxCad, nullptr);
            Require(std::abs((noCtxCad[1].first - noCtxCad[0].first) - (noCtxFull[1] - noCtxFull[0])) < 1e-4,
                    "CAD leaves empty-context scoring unchanged");
            v2.SetContextContrast(0.0f);
        }

        // Backward twin reranker: EvaluateReversed scores reversed pieces and
        // length-gated blending applies only to sentences with >= 9 code points.
        {
            const std::wstring shortPair[] = {L"今日は晴れ。", L"今日は雨。"};
            const std::wstring longPair[] = {L"今日はとても良い晴れです。", L"今日はとても強い雨です。"};
            const auto bwdLong = v2.EvaluateReversed(longPair, L"");
            Require(bwdLong.size() == 2 && std::isfinite(bwdLong[0]) && std::isfinite(bwdLong[1]),
                    "EvaluateReversed returns finite scores");
            std::vector<std::pair<double, double>> baseShort, withBwdShort, baseLong, withBwdLong;
            (void)v2.Choose(shortPair, 2, 0.0, L"", &baseShort, nullptr);
            (void)v2.Choose(longPair, 2, 0.0, L"", &baseLong, nullptr);
            v2.SetBackwardReranker(&v2, 0.25f);
            (void)v2.Choose(shortPair, 2, 0.0, L"", &withBwdShort, nullptr);
            (void)v2.Choose(longPair, 2, 0.0, L"", &withBwdLong, nullptr);
            v2.SetBackwardReranker(nullptr, 0.0f);
            Require(std::abs((withBwdShort[1].first - withBwdShort[0].first) -
                             (baseShort[1].first - baseShort[0].first)) < 1e-5,
                    "backward twin skips short sentences (< 9 chars)");
            const double expectedLongDelta =
                (baseLong[1].first - baseLong[0].first) + 0.25 * (bwdLong[1] - bwdLong[0]);
            Require(std::abs((withBwdLong[1].first - withBwdLong[0].first) - expectedLongDelta) < 1e-4,
                    "backward twin blends reversed score delta for longer sentences");
        }
        const auto full2Mem = v2.LogProbabilities(batch2, L"今日は天気です。", &v2Mem);
        const auto full2Fresh = v2.LogProbabilities(batch2, L"今日は天気です。", nullptr);
        Require(std::abs(full2Mem[0] - full2Fresh[0]) < 1e-5 && std::abs(full2Mem[1] - full2Fresh[1]) < 1e-5,
                "v2 Memory reuse matches stateless LogProbabilities");
        {
            const std::wstring oovBatch[] = {L"今日は糎", L"今日は粍"};
            const auto oovScores = v2.LogProbabilities(oovBatch, L"", nullptr);
            for (std::size_t i = 0; i < 2; ++i) {
                Require(std::isfinite(oovScores[i]) && oovScores[i] <= 0.0,
                        "v2 OOV byte-fallback log-probability is finite and non-positive");
                tekito::japanese::SentenceReranker::Reader oovReader(v2, L"");
                Require(std::abs(oovReader.LogProbability(oovBatch[i], true) - oovScores[i]) < 1e-5,
                        "v2 Reader matches LogProbabilities on OOV byte-fallback characters");
            }
        }

        // TKRR v2 arch=2 (Hybrid RG-LRU SSM + Sliding Window Attention):
        // build a tiny 2-layer hybrid pack in temp dir and verify Open(),
        // stateless/Memory/Reader agreement, and CAD contrast.
        {
            const auto hybDir = std::filesystem::temp_directory_path() / L"tekito-test-hybrid-reranker";
            std::filesystem::create_directories(hybDir);
            std::filesystem::copy_file(v2Root / L"pieces.tsv", hybDir / L"pieces.tsv",
                                       std::filesystem::copy_options::overwrite_existing);
            std::size_t vocab = 0;
            {
                std::ifstream pf(hybDir / L"pieces.tsv", std::ios::binary);
                for (std::string line; std::getline(pf, line);) {
                    if (!line.empty()) ++vocab;
                }
            }
            const std::uint32_t embed = 32, layers = 2, heads = 2, kvHeads = 1, ffnDim = 32;
            const std::uint32_t ssmDim = 32, convK = 4, swaWin = 2, top = 4;
            std::vector<std::uint8_t> blob{'T', 'K', 'R', 'R'};
            const auto appendRaw = [&](const void* ptr, std::size_t bytes) {
                const auto* p = static_cast<const std::uint8_t*>(ptr);
                blob.insert(blob.end(), p, p + bytes);
            };
            const auto appendAligned = [&](const void* ptr, std::size_t bytes) {
                while (blob.size() % 64 != 0) blob.push_back(0);
                appendRaw(ptr, bytes);
            };
            const std::uint32_t hdr[12] = {2, 2, 1, static_cast<std::uint32_t>(vocab), embed, layers, heads, kvHeads,
                                           ffnDim, 16, 64, top};
            const float settings[6] = {10000.0f, 1.0f, 1.0f, 0.0f, 0.0f, -15.0f};
            const float prior[4] = {0.0f, -0.1f, -0.2f, -0.3f};
            const std::uint32_t spec0[5] = {1, 0, ssmDim, convK, ffnDim};
            const std::uint32_t spec1[5] = {0, swaWin, 0, 0, ffnDim};
            appendRaw(hdr, sizeof hdr);
            appendRaw(settings, sizeof settings);
            appendRaw(prior, sizeof prior);
            appendRaw(spec0, sizeof spec0);
            appendRaw(spec1, sizeof spec1);

            const auto makeI8 = [](std::size_t count, int seed) {
                std::vector<std::int8_t> v(count);
                for (std::size_t i = 0; i < count; ++i) {
                    v[i] = static_cast<std::int8_t>(((i * 31 + seed * 17) % 121) - 60);
                }
                return v;
            };
            const auto makeF32 = [](std::size_t count, float val) { return std::vector<float>(count, val); };
            const auto embQ = makeI8(vocab * embed, 1);
            const auto embS = makeF32(vocab, 0.01f);
            const auto outB = makeF32(vocab, -5.0f);
            appendAligned(embQ.data(), embQ.size());
            appendAligned(embS.data(), embS.size() * sizeof(float));
            appendAligned(outB.data(), outB.size() * sizeof(float));

            // Layer 0: RG-LRU SSM
            const auto norm1 = makeF32(embed, 1.0f);
            const auto winQ = makeI8(2 * ssmDim * embed, 2);
            const auto winS = makeF32(2 * ssmDim, 0.01f);
            const auto convW = makeF32(convK * ssmDim, 0.25f);
            const auto convB = makeF32(ssmDim, 0.01f);
            const auto waiQ = makeI8(2 * ssmDim * ssmDim, 3);
            const auto waiS = makeF32(2 * ssmDim, 0.01f);
            const auto waiB = makeF32(2 * ssmDim, 0.0f);
            const auto decay = makeF32(ssmDim, 0.05f);
            const auto woutQ = makeI8(embed * ssmDim, 4);
            const auto woutS = makeF32(embed, 0.01f);
            const auto wguQ = makeI8(2 * ffnDim * embed, 5);
            const auto wguS = makeF32(2 * ffnDim, 0.01f);
            const auto wdownQ = makeI8(embed * ffnDim, 6);
            const auto wdownS = makeF32(embed, 0.01f);
            appendAligned(norm1.data(), norm1.size() * sizeof(float));
            appendAligned(winQ.data(), winQ.size());
            appendAligned(winS.data(), winS.size() * sizeof(float));
            appendAligned(convW.data(), convW.size() * sizeof(float));
            appendAligned(convB.data(), convB.size() * sizeof(float));
            appendAligned(waiQ.data(), waiQ.size());
            appendAligned(waiS.data(), waiS.size() * sizeof(float));
            appendAligned(waiB.data(), waiB.size() * sizeof(float));
            appendAligned(decay.data(), decay.size() * sizeof(float));
            appendAligned(woutQ.data(), woutQ.size());
            appendAligned(woutS.data(), woutS.size() * sizeof(float));
            appendAligned(norm1.data(), norm1.size() * sizeof(float));
            appendAligned(wguQ.data(), wguQ.size());
            appendAligned(wguS.data(), wguS.size() * sizeof(float));
            appendAligned(wdownQ.data(), wdownQ.size());
            appendAligned(wdownS.data(), wdownS.size() * sizeof(float));

            // Layer 1: Sliding Window Attention (window=2)
            const std::size_t kvDim = kvHeads * (embed / heads);
            const std::size_t qkvRows = embed + 2 * kvDim;
            const auto wqkvQ = makeI8(qkvRows * embed, 7);
            const auto wqkvS = makeF32(qkvRows, 0.01f);
            const auto woQ = makeI8(embed * embed, 8);
            const auto woS = makeF32(embed, 0.01f);
            appendAligned(norm1.data(), norm1.size() * sizeof(float));
            appendAligned(wqkvQ.data(), wqkvQ.size());
            appendAligned(wqkvS.data(), wqkvS.size() * sizeof(float));
            appendAligned(woQ.data(), woQ.size());
            appendAligned(woS.data(), woS.size() * sizeof(float));
            appendAligned(norm1.data(), norm1.size() * sizeof(float));
            appendAligned(wguQ.data(), wguQ.size());
            appendAligned(wguS.data(), wguS.size() * sizeof(float));
            appendAligned(wdownQ.data(), wdownQ.size());
            appendAligned(wdownS.data(), wdownS.size() * sizeof(float));
            appendAligned(norm1.data(), norm1.size() * sizeof(float));

            {
                std::ofstream out(hybDir / L"reranker.bin", std::ios::binary);
                out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
            }
            {
                tekito::japanese::SentenceReranker hyb;
                Require(hyb.Open(hybDir) && hyb.FormatVersion() == 2, "hybrid SSM+SWA v2 pack opens");
                const std::wstring ctx = L"今日はとても良い天気です。";
                const std::wstring pair[] = {L"今日は晴れです。", L"今日は雨です。", L"明日は雪です。"};
                tekito::japanese::SentenceReranker::Memory mem;
                const auto fresh = hyb.LogProbabilities(pair, ctx, nullptr);
                const auto cached = hyb.LogProbabilities(pair, ctx, &mem);
                const auto cached2 = hyb.LogProbabilities(pair, ctx, &mem);
                for (std::size_t i = 0; i < 3; ++i) {
                    Require(std::isfinite(fresh[i]), "hybrid SSM+SWA log-prob is finite");
                    Require(std::abs(cached[i] - fresh[i]) < 1e-5 && std::abs(cached2[i] - fresh[i]) < 1e-5,
                            "hybrid SSM+SWA Memory reuse matches stateless LogProbabilities");
                    tekito::japanese::SentenceReranker::Reader reader(hyb, ctx);
                    Require(std::abs(reader.LogProbability(pair[i], true) - fresh[i]) < 1e-5,
                            "hybrid SSM+SWA Reader matches LogProbabilities");
                }
                // Companion reranker self-blend preserves identical scores and Choose() result.
                std::vector<std::pair<double, double>> baseScored, blendScored;
                const std::size_t basePick = hyb.Choose(pair, 3, 0.0, ctx, &baseScored, nullptr);
                hyb.SetCompanionReranker(&hyb, 0.5f, 0.0f);
                Require(hyb.HasCompanionReranker(), "companion reranker attaches cleanly");
                const std::size_t blendPick = hyb.Choose(pair, 3, 0.0, ctx, &blendScored, nullptr);
                Require(blendPick == basePick && blendScored.size() == baseScored.size(),
                        "self-blended companion reranker preserves Choose() result");
                for (std::size_t i = 0; i < baseScored.size(); ++i) {
                    Require(std::abs(blendScored[i].first - baseScored[i].first) < 1e-4,
                            "self-blended companion reranker preserves relative log-prob scale");
                }
                hyb.SetCompanionReranker(nullptr, 0.0f, 0.0f);
                Require(!hyb.HasCompanionReranker(), "companion reranker detaches cleanly");
            }
            std::error_code ignored;
            std::filesystem::remove_all(hybDir, ignored);
        }

        // Verify batched int8 GEMM matches single-vector DotRows bit-for-bit
        // across all tail paths (4, 3, 2, 1 vectors, odd row counts, and precomputed rowBias).
        for (const std::size_t rowCount : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{5}, std::size_t{9}, std::size_t{65}}) {
            constexpr std::size_t n = 64;
            std::vector<std::int8_t> mat(rowCount * n);
            for (std::size_t i = 0; i < mat.size(); ++i) mat[i] = static_cast<std::int8_t>((i * 37) % 255 - 127);
            std::vector<std::int32_t> rowBias;
            tekito::ComputeRowBias(mat.data(), rowCount, n, rowBias);
            for (const std::size_t batch : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{4},
                                            std::size_t{7}, std::size_t{8}, std::size_t{9}, std::size_t{15}}) {
                std::vector<std::int8_t> vecs(batch * n);
                for (std::size_t i = 0; i < vecs.size(); ++i) vecs[i] = static_cast<std::int8_t>((i * 53 + 11) % 255 - 127);
                std::vector<std::int32_t> batched(batch * rowCount, 0), batchedBias(batch * rowCount, 0), single(rowCount, 0);
                tekito::DotRowsBatch(mat.data(), rowCount, n, vecs.data(), batch, batched.data());
                tekito::DotRowsBatch(mat.data(), rowCount, n, vecs.data(), batch, batchedBias.data(), rowBias.data());
                for (std::size_t b = 0; b < batch; ++b) {
                    tekito::DotRows(mat.data(), rowCount, n, vecs.data() + b * n, single.data(), rowBias.data());
                    for (std::size_t r = 0; r < rowCount; ++r) {
                        std::int32_t ref = 0;
                        for (std::size_t c = 0; c < n; ++c) {
                            ref += static_cast<std::int32_t>(mat[r * n + c]) * vecs[b * n + c];
                        }
                        Require(single[r] == ref, "DotRows matches scalar reference bit-for-bit");
                        Require(batched[b * rowCount + r] == ref, "DotRowsBatch matches scalar reference bit-for-bit");
                        Require(batchedBias[b * rowCount + r] == ref, "DotRowsBatch(rowBias) matches scalar reference bit-for-bit");
                    }
                }
            }
        }

        // Verify AVX2 GeGluDequant and LayerNormNoBias against exact scalar math across tail lengths.
        for (const std::size_t len : {std::size_t{5}, std::size_t{8}, std::size_t{16}, std::size_t{31}, std::size_t{64}}) {
            std::vector<std::int32_t> dots(2 * len);
            std::vector<float> wiScale(2 * len);
            std::vector<float> gotGelu(len, 0.0f);
            for (std::size_t i = 0; i < 2 * len; ++i) {
                dots[i] = static_cast<std::int32_t>((i * 73) % 601) - 300;
                wiScale[i] = 0.015f + static_cast<float>(i % 7) * 0.002f;
            }
            const float actScale = 0.75f;
            tekito::GeGluDequant(dots.data(), wiScale.data(), actScale, len, gotGelu.data());
            for (std::size_t j = 0; j < len; ++j) {
                const float a = wiScale[j] * actScale * static_cast<float>(dots[j]);
                const float g = wiScale[len + j] * actScale * static_cast<float>(dots[len + j]);
                const float ref = (0.5f * a * (1.0f + std::erff(a * 0.70710678118654752440f))) * g;
                Require(std::abs(gotGelu[j] - ref) <= 5e-4f * std::abs(g) + 1e-5f * std::abs(ref) + 1e-5f,
                        "GeGluDequant matches exact erf-GELU within tolerance");
            }

            std::vector<float> x(len), w(len), gotNorm(len, 0.0f);
            double sum = 0.0;
            for (std::size_t i = 0; i < len; ++i) {
                x[i] = std::sin(static_cast<float>(i) * 0.41f + 0.3f) * 2.5f + 0.4f;
                w[i] = 0.8f + static_cast<float>(i % 5) * 0.1f;
                sum += x[i];
            }
            const double mean = sum / static_cast<double>(len);
            double var = 0.0;
            for (std::size_t i = 0; i < len; ++i) var += (x[i] - mean) * (x[i] - mean);
            const double inv = 1.0 / std::sqrt(var / static_cast<double>(len) + 1e-5);
            tekito::LayerNormNoBias(x.data(), w.data(), len, 1e-5f, gotNorm.data());
            for (std::size_t i = 0; i < len; ++i) {
                const float ref = static_cast<float>((x[i] - mean) * inv * w[i]);
                Require(std::abs(gotNorm[i] - ref) <= 1e-4f, "LayerNormNoBias matches exact scalar reference");
            }
        }

        // Verify pointer-based Quantize (AVX2 + scalar tail) matches reference rounding.
        for (const std::size_t len : {std::size_t{1}, std::size_t{15}, std::size_t{16}, std::size_t{31}, std::size_t{64}, std::size_t{100}}) {
            std::vector<float> vals(len);
            for (std::size_t i = 0; i < len; ++i) {
                vals[i] = std::sin(static_cast<float>(i) * 0.73f - 1.2f) * 3.5f;
            }
            std::vector<std::int8_t> q(len, 0);
            const float scale = tekito::Quantize(vals.data(), vals.size(), q.data());
            Require(scale > 0.0f, "Quantize returns positive scale for non-zero input");
            for (std::size_t i = 0; i < len; ++i) {
                const float recon = static_cast<float>(q[i]) * scale;
                Require(std::abs(recon - vals[i]) <= scale * 0.55f + 1e-5f, "Quantize reconstruction within half step");
            }
        }
    }

    // The composer: the check only picks among the phrases' candidates, and
    // its switch turns it off.
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer plain(&table);
    plain.SetConverter(&converter);
    JapaneseComposer checked(&table);
    checked.SetConverter(&converter);
    checked.SetSentenceReranker(&reranker);
    for (const wchar_t* keys : {L"watashinonamaehanakanodesu", L"kikaigatomaru", L"kyouhaiitenkidesune"}) {
        Type(plain, keys);
        plain.Convert();
        Type(checked, keys);
        checked.Convert();
        const auto expectedSegments = plain.Segments();
        const auto segments = checked.Segments();
        Require(segments.size() == expectedSegments.size(), "the check keeps the phrases");
        Require(!checked.Commit().empty(), "the checked text commits");
        checked.SetSentenceCheck(false);
        Type(checked, keys);
        checked.Convert();
        RequireText(checked.Preedit(), plain.Preedit(), "with the check off, conversion is as without it");
        checked.Clear();
        checked.SetSentenceCheck(true);
        plain.Clear();
    }

    // Sentence punctuation (、。) stays in the user's punctuation style and does
    // not waste sentence-check candidate slots on ASCII , / . variants.
    {
        Type(checked, L"kyouha,iitenkidesu.");
        checked.Convert();
        const auto& cs = checked.LastCheckedSentences();
        Require(!cs.shown.empty() && cs.shown.size() == cs.read.size(),
                "sentence check records shown and read candidates");
        for (const auto& s : cs.shown) {
            Require(s.find(L',') == std::wstring::npos && s.find(L'.') == std::wstring::npos,
                    "sentence check does not emit ASCII punctuation duplicates for 、。");
        }
        checked.Clear();
    }

    // What learning put first stays first.
    tekito::japanese::JapaneseLearningStore learning;
    checked.SetLearning(&learning);
    Type(checked, L"kikaigatomaru");
    checked.Convert();
    const auto* candidates = checked.FocusedCandidates();
    const auto first = checked.Segments().front().text;
    std::size_t other = 1;
    while (other < candidates->size() && (*candidates)[other].text == first) ++other;
    const auto chosen = (*candidates)[other].text;
    checked.SelectCandidate(other);
    (void)checked.Commit();
    Type(checked, L"kikaigatomaru");
    checked.Convert();
    RequireText(checked.Segments().front().text, chosen, "the check keeps what learning put first");
    checked.Clear();

    // A writing of a reading lined up with it word by word (the AI model's
    // writings are split into the phrases so), and one that does not write it.
    const auto places = converter.Align(L"きかいがとまる", L"機械が止まる");
    const auto has = [&](std::size_t reading, std::size_t text) {
        return places && std::find(places->begin(), places->end(), std::pair{reading, text}) != places->end();
    };
    Require(has(0, 0) && has(3, 2) && has(4, 3) && has(7, 6), "a writing lines up with its reading where words meet");
    Require(!converter.Align(L"きかいがとまる", L"機械が止まった").has_value(), "a text that is not the reading lines up with nothing");
}

// The one list of romaji slips the three slip finders share: each slip
// undone and its kind, the Japanese kinds (ん, っ, long vowels) apart.
void TestKeySlips() {
    using tekito::japanese::ClassifyKeySlip;
    using tekito::japanese::KeySlipKind;
    const auto kind = [](std::wstring_view typed, std::size_t begin, std::size_t end, std::wstring_view with) {
        return ClassifyKeySlip(typed, begin, end, with);
    };
    Require(kind(L"jaze", 0, 1, L"k") == KeySlipKind::NearKey, "a neighboring key");
    Require(kind(L"miro", 3, 4, L"u") == KeySlipKind::OtherVowel, "a vowel for another");
    Require(kind(L"kaze", 0, 1, L"w") == KeySlipKind::OtherKey, "a key far away");
    Require(kind(L"kta", 1, 1, L"i") == KeySlipKind::DroppedVowel, "a vowel left out");
    Require(kind(L"katan", 2, 2, L"n") == KeySlipKind::DroppedN, "the n of ん left out before a consonant");
    Require(kind(L"kakunino", 7, 7, L"n") == KeySlipKind::DroppedNn, "the second n of nn left out before a vowel");
    Require(kind(L"nomiai", 4, 4, L"t") == KeySlipKind::DroppedConsonant, "a consonant left out");
    Require(kind(L"mota", 2, 2, L"t") == KeySlipKind::DroppedDouble && kind(L"mota", 3, 3, L"t") == KeySlipKind::DroppedDouble,
            "the doubled consonant of っ left out, either side of the key");
    Require(kind(L"kyo", 3, 3, L"u") == KeySlipKind::DroppedLong, "the u of a long vowel left out");
    Require(kind(L"ookuru", 1, 2, L"") == KeySlipKind::Repeated && kind(L"ookuru", 0, 1, L"") == KeySlipKind::Repeated,
            "a key typed twice, either of the two");
    Require(kind(L"kaiser", 4, 5, L"") == KeySlipKind::ExtraNear, "an extra key beside its neighbor");
    Require(kind(L"kaper", 2, 3, L"") == KeySlipKind::ExtraOther, "any other extra key");
    Require(kind(L"kaer", 2, 4, L"re") == KeySlipKind::Swapped, "two keys swapped");
    Require(!kind(L"kare", 0, 2, L"xy").has_value(), "two keys changed is no one slip");

    // Every slip at a key, undone: what the lattice and the list look for,
    // and the far keys only when asked for.
    tekito::japanese::KeySlipCosts costs;
    std::vector<tekito::japanese::KeySlipEdit> edits;
    tekito::japanese::KeySlipsAt(L"miro", 3, costs, false, edits);
    const auto has = [&](std::wstring_view with, KeySlipKind k) {
        return std::any_of(edits.begin(), edits.end(), [&](const auto& e) { return e.with == with && e.kind == k; });
    };
    Require(has(L"u", KeySlipKind::OtherVowel) && has(L"p", KeySlipKind::NearKey) && !has(L"z", KeySlipKind::OtherKey),
            "a vowel or a neighbor for the key, no far key");
    Require(has(L"", KeySlipKind::ExtraOther) && has(L"n", KeySlipKind::DroppedConsonant), "the key extra, a key left out");
    edits.clear();
    tekito::japanese::KeySlipsAt(L"miro", 3, costs, true, edits);
    Require(has(L"z", KeySlipKind::OtherKey), "far keys when asked for");
    costs.vowelsReplaced = false;
    costs.consonantsDropped = false;
    edits.clear();
    tekito::japanese::KeySlipsAt(L"miro", 3, costs, false, edits);
    Require(!has(L"a", KeySlipKind::OtherVowel) && has(L"i", KeySlipKind::NearKey) && !has(L"k", KeySlipKind::DroppedConsonant),
            "vowels and consonants left alone when turned off");

    Require(costs.Set("near-key=4.5") && costs.Cost(KeySlipKind::NearKey) == 4.5, "a kind's cost set by name");
    Require(!costs.Set("near=4.5") && !costs.Set("near-key=x"), "an unknown kind or a bad number is refused");
}

// The slip finder (japanese-slips): ln p of kana by the n-grams and the
// LSTM as tests/data/ja/make-japanese-slips-mini.py worked them out, the
// readings it offers, and the composer going back to what was typed.
void TestKanaSlips(const RomajiTable& table, const MiniPack& pack) {
    tekito::japanese::KanaSlips slips;
    Require(!slips.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"no-such-pack"), "a missing slips pack does not open");
    const auto root = std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-slips-mini";
    Require(slips.Open(root), "the test slips pack opens");
    std::ifstream expected(root / L"expected.tsv", std::ios::binary);
    std::size_t rows = 0;
    for (std::string line; std::getline(expected, line); ++rows) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t tab = line.find('\t'), second = line.find('\t', tab + 1);
        const std::wstring kana = tekito::FromUtf8(std::string_view(line).substr(0, tab));
        const double ngram = std::stod(line.substr(tab + 1, second - tab - 1));
        const double neural = std::stod(line.substr(second + 1));
        Require(std::abs(slips.NgramLogProbability(kana) - ngram) < 0.01, ("n-gram ln p of " + Utf8(kana)).c_str());
        const std::wstring one[] = {kana};
        Require(std::abs(slips.NeuralLogProbabilities(one).front() - neural) < 0.1, ("LSTM ln p of " + Utf8(kana)).c_str());
    }
    Require(rows == 6, "every expected slips row is read");

    // BFS level-batched NeuralLogProbabilities produces identical scores when
    // multiple readings share prefixes in one batch vs scored individually.
    const std::vector<std::wstring> batch{
        L"きょうはいいてんきですね。",
        L"きょうはいいてんきでうね。",
        L"きょうはわるいてんきですね。",
        L"きょうはあめです。",
        L"あしたははれです。",
    };
    const auto batched = slips.NeuralLogProbabilities(batch);
    Require(batched.size() == batch.size(), "batched neural scores match input count");
    for (std::size_t i = 0; i < batch.size(); ++i) {
        const std::wstring single[] = {batch[i]};
        const double solo = slips.NeuralLogProbabilities(single).front();
        Require(std::abs(batched[i] - solo) < 1e-4, "BFS-batched neural log-prob matches single-reading score");
    }

    // The typed keys come first; each other reading is the typed keys with
    // its edits made.
    const std::wstring typed = L"kyouhaiitenkideune.";
    const auto found = slips.Find(typed, table, 5);
    Require(!found.empty() && found.front().keys == typed && found.front().edits.empty() && found.front().cost == 0, "the typed keys come first");
    for (std::size_t i = 1; i < found.size(); ++i) {
        std::wstring keys;
        std::size_t at = 0;
        for (const auto& edit : found[i].edits) {
            keys += typed.substr(at, edit.begin - at) + edit.with;
            at = edit.end;
        }
        keys += typed.substr(at);
        Require(keys == found[i].keys && keys != typed, "a reading is the typed keys with its edits");
        Require(found[i].edits.size() <= 2, "at most two slips are undone");
        Require(found[i].cost > 0, "a reading says what its slips cost");
        Require(i == 1 || found[i].score <= found[i - 1].score, "readings come best first");
    }
    Require(slips.Find(std::wstring(400, L'a'), table, 5).empty(), "very long input is left alone");

    // Whatever it converts, Esc goes back to the kana as typed.
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetKanaSlips(&slips);
    Type(composer, typed);
    composer.Convert();
    Require(composer.IsConverted(), "keys with a slip convert");
    composer.Cancel();
    RequireText(composer.Preedit(), L"きょうはいいてんきでうね。", "Esc shows the kana as typed");
    composer.Clear();

    // Live: once typing pauses, what is shown is what Enter takes.
    Type(composer, typed);
    composer.Convert();
    const std::wstring converted = composer.Preedit();
    composer.Clear();
    composer.SetLiveConversion(true);
    Type(composer, typed);
    (void)composer.RefineLive();
    RequireText(composer.Preedit(), converted, "a pause shows the text as Space converts it");
    Require(!composer.RefineLive(), "a second pause changes nothing");
    RequireText(composer.Commit(), converted, "Enter takes what the pause showed");
    composer.SetLiveRefine(false);
    Type(composer, typed);
    Require(!composer.RefinesOnPause() && !composer.RefineLive(), "with the pause off, nothing is converted again");
    composer.Clear();
    composer.SetLiveRefine(true);
    // Off: a pause must not rewrite the reading via slips (same gate as Space).
    composer.SetSlipAutoApply(false);
    Type(composer, typed);
    const std::wstring liveAsTyped = composer.Preedit();
    (void)composer.RefineLive();
    RequireText(composer.Preedit(), liveAsTyped, "with slip auto-apply off, a pause keeps the typed conversion");
    composer.Clear();
    composer.SetSlipAutoApply(true);
    composer.SetLiveConversion(false);
}

// English typed with a slip among Japanese (Mix): put right as English
// Auto would, before a slip that makes Japanese of it, after English or
// with letters romaji hardly uses.
void TestMixEnglishSlips(const RomajiTable& table, const MiniPack& pack) {
    tekito::PreloadDefaultEngineData();
    const auto engine = tekito::CreateDefaultConversionEngine();
    Require(engine != nullptr, "English Auto loads for the Mix slip tests");
    const tekito::EnglishSpelling spelling(*engine);
    const tekito::ExternalFrequencyProvider scores(tekito::ExternalFrequencyProvider::DefaultPath());
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const tekito::japanese::KeyConverter keys(pack.dictionary, pack.matrix, converter, table);
    tekito::japanese::ChunkJudge judge(table, converter, &keys, scores, nullptr);
    UseTestWeights(judge);
    const auto channel = judge.Judge(L"chaannel", 0, true, &spelling);
    Require(channel.english && channel.written == L"channel", "chaannel in Japanese is channel with a key typed twice");
    const auto review = judge.Judge(L"reviw", 1, true, &spelling, L"code ");
    Require(review.english && review.written == L"review", "after English, reviw is review");
}

// English among Japanese written by its own name (written-forms pack):
// everywhere, or, for a word that is plain English too, only in Japanese.
void TestWrittenForms(const RomajiTable& table, const MiniPack& pack) {
    tekito::japanese::WrittenForms forms;
    Require(forms.Open(tekito::PackDirectory(L"written-forms")), "the written-forms pack opens");
    const auto nvidia = forms.Find(L"nvidia");
    Require(nvidia && nvidia->written == L"NVIDIA" && !nvidia->japaneseOnly, "nvidia is NVIDIA everywhere");
    const auto wifi = forms.Find(L"wifi");
    Require(wifi && wifi->written == L"Wi-Fi", "a name with a hyphen is found by its letters (wifi: Wi-Fi)");
    Require(!forms.Find(L"mini") && !forms.Find(L"nosuchword"), "a word not listed is not found");
    struct NoScores final : tekito::IFrequencyProvider {
        double Score(std::wstring_view) const noexcept override { return 0.0; }
    } scores;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    tekito::japanese::ChunkJudge judge(table, converter, nullptr, scores, nullptr);
    judge.SetWrittenForms(&forms);
    const auto asrock = judge.Judge(L"asrock", 0, true);
    Require(asrock.english && asrock.written == L"ASRock", "asrock is ASRock");
    const auto uefi = judge.Judge(L"uefi", 0, true);
    Require(uefi.english && uefi.written == L"UEFI", "an acronym that reads as romaji is English (uefi: UEFI, not 上フィ)");
    RequireText(judge.SpelledEnglish(L"line", 0, true, nullptr, {}), L"LINE", "line in Japanese is LINE");
    RequireText(judge.SpelledEnglish(L"line", 2, false, nullptr, {}), L"line", "and line in an English sentence stays line");

    // A word English writes with a hyphen, typed without it, stays as typed
    // (either is right) and is offered with it, as written (usbc: USB-C).
    struct HyphenScores final : tekito::IFrequencyProvider {
        double Score(std::wstring_view word) const noexcept override {
            return word == L"usb-c" ? 3.2 : word == L"hsbc" || word == L"usb" ? 3.0 : 0.0;
        }
    } hyphenScores;
    tekito::japanese::ChunkJudge hyphens(table, converter, nullptr, hyphenScores, nullptr);
    hyphens.SetWrittenForms(&forms);
    const auto usbc = hyphens.Judge(L"usbc", 0, true);
    Require(usbc.english && usbc.written == L"usbc", "usbc stays usbc (not a slip of HSBC)");
    const auto offered = hyphens.Hyphenated(L"usbc");
    Require(offered && *offered == L"USB-C", "and USB-C is offered for it");
    Require(!hyphens.Hyphenated(L"hsbc"), "a word with no hyphenated form offers none");

    // A little-known name (scope "offer") is never written so by itself, only
    // offered (meetin stays meetin, MEETin offered); a known one is written.
    const auto dir = std::filesystem::temp_directory_path() / L"tekito-test-product-names";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / L"entries.tsv", std::ios::binary)
        << "meetin\tMEETin\toffer\ten-US\tWikidata product\nzapier\tZapier\talways\ten-US\tWikidata product\n";
    tekito::japanese::WrittenForms products;
    Require(products.Open(dir), "a product-names pack written for the test opens");
    tekito::japanese::ChunkJudge named(table, converter, nullptr, scores, nullptr);
    named.SetProductNames(&products);
    RequireText(named.EnglishWritten(L"meetin"), L"meetin", "a little-known name leaves the keys as typed (meetin)");
    const auto meetin = named.OfferedName(L"meetin");
    Require(meetin && *meetin == L"MEETin", "and is offered as it is written (MEETin)");
    RequireText(named.EnglishWritten(L"zapier"), L"Zapier", "a known name is written so (zapier: Zapier)");
    Require(!named.OfferedName(L"zapier"), "and is not offered again");
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);

    // Words read as their kanji are hardly read (餌 read え) or as only old
    // Japanese read them (天 read あめ): listed by reading, word and kind.
    const auto unusualFile = std::filesystem::temp_directory_path() / L"tekito-test-unusual-readings.tsv";
    std::ofstream(unusualFile, std::ios::binary) << "\xE3\x81\x82\xE3\x82\x81\t\xE5\xA4\xA9\tarchaic\n"  // あめ 天
                                                 << "\xE3\x81\x88\t\xE9\xA4\x8C\trare\n";              // え 餌
    tekito::japanese::UnusualReadings unusual;
    Require(unusual.Open(unusualFile), "an unusual-readings list written for the test opens");
    Require(unusual.HasReading(L"あめ") && unusual.Find(L"あめ", L"天") == tekito::japanese::UnusualReadings::Kind::Archaic,
            "天 read あめ is archaic");
    Require(unusual.Find(L"え", L"餌") == tekito::japanese::UnusualReadings::Kind::Rare, "餌 read え is rare");
    Require(!unusual.Contains(L"あめ", L"飴") && !unusual.HasReading(L"てん"), "飴 read あめ, and 天 read てん, are not listed");

    // The parts of speech of suffixes and dependent nouns, one id a line.
    const auto partsFile = std::filesystem::temp_directory_path() / L"tekito-test-dependent-ids.txt";
    std::ofstream(partsFile, std::ios::binary) << "1941\n1951\n";
    tekito::japanese::JapaneseConverter parted(pack.dictionary, pack.matrix);
    Require(parted.LoadDependentParts(partsFile), "a dependent-ids list written for the test loads");
    Require(!parted.LoadDependentParts(partsFile.wstring() + L".missing"), "and a missing one does not");
    std::filesystem::remove(partsFile, ignored);
    std::filesystem::remove(unusualFile, ignored);

    // Mix: a short dual-language word judged English (e.g. "me" -> め) puts
    // Japanese conversions ahead of noisy English emoji (🙋) and 2-letter
    // katakana loanwords (メー, ミー).
    {
        struct MeEmojiEngine final : tekito::IConversionEngine {
            tekito::ConversionResult Convert(const tekito::ConversionRequest& req) const override {
                tekito::ConversionResult res;
                tekito::Candidate orig;
                orig.text = req.rawText;
                orig.isOriginal = true;
                res.candidates.push_back(std::move(orig));
                if (req.rawText == L"me") {
                    tekito::Candidate emoji;
                    emoji.text = L"\U0001F64B";  // 🙋
                    res.candidates.push_back(std::move(emoji));
                }
                return res;
            }
        } meEngine;
        const tekito::EnglishSpelling meSpelling(meEngine);
        const auto meDir = std::filesystem::temp_directory_path() / L"tekito-test-me-loanwords";
        std::filesystem::create_directories(meDir);
        std::ofstream(meDir / L"words.tsv", std::ios::binary)
            << "\xE3\x83\xA1\xE3\x83\xBC\tMe\t\xE3\x83\xA1\xE3\x83\xBC\t4.52\n";
        std::ofstream(meDir / L"english.tsv", std::ios::binary)
            << "me\tMe\t\xE3\x83\xA1\xE3\x83\xBC\t4.52\n"   // メー
            << "me\tme\t\xE3\x83\x9F\xE3\x83\xBC\t3.00\n";  // ミー
        tekito::japanese::Loanwords meLoans;
        Require(meLoans.OpenEnglish(meDir), "me loanwords test pack opens");
        struct MeScores final : tekito::IFrequencyProvider {
            double Score(std::wstring_view w) const noexcept override { return w == L"me" ? 6.5 : 0.0; }
        } meScores;
        tekito::japanese::ChunkJudge meJudge(table, converter, nullptr, meScores, &meLoans);
        UseTestWeights(meJudge);
        MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&meJudge);
        mix.SetLoanwords(&meLoans);
        mix.SetEnglishSpelling(&meSpelling);
        mix.SetEnglishFirst(true);
        Type(mix, L"me");
        mix.Convert();
        const auto* cands = mix.FocusedCandidates();
        Require(cands && cands->size() >= 3, "Mix 'me' produces multiple candidates");
        const auto posOf = [&](std::wstring_view text) -> std::size_t {
            const auto it = std::find_if(cands->begin(), cands->end(), [&](const auto& c) { return c.text == text; });
            return it == cands->end() ? cands->size() : static_cast<std::size_t>(it - cands->begin());
        };
        Require(posOf(L"め") < 4, "Japanese 'め' appears right after English 'me'");
        Require(posOf(L"\U0001F64B") == cands->size(), "2-letter dual-language 'me' does not inject English emoji 🙋");
        Require(posOf(L"メー") == cands->size() && posOf(L"ミー") == cands->size(),
                "2-letter dual-language 'me' does not inject メー/ミー katakana");
        std::filesystem::remove_all(meDir, ignored);
    }
}

// How often Japanese text writes a word in Latin letters tells a loanword
// (anime: アニメ) from a name Mix writes as English (amazon: Amazon), by
// weights of known values. The counts come from a japanese-english pack
// written here; the words from the mini dictionary (あにめをみた,
// あまぞんでかった).
void TestOwnKatakana(const RomajiTable& table, const MiniPack& pack) {
    const auto dir = std::filesystem::temp_directory_path() / L"tekito-test-japanese-english";
    std::filesystem::create_directories(dir);
    const auto write = [&](const wchar_t* name, const char* text) {
        std::ofstream(dir / name, std::ios::binary) << text;
    };
    write(L"words.tsv", "\xE3\x81\x82\xE3\x81\xBE\xE3\x81\x9E\xE3\x82\x93\tAmazon\t\xE3\x82\xA2\xE3\x83\x9E\xE3\x82\xBE\xE3\x83\xB3\t7.00\n");
    write(L"english.tsv",
          "amazon\tAmazon\t\xE3\x82\xA2\xE3\x83\x9E\xE3\x82\xBE\xE3\x83\xB3\t7.00\n"
          "anime\tanime\t\xE3\x82\xA2\xE3\x83\x8B\xE3\x83\xA1\t5.25\n");
    write(L"latin.tsv", "amazon\t1.85\nanime\t0.98\n");
    tekito::japanese::Loanwords names;
    Require(names.OpenEnglish(dir), "a japanese-english pack written for the test opens");
    struct WordScores final : tekito::IFrequencyProvider {
        double Score(std::wstring_view word) const noexcept override {
            return word == L"anime" || word == L"amazon" ? 4.5 : 0.0;
        }
    } scores;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    auto weights = TestWeights(false);
    weights.writtenInJapanese = -3;
    weights.inJapaneseText = 3;
    tekito::japanese::ChunkJudge judge(table, converter, nullptr, scores, &names);
    judge.SetWeights(weights, weights);
    const auto anime = judge.Judge(L"anime", 0, true);
    Require(!anime.english, "anime, which Japanese writes アニメ, is Japanese in a Japanese sentence");
    const auto amazon = judge.Judge(L"amazon", 0, true);
    Require(amazon.english, "amazon, which Japanese text writes in Latin letters, is English");
    tekito::japanese::ChunkJudge noCounts(table, converter, nullptr, scores, nullptr);
    noCounts.SetWeights(weights, weights);
    Require(noCounts.Judge(L"anime", 0, true).english == noCounts.Judge(L"amazon", 0, true).english,
            "without the counts nothing tells them apart");
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

// UTF-8 the same where wchar_t is 16 bits (Windows) or 32 (Linux).
// How the notation level writes a word: the kanji form costs more at and
// above its level, the kana form below it only where the level asks for more
// kanji than the default.
void TestNotation() {
    const auto directory = std::filesystem::temp_directory_path() / L"tekito-test-notation";
    std::filesystem::create_directories(directory);
    {
        std::ofstream out(directory / L"notation.tsv", std::ios::binary);
        // 下さい, ください, 可愛い (UTF-8)
        out << "1724\t\xE4\xB8\x8B\xE3\x81\x95\xE3\x81\x84\t3\tK\n"
               "1716\t\xE3\x81\x8F\xE3\x81\xA0\xE3\x81\x95\xE3\x81\x84\t3\tk\n"
               "100\t\xE5\x8F\xAF\xE6\x84\x9B\xE3\x81\x84\t5\tK\n";
    }
    tekito::japanese::Notation notation;
    Require(notation.Open(directory), "the notation pack opens");
    Require(notation.Has(1724) && !notation.Has(1725), "it knows which parts of speech it has");
    Require(notation.Cost(1724, L"下さい", 3, 3000) == 3000, "at level 3 the kanji 下さい costs more");
    Require(notation.Cost(1716, L"ください", 3, 3000) == 0, "and ください does not");
    Require(notation.Cost(1724, L"下さい", 2, 3000) == 0 && notation.Cost(1716, L"ください", 2, 3000) == 3000,
            "at level 2 it is the other way");
    Require(notation.Cost(100, L"可愛い", 3, 3000) == 0 && notation.Cost(100, L"可愛い", 5, 3000) == 3000,
            "可愛い is left alone at 3 and written in kana at 5");
    Require(notation.Cost(1724, L"ください", 5, 3000) == 0, "a word under another part of speech is not touched");
    std::filesystem::remove_all(directory);
}

void TestUtf8() {
    namespace utf8 = tekito::utf8;
    const std::string face = "\xF0\x9F\xAB\xA5";  // U+1FAE5, outside the BMP
    const auto decoded = utf8::Decode(face);
    Require(decoded && decoded->size() == (sizeof(wchar_t) == 2 ? 2u : 1u), "a character outside the BMP decodes");
    Require(utf8::Encode(*decoded) == face, "and encodes back to the same bytes");
    Require(utf8::Encode(L"かな") == "\xE3\x81\x8B\xE3\x81\xAA", "kana encode to UTF-8");
    Require(!utf8::Decode("\xC3") && !utf8::Decode("\xED\xA0\x80") && !utf8::Decode("\xC0\xAF"),
            "a cut-off sequence, a surrogate and an overlong form are not UTF-8");
    RequireText(utf8::DecodeLenient("a\xFF" "b"), L"a\xFFFD" L"b", "a bad byte is read as U+FFFD, the rest kept");
    std::vector<std::uint16_t> units;
    utf8::ForEachUtf16(*decoded, [&](std::uint16_t unit) { units.push_back(unit); });
    Require(units == std::vector<std::uint16_t>{0xD83E, 0xDEE5}, "it is two UTF-16 units however wchar_t is");
    // The language model hashes UTF-16 units, as its builder does.
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    for (const std::uint16_t unit : units) {
        hash = (hash ^ (unit & 0xFF)) * 0x100000001B3ULL;
        hash = (hash ^ (unit >> 8)) * 0x100000001B3ULL;
    }
    Require(tekito::japanese::LanguageModel::Hash(*decoded) == hash, "the model's hash is over UTF-16 units");
}

// Where candidates go in the list: the other language right after the
// first, a slip undone after it, and katakana words typed with a vowel for
// ー near the top.
void TestCandidateOrder(const RomajiTable& table, const MiniPack& pack) {
    {
        // What the sentence check puts sentences together by: each choice's
        // cost over the first, rising along the list; kana and the like,
        // without a cost of their own, a fixed amount over the first.
        using tekito::japanese::PhraseCandidate;
        std::vector<PhraseCandidate> list{{L"機械", 5000, PhraseCandidate::Kind::Dictionary, false},
                                          {L"機会", 5200, PhraseCandidate::Kind::Dictionary, false},
                                          {L"奇怪", 5100, PhraseCandidate::Kind::Dictionary, false},
                                          {L"きかい", 0, PhraseCandidate::Kind::Hiragana, false},
                                          {L"器械", 9000, PhraseCandidate::Kind::Dictionary, false}};
        const auto deltas = JapaneseComposer::CostDeltas(list, {0, 1, 2, 3, 4});
        Require(deltas.size() == 5 && deltas[0] == 0 && deltas[1] == 200, "a choice costs what it costs over the first");
        Require(deltas[2] == 200, "and never less than the one before it (the list's order kept)");
        Require(deltas[3] == 3000 && deltas[4] == 4000, "kana take a fixed amount; later words their own cost");
        Require(JapaneseComposer::CostDeltas(list, {1, 0}) == std::vector<std::int64_t>{0, 0},
                "the first of the list given is the one counted from");
    }
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    {
        // nyuusu: ニュース, read as にゅーす; the particle after it kept.
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"nyuusuwo");
        composer.Convert();
        bool found = false;
        for (std::size_t f = 0; f < composer.Segments().size() && !found; ++f) {
            composer.MoveFocus(-static_cast<int>(composer.Segments().size()));
            composer.MoveFocus(static_cast<int>(f));
            const auto* list = composer.FocusedCandidates();
            for (std::size_t c = 0; list && c < std::min<std::size_t>(3, list->size()); ++c) {
                found = found || (*list)[c].text.starts_with(L"ニュース");
            }
        }
        Require(found, "a katakana word typed with a vowel for its long mark is among the first candidates");
        composer.Clear();
    }

    struct WordScores final : tekito::IFrequencyProvider {
        double Score(std::wstring_view word) const noexcept override {
            for (const auto& [listed, score] : {std::pair<std::wstring_view, double>{L"sake", 4.0}, {L"push", 4.2}}) {
                if (word == listed) return score;
            }
            return 0.0;
        }
    } scores;
    tekito::japanese::ChunkJudge judge(table, converter, nullptr, scores, nullptr);
    UseTestWeights(judge);
    const auto sake = judge.Judge(L"sake", 0);
    Require(!sake.english && sake.Either(), "sake reads both ways and is taken as Japanese");
    {
        using Verdict = tekito::japanese::ChunkJudge::Verdict;
        Require(sake.verdict == Verdict::Undecided && std::abs(sake.margin) < 4.0,
                "a chunk close to both languages is undecided, by its margin");
        const auto unknown = judge.Judge(L"qzxv", 0);
        Require(unknown.verdict == Verdict::Unknown && unknown.Either(),
                "keys neither language reads, with no English word, are unknown: both offered");
        const auto push = judge.Judge(L"push", 0);
        Require(push.english && push.verdict == Verdict::English && push.margin >= 4.0,
                "a common English word that makes no Japanese is sure English");
        const auto start = judge.Judge(L"sake", 0, false);
        const auto alone = judge.JudgeSentence({L"sake"});
        Require(alone.size() == 1 && alone[0].verdict == start.verdict && std::abs(alone[0].margin - start.margin) < 1e-9,
                "a sentence of one chunk is as sure as Space makes it");
    }
    const tekito::japanese::KeyConverter keys(pack.dictionary, pack.matrix, converter, table);
    {
        MixComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetKeyConverter(&keys);
        composer.SetChunkJudge(&judge);
        Type(composer, L"sake");
        composer.Convert();
        Require(!composer.Segments().empty() && composer.Segments().front().undecided,
                "a converted chunk not sure of its language is marked so");
        composer.ShowCandidates();
        const auto* list = composer.FocusedCandidates();
        Require(list && list->size() >= 2 && (*list)[1].otherLanguage &&
                    (*list)[1].kind == tekito::japanese::PhraseCandidate::Kind::English,
                "the English of a chunk that reads both ways is second, also with the list open");
        // Where a slip undone goes (JapaneseComposer::SlipPosition).
        using tekito::japanese::PhraseCandidate;
        const auto make = [](std::initializer_list<std::pair<const wchar_t*, PhraseCandidate::Kind>> items) {
            std::vector<PhraseCandidate> out;
            for (const auto& [text, kind] : items) out.push_back({text, 0, kind, false});
            return out;
        };
        constexpr auto kDict = PhraseCandidate::Kind::Dictionary;
        constexpr auto kEnglish = PhraseCandidate::Kind::English;
        auto plain = make({{L"立た", kDict}, {L"他", kDict}, {L"多", kDict}, {L"田", kDict}, {L"打", kDict}, {L"駄", kDict}});
        Require(JapaneseComposer::SlipPosition(plain, true) == 1, "a likelier slip goes right after the first");
        Require(JapaneseComposer::SlipPosition(plain, false) > 1, "another waits further down");
        auto either = plain;
        either.insert(either.begin() + 1, PhraseCandidate{L"Data", 0, kEnglish, false});
        either[1].otherLanguage = true;
        Require(JapaneseComposer::SlipPosition(either, true) > 1,
                "a slip does not go before the chunk in the other language");
        auto english = make({{L"Online", kEnglish}, {L"online", kEnglish}, {L"オンライン", kDict}, {L"x", kDict},
                             {L"y", kDict}, {L"z", kDict}});
        Require(JapaneseComposer::SlipPosition(english, true) > 1, "nor second in a chunk taken as English");
        Require(JapaneseComposer::SlipPosition({}, true) == 0, "an empty list takes it first");
        // Keys that spell a word in both languages are no likely slip:
        // their own words come first (避け, Sake, 酒, 鮭, then かけ).
        for (std::size_t c = 1; c < std::min<std::size_t>(4, list->size()); ++c) {
            Require(!(*list)[c].slip, "a slip undone waits after a chunk's own words when it reads both ways");
        }
        composer.Clear();

        // Japanese chunks are converted again as one on Enter, so a word
        // reads on from those after it: kami wo kiru is 紙を切る, as
        // kamiwokiru would be, whatever kami alone converts to. (A chunk that
        // is an English word too before a particle is English: sake wo.)
        composer.ForgetContext();
        for (const auto* chunk : {L"kami", L"wo", L"kiru"}) {
            Type(composer, chunk);
            composer.Convert();
        }
        JapaneseComposer whole(&table);
        whole.SetConverter(&converter);
        Type(whole, L"kamiwokiru");
        whole.Convert();
        const std::wstring together = whole.Commit();
        RequireText(composer.Commit(), together, "Japanese chunks read as one sentence on Enter");
        composer.ForgetContext();

        // The sentence checked again as a whole is offered in the last
        // chunk's list, when it reads otherwise than shown; picked, it is
        // what shows and what Enter commits.
        const auto typeChunks = [&](std::initializer_list<const wchar_t*> chunks) {
            for (const auto* chunk : chunks) {
                Type(composer, chunk);
                composer.Convert();
            }
            composer.ShowCandidates();
        };
        const auto sentenceAt = [&]() -> std::optional<std::size_t> {
            const auto* candidates = composer.FocusedCandidates();
            for (std::size_t c = 0; candidates && c < candidates->size(); ++c) {
                if ((*candidates)[c].sentence) return c;
            }
            return std::nullopt;
        };
        const auto shownText = [&] {
            std::wstring text;
            for (const auto& segment : composer.Segments()) text += segment.text;
            return text;
        };
        // Not with the chunks shown read again as they go on
        // (SetRejudgeSettled): those already read as the sentence does.
        composer.SetRejudgeSettled(false);
        std::vector<std::wstring> offeredSentences;
        bool anyOffered = false;
        // hashi alone is はし; read with wataru, 橋.
        for (const auto chunks : {std::initializer_list<const wchar_t*>{L"hashi", L"wo", L"wataru"},
                                  std::initializer_list<const wchar_t*>{L"kami", L"wo", L"kiru"}}) {
            typeChunks(chunks);
            const std::wstring shown = shownText();
            const auto offered = sentenceAt();
            if (offered) {
                anyOffered = true;
                const std::wstring sentence = (*composer.FocusedCandidates())[*offered].text;
                Require(sentence != shown, "a sentence is offered only when it reads otherwise than shown");
                offeredSentences.push_back(sentence);
                composer.SelectCandidate(*offered);
                RequireText(shownText(), sentence, "the sentence picked shows whole");
                RequireText(composer.Commit(), sentence, "the sentence picked is committed");
                // Typed on, the sentence picked stays as it is.
                composer.ForgetContext();
                typeChunks(chunks);
                composer.SelectCandidate(*sentenceAt());
                Type(composer, L"yo");
                RequireText(composer.Commit(), sentence + L"よ", "a chunk typed after it joins the sentence picked");
            } else {
                RequireText(composer.Commit(), shown, "Enter commits the chunks as shown");
            }
            composer.Clear();
            composer.ForgetContext();
        }
        Require(anyOffered, "the sentence read as a whole is offered where the chunks read it otherwise");
        composer.SetRejudgeSettled(true);
        for (const auto chunks : {std::initializer_list<const wchar_t*>{L"hashi", L"wo", L"wataru"},
                                  std::initializer_list<const wchar_t*>{L"kami", L"wo", L"kiru"}}) {
            typeChunks(chunks);
            std::erase(offeredSentences, composer.Commit());
            composer.ForgetContext();
        }
        Require(offeredSentences.empty(), "with the chunks shown read again, they show as the sentence reads them");
        // A lone kana shows as kana until enough follows to tell its word:
        // with only a particle after it, it stays; then it is read with them.
        typeChunks({L"ha", L"ga"});
        RequireText(shownText(), L"はが", "a lone kana before a particle alone stays kana");
        Type(composer, L"itai");
        composer.Convert();
        const std::wstring told = composer.Commit();
        Require(!told.empty() && told.front() != L'は' && told.substr(1, 1) == L"が",
                "read again as a word with what follows (歯が痛い with the sentence check)");
        composer.ForgetContext();
        composer.SetSentenceCandidate(false);
        typeChunks({L"hashi", L"wo", L"wataru"});
        Require(!sentenceAt(), "no sentence is offered with the setting off");
        composer.Clear();
        composer.ForgetContext();
        composer.SetSentenceCandidate(true);

        Type(composer, L"push");
        composer.Convert();
        composer.ShowCandidates();
        list = composer.FocusedCandidates();
        Require(list && !list->empty() && list->front().kind == tekito::japanese::PhraseCandidate::Kind::English,
                "push is English");
        Require(list->size() < 2 || !(*list)[1].slip, "a chunk taken as English has no slip of Japanese second");
        composer.Clear();
    }
}

// Phase 2 UX checks: non-destructive scrolling over longer-word candidates,
// complete "other forms" tail with divider, key-repeat stopping at list ends,
// Down opening candidates from unconverted/live text, and multi-column nav.
void TestCandidateScrollAndOrdering(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyPress;
    using tekito::japanese::PhraseCandidate;
    using Action = KeyCommand::Action;
    using Key = tekito::keys::Key;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    tekito::japanese::KeyOptions options;
    options.pageSize = 2;
    const auto press = [](Key key, bool shift = false, bool repeat = false) {
        auto p = KeyPress::Of(key, shift ? tekito::keys::kShift : 0);
        p.repeat = repeat;
        return p;
    };

    // 1. Scrolling across a longer-word candidate previews in Preedit/Segments
    //    without mutating the candidate list or resetting selection to 0.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"watashinonamaehanakanodesu");
        composer.Convert();
        composer.ResizeFocus(-2);  // わた|しの|名前は|中野です (or わた|し|...)
        composer.ShowCandidates();
        const auto* initial = composer.FocusedCandidates();
        Require(initial && !initial->empty(), "resized phrase has candidates");
        std::size_t longerAt = initial->size();
        for (std::size_t i = 0; i < initial->size(); ++i) {
            if ((*initial)[i].length > 2) {
                longerAt = i;
                break;
            }
        }
        if (longerAt == initial->size()) {
            // Try shrinking by 1 more in case phrase split was 3+1.
            composer.ResizeFocus(-1);
            composer.ShowCandidates();
            initial = composer.FocusedCandidates();
            for (std::size_t i = 0; initial && i < initial->size(); ++i) {
                if ((*initial)[i].length > 1) {
                    longerAt = i;
                    break;
                }
            }
        }
        Require(initial && longerAt < initial->size(), "longer-word candidate appears over split phrases");
        const std::size_t listSize = initial->size();
        const std::wstring longerText = (*initial)[longerAt].text;
        for (std::size_t step = 0; step < longerAt; ++step) composer.NextCandidate();
        Require(composer.FocusedSelection() == longerAt, "scrolling lands on longer-word candidate without resetting");
        Require(composer.FocusedCandidates()->size() == listSize, "candidate list is not destroyed while scrolling");
        Require(composer.Preedit().starts_with(longerText), "Preedit previews the longer-word candidate");
        Require(!composer.Segments().empty() && composer.Segments().front().text == longerText,
                "Segments preview the longer-word candidate without duplicating covered phrases");
        // Scrolling past it keeps advancing cleanly without resetting to 0.
        composer.NextCandidate();
        Require(composer.FocusedSelection() == (longerAt + 1) % listSize,
                "continuing Down moves past the longer-word candidate");
        Require(composer.FocusedCandidates()->size() == listSize, "candidate list stays intact after passing it");
        // Stepping back to it and committing finalizes the longer-word choice.
        composer.PreviousCandidate();
        Require(composer.FocusedSelection() == longerAt, "Up steps back to the longer-word candidate");
        const std::wstring committed = composer.Commit();
        Require(committed.starts_with(longerText), "Commit finalizes the previewed longer-word candidate");
    }

    // 2. Complete "other forms" tail (Group::Typed) preserved alongside upper
    //    hiragana/katakana, with a divider (groupStart) at the tail start.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"nakano");
        composer.Convert();
        composer.ShowCandidates();
        const auto* cands = composer.FocusedCandidates();
        Require(cands && cands->size() >= 6, "nakano has words and typed forms");
        std::size_t typedStart = cands->size();
        for (std::size_t i = 0; i < cands->size(); ++i) {
            if ((*cands)[i].group == PhraseCandidate::Group::Typed) {
                typedStart = i;
                break;
            }
        }
        Require(typedStart < cands->size() && typedStart > 0, "Group::Typed tail starts after normal candidates");
        Require(cands->back().text == L"なかの" && (*cands)[cands->size() - 2].text == L"ナカノ" &&
                    (*cands)[cands->size() - 3].text == L"ﾅｶﾉ",
                "tail ends with half-width, katakana, hiragana so Up reaches them in order");
        const auto view = tekito::japanese::CandidateListFor(composer, 9);
        Require(view.rows.size() == cands->size() && view.rows[typedStart].groupStart,
                "CandidateListFor marks the start of Group::Typed with a divider");
    }

    // 3. Held-key auto-repeat stops at candidate list ends; fresh press wraps.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"nakano");
        composer.Convert();
        composer.ShowCandidates();
        const std::size_t size = composer.FocusedCandidates()->size();
        Require(size >= 5, "nakano has enough candidates for repeat checks");
        const auto upRepeat = tekito::japanese::TranslateKey(composer, press(Key::Up, false, true), options);
        Require(upRepeat && upRepeat->action == Action::Nothing, "held Up at top stops instead of wrapping");
        const auto upFresh = tekito::japanese::TranslateKey(composer, press(Key::Up, false, false), options);
        Require(upFresh && upFresh->action == Action::PreviousCandidate, "fresh Up at top wraps to the tail");
        (void)tekito::japanese::ApplyKey(composer, *upFresh);
        Require(composer.FocusedSelection() == size - 1, "fresh Up landed on the last candidate (hiragana)");
        const auto downRepeat = tekito::japanese::TranslateKey(composer, press(Key::Down, false, true), options);
        Require(downRepeat && downRepeat->action == Action::Nothing, "held Down at bottom stops instead of wrapping");
        const auto downFresh = tekito::japanese::TranslateKey(composer, press(Key::Down, false, false), options);
        Require(downFresh && downFresh->action == Action::NextCandidate, "fresh Down at bottom wraps to #0");
        (void)tekito::japanese::ApplyKey(composer, *downFresh);
        Require(composer.FocusedSelection() == 0, "fresh Down wrapped to #0");
    }

    // 4. Down in Composition and LiveConversion (without predictions) opens
    //    candidates; multi-column Tab / Right / Left step by columns.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"nakano");
        const auto downTyping = tekito::japanese::TranslateKey(composer, press(Key::Down), options);
        Require(downTyping && downTyping->action == Action::ShowCandidates,
                "Down while typing (no predictions) opens candidates");
        (void)tekito::japanese::ApplyKey(composer, *downTyping);
        Require(composer.IsConverted() && composer.IsCandidateListOpen(), "Down opened the candidate list");

        // Tab enters page 2 (index 2); Tab/Right step by full column (+2).
        const auto hit = [&](const KeyPress& k) {
            const auto cmd = tekito::japanese::TranslateKey(composer, k, options);
            if (!cmd) return false;
            (void)tekito::japanese::ApplyKey(composer, *cmd);
            return true;
        };
        Require(hit(press(Key::Tab)) && composer.FocusedSelection() == 2, "Tab enters page 2 column 0");
        Require(hit(press(Key::Tab)) && composer.FocusedSelection() == 4, "Tab steps by full column (+pageSize)");
        Require(hit(press(Key::Left)) && composer.FocusedSelection() == 2, "Left steps back one column (-pageSize)");
        Require(hit(press(Key::Right)) && composer.FocusedSelection() == 4, "Right steps forward one column (+pageSize)");
        composer.Clear();

        // LiveConversion: Down without predictions opens candidates.
        composer.SetLiveConversion(true);
        Type(composer, L"nakano");
        Require(composer.IsLivePreview(), "live preview is active");
        const auto downLive = tekito::japanese::TranslateKey(composer, press(Key::Down), options);
        Require(downLive && downLive->action == Action::ShowCandidates,
                "Down in live conversion (no predictions) opens candidates");
        (void)tekito::japanese::ApplyKey(composer, *downLive);
        Require(!composer.IsLivePreview() && composer.IsCandidateListOpen(), "Down opened candidates from live preview");
    }
}

void TestReconstructLearnerAndDictOverhaul(const RomajiTable& table, const MiniPack& pack) {
    using namespace tekito::japanese;
    // 1. ReconstructLearner: discard "さいこう" -> commit "再度"+BS -> commit "校正"+BS -> "再校"
    {
        tekito::japanese::ReconstructLearner learner;
        learner.OnCancelComposition(L"さいこう", 1000);
        Require(!learner.OnCommit(L"さいど", L"再度", 2000).has_value(), "first piece waits");
        learner.OnBackspace(2200);
        Require(!learner.OnCommit(L"こうせい", L"校正", 3000).has_value(), "second piece waits before trim");
        learner.OnBackspace(3200);
        // Continuing with a particle ("をする") emits the assembled word cleanly.
        const auto learned = learner.OnCommit(L"をする", L"をする", 4000);
        Require(learned.has_value(), "reconstructed word emitted before unrelated continuation");
        RequireText(learned->reading, L"さいこう", "learned reading matches discarded target");
        RequireText(learned->surface, L"再校", "learned surface is trimmed reconstruction");
    }
    // 2. ReconstructLearner: split commit ("さい" -> "再" + "こう" -> "校") + boundary
    {
        tekito::japanese::ReconstructLearner learner;
        learner.OnCancelComposition(L"さいこう", 1000);
        Require(!learner.OnCommit(L"さい", L"再", 2000).has_value(), "first split piece waits");
        Require(!learner.OnCommit(L"こう", L"校", 3000).has_value(), "second split piece waits for boundary");
        const auto learned = learner.OnBoundary(3500);
        Require(learned.has_value() && learned->reading == L"さいこう" && learned->surface == L"再校",
                "split commit learns reconstructed word on boundary");
    }
    // 3. ReconstructLearner: commit wrong candidate ("最高"), backspace all, then reconstruct ("再校")
    {
        tekito::japanese::ReconstructLearner learner;
        Require(!learner.OnCommit(L"さいこう", L"最高", 1000).has_value(), "normal commit does not emit");
        learner.OnBackspace(1200);
        learner.OnBackspace(1400);
        (void)learner.OnCommit(L"さいど", L"再度", 2000);
        learner.OnBackspace(2200);
        (void)learner.OnCommit(L"こうせい", L"校正", 3000);
        learner.OnBackspace(3200);
        const auto learned = learner.OnBoundary(3600);
        Require(learned.has_value() && learned->reading == L"さいこう" && learned->surface == L"再校",
                "post-commit full backspace triggers reconstruction learning");
    }
    // 4. ReconstructLearner: rendaku match ("ほんばこ" <- "ほん" + "はこ")
    {
        tekito::japanese::ReconstructLearner learner;
        learner.OnCancelComposition(L"ほんばこ", 1000);
        (void)learner.OnCommit(L"ほん", L"本", 1500);
        (void)learner.OnCommit(L"はこ", L"箱", 2000);
        const auto learned = learner.OnBoundary(2500);
        Require(learned.has_value() && learned->reading == L"ほんばこ" && learned->surface == L"本箱",
                "rendaku reading overlap is accepted");
    }
    // 5. ReconstructLearner: rejects unrelated retype, timeout, and identical rewrite
    {
        tekito::japanese::ReconstructLearner learner;
        learner.OnCancelComposition(L"きょうは", 1000);
        (void)learner.OnCommit(L"あした", L"明日", 1500);
        learner.OnBackspace(1600);
        (void)learner.OnCommit(L"てんき", L"天気", 2000);
        learner.OnBackspace(2100);
        Require(!learner.OnBoundary(2500).has_value(), "unrelated retype is rejected");

        learner.OnCancelComposition(L"さいこう", 1000);
        (void)learner.OnCommit(L"さい", L"再", 40000);
        (void)learner.OnCommit(L"こう", L"校", 41000);
        Require(!learner.OnBoundary(42000).has_value(), "timed-out reconstruction is rejected");

        (void)learner.OnCommit(L"さいこう", L"最高", 1000);
        learner.OnBackspace(1100);
        learner.OnBackspace(1200);
        (void)learner.OnCommit(L"さい", L"最", 1500);
        (void)learner.OnCommit(L"こう", L"高", 1800);
        Require(!learner.OnBoundary(2000).has_value(), "retyping identical discarded surface is ignored");

        // Backspace on a UTF-16 surrogate pair (e.g. Ext-B kanji 𠮷 = U+20BB7)
        // removes the entire code point without leaving a dangling high surrogate.
        const std::wstring yoshiWithSurrogate = {L'再', static_cast<wchar_t>(0xD842), static_cast<wchar_t>(0xDFB7)};
        learner.OnCancelComposition(L"さいこう", 1000);
        (void)learner.OnCommit(L"さいど", yoshiWithSurrogate, 1500);
        learner.OnBackspace(1600);
        (void)learner.OnCommit(L"こうせい", L"校正", 2000);
        learner.OnBackspace(2100);
        const auto learned = learner.OnBoundary(2500);
        Require(learned.has_value() && learned->reading == L"さいこう" && learned->surface == L"再校",
                "backspacing a UTF-16 surrogate pair removes both code units cleanly");
    }
    // 6. Flexible readings & UserWordAction::Auto contextual dictionary entries
    {
        using tekito::japanese::NormalizeUserReading;
        Require(NormalizeUserReading(L"テキトウ") == std::optional<std::wstring>(L"てきとう"),
                "katakana reading normalizes to hiragana");
        Require(NormalizeUserReading(L"＠めあど") == std::optional<std::wstring>(L"@めあど"),
                "full-width symbol shorthand normalizes to half-width");
        Require(NormalizeUserReading(L"0120") == std::optional<std::wstring>(L"0120"),
                "numeric shorthand reading is accepted");
        Require(!NormalizeUserReading(L"a b").has_value() && !NormalizeUserReading(L"abc").has_value() &&
                    !NormalizeUserReading(L"東京").has_value(),
                "spaces, Latin letters, and kanji are rejected as Japanese readings");

        const auto parts = UserPartsOfSpeech::Parse("noun\t1\t1\t4000\n");
        JapaneseUserDictionary dict;
        dict.Set({{L"@めあど", L"user@example.com", UserWordKind::Noun, UserWordAction::First},
                  {L"さいこう", L"再校", UserWordKind::Noun, UserWordAction::Auto}},
                 parts);
        const auto* mail = dict.Exact(L"＠めあど");
        Require(mail && mail->size() == 1 && mail->front().surface == L"user@example.com",
                "full-width symbol lookup matches normalized shorthand entry");
        const auto* ctx = dict.Contextual(L"さいこう");
        Require(ctx && ctx->size() == 1 && ctx->front().surface == L"再校" && ctx->front().contextual,
                "auto-learned word stored as contextual entry");
        Require(dict.Exact(L"さいこう") == nullptr, "contextual auto word does not force Exact/First");
        bool prefixHit = false;
        dict.ForEachPrefixOf(L"さいこうをする", [&](std::size_t len, const JapaneseUserDictionary::Entry& e) {
            if (len == 4 && e.surface == L"再校" && e.contextual) prefixHit = true;
        });
        Require(prefixHit, "contextual auto word enters lattice via ForEachPrefixOf");
    }
    // 7. Punctuation fixes: 0.0.0 + .0 -> .0 at #1, and leading 。 skipped on focus
    {
        JapaneseConverter converter(pack.dictionary, pack.matrix);
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetHalfWidthDigits(true);
        composer.SetPrecedingText(L"0.0.0");
        Type(composer, L".0");
        RequireText(composer.Preedit(), L".0", "leading period before digit after 0.0.0 becomes decimal dot");
        composer.Convert();
        RequireText(composer.Preedit(), L".0", "0.0.0 followed by .0 converts with .0 first");

        composer.Clear();
        composer.SetHalfWidthDigits(false);
        composer.SetPrecedingText(L"0.0.0");
        Type(composer, L".0");
        RequireText(composer.Preedit(), L"．０", "full-width digit mode uses full-width decimal point");
        composer.SetHalfWidthDigits(true);

        composer.Clear();
        composer.SetPrecedingText(L"2026");
        Type(composer, L".");
        RequireText(composer.Preedit(), L"。", "lone period after year stays Japanese period");

        composer.Clear();
        composer.SetPrecedingText(L"こんにちは");
        Type(composer, L".kikai");
        composer.Convert();
        const auto segs = composer.Segments();
        Require(segs.size() >= 2 && !segs[0].focused && segs[1].focused,
                "initial conversion focus skips leading punctuation phrase");
    }
}

void TestChaoticUserJourneys(const RomajiTable& table, const MiniPack& pack) {
    using tekito::SpecialConversions;
    using tekito::japanese::ApplyKey;
    using tekito::japanese::CandidateList;
    using tekito::japanese::CandidateListFor;
    using tekito::japanese::KeyCommand;
    using tekito::japanese::JapaneseComposer;
    using tekito::japanese::JapaneseConverter;
    using tekito::mix::MixComposer;

    JapaneseConverter converter(pack.dictionary, pack.matrix);
    SpecialConversions special;
    special.Parse("name\tja\tkanji-digits\t〇\nname\tja\tkanji-digits\t一\nname\tja\tkanji-digits\t二\n"
                  "name\tja\tkanji-digits\t三\nname\tja\tkanji-digits\t四\nname\tja\tkanji-digits\t五\n"
                  "name\tja\tkanji-digits\t六\nname\tja\tkanji-digits\t七\nname\tja\tkanji-digits\t八\n"
                  "name\tja\tkanji-digits\t九\nname\tja\tkanji-units\t十\nname\tja\tkanji-units\t百\n"
                  "name\tja\tkanji-units\t千\n");

    // 1. Click selection: single-phrase auto-commits, multi-phrase stays open,
    //    out-of-bounds clicks are safely ignored.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetSpecialConversions(&special);
        Type(composer, L"kikai");
        composer.Convert();
        Require(composer.IsConverted() && composer.CommitsOnCandidateClick(), "single phrase commits on click");
        const auto* cands = composer.FocusedCandidates();
        Require(cands && cands->size() >= 2, "kikai has multiple candidates");
        const std::wstring secondText = (*cands)[1].text;

        // Out-of-bounds stale click must be ignored without crashing or committing.
        KeyCommand badClick;
        badClick.action = KeyCommand::Action::ChooseRow;
        badClick.index = 99999;
        auto badOut = ApplyKey(composer, badClick);
        Require(!badOut.committed && composer.IsComposing(), "out-of-bounds click is ignored");

        KeyCommand click;
        click.action = KeyCommand::Action::ChooseRow;
        click.index = 1;
        auto out = ApplyKey(composer, click);
        Require(out.committed && *out.committed == secondText && !composer.IsComposing(),
                "clicking a single-phrase conversion candidate selects and commits immediately");

        // Multi-phrase conversion: clicking selects phrase 0 without prematurely committing phrase 1.
        Type(composer, L"kikaiga");
        composer.Convert();
        if (composer.Segments().size() == 1) {
            composer.ResizeFocus(-1);
        }
        if (composer.Segments().size() >= 2 && !composer.CommitsOnCandidateClick()) {
            const auto* multiCands = composer.FocusedCandidates();
            if (multiCands && multiCands->size() >= 2) {
                KeyCommand mclick;
                mclick.action = KeyCommand::Action::ChooseRow;
                mclick.index = 1;
                auto mout = ApplyKey(composer, mclick);
                Require(!mout.committed && composer.IsComposing(),
                        "clicking a multi-phrase conversion candidate selects without committing the rest");
            }
        }
    }

    // 2. Hostile / weird inputs: huge inputs, broken math, invalid dates, weird numbers, emoji/surrogates.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetSpecialConversions(&special);
        composer.SetPredictionEnabled(true);

        const std::wstring hostileInputs[] = {
            std::wstring(150, L'a'),
            std::wstring(150, L'n'),
            L"123456789012345678901234567890",
            L"1/0=",
            L"((((((1=",
            L"99999999999999999999999999999=",
            L"+-*/=",
            L"maru9999999999999",
            L"maru00",
            L"kakko00",
            L"maru1",
            L"kuromaru20",
            L"kakko20",
            L"sorehaOS",
            L"Windows11no",
            L"aBcDeFgHiJkLmN",
            L"...",
            L"???",
        };
        for (const auto& raw : hostileInputs) {
            composer.Clear();
            for (const wchar_t c : raw) composer.Insert(c);
            composer.Convert();
            (void)composer.Preedit();
            (void)composer.Segments();
            (void)CandidateListFor(composer, 9);
            const auto committed = composer.Commit();
            Require(!composer.IsComposing(), "hostile input commits cleanly and leaves composer idle");
            (void)committed;
        }

        // Surrogate-pair emojis and CJK Extension B in preceding text / SpacedEnglish must not crash.
        const std::wstring emojiAndRare = L"\U0001F600\U0001F680\U0002000B\uFA11";
        composer.SetPrecedingText(emojiAndRare);
        Type(composer, L"kikai");
        composer.Convert();
        (void)composer.Commit();
        RequireText(JapaneseComposer::SpacedEnglish(emojiAndRare, L"OS"), L" OS",
                    "CJK compatibility ideograph after emoji spaces before OS");
        RequireText(JapaneseComposer::SpacedEnglish(L"\U0001F600", L"OS"), L"OS",
                    "emoji alone does not falsely trigger Japanese spacing");
    }

    // 3. Deterministic chaotic-user fuzzer across 4 modes (Japanese/Mix x Live OFF/ON).
    //    Verifies core state invariants after EVERY single random action.
    {
        struct SimpleFreq final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                return (word == L"os" || word == L"the" || word == L"github" || word == L"windows") ? 4.0 : 0.0;
            }
        } freq;
        const tekito::japanese::ChunkJudge judge(table, converter, nullptr, freq, nullptr);

        auto verifyInvariants = [](const JapaneseComposer& comp, bool isMix, const char* modeLabel) {
            const std::wstring preedit = comp.Preedit();
            const auto segs = comp.Segments();
            std::wstring joined;
            for (const auto& seg : segs) joined += seg.text;
            if (!isMix) {
                Require(joined == preedit, modeLabel);
            } else {
                Require(!comp.IsComposing() || !joined.empty() || !preedit.empty(), modeLabel);
            }
            Require(comp.CaretOffset() <= joined.size(), "caret offset stays within displayed segments");
            const auto list = CandidateListFor(comp, 9);
            if (list.kind != CandidateList::Kind::None) {
                Require(list.pageStart <= list.rows.size(), "candidate list pageStart in bounds");
                Require(list.pageStart + list.count <= list.rows.size(), "candidate list page range in bounds");
                if (list.selected) Require(*list.selected < list.rows.size(), "candidate list selection in bounds");
            }
            (void)comp.ReportReading();
            (void)comp.TypedKeys();
            (void)comp.FocusedReading();
        };

        const wchar_t alphabet[] = L"aiueokstnhmyrwgzdbpAOSTW01239.,?!-/()";
        constexpr std::size_t kAlphabetLen = (sizeof(alphabet) / sizeof(wchar_t)) - 1;
        std::uint64_t rng = 0x202612270101ULL;
        auto nextRand = [&]() -> std::uint64_t {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            return rng;
        };

        const char* labels[4] = {
            "chaotic Japanese (Live OFF) segments match Preedit",
            "chaotic Japanese (Live ON) segments match Preedit",
            "chaotic Mix (Live OFF) segments stay consistent",
            "chaotic Mix (Live ON) segments stay consistent",
        };
        for (int mode = 0; mode < 4; ++mode) {
            const bool isMix = (mode >= 2);
            const bool isLive = (mode % 2 == 1);
            MixComposer mixComp(&table);
            JapaneseComposer jaComp(&table);
            JapaneseComposer& comp = isMix ? static_cast<JapaneseComposer&>(mixComp) : jaComp;
            comp.SetConverter(&converter);
            comp.SetSpecialConversions(&special);
            comp.SetPredictionEnabled(true);
            comp.SetLiveConversion(isLive);
            if (isMix) {
                mixComp.SetChunkJudge(&judge);
                mixComp.SetMixLiveConversion(isLive);
            }

            std::wstring doc;
            for (int step = 0; step < 2500; ++step) {
                const auto r = nextRand() % 100;
                KeyCommand cmd;
                if (r < 46) {
                    cmd.action = KeyCommand::Action::Insert;
                    cmd.character = alphabet[nextRand() % kAlphabetLen];
                } else if (r < 56) {
                    cmd.action = KeyCommand::Action::NextCandidate;
                } else if (r < 61) {
                    cmd.action = KeyCommand::Action::PreviousCandidate;
                } else if (r < 66) {
                    cmd.action = KeyCommand::Action::Backspace;
                } else if (r < 70) {
                    cmd.action = KeyCommand::Action::Delete;
                } else if (r < 74) {
                    cmd.action = KeyCommand::Action::MoveCaret;
                    cmd.delta = (nextRand() % 2) ? 1 : -1;
                } else if (r < 78) {
                    cmd.action = KeyCommand::Action::MoveFocus;
                    cmd.delta = (nextRand() % 2) ? 1 : -1;
                } else if (r < 81) {
                    cmd.action = KeyCommand::Action::Resize;
                    cmd.delta = (nextRand() % 2) ? 1 : -1;
                } else if (r < 84) {
                    cmd.action = KeyCommand::Action::NextPrediction;
                } else if (r < 88) {
                    cmd.action = KeyCommand::Action::ChooseRow;
                    cmd.index = static_cast<std::size_t>(nextRand() % 12);  // includes out-of-bounds
                } else if (r < 91) {
                    cmd.action = KeyCommand::Action::Transliterate;
                    cmd.form = static_cast<tekito::japanese::KanaForm>(nextRand() % 5);
                } else if (r < 94) {
                    cmd.action = KeyCommand::Action::Commit;
                } else if (r < 96) {
                    cmd.action = KeyCommand::Action::CommitToFocus;
                } else if (r < 98) {
                    cmd.action = KeyCommand::Action::Cancel;
                } else if (r < 99) {
                    cmd.action = KeyCommand::Action::UndoCommit;
                } else {
                    cmd.action = KeyCommand::Action::ClearPrediction;
                }

                // Guard against unbounded composition growth in random mash.
                if (comp.Preedit().size() > 80) {
                    cmd.action = KeyCommand::Action::Commit;
                }

                const auto outcome = ApplyKey(comp, cmd);
                if (outcome.committed && !outcome.committed->empty()) {
                    doc += JapaneseComposer::SpacedEnglish(doc, *outcome.committed);
                    if (doc.size() > 200) doc.erase(0, doc.size() - 200);
                    comp.SetPrecedingText(doc);
                }
                verifyInvariants(comp, isMix, labels[mode]);
            }
            (void)comp.Commit();
            Require(!comp.IsComposing(), "fuzzer final Commit leaves composer idle");
        }
    }
}

void TestJaMixBoost(const RomajiTable& table, const MiniPack& pack) {
    // 1. JapaneseDictionary::ForEachCommonPrefix & HasLongerPrefix equivalence.
    {
        const auto codes = pack.dictionary.Encode(L"きかいが");
        std::vector<std::tuple<std::size_t, std::uint32_t, std::wstring>> viaOld, viaNew;
        pack.dictionary.CommonPrefixSearch(codes, [&](std::size_t len, std::uint32_t rec) {
            const auto part = std::wstring_view(L"きかいが").substr(0, len);
            pack.dictionary.ForEachWord(rec, [&](const tekito::japanese::DictionaryWord& w) {
                viaOld.emplace_back(len, rec, pack.dictionary.Surface(w, part));
            });
        });
        pack.dictionary.ForEachCommonPrefix(codes, [&](std::size_t len, std::uint32_t rec, auto&& visitWords) {
            const auto part = std::wstring_view(L"きかいが").substr(0, len);
            visitWords([&](const tekito::japanese::DictionaryWord& w) {
                viaNew.emplace_back(len, rec, pack.dictionary.Surface(w, part));
            });
        });
        Require(viaOld == viaNew, "ForEachCommonPrefix matches CommonPrefixSearch + ForEachWord exactly");
        Require(pack.dictionary.HasLongerPrefix(pack.dictionary.Encode(L"きか")),
                "HasLongerPrefix finds きかい from きか");
        Require(!pack.dictionary.HasLongerPrefix(pack.dictionary.Encode(L"きかいがとまるよ")),
                "HasLongerPrefix is false for unknown prefix");
    }

    // 2. ReadRomajiKana and ReadRomajiReadable equivalence with ReadRomaji.
    {
        for (const std::wstring_view sample :
             {L"kyouha", L"gakkou", L"kantan", L"shinnjinn", L"meetingde", L"fixshitanode", L"abc"}) {
            std::wstring expectedAll;
            std::wstring expectedReadable;
            std::vector<std::size_t> expectedKeys;
            bool stopped = false;
            for (const auto& tok : tekito::japanese::ReadRomaji(table, sample)) {
                expectedAll += tok.kana;
                if (!stopped) {
                    if (tok.leftover) {
                        stopped = true;
                    } else {
                        expectedReadable += tok.kana;
                        expectedKeys.push_back(tok.keys);
                    }
                }
            }
            std::wstring fastAll;
            tekito::japanese::ReadRomajiKana(table, sample, fastAll);
            RequireText(fastAll, expectedAll, "ReadRomajiKana matches ReadRomaji");
            std::wstring fastReadable;
            std::vector<std::size_t> fastKeys;
            tekito::japanese::ReadRomajiReadable(table, sample, [&](std::size_t kc, std::wstring_view k) {
                fastKeys.push_back(kc);
                fastReadable += k;
            });
            RequireText(fastReadable, expectedReadable, "ReadRomajiReadable kana matches ReadRomaji");
            Require(fastKeys == expectedKeys, "ReadRomajiReadable key counts match ReadRomaji");
        }
    }

    // 3. ChunkJudge Split DP, ForeignLetters guard, and JudgeSentence Recheck safety.
    {
        tekito::PreloadDefaultEngineData();
        const auto engine = tekito::CreateDefaultConversionEngine();
        Require(engine != nullptr, "English Auto loads for Mix boost tests");
        const tekito::EnglishSpelling spelling(*engine);
        const tekito::ExternalFrequencyProvider scores(tekito::ExternalFrequencyProvider::DefaultPath());
        const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
        const tekito::japanese::KeyConverter keys(pack.dictionary, pack.matrix, converter, table);
        tekito::japanese::ChunkJudge judge(table, converter, &keys, scores, nullptr);
        UseTestWeights(judge);

        // 3-letter unreadable English + Japanese particle splits cleanly.
        const auto bugha = judge.Split(L"bugha");
        Require(bugha.has_value() && bugha->size() == 2 && (*bugha)[0].english && (*bugha)[0].text == L"bug" &&
                    !(*bugha)[1].english && (*bugha)[1].text == L"は",
                "Split handles 3-letter unreadable English + particle (bugha -> bug + は)");

        // ForeignLetters guard prevents splitting English typo "performace" into "perfor" + "ませ",
        // and spelling corrects it to "performance".
        Require(!judge.Split(L"performace").has_value(), "performace does not split into perfor + ませ");
        const auto perf = judge.Judge(L"performace", 0, true, &spelling);
        Require(perf.english && perf.written == L"performance", "performace corrects to performance");

        // Clean English+Japanese split is not hijacked by English spell-correction ("documenting").
        const auto docni = judge.Judge(L"documentni", 0, true, &spelling);
        Require(!docni.english, "documentni is not hijacked into documenting");
        const auto docSplit = judge.Split(L"documentni");
        Require(docSplit.has_value() && docSplit->size() == 2 && (*docSplit)[0].english &&
                    (*docSplit)[0].text == L"document" && !(*docSplit)[1].english && (*docSplit)[1].text == L"に",
                "documentni splits cleanly into document + に");

        // JudgeSentence does not auto-overwrite real known English words via Recheck.
        for (const std::vector<std::wstring>& sent : std::vector<std::vector<std::wstring>>{
                 {L"we", L"met", L"at", L"the", L"cafe"},
                 {L"please", L"bake", L"a", L"cake"},
                 {L"check", L"the", L"same", L"node"},
                 {L"do", L"not", L"be", L"late"}}) {
            const auto judged = judge.JudgeSentence(sent, &spelling);
            Require(judged.size() == sent.size(), "JudgeSentence returns one judgement per chunk");
            for (std::size_t i = 0; i < sent.size(); ++i) {
                Require(judged[i].english, "English sentence stays English");
                RequireText(judged[i].written, sent[i], "known English word is not auto-overwritten by Recheck");
            }
        }

        // Post-English standalone 1-kana particle stays hiragana ("upload" + "ni" -> "uploadに").
        {
            tekito::mix::MixComposer mix(&table);
            mix.SetConverter(&converter);
            mix.SetChunkJudge(&judge);
            for (wchar_t c : std::wstring_view(L"upload")) mix.Insert(c);
            mix.Convert();
            for (wchar_t c : std::wstring_view(L"ni")) mix.Insert(c);
            mix.Convert();
            const std::wstring committed = mix.Commit();
            RequireText(committed, L"uploadに", "standalone post-English particle stays hiragana (not 2)");
        }

        // Joined JP+EN Split with digits, embedded 1-typo English words, 1-slip
        // Japanese spans, and post-English standalone particles.
        {
            const auto miniPack = tekito::FindDataPack(TEKITO_TEST_DATA_DIR, L"japanese-mini");
            const auto parts = tekito::japanese::UserPartsOfSpeech::Load(miniPack / L"pos.tsv");
            Require(parts.Number().has_value(), "japanese-mini pos.tsv has number POS");
            tekito::japanese::JapaneseConverter numConverter(pack.dictionary, pack.matrix);
            if (parts.Number()) {
                numConverter.SetNumberWord(tekito::japanese::JapaneseConverter::NumberWord{
                    parts.Number()->left, parts.Number()->right, parts.Number()->cost});
            }
            const tekito::japanese::KeyConverter numKeys(pack.dictionary, pack.matrix, numConverter, table);
            tekito::japanese::ChunkJudge numJudge(table, numConverter, &numKeys, scores, nullptr);
            UseTestWeights(numJudge);

            // Digits inside Japanese span do not break Split, while pure digits
            // after an English word ("github123") never split as Japanese.
            const auto withDigit = numJudge.Split(L"kyouhameetingha3kennaru");
            Require(withDigit.has_value() && withDigit->size() == 3 && !(*withDigit)[0].english &&
                        (*withDigit)[1].english && (*withDigit)[1].text == L"meeting" && !(*withDigit)[2].english &&
                        ((*withDigit)[2].text == L"は3けんある" || (*withDigit)[2].text == L"は３けんある"),
                    "Split preserves digits inside Japanese spans");
            Require(!numJudge.Split(L"github123").has_value(), "pure digits after English do not split as Japanese");

            // 1-key English typos (doubled char, adjacent swap) embedded in joined JP+EN.
            const auto dupTypo = numJudge.Split(L"kyouhameetinngha3kennaru");
            Require(dupTypo.has_value() && dupTypo->size() == 3 && (*dupTypo)[1].english &&
                        (*dupTypo)[1].text == L"meeting",
                    "Split recovers extra-char English typo (meetinng -> meeting)");
            const auto swapTypo = numJudge.Split(L"kyouhameetnigha3kennaru");
            Require(swapTypo.has_value() && swapTypo->size() == 3 && (*swapTypo)[1].english &&
                        (*swapTypo)[1].text == L"meeting",
                    "Split recovers adjacent-swap English typo (meetnig -> meeting)");
            const auto schedTypo = numJudge.Split(L"kyouhascheduelwohenkansimasu");
            Require(schedTypo.has_value() && schedTypo->size() == 3 && (*schedTypo)[1].english &&
                        (*schedTypo)[1].text == L"schedule",
                    "Split recovers adjacent-swap English typo (scheduel -> schedule)");

            // 1-key slip inside a Japanese span of a joined JP+EN chunk.
            const auto jpSlipSwap = numJudge.Split(L"kyouhameetingwohenkansimsau");
            Require(jpSlipSwap.has_value() && jpSlipSwap->size() == 3 && (*jpSlipSwap)[1].english &&
                        (*jpSlipSwap)[1].text == L"meeting" && !(*jpSlipSwap)[2].english &&
                        (*jpSlipSwap)[2].text == L"をへんかんします",
                    "Split recovers 1-key swap in Japanese tail (wohenkansimsau -> をへんかんします)");

            // Joined post-English particle between two English words stays hiragana
            // (not converted at BOS to "2"), and ReadRunAgain does not overwrite a
            // settled English+particle split after a Japanese chunk.
            tekito::mix::MixComposer mix(&table);
            mix.SetConverter(&numConverter);
            mix.SetChunkJudge(&numJudge);
            mix.SetRunTogether(&numJudge);
            for (wchar_t c : std::wstring_view(L"kyouhagithubnipushsimasu")) mix.Insert(c);
            mix.Convert();
            const std::wstring joinedParticle = mix.Commit();
            Require(joinedParticle.find(L"にpush") != std::wstring::npos,
                    "joined post-English particle stays hiragana に (not 2)");

            mix.ForgetContext();
            for (wchar_t c : std::wstring_view(L"kyouha")) mix.Insert(c);
            mix.Convert();
            for (wchar_t c : std::wstring_view(L"schedulega")) mix.Insert(c);
            mix.Convert();
            const std::wstring heldSplit = mix.Commit();
            Require(heldSplit.find(L"scheduleが") != std::wstring::npos,
                    "ReadRunAgain preserves English+particle split after a Japanese chunk");
        }
    }
}

void TestVerticalKeys(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::ApplyKey;
    using tekito::japanese::KeyCommand;
    using tekito::japanese::KeyOptions;
    using tekito::japanese::KeyPress;
    using tekito::japanese::TranslateKey;
    using tekito::keys::Key;
    using Action = KeyCommand::Action;

    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);

    KeyOptions vertical;
    vertical.vertical = true;
    vertical.pageSize = 3;

    // Idle: vertical option does not hijack arrow keys.
    Require(!TranslateKey(composer, KeyPress::Of(Key::Up), vertical).has_value() &&
                !TranslateKey(composer, KeyPress::Of(Key::Left), vertical).has_value(),
            "vertical mode leaves idle arrow keys to the application");

    // Typing: Up/Down move caret along the vertical text line.
    Type(composer, L"kikaigatomaru");
    const auto upCmd = TranslateKey(composer, KeyPress::Of(Key::Up), vertical);
    const auto downCmd = TranslateKey(composer, KeyPress::Of(Key::Down), vertical);
    Require(upCmd && upCmd->action == Action::MoveCaret && upCmd->delta == -1,
            "vertical Up moves caret backward while typing");
    Require(downCmd && downCmd->action == Action::MoveCaret && downCmd->delta == 1,
            "vertical Down moves caret forward while typing");

    // Predictions while typing: Left/Right step predictions across vertical columns.
    tekito::japanese::JapaneseLearningStore learning;
    learning.RecordChoice(L"きかいです", L"機械です", L"機械です");
    learning.RecordChoice(L"きかいかい", L"機会買い", L"機会買い");
    composer.SetLearning(&learning);
    composer.SetPredictionEnabled(true);
    composer.Clear();
    Type(composer, L"kikai");
    Require(!composer.Predictions().empty(), "predictions available for vertical arrow test");
    const auto predNext = TranslateKey(composer, KeyPress::Of(Key::Left), vertical);
    Require(predNext && predNext->action == Action::NextPrediction,
            "vertical Left steps to next prediction");
    (void)ApplyKey(composer, *predNext);
    const auto predPrev = TranslateKey(composer, KeyPress::Of(Key::Right), vertical);
    Require(predPrev && predPrev->action == Action::PreviousPrediction,
            "vertical Right steps to previous prediction");
    composer.SetPredictionEnabled(false);
    composer.SetLearning(nullptr);
    composer.Clear();

    // Converted (page 1): Up/Down move phrase focus, Shift+Up/Down resize, Left/Right step candidates.
    Type(composer, L"kikaigatomaru");
    composer.Convert();
    Require(composer.Segments().size() >= 2, "converted into multiple phrases");
    const auto focusNext = TranslateKey(composer, KeyPress::Of(Key::Down), vertical);
    const auto focusPrev = TranslateKey(composer, KeyPress::Of(Key::Up), vertical);
    const auto shrink = TranslateKey(composer, KeyPress::Of(Key::Up, tekito::keys::kShift), vertical);
    const auto grow = TranslateKey(composer, KeyPress::Of(Key::Down, tekito::keys::kShift), vertical);
    const auto candNext = TranslateKey(composer, KeyPress::Of(Key::Left), vertical);
    const auto candPrev = TranslateKey(composer, KeyPress::Of(Key::Right), vertical);
    Require(focusNext && focusNext->action == Action::MoveFocus && focusNext->delta == 1,
            "vertical Down moves to next phrase");
    Require(focusPrev && focusPrev->action == Action::MoveFocus && focusPrev->delta == -1,
            "vertical Up moves to previous phrase");
    Require(shrink && shrink->action == Action::Resize && shrink->delta == -1,
            "vertical Shift+Up shrinks focused phrase");
    Require(grow && grow->action == Action::Resize && grow->delta == 1,
            "vertical Shift+Down grows focused phrase");
    Require(candNext && candNext->action == Action::NextCandidate,
            "vertical Left steps to next candidate");
    Require(candPrev && candPrev->action == Action::PreviousCandidate,
            "vertical Right steps to previous candidate");

    // Page 2+ multi-tier grid: Up/Down jump tiers by pageSize, Left/Right step within a tier.
    composer.ShowCandidates();
    if (const auto* cands = composer.FocusedCandidates(); cands && cands->size() > vertical.pageSize + 1) {
        for (std::size_t i = 0; i < vertical.pageSize; ++i) composer.NextCandidate();
        Require(composer.IsCandidateListOpen() && composer.FocusedSelection() == vertical.pageSize,
                "stepped onto page 2 with list open");
        const auto tierUp = TranslateKey(composer, KeyPress::Of(Key::Up), vertical);
        const auto tierNextCand = TranslateKey(composer, KeyPress::Of(Key::Left), vertical);
        Require(tierUp && tierUp->action == Action::PreviousCandidate &&
                    tierUp->delta == static_cast<int>(vertical.pageSize),
                "vertical Up on page 2+ steps up a tier by pageSize");
        Require(tierNextCand && tierNextCand->action == Action::NextCandidate,
                "vertical Left on page 2+ steps to next candidate in tier");
    }
}

void TestAllFullWidth(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const auto hasHalfWidth = [](std::wstring_view text) {
        for (const wchar_t c : text) {
            if ((c >= 0x20 && c <= 0x7E) || (c >= 0xFF61 && c <= 0xFF9F)) return true;
        }
        return false;
    };

    // Japanese mode: allFullWidth overrides half-width digit/symbol/letter
    // flags and widens segments, commits, last-commit text, and candidates.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetHalfWidthDigits(true);
        composer.SetHalfWidthSymbols(true);
        composer.SetHalfWidthLetters(true);
        composer.SetAllFullWidth(true);

        Type(composer, L"123!");
        std::wstring shown;
        for (const auto& seg : composer.Segments()) shown += seg.text;
        RequireText(shown, L"\xFF11\xFF12\xFF13\xFF01", "Japanese allFullWidth widens preedit digits and symbols");
        const std::wstring committed = composer.Commit();
        RequireText(committed, L"\xFF11\xFF12\xFF13\xFF01", "Japanese allFullWidth widens committed digits and symbols");
        Require(composer.LastCommit() && *composer.LastCommit() == committed,
                "LastCommit keeps full-width text so undo matches the document");

        // Candidate list rows also contain no half-width ASCII or half-width katakana.
        Type(composer, L"nakano");
        composer.Convert();
        composer.ShowCandidates();
        const auto view = tekito::japanese::CandidateListFor(composer, 9);
        Require(!view.rows.empty(), "allFullWidth still shows Japanese candidates");
        for (const auto& row : view.rows) {
            Require(!hasHalfWidth(row.text), "allFullWidth candidate rows contain no half-width characters");
            Require(row.width == tekito::japanese::CandidateList::Row::Width::None,
                    "allFullWidth omits redundant width tags");
        }
        composer.Clear();

        // Shift+letter English input inside Japanese mode outputs full-width.
        Type(composer, L"ABC");
        std::wstring engShown;
        for (const auto& seg : composer.Segments()) engShown += seg.text;
        RequireText(engShown, L"\xFF21\xFF22\xFF23", "allFullWidth widens uppercase Latin in Japanese mode");
        RequireText(composer.Commit(), L"\xFF21\xFF22\xFF23", "allFullWidth commits uppercase Latin in full-width");
    }

    // Mix mode: English words, spaces, and Japanese chunks all output full-width.
    {
        struct Words final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                return word == L"hello" ? 5.0 : 0.0;
            }
        } words;
        const tekito::japanese::ChunkJudge judge(table, converter, nullptr, words, nullptr);
        const tekito::japanese::KeyConverter keys(pack.dictionary, pack.matrix, converter, table);
        MixComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetKeyConverter(&keys);
        composer.SetChunkJudge(&judge);
        composer.SetAllFullWidth(true);

        Type(composer, L"hello");
        composer.Convert();
        std::wstring shown;
        for (const auto& seg : composer.Segments()) shown += seg.text;
        Require(!shown.empty() && !hasHalfWidth(shown), "Mix allFullWidth widens English segments");
        Type(composer, L"nakano");
        composer.Convert();
        const std::wstring committed = composer.Commit();
        Require(!committed.empty() && !hasHalfWidth(committed),
                "Mix allFullWidth commits English, spaces, and Japanese without half-width characters");
    }
}

void TestSpanRerankerCascade(const RomajiTable& table, const MiniPack& pack) {
    // Missing pack fails cleanly without crashing.
    tekito::japanese::SpanReranker missing;
    Require(!missing.Open(L"no-such-span-pack-dir") && !missing.IsOpen(), "missing span reranker pack stays closed");

    class MockSpanReranker final : public tekito::japanese::ISpanReranker {
    public:
        MockSpanReranker(float weight, float margin) : weight_(weight), margin_(margin) {}
        bool IsOpen() const noexcept override { return true; }
        float BlendWeight() const noexcept override { return weight_; }
        float EscalateMargin() const noexcept override { return margin_; }
        std::size_t MaxContextChars() const noexcept override { return 220; }
        tekito::japanese::SpanRerankOutput ScoreCandidates(std::span<const std::wstring> candidates,
                                                           std::wstring_view context) const override {
            ++calls;
            lastContext.assign(context);
            lastCandidates.assign(candidates.begin(), candidates.end());
            tekito::japanese::SpanRerankOutput out;
            out.scores.assign(candidates.size(), 0.0);
            if (candidates.size() >= 2) {
                picked = candidates.back();
                out.scores.back() = 100.0;
            }
            out.ran = true;
            return out;
        }
        mutable int calls{0};
        mutable std::wstring lastContext;
        mutable std::wstring picked;
        mutable std::vector<std::wstring> lastCandidates;

    private:
        float weight_;
        float margin_;
    };

    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    tekito::japanese::SentenceReranker miniReranker;
    Require(miniReranker.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-reranker-v2-mini"),
            "mini sentence reranker opens for span cascade test");

    // 1. UsesContext reflects Tier-1 span reranker presence.
    JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetSentenceReranker(&miniReranker);
    Require(!composer.UsesContext(), "UsesContext is false without AI or span reranker");

    // 2. When EscalateMargin is negative, Tier-1 is gated off (never called).
    MockSpanReranker gatedOff(1.0f, -1000.0f);
    composer.SetSpanReranker(&gatedOff);
    Require(composer.UsesContext(), "UsesContext is true with an open span reranker");
    composer.SetRecentText(L"駅で");
    for (wchar_t c : std::wstring_view(L"watashinonamaehanakanodesu")) composer.Insert(c);
    composer.Convert();
    Require(gatedOff.calls == 0, "Tier-1 span reranker is skipped when Tier-0 margin exceeds escalation threshold");
    composer.Clear();

    // 3. When EscalateMargin is high, Tier-1 runs, receives context, and picks its preferred candidate.
    MockSpanReranker gatedOn(1.5f, 1000.0f);
    composer.SetSpanReranker(&gatedOn);
    composer.SetRecentText(L"新聞の");
    for (wchar_t c : std::wstring_view(L"watashinonamaehanakanodesu")) composer.Insert(c);
    composer.Convert();
    Require(gatedOn.calls > 0 && !gatedOn.picked.empty(),
            "Tier-1 span reranker runs when Tier-0 margin is below escalation threshold");
    Require(gatedOn.lastContext == L"新聞の", "Tier-1 span reranker receives preceding context");
    RequireText(composer.Preedit(), gatedOn.picked, "Tier-1 span reranker promotes its preferred candidate");

    // 4. SpanReranker CAD config defaults & setters.
    Require(missing.ContextContrast() > 0.0f && missing.ContextContrastCap() > 0.0f,
            "SpanReranker has positive default CAD contrast parameters");
    missing.SetContextContrast(0.45f, 3.0f);
    Require(std::abs(missing.ContextContrast() - 0.45f) < 1e-5f &&
                std::abs(missing.ContextContrastCap() - 3.0f) < 1e-5f,
            "SpanReranker SetContextContrast updates beta and cap");

    // 5. ReadingOf(tail, /*endOfSentence=*/false) works cleanly for mid-sentence prefixes.
    const auto midGuess = converter.ReadingOf(L"私の", false);
    Require(midGuess.has_value() && midGuess->reading == L"わたしの",
            "ReadingOf(endOfSentence=false) reads mid-sentence prefixes cleanly");

    // 6. With preceding context (>= 4 chars) and a confident Tier-0 margin,
    //    contextual homophone escalation still checks two-sided kanji pairs
    //    while skipping pure kana<->kanji notation toggles.
    {
        MockSpanReranker ctxGate(1.0f, -10.0f);
        composer.SetSpanReranker(&ctxGate);
        composer.SetRecentText(L"新しい製品を");
        composer.Clear();
        for (wchar_t c : std::wstring_view(L"kikai")) composer.Insert(c);
        composer.Convert();
        if (ctxGate.calls > 0) {
            const auto hasKanji = [](std::wstring_view s) {
                return std::any_of(s.begin(), s.end(), [](wchar_t ch) {
                    return (ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF) || ch == 0x3005;
                });
            };
            Require(ctxGate.lastCandidates.size() >= 2,
                    "contextual homophone gate passes at least 2 candidates");
            for (const auto& cand : ctxGate.lastCandidates) {
                Require(hasKanji(cand),
                        "contextual homophone gate excludes pure kana notation toggles");
            }
        }
    }
}

void TestDisplayCurationAndJourneys(const RomajiTable& table, const MiniPack& pack) {
    using tekito::japanese::PhraseCandidate;
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);

    // 1. ResizeFocus preserves Group::Typed tail (hira/kata/keys) on resized
    //    phrases and the re-converted tail so Up always reaches kana forms.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        Type(composer, L"watashinonamaehanakanodesu");
        composer.Convert();
        composer.ResizeFocus(-1);
        composer.MoveFocus(1);
        composer.ShowCandidates();
        const auto* cands = composer.FocusedCandidates();
        Require(cands && !cands->empty(), "resized tail has candidates");
        const bool hasTyped = std::any_of(cands->begin(), cands->end(), [](const PhraseCandidate& c) {
            return c.group == PhraseCandidate::Group::Typed;
        });
        Require(hasTyped, "ResizeFocus preserves Group::Typed tail on re-converted phrases");
    }

    // 2. Editing a later phrase invalidates stale [WHOLE] / [C] candidates on
    //    earlier phrases when navigating back with MoveFocus(-1).
    {
        tekito::japanese::SentenceReranker miniReranker;
        Require(miniReranker.Open(std::filesystem::path(TEKITO_TEST_DATA_DIR) / L"japanese-reranker-v2-mini"),
                "mini reranker opens for stale-whole test");
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetSentenceReranker(&miniReranker);
        Type(composer, L"watashinonamaehanakanodesu");
        composer.Convert();
        composer.MoveFocus(1);
        composer.ShowCandidates();
        const auto* p1 = composer.FocusedCandidates();
        Require(p1 && p1->size() >= 2, "second phrase has multiple candidates");
        const std::wstring editedP1 = (*p1)[1].text;
        composer.SelectCandidate(1);
        composer.MoveFocus(-1);
        composer.ShowCandidates();
        const auto* p0 = composer.FocusedCandidates();
        Require(p0 && !p0->empty(), "first phrase has candidates after moving back");
        const bool hasStaleWholeOrChunk = std::any_of(p0->begin(), p0->end(), [](const PhraseCandidate& c) {
            return !c.reading.empty() || c.chunk;
        });
        Require(!hasStaleWholeOrChunk,
                "editing P1 strips stale [WHOLE] and overlapping [C] candidates when returning to P0");
        Require(composer.Preedit().find(editedP1) != std::wstring::npos,
                "returning to P0 preserves the user's explicit edit on P1");
    }

    // 3. MixComposer <- / -> back-navigation across settled chunks without
    //    Backspace deletion, editing an earlier chunk, and committing the
    //    whole sentence cleanly.
    {
        struct MixWords final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                if (word == L"github") return 4.0;
                if (word == L"push") return 5.0;
                return 0.0;
            }
        } words;
        tekito::japanese::ChunkJudge judge(table, converter, nullptr, words, nullptr);
        UseTestWeights(judge);
        tekito::mix::MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&judge);
        mix.SetSentenceStart(true);

        // Type 3 chunks: "watashino" [Space] "github" [Space] "nakanodesu" [Space]
        Type(mix, L"watashino");
        mix.Convert();
        Type(mix, L"github");
        mix.Convert();
        Type(mix, L"nakanodesu");
        mix.Convert();
        Require(mix.IsComposing(), "Mix is composing after 3 chunks");

        // Navigate back across chunk boundary to "github", then to "watashino".
        mix.MoveFocus(-1);
        {
            const auto segs = mix.Segments();
            const bool focusedGithub = std::any_of(segs.begin(), segs.end(), [](const tekito::japanese::PreeditSegment& s) {
                return s.focused && (s.text == L"github" || s.text == L"GitHub" || s.text == L"Github");
            });
            Require(focusedGithub, "Mix MoveFocus(-1) steps back into settled English chunk");
        }
        mix.MoveFocus(-1);
        {
            const auto segs = mix.Segments();
            const bool focusedFirst = std::any_of(segs.begin(), segs.end(), [](const tekito::japanese::PreeditSegment& s) {
                return s.focused && s.text.find(L"私") != std::wstring::npos;
            });
            Require(focusedFirst, "Mix MoveFocus(-1) steps back to the first settled chunk");
        }
        // Edit the first chunk to hiragana via Transliterate, then step forward -> and Commit.
        mix.Transliterate(tekito::japanese::KanaForm::Hiragana);
        mix.MoveFocus(1);
        mix.MoveFocus(1);
        const std::wstring committed = mix.Commit();
        Require(committed.starts_with(L"わたしの"), "edited earlier Mix chunk is preserved on Commit");
        Require(committed.find(L"github") != std::wstring::npos || committed.find(L"GitHub") != std::wstring::npos,
                "middle Mix chunk is preserved after back/forward navigation");
        Require(committed.find(L"中野") != std::wstring::npos,
                "trailing Mix chunk is preserved after back/forward navigation");
        Require(!mix.IsComposing(), "Commit clears both settled and following chunks");
    }

    // 4. MixComposer::EnglishCandidates skips half-width leftover Japanese garbage
    //    (e.g. "github" must not emit romaji leftover kana/kanji).
    {
        struct MixWords final : tekito::IFrequencyProvider {
            double Score(std::wstring_view word) const noexcept override {
                return word == L"github" ? 5.0 : 0.0;
            }
        } words;
        tekito::japanese::ChunkJudge judge(table, converter, nullptr, words, nullptr);
        UseTestWeights(judge);
        tekito::mix::MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&judge);
        Type(mix, L"github");
        mix.Convert();
        mix.ShowCandidates();
        const auto* cands = mix.FocusedCandidates();
        Require(cands && !cands->empty(), "Mix English chunk has candidates");
        const bool hasMixedGarbled = std::any_of(cands->begin(), cands->end(), [](const PhraseCandidate& c) {
            const bool hasKanaOrKanji = std::any_of(c.text.begin(), c.text.end(), [](wchar_t ch) { return ch >= 0x3040; });
            const bool hasAsciiLetter = std::any_of(c.text.begin(), c.text.end(), [](wchar_t ch) {
                return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
            });
            return hasKanaOrKanji && hasAsciiLetter;
        });
        Require(!hasMixedGarbled, "Mix EnglishCandidates does not emit half-width leftover Japanese garble");
    }

    // 5. Pending-romaji predictions: typing a matching consonant ("arigat")
    //    expands via the romaji table to predict matching words and commits
    //    cleanly without leaving the pending consonant behind.
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetPredictionEnabled(true);
        Type(composer, L"arigat");
        const auto& preds = composer.Predictions();
        Require(!preds.empty() && preds.front().reading.starts_with(L"ありがた") ||
                    (!preds.empty() && preds.front().reading.starts_with(L"ありがと")),
                "pending consonant 't' after 'ありが' predicts matching words");
        composer.NextPrediction();
        const std::wstring picked = preds[*composer.ChosenPrediction()].text;
        RequireText(composer.Commit(), picked, "committing pending-romaji prediction drops pending keys cleanly");
    }
}

void TestMixPunctuationAndRegressionFixes(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    struct TechWords final : tekito::IFrequencyProvider {
        double Score(std::wstring_view word) const noexcept override {
            if (word == L"github" || word == L"slack") return 4.0;
            if (word == L"microsoft") return 4.5;
            return 0.0;
        }
    } words;
    tekito::japanese::ChunkJudge judge(table, converter, nullptr, words, nullptr);
    UseTestWeights(judge);

    // 1. Run-together Japanese + English containing clause commas must split
    //    and convert instead of being misclassified as a literal ASCII token.
    {
        tekito::mix::MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&judge);
        mix.SetRunTogether(&judge);
        mix.SetSentenceStart(true);
        Type(mix, L"watashinogithubha,nakanodesu.");
        mix.Convert();
        const std::wstring out = mix.Commit();
        Require(out.find(L"私") != std::wstring::npos, "Mix comma run-together converts leading Japanese");
        Require(out.find(L"github") != std::wstring::npos || out.find(L"GitHub") != std::wstring::npos,
                "Mix comma run-together keeps embedded English word");
        Require(out.find(L"、") != std::wstring::npos, "Mix comma run-together converts comma to Japanese bouten");
        Require(out.find(L"中野") != std::wstring::npos, "Mix comma run-together converts trailing Japanese clause");
    }

    // 2. Technical identifiers with dots/slashes/underscores still stay literal ASCII.
    {
        tekito::mix::MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&judge);
        mix.SetRunTogether(&judge);
        for (const std::wstring_view token : {L"github.com", L"foo_bar", L"src/main.cpp"}) {
            mix.Clear();
            mix.ForgetContext();
            Type(mix, token);
            mix.Convert();
            RequireText(mix.Commit(), std::wstring(token), "technical ASCII identifier stays literal");
        }
    }

    // 3. Clause with comma + embedded capital English word must also convert
    //    instead of TypedWithCapitals forcing the entire sentence into ASCII.
    {
        tekito::mix::MixComposer mix(&table);
        mix.SetConverter(&converter);
        mix.SetChunkJudge(&judge);
        mix.SetRunTogether(&judge);
        mix.SetSentenceStart(true);
        Type(mix, L"watashino,Slackdesu.");
        mix.Convert();
        const std::wstring out = mix.Commit();
        Require(out.find(L"私") != std::wstring::npos && out.find(L"、") != std::wstring::npos,
                "Mix comma + capital English converts Japanese clauses cleanly");
    }
}

void TestSlipHandoffAndSurprisals(const RomajiTable& table, const MiniPack& pack) {
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const tekito::japanese::KeyConverter keyConverter(pack.dictionary, pack.matrix, converter, table);
    const auto conv = keyConverter.Convert(L"arigayougozaimasu");
    Require(conv.has_value() && conv->slipCostNats > 0.0,
            "KeyConverter reports positive slipCostNats when it repairs a slip");
    for (const auto& alt : conv->alternatives) {
        Require(!alt.reading.empty() && alt.reading != conv->reading,
                "KeyConverter alternatives have distinct non-empty readings");
        Require(alt.slipCostNats > 0.0, "KeyConverter alternatives carry positive slipCostNats");
        Require(alt.latticeCost >= conv->latticeCost,
                "KeyConverter backward A* alternatives are ordered >= winning pathCost[1]");
    }
    Require(conv->alternatives.size() <= 3, "KeyConverter caps alternatives at 3");

    // Verify a multi-phrase typo ending in a stray non-k/w consonant is not blocked by endsInLetters.
    tekito::japanese::JapaneseComposer composer(&table);
    composer.SetConverter(&converter);
    composer.SetKeyConverter(&keyConverter);
    composer.SetSlipAutoApply(true);
    Type(composer, L"arigatougozaimasut");
    composer.Convert();
    Require(composer.Preedit().find(L"ありがとう") != std::wstring::npos,
            "longer typo sentence ending in a stray consonant can still be corrected");
    composer.Clear();

    tekito::japanese::SentenceReranker reranker;
    tekito::japanese::SentenceReranker::Memory memory;
    Require(reranker.PieceSurprisals(L"テスト", L"", &memory).empty(),
            "PieceSurprisals returns empty safely when reranker is closed or uncached");
}

void TestCleanInputAndCompetitorFixes(const RomajiTable& table, const MiniPack& pack) {
    // 1. Clean-input protection: KeyConverter leaves a clean readable Japanese
    //    phrase untouched.
    const tekito::japanese::JapaneseConverter converter(pack.dictionary, pack.matrix);
    const tekito::japanese::KeyConverter keyConverter(pack.dictionary, pack.matrix, converter, table);
    Require(!keyConverter.Convert(L"arigatougozaimasu").has_value(),
            "KeyConverter does not rewrite clean readable Japanese input");

    // 2. Learning-over-prediction priority including exact matches when a
    //    romaji consonant is still pending (e.g. learned かんじ -> 幹事, typing kanj).
    tekito::japanese::JapaneseLearningStore learning;
    learning.RecordChoice(L"かんじ", L"幹事", L"漢字");
    Require(learning.StartingWith(L"かんじ", 5, false).empty(),
            "StartingWith without includeExact excludes exact match");
    const auto withExact = learning.StartingWith(L"かんじ", 5, true);
    Require(withExact.size() == 1 && withExact[0].surface == L"幹事",
            "StartingWith with includeExact returns exact learned match");
    {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetLearning(&learning);
        composer.SetPredictionEnabled(true);
        Type(composer, L"kanj");
        const auto preds = composer.Predictions();
        Require(!preds.empty() && preds[0].text == L"幹事",
                "exact learned entry beats dictionary predictions even on pending consonant");
    }

    // 3. Live conversion in Japanese mode keeps typed English words with
    //    leftover letters unsplit instead of flickering into kanji phrases.
    tekito::japanese::Loanwords loanwords;
    if (loanwords.Open(tekito::PackDirectory(L"japanese-loanwords")) &&
        loanwords.OpenEnglish(tekito::PackDirectory(L"japanese-english"))) {
        JapaneseComposer composer(&table);
        composer.SetConverter(&converter);
        composer.SetLoanwords(&loanwords);
        composer.SetLiveConversion(true);
        Type(composer, L"meeting");
        RequireText(composer.Preedit(), L"meeting",
                    "Japanese live conversion keeps English word unsplit");
        Require(composer.CommitsOnCandidateClick(),
                "Japanese live conversion does not split English word into multiple phrases");
        // Pure Japanese romaji with no leftover letters still converts live.
        composer.Clear();
        Type(composer, L"kyouha");
        Require(composer.Preedit() != L"kyouha",
                "Japanese live conversion still converts clean Japanese romaji");
    }
}

int main(int argc, char** argv) {
    const auto table = LoadTable();
    TestKanaText();
    TestRomajiTable(*table);
    TestRomajiChanges();
    TestRomajiConversion(*table);
    TestEditing(*table);
    TestCaret(*table);
    TestConversionForms(*table);
    TestInputFormAndPunctuation(*table);
    const auto pack = LoadMiniPack();
    TestDictionary(*pack);
    TestAddedWords(*pack);
    TestDamagedPacks();
    TestHomophoneCounters();
    TestConversion(*pack);
    TestReadingAlternationsInConversion(*pack);
    TestComposerConversion(*table, *pack);
    TestKeys(*table, *pack);
    TestListColumns(*table, *pack);
    TestMarksDoNotCommit(*table, *pack);
    TestWidthMarks();
    TestLiveConversion(*table, *pack);
    TestAddresses(*table, *pack);
    TestCapitals(*table, *pack);
    TestUndoCommit(*table, *pack);
    TestReconvert(*table, *pack);
    TestLearningStore();
    TestComposerLearning(*table, *pack);
    TestContext(*table, *pack);
    TestLanguageModel(*pack);
    TestLoanwords(*table, *pack);
    TestMixedTyping(*table, *pack);
    TestRomajiCorrection(*table, *pack);
    TestPrediction(*table, *pack);
    TestUserWords(*table, *pack);
    TestSpecialConversions(*table, *pack);
    TestSentenceReranker(*table, *pack);
    TestSpanRerankerCascade(*table, *pack);
    TestReadingAlternations();
    TestKeySlips();
    TestKanaSlips(*table, *pack);
    TestCandidateOrder(*table, *pack);
    TestMixEnglishSlips(*table, *pack);
    TestWrittenForms(*table, *pack);
    TestOwnKatakana(*table, *pack);
    TestUtf8();
    TestNotation();
    TestKanjiSets();
    TestMeanings();
    TestCandidateScrollAndOrdering(*table, *pack);
    TestReconstructLearnerAndDictOverhaul(*table, *pack);
    TestChaoticUserJourneys(*table, *pack);
    TestJaMixBoost(*table, *pack);
    TestVerticalKeys(*table, *pack);
    TestAllFullWidth(*table, *pack);
    TestDisplayCurationAndJourneys(*table, *pack);
    TestMixPunctuationAndRegressionFixes(*table, *pack);
    TestSlipHandoffAndSurprisals(*table, *pack);
    TestCleanInputAndCompetitorFixes(*table, *pack);
    if (argc > 1 && std::string_view(argv[1]) == "--dump") DumpConversions(*pack);
    std::cout << "All TEKITO Japanese tests passed.\n";
    return 0;
}
