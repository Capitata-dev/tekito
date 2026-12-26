// TEKITO single-EXE setup. The installer package (a zip) is appended to this
// executable; the wizard extracts it, verifies it and runs install.ps1.
// Without the package (TekitoUninstall.exe, which Installed apps runs with
// /uninstall) it uninstalls: it can export the user's words, then runs
// uninstall.ps1 to remove everything TEKITO put on the PC.
//
// The UI is drawn with Direct2D/DirectWrite on the Windows 11 Mica backdrop,
// in the same language as the candidate window and Settings: ink on glass,
// color only where something is on or selected.
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <d2d1_3.h>
#include <dwmapi.h>
#include <dwrite_3.h>
#include <shellapi.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <sddl.h>
#include <userenv.h>
#include <shlwapi.h>
#include <wincodec.h>
#include "WebView2.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

// The wizard speaks Japanese when Windows does. Preview builds can force it
// with TEKITO_PREVIEW_LANGUAGE=ja or =en.
bool UseJapanese() {
    static const bool japanese = [] {
#ifdef TEKITO_SETUP_PREVIEW
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"TEKITO_PREVIEW_LANGUAGE", value, 8) > 0) {
            return wcscmp(value, L"ja") == 0;
        }
#endif
        return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE;
    }();
    return japanese;
}

const wchar_t* Tr(const wchar_t* english, const wchar_t* japanese) {
    return UseJapanese() ? japanese : english;
}

constexpr char kPayloadMagic[] = "TEKITO_PAYLOAD_V1";
constexpr std::size_t kPayloadMagicSize = sizeof(kPayloadMagic) - 1;
constexpr int kLogoIcon = 101;
constexpr int kLicenseResource = 401;
// The payload's SHA-256, written into the program when it is packaged.
constexpr int kPayloadHashResource = 601;
constexpr int kWordmarkResource = 501;
constexpr int kFontResource = 301;  // M PLUS 1, the TEKITO typeface
constexpr UINT kWizardInstallComplete = WM_APP + 1;
constexpr UINT_PTR kAnimationTimer = 1;

// Layout, in DIPs.
constexpr float kWidth = 600.0f;
constexpr float kHeight = 460.0f;
constexpr float kMargin = 40.0f;
constexpr float kFooterTop = 400.0f;
constexpr float kButtonHeight = 36.0f;

template <typename T>
class Com {
public:
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& other) noexcept : pointer_(other.pointer_) { other.pointer_ = nullptr; }
    Com& operator=(Com&& other) noexcept {
        if (this != &other) {
            Reset();
            pointer_ = other.pointer_;
            other.pointer_ = nullptr;
        }
        return *this;
    }
    ~Com() { Reset(); }
    T* Get() const { return pointer_; }
    T** Put() { Reset(); return &pointer_; }
    T* operator->() const { return pointer_; }
    explicit operator bool() const { return pointer_ != nullptr; }
    void Reset() {
        if (pointer_) pointer_->Release();
        pointer_ = nullptr;
    }

private:
    T* pointer_{nullptr};
};

enum class Screen {
    Welcome, License, Options, Recovery, Installing, Done, Failed,
    Uninstall, Uninstalling, Uninstalled, UninstallFailed,
};

enum class Action {
    Install, Cancel, Options, OpenRecovery, ReadLicense, Agree, GetRuntime, CheckRuntime,
    Back, AcceptLicense, Browse, Shortcut, Finish, Retry, Close, Japanese, Ai, KeepEnglish,
    WithoutJapanese,
    PasteSettingsCode, LoadSettingsCodeFile, ClearSettingsCode,
    PickRescueDb, PasteRescueCode, LoadRescueCodeFile, ClearRescue, RepairToggle,
    Uninstall, ExportWords, UninstallWithoutExport, OpenExportFolder,
};

enum class Kind { Primary, Secondary, Quiet, Checkbox, Toggle, Link };

struct Control {
    Action action;
    Kind kind;
    D2D1_RECT_F rect;
    std::wstring label;
    bool enabled{true};
    bool checked{false};
};

struct Palette {
    D2D1_COLOR_F background;  // used where Mica is unavailable
    D2D1_COLOR_F ink;
    D2D1_COLOR_F ink2;
    D2D1_COLOR_F ink3;
    D2D1_COLOR_F card;
    D2D1_COLOR_F hairline;
    D2D1_COLOR_F recess;
    D2D1_COLOR_F primary;
    D2D1_COLOR_F primaryInk;
    D2D1_COLOR_F problem;
};

constexpr Palette kLight{
    {0.953f, 0.961f, 0.973f, 1.0f}, {0.059f, 0.090f, 0.125f, 1.0f}, {0.294f, 0.341f, 0.392f, 1.0f},
    {0.494f, 0.533f, 0.580f, 1.0f}, {1.0f, 1.0f, 1.0f, 0.72f},      {0.059f, 0.090f, 0.125f, 0.09f},
    {0.059f, 0.090f, 0.125f, 0.07f}, {0.067f, 0.094f, 0.125f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f},
    {0.761f, 0.255f, 0.047f, 1.0f},
};

constexpr Palette kDark{
    {0.086f, 0.098f, 0.118f, 1.0f}, {0.918f, 0.933f, 0.949f, 1.0f}, {0.635f, 0.678f, 0.722f, 1.0f},
    {0.431f, 0.471f, 0.514f, 1.0f}, {1.0f, 1.0f, 1.0f, 0.06f},      {1.0f, 1.0f, 1.0f, 0.08f},
    {0.0f, 0.0f, 0.0f, 0.28f},       {0.933f, 0.945f, 0.957f, 1.0f}, {0.047f, 0.063f, 0.078f, 1.0f},
    {0.984f, 0.573f, 0.235f, 1.0f},
};

#pragma pack(push, 1)
struct PayloadTrailer {
    char magic[kPayloadMagicSize];
    std::uint64_t payloadSize;
    std::uint64_t reserved;
};
#pragma pack(pop)

struct Wizard {
    // Where a failed install's record was kept (TEKITO-install.log).
    std::filesystem::path installLog;
    HWND window{};
    std::filesystem::path self;
    Screen screen{Screen::Welcome};
    std::filesystem::path installRoot;
    bool startMenuShortcut{true};
    // Japanese input: its data is downloaded from the release on GitHub.
    // On by default where Windows shows Japanese.
    bool japanese{UseJapanese()};
    // With Japanese: the AI model (light) that reads conversions again,
    // downloaded with what runs it. Off unless chosen.
    bool ai{false};
    // With Japanese: keep TEKITO in the English keyboard list too (the
    // Japanese one has Auto and Direct for English).
    bool keepEnglish{false};
    bool keepEnglishTouched{false};
    bool isUpgrade{false};
    bool hasJapaneseInstalled{false};
    bool repair{false};
    std::wstring installedVersion;
    std::string settingsCode;
    std::filesystem::path rescueDb;
    std::filesystem::path rescueKey;
    std::string rescueCode;
    std::wstring recoveryNotice;
    bool agreed{false};
    bool webViewReady{false};
    std::thread installThread;
    std::atomic<int> installExitCode{1};
    bool completed{false};
    float animation{0.0f};
    // How far the install is: the step setup runs (InstallStep), what
    // install.ps1 wrote it is doing (progressFile: "<stage> <fraction>"),
    // and what the bar shows (0 to 1, never going back).
    std::filesystem::path progressFile;
    std::atomic<int> installStep{0};
    std::wstring progressStage;
    double progressDone{0.0};
    float shownProgress{0.0f};
    int progressPoll{0};

    // Interaction.
    int hover{-1};
    int focus{0};
    bool keyboardFocus{false};
    bool pressed{false};
    float licenseScroll{0.0f};


    // Uninstalling: the installation, uninstall.ps1 (copied next to this
    // program, out of the folder it removes), whether the user's words are
    // exported first and where to.
    std::filesystem::path uninstallRoot;
    std::filesystem::path uninstallScript;
    bool exportWords{true};
    std::filesystem::path exportFolder;
    bool exported{false};

    // Rendering.
    UINT dpi{96};
    bool dark{false};
    bool mica{false};
    D2D1_COLOR_F accent{0.0f, 0.471f, 0.831f, 1.0f};
    Com<ID2D1Factory1> factory;
    Com<IDWriteFactory> dwrite;
    Com<IDWriteInMemoryFontFileLoader> fontLoader;
    Com<IDWriteFontCollection1> fonts;  // M PLUS 1; null falls back to Segoe UI
    Com<ID2D1HwndRenderTarget> target;
    Com<ID2D1Bitmap> icon;
    Com<ID2D1SvgDocument> wordmark;
    Com<IDWriteTextFormat> title;
    Com<IDWriteTextFormat> heading;
    Com<IDWriteTextFormat> headingCentered;
    Com<IDWriteTextFormat> bodyCentered;
    Com<IDWriteTextFormat> captionCentered;
    Com<IDWriteTextFormat> body;
    Com<IDWriteTextFormat> caption;
    Com<IDWriteTextFormat> button;
    Com<IDWriteTextFormat> mono;
    Com<IDWriteTextFormat> licenseFormat;
    Com<IDWriteTextLayout> license;
    std::wstring licenseText;
    std::vector<DWRITE_TEXT_RANGE> licenseHeadings;
};

const Palette& Colors(const Wizard& wizard) { return wizard.dark ? kDark : kLight; }

D2D1_COLOR_F WithAlpha(D2D1_COLOR_F color, float alpha) {
    color.a = alpha;
    return color;
}

// ---------------------------------------------------------------------------
// System queries.

bool AppsUseDarkTheme() {
#ifdef TEKITO_SETUP_PREVIEW
    wchar_t theme[16]{};
    if (GetEnvironmentVariableW(L"TEKITO_PREVIEW_THEME", theme, 16) > 0) return wcscmp(theme, L"dark") == 0;
#endif
    DWORD value = 1;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS &&
           value == 0;
}

D2D1_COLOR_F AccentColor() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD,
                     nullptr, &value, &size) != ERROR_SUCCESS) {
        return {0.0f, 0.471f, 0.831f, 1.0f};
    }
    return {(value & 0xff) / 255.0f, ((value >> 8) & 0xff) / 255.0f, ((value >> 16) & 0xff) / 255.0f, 1.0f};
}

std::wstring QuotePowerShell(std::wstring value) {
    std::wstring quoted = L"'";
    for (const wchar_t ch : value) {
        if (ch == L'\'') quoted += L"''";
        else quoted.push_back(ch);
    }
    quoted.push_back(L'\'');
    return quoted;
}

bool HasWebView2Runtime() {
    LPWSTR version = nullptr;
    if (SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) && version) {
        CoTaskMemFree(version);
        return true;
    }
    if (version) CoTaskMemFree(version);

    constexpr wchar_t kWebView2Client[] =
        L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4A2A-8C2B-7D8D7B5B4A3F}";
    const auto hasRegistryVersion = [&](HKEY root, REGSAM view) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, kWebView2Client, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS) {
            return false;
        }
        wchar_t found[64]{};
        DWORD type = 0;
        DWORD size = sizeof(found);
        const auto result = RegQueryValueExW(key, L"pv", nullptr, &type, reinterpret_cast<LPBYTE>(found), &size);
        RegCloseKey(key);
        return result == ERROR_SUCCESS && type == REG_SZ && found[0] != L'\0' &&
               std::wstring_view(found) != L"0.0.0.0";
    };
    for (const auto root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        if (hasRegistryVersion(root, KEY_WOW64_64KEY) || hasRegistryVersion(root, KEY_WOW64_32KEY)) {
            return true;
        }
    }
    return false;
}

void OpenAsUser(const std::wstring& target);

void OpenWebView2DownloadPage() { OpenAsUser(L"https://developer.microsoft.com/microsoft-edge/webview2/"); }

// Program Files: what is registered runs in every app and elevated, so it
// goes where only administrators can change it (not a folder of one's own).
std::filesystem::path DefaultInstallRoot() {
    PWSTR programFiles = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programFiles))) return {};
    const std::filesystem::path root = std::filesystem::path(programFiles) / L"TEKITO";
    CoTaskMemFree(programFiles);
    return root;
}

bool ResourceBytes(int id, const BYTE*& bytes, DWORD& size) {
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    const HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
    size = resource ? SizeofResource(module, resource) : 0;
    bytes = loaded && size ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
    return bytes != nullptr;
}

// The license is Markdown; strip the markup that would read as noise and
// remember which lines were headings.
void LoadLicenseText(Wizard& wizard) {
    wizard.licenseText.clear();
    wizard.licenseHeadings.clear();
    const BYTE* bytes = nullptr;
    DWORD size = 0;
    std::wstring text;
    if (ResourceBytes(kLicenseResource, bytes, size)) {
        const auto* chars = reinterpret_cast<const char*>(bytes);
        const int count = MultiByteToWideChar(CP_UTF8, 0, chars, static_cast<int>(size), nullptr, 0);
        text.resize(static_cast<std::size_t>(std::max(count, 0)));
        MultiByteToWideChar(CP_UTF8, 0, chars, static_cast<int>(size), text.data(), count);
    }
    if (text.empty()) text = Tr(L"The license text could not be loaded. See the license file in the TEKITO package.", L"使用許諾契約を読み込めませんでした。TEKITO のパッケージに含まれるライセンスファイルをご覧ください。");

    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find(L'\n', start);
        std::wstring line = text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty() && line.front() == L'>') line.erase(0, line.size() > 1 && line[1] == L' ' ? 2 : 1);
        bool heading = false;
        while (!line.empty() && line.front() == L'#') {
            heading = true;
            line.erase(line.begin());
        }
        if (heading && !line.empty() && line.front() == L' ') line.erase(line.begin());
        for (const wchar_t* marker : {L"**", L"`"}) {
            for (std::size_t at = 0; (at = line.find(marker, at)) != std::wstring::npos;) line.erase(at, wcslen(marker));
        }
        if (heading && !line.empty()) {
            wizard.licenseHeadings.push_back({static_cast<UINT32>(wizard.licenseText.size()),
                                              static_cast<UINT32>(line.size())});
        }
        wizard.licenseText += line;
        wizard.licenseText += L'\n';
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
}

// ---------------------------------------------------------------------------
// Install.

bool ReadPayloadBounds(const std::filesystem::path& self, std::uint64_t& payloadOffset, std::uint64_t& payloadSize) {
    std::error_code error;
    const auto fileSize = std::filesystem::file_size(self, error);
    if (error || fileSize < sizeof(PayloadTrailer)) return false;
    std::ifstream input(self, std::ios::binary);
    if (!input) return false;
    input.seekg(static_cast<std::streamoff>(fileSize - sizeof(PayloadTrailer)));
    PayloadTrailer trailer{};
    input.read(reinterpret_cast<char*>(&trailer), sizeof(trailer));
    if (!input || std::memcmp(trailer.magic, kPayloadMagic, kPayloadMagicSize) != 0) return false;
    if (trailer.payloadSize > fileSize - sizeof(PayloadTrailer)) return false;
    payloadSize = trailer.payloadSize;
    payloadOffset = fileSize - sizeof(PayloadTrailer) - payloadSize;
    return true;
}

bool CopyPayload(const std::filesystem::path& self, std::uint64_t payloadOffset, std::uint64_t payloadSize,
                 const std::filesystem::path& destination) {
    std::ifstream input(self, std::ios::binary);
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!input || !output) return false;
    input.seekg(static_cast<std::streamoff>(payloadOffset));
    std::vector<char> buffer(1024 * 1024);
    while (payloadSize != 0) {
        const auto chunk = static_cast<std::streamsize>(std::min<std::uint64_t>(payloadSize, buffer.size()));
        input.read(buffer.data(), chunk);
        if (input.gcount() != chunk) return false;
        output.write(buffer.data(), chunk);
        if (!output) return false;
        payloadSize -= static_cast<std::uint64_t>(chunk);
    }
    return true;
}

