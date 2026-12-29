#pragma once

#include "Foundation/MappedFile.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace tekito::japanese {

using ReadingCodes = std::basic_string<std::uint8_t>;
using ReadingCodesView = std::basic_string_view<std::uint8_t>;

struct DictionaryWord {
    enum class Surface : std::uint8_t { Pool, Reading, Katakana };

    std::uint16_t left{0};
    std::uint16_t right{0};
    std::uint16_t cost{0};
    Surface surface{Surface::Reading};
    // Mozc marks some entries as spelling corrections: offer them, never
    // choose them on their own.
    bool spellingCorrection{false};
    // Which added words it is one of (JapaneseDictionary::AddWords): 0 for
    // the dictionary's own, then 1 for the first file added, and so on.
    std::uint8_t added{0};
    // A set phrase (四字熟語, 慣用句, ことわざ), as written.
    bool setPhrase{false};
    std::uint32_t surfaceOffset{0};
};

// The japanese-core dictionary (ja-dict-v1, see scripts/ja/build-japanese-packs.py),
// mapped read-only. Every read checks its bounds, so a damaged file gives
// fewer words, never a crash.
class JapaneseDictionary final {
public:
    bool Open(const std::filesystem::path& file) noexcept;
    // More words, in a file of the same format and reading codes (a pack
    // of its own, as japanese-wikimedia): looked up with these as one
    // dictionary. Each file added comes after the ones before it: its
    // records are numbered after theirs.
    bool AddWords(const std::filesystem::path& file);
    [[nodiscard]] bool IsOpen() const noexcept { return keyCount_ != 0; }
    [[nodiscard]] bool HasAddedWords() const noexcept { return added_ != nullptr; }
    [[nodiscard]] std::uint32_t KeyCount() const noexcept {
        return keyCount_ + (added_ ? added_->KeyCount() : 0);
    }
    // The part of speech of a character no word covers.
    [[nodiscard]] std::uint16_t UnknownId() const noexcept { return unknownId_; }

    // A character the dictionary never uses becomes 0, which no key contains.
    [[nodiscard]] ReadingCodes Encode(std::wstring_view reading) const;
    void EncodeInto(std::wstring_view reading, ReadingCodes& out) const;
    // Whether no two characters have the same code: a key's record then
    // names the one reading it is for.
    [[nodiscard]] bool OneCodeEachCharacter() const noexcept { return oneCodeEach_; }

    // Pre-narrowed prefix state across this file and its added files, for
    // repeated common-prefix searches that share a fixed leading prefix.
    struct PrefixCursor {
        static constexpr std::size_t kMaxDicts = 16;
        std::uint32_t lo[kMaxDicts]{};
        std::uint32_t hi[kMaxDicts]{};
        std::uint8_t dictCount{0};
        std::uint8_t prefixLen{0};
        bool hasLonger{false};
    };

