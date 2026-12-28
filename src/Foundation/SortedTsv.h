#pragma once

#include "Foundation/MappedFile.h"
#include "Foundation/Utf8.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

// A TSV file sorted bytewise by its first field, mapped and searched in
// place: nothing is read or indexed up front, so opening it in every
// application costs nothing and a lookup touches a few pages.
class SortedTsv final {
public:
    bool Open(const std::filesystem::path& path) noexcept;
    [[nodiscard]] bool IsOpen() const noexcept { return file_.Size() > 0; }
    // Raw mapped bytes of the underlying TSV file (empty when not open).
    [[nodiscard]] std::string_view RawBytes() const noexcept {
        return IsOpen() ? std::string_view(reinterpret_cast<const char*>(file_.Data()), file_.Size())
                        : std::string_view{};
    }
    // Returns the second tab-delimited field of the first row matching `key`,
    // without allocating. Empty optional when `key` is absent or has < 2 fields.
    [[nodiscard]] std::optional<std::string_view> FirstValue(std::string_view key) const noexcept;
    // Same as FirstValue, narrowed to a byte range [lo, hi) aligned on line starts.
    [[nodiscard]] std::optional<std::string_view> FirstValueInRange(std::string_view key,
                                                                    std::size_t lo,
                                                                    std::size_t hi) const noexcept;
    // Returns everything after `key\t` on the first matching row (excluding trailing CR/LF),
    // without allocating. Empty optional when `key` is absent.
    [[nodiscard]] std::optional<std::string_view> FirstRest(std::string_view key) const noexcept;
    // Calls `row` with the fields of every row whose first field is `key`,
    // in file order, until it returns false.
    void ForEachRow(std::string_view key,
                    const std::function<bool(const std::vector<std::string_view>& fields)>& row) const;
    // The same for every row whose first field starts with `prefix`, in
    // file order (an empty prefix: every row).
    void ForEachRowStartingWith(std::string_view prefix,
                                const std::function<bool(const std::vector<std::string_view>& fields)>& row) const;

private:
    void ForEachRowFrom(std::string_view key, bool prefix,
                        const std::function<bool(const std::vector<std::string_view>& fields)>& row) const;
    [[nodiscard]] std::size_t LineStart(std::size_t at) const noexcept;
    [[nodiscard]] std::string_view KeyAt(std::size_t lineStart) const noexcept;

    MappedFile file_;
};

}  // namespace tekito
