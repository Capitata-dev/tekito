#include "Japanese/Conversion/Homophones.h"

#include <charconv>

namespace tekito::japanese {

namespace {

std::optional<double> Lookup(const SortedTsv& table, std::wstring_view word, std::wstring_view context) {
    if (!table.IsOpen() || word.empty() || context.empty()) return std::nullopt;
    std::optional<double> weight;
    table.ForEachRow(ToUtf8(word) + " " + ToUtf8(context), [&](const std::vector<std::string_view>& fields) {
        double value = 0;
        if (fields.size() >= 2) {
            std::from_chars(fields[1].data(), fields[1].data() + fields[1].size(), value);
            weight = value;
        }
        return false;
    });
    return weight;
}

}  // namespace

bool Homophones::Open(const std::filesystem::path& packDirectory) noexcept {
    (void)counters_.Open(packDirectory / L"counters.tsv");
    return table_.Open(packDirectory / L"contexts.tsv");
}

std::optional<double> Homophones::Weight(std::wstring_view word, std::wstring_view context) const {
    return Lookup(table_, word, context);
}

std::optional<double> Homophones::CounterWeight(std::wstring_view counter, std::wstring_view context) const {
    return Lookup(counters_, counter, context);
}

}  // namespace tekito::japanese
