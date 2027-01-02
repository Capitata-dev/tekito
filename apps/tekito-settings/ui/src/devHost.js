import licenseText from "../../../../installer/TEKITO_LICENSE.md?raw";

// Some of TEKITO's own keys, and the host's key requests (SettingsKeys.cpp)
// on them, for the page outside TEKITO.
const devPresetKeys = [
  ["Any", "HankakuZenkaku", "NextMode", "japanese,mix,auto"], ["Any", "Henkan", "ToJapanese", ""], ["Any", "Muhenkan", "ToEnglish", ""],
  ["Any", "Hiragana", "InputHiragana", ""], ["Any", "Shift+Hiragana", "InputKatakana", ""],
  ["Composing", "Enter", "Commit", ""], ["Composing", "Esc", "Cancel", ""], ["Composing", "F6", "ToHiragana", ""],
  ["Composing", "F7", "ToKatakana", ""], ["Composing", "Ctrl+[", "Cancel", ""], ["Composition", "Space", "Convert", ""],
  ["Composition", "Left", "CaretLeft", ""], ["Conversion", "Left", "FocusLeft", ""], ["Conversion", "Shift+Left", "Shrink", ""],
  ["Conversion", "Space", "NextCandidate", ""], ["CandidateList", "PageDown", "NextPage", ""],
  ["EnglishWord", "Space", "Convert", ""], ["EnglishCandidates", "Shift+Space", "PreviousCandidate", ""],
].map(([state, key, op, arg]) => ({ state, key, op, arg }));
const sameRow = (a, b) => a.state === b.state && a.key === b.key;
function devKeys(keys, type, message) {
  const preset = (row) => devPresetKeys.find((other) => sameRow(other, row));
  const mark = (row) => ({ ...row, own: !(preset(row) && preset(row).op === row.op && preset(row).arg === row.arg) });
  let rows = keys.rows.map(({ own, ...row }) => row);
  if (type === "keys.reset") rows = devPresetKeys.map((row) => ({ ...row }));
  if (type === "keys.assign") {
    rows = rows.filter((row) => !sameRow(row, { state: message.fromState, key: message.fromKey }) && !sameRow(row, message));
    rows.push({ state: message.state, key: message.key, op: message.op, arg: message.arg || "" });
  }
  if (type === "keys.remove") rows = rows.filter((row) => !sameRow(row, message));
  if (type === "keys.restore") {
    rows = rows.filter((row) => !sameRow(row, message));
    if (preset(message)) rows.push({ ...preset(message) });
  }
  keys.rows = rows.map(mark);
  keys.removed = devPresetKeys.filter((row) => !rows.some((other) => sameRow(other, row)));
}


// Development-only stand-in for the native host, so `vite` can render the
// page in a normal browser. Loaded only when import.meta.env.DEV is true and
// no WebView2 host is present; production builds drop it entirely.

const packNames = [
  "Standard English", "Common Misspellings", "Frequency", "Phrase / N-gram",
  "Dictionary Display", "Proper Nouns", "Slang", "Extended Slang", "Pronunciation",
  "Emoji", "Social Expressions", "Japanese Phonetic Suggestions", "QWERTY Typo Evaluation",
];
const japanesePackNames = [
  "Japanese Dictionary", "Romaji Table", "Japanese Word Pairs", "Loanwords",
  "Japanese Meanings (Wiktionary)", "Japanese Meanings (WordNet)",
];
// "?japanese=0" shows Settings as without Japanese installed.
const japaneseInstalled = new URLSearchParams(window.location.search).get("japanese") !== "0";
const detectedJapaneseKeyboard = new URLSearchParams(window.location.search).get("keyboard") !== "us";
// "?ai=1": the light AI model is there and chosen.
const aiInstalled = new URLSearchParams(window.location.search).get("ai") === "1";
// ?update=1: the light model there is an older version.
const aiUpdate = new URLSearchParams(window.location.search).get("update") === "1";

