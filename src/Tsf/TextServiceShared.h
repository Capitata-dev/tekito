#pragma once

// Helpers the text service's files share (TextService.cpp and the
// TextService*.cpp files); private to them.

#include "Tsf/TextService.h"
#include "Japanese/Composition/JapaneseData.h"
#include "Tsf/ComPtr.h"
#include "Tsf/Compartments.h"
#include "Tsf/DisplayAttributes.h"
#include "Tsf/Diagnostics.h"
#include "Tsf/JapaneseKeyPress.h"
#include "Tsf/Globals.h"
#include "Tsf/TekitoGuids.h"
#include "UserData/KeyboardLayout.h"
#include "UserData/UiLanguage.h"
#include "assets/tekito_resource.h"
#include <inputscope.h>
#include <algorithm>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <shellapi.h>
#include <filesystem>
#include <iterator>
#include <new>
#include <utility>
#include <oleauto.h>
#include <vector>

namespace tekito::tsf {

constexpr GUID kGuidPropInputScope = {0x1713dd5a,
                                      0x68e7,
                                      0x4a5b,
                                      {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

// Standard TSF text-store attributes (tsattrs.h) for vertical writing.
constexpr GUID kGuidAttrTextVerticalWriting = {0x6bba8195,
                                               0x046f,
                                               0x4ea9,
                                               {0xb3, 0x11, 0x97, 0xfd, 0x66, 0xc4, 0x27, 0x4b}};
constexpr GUID kGuidAttrTextOrientation = {0x6bab707f,
                                           0x8785,
                                           0x4c39,
                                           {0x8b, 0x52, 0x96, 0xf8, 0x78, 0x30, 0x3f, 0xfb}};
constexpr GUID kGuidAttrFontFaceName = {0xb536aeb6,
                                        0x053b,
                                        0x4eb8,
                                        {0xb6, 0x5a, 0x50, 0xda, 0x1e, 0x81, 0xe7, 0x2e}};

// Security-sensitive fields (passwords and PINs) where every mode stays off.
inline bool IsPasswordOrPinInputScope(InputScope scope) {
    switch (scope) {
    case IS_PASSWORD:
    case IS_NUMERIC_PASSWORD:
    case IS_NUMERIC_PIN:
    case IS_ALPHANUMERIC_PIN:
    case IS_ALPHANUMERIC_PIN_SET:
        return true;
    default:
        return false;
    }
}

// Numeric, date/time, phone, and machine-syntax fields where Japanese kana
// conversion stays off so half-width digits and ASCII pass straight through.
inline bool IsJapanesePassThroughInputScope(InputScope scope) {
    if (IsPasswordOrPinInputScope(scope)) return true;
    switch (scope) {
    case IS_DIGITS:
    case IS_NUMBER:
    case IS_NUMBER_FULLWIDTH:
    case IS_TELEPHONE_FULLTELEPHONENUMBER:
    case IS_TELEPHONE_COUNTRYCODE:
    case IS_TELEPHONE_AREACODE:
    case IS_TELEPHONE_LOCALNUMBER:
    case IS_CURRENCY_AMOUNTANDSYMBOL:
    case IS_CURRENCY_AMOUNT:
    case IS_DATE_FULLDATE:
    case IS_DATE_MONTH:
    case IS_DATE_DAY:
    case IS_DATE_YEAR:
    case IS_TIME_FULLTIME:
    case IS_TIME_HOUR:
    case IS_TIME_MINORSEC:
    case IS_REGULAREXPRESSION:
    case IS_SRGS:
    case IS_XML:
    case IS_ALPHANUMERIC_HALFWIDTH:
        return true;
    default:
        return false;
    }
}

inline std::wstring ReadRangeText(ITfRange* range, TfEditCookie editCookie) {
    if (!range) return {};
    constexpr std::size_t kMaxChars = 512;
    std::wstring text;
    ComPtr<ITfRange> cursor;
    if (SUCCEEDED(range->Clone(cursor.Put())) && cursor) {
        wchar_t buffer[256]{};
        while (text.size() < kMaxChars) {
            const ULONG want =
                static_cast<ULONG>(std::min<std::size_t>(std::size(buffer), kMaxChars - text.size()));
            ULONG length = 0;
            if (FAILED(cursor->GetText(editCookie, TF_TF_MOVESTART, buffer, want, &length)) || length == 0) break;
            text.append(buffer, std::min(length, want));
        }
    } else {
        wchar_t buffer[kMaxChars]{};
        ULONG length = 0;
        if (FAILED(range->GetText(editCookie, 0, buffer, static_cast<ULONG>(std::size(buffer)), &length))) return {};
        text.assign(buffer, std::min<ULONG>(length, static_cast<ULONG>(std::size(buffer))));
    }
    // Browsers keep a space typed last as a no-break space; it is a space here.
    std::replace(text.begin(), text.end(), L'\x00A0', L' ');
    return text;
}

// Returns whether the text before the composition was read: nothing read
// is the start of the document only when the range could not move back.
inline bool ReadCompositionContext(ITfComposition* composition, TfEditCookie editCookie,
                            std::wstring& preceding, std::wstring& following) {
    if (!composition) return false;
    ComPtr<ITfRange> compositionRange;
    if (FAILED(composition->GetRange(compositionRange.Put()))) return false;

    bool read = false;
    ComPtr<ITfRange> before;
    if (SUCCEEDED(compositionRange->Clone(before.Put())) &&
        SUCCEEDED(before->Collapse(editCookie, TF_ANCHOR_START))) {
        LONG moved = 0;
        if (SUCCEEDED(before->ShiftStart(editCookie, -128, &moved, nullptr))) {
            preceding = ReadRangeText(before.Get(), editCookie);
            read = moved == 0 || !preceding.empty();
        }
    }

    ComPtr<ITfRange> after;
    if (SUCCEEDED(compositionRange->Clone(after.Put())) &&
        SUCCEEDED(after->Collapse(editCookie, TF_ANCHOR_END))) {
        LONG moved = 0;
        if (SUCCEEDED(after->ShiftEnd(editCookie, 128, &moved, nullptr))) {
            following = ReadRangeText(after.Get(), editCookie);
        }
    }
    return read;
}

// `read`: whether the text could be read (the document's start counts as
// read; an app that gives no text does not).
inline std::wstring ReadSelectionContext(ITfContext* context, TfEditCookie editCookie, bool* read = nullptr) {
    if (read) *read = false;
    if (!context) return {};
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection,
                                     &fetched)) || fetched != 1 || !selection.range) {
        return {};
    }
    ComPtr<ITfRange> range;
    range.Attach(selection.range);
    if (FAILED(range->Collapse(editCookie, TF_ANCHOR_START))) return {};
    LONG moved = 0;
    if (FAILED(range->ShiftStart(editCookie, -256, &moved, nullptr))) return {};
    std::wstring text = ReadRangeText(range.Get(), editCookie);
    if (read) *read = moved == 0 || !text.empty();
    return text;
}

