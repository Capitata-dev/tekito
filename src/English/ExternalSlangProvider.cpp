#include "English/ExternalSlangProvider.h"

#include "Foundation/DataPacks.h"
#include "Foundation/Utf8.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#endif
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

namespace tekito {
namespace {

constexpr std::string_view kIndexHeader = "TEKITO_SLANG_INDEX_V1";

std::string_view Trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return value;
}

std::wstring Wide(std::string_view text) {
#if defined(_WIN32)
    if (text.size() <= static_cast<std::size_t>(INT_MAX)) {
        const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                                static_cast<int>(text.size()), nullptr, 0);
        if (length > 0) {
            std::wstring result(static_cast<std::size_t>(length), L'\0');
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                    static_cast<int>(text.size()), result.data(), length) == length) {
                return result;
            }
        }
    }
#else
    // codecvt_utf8_utf16 would write UTF-16 surrogates into a 32-bit
    // wchar_t (🫥 as two broken characters).
    if (auto decoded = utf8::Decode(text)) return *std::move(decoded);
#endif
    std::wstring result;
    result.reserve(text.size());
    for (const unsigned char ch : text) result.push_back(static_cast<wchar_t>(ch));
    return result;
}

std::string Lower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return result;
}

std::string ToAscii(std::wstring_view text) {
    std::string result;
    result.reserve(text.size());
    for (const wchar_t ch : text) {
        if (ch < 0 || ch > 0x7f) return {};
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return result;
}

bool Split(std::string_view line, std::string_view fields[6]) {
    if (line.empty() || line.front() == '#') return false;
    for (std::size_t index = 0; index < 6; ++index) {
        const auto separator = line.find('\t');
        fields[index] = Trim(separator == std::string_view::npos ? line : line.substr(0, separator));
        line = separator == std::string_view::npos ? std::string_view{} : line.substr(separator + 1);
    }
    return !fields[0].empty() && fields[0] != "raw" && !fields[1].empty();
}

SemanticLabel Label(std::string_view value) {
    if (value == "abbreviation") return SemanticLabel::Abbreviation;
    if (value == "phrase" || value == "colloquial") return SemanticLabel::Phrase;
    if (value == "proper") return SemanticLabel::ProperNoun;
    if (value == "emoji") return SemanticLabel::Emoji;
    if (value == "social" || value == "phonetic") return SemanticLabel::Reaction;
    return SemanticLabel::Slang;
}

std::uint8_t SocialRange(std::string_view tier, std::string_view label,
                         std::string_view notes,
                         std::uint32_t sourceFlags) {
    if (tier == "common" || notes.starts_with("common\t")) return SocialRangeCommon;
    if (tier == "familiar" || notes.starts_with("familiar\t")) return SocialRangeFamiliar;
    if (tier == "broad" || notes.starts_with("broad\t")) return SocialRangeBroad;
    if (tier == "full" || notes.starts_with("full\t")) return SocialRangeFull;
    if ((sourceFlags & CandidateSourceTekitoOwnedSlang) != 0) return SocialRangeCommon;
    if ((sourceFlags & CandidateSourceWiktionary) != 0) return SocialRangeFull;
    if ((sourceFlags & CandidateSourceEmoji) != 0 || label == "emoji") return SocialRangeBroad;
    return SocialRangeUnspecified;
}

void Emit(std::string_view line, std::uint32_t sourceFlags,
          const ILexiconProvider::Visitor& visitor) {
    std::string_view fields[6];
    if (!Split(line, fields)) return;
    const auto raw = Wide(fields[0]);
    const auto candidate = Wide(fields[1]);
    const auto label = Label(fields[2]);
    const bool proper = label == SemanticLabel::ProperNoun;
    const bool emoji = label == SemanticLabel::Emoji;
    const bool suggestOnly = fields[2] == "social" || fields[2] == "phonetic";
    const auto socialRange = SocialRange(fields[4], fields[2], fields[5], sourceFlags);
    const auto rawLabel = emoji ? SemanticLabel::Original : label;
    const auto candidateLabel = proper || emoji ? label : SemanticLabel::Standard;
    const auto rawPolicy = emoji ? CandidatePolicyNone : CandidatePolicyProtect;
    const auto candidatePolicy = emoji ? CandidatePolicyEmoji | CandidatePolicySuggestOnly
                                       : proper || suggestOnly ? CandidatePolicySuggestOnly
                                                                 : CandidatePolicyExpand | CandidatePolicySuggestOnly;
    visitor({raw, candidate, rawLabel, candidateLabel, true, false, rawPolicy,
             candidatePolicy, sourceFlags, false, socialRange});
}

}  // namespace

