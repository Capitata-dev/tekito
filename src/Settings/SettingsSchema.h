#pragma once

#include "Settings/UserSettings.h"

#include <map>
#include <span>
#include <string>
#include <string_view>

namespace tekito::userdata {

// Whose a setting is: all modes', or one mode's own.
enum class SettingGroup { Common, Auto, Japanese, Mix };

// One setting, defined once (SettingsSchema.cpp): the key user.db keeps it
// under, the name Settings and the tools know it by, and its values. Its
// default is UserSettings'.
struct Setting {
    const char* stored;
    // nullptr: kept by TEKITO itself (the last mode used), not shown.
    const wchar_t* name;
    SettingGroup group;
    // On or off; otherwise a number from min to max.
    bool isSwitch;
    int min;
    int max;
    int (*get)(const UserSettings&);
    // Puts `value` in, within the setting's range.
    void (*set)(UserSettings&, int value);
    // The key an older version kept it under, read while `stored` was
    // never saved (nullptr: none).
    const char* older;
};

// Every setting, in the order they are saved.
[[nodiscard]] std::span<const Setting> AllSettings() noexcept;

// The setting Settings and the tools call `name`; nullptr when none is.
[[nodiscard]] const Setting* FindSetting(std::wstring_view name) noexcept;

// The settings user.db holds as `stored` (key and value), with what older
// versions saved read as it is now; what was never saved stays at its
// default.
[[nodiscard]] UserSettings SettingsFromStored(const std::map<std::string, int, std::less<>>& stored);

// Each shown setting as a JSON member ("name":value, switches as true or
// false), comma-separated, for Settings.
[[nodiscard]] std::wstring SettingsJsonMembers(const UserSettings& settings);

}  // namespace tekito::userdata