inline HRESULT ReplaceTrailingWhitespaceAtSelection(ITfContext* context, TfEditCookie editCookie,
                                             std::size_t whitespaceCount,
                                             const std::wstring& text) {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection,
                                     &fetched)) || fetched != 1 || !selection.range) {
        return E_FAIL;
    }
    ComPtr<ITfRange> range;
    range.Attach(selection.range);
    HRESULT hr = range->Collapse(editCookie, TF_ANCHOR_START);
    if (FAILED(hr)) return hr;
    LONG moved = 0;
    hr = range->ShiftStart(editCookie, -static_cast<LONG>(whitespaceCount), &moved, nullptr);
    if (FAILED(hr) || moved != -static_cast<LONG>(whitespaceCount)) return E_FAIL;
    hr = range->SetText(editCookie, 0, text.c_str(), static_cast<LONG>(text.size()));
    if (FAILED(hr)) return hr;
    hr = range->Collapse(editCookie, TF_ANCHOR_END);
    if (FAILED(hr)) return hr;
    TF_SELECTION next{};
    next.range = range.Get();
    next.style.ase = TF_AE_END;
    next.style.fInterimChar = FALSE;
    return context->SetSelection(editCookie, 1, &next);
}

// The input scopes the application gives the field at the selection.
inline std::vector<InputScope> ContextInputScopes(ITfContext* context, TfEditCookie editCookie) {
    if (!context) return {};

    ComPtr<ITfReadOnlyProperty> property;
    if (FAILED(context->GetAppProperty(kGuidPropInputScope, property.Put()))) return {};

    TF_SELECTION selection{};
    ULONG fetched = 0;
    ComPtr<ITfRange> range;
    if (SUCCEEDED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) &&
        fetched == 1 && selection.range) {
        range.Attach(selection.range);
    }

    VARIANT value{};
    VariantInit(&value);
    HRESULT hr = property->GetValue(editCookie, range.Get(), &value);
    if (FAILED(hr) || value.vt != VT_UNKNOWN || !value.punkVal) {
        VariantClear(&value);
        return {};
    }

    ComPtr<ITfInputScope> inputScope;
    hr = value.punkVal->QueryInterface(IID_PPV_ARGS(inputScope.Put()));
    VariantClear(&value);
    if (FAILED(hr)) return {};

    InputScope* scopes = nullptr;
    UINT count = 0;
    hr = inputScope->GetInputScopes(&scopes, &count);
    if (FAILED(hr)) return {};
    std::vector<InputScope> out(scopes, scopes + count);
    CoTaskMemFree(scopes);
    return out;
}

