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
        pending.push_back(key);
        const auto hit = table->Lookup(pending);
        if (hit.hasLonger) return;
        if (hit.rule) {
            const std::size_t kept = pending.ends_with(hit.rule->pending) ? hit.rule->pending.size() : 0;
            Emit(out, pending.substr(0, pending.size() - kept), hit.rule->output);
            pending = hit.rule->pending;
            return;
        }
        pending.pop_back();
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
    units.reserve(keys.size());
    std::wstring pending;
    for (const wchar_t key : keys) ReadRomajiKey(&table, pending, key, units);
    FlushRomaji(&table, pending, units);
    std::vector<RomajiToken> tokens;
    tokens.reserve(units.size());
    for (auto& unit : units) {
        const bool leftover = std::any_of(unit.kana.begin(), unit.kana.end(), [](wchar_t c) {
            return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
                   (c >= L'\xFF21' && c <= L'\xFF3A') || (c >= L'\xFF41' && c <= L'\xFF5A');
        });
        tokens.push_back({unit.keys.size(), std::move(unit.kana), leftover});
    }
    return tokens;
}

void ReadRomajiKana(const RomajiTable& table, std::wstring_view keys, std::wstring& out) {
    std::wstring pending;
    const auto flushOnce = [&](auto&& self, auto&& readKey) -> void {
        if (pending.empty()) return;
        const std::wstring kept = std::move(pending);
        pending.clear();
        for (std::size_t length = kept.size(); length > 0; --length) {
            const std::wstring_view head(kept.data(), length);
            const RomajiRule* rule = table.Find(head);
            if (!rule || !rule->pending.empty()) continue;
            out += rule->output;
            for (const wchar_t rest : std::wstring_view(kept).substr(length)) readKey(readKey, self, rest);
            return;
        }
        out.push_back(kept[0]);
        for (const wchar_t rest : std::wstring_view(kept).substr(1)) readKey(readKey, self, rest);
    };
    const auto readKey = [&](auto&& self, auto&& flush, wchar_t key) -> void {
        for (int guard = 0; guard < 64; ++guard) {
            pending.push_back(key);
            const auto hit = table.Lookup(pending);
            if (hit.hasLonger) return;
            if (hit.rule) {
                out += hit.rule->output;
                pending = hit.rule->pending;
                return;
            }
            pending.pop_back();
            if (pending.empty()) {
                out.push_back(key);
                return;
            }
            flush(flush, self);
        }
        out.push_back(key);
    };
    for (const wchar_t key : keys) readKey(readKey, flushOnce, key);
    for (int guard = 0; guard < 64 && !pending.empty(); ++guard) flushOnce(flushOnce, readKey);
    if (!pending.empty()) out += pending;
}

void ReadRomajiReadable(const RomajiTable& table, std::wstring_view keys,
                        const std::function<void(std::size_t, std::wstring_view)>& onToken) {
    const auto isLeftover = [](std::wstring_view s) noexcept {
        for (const wchar_t c : s) {
            if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
                (c >= L'\xFF21' && c <= L'\xFF3A') || (c >= L'\xFF41' && c <= L'\xFF5A')) {
                return true;
            }
        }
        return false;
    };
    std::wstring pending;
    bool stopped = false;
    const auto emit = [&](std::size_t keyCount, std::wstring_view kana) {
        if (stopped) return;
        if (isLeftover(kana)) {
            stopped = true;
            return;
        }
        onToken(keyCount, kana);
    };
    const auto flushOnce = [&](auto&& self, auto&& readKey) -> void {
        if (stopped || pending.empty()) return;
        const std::wstring kept = std::move(pending);
        pending.clear();
        for (std::size_t length = kept.size(); length > 0; --length) {
            const std::wstring_view head(kept.data(), length);
            const RomajiRule* rule = table.Find(head);
            if (!rule || !rule->pending.empty()) continue;
            emit(length, rule->output);
            for (const wchar_t rest : std::wstring_view(kept).substr(length)) {
                if (stopped) return;
                readKey(readKey, self, rest);
            }
            return;
        }
        emit(1, std::wstring_view(kept.data(), 1));
        for (const wchar_t rest : std::wstring_view(kept).substr(1)) {
            if (stopped) return;
            readKey(readKey, self, rest);
        }
    };
    const auto readKey = [&](auto&& self, auto&& flush, wchar_t key) -> void {
        if (stopped) return;
        for (int guard = 0; guard < 64; ++guard) {
            pending.push_back(key);
            const auto hit = table.Lookup(pending);
            if (hit.hasLonger) return;
            if (hit.rule) {
                const std::size_t kept = pending.ends_with(hit.rule->pending) ? hit.rule->pending.size() : 0;
                const std::size_t used = pending.size() - kept;
                pending = hit.rule->pending;
                emit(used, hit.rule->output);
                return;
            }
            pending.pop_back();
            if (pending.empty()) {
                emit(1, std::wstring_view(&key, 1));
                return;
            }
            flush(flush, self);
            if (stopped) return;
        }
        emit(1, std::wstring_view(&key, 1));
    };
    for (const wchar_t key : keys) {
        readKey(readKey, flushOnce, key);
        if (stopped) return;
    }
    for (int guard = 0; guard < 64 && !stopped && !pending.empty(); ++guard) flushOnce(flushOnce, readKey);
    if (!stopped && !pending.empty()) emit(pending.size(), pending);
}

}  // namespace tekito::japanese
