#include "Tsf/TextService.h"
#include "Tsf/TextServiceShared.h"

// The composition in the document: starting, replacing and ending it, its
// underline, and inserting text.

namespace tekito::tsf {

HRESULT TextService::EnsureComposition(ITfContext* context, TfEditCookie editCookie) {
    if (composition_) return S_OK;

    ComPtr<ITfInsertAtSelection> insertAtSelection;
    HRESULT hr = context->QueryInterface(IID_PPV_ARGS(insertAtSelection.Put()));
    if (FAILED(hr)) {
        TraceHr(L"EnsureComposition QueryInterface ITfInsertAtSelection failed", hr);
        return hr;
    }

    ComPtr<ITfRange> range;
    hr = insertAtSelection->InsertTextAtSelection(editCookie, TF_IAS_QUERYONLY,
                                                  nullptr, 0, range.Put());
    if (FAILED(hr)) {
        TraceHr(L"EnsureComposition InsertTextAtSelection query failed", hr);
        return hr;
    }

    // Seed the candidate anchor before StartComposition mutates text, so
    // async-layout hosts (e.g. Firefox/LibreWolf) that return TS_E_NOLAYOUT
    // on the very first keystroke still keep the popup anchored at the caret.
    if (!hasCandidateAnchor_ && range) {
        ComPtr<ITfContextView> view;
        RECT rect{};
        BOOL clipped = FALSE;
        if (SUCCEEDED(context->GetActiveView(view.Put())) &&
            SUCCEEDED(view->GetTextExt(editCookie, range.Get(), &rect, &clipped)) &&
            (rect.right > rect.left || rect.bottom > rect.top)) {
            candidateAnchor_ = rect;
            hasCandidateAnchor_ = true;
        }
    }

    ComPtr<ITfContextComposition> compositionContext;
    hr = context->QueryInterface(IID_PPV_ARGS(compositionContext.Put()));
    if (FAILED(hr)) {
        TraceHr(L"EnsureComposition QueryInterface ITfContextComposition failed", hr);
        return hr;
    }

    hr = compositionContext->StartComposition(editCookie, range.Get(), this, &composition_);
    if (FAILED(hr)) {
        TraceHr(L"EnsureComposition StartComposition failed", hr);
        return hr;
    }

    compositionContext_ = context;
    compositionContext_->AddRef();
    AdviseContextSinks(context);
    return S_OK;
}

HRESULT TextService::ReplaceComposition(ITfContext* context, TfEditCookie editCookie,
                                        const std::wstring& written) {
    if (!composition_) return E_UNEXPECTED;
    const std::wstring& text = written;
    ComPtr<ITfRange> range;
    HRESULT hr = composition_->GetRange(range.Put());
    if (FAILED(hr)) {
        TraceHr(L"ReplaceComposition GetRange failed", hr);
        return hr;
    }
    const bool caretHere = CaretInComposition(context, editCookie);
    hr = range->SetText(editCookie, 0, text.c_str(), static_cast<LONG>(text.size()));
    if (FAILED(hr)) {
        TraceHr(L"ReplaceComposition SetText failed", hr);
        return hr;
    }
    compositionText_ = text;

    if (!text.empty()) {
        hr = ApplyDisplayAttribute(context, editCookie, range.Get(),
                                   mode_ == InputMode::Convert && userSettings_.modeUnderlineColors
                                       ? JapaneseUnderlineGuid(JapaneseUnderline::AutoInput)
                                       : GUID_TekitoDisplayAttribute);
        if (FAILED(hr)) {
            TraceHr(L"ReplaceComposition ApplyDisplayAttribute failed", hr);
            return hr;
        }
    }

    // Committed after a click elsewhere: the caret stays where it was put.
    if (!caretHere) return S_OK;
    hr = range->Collapse(editCookie, TF_ANCHOR_END);
    if (FAILED(hr)) {
        TraceHr(L"ReplaceComposition Collapse failed", hr);
        return hr;
    }

    TF_SELECTION selection{};
    selection.range = range.Get();
    selection.style.ase = TF_AE_END;
    selection.style.fInterimChar = FALSE;
    return context->SetSelection(editCookie, 1, &selection);
}

bool TextService::CaretInComposition(ITfContext* context, TfEditCookie editCookie) const {
    if (!composition_ || !context) return true;
    ComPtr<ITfRange> range;
    if (FAILED(composition_->GetRange(range.Put()))) return true;
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) || fetched != 1 ||
        !selection.range) {
        return true;
    }
    ComPtr<ITfRange> caret;
    caret.Attach(selection.range);
    LONG startOrder = 0;
    LONG endOrder = 0;
    if (FAILED(caret->CompareStart(editCookie, range.Get(), TF_ANCHOR_START, &startOrder)) ||
        FAILED(caret->CompareEnd(editCookie, range.Get(), TF_ANCHOR_END, &endOrder))) {
        return true;
    }
    return startOrder >= 0 && endOrder <= 0;
}

