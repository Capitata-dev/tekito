#include "English/ExternalRankingProviders.h"

#include "Foundation/DataPacks.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <string_view>

namespace tekito {
namespace {

constexpr std::string_view kFrequencyHeader = "TEKITO_FREQUENCY_INDEX_V1";
constexpr std::string_view kPhraseHeader = "TEKITO_PHRASE_INDEX_V1";

std::string ToAscii(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (const wchar_t ch : value) {
        if (ch < 0 || ch > 0x7f) return {};
        result.push_back(static_cast<char>(std::towlower(ch)));
    }
    return result;
}

std::string KeyFor(std::string_view first, std::string_view second = {}) {
    return second.empty() ? std::string(first) : std::string(first) + '\t' + std::string(second);
}

bool BuildIndexFile(const std::filesystem::path& dataPath,
                    const std::filesystem::path& requestedIndexPath,
                    std::string_view header, std::size_t stride,
                    bool phrase) noexcept {
    if (dataPath.empty() || stride == 0) return false;
    try {
        const auto data = AbsolutePath(dataPath, DataPackRoot());
        auto index = requestedIndexPath.empty() ? std::filesystem::path{} : AbsolutePath(requestedIndexPath, DataPackRoot());
        if (index.empty() && !data.empty()) {
            index = data;
            index += L".idx";
        }
        std::ifstream input(data, std::ios::binary);
        if (!input || index.empty()) return false;
        if (index.has_parent_path()) std::filesystem::create_directories(index.parent_path());
        std::ofstream output(index, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output << header << '\n';
        std::string line;
        std::size_t row = 0;
        std::string previous;
        while (true) {
            const auto offset = input.tellg();
            if (!std::getline(input, line)) break;
            if (line.empty() || line.front() == '#') continue;
            const auto firstEnd = line.find('\t');
            const auto secondEnd = phrase ? line.find('\t', firstEnd + 1) : std::string::npos;
            if (firstEnd == std::string::npos || (phrase && secondEnd == std::string::npos)) continue;
            const auto first = line.substr(0, firstEnd);
            const auto second = phrase ? line.substr(firstEnd + 1, secondEnd - firstEnd - 1) : std::string{};
            const auto key = KeyFor(first, second);
            if (!previous.empty() && key < previous) return false;
            previous = key;
            if ((row++ % stride) == 0) output << static_cast<std::uint64_t>(offset) << '\t' << key << '\n';
        }
        return static_cast<bool>(output) && row != 0;
    } catch (...) {
        return false;
    }
}

}  // namespace

ExternalFrequencyProvider::ExternalFrequencyProvider(std::filesystem::path path)
    : path_(AbsolutePath(std::move(path), DataPackRoot())) {
    loaded_ = !path_.empty() && table_.Open(path_);
}

std::filesystem::path ExternalFrequencyProvider::DefaultPath() {
    const auto root = DataPackRoot();
    return root.empty() ? std::filesystem::path{} : FindDataPack(root, L"frequency") / L"word-scores.tsv";
}

std::filesystem::path ExternalFrequencyProvider::IndexPath(const std::filesystem::path& dataPath) {
    if (dataPath.empty()) return {};
    auto result = dataPath;
    result += L".idx";
    return result;
}

bool ExternalFrequencyProvider::BuildIndex(const std::filesystem::path& dataPath,
                                           const std::filesystem::path& indexPath,
                                           std::size_t stride) noexcept {
    return BuildIndexFile(dataPath, indexPath, kFrequencyHeader, stride, false);
}

double ExternalFrequencyProvider::TotalCount() const noexcept {
    if (!loaded_) return 0.0;
    try {
        std::call_once(totalOnce_, [this] {
            const std::string_view raw = table_.RawBytes();
            const char* base = raw.data();
            const std::size_t size = raw.size();
            double total = 0.0;
            std::size_t pos = 0;
            while (pos < size) {
                const std::size_t lineStart = pos;
                const char* nl = static_cast<const char*>(std::memchr(base + pos, '\n', size - pos));
                const std::size_t end = nl ? static_cast<std::size_t>(nl - base) : size;
                const char* line = base + lineStart;
                std::size_t len = end - lineStart;
                const std::size_t nextPos = nl ? end + 1 : size;
                pos = nextPos;
                if (len > 0 && line[len - 1] == '\r') --len;
                const char* tab = static_cast<const char*>(std::memchr(line, '\t', len));
                if (!tab) continue;
                const std::size_t keyLen = static_cast<std::size_t>(tab - line);
                if (keyLen >= 2) {
                    const unsigned char c0 = static_cast<unsigned char>(line[0]);
                    const unsigned char c1 = static_cast<unsigned char>(line[1]);
                    if (c0 >= 'a' && c0 <= 'z' && c1 >= 'a' && c1 <= 'z') {
                        auto& range = prefixBounds_[static_cast<std::size_t>((c0 - 'a') * 26 + (c1 - 'a'))];
                        if (range.second == 0) range.first = lineStart;
                        range.second = nextPos;
                    }
                }
                const char* scoreStart = tab + 1;
                const char* lineEnd = line + len;
                double score = 0.0;
                if (std::from_chars(scoreStart, lineEnd, score).ec == std::errc{}) {
                    total += std::pow(10.0, score);
                }
            }
            total_ = total;
            prefixReady_.store(true, std::memory_order_release);
        });
    } catch (...) {
        return 0.0;
    }
    return total_;
}

double ExternalFrequencyProvider::Score(std::wstring_view word) const noexcept {
    if (!loaded_ || word.empty()) return 0.0;
    char stackBuf[64];
    std::string heapBuf;
    std::string_view ascii;
    if (word.size() <= sizeof(stackBuf)) {
        for (std::size_t i = 0; i < word.size(); ++i) {
            const wchar_t ch = word[i];
            if (ch < 0 || ch > 0x7f) return 0.0;
            stackBuf[i] = static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
        }
        ascii = std::string_view(stackBuf, word.size());
    } else {
        heapBuf = ToAscii(word);
        if (heapBuf.empty()) return 0.0;
        ascii = heapBuf;
    }
    std::optional<std::string_view> val;
    if (prefixReady_.load(std::memory_order_acquire) && ascii.size() >= 2) {
        const unsigned char c0 = static_cast<unsigned char>(ascii[0]);
        const unsigned char c1 = static_cast<unsigned char>(ascii[1]);
        if (c0 >= 'a' && c0 <= 'z' && c1 >= 'a' && c1 <= 'z') {
            const auto [lo, hi] = prefixBounds_[static_cast<std::size_t>((c0 - 'a') * 26 + (c1 - 'a'))];
            if (hi == 0) return 0.0;
            val = table_.FirstValueInRange(ascii, lo, hi);
        } else {
            val = table_.FirstValue(ascii);
        }
    } else {
        val = table_.FirstValue(ascii);
    }
    if (!val) return 0.0;
    double score = 0.0;
    std::from_chars(val->data(), val->data() + val->size(), score);
    return score;
}

bool ExternalFrequencyProvider::CommonWordStartsWith(std::wstring_view prefix, double minimum,
                                                     std::size_t limit) const noexcept {
    if (!loaded_ || prefix.empty()) return false;
    bool found = false;
    std::size_t seen = 0;
    try {
        table_.ForEachRowStartingWith(ToAscii(prefix), [&](const std::vector<std::string_view>& fields) {
            double score = 0.0;
            if (fields.size() >= 2) std::from_chars(fields[1].data(), fields[1].data() + fields[1].size(), score);
            found = score >= minimum;
            return !found && ++seen < limit;
        });
    } catch (...) {
        return false;
    }
    return found;
}

ExternalPhraseContextProvider::ExternalPhraseContextProvider(std::filesystem::path path)
    : path_(AbsolutePath(std::move(path), DataPackRoot())) {
    std::error_code error;
    loaded_ = !path_.empty() && std::filesystem::is_regular_file(path_, error) && mappedFile_.Open(path_) &&
              mappedFile_.Size() > 0;
    if (loaded_) {
        totalsTable_.Open(path_.parent_path() / L"context-totals.tsv");
        pairCache_ = std::make_unique<std::array<PairCacheSlot, kPairCacheSize>>();
    }
}

std::filesystem::path ExternalPhraseContextProvider::DefaultPath() {
    const auto root = DataPackRoot();
    return root.empty() ? std::filesystem::path{} : FindDataPack(root, L"phrase") / L"context-scores.tsv";
}

std::filesystem::path ExternalPhraseContextProvider::IndexPath(const std::filesystem::path& dataPath) {
    if (dataPath.empty()) return {};
    auto result = dataPath;
    result += L".idx";
    return result;
}

bool ExternalPhraseContextProvider::BuildIndex(const std::filesystem::path& dataPath,
                                                const std::filesystem::path& indexPath,
                                                std::size_t stride) noexcept {
    return BuildIndexFile(dataPath, indexPath, kPhraseHeader, stride, true);
}

std::size_t ExternalPhraseContextProvider::LineStart(std::size_t at) const noexcept {
    if (at == 0) return 0;
    const auto* data = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t size = mappedFile_.Size();
    const char* nl = static_cast<const char*>(std::memchr(data + at - 1, '\n', size - (at - 1)));
    return nl ? static_cast<std::size_t>(nl - data) + 1 : size;
}

std::string_view ExternalPhraseContextProvider::PairKeyAt(std::size_t lineStart) const noexcept {
    const auto* data = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t size = mappedFile_.Size();
    const char* p = data + lineStart;
    const std::size_t rem = size - lineStart;
    const char* nl = static_cast<const char*>(std::memchr(p, '\n', rem));
    const std::size_t lineLen = nl ? static_cast<std::size_t>(nl - p) : rem;
    const char* tab1 = static_cast<const char*>(std::memchr(p, '\t', lineLen));
    if (!tab1) return {p, lineLen};
    const std::size_t after1 = static_cast<std::size_t>(tab1 - p) + 1;
    const char* tab2 = static_cast<const char*>(std::memchr(p + after1, '\t', lineLen - after1));
    const char* end = tab2 ? tab2 : p + lineLen;
    if (end > p && end[-1] == '\r') --end;
    return {p, static_cast<std::size_t>(end - p)};
}

std::size_t ExternalPhraseContextProvider::LowerBoundInRange(std::string_view key,
                                                             std::size_t lo,
                                                             std::size_t hi) const noexcept {
    const std::size_t endBound = std::min(hi, mappedFile_.Size());
    if (lo >= endBound) return endBound;
    std::size_t left = lo, right = endBound;
    while (left < right) {
        const std::size_t mid = left + (right - left) / 2;
        const std::size_t start = LineStart(mid);
        if (start >= endBound || PairKeyAt(start) >= key) right = mid; else left = mid + 1;
    }
    return std::min(LineStart(left), endBound);
}

double ExternalPhraseContextProvider::LookupScoreAscii(std::string_view asciiContext,
                                                       std::string_view asciiWord,
                                                       std::size_t rangeLo,
                                                       std::size_t rangeHi) const noexcept {
    if (!loaded_ || asciiContext.empty() || asciiWord.empty()) return 0.0;
    const bool cacheable = pairCache_ != nullptr && asciiContext.size() + asciiWord.size() <= 46;
    std::uint64_t pairHash = 0;
    if (cacheable) {
        std::uint64_t h = 14695981039346656037ULL;
        for (const char c : asciiContext) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        h = (h ^ static_cast<unsigned char>('\t')) * 1099511628211ULL;
        for (const char c : asciiWord) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        pairHash = h == 0 ? 1 : h;
        std::lock_guard lock(pairMutex_);
        const auto& slot = (*pairCache_)[pairHash & (kPairCacheSize - 1)];
        if (slot.hash == pairHash && slot.ctxLen == asciiContext.size() && slot.wordLen == asciiWord.size() &&
            std::memcmp(slot.buf, asciiContext.data(), asciiContext.size()) == 0 &&
            std::memcmp(slot.buf + asciiContext.size(), asciiWord.data(), asciiWord.size()) == 0) {
            return slot.score;
        }
    }

    double result = 0.0;
    if (rangeLo < rangeHi) {
        char stackBuf[128];
        std::string heapBuf;
        std::string_view key;
        const std::size_t keyLen = asciiContext.size() + 1 + asciiWord.size();
        if (keyLen <= sizeof(stackBuf)) {
            std::memcpy(stackBuf, asciiContext.data(), asciiContext.size());
            stackBuf[asciiContext.size()] = '\t';
            std::memcpy(stackBuf + asciiContext.size() + 1, asciiWord.data(), asciiWord.size());
            key = std::string_view(stackBuf, keyLen);
        } else {
            heapBuf.reserve(keyLen);
            heapBuf.append(asciiContext);
            heapBuf.push_back('\t');
            heapBuf.append(asciiWord);
            key = heapBuf;
        }
        const std::size_t endBound = std::min(rangeHi, mappedFile_.Size());
        const std::size_t start = LowerBoundInRange(key, rangeLo, endBound);
        if (start < endBound) {
            const auto* data = reinterpret_cast<const char*>(mappedFile_.Data());
            if (endBound - start > keyLen && std::memcmp(data + start, key.data(), keyLen) == 0 &&
                data[start + keyLen] == '\t') {
                const char* scoreStart = data + start + keyLen + 1;
                const std::size_t rem = endBound - (start + keyLen + 1);
                const char* nl = static_cast<const char*>(std::memchr(scoreStart, '\n', rem));
                const char* scoreEnd = nl ? nl : scoreStart + rem;
                if (scoreEnd > scoreStart && scoreEnd[-1] == '\r') --scoreEnd;
                std::from_chars(scoreStart, scoreEnd, result);
            }
        }
    }

    if (cacheable) {
        std::lock_guard lock(pairMutex_);
        auto& slot = (*pairCache_)[pairHash & (kPairCacheSize - 1)];
        slot.hash = pairHash;
        slot.score = result;
        slot.ctxLen = static_cast<std::uint8_t>(asciiContext.size());
        slot.wordLen = static_cast<std::uint8_t>(asciiWord.size());
        std::memcpy(slot.buf, asciiContext.data(), asciiContext.size());
        std::memcpy(slot.buf + asciiContext.size(), asciiWord.data(), asciiWord.size());
    }
    return result;
}

double ExternalPhraseContextProvider::Score(std::wstring_view word,
                                             std::wstring_view context) const noexcept {
    if (!loaded_ || word.empty() || context.empty()) return 0.0;
    char ctxBuf[64], wordBuf[64];
    std::string ctxHeap, wordHeap;
    std::string_view asciiContext, asciiWord;
    if (context.size() <= sizeof(ctxBuf)) {
        for (std::size_t i = 0; i < context.size(); ++i) {
            const wchar_t ch = context[i];
            if (ch < 0 || ch > 0x7f) return 0.0;
            ctxBuf[i] = static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
        }
        asciiContext = std::string_view(ctxBuf, context.size());
    } else {
        ctxHeap = ToAscii(context);
        if (ctxHeap.empty()) return 0.0;
        asciiContext = ctxHeap;
    }
    if (word.size() <= sizeof(wordBuf)) {
        for (std::size_t i = 0; i < word.size(); ++i) {
            const wchar_t ch = word[i];
            if (ch < 0 || ch > 0x7f) return 0.0;
            wordBuf[i] = static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
        }
        asciiWord = std::string_view(wordBuf, word.size());
    } else {
        wordHeap = ToAscii(word);
        if (wordHeap.empty()) return 0.0;
        asciiWord = wordHeap;
    }
    std::size_t lo = 0;
    std::size_t hi = mappedFile_.Size();
    {
        std::lock_guard lock(totalsMutex_);
        if (const auto it = totals_.find(asciiContext); it != totals_.end()) {
            lo = it->second.begin;
            hi = it->second.end;
        }
    }
    return LookupScoreAscii(asciiContext, asciiWord, lo, hi);
}

ExternalPhraseContextProvider::ContextInfo ExternalPhraseContextProvider::ContextInfoFor(
    std::string_view asciiContext) const {
    {
        std::lock_guard lock(totalsMutex_);
        if (const auto it = totals_.find(asciiContext); it != totals_.end()) return it->second;
    }

    const auto* data = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t size = mappedFile_.Size();
    ContextInfo info{};
    bool fromTable = false;

    if (totalsTable_.IsOpen()) {
        if (const auto rest = totalsTable_.FirstRest(asciiContext)) {
            const char* p = rest->data();
            const char* end = p + rest->size();
            const char* t1 = static_cast<const char*>(std::memchr(p, '\t', static_cast<std::size_t>(end - p)));
            const char* t2 = t1 ? static_cast<const char*>(std::memchr(t1 + 1, '\t', static_cast<std::size_t>(end - (t1 + 1)))) : nullptr;
            const char* t3 = t2 ? static_cast<const char*>(std::memchr(t2 + 1, '\t', static_cast<std::size_t>(end - (t2 + 1)))) : nullptr;
            if (t1 && t2 && t3) {
                double total = 0.0, kinds = 0.0;
                std::size_t beginOff = 0, endOff = 0;
                const auto r1 = std::from_chars(p, t1, total);
                const auto r2 = std::from_chars(t1 + 1, t2, kinds);
                const auto r3 = std::from_chars(t2 + 1, t3, beginOff);
                const auto r4 = std::from_chars(t3 + 1, end, endOff);
                if (r1.ec == std::errc{} && r2.ec == std::errc{} && r3.ec == std::errc{} && r4.ec == std::errc{} &&
                    beginOff < endOff && endOff <= size &&
                    (beginOff == 0 || data[beginOff - 1] == '\n') &&
                    (endOff == size || data[endOff - 1] == '\n') &&
                    endOff - beginOff > asciiContext.size() &&
                    std::memcmp(data + beginOff, asciiContext.data(), asciiContext.size()) == 0 &&
                    data[beginOff + asciiContext.size()] == '\t') {
                    info = {total, kinds, beginOff, endOff};
                    fromTable = true;
                }
            }
        }
    }

    if (!fromTable) {
        char prefixBuf[80];
        std::string prefixHeap;
        std::string_view prefix;
        if (asciiContext.size() + 1 <= sizeof(prefixBuf)) {
            std::memcpy(prefixBuf, asciiContext.data(), asciiContext.size());
            prefixBuf[asciiContext.size()] = '\t';
            prefix = std::string_view(prefixBuf, asciiContext.size() + 1);
        } else {
            prefixHeap.reserve(asciiContext.size() + 1);
            prefixHeap.append(asciiContext);
            prefixHeap.push_back('\t');
            prefix = prefixHeap;
        }
        std::size_t pos = LowerBoundInRange(prefix, 0, size);
        const std::size_t beginOff = pos;
        double total = 0.0;
        double kinds = 0.0;
        while (pos < size) {
            if (size - pos < prefix.size() || std::memcmp(data + pos, prefix.data(), prefix.size()) != 0) break;
            const char* nl = static_cast<const char*>(std::memchr(data + pos, '\n', size - pos));
            const std::size_t end = nl ? static_cast<std::size_t>(nl - data) : size;
            const char* afterCtx = data + pos + prefix.size();
            const std::size_t rem = end - (pos + prefix.size());
            const char* tab2 = static_cast<const char*>(std::memchr(afterCtx, '\t', rem));
            if (tab2) {
                const char* scoreStart = tab2 + 1;
                const char* scoreEnd = data + end;
                if (scoreEnd > scoreStart && scoreEnd[-1] == '\r') --scoreEnd;
                double score = 0.0;
                if (std::from_chars(scoreStart, scoreEnd, score).ec == std::errc{}) {
                    total += std::pow(10.0, score / 10.0);
                    kinds += 1.0;
                }
            }
            pos = nl ? end + 1 : size;
        }
        info = {total, kinds, beginOff, pos};
    }

    constexpr std::size_t kMostTotals = 200000;
    std::lock_guard lock(totalsMutex_);
    if (totals_.size() >= kMostTotals) totals_.clear();
    totals_.emplace(std::string(asciiContext), info);
    return info;
}

PhraseCounts ExternalPhraseContextProvider::Counts(std::wstring_view word, std::wstring_view context) const noexcept {
    // Scores are ten times log10 of the count.
    if (!loaded_ || word.empty() || context.empty()) return {};
    try {
        char ctxBuf[64], wordBuf[64];
        std::string ctxHeap, wordHeap;
        std::string_view asciiContext, asciiWord;
        if (context.size() <= sizeof(ctxBuf)) {
            for (std::size_t i = 0; i < context.size(); ++i) {
                const wchar_t ch = context[i];
                if (ch < 0 || ch > 0x7f) return {};
                ctxBuf[i] = static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
            }
            asciiContext = std::string_view(ctxBuf, context.size());
        } else {
            ctxHeap = ToAscii(context);
            if (ctxHeap.empty()) return {};
            asciiContext = ctxHeap;
        }
        if (word.size() <= sizeof(wordBuf)) {
            for (std::size_t i = 0; i < word.size(); ++i) {
                const wchar_t ch = word[i];
                if (ch < 0 || ch > 0x7f) return {};
                wordBuf[i] = static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
            }
            asciiWord = std::string_view(wordBuf, word.size());
        } else {
            wordHeap = ToAscii(word);
            if (wordHeap.empty()) return {};
            asciiWord = wordHeap;
        }
        const auto info = ContextInfoFor(asciiContext);
        if (info.total <= 0.0) return {};
        const double pair = LookupScoreAscii(asciiContext, asciiWord, info.begin, info.end);
        return {pair > 0.0 ? std::pow(10.0, pair / 10.0) : 0.0, info.total, info.kinds};
    } catch (...) {
        return {};
    }
}

std::vector<std::wstring> ExternalPhraseContextProvider::Following(std::wstring_view context,
                                                                   std::wstring_view prefix,
                                                                   std::size_t limit) const {
    if (!loaded_ || context.empty() || prefix.empty() || limit == 0) return {};
    const auto asciiContext = ToAscii(context);
    const auto asciiPrefix = ToAscii(prefix);
    if (asciiContext.empty() || asciiPrefix.empty()) return {};

    std::string searchPrefix;
    searchPrefix.reserve(asciiContext.size() + 1 + asciiPrefix.size());
    searchPrefix.append(asciiContext);
    searchPrefix.push_back('\t');
    searchPrefix.append(asciiPrefix);

    const auto info = ContextInfoFor(asciiContext);
    if (info.begin >= info.end) return {};

    const auto* data = reinterpret_cast<const char*>(mappedFile_.Data());
    const std::size_t endBound = std::min(info.end, mappedFile_.Size());
    std::size_t pos = LowerBoundInRange(searchPrefix, info.begin, endBound);
    struct FoundWord {
        std::string_view word;
        double score;
    };
    std::vector<FoundWord> found;
    const std::size_t wordOff = asciiContext.size() + 1;
    while (pos < endBound) {
        if (endBound - pos < searchPrefix.size() ||
            std::memcmp(data + pos, searchPrefix.data(), searchPrefix.size()) != 0) {
            break;
        }
        const char* nl = static_cast<const char*>(std::memchr(data + pos, '\n', endBound - pos));
        const std::size_t end = nl ? static_cast<std::size_t>(nl - data) : endBound;
        const char* wStart = data + pos + wordOff;
        const std::size_t rem = end - (pos + wordOff);
        const char* tab2 = static_cast<const char*>(std::memchr(wStart, '\t', rem));
        if (tab2) {
            const std::string_view w(wStart, static_cast<std::size_t>(tab2 - wStart));
            if (w.size() > asciiPrefix.size()) {
                const char* sStart = tab2 + 1;
                const char* sEnd = data + end;
                if (sEnd > sStart && sEnd[-1] == '\r') --sEnd;
                double score = 0.0;
                if (std::from_chars(sStart, sEnd, score).ec == std::errc{}) {
                    found.push_back({w, score});
                }
            }
        }
        pos = nl ? end + 1 : endBound;
    }
    const auto count = std::min(limit, found.size());
    std::partial_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(count), found.end(),
                      [](const FoundWord& left, const FoundWord& right) { return left.score > right.score; });
    std::vector<std::wstring> words;
    words.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        words.emplace_back(found[index].word.begin(), found[index].word.end());
    }
    return words;
}

}  // namespace tekito
