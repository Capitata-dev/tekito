// Optional keyboard-layouts Data Pack management and custom keyboard layout
// configuration for slip/typo proximity modeling across Japanese, English,
// and Mix modes.

#include "apps/tekito-settings/SettingsApp.h"

#include "Foundation/Utf8.h"

#include <cmath>
#include <iomanip>
#include <sstream>

namespace tekito::settings {
namespace {

const wchar_t* FormFactorName(tekito::KeyboardFormFactor form) noexcept {
    switch (form) {
    case tekito::KeyboardFormFactor::Ortho: return L"ortho";
    case tekito::KeyboardFormFactor::Split: return L"split";
    default: return L"staggered";
    }
}

tekito::KeyboardFormFactor ParseFormFactor(std::wstring_view text,
                                           tekito::KeyboardFormFactor fallback = tekito::KeyboardFormFactor::Staggered) noexcept {
    if (text == L"ortho") return tekito::KeyboardFormFactor::Ortho;
    if (text == L"split") return tekito::KeyboardFormFactor::Split;
    if (text == L"staggered") return tekito::KeyboardFormFactor::Staggered;
    return fallback;
}

std::wstring FormatNumber(float value) {
    std::wostringstream out;
    out << std::fixed << std::setprecision(2) << value;
    auto text = out.str();
    while (!text.empty() && text.back() == L'0') text.pop_back();
    if (!text.empty() && text.back() == L'.') text.pop_back();
    return text.empty() ? L"0" : text;
}

bool ReadFileUtf8(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (out.size() >= 3 && out[0] == '\xEF' && out[1] == '\xBB' && out[2] == '\xBF') out.erase(0, 3);
    return !out.empty();
}

// Copies a validated local keyboard-layouts directory into `dataRoot/keyboard-layouts`.
bool CopyValidatedLocalPack(const std::filesystem::path& sourceDir, const std::filesystem::path& dataRoot) {
    tekito::userdata::DataPackStatus status;
    if (!tekito::userdata::ValidateDataPack(sourceDir, status) || status.packId != L"keyboard-layouts") {
        return false;
    }
    std::error_code ec;
    const auto target = dataRoot / L"keyboard-layouts";
    std::filesystem::create_directories(dataRoot, ec);
    const auto staging = dataRoot / L"keyboard-layouts.staging";
    std::filesystem::remove_all(staging, ec);
    std::filesystem::create_directories(staging, ec);
    for (const auto& entry : std::filesystem::directory_iterator(sourceDir, ec)) {
        if (!entry.is_regular_file()) continue;
        std::filesystem::copy_file(entry.path(), staging / entry.path().filename(),
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            std::filesystem::remove_all(staging, ec);
            return false;
        }
    }
    tekito::userdata::DataPackStatus stagedStatus;
    if (!tekito::userdata::ValidateDataPack(staging, stagedStatus) || stagedStatus.packId != L"keyboard-layouts") {
        std::filesystem::remove_all(staging, ec);
        return false;
    }
    const auto aside = dataRoot / L"keyboard-layouts.old";
    std::filesystem::remove_all(aside, ec);
    if (std::filesystem::exists(target, ec)) {
        std::filesystem::rename(target, aside, ec);
        if (ec) {
            std::filesystem::remove_all(staging, ec);
            return false;
        }
    }
    std::filesystem::rename(staging, target, ec);
    if (ec) {
        std::error_code restoreEc;
        if (std::filesystem::exists(aside, restoreEc)) std::filesystem::rename(aside, target, restoreEc);
        std::filesystem::remove_all(staging, restoreEc);
        return false;
    }
    std::filesystem::remove_all(aside, ec);
    return true;
}

// Finds a local copy of the optional pack (e.g. dev build or portable folder)
// when offline or before a release asset is published.
std::filesystem::path FindLocalKeyboardLayoutsPack(const std::filesystem::path& dataRoot) {
    std::error_code ec;
    const std::filesystem::path candidates[] = {
        dataRoot / L"optional" / L"keyboard-layouts",
        ExecutableDirectory() / L"optional-packs" / L"keyboard-layouts",
    };
    for (const auto& dir : candidates) {
        if (std::filesystem::is_regular_file(dir / L"manifest.json", ec)) return dir;
    }
    return {};
}

}  // namespace

std::wstring SettingsApp::KeyboardLayoutJson() const {
    const bool installed = tekito::KeyboardLayoutsPackInstalled();
    const bool isDefault = tekito::IsDefaultKeyboardLayout();
    const auto active = tekito::ActiveKeyboardLayout();

    std::wstring json = L"{\"installed\":";
    json += installed ? L"true" : L"false";
    json += L",\"downloading\":";
    json += keyboardLayoutsInstalling_ ? L"true" : L"false";
    json += L",\"error\":\"" + JsonEscape(keyboardLayoutsError_) + L"\"";
    json += L",\"bytes\":" + std::to_wstring(kKeyboardLayoutsPack.bytes);
    json += L",\"isDefault\":";
    json += isDefault ? L"true" : L"false";

    json += L",\"active\":{\"id\":\"" + JsonEscape(active.id) + L"\",\"name\":\"" + JsonEscape(active.name) +
            L"\",\"form\":\"" + FormFactorName(active.form) + L"\",\"keys\":[";
    for (std::size_t i = 0; i < active.keys.size(); ++i) {
        const auto& k = active.keys[i];
        if (i > 0) json += L',';
        std::wstring keyStr(1, k.key);
        json += L"{\"key\":\"" + JsonEscape(keyStr) + L"\",\"x\":" + FormatNumber(k.x) +
                L",\"y\":" + FormatNumber(k.y) + L",\"hand\":" + std::to_wstring(k.hand) + L",\"neighbors\":[";
        bool firstNeighbor = true;
        for (const auto& other : active.keys) {
            if (other.key == k.key) continue;
            if (!tekito::AreQwertyNeighbors(k.key, other.key)) continue;
            if (!firstNeighbor) json += L',';
            firstNeighbor = false;
            json += L"\"" + JsonEscape(std::wstring(1, other.key)) + L"\"";
        }
        json += L"]}";
    }
    json += L"]},\"presets\":[";
    if (installed) {
        const auto presets = tekito::ListInstalledKeyboardLayoutPresets();
        for (std::size_t i = 0; i < presets.size(); ++i) {
            if (i > 0) json += L',';
            json += L"{\"id\":\"" + JsonEscape(presets[i].id) + L"\",\"name\":\"" + JsonEscape(presets[i].name) +
                    L"\",\"form\":\"" + FormFactorName(presets[i].form) + L"\"}";
        }
    }
    json += L"]}";
    return json;
}

bool SettingsApp::ApplyAndSaveKeyboardLayout(const tekito::KeyboardLayoutDefinition& def, std::wstring& error) {
    if (def.id == L"qwerty" && def.form == tekito::KeyboardFormFactor::Staggered) {
        return ResetCustomKeyboardLayout(error);
    }
    const auto path = tekito::ActiveKeyboardLayoutPath();
    if (path.empty() || !tekito::SaveKeyboardLayoutFile(path, def)) {
        error = Text(L"The keyboard layout could not be saved.", L"キーボード配列を保存できませんでした。");
        return false;
    }
    tekito::SetActiveKeyboardLayout(def);
    if (runtime_) runtime_->NotifySettingsChanged();
    return true;
}

bool SettingsApp::ResetCustomKeyboardLayout(std::wstring& error) {
    const auto path = tekito::ActiveKeyboardLayoutPath();
    std::error_code ec;
    if (!path.empty() && std::filesystem::exists(path, ec)) {
        std::filesystem::remove(path, ec);
        if (ec) {
            error = Text(L"The keyboard layout could not be reset.", L"キーボード配列を元に戻せませんでした。");
            return false;
        }
    }
    tekito::ResetKeyboardLayoutToDefault();
    if (runtime_) runtime_->NotifySettingsChanged();
    return true;
}

void SettingsApp::FinishKeyboardLayoutsInstall(tekito::userdata::AiModelInstallError error) {
    keyboardLayoutsInstalling_ = false;
    using tekito::userdata::AiModelInstallError;
    if (error == AiModelInstallError::None && tekito::KeyboardLayoutsPackInstalled()) {
        keyboardLayoutsError_.clear();
    } else {
        keyboardLayoutsError_ =
            error == AiModelInstallError::Download
                ? Text(L"The keyboard layouts pack could not be downloaded. Check the connection and try again.",
                       L"キーボード配列パックをダウンロードできませんでした。接続を確認して、もう一度お試しください。")
            : error == AiModelInstallError::InUse
                ? Text(L"The keyboard layouts pack could not be installed. Close the apps you type in and try again.",
                       L"キーボード配列パックを配置できませんでした。入力中のアプリを閉じてから、もう一度お試しください。")
                : Text(L"The downloaded keyboard layouts pack was damaged. Try again.",
                       L"ダウンロードしたキーボード配列パックが壊れていました。もう一度お試しください。");
    }
    PostState();
}

bool SettingsApp::HandleKeyboardLayoutRequest(const std::wstring& type, const std::wstring& requestId,
                                              const WebMessage& message) {
    if (type == L"keyboardLayout.install") {
        if (keyboardLayoutsInstalling_) {
            Reply(requestId, false);
            return true;
        }
        keyboardLayoutsInstalling_ = true;
        keyboardLayoutsError_.clear();
        std::thread([hwnd = hwnd_, root = AiDataRoot()] {
            using tekito::userdata::AiModelInstallError;
            wchar_t folder[MAX_PATH]{};
            GetTempPathW(MAX_PATH, folder);
            const auto zipFile = std::filesystem::path(folder) /
                                 (L"tekito-keyboard-layouts-" + std::to_wstring(GetCurrentProcessId()) + L".zip");
            AiModelInstallError error = AiModelInstallError::Download;
            if (SUCCEEDED(URLDownloadToFileW(nullptr, kKeyboardLayoutsPack.url, zipFile.c_str(), 0, nullptr))) {
                error = tekito::userdata::InstallDataPacks(zipFile, kKeyboardLayoutsPack.sha256,
                                                           {kKeyboardLayoutsPack.pack}, root);
            }
            std::error_code ignored;
            std::filesystem::remove(zipFile, ignored);
            // Fall back to a validated local copy if present (e.g. dev build or offline package).
            if (error == AiModelInstallError::Download) {
                const auto localPack = FindLocalKeyboardLayoutsPack(root);
                if (!localPack.empty() && CopyValidatedLocalPack(localPack, root)) {
                    error = AiModelInstallError::None;
                }
            }
            PostMessageW(hwnd, kKeyboardLayoutsInstalled, static_cast<WPARAM>(error), 0);
        }).detach();
        Reply(requestId, true);
        PostState();
        return true;
    }

    if (type == L"keyboardLayout.installLocal") {
        const auto file = ChooseKeyboardLayoutPackFile();
        if (file.empty()) {
            Reply(requestId, true);
            return true;
        }
        bool ok = false;
        if (_wcsicmp(file.filename().c_str(), L"manifest.json") == 0) {
            ok = CopyValidatedLocalPack(file.parent_path(), AiDataRoot());
        } else {
            ok = tekito::userdata::InstallDataPacks(file, kKeyboardLayoutsPack.sha256,
                                                    {kKeyboardLayoutsPack.pack}, AiDataRoot()) ==
                 tekito::userdata::AiModelInstallError::None;
        }
        if (ok) keyboardLayoutsError_.clear();
        Reply(requestId, ok,
              ok ? L""
                 : Text(L"That file is not a valid TEKITO keyboard layouts pack.",
                        L"有効な TEKITO キーボード配列パックではありません。"));
        return true;
    }

    if (type == L"keyboardLayout.remove") {
        if (keyboardLayoutsInstalling_) {
            Reply(requestId, false);
            return true;
        }
        std::wstring error;
        (void)ResetCustomKeyboardLayout(error);
        const auto dir = tekito::PackDirectory(L"keyboard-layouts");
        std::error_code ec;
        bool removed = true;
        if (!dir.empty() && std::filesystem::exists(dir, ec)) {
            std::filesystem::remove_all(dir, ec);
            removed = !ec && !std::filesystem::exists(dir, ec);
        }
        Reply(requestId, removed,
              removed ? L""
                      : Text(L"The keyboard layouts pack could not be removed.",
                             L"キーボード配列パックを削除できませんでした。"));
        return true;
    }

    if (type == L"keyboardLayout.selectPreset") {
        const auto id = message.String(L"id");
        const auto formStr = message.String(L"form");
        const auto presets = tekito::ListInstalledKeyboardLayoutPresets();
        const auto it = std::find_if(presets.begin(), presets.end(),
                                     [&](const auto& p) { return p.id == id; });
        if (it == presets.end()) {
            Reply(requestId, false, Text(L"That preset was not found.", L"指定された配列が見つかりません。"));
            return true;
        }
        auto chosen = *it;
        if (!formStr.empty()) {
            tekito::ApplyKeyboardFormFactor(chosen, ParseFormFactor(formStr, chosen.form));
        }
        std::wstring error;
        const bool ok = ApplyAndSaveKeyboardLayout(chosen, error);
        Reply(requestId, ok, error);
        return true;
    }

    if (type == L"keyboardLayout.setForm") {
        const auto form = ParseFormFactor(message.String(L"form"));
        auto current = tekito::ActiveKeyboardLayout();
        tekito::ApplyKeyboardFormFactor(current, form);
        std::wstring error;
        const bool ok = ApplyAndSaveKeyboardLayout(current, error);
        Reply(requestId, ok, error);
        return true;
    }

    if (type == L"keyboardLayout.importText") {
        const auto text = message.String(L"text");
        const auto form = ParseFormFactor(message.String(L"form"));
        const auto customName = message.String(L"name");
        const std::string utf8 = tekito::ToUtf8(text);
        tekito::KeyboardLayoutDefinition parsed;
        std::wstring detectedFormat;
        if (!tekito::ParseKeyboardLayoutText(utf8, form, parsed, &detectedFormat)) {
            Reply(requestId, false,
                  Text(L"Could not recognize a keyboard layout. Paste 3 rows of keys, KLE JSON, Vial .vil, QMK/VIA JSON, or QMK LAYOUT(...).",
                       L"キーボード配列を読み取れませんでした。3行の配列図・KLE・Vial・QMK / VIA・LAYOUT(...) のいずれかを貼り付けてください。"));
            return true;
        }
        if (!customName.empty()) parsed.name = customName;
        std::wstring error;
        const bool ok = ApplyAndSaveKeyboardLayout(parsed, error);
        const std::wstring summary = ok ? (Text(L"Applied layout (", L"配列を適用しました（") + parsed.name + L" / " +
                                           detectedFormat + Text(L").", L"）"))
                                        : L"";
        Reply(requestId, ok, error, ok ? L",\"text\":\"" + JsonEscape(summary) + L"\"" : L"");
        return true;
    }

    if (type == L"keyboardLayout.importFile") {
        const auto form = ParseFormFactor(message.String(L"form"));
        const auto file = ChooseKeyboardLayoutFile();
        if (file.empty()) {
            Reply(requestId, true);
            return true;
        }
        std::string content;
        if (!ReadFileUtf8(file, content)) {
            Reply(requestId, false, Text(L"The file could not be read.", L"ファイルを読み込めませんでした。"));
            return true;
        }
        tekito::KeyboardLayoutDefinition parsed;
        std::wstring detectedFormat;
        bool ok = false;
        // If a sibling info.json sits beside keymap.json, automatically use its exact coordinates.
        const auto siblingInfo = file.parent_path() / L"info.json";
        std::error_code ec;
        if (file.extension() == L".json" && _wcsicmp(file.filename().c_str(), L"info.json") != 0 &&
            std::filesystem::is_regular_file(siblingInfo, ec)) {
            std::string infoContent;
            if (ReadFileUtf8(siblingInfo, infoContent) &&
                tekito::ParseQmkKeymapWithInfo(content, infoContent, parsed)) {
                detectedFormat = L"qmk+info";
                ok = true;
            }
        }
        if (!ok) {
            ok = tekito::ParseKeyboardLayoutText(content, form, parsed, &detectedFormat);
        }
        if (!ok) {
            Reply(requestId, false,
                  Text(L"Could not read a keyboard layout from that file.",
                       L"このファイルからキーボード配列を読み取れませんでした。"));
            return true;
        }
        if (parsed.name.empty() || parsed.name == L"Vial" || parsed.name == L"QMK / VIA" || parsed.name == L"KLE") {
            const auto stem = file.stem().wstring();
            if (!stem.empty()) parsed.name = stem;
        }
        std::wstring error;
        const bool saved = ApplyAndSaveKeyboardLayout(parsed, error);
        const std::wstring summary = saved ? (Text(L"Imported layout (", L"配列を読み込みました（") + parsed.name +
                                              L" / " + detectedFormat + Text(L").", L"）"))
                                           : L"";
        Reply(requestId, saved, error, saved ? L",\"text\":\"" + JsonEscape(summary) + L"\"" : L"");
        return true;
    }

    if (type == L"keyboardLayout.importQmkPair") {
        const auto keymapFile = ChooseKeyboardLayoutFile();
        if (keymapFile.empty()) {
            Reply(requestId, true);
            return true;
        }
        const auto infoFile = ChooseKeyboardLayoutInfoFile();
        if (infoFile.empty()) {
            Reply(requestId, true);
            return true;
        }
        std::string kmContent, infoContent;
        if (!ReadFileUtf8(keymapFile, kmContent) || !ReadFileUtf8(infoFile, infoContent)) {
            Reply(requestId, false, Text(L"The files could not be read.", L"ファイルを読み込めませんでした。"));
            return true;
        }
        tekito::KeyboardLayoutDefinition parsed;
        if (!tekito::ParseQmkKeymapWithInfo(kmContent, infoContent, parsed)) {
            Reply(requestId, false,
                  Text(L"Could not match keymap.json with info.json.",
                       L"keymap.json と info.json を対応づけられませんでした。"));
            return true;
        }
        std::wstring error;
        const bool saved = ApplyAndSaveKeyboardLayout(parsed, error);
        const std::wstring summary = saved ? (Text(L"Imported QMK layout (", L"QMK 配列を読み込みました（") +
                                              parsed.name + Text(L").", L"）"))
                                           : L"";
        Reply(requestId, saved, error, saved ? L",\"text\":\"" + JsonEscape(summary) + L"\"" : L"");
        return true;
    }

    if (type == L"keyboardLayout.readOs") {
        const auto form = ParseFormFactor(message.String(L"form"));
        tekito::KeyboardLayoutDefinition parsed;
        if (!tekito::ReadWindowsKeyboardLayout(form, parsed)) {
            Reply(requestId, false,
                  Text(L"Could not read the active Windows keyboard layout.",
                       L"Windows のキーボード配列を読み取れませんでした。"));
            return true;
        }
        std::wstring error;
        const bool saved = ApplyAndSaveKeyboardLayout(parsed, error);
        const std::wstring summary = saved ? Text(L"Loaded active Windows keyboard layout.",
                                                  L"Windows の現在の配列を読み取りました。")
                                           : L"";
        Reply(requestId, saved, error, saved ? L",\"text\":\"" + JsonEscape(summary) + L"\"" : L"");
        return true;
    }

    if (type == L"keyboardLayout.reset") {
        std::wstring error;
        const bool ok = ResetCustomKeyboardLayout(error);
        Reply(requestId, ok, error);
        return true;
    }

    return false;
}

}  // namespace tekito::settings
