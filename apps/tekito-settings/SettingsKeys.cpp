// The page's requests about the keys: the keymap as the text service
// builds it (the preset, the simple rows' choices, the user's changes),
// and the user's changes to it (Article 3).

#include "apps/tekito-settings/SettingsApp.h"

#include "Settings/KeySettings.h"
#include "UserData/KeyboardLayout.h"

namespace tekito::settings {

namespace {

std::wstring RowJson(const tekito::keys::Assignment& row) {
    return L"{\"state\":\"" + JsonEscape(tekito::keys::StateName(row.state)) + L"\",\"key\":\"" +
           JsonEscape(tekito::keys::ChordText(row.chord)) + L"\",\"op\":\"" +
           JsonEscape(tekito::keys::OperationName(row.operation)) + L"\",\"arg\":\"" + JsonEscape(row.argument) +
           L"\"";
}

}  // namespace

tekito::keys::Layout SettingsApp::KeyLayout() const {
    return tekito::userdata::UsesJapaneseKeyboard(settings_.keyboardType) ? tekito::keys::Layout::Japanese
                                                                         : tekito::keys::Layout::Us;
}

// The rows in use, each saying whether it is the user's own, and the rows
// of the preset the user took away.
std::wstring SettingsApp::KeysJson() const {
    const auto layout = KeyLayout();
    const auto base = tekito::userdata::KeymapBase(settings_, layout);
    const auto keymap = tekito::keys::WithChanges(base, settings_.keyChanges);
    std::wstring json = L"{\"rows\":[";
    bool first = true;
    for (const auto& row : keymap.Rows()) {
        const auto* preset = base.Find(row.state, row.chord);
        json += std::wstring(first ? L"" : L",") + RowJson(row) + L",\"own\":" +
                (preset && *preset == row ? L"false" : L"true") + L"}";
        first = false;
    }
    json += L"],\"removed\":[";
    first = true;
    for (const auto& row : base.Rows()) {
        if (keymap.Find(row.state, row.chord)) continue;
        json += std::wstring(first ? L"" : L",") + RowJson(row) + L"}";
        first = false;
    }
    return json + L"]}";
}

// `changes` (from a settings code) kept as they are: the key settings and
// switch key the code sets may come after them, and the keymap reads them
// over whatever those are (lines that do not read are passed over). Only
// a size no keymap needs is refused.
std::wstring SettingsApp::KeyChangesRead(std::wstring_view changes) const {
    constexpr std::size_t kMost = 64 * 1024;
    return changes.size() > kMost ? settings_.keyChanges : std::wstring(changes);
}

bool SettingsApp::HandleKeysRequest(const std::wstring& type, const std::wstring& requestId, const WebMessage& message) {
    if (type != L"keys.assign" && type != L"keys.remove" && type != L"keys.restore" && type != L"keys.reset") return false;
    const auto layout = KeyLayout();
    const auto base = tekito::userdata::KeymapBase(settings_, layout);
    auto keymap = tekito::keys::WithChanges(base, settings_.keyChanges);
    const auto state = tekito::keys::ParseState(message.String(L"state"));
    const auto chord = tekito::keys::ParseChord(message.String(L"key"));
    bool done = true;
    if (type == L"keys.assign") {
        const auto operation = tekito::keys::ParseOperation(message.String(L"op"));
        auto argument = message.String(L"arg");
        if (operation == tekito::keys::Operation::NextMode) {
            argument = tekito::keys::ModeRoundText(tekito::keys::ModeRound(argument));
            if (argument.empty()) done = false;
        } else {
            argument.clear();
        }
        done = done && state && chord && chord->key != tekito::keys::Key::None && operation;
        if (done) {
            // An edited row: the one it was is taken away first.
            const auto fromState = tekito::keys::ParseState(message.String(L"fromState"));
            const auto fromChord = tekito::keys::ParseChord(message.String(L"fromKey"));
            if (fromState && fromChord) (void)keymap.Remove(*fromState, *fromChord);
            keymap.Assign({*state, *chord, *operation, argument});
        }
    } else if (type == L"keys.remove") {
        done = state && chord && keymap.Remove(*state, *chord);
    } else if (type == L"keys.restore") {
        // The preset's row back, or none where the preset has none.
        done = state && chord;
        if (done) {
            if (const auto* preset = base.Find(*state, *chord)) {
                keymap.Assign(*preset);
            } else {
                (void)keymap.Remove(*state, *chord);
            }
        }
    } else {
        keymap = base;
    }
    if (!done) {
        Reply(requestId, false, Text(L"The key could not be changed.", L"キーを変更できませんでした。"));
        return true;
    }
    const auto previous = settings_.keyChanges;
    settings_.keyChanges = tekito::keys::ChangesFrom(base, keymap);
    if (!SaveSettings()) {
        settings_.keyChanges = previous;
        Reply(requestId, false, Text(L"Settings could not be saved.", L"設定を保存できませんでした。"));
        return true;
    }
    Reply(requestId, true);
    return true;
}

}  // namespace tekito::settings
