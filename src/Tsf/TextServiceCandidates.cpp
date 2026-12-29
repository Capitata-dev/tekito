#include "Tsf/TextService.h"
#include "Tsf/TextServiceShared.h"

// The candidate list and the mode badge: what they show and where, and a
// click on a candidate.

namespace tekito::tsf {

void TextService::OnCandidateSelected(std::size_t index) {
    if (!compositionContext_ || (!english_.Machine().IsActive() && !Composer().IsComposing())) return;
    KeyInput input{};
    input.type = KeyInput::Type::CandidateSelection;
    input.candidateIndex = index;
    [[maybe_unused]] const auto ignored = RequestKeyEditSession(compositionContext_, input);
}

bool TextService::ShowCandidates(ITfContext* context, TfEditCookie editCookie) {
    if (!userSettings_.candidateWindowEnabled) {
        candidateWindow_.Hide();
        return false;
    }
    bool resolved = false;
    const RECT anchor = GetCandidateAnchor(context, editCookie, &resolved);
    if (resolved) {
        candidateAnchor_ = anchor;
        hasCandidateAnchor_ = true;
    }
    candidateWindow_.SetStyle(userSettings_.candidateWindowStyle);
    candidateWindow_.SetZoom(userSettings_.candidateWindowScale);
    candidateWindow_.SetRainbow(userSettings_.rainbowAccent);
    candidateWindow_.SetJapanese(userdata::UseJapaneseUi(userSettings_.uiLanguage));
    candidateWindow_.SetVertical(verticalWriting_);
    const auto& machine = english_.Machine();
    const bool showNumbers = userSettings_.candidateNumberKeys && machine.IsCandidateNavigationActive();
    candidateWindow_.Show(anchor, EnglishRows(), machine.SelectedIndex(), machine.PageStart(), machine.VisibleCount(),
                          SelectedEnglishMeaning(), {}, 0, machine.PageIndex(), machine.PageCount(), showNumbers);
    return true;
}

RECT TextService::CaretAnchor(ITfContext* context, TfEditCookie editCookie) const {
    if (context && !composition_) {
        TF_SELECTION selection{};
        ULONG fetched = 0;
        if (SUCCEEDED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) &&
            fetched == 1 && selection.range) {
            ComPtr<ITfContextView> view;
            RECT rect{};
            BOOL clipped = FALSE;
            const bool found = SUCCEEDED(context->GetActiveView(view.Put())) &&
                               SUCCEEDED(view->GetTextExt(editCookie, selection.range, &rect, &clipped)) &&
                               rect.bottom > rect.top;
            selection.range->Release();
            if (found) return rect;
        }
    }
    return GetCandidateAnchor(composition_ ? context : nullptr, editCookie);
}

void TextService::ShowModeIndicator(ITfContext* context) {
    if (!userSettings_.modeIndicatorEnabled || ProcessPassesThrough()) return;
    ComPtr<ITfContext> focused;
    if (!context && threadManager_) {
        ComPtr<ITfDocumentMgr> document;
        if (SUCCEEDED(threadManager_->GetFocus(document.Put())) && document) {
            (void)document->GetTop(focused.Put());
        }
        context = focused.Get();
    }
    if (context) {
        KeyInput input{};
        input.type = KeyInput::Type::ShowModeIndicator;
        if (auto* session = new (std::nothrow) KeyEditSession(this, context, input)) {
            HRESULT sessionResult = E_FAIL;
            const HRESULT hr = context->RequestEditSession(clientId_, session, TF_ES_ASYNCDONTCARE | TF_ES_READ,
                                                           &sessionResult);
            session->Release();
            if (SUCCEEDED(hr)) return;
        }
    }
    // No document to ask: the system caret, or the pointer.
    ShowModeBadge(GetCandidateAnchor(nullptr, 0));
}

void TextService::RefreshVerticalWriting(ITfContext* context, TfEditCookie editCookie) {
    verticalWriting_ = DetectContextVerticalWriting(context, composition_, editCookie, compositionText_);
}

void TextService::ShowModeBadge(const RECT& caret) {
    candidateWindow_.SetStyle(userSettings_.candidateWindowStyle);
    candidateWindow_.SetZoom(userSettings_.candidateWindowScale);
    candidateWindow_.SetRainbow(userSettings_.rainbowAccent);
    candidateWindow_.SetVertical(verticalWriting_);
    candidateWindow_.ShowModeBadge(caret, mode_);
}

RECT TextService::GetCandidateAnchor(ITfContext* context, TfEditCookie editCookie, bool* resolved) const {
    if (resolved) *resolved = false;
    RECT rect{};
    BOOL clipped = FALSE;
    const auto nonEmpty = [](const RECT& r) { return r.right > r.left || r.bottom > r.top; };
    if (context && composition_) {
        ComPtr<ITfContextView> view;
        ComPtr<ITfRange> range;
        if (SUCCEEDED(context->GetActiveView(view.Put())) &&
            SUCCEEDED(composition_->GetRange(range.Put())) &&
            SUCCEEDED(view->GetTextExt(editCookie, range.Get(), &rect, &clipped)) &&
            nonEmpty(rect)) {
            if (resolved) *resolved = true;
            return rect;
        }
        // Async-layout hosts (Gecko/Firefox/LibreWolf) briefly return
        // TS_E_NOLAYOUT after SetText before OnLayoutChange delivers the new
        // coordinates. Hold the last valid anchor instead of jumping to the
        // mouse cursor (and potentially rescaling to another monitor's DPI).
        if (hasCandidateAnchor_) {
            if (resolved) *resolved = true;
            return candidateAnchor_;
        }
        // Try the selection range before falling back to system caret/cursor.
        TF_SELECTION selection{};
        ULONG fetched = 0;
        if (view && SUCCEEDED(context->GetSelection(editCookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) &&
            fetched == 1 && selection.range) {
            const bool found = SUCCEEDED(view->GetTextExt(editCookie, selection.range, &rect, &clipped)) &&
                               nonEmpty(rect);
            selection.range->Release();
            if (found) {
                if (resolved) *resolved = true;
                return rect;
            }
        }
    }

    // Some hosts fail GetTextExt or report an empty rect. The system caret is
    // a far better anchor than the mouse pointer, which can be anywhere.
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (GetGUIThreadInfo(GetWindowThreadProcessId(GetForegroundWindow(), nullptr), &info) &&
        info.hwndCaret &&
        (info.rcCaret.right > info.rcCaret.left || info.rcCaret.bottom > info.rcCaret.top)) {
        POINT topLeft{info.rcCaret.left, info.rcCaret.top};
        POINT bottomRight{info.rcCaret.right, info.rcCaret.bottom};
        ClientToScreen(info.hwndCaret, &topLeft);
        ClientToScreen(info.hwndCaret, &bottomRight);
        if (resolved) *resolved = true;
        return {topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
    }

    if (hasCandidateAnchor_) {
        return candidateAnchor_;
    }

    POINT point{};
    GetCursorPos(&point);
    rect.left = rect.right = point.x;
    rect.top = rect.bottom = point.y;
    return rect;
}

}  // namespace tekito::tsf
