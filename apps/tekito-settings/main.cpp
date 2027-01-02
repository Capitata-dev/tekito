// TEKITO.exe's Settings mode: the command-line tasks (the installer's and
// uninstaller's), then the window (SettingsApp.h).

#include "apps/tekito-settings/QuickRegister.h"
#include "apps/tekito-settings/SettingsApp.h"
#include "Keys/KeyChord.h"
#include "Settings/SettingsCode.h"

#include <fstream>
#include <iterator>

using namespace tekito::settings;

namespace {

// "--export-dictionaries <folder>" (the uninstaller's): the user's words
// saved into the folder, with no window: the Japanese words as Microsoft
// IME's word list, the English words as TEKITO's own file, each only when
// there are some. 0 when every list was written, 2 when one was not.
std::optional<int> ExportDictionariesFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::filesystem::path folder;
    for (int i = 1; arguments && i + 1 < count; ++i) {
        if (std::wstring_view(arguments[i]) == L"--export-dictionaries") folder = arguments[i + 1];
    }
    if (arguments) LocalFree(arguments);
    if (folder.empty()) return std::nullopt;
    const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
    if (!repository || !repository->Open()) return 2;
    tekito::UserDictionary english;
    std::vector<tekito::japanese::UserWord> japanese;
    if (!repository->Load(english) || !repository->LoadJapaneseUserWords(japanese)) return 2;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    bool written = true;
    if (!japanese.empty()) {
        written = tekito::userdata::WriteImeDictionary(japanese, folder / L"TEKITO Japanese words.txt") && written;
    }
    if (!english.Entries().empty()) {
        written = tekito::userdata::ExportUserDictionary(english, folder / L"TEKITO English words.tsv") && written;
    }
    return written ? 0 : 2;
}

// "--erase-user-data" (the uninstaller's, removing the user's data): the
// words, learning, settings and recent conversions erased from the user's
// database, which apps that still have TEKITO loaded keep open so it cannot
// be deleted until they close. 0 when erased, 2 when not.
std::optional<int> EraseUserDataFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    bool erase = false;
    for (int i = 1; arguments && i < count; ++i) erase = erase || std::wstring_view(arguments[i]) == L"--erase-user-data";
    if (arguments) LocalFree(arguments);
    if (!erase) return std::nullopt;
    const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
    if (!repository || !repository->Open()) return 2;
    return repository->EraseAll() ? 0 : 2;
}

// "--rescue <user.db> <user.key> <recovery code> <plain.db>": everything
// readable from an encrypted database, with its recovery code, written to a
// plain one (any PC; the files may come from another). 0 when written, 2
// when the code does not open the key.
std::optional<int> RescueFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::optional<int> result;
    for (int i = 1; arguments && i + 4 < count; ++i) {
        if (std::wstring_view(arguments[i]) != L"--rescue") continue;
        const std::wstring code = arguments[i + 3];
        std::string asciiCode;
        asciiCode.reserve(code.size());
        for (const wchar_t ch : code) asciiCode.push_back(static_cast<char>(ch & 0x7F));
        result = tekito::userdata::RescueDatabase(arguments[i + 1], arguments[i + 2], asciiCode, arguments[i + 4])
                     ? 0
                     : 2;
        break;
    }
    if (arguments) LocalFree(arguments);
    return result;
}

// "--apply-settings-code <file>" (the installer's): reads a TEKITO settings
// code from <file> and applies its recognized settings to the current user's
// database. 0 when applied, 2 when the code is invalid or could not be saved.
std::optional<int> ApplySettingsCodeFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::filesystem::path codeFile;
    for (int i = 1; arguments && i + 1 < count; ++i) {
        if (std::wstring_view(arguments[i]) == L"--apply-settings-code") {
            codeFile = arguments[i + 1];
            break;
        }
    }
    if (arguments) LocalFree(arguments);
    if (codeFile.empty()) return std::nullopt;
    std::ifstream in(codeFile, std::ios::binary);
    if (!in) return 2;
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF && static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }
    const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
    if (!repository || !repository->Open()) return 2;
    tekito::userdata::UserSettings settings;
    if (!repository->LoadSettings(settings)) return 2;
    const auto applied = tekito::userdata::ApplySettingsCode(raw, settings);
    if (!applied) return 2;
    if (applied->keyChanges && applied->keyChanges->size() <= 64 * 1024) settings.keyChanges = *applied->keyChanges;
    if (applied->customToggleKey) {
        if (applied->customToggleKey->empty()) {
            settings.customToggleKey.clear();
        } else if (const auto parsed = tekito::keys::ParseChord(*applied->customToggleKey)) {
            settings.customToggleKey = tekito::keys::ChordText(*parsed);
        }
    }
    if (!repository->SaveSettings(settings)) return 2;
    tekito::userdata::RuntimeModeState runtime(tekito::InputMode::Direct);
    runtime.NotifySettingsChanged();
    return 0;
}