HRESULT TextService::ApplyDisplayAttribute(ITfContext* context, TfEditCookie editCookie,
                                           ITfRange* range, REFGUID attribute) {
    std::size_t slot = 0;
    for (int i = 0; i < kJapaneseUnderlineCount; ++i) {
        if (attribute == JapaneseUnderlineGuid(static_cast<JapaneseUnderline>(i))) slot = i + 1;
    }
    TfGuidAtom& atom = displayAttributeAtoms_[slot];
    if (atom == TF_INVALID_GUIDATOM) {
        ComPtr<ITfCategoryMgr> categoryManager;
        HRESULT hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(categoryManager.Put()));
        if (FAILED(hr)) {
            TraceHr(L"ApplyDisplayAttribute CoCreateInstance category manager failed", hr);
            return hr;
        }
        hr = categoryManager->RegisterGUID(attribute, &atom);
        if (FAILED(hr)) {
            TraceHr(L"ApplyDisplayAttribute RegisterGUID failed", hr);
            return hr;
        }
    }

    ComPtr<ITfProperty> property;
    HRESULT hr = context->GetProperty(GUID_PROP_ATTRIBUTE, property.Put());
    if (FAILED(hr)) {
        TraceHr(L"ApplyDisplayAttribute GetProperty attribute failed", hr);
        return hr;
    }

    VARIANT value{};
    value.vt = VT_I4;
    value.lVal = static_cast<LONG>(atom);
    return property->SetValue(editCookie, range, &value);
}

void TextService::ClearCompositionUnderline(TfEditCookie editCookie) {
    if (!composition_) return;
    ComPtr<ITfRange> range;
    ComPtr<ITfContext> context;
    ComPtr<ITfProperty> attribute;
    if (SUCCEEDED(composition_->GetRange(range.Put())) && SUCCEEDED(range->GetContext(context.Put())) &&
        SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE, attribute.Put()))) {
        (void)attribute->Clear(editCookie, range.Get());
    }
}

HRESULT TextService::EndComposition(TfEditCookie editCookie) {
    english_.CompositionEnded();
    if (!composition_) return S_OK;
    NoteTyped(compositionText_);
    compositionText_.clear();
    ITfComposition* composition = composition_;
    composition->AddRef();
    // The underline goes with the composition: some apps (WordPad, Word)
    // keep a display attribute left on committed text.
    ClearCompositionUnderline(editCookie);
    HRESULT hr = composition->EndComposition(editCookie);
    if (composition_ == composition) {
        composition_->Release();
        composition_ = nullptr;
        hasCandidateAnchor_ = false;
        if (compositionContext_) {
            compositionContext_->Release();
            compositionContext_ = nullptr;
        }
    }
    composition->Release();
    return hr;
}

HRESULT TextService::InsertPairAtSelection(ITfContext* context, TfEditCookie editCookie, const std::wstring& open,
                                           const std::wstring& close) {
    ComPtr<ITfInsertAtSelection> insertAtSelection;
    HRESULT hr = context->QueryInterface(IID_PPV_ARGS(insertAtSelection.Put()));
    if (FAILED(hr)) return hr;
    const std::wstring text = open + close;
    ComPtr<ITfRange> inserted;
    hr = insertAtSelection->InsertTextAtSelection(editCookie, 0, text.c_str(), static_cast<LONG>(text.size()),
                                                  inserted.Put());
    if (FAILED(hr) || !inserted) return hr;
    // The closing bracket, for the caret to step past when the text typed
    // between them is committed (StepOutOfPair); text typed at its start
    // goes before it.
    pairClose_.Reset();
    pairCloseText_.clear();
    pairOpenText_ = open;
    ComPtr<ITfRange> closing;
    LONG shifted = 0;
    if (SUCCEEDED(inserted->Clone(closing.Put())) &&
        SUCCEEDED(closing->ShiftStart(editCookie, static_cast<LONG>(open.size()), &shifted, nullptr)) &&
        shifted == static_cast<LONG>(open.size()) &&
        SUCCEEDED(closing->SetGravity(editCookie, TF_GRAVITY_FORWARD, TF_GRAVITY_FORWARD))) {
        pairClose_ = std::move(closing);
        pairCloseText_ = close;
    }
    // The caret after the opening bracket.
    LONG moved = 0;
    if (FAILED(inserted->Collapse(editCookie, TF_ANCHOR_START)) ||
        FAILED(inserted->ShiftStart(editCookie, static_cast<LONG>(open.size()), &moved, nullptr)) ||
        FAILED(inserted->Collapse(editCookie, TF_ANCHOR_START))) {
        return S_OK;
    }
    TF_SELECTION selection{};
    selection.range = inserted.Get();
    selection.style.ase = TF_AE_END;
    selection.style.fInterimChar = FALSE;
    (void)context->SetSelection(editCookie, 1, &selection);
    // An application TSF only bridges to (CUAS: an older edit control) puts
    // the caret after the committed text whatever the selection: Left takes
    // it back between the brackets.
    TF_STATUS status{};
    if (SUCCEEDED(context->GetStatus(&status)) && (status.dwStaticFlags & TF_SS_TRANSITORY) != 0) {
        std::vector<INPUT> keys;
        for (std::size_t i = 0; i < close.size(); ++i) {
            INPUT down{};
            down.type = INPUT_KEYBOARD;
            down.ki.wVk = verticalWriting_ ? VK_UP : VK_LEFT;
            INPUT up = down;
            up.ki.dwFlags = KEYEVENTF_KEYUP;
            keys.push_back(down);
            keys.push_back(up);
        }
        // The only keys TEKITO sends (scripts/verify.ps1 allows them by this mark): verify-allow
        (void)SendInput(static_cast<UINT>(keys.size()), keys.data(), sizeof(INPUT));
    }
    return S_OK;
}

