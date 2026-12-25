#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <optional>

namespace tekito::settings {

// "--register [word]": opens a lightweight quick word-registration window
// pre-filled with the selected word (e.g. from Ctrl+F7 in TSF). Returns an
// exit code if "--register" was passed, or std::nullopt otherwise.
std::optional<int> RunQuickRegisterFromCommandLine(HINSTANCE instance);

}  // namespace tekito::settings