// The defaults (UserSettings{}), as the host sends them.
const settingDefaults = {
  startMode: 0,
  switchOrder: 1234,
  japaneseKanjiNames: false,
  mixCorrection: true,
  mixRejudgeSettled: true,
  mixEnglishFirst: false,
  mixSentenceCandidate: true,
  correctAtBoundary: true,
  spacelessEnglish: true,
  englishAllFullWidth: false,
  englishDownSelectsCandidate: true,
  mixSettledMarker: false,
  mixEnglishUnderline: false,
  rainbowAccent: false,
  catSounds: false,
  desktopCompanion: false,
  companionHideElsewhere: true,
  companionLocked: false,
  companionLook: 0,
  companionSize: 1,
  correctionEnabled: true,
  commonMisspellingsEnabled: true,
  contextSuggestionsEnabled: true,
  candidateWindowEnabled: true,
  learningEnabled: true,
  socialExpressionRange: 1,
  socialPersonalization: 1,
  candidateWindowStyle: 0,
  candidateRows: 0,
  candidateNumberKeys: true,
  mixPunctuation: 0,
  mixDigitWidth: 0,
  mixNumberStyle: 1,
  mixKanjiRange: 0,
  mixKanjiGrade: 6,
  mixSymbolWidth: 0,
  mixLetterWidth: 1,
  mixAllFullWidth: false,
  mixSpaceWidth: 0,
  mixNotationLevel: 3,
  mixRoughNumbersKanji: true,
  mixKanjiNames: false,
  mixKanjiVariants: true,
  mixSentenceCheck: true,
  mixSlipAutoApply: true,
  mixSoundReadings: true,
  mixTypedForms: true,
  mixChunkCandidates: true,
  mixLiveRefine: true,
  mixEnglishSpacing: false,
  meaningsEnabled: true,
  meaningsInUiLanguage: true,
  switchModes: 7,
  mixPredictionEnabled: true,
  mixFirstPageSymbol: true,
  japaneseEnabled: true,
  modeIndicatorEnabled: true,
  modeUnderlineColors: true,
  taskbarModeText: false,
  modeBadgeOnFocus: true,
  modePerApp: false,
  dateConversion: true,
  numberConversion: true,
  symbolConversion: true,
  calculatorEnabled: true,
  toggleKey: 1,
  customToggleKey: "",
  keyboardType: 0,
  mixedTypingEnabled: false,
  japaneseEnglishSpacing: false,
  nextWordPrediction: true,
  doubledWordCheck: true,
  wordBeforeCheck: true,
  englishSpelling: 0,
  altSwitches: false,
  altLeftMode: 2,
  altRightMode: 0,
  japaneseLetterDelay: 0,
  candidateWindowScale: 100,
  japaneseKanjiDelay: 0,
  japaneseKanjiMarker: true,
  capitalizedCorrection: false,
  bracketPairs: false,
  doubleSpacePeriod: false,
  smartPunctuation: false,
  japaneseSpaceWidth: 0,
  japanesePunctuation: 0,
  japaneseDigitWidth: 0,
  japaneseNumberStyle: 1,
  japaneseRoughNumbersKanji: true,
  japaneseKanjiRange: 0,
  japaneseKanjiGrade: 6,
  japaneseSymbolWidth: 0,
  japaneseLetterWidth: 1,
  japaneseAllFullWidth: false,
  advancedSettings: false,
  keepRecentConversions: true,
  japanesePredictionEnabled: true,
  japaneseLiveConversion: false,
  japaneseSentenceCheck: true,
  aiDevice: 0,
  aiGpu: 0,
  japaneseSlipAutoApply: true,
  japaneseSoundReadings: true,
  japaneseFirstPageSymbol: true,
  japaneseTypedForms: true,
  japaneseChunkCandidates: true,
  japaneseKanjiVariants: true,
  japaneseLiveRefine: true,
  japaneseKanaInput: false,
  japaneseKanaInputKey: true,
  mixSingleVowelKana: true,
  mixLiveConversion: false,
  noLearningInPrivate: true,
  secretMode: false,
  japaneseIgnoreCapsLock: true,
  japaneseNumpadDirect: true,
  japaneseCasedWords: true,
  uiLanguage: 0,
  aiModel: 0,
  completionEnabled: true,
  japanesePhoneticSuggestionsEnabled: true,
  japaneseEscStepsBack: false,
  mixEscStepsBack: false,
  japaneseShowTypedKeys: false,
  mixShowTypedKeys: false,
  japaneseConvertFromEnd: false,
  mixConvertFromEnd: false,
  japaneseShiftEnterToFocus: false,
  mixShiftEnterToFocus: false,
  mixLetterDelay: 0,
  mixKanjiDelay: 0,
  mixKanjiMarker: true,
  mixIgnoreCapsLock: true,
  mixNumpadDirect: true,
  japaneseNotationLevel: 3,
  japaneseSpacelessEnglish: true,
  mixSpacelessEnglish: true,
  japaneseBracketPairs: false,
  mixBracketPairs: false,
  mixEnglishSpelling: 0,
  mixDoubledWordCheck: true,
  mixAi: true,
  excludedApps: [],
  keyChanges: "",
  liveWords: true,
};

