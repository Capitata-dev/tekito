#include "Japanese/Composition/JapaneseKeys.h"

#include "Foundation/TextWidth.h"
#include "Japanese/Text/KanaText.h"
#include "Japanese/Text/KanjiSets.h"

#include <algorithm>
#include <unordered_set>

namespace tekito::japanese {
namespace {

using keys::Key;
using keys::KeyState;
using keys::Operation;
using Action = KeyCommand::Action;

KeyCommand Make(Action action) {
    KeyCommand command;
    command.action = action;
    return command;
}

KeyCommand WithDelta(Action action, int delta) {
    auto command = Make(action);
    command.delta = delta;
    return command;
}

KeyCommand PassingOn() {
    auto command = Make(Action::Commit);
    command.letKeyThrough = true;
    return command;
}

// Keys that move the caret or focus: without a row they settle the text and
// go on to the application.
bool IsCaretKey(Key key) {
    switch (key) {
    case Key::Left: case Key::Right: case Key::Up: case Key::Down:
    case Key::Home: case Key::End: case Key::PageUp: case Key::PageDown:
    case Key::Delete: case Key::Insert: case Key::Tab:
        return true;
    default:
        return false;
    }
}

}  // namespace

keys::KeyStates KeyStatesNow(const JapaneseComposer& composer) {
    keys::KeyStates states;
    if (!composer.IsComposing()) {
        states.Add(KeyState::Idle);
    } else {
        // Predictions while typing (also while the live conversion is shown).
        if (composer.IsTyping() && !composer.Predictions().empty()) {
            if (composer.ChosenPrediction()) states.Add(KeyState::Prediction);
            states.Add(KeyState::Suggestion);
        }
        if (composer.IsLivePreview()) states.Add(KeyState::LiveConversion);
        if (composer.IsConverted()) {
            if (composer.IsCandidateListOpen()) states.Add(KeyState::CandidateList);
            states.Add(KeyState::Conversion);
        } else {
            states.Add(KeyState::Composition);
        }
        states.Add(KeyState::Composing);
    }
    states.Add(KeyState::Any);
    return states;
}

namespace {

// What `operation` does now; nothing when it does not apply (the next
// state's row, or the key's own default, decides then).
std::optional<KeyCommand> Carry(Operation operation, const JapaneseComposer& composer, const KeyOptions& options,
                                bool repeat) {
    const bool composing = composer.IsComposing();
    const bool converted = composer.IsConverted();
    const std::size_t pageSize = std::max<std::size_t>(options.pageSize, 1);
    const auto* list = composer.IsCandidateListOpen() ? composer.FocusedCandidates() : nullptr;
    const std::size_t at = composer.FocusedSelection();
    const auto form = [&](KanaForm kana) -> std::optional<KeyCommand> {
        if (!composing) return std::nullopt;
        auto command = Make(Action::Transliterate);
        command.form = kana;
        return command;
    };
    switch (operation) {
    case Operation::Convert:
        if (!composing) return std::nullopt;
        return Make(Action::Convert);
    case Operation::NextCandidate:
    case Operation::PreviousCandidate:
        if (!converted) return std::nullopt;
        // Holding Down/Up stops cleanly at the list ends instead of looping
        // endlessly past the bottom or top; a fresh press still wraps around.
        if (repeat && list && !list->empty()) {
            if (operation == Operation::NextCandidate && at + 1 >= list->size()) return Make(Action::Nothing);
            if (operation == Operation::PreviousCandidate && at == 0) return Make(Action::Nothing);
        }
        return Make(operation == Operation::NextCandidate ? Action::NextCandidate : Action::PreviousCandidate);
    case Operation::NextPage:
    case Operation::PreviousPage: {
        // A page at a time: the first page, then the pages of columns after
        // it. Past the last page, round to the first, and back from the
        // first to the last, as Space goes round: the text stays.
        if (!list) return std::nullopt;
        const std::size_t size = list->size();
        const auto page = ListPageOf(at, size, options.pageSize);
        if (page.pages <= 1) return Make(Action::Nothing);
        if (operation == Operation::NextPage) {
            const std::size_t next = page.start + page.count;
            return WithDelta(Action::NextCandidate, static_cast<int>(next >= size ? size - at : next - at));
        }
        const auto before = ListPageOf(page.start == 0 ? size - 1 : page.start - 1, size, options.pageSize);
        return WithDelta(Action::PreviousCandidate,
                         static_cast<int>(page.start == 0 ? at + size - before.start : at - before.start));
    }
    case Operation::FirstCandidate:
        if (!list || list->empty()) return std::nullopt;
        return at == 0 ? Make(Action::Nothing) : WithDelta(Action::PreviousCandidate, static_cast<int>(at));
    case Operation::LastCandidate: {
        if (!list || list->empty()) return std::nullopt;
        const std::size_t last = list->size() - 1;
        return at >= last ? Make(Action::Nothing) : WithDelta(Action::NextCandidate, static_cast<int>(last - at));
    }
    case Operation::NextColumn:
    case Operation::PreviousColumn: {
        // Step column by column through the multi-column pages after page 1.
        if (!converted) return std::nullopt;
        const bool next = operation == Operation::NextColumn;
        if (list && list->size() > pageSize) {
            const std::size_t size = list->size();
            if (next) {
                if (at < pageSize) return WithDelta(Action::NextCandidate, static_cast<int>(pageSize - at));
                if (at + pageSize < size) return WithDelta(Action::NextCandidate, static_cast<int>(pageSize));
                const std::size_t col = (at - pageSize) / pageSize;
                const std::size_t lastCol = (size - 1 - pageSize) / pageSize;
                if (col < lastCol) return WithDelta(Action::NextCandidate, static_cast<int>(size - 1 - at));
                if (repeat) return Make(Action::Nothing);
                return WithDelta(Action::NextCandidate, static_cast<int>(size - at));
            }
            if (at >= 2 * pageSize) return WithDelta(Action::PreviousCandidate, static_cast<int>(pageSize));
            if (at >= pageSize) return WithDelta(Action::PreviousCandidate, static_cast<int>(at));
            if (repeat) return Make(Action::Nothing);
            const std::size_t lastColStart = pageSize + ((size - 1 - pageSize) / pageSize) * pageSize;
            return WithDelta(Action::PreviousCandidate, static_cast<int>(at + size - lastColStart));
        }
        return Make(next ? Action::NextCandidate : Action::PreviousCandidate);
    }
    case Operation::FocusLeft:
    case Operation::FocusRight:
    case Operation::FocusFirst:
    case Operation::FocusLast: {
        if (!converted) return std::nullopt;
        // On a multi-column candidate page (page 2+), Left/Right move across
        // columns instead of unexpectedly closing the grid to switch phrases.
        if (list && list->size() > pageSize && at >= pageSize &&
            (operation == Operation::FocusLeft || operation == Operation::FocusRight)) {
            const std::size_t size = list->size();
            if (operation == Operation::FocusRight) {
                if (at + pageSize < size) return WithDelta(Action::NextCandidate, static_cast<int>(pageSize));
                const std::size_t col = (at - pageSize) / pageSize;
                const std::size_t lastCol = (size - 1 - pageSize) / pageSize;
                if (col < lastCol) return WithDelta(Action::NextCandidate, static_cast<int>(size - 1 - at));
                return Make(Action::Nothing);
            }
            return WithDelta(Action::PreviousCandidate, static_cast<int>(pageSize));
        }
        constexpr int kFar = 100000;
        const int delta = operation == Operation::FocusLeft    ? -1
                          : operation == Operation::FocusRight ? 1
                          : operation == Operation::FocusFirst ? -kFar
                                                               : kFar;
        return WithDelta(Action::MoveFocus, delta);
    }
    case Operation::Shrink:
    case Operation::Grow:
        if (!converted) return std::nullopt;
        return WithDelta(Action::Resize, operation == Operation::Shrink ? -1 : 1);
    case Operation::CaretLeft:
    case Operation::CaretRight:
    case Operation::CaretStart:
    case Operation::CaretEnd: {
        if (!composing) return std::nullopt;
        constexpr int kFar = 100000;
        const int delta = operation == Operation::CaretLeft    ? -1
                          : operation == Operation::CaretRight ? 1
                          : operation == Operation::CaretStart ? -kFar
                                                               : kFar;
        return WithDelta(Action::MoveCaret, delta);
    }
    case Operation::DeleteForward:
        if (!composing) return std::nullopt;
        return Make(Action::Delete);
    case Operation::Backspace:
        if (!composing) return std::nullopt;
        return Make(Action::Backspace);
    case Operation::Cancel:
        if (!composing) return std::nullopt;
        return Make(Action::Cancel);
    case Operation::Commit:
        if (!composing) return std::nullopt;
        return Make(Action::Commit);
    case Operation::CommitToFocus:
        if (!composing) return std::nullopt;
        // Commits it all unless chosen in Settings.
        return Make(options.shiftEnterToFocus && composer.CanCommitToFocus() ? Action::CommitToFocus : Action::Commit);
    case Operation::ShowCandidates:
        if (!composer.IsTyping() && !converted) return std::nullopt;
        return Make(Action::ShowCandidates);
    case Operation::NextPrediction:
    case Operation::PreviousPrediction:
        if (!composer.IsTyping() || composer.Predictions().empty()) return std::nullopt;
        return Make(operation == Operation::NextPrediction ? Action::NextPrediction : Action::PreviousPrediction);
    case Operation::ClearPrediction:
        if (!composer.IsTyping() || !composer.ChosenPrediction()) return std::nullopt;
        return Make(Action::ClearPrediction);
    case Operation::CycleKana:
        if (!composing) return std::nullopt;
        return Make(Action::CycleKana);
    case Operation::ToHiragana:
        return form(KanaForm::Hiragana);
    case Operation::ToKatakana:
        return form(KanaForm::Katakana);
    case Operation::ToHalfKatakana:
        return form(KanaForm::HalfWidthKatakana);
    case Operation::ToWideAlphanumeric:
        return form(KanaForm::FullWidthAlphanumeric);
    case Operation::ToHalfAlphanumeric:
        return form(KanaForm::HalfWidthAlphanumeric);
    case Operation::UndoCommit:
        if (composing || !composer.LastCommit()) return std::nullopt;
        return Make(Action::UndoCommit);
    case Operation::Forget:
        if (!composing || (!composer.CanForgetChosen() && !composer.CanHideChosen())) return std::nullopt;
        return Make(Action::ForgetChosen);
    case Operation::Reconvert:
        // The caller finds the text (JapaneseComposer::Reconvert).
        if (composing) return std::nullopt;
        return Make(Action::Reconvert);
    case Operation::InsertSpace:
    case Operation::InsertOtherSpace: {
        if (composing) return std::nullopt;
        const bool fullWidth = options.fullWidthSpace == (operation == Operation::InsertSpace);
        // A half-width space is the application's own.
        if (!fullWidth) return std::nullopt;
        auto command = Make(Action::InsertOutside);
        command.character = L'\x3000';
        return command;
    }
    case Operation::Nothing:
        return Make(Action::Nothing);
    default:
        // The mode's: the text service's.
        return std::nullopt;
    }
}

}  // namespace

std::optional<KeyCommand> TranslateKey(const JapaneseComposer& composer, const KeyPress& key,
                                       const KeyOptions& options) {
    const auto& keymap = options.keymap ? *options.keymap : keys::DefaultKeymap();
    keys::KeyChord chord = key.chord;
    // In vertical writing (vertical-rl), rotate arrow navigation 90 degrees
    // clockwise while composing so Up/Down move caret/phrases along the
    // vertical line (Shift+Up/Down resize) and Left/Right step candidates
    // across the right-to-left vertical columns.
    if (options.vertical && composer.IsComposing() && !chord.IsShortcut()) {
        switch (chord.key) {
        case Key::Up: chord.key = Key::Left; break;
        case Key::Down: chord.key = Key::Right; break;
        case Key::Left: chord.key = Key::Down; break;
        case Key::Right: chord.key = Key::Up; break;
        default: break;
        }
    }
    const auto states = KeyStatesNow(composer);
    for (const auto state : states.Span()) {
        const auto* row = keymap.Find(state, chord);
        if (!row) continue;
        // A mode key is the text service's.
        if (keys::IsModeOperation(row->operation)) return std::nullopt;
        if (auto command = Carry(row->operation, composer, options, key.repeat)) return command;
    }
    const bool composing = composer.IsComposing();
    // Shortcuts act on the committed text.
    if (chord.IsShortcut()) {
        if (!composing) return std::nullopt;
        return PassingOn();
    }
    // With the list active, 1-9 choose the numbered item (first page of
    // conversion candidates, or predictions once stepped into them).
    if (options.numberKeys && key.digit >= 1 && key.digit <= 9 && !key.Shift()) {
        if (composer.IsCandidateListOpen()) {
            // In the columns, unnumbered, a digit stays with the list.
            if (composer.FocusedSelection() >= std::max<std::size_t>(options.pageSize, 1)) return Make(Action::Nothing);
            const auto* candidates = composer.FocusedCandidates();
            const std::size_t index = static_cast<std::size_t>(key.digit - 1);
            if (candidates && index < candidates->size() && index < std::max<std::size_t>(options.pageSize, 1)) {
                auto command = Make(Action::SelectCandidate);
                command.index = index;
                return command;
            }
        } else if (composer.IsTyping() && composer.ChosenPrediction().has_value()) {
            const std::size_t index = static_cast<std::size_t>(key.digit - 1);
            if (index < composer.Predictions().size()) {
                auto command = Make(Action::ChooseRow);
                command.index = index;
                return command;
            }
        }
    }
    if (IsCaretKey(chord.key)) {
        if (!composing) return std::nullopt;
        return PassingOn();
    }
    if (key.character > 0x20 && key.character != 0x7F) {
        auto command = Make(Action::Insert);
        command.character = key.character;
        return command;
    }
    return std::nullopt;
}

KeyOutcome ApplyKey(JapaneseComposer& composer, const KeyCommand& command) {
    KeyOutcome outcome;
    switch (command.action) {
    case Action::ShowCandidates:
        composer.ShowCandidates();
        break;
    case Action::Reconvert:
        break;
    case Action::ForgetChosen:
        // A learned one is forgotten; one never learned is hidden.
        if (!composer.ForgetChosen()) outcome.hidden = composer.HideChosen();
        break;
    case Action::UndoCommit:
        if (const auto* text = composer.LastCommit()) {
            std::wstring committed = *text;
            if (composer.UndoCommit()) outcome.uncommitted = std::move(committed);
        }
        break;
    case Action::Insert:
        // After a conversion, typing on commits it and starts anew (live
        // conversion types on).
        if (composer.CommitsBeforeTyping()) outcome.committed = composer.Commit();
        composer.Insert(command.character);
        break;
    case Action::Backspace:
        composer.Backspace();
        break;
    case Action::Cancel:
        composer.StepBack();
        break;
    case Action::Convert:
        composer.Convert();
        break;
    case Action::CycleKana:
        composer.CycleKana();
        break;
    case Action::Transliterate:
        composer.Transliterate(command.form);
        break;
    case Action::NextCandidate:
        for (int i = 0; i < std::max(command.delta, 1); ++i) composer.NextCandidate();
        break;
    case Action::PreviousCandidate:
        for (int i = 0; i < std::max(command.delta, 1); ++i) composer.PreviousCandidate();
        break;
    case Action::MoveFocus:
        composer.MoveFocus(command.delta);
        break;
    case Action::Resize:
        composer.ResizeFocus(command.delta);
        break;
    case Action::SelectCandidate:
        composer.SelectCandidate(command.index);
        break;
    case Action::ChooseRow:
        if (composer.IsTyping()) {
            // A click on a prediction commits it (ignore stale out-of-bounds indices).
            if (command.index < composer.Predictions().size()) {
                composer.ChoosePrediction(command.index);
                outcome.committed = composer.Commit();
            }
        } else if (const auto* candidates = composer.FocusedCandidates();
                   candidates && command.index < candidates->size()) {
            const bool commitNow = composer.CommitsOnCandidateClick();
            composer.SelectCandidate(command.index);
            if (commitNow && composer.IsComposing()) {
                outcome.committed = composer.Commit();
            }
        }
        break;
    case Action::NextPrediction:
        composer.NextPrediction();
        break;
    case Action::PreviousPrediction:
        composer.PreviousPrediction();
        break;
    case Action::ClearPrediction:
        composer.ClearPredictionChoice();
        break;
    case Action::MoveCaret:
        composer.MoveCaret(command.delta);
        break;
    case Action::Delete:
        composer.Delete();
        break;
    case Action::Commit:
        outcome.committed = composer.IsComposing() ? composer.Commit() : std::wstring{};
        break;
    case Action::CommitToFocus:
        outcome.committed = composer.CommitToFocus();
        break;
    case Action::InsertOutside:
        outcome.outside = std::wstring(1, command.character);
        break;
    case Action::Nothing:
        break;
    }
    return outcome;
}

// Rows the same but for width (ＫＯＵＥＮ and KOUEN, ３千円 and 3千円, ｺｳｴﾝ
// and コウエン): the full-width ASCII one is the wider, the half-width
// katakana one and the ASCII one beside a full-width twin the narrower.
// Katakana and hiragana as usually written take no mark.
void MarkVariantForms(std::vector<CandidateList::Row>& rows, const KanjiSets* sets) {
    if (!sets || !sets->HasVariants()) return;
    std::unordered_set<std::wstring> texts;
    for (const auto& row : rows) texts.insert(row.text);
    for (auto& row : rows) {
        const auto standard = sets->StandardForm(row.text);
        if (!standard || !texts.contains(standard->text)) continue;
        row.oldForm = standard->kind == KanjiSets::VariantKind::Old;
        row.variantForm = !row.oldForm;
    }
}

void MarkWidths(std::vector<CandidateList::Row>& rows) {
    using Width = CandidateList::Row::Width;
    const auto has = [](const std::wstring& text, wchar_t from, wchar_t to) {
        return std::any_of(text.begin(), text.end(), [&](wchar_t c) { return c >= from && c <= to; });
    };
    std::vector<std::wstring> keys;
    keys.reserve(rows.size());
    for (const auto& row : rows) keys.push_back(ToHalfWidthKatakana(row.text));
    for (std::size_t i = 0; i < rows.size(); ++i) {
        bool twin = false;
        bool fullTwin = false;
        for (std::size_t j = 0; j < rows.size(); ++j) {
            if (j == i || keys[j] != keys[i] || rows[j].text == rows[i].text) continue;
            twin = true;
            fullTwin = fullTwin || has(rows[j].text, 0xFF01, 0xFF5E);
        }
        if (!twin) continue;
        if (has(rows[i].text, 0xFF01, 0xFF5E)) {
            rows[i].width = Width::Full;
        } else if (has(rows[i].text, 0xFF61, 0xFF9F) || (fullTwin && has(rows[i].text, 0x21, 0x7E))) {
            rows[i].width = Width::Half;
        }
    }
}

ListPage ListPageOf(std::size_t index, std::size_t size, std::size_t pageSize) noexcept {
    pageSize = std::max<std::size_t>(pageSize, 1);
    const std::size_t grid = kListColumns * pageSize;
    const std::size_t pages = size <= pageSize ? 1 : 1 + (size - pageSize + grid - 1) / grid;
    if (index < pageSize || size <= pageSize) return {0, std::min(pageSize, size), false, 0, pages};
    const std::size_t page = (index - pageSize) / grid;
    const std::size_t start = pageSize + page * grid;
    return {start, std::min(grid, size - start), true, page + 1, pages};
}

CandidateList CandidateListFor(const JapaneseComposer& composer, std::size_t pageSize, bool numberKeys) {
    pageSize = std::max<std::size_t>(pageSize, 1);
    CandidateList list;
    const auto& predictions = composer.Predictions();
    if (composer.IsTyping() && !predictions.empty()) {
        list.kind = CandidateList::Kind::Predictions;
        const bool showNumbers = numberKeys && composer.ChosenPrediction().has_value();
        for (std::size_t i = 0; i < predictions.size(); ++i) {
            const std::wstring text = composer.AllFullWidth() ? ToFullWidth(predictions[i].text) : predictions[i].text;
            const std::uint32_t num = showNumbers && i < 9 ? static_cast<std::uint32_t>(i + 1) : 0;
            list.rows.push_back({text, predictions[i].reading, num});
        }
        list.selected = composer.ChosenPrediction();
        list.count = list.rows.size();
        return list;
    }
    const auto* candidates = composer.FocusedCandidates();
    if (!composer.IsCandidateListOpen() || !candidates || candidates->empty()) return list;
    list.kind = CandidateList::Kind::Candidates;
    const std::wstring reading = composer.FocusedReading();
    const std::size_t numberedLimit = numberKeys ? std::min<std::size_t>(pageSize, 9) : 0;
    for (std::size_t i = 0; i < candidates->size(); ++i) {
        const auto& candidate = (*candidates)[i];
        // The first nine on the first page numbered; the rest and columns not.
        const bool typedStart = i > 0 && (*candidates)[i - 1].group != PhraseCandidate::Group::Typed &&
                                candidate.group == PhraseCandidate::Group::Typed;
        const bool chunkBoundary = i > 0 && (*candidates)[i - 1].chunk != candidate.chunk;
        const std::wstring text = composer.AllFullWidth() ? ToFullWidth(candidate.text) : candidate.text;
        list.rows.push_back({text, reading, static_cast<std::uint32_t>(i < numberedLimit ? i + 1 : 0),
                             candidate.slip || candidate.spellingCorrection || candidate.englishCorrection,
                             typedStart || chunkBoundary, candidate.asTyped,
                             candidate.slang, candidate.repeat});
    }
    if (!composer.AllFullWidth()) MarkWidths(list.rows);
    MarkVariantForms(list.rows, composer.KanjiSetsInUse());
    const std::size_t selected = std::min(composer.FocusedSelection(), candidates->size() - 1);
    list.selected = selected;
    const auto page = ListPageOf(selected, list.rows.size(), pageSize);
    list.pageStart = page.start;
    list.count = page.count;
    list.columnRows = page.columns ? pageSize : 0;
    list.page = page.index;
    list.pages = page.pages;
    return list;
}

}  // namespace tekito::japanese