// A private window (a browser's InPrivate or incognito one marks its fields
// IS_PRIVATE): typed in as anywhere, but nothing is learned.
inline bool ContextIsPrivate(ITfContext* context, TfEditCookie editCookie) {
    const auto scopes = ContextInputScopes(context, editCookie);
    return std::find(scopes.begin(), scopes.end(), IS_PRIVATE) != scopes.end();
}

// English Auto does not switch behavior by email/URL field type: only
// password and PIN fields (plus app-disabled compartments) pass through.
inline bool ContextHasPassThroughInputScope(ITfContext* context, TfEditCookie editCookie) {
    const auto scopes = ContextInputScopes(context, editCookie);
    return std::any_of(scopes.begin(), scopes.end(), IsPasswordOrPinInputScope);
}

inline bool ContextHasJapanesePassThroughInputScope(ITfContext* context, TfEditCookie editCookie) {
    const auto scopes = ContextInputScopes(context, editCookie);
    return std::any_of(scopes.begin(), scopes.end(), IsJapanesePassThroughInputScope);
}

// A field for katakana (a furigana field) types katakana.
inline std::optional<japanese::KanaForm> FieldKanaForm(ITfContext* context, TfEditCookie editCookie) {
    for (const auto scope : ContextInputScopes(context, editCookie)) {
        if (scope == IS_KATAKANA_FULLWIDTH || scope == IS_KATAKANA_HALFWIDTH) return japanese::KanaForm::Katakana;
        if (scope == IS_HIRAGANA) return japanese::KanaForm::Hiragana;
    }
    return std::nullopt;
}

