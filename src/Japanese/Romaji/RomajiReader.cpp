#include "Japanese/Romaji/RomajiReader.h"

#include "Japanese/Text/KanaText.h"
#include "Japanese/Romaji/RomajiTable.h"

#include <utility>

namespace tekito::japanese {
namespace {

void Emit(std::vector<RomajiUnit>& out, std::wstring keys, std::wstring kana) {
    out.push_back({std::move(keys), std::move(kana)});
}

// Settles the pending keys once: the longest leading run that is a row
// becomes its kana, and the rest is read again.
void FlushOnce(const RomajiTable* table, std::wstring& pending, std::vector<RomajiUnit>& out) {
    if (pending.empty()) return;
    const std::wstring keys = std::move(pending);
    pending.clear();
    for (std::size_t length = keys.size(); length > 0; --length) {
        const std::wstring_view head(keys.data(), length);
        const RomajiRule* rule = table ? table->Find(head) : nullptr;
        // A rule that leaves keys pending cannot settle anything here.
        if (!rule || !rule->pending.empty()) continue;
        Emit(out, std::wstring(head), rule->output);
        for (const wchar_t rest : std::wstring_view(keys).substr(length)) ReadRomajiKey(table, pending, rest, out);
        return;
    }
    Emit(out, keys.substr(0, 1), keys.substr(0, 1));
    for (const wchar_t rest : std::wstring_view(keys).substr(1)) ReadRomajiKey(table, pending, rest, out);
}

}  // namespace

void ReadRomajiKey(const RomajiTable* table, std::wstring& pending, wchar_t key, std::vector<RomajiUnit>& out) {
    if (!table) {
        Emit(out, std::wstring(1, key), std::wstring(1, key));
        return;
    }
    // Each pass either settles the key or shortens the pending keys, so this
    // ends; the bound only guards against a malformed table.
    for (int guard = 0; guard < 64; ++guard) {
        std::wstring keys = pending + key;
        if (table->HasLongerInput(keys)) {
            pending = std::move(keys);
            return;
        }
        if (const RomajiRule* rule = table->Find(keys)) {
            const std::size_t kept = keys.ends_with(rule->pending) ? rule->pending.size() : 0;
            Emit(out, keys.substr(0, keys.size() - kept), rule->output);
            pending = rule->pending;
            return;
        }
        if (pending.empty()) {
            // Not in the table at all (a capital letter, say): as typed.
            Emit(out, std::wstring(1, key), std::wstring(1, key));
            return;
        }
        FlushOnce(table, pending, out);
    }
    Emit(out, std::wstring(1, key), std::wstring(1, key));
}

void FlushRomaji(const RomajiTable* table, std::wstring& pending, std::vector<RomajiUnit>& out) {
    for (int guard = 0; guard < 64 && !pending.empty(); ++guard) FlushOnce(table, pending, out);
    if (!pending.empty()) {
        Emit(out, pending, pending);
        pending.clear();
    }
}

std::vector<RomajiToken> ReadRomaji(const RomajiTable& table, std::wstring_view keys) {
    std::vector<RomajiUnit> units;
    std::wstring pending;
    for (const wchar_t key : keys) ReadRomajiKey(&table, pending, key, units);
    FlushRomaji(&table, pending, units);
    std::vector<RomajiToken> tokens;
    tokens.reserve(units.size());
    for (auto& unit : units) {
        const bool leftover = LeftoverLetters(ToFullWidthAscii(unit.kana)) > 0;
        tokens.push_back({unit.keys.size(), std::move(unit.kana), leftover});
    }
    return tokens;
}

}  // namespace tekito::japanese
