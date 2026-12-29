#include "apps/tekito-settings/Companion.h"

#include "apps/tekito-settings/CompanionBubble.h"
#include "apps/tekito-settings/CompanionLookup.h"

#include "apps/tekito-settings/CompanionShapes.h"
#include "Settings/KeySettings.h"
#include "Settings/UserSettings.h"
#include "UserData/KeyboardLayout.h"
#include "UserData/RuntimeModeState.h"
#include "UserData/UiLanguage.h"
#include "UserData/UserDataRepository.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <ole2.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kWindowClass[] = L"TekitoCompanion";
constexpr wchar_t kSingleInstance[] = L"Local\\TEKITO.Companion";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"TEKITO Companion";
// Where it was left: its window's top left, in screen pixels.
constexpr wchar_t kPlaceKey[] = L"Software\\TEKITO\\Companion";

// Its size and distance from the screen's corner, in DIPs; the window is a
// little taller than the body, for its hop.
constexpr float kSize = 88.0f;
constexpr float kHeadroom = 0.08f;
constexpr float kCornerGap = 24.0f;
// Small, medium and large (Settings): the character's size, and the text
// look's height, in DIPs.
constexpr float kCharacterSizes[] = {64.0f, kSize, 112.0f};
constexpr float kTextHeights[] = {22.0f, 28.0f, 36.0f};
// Pixels the pointer moves before a press becomes a drag.
constexpr int kDragSlop = 4;
constexpr UINT kFrameMilliseconds = 33;
constexpr UINT_PTR kFrameTimer = 1;
// Settings, secret mode and full-screen apps are looked at every second.
constexpr UINT_PTR kCheckTimer = 2;
constexpr UINT kCheckMilliseconds = 250;

// As on Home (mascot.jsx, styles.css), in the drawing's units and seconds.
constexpr float kLinePen = 30.0f;
constexpr double kFloatPeriod = 3.2;
constexpr float kFloatHeight = 14.0f;
constexpr double kBlinkPeriod = 4.6;
constexpr double kHopTime = 0.5;
constexpr int kHops = 2;
constexpr float kHopHeight = 44.0f;
constexpr double kHappyTime = 1.4;
constexpr double kRainbowPeriod = 4.0;
constexpr float kLookReach = 20.0f;
constexpr float kListeningEyes = 1.08f;
// The body's foot, which it hops and squashes from.
constexpr float kFootX = 450.0f;
constexpr float kFootY = 768.0f;
// Left alone, now and then it does something of its own (looks around,
// tilts, hops a little, looks pleased), every this many seconds.
constexpr double kFidgetMin = 18.0;
constexpr double kFidgetMax = 40.0;
constexpr double kLookAroundTime = 2.4;
constexpr double kTiltTime = 1.6;
constexpr float kTiltDegrees = 14.0f;
constexpr double kContentTime = 1.2;
constexpr float kSmallHop = 0.8f;
// Looking around, its eyes go further than toward the pointer.
constexpr float kLookAround = 2.0f;
// No key or pointer used anywhere for this long: sleepy, then asleep with
// z's over its head; any input wakes it with a hop.
constexpr DWORD kSleepyMs = 3 * 60 * 1000;
constexpr DWORD kAsleepMs = 6 * 60 * 1000;
constexpr double kZPeriod = 2.4;
constexpr float kZPen = 18.0f;
// Dragged, it swings against the way it goes, up to this much.
constexpr float kSwingDegrees = 14.0f;

// Its menu's items; a mode's is kMenuMode plus the mode.
constexpr UINT kMenuSettings = 1;
constexpr UINT kMenuHide = 2;
constexpr UINT kMenuSecret = 3;
constexpr UINT kMenuWords = 4;
constexpr UINT kMenuReport = 5;
constexpr UINT kMenuLookUp = 6;
constexpr UINT kMenuLock = 7;
constexpr UINT kMenuMode = 16;

// The mode it shows with its color, as the taskbar's mode icons: Auto blue
// (its own), Mix orange, Japanese navy; grey with no conversion (Direct)
// and on another language's keyboard.
enum class Shown { Auto, Mixed, Japanese, Off };
struct Look {
    tekito::companion::Stop body[5];
    tekito::companion::Stop ring[2];
};
constexpr Look kLooks[] = {
    {{{0.0f, 0xa6c8ff}, {0.3f, 0x3f88ff}, {0.55f, 0x0668ff}, {0.75f, 0x0590ff}, {1.0f, 0x00dcff}},
     {{0.0f, 0x6fe8ff}, {1.0f, 0x10b6fe}}},
    {{{0.0f, 0xffe1a6}, {0.3f, 0xffab3f}, {0.55f, 0xf7891e}, {0.75f, 0xf9a826}, {1.0f, 0xfbe320}},
     {{0.0f, 0xfff08a}, {1.0f, 0xf7b21e}}},
    {{{0.0f, 0x8b98c8}, {0.3f, 0x34428a}, {0.55f, 0x16205a}, {0.75f, 0x1f3070}, {1.0f, 0x3f63b8}},
     {{0.0f, 0x9fb4ff}, {1.0f, 0x5470d8}}},
    {{{0.0f, 0xe4e4e4}, {0.3f, 0xb9b9b9}, {0.55f, 0x9b9b9b}, {0.75f, 0xa9a9a9}, {1.0f, 0xcdcdcd}},
     {{0.0f, 0xe0e0e0}, {1.0f, 0xa0a0a0}}},
};

// Text, from a drop or the clipboard: as much as a word or a phrase needs.
constexpr std::size_t kMostText = 512;

