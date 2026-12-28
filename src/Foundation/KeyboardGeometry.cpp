#include "Foundation/KeyboardGeometry.h"

#include "Foundation/DataPacks.h"
#include "Foundation/Utf8.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>

namespace tekito {
namespace {

constexpr float kNeighborDistance = 1.50f;
constexpr std::uint8_t kUnreachable = 255;

struct KeyPosition {
    int row;
    int column;
};

KeyPosition QwertyPosition(wchar_t character) noexcept {
    const auto ch = static_cast<wchar_t>(std::towlower(character));
    constexpr std::wstring_view rows[] = {L"qwertyuiop", L"asdfghjkl", L"zxcvbnm"};
    for (int row = 0; row < 3; ++row) {
        const auto index = rows[row].find(ch);
        if (index != std::wstring_view::npos) {
            return {row, static_cast<int>(index)};
        }
    }
    return {-1, -1};
}

bool LegacyQwertyNeighbors(wchar_t left, wchar_t right) noexcept {
    const auto leftPosition = QwertyPosition(left);
    const auto rightPosition = QwertyPosition(right);
    if (leftPosition.row < 0 || rightPosition.row < 0) return false;
    const int rowDelta = std::abs(leftPosition.row - rightPosition.row);
    const int columnDelta = std::abs(leftPosition.column - rightPosition.column);
    return rowDelta == 0 ? columnDelta == 1 : rowDelta == 1 && columnDelta <= 1;
}

float LegacyQwertyDistance(wchar_t left, wchar_t right) noexcept {
    const auto lp = QwertyPosition(left);
    const auto rp = QwertyPosition(right);
    if (lp.row < 0 || rp.row < 0) return -1.0f;
    constexpr float kStagger[3] = {0.0f, 0.25f, 0.75f};
    const float dx = (static_cast<float>(lp.column) + kStagger[lp.row]) -
                     (static_cast<float>(rp.column) + kStagger[rp.row]);
    const float dy = static_cast<float>(lp.row - rp.row);
    return std::hypot(dx, dy);
}

int AsciiSlot(wchar_t ch) noexcept {
    const auto c = static_cast<wchar_t>(std::towlower(ch));
    return (c >= 32 && c < 127) ? static_cast<int>(c) : -1;
}

struct GeometryTable {
    bool isDefaultQwerty{true};
    KeyboardLayoutDefinition definition;
    // Quantized Euclidean distance in 0.1u steps (0..254), or kUnreachable (255).
    std::array<std::array<std::uint8_t, 128>, 128> distTenths{};
    std::array<std::array<bool, 128>, 128> neighbors{};
};

KeyboardLayoutDefinition DefaultQwertyDefinition() {
    KeyboardLayoutDefinition def;
    def.id = L"qwerty";
    def.name = L"QWERTY";
    def.form = KeyboardFormFactor::Staggered;
    constexpr std::wstring_view rows[] = {L"qwertyuiop", L"asdfghjkl;", L"zxcvbnm,./"};
    constexpr float kStagger[3] = {0.0f, 0.25f, 0.75f};
    for (int r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < rows[r].size(); ++c) {
            def.keys.push_back({rows[r][c], static_cast<float>(c) + kStagger[r], static_cast<float>(r),
                                static_cast<std::uint8_t>(c < 5 ? 1 : 2)});
        }
    }
    return def;
}

std::unique_ptr<GeometryTable> BuildTable(const KeyboardLayoutDefinition& layout, bool isDefault) {
    auto table = std::make_unique<GeometryTable>();
    table->isDefaultQwerty = isDefault;
    table->definition = layout;
    for (auto& row : table->distTenths) row.fill(kUnreachable);
    for (auto& row : table->neighbors) row.fill(false);

    if (isDefault) {
        for (int a = 32; a < 127; ++a) {
            for (int b = 32; b < 127; ++b) {
                const auto wa = static_cast<wchar_t>(a);
                const auto wb = static_cast<wchar_t>(b);
                table->neighbors[a][b] = LegacyQwertyNeighbors(wa, wb);
                const float d = LegacyQwertyDistance(wa, wb);
                if (d >= 0.0f) {
                    const int tenths = static_cast<int>(std::lround(d * 10.0f));
                    table->distTenths[a][b] = static_cast<std::uint8_t>(std::clamp(tenths, 0, 254));
                }
            }
        }
        return table;
    }

    // For custom layouts, compute pairwise distances across all placed keys.
    // If a key appears more than once (e.g. duplicated symbol), keep the minimum distance.
    for (std::size_t i = 0; i < layout.keys.size(); ++i) {
        const auto& ki = layout.keys[i];
        const int si = AsciiSlot(ki.key);
        if (si < 0) continue;
        table->distTenths[si][si] = 0;
        for (std::size_t j = 0; j < layout.keys.size(); ++j) {
            if (i == j) continue;
            const auto& kj = layout.keys[j];
            const int sj = AsciiSlot(kj.key);
            if (sj < 0 || si == sj) continue;
            if (layout.form == KeyboardFormFactor::Split && ki.hand != 0 && kj.hand != 0 && ki.hand != kj.hand) {
                continue;
            }
            const float d = std::hypot(ki.x - kj.x, ki.y - kj.y);
            const int tenths = static_cast<int>(std::lround(d * 10.0f));
            const auto quantized = static_cast<std::uint8_t>(std::clamp(tenths, 1, 254));
            if (quantized < table->distTenths[si][sj]) {
                table->distTenths[si][sj] = quantized;
            }
            if (d <= kNeighborDistance) {
                table->neighbors[si][sj] = true;
            }
        }
    }
    return table;
}

struct GeometryRegistry {
    std::mutex writeMutex;
    std::vector<std::unique_ptr<GeometryTable>> snapshots;
    std::atomic<const GeometryTable*> active{nullptr};