// A folder of setup's own for what it unpacks and runs elevated: in
// Windows' Temp folder (where nobody can rename or delete what another made),
// with a name nobody can guess, made new (never one already there), and
// changed by administrators and the system only; others can read it (the
// user's steps run from it, as the user, and read the install's record).
std::filesystem::path MakeTempDirectory() {
    wchar_t windows[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;AU)",
                                                              SDDL_REVISION_1, &descriptor, nullptr)) {
        return {};
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    std::filesystem::path made;
    for (unsigned int attempt = 0; attempt < 10 && made.empty(); ++attempt) {
        GUID guid{};
        wchar_t name[64]{};
        if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, name, static_cast<int>(std::size(name))) == 0) break;
        const auto candidate = std::filesystem::path(windows) / L"Temp" / (std::wstring(L"TEKITO-Setup-") + name);
        if (CreateDirectoryW(candidate.c_str(), &attributes)) made = candidate;
    }
    LocalFree(descriptor);
    return made;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &path))) return {};
    std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

// The environment of what setup runs elevated, made here rather than taken
// from the user's session (which the user's own programs can set: a PATH, a
// WINDIR or a .NET profiler that PowerShell would follow): Windows' own
// folders, PATH to System32 only, Windows' own PowerShell modules, and
// setup's own folder for temporary files and the profile folders PowerShell
// keeps its caches in.
std::wstring ElevatedEnvironment(const std::filesystem::path& folder) {
    wchar_t windows[MAX_PATH]{};
    wchar_t system[MAX_PATH]{};
    if (GetWindowsDirectoryW(windows, MAX_PATH) == 0 || GetSystemDirectoryW(system, MAX_PATH) == 0) return {};
    const std::wstring sys = system;
    const std::wstring own = folder.wstring();
    const std::wstring programFiles = KnownFolder(FOLDERID_ProgramFiles);
    const std::wstring programData = KnownFolder(FOLDERID_ProgramData);
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    std::vector<std::pair<std::wstring, std::wstring>> variables = {
        {L"ALLUSERSPROFILE", programData},
        {L"APPDATA", own},
        {L"CommonProgramFiles", KnownFolder(FOLDERID_ProgramFilesCommon)},
        {L"ComSpec", sys + L"\\cmd.exe"},
        {L"LOCALAPPDATA", own},
        {L"NUMBER_OF_PROCESSORS", std::to_wstring(info.dwNumberOfProcessors)},
        {L"OS", L"Windows_NT"},
        {L"Path", sys + L";" + sys + L"\\Wbem;" + sys + L"\\WindowsPowerShell\\v1.0"},
        {L"PATHEXT", L".COM;.EXE;.BAT;.CMD"},
        {L"PROCESSOR_ARCHITECTURE", info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? L"ARM64" : L"AMD64"},
        {L"ProgramData", programData},
        {L"ProgramFiles", programFiles},
        {L"ProgramFiles(x86)", KnownFolder(FOLDERID_ProgramFilesX86)},
        {L"ProgramW6432", programFiles},
        {L"PSModulePath", sys + L"\\WindowsPowerShell\\v1.0\\Modules"},
        {L"SystemDrive", std::wstring(windows, 2)},
        {L"SystemRoot", windows},
        {L"TEMP", own},
        {L"TMP", own},
        {L"USERPROFILE", own},
        {L"windir", windows},
    };
    std::sort(variables.begin(), variables.end(),
              [](const auto& a, const auto& b) { return _wcsicmp(a.first.c_str(), b.first.c_str()) < 0; });
    std::wstring block;
    for (const auto& [name, value] : variables) {
        if (value.empty()) continue;
        block += name + L"=" + value;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

// Whether the payload copied out is the one this program was packaged with:
// its SHA-256 against the one in the program's resources. The file setup was
// started from may be changed while it runs; the program in memory cannot.
bool PayloadMatches(const std::filesystem::path& zip) {
    const BYTE* expected = nullptr;
    DWORD size = 0;
    if (!ResourceBytes(kPayloadHashResource, expected, size) || size != 32) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return false;
    bool matches = false;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0))) {
        std::ifstream input(zip, std::ios::binary);
        std::vector<char> buffer(1024 * 1024);
        bool read = static_cast<bool>(input);
        while (read && input) {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = input.gcount();
            if (count > 0 && !BCRYPT_SUCCESS(BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()),
                                                            static_cast<ULONG>(count), 0))) {
                read = false;
            }
        }
        std::array<UCHAR, 32> digest{};
        matches = read && input.eof() && BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), 32, 0)) &&
                  std::memcmp(digest.data(), expected, 32) == 0;
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return matches;
}

// The steps setup runs, in order (Wizard::installStep).
enum InstallStep : int { kStepVerify = 0, kStepData, kStepProgram, kStepFinish };

// Where each stage install.ps1 tells (and setup's own check) sits on the
// bar, as fractions of the whole: the downloads take the most.
struct StageSpan {
    const wchar_t* stage;
    float from;
    float to;
};
constexpr StageSpan kStagesJapaneseAi[] = {
    {L"verify", 0.00f, 0.04f}, {L"check", 0.04f, 0.05f}, {L"download", 0.05f, 0.50f}, {L"unpack", 0.50f, 0.56f},
    {L"packs", 0.56f, 0.62f}, {L"program", 0.62f, 0.68f}, {L"finish", 0.68f, 0.70f}, {L"ai", 0.70f, 0.98f},
};
constexpr StageSpan kStagesJapanese[] = {
    {L"verify", 0.00f, 0.05f}, {L"check", 0.05f, 0.06f}, {L"download", 0.06f, 0.72f}, {L"unpack", 0.72f, 0.80f},
    {L"packs", 0.80f, 0.88f}, {L"program", 0.88f, 0.95f}, {L"finish", 0.95f, 1.00f},
};
constexpr StageSpan kStagesEnglish[] = {
    {L"verify", 0.00f, 0.10f}, {L"check", 0.10f, 0.12f}, {L"packs", 0.12f, 0.50f}, {L"program", 0.50f, 0.85f},
    {L"finish", 0.85f, 1.00f},
};

struct InstallChoices {
    std::filesystem::path installRoot;
    bool startMenuShortcut{true};
    bool japanese{false};
    bool ai{false};
    bool keepEnglish{false};
    bool preserveProfiles{false};
    bool repair{false};
    std::string settingsCode;
    std::filesystem::path rescueDb;
    std::filesystem::path rescueKey;
    std::string rescueCode;
};

std::filesystem::path PowerShellPath() {
    wchar_t systemDirectory[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return std::filesystem::path(systemDirectory) / LR"(WindowsPowerShell\v1.0\powershell.exe)";
}

// Windows PowerShell running `script` (its exit code passed on).
std::wstring PowerShellCommand(const std::wstring& script) {
    return L"-NoProfile -ExecutionPolicy Bypass -Command \"$ErrorActionPreference='Stop'; " + script +
           L"; exit $(if ($LASTEXITCODE) { $LASTEXITCODE } else { 0 })\"";
}

int WaitForExit(const PROCESS_INFORMATION& process) {
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exitCode);
}

// The administrator's part: PowerShell elevated, as setup is, in an
// environment of setup's own (ElevatedEnvironment).
// -1 when it could not start.
int RunElevated(const std::wstring& script, const std::filesystem::path& folder) {
    const auto powershell = PowerShellPath();
    if (powershell.empty()) return -1;
    std::wstring command = PowerShellCommand(script);
    std::vector<wchar_t> commandLine(command.begin(), command.end());
    commandLine.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    auto environment = ElevatedEnvironment(folder);
    if (environment.empty()) return -1;
    if (!CreateProcessW(powershell.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(), folder.c_str(), &startup,
                        &process)) {
        return -1;
    }
    return WaitForExit(process);
}

// The signed-in user's own token, the desktop's (Explorer's): what setup does
// in the user's folders and settings runs with it, never elevated, so nothing
// there can be turned against the administrator's rights. When another
// account approved the elevation, it is still the user at the desktop.
// Turns one of setup's own privileges on or off; whether it was on before.
bool SetPrivilege(const wchar_t* name, bool on) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    TOKEN_PRIVILEGES change{};
    TOKEN_PRIVILEGES before{};
    DWORD size = sizeof(before);
    change.PrivilegeCount = 1;
    change.Privileges[0].Attributes = on ? SE_PRIVILEGE_ENABLED : 0;
    bool wasOn = false;
    // AdjustTokenPrivileges succeeds without changing a privilege setup does
    // not hold (ERROR_NOT_ALL_ASSIGNED): then nothing was changed.
    if (LookupPrivilegeValueW(nullptr, name, &change.Privileges[0].Luid) &&
        AdjustTokenPrivileges(token, FALSE, &change, sizeof(before), &before, &size) &&
        GetLastError() == ERROR_SUCCESS && before.PrivilegeCount == 1) {
        wasOn = (before.Privileges[0].Attributes & SE_PRIVILEGE_ENABLED) != 0;
    } else {
        // Left as it is: nothing to turn back.
        wasOn = on;
    }
    CloseHandle(token);
    return wasOn;
}

HANDLE DesktopUserToken() {
    const HWND shell = GetShellWindow();
    DWORD processId = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &processId) || processId == 0) return nullptr;
    // Explorer may be another user's (a standard user, an administrator's
    // account approving): opening it takes the debug privilege, only for this.
    const bool debugWasOn = SetPrivilege(SE_DEBUG_NAME, true);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) {
        if (!debugWasOn) SetPrivilege(SE_DEBUG_NAME, false);
        return nullptr;
    }
    HANDLE token = nullptr;
    HANDLE primary = nullptr;
    if (OpenProcessToken(process, TOKEN_DUPLICATE, &token)) {
        // TOKEN_IMPERSONATE too: SHGetKnownFolderPath reads the user's folders with it.
        if (!DuplicateTokenEx(token, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE | TOKEN_ASSIGN_PRIMARY |
                                         TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                              nullptr, SecurityImpersonation, TokenPrimary, &primary)) {
            primary = nullptr;
        }
        CloseHandle(token);
    }
    CloseHandle(process);
    if (!debugWasOn) SetPrivilege(SE_DEBUG_NAME, false);
    return primary;
}

// The user's part: PowerShell as the user at the desktop, with the user's own
// environment. `userTemp` is set to the user's temporary folder (where its
// record goes). -2 when the user's token or environment could not be had, -3
// when it could not start as the user.
int RunAsUser(const std::wstring& script, const std::filesystem::path& folder, std::filesystem::path* userTemp = nullptr) {
    const auto powershell = PowerShellPath();
    if (powershell.empty()) return -1;
    const HANDLE token = DesktopUserToken();
    if (!token) return -2;
    LPVOID environment = nullptr;
    if (!CreateEnvironmentBlock(&environment, token, FALSE)) {
        CloseHandle(token);
        return -2;
    }
    if (userTemp) {
        for (auto* entry = static_cast<const wchar_t*>(environment); *entry; entry += wcslen(entry) + 1) {
            if (_wcsnicmp(entry, L"TEMP=", 5) == 0) *userTemp = std::filesystem::path(entry + 5);
        }
    }
    std::wstring command = L"\"" + powershell.wstring() + L"\" " + PowerShellCommand(script);
    std::vector<wchar_t> commandLine(command.begin(), command.end());
    commandLine.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessWithTokenW(token, 0, powershell.c_str(), commandLine.data(),
                                                 CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment,
                                                 folder.c_str(), &startup, &process);
    DestroyEnvironmentBlock(environment);
    CloseHandle(token);
    if (!started) return -3;
    return WaitForExit(process);
}

