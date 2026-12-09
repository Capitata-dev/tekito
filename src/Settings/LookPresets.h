#pragma once

#include "Settings/UserSettings.h"

#include <optional>
#include <string>

namespace tekito::userdata {

// The look presets: each puts the settings of how TEKITO looks while typing
// at once (the mode's underline and badge, Mix's marks, the candidate
// list's size), apart from the key preset. A look setting changed
// afterwards leaves no preset (custom).
enum class LookPreset : int { Standard, Quiet, Clear };
inline constexpr int kLookPresetCount = 3;

// `settings` with the look settings of `preset`; the rest kept.
void ApplyLookPreset(UserSettings& settings, LookPreset preset);

// The preset `settings` look as; nothing when none (custom).
[[nodiscard]] std::optional<LookPreset> MatchingLookPreset(const UserSettings& settings);

// The presets in order, each as a JSON object of its look settings (named as
// Settings names them), for Settings: [{"modeUnderlineColors":true,...},...].
[[nodiscard]] std::wstring LookPresetsJson();

}  // namespace tekito::userdata
