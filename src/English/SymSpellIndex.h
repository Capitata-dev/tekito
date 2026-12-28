#pragma once

#include "Foundation/MappedFile.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

// Edit distance where two neighbouring letters swapped (teh, the) are one
// edit, as are a letter put in, left out or hit for another (optimal string
// alignment). Returns limit + 1 for anything past limit, as soon as it is.
[[nodiscard]] std::size_t BoundedEditDistance(std::string_view left, std::string_view right,
                                              std::size_t limit);

// Symmetric-delete fuzzy lookup (Garbe's SymSpell): finds indexed words
// within the given BoundedEditDistance, wherever in the word the edits fall,
// by matching precomputed deletions of the dictionary against deletions of
// the query. Unlike a prefix/first-character scan, this does not require the
// start of the word to be correct.
class SymSpellIndex final {
public:
    static constexpr std::size_t kMaxSupportedDistance = 2;

    SymSpellIndex() = default;
    SymSpellIndex(const SymSpellIndex&) = delete;
    SymSpellIndex& operator=(const SymSpellIndex&) = delete;

    // words: lowercase ASCII, ownership taken. Duplicate words are fine.
    void Build(std::vector<std::string> words);

    // Maps a previously serialized binary index (`TKSS` v1) read-only into
    // memory, releasing any heap-owned vectors so all processes share OS page
    // cache pages instead of rebuilding ~37 MB of postings per process.
    [[nodiscard]] bool OpenMapped(const std::filesystem::path& path,
                                  std::uint64_t expectedSourceTag) noexcept;

    // Atomically serializes the current index to `path` tagged with `sourceTag`.
    [[nodiscard]] bool SaveBinary(const std::filesystem::path& path,
                                  std::uint64_t sourceTag) const noexcept;

    [[nodiscard]] bool IsBuilt() const noexcept { return WordCount() > 0; }
    [[nodiscard]] bool IsMapped() const noexcept { return mappedFile_.Size() > 0; }

    // Exact lookup and prefix enumeration against the sorted word list.
    [[nodiscard]] bool Contains(std::string_view word) const noexcept;
    void ForEachPrefix(std::string_view prefix, std::size_t maxResults,
                       const std::function<void(std::string_view)>& visitor) const;

    // Returns indexed words within maxDistance (<= kMaxSupportedDistance) of
    // query, deduplicated, nearest first; the caller ranks results.
    [[nodiscard]] std::vector<std::string_view> Lookup(std::string_view query,
                                                        std::size_t maxDistance) const;

private:
    // Each word and each of its deletions as a 32-bit hash beside the word's
    // number, sorted: 8 bytes an entry (a map of the deletions' strings took
    // some 400 MB for the English lexicon, in every application TEKITO
    // runs in). A hash shared by chance only adds a word to check; the edit
    // distance decides.
    struct Posting {
        std::uint32_t hash;
        std::uint32_t word;
        auto operator<=>(const Posting&) const = default;
    };

    [[nodiscard]] std::size_t WordCount() const noexcept {
        return offsets_.size() > 1 ? offsets_.size() - 1 : 0;
    }
    [[nodiscard]] std::string_view WordAt(std::size_t index) const noexcept {
        const std::uint32_t start = offsets_[index];
        return strings_.substr(start, offsets_[index + 1] - start);
    }
    [[nodiscard]] std::size_t LowerBoundWord(std::string_view key) const noexcept;

    // Unified read-only views into either owned storage or mappedFile_.
    std::span<const std::uint32_t> offsets_;
    std::string_view strings_;
    std::span<const Posting> postings_;

    // Backing storage: either owned vectors (Build) or mappedFile_ (OpenMapped).
    std::vector<std::uint32_t> ownedOffsets_;
    std::string ownedStrings_;
    std::vector<Posting> ownedPostings_;
    MappedFile mappedFile_;
};

}  // namespace tekito
