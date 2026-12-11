#include "Foundation/KeyboardGeometry.h"

#include <cstdlib>
#include <cwctype>
#include <string_view>

namespace tekito {
namespace {

struct KeyPosition {
    int row;
    int column;
};

KeyPosition QwertyPosition(wchar_t character) noexcept {
    const auto lower = static_cast<wchar_t>(std::towlower(character));
    constexpr std::wstring_view rows[] = {L"qwertyuiop", L"asdfghjkl", L"zxcvbnm"};
    for (int row = 0; row < 3; ++row) {
        const auto index = rows[row].find(lower);
        if (index != std::wstring_view::npos) {
            return {row, static_cast<int>(index)};
        }
    }
    return {-1, -1};
}

}  // namespace

bool AreQwertyNeighbors(wchar_t left, wchar_t right) noexcept {
    const auto leftPosition = QwertyPosition(left);
    const auto rightPosition = QwertyPosition(right);
    if (leftPosition.row < 0 || rightPosition.row < 0) return false;
    const int rowDelta = std::abs(leftPosition.row - rightPosition.row);
    const int columnDelta = std::abs(leftPosition.column - rightPosition.column);
    return rowDelta == 0 ? columnDelta == 1 : rowDelta == 1 && columnDelta <= 1;
}

}  // namespace tekito
