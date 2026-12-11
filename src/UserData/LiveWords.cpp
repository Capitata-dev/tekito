#include "UserData/LiveWords.h"

#include "Foundation/DataPacks.h"
#include "Foundation/Utf8.h"
#include "Japanese/Text/KanaText.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace tekito::userdata {

namespace {

// Enough for any list a script keeps; more is passed over, so typing never
// waits on a runaway file.
constexpr std::uintmax_t kMostFileBytes = 4 * 1024 * 1024;
constexpr std::size_t kMostWords = 100000;
constexpr std::size_t kLongestReading = 64;
constexpr std::size_t kLongestWord = 200;

bool IsKana(wchar_t c) noexcept {
    return (c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC || c == 0x309D ||
           c == 0x309E || c == 0x30FD || c == 0x30FE;
}

bool IsLetterOrDigit(wchar_t c) noexcept {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}

std::wstring_view Trimmed(std::wstring_view text) noexcept {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\r')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\r')) text.remove_suffix(1);
    return text;
}

std::optional<LiveWord> ParseLine(std::wstring_view line) {
    if (line.empty() || line.front() == L'#') return std::nullopt;
    const auto tab = line.find(L'\t');
    if (tab == std::wstring_view::npos) return std::nullopt;
    const auto reading = Trimmed(line.substr(0, tab));
    auto rest = line.substr(tab + 1);
    // Columns after the word are for the user's own notes.
    if (const auto next = rest.find(L'\t'); next != std::wstring_view::npos) rest = rest.substr(0, next);
    const auto word = Trimmed(rest);
    if (reading.empty() || reading.size() > kLongestReading || word.empty() || word.size() > kLongestWord) {
        return std::nullopt;
    }
    if (std::any_of(word.begin(), word.end(), [](wchar_t c) { return c < 0x20 || c == 0x7F; })) return std::nullopt;
    if (std::all_of(reading.begin(), reading.end(), IsKana)) {
        return LiveWord{japanese::ToHiragana(reading), std::wstring(word), true};
    }
    const bool letters = std::all_of(reading.begin(), reading.end(), [](wchar_t c) {
        return IsLetterOrDigit(c) || c == L'\'' || c == L'-';
    });
    if (letters && std::any_of(reading.begin(), reading.end(), IsLetterOrDigit)) {
        return LiveWord{std::wstring(reading), std::wstring(word), false};
    }
    return std::nullopt;
}

}  // namespace

std::filesystem::path LiveWordsFolder() { return UserDataRoot() / L"live-words"; }

std::vector<LiveWord> ParseLiveWords(std::string_view utf8) {
    if (utf8.starts_with("\xEF\xBB\xBF")) utf8.remove_prefix(3);
    const auto text = utf8::DecodeLenient(utf8);
    std::vector<LiveWord> words;
    std::wstring_view rest = text;
    while (!rest.empty() && words.size() < kMostWords) {
        const auto end = rest.find(L'\n');
        const auto line = rest.substr(0, end);
        rest = end == std::wstring_view::npos ? std::wstring_view{} : rest.substr(end + 1);
        if (auto word = ParseLine(line)) words.push_back(*std::move(word));
    }
    return words;
}

bool LiveWordFiles::Refresh(std::chrono::steady_clock::time_point now, std::chrono::milliseconds interval) {
    if (lastLook_ && now - *lastLook_ < interval) return false;
    lastLook_ = now;
    std::vector<Seen> seen;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder_, error), end; !error && it != end; it.increment(error)) {
        const auto& path = it->path();
        if (path.extension() != L".tsv" && path.extension() != L".TSV") continue;
        std::error_code fileError;
        if (!it->is_regular_file(fileError) || fileError) continue;
        Seen file{path, it->file_size(fileError), it->last_write_time(fileError)};
        if (!fileError) seen.push_back(std::move(file));
    }
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.path < b.path; });
    if (seen == seen_) return false;
    seen_ = std::move(seen);
    std::vector<LiveWord> words;
    for (const auto& file : seen_) {
        if (file.size > kMostFileBytes || words.size() >= kMostWords) continue;
        std::ifstream stream(file.path, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        auto read = ParseLiveWords(bytes);
        read.resize(std::min(read.size(), kMostWords - words.size()));
        words.insert(words.end(), std::make_move_iterator(read.begin()), std::make_move_iterator(read.end()));
    }
    if (words == words_) return false;
    words_ = std::move(words);
    return true;
}

}  // namespace tekito::userdata
