#include "Keys/Keymap.h"


#include <algorithm>
#include <array>
#include <cwctype>
#include <utility>

namespace tekito::keys {
namespace {

constexpr std::pair<Operation, std::wstring_view> kOperations[] = {
    {Operation::Convert, L"Convert"},
    {Operation::NextCandidate, L"NextCandidate"},
    {Operation::PreviousCandidate, L"PreviousCandidate"},
    {Operation::NextPage, L"NextPage"},
    {Operation::PreviousPage, L"PreviousPage"},
    {Operation::FirstCandidate, L"FirstCandidate"},
    {Operation::LastCandidate, L"LastCandidate"},
    {Operation::NextColumn, L"NextColumn"},
    {Operation::PreviousColumn, L"PreviousColumn"},
    {Operation::FocusLeft, L"FocusLeft"},
    {Operation::FocusRight, L"FocusRight"},
    {Operation::FocusFirst, L"FocusFirst"},
    {Operation::FocusLast, L"FocusLast"},
    {Operation::Shrink, L"Shrink"},
    {Operation::Grow, L"Grow"},
    {Operation::CaretLeft, L"CaretLeft"},
    {Operation::CaretRight, L"CaretRight"},
    {Operation::CaretStart, L"CaretStart"},
    {Operation::CaretEnd, L"CaretEnd"},
    {Operation::DeleteForward, L"DeleteForward"},
    {Operation::Backspace, L"Backspace"},
    {Operation::Cancel, L"Cancel"},
    {Operation::Commit, L"Commit"},
    {Operation::CommitToFocus, L"CommitToFocus"},
    {Operation::ShowCandidates, L"ShowCandidates"},
    {Operation::NextPrediction, L"NextPrediction"},
    {Operation::PreviousPrediction, L"PreviousPrediction"},
    {Operation::ClearPrediction, L"ClearPrediction"},
    {Operation::CycleKana, L"CycleKana"},
    {Operation::ToHiragana, L"ToHiragana"},
    {Operation::ToKatakana, L"ToKatakana"},
    {Operation::ToHalfKatakana, L"ToHalfKatakana"},
    {Operation::ToWideAlphanumeric, L"ToWideAlphanumeric"},
    {Operation::ToHalfAlphanumeric, L"ToHalfAlphanumeric"},
    {Operation::UndoCommit, L"UndoCommit"},
    {Operation::Forget, L"Forget"},
    {Operation::Reconvert, L"Reconvert"},
    {Operation::InsertSpace, L"InsertSpace"},
    {Operation::InsertOtherSpace, L"InsertOtherSpace"},
    {Operation::Nothing, L"Nothing"},
    {Operation::NextMode, L"NextMode"},
    {Operation::ToJapanese, L"ToJapanese"},
    {Operation::ToMix, L"ToMix"},
    {Operation::ToAuto, L"ToAuto"},
    {Operation::ToDirect, L"ToDirect"},
    {Operation::ToEnglish, L"ToEnglish"},
    {Operation::JapaneseOn, L"JapaneseOn"},
    {Operation::JapaneseOff, L"JapaneseOff"},
    {Operation::InputHiragana, L"InputHiragana"},
    {Operation::InputKatakana, L"InputKatakana"},
};

constexpr std::pair<KeyState, std::wstring_view> kStates[] = {
    {KeyState::Any, L"Any"},
    {KeyState::Idle, L"Idle"},
    {KeyState::Composing, L"Composing"},
    {KeyState::Composition, L"Composition"},
    {KeyState::Suggestion, L"Suggestion"},
    {KeyState::Prediction, L"Prediction"},
    {KeyState::LiveConversion, L"LiveConversion"},
    {KeyState::Conversion, L"Conversion"},
    {KeyState::CandidateList, L"CandidateList"},
    {KeyState::EnglishIdle, L"EnglishIdle"},
    {KeyState::EnglishWord, L"EnglishWord"},
    {KeyState::EnglishCandidates, L"EnglishCandidates"},
};

constexpr std::pair<InputMode, std::wstring_view> kModes[] = {
    {InputMode::Japanese, L"japanese"},
    {InputMode::Mixed, L"mix"},
    {InputMode::Convert, L"auto"},
    {InputMode::Direct, L"direct"},
};

bool SameName(std::wstring_view a, std::wstring_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(x) == std::towlower(y);
           });
}

std::wstring_view Trimmed(std::wstring_view text) noexcept {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' || text.front() == L'\r')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r')) text.remove_suffix(1);
    return text;
}

// The fields of a line: split at tabs, or at spaces when it has no tab.
std::vector<std::wstring_view> Fields(std::wstring_view line) {
    std::vector<std::wstring_view> fields;
    const wchar_t separator = line.find(L'\t') != std::wstring_view::npos ? L'\t' : L' ';
    std::size_t start = 0;
    while (start <= line.size()) {
        std::size_t end = line.find(separator, start);
        if (end == std::wstring_view::npos) end = line.size();
        const auto field = Trimmed(line.substr(start, end - start));
        if (!field.empty()) fields.push_back(field);
        start = end + 1;
    }
    return fields;
}