// Detects vertical writing (tategaki) at the composition or caret using:
//  1) TSF text-store attributes (VerticalWriting, Orientation, @-font face),
//  2) adjacent-glyph bounding boxes via GetTextExt when composing >= 2 chars,
//  3) horizontal system caret aspect ratio as a fallback when attributes are absent.
inline bool DetectContextVerticalWriting(ITfContext* context, ITfComposition* composition,
                                         TfEditCookie editCookie, std::wstring_view compositionText) {
    if (!context) return false;

    ComPtr<ITfRange> range;
    if (composition) {
        (void)composition->GetRange(range.Put());
    }
    if (!range) {
        TF_SELECTION selection{};
        ULONG fetched = 0;
        if (SUCCEEDED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) &&
            fetched == 1 && selection.range) {
            range.Attach(selection.range);
        }
    }

    bool explicitHorizontal = false;
    if (range) {
        auto queryAttr = [&](REFGUID attrId, VARIANT& out) -> bool {
            ComPtr<ITfReadOnlyProperty> property;
            if (FAILED(context->GetAppProperty(attrId, property.Put())) || !property) return false;
            VariantInit(&out);
            if (FAILED(property->GetValue(editCookie, range.Get(), &out))) {
                VariantClear(&out);
                return false;
            }
            return true;
        };

        VARIANT value{};
        if (queryAttr(kGuidAttrTextVerticalWriting, value)) {
            if (value.vt == VT_BOOL) {
                const bool vertical = value.boolVal != VARIANT_FALSE;
                VariantClear(&value);
                if (vertical) return true;
                explicitHorizontal = true;
            } else {
                VariantClear(&value);
            }
        }
        if (queryAttr(kGuidAttrTextOrientation, value)) {
            if (value.vt == VT_I4) {
                const LONG angle = ((value.lVal % 3600) + 3600) % 3600;
                VariantClear(&value);
                if (angle == 2700 || angle == 900) return true;
                if (angle == 0) explicitHorizontal = true;
            } else {
                VariantClear(&value);
            }
        }
        if (queryAttr(kGuidAttrFontFaceName, value)) {
            const bool atFont = value.vt == VT_BSTR && value.bstrVal && value.bstrVal[0] == L'@';
            VariantClear(&value);
            if (atFont) return true;
        }
    }

    // Check adjacent characters' screen geometry inside the active composition.
    if (composition && range && compositionText.size() >= 2) {
        const std::size_t firstLen =
            (compositionText.size() >= 2 && IS_HIGH_SURROGATE(compositionText[0])) ? 2 : 1;
        const std::size_t secondLen =
            (compositionText.size() >= firstLen + 2 && IS_HIGH_SURROGATE(compositionText[firstLen])) ? 2 : 1;
        if (compositionText.size() >= firstLen + secondLen) {
            ComPtr<ITfContextView> view;
            if (SUCCEEDED(context->GetActiveView(view.Put())) && view) {
                auto charRect = [&](LONG offset, LONG len, RECT& out) -> bool {
                    ComPtr<ITfRange> part;
                    LONG moved = 0;
                    BOOL clipped = FALSE;
                    return SUCCEEDED(range->Clone(part.Put())) &&
                           SUCCEEDED(part->Collapse(editCookie, TF_ANCHOR_START)) &&
                           SUCCEEDED(part->ShiftEnd(editCookie, offset + len, &moved, nullptr)) &&
                           SUCCEEDED(part->ShiftStart(editCookie, offset, &moved, nullptr)) &&
                           SUCCEEDED(view->GetTextExt(editCookie, part.Get(), &out, &clipped)) &&
                           out.right > out.left && out.bottom > out.top;
                };
                RECT first{};
                RECT second{};
                if (charRect(0, static_cast<LONG>(firstLen), first) &&
                    charRect(static_cast<LONG>(firstLen), static_cast<LONG>(secondLen), second)) {
                    const LONG cx1 = (first.left + first.right) / 2;
                    const LONG cy1 = (first.top + first.bottom) / 2;
                    const LONG cx2 = (second.left + second.right) / 2;
                    const LONG cy2 = (second.top + second.bottom) / 2;
                    const LONG dx = std::abs(cx2 - cx1);
                    const LONG dy = cy2 - cy1;
                    const LONG h1 = first.bottom - first.top;
                    const LONG wMax = std::max(first.right - first.left, second.right - second.left);
                    if (dy > dx && dy >= h1 / 2 && dx <= std::max<LONG>(wMax, 4)) return true;
                    if (dx > std::abs(dy) && dx >= wMax / 2) return false;
                }
            }
        }
    }

    if (!explicitHorizontal) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (GetGUIThreadInfo(GetWindowThreadProcessId(GetForegroundWindow(), nullptr), &info) &&
            info.hwndCaret) {
            const LONG cw = info.rcCaret.right - info.rcCaret.left;
            const LONG ch = info.rcCaret.bottom - info.rcCaret.top;
            if (ch >= 1 && ch <= 4 && cw >= 10 && cw >= ch * 4) return true;
        }
    }
    return false;
}