    // For each key that is a prefix of `codes`, shortest first:
    // found(length, record).
    template <typename Found>
    void CommonPrefixSearch(ReadingCodesView codes, Found&& found) const;
    // Like CommonPrefixSearch, also passing a callback `visitWords(cb)` that
    // visits the key's words cheapest first across this file and every added
    // file without looking the key up again in the added files.
    template <typename Found>
    void ForEachCommonPrefix(ReadingCodesView codes, Found&& found) const {
        ForEachCommonPrefix(codes, 1, std::forward<Found>(found));
    }
    template <typename Found>
    void ForEachCommonPrefix(ReadingCodesView codes, std::size_t minLength, Found&& found) const;
    // Narrows `prefix` across this file and every added file once, recording
    // only ranges that contain keys strictly longer than `prefix`.
    [[nodiscard]] PrefixCursor NarrowPrefix(ReadingCodesView prefix) const;
    // Continues ForEachCommonPrefix from a pre-narrowed PrefixCursor on
    // `fullCodes` (whose first `cursor.prefixLen` bytes equal `prefix`),
    // visiting only matches with `length >= minLength` (and `> cursor.prefixLen`).
    template <typename Found>
    void ForEachCommonPrefixFrom(const PrefixCursor& cursor, ReadingCodesView fullCodes, std::size_t minLength,
                                 Found&& found) const;
    // Base-dictionary-only variants (skipping addedChain_): used for high-fanout
    // typo-corrected probes while clean input still searches all loaded packs.
    template <typename Found>
    void ForEachCommonPrefixBase(ReadingCodesView codes, std::size_t minLength, Found&& found) const;
    [[nodiscard]] PrefixCursor NarrowPrefixBase(ReadingCodesView prefix) const;
    template <typename Found>
    void ForEachCommonPrefixBaseFrom(const PrefixCursor& cursor, ReadingCodesView fullCodes, std::size_t minLength,
                                     Found&& found) const;
    [[nodiscard]] std::optional<std::uint32_t> Find(ReadingCodesView codes) const;
    // Whether any key in this file or any added file starts with `codes` and is
    // strictly longer than `codes`.
    [[nodiscard]] bool HasLongerPrefix(ReadingCodesView codes) const;
    // The records whose key starts with `codes`, in key order, as ranges
    // [first, end): this file's, then each added file's.
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> PrefixRanges(ReadingCodesView codes) const;
    // A record's key as text.
    [[nodiscard]] std::wstring KeyText(std::uint32_t record) const;
    // The words of a record, cheapest first, the added words of its key
    // among them; word(const DictionaryWord&) returns nothing, or false to
    // stop.
    template <typename Visit>
    void ForEachWord(std::uint32_t record, Visit&& word) const;
    // Only the words the record holds, for going through every record once.
    template <typename Visit>
    void ForEachStoredWord(std::uint32_t record, Visit&& word) const;
    [[nodiscard]] std::wstring Surface(const DictionaryWord& word, std::wstring_view reading) const;
    // A pooled surface read in place (0 and 0 for the others): its length,
    // and its character at `i`.
    [[nodiscard]] std::size_t PoolSurfaceLength(const DictionaryWord& word) const noexcept;
    [[nodiscard]] wchar_t PoolSurfaceChar(const DictionaryWord& word, std::size_t i) const noexcept;

private:
    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> PrefixRange(ReadingCodesView codes) const;
    template <typename Found>
    void SearchKeys(ReadingCodesView codes, Found&& found, std::size_t minLength = 1) const;
    template <typename Found>
    void SearchKeysFrom(std::uint32_t lo, std::uint32_t hi, std::size_t startDepth, ReadingCodesView codes,
                        std::size_t minLength, Found&& found) const;
    [[nodiscard]] std::optional<std::uint32_t> FindKey(ReadingCodesView codes) const;
    // The words of one of this file's records; false if word() stopped.
    template <typename Visit>
    bool VisitWords(std::uint32_t record, Visit&& word) const;
    [[nodiscard]] std::uint32_t RecordOffset(std::uint32_t record) const noexcept;
    // The key of a record, or an empty view if the record is out of bounds.
    [[nodiscard]] ReadingCodesView Key(std::uint32_t record) const noexcept;

    template <typename T>
    static T Read(const std::uint8_t* p) noexcept {
        T value;
        std::memcpy(&value, p, sizeof(T));
        return value;
    }

    MappedFile file_;
    std::uint32_t keyCount_{0};
    std::uint16_t unknownId_{0};
    const std::uint8_t* reverse_{nullptr};
    const std::uint8_t* chars_{nullptr};
    std::uint32_t charCount_{0};
    const std::uint8_t* index_{nullptr};
    const std::uint8_t* records_{nullptr};
    std::uint32_t recordsSize_{0};
    const std::uint8_t* surfaces_{nullptr};
    std::uint32_t surfaceUnits_{0};
    // The words added after this file's (AddWords), and which they are.
    // `addedChain_` holds only heap-allocated `added_` children (never `this`),
    // so moving a JapaneseDictionary keeps every pointer valid.
    std::unique_ptr<JapaneseDictionary> added_;
    std::uint8_t depth_{0};
    struct ChainEntry {
        const JapaneseDictionary* dict;
        std::uint32_t recordBase;
    };
    void RebuildChain();
    std::vector<ChainEntry> addedChain_;
    // The keys starting with each code, and with each two codes, as ranges
    // [first, end): a search starts from them, not from all the keys (the
    // widest searches, a read of the file at each step). Made on opening
    // (MakeStartRanges); empty when the keys are not in order, and the
    // search then narrows them from all the keys.
    void MakeStartRanges();
    std::vector<std::pair<std::uint32_t, std::uint32_t>> firstRanges_;
    // Direct O(1) depth-2 lookup: secondFlat_[c0 * charStride_ + c1] = [first, end).
    std::uint32_t charStride_{0};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> secondFlat_;
    bool oneCodeEach_{false};
};