// A web page or folder opened for the user at the desktop, by Explorer as
// that user: not by the elevated setup (whose file associations the user's
// own programs can set).
void OpenAsUser(const std::wstring& target) {
    wchar_t windows[MAX_PATH]{};
    if (GetWindowsDirectoryW(windows, MAX_PATH) == 0) return;
    const auto explorer = std::filesystem::path(windows) / L"explorer.exe";
    const HANDLE token = DesktopUserToken();
    if (!token) return;
    std::wstring command = L"\"" + explorer.wstring() + L"\" \"" + target + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessWithTokenW(token, 0, explorer.c_str(), command.data(), 0, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    CloseHandle(token);
}

// A step's exit code as setup reports it: 5 PowerShell could not start, 6
// the user at the desktop could not be acted for, 7 it could not start as
// that user.
int StepCode(int code) { return code == -1 ? 5 : code == -2 ? 6 : code == -3 ? 7 : code; }

int InstallEmbeddedPackage(const std::filesystem::path& self, const InstallChoices& choices,
                           std::filesystem::path& installLog, const std::filesystem::path& progressFile,
                           std::atomic<int>& step) {
    std::uint64_t payloadOffset = 0;
    std::uint64_t payloadSize = 0;
    if (!ReadPayloadBounds(self, payloadOffset, payloadSize)) return 2;
    const auto tempRoot = MakeTempDirectory();
    if (tempRoot.empty()) return 3;
    const auto zipPath = tempRoot / L"TEKITO-package.zip";
    const auto packageRoot = tempRoot / L"package";
    std::error_code cleanupError;
    if (!CopyPayload(self, payloadOffset, payloadSize, zipPath)) {
        std::filesystem::remove_all(tempRoot, cleanupError);
        return 4;
    }
    // Nothing is unpacked or run from a payload that is not this program's.
    if (!PayloadMatches(zipPath)) {
        std::filesystem::remove_all(tempRoot, cleanupError);
        return 2;
    }
    std::filesystem::create_directory(packageRoot, cleanupError);
    std::filesystem::path settingsCodeFile;
    if (!choices.settingsCode.empty()) {
        settingsCodeFile = tempRoot / L"settings-code.txt";
        std::ofstream out(settingsCodeFile, std::ios::binary | std::ios::trunc);
        out.write(choices.settingsCode.data(), static_cast<std::streamsize>(choices.settingsCode.size()));
    }
    std::filesystem::path rescueCodeFile;
    if (!choices.rescueDb.empty() && !choices.rescueKey.empty() && !choices.rescueCode.empty()) {
        rescueCodeFile = tempRoot / L"rescue-code.txt";
        std::ofstream out(rescueCodeFile, std::ios::binary | std::ios::trunc);
        out.write(choices.rescueCode.data(), static_cast<std::streamsize>(choices.rescueCode.size()));
    }
    const auto flag = [](bool value) { return std::wstring(value ? L"$true" : L"$false"); };
    const std::wstring install = L"& " + QuotePowerShell((packageRoot / L"install.ps1").wstring()) +
                                 L" -SourceRoot " + QuotePowerShell(packageRoot.wstring()) +
                                 L" -InstallRoot " + QuotePowerShell(choices.installRoot.wstring()) +
                                 L" -StartMenuShortcut:" + flag(choices.startMenuShortcut) +
                                 L" -Japanese:" + flag(choices.japanese) +
                                 L" -KeepEnglishProfile:" + flag(choices.keepEnglish) +
                                 L" -PreserveProfiles:" + flag(choices.preserveProfiles) +
                                 (choices.repair ? L" -Repair" : L"") +
                                 (settingsCodeFile.empty() ? std::wstring{} : L" -SettingsCodeFile " + QuotePowerShell(settingsCodeFile.wstring())) +
                                 (rescueCodeFile.empty() ? std::wstring{}
                                                         : L" -RescueDbPath " + QuotePowerShell(choices.rescueDb.wstring()) +
                                                           L" -RescueKeyPath " + QuotePowerShell(choices.rescueKey.wstring()) +
                                                           L" -RescueCodeFile " + QuotePowerShell(rescueCodeFile.wstring())) +
                                 (choices.ai ? L" -AiModel light" : L"") +
                                 (progressFile.empty() ? std::wstring{} : L" -ProgressFile " + QuotePowerShell(progressFile.wstring()));
    std::filesystem::path userTemp;
    bool userStep = false;
    // Unpacked and checked against its manifest; the user's Data Packs (as
    // the user); the program (elevated); the keyboard list, Start menu and
    // the rest (as the user). install.ps1's own exit codes (Japanese data
    // not downloaded, AI model not installed) are passed on.
    int code = StepCode(RunElevated(L"Expand-Archive -LiteralPath " + QuotePowerShell(zipPath.wstring()) +
                                        L" -DestinationPath " + QuotePowerShell(packageRoot.wstring()) + L" -Force; & " +
                                        QuotePowerShell((packageRoot / L"verify-package.ps1").wstring()) +
                                        L" -PackageRoot " + QuotePowerShell(packageRoot.wstring()),
                                    tempRoot));
    if (code == 0) {
        userStep = true;
        step.store(kStepData);
        code = StepCode(RunAsUser(install + L" -Part data", packageRoot, &userTemp));
    }
    if (code == 0) {
        userStep = false;
        step.store(kStepProgram);
        code = StepCode(RunElevated(install + L" -Part program", tempRoot));
    }
    if (code == 0) {
        // Schedule reboot deletion for any in-use *.old-* binaries moved aside
        // during an upgrade so they do not accumulate in Program Files.
        std::error_code walkError;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 choices.installRoot, std::filesystem::directory_options::skip_permission_denied, walkError)) {
            if (walkError) break;
            if (entry.is_symlink(walkError) || !entry.is_regular_file(walkError)) continue;
            if (entry.path().filename().wstring().find(L".old-") != std::wstring::npos) {
                MoveFileExW(entry.path().c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            }
        }
        userStep = true;
        step.store(kStepFinish);
        code = StepCode(RunAsUser(install + L" -Part finish", packageRoot, &userTemp));
    }
    // A failed install keeps its record: the user's steps in the user's
    // temporary folder, the program's in setup's own folder.
    const auto log = (userStep && !userTemp.empty() ? userTemp : tempRoot) / L"TEKITO-install.log";
    const bool partialWarning = (code == 30 || code == 31 || code == 32);
    if (code != 0 && !partialWarning && std::filesystem::is_regular_file(log, cleanupError)) installLog = log;
    if (code != 0 && !partialWarning && !userStep && std::filesystem::is_regular_file(log, cleanupError)) {
        std::filesystem::remove_all(packageRoot, cleanupError);
        std::filesystem::remove(zipPath, cleanupError);
        if (!settingsCodeFile.empty()) std::filesystem::remove(settingsCodeFile, cleanupError);
        if (!rescueCodeFile.empty()) std::filesystem::remove(rescueCodeFile, cleanupError);
        // Kept to be read, and deleted at the next restart.
        MoveFileExW(log.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(tempRoot.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    } else {
        std::filesystem::remove_all(tempRoot, cleanupError);
    }
    return code;
}

// Documents\TEKITO words (date): a folder not there yet, in the documents of
// the user at the desktop.
std::filesystem::path ExportFolder() {
    const HANDLE token = DesktopUserToken();
    PWSTR documents = nullptr;
    const HRESULT found = SHGetKnownFolderPath(FOLDERID_Documents, 0, token, &documents);
    if (token) CloseHandle(token);
    if (FAILED(found)) return {};
    const std::filesystem::path root(documents);
    CoTaskMemFree(documents);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t date[16]{};
    swprintf_s(date, L"%04u-%02u-%02u", now.wYear, now.wMonth, now.wDay);
    const std::wstring name = std::wstring(Tr(L"TEKITO words", L"TEKITO の辞書")) + L" " + date;
    std::error_code error;
    for (int n = 1; n < 100; ++n) {
        const auto candidate = root / (n == 1 ? name : name + L" (" + std::to_wstring(n) + L")");
        if (!std::filesystem::exists(candidate, error)) return candidate;
    }
    return {};
}

// uninstall.ps1's exit code: 0 removed, 3 removed with files left for
// later, 30 the words could not be exported (nothing removed). The user's
// words and data as the user, the program elevated, the rest as the user.
int RunUninstall(const std::filesystem::path& script, const std::filesystem::path& installRoot,
                 const std::filesystem::path& exportFolder) {
    const auto folder = script.parent_path();
    const std::wstring uninstall = L"& " + QuotePowerShell(script.wstring()) + L" -InstallRoot " +
                                   QuotePowerShell(installRoot.wstring()) + L" -RemoveUserData";
    const std::wstring exportTo = exportFolder.empty() ? L"" : L" -ExportTo " + QuotePowerShell(exportFolder.wstring());
    int code = StepCode(RunAsUser(uninstall + exportTo + L" -Part words", folder));
    if (code != 0) return code;
    bool left = false;
    code = StepCode(RunElevated(uninstall + L" -Part program", folder));
    if (code != 0 && code != 3) return code;
    left = code == 3;
    code = StepCode(RunAsUser(uninstall + L" -Part finish", folder));
    if (code != 0 && code != 3) return code;
    return left || code == 3 ? 3 : 0;
}

std::wstring UninstallFailureMessage(int code) {
    if (code == 30) {
        return Tr(L"Your dictionary couldn't be exported, so nothing was removed. Try again, or uninstall without "
                  L"exporting it.",
                  L"ユーザー辞書を書き出せなかったため、何も削除されていません。もう一度お試しいただくか、"
                  L"書き出さずにアンインストールしてください。");
    }
    if (code == 6) {
        return Tr(L"The uninstaller couldn't act for the user signed in to Windows, so nothing was removed. Restart the "
                  L"PC and try again.",
                  L"Windows にサインインしている利用者として処理できなかったため、何も削除されていません。PC を再起動して、"
                  L"もう一度お試しください。");
    }
    if (code == 7) {
        return Tr(L"The uninstaller couldn't start a program for the user signed in to Windows. Make sure the Secondary "
                  L"Logon service is not disabled, then try again.",
                  L"Windows にサインインしている利用者としてプログラムを起動できませんでした。Secondary Logon サービスが"
                  L"無効になっていないことを確認して、もう一度お試しください。");
    }
    if (UseJapanese()) {
        return L"アンインストールがエラー " + std::to_wstring(code) + L" で停止しました。もう一度お試しください。";
    }
    return L"The uninstall stopped with error " + std::to_wstring(code) + L". Try again.";
}

void StartUninstall(Wizard& wizard) {
    wizard.hover = -1;
    wizard.focus = 0;
    wizard.pressed = false;
    wizard.screen = Screen::Uninstalling;
    wizard.installExitCode.store(1);
    SetTimer(wizard.window, kAnimationTimer, 16, nullptr);
#ifdef TEKITO_SETUP_PREVIEW
    return;  // the preview never uninstalls
#endif
    wizard.exportFolder = wizard.exportWords ? ExportFolder() : std::filesystem::path{};
    // The words were to be saved and there is nowhere to: nothing is removed.
    if (wizard.exportWords && wizard.exportFolder.empty()) {
        KillTimer(wizard.window, kAnimationTimer);
        wizard.installExitCode.store(30);
        wizard.screen = Screen::UninstallFailed;
        return;
    }
    const HWND window = wizard.window;
    const auto script = wizard.uninstallScript;
    const auto root = wizard.uninstallRoot;
    const auto folder = wizard.exportFolder;
    try {
        wizard.installThread = std::thread([&wizard, window, script, root, folder] {
            wizard.installExitCode.store(RunUninstall(script, root, folder));
            PostMessageW(window, kWizardInstallComplete, 0, 0);
        });
    } catch (...) {
        KillTimer(window, kAnimationTimer);
        wizard.installExitCode.store(5);
        wizard.screen = Screen::UninstallFailed;
    }
}

std::wstring FailureMessage(int code, const std::filesystem::path& log) {
    switch (code) {
    case 2: return Tr(L"This setup file is incomplete or damaged. Download TEKITO again and run the new file.", L"このセットアップファイルは不完全か、壊れています。TEKITO をダウンロードし直して、新しいファイルを実行してください。");
    case 3: return Tr(L"Setup couldn't create a temporary folder. Make sure the drive has free space, then try again.", L"一時フォルダーを作成できませんでした。ドライブの空き容量を確認して、もう一度お試しください。");
    case 4: return Tr(L"Setup couldn't unpack its files. Make sure the drive has free space, then try again.", L"ファイルを展開できませんでした。ドライブの空き容量を確認して、もう一度お試しください。");
    case 5: return Tr(L"Setup couldn't start Windows PowerShell, which it needs to install TEKITO.", L"インストールに必要な Windows PowerShell を起動できませんでした。");
    case 6: return Tr(L"Setup couldn't act for the user signed in to Windows, so nothing was installed. Restart the PC and try again.", L"Windows にサインインしている利用者として処理できなかったため、インストールされていません。PC を再起動して、もう一度お試しください。");
    case 7: return Tr(L"Setup couldn't start a program for the user signed in to Windows. Make sure the Secondary Logon service is not disabled, then try again.", L"Windows にサインインしている利用者としてプログラムを起動できませんでした。Secondary Logon サービスが無効になっていないことを確認して、もう一度お試しください。");
    case 20: return Tr(L"Setup couldn't download the Japanese data. Check the internet connection and try again, or install without Japanese.", L"日本語のデータをダウンロードできませんでした。インターネット接続を確認してもう一度お試しいただくか、日本語なしでインストールしてください。");
    case 21: return Tr(L"The downloaded Japanese data was not the file this installer expects. Try again, or download the latest TEKITO.", L"ダウンロードした日本語データが、このインストーラーの想定と一致しません。もう一度お試しいただくか、最新の TEKITO をダウンロードしてください。");
    default:
        if (UseJapanese()) {
            // Part of TEKITO may already be in place (the program, its
            // registration, before Installed apps lists it): setup run again
            // puts it in place whole.
            return L"インストールがエラー " + std::to_wstring(code) +
                   L" で停止しました。途中まで入った TEKITO は、もう一度セットアップを実行すると入れ直されます。" +
                   (log.empty() ? std::wstring() : L"繰り返し起きる場合は、" + log.wstring() + L" に詳しい記録があります。");
        }
        return L"The install step stopped with error " + std::to_wstring(code) +
               L". Part of TEKITO may already be installed; running setup again installs it whole" +
               (log.empty() ? std::wstring(L".") : L". If it keeps happening, " + log.wstring() + L" says why.");
    }
}

// The user at the desktop's temporary folder: where install.ps1, run as
// the user and elevated, writes how far it is.
std::filesystem::path UserTempFolder() {
    const HANDLE token = DesktopUserToken();
    if (!token) return {};
    std::filesystem::path folder;
    LPVOID environment = nullptr;
    if (CreateEnvironmentBlock(&environment, token, FALSE)) {
        for (auto* entry = static_cast<const wchar_t*>(environment); *entry; entry += wcslen(entry) + 1) {
            if (_wcsnicmp(entry, L"TEMP=", 5) == 0) folder = std::filesystem::path(entry + 5);
        }
        DestroyEnvironmentBlock(environment);
    }
    CloseHandle(token);
    return folder;
}

// Reads what install.ps1 last wrote it is doing: "<stage> <fraction>".
void ReadProgress(Wizard& wizard) {
    if (wizard.progressFile.empty()) return;
    std::ifstream in(wizard.progressFile, std::ios::binary);
    std::string stage;
    double done = 0.0;
    if (!(in >> stage >> done) || stage.size() > 16) return;
    wizard.progressStage.assign(stage.begin(), stage.end());
    wizard.progressDone = std::clamp(done, 0.0, 1.0);
}

// The bar's place now: the stage install.ps1 is in, within its span; setup's
// own check creeps along its span while it runs. Never goes back.
void UpdateProgress(Wizard& wizard) {
    const StageSpan* stages = kStagesEnglish;
    std::size_t count = std::size(kStagesEnglish);
    if (wizard.japanese && wizard.ai) {
        stages = kStagesJapaneseAi;
        count = std::size(kStagesJapaneseAi);
    } else if (wizard.japanese) {
        stages = kStagesJapanese;
        count = std::size(kStagesJapanese);
    }
    const auto span = [&](std::wstring_view name) -> const StageSpan* {
        for (std::size_t i = 0; i < count; ++i) {
            if (name == stages[i].stage) return &stages[i];
        }
        return nullptr;
    };
    float at = 0.0f;
    if (wizard.installStep.load() == kStepVerify || wizard.progressStage.empty()) {
        const auto* verify = span(L"verify");
        const float creep = 1.0f - std::exp(-wizard.animation * 0.6f);
        at = verify->from + (verify->to - verify->from) * 0.9f * creep;
    } else if (const auto* stage = span(wizard.progressStage)) {
        at = stage->from + (stage->to - stage->from) * static_cast<float>(wizard.progressDone);
    }
    wizard.shownProgress = std::max(wizard.shownProgress, std::min(at, 0.99f));
}

// What the bar says the install is doing.
const wchar_t* StageLabel(const Wizard& wizard) {
    const std::wstring_view stage = wizard.installStep.load() == kStepVerify ? L"verify" : wizard.progressStage;
    if (stage == L"download") return Tr(L"Downloading the Japanese data", L"日本語のデータをダウンロードしています");
    if (stage == L"unpack") return Tr(L"Checking the Japanese data", L"日本語のデータを確認しています");
    if (stage == L"packs") return Tr(L"Installing the dictionaries", L"辞書をインストールしています");
    if (stage == L"program") return Tr(L"Installing TEKITO", L"TEKITO をインストールしています");
    if (stage == L"ai") return Tr(L"Downloading the AI model", L"AI モデルをダウンロードしています");
    if (stage == L"finish") return Tr(L"Finishing", L"仕上げています");
    return Tr(L"Getting ready", L"準備しています");
}

void StartInstall(Wizard& wizard) {
    // The installing screen has no buttons: what the mouse was over is gone.
    wizard.hover = -1;
    wizard.focus = 0;
    wizard.pressed = false;
#ifdef TEKITO_SETUP_PREVIEW
    wizard.screen = Screen::Installing;  // the preview never installs
    SetTimer(wizard.window, kAnimationTimer, 16, nullptr);
    return;
#endif
    wizard.screen = Screen::Installing;
    wizard.installExitCode.store(1);
    wizard.installStep.store(kStepVerify);
    wizard.progressStage.clear();
    wizard.progressDone = 0.0;
    wizard.shownProgress = 0.0f;
    wizard.animation = 0.0f;
    if (const auto temp = UserTempFolder(); !temp.empty()) {
        wizard.progressFile = temp / L"TEKITO-setup-progress.txt";
        std::error_code ignored;
        std::filesystem::remove(wizard.progressFile, ignored);
    }
    SetTimer(wizard.window, kAnimationTimer, 16, nullptr);
    const HWND window = wizard.window;
    const auto self = wizard.self;
    const InstallChoices choices{wizard.installRoot, wizard.startMenuShortcut, wizard.japanese,
                                 wizard.japanese && wizard.ai, wizard.japanese && wizard.keepEnglish,
                                 wizard.isUpgrade && !wizard.keepEnglishTouched, wizard.repair,
                                 wizard.settingsCode, wizard.rescueDb, wizard.rescueKey, wizard.rescueCode};
    try {
        wizard.installThread = std::thread([&wizard, window, self, choices] {
            wizard.installExitCode.store(
                InstallEmbeddedPackage(self, choices, wizard.installLog, wizard.progressFile, wizard.installStep));
            PostMessageW(window, kWizardInstallComplete, 0, 0);
        });
    } catch (...) {
        KillTimer(window, kAnimationTimer);
        wizard.installExitCode.store(5);
        wizard.screen = Screen::Failed;
    }
}

// ---------------------------------------------------------------------------
// Layout.

float TextWidth(const Wizard& wizard, IDWriteTextFormat* format, const std::wstring& text) {
    Com<IDWriteTextLayout> layout;
    if (!format || FAILED(wizard.dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format,
                                                          1000.0f, 100.0f, layout.Put()))) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    return metrics.widthIncludingTrailingWhitespace;
}

D2D1_RECT_F FooterButton(int slotFromRight, float width = 116.0f) {
    const float right = kWidth - 28.0f - slotFromRight * (116.0f + 10.0f);
    return D2D1::RectF(right - width, kFooterTop, right, kFooterTop + kButtonHeight);
}

constexpr D2D1_RECT_F kWebViewCard{kMargin, 226.0f, kWidth - kMargin, 326.0f};
constexpr D2D1_RECT_F kLicenseCard{kMargin, 100.0f, kWidth - kMargin, 384.0f};
constexpr D2D1_RECT_F kOptionsCard{kMargin, 92.0f, kWidth - kMargin, 252.0f};
// With Japanese, the options card has a third row.
constexpr D2D1_RECT_F kOptionsCardJapanese{kMargin, 92.0f, kWidth - kMargin, 318.0f};
constexpr D2D1_RECT_F kRecoveryCard{kMargin, 88.0f, kWidth - kMargin, 374.0f};
// Welcome: the Japanese choice, and the license agreement under it.
float JapaneseRow(const Wizard& wizard) { return wizard.webViewReady ? 238.0f : 334.0f; }
float AgreeRow(const Wizard& wizard) { return wizard.webViewReady ? 336.0f : 366.0f; }
std::vector<Control> Controls(const Wizard& wizard) {
    std::vector<Control> controls;
    switch (wizard.screen) {
    case Screen::Welcome: {
        if (!wizard.webViewReady) {
            const float y = kWebViewCard.top + 58.0f;
            controls.push_back({Action::GetRuntime, Kind::Secondary, D2D1::RectF(58.0f, y, 188.0f, y + 32.0f), Tr(L"Get WebView2", L"WebView2 を入手")});
            controls.push_back({Action::CheckRuntime, Kind::Quiet, D2D1::RectF(196.0f, y, 306.0f, y + 32.0f), Tr(L"Check again", L"もう一度確認")});
        }
        const std::wstring japanese = wizard.isUpgrade && wizard.hasJapaneseInstalled
                                          ? Tr(L"Update Japanese data", L"日本語データも更新する")
                                          : Tr(L"Add Japanese input", L"日本語入力を追加する");
        const float japaneseRow = JapaneseRow(wizard);
        controls.push_back({Action::Japanese, Kind::Checkbox,
                            D2D1::RectF(kMargin, japaneseRow, kMargin + 30.0f + TextWidth(wizard, wizard.body.Get(), japanese),
                                        japaneseRow + 24.0f),
                            japanese, true, wizard.japanese});
        // The AI model, beside it: only with Japanese, which it converts.
        const std::wstring ai = Tr(L"Check with AI", L"AI で変換を見直す");
        const float aiLeft = kMargin + 30.0f + TextWidth(wizard, wizard.body.Get(), japanese) + 28.0f;
        controls.push_back({Action::Ai, Kind::Checkbox,
                            D2D1::RectF(aiLeft, japaneseRow, aiLeft + 30.0f + TextWidth(wizard, wizard.body.Get(), ai),
                                        japaneseRow + 24.0f),
                            ai, wizard.japanese, wizard.japanese && wizard.ai});
        const std::wstring agree = Tr(L"I agree to the license terms", L"使用許諾契約に同意する");
        const float agreeWidth = TextWidth(wizard, wizard.body.Get(), agree);
        const float row = AgreeRow(wizard);
        controls.push_back({Action::Agree, Kind::Checkbox, D2D1::RectF(kMargin, row, kMargin + 30.0f + agreeWidth, row + 24.0f),
                            agree, true, wizard.agreed});
        const float linkLeft = kMargin + 30.0f + agreeWidth + 12.0f;
        controls.push_back({Action::ReadLicense, Kind::Link, D2D1::RectF(linkLeft, row, linkLeft + 72.0f, row + 24.0f), Tr(L"Read them", L"内容を読む")});
        controls.push_back({Action::Options, Kind::Quiet, D2D1::RectF(22.0f, kFooterTop, 130.0f, kFooterTop + kButtonHeight), Tr(L"Options", L"オプション")});
        controls.push_back({Action::Cancel, Kind::Secondary, FooterButton(1), Tr(L"Cancel", L"キャンセル")});
        controls.push_back({Action::Install, Kind::Primary, FooterButton(0),
                            wizard.isUpgrade ? Tr(L"Update", L"アップデート") : Tr(L"Install", L"インストール"),
                            wizard.agreed && wizard.webViewReady});
        break;
    }
    case Screen::License:
        controls.push_back({Action::Back, Kind::Secondary, FooterButton(1), Tr(L"Back", L"戻る")});
        controls.push_back({Action::AcceptLicense, Kind::Primary, FooterButton(0), Tr(L"I agree", L"同意する")});
        break;
    case Screen::Options: {
        controls.push_back({Action::Shortcut, Kind::Toggle, D2D1::RectF(kOptionsCard.right - 66.0f, kOptionsCard.top + 104.0f,
                                                                       kOptionsCard.right - 18.0f, kOptionsCard.top + 132.0f),
                            Tr(L"Start menu shortcut", L"スタートメニューのショートカット"), true, wizard.startMenuShortcut});
        if (wizard.japanese) {
            controls.push_back({Action::KeepEnglish, Kind::Toggle,
                                D2D1::RectF(kOptionsCard.right - 66.0f, kOptionsCard.top + 166.0f,
                                            kOptionsCard.right - 18.0f, kOptionsCard.top + 194.0f),
                                Tr(L"Keep TEKITO for English keyboards", L"英語のキーボード一覧にも追加する"), true,
                                wizard.keepEnglish});
        }
        const bool hasRecoverySetup = !wizard.settingsCode.empty() || !wizard.rescueDb.empty() ||
                                      !wizard.rescueCode.empty() || wizard.repair;
        const std::wstring recLabel = hasRecoverySetup
                                          ? Tr(L"Recovery & migration (set)", L"復旧・引き継ぎ（設定済み）")
                                          : Tr(L"Recovery & migration", L"復旧・引き継ぎ");
        const float recW = std::max(140.0f, TextWidth(wizard, wizard.button.Get(), recLabel) + 28.0f);
        controls.push_back({Action::OpenRecovery, Kind::Secondary,
                            D2D1::RectF(kMargin, kFooterTop, kMargin + recW, kFooterTop + kButtonHeight), recLabel});
        controls.push_back({Action::Back, Kind::Primary, FooterButton(0), Tr(L"Done", L"完了")});
        break;
    }
    case Screen::Recovery: {
        const float left = kRecoveryCard.left + 18.0f;
        const float y1 = kRecoveryCard.top + 58.0f;
        controls.push_back({Action::PasteSettingsCode, Kind::Secondary, D2D1::RectF(left, y1, left + 114.0f, y1 + 28.0f),
                            Tr(L"Paste code", L"貼り付け")});
        controls.push_back({Action::LoadSettingsCodeFile, Kind::Secondary,
                            D2D1::RectF(left + 122.0f, y1, left + 236.0f, y1 + 28.0f), Tr(L"From file", L"ファイルから")});
        if (!wizard.settingsCode.empty()) {
            controls.push_back({Action::ClearSettingsCode, Kind::Quiet,
                                D2D1::RectF(left + 244.0f, y1, left + 314.0f, y1 + 28.0f), Tr(L"Clear", L"クリア")});
        }
        const float y2 = kRecoveryCard.top + 174.0f;
        controls.push_back({Action::PickRescueDb, Kind::Secondary, D2D1::RectF(left, y2, left + 122.0f, y2 + 28.0f),
                            Tr(L"Choose user.db", L"user.db を選択")});
        controls.push_back({Action::PasteRescueCode, Kind::Secondary,
                            D2D1::RectF(left + 130.0f, y2, left + 266.0f, y2 + 28.0f),
                            Tr(L"Paste recovery", L"コードを貼り付け")});
        controls.push_back({Action::LoadRescueCodeFile, Kind::Secondary,
                            D2D1::RectF(left + 274.0f, y2, left + 394.0f, y2 + 28.0f),
                            Tr(L"Code file", L"コードファイル")});
        if (!wizard.rescueDb.empty() || !wizard.rescueCode.empty()) {
            controls.push_back({Action::ClearRescue, Kind::Quiet,
                                D2D1::RectF(left + 402.0f, y2, left + 474.0f, y2 + 28.0f), Tr(L"Clear", L"クリア")});
        }
        controls.push_back({Action::RepairToggle, Kind::Toggle,
                            D2D1::RectF(kRecoveryCard.right - 66.0f, kRecoveryCard.top + 238.0f,
                                        kRecoveryCard.right - 18.0f, kRecoveryCard.top + 266.0f),
                            Tr(L"Verify and repair all files", L"全ファイルを再検証して修復"), true, wizard.repair});
        controls.push_back({Action::Options, Kind::Primary, FooterButton(0), Tr(L"Done", L"完了")});
        break;
    }
    case Screen::Installing:
        break;
    case Screen::Done:
        controls.push_back({Action::Finish, Kind::Primary, FooterButton(0), Tr(L"Finish", L"完了")});
        break;
    case Screen::Uninstall:
        controls.push_back({Action::ExportWords, Kind::Toggle, D2D1::RectF(kOptionsCard.right - 66.0f, kOptionsCard.top + 24.0f,
                                                                          kOptionsCard.right - 18.0f, kOptionsCard.top + 52.0f),
                            Tr(L"Export your dictionary", L"ユーザー辞書を書き出す"), true, wizard.exportWords});
        controls.push_back({Action::Cancel, Kind::Secondary,
                            D2D1::RectF(FooterButton(0, 148.0f).left - 126.0f, kFooterTop, FooterButton(0, 148.0f).left - 10.0f,
                                        kFooterTop + kButtonHeight),
                            Tr(L"Cancel", L"キャンセル")});
        controls.push_back({Action::Uninstall, Kind::Primary, FooterButton(0, 148.0f), Tr(L"Uninstall", L"アンインストール")});
        break;
    case Screen::Uninstalling:
        break;
    case Screen::Uninstalled: {
        if (wizard.exported) {
            const std::wstring open = Tr(L"Open the folder", L"フォルダーを開く");
            const float width = 16.0f + TextWidth(wizard, wizard.body.Get(), open);
            controls.push_back({Action::OpenExportFolder, Kind::Link,
                                D2D1::RectF((kWidth - width) / 2.0f, 304.0f, (kWidth + width) / 2.0f, 328.0f), open});
        }
        controls.push_back({Action::Finish, Kind::Primary, FooterButton(0), Tr(L"Close", L"閉じる")});
        break;
    }
    case Screen::UninstallFailed: {
        if (wizard.installExitCode.load() == 30) {
            controls.push_back({Action::Close, Kind::Quiet, D2D1::RectF(22.0f, kFooterTop, 130.0f, kFooterTop + kButtonHeight),
                                Tr(L"Close", L"閉じる")});
            const std::wstring without = Tr(L"Uninstall without exporting", L"書き出さずにアンインストール");
            const float width = TextWidth(wizard, wizard.body.Get(), without) + 40.0f;
            const D2D1_RECT_F retry = FooterButton(0);
            controls.push_back({Action::UninstallWithoutExport, Kind::Secondary,
                                D2D1::RectF(retry.left - 12.0f - width, retry.top, retry.left - 12.0f, retry.bottom), without});
        } else {
            controls.push_back({Action::Close, Kind::Secondary, FooterButton(1), Tr(L"Close", L"閉じる")});
        }
        controls.push_back({Action::Uninstall, Kind::Primary, FooterButton(0), Tr(L"Try again", L"再試行")});
        break;
    }
    case Screen::Failed: {
        // Without the Japanese data, English can still be installed.
        const int code = wizard.installExitCode.load();
        if (code == 20 || code == 21) {
            controls.push_back({Action::Close, Kind::Quiet, D2D1::RectF(22.0f, kFooterTop, 130.0f, kFooterTop + kButtonHeight),
                                Tr(L"Close", L"閉じる")});
            const std::wstring without = Tr(L"Install without Japanese", L"日本語なしでインストール");
            const float width = TextWidth(wizard, wizard.body.Get(), without) + 40.0f;
            const D2D1_RECT_F retry = FooterButton(0);
            controls.push_back({Action::WithoutJapanese, Kind::Secondary,
                                D2D1::RectF(retry.left - 12.0f - width, retry.top, retry.left - 12.0f, retry.bottom), without});
        } else {
            controls.push_back({Action::Close, Kind::Secondary, FooterButton(1), Tr(L"Close", L"閉じる")});
        }
        controls.push_back({Action::Retry, Kind::Primary, FooterButton(0), Tr(L"Try again", L"再試行")});
        break;
    }
    }
    return controls;
}

// ---------------------------------------------------------------------------
// Rendering.

// Loads the embedded M PLUS 1 into a private font collection.
void LoadBrandFont(Wizard& wizard) {
    Com<IDWriteFactory5> factory5;
    const BYTE* bytes = nullptr;
    DWORD size = 0;
    if (FAILED(wizard.dwrite->QueryInterface(IID_PPV_ARGS(factory5.Put()))) || !ResourceBytes(kFontResource, bytes, size) ||
        FAILED(factory5->CreateInMemoryFontFileLoader(wizard.fontLoader.Put())) ||
        FAILED(factory5->RegisterFontFileLoader(wizard.fontLoader.Get()))) {
        return;
    }
    Com<IDWriteFontFile> file;
    Com<IDWriteFontSetBuilder1> builder;
    Com<IDWriteFontSet> set;
    if (FAILED(wizard.fontLoader->CreateInMemoryFontFileReference(factory5.Get(), bytes, size, nullptr, file.Put())) ||
        FAILED(factory5->CreateFontSetBuilder(builder.Put())) || FAILED(builder->AddFontFile(file.Get())) ||
        FAILED(builder->CreateFontSet(set.Put()))) {
        return;
    }
    factory5->CreateFontCollectionFromFontSet(set.Get(), wizard.fonts.Put());
}

Com<IDWriteTextFormat> MakeFormat(const Wizard& wizard, const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                                 DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING,
                                 DWRITE_PARAGRAPH_ALIGNMENT paragraph = DWRITE_PARAGRAPH_ALIGNMENT_NEAR) {
    Com<IDWriteTextFormat> format;
    // Use the native Windows Fluent 2 system UI font stack (Segoe UI Variable on Win 11,
    // falling back to Segoe UI on older Windows) for consistent rendering across languages.
    const wchar_t* resolved = family ? family : L"Segoe UI";
    Com<IDWriteFontCollection> sysFonts;
    if (SUCCEEDED(wizard.dwrite->GetSystemFontCollection(sysFonts.Put(), FALSE))) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (FAILED(sysFonts->FindFamilyName(resolved, &idx, &exists)) || !exists) {
            resolved = (family && wcscmp(family, L"Cascadia Mono") == 0) ? L"Consolas" : L"Segoe UI";
        }
    }
    if (SUCCEEDED(wizard.dwrite->CreateTextFormat(resolved, nullptr, weight,
                                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                                  UseJapanese() ? L"ja-jp" : L"en-us",
                                                  format.Put()))) {
        format->SetTextAlignment(alignment);
        format->SetParagraphAlignment(paragraph);
    }
    return format;
}

