#pragma once

#include "Foundation/SortedTsv.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

// Memory-mapped PMI lookup over data/en/english-pairs/pairs.tsv (Leipzig
// English word co-occurrence pairs). Zero startup overhead; used to tie-break
// semantically distinct candidates in sentence context (cake/dessert vs desert,
// pedal/brake vs break, library/quiet vs quite, critical/vulnerability).
class PairContext final {
public:
    explicit PairContext(std::filesystem::path pairsPath);

    [[nodiscard]] static std::filesystem::path DefaultPath();
    [[nodiscard]] bool IsLoaded() const noexcept { return table_.IsOpen(); }
    [[nodiscard]] double Pmi(std::wstring_view a, std::wstring_view b) const noexcept;
    [[nodiscard]] double ContextTie(std::wstring_view candidate,
                                    const std::vector<std::wstring>& preceding,
                                    const std::vector<std::wstring>& following) const noexcept;

private:
    SortedTsv table_;
};

}  // namespace tekito