template <typename Found>
void JapaneseDictionary::CommonPrefixSearch(ReadingCodesView codes, Found&& found) const {
    if (addedChain_.empty()) {
        SearchKeys(codes, found);
        return;
    }
    struct Hit {
        std::uint8_t length;
        std::uint8_t dictIndex;  // 0 = this, >= 1 = addedChain_[dictIndex - 1]
        std::uint32_t localRecord;
    };
    std::array<Hit, 512> hits;
    std::size_t hitCount = 0;
    SearchKeys(codes, [&](std::size_t length, std::uint32_t localRecord) {
        if (hitCount < hits.size() && length <= 255) {
            hits[hitCount++] = {static_cast<std::uint8_t>(length), 0, localRecord};
        }
    });
    for (std::size_t ai = 0; ai < addedChain_.size(); ++ai) {
        addedChain_[ai].dict->SearchKeys(codes, [&](std::size_t length, std::uint32_t localRecord) {
            if (hitCount < hits.size() && length <= 255) {
                hits[hitCount++] = {static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(ai + 1), localRecord};
            }
        });
    }
    if (hitCount == 0) return;
    std::sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(hitCount), [](const Hit& a, const Hit& b) {
        return a.length != b.length ? a.length < b.length : a.dictIndex < b.dictIndex;
    });
    std::uint8_t lastLength = 0;
    for (std::size_t i = 0; i < hitCount; ++i) {
        if (hits[i].length == lastLength) continue;
        lastLength = hits[i].length;
        const std::uint32_t base = hits[i].dictIndex == 0 ? 0 : addedChain_[hits[i].dictIndex - 1].recordBase;
        found(static_cast<std::size_t>(hits[i].length), base + hits[i].localRecord);
    }
}

template <typename Found>
void JapaneseDictionary::ForEachCommonPrefix(ReadingCodesView codes, std::size_t minLength, Found&& found) const {
    if (addedChain_.empty()) {
        SearchKeys(codes, [&](std::size_t length, std::uint32_t record) {
            found(length, record, [&](auto&& visit) { (void)VisitWords(record, visit); });
        }, minLength);
        return;
    }
    struct Hit {
        std::uint8_t length;
        std::uint8_t dictIndex;  // 0 = this, >= 1 = addedChain_[dictIndex - 1]
        std::uint32_t localRecord;
    };
    std::array<Hit, 512> hits;
    std::size_t hitCount = 0;
    SearchKeys(codes, [&](std::size_t length, std::uint32_t localRecord) {
        if (hitCount < hits.size() && length <= 255) {
            hits[hitCount++] = {static_cast<std::uint8_t>(length), 0, localRecord};
        }
    }, minLength);
    for (std::size_t ai = 0; ai < addedChain_.size(); ++ai) {
        addedChain_[ai].dict->SearchKeys(codes, [&](std::size_t length, std::uint32_t localRecord) {
            if (hitCount < hits.size() && length <= 255) {
                hits[hitCount++] = {static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(ai + 1), localRecord};
            }
        }, minLength);
    }
    if (hitCount == 0) return;
    if (hitCount > 1) {
        std::sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(hitCount), [](const Hit& a, const Hit& b) {
            return a.length != b.length ? a.length < b.length : a.dictIndex < b.dictIndex;
        });
    }
    const auto dictOf = [&](std::uint8_t idx) -> const JapaneseDictionary* {
        return idx == 0 ? this : addedChain_[idx - 1].dict;
    };
    std::array<DictionaryWord, 64> stackMerged;
    std::vector<DictionaryWord> heapMerged;
    for (std::size_t g = 0; g < hitCount;) {
        std::size_t end = g + 1;
        while (end < hitCount && hits[end].length == hits[g].length) ++end;
        const std::size_t length = hits[g].length;
        const std::uint32_t base = hits[g].dictIndex == 0 ? 0 : addedChain_[hits[g].dictIndex - 1].recordBase;
        const std::uint32_t record = base + hits[g].localRecord;
        if (end - g == 1) {
            const JapaneseDictionary* dict = dictOf(hits[g].dictIndex);
            const std::uint32_t localRecord = hits[g].localRecord;
            found(length, record, [&](auto&& visit) { (void)dict->VisitWords(localRecord, visit); });
        } else {
            found(length, record, [&](auto&& visit) {
                std::size_t count = 0;
                bool overflow = false;
                for (std::size_t j = g; j < end; ++j) {
                    dictOf(hits[j].dictIndex)->VisitWords(hits[j].localRecord, [&](const DictionaryWord& w) {
                        if (!overflow) {
                            if (count < stackMerged.size()) {
                                stackMerged[count++] = w;
                            } else {
                                heapMerged.assign(stackMerged.begin(), stackMerged.end());
                                heapMerged.push_back(w);
                                overflow = true;
                            }
                        } else {
                            heapMerged.push_back(w);
                        }
                    });
                }
                DictionaryWord* data = overflow ? heapMerged.data() : stackMerged.data();
                const std::size_t total = overflow ? heapMerged.size() : count;
                std::stable_sort(data, data + total,
                                 [](const DictionaryWord& a, const DictionaryWord& b) { return a.cost < b.cost; });
                for (std::size_t idx = 0; idx < total; ++idx) {
                    if constexpr (std::is_same_v<decltype(visit(data[idx])), bool>) {
                        if (!visit(data[idx])) return;
                    } else {
                        visit(data[idx]);
                    }
                }
            });
        }
        g = end;
    }
}