void CreateTextResources(Wizard& wizard) {
    IDWriteFactory* f = wizard.dwrite.Get();
    const Wizard& w = wizard;
    const wchar_t* display = L"Segoe UI Variable Display";
    const wchar_t* text = L"Segoe UI Variable Text";
    wizard.title = MakeFormat(w, display, 26.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    wizard.heading = MakeFormat(w, display, 22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    wizard.headingCentered = MakeFormat(w, display, 22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    wizard.bodyCentered = MakeFormat(w, text, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    wizard.captionCentered = MakeFormat(w, text, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    wizard.body = MakeFormat(w, text, 14.0f, DWRITE_FONT_WEIGHT_NORMAL);
    wizard.caption = MakeFormat(w, text, 12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    wizard.button = MakeFormat(w, text, 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                               DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    wizard.mono = MakeFormat(w, L"Cascadia Mono", 12.0f, DWRITE_FONT_WEIGHT_NORMAL);
    wizard.licenseFormat = MakeFormat(w, text, 12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    if (wizard.mono) {
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Com<IDWriteInlineObject> sign;
        if (SUCCEEDED(f->CreateEllipsisTrimmingSign(wizard.mono.Get(), sign.Put()))) {
            wizard.mono->SetTrimming(&trimming, sign.Get());
            wizard.mono->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    wizard.license.Reset();
    if (wizard.licenseFormat) {
        const float width = (kLicenseCard.right - kLicenseCard.left) - 48.0f;
        if (SUCCEEDED(f->CreateTextLayout(wizard.licenseText.c_str(), static_cast<UINT32>(wizard.licenseText.size()),
                                          wizard.licenseFormat.Get(), width, 100000.0f, wizard.license.Put()))) {
            wizard.license->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 19.0f, 15.0f);
            for (const auto& range : wizard.licenseHeadings) {
                wizard.license->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, range);
                wizard.license->SetFontSize(14.0f, range);
            }
        }
    }
}

void ReleaseDeviceResources(Wizard& wizard) {
    wizard.icon.Reset();
    wizard.wordmark.Reset();
    wizard.target.Reset();
}

bool EnsureTarget(Wizard& wizard) {
    if (wizard.target) return true;
    RECT client{};
    GetClientRect(wizard.window, &client);
    const auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(wizard.dpi), static_cast<float>(wizard.dpi));
    if (FAILED(wizard.factory->CreateHwndRenderTarget(
            properties,
            D2D1::HwndRenderTargetProperties(wizard.window, D2D1::SizeU(static_cast<UINT32>(client.right),
                                                                        static_cast<UINT32>(client.bottom))),
            wizard.target.Put()))) {
        return false;
    }
    wizard.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    // App icon, from the executable's icon resource.
    Com<IWICImagingFactory> wic;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.Put())))) {
        const auto icon = static_cast<HICON>(
            LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kLogoIcon), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR));
        Com<IWICBitmap> bitmap;
        Com<IWICFormatConverter> converter;
        if (icon && SUCCEEDED(wic->CreateBitmapFromHICON(icon, bitmap.Put())) &&
            SUCCEEDED(wic->CreateFormatConverter(converter.Put())) &&
            SUCCEEDED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                            nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            wizard.target->CreateBitmapFromWicBitmap(converter.Get(), wizard.icon.Put());
        }
        if (icon) DestroyIcon(icon);
    }

    // Wordmark, from the same SVG the Settings window uses.
    Com<ID2D1DeviceContext5> context;
    const BYTE* bytes = nullptr;
    DWORD size = 0;
    if (SUCCEEDED(wizard.target->QueryInterface(IID_PPV_ARGS(context.Put()))) &&
        ResourceBytes(kWordmarkResource, bytes, size)) {
        if (IStream* stream = SHCreateMemStream(bytes, size)) {
            context->CreateSvgDocument(stream, D2D1::SizeF(158.0f, 28.0f), wizard.wordmark.Put());
            stream->Release();
            // The artwork is dark blue; on dark glass draw it in the ink color.
            if (wizard.wordmark && wizard.dark) {
                Com<ID2D1SvgElement> root;
                wizard.wordmark->GetRoot(root.Put());
                const D2D1_COLOR_F ink = Colors(wizard).ink;
                std::vector<ID2D1SvgElement*> stack;
                if (root) {
                    root->AddRef();
                    stack.push_back(root.Get());
                }
                while (!stack.empty()) {
                    ID2D1SvgElement* element = stack.back();
                    stack.pop_back();
                    if (element->IsAttributeSpecified(L"fill")) {
                        element->SetAttributeValue(L"fill", D2D1_SVG_ATTRIBUTE_POD_TYPE_COLOR, &ink, sizeof(ink));
                    }
                    ID2D1SvgElement* child = nullptr;
                    element->GetFirstChild(&child);
                    while (child) {
                        stack.push_back(child);
                        ID2D1SvgElement* next = nullptr;
                        element->GetNextChild(child, &next);
                        child = next;
                    }
                    element->Release();
                }
            }
        }
    }
    return true;
}

Com<ID2D1SolidColorBrush> Brush(const Wizard& wizard, const D2D1_COLOR_F& color) {
    Com<ID2D1SolidColorBrush> brush;
    wizard.target->CreateSolidColorBrush(color, brush.Put());
    return brush;
}

D2D1_ROUNDED_RECT Round(const D2D1_RECT_F& rect, float radius) { return D2D1::RoundedRect(rect, radius, radius); }

void DrawText(const Wizard& wizard, const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect,
              const D2D1_COLOR_F& color) {
    if (!format) return;
    auto brush = Brush(wizard, color);
    wizard.target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush.Get(),
                            D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// A frosted card: faint fill, hairline edge, brighter along the top.
void DrawCard(const Wizard& wizard, const D2D1_RECT_F& rect) {
    const auto& p = Colors(wizard);
    auto fill = Brush(wizard, p.card);
    auto edge = Brush(wizard, p.hairline);
    wizard.target->FillRoundedRectangle(Round(rect, 18.0f), fill.Get());
    wizard.target->DrawRoundedRectangle(Round(D2D1::RectF(rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f,
                                                          rect.bottom - 0.5f), 17.5f), edge.Get(), 1.0f);
}

void DrawControl(const Wizard& wizard, const Control& control, bool hovered, bool focused) {
    const auto& p = Colors(wizard);
    ID2D1RenderTarget* t = wizard.target.Get();
    const auto& r = control.rect;
    const float alpha = control.enabled ? 1.0f : 0.4f;
    switch (control.kind) {
    case Kind::Primary: {
        auto fill = Brush(wizard, WithAlpha(p.primary, alpha * (hovered && control.enabled ? 0.88f : 1.0f)));
        t->FillRoundedRectangle(Round(r, (r.bottom - r.top) / 2.0f), fill.Get());
        DrawText(wizard, control.label, wizard.button.Get(), r, WithAlpha(p.primaryInk, control.enabled ? 1.0f : 0.8f));
        break;
    }
    case Kind::Secondary: {
        const auto base = hovered ? p.recess : p.card;
        auto fill = Brush(wizard, WithAlpha(base, base.a * alpha));
        auto edge = Brush(wizard, p.hairline);
        t->FillRoundedRectangle(Round(r, (r.bottom - r.top) / 2.0f), fill.Get());
        t->DrawRoundedRectangle(Round(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f),
                                      (r.bottom - r.top) / 2.0f - 0.5f), edge.Get(), 1.0f);
        DrawText(wizard, control.label, wizard.button.Get(), r, WithAlpha(p.ink, alpha));
        break;
    }
    case Kind::Quiet: {
        if (hovered) {
            auto fill = Brush(wizard, p.recess);
            t->FillRoundedRectangle(Round(r, (r.bottom - r.top) / 2.0f), fill.Get());
        }
        DrawText(wizard, control.label, wizard.button.Get(), r, hovered ? p.ink : p.ink2);
        break;
    }
    case Kind::Link: {
        const auto color = hovered ? p.ink : p.ink2;
        DrawText(wizard, control.label, wizard.body.Get(), D2D1::RectF(r.left, r.top + 2.0f, r.right, r.bottom), color);
        const float width = TextWidth(wizard, wizard.body.Get(), control.label);
        auto line = Brush(wizard, WithAlpha(color, 0.6f));
        t->DrawLine(D2D1::Point2F(r.left, r.top + 21.0f), D2D1::Point2F(r.left + width, r.top + 21.0f), line.Get(), 1.0f);
        break;
    }
    case Kind::Checkbox: {
        const auto box = D2D1::RectF(r.left, r.top + 3.0f, r.left + 18.0f, r.top + 21.0f);
        if (control.checked) {
            auto fill = Brush(wizard, wizard.accent);
            t->FillRoundedRectangle(Round(box, 5.0f), fill.Get());
            auto mark = Brush(wizard, D2D1::ColorF(1.0f, 1.0f, 1.0f));
            Com<ID2D1PathGeometry> path;
            Com<ID2D1GeometrySink> sink;
            if (SUCCEEDED(wizard.factory->CreatePathGeometry(path.Put())) && SUCCEEDED(path->Open(sink.Put()))) {
                sink->BeginFigure(D2D1::Point2F(box.left + 4.5f, box.top + 9.5f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLine(D2D1::Point2F(box.left + 7.8f, box.top + 12.8f));
                sink->AddLine(D2D1::Point2F(box.left + 13.5f, box.top + 5.8f));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                t->DrawGeometry(path.Get(), mark.Get(), 2.0f);
            }
        } else {
            auto fill = Brush(wizard, p.recess);
            auto edge = Brush(wizard, hovered ? p.ink3 : WithAlpha(p.ink3, 0.7f));
            t->FillRoundedRectangle(Round(box, 5.0f), fill.Get());
            t->DrawRoundedRectangle(Round(D2D1::RectF(box.left + 0.5f, box.top + 0.5f, box.right - 0.5f, box.bottom - 0.5f), 4.5f),
                                    edge.Get(), 1.0f);
        }
        DrawText(wizard, control.label, wizard.body.Get(), D2D1::RectF(r.left + 30.0f, r.top + 2.0f, r.right, r.bottom), p.ink);
        break;
    }
    case Kind::Toggle: {
        auto track = Brush(wizard, control.checked ? wizard.accent : p.recess);
        t->FillRoundedRectangle(Round(r, 14.0f), track.Get());
        if (!control.checked) {
            auto edge = Brush(wizard, p.hairline);
            t->DrawRoundedRectangle(Round(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), 13.5f),
                                    edge.Get(), 1.0f);
        }
        const float x = control.checked ? r.right - 25.0f : r.left + 3.0f;
        auto knob = Brush(wizard, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
        auto shadow = Brush(wizard, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
        t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 11.0f, r.top + 15.0f), 11.0f, 11.0f), shadow.Get());
        t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 11.0f, r.top + 14.0f), 11.0f, 11.0f), knob.Get());
        break;
    }
    }
    if (focused) {
        auto ring = Brush(wizard, wizard.accent);
        const auto ringRect = control.kind == Kind::Checkbox
                                  ? D2D1::RectF(r.left - 4.0f, r.top - 1.0f, r.right + 4.0f, r.bottom + 1.0f)
                                  : D2D1::RectF(r.left - 3.0f, r.top - 3.0f, r.right + 3.0f, r.bottom + 3.0f);
        const float radius = control.kind == Kind::Checkbox || control.kind == Kind::Link ? 8.0f
                                                                                          : (ringRect.bottom - ringRect.top) / 2.0f;
        t->DrawRoundedRectangle(Round(ringRect, radius), ring.Get(), 2.0f);
    }
}

