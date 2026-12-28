#include "Japanese/Dictionary/Meanings.h"

#include "Foundation/DataPacks.h"
#include "Japanese/Text/KanaText.h"

#include <algorithm>
#include <array>

namespace tekito::japanese {
namespace {

constexpr std::size_t kMaxSenses = 3;
constexpr std::size_t kMaxEnglishWord = 48;
constexpr std::size_t kMaxSenseChars = 90;
// Endings that make a dictionary form from an inflected stem: 会っ(た) ->
// 会う, 食べ(ました) -> 食べる, 高(かった) -> 高い.
constexpr std::array<wchar_t, 11> kEndings{L'う', L'く', L'ぐ', L'す', L'つ', L'ぬ', L'ぶ', L'む', L'る', L'い', L'だ'};

bool IsHiragana(wchar_t c) noexcept { return c >= 0x3041 && c <= 0x309F; }
bool IsKana(wchar_t c) noexcept { return IsHiragana(c) || (c >= 0x30A1 && c <= 0x30FF) || c == L'ー'; }

// Returns the valid dictionary-form endings when `dropped` was the first
// hiragana stripped right after `stem` (prevents cross-row false matches like
// 詰り -> 詰む while keeping 会った -> 会う, 行った -> 行く, 食べました -> 食べる).
std::vector<wchar_t> EndingsForDropped(wchar_t dropped, bool firstDrop) {
    if (!firstDrop) return {kEndings.begin(), kEndings.end()};
    switch (dropped) {
    case L'い': return {L'う', L'く', L'ぐ', L'い', L'る'};  // 書いた / 泳いだ / 高い / 会い
    case L'き': return {L'く', L'る'};
    case L'ぎ': return {L'ぐ', L'る'};
    case L'し': return {L'す', L'る'};
    case L'ち': return {L'つ', L'る'};
    case L'に': return {L'ぬ', L'る'};
    case L'び': return {L'ぶ', L'る'};
    case L'み': return {L'む', L'る'};
    case L'り': return {L'る'};
    case L'っ': return {L'う', L'く', L'つ', L'る'};  // 会った / 行った / 立った / 取った
    case L'ん': return {L'ぬ', L'ぶ', L'む'};
    case L'か': return {L'い', L'く'};  // 高かった / 書かない
    case L'く': return {L'い', L'く'};  // 高く
    case L'け': return {L'く', L'る'};
    case L'げ': return {L'ぐ', L'る'};
    case L'せ': return {L'す', L'る'};
    case L'て': return {L'つ', L'る'};
    case L'ね': return {L'ぬ', L'る'};
    case L'べ': return {L'ぶ', L'る'};
    case L'め': return {L'む', L'る'};
    case L'れ': return {L'る'};
    case L'わ': return {L'う'};
    case L'え': return {L'う', L'る'};
    case L'さ': return {L'す', L'い'};
    case L'た': return {L'つ', L'る'};
    case L'な': return {L'ぬ', L'だ'};
    case L'ば': return {L'ぶ'};
    case L'ま': return {L'む'};
    case L'ら': return {L'る'};
    default: return {L'る', L'い', L'だ'};
    }
}

// Removes dictionary-internal date tags like "[720年～]" and trims excess length
// so candidate popups stay concise and scannable while typing.
std::wstring PolishSense(std::wstring text) {
    for (std::size_t open = text.find(L'['); open != std::wstring::npos; open = text.find(L'[', open)) {
        const std::size_t close = text.find(L']', open + 1);
        if (close == std::wstring::npos) break;
        const std::wstring_view inside(text.data() + open + 1, close - open - 1);
        if (inside.find(L'年') != std::wstring_view::npos || inside.find(L"世紀") != std::wstring_view::npos) {
            text.erase(open, close - open + 1);
            continue;
        }
        open = close + 1;
    }
    while (!text.empty() && (text.back() == L' ' || text.back() == L'　')) text.pop_back();
    if (text.size() > kMaxSenseChars) {
        text.resize(kMaxSenseChars - 1);
        while (!text.empty() && (text.back() == L' ' || text.back() == L'、' || text.back() == L'。' ||
                                 text.back() == L',' || text.back() == L';')) {
            text.pop_back();
        }
        text.push_back(L'…');
    }
    return text;
}

// True for archaic or pure inflection-note senses that should be ranked after
// everyday definitions when a word has other senses.
bool IsSecondarySense(std::wstring_view sense) noexcept {
    if (sense.find(L"古用") != std::wstring_view::npos || sense.find(L"古語") != std::wstring_view::npos ||
        sense.find(L"廃語") != std::wstring_view::npos) {
        return true;
    }
    for (const std::wstring_view suffix :
         {L"の連用形。", L"の連用形", L"の未然形。", L"の未然形", L"の終止形。", L"の終止形",
          L"の連体形。", L"の連体形", L"の仮定形。", L"の仮定形", L"の命令形。", L"の命令形"}) {
        if (sense.ends_with(suffix)) return true;
    }
    return false;
}

bool IsLatinWord(std::wstring_view text) noexcept {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'\'' || c == L'-' || c == L' ';
    });
}