template <typename Found>
void JapaneseDictionary::ForEachCommonPrefixFrom(const PrefixCursor& cursor, ReadingCodesView fullCodes,
                                                 std::size_t minLength, Found&& found) const {
    if (!cursor.hasLonger) return;
    if (cursor.dictCount == 0) {
        ForEachCommonPrefix(fullCodes, minLength, std::forward<Found>(found));
        return;
    }
    const std::size_t effectiveMin = std::max<std::size_t>(minLength, static_cast<std::size_t>(cursor.prefixLen) + 1);
    if (addedChain_.empty()) {
        if (cursor.lo[0] < cursor.hi[0]) {
            SearchKeysFrom(cursor.lo[0], cursor.hi[0], cursor.prefixLen, fullCodes, effectiveMin,
                           [&](std::size_t length, std::uint32_t record) {
                found(length, record, [&](auto&& visit) { (void)VisitWords(record, visit); });
            });
        }
        return;
    }
    struct Hit {
        std::uint8_t length;
        std::uint8_t dictIndex;
        std::uint32_t localRecord;
    };
    std::array<Hit, 512> hits;
    std::size_t hitCount = 0;
    if (cursor.lo[0] < cursor.hi[0]) {
        SearchKeysFrom(cursor.lo[0], cursor.hi[0], cursor.prefixLen, fullCodes, effectiveMin,
                       [&](std::size_t length, std::uint32_t localRecord) {
            if (hitCount < hits.size() && length <= 255) {
                hits[hitCount++] = {static_cast<std::uint8_t>(length), 0, localRecord};
            }
        });
    }
    for (std::size_t ai = 0; ai < addedChain_.size(); ++ai) {
        const std::size_t d = ai + 1;
        if (cursor.lo[d] >= cursor.hi[d]) continue;
        addedChain_[ai].dict->SearchKeysFrom(cursor.lo[d], cursor.hi[d], cursor.prefixLen, fullCodes, effectiveMin,
                                             [&](std::size_t length, std::uint32_t localRecord) {
            if (hitCount < hits.size() && length <= 255) {
                hits[hitCount++] = {static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(d), localRecord};
            }
        });
    }
    if (hitCount == 0) return;
    if (hitCount > 1) {
        std::sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(hitCount), [](const Hit& a, const Hit& b) {
            return a.length != b.length ? a.length < b.length : a.dictIndex < b.dictIndex;
        });
    }
    const auto dictOf = [&](std::uint8_t idx) -> const JapaneseDictionary* {
        return idx == 0 ? this : addedChain_[idx - 1].dict;
    };
    std::array<DictionaryWord, 64> stackMerged;
    std::vector<DictionaryWord> heapMerged;
    for (std::size_t g = 0; g < hitCount;) {
        std::size_t end = g + 1;
        while (end < hitCount && hits[end].length == hits[g].length) ++end;
        const std::size_t length = hits[g].length;
        const std::uint32_t base = hits[g].dictIndex == 0 ? 0 : addedChain_[hits[g].dictIndex - 1].recordBase;
        const std::uint32_t record = base + hits[g].localRecord;
        if (end - g == 1) {
            const JapaneseDictionary* dict = dictOf(hits[g].dictIndex);
            const std::uint32_t localRecord = hits[g].localRecord;
            found(length, record, [&](auto&& visit) { (void)dict->VisitWords(localRecord, visit); });
        } else {
            found(length, record, [&](auto&& visit) {
                std::size_t count = 0;
                bool overflow = false;
                for (std::size_t j = g; j < end; ++j) {
                    dictOf(hits[j].dictIndex)->VisitWords(hits[j].localRecord, [&](const DictionaryWord& w) {
                        if (!overflow) {
                            if (count < stackMerged.size()) {
                                stackMerged[count++] = w;
                            } else {
                                heapMerged.assign(stackMerged.begin(), stackMerged.end());
                                heapMerged.push_back(w);
                                overflow = true;
                            }
                        } else {
                            heapMerged.push_back(w);
                        }
                    });
                }
                DictionaryWord* data = overflow ? heapMerged.data() : stackMerged.data();
                const std::size_t total = overflow ? heapMerged.size() : count;
                std::stable_sort(data, data + total,
                                 [](const DictionaryWord& a, const DictionaryWord& b) { return a.cost < b.cost; });
                for (std::size_t idx = 0; idx < total; ++idx) {
                    if constexpr (std::is_same_v<decltype(visit(data[idx])), bool>) {
                        if (!visit(data[idx])) return;
                    } else {
                        visit(data[idx]);
                    }
                }
            });
        }
        g = end;
    }
}

