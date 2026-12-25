#include "apps/tekito-settings/QuickRegister.h"

#include "Japanese/Dictionary/JapaneseUserDictionary.h"
#include "Settings/UserSettings.h"
#include "UserData/RuntimeModeState.h"
#include "UserData/UiLanguage.h"
#include "UserData/UserDataRepository.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace tekito::settings {
namespace {

constexpr wchar_t kClassName[] = L"TekitoQuickRegister";
constexpr int kIdSurface = 101;
constexpr int kIdReading = 102;
constexpr int kIdKind = 103;
constexpr int kIdAction = 104;
constexpr int kIdError = 105;
constexpr int kIdSave = IDOK;
constexpr int kIdCancel = IDCANCEL;

bool AppsUseDarkTheme() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return status == ERROR_SUCCESS && value == 0;
}

struct KindOption {
    tekito::japanese::UserWordKind kind;
    const wchar_t* ja;
    const wchar_t* en;
};

constexpr std::array<KindOption, 10> kKinds{{
    {tekito::japanese::UserWordKind::Noun, L"名詞", L"Noun"},
    {tekito::japanese::UserWordKind::ProperNoun, L"固有名詞", L"Proper noun"},
    {tekito::japanese::UserWordKind::Person, L"人名", L"Person"},
    {tekito::japanese::UserWordKind::Surname, L"姓", L"Surname"},
    {tekito::japanese::UserWordKind::GivenName, L"名", L"Given name"},
    {tekito::japanese::UserWordKind::Place, L"地名", L"Place"},
    {tekito::japanese::UserWordKind::Organization, L"組織・会社", L"Organization"},
    {tekito::japanese::UserWordKind::SuruNoun, L"サ変名詞", L"Suru noun"},
    {tekito::japanese::UserWordKind::Symbol, L"記号・顔文字", L"Symbol / Emoticon"},
    {tekito::japanese::UserWordKind::Interjection, L"感動詞・あいさつ", L"Interjection"},
}};

struct ActionOption {
    tekito::japanese::UserWordAction action;
    const wchar_t* ja;
    const wchar_t* en;
};

constexpr std::array<ActionOption, 4> kActions{{
    {tekito::japanese::UserWordAction::First, L"優先して出す", L"First choice"},
    {tekito::japanese::UserWordAction::Auto, L"文脈で使い分ける", L"Decide by context"},
    {tekito::japanese::UserWordAction::Suggest, L"候補に出す", L"Suggest in list"},
    {tekito::japanese::UserWordAction::Suppress, L"候補に出さない", L"Hide from list"},
}};

std::wstring Trim(std::wstring_view text) {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' || text.front() == L'\r' || text.front() == L'\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n')) {
        text.remove_suffix(1);
    }
    return std::wstring(text);
}

std::wstring GetControlText(HWND control) {
    const int len = GetWindowTextLengthW(control);
    if (len <= 0) return {};
    std::wstring text(static_cast<std::size_t>(len), L'\0');
    GetWindowTextW(control, text.data(), len + 1);
    return text;
}

class QuickRegisterDialog final {
public:
    QuickRegisterDialog(HINSTANCE instance, std::wstring initialWord, bool japaneseUi)
        : instance_(instance), initialWord_(std::move(initialWord)), japaneseUi_(japaneseUi) {}

    int Run() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &QuickRegisterDialog::WndProc;
        wc.hInstance = instance_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        dark_ = AppsUseDarkTheme();
        bgBrush_ = CreateSolidBrush(dark_ ? RGB(32, 32, 32) : RGB(249, 249, 249));
        editBrush_ = CreateSolidBrush(dark_ ? RGB(45, 45, 45) : RGB(255, 255, 255));

        const UINT dpi = GetDpiForSystem();
        auto scale = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
        const int width = scale(390);
        const int height = scale(286);