// No document, one the application marks read-only, or one where the
// application disabled input methods via standard TSF compartments
// (GUID_COMPARTMENT_KEYBOARD_DISABLED / GUID_COMPARTMENT_EMPTYCONTEXT, as
// Chromium/Edge set on password fields): keys are not ours.
inline bool IsReadOnly(ITfContext* context) {
    if (!context) return true;
    TF_STATUS status{};
    if (SUCCEEDED(context->GetStatus(&status)) && (status.dwDynamicFlags & TF_SD_READONLY) != 0) {
        return true;
    }
    if (IsCompartmentSet(context, GUID_COMPARTMENT_KEYBOARD_DISABLED) ||
        IsCompartmentSet(context, GUID_COMPARTMENT_EMPTYCONTEXT)) {
        return true;
    }
    ComPtr<ITfDocumentMgr> docMgr;
    if (SUCCEEDED(context->GetDocumentMgr(docMgr.Put())) && docMgr) {
        if (IsCompartmentSet(docMgr.Get(), GUID_COMPARTMENT_KEYBOARD_DISABLED) ||
            IsCompartmentSet(docMgr.Get(), GUID_COMPARTMENT_EMPTYCONTEXT)) {
            return true;
        }
    }
    return false;
}

inline bool FocusIsClassicPasswordEdit() {
    HWND focus = GetFocus();
    if (!focus) return false;

    wchar_t className[32]{};
    if (GetClassNameW(focus, className, static_cast<int>(std::size(className))) <= 0) {
        return false;
    }
    if (std::wcscmp(className, L"Edit") != 0) return false;

    const LONG_PTR style = GetWindowLongPtrW(focus, GWL_STYLE);
    if ((style & ES_PASSWORD) != 0) return true;

    return SendMessageW(focus, EM_GETPASSWORDCHAR, 0, 0) != 0;
}

inline bool CurrentProcessIsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

inline std::wstring CurrentProcessName() {
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return {};
    return std::filesystem::path(path, path + length).filename().wstring();
}

inline bool IsBuiltInPassThroughProcess(const std::wstring& name) {
    const auto& apps = userdata::kBuiltInExcludedApps;
    return std::any_of(std::begin(apps), std::end(apps), [&](const wchar_t* app) {
        return _wcsicmp(name.c_str(), app) == 0;
    });
}

// The preserved key for `chord`: a key with Ctrl or Alt (and Shift); the
// Japanese keyboard's own keys and Alt alone reach the text service as
// they are.
inline bool PreservedKeyFor(keys::KeyChord chord, TF_PRESERVEDKEY& preserved) {
    if (!chord.Has(keys::kCtrl) && !chord.Has(keys::kAlt)) return false;
    if (chord.Has(keys::kWin)) return false;
    const UINT virtualKey = VirtualKeyFor(chord.key);
    if (!virtualKey) return false;
    preserved = {virtualKey, (chord.Has(keys::kCtrl) ? TF_MOD_CONTROL : 0u) | (chord.Has(keys::kAlt) ? TF_MOD_ALT : 0u) |
                                 (chord.Has(keys::kShift) ? TF_MOD_SHIFT : 0u)};
    return true;
}

inline ComPtr<ITfCompartment> OpenCloseCompartment(ITfThreadMgr* threadManager) {
    return ThreadCompartment(threadManager, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE);
}

