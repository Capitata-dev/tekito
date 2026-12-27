#include "English/SymSpellIndex.h"

#include <algorithm>
#include <array>
#include <functional>
#include <unordered_set>
#include <utility>

namespace tekito {
namespace {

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
    words_ = std::move(words);
    std::sort(words_.begin(), words_.end());
    words_.erase(std::unique(words_.begin(), words_.end()), words_.end());

    postings_.clear();
    postings_.reserve(words_.size() * 40);

    std::vector<std::uint32_t> hashes;
    hashes.reserve(128);
    for (std::uint32_t index = 0; index < words_.size(); ++index) {
        hashes.clear();
        CollectDeleteHashes(words_[index], kMaxSupportedDistance, hashes);
        std::sort(hashes.begin(), hashes.end());
        hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
        for (const auto h : hashes) postings_.push_back({h, index});
    }
    std::sort(postings_.begin(), postings_.end());
    postings_.erase(std::unique(postings_.begin(), postings_.end()), postings_.end());
    postings_.shrink_to_fit();
}

bool SymSpellIndex::Contains(std::string_view word) const noexcept {
    if (words_.empty() || word.empty()) return false;
    return std::binary_search(words_.begin(), words_.end(), word);
}

void SymSpellIndex::ForEachPrefix(std::string_view prefix, std::size_t maxResults,
                                  const std::function<void(std::string_view)>& visitor) const {
    if (words_.empty() || prefix.empty()) return;
    auto it = std::lower_bound(words_.begin(), words_.end(), prefix);
    std::size_t count = 0;
    for (; it != words_.end() && it->starts_with(prefix); ++it) {
        visitor(*it);
        if (maxResults != 0 && ++count >= maxResults) return;
    }
}

std::vector<std::string_view> SymSpellIndex::Lookup(std::string_view query,
                                                     std::size_t maxDistance) const {
    std::vector<std::string_view> results;
    if (words_.empty() || query.empty()) return results;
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
    std::vector<std::pair<std::size_t, std::string_view>> found;
    found.reserve(std::min<std::size_t>(candidateIndices.size(), 128));
    for (const auto wordIndex : candidateIndices) {
        const auto& word = words_[wordIndex];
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