        POINT cursor{};
        GetCursorPos(&cursor);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi)) {
            x = std::clamp(static_cast<int>(cursor.x) - width / 2, static_cast<int>(mi.rcWork.left) + scale(16),
                           static_cast<int>(mi.rcWork.right) - width - scale(16));
            y = std::clamp(static_cast<int>(cursor.y) - height / 2, static_cast<int>(mi.rcWork.top) + scale(16),
                           static_cast<int>(mi.rcWork.bottom) - height - scale(16));
        }

        const wchar_t* title = japaneseUi_ ? L"TEKITO 単語登録" : L"TEKITO Quick Register";
        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_DLGMODALFRAME, kClassName, title,
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, x, y, width, height, nullptr, nullptr, instance_, this);
        if (!hwnd_) return 1;

        const BOOL darkAttr = dark_ ? TRUE : FALSE;
        (void)DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkAttr, sizeof(darkAttr));
        const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
        (void)DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

        ShowWindow(hwnd_, SW_SHOWNORMAL);
        SetForegroundWindow(hwnd_);
        SetFocus(initialWord_.empty() ? surfaceEdit_ : readingEdit_);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                DestroyWindow(hwnd_);
                continue;
            }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
                // Allow ComboBox dropdown to close on Enter without submitting.
                if (msg.hwnd == kindCombo_ && SendMessageW(kindCombo_, CB_GETDROPPEDSTATE, 0, 0)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                    continue;
                }
                if (msg.hwnd == actionCombo_ && SendMessageW(actionCombo_, CB_GETDROPPEDSTATE, 0, 0)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                    continue;
                }
                if (Save()) DestroyWindow(hwnd_);
                continue;
            }
            if (!IsDialogMessageW(hwnd_, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (font_) DeleteObject(font_);
        if (bgBrush_) DeleteObject(bgBrush_);
        if (editBrush_) DeleteObject(editBrush_);
        return saved_ ? 0 : 1;
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        QuickRegisterDialog* self = reinterpret_cast<QuickRegisterDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<QuickRegisterDialog*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        }
        return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_CREATE:
            BuildControls();
            return 0;
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, bgBrush_);
            return 1;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            SetBkMode(hdc, TRANSPARENT);
            if (ctrl == errorLabel_) {
                SetTextColor(hdc, dark_ ? RGB(255, 138, 128) : RGB(196, 43, 28));
            } else {
                SetTextColor(hdc, dark_ ? RGB(240, 240, 240) : RGB(32, 32, 32));
            }
            return reinterpret_cast<LRESULT>(bgBrush_);
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, dark_ ? RGB(245, 245, 245) : RGB(24, 24, 24));
            SetBkColor(hdc, dark_ ? RGB(45, 45, 45) : RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(editBrush_);
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == kIdSave && HIWORD(wParam) == BN_CLICKED) {
                if (Save()) DestroyWindow(hwnd_);
                return 0;
            }
            if (LOWORD(wParam) == kIdCancel && HIWORD(wParam) == BN_CLICKED) {
                DestroyWindow(hwnd_);
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    void BuildControls() {
        const UINT dpi = GetDpiForWindow(hwnd_);
        auto s = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
        font_ = CreateFontW(-s(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");

        RECT client{};
        GetClientRect(hwnd_, &client);
        const int pad = s(18);
        const int labelW = s(76);
        const int inputX = pad + labelW + s(8);
        const int inputW = (client.right - client.left) - inputX - pad;
        const int rowH = s(28);
        const int gap = s(12);
        int y = pad;

        const auto addLabel = [&](const wchar_t* text, int rowY) {
            HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                       pad, rowY, labelW, rowH, hwnd_, nullptr, instance_, nullptr);
            SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            return lbl;
        };

        addLabel(japaneseUi_ ? L"単語" : L"Word", y);
        surfaceEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initialWord_.c_str(),
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                       inputX, y, inputW, rowH, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSurface)),
                                       instance_, nullptr);
        SendMessageW(surfaceEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        y += rowH + gap;

        addLabel(japaneseUi_ ? L"読み" : L"Reading", y);
        readingEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                       inputX, y, inputW, rowH, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdReading)),
                                       instance_, nullptr);
        SendMessageW(readingEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        y += rowH + gap;

        addLabel(japaneseUi_ ? L"品詞" : L"Kind", y);
        kindCombo_ = CreateWindowExW(0, L"COMBOBOX", L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                     inputX, y, inputW, s(220), hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdKind)),
                                     instance_, nullptr);
        SendMessageW(kindCombo_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        for (const auto& opt : kKinds) {
            SendMessageW(kindCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(japaneseUi_ ? opt.ja : opt.en));
        }
        SendMessageW(kindCombo_, CB_SETCURSEL, 0, 0);
        y += rowH + gap;

        addLabel(japaneseUi_ ? L"扱い" : L"Action", y);
        actionCombo_ = CreateWindowExW(0, L"COMBOBOX", L"",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                       inputX, y, inputW, s(140), hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAction)),
                                       instance_, nullptr);
        SendMessageW(actionCombo_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        for (const auto& opt : kActions) {
            SendMessageW(actionCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(japaneseUi_ ? opt.ja : opt.en));
        }
        SendMessageW(actionCombo_, CB_SETCURSEL, 0, 0);
        y += rowH + s(10);

        errorLabel_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                      pad, y, (client.right - client.left) - pad * 2, s(22), hwnd_,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdError)), instance_, nullptr);
        SendMessageW(errorLabel_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        y += s(26);

        const int btnW = s(96);
        const int btnH = s(30);
        const int right = (client.right - client.left) - pad;
        HWND cancelBtn = CreateWindowExW(0, L"BUTTON", japaneseUi_ ? L"キャンセル" : L"Cancel",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                         right - btnW, y, btnW, btnH, hwnd_,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCancel)), instance_, nullptr);
        SendMessageW(cancelBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        HWND saveBtn = CreateWindowExW(0, L"BUTTON", japaneseUi_ ? L"登録" : L"Save",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                       right - btnW * 2 - s(8), y, btnW, btnH, hwnd_,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSave)), instance_, nullptr);
        SendMessageW(saveBtn, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }

    bool Save() {
        const std::wstring surface = Trim(GetControlText(surfaceEdit_));
        const std::wstring rawReading = Trim(GetControlText(readingEdit_));
        if (surface.empty()) {
            SetWindowTextW(errorLabel_, japaneseUi_ ? L"単語を入力してください。" : L"Enter a word to register.");
            SetFocus(surfaceEdit_);
            return false;
        }
        const auto reading = tekito::japanese::NormalizeUserReading(rawReading);
        if (!reading) {
            SetWindowTextW(errorLabel_,
                           japaneseUi_ ? L"読みはひらがな・英数字・記号で入力できます。"
                                       : L"Reading accepts hiragana, digits, or ASCII symbols.");
            SetFocus(readingEdit_);
            return false;
        }
        const int kindIdx = static_cast<int>(SendMessageW(kindCombo_, CB_GETCURSEL, 0, 0));
        const int actionIdx = static_cast<int>(SendMessageW(actionCombo_, CB_GETCURSEL, 0, 0));
        const auto kind = (kindIdx >= 0 && static_cast<std::size_t>(kindIdx) < kKinds.size())
                              ? kKinds[static_cast<std::size_t>(kindIdx)].kind
                              : tekito::japanese::UserWordKind::Noun;
        const auto action = (actionIdx >= 0 && static_cast<std::size_t>(actionIdx) < kActions.size())
                                ? kActions[static_cast<std::size_t>(actionIdx)].action
                                : tekito::japanese::UserWordAction::First;

        const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
        if (!repository || !repository->Open()) {
            SetWindowTextW(errorLabel_, japaneseUi_ ? L"ユーザー辞書を開けませんでした。" : L"Could not open user dictionary.");
            return false;
        }
        std::vector<tekito::japanese::UserWord> words;
        if (!repository->LoadJapaneseUserWords(words)) {
            SetWindowTextW(errorLabel_, japaneseUi_ ? L"ユーザー辞書を読み込めませんでした。" : L"Could not read user dictionary.");
            return false;
        }
        std::erase_if(words, [&](const tekito::japanese::UserWord& w) {
            return w.reading == *reading && w.surface == surface;
        });
        words.push_back({*reading, surface, kind, action});
        if (!repository->SaveJapaneseUserWords(words)) {
            SetWindowTextW(errorLabel_, japaneseUi_ ? L"単語を保存できませんでした。" : L"Could not save word.");
            return false;
        }
        tekito::userdata::RuntimeModeState runtime(tekito::InputMode::Direct);
        runtime.NotifyDictionaryChanged();
        saved_ = true;
        return true;
    }

    HINSTANCE instance_{nullptr};
    std::wstring initialWord_;
    bool japaneseUi_{true};
    bool dark_{false};
    bool saved_{false};
    HWND hwnd_{nullptr};
    HWND surfaceEdit_{nullptr};
    HWND readingEdit_{nullptr};
    HWND kindCombo_{nullptr};
    HWND actionCombo_{nullptr};
    HWND errorLabel_{nullptr};
    HFONT font_{nullptr};
    HBRUSH bgBrush_{nullptr};
    HBRUSH editBrush_{nullptr};
};

}  // namespace

std::optional<int> RunQuickRegisterFromCommandLine(HINSTANCE instance) {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    bool found = false;
    std::wstring initialWord;
    for (int i = 1; arguments && i < count; ++i) {
        if (std::wstring_view(arguments[i]) == L"--register") {
            found = true;
            if (i + 1 < count) initialWord = Trim(arguments[i + 1]);
            break;
        }
    }
    if (arguments) LocalFree(arguments);
    if (!found) return std::nullopt;

    bool japaneseUi = true;
    if (const auto repository = tekito::userdata::CreateDefaultUserDataRepository();
        repository && repository->Open()) {
        tekito::userdata::UserSettings settings;
        if (repository->LoadSettings(settings)) {
            japaneseUi = tekito::userdata::UseJapaneseUi(settings.uiLanguage);
        }
    }
    QuickRegisterDialog dialog(instance, std::move(initialWord), japaneseUi);
    return dialog.Run();
}

}  // namespace tekito::settings
