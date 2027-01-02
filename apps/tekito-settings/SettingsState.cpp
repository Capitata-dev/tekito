// What the page is sent: the settings and every list, as JSON.

#include "apps/tekito-settings/SettingsApp.h"

#include "Settings/LookPresets.h"

#include <cmath>

namespace tekito::settings {

std::wstring SettingsApp::DataPacksJson() {
    if (!dataPacksJson_.empty()) return dataPacksJson_;
    const auto root = tekito::DataPackRoot();
    std::wstring json = L"[";
    const auto add = [&](const DataPackInfo& pack, const wchar_t* group, bool& valid) {
        tekito::userdata::DataPackStatus status;
        valid = tekito::userdata::ValidateDataPack(tekito::FindDataPack(root, pack.folder), status);
        if (json.size() > 1) json += L',';
        const auto path = status.packPath.empty() ? tekito::FindDataPack(root, pack.folder) : status.packPath;
        const auto name = status.displayName.empty() ? std::wstring(pack.label) : status.displayName;
        json += L"{\"displayName\":\"" + JsonEscape(name) + L"\",\"group\":\"" + group +
                L"\",\"valid\":" + std::wstring(valid ? L"true" : L"false") + L",\"version\":\"" +
                JsonEscape(status.version) + L"\",\"packPath\":\"" + JsonEscape(path.wstring()) +
                L"\",\"reason\":\"" + JsonEscape(status.reason) + L"\",\"source\":\"" +
                JsonEscape(status.source) + L"\",\"license\":\"" + JsonEscape(status.license) +
                L"\",\"noticePath\":\"" + JsonEscape(status.noticePath.wstring()) + L"\"}";
    };
    std::size_t validCount = 0;
    for (const auto& pack : kDataPacks) {
        bool valid = false;
        add(pack, L"english", valid);
        if (valid) ++validCount;
    }
    // Japanese is on only with its required packs; missing optional
    // ones leave it on with less.
    std::size_t japaneseCount = 0;
    japaneseAvailable_ = true;
    for (std::size_t i = 0; i < std::size(kJapaneseDataPacks); ++i) {
        bool valid = false;
        add(kJapaneseDataPacks[i], L"japanese", valid);
        if (valid) ++japaneseCount;
        if (!valid && i < kJapaneseRequiredPacks) japaneseAvailable_ = false;
    }
    dataPackSummary_ = std::to_wstring(validCount) + L" / " + std::to_wstring(std::size(kDataPacks));
    japaneseDataSummary_ =
        std::to_wstring(japaneseCount) + L" / " + std::to_wstring(std::size(kJapaneseDataPacks));
    dataPacksJson_ = json + L']';
    return dataPacksJson_;
}

// The mode Settings shows and sets: the Japanese profile's when Japanese
// is installed, otherwise the English profile's.
const wchar_t* SettingsApp::CurrentModeName() {
    (void)DataPacksJson();
    if (!runtime_) return L"auto";
    if (japaneseAvailable_) {
        const auto mode = runtime_->JapaneseMode();
        if (mode == tekito::InputMode::Mixed) {
            return settings_.mix.enabled ? L"mixed" : settings_.japanese.enabled ? L"japanese" : L"auto";
        }
        if (mode == tekito::InputMode::Japanese && !settings_.japanese.enabled) {
            return settings_.mix.enabled ? L"mixed" : L"auto";
        }
        return mode == tekito::InputMode::Japanese ? L"japanese"
               : mode == tekito::InputMode::Direct ? L"direct"
                                                   : L"auto";
    }
    return runtime_->Mode() == tekito::InputMode::Direct ? L"direct" : L"auto";
}

std::wstring SettingsApp::DictionaryJson() const {
    std::wstring json = L"[";
    for (const auto& entry : dictionary_.Entries()) {
        if (json.size() > 1) json += L',';
        json += L"{\"id\":" + std::to_wstring(entry.id) + L",\"raw\":\"" +
                JsonEscape(entry.raw) + L"\",\"candidate\":\"" + JsonEscape(entry.candidate) +
                L"\",\"type\":\"Word\",\"policy\":\"" +
                JsonEscape(PolicyName(entry.policyFlags)) + L"\"}";
    }
    return json + L']';
}

// The user's changes to the romaji table, each with the pack's own row.
std::wstring SettingsApp::RomajiJson() const {
    std::wstring json = L"[";
    const auto* pack = PackRomaji();
    for (const auto& change : tekito::japanese::RomajiTable::ReadChanges(tekito::japanese::UserRomajiFile())) {
        const auto* standard = pack ? pack->PackRule(change.input) : nullptr;
        if (json.size() > 1) json += L',';
        json += L"{\"input\":\"" + JsonEscape(change.input) + L"\",\"output\":\"" + JsonEscape(change.output) +
                L"\",\"pending\":\"" + JsonEscape(change.pending) + L"\",\"standard\":\"" +
                JsonEscape(standard ? standard->output : std::wstring()) + L"\"}";
    }
    return json + L']';
}

// What TEKITO learned, each item on its own for Settings to list and
// forget: Japanese conversions (most recent first), English choices and
// words. Read again from the store, as the input method keeps it.
std::wstring SettingsApp::LearnedJson() const {
    std::wstring json = L"[";
    const auto add = [&](std::wstring_view kind, std::wstring_view key, std::wstring_view value,
                         std::wstring_view how, double count) {
        if (json.size() > 1) json += L',';
        json += L"{\"kind\":\"" + JsonEscape(std::wstring(kind)) + L"\",\"key\":\"" + JsonEscape(std::wstring(key)) +
                L"\",\"value\":\"" + JsonEscape(std::wstring(value)) + L"\",\"how\":\"" + std::wstring(how) +
                L"\",\"count\":" + std::to_wstring(static_cast<long long>(count + 0.5)) + L"}";
    };
    if (!repository_) return L"[]";
    tekito::japanese::JapaneseLearningStore japanese;
    if (repository_->LoadJapaneseLearning(japanese)) {
        auto entries = japanese.Entries();
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.lastUsed > b.lastUsed; });
        for (const auto& entry : entries) add(L"ja", entry.reading, entry.surface, L"chosen", entry.selections);
        // Mix: chunks put right to the other language.
        for (const auto& correction : japanese.Languages()) {
            const double net = correction.toEnglish - correction.toJapanese;
            if (net != 0) add(L"mix", correction.keys, {}, net > 0 ? L"english" : L"japanese", std::abs(net));
        }
    }
    tekito::UserLearningStore english;
    if (repository_->LoadLearning(english)) {
        std::vector<tekito::UserLearningPreference> preferences(english.Preferences().begin(), english.Preferences().end());
        std::sort(preferences.begin(), preferences.end(), [](const auto& a, const auto& b) { return a.exposure > b.exposure; });
        for (const auto& preference : preferences) {
            const bool undone = english.Undone(preference.rawText, preference.candidate);
            add(L"en", preference.rawText, preference.candidate, undone ? L"undone" : L"chosen", preference.alpha);
        }
        for (const auto& entry : english.Entries()) {
            const auto how = entry.undoCount > entry.candidateSelections ? L"undone"
                             : entry.rawKeeps > entry.candidateSelections ? L"kept"
                                                                          : L"chosen";
            add(L"word", entry.word, {}, how,
                static_cast<double>(entry.candidateSelections + entry.rawKeeps + entry.undoCount));
        }
    }
    return json + L']';
}

