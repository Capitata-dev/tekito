#include "English/HomophoneIndex.h"

#include "Foundation/DataPacks.h"
#include "Foundation/MappedFile.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace tekito {
namespace {

constexpr double kMinHomophoneFrequency = 2.6;

bool IsAsciiWordChar(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || ch == '\'';
}

std::string ToAsciiLower(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch == L'\u2019') {
            out.push_back('\'');
            continue;
        }
        if (ch < 0 || ch > 0x7f) return {};
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::wstring ToWideAscii(std::string_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (char ch : text) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    return out;
}

void AppendUnique(std::vector<std::string>& vec, const std::string& item) {
    if (std::find(vec.begin(), vec.end(), item) == vec.end()) vec.push_back(item);
}

}  // namespace

HomophoneIndex::HomophoneIndex(std::filesystem::path pronunciationPath,
                               const IFrequencyProvider& frequencyProvider)
    : path_(AbsolutePath(std::move(pronunciationPath), DataPackRoot())),
      frequencyProvider_(frequencyProvider) {}

std::filesystem::path HomophoneIndex::DefaultPath() {
    const auto root = DataPackRoot();
    return root.empty() ? std::filesystem::path{} : FindDataPack(root, L"pronunciation") / L"pronunciations.tsv";
}

void HomophoneIndex::EnsureLoaded() const noexcept {
    std::call_once(loadOnce_, [this] {
        try {
            if (path_.empty()) return;
            MappedFile file;
            if (!file.Open(path_) || file.Size() == 0) return;

            const auto* base = reinterpret_cast<const char*>(file.Data());
            const std::size_t size = file.Size();
            std::size_t pos = 0;

            // Pass 1: bucket words by ARPAbet key without hitting frequency lookup
            // on the ~90% of pronunciations that are unique singletons.
            std::unordered_map<std::string, std::vector<std::string>> rawBuckets;
            rawBuckets.reserve(131072);

            while (pos < size) {
                const char* nl = static_cast<const char*>(std::memchr(base + pos, '\n', size - pos));
                const std::size_t end = nl ? static_cast<std::size_t>(nl - base) : size;
                std::string_view line(base + pos, end - pos);
                pos = nl ? end + 1 : size;
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                if (line.empty() || line.front() == '#') continue;

                const auto tab = line.find('\t');
                if (tab == std::string_view::npos || tab < 2) continue;
                const auto wordSv = line.substr(0, tab);
                bool okChars = true;
                for (char ch : wordSv) {
                    if (!IsAsciiWordChar(ch)) {
                        okChars = false;
                        break;
                    }
                }
                if (!okChars) continue;

                std::string_view rhs = line.substr(tab + 1);
                if (const auto hash = rhs.find('#'); hash != std::string_view::npos) {
                    rhs = rhs.substr(0, hash);
                }

                const std::string wordStr(wordSv);
                std::size_t vStart = 0;
                while (vStart <= rhs.size()) {
                    const auto bar = rhs.find('|', vStart);
                    const auto variant = bar == std::string_view::npos ? rhs.substr(vStart)
                                                                       : rhs.substr(vStart, bar - vStart);
                    vStart = bar == std::string_view::npos ? rhs.size() + 1 : bar + 1;

                    std::string exactKey;
                    std::string schwaKey;
                    std::size_t phonemeCount = 0;

                    std::size_t p = 0;
                    while (p < variant.size()) {
                        while (p < variant.size() && (variant[p] == ' ' || variant[p] == '\t')) ++p;
                        if (p >= variant.size()) break;
                        const std::size_t tokStart = p;
                        while (p < variant.size() && variant[p] != ' ' && variant[p] != '\t') ++p;
                        const auto tok = variant.substr(tokStart, p - tokStart);
                        if (tok.empty()) continue;

                        if (phonemeCount > 0) {
                            exactKey.push_back(' ');
                            schwaKey.push_back(' ');
                        }
                        ++phonemeCount;

                        const bool unstressed = tok.back() == '0';
                        const bool hasStress = unstressed || tok.back() == '1' || tok.back() == '2';
                        const auto stripped = hasStress ? tok.substr(0, tok.size() - 1) : tok;
                        exactKey.append(stripped);
                        if (unstressed) {
                            schwaKey.push_back('@');
                        } else {
                            schwaKey.append(stripped);
                        }
                    }

                    if (phonemeCount == 0) continue;
                    AppendUnique(rawBuckets["E:" + exactKey], wordStr);
                    if (phonemeCount >= 4 && schwaKey != exactKey) {
                        AppendUnique(rawBuckets["S:" + schwaKey], wordStr);
                    }
                }
            }

            // Pass 2: only score frequency for words in multi-word buckets.
            std::unordered_map<std::string, bool> commonCache;
            const auto isCommon = [&](const std::string& w) {
                auto [it, inserted] = commonCache.emplace(w, false);
                if (inserted) {
                    it->second = frequencyProvider_.Score(ToWideAscii(w)) >= kMinHomophoneFrequency;
                }
                return it->second;
            };

            for (auto& [key, words] : rawBuckets) {
                if (words.size() < 2) continue;
                std::vector<std::string> kept;
                for (auto& w : words) {
                    if (isCommon(w)) kept.push_back(std::move(w));
                }
                if (kept.size() < 2) continue;
                for (const auto& w : kept) {
                    AppendUnique(wordToKeys_[w], key);
                }
                keyToWords_.emplace(key, std::move(kept));
            }
        } catch (...) {
            wordToKeys_.clear();
            keyToWords_.clear();
        }
    });
}

std::vector<std::wstring> HomophoneIndex::Homophones(std::wstring_view lowerWord) const {
    EnsureLoaded();
    std::vector<std::wstring> result;
    const auto keyWord = ToAsciiLower(lowerWord);
    if (keyWord.size() < 2) return result;
    const auto it = wordToKeys_.find(keyWord);
    if (it == wordToKeys_.end()) return result;

    std::unordered_set<std::string> seen;
    seen.insert(keyWord);
    for (const auto& pronKey : it->second) {
        const auto bucket = keyToWords_.find(pronKey);
        if (bucket == keyToWords_.end()) continue;
        for (const auto& peer : bucket->second) {
            if (seen.insert(peer).second) {
                result.push_back(ToWideAscii(peer));
            }
        }
    }
    return result;
}

}  // namespace tekito