void TrimEnd(std::wstring& text) {
    while (!text.empty() && (text.back() == L' ' || text.back() == L'　' || text.back() == L'。')) text.pop_back();
}

void TrimFront(std::wstring& text) {
    std::size_t at = 0;
    while (at < text.size() && (text[at] == L' ' || text[at] == L'　' || text[at] == L'、')) ++at;
    text.erase(0, at);
}

// The ending of a pointer to another entry ("…を参照", "…参照のこと"), or
// npos: "参照すること" explains a word and is no pointer.
std::size_t ReferenceEnding(std::wstring_view text) {
    for (const std::wstring_view ending :
         {L"を参照のこと", L"を参照されたし", L"を参照", L"も参照", L"参照のこと", L"参照されたし", L"参照"}) {
        if (text.ends_with(ending)) return text.size() - ending.size();
    }
    return std::wstring_view::npos;
}

// A sense from the Japanese Wiktionary without what only points to another
// entry: a pointer in brackets at its end ("（詳細はX参照）") and a last
// sentence that only points ("…の一種。アオイガイを参照。") go. A sense
// that is nothing but a pointer ("「十代」を参照。", "おさがり 参照")
// comes back empty, with the entries it points to in `targets` ("なぜ又は
// なにゆえ", "「盛土（もりど）」および「もりつち」": each), and what it said
// before "詳細は" (鳥の名、詳細は「オオタカ」参照) in `before`.
std::wstring WithoutReference(std::wstring sense, std::vector<std::wstring>& targets, std::wstring& before) {
    targets.clear();
    before.clear();
    if (sense.find(L"参照") == std::wstring::npos) return sense;
    // Brackets that end in a pointer.
    for (std::size_t from = 0;;) {
        const std::size_t close = sense.find_first_of(L"）)", from);
        if (close == std::wstring::npos) break;
        // Its own opening bracket, past any pair inside it ("（「色 (仏教)」も参照）").
        std::size_t open = std::wstring::npos;
        for (std::size_t at = close, depth = 0; at-- > 0;) {
            if (sense[at] == L'）' || sense[at] == L')') {
                ++depth;
            } else if (sense[at] == L'（' || sense[at] == L'(') {
                if (depth == 0) {
                    open = at;
                    break;
                }
                --depth;
            }
        }
        if (open == std::wstring::npos) {
            from = close + 1;
            continue;
        }
        const std::wstring_view inside = std::wstring_view(sense).substr(open + 1, close - open - 1);
        if (ReferenceEnding(inside) == std::wstring_view::npos) {
            from = close + 1;
        } else {
            sense.erase(open, close - open + 1);
            // "…語。（詳細はX参照）。": one full stop, not two.
            if (open > 0 && open < sense.size() && sense[open - 1] == L'。' && sense[open] == L'。') sense.erase(open, 1);
            from = open;
        }
    }
    std::wstring trimmed = sense;
    TrimEnd(trimmed);
    const std::size_t ending = ReferenceEnding(trimmed);
    if (ending == std::wstring::npos) return sense;
    sense = std::move(trimmed);
    const std::size_t stop = sense.rfind(L'。', ending);
    if (stop != std::wstring::npos) return sense.substr(0, stop + 1);
    // Nothing but a pointer: the entries it names.
    std::wstring named = sense.substr(0, ending);
    for (const std::wstring_view lead : {L"詳細は", L"詳しくは"}) {
        if (const auto at = named.find(lead); at != std::wstring::npos) {
            before = named.substr(0, at);
            TrimEnd(before);
            while (!before.empty() && before.back() == L'、') before.pop_back();
            named.erase(0, at + lead.size());
        }
    }
    std::vector<std::wstring> names;
    if (named.find(L'「') != std::wstring::npos) {
        // Each 「…」 is one.
        for (std::size_t at = 0; (at = named.find(L'「', at)) != std::wstring::npos;) {
            const std::size_t end = named.find(L'」', at);
            if (end == std::wstring::npos) break;
            names.push_back(named.substr(at + 1, end - at - 1));
            at = end + 1;
        }
    } else {
        // Without brackets: a note in brackets before it ("(名詞) みっか")
        // goes, and 又は, および and 、 part the names.
        if (!named.empty() && (named.front() == L'(' || named.front() == L'（')) {
            const std::size_t end = named.find_first_of(L")）");
            if (end != std::wstring::npos) named.erase(0, end + 1);
        }
        std::size_t start = 0;
        std::size_t at = 0;
        while (at < named.size()) {
            std::size_t width = 0;
            for (const std::wstring_view part : {L"又は", L"または", L"および", L"、"}) {
                if (named.compare(at, part.size(), part) == 0) width = part.size();
            }
            if (width == 0) {
                ++at;
                continue;
            }
            names.push_back(named.substr(start, at - start));
            at += width;
            start = at;
        }
        names.push_back(named.substr(start));
    }
    for (auto& name : names) {
        // "盛土（もりど）": the word, without its reading.
        if (const auto at = name.find_first_of(L"（("); at != std::wstring::npos && at > 0) name.erase(at);
        TrimFront(name);
        TrimEnd(name);
        if (!name.empty()) targets.push_back(std::move(name));
    }
    return {};
}

}  // namespace

