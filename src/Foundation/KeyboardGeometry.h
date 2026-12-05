#pragma once

namespace tekito {

// Whether two letters sit next to each other on a QWERTY keyboard (same
// row, or the row above or below). Case does not matter. Slips in English
// and in romaji are both measured with it.
[[nodiscard]] bool AreQwertyNeighbors(wchar_t left, wchar_t right) noexcept;

}  // namespace tekito
