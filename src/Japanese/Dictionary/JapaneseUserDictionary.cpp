#include "Japanese/Dictionary/JapaneseUserDictionary.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace tekito::japanese {
namespace {

constexpr std::array<std::pair<UserWordKind, std::wstring_view>, 10> kKindNames{{
    {UserWordKind::Noun, L"noun"},
    {UserWordKind::ProperNoun, L"proper-noun"},
    {UserWordKind::Person, L"person"},
    {UserWordKind::Surname, L"surname"},
    {UserWordKind::GivenName, L"given-name"},
    {UserWordKind::Place, L"place"},
    {UserWordKind::Organization, L"organization"},
    {UserWordKind::SuruNoun, L"suru-noun"},
    {UserWordKind::Symbol, L"symbol"},
    {UserWordKind::Interjection, L"interjection"},
}};

constexpr std::array<std::pair<UserWordAction, std::wstring_view>, 4> kActionNames{{
    {UserWordAction::First, L"first"},
    {UserWordAction::Suggest, L"suggest"},
    {UserWordAction::Suppress, L"suppress"},
    {UserWordAction::Auto, L"auto"},
}};

// Auto-learned entries enter the lattice slightly above a standard noun so they
// do not blindly override common homophones, letting sentence context decide.
constexpr std::int32_t kContextualCostOffset = 1200;

template <typename Number>
std::optional<Number> ParseNumber(std::string_view text) {
    Number value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::vector<std::string_view> SplitTabs(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (true) {
        const auto tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return fields;
}

}  // namespace

std::wstring_view KindName(UserWordKind kind) noexcept {
    for (const auto& [value, name] : kKindNames) {
        if (value == kind) return name;
    }
    return L"noun";
}

std::optional<UserWordKind> KindFromName(std::wstring_view name) noexcept {
    for (const auto& [value, known] : kKindNames) {
        if (known == name) return value;
    }
    return std::nullopt;
}

std::wstring_view ActionName(UserWordAction action) noexcept {
    for (const auto& [value, name] : kActionNames) {
        if (value == action) return name;
    }
    return L"first";
}

std::optional<UserWordAction> ActionFromName(std::wstring_view name) noexcept {
    for (const auto& [value, known] : kActionNames) {
        if (known == name) return value;
    }
    return std::nullopt;
}

namespace {

bool NeedsLookupNormalize(std::wstring_view text) noexcept {
    for (wchar_t c : text) {
        if ((c >= 0x30A1 && c <= 0x30F6) || (c >= L'A' && c <= L'Z') || (c >= 0xFF01 && c <= 0xFF5E)) {
            return true;
        }
    }
    return false;
}

std::wstring FoldLookupKey(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t c : text) {
        if (c >= 0x30A1 && c <= 0x30F6) c = static_cast<wchar_t>(c - 0x60);
        else if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        out.push_back(c);
    }
    return out;
}

}  // namespace

std::optional<std::wstring> NormalizeUserReading(std::wstring_view text) {
    constexpr std::size_t kMaxReading = 32;
    if (text.empty() || text.size() > kMaxReading) return std::nullopt;
    std::wstring reading;
    reading.reserve(text.size());
    for (wchar_t c : text) {
        if (c >= 0x30A1 && c <= 0x30F6) c = static_cast<wchar_t>(c - 0x60);
        else if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
        const bool kana = (c >= 0x3041 && c <= 0x3096) || c == 0x30FC || c == 0x309D || c == 0x309E;
        const bool digit = c >= L'0' && c <= L'9';
        const bool symbol = (c >= L'!' && c <= L'/') || (c >= L':' && c <= L'@') ||
                            (c >= L'[' && c <= L'`') || (c >= L'{' && c <= L'~');
        if (!kana && !digit && !symbol) return std::nullopt;
        reading.push_back(c);
    }
    if (reading.empty()) return std::nullopt;
    return reading;
}

UserPartsOfSpeech UserPartsOfSpeech::Load(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return {};
    std::ostringstream text;
    text << input.rdbuf();
    return Parse(text.str());
}

UserPartsOfSpeech UserPartsOfSpeech::Parse(std::string_view text) {
    UserPartsOfSpeech parts;
    std::size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line.front() == '#') continue;
        const auto fields = SplitTabs(line);
        if (fields.size() < 4) continue;
        // The names are ASCII.
        const std::wstring name(fields[0].begin(), fields[0].end());
        const auto kind = KindFromName(name);
        const auto left = ParseNumber<std::uint16_t>(fields[1]);
        const auto right = ParseNumber<std::uint16_t>(fields[2]);
        const auto cost = ParseNumber<std::int32_t>(fields[3]);
        if (!left || !right || !cost) continue;
        if (kind) parts.entries_[*kind] = {*left, *right, *cost};
        if (name == L"number") parts.number_ = Entry{*left, *right, *cost};
    }
    return parts;
}

std::optional<UserPartsOfSpeech::Entry> UserPartsOfSpeech::For(UserWordKind kind) const noexcept {
    const auto found = entries_.find(kind);
    if (found == entries_.end()) return std::nullopt;
    return found->second;
}