std::optional<std::wstring> TextOf(IDataObject* data) {
    FORMATETC format{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (!data || FAILED(data->GetData(&format, &medium))) return std::nullopt;
    std::optional<std::wstring> text;
    if (const auto* chars = static_cast<const wchar_t*>(GlobalLock(medium.hGlobal))) {
        const std::size_t most = std::min<std::size_t>(GlobalSize(medium.hGlobal) / sizeof(wchar_t), kMostText);
        text = std::wstring(chars, std::find(chars, chars + most, L'\0'));
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return text;
}

std::optional<std::wstring> ClipboardText(HWND owner) {
    if (!OpenClipboard(owner)) return std::nullopt;
    std::optional<std::wstring> text;
    if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* chars = static_cast<const wchar_t*>(GlobalLock(handle))) {
            const std::size_t most = std::min<std::size_t>(GlobalSize(handle) / sizeof(wchar_t), kMostText);
            text = std::wstring(chars, std::find(chars, chars + most, L'\0'));
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return text;
}

// Text dropped on it (a word dragged from a page or a document): taken as a
// copy, nothing moved from where it was.
class TextDrop final : public IDropTarget {
public:
    TextDrop(std::function<void(bool)> hovering, std::function<void(std::wstring)> dropped)
        : hovering_(std::move(hovering)), dropped_(std::move(dropped)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == IID_IUnknown || id == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --references_;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        FORMATETC format{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        accepts_ = data && data->QueryGetData(&format) == S_OK;
        *effect = accepts_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        if (accepts_) hovering_(true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = accepts_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        hovering_(false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        hovering_(false);
        *effect = DROPEFFECT_NONE;
        if (auto text = TextOf(data)) {
            *effect = DROPEFFECT_COPY;
            dropped_(std::move(*text));
        }
        return S_OK;
    }

private:
    std::function<void(bool)> hovering_;
    std::function<void(std::wstring)> dropped_;
    std::atomic<ULONG> references_{1};
    bool accepts_{false};
};

std::wstring AppPath() {
    std::wstring path(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length);
    return path;
}

bool AnimationsEnabled() {
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled != FALSE;
}

// Apps in the dark theme (Windows settings), as the notes beside it go.
bool DarkApps() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS &&
           value == 0;
}

// Full-screen apps, presentations and quiet hours: no companion over them.
bool ScreenBusy() {
    QUERY_USER_NOTIFICATION_STATE state{};
    if (FAILED(SHQueryUserNotificationState(&state))) return false;
    return state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
}

D2D1_COLOR_F Color(unsigned rgb, float alpha = 1.0f) {
    return {((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, alpha};
}

// The color with its hue turned by `degrees` (Rainbow), as Home does it.
D2D1_COLOR_F Turned(D2D1_COLOR_F color, float degrees) {
    const float max = std::max({color.r, color.g, color.b});
    const float min = std::min({color.r, color.g, color.b});
    const float l = (max + min) / 2;
    const float d = max - min;
    if (d == 0.0f) return color;
    const float s = d / (1 - std::fabs(2 * l - 1));
    float h = max == color.r ? std::fmod((color.g - color.b) / d, 6.0f) : max == color.g ? (color.b - color.r) / d + 2 : (color.r - color.g) / d + 4;
    h = std::fmod(h * 60 + degrees + 720.0f, 360.0f);
    const float c = (1 - std::fabs(2 * l - 1)) * s;
    const float x = c * (1 - std::fabs(std::fmod(h / 60, 2.0f) - 1));
    const float m = l - c / 2;
    float r = 0, g = 0, b = 0;
    if (h < 60) r = c, g = x;
    else if (h < 120) r = x, g = c;
    else if (h < 180) g = c, b = x;
    else if (h < 240) g = x, b = c;
    else if (h < 300) r = x, b = c;
    else r = c, b = x;
    return {r + m, g + m, b + m, color.a};
}

// An SVG path (companionShapes.js uses M L H V C Q A Z, absolute) as a
// Direct2D geometry; lines stay open, shapes are filled.
ComPtr<ID2D1PathGeometry> ReadPath(ID2D1Factory* factory, const char* path, bool line) {
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return nullptr;
    const char* at = path;
    const auto skip = [&] {
        while (*at == ' ' || *at == ',') ++at;
    };
    const auto number = [&] {
        skip();
        char* end = nullptr;
        const float value = std::strtof(at, &end);
        at = end;
        return value;
    };
    const auto begin = line ? D2D1_FIGURE_BEGIN_HOLLOW : D2D1_FIGURE_BEGIN_FILLED;
    D2D1_POINT_2F current{};
    bool open = false;
    char command = 0;
    for (skip(); *at; skip()) {
        if ((*at >= 'A' && *at <= 'Z') || (*at >= 'a' && *at <= 'z')) command = *at++;
        switch (command) {
        case 'M': {
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            current = {number(), number()};
            sink->BeginFigure(current, begin);
            open = true;
            command = 'L';
            break;
        }
        case 'L':
            current = {number(), number()};
            sink->AddLine(current);
            break;
        case 'H':
            current.x = number();
            sink->AddLine(current);
            break;
        case 'V':
            current.y = number();
            sink->AddLine(current);
            break;
        case 'C': {
            const D2D1_POINT_2F first{number(), number()};
            const D2D1_POINT_2F second{number(), number()};
            current = {number(), number()};
            sink->AddBezier({first, second, current});
            break;
        }
        case 'Q': {
            const D2D1_POINT_2F control{number(), number()};
            current = {number(), number()};
            sink->AddQuadraticBezier({control, current});
            break;
        }
        case 'A': {
            const D2D1_SIZE_F radii{number(), number()};
            const float rotation = number();
            const bool large = number() != 0.0f;
            const bool sweep = number() != 0.0f;
            current = {number(), number()};
            sink->AddArc({current, radii, rotation,
                          sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                          large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
            break;
        }
        case 'Z':
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
            command = 0;
            break;
        default:
            sink->Close();
            return nullptr;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    return SUCCEEDED(sink->Close()) ? geometry : nullptr;
}

ComPtr<ID2D1PathGeometry> Without(ID2D1Factory* factory, ID2D1Geometry* shape, ID2D1Geometry* hole) {
    ComPtr<ID2D1PathGeometry> result;
    ComPtr<ID2D1GeometrySink> sink;
    if (!shape || !hole || FAILED(factory->CreatePathGeometry(&result)) || FAILED(result->Open(&sink)) ||
        FAILED(shape->CombineWithGeometry(hole, D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) ||
        FAILED(sink->Close())) {
        return nullptr;
    }
    return result;
}

ComPtr<ID2D1EllipseGeometry> Circle(ID2D1Factory* factory, float x, float y, float r) {
    ComPtr<ID2D1EllipseGeometry> circle;
    factory->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(x, y), r, r), &circle);
    return circle;
}

float Ease(float t) { return t * t * (3 - 2 * t); }

class Companion {
public:
    bool Create(HINSTANCE instance) {
        instance_ = instance;
        // Before the first drawing (Resize draws), which times from it.
        started_ = std::chrono::steady_clock::now();
        repository_ = tekito::userdata::CreateDefaultUserDataRepository();
        if (!repository_ || !repository_->Open() || !repository_->LoadSettings(settings_)) return false;
#ifndef NDEBUG
        // Debug builds: TEKITO_COMPANION_PREVIEW=1 shows it with the setting
        // off, to look at it without changing the user's settings.
        preview_ = GetEnvironmentVariableW(L"TEKITO_COMPANION_PREVIEW", nullptr, 0) > 0;
        // TEKITO_COMPANION_IDLE=<seconds>: as if nothing was used for that
        // long, to look at it sleepy or asleep.
        wchar_t idle[16]{};
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_IDLE", idle, 16) > 0) forcedIdleMs_ = _wtoi(idle) * 1000;
        // TEKITO_COMPANION_NO_SECRET=1: as if secret mode were off.
        noSecret_ = GetEnvironmentVariableW(L"TEKITO_COMPANION_NO_SECRET", nullptr, 0) > 0;
        // TEKITO_COMPANION_LOOK=<0-3>: in Auto's, Mix's, Japanese mode's or
        // no conversion's colors, whatever the mode.
        wchar_t look[4]{};
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_LOOK", look, 4) > 0) forcedLook_ = std::clamp(_wtoi(look), 0, 3);
        // TEKITO_COMPANION_FIDGETS=1: something of its own every 2 to 3 seconds.
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_FIDGETS", nullptr, 0) > 0) fidgetEvery_ = {2.0, 3.0};
        // TEKITO_COMPANION_TEXT=<0-2>: the text look in that size, whatever
        // Settings has.
        wchar_t text[4]{};
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_TEXT", text, 4) > 0) forcedText_ = std::clamp(_wtoi(text), 0, 2);
        // TEKITO_COMPANION_UI=<1|2>: in English or Japanese, whatever
        // Settings has.
        wchar_t ui[4]{};
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_UI", ui, 4) > 0) forcedUi_ = std::clamp(_wtoi(ui), 1, 2);
        // TEKITO_COMPANION_DARK=<0|1>: in the light or dark theme.
        wchar_t dark[4]{};
        if (GetEnvironmentVariableW(L"TEKITO_COMPANION_DARK", dark, 4) > 0) forcedDark_ = _wtoi(dark) == 1 ? 1 : 0;
        ApplyForcedText();
#endif
        if (!settings_.desktopCompanion && !preview_) return false;
        // Seeding a new session as Settings does (it may start first).
        auto startMode = tekito::userdata::StartMode(settings_, settings_.lastInputMode);
        if (startMode != tekito::InputMode::Direct) startMode = tekito::InputMode::Convert;
        runtime_ = std::make_unique<tekito::userdata::RuntimeModeState>(
            startMode, tekito::userdata::kRuntimeStateName,
            tekito::userdata::StartMode(settings_, settings_.lastJapaneseProfileMode));
        modeGeneration_ = runtime_->ModeGeneration();
        settingsGeneration_ = runtime_->SettingsGeneration();
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf())) || !BuildShapes() ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
            return false;
        }
        dark_ = forcedDark_ >= 0 ? forcedDark_ == 1 : DarkApps();

        WNDCLASSEXW windowClass{sizeof(windowClass)};
        windowClass.lpfnWndProc = &Companion::WindowProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
        windowClass.lpszClassName = kWindowClass;
        RegisterClassExW(&windowClass);
        const POINT at = SavedPlace();
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kWindowClass,
                                L"TEKITO", WS_POPUP, at.x, at.y, 1, 1, nullptr, nullptr, instance, this);
        if (!hwnd_) return false;
        (void)bubble_.Create(instance);
        drop_ = new TextDrop([this](bool on) { dropHover_ = on; },
                             [this](std::wstring text) { LookUpAndSay(text); });
        (void)RegisterDragDrop(hwnd_, drop_);
        Resize(GetDpiForWindow(hwnd_));
        if (!KeepOnScreen(saved_)) MoveTo(DefaultPlace());
        motion_ = AnimationsEnabled();
        Check();
        SetTimer(hwnd_, kCheckTimer, kCheckMilliseconds, nullptr);
#ifndef NDEBUG
        // TEKITO_COMPANION_SAY=<title>|<body>: a note beside it at first.
        std::wstring say(256, L'\0');
        say.resize(GetEnvironmentVariableW(L"TEKITO_COMPANION_SAY", say.data(), static_cast<DWORD>(say.size())));
        if (!say.empty()) {
            const auto bar = say.find(L'|');
            Say(say.substr(0, bar), bar == std::wstring::npos ? std::wstring{} : say.substr(bar + 1), 60.0);
        }
        // TEKITO_COMPANION_LOOKUP=<word>: that word looked up at first.
        std::wstring word(256, L'?');
        word.resize(GetEnvironmentVariableW(L"TEKITO_COMPANION_LOOKUP", word.data(), static_cast<DWORD>(word.size())));
        if (!word.empty()) LookUpAndSay(word);
#endif
        return true;
    }

    int Run() {
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return 0;
    }

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
        }
        auto* self = reinterpret_cast<Companion*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->Handle(hwnd, message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    LRESULT Handle(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_TIMER:
            if (wParam == kFrameTimer) Draw();
            if (wParam == kCheckTimer) Check();
            return 0;
        case WM_LBUTTONDOWN:
            GetCursorPos(&pressedAt_);
            pressedPlace_ = place_;
            pressed_ = true;
            dragging_ = false;
            SetCapture(hwnd);
            return 0;
        case WM_MOUSEMOVE:
            if (pressed_) {
                POINT now;
                GetCursorPos(&now);
                // Kept in place: a press is a click only.
                if (!dragging_ && !settings_.companionLocked &&
                    (std::abs(now.x - pressedAt_.x) > kDragSlop || std::abs(now.y - pressedAt_.y) > kDragSlop)) {
                    dragging_ = true;
                    bubble_.Hide();
                }
                if (dragging_) MoveTo({pressedPlace_.x + now.x - pressedAt_.x, pressedPlace_.y + now.y - pressedAt_.y});
            }
            return 0;
        case WM_LBUTTONUP:
            if (pressed_) {
                // Read before letting the mouse go: ReleaseCapture sends
                // WM_CAPTURECHANGED at once, which clears it, so a move
                // ended as a click and switched the mode.
                const bool dragged = dragging_;
                pressed_ = dragging_ = false;
                ReleaseCapture();
                if (dragged) {
                    if (!KeepOnScreen(place_)) MoveTo(DefaultPlace());
                    SavePlace();
                } else {
                    SwitchMode();
                    Cheer();
                }
            }
            return 0;
        case WM_CAPTURECHANGED:
            pressed_ = dragging_ = false;
            return 0;
        case WM_RBUTTONUP:
            ShowMenu();
            return 0;
        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            place_ = {suggested->left, suggested->top};
            Resize(HIWORD(wParam));
            return 0;
        }
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            motion_ = AnimationsEnabled();
            if (!KeepOnScreen(place_)) MoveTo(DefaultPlace());
            return 0;
        case WM_DESTROY:
            if (drop_) {
                RevokeDragDrop(hwnd);
                drop_->Release();
                drop_ = nullptr;
            }
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    // --- shapes and drawing ------------------------------------------------

    bool BuildShapes() {
        using namespace tekito::companion;
        const auto disc = ReadPath(factory_.Get(), kDisc, false);
        body_ = Without(factory_.Get(), disc.Get(), Circle(factory_.Get(), kCutX, kCutY, kCutRadius).Get());
        ring_ = Without(factory_.Get(), Circle(factory_.Get(), kRingX, kRingY, kRingOuter).Get(),
                        Circle(factory_.Get(), kRingX, kRingY, kRingHole).Get());
        if (!disc || !body_ || !ring_) return false;
        disc->GetBounds(nullptr, &bodyBox_);
        open_ = ReadPath(factory_.Get(), kEyeOpen.path, kEyeOpen.line);
        happy_ = ReadPath(factory_.Get(), kEyeHappy.path, kEyeHappy.line);
        half_ = ReadPath(factory_.Get(), kEyeHalf.path, kEyeHalf.line);
        shut_ = ReadPath(factory_.Get(), kEyeShut.path, kEyeShut.line);
        // A z, drawn as a line, about 60 across.
        z_ = ReadPath(factory_.Get(), "M-30 -32H30L-30 32H30", true);
        const D2D1_STROKE_STYLE_PROPERTIES round{D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                 D2D1_LINE_JOIN_ROUND};
        factory_->CreateStrokeStyle(round, nullptr, 0, &roundPen_);
        return open_ && happy_ && half_ && shut_ && z_;
    }

    void Resize(UINT dpi) {
        scale_ = static_cast<float>(dpi ? dpi : 96) / 96.0f;
        const int size = std::clamp(settings_.companionSize, 0, 2);
        drawn_.clear();
        if (!TextLook() || !SizeText(kTextHeights[size])) {
            width_ = static_cast<int>(std::lround(kCharacterSizes[size] * scale_));
            height_ = static_cast<int>(std::lround(kCharacterSizes[size] * (1 + kHeadroom) * scale_));
        }
        if (bitmap_) {
            SelectObject(memory_, previous_);
            DeleteObject(bitmap_);
        }
        if (!memory_) memory_ = CreateCompatibleDC(nullptr);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width_, -height_, 1, 32, BI_RGB};
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(memory_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        previous_ = SelectObject(memory_, bitmap_);
        target_.Reset();
        Draw();
    }

    bool EnsureTarget() {
        if (target_) return true;
        // Software: a small picture, read back every frame.
        const auto properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(factory_->CreateDCRenderTarget(&properties, &target_))) return false;
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        brushHue_ = -1.0f;
        zBrush_.Reset();
        target_->CreateSolidColorBrush(Color(tekito::companion::kRingStops[1].rgb), &zBrush_);
        return zBrush_ && SUCCEEDED(target_->CreateSolidColorBrush(Color(0xffffff), &white_));
    }

    // --- the text look --------------------------------------------------

    [[nodiscard]] bool TextLook() const { return settings_.companionLook == 1; }

    // The text look's names, as an IME toolbar has them: Japanese (with
    // かな while かな入力 is on), Mix, English Auto, English Direct, and off
    // for another keyboard.
    enum Name { kJapanese, kJapaneseKana, kMix, kAuto, kDirect, kOff, kNames };
    [[nodiscard]] std::wstring NameOf(int name) const {
        const bool japanese = tekito::userdata::UseJapaneseUi(settings_.uiLanguage);
        switch (name) {
        case kJapanese: return japanese ? L"\u65e5\u672c\u8a9e" : L"Japanese";
        case kJapaneseKana: return japanese ? L"\u65e5\u672c\u8a9e \u304b\u306a" : L"Japanese Kana";
        case kMix: return japanese ? L"\u307e\u305c\u6253\u3061" : L"Mix";
        case kAuto: return japanese ? L"\u82f1\u8a9e" : L"English Auto";
        case kDirect: return japanese ? L"\u30c0\u30a4\u30ec\u30af\u30c8" : L"English Direct";
        default: return japanese ? L"\u30aa\u30d5" : L"Off";
        }
    }

    // The mode's name now.
    [[nodiscard]] std::wstring Label() const {
        if (profile_ == Profile::None) return NameOf(kOff);
        switch (shown_) {
        case Shown::Japanese: return NameOf(settings_.japanese.kanaInput ? kJapaneseKana : kJapanese);
        case Shown::Mixed: return NameOf(kMix);
        case Shown::Off: return NameOf(kDirect);
        default: return NameOf(kAuto);
        }
    }

    // The text look's fonts, and its window as wide as the longest name
    // (with room for secret mode's mark), `height` DIPs high. False if the
    // fonts are not there.
    bool SizeText(float height) {
        labelFormat_.Reset();
        markFormat_.Reset();
        const float pixels = height * scale_;
        // Windows 11's icon font, or Windows 10's.
        ComPtr<IDWriteFontCollection> fonts;
        UINT32 index = 0;
        BOOL found = FALSE;
        const wchar_t* icons = L"Segoe Fluent Icons";
        if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts)) && SUCCEEDED(fonts->FindFamilyName(icons, &index, &found)) &&
            !found) {
            icons = L"Segoe MDL2 Assets";
        }
        const wchar_t* uiFont = L"Segoe UI Variable Text";
        if (fonts && (FAILED(fonts->FindFamilyName(uiFont, &index, &found)) || !found)) uiFont = L"Segoe UI";
        if (FAILED(dwrite_->CreateTextFormat(uiFont, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, pixels * 0.5f, L"ja-jp", &labelFormat_)) ||
            FAILED(dwrite_->CreateTextFormat(icons, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, pixels * 0.45f, L"ja-jp", &markFormat_))) {
            return false;
        }
        for (auto* format : {labelFormat_.Get(), markFormat_.Get()}) {
            format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        float widest = 0.0f;
        for (int i = 0; i < kNames; ++i) {
            const std::wstring name = NameOf(i);
            ComPtr<IDWriteTextLayout> layout;
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(dwrite_->CreateTextLayout(name.c_str(), static_cast<UINT32>(name.size()), labelFormat_.Get(),
                                                    10000.0f, pixels, &layout)) &&
                SUCCEEDED(layout->GetMetrics(&metrics))) {
                widest = std::max(widest, metrics.widthIncludingTrailingWhitespace);
            }
        }
        markWidth_ = pixels * 0.6f;
        padding_ = pixels * 0.36f;
        width_ = static_cast<int>(std::ceil(widest + markWidth_ + padding_ * 2));
        height_ = static_cast<int>(std::lround(pixels));
        return true;
    }

    // The mode's name on a plate in the Windows theme; drawn again only
    // when something shown changes.
    void DrawPlate() {
        POINT pointer;
        GetCursorPos(&pointer);
        hover_ = pointer.x >= place_.x && pointer.x < place_.x + width_ && pointer.y >= place_.y &&
                 pointer.y < place_.y + height_;
        const bool lit = hover_ || dragging_ || dropHover_;
        const std::wstring label = Label();
        std::wstring key = label;
        key += secret_ ? L'S' : L'-';
        key += lit ? L'H' : L'-';
        key += dark_ ? L'D' : L'-';
        if (key == drawn_) return;
        drawn_ = key;

        const RECT bounds{0, 0, width_, height_};
        target_->BindDC(memory_, &bounds);
        target_->BeginDraw();
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        // Text on a see-through window: grayscale, not ClearType.
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        ComPtr<ID2D1SolidColorBrush> brush;
        target_->CreateSolidColorBrush(Color(0xffffff), &brush);
        if (!brush) {
            target_->EndDraw();
            return;
        }
        const float w = static_cast<float>(width_);
        const float h = static_cast<float>(height_);
        const float radius = h * 0.28f;
        const D2D1_ROUNDED_RECT plate{{0.5f, 0.5f, w - 0.5f, h - 0.5f}, radius, radius};
        brush->SetColor(dark_ ? (lit ? Color(0x383838) : Color(0x2c2c2c)) : (lit ? Color(0xf3f3f3) : Color(0xffffff)));
        target_->FillRoundedRectangle(plate, brush.Get());
        brush->SetColor(dark_ ? Color(0xffffff, 0.14f) : Color(0x000000, 0.14f));
        target_->DrawRoundedRectangle(plate, brush.Get(), 1.0f);
        // Another keyboard's: grayed, as TEKITO is not typing.
        const bool off = profile_ == Profile::None;
        brush->SetColor(off ? (dark_ ? Color(0xa0a0a0) : Color(0x767676)) : (dark_ ? Color(0xffffff) : Color(0x1a1a1a)));
        // Secret mode: an eye struck through (as the taskbar menu has it)
        // before the name; the name stays in the middle.
        if (secret_) {
            const wchar_t mark[] = {wchar_t(0xED1A), 0};
            target_->DrawTextW(mark, 1, markFormat_.Get(), D2D1::RectF(padding_ * 0.6f, 0, padding_ * 0.6f + markWidth_, h),
                               brush.Get());
        }
        target_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), labelFormat_.Get(),
                           D2D1::RectF(markWidth_ * 0.5f, 0, w - markWidth_ * 0.5f, h), brush.Get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            target_.Reset();
            white_.Reset();
            zBrush_.Reset();
            drawn_.clear();
            return;
        }
        Show();
    }

    // The gradients in `look`'s colors, turned to `hue` degrees while
    // Rainbow is on.
    void EnsureBrushes(float turn, Shown look) {
        if (turn == brushHue_ && look == brushLook_ && bodyBrush_) return;
        using namespace tekito::companion;
        brushHue_ = turn;
        brushLook_ = look;
        const Look& colors = kLooks[static_cast<int>(look)];
        D2D1_GRADIENT_STOP stops[std::size(colors.body)];
        for (std::size_t i = 0; i < std::size(colors.body); ++i) {
            stops[i] = {colors.body[i].offset, Turned(Color(colors.body[i].rgb), turn)};
        }
        ComPtr<ID2D1GradientStopCollection> collection;
        target_->CreateGradientStopCollection(stops, static_cast<UINT32>(std::size(stops)), &collection);
        // In the body's box, as SVG's objectBoundingBox.
        const auto box = D2D1::Matrix3x2F::Scale(bodyBox_.right - bodyBox_.left, bodyBox_.bottom - bodyBox_.top) *
                         D2D1::Matrix3x2F::Translation(bodyBox_.left, bodyBox_.top);
        bodyBrush_.Reset();
        target_->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.1f, 0.05f), D2D1::Point2F(0.9f, 0.95f)),
            D2D1::BrushProperties(1.0f, box), collection.Get(), &bodyBrush_);

        D2D1_GRADIENT_STOP ring[std::size(colors.ring)];
        for (std::size_t i = 0; i < std::size(colors.ring); ++i) {
            ring[i] = {colors.ring[i].offset, Turned(Color(colors.ring[i].rgb), turn)};
        }
        collection.Reset();
        target_->CreateGradientStopCollection(ring, static_cast<UINT32>(std::size(ring)), &collection);
        const auto ringBox = D2D1::Matrix3x2F::Scale(kRingOuter * 2, kRingOuter * 2) *
                             D2D1::Matrix3x2F::Translation(kRingX - kRingOuter, kRingY - kRingOuter);
        ringBrush_.Reset();
        target_->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(1, 1)),
            D2D1::BrushProperties(1.0f, ringBox), collection.Get(), &ringBrush_);

        if (!sheenBrush_) {
            const D2D1_GRADIENT_STOP sheen[] = {{0.0f, Color(0xffffff, kSheenOpacity)}, {1.0f, Color(0xffffff, 0.0f)}};
            collection.Reset();
            target_->CreateGradientStopCollection(sheen, 2, &collection);
            target_->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties(D2D1::Point2F(kSheenX, kSheenY), D2D1::Point2F(), kSheenRadius,
                                                    kSheenRadius),
                D2D1::BrushProperties(1.0f, box), collection.Get(), &sheenBrush_);
        }
    }

    // A pair of eyes: `shape` for the left, mirrored for the right.
    void DrawEyes(ID2D1PathGeometry* shape, bool line, const D2D1_MATRIX_3X2_F& face, float size,
                  float rightSize = -1, float rightDrop = 0) {
        using namespace tekito::companion;
        const float eyes[] = {kEyeLeft, kEyeRight};
        for (int i = 0; i < 2; ++i) {
            const float s = (i && rightSize > 0 ? rightSize : size) * kEyeScale;
            const auto at = D2D1::Matrix3x2F::Scale(i ? -s : s, s) *
                            D2D1::Matrix3x2F::Translation(eyes[i] + look_.x, kEyeY + look_.y + (i ? rightDrop : 0)) * face;
            target_->SetTransform(at);
            if (line) {
                target_->DrawGeometry(shape, white_.Get(), kLinePen, roundPen_.Get());
            } else {
                target_->FillGeometry(shape, white_.Get());
            }
        }
    }

    void Draw() {
        if (!hwnd_ || hidden_ || !memory_ || !EnsureTarget()) return;
        using namespace tekito::companion;
        CheckModes();
        if (TextLook() && labelFormat_) {
            DrawPlate();
            return;
        }
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
        constexpr double kPi = 3.14159265358979;

        // What it shows: eyes shut in secret mode or asleep, pleased after a
        // change, half shut when sleepy, wide while the pointer is on it, else
        // open, blinking now and then.
        const bool asleep = !secret_ && idleMs_ >= kAsleepMs;
        const bool sleepy = !secret_ && idleMs_ >= kSleepyMs;
        Fidget(t, sleepy);
        Follow(t, sleepy);
        const bool happy = t < happyUntil_;
        const bool listening = !happy && (hover_ || dragging_ || dropHover_);
        const bool blink = !secret_ && !happy && !sleepy && std::fmod(t, kBlinkPeriod) / kBlinkPeriod > 0.93;

        // Swinging against the way it is dragged, and back.
        const float moved = static_cast<float>(place_.x - lastX_) / scale_;
        lastX_ = place_.x;
        const float swingTo = dragging_ ? std::clamp(-moved * 1.2f, -kSwingDegrees, kSwingDegrees) : 0.0f;
        swing_ += (swingTo - swing_) * 0.2f;

        auto bodyMove = D2D1::Matrix3x2F::Identity();
        auto ringMove = D2D1::Matrix3x2F::Identity();
        if (motion_) {
            const int hops = smallHop_ ? 1 : kHops;
            const float height = kHopHeight * (smallHop_ ? kSmallHop : 1.0f);
            const double hop = t - hopStart_;
            if (hop >= 0 && hop < kHopTime * hops) {
                const float p = static_cast<float>(std::fmod(hop, kHopTime) / kHopTime);
                float y = 0, sx = 1, sy = 1;
                if (p < 0.35f) {
                    const float k = Ease(p / 0.35f);
                    y = -height * k, sx = 1.03f - 0.06f * k, sy = 0.97f + 0.06f * k;
                } else if (p < 0.7f) {
                    const float k = Ease((p - 0.35f) / 0.35f);
                    y = -height * (1 - k), sx = 0.97f + 0.07f * k, sy = 1.03f - 0.07f * k;
                } else {
                    const float k = Ease((p - 0.7f) / 0.3f);
                    sx = 1.04f - 0.04f * k, sy = 0.96f + 0.04f * k;
                }
                bodyMove = D2D1::Matrix3x2F::Scale(sx, sy, D2D1::Point2F(kFootX, kFootY)) *
                           D2D1::Matrix3x2F::Translation(0, y);
            } else {
                // Asleep, it floats slower and lower, breathing.
                const double period = asleep ? kFloatPeriod * 1.8 : kFloatPeriod;
                const float lift = asleep ? kFloatHeight * 0.5f : kFloatHeight;
                const float rise = static_cast<float>((1 - std::cos(2 * kPi * t / period)) / 2);
                bodyMove = D2D1::Matrix3x2F::Translation(0, -lift * rise);
                if (listening) bodyMove = D2D1::Matrix3x2F::Scale(1.01f, 0.99f, D2D1::Point2F(kFootX, kFootY)) * bodyMove;
                if (asleep) {
                    bodyMove = D2D1::Matrix3x2F::Scale(1.0f + 0.015f * rise, 1.0f - 0.015f * rise, D2D1::Point2F(kFootX, kFootY)) *
                               bodyMove;
                }
                const float bob = static_cast<float>((1 - std::cos(2 * kPi * (t - 0.4) / period)) / 2);
                ringMove = D2D1::Matrix3x2F::Translation(-5 * bob, -9 * bob);
            }
            // A tilt now and then (to one side and back), and the swing.
            float tilt = swing_;
            if (fidget_ == Fidgets::Tilt) {
                const double p = std::min(1.0, (t - fidgetStart_) / kTiltTime);
                tilt += kTiltDegrees * tiltSide_ * static_cast<float>(std::sin(kPi * p));
            }
            if (tilt != 0.0f) bodyMove = D2D1::Matrix3x2F::Rotation(tilt, D2D1::Point2F(kFootX, kFootY)) * bodyMove;
        }
        const float picture = static_cast<float>(width_) / kViewSize;
        const auto view = D2D1::Matrix3x2F::Translation(-kViewLeft, -kViewLeft) *
                          D2D1::Matrix3x2F::Scale(picture, picture) *
                          D2D1::Matrix3x2F::Translation(0, static_cast<float>(height_ - width_));
        const auto face = bodyMove * view;

        const RECT bounds{0, 0, width_, height_};
        target_->BindDC(memory_, &bounds);
        target_->BeginDraw();
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        const float turn = rainbow_ ? static_cast<float>(std::fmod(t / kRainbowPeriod, 1.0) * 360.0) : 0.0f;
        // Rainbow (its own colors going round) over the mode's.
        EnsureBrushes(rainbow_ ? std::round(turn) : 0.0f, rainbow_ ? Shown::Auto : shown_);
        target_->SetTransform(face);
        target_->FillGeometry(body_.Get(), bodyBrush_.Get());
        target_->FillGeometry(body_.Get(), sheenBrush_.Get());
        target_->SetTransform(ringMove * face);
        target_->FillGeometry(ring_.Get(), ringBrush_.Get());
        if (secret_ || blink || (asleep && !happy)) {
            DrawEyes(shut_.Get(), true, face, 1.0f);
        } else if (happy) {
            DrawEyes(happy_.Get(), false, face, 1.0f);
        } else if (sleepy) {
            DrawEyes(half_.Get(), false, face, 1.0f);
        } else {
            DrawEyes(open_.Get(), false, face, listening ? kListeningEyes : 1.0f);
        }
        // Asleep: z's rising from the top right of its head, growing and
        // fading, in the small ring's color.
        if (asleep && motion_) {
            for (int k = 0; k < 3; ++k) {
                const double phase = std::fmod(t / kZPeriod + k / 3.0, 1.0);
                const float p = static_cast<float>(phase);
                const float alpha = p < 0.15f ? p / 0.15f : 1.0f - (p - 0.15f) / 0.85f;
                const float size = 0.55f + 0.6f * p;
                const float x = 690.0f + 80.0f * p + 12.0f * static_cast<float>(std::sin(2 * kPi * phase));
                const float y = 300.0f - 190.0f * p;
                zBrush_->SetOpacity(alpha);
                target_->SetTransform(D2D1::Matrix3x2F::Scale(size, size) * D2D1::Matrix3x2F::Translation(x, y) * view);
                target_->DrawGeometry(z_.Get(), zBrush_.Get(), kZPen / size, roundPen_.Get());
            }
        }
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            target_.Reset();
            bodyBrush_.Reset();
            ringBrush_.Reset();
            sheenBrush_.Reset();
            white_.Reset();
            zBrush_.Reset();
            return;
        }
        Show();
    }

    void Show() {
        POINT source{0, 0};
        SIZE size{width_, height_};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd_, nullptr, &place_, &size, memory_, &source, 0, &blend, ULW_ALPHA);
    }

    // The eyes toward the pointer (a glance, eased), and whether it is on
    // the body; looking left, then right while it looks around; down and
    // still while sleepy.
    void Follow(double t, bool sleepy) {
        POINT pointer;
        GetCursorPos(&pointer);
        const float cx = static_cast<float>(place_.x) + width_ / 2.0f;
        const float cy = static_cast<float>(place_.y + height_) - width_ / 2.0f;
        const float dx = static_cast<float>(pointer.x) - cx;
        const float dy = static_cast<float>(pointer.y) - cy;
        const float distance = std::max(std::hypot(dx, dy), 1.0f);
        hover_ = distance < width_ * 0.45f;
        const float reach = std::min(1.0f, distance / (240.0f * scale_)) * kLookReach;
        D2D1_POINT_2F aim{dx / distance * reach, dy / distance * reach * 0.8f};
        float ease = 0.25f;
        if (sleepy) {
            aim = {0.0f, kLookReach * 0.4f};
            ease = 0.08f;
        } else if (fidget_ == Fidgets::LookAround) {
            const double p = (t - fidgetStart_) / kLookAroundTime;
            aim = {(p < 0.4 ? -1.0f : p < 0.8 ? 1.0f : 0.0f) * kLookReach * kLookAround, -kLookReach * 0.3f};
            ease = 0.15f;
        }
        look_.x += (aim.x - look_.x) * ease;
        look_.y += (aim.y - look_.y) * ease;
    }

    // Now and then, left alone and awake, something of its own.
    void Fidget(double t, bool sleepy) {
        const double lengths[] = {0.0, kLookAroundTime, kTiltTime, kHopTime, kContentTime};
        if (fidget_ != Fidgets::None && t - fidgetStart_ > lengths[static_cast<int>(fidget_)]) fidget_ = Fidgets::None;
        if (nextFidget_ < 0) nextFidget_ = t + std::uniform_real_distribution<double>(fidgetEvery_.first, fidgetEvery_.second)(random_);
        const bool busy = sleepy || secret_ || hover_ || pressed_ || t < happyUntil_ || t - hopStart_ < kHopTime * kHops;
        if (!motion_ || fidget_ != Fidgets::None || busy || t < nextFidget_) return;
        nextFidget_ = t + std::uniform_real_distribution<double>(fidgetEvery_.first, fidgetEvery_.second)(random_);
        fidget_ = static_cast<Fidgets>(std::uniform_int_distribution<int>(1, 4)(random_));
        fidgetStart_ = t;
        if (fidget_ == Fidgets::Tilt) tiltSide_ = std::uniform_int_distribution<int>(0, 1)(random_) ? 1.0f : -1.0f;
        if (fidget_ == Fidgets::SmallHop) {
            hopStart_ = t;
            smallHop_ = true;
        }
        if (fidget_ == Fidgets::Content) happyUntil_ = t + kContentTime;
    }

    void Cheer() {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
        happyUntil_ = t + kHappyTime;
        hopStart_ = t;
        smallHop_ = false;
        fidget_ = Fidgets::None;
    }

    // --- settings, modes, full screen --------------------------------------

    void Check() {
        if (runtime_->SettingsGeneration() != settingsGeneration_) {
            settingsGeneration_ = runtime_->SettingsGeneration();
            tekito::userdata::UserSettings loaded;
            const auto before = std::tuple{settings_.companionLook, settings_.companionSize, settings_.uiLanguage};
            if (repository_->LoadSettings(loaded)) settings_ = loaded;
            ApplyForcedText();
            if (!settings_.desktopCompanion && !preview_) {
                DestroyWindow(hwnd_);
                return;
            }
            // Another look or size (or the names in another language): its
            // bottom right stays where it was.
            if (before != std::tuple{settings_.companionLook, settings_.companionSize, settings_.uiLanguage}) {
                const POINT corner{place_.x + width_, place_.y + height_};
                Resize(GetDpiForWindow(hwnd_));
                if (!KeepOnScreen({corner.x - width_, corner.y - height_})) MoveTo(DefaultPlace());
                SavePlace();
            }
        }
        dark_ = forcedDark_ >= 0 ? forcedDark_ == 1 : DarkApps();
        rainbow_ = settings_.rainbowAccent;
        // How long since any key or pointer was used (not which: Windows
        // keeps the time), for sleepy and asleep; it wakes with a hop.
        LASTINPUTINFO input{sizeof(input)};
        if (GetLastInputInfo(&input)) {
            idleMs_ = forcedIdleMs_ >= 0 ? static_cast<DWORD>(forcedIdleMs_) : GetTickCount() - input.dwTime;
            const bool drowsy = idleMs_ >= kSleepyMs;
            if (drowsy_ && !drowsy) Cheer();
            drowsy_ = drowsy;
        }
        if (Away()) {
            if (!hidden_) {
                hidden_ = true;
                frameTimer_ = false;
                KillTimer(hwnd_, kFrameTimer);
                ShowWindow(hwnd_, SW_HIDE);
            }
        } else if (hidden_ || !frameTimer_) {
            hidden_ = false;
            frameTimer_ = SetTimer(hwnd_, kFrameTimer, kFrameMilliseconds, nullptr) != 0;
            Draw();
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        }
    }

    // Out of sight: put away, a full-screen app in front, or (as Settings
    // has it) the app in front typing with another keyboard.
    bool Away() {
        if (!settings_.companionShown && !preview_) return true;
        if (ScreenBusy()) return true;
        return settings_.companionHideElsewhere && !preview_ && Elsewhere();
    }

    // Whether the app in front types with a keyboard other than TEKITO's:
    // TEKITO keeps the process it types in. The window the keys go to counts
    // too (another process's in WebView2 apps). Its own windows (its menu,
    // its notes) leave it as it was.
    bool Elsewhere() {
        const HWND front = GetForegroundWindow();
        DWORD process = 0;
        if (!front || !GetWindowThreadProcessId(front, &process)) return elsewhere_;
        if (process == GetCurrentProcessId()) return elsewhere_;
        const DWORD typing = runtime_->ActiveProcess();
        GUITHREADINFO info{sizeof(info)};
        DWORD focused = 0;
        if (GetGUIThreadInfo(0, &info) && info.hwndFocus) GetWindowThreadProcessId(info.hwndFocus, &focused);
        elsewhere_ = typing == 0 || (process != typing && focused != typing);
        return elsewhere_;
    }

    // The text look and language forced for a debug build's preview, kept
    // over settings read again.
    void ApplyForcedText() {
        if (forcedUi_ > 0) settings_.uiLanguage = forcedUi_;
        if (forcedText_ < 0) return;
        settings_.companionLook = 1;
        settings_.companionSize = forcedText_;
    }

    // A setting changed here, kept, and every app told.
    template <typename Change>
    void SaveSetting(const char* storedKey, Change change) {
        tekito::userdata::UserSettings current = settings_;
        change(current);
        const char* keys[] = {storedKey};
        if (!repository_->SaveSettingValues(current, keys)) return;
        change(settings_);
        runtime_->NotifySettingsChanged();
    }

    void CheckModes() {
        secret_ = runtime_->Secret() && !noSecret_;
        if (runtime_->ModeGeneration() != modeGeneration_) {
            modeGeneration_ = runtime_->ModeGeneration();
            Cheer();
        }
        UpdateShown();
        CheckCapsLock();
    }

    // Caps Lock turned on: said beside it, where letters come out in
    // capitals (not in Japanese mode typing kana whatever Caps Lock is).
    void CheckCapsLock() {
        const bool on = (GetKeyState(VK_CAPITAL) & 1) != 0;
        if (on == capsLock_) return;
        const bool first = !capsKnown_;
        capsLock_ = on;
        capsKnown_ = true;
        if (!on) {
            bubble_.Hide();
            return;
        }
        // Nothing to say where the mode types letters as if it were off.
        if (first || (shown_ == Shown::Japanese && settings_.japanese.ignoreCapsLock) ||
            (shown_ == Shown::Mixed && settings_.mix.ignoreCapsLock)) {
            return;
        }
        const bool japanese = tekito::userdata::UseJapaneseUi(settings_.uiLanguage);
        Say(japanese ? L"Caps Lock がオンです" : L"Caps Lock is on",
            japanese ? L"英字が大文字で入力されます" : L"Letters are typed in capitals");
    }

    // A word handed to it: what it reads and means, for a while.
    void LookUpAndSay(const std::wstring& text) {
        const bool japanese = tekito::userdata::UseJapaneseUi(settings_.uiLanguage);
        const auto found = tekito::companion::LookUp(text, japanese);
        if (found.title.empty()) {
            Say(japanese ? L"言葉が見つかりませんでした" : L"No word was found", L"", 3.0);
            return;
        }
        Cheer();
        Say(found.title, found.body, 10.0);
    }

    // A note beside it for a few seconds.
    void Say(const std::wstring& title, const std::wstring& body, double seconds = 4.0) {
        if (hidden_) return;
        RECT anchor{};
        GetWindowRect(hwnd_, &anchor);
        bubble_.Show(title, body, anchor, GetDpiForWindow(hwnd_), seconds);
    }

    // The mode of the keyboard the app in front types with: TEKITO's
    // Japanese keyboard's, its English keyboard's, or none (another
    // language's keyboard). Windows tells the language only: on the
    // Japanese keyboard it is taken to be TEKITO.
    void UpdateShown() {
        const HWND front = GetForegroundWindow();
        if (front == hwnd_) return;
        const DWORD thread = front ? GetWindowThreadProcessId(front, nullptr) : 0;
        const auto language = PRIMARYLANGID(LOWORD(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(thread))));
        profile_ = language == LANG_JAPANESE ? Profile::Japanese
                   : language == LANG_ENGLISH ? Profile::English
                                              : Profile::None;
        if (profile_ == Profile::None) {
            shown_ = Shown::Off;
            return;
        }
        const auto mode = profile_ == Profile::Japanese
                              ? tekito::userdata::AvailableMode(settings_, true, runtime_->JapaneseMode())
                              : runtime_->Mode();
        shown_ = mode == tekito::InputMode::Japanese ? Shown::Japanese
                 : mode == tekito::InputMode::Mixed  ? Shown::Mixed
                 : mode == tekito::InputMode::Direct ? Shown::Off
                                                     : Shown::Auto;
        if (forcedLook_ >= 0) shown_ = static_cast<Shown>(forcedLook_);
    }

    // A click: the next mode, as the switch key goes, kept as Settings keeps
    // it (the mode TEKITO starts in next time).
    void SwitchMode() {
        if (profile_ == Profile::None) return;
        const bool japanese = profile_ == Profile::Japanese;
        const auto current = japanese ? tekito::userdata::AvailableMode(settings_, true, runtime_->JapaneseMode())
                                      : runtime_->Mode();
        const auto layout = tekito::userdata::UsesJapaneseKeyboard(settings_.keyboardType) ? tekito::keys::Layout::Japanese
                                                                                         : tekito::keys::Layout::Us;
        SetModeTo(tekito::userdata::NextKeymapMode(settings_, tekito::userdata::KeymapFor(settings_, layout), japanese, current));
    }

    // `next` as the mode of the keyboard it shows, kept as Settings keeps it
    // (the mode TEKITO starts in next time).
    void SetModeTo(tekito::InputMode next) {
        if (profile_ == Profile::None) return;
        const bool japanese = profile_ == Profile::Japanese;
        tekito::userdata::UserSettings saved = settings_;
        bool wrote = false;
        if (japanese) {
            runtime_->SetJapaneseMode(next);
            saved.lastJapaneseProfileMode = next;
            if (!tekito::TypesJapanese(next)) saved.japaneseProfileEnglishMode = next;
            constexpr const char* kKeys[] = {"last_japanese_profile_mode", "japanese_profile_english_mode"};
            wrote = repository_->SaveSettingValues(saved, kKeys);
        } else {
            runtime_->SetMode(next);
            saved.lastInputMode = next;
            constexpr const char* kKeys[] = {"last_input_mode"};
            wrote = repository_->SaveSettingValues(saved, kKeys);
        }
        if (wrote) {
            settings_ = saved;
            ApplyForcedText();
            runtime_->NotifySettingsChanged();
        }
        UpdateShown();
    }

    // Settings, opened at `page` when there is one (TEKITO.exe --page).
    static void OpenSettings(const wchar_t* page = nullptr) {
        std::wstring command = L"\"" + AppPath() + L"\"";
        if (page) command += std::wstring(L" --page ") + page;
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }

    // Right-click: the modes of the keyboard it shows, secret mode, adding a
    // word, reporting a wrong conversion, Settings, keeping it in place, and
    // putting it away.
    void ShowMenu() {
        const bool japanese = tekito::userdata::UseJapaneseUi(settings_.uiLanguage);
        HMENU menu = CreatePopupMenu();
        if (profile_ != Profile::None) {
            using tekito::InputMode;
            const bool japaneseKeyboard = profile_ == Profile::Japanese;
            const auto current = japaneseKeyboard
                                     ? tekito::userdata::AvailableMode(settings_, true, runtime_->JapaneseMode())
                                     : runtime_->Mode();
            const std::pair<InputMode, const wchar_t*> modes[] = {
                {InputMode::Japanese, japanese ? L"日本語" : L"Japanese"},
                {InputMode::Mixed, japanese ? L"まぜ打ち" : L"Mix"},
                {InputMode::Convert, japanese ? L"英語" : L"Auto"},
                {InputMode::Direct, japanese ? L"ダイレクト" : L"Direct"},
            };
            for (const auto& [mode, name] : modes) {
                // Japanese and Mix only where they are modes.
                if (tekito::TypesJapanese(mode) &&
                    (!japaneseKeyboard || tekito::userdata::AvailableMode(settings_, true, mode) != mode)) {
                    continue;
                }
                AppendMenuW(menu, MF_STRING | (mode == current ? MF_CHECKED : 0), kMenuMode + static_cast<UINT>(mode), name);
            }
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(menu, MF_STRING | (runtime_->Secret() ? MF_CHECKED : 0), kMenuSecret,
                    japanese ? L"シークレットモード" : L"Secret mode");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuLookUp, japanese ? L"コピーした言葉を調べる" : L"Look up the copied word");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuWords, japanese ? L"単語を登録する" : L"Add a word");
        AppendMenuW(menu, MF_STRING, kMenuReport, japanese ? L"誤変換を報告する" : L"Report a wrong conversion");
        AppendMenuW(menu, MF_STRING, kMenuSettings, japanese ? L"設定を開く" : L"Open Settings");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (settings_.companionLocked ? MF_CHECKED : 0), kMenuLock,
                    japanese ? L"位置を固定" : L"Keep in place");
        AppendMenuW(menu, MF_STRING, kMenuHide, japanese ? L"コンパニオンを非表示にする" : L"Hide the companion");
        POINT at;
        GetCursorPos(&at);
        SetForegroundWindow(hwnd_);
        const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, hwnd_, nullptr);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        DestroyMenu(menu);
        if (chosen >= kMenuMode && chosen < kMenuMode + 8) {
            SetModeTo(static_cast<tekito::InputMode>(chosen - kMenuMode));
        } else if (chosen == kMenuSecret) {
            // As the language bar's menu does: for this session only.
            runtime_->SetSecret(!runtime_->Secret());
        } else if (chosen == kMenuLookUp) {
            const auto text = ClipboardText(hwnd_);
            if (text && !text->empty()) {
                LookUpAndSay(*text);
            } else {
                Say(japanese ? L"コピーした言葉はありません" : L"Nothing is copied", L"", 3.0);
            }
        } else if (chosen == kMenuWords) {
            OpenSettings(L"dictionary");
        } else if (chosen == kMenuReport) {
            OpenSettings(L"about");
        } else if (chosen == kMenuSettings) {
            OpenSettings();
        } else if (chosen == kMenuLock) {
            SaveSetting("desktop_companion_locked",
                        [](tekito::userdata::UserSettings& s) { s.companionLocked = !s.companionLocked; });
        } else if (chosen == kMenuHide) {
            // Put away for now, the setting left on: the taskbar mode
            // button's menu shows it again.
            Say(japanese ? L"タスクバーのモードメニューから再表示できます" : L"Show it again from the taskbar mode menu", L"", 5.0);
            SaveSetting("desktop_companion_shown", [](tekito::userdata::UserSettings& s) { s.companionShown = false; });
            Check();
        }
    }

    // --- where it is -------------------------------------------------------

    void MoveTo(POINT at) {
        place_ = at;
        SetWindowPos(hwnd_, nullptr, place_.x, place_.y, width_, height_, SWP_NOZORDER | SWP_NOACTIVATE);
        Show();
    }

    // Whether `at` keeps it on a screen; moves it there if so.
    bool KeepOnScreen(POINT at) {
        const RECT rect{at.x, at.y, at.x + width_, at.y + height_};
        if (!MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) return false;
        MoveTo(at);
        return true;
    }

    // The bottom right of the main screen, above the taskbar.
    POINT DefaultPlace() const {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int gap = static_cast<int>(std::lround(kCornerGap * scale_));
        return {work.right - width_ - gap, work.bottom - height_ - gap};
    }

    POINT SavedPlace() {
        saved_ = {LONG_MIN, LONG_MIN};
        DWORD x = 0, y = 0, size = sizeof(DWORD);
        if (RegGetValueW(HKEY_CURRENT_USER, kPlaceKey, L"Left", RRF_RT_REG_DWORD, nullptr, &x, &size) == ERROR_SUCCESS &&
            (size = sizeof(DWORD), RegGetValueW(HKEY_CURRENT_USER, kPlaceKey, L"Top", RRF_RT_REG_DWORD, nullptr, &y,
                                                &size) == ERROR_SUCCESS)) {
            saved_ = {static_cast<LONG>(static_cast<int>(x)), static_cast<LONG>(static_cast<int>(y))};
        }
        return saved_.x == LONG_MIN ? POINT{0, 0} : saved_;
    }

    void SavePlace() const {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kPlaceKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
            return;
        }
        const DWORD x = static_cast<DWORD>(place_.x);
        const DWORD y = static_cast<DWORD>(place_.y);
        RegSetValueExW(key, L"Left", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&x), sizeof(x));
        RegSetValueExW(key, L"Top", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&y), sizeof(y));
        RegCloseKey(key);
    }

    HINSTANCE instance_{nullptr};
    HWND hwnd_{nullptr};
    std::unique_ptr<tekito::userdata::IUserDataRepository> repository_;
    std::unique_ptr<tekito::userdata::RuntimeModeState> runtime_;
    tekito::userdata::UserSettings settings_;
    std::uint32_t modeGeneration_{0};
    std::uint32_t settingsGeneration_{0};

    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> dwrite_;
    // The text look's fonts and measures (SizeText), and what it last drew.
    ComPtr<IDWriteTextFormat> labelFormat_;
    ComPtr<IDWriteTextFormat> markFormat_;
    float markWidth_{0.0f};
    float padding_{0.0f};
    std::wstring drawn_;
    bool dark_{false};
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1PathGeometry> body_;
    ComPtr<ID2D1PathGeometry> ring_;
    ComPtr<ID2D1PathGeometry> open_;
    ComPtr<ID2D1PathGeometry> happy_;
    ComPtr<ID2D1PathGeometry> half_;
    ComPtr<ID2D1PathGeometry> shut_;
    ComPtr<ID2D1PathGeometry> z_;
    ComPtr<ID2D1StrokeStyle> roundPen_;
    ComPtr<ID2D1LinearGradientBrush> bodyBrush_;
    ComPtr<ID2D1LinearGradientBrush> ringBrush_;
    ComPtr<ID2D1RadialGradientBrush> sheenBrush_;
    ComPtr<ID2D1SolidColorBrush> white_;
    ComPtr<ID2D1SolidColorBrush> zBrush_;
    D2D1_RECT_F bodyBox_{};
    float brushHue_{-1.0f};
    Shown brushLook_{Shown::Auto};
    // Whose mode it shows (UpdateShown), and which.
    enum class Profile { Japanese, English, None };
    Profile profile_{Profile::None};
    Shown shown_{Shown::Auto};

    HDC memory_{nullptr};
    HBITMAP bitmap_{nullptr};
    HGDIOBJ previous_{nullptr};
    float scale_{1.0f};
    int width_{0};
    int height_{0};
    POINT place_{};
    POINT saved_{};

    std::chrono::steady_clock::time_point started_{};
    double happyUntil_{-1.0};
    double hopStart_{-100.0};
    D2D1_POINT_2F look_{};
    // What it does of its own now (Fidget), and when it does the next.
    enum class Fidgets { None, LookAround, Tilt, SmallHop, Content };
    Fidgets fidget_{Fidgets::None};
    double fidgetStart_{0.0};
    double nextFidget_{-1.0};
    std::pair<double, double> fidgetEvery_{kFidgetMin, kFidgetMax};
    float tiltSide_{1.0f};
    bool smallHop_{false};
    std::mt19937 random_{static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
    DWORD idleMs_{0};
    int forcedIdleMs_{-1};
    int forcedLook_{-1};
    int forcedText_{-1};
    int forcedUi_{0};
    int forcedDark_{-1};
    bool noSecret_{false};
    bool drowsy_{false};
    float swing_{0.0f};
    LONG lastX_{0};
    bool preview_{false};
    bool motion_{true};
    bool rainbow_{false};
    bool secret_{false};
    bool hover_{false};
    bool hidden_{false};
    // The app in front typed with another keyboard when last known.
    bool elsewhere_{false};
    bool frameTimer_{false};
    bool pressed_{false};
    bool dragging_{false};
    POINT pressedAt_{};
    POINT pressedPlace_{};
    tekito::companion::Bubble bubble_;
    TextDrop* drop_{nullptr};
    bool dropHover_{false};
    bool capsLock_{false};
    bool capsKnown_{false};
};

}  // namespace

std::optional<int> RunCompanionFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    bool companion = false;
    for (int i = 1; arguments && i < count; ++i) companion = companion || std::wstring_view(arguments[i]) == L"--companion";
    if (arguments) LocalFree(arguments);
    if (!companion) return std::nullopt;

    HANDLE single = CreateMutexW(nullptr, TRUE, kSingleInstance);
    if (!single || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (single) CloseHandle(single);
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Words dropped on it come by OLE drag and drop.
    const bool ole = SUCCEEDED(OleInitialize(nullptr));
    int result = 0;
    {
        Companion companionWindow;
        // Not created when the setting is off (left in Windows' startup list).
        if (companionWindow.Create(GetModuleHandleW(nullptr))) result = companionWindow.Run();
    }
    if (ole) OleUninitialize();
    ReleaseMutex(single);
    CloseHandle(single);
    return result;
}

void StartCompanion() {
    if (FindWindowW(kWindowClass, nullptr)) return;
    std::wstring command = L"\"" + AppPath() + L"\" --companion";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

void SetCompanionAtStartup(bool on) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (on) {
        const std::wstring command = L"\"" + AppPath() + L"\" --companion";
        RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                       static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
}
