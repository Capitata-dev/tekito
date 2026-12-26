#include "Settings/SettingsCode.h"

#include "Foundation/Utf8.h"
#include "Settings/SettingsSchema.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <string>
#include <vector>

namespace tekito::userdata {
namespace {

constexpr std::string_view kPrefixV2 = "TEKITO-SETTINGS-2.";
constexpr std::string_view kPrefixV1 = "TEKITO-SETTINGS-1.";

std::string_view TrimAscii(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::optional<std::string> Base64UrlDecode(std::string_view encoded) {
    auto valueOf = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-' || c == '+') return 62;
        if (c == '_' || c == '/') return 63;
        return -1;
    };
    while (!encoded.empty() && encoded.back() == '=') encoded.remove_suffix(1);
    std::string out;
    out.reserve(encoded.size() * 3 / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : encoded) {
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        const int v = valueOf(c);
        if (v < 0) return std::nullopt;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

bool SkipWs(std::string_view s, std::size_t& pos) noexcept {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
    return pos < s.size();
}

std::optional<std::string> ParseJsonString(std::string_view s, std::size_t& pos) {
    if (pos >= s.size() || s[pos] != '"') return std::nullopt;
    ++pos;
    std::string out;
    while (pos < s.size()) {
        const char c = s[pos++];
        if (c == '"') return out;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= s.size()) return std::nullopt;
        const char esc = s[pos++];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (pos + 4 > s.size()) return std::nullopt;
                unsigned int cp = 0;
                const auto [end, ec] = std::from_chars(s.data() + pos, s.data() + pos + 4, cp, 16);
                if (ec != std::errc{} || end != s.data() + pos + 4) return std::nullopt;
                pos += 4;
                if (cp < 0x80) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default: return std::nullopt;
        }
    }
    return std::nullopt;
}

bool SkipJsonValue(std::string_view s, std::size_t& pos) {
    if (!SkipWs(s, pos)) return false;
    const char c = s[pos];
    if (c == '"') return ParseJsonString(s, pos).has_value();
    if (c == '{' || c == '[') {
        const char open = c;
        const char close = c == '{' ? '}' : ']';
        int depth = 1;
        ++pos;
        while (pos < s.size() && depth > 0) {
            if (s[pos] == '"') {
                if (!ParseJsonString(s, pos)) return false;
                continue;
            }
            if (s[pos] == open) ++depth;
            else if (s[pos] == close) --depth;
            ++pos;
        }
        return depth == 0;
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    return true;
}

std::vector<std::wstring_view> MapKeyNames(std::wstring_view name, bool v1) {
    if (!v1) return {name};
    if (name == L"escStepsBack") return {L"japaneseEscStepsBack", L"mixEscStepsBack"};
    if (name == L"showTypedKeys") return {L"japaneseShowTypedKeys", L"mixShowTypedKeys"};
    if (name == L"convertFromEnd") return {L"japaneseConvertFromEnd", L"mixConvertFromEnd"};
    if (name == L"shiftEnterCommitsToFocus") return {L"japaneseShiftEnterToFocus", L"mixShiftEnterToFocus"};
    if (name == L"bracketPairs") return {L"bracketPairs", L"japaneseBracketPairs", L"mixBracketPairs"};
    if (name == L"spacelessEnglish") return {L"spacelessEnglish", L"japaneseSpacelessEnglish", L"mixSpacelessEnglish"};
    if (name == L"englishSpelling") return {L"englishSpelling", L"mixEnglishSpelling"};
    if (name == L"doubledWordCheck") return {L"doubledWordCheck", L"mixDoubledWordCheck"};
    if (name == L"japaneseLetterDelay") return {L"japaneseLetterDelay", L"mixLetterDelay"};
    if (name == L"japaneseKanjiDelay") return {L"japaneseKanjiDelay", L"mixKanjiDelay"};
    if (name == L"japaneseKanjiMarker") return {L"japaneseKanjiMarker", L"mixKanjiMarker"};
    if (name == L"japaneseIgnoreCapsLock") return {L"japaneseIgnoreCapsLock", L"mixIgnoreCapsLock"};
    if (name == L"japaneseNumpadDirect") return {L"japaneseNumpadDirect", L"mixNumpadDirect"};
    if (name == L"japaneseAiDevice") return {L"aiDevice"};
    if (name == L"japaneseAiGpu") return {L"aiGpu"};
    if (name == L"japaneseSentenceModel") return {};
    return {name};
}

bool IsLeftOut(std::wstring_view key) noexcept {
    return key == L"secretMode" || key == L"aiModel" || key == L"excludedApps";
}

}  // namespace

std::optional<SettingsCodeResult> ApplySettingsCode(std::string_view code, UserSettings& settings) {
    const std::string_view trimmed = TrimAscii(code);
    const bool v1 = trimmed.starts_with(kPrefixV1);
    const bool v2 = trimmed.starts_with(kPrefixV2);
    if (!v1 && !v2) return std::nullopt;
    const std::string_view body = trimmed.substr(v1 ? kPrefixV1.size() : kPrefixV2.size());
    const auto decoded = Base64UrlDecode(body);
    if (!decoded) return std::nullopt;

    const std::string_view json = *decoded;
    std::size_t pos = 0;
    if (!SkipWs(json, pos) || json[pos] != '{') return std::nullopt;
    ++pos;

    SettingsCodeResult result;
    if (!SkipWs(json, pos)) return std::nullopt;
    if (json[pos] == '}') return result;

    while (pos < json.size()) {
        if (!SkipWs(json, pos)) return std::nullopt;
        const auto rawKey = ParseJsonString(json, pos);
        if (!rawKey) return std::nullopt;
        if (!SkipWs(json, pos) || json[pos] != ':') return std::nullopt;
        ++pos;
        if (!SkipWs(json, pos)) return std::nullopt;

        const std::wstring wkey = utf8::DecodeLenient(*rawKey);
        const auto mapped = MapKeyNames(wkey, v1);

        enum class ValKind { None, Bool, Int, Str };
        ValKind kind = ValKind::None;
        bool bval = false;
        int ival = 0;
        std::wstring sval;

        const char c = json[pos];
        if (c == '"') {
            const auto str = ParseJsonString(json, pos);
            if (!str) return std::nullopt;
            kind = ValKind::Str;
            sval = utf8::DecodeLenient(*str);
        } else if (json.compare(pos, 4, "true") == 0) {
            pos += 4;
            kind = ValKind::Bool;
            bval = true;
        } else if (json.compare(pos, 5, "false") == 0) {
            pos += 5;
            kind = ValKind::Bool;
            bval = false;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            const std::size_t start = pos;
            if (json[pos] == '-') ++pos;
            while (pos < json.size() && std::isdigit(static_cast<unsigned char>(json[pos]))) ++pos;
            const bool isFloat = pos < json.size() && (json[pos] == '.' || json[pos] == 'e' || json[pos] == 'E');
            if (isFloat) {
                if (!SkipJsonValue(json, pos)) return std::nullopt;
            } else {
                const auto [end, ec] = std::from_chars(json.data() + start, json.data() + pos, ival);
                if (ec == std::errc{} && end == json.data() + pos) kind = ValKind::Int;
            }
        } else {
            if (!SkipJsonValue(json, pos)) return std::nullopt;
        }

        for (const std::wstring_view key : mapped) {
            if (IsLeftOut(key)) continue;
            if (key == L"keyChanges" && kind == ValKind::Str) {
                result.keyChanges = sval;
                ++result.applied;
                continue;
            }
            if (key == L"customToggleKey" && kind == ValKind::Str) {
                result.customToggleKey = sval;
                ++result.applied;
                continue;
            }
            const auto* setting = FindSetting(key);
            if (!setting) continue;
            if (setting->isSwitch && kind == ValKind::Bool) {
                setting->set(settings, bval ? 1 : 0);
                ++result.applied;
            } else if (!setting->isSwitch && kind == ValKind::Int) {
                setting->set(settings, ival);
                ++result.applied;
            }
        }

        if (!SkipWs(json, pos)) return std::nullopt;
        if (json[pos] == '}') return result;
        if (json[pos] != ',') return std::nullopt;
        ++pos;
    }
    return std::nullopt;
}

}  // namespace tekito::userdata
