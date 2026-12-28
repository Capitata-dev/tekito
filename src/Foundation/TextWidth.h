#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace tekito {

// Converts ASCII printable characters (including space) and half-width katakana
// (combining trailing voiced/semi-voiced marks) into their full-width forms.
// Characters that are already full-width or have no full-width equivalent stay
// unchanged.
[[nodiscard]] inline std::wstring ToFullWidth(std::wstring_view text) {
    // Half-width katakana U+FF61..U+FF9F mapped to full-width base characters.
    static constexpr wchar_t kHalfKanaBase[] = {
        L'。', L'「', L'」', L'、', L'・', L'ヲ', L'ァ', L'ィ', L'ゥ', L'ェ', L'ォ', L'ャ', L'ュ', L'ョ', L'ッ',
        L'ー', L'ア', L'イ', L'ウ', L'エ', L'オ', L'カ', L'キ', L'ク', L'ケ', L'コ', L'サ', L'シ', L'ス', L'セ',
        L'ソ', L'タ', L'チ', L'ツ', L'テ', L'ト', L'ナ', L'ニ', L'ヌ', L'ネ', L'ノ', L'ハ', L'ヒ', L'フ', L'ヘ',
        L'ホ', L'マ', L'ミ', L'ム', L'メ', L'モ', L'ヤ', L'ユ', L'ヨ', L'ラ', L'リ', L'ル', L'レ', L'ロ', L'ワ',
        L'ン', L'゛', L'゜',
    };
    static_assert(sizeof(kHalfKanaBase) / sizeof(kHalfKanaBase[0]) == 0xFF9F - 0xFF61 + 1);

    std::wstring out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (ch == L' ') {
            out.push_back(L'　');
        } else if (ch >= 0x21 && ch <= 0x7E) {
            out.push_back(static_cast<wchar_t>(ch + 0xFEE0));
        } else if (ch >= 0xFF61 && ch <= 0xFF9F) {
            wchar_t full = kHalfKanaBase[ch - 0xFF61];
            if (i + 1 < text.size()) {
                const wchar_t next = text[i + 1];
                if (next == L'ﾞ') {
                    if ((ch >= 0xFF76 && ch <= 0xFF84) || (ch >= 0xFF8A && ch <= 0xFF8E)) {
                        full = static_cast<wchar_t>(full + 1);
                        ++i;
                    } else if (ch == 0xFF73) {
                        full = L'ヴ';
                        ++i;
                    }
                } else if (next == L'ﾟ' && ch >= 0xFF8A && ch <= 0xFF8E) {
                    full = static_cast<wchar_t>(full + 2);
                    ++i;
                }
            }
            out.push_back(full);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

// Converts full-width ASCII (including ideographic space) back to half-width
// ASCII so context and lookup tables match full-width document text.
[[nodiscard]] inline std::wstring ToHalfWidthAsciiText(std::wstring_view text) {
    std::wstring out(text);
    for (auto& ch : out) {
        if (ch == L'　') {
            ch = L' ';
        } else if (ch >= 0xFF01 && ch <= 0xFF5E) {
            ch = static_cast<wchar_t>(ch - 0xFEE0);
        }
    }
    return out;
}

}  // namespace tekito
