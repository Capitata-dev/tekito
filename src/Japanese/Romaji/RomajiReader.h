#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::japanese {

class RomajiTable;

// One unit read: the keys it took and the kana the table wrote for them.
struct RomajiUnit {
    std::wstring keys;
    std::wstring kana;
};

// Reads typed keys with the romaji table, one key at a time. Keys that a
// longer row could still start wait in `pending`; the rest become units,
// appended to `out` in order. With no table every key is a unit as typed.
// This is the one reading of keys: the composer, slips and Mix all use it.
void ReadRomajiKey(const RomajiTable* table, std::wstring& pending, wchar_t key, std::vector<RomajiUnit>& out);
// Settles `pending` as far as the table allows: the longest leading run
// that is a row becomes its kana, the rest is read again; keys no row
// takes are units as typed. `pending` is empty after.
void FlushRomaji(const RomajiTable* table, std::wstring& pending, std::vector<RomajiUnit>& out);

// One unit of keys read from the start: how many keys it took, its kana,
// and whether the table could not read them (letters left as typed).
struct RomajiToken {
    std::size_t keys{0};
    std::wstring kana;
    bool leftover{false};
};
// How the table reads `keys` from the start, unit by unit, all settled.
[[nodiscard]] std::vector<RomajiToken> ReadRomaji(const RomajiTable& table, std::wstring_view keys);
// Appends the kana that `keys` read as directly into `out` (no per-token allocations).
void ReadRomajiKana(const RomajiTable& table, std::wstring_view keys, std::wstring& out);
// Reads `keys` from the start up to the first leftover letter, invoking
// `onToken(std::size_t keyCount, std::wstring_view kana)` for each readable token.
void ReadRomajiReadable(const RomajiTable& table, std::wstring_view keys,
                        const std::function<void(std::size_t, std::wstring_view)>& onToken);

// Letters the romaji table left as they were (shown full-width).
[[nodiscard]] inline std::size_t LeftoverLetters(std::wstring_view reading) {
    return static_cast<std::size_t>(std::count_if(reading.begin(), reading.end(), [](wchar_t c) {
        return (c >= L'\xFF21' && c <= L'\xFF3A') || (c >= L'\xFF41' && c <= L'\xFF5A');
    }));
}

}  // namespace tekito::japanese