bool MeaningDictionary::Open(const std::filesystem::path& dataRoot) noexcept {
    {
        std::lock_guard lock(cacheMutex_);
        cache_.clear();
        cacheLru_.clear();
    }
    slang_.Open(FindDataPack(dataRoot, L"japanese-slang") / L"meanings.tsv");
    wiktionary_.Open(FindDataPack(dataRoot, L"japanese-wiktionary") / L"meanings.tsv");
    wordnet_.Open(FindDataPack(dataRoot, L"japanese-wordnet") / L"meanings.tsv");
    english_.Open(FindDataPack(dataRoot, L"dictionary-display") / L"entries.tsv");
    englishInJapanese_.Open(FindDataPack(dataRoot, L"english-meanings-ja") / L"meanings.tsv");
    japaneseInEnglish_.Open(FindDataPack(dataRoot, L"japanese-meanings-en") / L"meanings.tsv");
    forms_.Open(FindDataPack(dataRoot, L"english-forms") / L"forms.tsv");
    return IsOpen();
}

std::optional<Meaning> MeaningDictionary::Lookup(std::wstring_view text, std::wstring_view reading,
                                                 MeaningLanguage language) const {
    if (text.empty()) return std::nullopt;
    try {
        std::wstring cacheKey;
        cacheKey.reserve(text.size() + reading.size() + 3);
        cacheKey.push_back(static_cast<wchar_t>(L'0' + static_cast<int>(language)));
        cacheKey.push_back(L'\x1F');
        cacheKey.append(text);
        cacheKey.push_back(L'\x1F');
        cacheKey.append(reading);
        {
            std::lock_guard lock(cacheMutex_);
            if (const auto it = cache_.find(cacheKey); it != cache_.end()) {
                cacheLru_.splice(cacheLru_.begin(), cacheLru_, it->second.lruIt);
                return it->second.meaning;
            }
        }

        auto storeCache = [&](std::optional<Meaning> result) -> std::optional<Meaning> {
            constexpr std::size_t kMaxCacheEntries = 1024;
            std::lock_guard lock(cacheMutex_);
            if (const auto it = cache_.find(cacheKey); it != cache_.end()) {
                cacheLru_.splice(cacheLru_.begin(), cacheLru_, it->second.lruIt);
                return result;
            }
            if (cache_.size() >= kMaxCacheEntries && !cacheLru_.empty()) {
                cache_.erase(cacheLru_.back());
                cacheLru_.pop_back();
            }
            cacheLru_.push_front(cacheKey);
            cache_.emplace(std::move(cacheKey), CacheEntry{result, cacheLru_.begin()});
            return result;
        };

        if (IsLatinWord(text)) {
            // Single Latin letters ("a", "i", "x", "s") produce noisy unit /
            // abbreviation / slang popups while typing the first letter of a word.
            const std::size_t letters = static_cast<std::size_t>(
                std::count_if(text.begin(), text.end(), [](wchar_t c) { return c != L' '; }));
            if (letters < 2) return std::nullopt;
            if (text.size() > kMaxEnglishWord) return storeCache(Latin(text, language));
            std::wstring lower(text);
            for (wchar_t& c : lower) c = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
            const auto forms = FormsOf(lower);
            if (auto meaning = Latin(text, language)) {
                // A word of its own that is also an irregular form (gone,
                // best): its meaning, with the form too. Regular endings are
                // not looked at here (evening is no form of even).
                if (forms_.IsOpen()) {
                    forms_.ForEachRow(ToUtf8(lower), [&](const std::vector<std::string_view>& fields) {
                        if (fields.size() < 3 || fields[1].empty()) return true;
                        meaning->base = FromUtf8(fields[1]);
                        meaning->form = FromUtf8(fields[2]);
                        return false;
                    });
                }
                return storeCache(std::move(meaning));
            }
            // Another form of a word (went, called, players): that word's
            // meaning, with the form.
            for (const auto& [base, form] : forms) {
                if (auto meaning = Latin(base, language)) {
                    meaning->headword = std::wstring(text);
                    meaning->base = base;
                    meaning->form = form;
                    return storeCache(std::move(meaning));
                }
            }
            return storeCache(std::nullopt);
        }
        // Single kana characters ("あ", "か", "は", "イ") are particles or
        // in-progress typing rather than dictionary lookups; keep single kanji
        // ("橋", "箸", "端") so homophone disambiguation still works.
        if (text.size() == 1 && IsKana(text[0])) return std::nullopt;
        const std::wstring hiragana = ToHiragana(reading);
        if (language == MeaningLanguage::English) {
            // Keep English UI consistent: never fall back to Japanese-language
            // glosses when no English entry exists.
            return storeCache(Japanese(japaneseInEnglish_, text, hiragana));
        }
        for (const SortedTsv* source : {&slang_, &wiktionary_, &wordnet_}) {
            if (auto meaning = Japanese(*source, text, hiragana)) return storeCache(std::move(meaning));
        }
        return storeCache(std::nullopt);
    } catch (...) {
    }
    return std::nullopt;
}

