#pragma once

#include "Japanese/Conversion/JapaneseConverter.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::japanese {

struct JapaneseLearningEntry {
    std::wstring reading;
    std::wstring surface;
    // Times the user settled on this surface for the reading, and times it
    // was offered first but the user chose something else.
    double selections{0};
    double rejections{0};
    std::uint64_t lastUsed{0};
};

// Mix: the user put a chunk's language right (picked the other language
// from the list), for the keys typed.
struct LanguageCorrection {
    std::wstring keys;
    double toEnglish{0};
    double toJapanese{0};
    std::uint64_t lastUsed{0};
};

// Which way the user writes each reading, learned from the phrases they
// commit. A surface chosen once moves to the top; one chosen many times is
// not displaced by a single different choice, since each time it is passed
// over counts half as much as a choice.
class JapaneseLearningStore final {
public:
    static constexpr std::size_t kMaxEntries = 20000;

    // The user committed `chosen` for `reading` when `shownFirst` was offered
    // first.
    void RecordChoice(std::wstring_view reading, std::wstring_view chosen, std::wstring_view shownFirst);
    // Candidates the user prefers for this reading go first, most preferred
    // first; the rest keep their order. `learned`: each candidate's text as
    // it is learned (without the number before a counter); as it is, by
    // default.
    void Reorder(std::wstring_view reading, std::vector<PhraseCandidate>& candidates,
                 std::wstring_view (*learned)(std::wstring_view) = nullptr) const;
    [[nodiscard]] double Preference(std::wstring_view reading, std::wstring_view surface) const;
    // Whether `surface` was learned for `reading`; Forget drops it (false if
    // it was not learned).
    [[nodiscard]] bool Contains(std::wstring_view reading, std::wstring_view surface) const {
        return Find(reading, surface) != nullptr;
    }
    bool Forget(std::wstring_view reading, std::wstring_view surface);
    // What the user chose for readings that start with `prefix` (and are
    // longer, unless `includeExact` is true), most preferred first.
    [[nodiscard]] std::vector<JapaneseLearningEntry> StartingWith(std::wstring_view prefix,
                                                                  std::size_t limit,
                                                                  bool includeExact = false) const;

    // Mix: the user took the chunk typed as `keys` as the other language
    // than the one offered first; how often, since the last time the other
    // way.
    void RecordLanguage(std::wstring_view keys, bool english);
    [[nodiscard]] const LanguageCorrection* Language(std::wstring_view keys) const;
    bool ForgetLanguage(std::wstring_view keys);
    bool AddLanguage(LanguageCorrection correction);  // for loading
    [[nodiscard]] std::vector<LanguageCorrection> Languages() const;

    // For loading; false if the entry is malformed.
    bool Add(JapaneseLearningEntry entry);
    [[nodiscard]] std::vector<JapaneseLearningEntry> Entries() const;
    [[nodiscard]] bool Empty() const noexcept { return entries_.empty() && languages_.empty(); }
    void Clear() noexcept;
    [[nodiscard]] bool Dirty() const noexcept { return dirty_; }
    void ClearDirty() noexcept { dirty_ = false; }

private:
    [[nodiscard]] static std::wstring Key(std::wstring_view reading, std::wstring_view surface);
    [[nodiscard]] const JapaneseLearningEntry* Find(std::wstring_view reading, std::wstring_view surface) const;
    void EvictOldest();

    std::map<std::wstring, JapaneseLearningEntry, std::less<>> entries_;
    std::map<std::wstring, LanguageCorrection, std::less<>> languages_;
    std::uint64_t clock_{0};
    bool dirty_{false};
};

}  // namespace tekito::japanese
