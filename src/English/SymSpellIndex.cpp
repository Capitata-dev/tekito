#include "English/SymSpellIndex.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace tekito {
namespace {

constexpr char kBinaryMagic[4] = {'T', 'K', 'S', 'S'};
constexpr std::uint32_t kBinaryVersion = 1;

struct BinaryHeader {
    char magic[4];
    std::uint32_t version;
    std::uint64_t sourceTag;
    std::uint32_t wordCount;
    std::uint32_t stringBytes;
    std::uint64_t postingCount;
};
static_assert(sizeof(BinaryHeader) == 32);

std::uint64_t CurrentProcessId() noexcept {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(_getpid());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

// FNV-1a, 32 bits.
std::uint32_t HashOf(std::string_view text) noexcept {
    std::uint32_t hash = 2166136261u;
    for (const char c : text) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return hash;
}

// Emits FNV-1a hashes of `word` and every 1..maxDepth deletion of `word`
// without heap-allocating intermediate strings (word length is bounded in practice).
void CollectDeleteHashes(std::string_view word, std::size_t maxDepth,
                         std::vector<std::uint32_t>& hashes) {
    hashes.push_back(HashOf(word));
    if (maxDepth == 0 || word.empty()) return;

    const std::size_t n = word.size();
    // Depth 1: delete index i.
    for (std::size_t i = 0; i < n; ++i) {
        std::uint32_t h1 = 2166136261u;
        for (std::size_t k = 0; k < n; ++k) {
            if (k == i) continue;
            h1 ^= static_cast<unsigned char>(word[k]);
            h1 *= 16777619u;
        }
        hashes.push_back(h1);
        if (maxDepth >= 2) {
            // Depth 2: delete indices (i, j) with i < j (unique unordered pair).
            for (std::size_t j = i + 1; j < n; ++j) {
                std::uint32_t h2 = 2166136261u;
                for (std::size_t k = 0; k < n; ++k) {
                    if (k == i || k == j) continue;
                    h2 ^= static_cast<unsigned char>(word[k]);
                    h2 *= 16777619u;
                }
                hashes.push_back(h2);
            }
        }
    }
}

}  // namespace

std::size_t BoundedEditDistance(std::string_view left, std::string_view right, std::size_t limit) {
    if (left.size() > right.size() + limit || right.size() > left.size() + limit) {
        return limit + 1;
    }
    // Three rows: the one two back holds what a swap of two letters adds to.
    constexpr std::size_t kStackColumns = 64;
    std::array<std::size_t, 3 * kStackColumns> stack{};
    std::vector<std::size_t> heap;
    std::size_t* rows = stack.data();
    const std::size_t width = right.size() + 1;
    if (width > kStackColumns) {
        heap.resize(3 * width);
        rows = heap.data();
    }
    std::size_t* beforePrevious = rows;
    std::size_t* previous = rows + width;
    std::size_t* current = rows + 2 * width;
    for (std::size_t column = 0; column < width; ++column) previous[column] = column;
    for (std::size_t row = 1; row <= left.size(); ++row) {
        current[0] = row;
        std::size_t best = current[0];
        for (std::size_t column = 1; column < width; ++column) {
            current[column] = std::min({current[column - 1] + 1, previous[column] + 1,
                                        previous[column - 1] +
                                            (left[row - 1] == right[column - 1] ? 0 : 1)});
            if (row > 1 && column > 1 && left[row - 1] == right[column - 2] &&
                left[row - 2] == right[column - 1]) {
                current[column] = std::min(current[column], beforePrevious[column - 2] + 1);
            }
            best = std::min(best, current[column]);
        }
        if (best > limit) return limit + 1;
        std::swap(beforePrevious, previous);
        std::swap(previous, current);
    }
    return previous[right.size()];
}

void SymSpellIndex::Build(std::vector<std::string> words) {
    mappedFile_.Close();
    offsets_ = {};
    strings_ = {};
    postings_ = {};

    std::sort(words.begin(), words.end());
    words.erase(std::unique(words.begin(), words.end()), words.end());

    std::size_t totalBytes = 0;
    for (const auto& w : words) totalBytes += w.size();
    ownedOffsets_.clear();
    ownedOffsets_.reserve(words.size() + 1);
    ownedStrings_.clear();
    ownedStrings_.reserve(totalBytes);
    ownedOffsets_.push_back(0);
    for (const auto& w : words) {
        ownedStrings_.append(w);
        ownedOffsets_.push_back(static_cast<std::uint32_t>(ownedStrings_.size()));
    }
    words.clear();
    words.shrink_to_fit();

    ownedPostings_.clear();
    const std::size_t wordCount = ownedOffsets_.size() > 1 ? ownedOffsets_.size() - 1 : 0;
    ownedPostings_.reserve(wordCount * 40);

    std::vector<std::uint32_t> hashes;
    hashes.reserve(128);
    for (std::uint32_t index = 0; index < wordCount; ++index) {
        const std::uint32_t start = ownedOffsets_[index];
        const std::string_view word(ownedStrings_.data() + start, ownedOffsets_[index + 1] - start);
        hashes.clear();
        CollectDeleteHashes(word, kMaxSupportedDistance, hashes);
        std::sort(hashes.begin(), hashes.end());
        hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
        for (const auto h : hashes) ownedPostings_.push_back({h, index});
    }
    std::sort(ownedPostings_.begin(), ownedPostings_.end());
    ownedPostings_.erase(std::unique(ownedPostings_.begin(), ownedPostings_.end()), ownedPostings_.end());
    ownedPostings_.shrink_to_fit();

    offsets_ = ownedOffsets_;
    strings_ = ownedStrings_;
    postings_ = ownedPostings_;
}

bool SymSpellIndex::OpenMapped(const std::filesystem::path& path,
                               std::uint64_t expectedSourceTag) noexcept {
    try {
        MappedFile file;
        if (!file.Open(path) || file.Size() < sizeof(BinaryHeader)) return false;

        BinaryHeader hdr{};
        std::memcpy(&hdr, file.Data(), sizeof(hdr));
        if (std::memcmp(hdr.magic, kBinaryMagic, sizeof(kBinaryMagic)) != 0 ||
            hdr.version != kBinaryVersion ||
            hdr.sourceTag != expectedSourceTag ||
            hdr.wordCount == 0) {
            return false;
        }

        const std::uint64_t offsetsOff = sizeof(BinaryHeader);
        const std::uint64_t offsetsCount = static_cast<std::uint64_t>(hdr.wordCount) + 1ULL;
        const std::uint64_t offsetsBytes = offsetsCount * sizeof(std::uint32_t);
        const std::uint64_t stringsOff = offsetsOff + offsetsBytes;
        const std::uint64_t afterStrings = stringsOff + static_cast<std::uint64_t>(hdr.stringBytes);
        const std::uint64_t postingsOff = (afterStrings + 7ULL) & ~7ULL;
        if (hdr.postingCount > (std::numeric_limits<std::uint64_t>::max() - postingsOff) / sizeof(Posting)) {
            return false;
        }
        const std::uint64_t expectedSize = postingsOff + hdr.postingCount * sizeof(Posting);
        if (expectedSize != file.Size()) return false;

        const auto* base = file.Data();
        const auto* rawOffsets = reinterpret_cast<const std::uint32_t*>(base + offsetsOff);
        if (rawOffsets[0] != 0 || rawOffsets[hdr.wordCount] != hdr.stringBytes) return false;

        // Release any previously owned heap memory so the process keeps only
        // OS-shared mapped pages.
        std::vector<std::uint32_t>().swap(ownedOffsets_);
        std::string().swap(ownedStrings_);
        std::vector<Posting>().swap(ownedPostings_);

        mappedFile_ = std::move(file);
        const auto* mappedBase = mappedFile_.Data();
        offsets_ = std::span<const std::uint32_t>(
            reinterpret_cast<const std::uint32_t*>(mappedBase + offsetsOff),
            static_cast<std::size_t>(offsetsCount));
        strings_ = std::string_view(
            reinterpret_cast<const char*>(mappedBase + stringsOff),
            static_cast<std::size_t>(hdr.stringBytes));
        postings_ = std::span<const Posting>(
            reinterpret_cast<const Posting*>(mappedBase + postingsOff),
            static_cast<std::size_t>(hdr.postingCount));
        return true;
    } catch (...) {
        return false;
    }
}

bool SymSpellIndex::SaveBinary(const std::filesystem::path& path,
                               std::uint64_t sourceTag) const noexcept {
    if (!IsBuilt() || path.empty()) return false;
    try {
        static std::atomic<std::uint64_t> counter{0};
        if (path.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        auto tmp = path;
        tmp += L".tmp." + std::to_wstring(CurrentProcessId()) + L"." +
               std::to_wstring(++counter);

        BinaryHeader hdr{};
        std::memcpy(hdr.magic, kBinaryMagic, sizeof(kBinaryMagic));
        hdr.version = kBinaryVersion;
        hdr.sourceTag = sourceTag;
        hdr.wordCount = static_cast<std::uint32_t>(WordCount());
        hdr.stringBytes = static_cast<std::uint32_t>(strings_.size());
        hdr.postingCount = static_cast<std::uint64_t>(postings_.size());

        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
            out.write(reinterpret_cast<const char*>(offsets_.data()),
                      static_cast<std::streamsize>(offsets_.size() * sizeof(std::uint32_t)));
            out.write(strings_.data(), static_cast<std::streamsize>(strings_.size()));
            const std::size_t afterStrings =
                sizeof(BinaryHeader) + offsets_.size() * sizeof(std::uint32_t) + strings_.size();
            const std::size_t pad = (8 - (afterStrings & 7)) & 7;
            if (pad > 0) {
                static constexpr char zeros[8]{};
                out.write(zeros, static_cast<std::streamsize>(pad));
            }
            if (!postings_.empty()) {
                out.write(reinterpret_cast<const char*>(postings_.data()),
                          static_cast<std::streamsize>(postings_.size() * sizeof(Posting)));
            }
            if (!out.good()) {
                out.close();
                std::error_code rmEc;
                std::filesystem::remove(tmp, rmEc);
                return false;
            }
        }

        std::error_code renameEc;
        std::filesystem::rename(tmp, path, renameEc);
        if (renameEc) {
            // Another process may have already written and mapped the file;
            // clean up our temp file and check whether the target exists.
            std::error_code rmEc;
            std::filesystem::remove(tmp, rmEc);
            return std::filesystem::is_regular_file(path, rmEc);
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::size_t SymSpellIndex::LowerBoundWord(std::string_view key) const noexcept {
    std::size_t lo = 0;
    std::size_t hi = WordCount();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (WordAt(mid) < key) lo = mid + 1; else hi = mid;
    }
    return lo;
}

bool SymSpellIndex::Contains(std::string_view word) const noexcept {
    if (!IsBuilt() || word.empty()) return false;
    const std::size_t pos = LowerBoundWord(word);
    return pos < WordCount() && WordAt(pos) == word;
}

void SymSpellIndex::ForEachPrefix(std::string_view prefix, std::size_t maxResults,
                                  const std::function<void(std::string_view)>& visitor) const {
    if (!IsBuilt() || prefix.empty()) return;
    const std::size_t total = WordCount();
    std::size_t count = 0;
    for (std::size_t i = LowerBoundWord(prefix); i < total; ++i) {
        const std::string_view word = WordAt(i);
        if (!word.starts_with(prefix)) break;
        visitor(word);
        if (maxResults != 0 && ++count >= maxResults) return;
    }
}

std::vector<std::string_view> SymSpellIndex::Lookup(std::string_view query,
                                                     std::size_t maxDistance) const {
    std::vector<std::string_view> results;
    if (!IsBuilt() || query.empty()) return results;
    maxDistance = std::min(maxDistance, kMaxSupportedDistance);

    std::vector<std::uint32_t> queryHashes;
    queryHashes.reserve(128);
    CollectDeleteHashes(query, maxDistance, queryHashes);
    std::sort(queryHashes.begin(), queryHashes.end());
    queryHashes.erase(std::unique(queryHashes.begin(), queryHashes.end()), queryHashes.end());

    std::vector<std::uint32_t> candidateIndices;
    candidateIndices.reserve(256);
    for (const auto hash : queryHashes) {
        auto it = std::lower_bound(postings_.begin(), postings_.end(), Posting{hash, 0});
        for (; it != postings_.end() && it->hash == hash; ++it) {
            candidateIndices.push_back(it->word);
        }
    }
    std::sort(candidateIndices.begin(), candidateIndices.end());
    candidateIndices.erase(std::unique(candidateIndices.begin(), candidateIndices.end()),
                           candidateIndices.end());

    const std::size_t qLen = query.size();
    const std::size_t wordCount = WordCount();
    std::vector<std::pair<std::size_t, std::string_view>> found;
    found.reserve(std::min<std::size_t>(candidateIndices.size(), 128));
    for (const auto wordIndex : candidateIndices) {
        if (wordIndex >= wordCount) continue;
        const std::string_view word = WordAt(wordIndex);
        if (word.size() > qLen + maxDistance || qLen > word.size() + maxDistance) continue;
        const auto distance = BoundedEditDistance(query, word, maxDistance);
        if (distance <= maxDistance) found.emplace_back(distance, word);
    }
    // Nearest first, then by spelling (candidateIndices is already sorted by
    // word index, which is spelling order).
    std::stable_sort(found.begin(), found.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    results.reserve(found.size());
    for (const auto& [distance, word] : found) results.push_back(word);
    return results;
}

}  // namespace tekito