std::optional<Meaning> MeaningDictionary::Japanese(const SortedTsv& source, std::wstring_view text,
                                                   std::wstring_view reading) const {
    if (!source.IsOpen()) return std::nullopt;
    // The senses of `word`: with `strict`, only from a row for exactly
    // `wordReading`; otherwise from that row if there is one, else the row
    // that names no reading, else the first. A row that only points
    // elsewhere, to nothing there, gives way to the next (何故: "なぜ又は
    // なにゆえ 参照", then なにゆえ's row).
    const auto find = [&](std::wstring_view word, std::wstring_view wordReading,
                          bool strict) -> std::optional<Meaning> {
        if (strict && wordReading.empty()) return std::nullopt;
        const std::string wanted = ToUtf8(wordReading);
        std::vector<std::pair<int, std::vector<std::string_view>>> rows;
        source.ForEachRow(ToUtf8(word), [&](const std::vector<std::string_view>& fields) {
            if (fields.size() < 3) return true;
            const int r = !wanted.empty() && fields[1] == wanted ? 0 : fields[1].empty() ? 1 : 2;
            if (!strict || r == 0) rows.emplace_back(r, fields);
            return true;
        });
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [rank, chosen] : rows) {
            if (auto meaning = Senses(source, word, chosen)) return meaning;
        }
        return std::nullopt;
    };

    // The candidate as it is, then shorter stems of it with the endings of
    // dictionary forms: 会った -> 会っ, 会 (+う) ; 私の -> 私. Only while a
    // stem keeps a character that is not hiragana: kana alone is too
    // ambiguous to cut (はしった is not はし).
    for (const bool strict : {true, false}) {
        if (strict && reading.empty()) continue;
        if (auto meaning = find(text, reading, strict)) return meaning;
        std::wstring stem(text);
        std::wstring stemReading(reading);
        std::size_t droppedCount = 0;
        while (stem.size() > 1 && IsHiragana(stem.back())) {
            const wchar_t dropped = stem.back();
            stem.pop_back();
            ++droppedCount;
            if (!stemReading.empty() && stemReading.back() == dropped) stemReading.pop_back(); else stemReading.clear();
            if (strict && stemReading.empty()) break;
            if (std::all_of(stem.begin(), stem.end(), IsHiragana)) break;
            for (const wchar_t ending : EndingsForDropped(dropped, droppedCount == 1)) {
                const std::wstring form = stem + ending;
                const std::wstring formReading = stemReading.empty() ? std::wstring{} : stemReading + ending;
                if (auto meaning = find(form, formReading, strict)) return meaning;
            }
            if (auto meaning = find(stem, stemReading, strict)) return meaning;
        }
    }
    return std::nullopt;
}

