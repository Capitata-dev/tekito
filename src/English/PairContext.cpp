#include "English/PairContext.h"

#include "Foundation/DataPacks.h"

#include <algorithm>
#include <charconv>

namespace tekito {
namespace {

std::string ToAsciiLower(std::wstring_view value) {
    std::string out;
    out.reserve(value.size());
    for (wchar_t ch : value) {
        if (ch < 0 || ch > 0x7f) return {};
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        if (ch < L'a' || ch > L'z') return {};
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

}  // namespace

PairContext::PairContext(std::filesystem::path pairsPath) {
    const auto full = AbsolutePath(std::move(pairsPath), DataPackRoot());
    if (!full.empty()) (void)table_.Open(full);
}

std::filesystem::path PairContext::DefaultPath() {
    const auto root = DataPackRoot();
    return root.empty() ? std::filesystem::path{} : FindDataPack(root, L"english-pairs") / L"pairs.tsv";
}

double PairContext::Pmi(std::wstring_view a, std::wstring_view b) const noexcept {
    if (!table_.IsOpen() || a.size() < 3 || b.size() < 3) return 0.0;
    const auto first = ToAsciiLower(a);
    const auto second = ToAsciiLower(b);
    if (first.empty() || second.empty() || first == second) return 0.0;

    std::string key;
    key.reserve(first.size() + 1 + second.size());
    if (first < second) {
        key.append(first);
        key.push_back(' ');
        key.append(second);
    } else {
        key.append(second);
        key.push_back(' ');
        key.append(first);
    }

    double pmi = 0.0;
    try {
        table_.ForEachRow(key, [&](const std::vector<std::string_view>& fields) {
            if (fields.size() >= 2) {
                std::from_chars(fields[1].data(), fields[1].data() + fields[1].size(), pmi);
            }
            return false;
        });
    } catch (...) {
        return 0.0;
    }
    return pmi;
}

double PairContext::ContextTie(std::wstring_view candidate,
                               const std::vector<std::wstring>& preceding,
                               const std::vector<std::wstring>& following) const noexcept {
    if (!table_.IsOpen() || candidate.size() < 3) return 0.0;
    double best1 = 0.0;
    double best2 = 0.0;
    const auto record = [&](double value) {
        if (value > best1) {
            best2 = best1;
            best1 = value;
        } else if (value > best2) {
            best2 = value;
        }
    };
    const std::size_t prevStart = preceding.size() > 6 ? preceding.size() - 6 : 0;
    for (std::size_t i = prevStart; i < preceding.size(); ++i) {
        if (preceding[i].size() >= 3) record(Pmi(candidate, preceding[i]));
    }
    const std::size_t nextCount = std::min<std::size_t>(following.size(), 4);
    for (std::size_t i = 0; i < nextCount; ++i) {
        if (following[i].size() >= 3) record(Pmi(candidate, following[i]));
    }
    return best1 + 0.5 * best2;
}

}  // namespace tekito
