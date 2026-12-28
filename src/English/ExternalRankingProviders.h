#pragma once

#include "Foundation/SortedTsv.h"
#include "English/RankingData.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tekito {

class ExternalFrequencyProvider final : public IFrequencyProvider {
public:
    explicit ExternalFrequencyProvider(std::filesystem::path path);

    [[nodiscard]] static std::filesystem::path DefaultPath();
    [[nodiscard]] static std::filesystem::path IndexPath(
        const std::filesystem::path& dataPath);
    [[nodiscard]] static bool BuildIndex(
        const std::filesystem::path& dataPath,
        const std::filesystem::path& indexPath = {},
        std::size_t stride = 256) noexcept;
    [[nodiscard]] bool IsLoaded() const noexcept { return loaded_; }
    [[nodiscard]] double Score(std::wstring_view word) const noexcept override;
    [[nodiscard]] bool CommonWordStartsWith(std::wstring_view prefix, double minimum,
                                            std::size_t limit = 2000) const noexcept override;
    // Summed over the whole file once, when first asked.
    [[nodiscard]] double TotalCount() const noexcept override;

private:
    std::filesystem::path path_;
    mutable std::once_flag totalOnce_;
    mutable double total_{0.0};
    // Byte ranges [begin, end) for each 2-letter ASCII prefix ('aa'..'zz'),
    // captured during TotalCount()'s single pass so Score() searches ~8 KB
    // instead of the full 5.7 MB table.
    mutable std::array<std::pair<std::size_t, std::size_t>, 26 * 26> prefixBounds_{};
    mutable std::atomic<bool> prefixReady_{false};
    // Mapped and searched in place: correction asks for hundreds of words
    // per key, and reading each from the file took about 50 us.
    SortedTsv table_;
    bool loaded_{false};
};

class ExternalPhraseContextProvider final : public IPhraseContextProvider {
public:
    explicit ExternalPhraseContextProvider(std::filesystem::path path);

    [[nodiscard]] static std::filesystem::path DefaultPath();
    [[nodiscard]] static std::filesystem::path IndexPath(
        const std::filesystem::path& dataPath);
    [[nodiscard]] static bool BuildIndex(
        const std::filesystem::path& dataPath,
        const std::filesystem::path& indexPath = {},
        std::size_t stride = 256) noexcept;
    [[nodiscard]] bool IsLoaded() const noexcept { return loaded_; }
    [[nodiscard]] double Score(std::wstring_view word,
                               std::wstring_view context) const noexcept override;
    [[nodiscard]] std::vector<std::wstring> Following(std::wstring_view context, std::wstring_view prefix,
                                                      std::size_t limit) const override;
    [[nodiscard]] PhraseCounts Counts(std::wstring_view word, std::wstring_view context) const noexcept override;

private:
    struct ContextInfo {
        double total{0.0};
        double kinds{0.0};
        std::size_t begin{0};
        std::size_t end{0};
    };

    struct TransparentHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
    };

    struct PairCacheSlot {
        std::uint64_t hash{0};
        double score{0.0};
        std::uint8_t ctxLen{0};
        std::uint8_t wordLen{0};
        char buf[46]{};
    };
    static constexpr std::size_t kPairCacheSize = 4096;

    [[nodiscard]] std::size_t LineStart(std::size_t at) const noexcept;
    [[nodiscard]] std::string_view PairKeyAt(std::size_t lineStart) const noexcept;
    [[nodiscard]] std::size_t LowerBoundInRange(std::string_view key,
                                                std::size_t lo,
                                                std::size_t hi) const noexcept;
    [[nodiscard]] double LookupScoreAscii(std::string_view asciiContext,
                                          std::string_view asciiWord,
                                          std::size_t rangeLo,
                                          std::size_t rangeHi) const noexcept;
    [[nodiscard]] ContextInfo ContextInfoFor(std::string_view asciiContext) const;

    std::filesystem::path path_;
    MappedFile mappedFile_;
    // Optional precomputed summary (context\ttotal\tkinds\tbegin\tend) for
    // high-fanout contexts so cold-start ContextInfoFor() avoids scanning
    // tens of thousands of rows.
    SortedTsv totalsTable_;
    mutable std::mutex totalsMutex_;
    mutable std::unordered_map<std::string, ContextInfo, TransparentHash, std::equal_to<>> totals_;
    mutable std::mutex pairMutex_;
    mutable std::unique_ptr<std::array<PairCacheSlot, kPairCacheSize>> pairCache_;
    bool loaded_{false};
};

}  // namespace tekito
