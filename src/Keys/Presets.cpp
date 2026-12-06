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

constexpr Preset kPresets[] = {
    {L"tekito", kTekitoJis, kTekitoUs},
};

}  // namespace

std::size_t PresetCount() noexcept { return std::size(kPresets); }

std::wstring_view PresetId(std::size_t preset) noexcept {
    return preset < std::size(kPresets) ? kPresets[preset].id : kPresets[0].id;
}

const Keymap& PresetKeymap(std::size_t preset, Layout layout) {
    static const auto tables = [] {
        std::array<std::array<Keymap, 2>, std::size(kPresets)> read;
        for (std::size_t i = 0; i < std::size(kPresets); ++i) {
            read[i][0] = Keymap::Parse(utf8::Decode(kPresets[i].japanese).value_or(L""));
            read[i][1] = Keymap::Parse(utf8::Decode(kPresets[i].us).value_or(L""));
        }
        return read;
    }();
    if (preset >= std::size(kPresets)) preset = 0;
    return tables[preset][layout == Layout::Us ? 1 : 0];
}

const Keymap& DefaultKeymap() { return PresetKeymap(0, Layout::Japanese); }

}  // namespace tekito::keys
