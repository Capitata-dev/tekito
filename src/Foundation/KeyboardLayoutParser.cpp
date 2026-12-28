#include "Foundation/KeyboardLayoutParser.h"

#include "Foundation/DataPacks.h"
#include "Foundation/Utf8.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tekito {
namespace {

constexpr float kRowStagger[3] = {0.0f, 0.25f, 0.75f};

std::string_view Trim(std::string_view sv) noexcept {
    while (!sv.empty() && static_cast<unsigned char>(sv.front()) <= ' ') sv.remove_prefix(1);
    while (!sv.empty() && static_cast<unsigned char>(sv.back()) <= ' ') sv.remove_suffix(1);
    return sv;
}

bool IsLayoutKeyChar(wchar_t c) noexcept {
    if (c >= L'a' && c <= L'z') return true;
    return std::wstring_view(L",.;/'-=[]\\`").find(c) != std::wstring_view::npos;
}

std::size_t CountUniqueLetters(const std::vector<KeyPlacement>& keys) noexcept {
    std::array<bool, 26> seen{};
    std::size_t count = 0;
    for (const auto& k : keys) {
        if (k.key >= L'a' && k.key <= L'z' && !seen[static_cast<std::size_t>(k.key - L'a')]) {
            seen[static_cast<std::size_t>(k.key - L'a')] = true;
            ++count;
        }
    }
    return count;
}

// Decodes a QMK / VIA / Vial keycode string (including Home Row Mods and
// Layer-Tap wrappers like LGUI_T(KC_A), MT(MOD_LSFT, KC_F), LT(1, KC_SPC))
// into a lowercase ASCII key character, or 0 if not a typing character.
wchar_t DecodeQmkKeycode(std::string_view token) noexcept {
    token = Trim(token);
    if (token.empty()) return 0;
    // Strip surrounding quotes if present.
    if (token.size() >= 2 && (token.front() == '"' || token.front() == '\'') && token.back() == token.front()) {
        token = token.substr(1, token.size() - 2);
        token = Trim(token);
    }
    // Unwrap tap keycode from MT(mod, kc), LT(layer, kc), *_T(kc), SFT_T(kc), etc.
    for (int depth = 0; depth < 4; ++depth) {
        const auto open = token.find('(');
        const auto close = token.rfind(')');
        if (open == std::string_view::npos || close == std::string_view::npos || close <= open) break;
        const auto fn = Trim(token.substr(0, open));
        const auto inside = Trim(token.substr(open + 1, close - open - 1));
        const bool isTapWrapper =
            fn == "MT" || fn == "LT" || fn == "LM" ||
            (fn.size() >= 2 && fn.substr(fn.size() - 2) == "_T");
        if (!isTapWrapper) return 0;
        // Take the last top-level argument inside parentheses (the tap keycode).
        int paren = 0;
        std::size_t lastComma = std::string_view::npos;
        for (std::size_t i = 0; i < inside.size(); ++i) {
            if (inside[i] == '(') ++paren;
            else if (inside[i] == ')') --paren;
            else if (inside[i] == ',' && paren == 0) lastComma = i;
        }
        token = lastComma == std::string_view::npos ? inside : Trim(inside.substr(lastComma + 1));
    }

    // Uppercase ASCII copy for case-insensitive QMK keycode matching.
    std::string up;
    up.reserve(token.size());
    for (unsigned char c : token) up.push_back(static_cast<char>(std::toupper(c)));

    if (up.size() == 4 && up.starts_with("KC_") && up[3] >= 'A' && up[3] <= 'Z') {
        return static_cast<wchar_t>(up[3] - 'A' + 'a');
    }
    if (up.size() == 1 && up[0] >= 'A' && up[0] <= 'Z') {
        return static_cast<wchar_t>(up[0] - 'A' + 'a');
    }
    static const std::unordered_map<std::string_view, wchar_t> kSymbols = {
        {"KC_COMM", L','},   {"KC_COMMA", L','},     {"JP_COMM", L','},
        {"KC_DOT", L'.'},    {"JP_DOT", L'.'},
        {"KC_SCLN", L';'},   {"KC_SCOLON", L';'},    {"JP_SCLN", L';'},
        {"KC_SLSH", L'/'},   {"KC_SLASH", L'/'},     {"JP_SLSH", L'/'},
        {"KC_QUOT", L'\''},  {"KC_QUOTE", L'\''},    {"JP_QUOT", L'\''},
        {"KC_MINS", L'-'},   {"KC_MINUS", L'-'},     {"JP_MINS", L'-'},
        {"KC_EQL", L'='},    {"KC_EQUAL", L'='},     {"JP_EQL", L'='},
        {"KC_LBRC", L'['},   {"KC_LBRACKET", L'['},  {"JP_LBRC", L'['},
        {"KC_RBRC", L']'},   {"KC_RBRACKET", L']'},  {"JP_RBRC", L']'},
        {"KC_BSLS", L'\\'},  {"KC_BSLASH", L'\\'},   {"JP_BSLS", L'\\'},
        {"KC_GRV", L'`'},    {"KC_GRAVE", L'`'},
        {"JP_COLN", L';'},   {"JP_AT", L'['},
    };
    if (const auto it = kSymbols.find(up); it != kSymbols.end()) return it->second;
    return 0;
}

// Minimal recursive-descent JSON value used strictly for offline layout import
// (Vial .vil, QMK keymap.json / info.json, VIA .json, KLE raw JSON).
struct JsonVal {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind{Kind::Null};
    double number{0.0};
    std::string str;
    std::vector<JsonVal> arr;
    std::vector<std::pair<std::string, JsonVal>> obj;

    const JsonVal* Field(std::string_view key) const noexcept {
        if (kind != Kind::Object) return nullptr;
        for (const auto& [k, v] : obj) {
            if (k == key) return &v;
        }
        return nullptr;
    }
};

class JsonParser final {
public:
    explicit JsonParser(std::string_view src) noexcept : src_(src) {}