template <typename Found>
void JapaneseDictionary::ForEachCommonPrefixBase(ReadingCodesView codes, std::size_t minLength, Found&& found) const {
    SearchKeys(codes, [&](std::size_t length, std::uint32_t record) {
        found(length, record, [&](auto&& visit) { (void)VisitWords(record, visit); });
    }, minLength);
}

template <typename Found>
void JapaneseDictionary::ForEachCommonPrefixBaseFrom(const PrefixCursor& cursor, ReadingCodesView fullCodes,
                                                     std::size_t minLength, Found&& found) const {
    if (!cursor.hasLonger) return;
    if (cursor.dictCount == 0) {
        ForEachCommonPrefixBase(fullCodes, minLength, std::forward<Found>(found));
        return;
    }
    const std::size_t effectiveMin = std::max<std::size_t>(minLength, static_cast<std::size_t>(cursor.prefixLen) + 1);
    if (cursor.lo[0] < cursor.hi[0]) {
        SearchKeysFrom(cursor.lo[0], cursor.hi[0], cursor.prefixLen, fullCodes, effectiveMin,
                       [&](std::size_t length, std::uint32_t record) {
            found(length, record, [&](auto&& visit) { (void)VisitWords(record, visit); });
        });
    }
}

template <typename Found>
void JapaneseDictionary::SearchKeys(ReadingCodesView codes, Found&& found, std::size_t minLength) const {
    std::uint32_t lo = 0;
    std::uint32_t hi = keyCount_;
    std::size_t depth = 0;
    // The first two codes from the O(1) direct tables made on opening.
    if (!firstRanges_.empty() && !codes.empty() && codes[0] != 0) {
        std::tie(lo, hi) = firstRanges_[codes[0]];
        if (lo < hi && minLength <= 1 && Key(lo).size() == 1) found(1, lo);
        depth = 1;
        if (lo < hi && codes.size() > 1 && codes[1] != 0) {
            if (codes[0] < charStride_ && codes[1] < charStride_) {
                std::tie(lo, hi) = secondFlat_[static_cast<std::size_t>(codes[0]) * charStride_ + codes[1]];
            } else {
                hi = lo;
            }
            if (lo < hi && minLength <= 2 && Key(lo).size() == 2) found(2, lo);
            depth = 2;
        }
    }
    SearchKeysFrom(lo, hi, depth, codes, minLength, std::forward<Found>(found));
}

