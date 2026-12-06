#pragma once

#include <filesystem>
#include <string_view>

namespace tekito {

// The folder TEKITO keeps the user's things in: the user's
// LocalAppData\TEKITO (in an app container, the user's own profile's, not
// the container's); ~/.local/share/TEKITO without Windows. Empty when none
// can be found. The user's data (user.db) and the Data Packs are in it.
[[nodiscard]] std::filesystem::path UserDataRoot();

// Where the Data Packs are: TEKITO_DATA_PACK_DIR when it is set, else
// UserDataRoot()\data.
[[nodiscard]] std::filesystem::path DataPackRoot();

// The folder of the Data Pack `packId` under `root`: `root\packId` as
// TEKITO installs them, or `root\en\packId`, `root\ja\packId` or
// `root\common\packId` as the repository keeps them, by language. When it
// is in none of them, `root\packId`, where a new pack goes.
[[nodiscard]] std::filesystem::path FindDataPack(const std::filesystem::path& root, std::wstring_view packId);

// The folder of a Data Pack under DataPackRoot().
[[nodiscard]] std::filesystem::path PackDirectory(std::wstring_view packId);

// `path` made absolute, from `base` when it is relative and `base` is
// given; empty when it cannot be.
[[nodiscard]] std::filesystem::path AbsolutePath(std::filesystem::path path, const std::filesystem::path& base = {});

// An environment variable holding a path (ASCII name); empty when unset.
[[nodiscard]] std::filesystem::path EnvironmentPath(std::string_view name);

}  // namespace tekito