function initialState() {
  return {
    postalCodes: { installed: false },
    encryption: { wanted: false, encrypted: false },
    // As LookPresets.cpp has them.
    lookPresets: [
      { modeUnderlineColors: true, modeIndicatorEnabled: true, mixSettledMarker: false, mixEnglishUnderline: false, candidateWindowScale: 100 },
      { modeUnderlineColors: false, modeIndicatorEnabled: false, mixSettledMarker: false, mixEnglishUnderline: false, candidateWindowScale: 100 },
      { modeUnderlineColors: true, modeIndicatorEnabled: true, mixSettledMarker: true, mixEnglishUnderline: true, candidateWindowScale: 120 },
    ],
    aiModels: { light: { installed: aiInstalled, bytes: 358021668, update: aiInstalled && aiUpdate, updateBytes: 358021668 }, strong: { installed: false, bytes: 1587553900 },
      runtime: { installed: aiInstalled, bytes: 6000000, windowsMl: false, windowsMlBytes: 20000000, windowsMlDownloading: false },
      downloading: 0, error: "",
      gpus: [{ id: 268566271, name: "AMD Radeon RX 7600" }, { id: -2142881189, name: "Intel(R) Arc(TM) Graphics" }],
      npu: true, npuPreparing: false, npuError: "" },
    defaults: settingDefaults,
    settings: {
      ...settingDefaults,
      aiModel: aiInstalled ? 1 : 0,
      completionEnabled: false,
      japanesePhoneticSuggestionsEnabled: false,
      excludedApps: ["Code.exe"],
      builtInExcludedApps: ["WindowsTerminal.exe", "OpenConsole.exe", "conhost.exe", "cmd.exe", "powershell.exe", "pwsh.exe"],
    },
    version: "1.3.3",
    mode: japaneseInstalled ? "japanese" : "auto",
    runtime: { tsf: "Loaded", dataPacks: "12 / 13", japaneseData: japaneseInstalled ? "6 / 6" : "0 / 6", japanese: japaneseInstalled,
      // "?keyboard=us": Windows reports a US keyboard.
      japaneseKeyboard: detectedJapaneseKeyboard, japaneseDataBytes: japaneseInstalled ? 0 : 92000000,
      ctrlShiftSwitches: true, tekitoDefault: false, defaultSaved: false, canTurnOffDefault: true, englishProfileEnabled: false },
    appearance: { accent: "#0078d4", systemLanguage: navigator.language.startsWith("ja") ? "ja" : "en" },
    learning: { enabled: true, count: 128 },
    learned: [
      { kind: "ja", key: "きしゃ", value: "記者", how: "chosen", count: 3 },
      { kind: "ja", key: "こうえん", value: "講演", how: "chosen", count: 1 },
      { kind: "en", key: "teh", value: "the", how: "chosen", count: 5 },
      { kind: "en", key: "github", value: "GitHub", how: "undone", count: 1 },
      { kind: "word", key: "tekito", value: "", how: "kept", count: 2 },
      { kind: "mix", key: "sake", value: "", how: "english", count: 2 },
    ],
    keys: { rows: devPresetKeys.map((row) => ({ ...row, own: false })), removed: [] },
    keyboardLayout: {
      installed: new URLSearchParams(window.location.search).get("kblayout") === "1",
      downloading: false,
      error: "",
      bytes: 5408,
      isDefault: true,
      active: {
        id: "qwerty",
        name: "QWERTY",
        form: "staggered",
        keys: [
          ..."qwertyuiop".split("").map((key, i) => ({ key, x: i, y: 0, hand: i < 5 ? 1 : 2, neighbors: [] })),
          ..."asdfghjkl;".split("").map((key, i) => ({ key, x: i + 0.25, y: 1, hand: i < 5 ? 1 : 2, neighbors: [] })),
          ..."zxcvbnm,./".split("").map((key, i) => ({ key, x: i + 0.75, y: 2, hand: i < 5 ? 1 : 2, neighbors: [] })),
        ],
      },
      presets: [
        { id: "qwerty", name: "QWERTY", form: "staggered" },
        { id: "oonishi", name: "大西配列 (Oonishi)", form: "staggered" },
        { id: "astarte", name: "Astarte (アスタルテ)", form: "staggered" },
        { id: "colemak", name: "Colemak", form: "staggered" },
        { id: "colemak-dh", name: "Colemak-DH (Matrix / Split)", form: "ortho" },
        { id: "dvorak", name: "Dvorak", form: "staggered" },
      ],
    },
    romaji: [
      { input: "la", output: "ら", pending: "", standard: "ぁ" },
      { input: "nn", output: "", pending: "", standard: "ん" },
    ],
    japaneseWords: [
      { reading: "てきとう", surface: "TEKITO", kind: "proper-noun" },
      { reading: "かんた", surface: "カンタ", kind: "given-name", action: "suggest" },
      { reading: "きしゃ", surface: "汽車", kind: "noun", action: "suppress" },
    ],
    dictionary: [
      { id: 1, raw: "tekito", candidate: "tekito", type: "Word", policy: "Protect original" },
      { id: 2, raw: "brb", candidate: "be right back", type: "Word", policy: "Expand abbreviation" },
      { id: 3, raw: "omw", candidate: "on my way", type: "Word", policy: "Correct spelling" },
    ],
    packs: [...packNames.map((name, index) => ({
      displayName: name,
      group: "english",
      valid: index !== 5,
      version: "2026.09",
      packPath: `C:\\ProgramData\\TEKITO\\data\\pack-${index}`,
      reason: index === 5 ? "Checksum mismatch" : "",
      source: "Bundled",
      license: "CC BY-SA 4.0",
      noticePath: `C:\\ProgramData\\TEKITO\\data\\pack-${index}\\NOTICE.txt`,
    })), ...japanesePackNames.map((name, index) => ({
      displayName: name,
      group: "japanese",
      valid: japaneseInstalled,
      version: "2026.09",
      packPath: `C:\\ProgramData\\TEKITO\\data\\japanese-${index}`,
      reason: japaneseInstalled ? "" : "manifest missing or empty",
      source: "Bundled",
      license: "",
      noticePath: "",
    }))],
  };
}

