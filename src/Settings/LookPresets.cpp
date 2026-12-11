#include "Settings/LookPresets.h"

#include "Settings/SettingsSchema.h"

#include <array>
#include <string_view>

namespace tekito::userdata {
namespace {

// The look settings, and each preset's values for them; the standard
// preset is the defaults.
constexpr std::array<std::wstring_view, 5> kLookSettings{
    L"modeUnderlineColors", L"modeIndicatorEnabled", L"mixSettledMarker", L"mixEnglishUnderline",
    L"candidateWindowScale"};
// Quiet: no colours, marks or badge.
constexpr std::array<int, 5> kQuiet{0, 0, 0, 0, 100};
// Clear: every colour, mark and badge, and a larger list.
constexpr std::array<int, 5> kClear{1, 1, 1, 1, 120};

int PresetValue(LookPreset preset, std::size_t i) {
    switch (preset) {
        case LookPreset::Quiet: return kQuiet[i];
        case LookPreset::Clear: return kClear[i];
        case LookPreset::Standard: break;
    }
    return FindSetting(kLookSettings[i])->get(UserSettings{});
}

}  // namespace

void ApplyLookPreset(UserSettings& settings, LookPreset preset) {
    for (std::size_t i = 0; i < kLookSettings.size(); ++i) {
        FindSetting(kLookSettings[i])->set(settings, PresetValue(preset, i));
    }
}

std::optional<LookPreset> MatchingLookPreset(const UserSettings& settings) {
    for (int p = 0; p < kLookPresetCount; ++p) {
        const auto preset = static_cast<LookPreset>(p);
        bool same = true;
        for (std::size_t i = 0; i < kLookSettings.size() && same; ++i) {
            same = FindSetting(kLookSettings[i])->get(settings) == PresetValue(preset, i);
        }
        if (same) return preset;
    }
    return std::nullopt;
}

std::wstring LookPresetsJson() {
    std::wstring json = L"[";
    for (int p = 0; p < kLookPresetCount; ++p) {
        if (p > 0) json += L',';
        json += L'{';
        for (std::size_t i = 0; i < kLookSettings.size(); ++i) {
            const auto* setting = FindSetting(kLookSettings[i]);
            const int value = PresetValue(static_cast<LookPreset>(p), i);
            if (i > 0) json += L',';
            json += L'"' + std::wstring(kLookSettings[i]) + L"\":";
            json += setting->isSwitch ? (value ? L"true" : L"false") : std::to_wstring(value);
        }
        json += L'}';
    }
    return json + L"]";
}

}  // namespace tekito::userdata