template <typename Line>
void ForEachLine(std::wstring_view text, Line line) {
    std::size_t number = 0;
    for (std::size_t start = 0; start <= text.size();) {
        std::size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) end = text.size();
        ++number;
        auto content = text.substr(start, end - start);
        if (const auto hash = content.find(L'#'); hash != std::wstring_view::npos) content = content.substr(0, hash);
        content = Trimmed(content);
        if (!content.empty()) line(number, content);
        start = end + 1;
    }
}

std::optional<Assignment> ReadRow(std::span<const std::wstring_view> fields) {
    if (fields.size() < 3 || fields.size() > 4) return std::nullopt;
    const auto state = ParseState(fields[0]);
    const auto chord = ParseChord(fields[1]);
    const auto operation = ParseOperation(fields[2]);
    if (!state || !chord || !operation) return std::nullopt;
    Assignment row{*state, *chord, *operation, {}};
    if (fields.size() == 4) row.argument = std::wstring(fields[3]);
    return row;
}

std::wstring RowText(const Assignment& row) {
    std::wstring text = std::wstring(StateName(row.state)) + L'\t' + ChordText(row.chord) + L'\t' +
                        std::wstring(OperationName(row.operation));
    if (!row.argument.empty()) text += L'\t' + row.argument;
    return text;
}

}  // namespace

std::wstring_view OperationName(Operation operation) noexcept {
    for (const auto& [op, name] : kOperations) {
        if (op == operation) return name;
    }
    return L"Nothing";
}

std::optional<Operation> ParseOperation(std::wstring_view name) noexcept {
    for (const auto& [op, text] : kOperations) {
        if (SameName(name, text)) return op;
    }
    return std::nullopt;
}

std::wstring_view StateName(KeyState state) noexcept {
    for (const auto& [s, name] : kStates) {
        if (s == state) return name;
    }
    return L"Any";
}

std::optional<KeyState> ParseState(std::wstring_view name) noexcept {
    for (const auto& [state, text] : kStates) {
        if (SameName(name, text)) return state;
    }
    return std::nullopt;
}

Keymap Keymap::Parse(std::wstring_view text, std::vector<std::size_t>* bad) {
    Keymap keymap;
    ForEachLine(text, [&](std::size_t number, std::wstring_view line) {
        const auto fields = Fields(line);
        if (auto row = ReadRow(fields)) {
            keymap.Assign(std::move(*row));
        } else if (bad) {
            bad->push_back(number);
        }
    });
    return keymap;
}

std::wstring Keymap::Text() const {
    std::wstring text;
    for (const auto& row : rows_) text += RowText(row) + L'\n';
    return text;
}

const Assignment* Keymap::Find(KeyState state, KeyChord chord) const noexcept {
    for (const auto& row : rows_) {
        if (row.state == state && row.chord == chord) return &row;
    }
    return nullptr;
}

const Assignment* Keymap::Find(std::span<const KeyState> states, KeyChord chord) const noexcept {
    for (const auto state : states) {
        if (const auto* row = Find(state, chord)) return row;
    }
    return nullptr;
}

void Keymap::Assign(Assignment row) {
    for (auto& existing : rows_) {
        if (existing.state == row.state && existing.chord == row.chord) {
            existing = std::move(row);
            return;
        }
    }
    rows_.push_back(std::move(row));
}

bool Keymap::Remove(KeyState state, KeyChord chord) {
    return std::erase_if(rows_, [&](const Assignment& row) { return row.state == state && row.chord == chord; }) > 0;
}

Keymap WithChanges(Keymap keymap, std::wstring_view changes) {
    ForEachLine(changes, [&](std::size_t, std::wstring_view line) {
        const wchar_t kind = line.front();
        auto fields = Fields(Trimmed(line.substr(1)));
        if (kind == L'+') {
            if (auto row = ReadRow(fields)) keymap.Assign(std::move(*row));
            return;
        }
        if (fields.size() < 2) return;
        const auto state = ParseState(fields[0]);
        const auto chord = ParseChord(fields[1]);
        if (!state || !chord) return;
        if (kind == L'-') {
            keymap.Remove(*state, *chord);
        } else if (kind == L'~' && fields.size() == 3) {
            if (const auto* row = keymap.Find(*state, *chord)) {
                auto changed = *row;
                changed.argument = std::wstring(fields[2]);
                keymap.Assign(std::move(changed));
            }
        }
    });
    return keymap;
}