template <typename Found>
void JapaneseDictionary::SearchKeysFrom(std::uint32_t lo, std::uint32_t hi, std::size_t depth, ReadingCodesView codes,
                                        std::size_t minLength, Found&& found) const {
    // Keys in [lo, hi) share the first `depth` codes; narrow them to those
    // whose next code is codes[depth].
    for (; depth < codes.size() && lo < hi; ++depth) {
        if (hi - lo == 1) {
            const auto key = Key(lo);
            if (key.size() <= codes.size() && key.size() >= minLength && key.size() > depth) {
                bool match = true;
                for (std::size_t k = depth; k < key.size(); ++k) {
                    if (key[k] != codes[k] || codes[k] == 0) {
                        match = false;
                        break;
                    }
                }
                if (match) found(key.size(), lo);
            }
            return;
        }
        const std::uint8_t code = codes[depth];
        if (code == 0) break;
        const auto codeAt = [&](std::uint32_t record) -> int {
            const auto key = Key(record);
            return depth < key.size() ? key[depth] : -1;
        };
        std::uint32_t first = lo, last = hi;
        while (first < last) {
            const std::uint32_t middle = first + (last - first) / 2;
            if (codeAt(middle) < code) first = middle + 1; else last = middle;
        }
        if (first == hi || codeAt(first) != code) break;
        std::uint32_t end = first + 1;
        if (end < hi && codeAt(end) == code) {
            std::uint32_t limit = hi;
            while (end < limit) {
                const std::uint32_t middle = end + (limit - end) / 2;
                if (codeAt(middle) <= code) end = middle + 1; else limit = middle;
            }
        }
        lo = first;
        hi = end;
        if (depth + 1 >= minLength && Key(lo).size() == depth + 1) found(depth + 1, lo);
    }
}

template <typename Visit>
void JapaneseDictionary::ForEachStoredWord(std::uint32_t record, Visit&& word) const {
    if (record < keyCount_) {
        (void)VisitWords(record, word);
    } else if (added_) {
        added_->ForEachStoredWord(record - keyCount_, word);
    }
}

template <typename Visit>
void JapaneseDictionary::ForEachWord(std::uint32_t record, Visit&& word) const {
    if (addedChain_.empty()) {
        (void)VisitWords(record, word);
        return;
    }
    const JapaneseDictionary* ownerDict = this;
    std::uint32_t localRecord = record;
    std::size_t nextAdded = 0;
    if (record >= keyCount_) {
        std::size_t ai = 0;
        while (ai + 1 < addedChain_.size() && record >= addedChain_[ai + 1].recordBase) ++ai;
        ownerDict = addedChain_[ai].dict;
        localRecord = record - addedChain_[ai].recordBase;
        nextAdded = ai + 1;
    }
    if (nextAdded >= addedChain_.size()) {
        (void)ownerDict->VisitWords(localRecord, word);
        return;
    }
    const ReadingCodesView key = ownerDict->Key(localRecord);
    std::array<std::pair<std::size_t, std::uint32_t>, 16> extras;
    std::size_t extraCount = 0;
    for (std::size_t ai = nextAdded; ai < addedChain_.size(); ++ai) {
        if (const auto other = addedChain_[ai].dict->FindKey(key)) {
            if (extraCount < extras.size()) extras[extraCount++] = {ai, *other};
        }
    }
    if (extraCount == 0) {
        (void)ownerDict->VisitWords(localRecord, word);
        return;
    }
    // Multiple files have the key: their words in one order, cheapest first.
    std::vector<DictionaryWord> words;
    const auto keep = [&](const DictionaryWord& entry) { words.push_back(entry); };
    (void)ownerDict->VisitWords(localRecord, keep);
    for (std::size_t e = 0; e < extraCount; ++e) {
        (void)addedChain_[extras[e].first].dict->VisitWords(extras[e].second, keep);
    }
    std::stable_sort(words.begin(), words.end(),
                     [](const DictionaryWord& a, const DictionaryWord& b) { return a.cost < b.cost; });
    for (const auto& entry : words) {
        if constexpr (std::is_same_v<decltype(word(entry)), bool>) {
            if (!word(entry)) return;
        } else {
            word(entry);
        }
    }
}