// The senses of one row of `source` for `word`, pointers left out or
// followed one step.
std::optional<Meaning> MeaningDictionary::Senses(const SortedTsv& source, std::wstring_view word,
                                                 const std::vector<std::string_view>& row) const {
    Meaning meaning{std::wstring(word), {}};
    std::vector<std::wstring> primary;
    std::vector<std::wstring> secondary;
    const auto add = [&](std::wstring sense) {
        sense = PolishSense(std::move(sense));
        if (sense.empty()) return;
        auto& bucket = IsSecondarySense(sense) ? secondary : primary;
        if (std::find(primary.begin(), primary.end(), sense) == primary.end() &&
            std::find(secondary.begin(), secondary.end(), sense) == secondary.end()) {
            bucket.push_back(std::move(sense));
        }
    };
    // A sense that only points to other entries ("「十代」を参照。") is
    // their senses, one step: a pointer there is not followed.
    std::vector<std::wstring> pointed;
    std::wstring fallback;
    std::vector<std::wstring> targets;
    std::wstring before;
    for (std::size_t i = 2; i < row.size(); ++i) {
        if (row[i].empty()) continue;
        std::wstring sense = WithoutReference(FromUtf8(row[i]), targets, before);
        if (!sense.empty()) {
            add(std::move(sense));
            continue;
        }
        for (auto& target : targets) {
            if (target != word) pointed.push_back(std::move(target));
        }
        if (fallback.empty()) fallback = before;
    }
    for (const auto& name : pointed) {
        // The row that names no reading, else the first.
        std::vector<std::string_view> other;
        source.ForEachRow(ToUtf8(name), [&](const std::vector<std::string_view>& fields) {
            if (fields.size() < 3) return true;
            if (other.empty() || fields[1].empty()) other = fields;
            return !fields[1].empty();
        });
        for (std::size_t i = 2; i < other.size(); ++i) {
            if (!other[i].empty()) add(WithoutReference(FromUtf8(other[i]), targets, before));
        }
    }
    if (primary.empty() && secondary.empty()) add(std::move(fallback));
    for (auto& s : primary) {
        if (meaning.senses.size() < kMaxSenses) meaning.senses.push_back(std::move(s));
    }
    for (auto& s : secondary) {
        if (meaning.senses.size() < kMaxSenses) meaning.senses.push_back(std::move(s));
    }
    if (meaning.senses.empty()) return std::nullopt;
    return meaning;
}

std::optional<Meaning> MeaningDictionary::Latin(std::wstring_view word, MeaningLanguage language) const {
    if (language == MeaningLanguage::Japanese && word.size() <= kMaxEnglishWord) {
        std::wstring lower(word);
        for (wchar_t& c : lower) c = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
        if (auto meaning = Japanese(englishInJapanese_, lower, {})) return meaning;
    }
    return English(word);
}

std::vector<std::string> MeaningDictionary::PartsOfSpeech(std::wstring_view word) const {
    // english-forms: the word's row with no base, "parts:noun verb".
    std::vector<std::string> parts;
    if (!forms_.IsOpen()) return parts;
    forms_.ForEachRow(ToUtf8(word), [&](const std::vector<std::string_view>& fields) {
        if (fields.size() < 3 || !fields[1].empty() || !fields[2].starts_with("parts:")) return true;
        std::string_view names = fields[2].substr(6);
        while (!names.empty()) {
            const std::size_t space = names.find(' ');
            parts.emplace_back(names.substr(0, space));
            if (space == std::string_view::npos) break;
            names.remove_prefix(space + 1);
        }
        return false;
    });
    return parts;
}

