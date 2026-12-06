#include "Keys/Keymap.h"

#include "Foundation/Utf8.h"

#include <array>
#include <string_view>

namespace tekito::keys {
namespace {

// The preset tables (presets/*.keymap), as CMake put them in.
#include "KeymapPresets.inc"

struct Preset {
    std::wstring_view id;
    std::string_view japanese;
    std::string_view us;
};

// In the order Settings lists them (UserSettings::keyPreset).
constexpr Preset kPresets[] = {
    {L"tekito", kTekitoJis, kTekitoUs},
    {L"atok", kAtokJis, kAtokUs},
    {L"google", kGoogleJis, kGoogleUs},
};

}  // namespace

std::size_t PresetCount() noexcept { return std::size(kPresets); }

std::wstring_view PresetId(std::size_t preset) noexcept {
    return preset < std::size(kPresets) ? kPresets[preset].id : kPresets[0].id;
}

namespace {

struct Tables {
    std::array<std::array<Keymap, 2>, std::size(kPresets)> keymaps;
    // Lines of the preset files that did not read.
    std::size_t bad{0};
};

const Tables& PresetTables() {
    static const auto tables = [] {
        Tables read;
        for (std::size_t i = 0; i < std::size(kPresets); ++i) {
            std::size_t layout = 0;
            for (const auto source : {kPresets[i].japanese, kPresets[i].us}) {
                std::vector<std::size_t> bad;
                read.keymaps[i][layout++] = Keymap::Parse(utf8::Decode(source).value_or(L""), &bad);
                read.bad += bad.size();
            }
        }
        return read;
    }();
    return tables;
}

}  // namespace

const Keymap& PresetKeymap(std::size_t preset, Layout layout) {
    if (preset >= std::size(kPresets)) preset = 0;
    return PresetTables().keymaps[preset][layout == Layout::Us ? 1 : 0];
}

std::size_t PresetLinesNotRead() { return PresetTables().bad; }

const Keymap& DefaultKeymap() { return PresetKeymap(0, Layout::Japanese); }

}  // namespace tekito::keys