    GeometryRegistry() {
        auto initial = BuildTable(DefaultQwertyDefinition(), true);
        active.store(initial.get(), std::memory_order_release);
        snapshots.push_back(std::move(initial));
    }
};

GeometryRegistry& Registry() {
    static GeometryRegistry registry;
    return registry;
}

const GeometryTable* CurrentTable() noexcept {
    return Registry().active.load(std::memory_order_acquire);
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool ParseFloat(std::string_view sv, float& value) noexcept {
    sv = TrimAscii(sv);
    if (sv.empty()) return false;
    const auto [end, err] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    return err == std::errc{} && end == sv.data() + sv.size() && std::isfinite(value);
}

std::string FormToString(KeyboardFormFactor form) {
    switch (form) {
        case KeyboardFormFactor::Ortho: return "ortho";
        case KeyboardFormFactor::Split: return "split";
        default: return "staggered";
    }
}

KeyboardFormFactor ParseForm(std::string_view sv) noexcept {
    sv = TrimAscii(sv);
    if (sv == "ortho" || sv == "matrix" || sv == "ortholinear") return KeyboardFormFactor::Ortho;
    if (sv == "split") return KeyboardFormFactor::Split;
    return KeyboardFormFactor::Staggered;
}

}  // namespace

bool AreQwertyNeighbors(wchar_t left, wchar_t right) noexcept {
    const int a = AsciiSlot(left);
    const int b = AsciiSlot(right);
    if (a < 0 || b < 0) return false;
    return CurrentTable()->neighbors[a][b];
}

bool IsDefaultKeyboardLayout() noexcept {
    return CurrentTable()->isDefaultQwerty;
}

float KeyboardKeyDistance(wchar_t left, wchar_t right) noexcept {
    const int a = AsciiSlot(left);
    const int b = AsciiSlot(right);
    if (a < 0 || b < 0) return -1.0f;
    const std::uint8_t tenths = CurrentTable()->distTenths[a][b];
    return tenths == kUnreachable ? -1.0f : static_cast<float>(tenths) * 0.1f;
}

KeyboardLayoutDefinition ActiveKeyboardLayout() {
    auto& reg = Registry();
    std::lock_guard<std::mutex> lock(reg.writeMutex);
    return reg.active.load(std::memory_order_acquire)->definition;
}

void SetActiveKeyboardLayout(const KeyboardLayoutDefinition& layout) {
    auto& reg = Registry();
    std::lock_guard<std::mutex> lock(reg.writeMutex);
    const bool isDefault = layout.keys.empty() ||
                           (layout.id == L"qwerty" && layout.form == KeyboardFormFactor::Staggered);
    auto next = BuildTable(isDefault ? DefaultQwertyDefinition() : layout, isDefault);
    reg.active.store(next.get(), std::memory_order_release);
    reg.snapshots.push_back(std::move(next));
}

void ResetKeyboardLayoutToDefault() noexcept {
    auto& reg = Registry();
    std::lock_guard<std::mutex> lock(reg.writeMutex);
    reg.active.store(reg.snapshots.front().get(), std::memory_order_release);
}

bool LoadKeyboardLayoutFile(const std::filesystem::path& path, KeyboardLayoutDefinition& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    KeyboardLayoutDefinition parsed;
    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (firstLine && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        firstLine = false;
        const auto trimmed = TrimAscii(line);
        if (trimmed.empty()) continue;
        if (trimmed.front() == '#') {
            auto meta = TrimAscii(trimmed.substr(1));
            if (meta.starts_with("id ") || meta.starts_with("id\t")) {
                parsed.id = FromUtf8(TrimAscii(meta.substr(3)));
            } else if (meta.starts_with("name ") || meta.starts_with("name\t")) {
                parsed.name = FromUtf8(TrimAscii(meta.substr(5)));
            } else if (meta.starts_with("form ") || meta.starts_with("form\t")) {
                parsed.form = ParseForm(meta.substr(5));
            }
            continue;
        }
        std::vector<std::string_view> fields;
        std::size_t pos = 0;
        for (;;) {
            const auto tab = trimmed.find('\t', pos);
            fields.push_back(trimmed.substr(pos, tab == std::string_view::npos ? std::string_view::npos : tab - pos));
            if (tab == std::string_view::npos) break;
            pos = tab + 1;
        }
        if (fields.size() < 3) continue;
        const auto keyStr = TrimAscii(fields[0]);
        if (keyStr.size() != 1) continue;
        const unsigned char rawKey = static_cast<unsigned char>(keyStr[0]);
        if (rawKey < 33 || rawKey >= 127) continue;
        float x = 0.0f, y = 0.0f;
        if (!ParseFloat(fields[1], x) || !ParseFloat(fields[2], y)) continue;
        std::uint8_t hand = 0;
        if (fields.size() >= 4) {
            const auto h = TrimAscii(fields[3]);
            if (h == "L" || h == "l" || h == "1") hand = 1;
            else if (h == "R" || h == "r" || h == "2") hand = 2;
        }
        const auto k = static_cast<wchar_t>(std::towlower(static_cast<wchar_t>(rawKey)));
        parsed.keys.push_back({k, x, y, hand});
    }
    if (parsed.keys.size() < 10) return false;
    if (parsed.id.empty()) parsed.id = path.stem().wstring();
    if (parsed.name.empty()) parsed.name = parsed.id;
    out = std::move(parsed);
    return true;
}

bool SaveKeyboardLayoutFile(const std::filesystem::path& path, const KeyboardLayoutDefinition& layout) {
    if (layout.keys.empty()) return false;
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << "# id " << ToUtf8(layout.id.empty() ? L"custom" : layout.id) << "\n";
    out << "# name " << ToUtf8(layout.name.empty() ? L"Custom" : layout.name) << "\n";
    out << "# form " << FormToString(layout.form) << "\n";
    out << std::fixed << std::setprecision(2);
    for (const auto& k : layout.keys) {
        const int slot = AsciiSlot(k.key);
        if (slot < 33 || slot >= 127) continue;
        out << static_cast<char>(slot) << "\t" << k.x << "\t" << k.y;
        if (k.hand == 1) out << "\tL";
        else if (k.hand == 2) out << "\tR";
        out << "\n";
    }
    return static_cast<bool>(out);
}

std::filesystem::path ActiveKeyboardLayoutPath() {
    const auto root = UserDataRoot();
    return root.empty() ? std::filesystem::path{} : root / L"keyboard-layout.tsv";
}

bool ReloadActiveKeyboardLayout() {
    const auto path = ActiveKeyboardLayoutPath();
    std::error_code ec;
    if (!path.empty() && std::filesystem::exists(path, ec)) {
        KeyboardLayoutDefinition loaded;
        if (LoadKeyboardLayoutFile(path, loaded)) {
            SetActiveKeyboardLayout(loaded);
            return !IsDefaultKeyboardLayout();
        }
    }
    ResetKeyboardLayoutToDefault();
    return false;
}

}  // namespace tekito
