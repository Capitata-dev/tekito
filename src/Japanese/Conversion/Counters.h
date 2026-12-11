#pragma once

#include "Japanese/Dictionary/JapaneseDictionary.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tekito::japanese {

// Counters (助数詞: 件, 番, 時) and the numbers read in kana before them.
//
// Which words are counters is the dictionary's: the parts of speech in
// japanese-core's counter-ids.txt (Mozc's 名詞,接尾,助数詞), and which are
// numbers those in number-ids.txt (名詞,数: 二件 is one, 十分 and 九州 are
// not); both written by scripts/ja/build-japanese-packs.py. A pack
// without them (built before) has a fixed list of everyday counters
// instead.
class Counters final {
public:
    // One part-of-speech id per line. False: no counters read (the fixed
    // list stays).
    bool Load(const std::filesystem::path& counterFile, const std::filesystem::path& numberFile);
    void SetParts(const std::vector<std::uint16_t>& counters, const std::vector<std::uint16_t>& numbers);
    [[nodiscard]] bool FromDictionary() const noexcept { return !counters_.empty(); }
    // Whether a dictionary word of this part of speech is a counter.
    [[nodiscard]] bool IsCounter(std::uint16_t part) const noexcept {
        return part < counters_.size() && counters_[part];
    }
    [[nodiscard]] bool IsNumber(std::uint16_t part) const noexcept {
        return part < numbers_.size() && numbers_[part];
    }

    // A counter read at the start of some text: how long its reading is,
    // how it is written (かい: 回, 階), and whether it is one of the fixed
    // list.
    struct Read {
        std::size_t length{0};
        std::vector<std::wstring> forms;
        bool fixed{false};
    };
    // Whether a word of the dictionary of part of speech `part`, written
    // `written` after its number, is the number and this counter: for the
    // fixed list's counters by how it is written (三時, not 一切), for the
    // others when the dictionary has it as a number too (二件, not 十分).
    [[nodiscard]] bool Counts(const Read& read, std::wstring_view written, std::uint16_t part) const;
    // The counters read from the start of `rest` (`codes`: its reading
    // codes), shortest first. From the dictionary: a reading of two kana
    // or more, or one of the fixed list (じ, こ, ど); one kana alone is too
    // often something else (て, し, か).
    [[nodiscard]] std::vector<Read> At(const JapaneseDictionary& dictionary, ReadingCodesView codes,
                                       std::wstring_view rest) const;

private:
    std::vector<bool> counters_;
    std::vector<bool> numbers_;
};

// A number of one part read in kana right before a counter (じゅうじかん:
// 10時間, くがつ: 9月, じゅっぷん: 10分): its length, the number and the
// counters after it, shortest first. The digit as read before each counter:
// いち only where no word has it (一日, 一度, 一時 stay); く and し only
// before がつ and じ, よ before じ, にん and ねん; いっ, はっ and じゅっ before
// a k, s, t or p sound, ろっ before a k or p.
struct CountedNumber {
    std::size_t length{0};
    std::uint64_t value{0};
    std::vector<Counters::Read> counters;
    [[nodiscard]] std::size_t CounterLength() const noexcept {
        return counters.empty() ? 0 : counters.back().length;
    }
    // Its counter `counterLength` long; null if none.
    [[nodiscard]] const Counters::Read* CounterOf(std::size_t counterLength) const noexcept;
};
[[nodiscard]] std::vector<CountedNumber> CountedNumbers(const Counters& counters, const JapaneseDictionary& dictionary,
                                                        ReadingCodesView codes, std::wstring_view reading);

// Numbers read in kana (にせんご: 2005, さんびゃく: 300, にじゅうよ: 24):
// each length of `reading` from its start that reads as one number of two
// parts or more, and the number. One part alone (いち, じゅう, ひゃく) is
// left to the dictionary (一番, 十分, 百均). A number ending in っ
// (さんじゅっ) only right before a counter read so (ぷん: 30分).
[[nodiscard]] std::vector<std::pair<std::size_t, std::uint64_t>> KanaNumbers(
    const Counters& counters, const JapaneseDictionary& dictionary, ReadingCodesView codes, std::wstring_view reading);

// How a number of one part (1-9, 10, 100, 1000) is written in kanji.
[[nodiscard]] std::wstring SmallKanji(std::uint64_t value);

// Whether a word starts with a counter of the fixed list (じはん: 時半), as
// written.
[[nodiscard]] bool StartsWithCounter(std::wstring_view kana, std::wstring_view written);

}  // namespace tekito::japanese
