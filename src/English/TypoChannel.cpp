#include "English/TypoChannel.h"

#include "Foundation/DataPacks.h"
#include "Foundation/KeyboardGeometry.h"

#include <algorithm>
#include <charconv>
#include <cwctype>
#include <fstream>
#include <string>
#include <vector>

namespace tekito {
namespace {

int Letter(wchar_t c) noexcept {
    const auto lower = static_cast<wchar_t>(std::towlower(c));
    return lower >= L'a' && lower <= L'z' ? lower - L'a' : -1;
}

int Letter(std::string_view field) noexcept {
    return field.size() == 1 && field[0] >= 'a' && field[0] <= 'z' ? field[0] - 'a' : -1;
}

std::vector<std::string_view> Split(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    for (;;) {
        const auto tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start));
        if (tab == std::string_view::npos) return fields;
        start = tab + 1;
    }
}

}  // namespace

const TypoChannel* TypoChannel::Default() {
    static const TypoChannel* channel = [] () -> const TypoChannel* {
        static TypoChannel loaded;
        const auto directory = PackDirectory(L"typo-channel");
        return !directory.empty() && loaded.Load(directory / L"channel.tsv") ? &loaded : nullptr;
    }();
    return channel;
}

bool TypoChannel::Load(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    for (auto& row : substitution_) row.fill(otherSubstitution_);
    missingDoubled_.fill(otherMissing_);
    missingSingle_.fill(otherMissing_);
    for (auto& row : transposition_) row.fill(-1.0);
    std::size_t rows = 0;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto fields = Split(line);
        if (fields.size() != 4) continue;
        double cost = 0.0;
        const auto [end, error] = std::from_chars(fields[3].data(), fields[3].data() + fields[3].size(), cost);
        if (error != std::errc{} || end != fields[3].data() + fields[3].size()) continue;
        const auto kind = fields[0];
        const int a = Letter(fields[1]);
        const int b = Letter(fields[2]);
        if (kind == "sub" && a >= 0 && b >= 0) substitution_[a][b] = cost;
        else if (kind == "del-double" && a >= 0) missingDoubled_[a] = cost;
        else if (kind == "del-single" && a >= 0) missingSingle_[a] = cost;
        else if (kind == "trans" && a >= 0 && b >= 0) transposition_[a][b] = cost;
        else if (kind == "ins-repeat") extraRepeat_ = cost;
        else if (kind == "ins-near") extraNear_ = cost;
        else if (kind == "ins-other") extraOther_ = cost;
        else if (kind == "trans-default") transpositionDefault_ = cost;
        else if (kind == "first-sub") firstSubstitution_ = cost;
        else if (kind == "first-trans") firstTransposition_ = cost;
        else if (kind == "first-ins") firstExtra_ = cost;
        else if (kind == "first-del") firstMissing_ = cost;
        else continue;
        ++rows;
    }
    double dearest = 0.0;
    for (const auto& row : substitution_) dearest = std::max(dearest, *std::max_element(row.begin(), row.end()));
    otherSubstitution_ = dearest;
    otherMissing_ = std::max(*std::max_element(missingSingle_.begin(), missingSingle_.end()),
                             *std::max_element(missingDoubled_.begin(), missingDoubled_.end()));
    // Calibrate empirical near/far substitution averages from QWERTY channel.tsv
    // so non-QWERTY layouts map physical key distances onto the exact same cost scale.
    const auto isVowelIdx = [](int idx) noexcept {
        return idx == ('a' - 'a') || idx == ('e' - 'a') || idx == ('i' - 'a') ||
               idx == ('o' - 'a') || idx == ('u' - 'a');
    };
    constexpr std::string_view kQwertyRows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
    auto qwertyPos = [&](int idx) -> std::pair<int, int> {
        const char ch = static_cast<char>('a' + idx);
        for (int r = 0; r < 3; ++r) {
            const auto c = kQwertyRows[r].find(ch);
            if (c != std::string_view::npos) return {r, static_cast<int>(c)};
        }
        return {-1, -1};
    };
    double nearSum = 0.0, farSum = 0.0;
    int nearCount = 0, farCount = 0;
    for (int a = 0; a < static_cast<int>(kLetters); ++a) {
        const auto [ra, ca] = qwertyPos(a);
        for (int b = 0; b < static_cast<int>(kLetters); ++b) {
            if (a == b || (isVowelIdx(a) && isVowelIdx(b))) continue;
            const auto [rb, cb] = qwertyPos(b);
            const int dr = std::abs(ra - rb);
            const int dc = std::abs(ca - cb);
            const bool isNear = (dr == 0 && dc == 1) || (dr == 1 && dc <= 1);
            if (isNear) {
                nearSum += substitution_[a][b];
                ++nearCount;
            } else {
                farSum += substitution_[a][b];
                ++farCount;
            }
        }
    }
    if (nearCount > 0) nearSubCost_ = nearSum / nearCount;
    if (farCount > 0) farSubCost_ = farSum / farCount;
    return rows > 0;
}

double TypoChannel::Substitution(wchar_t meant, wchar_t typed, bool first) const noexcept {
    const int a = Letter(meant);
    const int b = Letter(typed);
    double cost = a >= 0 && b >= 0 ? substitution_[a][b] : otherSubstitution_;
    if (a >= 0 && b >= 0 && a != b && !IsDefaultKeyboardLayout()) {
        const float dist = KeyboardKeyDistance(meant, typed);
        double geomCost = farSubCost_;
        if (dist > 0.0f && dist <= 1.15f) {
            geomCost = nearSubCost_;
        } else if (dist > 1.15f && dist <= 1.50f) {
            geomCost = 0.70 * nearSubCost_ + 0.30 * farSubCost_;
        }
        const auto isVowel = [](int idx) noexcept {
            return idx == ('a' - 'a') || idx == ('e' - 'a') || idx == ('i' - 'a') ||
                   idx == ('o' - 'a') || idx == ('u' - 'a');
        };
        // Preserve empirical cognitive vowel-confusion costs (a/e, e/i, etc.)
        // regardless of physical key layout, while using physical distance for
        // layout-driven slips.
        cost = (isVowel(a) && isVowel(b)) ? std::min(geomCost, substitution_[a][b]) : geomCost;
    }
    return cost + (first ? firstSubstitution_ : 0.0);
}

double TypoChannel::Missing(wchar_t before, wchar_t meant, bool first) const noexcept {
    const int a = Letter(meant);
    const bool doubled = before != 0 && std::towlower(before) == std::towlower(meant);
    const double cost = a < 0 ? otherMissing_ : doubled ? missingDoubled_[a] : missingSingle_[a];
    return cost + (first ? firstMissing_ : 0.0);
}

double TypoChannel::Extra(wchar_t before, wchar_t typed, wchar_t after, bool first) const noexcept {
    const auto lower = [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); };
    const wchar_t key = lower(typed);
    double cost = extraOther_;
    if ((before != 0 && lower(before) == key) || (after != 0 && lower(after) == key)) {
        cost = extraRepeat_;
    } else if ((before != 0 && AreQwertyNeighbors(before, key)) || (after != 0 && AreQwertyNeighbors(after, key))) {
        cost = extraNear_;
    }
    return cost + (first ? firstExtra_ : 0.0);
}

double TypoChannel::Transposition(wchar_t a, wchar_t b, bool first) const noexcept {
    const int x = Letter(a);
    const int y = Letter(b);
    const double cost = x >= 0 && y >= 0 && transposition_[x][y] >= 0.0 ? transposition_[x][y] : transpositionDefault_;
    return cost + (first ? firstTransposition_ : 0.0);
}

}  // namespace tekito
