#pragma once

#include "Keys/Keymap.h"
#include "Settings/UserSettings.h"

#include <algorithm>
#include <cstddef>

namespace tekito::userdata {

// The keymap as the user's settings make it, in three layers: the preset
// for the keyboard's layout, the mode keys Settings' simple rows chose,
// then the user's own changes to single keys.

// The mode keys the simple rows chose.
[[nodiscard]] inline keys::KeyChoices KeyChoicesFor(const UserSettings& settings) noexcept {
    keys::KeyChoices choices;
    choices.toggleKey = settings.toggleKey;
    choices.customToggleKey = settings.customToggleKey;
    choices.altSwitches = settings.altSwitches;
    choices.altLeftMode = settings.altLeftMode;
    choices.altRightMode = settings.altRightMode;
    choices.switchModes = settings.switchModes;
    choices.switchOrder = settings.switchOrder;
    choices.englishDownSelectsCandidate = settings.english.downSelectsCandidate;
    return choices;
}

// What the user's own changes are made over: the preset with the simple
// rows' choices.
[[nodiscard]] inline keys::Keymap KeymapBase(const UserSettings& settings, keys::Layout layout) {
    const auto preset = static_cast<std::size_t>(std::max(settings.keyPreset, 0));
    return keys::WithChanges(keys::PresetKeymap(preset, layout), keys::ChangesForChoices(KeyChoicesFor(settings)));
}

// Which key does what, as the user set it.
[[nodiscard]] inline keys::Keymap KeymapFor(const UserSettings& settings, keys::Layout layout) {
    return keys::WithChanges(KeymapBase(settings, layout), settings.keyChanges);
}

// The mode what switches without a key goes to (the taskbar button, the
// desktop companion): as the switch key goes, the round of the keymap's
// first NextMode row there always is; without one, the round Settings chose.
[[nodiscard]] inline InputMode NextKeymapMode(const UserSettings& settings, const keys::Keymap& keymap,
                                              bool japaneseProfile, InputMode current) {
    for (const auto& row : keymap.Rows()) {
        if (row.state != keys::KeyState::Any || row.operation != keys::Operation::NextMode) continue;
        const auto round = keys::ModeRound(row.argument);
        return NextRoundMode(settings, japaneseProfile, round, current);
    }
    return NextSwitchMode(settings, japaneseProfile, current);
}

}  // namespace tekito::userdata