// The latest conversions, newest first, for reporting a wrong one.
std::wstring SettingsApp::RecentJson() const {
    std::wstring json = L"[";
    std::vector<tekito::userdata::RecentConversion> recent;
    if (repository_ && repository_->LoadRecentConversions(recent)) {
        for (const auto& item : recent) {
            if (json.size() > 1) json += L',';
            json += L"{\"id\":" + std::to_wstring(item.id) + L",\"reading\":\"" + JsonEscape(item.reading) +
                    L"\",\"text\":\"" + JsonEscape(item.text) + L"\",\"mode\":\"" + JsonEscape(item.mode) +
                    L"\",\"time\":" + std::to_wstring(item.time) + L"}";
        }
    }
    return json + L']';
}

// The settings that change how Japanese mode or Mix (`mixed`) converts,
// one per line, for a report of a wrong conversion or a bug.
std::wstring SettingsApp::ReportSettings(bool mixed) const {
    const auto onOff = [](bool on) { return on ? L"on" : L"off"; };
    const wchar_t* keyboards[] = {L"detect", L"JIS", L"US"};
    const wchar_t* digits[] = {L"half-width", L"full-width", L"one digit full-width"};
    const wchar_t* numbers[] = {L"as typed", L"half-width", L"full-width", L"one digit full-width", L"kanji",
                                L"official"};
    const wchar_t* kanji[] = {L"all", L"joyo + jinmei", L"joyo", L"kyoiku"};
    const auto& s = settings_;
    const auto& o = tekito::userdata::ModeOptions(s, mixed);
    std::wstring text;
    text += L"Mode: " + std::wstring(mixed ? L"Mix" : L"Japanese") + L"\n";
    text += L"Live conversion: " + std::wstring(onOff(o.liveConversion)) + L"\n";
    text += L"Refine on pause: " + std::wstring(onOff(o.liveRefine)) + L"\n";
    text += L"Sentence check: " + std::wstring(onOff(o.sentenceCheck)) + L"\n";
    text += L"Slip auto-apply: " + std::wstring(onOff(o.slipAutoApply)) + L"\n";
    text += L"Predictions: " + std::wstring(onOff(o.prediction)) + L"\n";
    text += L"English without spaces: " + std::wstring(onOff(o.spacelessEnglish)) + L"\n";
    if (mixed) {
        text += L"Mix English correction: " + std::wstring(onOff(s.mix.correction)) + L"\n";
    } else {
        text += L"Kana input: " + std::wstring(onOff(s.japanese.kanaInput)) + L"\n";
    }
    text += L"Keyboard: " + std::wstring(keyboards[std::clamp(s.keyboardType, 0, 2)]) + L"\n";
    if (o.allFullWidth) text += L"All full-width: on\n";
    text += L"Digits: " + std::wstring(digits[std::clamp(o.digitWidth, 0, 2)]) + L"\n";
    text += L"Converted numbers: " + std::wstring(numbers[std::clamp(o.numberStyle, 0, 5)]) + L"\n";
    text += L"Kanji: " + std::wstring(kanji[std::clamp(o.kanjiRange, 0, 3)]);
    if (o.kanjiRange == 3) text += L" (grade " + std::to_wstring(o.kanjiGrade) + L")";
    if (o.kanjiRange != 0 && o.kanjiNames) text += L" + jinmei";
    text += L"\n";
    const auto romaji = tekito::japanese::RomajiTable::ReadChanges(tekito::japanese::UserRomajiFile());
    text += L"Romaji table: " + (romaji.empty() ? std::wstring(L"standard") : std::to_wstring(romaji.size()) + L" changes");
    return text;
}

