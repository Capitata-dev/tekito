#pragma once

#include "Foundation/SortedTsv.h"

#include <filesystem>
#include <optional>
#include <string_view>

namespace tekito::japanese {

// The japanese-homophones pack (scripts/ja/build-japanese-homophones-pack.py):
// for a word that shares its reading with others (信任, 新任), the words its
// sentences have besides more often than chance (信任: 内閣; 新任: 教師),
// as pointwise mutual information; mapped and searched in place.
class Homophones final {
public:
    bool Open(const std::filesystem::path& packDirectory) noexcept;
    [[nodiscard]] bool IsOpen() const noexcept { return table_.IsOpen(); }

    // How much more often than chance `context` is in the sentences of
    // `word`, in nats; nothing when the pack does not have the pair.
    [[nodiscard]] std::optional<double> Weight(std::wstring_view word, std::wstring_view context) const;
    // The same for a counter that shares its reading with others (畳, 条),
    // when it follows a number (counters.tsv,
    // scripts/ja/build-japanese-counter-contexts.py; packs before it have
    // none).
    [[nodiscard]] std::optional<double> CounterWeight(std::wstring_view counter, std::wstring_view context) const;
    [[nodiscard]] bool HasCounters() const noexcept { return counters_.IsOpen(); }

private:
    SortedTsv table_;
    SortedTsv counters_;
};

}  // namespace tekito::japanese