inline ComPtr<ITfCompartment> ConversionCompartment(ITfThreadMgr* threadManager) {
    return ThreadCompartment(threadManager, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION);
}

inline HRESULT AdviseSink(IUnknown* source, REFIID riid, IUnknown* sink, DWORD& cookie) {
    ComPtr<ITfSource> tfSource;
    HRESULT hr = source->QueryInterface(IID_PPV_ARGS(tfSource.Put()));
    if (SUCCEEDED(hr)) hr = tfSource->AdviseSink(riid, sink, &cookie);
    if (FAILED(hr)) cookie = TF_INVALID_COOKIE;
    return hr;
}

inline void UnadviseSink(IUnknown* source, DWORD& cookie) {
    if (cookie == TF_INVALID_COOKIE) return;
    ComPtr<ITfSource> tfSource;
    if (source && SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(tfSource.Put())))) {
        tfSource->UnadviseSink(cookie);
    }
    cookie = TF_INVALID_COOKIE;
}

inline DWORD WINAPI PreloadEngineDataThread(void* parameter) {
    const auto module = static_cast<HMODULE>(parameter);
    try {
        PreloadDefaultEngineData();
    } catch (...) {
        Trace(L"Engine data preload failed");
    }
    // The thread holds its own reference on this DLL so it can finish even
    // if the text service is released meanwhile.
    FreeLibraryAndExitThread(module, 0);
}

// Loads the language data once per process, on a worker thread.
inline void StartEngineDataPreload() {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&PreloadEngineDataThread), &module)) {
        started = false;
        return;
    }
    HANDLE thread = CreateThread(nullptr, 0, &PreloadEngineDataThread, module, 0, nullptr);
    if (thread) {
        CloseHandle(thread);
    } else {
        FreeLibrary(module);
        started = false;
    }
}

class DisplayAttributeInfoEnum final : public IEnumTfDisplayAttributeInfo {
public:
    // Takes a reference to each info.
    explicit DisplayAttributeInfoEnum(std::vector<ITfDisplayAttributeInfo*> infos, std::size_t next = 0)
        : infos_(std::move(infos)), next_(next) {
        for (auto* info : infos_) {
            if (info) info->AddRef();
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_INVALIDARG;
        *object = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumTfDisplayAttributeInfo) {
            *object = static_cast<IEnumTfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG value = --refCount_;
        if (value == 0) delete this;
        return value;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumTfDisplayAttributeInfo** clone) override {
        if (!clone) return E_INVALIDARG;
        *clone = new (std::nothrow) DisplayAttributeInfoEnum(infos_, next_);
        return *clone ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG count, ITfDisplayAttributeInfo** info, ULONG* fetched) override {
        if (!info || (count != 1 && !fetched)) return E_INVALIDARG;
        ULONG taken = 0;
        while (taken < count && next_ < infos_.size()) {
            info[taken] = infos_[next_++];
            info[taken]->AddRef();
            ++taken;
        }
        if (fetched) *fetched = taken;
        return taken == count ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Reset() override {
        next_ = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        const std::size_t left = infos_.size() - next_;
        next_ += std::min<std::size_t>(count, left);
        return count <= left ? S_OK : S_FALSE;
    }

private:
    ~DisplayAttributeInfoEnum() {
        for (auto* info : infos_) {
            if (info) info->Release();
        }
    }

    std::atomic<ULONG> refCount_{1};
    std::vector<ITfDisplayAttributeInfo*> infos_;
    std::size_t next_{0};
};



// Alt+カタカナひらがな: the ローマ字 key (VK 0xF5) on a JIS keyboard, or
// Alt with the ひらがな key (VK 0xF2) as some drivers send it.
constexpr TF_PRESERVEDKEY kKanaInputKeys[] = {{0xF5, 0}, {0xF5, TF_MOD_ALT}, {0xF2, TF_MOD_ALT}};


}  // namespace tekito::tsf