// UTF-8, percent-encoded for a URL's query.
std::wstring SettingsApp::QueryEncoded(std::wstring_view text) {
    std::string utf8;
    if (!text.empty()) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                             nullptr, nullptr);
        utf8.resize(static_cast<std::size_t>(size));
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), size, nullptr,
                            nullptr);
    }
    std::wstring out;
    constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    for (const unsigned char c : utf8) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::wstring SettingsApp::JapaneseWordsJson() const {
    std::wstring json = L"[";
    for (const auto& word : japaneseWords_) {
        if (json.size() > 1) json += L',';
        json += L"{\"reading\":\"" + JsonEscape(word.reading) + L"\",\"surface\":\"" + JsonEscape(word.surface) +
                L"\",\"kind\":\"" + JsonEscape(tekito::japanese::KindName(word.kind)) + L"\",\"action\":\"" +
                JsonEscape(tekito::japanese::ActionName(word.action)) + L"\"}";
    }
    return json + L']';
}

// "--page <name>" on the command line opens that page (the desktop
// companion's menu). With
// Settings already open, the open window is sent it (kOpenPage).
std::wstring SettingsApp::StartPageHash() {
    static constexpr std::wstring_view kPages[] = {L"general", L"conversion", L"slips", L"notation", L"candidates", L"keys",
                                                    L"dictionary", L"all", L"about", L"japanese", L"mixed", L"auto"};
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::wstring hash;
    for (int i = 1; arguments && i + 1 < count; ++i) {
        if (std::wstring_view(arguments[i]) != L"--page") continue;
        for (const auto page : kPages) {
            if (page == arguments[i + 1]) hash = L"#" + std::wstring(page);
        }
    }
    if (arguments) LocalFree(arguments);
    return hash;
}

