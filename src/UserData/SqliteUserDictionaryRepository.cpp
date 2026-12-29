#include "UserData/SqliteUserDictionaryRepository.h"
#include "UserData/UserDataEncryption.h"
#include "Foundation/DataPacks.h"
#include "Settings/SettingsSchema.h"

#include "sqlite3mc_amalgamation.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <string_view>
#include <filesystem>
#include <memory>
#include <new>
#include <utility>

namespace tekito::userdata {
namespace {

// How long a save waits for another application's save to finish: long
// enough for one save, short enough not to hold up the app being closed.
constexpr int kBusyTimeoutMs = 1000;

constexpr const char* kCreateSchema =
    // A new mark each time EraseAll empties the database (ErasedSince).
    "CREATE TABLE IF NOT EXISTS erasure (mark INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS user_dictionary ("
    "id INTEGER PRIMARY KEY NOT NULL,"
    "raw TEXT NOT NULL,"
    "candidate TEXT NOT NULL,"
    "policy_flags INTEGER NOT NULL DEFAULT 0,"
    "case_sensitive INTEGER NOT NULL DEFAULT 0,"
    "enabled INTEGER NOT NULL DEFAULT 1"
    ");"
    "CREATE TABLE IF NOT EXISTS settings ("
    "key TEXT PRIMARY KEY NOT NULL,"
    "value INTEGER NOT NULL"
    ");"
    // Settings kept as text (UserSettings::keyChanges).
    "CREATE TABLE IF NOT EXISTS text_settings ("
    "key TEXT PRIMARY KEY NOT NULL,"
    "value TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS user_learning ("
    "word TEXT PRIMARY KEY NOT NULL,"
    "candidate_selections INTEGER NOT NULL DEFAULT 0,"
    "raw_keeps INTEGER NOT NULL DEFAULT 0,"
    "undo_count INTEGER NOT NULL DEFAULT 0,"
    "changed_at INTEGER NOT NULL DEFAULT 0"
    ");"
    "CREATE TABLE IF NOT EXISTS user_learning_preferences ("
    "raw_text TEXT NOT NULL,"
    "candidate TEXT NOT NULL,"
    "alpha REAL NOT NULL DEFAULT 0,"
    "beta REAL NOT NULL DEFAULT 0,"
    "exposure INTEGER NOT NULL DEFAULT 0,"
    "direct_event_mass REAL NOT NULL DEFAULT 0,"
    "changed_at INTEGER NOT NULL DEFAULT 0,"
    "PRIMARY KEY(raw_text, candidate)"
    ");"
    "CREATE TABLE IF NOT EXISTS social_learning ("
    "trigger TEXT NOT NULL," 
    "candidate TEXT NOT NULL," 
    "alpha REAL NOT NULL DEFAULT 0," 
    "beta REAL NOT NULL DEFAULT 0," 
    "exposure INTEGER NOT NULL DEFAULT 0," 
    "direct_event_mass REAL NOT NULL DEFAULT 0," 
    "changed_at INTEGER NOT NULL DEFAULT 0,"
    "PRIMARY KEY(trigger, candidate)"
    ");"
    "CREATE TABLE IF NOT EXISTS japanese_learning ("
    "reading TEXT NOT NULL,"
    "surface TEXT NOT NULL,"
    "selections REAL NOT NULL DEFAULT 0,"
    "rejections REAL NOT NULL DEFAULT 0,"
    "last_used INTEGER NOT NULL DEFAULT 0,"
    "changed_at INTEGER NOT NULL DEFAULT 0,"
    "PRIMARY KEY (reading, surface)"
    ");"
    "CREATE TABLE IF NOT EXISTS mix_language ("
    "typed TEXT PRIMARY KEY NOT NULL,"
    "to_english REAL NOT NULL DEFAULT 0,"
    "to_japanese REAL NOT NULL DEFAULT 0,"
    "last_used INTEGER NOT NULL DEFAULT 0,"
    "changed_at INTEGER NOT NULL DEFAULT 0"
    ");"
    "CREATE TABLE IF NOT EXISTS japanese_user_words ("
    "reading TEXT NOT NULL,"
    "surface TEXT NOT NULL,"
    "kind TEXT NOT NULL,"
    "action TEXT NOT NULL DEFAULT 'first',"
    "PRIMARY KEY (reading, surface)"
    ");"
    "DROP TABLE IF EXISTS recent_conversions;"
    "CREATE TABLE IF NOT EXISTS conversion_history ("
    "id INTEGER PRIMARY KEY NOT NULL,"
    "reading TEXT NOT NULL,"
    "result TEXT NOT NULL,"
    "mode TEXT NOT NULL,"
    "at INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS excluded_apps ("
    "name TEXT PRIMARY KEY NOT NULL COLLATE NOCASE"
    ");";

// When each learned row last changed (changed_at), kept across the saves
// that write a table anew: its rows as they were, before the save.
struct ChangeColumns {
    const char* table;
    const char* keys[2];
    const char* values[4];  // what learning changes (not how often shown)
};
constexpr ChangeColumns kLearningTables[] = {
    {"user_learning", {"word", nullptr}, {"candidate_selections", "raw_keeps", "undo_count", nullptr}},
    {"user_learning_preferences", {"raw_text", "candidate"}, {"alpha", "beta", "direct_event_mass", nullptr}},
    {"social_learning", {"trigger", "candidate"}, {"alpha", "beta", "direct_event_mass", nullptr}},
    {"japanese_learning", {"reading", "surface"}, {"selections", "rejections", nullptr, nullptr}},
    {"mix_language", {"typed", nullptr}, {"to_english", "to_japanese", nullptr, nullptr}},
};

const ChangeColumns* LearningTable(std::string_view table) noexcept {
    for (const auto& columns : kLearningTables) {
        if (table == columns.table) return &columns;
    }
    return nullptr;
}

bool KeepChangeTimes(sqlite3* database, std::string_view table) noexcept {
    const std::string name(table);
    const std::string sql = "DROP TABLE IF EXISTS temp.before_" + name + "; CREATE TEMP TABLE before_" + name +
                            " AS SELECT * FROM main." + name + ";";
    return sqlite3_exec(database, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

// After the rows are written: a row as it was keeps its time, any other
// takes now.
bool StampChangeTimes(sqlite3* database, std::string_view table) noexcept {
    const auto* columns = LearningTable(table);
    if (!columns) return false;
    const std::string name(table);
    std::string same;
    for (const char* key : columns->keys) {
        if (key) same += std::string(same.empty() ? "" : " AND ") + "b." + key + " = main." + name + "." + key;
    }
    for (const char* value : columns->values) {
        if (value) same += std::string(" AND b.") + value + " IS main." + name + "." + value;
    }
    const auto now = static_cast<long long>(std::time(nullptr));
    const std::string sql = "UPDATE main." + name + " SET changed_at = COALESCE((SELECT b.changed_at FROM temp.before_" +
                            name + " b WHERE " + same + "), " + std::to_string(now) + "); DROP TABLE temp.before_" +
                            name + ";";
    return sqlite3_exec(database, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool BindText16(sqlite3_stmt* statement, int index, const std::wstring& value) noexcept {
    return sqlite3_bind_text16(statement, index, value.c_str(),
                               static_cast<int>(value.size() * sizeof(wchar_t)),
                               SQLITE_TRANSIENT) == SQLITE_OK;
}

// Ends the transaction BEGIN IMMEDIATE started: committed when `success`,
// else rolled back. A COMMIT that fails (busy, disk full) is rolled back
// too, so the next save can begin; never left open.
bool EndTransaction(sqlite3* database, bool success) noexcept {
    if (success && sqlite3_exec(database, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK) return true;
    if (!sqlite3_get_autocommit(database)) (void)sqlite3_exec(database, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
}

}  // namespace

SqliteUserDictionaryRepository::SqliteUserDictionaryRepository(
    std::filesystem::path databasePath)
    : databasePath_(std::move(databasePath)) {}

SqliteUserDictionaryRepository::~SqliteUserDictionaryRepository() {
    Close();
}

bool SqliteUserDictionaryRepository::Open() noexcept {
    if (database_) return true;

    try {
        if (databasePath_.has_parent_path()) {
            std::filesystem::create_directories(databasePath_.parent_path());
        }
    } catch (...) {
        return false;
    }

    // Encrypted or plain as the user asked, when no other process has it
    // open; then opened with its key when it is encrypted (or new and to be).
    SettleEncryption(databasePath_);
    {
        // Opened (the file held, by the first statement) while no change of
        // its encryption can begin in another process.
        const DatabaseOpening opening;
        std::error_code error;
        const bool fresh = !std::filesystem::is_regular_file(databasePath_, error) ||
                           std::filesystem::file_size(databasePath_, error) == 0;
        const bool locked = fresh ? EncryptionWanted(databasePath_) : DatabaseEncrypted(databasePath_);
        sqlite3* database = nullptr;
        if (sqlite3_open16(databasePath_.c_str(), &database) != SQLITE_OK ||
            (locked && !UnlockDatabase(database, databasePath_))) {
            if (database) sqlite3_close(database);
            return false;
        }
        database_ = database;
        // Every application with TEKITO open shares this file; when two save at
        // once, the second waits briefly instead of losing what it had to save.
        sqlite3_busy_timeout(database_, kBusyTimeoutMs);
        // Write-ahead logging: reading never waits for a save, and saves wait
        // only for each other (the mode stays with the file).
        sqlite3_exec(database_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    }
    if (!EnsureSchema()) {
        Close();
        return false;
    }
    eraseMark_ = EraseMark();
    return true;
}

std::int64_t SqliteUserDictionaryRepository::EraseMark() const noexcept {
    std::int64_t mark = 0;
    sqlite3_stmt* statement = nullptr;
    if (database_ && sqlite3_prepare_v2(database_, "SELECT mark FROM erasure LIMIT 1;", -1, &statement, nullptr) == SQLITE_OK) {
        if (sqlite3_step(statement) == SQLITE_ROW) mark = sqlite3_column_int64(statement, 0);
        sqlite3_finalize(statement);
    }
    return mark;
}

bool SqliteUserDictionaryRepository::ErasedSince() const noexcept { return EraseMark() != eraseMark_; }

bool SqliteUserDictionaryRepository::BeginWrite() noexcept {
    // The erase mark is read inside the transaction: another process
    // erasing everything between the check and the write cannot have this
    // one write back what it held.
    if (sqlite3_exec(database_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    if (!ErasedSince()) return true;
    (void)sqlite3_exec(database_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
}

void SqliteUserDictionaryRepository::Close() noexcept {
    if (!database_) return;
    sqlite3_close(database_);
    database_ = nullptr;
}

bool SqliteUserDictionaryRepository::Load(UserDictionary& dictionary) const noexcept {
    try {
    if (!database_) return false;

    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "SELECT id, raw, candidate, policy_flags, case_sensitive, enabled "
        "FROM user_dictionary ORDER BY id;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }

    UserDictionary loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* raw = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
        const auto* candidate = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 2));
        if (!raw || !candidate) {
            success = false;
            break;
        }

        UserDictionaryEntry entry;
        entry.id = static_cast<UserDictionaryEntryId>(sqlite3_column_int64(statement, 0));
        entry.raw = raw;
        entry.candidate = candidate;
        entry.policyFlags = static_cast<std::uint32_t>(sqlite3_column_int(statement, 3));
        entry.caseSensitive = sqlite3_column_int(statement, 4) != 0;
        entry.enabled = sqlite3_column_int(statement, 5) != 0;
        if (!loaded.Add(std::move(entry))) {
            success = false;
            break;
        }
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    if (success) dictionary = std::move(loaded);
    return success;
    } catch (...) {
        // Out of memory while loading: nothing loaded, rather than the
        // process ended (the function is noexcept).
        return false;
    }
}

bool SqliteUserDictionaryRepository::Save(const UserDictionary& dictionary) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;

    bool success = sqlite3_exec(database_, "DELETE FROM user_dictionary;", nullptr, nullptr,
                                nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO user_dictionary "
        "(id, raw, candidate, policy_flags, case_sensitive, enabled) "
        "VALUES (?, ?, ?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) {
        success = false;
    }

    if (success) {
        for (const auto& entry : dictionary.Entries()) {
            success = sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(entry.id)) == SQLITE_OK &&
                      BindText16(statement, 2, entry.raw) &&
                      BindText16(statement, 3, entry.candidate) &&
                      sqlite3_bind_int(statement, 4, static_cast<int>(entry.policyFlags)) == SQLITE_OK &&
                      sqlite3_bind_int(statement, 5, entry.caseSensitive ? 1 : 0) == SQLITE_OK &&
                      sqlite3_bind_int(statement, 6, entry.enabled ? 1 : 0) == SQLITE_OK &&
                      sqlite3_step(statement) == SQLITE_DONE;
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
            if (!success) break;
        }
    }
    if (statement) sqlite3_finalize(statement);

    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::LoadSettings(UserSettings& settings) const noexcept {
    try {
    if (!database_) return false;

    sqlite3_stmt* statement = nullptr;
    constexpr const char* query = "SELECT key, value FROM settings;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }

    // Every key as saved; SettingsFromStored reads them (SettingsSchema).
    std::map<std::string, int, std::less<>> stored;
    bool success = true;
    int stepResult = SQLITE_OK;
    while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* key = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        if (!key) {
            success = false;
            break;
        }
        stored[key] = sqlite3_column_int(statement, 1);
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    UserSettings loaded = SettingsFromStored(stored);

    if (success) {
        statement = nullptr;
        constexpr const char* appsQuery = "SELECT name FROM excluded_apps ORDER BY name;";
        if (sqlite3_prepare_v2(database_, appsQuery, -1, &statement, nullptr) != SQLITE_OK) {
            return false;
        }
        try {
            while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
                const auto* name = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
                if (name && *name) loaded.excludedApps.emplace_back(name);
            }
        } catch (...) {
            stepResult = SQLITE_NOMEM;
        }
        success = stepResult == SQLITE_DONE;
        sqlite3_finalize(statement);
    }
    if (success) {
        statement = nullptr;
        constexpr const char* textQuery = "SELECT key, value FROM text_settings WHERE key IN ('key_changes', 'custom_toggle_key');";
        if (sqlite3_prepare_v2(database_, textQuery, -1, &statement, nullptr) != SQLITE_OK) return false;
        while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto* keyText = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
            const auto* text = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
            if (!keyText || !text) continue;
            if (std::strcmp(keyText, "key_changes") == 0) {
                loaded.keyChanges = text;
            } else if (std::strcmp(keyText, "custom_toggle_key") == 0) {
                loaded.customToggleKey = text;
            }
        }
        success = stepResult == SQLITE_DONE;
        sqlite3_finalize(statement);
    }
    if (success) settings = std::move(loaded);
    return success;
    } catch (...) {
        // Out of memory while loading: nothing loaded, rather than the
        // process ended (the function is noexcept).
        return false;
    }
}

bool SqliteUserDictionaryRepository::SaveSettings(const UserSettings& settings) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;

    bool success = true;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO settings (key, value) VALUES (?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) {
        success = false;
    }

    const auto saveValue = [&](const char* key, int value) {
        if (!success) return;
        success = sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC) == SQLITE_OK &&
                  sqlite3_bind_int(statement, 2, value) == SQLITE_OK &&
                  sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_reset(statement);
        sqlite3_clear_bindings(statement);
    };
    for (const auto& setting : AllSettings()) saveValue(setting.stored, setting.get(settings));
    if (statement) sqlite3_finalize(statement);
    statement = nullptr;

    if (success) {
        success = sqlite3_exec(database_, "DELETE FROM excluded_apps;", nullptr, nullptr,
                               nullptr) == SQLITE_OK;
    }
    if (success) {
        constexpr const char* appsQuery =
            "INSERT OR IGNORE INTO excluded_apps (name) VALUES (?);";
        success = sqlite3_prepare_v2(database_, appsQuery, -1, &statement, nullptr) == SQLITE_OK;
        for (const auto& name : settings.excludedApps) {
            if (!success) break;
            if (name.empty()) continue;
            success = BindText16(statement, 1, name) && sqlite3_step(statement) == SQLITE_DONE;
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
        }
        if (statement) sqlite3_finalize(statement);
        statement = nullptr;
    }
    if (success) {
        constexpr const char* textQuery =
            "INSERT INTO text_settings (key, value) VALUES (?, ?) "
            "ON CONFLICT(key) DO UPDATE SET value = excluded.value;";
        success = sqlite3_prepare_v2(database_, textQuery, -1, &statement, nullptr) == SQLITE_OK;
        const auto saveText = [&](const char* key, const std::wstring& value) {
            if (!success) return;
            success = sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC) == SQLITE_OK &&
                      BindText16(statement, 2, value) && sqlite3_step(statement) == SQLITE_DONE;
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
        };
        saveText("key_changes", settings.keyChanges);
        saveText("custom_toggle_key", settings.customToggleKey);
        if (statement) sqlite3_finalize(statement);
    }

    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::SaveSettingValues(const UserSettings& settings,
                                                       std::span<const char* const> keys) noexcept {
    if (!database_) return false;
    if (keys.empty()) return true;
    if (!BeginWrite()) return false;

    bool success = true;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO settings (key, value) VALUES (?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) {
        success = false;
    }

    const auto all = AllSettings();
    for (const char* key : keys) {
        if (!success) break;
        if (!key) {
            success = false;
            break;
        }
        const auto it = std::find_if(all.begin(), all.end(), [&](const Setting& setting) {
            return setting.stored && std::strcmp(setting.stored, key) == 0;
        });
        if (it == all.end()) {
            success = false;
            break;
        }
        success = sqlite3_bind_text(statement, 1, it->stored, -1, SQLITE_STATIC) == SQLITE_OK &&
                  sqlite3_bind_int(statement, 2, it->get(settings)) == SQLITE_OK &&
                  sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_reset(statement);
        sqlite3_clear_bindings(statement);
    }
    if (statement) sqlite3_finalize(statement);

    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::LoadLearning(UserLearningStore& learning) const noexcept {
    try {
    if (!database_) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "SELECT word, candidate_selections, raw_keeps, undo_count FROM user_learning ORDER BY word;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) return false;

    UserLearningStore loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* word = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
        if (!word || !loaded.Add({word,
                                  static_cast<std::uint64_t>(sqlite3_column_int64(statement, 1)),
                                  static_cast<std::uint64_t>(sqlite3_column_int64(statement, 2)),
                                  static_cast<std::uint64_t>(sqlite3_column_int64(statement, 3))})) {
            success = false;
            break;
        }
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    statement = nullptr;
    if (success) {
        constexpr const char* preferenceQuery =
            "SELECT raw_text, candidate, alpha, beta, exposure, direct_event_mass, changed_at "
            "FROM user_learning_preferences ORDER BY raw_text, candidate;";
        if (sqlite3_prepare_v2(database_, preferenceQuery, -1, &statement, nullptr) != SQLITE_OK) {
            return false;
        }
        while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto* rawText = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
            const auto* candidate = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
            if (!rawText || !candidate ||
                !loaded.AddPreference({rawText, candidate,
                                       sqlite3_column_double(statement, 2),
                                       sqlite3_column_double(statement, 3),
                                       static_cast<std::uint64_t>(sqlite3_column_int64(statement, 4)),
                                       sqlite3_column_double(statement, 5),
                                       sqlite3_column_int64(statement, 6)})) {
                success = false;
                break;
            }
        }
        success = success && stepResult == SQLITE_DONE;
        sqlite3_finalize(statement);
    }
    if (success) learning = std::move(loaded);
    return success;
    } catch (...) {
        // Out of memory while loading: nothing loaded, rather than the
        // process ended (the function is noexcept).
        return false;
    }
}

bool SqliteUserDictionaryRepository::SaveLearning(const UserLearningStore& learning) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;
    bool success = KeepChangeTimes(database_, "user_learning") &&
                   KeepChangeTimes(database_, "user_learning_preferences") &&
                   sqlite3_exec(database_,
                                 "DELETE FROM user_learning;"
                                 "DELETE FROM user_learning_preferences;",
                                 nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO user_learning (word, candidate_selections, raw_keeps, undo_count) VALUES (?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) success = false;
    if (success) {
        for (const auto& entry : learning.Entries()) {
            success = BindText16(statement, 1, entry.word) &&
                      sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(entry.candidateSelections)) == SQLITE_OK &&
                      sqlite3_bind_int64(statement, 3, static_cast<sqlite3_int64>(entry.rawKeeps)) == SQLITE_OK &&
                      sqlite3_bind_int64(statement, 4, static_cast<sqlite3_int64>(entry.undoCount)) == SQLITE_OK &&
                      sqlite3_step(statement) == SQLITE_DONE;
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
            if (!success) break;
        }
    }
    if (statement) sqlite3_finalize(statement);
    statement = nullptr;
    if (success) {
        constexpr const char* preferenceQuery =
            "INSERT INTO user_learning_preferences "
            "(raw_text, candidate, alpha, beta, exposure, direct_event_mass) "
            "VALUES (?, ?, ?, ?, ?, ?);";
        if (sqlite3_prepare_v2(database_, preferenceQuery, -1, &statement, nullptr) != SQLITE_OK) {
            success = false;
        }
        if (success) {
            for (const auto& entry : learning.Preferences()) {
                success = BindText16(statement, 1, entry.rawText) &&
                          BindText16(statement, 2, entry.candidate) &&
                          sqlite3_bind_double(statement, 3, entry.alpha) == SQLITE_OK &&
                          sqlite3_bind_double(statement, 4, entry.beta) == SQLITE_OK &&
                          sqlite3_bind_int64(statement, 5,
                                             static_cast<sqlite3_int64>(entry.exposure)) == SQLITE_OK &&
                          sqlite3_bind_double(statement, 6, entry.directEventMass) == SQLITE_OK &&
                          sqlite3_step(statement) == SQLITE_DONE;
                sqlite3_reset(statement);
                sqlite3_clear_bindings(statement);
                if (!success) break;
            }
        }
        if (statement) sqlite3_finalize(statement);
    }
    success = success && StampChangeTimes(database_, "user_learning") &&
              StampChangeTimes(database_, "user_learning_preferences");
    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::ResetLearning() noexcept {
    return database_ && sqlite3_exec(database_,
                                     "DELETE FROM user_learning;"
                                     "DELETE FROM user_learning_preferences;",
                                     nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool SqliteUserDictionaryRepository::LoadSocialLearning(
    SocialLearningStore& learning) const noexcept {
    try {
    if (!database_) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "SELECT trigger, candidate, alpha, beta, exposure, direct_event_mass, changed_at "
        "FROM social_learning ORDER BY trigger, candidate;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) return false;
    SocialLearningStore loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* trigger = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
        const auto* candidate = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
        if (!trigger || !candidate || !loaded.Add({trigger, candidate,
                                                    sqlite3_column_double(statement, 2),
                                                    sqlite3_column_double(statement, 3),
                                                    static_cast<std::uint64_t>(sqlite3_column_int64(statement, 4)),
                                                    sqlite3_column_double(statement, 5),
                                                    sqlite3_column_int64(statement, 6)})) {
            success = false;
            break;
        }
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    if (success) learning = std::move(loaded);
    return success;
    } catch (...) {
        // Out of memory while loading: nothing loaded, rather than the
        // process ended (the function is noexcept).
        return false;
    }
}

bool SqliteUserDictionaryRepository::SaveSocialLearning(
    const SocialLearningStore& learning) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;
    bool success = KeepChangeTimes(database_, "social_learning") &&
                   sqlite3_exec(database_, "DELETE FROM social_learning;", nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO social_learning "
        "(trigger, candidate, alpha, beta, exposure, direct_event_mass) VALUES (?, ?, ?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) success = false;
    if (success) {
        for (const auto& entry : learning.Entries()) {
            success = BindText16(statement, 1, entry.trigger) && BindText16(statement, 2, entry.candidate) &&
                      sqlite3_bind_double(statement, 3, entry.alpha) == SQLITE_OK &&
                      sqlite3_bind_double(statement, 4, entry.beta) == SQLITE_OK &&
                      sqlite3_bind_int64(statement, 5, static_cast<sqlite3_int64>(entry.exposure)) == SQLITE_OK &&
                      sqlite3_bind_double(statement, 6, entry.directEventMass) == SQLITE_OK &&
                      sqlite3_step(statement) == SQLITE_DONE;
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
            if (!success) break;
        }
    }
    if (statement) sqlite3_finalize(statement);
    success = success && StampChangeTimes(database_, "social_learning");
    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::LoadJapaneseLearning(
    japanese::JapaneseLearningStore& learning) const noexcept {
    if (!database_) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "SELECT reading, surface, selections, rejections, last_used FROM japanese_learning;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) return false;
    japanese::JapaneseLearningStore loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    try {
        while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto* reading = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
            const auto* surface = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
            if (!reading || !surface ||
                !loaded.Add({reading, surface, sqlite3_column_double(statement, 2),
                             sqlite3_column_double(statement, 3),
                             static_cast<std::uint64_t>(sqlite3_column_int64(statement, 4))})) {
                success = false;
                break;
            }
        }
    } catch (...) {
        success = false;
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    // Mix: the chunks whose language the user put right.
    constexpr const char* languages = "SELECT typed, to_english, to_japanese, last_used FROM mix_language;";
    statement = nullptr;
    if (success && sqlite3_prepare_v2(database_, languages, -1, &statement, nullptr) != SQLITE_OK) success = false;
    try {
        while (success && (stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto* typed = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
            if (!typed || !loaded.AddLanguage({typed, sqlite3_column_double(statement, 1), sqlite3_column_double(statement, 2),
                                               static_cast<std::uint64_t>(sqlite3_column_int64(statement, 3))})) {
                success = false;
            }
        }
    } catch (...) {
        success = false;
    }
    success = success && stepResult == SQLITE_DONE;
    if (statement) sqlite3_finalize(statement);
    if (success) learning = std::move(loaded);
    return success;
}

bool SqliteUserDictionaryRepository::SaveJapaneseLearning(
    const japanese::JapaneseLearningStore& learning) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;
    bool success = KeepChangeTimes(database_, "japanese_learning") &&
                   sqlite3_exec(database_, "DELETE FROM japanese_learning;", nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT INTO japanese_learning (reading, surface, selections, rejections, last_used) "
        "VALUES (?, ?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) success = false;
    try {
        if (success) {
            for (const auto& entry : learning.Entries()) {
                success = BindText16(statement, 1, entry.reading) && BindText16(statement, 2, entry.surface) &&
                          sqlite3_bind_double(statement, 3, entry.selections) == SQLITE_OK &&
                          sqlite3_bind_double(statement, 4, entry.rejections) == SQLITE_OK &&
                          sqlite3_bind_int64(statement, 5, static_cast<sqlite3_int64>(entry.lastUsed)) == SQLITE_OK &&
                          sqlite3_step(statement) == SQLITE_DONE;
                sqlite3_reset(statement);
                sqlite3_clear_bindings(statement);
                if (!success) break;
            }
        }
    } catch (...) {
        success = false;
    }
    if (statement) sqlite3_finalize(statement);
    success = success && StampChangeTimes(database_, "japanese_learning");
    // Mix: the chunks whose language the user put right.
    success = success && KeepChangeTimes(database_, "mix_language") &&
              sqlite3_exec(database_, "DELETE FROM mix_language;", nullptr, nullptr, nullptr) == SQLITE_OK;
    statement = nullptr;
    constexpr const char* language =
        "INSERT INTO mix_language (typed, to_english, to_japanese, last_used) VALUES (?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, language, -1, &statement, nullptr) != SQLITE_OK) success = false;
    try {
        if (success) {
            for (const auto& correction : learning.Languages()) {
                success = BindText16(statement, 1, correction.keys) &&
                          sqlite3_bind_double(statement, 2, correction.toEnglish) == SQLITE_OK &&
                          sqlite3_bind_double(statement, 3, correction.toJapanese) == SQLITE_OK &&
                          sqlite3_bind_int64(statement, 4, static_cast<sqlite3_int64>(correction.lastUsed)) == SQLITE_OK &&
                          sqlite3_step(statement) == SQLITE_DONE;
                sqlite3_reset(statement);
                sqlite3_clear_bindings(statement);
                if (!success) break;
            }
        }
    } catch (...) {
        success = false;
    }
    if (statement) sqlite3_finalize(statement);
    success = success && StampChangeTimes(database_, "mix_language");
    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::AddRecentConversion(const RecentConversion& conversion, std::size_t keep) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    // Added and the list cut back to `keep` together, or neither: the list
    // never grows past what it keeps.
    if (!BeginWrite()) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* insert = "INSERT INTO conversion_history (reading, result, mode, at) VALUES (?, ?, ?, ?);";
    bool success = sqlite3_prepare_v2(database_, insert, -1, &statement, nullptr) == SQLITE_OK &&
                   BindText16(statement, 1, conversion.reading) && BindText16(statement, 2, conversion.text) &&
                   BindText16(statement, 3, conversion.mode) &&
                   sqlite3_bind_int64(statement, 4, conversion.time) == SQLITE_OK &&
                   sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    statement = nullptr;
    constexpr const char* trim =
        "DELETE FROM conversion_history WHERE id NOT IN (SELECT id FROM conversion_history ORDER BY id DESC LIMIT ?);";
    success = success && sqlite3_prepare_v2(database_, trim, -1, &statement, nullptr) == SQLITE_OK &&
              sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(keep)) == SQLITE_OK &&
              sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    return EndTransaction(database_, success);
}

bool SqliteUserDictionaryRepository::LoadRecentConversions(std::vector<RecentConversion>& conversions) const noexcept {
    if (!database_) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query = "SELECT id, reading, result, mode, at FROM conversion_history ORDER BY id DESC;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) return false;
    std::vector<RecentConversion> loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    try {
        while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto text = [&](int column) {
                const auto* value = static_cast<const wchar_t*>(sqlite3_column_text16(statement, column));
                return value ? std::wstring(value) : std::wstring{};
            };
            loaded.push_back({sqlite3_column_int64(statement, 0), text(1), text(2), text(3),
                              sqlite3_column_int64(statement, 4)});
        }
    } catch (...) {
        success = false;
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    if (success) conversions = std::move(loaded);
    return success;
}

bool SqliteUserDictionaryRepository::EraseAll() noexcept {
    if (!database_) return false;
    // Deleted rows overwritten with zeros, every table emptied, and the
    // write-ahead log folded in and truncated.
    if (sqlite3_exec(database_, "PRAGMA secure_delete = ON;", nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    std::vector<std::string> tables;
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_, "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%';",
                           -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    int step = SQLITE_ROW;
    while ((step = sqlite3_step(statement)) == SQLITE_ROW) {
        if (const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0))) tables.emplace_back(name);
    }
    sqlite3_finalize(statement);
    // Every table listed, or nothing is erased (a busy or damaged database
    // would stop the list part way).
    if (step != SQLITE_DONE) return false;
    bool success = sqlite3_exec(database_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK;
    for (const auto& table : tables) {
        if (!success) break;
        std::string quoted = "\"";
        for (const char c : table) quoted += c == '"' ? std::string("\"\"") : std::string(1, c);
        const std::string sql = "DELETE FROM " + quoted + "\";";
        success = sqlite3_exec(database_, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    // A new mark: processes that opened the database before it was erased
    // no longer write back what they hold (ErasedSince).
    std::int64_t mark = 0;
    sqlite3_randomness(sizeof(mark), &mark);
    if (mark == 0) mark = 1;
    if (success) {
        const std::string sql = "INSERT INTO erasure (mark) VALUES (" + std::to_string(mark) + ");";
        success = sqlite3_exec(database_, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    success = EndTransaction(database_, success);
    if (success) eraseMark_ = mark;
    (void)sqlite3_exec(database_, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr);
    return success;
}

bool SqliteUserDictionaryRepository::ForgetRecentConversion(std::int64_t id) noexcept {
    if (!database_) return false;
    if (id == 0) return sqlite3_exec(database_, "DELETE FROM conversion_history;", nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_, "DELETE FROM conversion_history WHERE id = ?;", -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    const bool success = sqlite3_bind_int64(statement, 1, id) == SQLITE_OK && sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    return success;
}

bool SqliteUserDictionaryRepository::LoadJapaneseUserWords(std::vector<japanese::UserWord>& words) const noexcept {
    if (!database_) return false;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query = "SELECT reading, surface, kind, action FROM japanese_user_words ORDER BY rowid;";
    if (sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) return false;
    std::vector<japanese::UserWord> loaded;
    bool success = true;
    int stepResult = SQLITE_OK;
    try {
        while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
            const auto* reading = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 0));
            const auto* surface = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 1));
            const auto* kindName = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 2));
            const auto* actionName = static_cast<const wchar_t*>(sqlite3_column_text16(statement, 3));
            if (!reading || !surface) continue;
            // A kind or action this version does not know is kept as a plain
            // noun given first.
            const auto kind = kindName ? japanese::KindFromName(kindName) : std::nullopt;
            const auto action = actionName ? japanese::ActionFromName(actionName) : std::nullopt;
            loaded.push_back({reading, surface, kind.value_or(japanese::UserWordKind::Noun),
                              action.value_or(japanese::UserWordAction::First)});
        }
    } catch (...) {
        success = false;
    }
    success = success && stepResult == SQLITE_DONE;
    sqlite3_finalize(statement);
    if (success) words = std::move(loaded);
    return success;
}

bool SqliteUserDictionaryRepository::SaveJapaneseUserWords(const std::vector<japanese::UserWord>& words) noexcept {
    if (!database_) return false;
    // Erased (uninstalled) since this was opened: what this process still
    // holds is not written back.
    if (!BeginWrite()) return false;
    bool success =
        sqlite3_exec(database_, "DELETE FROM japanese_user_words;", nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_stmt* statement = nullptr;
    constexpr const char* query =
        "INSERT OR REPLACE INTO japanese_user_words (reading, surface, kind, action) VALUES (?, ?, ?, ?);";
    if (success && sqlite3_prepare_v2(database_, query, -1, &statement, nullptr) != SQLITE_OK) success = false;
    try {
        if (success) {
            for (const auto& word : words) {
                success = BindText16(statement, 1, word.reading) && BindText16(statement, 2, word.surface) &&
                          BindText16(statement, 3, std::wstring(japanese::KindName(word.kind))) &&
                          BindText16(statement, 4, std::wstring(japanese::ActionName(word.action))) &&
                          sqlite3_step(statement) == SQLITE_DONE;
                sqlite3_reset(statement);
                sqlite3_clear_bindings(statement);
                if (!success) break;
            }
        }
    } catch (...) {
        success = false;
    }
    if (statement) sqlite3_finalize(statement);
    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::ResetJapaneseLearning() noexcept {
    return database_ && sqlite3_exec(database_, "DELETE FROM japanese_learning; DELETE FROM mix_language;", nullptr,
                                     nullptr, nullptr) == SQLITE_OK;
}

bool SqliteUserDictionaryRepository::DeleteLearningSince(std::int64_t since) noexcept {
    if (!database_ || sqlite3_exec(database_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    bool success = true;
    for (const auto& columns : kLearningTables) {
        sqlite3_stmt* statement = nullptr;
        const std::string sql = std::string("DELETE FROM ") + columns.table + " WHERE changed_at >= ?;";
        success = sqlite3_prepare_v2(database_, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
                  sqlite3_bind_int64(statement, 1, since) == SQLITE_OK && sqlite3_step(statement) == SQLITE_DONE;
        if (statement) sqlite3_finalize(statement);
        if (!success) break;
    }
    success = EndTransaction(database_, success);
    return success;
}

bool SqliteUserDictionaryRepository::ResetSocialLearning() noexcept {
    return database_ && sqlite3_exec(database_, "DELETE FROM social_learning;", nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool SqliteUserDictionaryRepository::IsOpen() const noexcept {
    return database_ != nullptr;
}

bool SqliteUserDictionaryRepository::EnsureSchema() noexcept {
    if (!database_ || sqlite3_exec(database_, kCreateSchema, nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    // Tables from before a column was added get it.
    // When each learned row last changed (DeleteLearningSince); rows from
    // before count as older than any time asked for.
    for (const auto& columns : kLearningTables) {
        bool hasChanged = false;
        sqlite3_stmt* info = nullptr;
        const std::string pragma = std::string("PRAGMA table_info(") + columns.table + ");";
        if (sqlite3_prepare_v2(database_, pragma.c_str(), -1, &info, nullptr) == SQLITE_OK) {
            while (sqlite3_step(info) == SQLITE_ROW) {
                const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(info, 1));
                if (name && std::strcmp(name, "changed_at") == 0) hasChanged = true;
            }
            sqlite3_finalize(info);
        }
        const std::string add = std::string("ALTER TABLE ") + columns.table + " ADD COLUMN changed_at INTEGER NOT NULL DEFAULT 0;";
        if (!hasChanged && sqlite3_exec(database_, add.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    }
    bool hasAction = false;
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_, "PRAGMA table_info(japanese_user_words);", -1, &statement, nullptr) ==
        SQLITE_OK) {
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
            if (name && std::strcmp(name, "action") == 0) hasAction = true;
        }
        sqlite3_finalize(statement);
    }
    return hasAction || sqlite3_exec(database_,
                                     "ALTER TABLE japanese_user_words ADD COLUMN action TEXT NOT NULL DEFAULT 'first';",
                                     nullptr, nullptr, nullptr) == SQLITE_OK;
}

std::filesystem::path DefaultUserDatabasePath() {
    const auto root = UserDataRoot();
    return root.empty() ? root : root / L"user.db";
}

std::unique_ptr<IUserDataRepository> CreateDefaultUserDataRepository() noexcept {
    const auto path = DefaultUserDatabasePath();
    if (path.empty()) return nullptr;
    return std::unique_ptr<IUserDataRepository>(
        new (std::nothrow) SqliteUserDictionaryRepository(path));
}

}  // namespace tekito::userdata