export function installMockHost() {
  const state = initialState();
  const listeners = new Set();
  const reply = (requestId, ok = true, error = "") => {
    const data = JSON.stringify({ requestId, ok, error, state });
    window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
  };
  window.chrome = window.chrome || {};
  window.chrome.webview = {
    addEventListener: (_type, listener) => listeners.add(listener),
    removeEventListener: (_type, listener) => listeners.delete(listener),
    postMessage: (raw) => {
      const message = JSON.parse(raw);
      const { type, requestId } = message;
      if (type === "japaneseWords.save") {
        const words = state.japaneseWords.filter((w) =>
          !(w.reading === message.originalReading && w.surface === message.originalSurface) &&
          !(w.reading === message.reading && w.surface === message.surface));
        const reading = [...message.reading].map((c) => {
          const code = c.charCodeAt(0);
          return code >= 0x30A1 && code <= 0x30F6 ? String.fromCharCode(code - 0x60) : c;
        }).join("");
        state.japaneseWords = [...words, { reading, surface: message.surface, kind: message.kind, action: message.action || "first" }];
      } else if (type === "recent.list" || type === "recent.forget" || type === "recent.report") {
        state.recent = state.recent || [
          { id: 3, reading: "きかいがうごく", text: "機会が動く", mode: "Japanese", time: 0 },
          { id: 2, reading: "きょうは meeting", text: "今日はmeeting", mode: "Mix", time: 0 },
          { id: 1, reading: "ありがとう", text: "ありがとう", mode: "Japanese", time: 0 },
        ];
        if (type === "recent.forget") state.recent = message.id ? state.recent.filter((item) => item.id !== message.id) : [];
        const data = JSON.stringify({ requestId, ok: true, error: "", state, items: state.recent });
        window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
        return;
      } else if (type === "learning.list" || type === "learning.forget") {
        if (type === "learning.forget") {
          state.learned = state.learned.filter((item) => !(item.kind === message.kind && item.key === message.key && item.value === message.value));
        }
        const data = JSON.stringify({ requestId, ok: true, error: "", state, items: state.learned });
        window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
        return;
      } else if (type.startsWith("keys.")) {
        devKeys(state.keys, type, message);
      } else if (type === "keyboardLayout.install" || type === "keyboardLayout.installLocal") {
        state.keyboardLayout.installed = true;
      } else if (type === "keyboardLayout.remove") {
        state.keyboardLayout.installed = false;
        state.keyboardLayout.isDefault = true;
      } else if (type === "keyboardLayout.reset") {
        state.keyboardLayout.isDefault = true;
        state.keyboardLayout.active.id = "qwerty";
        state.keyboardLayout.active.name = "QWERTY";
        state.keyboardLayout.active.form = "staggered";
      } else if (type === "keyboardLayout.setForm") {
        state.keyboardLayout.active.form = message.form;
        state.keyboardLayout.isDefault = state.keyboardLayout.active.id === "qwerty" && message.form === "staggered";
      } else if (type === "keyboardLayout.selectPreset") {
        const preset = state.keyboardLayout.presets.find((p) => p.id === message.id);
        if (preset) {
          state.keyboardLayout.active.id = preset.id;
          state.keyboardLayout.active.name = preset.name;
          state.keyboardLayout.active.form = preset.form;
          state.keyboardLayout.isDefault = preset.id === "qwerty" && preset.form === "staggered";
        }
      } else if (type === "romaji.save") {
        const standard = { la: "ぁ", nn: "ん", ka: "か" }[message.input] || "";
        state.romaji = [...state.romaji.filter((row) => row.input !== message.input),
          { input: message.input, output: message.output, pending: message.pending, standard }];
      } else if (type === "romaji.delete") {
        state.romaji = state.romaji.filter((row) => row.input !== message.input);
      } else if (type === "romaji.reset") {
        state.romaji = [];
      } else if (type === "japaneseWords.delete") {
        state.japaneseWords = state.japaneseWords.filter((w) => !(w.reading === message.reading && w.surface === message.surface));
      } else if (type === "settings.lookPreset") {
        Object.assign(state.settings, state.lookPresets[message.value] || {});
      } else if (type === "settings.set") {
        state.settings[message.key] = message.value;
        if (message.key === "learningEnabled") state.learning.enabled = message.value;
        if (message.key === "japaneseEnabled" && japaneseInstalled) state.mode = message.value ? "japanese" : "auto";
        if (message.key === "keyboardType") {
          state.runtime.japaneseKeyboard = message.value === 0 ? detectedJapaneseKeyboard : message.value === 1;
        }
      } else if (type === "mode.set") {
        state.mode = message.value;
      } else if (type === "excludedApps.add") {
        const name = /\.[a-z0-9]+$/i.test(message.name) ? message.name : `${message.name}.exe`;
        if (!state.settings.excludedApps.some((app) => app.toLowerCase() === name.toLowerCase())) state.settings.excludedApps.push(name);
      } else if (type === "excludedApps.remove") {
        state.settings.excludedApps = state.settings.excludedApps.filter((app) => app !== message.name);
      } else if (type === "learning.clear") {
        state.learning.count = 0;
      } else if (type === "learning.clearSince") {
        state.learning.count = Math.max(0, state.learning.count - (message.range === "today" ? 5 : 1));
      } else if (type === "dictionary.create") {
        const id = Math.max(0, ...state.dictionary.map((entry) => entry.id)) + 1;
        state.dictionary.push({ id, raw: message.raw, candidate: message.candidate, type: "Word", policy: message.policy });
      } else if (type === "dictionary.update") {
        state.dictionary = state.dictionary.map((entry) => entry.id === message.id ? { ...entry, raw: message.raw, candidate: message.candidate, policy: message.policy } : entry);
      } else if (type === "dictionary.delete") {
        state.dictionary = state.dictionary.filter((entry) => entry.id !== message.id);
      }
      if (type === "aiModel.download") {
        state.aiModels = { ...state.aiModels, downloading: message.model };
        window.setTimeout(() => {
          const key = message.model === 1 ? "light" : "strong";
          state.aiModels = { ...state.aiModels, [key]: { ...state.aiModels[key], installed: true, update: false },
            runtime: { ...state.aiModels.runtime, installed: true }, downloading: 0 };
          state.settings.aiModel = message.model;
          const data = JSON.stringify({ type: "state.changed", state });
          listeners.forEach((listener) => listener({ data }));
        }, 2500);
      } else if (type === "encryption.enable" || type === "encryption.renew") {
        state.encryption = { wanted: true, encrypted: state.encryption.encrypted };
        const data = JSON.stringify({ requestId, ok: true, error: "", state, code: "7K2M-Q9XA-3HPD-W8NB-5RTC-V6JE" });
        window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
        return;
      } else if (type === "encryption.disable") {
        state.encryption = { wanted: false, encrypted: state.encryption.encrypted };
      } else if (type === "windows.default.set") {
        state.runtime = { ...state.runtime, tekitoDefault: true, defaultSaved: true, canTurnOffDefault: true };
      } else if (type === "windows.default.restore") {
        state.runtime = { ...state.runtime, tekitoDefault: false, defaultSaved: false };
      } else if (type === "windows.englishProfile.remove") {
        state.runtime = { ...state.runtime, englishProfileEnabled: false };
      } else if (type === "aiRuntime.windowsMl") {
        state.aiModels = { ...state.aiModels, runtime: { ...state.aiModels.runtime, windowsMlDownloading: true } };
        window.setTimeout(() => {
          state.aiModels = { ...state.aiModels, runtime: { ...state.aiModels.runtime, windowsMl: true, windowsMlDownloading: false } };
          state.settings.aiDevice = message.device;
          const data = JSON.stringify({ type: "state.changed", state });
          listeners.forEach((listener) => listener({ data }));
        }, 2500);
      } else if (type === "aiNpu.prepare") {
        state.aiModels = { ...state.aiModels, npuPreparing: true, npuError: "" };
        window.setTimeout(() => {
          state.aiModels = { ...state.aiModels, npuPreparing: false };
          const data = JSON.stringify({ type: "state.changed", state });
          listeners.forEach((listener) => listener({ data }));
        }, 2500);
      } else if (type === "aiModel.remove") {
        const key = message.model === 1 ? "light" : "strong";
        state.aiModels = { ...state.aiModels, [key]: { ...state.aiModels[key], installed: false } };
        if (!state.aiModels.light.installed && !state.aiModels.strong.installed) {
          state.aiModels = { ...state.aiModels, runtime: { ...state.aiModels.runtime, installed: false } };
        }
        if (state.settings.aiModel === message.model) state.settings.aiModel = 0;
      }
      if (type === "postalCodes.download") {
        window.setTimeout(() => {
          state.postalCodes = { installed: true, version: "2026.09", count: 124182 };
          reply(requestId);
        }, 1800);
        return;
      }
      if (type === "postalCodes.import" || type === "postalCodes.browse") {
        state.postalCodes = { installed: true, version: "2026.09", count: 124182 };
      } else if (type === "postalCodes.remove") {
        state.postalCodes = { installed: false };
      }
      if (type === "japaneseWords.import" || type === "japaneseWords.browse") {
        state.japaneseWords = [...state.japaneseWords,
          { reading: "やまだ", surface: "山田", kind: "surname", action: "first" },
          { reading: "とうきょうえき", surface: "東京駅", kind: "place", action: "first" }];
        const data = JSON.stringify({ requestId, ok: true, error: "", state, text: "2 語を追加しました。" });
        window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
        return;
      }
      if (type === "japaneseData.install") {
        state.runtime = { ...state.runtime, japaneseInstalling: true };
        window.setTimeout(() => {
          state.runtime = { ...state.runtime, japanese: true, japaneseInstalling: false };
          state.settings.japaneseEnabled = true;
          state.mode = "japanese";
          const data = JSON.stringify({ type: "state.changed", state });
          listeners.forEach((listener) => listener({ data }));
        }, 2500);
      }
      if (type === "license.get") {
        const data = JSON.stringify({ requestId, ok: true, error: "", state, text: licenseText });
        window.setTimeout(() => listeners.forEach((listener) => listener({ data })), 60);
        return;
      }
      reply(requestId);
    },
  };
}