std::wstring SettingsApp::SettingsStateJson() {
    const auto mode = CurrentModeName();
    const auto registeredDll = RegisteredTsfDll();
    const auto tsf = !registeredDll.empty() && std::filesystem::exists(registeredDll) ? L"Loaded" : L"Unavailable";
    const auto packs = DataPacksJson();
    // Every setting the table names (SettingsSchema), then what is not
    // one of them.
    std::wstring json = L"{\"version\":\"" + std::wstring(kVersion) + L"\",\"settings\":{" +
                        tekito::userdata::SettingsJsonMembers(settings_);
    // Secret mode lives in the session's shared state, never saved.
    json += L",\"secretMode\":";
    json += runtime_ && runtime_->Secret() ? L"true" : L"false";
    json += L",\"excludedApps\":" + NameListJson(settings_.excludedApps);
    // The user's own key changes (the keys.* requests change them).
    json += L",\"keyChanges\":\"" + JsonEscape(settings_.keyChanges) + L"\"";
    json += L",\"customToggleKey\":\"" + JsonEscape(settings_.customToggleKey) + L"\"";
    json += L",\"builtInExcludedApps\":" +
            NameListJson({std::begin(tekito::userdata::kBuiltInExcludedApps),
                          std::end(tekito::userdata::kBuiltInExcludedApps)});
    // The defaults, for All settings and the settings code.
    json += L"},\"defaults\":{" + tekito::userdata::SettingsJsonMembers(tekito::userdata::UserSettings{}) +
            L",\"secretMode\":false,\"excludedApps\":[],\"keyChanges\":\"\",\"customToggleKey\":\"\"";
    json += L"},\"mode\":\"" + std::wstring(mode) + L"\",\"runtime\":{\"tsf\":\"" +
            tsf + L"\",\"dataPacks\":\"" + dataPackSummary_ + L"\",\"japaneseData\":\"" +
            japaneseDataSummary_ + L"\",\"japanese\":" + (japaneseAvailable_ ? L"true" : L"false") +
            L",\"japaneseKeyboard\":" +
            (tekito::userdata::UsesJapaneseKeyboard(settings_.keyboardType) ? L"true" : L"false");
    // Windows' own input settings Settings can change.
    json += std::wstring(L",\"ctrlShiftSwitches\":") + (CtrlShiftSwitches() ? L"true" : L"false") +
            L",\"tekitoDefault\":" + ((IsTekito(DefaultKeyboard()) || HasTekitoInputMethodOverride()) ? L"true" : L"false") +
            L",\"defaultSaved\":" +
            (ReadUserString(kTekitoWindowsKey, L"PreviousDefault") ? L"true" : L"false") +
            L",\"canTurnOffDefault\":" + ((HasOtherKeyboard() || HasTekitoInputMethodOverride()) ? L"true" : L"false") +
            L",\"englishProfileEnabled\":" + (HasKeyboardTip(kEnglishTip) ? L"true" : L"false");
    if (!japaneseAvailable_) {
        // What adding Japanese downloads, when Settings can.
        const auto info = ReadJapaneseDataInfo();
        json += L",\"japaneseDataBytes\":" + std::to_wstring(info ? info->bytes : 0) + L",\"japaneseAddable\":" +
                (info ? L"true" : L"false") + L",\"japaneseInstalling\":" + (japaneseInstalling_ ? L"true" : L"false") +
                L",\"japaneseDataError\":\"" + JsonEscape(japaneseDataError_) + L"\"";
    }
    json += L"},\"learning\":{\"enabled\":";
    json += settings_.learningEnabled ? L"true" : L"false";
    json += L",\"count\":" + std::to_wstring(learning_.Entries().size() + learning_.PreferenceCount()) + L"},\"dictionary\":";
    json += DictionaryJson();
    json += L",\"japaneseWords\":" + JapaneseWordsJson();
    json += L",\"romaji\":" + RomajiJson();
    json += L",\"keys\":" + KeysJson();
    json += L",\"keyboardLayout\":" + KeyboardLayoutJson();
    json += L",\"packs\":" + packs;
    json += L",\"postalCodes\":" + PostalCodesJson();
    json += L",\"aiModels\":" + AiModelsJson();
    json += L",\"encryption\":" + EncryptionJson();
    json += L",\"lookPresets\":" + tekito::userdata::LookPresetsJson();
    json += L",\"appearance\":{\"accent\":\"" + AccentColorHex() + L"\",\"systemLanguage\":\"" +
            std::wstring(tekito::userdata::UseJapaneseUi(0) ? L"ja" : L"en") + L"\"}}";
    return json;
}

