#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

// Physical arrangement style of a keyboard layout.
enum class KeyboardFormFactor : std::uint8_t {
    Staggered = 0,  // Standard ANSI/JIS row-staggered (rows shifted 0, +0.25u, +0.75u)
    Ortho = 1,      // Ortholinear / matrix / column-staggered grid
    Split = 2,      // Split keyboard (left and right halves are physically separated)
};

// One key's physical position in key units (1.0u = standard key pitch).
// `hand`: 0 = unified/unspecified, 1 = left half, 2 = right half.
struct KeyPlacement {
    wchar_t key{0};
    float x{0.0f};
    float y{0.0f};
    std::uint8_t hand{0};
};

// A named keyboard layout used for slip/typo proximity modeling across
// Japanese, English, and Mix modes.
struct KeyboardLayoutDefinition {
    std::wstring id;
    std::wstring name;
    KeyboardFormFactor form{KeyboardFormFactor::Staggered};
    std::vector<KeyPlacement> keys;
};

// Whether two keys sit next to each other on the active keyboard layout
// (default: standard QWERTY). Case does not matter. Slips in English,
// Japanese romaji, and Mix are all measured with it.
[[nodiscard]] bool AreQwertyNeighbors(wchar_t left, wchar_t right) noexcept;

// Whether the active keyboard layout is the built-in default QWERTY geometry.
[[nodiscard]] bool IsDefaultKeyboardLayout() noexcept;

// Euclidean distance in key units between two keys on the active layout,
// or a negative value when either key is absent or sits on opposite halves
// of a split keyboard.
[[nodiscard]] float KeyboardKeyDistance(wchar_t left, wchar_t right) noexcept;

// Active layout metadata and placements (for Settings preview / diagnostics).
[[nodiscard]] KeyboardLayoutDefinition ActiveKeyboardLayout();

// Activates `layout` for the current process (thread-safe). If `layout.keys`
// is empty, resets to the built-in default QWERTY geometry.
void SetActiveKeyboardLayout(const KeyboardLayoutDefinition& layout);

// Resets the active layout to the built-in default QWERTY geometry.
void ResetKeyboardLayoutToDefault() noexcept;

// Loads/saves a keyboard layout TSV file:
//   # id <id>
//   # name <name>
//   # form staggered|ortho|split
//   <key>\t<x>\t<y>[\t<hand>]
[[nodiscard]] bool LoadKeyboardLayoutFile(const std::filesystem::path& path, KeyboardLayoutDefinition& out);
[[nodiscard]] bool SaveKeyboardLayoutFile(const std::filesystem::path& path, const KeyboardLayoutDefinition& layout);

// Path where the user's active custom keyboard layout is stored
// (`UserDataRoot()/keyboard-layout.tsv`).
[[nodiscard]] std::filesystem::path ActiveKeyboardLayoutPath();

// Reloads the active keyboard layout from `ActiveKeyboardLayoutPath()` when
// present (and resets to default QWERTY when absent or removed). Returns true
// when a custom layout is active after the reload.
bool ReloadActiveKeyboardLayout();

}  // namespace tekito
