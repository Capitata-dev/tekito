#include "Foundation/SortedTsv.h"

#include <algorithm>
#include <cstring>

#include "Foundation/Utf8.h"

namespace tekito {

bool SortedTsv::Open(const std::filesystem::path& path) noexcept {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return false;
    return file_.Open(path);
}

std::size_t SortedTsv::LineStart(std::size_t at) const noexcept {
    // The first line that starts at or after `at`.
    if (at == 0) return 0;
    const auto* data = reinterpret_cast<const char*>(file_.Data());
    const std::size_t size = file_.Size();
    const char* nl = static_cast<const char*>(std::memchr(data + at - 1, '\n', size - (at - 1)));
    return nl ? static_cast<std::size_t>(nl - data) + 1 : size;
}

std::string_view SortedTsv::KeyAt(std::size_t lineStart) const noexcept {
    const auto* data = reinterpret_cast<const char*>(file_.Data());
    const std::size_t size = file_.Size();
    const char* p = data + lineStart;
    const std::size_t rem = size - lineStart;
    const char* tab = static_cast<const char*>(std::memchr(p, '\t', rem));
    const std::size_t bound = tab ? static_cast<std::size_t>(tab - p) : rem;
    const char* nl = static_cast<const char*>(std::memchr(p, '\n', bound));
    const char* end = nl ? nl : (tab ? tab : p + rem);
    if (end > p && end[-1] == '\r') --end;
    return {p, static_cast<std::size_t>(end - p)};
}

std::optional<std::string_view> SortedTsv::FirstValueInRange(std::string_view key,
                                                             std::size_t lo,
                                                             std::size_t hi) const noexcept {
    if (!IsOpen() || key.empty()) return std::nullopt;
    const std::size_t size = file_.Size();
    const std::size_t endBound = std::min(hi, size);
    if (lo >= endBound) return std::nullopt;
    std::size_t left = lo, right = endBound;
    while (left < right) {
        const std::size_t middle = left + (right - left) / 2;
        const std::size_t start = LineStart(middle);
        if (start >= endBound || KeyAt(start) >= key) right = middle; else left = middle + 1;
    }
    const std::size_t start = LineStart(left);
    if (start >= endBound) return std::nullopt;
    const auto* data = reinterpret_cast<const char*>(file_.Data());
    const std::size_t rem = endBound - start;
    if (rem <= key.size() || std::memcmp(data + start, key.data(), key.size()) != 0 || data[start + key.size()] != '\t') {
        return std::nullopt;
    }
    const char* valStart = data + start + key.size() + 1;
    const std::size_t valRem = endBound - (start + key.size() + 1);
    const char* nl = static_cast<const char*>(std::memchr(valStart, '\n', valRem));
    const std::size_t lineRem = nl ? static_cast<std::size_t>(nl - valStart) : valRem;
    const char* tab = static_cast<const char*>(std::memchr(valStart, '\t', lineRem));
    const char* valEnd = tab ? tab : valStart + lineRem;
    if (valEnd > valStart && valEnd[-1] == '\r') --valEnd;
    return std::string_view(valStart, static_cast<std::size_t>(valEnd - valStart));
}

std::optional<std::string_view> SortedTsv::FirstValue(std::string_view key) const noexcept {
    return FirstValueInRange(key, 0, file_.Size());
}

std::optional<std::string_view> SortedTsv::FirstRest(std::string_view key) const noexcept {
    if (!IsOpen() || key.empty()) return std::nullopt;
    const std::size_t size = file_.Size();
    std::size_t lo = 0, hi = size;
    while (lo < hi) {
        const std::size_t middle = lo + (hi - lo) / 2;
        const std::size_t start = LineStart(middle);
        if (start >= size || KeyAt(start) >= key) hi = middle; else lo = middle + 1;
    }
    const std::size_t start = LineStart(lo);
    if (start >= size) return std::nullopt;
    const auto* data = reinterpret_cast<const char*>(file_.Data());
    const std::size_t rem = size - start;
    if (rem <= key.size() || std::memcmp(data + start, key.data(), key.size()) != 0 || data[start + key.size()] != '\t') {
        return std::nullopt;
    }
    const char* valStart = data + start + key.size() + 1;
    const std::size_t valRem = size - (start + key.size() + 1);
    const char* nl = static_cast<const char*>(std::memchr(valStart, '\n', valRem));
    const char* valEnd = nl ? nl : valStart + valRem;
    if (valEnd > valStart && valEnd[-1] == '\r') --valEnd;
    return std::string_view(valStart, static_cast<std::size_t>(valEnd - valStart));
}

void SortedTsv::ForEachRow(std::string_view key,
                           const std::function<bool(const std::vector<std::string_view>& fields)>& row) const {
    ForEachRowFrom(key, false, row);
}

void SortedTsv::ForEachRowStartingWith(std::string_view prefix,
                                       const std::function<bool(const std::vector<std::string_view>& fields)>& row) const {
    ForEachRowFrom(prefix, true, row);
}

void SortedTsv::ForEachRowFrom(std::string_view key, bool prefix,
                               const std::function<bool(const std::vector<std::string_view>& fields)>& row) const {
    if (!IsOpen() || (key.empty() && !prefix)) return;
    const std::size_t size = file_.Size();
    std::size_t lo = 0, hi = size;
    while (lo < hi) {
        const std::size_t middle = lo + (hi - lo) / 2;
        const std::size_t start = LineStart(middle);
        if (start >= size || KeyAt(start) >= key) hi = middle; else lo = middle + 1;
    }
    const auto* data = reinterpret_cast<const char*>(file_.Data());
    std::vector<std::string_view> fields;
    fields.reserve(8);
    for (std::size_t start = LineStart(lo); start < size;) {
        const auto at = KeyAt(start);
        if (prefix ? !at.starts_with(key) : at != key) return;
        const char* nl = static_cast<const char*>(std::memchr(data + start, '\n', size - start));
        const std::size_t end = nl ? static_cast<std::size_t>(nl - data) : size;
        std::string_view line(data + start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        fields.clear();
        for (std::size_t from = 0;;) {
            const std::size_t tab = line.find('\t', from);
            fields.push_back(line.substr(from, tab == std::string_view::npos ? std::string_view::npos : tab - from));
            if (tab == std::string_view::npos) break;
            from = tab + 1;
        }
        if (!row(fields)) return;
        start = end + 1;
    }
}

}  // namespace tekito
