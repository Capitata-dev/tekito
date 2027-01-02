// The page's requests about settings, modes, apps left alone, learning,
// recent conversions, encryption and Windows.

#include "apps/tekito-settings/SettingsApp.h"

#include "Keys/KeyChord.h"
#include "Settings/LookPresets.h"
#include "UserData/LiveWords.h"

#include <fstream>

namespace tekito::settings {

bool SettingsApp::HandleSettingsRequest(const std::wstring& type, const std::wstring& requestId, const WebMessage& message) {
    if (type == L"settings.get") {
        Reply(requestId, true);
    } else if (type == L"settings.set") {
        const auto key = message.String(L"key");
        const bool value = message.Bool(L"value");
        const int integerValue = static_cast<int>(message.Number(L"value"));
        const auto previous = settings_;
        bool known = true;
        const auto* setting = tekito::userdata::FindSetting(key);
        if (key == L"secretMode") {
            // Not a saved setting: the session's.
            if (runtime_) runtime_->SetSecret(value);
        } else if (key == L"keyChanges") {
            // The user's key changes as a settings code carries them: only
            // the lines that read, as changes to the preset.
            settings_.keyChanges = KeyChangesRead(message.String(L"value"));
        } else if (key == L"customToggleKey") {
            const auto raw = message.String(L"value");
            if (raw.empty()) {
                settings_.customToggleKey.clear();
            } else if (const auto parsed = tekito::keys::ParseChord(raw)) {
                settings_.customToggleKey = tekito::keys::ChordText(*parsed);
            } else {
                known = false;
            }
        } else if (!setting) {
            known = false;
        } else if (key == L"aiModel" && integerValue > 0 &&
                   !tekito::userdata::AiModelPackInstalled(kAiModels[std::clamp(integerValue, 1, 2) - 1].pack, AiDataRoot())) {
            // Only a model that is there (Settings downloads it first).
            known = false;
        } else {
            setting->set(settings_, setting->isSwitch ? (value ? 1 : 0) : integerValue);
            // Turned on: shown, even if it was put away before.
            if (key == L"desktopCompanion" && value) settings_.companionShown = true;
            // Off: the kept conversions go too (0: all of them).
            if (key == L"keepRecentConversions" && !value && repository_) (void)repository_->ForgetRecentConversion(0);
        }
        if (!known) {
            settings_ = previous;
            Reply(requestId, false, Text(L"Unknown setting or startup entry could not be updated.", L"この設定は変更できません。"));
        } else if (!SaveSettings()) {
            settings_ = previous;
            Reply(requestId, false, Text(L"Settings could not be saved.", L"設定を保存できませんでした。"));
        } else {
            if (key == L"uiLanguage") SetWindowTextW(hwnd_, WindowTitle());
            // The companion leaves by itself when it is turned off.
            if (key == L"desktopCompanion" && settings_.desktopCompanion != previous.desktopCompanion) {
                SetCompanionAtStartup(settings_.desktopCompanion);
                if (settings_.desktopCompanion) StartCompanion();
            }
            // The English profile's keyboard layout is part of its
            // registration, which needs administrator rights.
            if (key == L"keyboardType" && settings_.keyboardType != previous.keyboardType) {
                ReregisterInputMethod();
            }
            // Turning Japanese on starts typing Japanese; turning it off
            // leaves Japanese for the English mode used last.
            if (key == L"japaneseEnabled" && japaneseAvailable_ &&
                settings_.japanese.enabled != previous.japanese.enabled) {
                std::wstring ignored;
                (void)SetCurrentJapaneseMode(settings_.japanese.enabled ? tekito::InputMode::Japanese
                                                                       : settings_.japaneseProfileEnglishMode,
                                             ignored);
            }
            // Mix turned off while in it: back to Japanese.
            if (key == L"mixedTypingEnabled" && !settings_.mix.enabled && runtime_ &&
                runtime_->JapaneseMode() == tekito::InputMode::Mixed) {
                std::wstring ignored;
                (void)SetCurrentJapaneseMode(tekito::InputMode::Japanese, ignored);
            }
            Reply(requestId, true);
        }
    } else if (type == L"settings.lookPreset") {
        // A look preset: its look settings at once (LookPresets).
        const int preset = static_cast<int>(message.Number(L"value"));
        const auto previous = settings_;
        if (preset < 0 || preset >= tekito::userdata::kLookPresetCount) {
            Reply(requestId, false, Text(L"Unknown setting or startup entry could not be updated.", L"この設定は変更できません。"));
        } else {
            tekito::userdata::ApplyLookPreset(settings_, static_cast<tekito::userdata::LookPreset>(preset));
            if (SaveSettings()) {
                Reply(requestId, true);
            } else {
                settings_ = previous;
                Reply(requestId, false, Text(L"Settings could not be saved.", L"設定を保存できませんでした。"));
            }
        }
    } else if (type == L"mode.set") {
        std::wstring error;
        const auto value = message.String(L"value");
        const auto mode = value == L"direct"     ? tekito::InputMode::Direct
                          : value == L"japanese" ? tekito::InputMode::Japanese
                          : value == L"mixed"    ? tekito::InputMode::Mixed
                                                 : tekito::InputMode::Convert;
        (void)DataPacksJson();
        const bool saved = mode == tekito::InputMode::Japanese && !settings_.japanese.enabled ? false
                           : mode == tekito::InputMode::Mixed && !settings_.mix.enabled ? false
                           : japaneseAvailable_ ? SetCurrentJapaneseMode(mode, error)
                           : tekito::TypesJapanese(mode) ? false
                                                         : SetCurrentMode(mode, error);
        Reply(requestId, saved, error);
    } else if (type == L"excludedApps.add") {
        std::wstring error;
        const bool added = AddExcludedApp(message.String(L"name"), error);
        Reply(requestId, added, error);
    } else if (type == L"excludedApps.browse") {
        const auto path = ChooseExecutable();
        std::wstring error;
        const bool added = path.empty() || AddExcludedApp(path.wstring(), error);
        Reply(requestId, added, error);
    } else if (type == L"excludedApps.remove") {
        const auto name = message.String(L"name");
        const auto previous = settings_;
        std::erase_if(settings_.excludedApps, [&](const std::wstring& other) {
            return _wcsicmp(other.c_str(), name.c_str()) == 0;
        });
        if (!SaveSettings()) {
            settings_ = previous;
            Reply(requestId, false, Text(L"The app list could not be saved.", L"アプリの一覧を保存できませんでした。"));
        } else {
            Reply(requestId, true);
        }
    } else if (type == L"learning.clear") {
        // Clears everything learned from the user's choices: word
        // preferences and the expressions they tend to pick.
        if (!repository_ || !repository_->ResetLearning() || !repository_->ResetSocialLearning()) {
            Reply(requestId, false, Text(L"Learning data could not be reset.", L"学習データを消去できませんでした。"));
        } else {
            learning_.Reset();
            runtime_->NotifyLearningChanged();
            Reply(requestId, true);
        }
    } else if (type == L"learning.clearSince") {
        // What was learned or changed in the last hour, or today.
        const bool today = message.String(L"range") == L"today";
        std::int64_t since = static_cast<std::int64_t>(std::time(nullptr)) - 3600;
        if (today) {
            std::tm local{};
            const std::time_t now = std::time(nullptr);
            localtime_s(&local, &now);
            local.tm_hour = local.tm_min = local.tm_sec = 0;
            since = static_cast<std::int64_t>(std::mktime(&local));
        }
        if (!repository_ || !repository_->DeleteLearningSince(since)) {
            Reply(requestId, false, Text(L"Learning data could not be deleted.", L"学習データを削除できませんでした。"));
        } else {
            tekito::UserLearningStore reloaded;
            if (repository_->LoadLearning(reloaded)) learning_ = std::move(reloaded);
            runtime_->NotifyLearningChanged();
            Reply(requestId, true);
        }
    } else if (type == L"japaneseLearning.clear") {
        // Only what was learned from Japanese conversion; English
        // learning has its own button.
        if (!repository_ || !repository_->ResetJapaneseLearning()) {
            Reply(requestId, false, Text(L"Learning data could not be reset.", L"学習データを消去できませんでした。"));
        } else {
            runtime_->NotifyLearningChanged();
            Reply(requestId, true);
        }
    } else if (type == L"recent.list") {
        Reply(requestId, true, {}, L",\"items\":" + RecentJson());
    } else if (type == L"recent.forget") {
        const auto id = static_cast<std::int64_t>(message.Number(L"id"));
        if (!repository_ || !repository_->ForgetRecentConversion(id)) {
            Reply(requestId, false, Text(L"It could not be deleted.", L"削除できませんでした。"));
            return true;
        }
        Reply(requestId, true, {}, L",\"items\":" + RecentJson());
    } else if (type == L"recent.report") {
        // The conversion in the issue form, to review and send in the
        // browser; nothing is sent from here.
        const auto id = static_cast<std::int64_t>(message.Number(L"id"));
        std::vector<tekito::userdata::RecentConversion> recent;
        const auto found = repository_ && repository_->LoadRecentConversions(recent)
                               ? std::find_if(recent.begin(), recent.end(), [&](const auto& item) { return item.id == id; })
                               : recent.end();
        if (found == recent.end()) {
            Reply(requestId, false, Text(L"That conversion is gone.", L"その変換はもうありません。"));
            return true;
        }
        std::wstring url = L"https://github.com/Capitata-dev/tekito/issues/new?template=wrong-conversion.yml";
        url += L"&reading=" + QueryEncoded(found->reading) + L"&got=" + QueryEncoded(found->text);
        const std::string_view version = TEKITO_VERSION_STRING;
        url += L"&mode=" + QueryEncoded(found->mode) +
               L"&version=" + QueryEncoded(std::wstring(version.begin(), version.end())) +
               L"&settings=" + QueryEncoded(ReportSettings(found->mode == L"Mix"));
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        Reply(requestId, true);
    } else if (type == L"feedback.open") {
        // A bug report (with the version and settings) or a request,
        // to write and send in the browser; the project and its
        // releases. Nothing is sent from here.
        const auto kind = message.String(L"kind");
        const std::string_view version = TEKITO_VERSION_STRING;
        std::wstring url = L"https://github.com/Capitata-dev/tekito";
        if (kind == L"bug") {
            url += L"/issues/new?template=bug-report.yml&version=" +
                   QueryEncoded(std::wstring(version.begin(), version.end())) +
                   L"&settings=" + QueryEncoded(ReportSettings(runtime_ && runtime_->JapaneseMode() == tekito::InputMode::Mixed));
        } else if (kind == L"feature") {
            url += L"/issues/new?template=feature-request.yml";
        } else if (kind == L"releases") {
            url += L"/releases";
        }
        const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The page could not be opened.", L"ページを開けませんでした。"));
    } else if (type == L"learning.list") {
        Reply(requestId, true, {}, L",\"items\":" + LearnedJson());
    } else if (type == L"learning.forget") {
        const auto kind = message.String(L"kind");
        const auto key = message.String(L"key");
        const auto value = message.String(L"value");
        bool saved = false;
        if (kind == L"ja" || kind == L"mix") {
            tekito::japanese::JapaneseLearningStore japanese;
            saved = repository_->LoadJapaneseLearning(japanese) &&
                    (kind == L"mix" ? japanese.ForgetLanguage(key) : japanese.Forget(key, value)) &&
                    repository_->SaveJapaneseLearning(japanese);
        } else {
            tekito::UserLearningStore english;
            saved = repository_->LoadLearning(english) &&
                    (kind == L"word" ? english.ForgetWord(key) : english.Forget(key, value)) &&
                    repository_->SaveLearning(english);
            if (saved) learning_ = std::move(english);
        }
        if (!saved) {
            Reply(requestId, false, Text(L"It could not be forgotten.", L"消去できませんでした。"));
            return true;
        }
        runtime_->NotifyLearningChanged();
        Reply(requestId, true, {}, L",\"items\":" + LearnedJson());
    } else if (type == L"encryption.enable" || type == L"encryption.renew") {
        // Settings lets go of the database first, so it changes now when
        // no app typing with TEKITO has it open.
        const auto path = tekito::userdata::DefaultUserDatabasePath();
        if (repository_) repository_->Close();
        const auto code = type == L"encryption.enable" ? tekito::userdata::EnableEncryption(path)
                                                       : tekito::userdata::RenewRecoveryCode(path);
        if (repository_) (void)repository_->Open();
        std::wstring extra;
        if (code) extra = L",\"code\":\"" + std::wstring(code->begin(), code->end()) + L"\"";
        Reply(requestId, code.has_value(),
              code ? L"" : Text(L"The recovery code could not be made.", L"復旧コードを作れませんでした。"), extra);
        PostState();
    } else if (type == L"encryption.disable") {
        const auto path = tekito::userdata::DefaultUserDatabasePath();
        if (repository_) repository_->Close();
        const bool done = tekito::userdata::DisableEncryption(path);
        if (repository_) (void)repository_->Open();
        Reply(requestId, done, done ? L"" : Text(L"Encryption could not be turned off.", L"暗号化をオフにできませんでした。"));
        PostState();
    } else if (type == L"encryption.copy") {
        const bool copied = CopyToClipboard(hwnd_, message.String(L"code"));
        Reply(requestId, copied, copied ? L"" : Text(L"The code could not be copied.", L"コードをコピーできませんでした。"));
    } else if (type == L"encryption.save") {
        const auto file = ChooseRecoveryCodeFile();
        if (file.empty()) {
            Reply(requestId, true);
        } else {
            const bool saved = SaveRecoveryCode(file, message.String(L"code"));
            Reply(requestId, saved, saved ? L"" : Text(L"The code could not be saved.", L"コードを保存できませんでした。"));
        }
    } else if (type == L"diagnostics.copy") {
        const auto text = Diagnostics();
        const bool copied = CopyToClipboard(hwnd_, text);
        Reply(requestId, copied, copied ? L"" : Text(L"Diagnostics could not be copied.", L"診断情報をコピーできませんでした。"));
    } else if (type == L"windows.ctrlShift") {
        const bool done = SetCtrlShiftSwitches(message.Bool(L"on"));
        Reply(requestId, done, done ? L"" : Text(L"Windows' setting could not be changed.", L"Windows の設定を変更できませんでした。"));
        PostState();
    } else if (type == L"windows.default.set" || type == L"windows.default.restore") {
        const bool done = type == L"windows.default.set" ? MakeTekitoDefault(japaneseAvailable_) : PutBackDefault();
        Reply(requestId, done, done ? L"" : Text(L"Windows' setting could not be changed.", L"Windows の設定を変更できませんでした。"));
        PostState();
    } else if (type == L"windows.englishProfile.remove") {
        const bool done = RemoveEnglishProfile(japaneseAvailable_);
        Reply(requestId, done,
              done ? L""
                   : Text(L"TEKITO English could not be removed from Windows.",
                          L"Windows から TEKITO English を削除できませんでした。"));
        PostState();
    } else if (type == L"uninstall.open") {
        // TEKITO's uninstaller (what Installed apps runs), which offers
        // to export the words first; Settings closes as it starts.
        // Without it (a build of one's own): Installed apps.
        const auto uninstaller = ExecutableDirectory() / L"TekitoUninstall.exe";
        std::error_code missing;
        const bool there = std::filesystem::is_regular_file(uninstaller, missing);
        const auto result = reinterpret_cast<INT_PTR>(there
            ? ShellExecuteW(hwnd_, L"open", uninstaller.c_str(), nullptr, ExecutableDirectory().c_str(), SW_SHOWNORMAL)
            : ShellExecuteW(hwnd_, L"open", L"ms-settings:appsfeatures", nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The uninstaller could not be opened.", L"アンインストールを開始できませんでした。"));
        if (result > 32 && there) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    } else if (type == L"liveWords.open") {
        // Made the first time, with an example file that holds only notes.
        const auto folder = tekito::userdata::LiveWordsFolder();
        std::error_code error;
        if (!std::filesystem::exists(folder, error)) {
            std::filesystem::create_directories(folder, error);
            std::ofstream example(folder / L"example.tsv", std::ios::binary);
            example << "# reading<TAB>word, a line each (UTF-8). Remove the # below to use it.\n"
                       "# 読み<TAB>単語 を1行ずつ。下の行の # を消すと使えます。\n"
                       "# てんき\t晴れ\n"
                       "# weather\tSunny\n";
        }
        const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The folder could not be opened.", L"フォルダーを開けませんでした。"));
    } else if (type == L"logs.open") {
        const auto path = LogFolder();
        const auto result = path.empty() ? 0 : reinterpret_cast<INT_PTR>(ShellExecuteW(
            hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The log folder could not be opened.", L"ログのフォルダーを開けませんでした。"));
    } else if (type == L"license.get") {
        const auto text = LicenseText();
        Reply(requestId, !text.empty(), text.empty() ? Text(L"The license text could not be loaded.", L"ライセンスの本文を読み込めませんでした。") : L"",
              L",\"text\":\"" + JsonEscape(text) + L"\"");
    } else if (type == L"website.open") {
        const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(
            hwnd_, L"open", kPublisherWebsite, nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The website could not be opened.", L"Web サイトを開けませんでした。"));
    } else if (type == L"notices.open") {
        const auto path = tekito::DataPackRoot();
        const auto result = path.empty() ? 0 : reinterpret_cast<INT_PTR>(ShellExecuteW(
            hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        Reply(requestId, result > 32, result > 32 ? L"" : Text(L"The data folder could not be opened.", L"データのフォルダーを開けませんでした。"));
    } else {
        return false;
    }
    return true;
}

// Accepts "code", "Code.exe" or a full path; stores the file name.
std::wstring SettingsApp::ExecutableName(std::wstring_view input) {
    auto name = std::filesystem::path(std::wstring(input)).filename().wstring();
    while (!name.empty() && std::iswspace(name.back())) name.pop_back();
    while (!name.empty() && std::iswspace(name.front())) name.erase(name.begin());
    if (name.empty()) return {};
    if (std::filesystem::path(name).extension().empty()) name += L".exe";
    return name;
}

bool SettingsApp::AddExcludedApp(std::wstring_view input, std::wstring& error) {
    const auto name = ExecutableName(input);
    if (name.empty()) {
        error = Text(L"An app name is needed, such as code.exe.", L"アプリ名がありません（例: code.exe）。");
        return false;
    }
    const auto sameName = [&](const std::wstring& other) {
        return _wcsicmp(other.c_str(), name.c_str()) == 0;
    };
    const auto& builtIn = tekito::userdata::kBuiltInExcludedApps;
    if (std::any_of(settings_.excludedApps.begin(), settings_.excludedApps.end(), sameName) ||
        std::any_of(std::begin(builtIn), std::end(builtIn),
                    [&](const wchar_t* app) { return sameName(app); })) {
        return true;
    }
    const auto previous = settings_;
    settings_.excludedApps.push_back(name);
    if (!SaveSettings()) {
        settings_ = previous;
        error = Text(L"The app list could not be saved.", L"アプリの一覧を保存できませんでした。");
        return false;
    }
    return true;
}

}  // namespace tekito::settings