std::vector<std::pair<std::wstring, std::wstring>> MeaningDictionary::FormsOf(std::wstring_view lower) const {
    std::vector<std::pair<std::wstring, std::wstring>> forms;
    if (forms_.IsOpen()) {
        forms_.ForEachRow(ToUtf8(lower), [&](const std::vector<std::string_view>& fields) {
            if (fields.size() >= 3 && !fields[1].empty()) forms.emplace_back(FromUtf8(fields[1]), FromUtf8(fields[2]));
            return true;
        });
    }
    if (!forms.empty() || lower.size() < 4) return forms;
    const std::wstring word(lower);
    const auto ends = [&](std::wstring_view end) { return word.size() > end.size() + 1 && word.ends_with(end); };
    const auto cut = [&](std::size_t n) { return word.substr(0, word.size() - n); };
    // A doubled last consonant (running, bigger, stopped): one of it.
    const auto undoubled = [&](std::size_t n) {
        const std::wstring stem = cut(n);
        return stem.size() >= 3 && stem.back() == stem[stem.size() - 2] ? stem.substr(0, stem.size() - 1) : std::wstring{};
    };
    // The word's parts of speech; one the dictionary does not have is taken
    // as any (the Japanese meanings name none).
    const auto is = [&](const std::wstring& base, std::initializer_list<std::string_view> wanted) {
        const auto parts = PartsOfSpeech(base);
        if (parts.empty()) return true;
        return std::any_of(parts.begin(), parts.end(), [&](const std::string& part) {
            return std::find(wanted.begin(), wanted.end(), part) != wanted.end();
        });
    };
    const auto add = [&](const std::wstring& base, std::wstring_view form) {
        if (base.size() < 2) return;
        if (std::any_of(forms.begin(), forms.end(), [&](const auto& f) { return f.first == base; })) return;
        forms.emplace_back(base, std::wstring(form));
    };
    if (ends(L"s") && !ends(L"ss")) {
        std::vector<std::wstring> bases;
        if (ends(L"ies")) bases.push_back(cut(3) + L"y");
        if (ends(L"es")) bases.push_back(cut(2));
        bases.push_back(cut(1));
        for (const auto& base : bases) {
            const bool noun = is(base, {"noun"});
            const bool verb = is(base, {"verb"});
            if (!noun && !verb) continue;
            const auto parts = PartsOfSpeech(base);
            const bool both = parts.empty() || (std::find(parts.begin(), parts.end(), "noun") != parts.end() &&
                                                std::find(parts.begin(), parts.end(), "verb") != parts.end());
            add(base, both ? L"plural+third-person" : noun ? L"plural" : L"third-person");
        }
    }
    if (ends(L"ed")) {
        for (const auto& base : {ends(L"ied") ? cut(3) + L"y" : std::wstring{}, cut(2), cut(1), undoubled(2)}) {
            if (!base.empty() && is(base, {"verb"})) add(base, L"past+past-participle");
        }
    }
    if (ends(L"ing")) {
        for (const auto& base : {cut(3), cut(3) + L"e", undoubled(3)}) {
            if (!base.empty() && is(base, {"verb"})) add(base, L"present-participle");
        }
    }
    for (const auto& [end, form] : {std::pair{std::wstring_view(L"er"), std::wstring_view(L"comparative")},
                                    std::pair{std::wstring_view(L"est"), std::wstring_view(L"superlative")}}) {
        if (!ends(end)) continue;
        const std::size_t n = end.size();
        for (const auto& base : {ends(std::wstring(L"i") + std::wstring(end)) ? cut(n + 1) + L"y" : std::wstring{}, cut(n),
                                 cut(n - 1), undoubled(n)}) {
            if (!base.empty() && is(base, {"adj", "adv"})) add(base, form);
        }
    }
    return forms;
}

std::optional<Meaning> MeaningDictionary::English(std::wstring_view word) const {
    if (!english_.IsOpen() || word.size() > kMaxEnglishWord) return std::nullopt;
    std::string key = "external:";
    for (const wchar_t c : word) key.push_back(static_cast<char>(c >= L'A' && c <= L'Z' ? c - L'A' + L'a' : c));
    std::optional<Meaning> meaning;
    // entries.tsv: key, word, pronunciation, part of speech, senses joined
    // with " / ", example.
    english_.ForEachRow(key, [&](const std::vector<std::string_view>& fields) {
        if (fields.size() < 5 || fields[4].empty()) return true;
        meaning = Meaning{FromUtf8(fields[1]), {}};
        std::string_view senses = fields[4];
        while (!senses.empty() && meaning->senses.size() < kMaxSenses) {
            const std::size_t split = senses.find(" / ");
            meaning->senses.push_back(FromUtf8(senses.substr(0, split)));
            if (split == std::string_view::npos) break;
            senses.remove_prefix(split + 3);
        }
        return false;
    });
    return meaning;
}

}  // namespace tekito::japanese