bool TextService::EmptyPairBackspace(ITfContext* context, WPARAM key, bool drop) {
    if (key != VK_BACK || composition_ || !pairClose_ || pairOpenText_.empty() || !context ||
        (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000)) {
        return false;
    }
    bool empty = false;
    auto* session = new (std::nothrow) ReadEditSession([&](TfEditCookie editCookie) {
        if (ReadRangeText(pairClose_.Get(), editCookie) != pairCloseText_) return;
        TF_SELECTION selection{};
        ULONG fetched = 0;
        if (FAILED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
            fetched != 1 || !selection.range) {
            return;
        }
        ComPtr<ITfRange> caret;
        caret.Attach(selection.range);
        BOOL collapsed = FALSE;
        LONG order = 1;
        if (FAILED(caret->IsEmpty(editCookie, &collapsed)) || !collapsed ||
            FAILED(caret->CompareStart(editCookie, pairClose_.Get(), TF_ANCHOR_START, &order)) || order != 0) {
            return;
        }
        // The opening bracket right before the caret, and the pair from it
        // to the closing bracket's end.
        ComPtr<ITfRange> pair;
        LONG shifted = 0;
        const auto open = static_cast<LONG>(pairOpenText_.size());
        if (FAILED(caret->Clone(pair.Put())) || FAILED(pair->ShiftStart(editCookie, -open, &shifted, nullptr)) ||
            shifted != -open || ReadRangeText(pair.Get(), editCookie) != pairOpenText_ ||
            FAILED(pair->ShiftEndToRange(editCookie, pairClose_.Get(), TF_ANCHOR_END))) {
            return;
        }
        empty = true;
        if (drop) empty = SUCCEEDED(pair->SetText(editCookie, 0, L"", 0));
    });
    if (!session) return false;
    HRESULT result = E_FAIL;
    const HRESULT hr =
        context->RequestEditSession(clientId_, session, TF_ES_SYNC | (drop ? TF_ES_READWRITE : TF_ES_READ), &result);
    session->Release();
    if (FAILED(hr) || FAILED(result)) return false;
    if (drop && empty) {
        pairClose_.Reset();
        pairCloseText_.clear();
        pairOpenText_.clear();
    }
    return empty;
}

HRESULT TextService::InsertAtSelection(ITfContext* context, TfEditCookie editCookie,
                                       const std::wstring& text) {
    ComPtr<ITfInsertAtSelection> insertAtSelection;
    HRESULT hr = context->QueryInterface(IID_PPV_ARGS(insertAtSelection.Put()));
    if (FAILED(hr)) return hr;

    ComPtr<ITfRange> insertedRange;
    hr = insertAtSelection->InsertTextAtSelection(editCookie, 0, text.c_str(), static_cast<LONG>(text.size()),
                                                  insertedRange.Put());
    if (FAILED(hr) || !insertedRange) return hr;
    // Some applications leave the caret before the inserted text; typing on
    // must go after it (a space, then the next word).
    if (FAILED(insertedRange->Collapse(editCookie, TF_ANCHOR_END))) return S_OK;
    TF_SELECTION selection{};
    selection.range = insertedRange.Get();
    selection.style.ase = TF_AE_END;
    selection.style.fInterimChar = FALSE;
    (void)context->SetSelection(editCookie, 1, &selection);
    return S_OK;
}

}  // namespace tekito::tsf