void DrawLogo(const Wizard& wizard, float x, float y, float size) {
    if (wizard.icon) {
        wizard.target->DrawBitmap(wizard.icon.Get(), D2D1::RectF(x, y, x + size, y + size), 1.0f,
                                  D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
}

void DrawWordmark(const Wizard& wizard, float x, float y) {
    Com<ID2D1DeviceContext5> context;
    if (wizard.wordmark && SUCCEEDED(wizard.target->QueryInterface(IID_PPV_ARGS(context.Put())))) {
        D2D1_MATRIX_3X2_F saved{};
        context->GetTransform(&saved);
        context->SetTransform(D2D1::Matrix3x2F::Translation(x, y) * saved);
        context->DrawSvgDocument(wizard.wordmark.Get());
        context->SetTransform(saved);
        return;
    }
    DrawText(wizard, L"TEKITO", wizard.title.Get(), D2D1::RectF(x, y - 4.0f, x + 200.0f, y + 32.0f), Colors(wizard).ink);
}

void Paint(Wizard& wizard) {
    if (!EnsureTarget(wizard)) return;
    const auto& p = Colors(wizard);
    ID2D1RenderTarget* t = wizard.target.Get();
    t->BeginDraw();
    t->SetTransform(D2D1::Matrix3x2F::Identity());
    t->Clear(wizard.mica ? D2D1::ColorF(0.0f, 0.0f) : p.background);

    const float bodyWidth = kWidth - 2.0f * kMargin;
    switch (wizard.screen) {
    case Screen::Welcome: {
        DrawLogo(wizard, kMargin, 42.0f, 60.0f);
        DrawWordmark(wizard, kMargin + 78.0f, 58.0f);
        std::wstring welcomeTitle = Tr(L"English and Japanese input for Windows", L"英語と日本語を入力するための IME");
        std::wstring welcomeBody =
            Tr(L"TEKITO fixes English typos as you type, and turns romaji into Japanese. Everything runs on "
               L"this PC, and nothing you type is ever sent anywhere.",
               L"TEKITO は英語の打ち間違いを修正し、ローマ字を日本語に変換します。処理はすべてお使いの PC の中で完結し、"
               L"入力内容が外部へ送信されることはありません。");
        if (wizard.isUpgrade) {
#ifdef TEKITO_VERSION_STRING
            const std::wstring targetVer = TEKITO_VERSION_STRING;
#else
            const std::wstring targetVer;
#endif
            if (!wizard.installedVersion.empty() && !targetVer.empty() && wizard.installedVersion != targetVer) {
                welcomeTitle = UseJapanese()
                                   ? (L"TEKITO をアップデート（" + wizard.installedVersion + L" → " + targetVer + L"）")
                                   : (L"Update TEKITO (" + wizard.installedVersion + L" → " + targetVer + L")");
            } else {
                welcomeTitle = Tr(L"Update TEKITO", L"TEKITO をアップデート");
            }
            welcomeBody = Tr(L"An existing TEKITO installation was found. Your settings, user dictionary and learning "
                             L"will be kept.",
                             L"インストール済みの TEKITO を検出しました。設定・ユーザー辞書・学習内容はそのまま引き継がれます。");
        }
        DrawText(wizard, welcomeTitle, wizard.title.Get(),
                 D2D1::RectF(kMargin, 128.0f, kWidth - kMargin, 166.0f), p.ink);
        DrawText(wizard, welcomeBody, wizard.body.Get(), D2D1::RectF(kMargin, 170.0f, kMargin + bodyWidth, 224.0f), p.ink2);
        if (wizard.webViewReady) {
            DrawText(wizard,
                     wizard.japanese && wizard.ai
                         ? Tr(L"Downloads the Japanese dictionary and language data and the AI model "
                              L"(about 360 MB) from TEKITO's release on GitHub while installing.",
                              L"日本語の辞書と言語データ、および AI モデル（約 360 MB）を GitHub のリリースから取得します。")
                         : Tr(L"Downloads the Japanese dictionary and language data from TEKITO's release "
                              L"on GitHub while installing (skipped if already up to date).",
                              L"日本語の辞書と言語データを GitHub のリリースから取得します（最新の場合は省略されます）。"),
                     wizard.caption.Get(),
                     D2D1::RectF(kMargin + 30.0f, JapaneseRow(wizard) + 28.0f, kWidth - kMargin, JapaneseRow(wizard) + 64.0f),
                     p.ink2);
        }
        if (!wizard.webViewReady) {
            DrawCard(wizard, kWebViewCard);
            DrawText(wizard, Tr(L"One more thing is needed first", L"インストールの前に必要なものがあります"), wizard.body.Get(),
                     D2D1::RectF(kWebViewCard.left + 18.0f, kWebViewCard.top + 14.0f, kWebViewCard.right - 18.0f,
                                 kWebViewCard.top + 34.0f),
                     p.problem);
            DrawText(wizard, Tr(L"TEKITO Settings needs the Microsoft Edge WebView2 Runtime.", L"TEKITO の設定画面には Microsoft Edge WebView2 Runtime が必要です。"),
                     wizard.caption.Get(),
                     D2D1::RectF(kWebViewCard.left + 18.0f, kWebViewCard.top + 36.0f, kWebViewCard.right - 18.0f,
                                 kWebViewCard.top + 70.0f),
                     p.ink2);
        }
        break;
    }
    case Screen::License: {
        DrawText(wizard, Tr(L"License terms", L"使用許諾契約"), wizard.heading.Get(), D2D1::RectF(kMargin, 34.0f, kWidth - kMargin, 64.0f), p.ink);
        DrawText(wizard, Tr(L"Please read these before installing TEKITO.", L"インストールの前にお読みください（英文）。"), wizard.caption.Get(),
                 D2D1::RectF(kMargin, 68.0f, kWidth - kMargin, 88.0f), p.ink2);
        DrawCard(wizard, kLicenseCard);
        if (wizard.license) {
            const float viewTop = kLicenseCard.top + 18.0f;
            const float viewHeight = (kLicenseCard.bottom - kLicenseCard.top) - 36.0f;
            DWRITE_TEXT_METRICS metrics{};
            wizard.license->GetMetrics(&metrics);
            const float maxScroll = std::max(0.0f, metrics.height - viewHeight);
            wizard.licenseScroll = std::clamp(wizard.licenseScroll, 0.0f, maxScroll);
            t->PushAxisAlignedClip(D2D1::RectF(kLicenseCard.left + 1.0f, viewTop, kLicenseCard.right - 1.0f, viewTop + viewHeight),
                                   D2D1_ANTIALIAS_MODE_ALIASED);
            auto ink = Brush(wizard, p.ink2);
            t->DrawTextLayout(D2D1::Point2F(kLicenseCard.left + 22.0f, viewTop - wizard.licenseScroll), wizard.license.Get(),
                              ink.Get());
            t->PopAxisAlignedClip();
            if (maxScroll > 0.0f) {
                const float trackTop = viewTop;
                const float trackHeight = viewHeight;
                const float thumbHeight = std::max(28.0f, trackHeight * viewHeight / metrics.height);
                const float thumbTop = trackTop + (trackHeight - thumbHeight) * (wizard.licenseScroll / maxScroll);
                auto thumb = Brush(wizard, WithAlpha(p.ink3, 0.6f));
                t->FillRoundedRectangle(Round(D2D1::RectF(kLicenseCard.right - 10.0f, thumbTop, kLicenseCard.right - 7.0f,
                                                          thumbTop + thumbHeight), 1.5f),
                                        thumb.Get());
            }
        }
        break;
    }
    case Screen::Options: {
        DrawText(wizard, Tr(L"Install options", L"インストールのオプション"), wizard.heading.Get(), D2D1::RectF(kMargin, 34.0f, kWidth - kMargin, 64.0f), p.ink);
        DrawCard(wizard, wizard.japanese ? kOptionsCardJapanese : kOptionsCard);
        const float left = kOptionsCard.left + 18.0f;
        DrawText(wizard, Tr(L"Install location", L"インストール先"), wizard.body.Get(),
                 D2D1::RectF(left, kOptionsCard.top + 16.0f, kOptionsCard.right - 130.0f, kOptionsCard.top + 36.0f), p.ink);
        DrawText(wizard, wizard.installRoot.wstring(), wizard.mono.Get(),
                 D2D1::RectF(left, kOptionsCard.top + 40.0f, kOptionsCard.right - 132.0f, kOptionsCard.top + 58.0f), p.ink2);
        auto divider = Brush(wizard, p.hairline);
        t->DrawLine(D2D1::Point2F(left, kOptionsCard.top + 80.0f), D2D1::Point2F(kOptionsCard.right - 18.0f, kOptionsCard.top + 80.0f),
                    divider.Get(), 1.0f);
        DrawText(wizard, Tr(L"Start menu shortcut", L"スタートメニューのショートカット"), wizard.body.Get(),
                 D2D1::RectF(left, kOptionsCard.top + 98.0f, kOptionsCard.right - 90.0f, kOptionsCard.top + 118.0f), p.ink);
        DrawText(wizard, Tr(L"Adds TEKITO Settings to the Start menu.", L"TEKITO の設定がスタートメニューに追加されます。"), wizard.caption.Get(),
                 D2D1::RectF(left, kOptionsCard.top + 120.0f, kOptionsCard.right - 90.0f, kOptionsCard.top + 140.0f), p.ink2);
        if (wizard.japanese) {
            t->DrawLine(D2D1::Point2F(left, kOptionsCard.top + 150.0f),
                        D2D1::Point2F(kOptionsCard.right - 18.0f, kOptionsCard.top + 150.0f), divider.Get(), 1.0f);
            DrawText(wizard, Tr(L"Keep TEKITO for English keyboards", L"英語のキーボード一覧にも追加する"), wizard.body.Get(),
                     D2D1::RectF(left, kOptionsCard.top + 160.0f, kOptionsCard.right - 90.0f, kOptionsCard.top + 180.0f), p.ink);
            DrawText(wizard,
                     Tr(L"TEKITO for Japanese types English too, so this is rarely needed.",
                        L"日本語の TEKITO でも英語を入力できるため、通常は不要です。"),
                     wizard.caption.Get(),
                     D2D1::RectF(left, kOptionsCard.top + 182.0f, kOptionsCard.right - 90.0f, kOptionsCard.top + 212.0f), p.ink2);
        }
        break;
    }
    case Screen::Recovery: {
        DrawText(wizard, Tr(L"Recovery & migration", L"復旧・引き継ぎ"), wizard.heading.Get(),
                 D2D1::RectF(kMargin, 34.0f, kWidth - kMargin, 64.0f), p.ink);
        DrawText(wizard,
                 Tr(L"Transfer settings from another PC, restore an encrypted backup, or verify files.",
                    L"別 PC からの設定引き継ぎ・暗号化データの復旧・ファイルの修復を行えます。"),
                 wizard.caption.Get(), D2D1::RectF(kMargin, 64.0f, kWidth - kMargin, 84.0f), p.ink2);
        DrawCard(wizard, kRecoveryCard);
        const float left = kRecoveryCard.left + 18.0f;
        const float right = kRecoveryCard.right - 18.0f;
        auto divider = Brush(wizard, p.hairline);

        // Row 1: Settings code migration.
        DrawText(wizard, Tr(L"Settings code from another PC", L"別の PC から設定を引き継ぐ（設定のコード）"),
                 wizard.body.Get(), D2D1::RectF(left, kRecoveryCard.top + 12.0f, right, kRecoveryCard.top + 32.0f), p.ink);
        DrawText(wizard,
                 wizard.settingsCode.empty()
                     ? Tr(L"Applies your copied settings code as soon as installation finishes.",
                          L"コピーした「設定のコード」をインストール完了時に自動で適用します。")
                     : Tr(L"Settings code ready to apply after installation.",
                          L"✓ 設定のコードを読み込み済み（完了時に自動適用されます）"),
                 wizard.caption.Get(), D2D1::RectF(left, kRecoveryCard.top + 34.0f, right, kRecoveryCard.top + 54.0f),
                 wizard.settingsCode.empty() ? p.ink2 : wizard.accent);

        t->DrawLine(D2D1::Point2F(left, kRecoveryCard.top + 98.0f), D2D1::Point2F(right, kRecoveryCard.top + 98.0f),
                    divider.Get(), 1.0f);

        // Row 2: Encrypted backup rescue.
        DrawText(wizard, Tr(L"Restore encrypted backup (recovery code)", L"暗号化データの復旧（復旧コード）"),
                 wizard.body.Get(), D2D1::RectF(left, kRecoveryCard.top + 108.0f, right, kRecoveryCard.top + 128.0f), p.ink);
        std::wstring rescueStatus;
        if (wizard.rescueDb.empty() && wizard.rescueCode.empty()) {
            rescueStatus = Tr(L"Choose your backed-up user.db (with user.key beside it) and your 24-character recovery code.",
                              L"退避した user.db（同じ場所の user.key）と 24 文字の復旧コードを指定して復元します。");
        } else {
            const std::wstring dbPart =
                wizard.rescueDb.empty()
                    ? Tr(L"user.db: not selected", L"user.db：未選択")
                    : (wizard.rescueKey.empty()
                           ? (L"user.db: " + wizard.rescueDb.filename().wstring() +
                              Tr(L" (user.key missing)", L"（同じ場所に user.key が見つかりません）"))
                           : (L"✓ " + wizard.rescueDb.filename().wstring() + L" + user.key"));
            const std::wstring codePart =
                wizard.rescueCode.empty() ? Tr(L"Recovery code: not set", L"復旧コード：未設定")
                                          : Tr(L"✓ Recovery code loaded", L"✓ 復旧コード読み込み済み");
            rescueStatus = dbPart + L"  /  " + codePart;
        }
        const bool rescueReady = !wizard.rescueDb.empty() && !wizard.rescueKey.empty() && !wizard.rescueCode.empty();
        DrawText(wizard, rescueStatus, wizard.caption.Get(),
                 D2D1::RectF(left, kRecoveryCard.top + 130.0f, right, kRecoveryCard.top + 168.0f),
                 rescueReady ? wizard.accent : p.ink2);

        t->DrawLine(D2D1::Point2F(left, kRecoveryCard.top + 214.0f), D2D1::Point2F(right, kRecoveryCard.top + 214.0f),
                    divider.Get(), 1.0f);

        // Row 3: Full verification & repair.
        DrawText(wizard, Tr(L"Verify and repair all files", L"すべてのファイルを再検証して修復する"), wizard.body.Get(),
                 D2D1::RectF(left, kRecoveryCard.top + 226.0f, kRecoveryCard.right - 90.0f, kRecoveryCard.top + 246.0f), p.ink);
        DrawText(wizard,
                 Tr(L"Checks every dictionary checksum and repairs registration and permissions.",
                    L"全データパックの整合性を確認し、IME 登録とアクセス権限を修復します。"),
                 wizard.caption.Get(),
                 D2D1::RectF(left, kRecoveryCard.top + 248.0f, kRecoveryCard.right - 90.0f, kRecoveryCard.top + 282.0f), p.ink2);

        if (!wizard.recoveryNotice.empty()) {
            DrawText(wizard, wizard.recoveryNotice, wizard.caption.Get(),
                     D2D1::RectF(kMargin, 377.0f, kWidth - kMargin, 396.0f), p.problem);
        }
        break;
    }
    case Screen::Uninstall: {
        DrawText(wizard, Tr(L"Uninstall TEKITO", L"TEKITO をアンインストール"), wizard.heading.Get(),
                 D2D1::RectF(kMargin, 34.0f, kWidth - kMargin, 64.0f), p.ink);
        DrawText(wizard,
                 Tr(L"Removes TEKITO and its settings, learning and dictionary from this PC.",
                    L"TEKITO と、その設定・学習内容・辞書が、この PC から削除されます。"),
                 wizard.body.Get(), D2D1::RectF(kMargin, 70.0f, kWidth - kMargin, 88.0f), p.ink2);
        const auto card = D2D1::RectF(kOptionsCard.left, kOptionsCard.top, kOptionsCard.right, kOptionsCard.top + 76.0f);
        DrawCard(wizard, card);
        const float left = card.left + 18.0f;
        DrawText(wizard, Tr(L"Export your dictionary", L"ユーザー辞書を書き出す"), wizard.body.Get(),
                 D2D1::RectF(left, card.top + 18.0f, card.right - 90.0f, card.top + 38.0f), p.ink);
        DrawText(wizard, Tr(L"Saves your words to Documents.", L"登録した単語が、ドキュメントに保存されます。"), wizard.caption.Get(),
                 D2D1::RectF(left, card.top + 40.0f, card.right - 90.0f, card.top + 60.0f), p.ink2);
        break;
    }
    case Screen::Installing:
    case Screen::Uninstalling: {
        const bool removing = wizard.screen == Screen::Uninstalling;
        DrawLogo(wizard, kWidth / 2.0f - 30.0f, 96.0f, 60.0f);
        DrawText(wizard, removing ? Tr(L"Uninstalling TEKITO", L"TEKITO をアンインストールしています")
                                  : wizard.isUpgrade ? Tr(L"Updating TEKITO", L"TEKITO をアップデートしています")
                                                     : Tr(L"Installing TEKITO", L"TEKITO をインストールしています"),
                 wizard.headingCentered.Get(), D2D1::RectF(0.0f, 180.0f, kWidth, 212.0f), p.ink);
        DrawText(wizard,
                 removing ? Tr(L"Please keep this window open.", L"このウィンドウは開いたままにしてください。")
                 : wizard.japanese
                     ? Tr(L"Downloading Japanese takes a few minutes. Please keep this window open.",
                          L"日本語のダウンロードに数分かかります。このウィンドウは開いたままにしてください。")
                     : Tr(L"This takes about a minute. Please keep this window open.",
                          L"1 分ほどかかります。このウィンドウは開いたままにしてください。"),
                 wizard.captionCentered.Get(), D2D1::RectF(0.0f, 216.0f, kWidth, 236.0f), p.ink2);
        const auto track = D2D1::RectF(170.0f, 268.0f, 430.0f, 274.0f);
        auto recess = Brush(wizard, p.recess);
        t->FillRoundedRectangle(Round(track, 3.0f), recess.Get());
        if (!removing) {
            // How far: the accent filling the track, what is being done and
            // the percent under it.
            const float right = track.left + (track.right - track.left) * wizard.shownProgress;
            auto light = Brush(wizard, wizard.accent);
            t->FillRoundedRectangle(Round(D2D1::RectF(track.left, track.top, std::max(right, track.left + 6.0f), track.bottom), 3.0f),
                                    light.Get());
            wchar_t percent[16]{};
            swprintf_s(percent, L"%d%%", static_cast<int>(std::lround(wizard.shownProgress * 100.0f)));
            DrawText(wizard, std::wstring(StageLabel(wizard)) + L"  " + percent, wizard.captionCentered.Get(),
                     D2D1::RectF(0.0f, 284.0f, kWidth, 304.0f), p.ink2);
            break;
        }
        // Uninstalling: a short segment of accent light sliding along the
        // recessed track.
        const float span = track.right - track.left;
        const float segment = 84.0f;
        const float phase = std::fmod(wizard.animation, 1.0f);
        const float eased = phase < 0.5f ? 2.0f * phase * phase : 1.0f - std::pow(-2.0f * phase + 2.0f, 2.0f) / 2.0f;
        const float left = track.left - segment + (span + segment) * eased;
        t->PushAxisAlignedClip(track, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        auto glow = Brush(wizard, WithAlpha(wizard.accent, 0.25f));
        t->FillRoundedRectangle(Round(D2D1::RectF(left - 6.0f, track.top - 3.0f, left + segment + 6.0f, track.bottom + 3.0f), 6.0f),
                                glow.Get());
        auto light = Brush(wizard, wizard.accent);
        t->FillRoundedRectangle(Round(D2D1::RectF(left, track.top, left + segment, track.bottom), 3.0f), light.Get());
        t->PopAxisAlignedClip();
        break;
    }
    case Screen::Done:
    case Screen::Uninstalled: {
        // A check lit by the accent color, glowing up through the surface.
        const auto center = D2D1::Point2F(kWidth / 2.0f, 138.0f);
        Com<ID2D1GradientStopCollection> stops;
        Com<ID2D1RadialGradientBrush> glow;
        const D2D1_GRADIENT_STOP gradient[] = {{0.0f, WithAlpha(wizard.accent, 0.45f)}, {1.0f, WithAlpha(wizard.accent, 0.0f)}};
        if (SUCCEEDED(t->CreateGradientStopCollection(gradient, 2, stops.Put())) &&
            SUCCEEDED(t->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(center, D2D1::Point2F(), 80.0f, 80.0f),
                                                   stops.Get(), glow.Put()))) {
            t->FillEllipse(D2D1::Ellipse(center, 80.0f, 80.0f), glow.Get());
        }
        auto disc = Brush(wizard, wizard.accent);
        t->FillEllipse(D2D1::Ellipse(center, 32.0f, 32.0f), disc.Get());
        auto mark = Brush(wizard, D2D1::ColorF(1.0f, 1.0f, 1.0f));
        Com<ID2D1PathGeometry> path;
        Com<ID2D1GeometrySink> sink;
        Com<ID2D1StrokeStyle> round;
        wizard.factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                      D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                                          nullptr, 0, round.Put());
        if (SUCCEEDED(wizard.factory->CreatePathGeometry(path.Put())) && SUCCEEDED(path->Open(sink.Put()))) {
            sink->BeginFigure(D2D1::Point2F(center.x - 12.0f, center.y + 1.0f), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddLine(D2D1::Point2F(center.x - 3.5f, center.y + 9.5f));
            sink->AddLine(D2D1::Point2F(center.x + 13.0f, center.y - 8.0f));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            t->DrawGeometry(path.Get(), mark.Get(), 4.0f, round.Get());
        }
        if (wizard.screen == Screen::Uninstalled) {
            DrawText(wizard, Tr(L"TEKITO is uninstalled", L"TEKITO をアンインストールしました"), wizard.headingCentered.Get(),
                     D2D1::RectF(0.0f, 196.0f, kWidth, 228.0f), p.ink);
            std::wstring text = wizard.exported
                                    ? Tr(L"Your dictionary is saved in Documents.", L"ユーザー辞書をドキュメントに保存しました。")
                                    : L"";
            if (wizard.installExitCode.load() == 3) {
                text += (text.empty() ? L"" : L"\n") +
                        std::wstring(Tr(L"Files still in use are deleted the next time you sign in or restart.",
                                        L"使用中のファイルは、次回のサインインまたは再起動のときに削除されます。"));
            }
            DrawText(wizard, text, wizard.bodyCentered.Get(), D2D1::RectF(90.0f, 238.0f, kWidth - 90.0f, 290.0f), p.ink2);
            break;
        }
        DrawText(wizard,
                 wizard.isUpgrade ? Tr(L"TEKITO is updated", L"TEKITO をアップデートしました")
                                  : Tr(L"TEKITO is installed", L"TEKITO をインストールしました"),
                 wizard.headingCentered.Get(), D2D1::RectF(0.0f, 196.0f, kWidth, 228.0f), p.ink);
        DrawText(wizard,
                 wizard.isUpgrade
                     ? Tr(L"Restart the apps you type in, or sign out and back in, to use the new version. "
                          L"Your settings, dictionary and learning were kept.",
                          L"使用中のアプリを再起動するか、サインアウトしてサインインし直すと新しいバージョンが反映されます。"
                          L"設定・ユーザー辞書・学習内容はそのまま引き継がれています。")
                     : Tr(L"Restart the apps you want to type in, then choose TEKITO from the input menu on the "
                          L"taskbar or press Win+Space.",
                          L"使用するアプリを再起動し、タスクバーの入力メニューで TEKITO を選択するか、"
                          L"Win+Space を押してください。"),
                 wizard.bodyCentered.Get(), D2D1::RectF(80.0f, 236.0f, kWidth - 80.0f, 326.0f), p.ink2);
        if (wizard.installExitCode.load() == 30) {
            DrawText(wizard,
                     Tr(L"The AI model couldn't be downloaded. You can add it later in Settings > System.",
                        L"AI モデルはダウンロードできませんでした。あとから設定の「システム」で追加できます。"),
                     wizard.captionCentered.Get(), D2D1::RectF(90.0f, 344.0f, kWidth - 90.0f, 382.0f), p.problem);
        } else if (wizard.installExitCode.load() == 31) {
            DrawText(wizard,
                     Tr(L"The settings code couldn't be applied. You can paste it later in Settings > System.",
                        L"設定のコードを適用できませんでした。あとから設定の「システム」でお試しください。"),
                     wizard.captionCentered.Get(), D2D1::RectF(90.0f, 344.0f, kWidth - 90.0f, 382.0f), p.problem);
        } else if (wizard.installExitCode.load() == 32) {
            DrawText(wizard,
                     Tr(L"The encrypted backup couldn't be unlocked. Check your recovery code and user.key.",
                        L"復旧コードでバックアップを復号できませんでした。コードと user.key を確認してください。"),
                     wizard.captionCentered.Get(), D2D1::RectF(90.0f, 344.0f, kWidth - 90.0f, 382.0f), p.problem);
        } else if (!wizard.settingsCode.empty() || (!wizard.rescueDb.empty() && !wizard.rescueKey.empty() && !wizard.rescueCode.empty())) {
            DrawText(wizard,
                     Tr(L"Your transferred settings / backup were applied.",
                        L"引き継ぎ設定・バックアップの復元も完了しました。"),
                     wizard.captionCentered.Get(), D2D1::RectF(90.0f, 344.0f, kWidth - 90.0f, 382.0f), wizard.accent);
        }
        break;
    }
    case Screen::UninstallFailed:
        DrawText(wizard, Tr(L"Uninstall couldn't finish", L"アンインストールを完了できませんでした"), wizard.heading.Get(),
                 D2D1::RectF(kMargin, 40.0f, kWidth - kMargin, 72.0f), p.ink);
        DrawText(wizard, UninstallFailureMessage(wizard.installExitCode.load()), wizard.body.Get(),
                 D2D1::RectF(kMargin, 84.0f, kWidth - kMargin, 200.0f), p.ink2);
        break;
    case Screen::Failed:
        DrawText(wizard, Tr(L"Setup couldn't finish", L"インストールを完了できませんでした"), wizard.heading.Get(), D2D1::RectF(kMargin, 40.0f, kWidth - kMargin, 72.0f), p.ink);
        DrawText(wizard, FailureMessage(wizard.installExitCode.load(), wizard.installLog), wizard.body.Get(),
                 D2D1::RectF(kMargin, 84.0f, kWidth - kMargin, 200.0f), p.ink2);
        break;
    }

    const auto controls = Controls(wizard);
    for (std::size_t i = 0; i < controls.size(); ++i) {
        const bool focused = wizard.keyboardFocus && static_cast<int>(i) == wizard.focus;
        DrawControl(wizard, controls[i], static_cast<int>(i) == wizard.hover && controls[i].enabled, focused);
    }

    if (t->EndDraw() == D2DERR_RECREATE_TARGET) ReleaseDeviceResources(wizard);
}

// ---------------------------------------------------------------------------
// Interaction.

// Whether `index` is an enabled control of the screen shown (an index kept
// from another screen is not).
bool OnEnabledControl(const Wizard& wizard, int index) {
    const auto controls = Controls(wizard);
    return index >= 0 && index < static_cast<int>(controls.size()) && controls[static_cast<std::size_t>(index)].enabled;
}

void Go(Wizard& wizard, Screen screen) {
    wizard.screen = screen;
    wizard.hover = -1;
    wizard.focus = 0;
    wizard.licenseScroll = 0.0f;
    // Land keyboard focus on the main button of the new screen.
    const auto controls = Controls(wizard);
    for (std::size_t i = 0; i < controls.size(); ++i) {
        if (controls[i].kind == Kind::Primary) wizard.focus = static_cast<int>(i);
    }
    InvalidateRect(wizard.window, nullptr, FALSE);
}

std::string ReadClipboardUtf8(HWND owner) {
    if (!OpenClipboard(owner)) return {};
    std::string result;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
            const int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                result.resize(static_cast<std::size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), len - 1, nullptr, nullptr);
            }
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return result;
}