ExternalSlangProvider::ExternalSlangProvider(std::filesystem::path path,
                                             std::uint32_t sourceFlags)
    : path_(AbsolutePath(std::move(path), DataPackRoot())),
      sourceFlags_(sourceFlags) {
    if (path_.empty()) return;
    indexPath_ = path_;
    indexPath_ += L".idx";
    loaded_ = mappedFile_.Open(path_) && LoadIndex();
}

std::filesystem::path ExternalSlangProvider::DefaultPath() {
    const auto root = DataPackRoot();
    return root.empty() ? std::filesystem::path{} : FindDataPack(root, L"slang") / L"entries.tsv";
}

std::span<const LexiconEntry> ExternalSlangProvider::Entries() const noexcept {
    return {};
}

void ExternalSlangProvider::Visit(const Visitor& visitor) const {
    if (!loaded_) return;
    const auto* base = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t size = mappedFile_.Size();
    std::size_t pos = 0;
    while (pos < size) {
        const char* nl = static_cast<const char*>(std::memchr(base + pos, '\n', size - pos));
        const std::size_t end = nl ? static_cast<std::size_t>(nl - base) : size;
        std::string_view line(base + pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        Emit(line, sourceFlags_, visitor);
        pos = nl ? end + 1 : size;
    }
}

bool ExternalSlangProvider::LoadIndex() noexcept {
    try {
        std::ifstream input(indexPath_, std::ios::binary);
        if (!input) return false;
        std::string line;
        if (!std::getline(input, line) || Trim(line) != kIndexHeader) return false;
        std::vector<IndexRow> rows;
        std::uint64_t previousOffset = 0;
        std::string previousRaw;
        while (std::getline(input, line)) {
            const auto separator = line.find('\t');
            if (separator == std::string::npos) return false;
            const auto offset = std::stoull(line.substr(0, separator));
            const auto raw = Lower(Trim(line.substr(separator + 1)));
            if (raw.empty() || (!rows.empty() && (offset <= previousOffset || raw < previousRaw))) return false;
            rows.push_back({raw, offset});
            previousOffset = offset;
            previousRaw = raw;
        }
        if (rows.empty()) return false;
        index_ = std::move(rows);
        return true;
    } catch (...) {
        index_.clear();
        return false;
    }
}

namespace {

int CompareLowerAscii(std::string_view raw, std::string_view key) noexcept {
    const std::size_t n = (std::min)(raw.size(), key.size());
    for (std::size_t i = 0; i < n; ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i])));
        if (c != key[i]) return c < key[i] ? -1 : 1;
    }
    if (raw.size() == key.size()) return 0;
    return raw.size() < key.size() ? -1 : 1;
}

bool StartsWithLowerAscii(std::string_view raw, std::string_view key) noexcept {
    if (raw.size() < key.size()) return false;
    for (std::size_t i = 0; i < key.size(); ++i) {
        if (static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i]))) != key[i]) return false;
    }
    return true;
}

}  // namespace

void ExternalSlangProvider::Find(const LexiconQuery& query, const Visitor& visitor) const {
    if (!loaded_ || query.text.empty() || query.kind == LexiconQuery::Kind::Candidate) return;
    const auto key = ToAscii(query.text);
    if (key.empty()) return;
    const auto it = std::upper_bound(index_.begin(), index_.end(), key,
                                     [](std::string_view value, const IndexRow& row) {
                                         return value < row.raw;
                                     });
    const auto start = it == index_.begin() ? index_.begin() : std::prev(it);
    const auto* base = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t size = mappedFile_.Size();
    std::size_t pos = static_cast<std::size_t>(start->offset);
    if (pos >= size) return;

    std::size_t resultCount = 0;
    while (pos < size) {
        const char* nl = static_cast<const char*>(std::memchr(base + pos, '\n', size - pos));
        const std::size_t end = nl ? static_cast<std::size_t>(nl - base) : size;
        std::string_view line(base + pos, end - pos);
        pos = nl ? end + 1 : size;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line.front() == '#') continue;

        const auto tab = line.find('\t');
        const auto rawField = Trim(tab == std::string_view::npos ? line : line.substr(0, tab));
        if (rawField.empty() || rawField == "raw") continue;

        if (query.kind == LexiconQuery::Kind::Exact) {
            const int cmp = CompareLowerAscii(rawField, key);
            if (cmp < 0) continue;
            if (cmp > 0) return;
            Emit(line, sourceFlags_, visitor);
            if (query.maxResults != 0 && ++resultCount >= query.maxResults) return;
        } else {
            if (StartsWithLowerAscii(rawField, key)) {
                Emit(line, sourceFlags_, visitor);
                if (query.maxResults != 0 && ++resultCount >= query.maxResults) return;
            } else if (CompareLowerAscii(rawField, key) > 0) {
                return;
            }
        }
    }
}

}  // namespace tekito