    bool Parse(JsonVal& out) {
        SkipWs();
        if (!ParseValue(out, 0)) return false;
        return true;
    }

private:
    void SkipWs() noexcept {
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_]);
            if (c <= ' ') {
                ++pos_;
            } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
                pos_ += 2;
                while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
            } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '*') {
                pos_ += 2;
                while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) ++pos_;
                if (pos_ + 1 < src_.size()) pos_ += 2;
            } else {
                break;
            }
        }
    }

    bool ParseString(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                const char e = src_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (pos_ + 4 <= src_.size()) {
                            unsigned int cp = 0;
                            for (int i = 0; i < 4; ++i) {
                                const char h = src_[pos_++];
                                cp <<= 4;
                                if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
                                else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
                            }
                            if (cp < 0x80) out.push_back(static_cast<char>(cp));
                        }
                        break;
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseIdentKey(std::string& out) {
        // Supports KLE raw data unquoted object keys like {x:1.5, y:0.25}.
        const std::size_t start = pos_;
        while (pos_ < src_.size() && (std::isalnum(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
            ++pos_;
        }
        if (pos_ == start) return false;
        out.assign(src_.substr(start, pos_ - start));
        return true;
    }

    bool ParseValue(JsonVal& out, int depth) {
        if (depth > 32) return false;
        SkipWs();
        if (pos_ >= src_.size()) return false;
        const char c = src_[pos_];
        if (c == '"') {
            out.kind = JsonVal::Kind::String;
            return ParseString(out.str);
        }
        if (c == '[') {
            ++pos_;
            out.kind = JsonVal::Kind::Array;
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (pos_ < src_.size()) {
                JsonVal item;
                if (!ParseValue(item, depth + 1)) return false;
                out.arr.push_back(std::move(item));
                SkipWs();
                if (pos_ < src_.size() && src_[pos_] == ',') {
                    ++pos_;
                    SkipWs();
                    if (pos_ < src_.size() && src_[pos_] == ']') {
                        ++pos_;
                        return true;
                    }
                    continue;
                }
                if (pos_ < src_.size() && src_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '{') {
            ++pos_;
            out.kind = JsonVal::Kind::Object;
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (pos_ < src_.size()) {
                SkipWs();
                std::string key;
                if (pos_ < src_.size() && src_[pos_] == '"') {
                    if (!ParseString(key)) return false;
                } else {
                    if (!ParseIdentKey(key)) return false;
                }
                SkipWs();
                if (pos_ >= src_.size() || src_[pos_] != ':') return false;
                ++pos_;
                JsonVal val;
                if (!ParseValue(val, depth + 1)) return false;
                out.obj.emplace_back(std::move(key), std::move(val));
                SkipWs();
                if (pos_ < src_.size() && src_[pos_] == ',') {
                    ++pos_;
                    SkipWs();
                    if (pos_ < src_.size() && src_[pos_] == '}') {
                        ++pos_;
                        return true;
                    }
                    continue;
                }
                if (pos_ < src_.size() && src_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (src_.substr(pos_).starts_with("true")) {
            pos_ += 4;
            out.kind = JsonVal::Kind::Bool;
            out.number = 1.0;
            return true;
        }
        if (src_.substr(pos_).starts_with("false")) {
            pos_ += 5;
            out.kind = JsonVal::Kind::Bool;
            out.number = 0.0;
            return true;
        }
        if (src_.substr(pos_).starts_with("null")) {
            pos_ += 4;
            out.kind = JsonVal::Kind::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const std::size_t start = pos_;
            ++pos_;
            while (pos_ < src_.size() &&
                   (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
                    src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            double val = 0.0;
            const auto [end, err] = std::from_chars(src_.data() + start, src_.data() + pos_, val);
            if (err != std::errc{} || end != src_.data() + pos_) return false;
            out.kind = JsonVal::Kind::Number;
            out.number = val;
            return true;
        }
        return false;
    }

    std::string_view src_;
    std::size_t pos_{0};
};

// Assigns hands and detects split halves automatically from X coordinates.
void FinalizeHandsAndForm(KeyboardLayoutDefinition& layout, bool explicitSplit) {
    if (layout.keys.empty()) return;
    float minX = layout.keys.front().x, maxX = layout.keys.front().x;
    for (const auto& k : layout.keys) {
        minX = std::min(minX, k.x);
        maxX = std::max(maxX, k.x);
    }
    // Check for a clear horizontal gap (>= 1.5u) separating left and right halves.
    std::vector<float> xs;
    xs.reserve(layout.keys.size());
    for (const auto& k : layout.keys) xs.push_back(k.x);
    std::sort(xs.begin(), xs.end());
    float bestGap = 0.0f;
    float splitMid = (minX + maxX) * 0.5f;
    for (std::size_t i = 1; i < xs.size(); ++i) {
        const float gap = xs[i] - xs[i - 1];
        if (gap > bestGap && xs[i - 1] > minX + 1.5f && xs[i] < maxX - 1.5f) {
            bestGap = gap;
            splitMid = 0.5f * (xs[i - 1] + xs[i]);
        }
    }
    if (bestGap >= 1.5f) {
        layout.form = KeyboardFormFactor::Split;
        explicitSplit = true;
    }
    const bool anyHandAssigned = std::any_of(layout.keys.begin(), layout.keys.end(),
                                             [](const KeyPlacement& k) { return k.hand != 0; });
    if (!anyHandAssigned) {
        for (auto& k : layout.keys) {
            k.hand = k.x < splitMid ? 1 : 2;
        }
    }
    if (explicitSplit) layout.form = KeyboardFormFactor::Split;
}

// Lays out a flat sequence of extracted alpha/symbol keys into 3 rows of ~10 keys.
bool LayoutFlatAlphaKeys(const std::vector<wchar_t>& seq, KeyboardFormFactor form, KeyboardLayoutDefinition& out) {
    // Filter to unique typing keys keeping first occurrence order; require >= 20 letters.
    std::vector<wchar_t> filtered;
    filtered.reserve(seq.size());
    for (wchar_t c : seq) {
        if (IsLayoutKeyChar(c)) filtered.push_back(c);
    }
    if (filtered.size() < 20) return false;

    // Partition into 3 rows of 10 (or evenly if slightly different count like 26..33).
    std::size_t rowSizes[3] = {10, 10, 10};
    if (filtered.size() <= 26) {
        rowSizes[0] = 10;
        rowSizes[1] = 9;
        rowSizes[2] = filtered.size() > 19 ? filtered.size() - 19 : 0;
    } else if (filtered.size() >= 30) {
        rowSizes[0] = 10;
        rowSizes[1] = 10;
        rowSizes[2] = std::min<std::size_t>(10, filtered.size() - 20);
    } else {
        rowSizes[0] = 10;
        rowSizes[1] = 10;
        rowSizes[2] = filtered.size() - 20;
    }

    out.keys.clear();
    out.form = form;
    std::size_t idx = 0;
    for (int r = 0; r < 3; ++r) {
        const float stagger = (form == KeyboardFormFactor::Staggered) ? kRowStagger[r] : 0.0f;
        for (std::size_t c = 0; c < rowSizes[r] && idx < filtered.size(); ++c, ++idx) {
            const float splitShift = (form == KeyboardFormFactor::Split && c >= 5) ? 2.0f : 0.0f;
            out.keys.push_back({filtered[idx], static_cast<float>(c) + stagger + splitShift, static_cast<float>(r),
                                static_cast<std::uint8_t>(c < 5 ? 1 : 2)});
        }
    }
    return CountUniqueLetters(out.keys) >= 20;
}

bool TryParseVialJson(const JsonVal& root, KeyboardFormFactor hintForm, KeyboardLayoutDefinition& out) {
    const JsonVal* layoutNode = root.Field("layout");
    if (!layoutNode || layoutNode->kind != JsonVal::Kind::Array || layoutNode->arr.empty()) return false;
    const JsonVal& layer0 = layoutNode->arr[0];
    if (layer0.kind != JsonVal::Kind::Array || layer0.arr.empty()) return false;
    // Vial Layer 0 is a 2D matrix: rows[r][c] = keycode string (or -1 for unused).
    if (layer0.arr[0].kind != JsonVal::Kind::Array) return false;

    const std::size_t numRows = layer0.arr.size();
    std::size_t maxCols = 0;
    for (const auto& row : layer0.arr) {
        if (row.kind == JsonVal::Kind::Array) maxCols = std::max(maxCols, row.arr.size());
    }
    if (maxCols == 0) return false;

    // Split QMK/Vial keyboards store left-half rows [0..half-1] followed by
    // right-half rows [half..2*half-1] with <= 7 columns per half.
    const bool splitStacked = (numRows >= 6 && numRows % 2 == 0 && maxCols <= 7);
    const std::size_t halfRows = splitStacked ? numRows / 2 : numRows;

    out.keys.clear();
    out.id = L"vial-custom";
    out.name = L"Vial";
    out.form = splitStacked ? KeyboardFormFactor::Split : hintForm;

    for (std::size_t r = 0; r < numRows; ++r) {
        const auto& row = layer0.arr[r];
        if (row.kind != JsonVal::Kind::Array) continue;
        const bool isRightHalf = splitStacked && r >= halfRows;
        const std::size_t physRow = splitStacked ? (r % halfRows) : r;
        const float stagger = (!splitStacked && hintForm == KeyboardFormFactor::Staggered && physRow < 3)
                                  ? kRowStagger[physRow]
                                  : 0.0f;
        for (std::size_t c = 0; c < row.arr.size(); ++c) {
            if (row.arr[c].kind != JsonVal::Kind::String) continue;
            const wchar_t ch = DecodeQmkKeycode(row.arr[c].str);
            if (!ch) continue;
            float x = 0.0f;
            std::uint8_t hand = 0;
            if (splitStacked) {
                // QMK split matrices often reverse columns on the right half;
                // detect by column ordering after collecting, or place left/right blocks.
                x = isRightHalf ? static_cast<float>(maxCols + 2 + c) : static_cast<float>(c);
                hand = isRightHalf ? 2 : 1;
            } else {
                const float splitGap = (hintForm == KeyboardFormFactor::Split && c >= maxCols / 2) ? 2.0f : 0.0f;
                x = static_cast<float>(c) + stagger + splitGap;
                hand = static_cast<std::uint8_t>(c < maxCols / 2 ? 1 : 2);
            }
            out.keys.push_back({ch, x, static_cast<float>(physRow), hand});
        }
    }
    return CountUniqueLetters(out.keys) >= 20;
}

bool TryParseQmkOrViaJson(const JsonVal& root, KeyboardFormFactor hintForm, KeyboardLayoutDefinition& out) {
    const JsonVal* layers = root.Field("layers");
    if (!layers || layers->kind != JsonVal::Kind::Array || layers->arr.empty()) return false;
    const JsonVal& layer0 = layers->arr[0];
    if (layer0.kind != JsonVal::Kind::Array || layer0.arr.empty()) return false;

    std::vector<wchar_t> seq;
    seq.reserve(layer0.arr.size());
    for (const auto& cell : layer0.arr) {
        if (cell.kind != JsonVal::Kind::String) continue;
        const wchar_t ch = DecodeQmkKeycode(cell.str);
        if (ch) seq.push_back(ch);
    }
    if (!LayoutFlatAlphaKeys(seq, hintForm, out)) return false;
    if (const JsonVal* kb = root.Field("keyboard"); kb && kb->kind == JsonVal::Kind::String && !kb->str.empty()) {
        out.name = FromUtf8(kb->str);
    } else if (const JsonVal* nm = root.Field("name"); nm && nm->kind == JsonVal::Kind::String && !nm->str.empty()) {
        out.name = FromUtf8(nm->str);
    } else {
        out.name = L"QMK / VIA";
    }
    out.id = L"qmk-custom";
    return true;
}

// Extracts the primary (unshifted) key legend from a KLE keycap string like
// "!\n1", "Q", ":\n;", or "A\n\n\n\nHome".
wchar_t ExtractKleLegend(std::string_view label) noexcept {
    // KLE puts shifted legend on line 0 and unshifted legend on line 1 when 2 lines
    // (e.g. ":\n;" or "<\n,"), or single letter "Q" on line 0.
    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    for (;;) {
        const auto nl = label.find('\n', pos);
        lines.push_back(Trim(label.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos)));
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    auto singleChar = [](std::string_view s) noexcept -> wchar_t {
        if (s.size() != 1) return 0;
        const auto ch = static_cast<wchar_t>(std::towlower(static_cast<unsigned char>(s[0])));
        return IsLayoutKeyChar(ch) ? ch : 0;
    };
    if (lines.size() >= 2) {
        if (const wchar_t c = singleChar(lines[1])) return c;
    }
    if (!lines.empty()) {
        if (const wchar_t c = singleChar(lines[0])) return c;
        // Also allow QMK keycode inside KLE label (e.g. Vial KLE).
        if (const wchar_t c = DecodeQmkKeycode(lines[0])) return c;
    }
    return 0;
}

bool TryParseKleJson(const JsonVal& root, KeyboardLayoutDefinition& out) {
    if (root.kind != JsonVal::Kind::Array || root.arr.empty()) return false;
    bool hasRowArray = false;
    for (const auto& item : root.arr) {
        if (item.kind == JsonVal::Kind::Array) {
            hasRowArray = true;
            break;
        }
    }
    if (!hasRowArray) return false;

    out.keys.clear();
    out.id = L"kle-custom";
    out.name = L"KLE";
    out.form = KeyboardFormFactor::Staggered;

    float curY = 0.0f;
    for (const auto& row : root.arr) {
        if (row.kind != JsonVal::Kind::Array) {
            if (row.kind == JsonVal::Kind::Object) {
                if (const JsonVal* nm = row.Field("name"); nm && nm->kind == JsonVal::Kind::String && !nm->str.empty()) {
                    out.name = FromUtf8(nm->str);
                }
            }
            continue;
        }
        float curX = 0.0f;
        float nextW = 1.0f;
        float nextH = 1.0f;
        for (const auto& item : row.arr) {
            if (item.kind == JsonVal::Kind::Object) {
                if (const JsonVal* dx = item.Field("x"); dx && dx->kind == JsonVal::Kind::Number) {
                    curX += static_cast<float>(dx->number);
                }
                if (const JsonVal* dy = item.Field("y"); dy && dy->kind == JsonVal::Kind::Number) {
                    curY += static_cast<float>(dy->number);
                }
                if (const JsonVal* w = item.Field("w"); w && w->kind == JsonVal::Kind::Number && w->number > 0.0) {
                    nextW = static_cast<float>(w->number);
                }
                if (const JsonVal* h = item.Field("h"); h && h->kind == JsonVal::Kind::Number && h->number > 0.0) {
                    nextH = static_cast<float>(h->number);
                }
            } else if (item.kind == JsonVal::Kind::String) {
                const wchar_t ch = ExtractKleLegend(item.str);
                if (ch) {
                    out.keys.push_back({ch, curX + 0.5f * nextW, curY + 0.5f * nextH, 0});
                }
                curX += nextW;
                nextW = 1.0f;
                nextH = 1.0f;
            }
        }
        curY += 1.0f;
    }
    if (CountUniqueLetters(out.keys) < 20) return false;
    FinalizeHandsAndForm(out, false);
    return true;
}

bool TryParseQmkKeymapC(std::string_view input, KeyboardFormFactor hintForm, KeyboardLayoutDefinition& out) {
    // Look for LAYOUT*( ... ) or KC_ tokens in C source.
    if (input.find("KC_") == std::string_view::npos && input.find("LAYOUT") == std::string_view::npos) {
        return false;
    }
    // Strip C and C++ comments first.
    std::string clean;
    clean.reserve(input.size());
    for (std::size_t i = 0; i < input.size();) {
        if (i + 1 < input.size() && input[i] == '/' && input[i + 1] == '/') {
            i += 2;
            while (i < input.size() && input[i] != '\n') ++i;
        } else if (i + 1 < input.size() && input[i] == '/' && input[i + 1] == '*') {
            i += 2;
            while (i + 1 < input.size() && !(input[i] == '*' && input[i + 1] == '/')) ++i;
            if (i + 1 < input.size()) i += 2;
        } else {
            clean.push_back(input[i++]);
        }
    }

    // Find the first LAYOUT*(...) block if present; otherwise scan the whole snippet.
    std::string_view body(clean);
    if (const auto layoutPos = body.find("LAYOUT"); layoutPos != std::string_view::npos) {
        const auto open = body.find('(', layoutPos);
        if (open != std::string_view::npos) {
            int depth = 0;
            std::size_t close = std::string_view::npos;
            for (std::size_t i = open; i < body.size(); ++i) {
                if (body[i] == '(') ++depth;
                else if (body[i] == ')') {
                    if (--depth == 0) {
                        close = i;
                        break;
                    }
                }
            }
            if (close != std::string_view::npos && close > open) {
                body = body.substr(open + 1, close - open - 1);
            }
        }
    }

    // Split top-level comma-separated tokens (keeping nested parens like MT(MOD_LSFT, KC_F) intact).
    std::vector<wchar_t> seq;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= body.size(); ++i) {
        const bool end = (i == body.size());
        if (!end && body[i] == '(') ++depth;
        else if (!end && body[i] == ')') --depth;
        else if (end || (body[i] == ',' && depth == 0)) {
            const auto tok = Trim(body.substr(start, i - start));
            if (const wchar_t ch = DecodeQmkKeycode(tok)) seq.push_back(ch);
            start = i + 1;
        }
    }
    if (!LayoutFlatAlphaKeys(seq, hintForm, out)) return false;
    out.id = L"qmk-c-custom";
    out.name = L"QMK keymap.c";
    return true;
}

// Parses a plain-text 3-row keyboard diagram copied from blogs/X/Zenn/Wikipedia:
//   Q L U , .   F W R Y P
//   E I A O -   K T N S H
//   Z X C V ;   G D M J B
// Supports `|` split dividers, Markdown/ASCII table borders, full-width letters,
// and compact rows (`qwfpgjluy;` / `arstdhneio` / `zxcvbkm,./`).
bool TryParsePlainTextDiagram(std::string_view input, KeyboardFormFactor hintForm, KeyboardLayoutDefinition& out) {
    const std::wstring wide = FromUtf8(input);
    struct RowParsed {
        std::vector<wchar_t> keys;
        std::size_t splitIndex{0};  // 0 if no explicit split gap/bar detected
        std::size_t letters{0};
    };
    std::vector<RowParsed> rows;

    std::size_t lineStart = 0;
    while (lineStart <= wide.size()) {
        std::size_t lineEnd = wide.find(L'\n', lineStart);
        if (lineEnd == std::wstring::npos) lineEnd = wide.size();
        std::wstring_view line(wide.data() + lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        lineStart = lineEnd + 1;

        // Normalize full-width ASCII (Ａ-Ｚ, ａ-ｚ, symbols) to half-width.
        std::wstring norm;
        norm.reserve(line.size());
        for (wchar_t c : line) {
            if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
            else if (c == 0x3000) c = L' ';
            else if (c == 0xFF5C || c == 0x2502) c = L'|';  // full-width bar / box-drawing vertical
            norm.push_back(c);
        }

        // Skip obvious horizontal separator lines like "+---+---+---+" or "|---|---|".
        bool onlyBorder = true;
        for (wchar_t c : norm) {
            if (c != L' ' && c != L'-' && c != L'+' && c != L'=' && c != L'|' && c != L'_' &&
                c != 0x2500 && c != 0x253C && c != 0x250C && c != 0x2510 && c != 0x2514 && c != 0x2518) {
                onlyBorder = false;
                break;
            }
        }
        if (onlyBorder) continue;

        RowParsed parsed;
        std::size_t spaceRun = 0;
        bool sawKey = false;
        std::size_t maxGap = 0;
        std::size_t maxGapAt = 0;
        bool sawCenterBar = false;
        std::size_t centerBarAt = 0;

        // Check if this line is space/bar-tokenized vs compact ("qwfpgjluy;").
        std::size_t nonSpaceCount = 0;
        std::size_t tokenCount = 0;
        bool inTok = false;
        for (wchar_t c : norm) {
            if (c == L' ' || c == L'\t' || c == L'|') {
                inTok = false;
            } else {
                ++nonSpaceCount;
                if (!inTok) {
                    inTok = true;
                    ++tokenCount;
                }
            }
        }
        const bool compactRow = (tokenCount <= 2 && nonSpaceCount >= 7 && nonSpaceCount <= 14);

        if (compactRow) {
            for (wchar_t c : norm) {
                if (c == L' ' || c == L'\t' || c == L'|') {
                    if (sawKey && parsed.keys.size() >= 4 && parsed.keys.size() <= 7 && centerBarAt == 0) {
                        centerBarAt = parsed.keys.size();
                        sawCenterBar = true;
                    }
                    continue;
                }
                const auto lc = static_cast<wchar_t>(std::towlower(c));
                if (IsLayoutKeyChar(lc)) {
                    parsed.keys.push_back(lc);
                    if (lc >= L'a' && lc <= L'z') ++parsed.letters;
                    sawKey = true;
                }
            }
        } else {
            // Tokenize by whitespace and `|`; accept only 1-char typing keys so prose
            // words like "Top" or "Row:" on the same line are cleanly ignored.
            std::size_t i = 0;
            while (i < norm.size()) {
                if (norm[i] == L' ' || norm[i] == L'\t') {
                    ++spaceRun;
                    ++i;
                    continue;
                }
                if (norm[i] == L'|') {
                    if (sawKey && parsed.keys.size() >= 4 && parsed.keys.size() <= 7 && spaceRun >= 1) {
                        sawCenterBar = true;
                        centerBarAt = parsed.keys.size();
                    }
                    ++spaceRun;
                    ++i;
                    continue;
                }
                const std::size_t tokStart = i;
                while (i < norm.size() && norm[i] != L' ' && norm[i] != L'\t' && norm[i] != L'|') ++i;
                std::wstring_view tok(norm.data() + tokStart, i - tokStart);
                // Strip optional brackets like "[q]" or "(q)".
                if (tok.size() == 3 && ((tok.front() == L'[' && tok.back() == L']') ||
                                        (tok.front() == L'(' && tok.back() == L')'))) {
                    tok = tok.substr(1, 1);
                }
                if (tok.size() == 1) {
                    const auto lc = static_cast<wchar_t>(std::towlower(tok[0]));
                    if (IsLayoutKeyChar(lc)) {
                        if (sawKey && spaceRun > maxGap && parsed.keys.size() >= 4 && parsed.keys.size() <= 7) {
                            maxGap = spaceRun;
                            maxGapAt = parsed.keys.size();
                        }
                        parsed.keys.push_back(lc);
                        if (lc >= L'a' && lc <= L'z') ++parsed.letters;
                        sawKey = true;
                        spaceRun = 0;
                    }
                }
            }
        }
        if (parsed.keys.size() >= 6 && parsed.keys.size() <= 14 && parsed.letters >= 4) {
            if (sawCenterBar) parsed.splitIndex = centerBarAt;
            else if (maxGap >= 3) parsed.splitIndex = maxGapAt;
            rows.push_back(std::move(parsed));
        }
    }

    if (rows.size() < 3) return false;
    // Choose the 3 consecutive rows that cover the most unique alphabet letters.
    std::size_t bestStart = 0;
    std::size_t bestLetters = 0;
    for (std::size_t s = 0; s + 3 <= rows.size(); ++s) {
        std::array<bool, 26> seen{};
        std::size_t unique = 0;
        for (std::size_t r = 0; r < 3; ++r) {
            for (wchar_t c : rows[s + r].keys) {
                if (c >= L'a' && c <= L'z' && !seen[static_cast<std::size_t>(c - L'a')]) {
                    seen[static_cast<std::size_t>(c - L'a')] = true;
                    ++unique;
                }
            }
        }
        if (unique > bestLetters) {
            bestLetters = unique;
            bestStart = s;
        }
    }
    if (bestLetters < 20) return false;

    const bool detectedSplit =
        (rows[bestStart].splitIndex > 0 && rows[bestStart + 1].splitIndex > 0) || hintForm == KeyboardFormFactor::Split;
    const KeyboardFormFactor form = detectedSplit ? KeyboardFormFactor::Split : hintForm;

    out.keys.clear();
    out.id = L"text-custom";
    out.name = L"Custom Layout";
    out.form = form;

    for (int r = 0; r < 3; ++r) {
        const auto& row = rows[bestStart + static_cast<std::size_t>(r)];
        const std::size_t splitCol = row.splitIndex > 0 ? row.splitIndex : std::min<std::size_t>(5, row.keys.size() / 2);
        const float stagger = (form == KeyboardFormFactor::Staggered) ? kRowStagger[r] : 0.0f;
        for (std::size_t c = 0; c < row.keys.size(); ++c) {
            const float splitGap = (form == KeyboardFormFactor::Split && c >= splitCol) ? 2.0f : 0.0f;
            const std::uint8_t hand = c < splitCol ? 1 : 2;
            out.keys.push_back({row.keys[c], static_cast<float>(c) + stagger + splitGap, static_cast<float>(r), hand});
        }
    }
    return CountUniqueLetters(out.keys) >= 20;
}

}  // namespace

bool ParseKeyboardLayoutText(std::string_view input, KeyboardFormFactor hintForm, KeyboardLayoutDefinition& out,
                             std::wstring* detectedFormat) {
    // Strip UTF-8 BOM if present.
    if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB && static_cast<unsigned char>(input[2]) == 0xBF) {
        input.remove_prefix(3);
    }
    const auto trimmed = Trim(input);
    if (trimmed.empty()) return false;

    // 1. Try TEKITO layout TSV if lines look like `key\tx\ty`.
    {
        KeyboardLayoutDefinition tsv;
        std::istringstream ss{std::string(trimmed)};
        std::string line;
        bool sawTsvRow = false;
        while (std::getline(ss, line)) {
            const auto t = Trim(line);
            if (t.empty()) continue;
            if (t.front() == '#') {
                auto meta = Trim(t.substr(1));
                if (meta.starts_with("id ") || meta.starts_with("id\t")) tsv.id = FromUtf8(Trim(meta.substr(3)));
                else if (meta.starts_with("name ") || meta.starts_with("name\t")) tsv.name = FromUtf8(Trim(meta.substr(5)));
                else if (meta.starts_with("form ") || meta.starts_with("form\t")) {
                    const auto f = Trim(meta.substr(5));
                    if (f == "ortho" || f == "matrix") tsv.form = KeyboardFormFactor::Ortho;
                    else if (f == "split") tsv.form = KeyboardFormFactor::Split;
                    else tsv.form = KeyboardFormFactor::Staggered;
                }
                continue;
            }
            const auto tab1 = t.find('\t');
            if (tab1 == std::string_view::npos) continue;
            const auto tab2 = t.find('\t', tab1 + 1);
            if (tab2 == std::string_view::npos) continue;
            const auto k = Trim(t.substr(0, tab1));
            if (k.size() != 1) continue;
            const auto tab3 = t.find('\t', tab2 + 1);
            const auto xs = Trim(t.substr(tab1 + 1, tab2 - tab1 - 1));
            const auto ys = Trim(t.substr(tab2 + 1, tab3 == std::string_view::npos ? std::string_view::npos : tab3 - tab2 - 1));
            float x = 0.0f, y = 0.0f;
            const auto [xe, xerr] = std::from_chars(xs.data(), xs.data() + xs.size(), x);
            const auto [ye, yerr] = std::from_chars(ys.data(), ys.data() + ys.size(), y);
            if (xerr != std::errc{} || xe != xs.data() + xs.size() || yerr != std::errc{} || ye != ys.data() + ys.size()) {
                continue;
            }
            std::uint8_t hand = 0;
            if (tab3 != std::string_view::npos) {
                const auto hs = Trim(t.substr(tab3 + 1));
                if (hs == "L" || hs == "l" || hs == "1") hand = 1;
                else if (hs == "R" || hs == "r" || hs == "2") hand = 2;
            }
            tsv.keys.push_back({static_cast<wchar_t>(std::towlower(static_cast<unsigned char>(k[0]))), x, y, hand});
            sawTsvRow = true;
        }
        if (sawTsvRow && CountUniqueLetters(tsv.keys) >= 20) {
            if (tsv.id.empty()) tsv.id = L"custom";
            if (tsv.name.empty()) tsv.name = L"Custom Layout";
            out = std::move(tsv);
            if (detectedFormat) *detectedFormat = L"tsv";
            return true;
        }
    }

    // 2. Try JSON-based formats (Vial .vil, QMK keymap.json, VIA .json, KLE raw JSON).
    // Note: KLE "Raw Data" tab is often pasted without outer brackets: `["Q","W"],\n["A","S"]`.
    auto tryJson = [&](std::string_view jsonText) -> bool {
        JsonVal root;
        JsonParser parser(jsonText);
        if (!parser.Parse(root)) return false;
        if (root.kind == JsonVal::Kind::Object) {
            if (TryParseVialJson(root, hintForm, out)) {
                if (detectedFormat) *detectedFormat = L"vial";
                return true;
            }
            if (TryParseQmkOrViaJson(root, hintForm, out)) {
                if (detectedFormat) *detectedFormat = L"qmk";
                return true;
            }
        } else if (root.kind == JsonVal::Kind::Array) {
            if (TryParseKleJson(root, out)) {
                if (detectedFormat) *detectedFormat = L"kle";
                return true;
            }
        }
        return false;
    };

    if (trimmed.front() == '{' || trimmed.front() == '[') {
        if (tryJson(trimmed)) return true;
        // KLE Raw Data without outer `[ ... ]` wrapper (starts with `["Q",...],\n["A",...]`).
        if (trimmed.front() == '[') {
            std::string wrapped;
            wrapped.reserve(trimmed.size() + 2);
            wrapped.push_back('[');
            wrapped.append(trimmed);
            wrapped.push_back(']');
            if (tryJson(wrapped)) return true;
        }
    }

    // 3. Try QMK keymap.c / LAYOUT(...) snippet.
    if (TryParseQmkKeymapC(trimmed, hintForm, out)) {
        if (detectedFormat) *detectedFormat = L"keymap-c";
        return true;
    }

    // 4. Try plain-text 3-row keyboard diagram copied from blogs/X/Wikipedia.
    if (TryParsePlainTextDiagram(trimmed, hintForm, out)) {
        if (detectedFormat) *detectedFormat = L"text";
        return true;
    }

    return false;
}

bool ParseQmkKeymapWithInfo(std::string_view keymapJson, std::string_view infoJson, KeyboardLayoutDefinition& out) {
    JsonVal kmRoot, infoRoot;
    if (!JsonParser(keymapJson).Parse(kmRoot) || kmRoot.kind != JsonVal::Kind::Object) return false;
    if (!JsonParser(infoJson).Parse(infoRoot) || infoRoot.kind != JsonVal::Kind::Object) return false;

    const JsonVal* layers = kmRoot.Field("layers");
    if (!layers || layers->kind != JsonVal::Kind::Array || layers->arr.empty()) return false;
    const JsonVal& layer0 = layers->arr[0];
    if (layer0.kind != JsonVal::Kind::Array || layer0.arr.empty()) return false;

    const JsonVal* layouts = infoRoot.Field("layouts");
    if (!layouts || layouts->kind != JsonVal::Kind::Object || layouts->obj.empty()) return false;

    // Pick the layout matching keymap.json's "layout" field, or the first layout
    // whose key count matches layer0.
    std::string wantedName;
    if (const JsonVal* ln = kmRoot.Field("layout"); ln && ln->kind == JsonVal::Kind::String) {
        wantedName = ln->str;
    }
    const JsonVal* chosenLayout = nullptr;
    if (!wantedName.empty()) {
        if (const JsonVal* match = layouts->Field(wantedName)) chosenLayout = match->Field("layout");
    }
    if (!chosenLayout) {
        for (const auto& [name, def] : layouts->obj) {
            const JsonVal* arr = def.Field("layout");
            if (arr && arr->kind == JsonVal::Kind::Array && arr->arr.size() == layer0.arr.size()) {
                chosenLayout = arr;
                break;
            }
        }
    }
    if (!chosenLayout || chosenLayout->kind != JsonVal::Kind::Array || chosenLayout->arr.size() != layer0.arr.size()) {
        return false;
    }

    out.keys.clear();
    out.id = L"qmk-info-custom";
    if (const JsonVal* kb = infoRoot.Field("keyboard_name"); kb && kb->kind == JsonVal::Kind::String && !kb->str.empty()) {
        out.name = FromUtf8(kb->str);
    } else if (const JsonVal* kb2 = kmRoot.Field("keyboard"); kb2 && kb2->kind == JsonVal::Kind::String && !kb2->str.empty()) {
        out.name = FromUtf8(kb2->str);
    } else {
        out.name = L"QMK";
    }
    out.form = KeyboardFormFactor::Staggered;

    for (std::size_t i = 0; i < layer0.arr.size(); ++i) {
        if (layer0.arr[i].kind != JsonVal::Kind::String) continue;
        const wchar_t ch = DecodeQmkKeycode(layer0.arr[i].str);
        if (!ch) continue;
        const JsonVal& pos = chosenLayout->arr[i];
        const JsonVal* xv = pos.Field("x");
        const JsonVal* yv = pos.Field("y");
        if (!xv || !yv || xv->kind != JsonVal::Kind::Number || yv->kind != JsonVal::Kind::Number) continue;
        const JsonVal* wv = pos.Field("w");
        const JsonVal* hv = pos.Field("h");
        const float w = (wv && wv->kind == JsonVal::Kind::Number && wv->number > 0.0) ? static_cast<float>(wv->number) : 1.0f;
        const float h = (hv && hv->kind == JsonVal::Kind::Number && hv->number > 0.0) ? static_cast<float>(hv->number) : 1.0f;
        out.keys.push_back({ch, static_cast<float>(xv->number) + 0.5f * w, static_cast<float>(yv->number) + 0.5f * h, 0});
    }
    if (CountUniqueLetters(out.keys) < 20) return false;
    FinalizeHandsAndForm(out, false);
    return true;
}

bool ReadWindowsKeyboardLayout(KeyboardFormFactor form, KeyboardLayoutDefinition& out) {
#ifdef _WIN32
    const HKL hkl = GetKeyboardLayout(0);
    // Physical PS/2 Set 1 scan codes for the 3 main typing rows:
    // Row 0: Q..P + [ ] (0x10..0x1B)
    // Row 1: A..L + ; ' (0x1E..0x28)
    // Row 2: Z..M + , . / (0x2C..0x35)
    constexpr std::array<UINT, 12> kRow0 = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B};
    constexpr std::array<UINT, 11> kRow1 = {0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28};
    constexpr std::array<UINT, 10> kRow2 = {0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35};

    BYTE keyState[256]{};
    out.keys.clear();
    out.id = L"windows-os";
    out.name = L"Windows OS Layout";
    out.form = form;

    auto scanRow = [&](const auto& scancodes, int row) {
        const float stagger = (form == KeyboardFormFactor::Staggered) ? kRowStagger[row] : 0.0f;
        for (std::size_t c = 0; c < scancodes.size(); ++c) {
            const UINT vk = MapVirtualKeyExW(scancodes[c], MAPVK_VSC_TO_VK_EX, hkl);
            if (vk == 0) continue;
            wchar_t buf[8]{};
            // Flag 0x4 (Windows 10 1607+): do not disturb OS dead-key state.
            const int n = ToUnicodeEx(vk, scancodes[c], keyState, buf, 8, 4, hkl);
            if (n == 1) {
                const auto lc = static_cast<wchar_t>(std::towlower(buf[0]));
                if (IsLayoutKeyChar(lc)) {
                    const float splitGap = (form == KeyboardFormFactor::Split && c >= 5) ? 2.0f : 0.0f;
                    out.keys.push_back({lc, static_cast<float>(c) + stagger + splitGap, static_cast<float>(row),
                                        static_cast<std::uint8_t>(c < 5 ? 1 : 2)});
                }
            }
        }
    };
    scanRow(kRow0, 0);
    scanRow(kRow1, 1);
    scanRow(kRow2, 2);
    return CountUniqueLetters(out.keys) >= 20;
#else
    (void)form;
    (void)out;
    return false;
#endif
}

bool KeyboardLayoutsPackInstalled() {
    const auto dir = PackDirectory(L"keyboard-layouts");
    std::error_code ec;
    return !dir.empty() && std::filesystem::exists(dir / L"manifest.json", ec);
}

std::vector<KeyboardLayoutDefinition> ListInstalledKeyboardLayoutPresets() {
    std::vector<KeyboardLayoutDefinition> presets;
    const auto dir = PackDirectory(L"keyboard-layouts");
    std::error_code ec;
    if (dir.empty() || !std::filesystem::exists(dir, ec)) return presets;

    // Optional presets.tsv defines display order: id<TAB>file
    std::vector<std::filesystem::path> files;
    std::ifstream index(dir / L"presets.tsv", std::ios::binary);
    if (index) {
        std::string line;
        while (std::getline(index, line)) {
            const auto t = Trim(line);
            if (t.empty() || t.front() == '#') continue;
            const auto tab = t.find('\t');
            const auto rel = tab == std::string_view::npos ? t : Trim(t.substr(tab + 1));
            if (!rel.empty()) files.push_back(dir / FromUtf8(rel));
        }
    } else {
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == L".tsv") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
    }
    for (const auto& file : files) {
        KeyboardLayoutDefinition def;
        if (LoadKeyboardLayoutFile(file, def)) presets.push_back(std::move(def));
    }
    return presets;
}

void ApplyKeyboardFormFactor(KeyboardLayoutDefinition& layout, KeyboardFormFactor form) {
    if (layout.keys.empty()) {
        layout.form = form;
        return;
    }
    bool simpleThreeRows = true;
    for (const auto& k : layout.keys) {
        const float rounded = std::round(k.y);
        if (std::abs(k.y - rounded) > 0.05f || rounded < 0.0f || rounded > 2.0f) {
            simpleThreeRows = false;
            break;
        }
    }
    if (simpleThreeRows) {
        std::array<std::vector<KeyPlacement>, 3> rows;
        for (const auto& k : layout.keys) {
            const int r = std::clamp(static_cast<int>(std::lround(k.y)), 0, 2);
            rows[static_cast<std::size_t>(r)].push_back(k);
        }
        layout.keys.clear();
        for (int r = 0; r < 3; ++r) {
            auto& row = rows[static_cast<std::size_t>(r)];
            std::sort(row.begin(), row.end(), [](const KeyPlacement& a, const KeyPlacement& b) { return a.x < b.x; });
            const float stagger = (form == KeyboardFormFactor::Staggered) ? kRowStagger[r] : 0.0f;
            for (std::size_t c = 0; c < row.size(); ++c) {
                auto& k = row[c];
                const std::uint8_t hand = k.hand != 0 ? k.hand : static_cast<std::uint8_t>(c < 5 ? 1 : 2);
                const float splitGap = (form == KeyboardFormFactor::Split && hand == 2) ? 1.5f : 0.0f;
                k.x = static_cast<float>(c) + stagger + splitGap;
                k.y = static_cast<float>(r);
                k.hand = hand;
                layout.keys.push_back(k);
            }
        }
    } else if (form == KeyboardFormFactor::Split) {
        float minX = layout.keys.front().x;
        float maxX = layout.keys.front().x;
        for (const auto& k : layout.keys) {
            minX = std::min(minX, k.x);
            maxX = std::max(maxX, k.x);
        }
        const float midX = 0.5f * (minX + maxX);
        for (auto& k : layout.keys) {
            if (k.hand == 0) k.hand = k.x <= midX ? 1 : 2;
        }
    }
    layout.form = form;
}

}  // namespace tekito
