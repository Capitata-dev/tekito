#include "Japanese/Conversion/Counters.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>

namespace tekito::japanese {
namespace {

// The counters of packs without counter-ids.txt, and the ways each is
// written; with it, also these forms of them (米, ㌔, 箇月: the dictionary
// may not have every one).
struct Fixed {
    std::wstring_view kana;
    std::initializer_list<std::wstring_view> forms;
};
const Fixed kFixed[] = {
    {L"じかん", {L"時間"}}, {L"じ", {L"時"}}, {L"ふん", {L"分"}}, {L"ぷん", {L"分"}}, {L"びょう", {L"秒"}},
    {L"がつ", {L"月"}}, {L"かげつ", {L"ヶ月", L"か月", L"カ月", L"ヵ月", L"箇月", L"ケ月"}}, {L"ねん", {L"年"}},
    {L"にち", {L"日"}}, {L"しゅうかん", {L"週間"}}, {L"にん", {L"人"}}, {L"めい", {L"名"}},
    {L"こ", {L"個", L"箇", L"コ"}}, {L"かい", {L"回", L"階"}}, {L"えん", {L"円"}}, {L"てん", {L"点", L"店"}},
    {L"さい", {L"歳", L"才"}}, {L"きろ", {L"キロ", L"㌔"}}, {L"めーとる", {L"メートル", L"米"}},
    {L"せんち", {L"センチ"}}, {L"ぱーせんと", {L"パーセント", L"%", L"％"}}, {L"まい", {L"枚"}},
    {L"ほん", {L"本"}}, {L"ぼん", {L"本"}}, {L"ぽん", {L"本"}}, {L"さつ", {L"冊"}}, {L"だい", {L"台", L"代"}},
    {L"ばい", {L"倍"}}, {L"ぺーじ", {L"ページ", L"頁"}}, {L"ぱい", {L"杯"}}, {L"ど", {L"度"}},
};

const Fixed* FindFixed(std::wstring_view kana) {
    for (const auto& fixed : kFixed) {
        if (fixed.kana == kana) return &fixed;
    }
    return nullptr;
}

void AddForm(std::vector<std::wstring>& forms, std::wstring_view form) {
    if (std::find(forms.begin(), forms.end(), form) == forms.end()) forms.emplace_back(form);
}

// Whether a counter read starting with `first` is read after a digit read
// with っ: a k, s, t or p sound (いっこ, いっさい, いってん, いっぽん); with
// `kp`, a k or p sound only (ろっこ, ろっぽん; ろくさい).
bool ReadAfterSokuon(wchar_t first, bool kp) {
    constexpr std::wstring_view kK = L"かきくけこ";
    constexpr std::wstring_view kST = L"さしすせそたちつてと";
    constexpr std::wstring_view kP = L"ぱぴぷぺぽ";
    if (kK.find(first) != std::wstring_view::npos || kP.find(first) != std::wstring_view::npos) return true;
    return !kp && kST.find(first) != std::wstring_view::npos;
}

}  // namespace

namespace {

std::vector<std::uint16_t> ReadIds(const std::filesystem::path& file) {
    std::vector<std::uint16_t> ids;
    std::ifstream in(file, std::ios::binary);
    for (std::string line; in && std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        const auto id = std::strtoul(line.c_str(), nullptr, 10);
        if (id == 0 || id >= 1 << 16) continue;
        ids.push_back(static_cast<std::uint16_t>(id));
    }
    return ids;
}

std::vector<bool> Flags(const std::vector<std::uint16_t>& ids) {
    std::vector<bool> flags;
    for (const auto id : ids) {
        if (id >= flags.size()) flags.resize(static_cast<std::size_t>(id) + 1, false);
        flags[id] = true;
    }
    return flags;
}

}  // namespace

bool Counters::Load(const std::filesystem::path& counterFile, const std::filesystem::path& numberFile) {
    SetParts(ReadIds(counterFile), ReadIds(numberFile));
    return FromDictionary();
}

void Counters::SetParts(const std::vector<std::uint16_t>& counters, const std::vector<std::uint16_t>& numbers) {
    counters_ = Flags(counters);
    numbers_ = Flags(numbers);
    // Without numbers every word written so would count as one: none do.
    if (numbers_.empty()) counters_.clear();
}

bool Counters::Counts(const Read& read, std::wstring_view written, std::uint16_t part) const {
    if (std::find(read.forms.begin(), read.forms.end(), written) == read.forms.end()) return false;
    return read.fixed || IsNumber(part);
}

std::vector<Counters::Read> Counters::At(const JapaneseDictionary& dictionary, ReadingCodesView codes,
                                         std::wstring_view rest) const {
    std::vector<Read> found;
    if (!FromDictionary()) {
        for (const auto& fixed : kFixed) {
            if (!rest.starts_with(fixed.kana)) continue;
            Read read{fixed.kana.size(), {}, true};
            for (const auto form : fixed.forms) AddForm(read.forms, form);
            found.push_back(std::move(read));
        }
    } else {
        dictionary.CommonPrefixSearch(codes, [&](std::size_t length, std::uint32_t record) {
            if (length > rest.size()) return;
            const auto kana = rest.substr(0, length);
            const Fixed* fixed = FindFixed(kana);
            if (length < 2 && !fixed) return;
            Read read{length, {}, fixed != nullptr};
            dictionary.ForEachWord(record, [&](const DictionaryWord& word) {
                if (word.added != 0 || word.spellingCorrection || !IsCounter(word.left)) return;
                AddForm(read.forms, dictionary.Surface(word, kana));
            });
            if (read.forms.empty()) return;
            if (fixed) {
                for (const auto form : fixed->forms) AddForm(read.forms, form);
            }
            const auto same = std::find_if(found.begin(), found.end(), [&](const Read& other) { return other.length == length; });
            if (same == found.end()) {
                found.push_back(std::move(read));
            } else {
                for (const auto& form : read.forms) AddForm(same->forms, form);
            }
        });
    }
    std::sort(found.begin(), found.end(), [](const Read& a, const Read& b) { return a.length < b.length; });
    return found;
}

const Counters::Read* CountedNumber::CounterOf(std::size_t counterLength) const noexcept {
    for (const auto& counter : counters) {
        if (counter.length == counterLength) return &counter;
    }
    return nullptr;
}

std::vector<CountedNumber> CountedNumbers(const Counters& counters, const JapaneseDictionary& dictionary,
                                          ReadingCodesView codes, std::wstring_view reading) {
    enum class Sokuon { No, KSTP, KP };
    struct Digit {
        std::wstring_view kana;
        std::uint64_t value;
        // The counters it is read so before (empty: any); with a counter
        // list from the dictionary, a digit read with っ goes by the sound
        // the counter starts with instead.
        std::initializer_list<std::wstring_view> only;
        Sokuon sokuon{Sokuon::No};
    };
    static const Digit kDigits[] = {
        {L"いち", 1, {L"がつ", L"じかん", L"えん", L"まい", L"ぱーせんと", L"きろ", L"めーとる", L"せんち", L"ばい", L"ぺーじ"}},
        {L"に", 2, {}}, {L"さん", 3, {}}, {L"よん", 4, {}}, {L"よ", 4, {L"じ", L"にん", L"ねん"}},
        {L"し", 4, {L"がつ"}}, {L"ご", 5, {}}, {L"ろく", 6, {}}, {L"なな", 7, {}}, {L"しち", 7, {L"がつ", L"じ"}},
        {L"はち", 8, {}}, {L"きゅう", 9, {}}, {L"く", 9, {L"がつ", L"じ"}}, {L"じゅう", 10, {}},
        {L"ひゃく", 100, {}}, {L"せん", 1000, {}},
        {L"いっ", 1, {L"ぷん", L"こ", L"かい", L"さい", L"ぽん", L"ぱい", L"てん", L"しゅうかん", L"かげつ", L"ぱーせんと", L"きろ", L"せんち", L"ぺーじ"}, Sokuon::KSTP},
        {L"ろっ", 6, {L"ぷん", L"こ", L"かい", L"ぽん", L"ぱい", L"ぱーせんと", L"ぺーじ"}, Sokuon::KP},
        {L"はっ", 8, {L"ぷん", L"こ", L"かい", L"さい", L"ぽん", L"ぱい", L"てん", L"しゅうかん", L"かげつ", L"ぱーせんと", L"せんち", L"ぺーじ"}, Sokuon::KSTP},
        {L"じゅっ", 10, {L"ぷん", L"こ", L"かい", L"さい", L"ぽん", L"ぱい", L"てん", L"しゅうかん", L"かげつ", L"ぱーせんと", L"きろ", L"せんち", L"ぺーじ"}, Sokuon::KSTP},
    };
    std::vector<CountedNumber> found;
    for (const auto& digit : kDigits) {
        if (!reading.starts_with(digit.kana)) continue;
        const auto rest = reading.substr(digit.kana.size());
        CountedNumber counted{digit.kana.size(), digit.value, {}};
        for (auto& read : counters.At(dictionary, codes.substr(std::min(codes.size(), digit.kana.size())), rest)) {
            const auto kana = rest.substr(0, read.length);
            bool allowed = digit.only.size() == 0 ||
                           std::find(digit.only.begin(), digit.only.end(), kana) != digit.only.end();
            if (digit.sokuon != Sokuon::No && counters.FromDictionary()) {
                allowed = ReadAfterSokuon(kana.front(), digit.sokuon == Sokuon::KP);
            }
            if (allowed) counted.counters.push_back(std::move(read));
        }
        if (!counted.counters.empty()) found.push_back(std::move(counted));
    }
    return found;
}

std::vector<std::pair<std::size_t, std::uint64_t>> KanaNumbers(const Counters& counters, const JapaneseDictionary& dictionary,
                                                               ReadingCodesView codes, std::wstring_view reading) {
    struct Token {
        std::wstring_view kana;
        std::uint64_t value;
        int rank;  // 0 a digit, 1 十, 2 百, 3 千, 4 万, 8 億, 12 兆
    };
    // Digits as read before a unit too (いっ, ろっ, はっ: いっせん, ろっぴゃく).
    static constexpr Token kTokens[] = {
        {L"いち", 1, 0}, {L"いっ", 1, 0}, {L"に", 2, 0}, {L"さん", 3, 0}, {L"よん", 4, 0}, {L"よ", 4, 0},
        {L"ご", 5, 0}, {L"ろく", 6, 0}, {L"ろっ", 6, 0}, {L"なな", 7, 0}, {L"しち", 7, 0}, {L"はち", 8, 0},
        {L"はっ", 8, 0}, {L"きゅう", 9, 0}, {L"じゅう", 10, 1}, {L"じゅっ", 10, 1}, {L"ひゃく", 100, 2}, {L"びゃく", 100, 2},
        {L"ぴゃく", 100, 2}, {L"せん", 1000, 3}, {L"ぜん", 1000, 3}, {L"まん", 10000, 4}, {L"おく", 100000000, 8},
        {L"ちょう", 1000000000000, 12},
    };
    // Read with っ (さんじゅっ, にじゅういっ): only right before a counter
    // read so (ぷん, こ, かい: さんじゅっぷん is 30分).
    static constexpr std::wstring_view kAfterSokuon[] = {
        L"ぷん", L"こ", L"かい", L"さい", L"ぽん", L"ぱい", L"てん", L"しゅうかん", L"かげつ",
        L"ぱーせんと", L"きろ", L"せんち", L"ぺーじ", L"ぴき", L"ぱつ"};
    const auto counterAfterSokuon = [&](std::size_t at) {
        const auto rest = reading.substr(at);
        if (!counters.FromDictionary()) {
            return std::any_of(std::begin(kAfterSokuon), std::end(kAfterSokuon),
                               [&](std::wstring_view counter) { return rest.starts_with(counter); });
        }
        return !rest.empty() && ReadAfterSokuon(rest.front(), false) &&
               !counters.At(dictionary, codes.substr(std::min(codes.size(), at)), rest).empty();
    };
    std::vector<std::pair<std::size_t, std::uint64_t>> found;
    // `group`: the part below 万 so far; `rank`: the smallest unit in it;
    // `digit`: a digit read and not yet multiplied (0 none); `sokuon`: it
    // was read with っ and needs a unit after it; `big`: the last 万, 億 or 兆.
    const auto step = [&](auto&& self, std::size_t at, std::uint64_t total, std::uint64_t group, int rank,
                          std::uint64_t digit, bool sokuon, int big, int parts) -> void {
        if (parts >= 2 && (group > 0 || digit > 0 || total > 0) && (!sokuon || counterAfterSokuon(at))) {
            found.emplace_back(at, total + group + digit);
        }
        // Nothing follows じゅっ but its counter or 兆 (じゅっちょう).
        if (sokuon && digit == 0 && !reading.substr(at).starts_with(L"ちょう")) return;
        constexpr int kMostParts = 12;
        if (parts >= kMostParts) return;
        for (const auto& token : kTokens) {
            if (!reading.substr(at).starts_with(token.kana)) continue;
            const std::size_t next = at + token.kana.size();
            if (token.rank == 0) {
                // A digit: not after another digit; only units after a
                // ones digit (にじゅうご, not にじゅうごに).
                if (digit > 0 || rank == 0) continue;
                const bool withSokuon = token.kana.back() == L'っ';
                // よ only last, before a counter (よじかん).
                self(self, next, total, group, rank, token.value, withSokuon, big, parts + 1);
                continue;
            }
            if (token.rank < 4) {
                if (token.rank >= rank) continue;  // units only get smaller
                const std::uint64_t times = digit > 0 ? digit : 1;
                if (digit == 1 && !sokuon) continue;  // いちじゅう, いちひゃく are not read so
                // The unit as read after the digit: ひゃく, さんびゃく,
                // ろっぴゃく; せん, さんぜん, いっせん (not ごぜん: 午前).
                const wchar_t first = token.kana.front();
                bool read = true;
                if (first == L'ひ') read = !sokuon && digit != 3 && digit != 6 && digit != 8;
                if (first == L'び') read = !sokuon && digit == 3;
                if (first == L'ぴ') read = sokuon;
                if (first == L'せ') read = sokuon ? digit != 6 : digit != 3;
                if (first == L'ぜ') read = !sokuon && digit == 3;
                if (first == L'じ') read = !sokuon;
                if (!read) continue;
                self(self, next, total, group + times * token.value, token.rank, 0, token.kana.back() == L'っ', big, parts + 1);
                continue;
            }
            // 万, 億, 兆: a part before it, and each only once, larger first.
            // Only 兆 is read after っ (いっちょう, はっちょう, じゅっちょう).
            if ((sokuon && (token.rank != 12 || digit == 6)) || (group == 0 && digit == 0) || token.rank >= big) continue;
            self(self, next, total + (group + digit) * token.value, 0, 4, 0, false, token.rank, parts + 1);
        }
    };
    step(step, 0, 0, 0, 4, 0, false, 13, 0);
    return found;
}

std::wstring SmallKanji(std::uint64_t value) {
    constexpr std::wstring_view kDigits = L"〇一二三四五六七八九";
    if (value < 10) return std::wstring(1, kDigits[value]);
    if (value == 10) return L"十";
    if (value == 100) return L"百";
    if (value == 1000) return L"千";
    return {};
}

bool StartsWithCounter(std::wstring_view kana, std::wstring_view written) {
    for (std::size_t k = 1; k <= std::min<std::size_t>(kana.size(), 5); ++k) {
        const Fixed* fixed = FindFixed(kana.substr(0, k));
        if (!fixed) continue;
        for (std::size_t m = 1; m <= std::min<std::size_t>(written.size(), 5); ++m) {
            if (std::find(fixed->forms.begin(), fixed->forms.end(), written.substr(0, m)) != fixed->forms.end()) return true;
        }
    }
    return false;
}

}  // namespace tekito::japanese