template <typename Visit>
bool JapaneseDictionary::VisitWords(std::uint32_t record, Visit&& word) const {
    if (record >= keyCount_) return false;
    std::uint32_t at = RecordOffset(record);
    const std::uint32_t end = RecordOffset(record + 1);
    if (at >= end || end > recordsSize_) return false;
    const std::uint32_t keyLength = records_[at];
    at += 1 + keyLength;
    if (at + 2 > end) return false;
    const std::uint16_t count = Read<std::uint16_t>(records_ + at);
    at += 2;
    for (std::uint16_t i = 0; i < count; ++i) {
        if (at + 5 > end) return false;
        const std::uint8_t flags = records_[at++];
        DictionaryWord entry;
        entry.surface = static_cast<DictionaryWord::Surface>(flags & 3);
        entry.spellingCorrection = (flags & 4) != 0;
        entry.setPhrase = (flags & 16) != 0;
        entry.left = Read<std::uint16_t>(records_ + at);
        at += 2;
        entry.right = entry.left;
        if ((flags & 8) == 0) {
            if (at + 2 > end) return false;
            entry.right = Read<std::uint16_t>(records_ + at);
            at += 2;
        }
        if (at + 2 > end) return false;
        entry.cost = Read<std::uint16_t>(records_ + at);
        at += 2;
        if (entry.surface == DictionaryWord::Surface::Pool) {
            if (at + 3 > end) return false;
            entry.surfaceOffset = static_cast<std::uint32_t>(records_[at]) |
                                  (static_cast<std::uint32_t>(records_[at + 1]) << 8) |
                                  (static_cast<std::uint32_t>(records_[at + 2]) << 16);
            at += 3;
        } else if (entry.surface != DictionaryWord::Surface::Reading &&
                   entry.surface != DictionaryWord::Surface::Katakana) {
            return false;
        }
        entry.added = depth_;
        if constexpr (std::is_same_v<decltype(word(static_cast<const DictionaryWord&>(entry))), bool>) {
            if (!word(static_cast<const DictionaryWord&>(entry))) return false;
        } else {
            word(static_cast<const DictionaryWord&>(entry));
        }
    }
    return true;
}


// How words join (ja-matrix-v1): the cost of one word following another,
// and whether a new phrase (bunsetsu) starts between them.
class ConnectionMatrix final {
public:
    bool Open(const std::filesystem::path& file) noexcept;
    [[nodiscard]] bool IsOpen() const noexcept { return size_ != 0; }
    [[nodiscard]] std::uint32_t Size() const noexcept { return size_; }
    // Right id of the previous word (0 = the start), left id of the next
    // (0 = the end).
    [[nodiscard]] int Cost(std::uint16_t previousRight, std::uint16_t nextLeft) const noexcept {
        if (previousRight >= size_ || nextLeft >= size_) return kUnknownCost;
        return static_cast<int>(costs_[static_cast<std::size_t>(previousRight) * size_ + nextLeft]) *
               static_cast<int>(scale_);
    }
    // Direct row pointer for row-major Viterbi scans (`previousRight < size_`).
    [[nodiscard]] const std::uint8_t* CostRow(std::uint16_t previousRight) const noexcept {
        return previousRight < size_ ? costs_ + static_cast<std::size_t>(previousRight) * size_ : nullptr;
    }
    [[nodiscard]] int Scale() const noexcept { return static_cast<int>(scale_); }
    // Tight upper bound on Cost(r, l) for any in-bounds (r, l) pair.
    [[nodiscard]] int MaxInBoundsCost() const noexcept { return 255 * static_cast<int>(scale_); }
    [[nodiscard]] bool IsBoundary(std::uint16_t previousRight, std::uint16_t nextLeft) const noexcept;

    // The cost of a pair the matrix does not know.
    static constexpr int kUnknownCost = 30000;

private:
    MappedFile file_;
    std::uint32_t size_{0};
    std::uint32_t scale_{1};
    std::uint32_t classCount_{0};
    std::uint32_t rowBytes_{0};
    const std::uint8_t* costs_{nullptr};
    const std::uint8_t* classes_{nullptr};
    const std::uint8_t* boundaries_{nullptr};
};

}  // namespace tekito::japanese