void JapaneseUserDictionary::Set(const std::vector<UserWord>& words, const UserPartsOfSpeech& parts) {
    byReading_.clear();
    contextual_.clear();
    suggested_.clear();
    suppressed_.clear();
    longest_ = 0;
    size_ = 0;
    for (const auto& word : words) {
        if (word.reading.empty() || word.surface.empty()) continue;
        const std::wstring key = NeedsLookupNormalize(word.reading) ? FoldLookupKey(word.reading) : word.reading;
        if (word.action == UserWordAction::Suppress) {
            auto& surfaces = suppressed_[key];
            if (std::find(surfaces.begin(), surfaces.end(), word.surface) == surfaces.end()) {
                surfaces.push_back(word.surface);
                ++size_;
            }
            continue;
        }
        const auto part = parts.For(word.kind);
        if (!part) continue;
        if (word.action == UserWordAction::Suggest) {
            auto& entries = suggested_[key];
            const bool duplicate = std::any_of(entries.begin(), entries.end(),
                                               [&](const Entry& e) { return e.surface == word.surface; });
            if (!duplicate) {
                entries.push_back({key, word.surface, part->left, part->right, part->cost, false});
                ++size_;
            }
            continue;
        }
        if (word.action == UserWordAction::Auto) {
            auto& entries = contextual_[key];
            const bool duplicate = std::any_of(entries.begin(), entries.end(),
                                               [&](const Entry& e) { return e.surface == word.surface; });
            if (!duplicate) {
                entries.push_back({key, word.surface, part->left, part->right,
                                   part->cost + kContextualCostOffset, true});
                longest_ = std::max(longest_, key.size());
                ++size_;
            }
            continue;
        }
        auto& entries = byReading_[key];
        const bool duplicate = std::any_of(entries.begin(), entries.end(),
                                           [&](const Entry& e) { return e.surface == word.surface; });
        if (duplicate) continue;
        entries.push_back({key, word.surface, part->left, part->right, part->cost, false});
        longest_ = std::max(longest_, key.size());
        ++size_;
    }
}

const std::vector<JapaneseUserDictionary::Entry>* JapaneseUserDictionary::Exact(std::wstring_view reading) const {
    if (NeedsLookupNormalize(reading)) {
        const std::wstring folded = FoldLookupKey(reading);
        const auto found = byReading_.find(folded);
        return found == byReading_.end() ? nullptr : &found->second;
    }
    const auto found = byReading_.find(reading);
    return found == byReading_.end() ? nullptr : &found->second;
}

const std::vector<JapaneseUserDictionary::Entry>* JapaneseUserDictionary::Contextual(std::wstring_view reading) const {
    if (NeedsLookupNormalize(reading)) {
        const std::wstring folded = FoldLookupKey(reading);
        const auto found = contextual_.find(folded);
        return found == contextual_.end() ? nullptr : &found->second;
    }
    const auto found = contextual_.find(reading);
    return found == contextual_.end() ? nullptr : &found->second;
}

const std::vector<JapaneseUserDictionary::Entry>* JapaneseUserDictionary::Suggested(std::wstring_view reading) const {
    if (NeedsLookupNormalize(reading)) {
        const std::wstring folded = FoldLookupKey(reading);
        const auto found = suggested_.find(folded);
        return found == suggested_.end() ? nullptr : &found->second;
    }
    const auto found = suggested_.find(reading);
    return found == suggested_.end() ? nullptr : &found->second;
}

bool JapaneseUserDictionary::Suppresses(std::wstring_view reading, std::wstring_view surface) const {
    if (NeedsLookupNormalize(reading)) {
        const std::wstring folded = FoldLookupKey(reading);
        const auto found = suppressed_.find(folded);
        if (found == suppressed_.end()) return false;
        return std::find(found->second.begin(), found->second.end(), surface) != found->second.end();
    }
    const auto found = suppressed_.find(reading);
    if (found == suppressed_.end()) return false;
    return std::find(found->second.begin(), found->second.end(), surface) != found->second.end();
}

std::vector<const JapaneseUserDictionary::Entry*> JapaneseUserDictionary::StartingWith(std::wstring_view prefix,
                                                                                         bool suggested) const {
    std::vector<const Entry*> found;
    if (prefix.empty()) return found;
    const std::wstring folded = NeedsLookupNormalize(prefix) ? FoldLookupKey(prefix) : std::wstring{};
    const std::wstring_view key = folded.empty() ? prefix : std::wstring_view(folded);
    const auto collect = [&](const std::map<std::wstring, std::vector<Entry>, std::less<>>& words) {
        for (auto it = words.lower_bound(key); it != words.end(); ++it) {
            if (it->first.compare(0, key.size(), key) != 0) break;
            if (it->first.size() <= key.size()) continue;
            for (const auto& entry : it->second) found.push_back(&entry);
        }
    };
    if (suggested) {
        collect(contextual_);
        collect(suggested_);
    } else {
        collect(byReading_);
    }
    return found;
}

}  // namespace tekito::japanese