// "--restore-rescue <user.db> <user.key> <code-file>" (the installer's):
// decrypts an encrypted backup using the recovery code in <code-file> and
// installs it as the current user's user.db, backing up any existing database.
// 0 when restored, 2 when the code did not unlock the backup or restore failed.
std::optional<int> RestoreRescueFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::filesystem::path srcDb, srcKey, codeFile;
    for (int i = 1; arguments && i + 3 < count; ++i) {
        if (std::wstring_view(arguments[i]) == L"--restore-rescue") {
            srcDb = arguments[i + 1];
            srcKey = arguments[i + 2];
            codeFile = arguments[i + 3];
            break;
        }
    }
    if (arguments) LocalFree(arguments);
    if (srcDb.empty()) return std::nullopt;
    std::ifstream in(codeFile, std::ios::binary);
    if (!in) return 2;
    std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    while (!code.empty() && (code.back() == '\r' || code.back() == '\n' || code.back() == ' ' || code.back() == '\t')) {
        code.pop_back();
    }
    while (!code.empty() && (code.front() == '\r' || code.front() == '\n' || code.front() == ' ' || code.front() == '\t')) {
        code.erase(code.begin());
    }
    if (code.empty()) return 2;

    const auto targetDb = tekito::userdata::DefaultUserDatabasePath();
    std::error_code ec;
    std::filesystem::create_directories(targetDb.parent_path(), ec);
    const auto tempPlain = targetDb.parent_path() / L"user.rescue.tmp.db";
    std::filesystem::remove(tempPlain, ec);
    if (!tekito::userdata::RescueDatabase(srcDb, srcKey, code, tempPlain)) {
        std::filesystem::remove(tempPlain, ec);
        return 2;
    }

    if (std::filesystem::is_regular_file(targetDb, ec)) {
        const auto backups = targetDb.parent_path() / L"backups";
        std::filesystem::create_directories(backups, ec);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t stamp[32]{};
        swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::filesystem::copy_file(targetDb, backups / (std::wstring(L"user-pre-rescue-") + stamp + L".db"),
                                   std::filesystem::copy_options::overwrite_existing, ec);
        const auto oldKey = targetDb.parent_path() / L"user.key";
        if (std::filesystem::is_regular_file(oldKey, ec)) {
            std::filesystem::copy_file(oldKey, backups / (std::wstring(L"user-pre-rescue-") + stamp + L".key"),
                                       std::filesystem::copy_options::overwrite_existing, ec);
        }
    }
    // Replace user.db (removing stale WAL/SHM/key files so the plain rescued DB opens cleanly).
    for (const wchar_t* extra : {L"user.db-wal", L"user.db-shm", L"user.key"}) {
        std::filesystem::remove(targetDb.parent_path() / extra, ec);
    }
    if (!MoveFileExW(tempPlain.c_str(), targetDb.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::filesystem::remove(tempPlain, ec);
        return 2;
    }
    tekito::userdata::RuntimeModeState runtime(tekito::InputMode::Direct);
    runtime.NotifySettingsChanged();
    runtime.NotifyDictionaryChanged();
    return 0;
}

// "--install-ai light|strong" (the installer's, when the user chose AI):
// downloads and installs the model, and what runs it, with no window, and
// turns it on. 0 when it is installed, 3 when it could not be downloaded,
// 4 when it could not be installed.
std::optional<int> InstallAiFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    int model = 0;
    for (int i = 1; arguments && i + 1 < count; ++i) {
        if (std::wstring_view(arguments[i]) != L"--install-ai") continue;
        const std::wstring_view which = arguments[i + 1];
        model = which == L"light" ? 1 : which == L"strong" ? 2 : -1;
    }
    if (arguments) LocalFree(arguments);
    if (model == 0) return std::nullopt;
    if (model < 0) return 4;
    using tekito::userdata::AiModelInstallError;
    const auto error = DownloadAiModel(model, tekito::DataPackRoot());
    if (error == AiModelInstallError::Download) return 3;
    if (error != AiModelInstallError::None) return 4;
    const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
    tekito::userdata::UserSettings settings;
    if (!repository || !repository->Open() || !repository->LoadSettings(settings)) return 4;
    settings.aiModel = model;
    return repository->SaveSettings(settings) ? 0 : 4;
}

}  // namespace

int RunTekitoSettings(HINSTANCE instance) {
    if (const auto quick = RunQuickRegisterFromCommandLine(instance)) return *quick;
    if (const auto companion = RunCompanionFromCommandLine()) return *companion;
    if (const auto exported = ExportDictionariesFromCommandLine()) return *exported;
    if (const auto erased = EraseUserDataFromCommandLine()) return *erased;
    if (const auto rescued = RescueFromCommandLine()) return *rescued;
    if (const auto restored = RestoreRescueFromCommandLine()) return *restored;
    if (const auto settingsCode = ApplySettingsCodeFromCommandLine()) return *settingsCode;
    if (const auto installed = InstallAiFromCommandLine()) return *installed;
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    HANDLE singleInstance = CreateMutexW(nullptr, TRUE, L"Local\\TEKITO.Settings.Singleton");
    if (!singleInstance || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(kClassName, nullptr)) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
            if (const auto hash = SettingsApp::StartPageHash(); !hash.empty()) {
                COPYDATASTRUCT data{kOpenPage, static_cast<DWORD>(hash.size() * sizeof(wchar_t)),
                                    const_cast<wchar_t*>(hash.c_str())};
                SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data));
            }
        }
        if (singleInstance) CloseHandle(singleInstance);
        if (comInitialized) CoUninitialize();
        return 0;
    }
    SettingsApp app;
    if (!app.Initialize(instance)) {
        MessageBoxW(nullptr, L"TEKITO Settings failed to start.", L"TEKITO",
                    MB_OK | MB_ICONERROR);
        ReleaseMutex(singleInstance);
        CloseHandle(singleInstance);
        if (comInitialized) CoUninitialize();
        return 1;
    }
    const int result = app.Run();
    ReleaseMutex(singleInstance);
    CloseHandle(singleInstance);
    if (comInitialized) CoUninitialize();
    return result;
}
