#include "Foundation/DataPacks.h"

#include <cstdlib>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <userenv.h>
#pragma comment(lib, "userenv.lib")
#endif

namespace tekito {
namespace {

#if defined(_WIN32)
// In an app container (the Start menu's search, Store apps) LOCALAPPDATA
// is the app's own folder: the user's is found from the profile instead.
std::filesystem::path AppContainerLocalAppData() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    std::filesystem::path result;
    DWORD inContainer = 0;
    DWORD size = 0;
    if (GetTokenInformation(token, TokenIsAppContainer, &inContainer, sizeof(inContainer), &size) && inContainer) {
        wchar_t profile[MAX_PATH]{};
        DWORD length = MAX_PATH;
        if (GetUserProfileDirectoryW(token, profile, &length)) {
            result = std::filesystem::path(profile) / L"AppData" / L"Local";
        }
    }
    CloseHandle(token);
    return result;
}
#endif

}  // namespace

std::filesystem::path EnvironmentPath(std::string_view name) {
#if defined(_WIN32)
    const std::wstring wide(name.begin(), name.end());
    wchar_t* value = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&value, &length, wide.c_str()) == 0 && value && *value) {
        const std::filesystem::path path(value);
        std::free(value);
        return path;
    }
    std::free(value);
    return {};
#else
    const std::string narrow(name);
    if (const auto* value = std::getenv(narrow.c_str()); value && *value) return value;
    return {};
#endif
}

std::filesystem::path AbsolutePath(std::filesystem::path path, const std::filesystem::path& base) {
    if (path.empty()) return {};
    if (path.is_relative() && !base.empty()) path = base / path;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(path, error);
    return error ? std::filesystem::path{} : absolute;
}

std::filesystem::path UserDataRoot() {
#if defined(_WIN32)
    static const auto user = AppContainerLocalAppData();
    if (!user.empty()) return AbsolutePath(user / L"TEKITO");
    const auto localAppData = EnvironmentPath("LOCALAPPDATA");
    if (localAppData.empty()) return {};
    return AbsolutePath(localAppData / L"TEKITO");
#else
    const auto home = EnvironmentPath("HOME");
    if (home.empty()) return {};
    return AbsolutePath(home / ".local" / "share" / "TEKITO");
#endif
}

std::filesystem::path DataPackRoot() {
    const auto configured = EnvironmentPath("TEKITO_DATA_PACK_DIR");
    if (!configured.empty()) return AbsolutePath(configured);
    const auto root = UserDataRoot();
    return root.empty() ? root : root / L"data";
}

std::filesystem::path FindDataPack(const std::filesystem::path& root, std::wstring_view packId) {
    if (root.empty()) return {};
    auto installed = root / packId;
    std::error_code error;
    if (std::filesystem::is_directory(installed, error)) return installed;
    for (const wchar_t* language : {L"en", L"ja", L"common"}) {
        auto grouped = root / language / packId;
        if (std::filesystem::is_directory(grouped, error)) return grouped;
    }
    return installed;
}

std::filesystem::path PackDirectory(std::wstring_view packId) {
    return FindDataPack(DataPackRoot(), packId);
}

}  // namespace tekito
