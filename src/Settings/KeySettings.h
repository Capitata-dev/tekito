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
    choices.altSwitches = settings.altSwitches;
    choices.altLeftMode = settings.altLeftMode;
    choices.altRightMode = settings.altRightMode;
    choices.switchModes = settings.switchModes;
    choices.switchOrder = settings.switchOrder;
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

}  // namespace tekito::userdata