std::wstring ChangesFrom(const Keymap& preset, const Keymap& edited) {
    std::wstring changes;
    for (const auto& row : preset.Rows()) {
        if (!edited.Find(row.state, row.chord)) {
            changes += L"-\t" + std::wstring(StateName(row.state)) + L'\t' + ChordText(row.chord) + L'\n';
        }
    }
    for (const auto& row : edited.Rows()) {
        const auto* before = preset.Find(row.state, row.chord);
        if (before && before->operation == row.operation && before->argument == row.argument) continue;
        changes += L"+\t" + RowText(row) + L'\n';
    }
    return changes;
}

std::vector<InputMode> ModeRound(std::wstring_view argument) {
    std::vector<InputMode> modes;
    for (std::size_t start = 0; start <= argument.size();) {
        std::size_t end = argument.find(L',', start);
        if (end == std::wstring_view::npos) end = argument.size();
        const auto name = Trimmed(argument.substr(start, end - start));
        for (const auto& [mode, text] : kModes) {
            if (SameName(name, text) && std::find(modes.begin(), modes.end(), mode) == modes.end()) modes.push_back(mode);
        }
        start = end + 1;
    }
    return modes;
}

std::wstring ModeRoundText(std::span<const InputMode> modes) {
    std::wstring text;
    for (const auto mode : modes) {
        for (const auto& [m, name] : kModes) {
            if (m != mode) continue;
            if (!text.empty()) text.push_back(L',');
            text += name;
        }
    }
    return text;
}

std::wstring ChangesForChoices(const KeyChoices& choices) {
    // The round: the modes switched to (bits 1 Japanese, 2 Mix, 4 Auto,
    // 8 Direct), in the order of the digits (1 Japanese ... 4 Direct).
    constexpr InputMode kByDigit[] = {InputMode::Japanese, InputMode::Mixed, InputMode::Convert, InputMode::Direct};
    std::array<int, 4> digits{1, 2, 3, 4};
    if (choices.switchOrder >= 1234 && choices.switchOrder <= 4321) {
        int order = choices.switchOrder;
        std::array<int, 4> read{};
        int seen = 0;
        bool valid = true;
        for (int i = 3; i >= 0; --i, order /= 10) {
            const int digit = order % 10;
            valid = valid && digit >= 1 && digit <= 4 && (seen & (1 << digit)) == 0;
            seen |= 1 << (digit & 7);
            read[static_cast<std::size_t>(i)] = digit;
        }
        if (valid) digits = read;
    }
    std::vector<InputMode> round;
    for (const int digit : digits) {
        if ((choices.switchModes & (1 << (digit - 1))) != 0) round.push_back(kByDigit[digit - 1]);
    }
    const std::wstring roundText = ModeRoundText(round);
    std::wstring changes;
    // The switch key: the keyboard's own (Hankaku/Zenkaku, Alt+` on a US
    // keyboard), Ctrl+Space, Ctrl+Shift+Space, a custom chord, or none.
    const bool ownKey = choices.toggleKey == 1;
    if (!ownKey) {
        changes += L"-\tAny\tHankakuZenkaku\n-\tAny\tShift+HankakuZenkaku\n-\tAny\tAlt+HankakuZenkaku\n-\tAny\tAlt+`\n";
    }
    std::wstring keyText;
    if (choices.toggleKey == 2) {
        keyText = L"Ctrl+Space";
    } else if (choices.toggleKey == 3) {
        keyText = L"Ctrl+Shift+Space";
    } else if (choices.toggleKey == 4) {
        if (const auto parsed = ParseChord(choices.customToggleKey)) keyText = ChordText(*parsed);
    }
    if (!keyText.empty()) changes += L"+\tAny\t" + keyText + L"\tNextMode\t" + roundText + L'\n';
    if (ownKey && roundText != L"japanese,mix,auto") {
        for (const auto* key : {L"HankakuZenkaku", L"Shift+HankakuZenkaku", L"Alt+HankakuZenkaku", L"Alt+`"}) {
            changes += L"~\tAny\t" + std::wstring(key) + L'\t' + roundText + L'\n';
        }
    }
    // An Alt pressed alone: to the mode chosen for it.
    if (choices.altSwitches) {
        constexpr std::wstring_view kTo[] = {L"ToJapanese", L"ToMix", L"ToAuto", L"ToDirect"};
        const auto alt = [&](std::wstring_view key, int mode) {
            if (mode >= 0 && mode < 4) changes += L"+\tAny\t" + std::wstring(key) + L'\t' + std::wstring(kTo[mode]) + L'\n';
        };
        alt(L"LeftAlt", choices.altLeftMode);
        alt(L"RightAlt", choices.altRightMode);
    }
    // Down arrow while typing a word in English Auto enters the candidate list
    // by default (in the presets); turning it off restores caret movement.
    if (!choices.englishDownSelectsCandidate) {
        changes += L"-\tEnglishWord\tDown\n-\tEnglishWord\tShift+Down\n";
    }
    return changes;
}

}  // namespace tekito::keys
