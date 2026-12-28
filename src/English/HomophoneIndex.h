#pragma once

#include "English/RankingData.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tekito {

// Data-driven English homophone index built lazily from the pronunciation
// pack (ARPAbet). Groups common words sharing either an exact stress-stripped
// phoneme sequence or (for 4+ phoneme words) the same schwa-reduced sequence.
class HomophoneIndex final {
public:
    HomophoneIndex(std::filesystem::path pronunciationPath,
                   const IFrequencyProvider& frequencyProvider);

    [[nodiscard]] static std::filesystem::path DefaultPath();
    void Preload() const noexcept { EnsureLoaded(); }
    [[nodiscard]] std::vector<std::wstring> Homophones(std::wstring_view lowerWord) const;

private:
    void EnsureLoaded() const noexcept;

    std::filesystem::path path_;
    const IFrequencyProvider& frequencyProvider_;
    mutable std::once_flag loadOnce_;
    mutable std::unordered_map<std::string, std::vector<std::string>> wordToKeys_;
    mutable std::unordered_map<std::string, std::vector<std::string>> keyToWords_;
};

}  // namespace tekito
