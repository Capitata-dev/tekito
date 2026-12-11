#pragma once

#include "English/AutoApplyPolicy.h"
#include "English/Candidate.h"
#include "Foundation/InputMode.h"
#include "English/SpaceBoundaryPolicy.h"

#include <cstddef>
#include <string>
#include <vector>

namespace tekito {

enum class CompositionState {
    Idle,
    Composing,
    Boundary,
    Cycling,
};

enum class ActionKind {
    None,
    ReplaceComposition,
    RestoreOriginal,
    CommitAndStartNext,
    // The word is committed and the Enter key then goes to the application.
    CommitBeforeNewline,
    EndComposition,
};

enum class PunctuationRole {
    SentenceTerminal,
    ClauseSeparator,
};

struct InputAction {
    ActionKind kind{ActionKind::None};
    std::wstring text;
    bool showCandidates{false};
    PunctuationRole punctuationRole{PunctuationRole::ClauseSeparator};
};

class InputStateMachine final {
public:
    void BeginOrUpdate(std::wstring rawText, std::vector<Candidate> candidates);

    void SetInputMode(InputMode mode) noexcept;
    // Rows the list shows at first, and once the user pages through it
    // (UserSettings::candidateRows).
    void SetPageSizes(std::size_t first, std::size_t paged) noexcept;
    // The page shown (from 0) and how many there are, in pages of the
    // paged size.
    [[nodiscard]] std::size_t PageIndex() const noexcept { return page_ == 0 ? 0 : pageStart_ / page_; }
    [[nodiscard]] std::size_t PageCount() const noexcept;
    // Space right after the Space that ended a word puts a period there
    // instead of going to the next candidate (Tab still does).
    void SetDoubleSpacePeriod(bool enabled) noexcept { doubleSpacePeriod_ = enabled; }
    // Space and punctuation after a word put the correction in (on by
    // default); off, the word stays as typed and Space again or the list
    // picks the correction (EnglishSettings::correctAtBoundary).
    void SetCorrectAtBoundary(bool on) noexcept { correctAtBoundary_ = on; }

    [[nodiscard]] InputAction OnNextCandidate();
    [[nodiscard]] InputAction OnPreviousCandidate();
    [[nodiscard]] InputAction OnCandidateSelected(std::size_t index);
    [[nodiscard]] InputAction OnSpace();
    [[nodiscard]] InputAction OnTab();
    [[nodiscard]] InputAction OnShiftSpace();
    [[nodiscard]] InputAction OnShiftTab();
    [[nodiscard]] InputAction OnBackspace();
    [[nodiscard]] InputAction OnPrintable();
    [[nodiscard]] InputAction OnPunctuation(wchar_t punctuation, PunctuationRole role);
    [[nodiscard]] InputAction OnCancel();
    // Enter commits the word as it is shown: what Space or Tab chose, or the
    // word as typed; no slip put right, nothing added.
    [[nodiscard]] InputAction OnEnter();

    void Reset() noexcept;

    [[nodiscard]] bool IsActive() const noexcept;
    [[nodiscard]] bool IsCandidateNavigationActive() const noexcept;
    // The candidate shown is the user's own choice: picked in the list, or
    // reached by pressing Space again (not the one Space put in by itself).
    [[nodiscard]] bool UserChose() const noexcept;
    [[nodiscard]] InputMode Mode() const noexcept;
    [[nodiscard]] CompositionState State() const noexcept;
    [[nodiscard]] const std::wstring& RawText() const noexcept;
    [[nodiscard]] const std::vector<Candidate>& Candidates() const noexcept;
    [[nodiscard]] std::size_t SelectedIndex() const noexcept;
    [[nodiscard]] std::size_t PageStart() const noexcept;
    [[nodiscard]] std::size_t VisibleCount() const noexcept;

private:
    [[nodiscard]] InputAction ReplaceSelected() const;
    void UpdatePageForSelection(bool resetOnLoop = false) noexcept;

    InputMode inputMode_{InputMode::Convert};
    CompositionState state_{CompositionState::Idle};
    std::wstring rawText_;
    std::vector<Candidate> candidates_;
    AutoApplyPolicy autoApplyPolicy_;
    SpaceBoundaryPolicy spaceBoundaryPolicy_;
    std::size_t selectedIndex_{0};
    std::size_t pageStart_{0};
    std::size_t visibleCount_{0};
    std::size_t firstPage_{5};
    std::size_t page_{10};
    bool candidateNavigationActive_{false};
    bool boundarySpaceActive_{false};
    bool doubleSpacePeriod_{false};
    bool correctAtBoundary_{true};
    // The last key was the Space that ended the word.
    bool afterFirstSpace_{false};
    // Space was pressed again to go through the candidates.
    bool spaceCycled_{false};
};

}  // namespace tekito