std::wstring SettingsApp::NameListJson(const std::vector<std::wstring>& names) {
    std::wstring json = L"[";
    for (const auto& name : names) {
        if (json.size() > 1) json += L',';
        json += L'"' + JsonEscape(name) + L'"';
    }
    return json + L']';
}

std::wstring SettingsApp::AiModelsJson() const {
    std::wstring json = L"{";
    const wchar_t* names[] = {L"light", L"strong"};
    for (std::size_t i = 0; i < std::size(kAiModels); ++i) {
        // An older version there: downloading it again replaces it
        // (and what runs it, when it is older).
        const auto root = AiDataRoot();
        const bool installed = tekito::userdata::AiModelPackInstalled(kAiModels[i].pack, root);
        const bool modelOld = installed && AiPackOutdated(kAiModels[i], root);
        const bool runtimeOld = installed && tekito::userdata::AiRuntimeInstalled(root) &&
                                AiPackOutdated(AiRuntimeFor(root), root);
        const auto updateBytes = (modelOld ? kAiModels[i].bytes : 0ull) +
                                 (runtimeOld ? AiRuntimeFor(root).bytes : 0ull);
        json += std::wstring(i ? L"," : L"") + L"\"" + names[i] + L"\":{\"installed\":" +
                (installed ? L"true" : L"false") + L",\"bytes\":" + std::to_wstring(kAiModels[i].bytes) +
                L",\"update\":" + (updateBytes ? L"true" : L"false") + L",\"updateBytes\":" +
                std::to_wstring(updateBytes) + L"}";
    }
    json += std::wstring(L",\"runtime\":{\"installed\":") +
            (tekito::userdata::AiRuntimeInstalled(AiDataRoot()) ? L"true" : L"false") +
            L",\"bytes\":" + std::to_wstring(kAiRuntime.bytes) + L",\"windowsMl\":" +
            (tekito::userdata::AiRuntimeHasWindowsMl(AiDataRoot()) ? L"true" : L"false") +
            L",\"windowsMlBytes\":" + std::to_wstring(kAiRuntimeWindowsMl.bytes) + L",\"windowsMlDownloading\":" +
            (windowsMlDownloading_ ? L"true" : L"false") + L"}";
    json += L",\"downloading\":" + std::to_wstring(aiDownloading_) + L",\"error\":\"" + JsonEscape(aiError_) + L"\"";
    // Where it can run: the GPUs (ids as the setting keeps them) and
    // whether there is an NPU, looked up once.
    static const auto gpus = AiGpus();
    static const bool npu = HasNpu();
    json += L",\"gpus\":[";
    for (std::size_t i = 0; i < gpus.size(); ++i) {
        json += std::wstring(i ? L"," : L"") + L"{\"id\":" + std::to_wstring(static_cast<int>(gpus[i].first)) +
                L",\"name\":\"" + JsonEscape(gpus[i].second) + L"\"}";
    }
    json += std::wstring(L"],\"npu\":") + (npu ? L"true" : L"false") + L",\"npuPreparing\":" +
            (npuPreparing_ ? L"true" : L"false") + L",\"npuError\":\"" + JsonEscape(npuError_) + L"\"}";
    return json;
}

std::wstring SettingsApp::PostalCodesJson() const {
    const auto installed = tekito::userdata::InstalledPostalCodes(PostalCodeDirectory());
    if (!installed) return L"{\"installed\":false}";
    return L"{\"installed\":true,\"version\":\"" + JsonEscape(installed->version) + L"\",\"count\":" +
           std::to_wstring(installed->count) + L"}";
}

// Encryption of the user's database: asked for, and done.
std::wstring SettingsApp::EncryptionJson() {
    const auto path = tekito::userdata::DefaultUserDatabasePath();
    return std::wstring(L"{\"wanted\":") + (tekito::userdata::EncryptionWanted(path) ? L"true" : L"false") +
           L",\"encrypted\":" + (tekito::userdata::DatabaseEncrypted(path) ? L"true" : L"false") + L"}";
}

}  // namespace tekito::settings
