#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::userdata {

// Words the user's own files give, read again as soon as a file changes,
// so a script of theirs can keep words up to date (the weather, an AI's
// answer) while TEKITO itself stays offline. Every *.tsv file in the
// folder, UTF-8, a line each: reading <TAB> word; # starts a comment.
// They are offered as candidates, never put in by themselves.
struct LiveWord {
    // Hiragana (katakana is read as hiragana): a word for Japanese and Mix.
    // Letters and digits: a word for English.
    std::wstring reading;
    std::wstring word;
    bool japanese{false};

    friend bool operator==(const LiveWord&, const LiveWord&) = default;
};

// UserDataRoot()/live-words.
[[nodiscard]] std::filesystem::path LiveWordsFolder();

// The words of one file's text; lines that are no word are passed over.
[[nodiscard]] std::vector<LiveWord> ParseLiveWords(std::string_view utf8);

// The folder's files, read again when one is changed, added or taken away.
class LiveWordFiles final {
public:
    LiveWordFiles() : LiveWordFiles(LiveWordsFolder()) {}
    explicit LiveWordFiles(std::filesystem::path folder) : folder_(std::move(folder)) {}

    // Looks at the folder (no more often than every `interval`) and reads
    // the files again if they changed. True when the words did.
    bool Refresh(std::chrono::steady_clock::time_point now,
                 std::chrono::milliseconds interval = std::chrono::milliseconds(1000));
    [[nodiscard]] const std::vector<LiveWord>& Words() const noexcept { return words_; }
    [[nodiscard]] const std::filesystem::path& Folder() const noexcept { return folder_; }

private:
    struct Seen {
        std::filesystem::path path;
        std::uintmax_t size{0};
        std::filesystem::file_time_type time{};

        friend bool operator==(const Seen&, const Seen&) = default;
    };

    std::filesystem::path folder_;
    std::vector<Seen> seen_;
    std::optional<std::chrono::steady_clock::time_point> lastLook_;
    std::vector<LiveWord> words_;
};

}  // namespace tekito::userdata
