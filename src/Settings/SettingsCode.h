#pragma once

#include "Settings/UserSettings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace tekito::userdata {

struct SettingsCodeResult {
    std::size_t applied{0};
    std::optional<std::wstring> keyChanges;
    std::optional<std::wstring> customToggleKey;
};

// Decodes a TEKITO settings code ("TEKITO-SETTINGS-2.<base64url>" or legacy
// "TEKITO-SETTINGS-1.<base64url>") and applies all recognized settings to
// `settings`. Secret mode, AI model, and excluded apps are intentionally
// skipped because they are PC-specific. Returns std::nullopt if `code` is not
// a valid settings code.
[[nodiscard]] std::optional<SettingsCodeResult> ApplySettingsCode(std::string_view code, UserSettings& settings);

}  // namespace tekito::userdata
