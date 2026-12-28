#pragma once

#include "Foundation/KeyboardGeometry.h"

#include <string>
#include <string_view>

namespace tekito {

// Auto-detects and parses a keyboard layout from:
//   - TEKITO layout TSV (`# id ...` + `key\tx\ty[\thand]`)
//   - Vial `.vil` JSON (`"layout": [[["KC_Q", ...], ...]]`)
//   - QMK Configurator / `keymap.json` or VIA backup `.json` (`"layers": [...]`)
//   - Keyboard Layout Editor (KLE) raw JSON (`[[{...}, "Q", "W", ...], ...]`)
//   - QMK `keymap.c` / `LAYOUT(...)` snippet
//   - Plain-text 3-row keyboard diagram copied from the web (supports spaces,
//     `|` split markers, ASCII/Markdown box tables, and compact 3-line rows)
//
// `hintForm` is used when the input format has no explicit physical coordinates
// or split markers. On success returns true, fills `out`, and (if non-null)
// writes a short format tag to `detectedFormat` (e.g. L"vial", L"qmk", L"kle",
// L"keymap-c", L"text", L"tsv").
[[nodiscard]] bool ParseKeyboardLayoutText(std::string_view input, KeyboardFormFactor hintForm,
                                           KeyboardLayoutDefinition& out, std::wstring* detectedFormat = nullptr);

// Parses a QMK `keymap.json` paired with a QMK `info.json` containing exact
// physical `(x, y)` switch coordinates for the referenced layout.
[[nodiscard]] bool ParseQmkKeymapWithInfo(std::string_view keymapJson, std::string_view infoJson,
                                          KeyboardLayoutDefinition& out);

// Reads the currently active Windows keyboard layout (for OS-level layouts
// such as Dvorak, Colemak, AZERTY, QWERTZ, or MSKLC custom layouts).
// Returns false on non-Windows platforms or if fewer than 16 letters map.
[[nodiscard]] bool ReadWindowsKeyboardLayout(KeyboardFormFactor form, KeyboardLayoutDefinition& out);

// Returns a list of preset keyboard layouts found in the `keyboard-layouts`
// Data Pack (`PackDirectory(L"keyboard-layouts")`). Empty when the pack is
// not installed.
[[nodiscard]] std::vector<KeyboardLayoutDefinition> ListInstalledKeyboardLayoutPresets();

// Returns true when the optional `keyboard-layouts` Data Pack is installed.
[[nodiscard]] bool KeyboardLayoutsPackInstalled();

// Adjusts `layout` to the requested form factor (Staggered, Ortho, or Split).
// For 3-row layouts, recalculates row stagger and split gap cleanly; for
// layouts with exact physical coordinates (KLE / QMK info.json), preserves
// coordinates and updates split-half hand assignments.
void ApplyKeyboardFormFactor(KeyboardLayoutDefinition& layout, KeyboardFormFactor form);

}  // namespace tekito