std::filesystem::path PickOpenFile(HWND owner, const wchar_t* title, const wchar_t* filter) {
    wchar_t buffer[MAX_PATH * 4]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buffer;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buffer));
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) ? std::filesystem::path(buffer) : std::filesystem::path{};
}

std::string ExtractSettingsCodeText(const std::string& raw) {
    for (const char* prefix : {"TEKITO-SETTINGS-2.", "TEKITO-SETTINGS-1."}) {
        const std::size_t pos = raw.find(prefix);
        if (pos == std::string::npos) continue;
        std::size_t end = pos + std::strlen(prefix);
        while (end < raw.size()) {
            const unsigned char c = static_cast<unsigned char>(raw[end]);
            if (std::isalnum(c) || c == '-' || c == '_' || c == '+' || c == '/' || c == '=') ++end;
            else break;
        }
        if (end > pos + std::strlen(prefix) + 2) return raw.substr(pos, end - pos);
    }
    return {};
}

// Extracts a 24-symbol Crockford base32 recovery code (with or without dashes),
// tolerating header/footer text from TEKITO's saved recovery-code .txt file.
std::string ExtractRecoveryCodeText(const std::string& raw) {
    auto isCrockford = [](char c) -> bool {
        const unsigned char u = static_cast<unsigned char>(c);
        const char up = static_cast<char>(std::toupper(u));
        if (up >= '0' && up <= '9') return true;
        if (up >= 'A' && up <= 'Z' && up != 'I' && up != 'L' && up != 'O' && up != 'U') return true;
        return false;
    };
    // Scan line by line first so header words do not collide with the code line.
    std::size_t start = 0;
    while (start <= raw.size()) {
        const std::size_t nl = raw.find('\n', start);
        const std::string line = raw.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        std::string clean;
        bool validLine = true;
        for (const char c : line) {
            if (c == '-' || c == ' ' || c == '\t' || c == '\r') continue;
            if (isCrockford(c)) clean.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            else {
                validLine = false;
                break;
            }
        }
        if (validLine && clean.size() == 24) return clean;
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return {};
}

void Activate(Wizard& wizard, Action action) {
    switch (action) {
    case Action::Install:
        if (wizard.agreed && wizard.webViewReady) StartInstall(wizard);
        break;
    case Action::Cancel:
    case Action::Close:
        DestroyWindow(wizard.window);
        return;
    case Action::Options:
        wizard.recoveryNotice.clear();
        Go(wizard, Screen::Options);
        return;
    case Action::OpenRecovery:
        wizard.recoveryNotice.clear();
        Go(wizard, Screen::Recovery);
        return;
    case Action::ReadLicense: Go(wizard, Screen::License); return;
    case Action::Agree: wizard.agreed = !wizard.agreed; break;
    case Action::GetRuntime: OpenWebView2DownloadPage(); break;
    case Action::CheckRuntime: wizard.webViewReady = HasWebView2Runtime(); break;
    case Action::Back: Go(wizard, Screen::Welcome); return;
    case Action::AcceptLicense:
        wizard.agreed = true;
        Go(wizard, Screen::Welcome);
        return;
    case Action::Shortcut: wizard.startMenuShortcut = !wizard.startMenuShortcut; break;
    case Action::Japanese: wizard.japanese = !wizard.japanese; break;
    case Action::Ai: wizard.ai = !wizard.ai; break;
    case Action::KeepEnglish:
        wizard.keepEnglish = !wizard.keepEnglish;
        wizard.keepEnglishTouched = true;
        break;
    case Action::PasteSettingsCode: {
        const std::string found = ExtractSettingsCodeText(ReadClipboardUtf8(wizard.window));
        if (found.empty()) {
            wizard.recoveryNotice = Tr(L"Clipboard does not contain a TEKITO settings code.",
                                       L"クリップボードに TEKITO の設定コードが見つかりませんでした。");
        } else {
            wizard.settingsCode = found;
            wizard.recoveryNotice.clear();
        }
        break;
    }
    case Action::LoadSettingsCodeFile: {
        const auto file = PickOpenFile(wizard.window, Tr(L"Choose a settings code file", L"設定コードのファイルを選択"),
                                       L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0");
        if (!file.empty()) {
            std::ifstream in(file, std::ios::binary);
            std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string found = ExtractSettingsCodeText(raw);
            if (found.empty()) {
                wizard.recoveryNotice = Tr(L"No TEKITO settings code was found in that file.",
                                           L"選んだファイルに設定コードが見つかりませんでした。");
            } else {
                wizard.settingsCode = found;
                wizard.recoveryNotice.clear();
            }
        }
        break;
    }
    case Action::ClearSettingsCode:
        wizard.settingsCode.clear();
        wizard.recoveryNotice.clear();
        break;
    case Action::PickRescueDb: {
        const auto db = PickOpenFile(wizard.window, Tr(L"Choose your backed-up user.db", L"退避した user.db を選択"),
                                     L"TEKITO database (*.db)\0*.db\0All files (*.*)\0*.*\0");
        if (!db.empty()) {
            wizard.rescueDb = db;
            wizard.rescueKey.clear();
            std::error_code ec;
            auto sibling = db;
            sibling.replace_extension(L".key");
            if (std::filesystem::is_regular_file(sibling, ec)) {
                wizard.rescueKey = sibling;
            } else if (std::filesystem::is_regular_file(db.parent_path() / L"user.key", ec)) {
                wizard.rescueKey = db.parent_path() / L"user.key";
            } else {
                const auto pickedKey = PickOpenFile(wizard.window, Tr(L"Choose user.key", L"対応する user.key を選択"),
                                                    L"Key file (*.key)\0*.key\0All files (*.*)\0*.*\0");
                if (!pickedKey.empty()) wizard.rescueKey = pickedKey;
            }
            wizard.recoveryNotice.clear();
        }
        break;
    }
    case Action::PasteRescueCode: {
        const std::string found = ExtractRecoveryCodeText(ReadClipboardUtf8(wizard.window));
        if (found.empty()) {
            wizard.recoveryNotice = Tr(L"Clipboard does not contain a 24-character recovery code.",
                                       L"クリップボードに 24 文字の復旧コードが見つかりませんでした。");
        } else {
            wizard.rescueCode = found;
            wizard.recoveryNotice.clear();
        }
        break;
    }
    case Action::LoadRescueCodeFile: {
        const auto file = PickOpenFile(wizard.window, Tr(L"Choose your recovery code file", L"復旧コードのファイルを選択"),
                                       L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0");
        if (!file.empty()) {
            std::ifstream in(file, std::ios::binary);
            std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string found = ExtractRecoveryCodeText(raw);
            if (found.empty()) {
                wizard.recoveryNotice = Tr(L"No 24-character recovery code was found in that file.",
                                           L"選んだファイルに 24 文字の復旧コードが見つかりませんでした。");
            } else {
                wizard.rescueCode = found;
                wizard.recoveryNotice.clear();
            }
        }
        break;
    }
    case Action::ClearRescue:
        wizard.rescueDb.clear();
        wizard.rescueKey.clear();
        wizard.rescueCode.clear();
        wizard.recoveryNotice.clear();
        break;
    case Action::RepairToggle:
        wizard.repair = !wizard.repair;
        break;
    case Action::Finish:
        wizard.completed = true;
        DestroyWindow(wizard.window);
        return;
    case Action::Retry: StartInstall(wizard); break;
    case Action::Uninstall: StartUninstall(wizard); break;
    case Action::ExportWords: wizard.exportWords = !wizard.exportWords; break;
    case Action::UninstallWithoutExport:
        wizard.exportWords = false;
        StartUninstall(wizard);
        break;
    case Action::OpenExportFolder:
        OpenAsUser(wizard.exportFolder.wstring());
        break;
    case Action::WithoutJapanese:
        wizard.japanese = false;
        StartInstall(wizard);
        break;
    }
    InvalidateRect(wizard.window, nullptr, FALSE);
}

D2D1_POINT_2F ToDips(const Wizard& wizard, LPARAM lParam) {
    const float scale = 96.0f / static_cast<float>(wizard.dpi);
    return D2D1::Point2F(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
}

int HitTest(const Wizard& wizard, D2D1_POINT_2F point) {
    const auto controls = Controls(wizard);
    for (std::size_t i = 0; i < controls.size(); ++i) {
        const auto& r = controls[i].rect;
        if (point.x >= r.left && point.x <= r.right && point.y >= r.top && point.y <= r.bottom) return static_cast<int>(i);
    }
    return -1;
}

void ApplyTheme(Wizard& wizard) {
    wizard.dark = AppsUseDarkTheme();
    wizard.accent = AccentColor();
    const BOOL dark = wizard.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(wizard.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    // Mica behind the whole window; content is drawn on a transparent surface.
    const DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_MAINWINDOW;
    wizard.mica = SUCCEEDED(DwmSetWindowAttribute(wizard.window, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop)));
    if (wizard.mica) {
        const MARGINS margins{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(wizard.window, &margins);
    }
}

void SizeWindow(const Wizard& wizard) {
    RECT rect{0, 0, MulDiv(static_cast<int>(kWidth), static_cast<int>(wizard.dpi), 96),
              MulDiv(static_cast<int>(kHeight), static_cast<int>(wizard.dpi), 96)};
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(wizard.window, GWL_STYLE));
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, wizard.dpi);
    SetWindowPos(wizard.window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK WizardProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* wizard = reinterpret_cast<Wizard*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        wizard = static_cast<Wizard*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        wizard->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(wizard));
    }
    if (!wizard) return DefWindowProcW(window, message, wParam, lParam);

    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        Paint(*wizard);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (wizard->target) wizard->target->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        wizard->dpi = HIWORD(wParam);
        ReleaseDeviceResources(*wizard);
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lParam && std::wstring_view(reinterpret_cast<const wchar_t*>(lParam)) == L"ImmersiveColorSet") {
            ApplyTheme(*wizard);
            ReleaseDeviceResources(*wizard);
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_ACTIVATE:
        // Coming back after installing WebView2 should just work.
        if (LOWORD(wParam) != WA_INACTIVE && wizard->screen == Screen::Welcome && !wizard->webViewReady) {
            wizard->webViewReady = HasWebView2Runtime();
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_MOUSEMOVE: {
        const int hover = HitTest(*wizard, ToDips(*wizard, lParam));
        if (hover != wizard->hover) {
            wizard->hover = hover;
            SetCursor(LoadCursorW(nullptr, OnEnabledControl(*wizard, hover) ? IDC_HAND : IDC_ARROW));
            InvalidateRect(window, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, OnEnabledControl(*wizard, wizard->hover) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSELEAVE:
        wizard->hover = -1;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        wizard->pressed = true;
        SetCapture(window);
        return 0;
    case WM_LBUTTONUP: {
        ReleaseCapture();
        if (!wizard->pressed) return 0;
        wizard->pressed = false;
        wizard->keyboardFocus = false;
        const int hit = HitTest(*wizard, ToDips(*wizard, lParam));
        const auto controls = Controls(*wizard);
        if (hit >= 0 && controls[hit].enabled) {
            wizard->focus = hit;
            Activate(*wizard, controls[hit].action);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (wizard->screen == Screen::License) {
            wizard->licenseScroll -= static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA * 57.0f;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_KEYDOWN: {
        const auto controls = Controls(*wizard);
        if (wParam == VK_TAB && !controls.empty()) {
            const int direction = GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
            const int count = static_cast<int>(controls.size());
            int next = wizard->focus;
            for (int step = 0; step < count; ++step) {
                next = (next + direction + count) % count;
                if (controls[next].enabled) break;
            }
            wizard->focus = next;
            wizard->keyboardFocus = true;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if ((wParam == VK_RETURN || wParam == VK_SPACE) && !controls.empty()) {
            const int index = std::clamp(wizard->focus, 0, static_cast<int>(controls.size()) - 1);
            if (controls[index].enabled) Activate(*wizard, controls[index].action);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (wizard->screen == Screen::Recovery) Go(*wizard, Screen::Options);
            else if (wizard->screen == Screen::License || wizard->screen == Screen::Options) Go(*wizard, Screen::Welcome);
            else if (wizard->screen != Screen::Installing && wizard->screen != Screen::Uninstalling) DestroyWindow(window);
            return 0;
        }
        if (wizard->screen == Screen::License) {
            const float step = wParam == VK_UP ? -38.0f : wParam == VK_DOWN ? 38.0f
                             : wParam == VK_PRIOR ? -240.0f : wParam == VK_NEXT ? 240.0f
                             : wParam == VK_HOME ? -1e6f : wParam == VK_END ? 1e6f : 0.0f;
            if (step != 0.0f) {
                wizard->licenseScroll += step;
                InvalidateRect(window, nullptr, FALSE);
                return 0;
            }
        }
        break;
    }
    case WM_TIMER:
        if (wParam == kAnimationTimer) {
            wizard->animation += 0.016f / 1.4f;
            if (wizard->screen == Screen::Installing) {
                if (++wizard->progressPoll % 12 == 0) ReadProgress(*wizard);
                UpdateProgress(*wizard);
            }
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        break;
    case kWizardInstallComplete: {
        if (wizard->installThread.joinable()) wizard->installThread.join();
        KillTimer(window, kAnimationTimer);
        if (wizard->screen == Screen::Uninstalling) {
            const int code = wizard->installExitCode.load();
            // uninstall.ps1 removed the folder when there were no words to save.
            std::error_code error;
            wizard->exported = !wizard->exportFolder.empty() && std::filesystem::exists(wizard->exportFolder, error);
            Go(*wizard, code == 0 || code == 3 ? Screen::Uninstalled : Screen::UninstallFailed);
            return 0;
        }
        // 30/31/32: TEKITO is installed, optional AI / settings code / rescue had a warning.
        const int ec = wizard->installExitCode.load();
        Go(*wizard, (ec == 0 || ec == 30 || ec == 31 || ec == 32) ? Screen::Done : Screen::Failed);
        return 0;
    }
    case WM_CLOSE:
        if (wizard->screen == Screen::Installing || wizard->screen == Screen::Uninstalling) return 0;  // let it finish
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

#ifdef TEKITO_SETUP_PREVIEW
// Preview build (tekito_setup_preview): opens one screen without elevation,
// saves a screenshot of the window and exits.
//   tekito_setup_preview.exe <screen> <out.bmp> [nowebview] [unchecked] [nojapanese] [nodownload] [ai] [stay]
//                            [stage:<stage> done:<fraction>]
// stage, done: the installing screen as install.ps1 told it (stage:download
// done:0.42).
// stay: keeps the screen open to try, with no screenshot.
// screen: welcome | license | options | installing | done | failed
//         | uninstall | uninstalling | uninstalled | uninstallfailed
struct PreviewRequest {
    Screen screen{Screen::Welcome};
    std::wstring output;
    bool noWebView{false};
    bool agreed{true};
    bool noJapanese{false};
    // The failed screen after a Japanese download failure.
    bool noDownload{false};
    // The AI model chosen; on the done screen, it could not be downloaded.
    bool ai{false};
    bool upgrade{false};
    bool stay{false};
    std::wstring stage;
    double done{0.0};
};
PreviewRequest g_preview;

void SavePreview(HWND window, const std::wstring& path) {
    RECT rect{};
    DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect));
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(memory, bitmap);
    BitBlt(memory, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    BITMAPINFOHEADER header{sizeof(header), width, -height, 1, 32, BI_RGB};
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    BITMAPINFO info{};
    info.bmiHeader = header;
    GetDIBits(memory, bitmap, 0, height, pixels.data(), &info, DIB_RGB_COLORS);
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(header);
    file.bfSize = file.bfOffBits + static_cast<DWORD>(pixels.size());
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}
#endif

std::filesystem::path UserKnownFolder(REFKNOWNFOLDERID id) {
    const HANDLE token = DesktopUserToken();
    PWSTR path = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(id, 0, token, &path);
    if (token) CloseHandle(token);
    if (FAILED(hr) || !path) return {};
    std::filesystem::path result(path);
    CoTaskMemFree(path);
    return result;
}

std::string ReadSmallUtf8File(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() > 65536) data.resize(65536);
    return data;
}

std::wstring ExtractJsonString(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    const std::size_t end = json.find('"', pos + 1);
    if (end == std::string::npos || end <= pos + 1) return {};
    const std::string val = json.substr(pos + 1, end - pos - 1);
    const int n = MultiByteToWideChar(CP_UTF8, 0, val.data(), static_cast<int>(val.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, val.data(), static_cast<int>(val.size()), out.data(), n);
    return out;
}

bool ExtractJsonBool(const std::string& json, const char* key, bool& out) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (json.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

// Inspects an existing TEKITO installation (if any) so upgrades preserve the
// user's installed components (Japanese packs, Start menu shortcut, and
// English keyboard profile preference) instead of resetting them to defaults.
void DetectExistingInstall(Wizard& wizard) {
    std::error_code ec;
    const auto manifestPath = wizard.installRoot / L"install-manifest.json";
    const bool hasManifest = std::filesystem::is_regular_file(manifestPath, ec);
    const bool hasApp = std::filesystem::is_regular_file(wizard.installRoot / L"TEKITO.exe", ec);
    if (!hasManifest && !hasApp) return;

    wizard.isUpgrade = true;
    const std::string manifest = hasManifest ? ReadSmallUtf8File(manifestPath) : std::string{};
    if (!manifest.empty()) {
        wizard.installedVersion = ExtractJsonString(manifest, "version");
        if (wizard.installedVersion == L"unknown") wizard.installedVersion.clear();
        bool savedKeepEnglish = false;
        if (ExtractJsonBool(manifest, "keep_english_profile", savedKeepEnglish)) {
            wizard.keepEnglish = savedKeepEnglish;
        }
    }

    const auto localAppData = UserKnownFolder(FOLDERID_LocalAppData);
    if (!localAppData.empty()) {
        wizard.hasJapaneseInstalled =
            std::filesystem::is_regular_file(localAppData / L"TEKITO" / L"data" / L"japanese-core" / L"manifest.json", ec);
        wizard.japanese = wizard.hasJapaneseInstalled;
    }
    const auto roamingAppData = UserKnownFolder(FOLDERID_RoamingAppData);
    if (!roamingAppData.empty()) {
        const auto shortcut =
            roamingAppData / L"Microsoft" / L"Windows" / L"Start Menu" / L"Programs" / L"TEKITO" / L"TEKITO Settings.lnk";
        wizard.startMenuShortcut = std::filesystem::is_regular_file(shortcut, ec);
    }
}

// `uninstallRoot`: uninstall that installation (uninstall.ps1 is next to
// `self`) instead of installing.
bool ShowWizard(const std::filesystem::path& self, const std::filesystem::path& uninstallRoot = {}) {
    Wizard wizard;
    wizard.self = self;
    wizard.uninstallRoot = uninstallRoot;
    wizard.uninstallScript = self.parent_path() / L"uninstall.ps1";
    wizard.installRoot = DefaultInstallRoot();
    wizard.webViewReady = HasWebView2Runtime();
    if (uninstallRoot.empty()) DetectExistingInstall(wizard);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, wizard.factory.Put())) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(wizard.dwrite.Put())))) {
        MessageBoxW(nullptr, Tr(L"TEKITO Setup couldn't start its graphics.", L"セットアップの画面を表示できませんでした。"), Tr(L"TEKITO Setup", L"TEKITO セットアップ"), MB_OK | MB_ICONERROR);
        return false;
    }
    LoadLicenseText(wizard);
    LoadBrandFont(wizard);
    CreateTextResources(wizard);

    const wchar_t className[] = L"TekitoSetupWizard";
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WizardProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(windowClass.hInstance, MAKEINTRESOURCEW(kLogoIcon));
    windowClass.hIconSm = windowClass.hIcon;
    windowClass.lpszClassName = className;
    RegisterClassExW(&windowClass);

    const HWND window = CreateWindowExW(0, className,
                                        uninstallRoot.empty() ? Tr(L"TEKITO Setup", L"TEKITO セットアップ")
                                                              : Tr(L"Uninstall TEKITO", L"TEKITO のアンインストール"),
                                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                        CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, windowClass.hInstance,
                                        &wizard);
    if (!window) return false;
    wizard.dpi = GetDpiForWindow(window);
    ApplyTheme(wizard);
    SizeWindow(wizard);
    RECT rect{};
    GetWindowRect(window, &rect);
    HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(monitor, &info);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    SetWindowPos(window, nullptr, info.rcWork.left + (info.rcWork.right - info.rcWork.left - width) / 2,
                 info.rcWork.top + (info.rcWork.bottom - info.rcWork.top - height) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    Go(wizard, uninstallRoot.empty() ? Screen::Welcome : Screen::Uninstall);
#ifdef TEKITO_SETUP_PREVIEW
    wizard.webViewReady = !g_preview.noWebView;
    wizard.agreed = g_preview.agreed;
    if (g_preview.upgrade) {
        wizard.isUpgrade = true;
        wizard.hasJapaneseInstalled = !g_preview.noJapanese;
        wizard.installedVersion = L"1.2.2";
    }
    if (g_preview.noJapanese) wizard.japanese = false;
    wizard.ai = g_preview.ai;
    if (g_preview.screen == Screen::Installing || g_preview.screen == Screen::Uninstalling) {
        if (g_preview.screen == Screen::Installing) StartInstall(wizard); else StartUninstall(wizard);
        wizard.animation = 0.35f;
    } else {
        if (g_preview.screen == Screen::Failed) wizard.installExitCode.store(g_preview.noDownload ? 20 : 4);
        if (g_preview.screen == Screen::Done) wizard.installExitCode.store(g_preview.noDownload ? 30 : 0);
        // nodownload: the uninstall that could not export the words.
        if (g_preview.screen == Screen::UninstallFailed) wizard.installExitCode.store(g_preview.noDownload ? 30 : 1);
        if (g_preview.screen == Screen::Uninstalled) {
            wizard.exported = true;
            wizard.installExitCode.store(3);
        }
        Go(wizard, g_preview.screen);
    }
#endif
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
#ifdef TEKITO_SETUP_PREVIEW
    SetForegroundWindow(window);
    if (g_preview.stay) wizard.screen = g_preview.screen;
    const auto started = GetTickCount64();
    MSG pending{};
    while (GetTickCount64() - started < 1500) {
        while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&pending);
            DispatchMessageW(&pending);
        }
        Sleep(10);
    }
    KillTimer(window, kAnimationTimer);
    wizard.animation = 0.35f;
    if (!g_preview.stage.empty()) {
        wizard.installStep.store(kStepData);
        wizard.progressStage = g_preview.stage;
        wizard.progressDone = g_preview.done;
        UpdateProgress(wizard);
    }
    InvalidateRect(window, nullptr, FALSE);
    UpdateWindow(window);
    Sleep(200);
    if (!g_preview.stay) {
        SavePreview(window, g_preview.output);
        wizard.screen = Screen::Done;  // allow closing
        DestroyWindow(window);
    }
#endif

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (wizard.installThread.joinable()) wizard.installThread.join();
    ReleaseDeviceResources(wizard);
    return wizard.completed;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // DLLs from System32 only, never one saved beside setup (in Downloads);
    // the ones it links to are loaded on first use, after this.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
#ifdef TEKITO_SETUP_PREVIEW
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 3) {
        const std::wstring_view screen = argv[1];
        g_preview.screen = screen == L"license" ? Screen::License
                         : screen == L"options" ? Screen::Options
                         : screen == L"recovery" ? Screen::Recovery
                         : screen == L"installing" ? Screen::Installing
                         : screen == L"done" ? Screen::Done
                         : screen == L"failed" ? Screen::Failed
                         : screen == L"uninstall" ? Screen::Uninstall
                         : screen == L"uninstalling" ? Screen::Uninstalling
                         : screen == L"uninstalled" ? Screen::Uninstalled
                         : screen == L"uninstallfailed" ? Screen::UninstallFailed
                                               : Screen::Welcome;
        g_preview.output = argv[2];
        for (int i = 3; i < argc; ++i) {
            if (std::wstring_view(argv[i]) == L"nowebview") g_preview.noWebView = true;
            if (std::wstring_view(argv[i]) == L"unchecked") g_preview.agreed = false;
            if (std::wstring_view(argv[i]) == L"nojapanese") g_preview.noJapanese = true;
            if (std::wstring_view(argv[i]) == L"nodownload") g_preview.noDownload = true;
            if (std::wstring_view(argv[i]) == L"stay") g_preview.stay = true;
            if (std::wstring_view(argv[i]) == L"ai") g_preview.ai = true;
            if (std::wstring_view(argv[i]) == L"upgrade") g_preview.upgrade = true;
            if (std::wstring_view(argv[i]).starts_with(L"stage:")) g_preview.stage = argv[i] + 6;
            if (std::wstring_view(argv[i]).starts_with(L"done:")) g_preview.done = _wtof(argv[i] + 5);
        }
    }
    LocalFree(argv);
#endif
    wchar_t selfPath[MAX_PATH * 4]{};
    const auto length = GetModuleFileNameW(nullptr, selfPath, static_cast<DWORD>(std::size(selfPath)));
    if (length == 0 || length >= std::size(selfPath)) return 1;
    const std::filesystem::path self(selfPath);
    // /uninstall [/from <installation>]: from Installed apps.
    std::filesystem::path uninstallRoot;
    bool uninstall = false;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i < argc; ++i) {
            if (std::wstring_view(argv[i]) == L"/uninstall") uninstall = true;
            if (std::wstring_view(argv[i]) == L"/from" && i + 1 < argc) uninstallRoot = argv[i + 1];
        }
        if (argv) LocalFree(argv);
    }
    // Only the installation in Program Files is uninstalled, with the
    // uninstall.ps1 there: not one beside a copy of the uninstaller elsewhere.
    const auto installed = DefaultInstallRoot();
    const auto same = [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return !a.empty() && !b.empty() &&
               _wcsicmp(a.lexically_normal().wstring().c_str(), b.lexically_normal().wstring().c_str()) == 0;
    };
    if (uninstall && !same(uninstallRoot.empty() ? self.parent_path() : uninstallRoot, installed)) {
        MessageBoxW(nullptr, Tr(L"This uninstaller removes TEKITO from Program Files only. Use Installed apps in Settings.",
                                L"このアンインストーラーは、Program Files の TEKITO だけを削除します。設定の「インストールされているアプリ」からアンインストールしてください。"),
                    Tr(L"Uninstall TEKITO", L"TEKITO のアンインストール"), MB_OK | MB_ICONERROR);
        return 1;
    }
    if (uninstall && uninstallRoot.empty()) {
        // Run from the installation, which is deleted: go on from a copy in
        // the temporary folder, with uninstall.ps1 next to it.
        const auto temp = MakeTempDirectory();
        std::error_code error;
        const auto copy = temp / self.filename();
        if (temp.empty() || !std::filesystem::copy_file(self, copy, error) ||
            !std::filesystem::copy_file(self.parent_path() / L"uninstall.ps1", temp / L"uninstall.ps1", error)) {
            MessageBoxW(nullptr, Tr(L"TEKITO couldn't be uninstalled: its uninstall files are missing.",
                                    L"アンインストールに必要なファイルが見つからないため、TEKITO をアンインストールできません。"),
                        Tr(L"Uninstall TEKITO", L"TEKITO のアンインストール"), MB_OK | MB_ICONERROR);
            return 1;
        }
        std::wstring commandLine = L"\"" + copy.wstring() + L"\" /uninstall /from \"" + self.parent_path().wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(copy.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, temp.c_str(), &startup,
                            &process)) {
            return 1;
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return 0;
    }
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    const int result = ShowWizard(self, uninstall ? uninstallRoot : std::filesystem::path{}) ? 0 : 1;
    if (comInitialized) CoUninitialize();
    if (uninstall) {
        // The copy and its folder go at the next restart.
        for (const auto& path : {self.parent_path() / L"uninstall.ps1", self, self.parent_path()}) {
            MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    }
    return result;
}
