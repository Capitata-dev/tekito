// Every setting once: its page, group, the keys it stores, and its row. The
// pages, Home's search (with the tags in tags.js) and All settings are drawn
// from this list. Japanese, Mix and Auto are grouped as mode tabs inside the
// unified Typing & conversion page, each keeping its own UserSettings keys.
import React from "react";
import { Button, Card, Check, Details, Heading, Keycaps, LinkRow, ModeIcon, Row, Segmented, Select, Slider, Tabs, Toggle } from "./ui.jsx";
import {
  AiModelRow, ExcludedApps, kanjiStop, kanjiStops, modeBits, NumbersRow, PostalCodes, RowsRow, SpecialRow,
  EncryptionRow, LiveWordsRow, SwitchOrder, switchKeyCaps, wasFound, WidthsRow,
} from "./rows.jsx";
import { CustomSwitchKeyControl } from "./keymap.jsx";
import { KeyboardLayoutEntryRow } from "./keyboardLayout.jsx";

// Top-level navigation pages (organized by purpose) and footer pages.
export const navPages = ["home", "typing", "keys", "appearance", "dictionary", "system"];
export const footPages = ["all", "about"];
// Mode tabs inside the unified "typing" page.
export const modePages = ["japanese", "mixed", "auto"];
export const navIcons = {
  home: "home", typing: "translate", keys: "keyboard", appearance: "palette", dictionary: "menu_book", system: "settings",
  all: "checklist", about: "info",
};
// Groups per page (and per mode tab inside "typing"), in display order.
export const pageGroups = {
  japanese: ["convert", "notation", "extra", "slips", "list", "keys"],
  mixed: ["mixSpecial", "display", "convert", "notation", "slips", "list", "keys"],
  auto: ["slips", "predict", "notation", "keys"],
  keys: ["switching", "keyboard", "typing"],
  appearance: ["look", "display", "companion", "general"],
  system: ["systemApps", "ai", "systemGeneral"],
};

// Shared UserSettings key suffixes between Japanese mode (`japanese*`) and Mix
// mode (`mix*`), used by the one-click "Copy from Japanese" action in Mix.
export const sharedJapaneseMixSuffixes = [
  "LiveConversion", "LiveRefine", "SentenceCheck", "ConvertFromEnd", "LetterDelay", "KanjiDelay", "KanjiMarker",
  "PredictionEnabled", "SlipAutoApply", "SoundReadings", "Punctuation", "NumberStyle", "DigitWidth",
  "RoughNumbersKanji", "LetterWidth", "SymbolWidth", "SpaceWidth", "AllFullWidth", "KanjiRange", "KanjiGrade", "KanjiNames",
  "EnglishSpacing", "KanjiVariants", "FirstPageSymbol", "TypedForms", "ChunkCandidates", "ShowTypedKeys",
  "BracketPairs", "IgnoreCapsLock", "NumpadDirect", "EscStepsBack", "ShiftEnterToFocus",
];

export function catalog(ctx) {
  const { t, settings: s, setSetting: set } = ctx;
  const g = t.general;
  const j = t.japanese;
  const m = t.mixed;
  const a = t.auto;
  const modeOf = (page) => (modePages.includes(page) ? page : undefined);

  const toggle = (id, page, group, icon, text, key, opts = {}) => ({
    id, page, group, mode: modeOf(page), tag: opts.tag, keys: [key, ...(opts.keys || [])], title: text.title, about: text.description,
    detail: opts.detail, show: opts.show,
    render: () => (
      <Row icon={icon} title={text.title} description={text.description} sub={opts.sub?.()}>
        <Toggle label={text.title} checked={s[key]} disabled={opts.disabled} onChange={(value) => set(key, value)} />
      </Row>
    ),
  });
  const choice = (id, page, group, icon, text, key, options, opts = {}) => ({
    id, page, group, mode: modeOf(page), tag: opts.tag, keys: [key, ...(opts.keys || [])], title: text.title, about: text.description,
    detail: opts.detail, show: opts.show,
    render: () => (
      <Row icon={icon} title={text.title} description={text.description} sub={opts.sub?.()}>
        <Segmented label={text.title} value={opts.value ?? s[key]} options={options} onChange={(value) => set(key, value)} />
      </Row>
    ),
  });
  const row = (entry) => ({ ...entry, mode: modeOf(entry.page) });

  const startModes = [[0, g.startMode.last]].concat(
    (ctx.japaneseInstalled ? [[1, "japanese"], [2, "mixed"]] : []).concat([[3, "auto"], [4, "direct"]])
      .filter(([, mode]) => ctx.on[mode]).map(([value, mode]) => [value, t.modeNames[mode]]));
  const toggleKeys = [1, 2, 3].map((value) => {
    const caps = switchKeyCaps(value, ctx.japaneseKeyboard, t);
    return [value, <Keycaps keys={caps} />, caps.join(" + ")];
  }).concat([[4, g.switchKey.custom], [0, g.switchKey.none]]);
  const gpus = ctx.aiModels.gpus || [];
  const delays = (values) => values.map((value, index) => [value, [j.delays.none, j.delays.short, j.delays.medium, j.delays.long][index]]);
  const spellings = a.spelling.options.map((name, value) => [value, name]);

  // Shared conversion, formatting, candidate-content and mode-key rows for
  // Japanese and Mix (each bound to its own prefix: `japanese*` or `mix*`).
  const typingRows = (page) => {
    const prefix = page === "mixed" ? "mix" : "japanese";
    const key = (name) => `${prefix}${name}`;
    const id = (name) => `${page}.${name}`;
    const words = (name) => (page === "mixed" ? { ...j[name], ...m[name] } : j[name]);
    const both = (name, group, icon, text, keyName, opts = {}) => toggle(id(name), page, group, icon, text, key(keyName), { ...opts, tag: name });
    const setKanji = async (value) => {
      if (value <= 6) {
        await set(key("KanjiRange"), 3);
        await set(key("KanjiGrade"), value);
      } else {
        await set(key("KanjiRange"), value === 7 ? 2 : 0);
      }
    };
    const setNumbers = async (value) => {
      await set(key("NumberStyle"), value);
      await set(key("DigitWidth"), value <= 3 ? value - 1 : 0);
    };
    const kanjiDelays = delays([0, 300, 700, 1500]);
    const stop = kanjiStop(s, prefix);
    return [
      // Mix-specific controls sit first on the Mix tab so users immediately
      // see what makes Mix different from standard Japanese mode.
      ...(page === "mixed" ? [
        choice(id("either"), page, "mixSpecial", "translate", m.either, "mixEnglishFirst",
          [[false, m.either.japanese], [true, m.either.english]], { tag: "either" }),
        choice(id("singleVowel"), page, "mixSpecial", "text_format", m.singleVowel, "mixSingleVowelKana",
          [[true, m.singleVowel.kana], [false, m.singleVowel.letter]], { tag: "singleVowel" }),
        toggle(id("rejudge"), page, "mixSpecial", "swap_horiz", m.rejudge, "mixRejudgeSettled", { tag: "rejudge" }),
        toggle(id("englishCorrection"), page, "mixSpecial", "spellcheck", m.correction, "mixCorrection", { tag: "englishCorrection" }),
        both("spaceless", "mixSpecial", "space_bar", m.spaceless, "SpacelessEnglish"),
        choice(id("spelling"), page, "mixSpecial", "flag", a.spelling, "mixEnglishSpelling", spellings, { tag: "spelling" }),
        toggle(id("sentence"), page, "mixSpecial", "notes", m.sentence, "mixSentenceCandidate", { detail: true, tag: "sentenceCandidate" }),
        toggle(id("doubled"), page, "mixSpecial", "repeat", a.doubled, "mixDoubledWordCheck", { detail: true, tag: "doubled" }),
        toggle(id("mixMarker"), page, "display", "ink_highlighter", m.marker, "mixSettledMarker", { tag: "mixMarker" }),
        toggle(id("mixEnglishUnderline"), page, "display", "format_underlined", m.englishUnderline, "mixEnglishUnderline",
          { tag: "mixEnglishUnderline" }),
      ] : []),

      // Conversion & predictions
      both("live", "convert", "bolt", words("live"), "LiveConversion", {
        keys: [key("LiveRefine")],
        sub: () => s[key("LiveConversion")] && (
          <Check label={j.live.refine} checked={s[key("LiveRefine")]} onChange={(value) => set(key("LiveRefine"), value)} />
        ),
      }),
      both("prediction", "convert", "lightbulb", words("prediction"), "PredictionEnabled"),
      both("slipAutoApply", "convert", "spellcheck", j.slipAutoApply, "SlipAutoApply"),
      both("sentenceCheck", "convert", "notes", j.sentenceCheck, "SentenceCheck", { detail: true }),
      both("convertFromEnd", "convert", "last_page", j.convertFromEnd, "ConvertFromEnd", { detail: true }),
      choice(id("letterDelay"), page, "convert", "timer", j.letterDelay, key("LetterDelay"), delays([0, 200, 500, 1000]),
        { detail: true, tag: "letterDelay" }),
      choice(id("kanjiDelay"), page, "convert", "hourglass_top", j.kanjiDelay, key("KanjiDelay"), kanjiDelays, {
        detail: true, tag: "kanjiDelay", keys: [key("KanjiMarker")],
        sub: () => (s[key("KanjiDelay")] > 0 || s[key("LetterDelay")] > 0) && (
          <Check label={j.kanjiDelay.marker} checked={s[key("KanjiMarker")]} onChange={(value) => set(key("KanjiMarker"), value)} />
        ),
      }),

      // Typos (detail)
      both("soundReadings", "slips", "record_voice_over", j.soundReadings, "SoundReadings", { detail: true }),
      ...(page === "japanese" ? [
        both("spaceless", "slips", "space_bar", m.spaceless, "SpacelessEnglish", { detail: true }),
      ] : []),

      // Formatting
      row({
        id: id("punctuation"), page, group: "notation", tag: "punctuation", title: j.punctuation.title, keys: [key("Punctuation")],
        render: () => (
          <Row icon="edit_note" title={j.punctuation.title}>
            <Segmented label={j.punctuation.title} value={s[key("Punctuation")]} options={[[0, "、。"], [1, "，．"], [2, "，。"], [3, "、．"]]}
              onChange={(value) => set(key("Punctuation"), value)} />
          </Row>
        ),
      }),
      row({
        id: id("numbers"), page, group: "notation", tag: "numbers", title: j.numbers.title,
        keys: [key("NumberStyle"), key("DigitWidth"), key("RoughNumbersKanji"), "numberConversion"],
        render: () => (
          <NumbersRow settings={s} setSetting={set} prefix={prefix} onChange={setNumbers}
            options={j.numbers.options.map(([name, example], index) => [index + 1, name, example])} />
        ),
      }),
      both("allFullWidth", "notation", "text_format", t.allFullWidth, "AllFullWidth"),
      row({
        id: id("widths"), page, group: "notation", tag: "widths", title: t.widths.title,
        show: !s[key("AllFullWidth")],
        keys: [key("LetterWidth"), key("SymbolWidth"), key("SpaceWidth")],
        render: () => <WidthsRow settings={s} setSetting={set} prefix={prefix} />,
      }),
      row({
        id: id("kanji"), page, group: "notation", tag: "kanji", title: j.kanji.title,
        keys: [key("KanjiRange"), key("KanjiGrade"), key("KanjiNames")],
        render: () => (
          <Row icon={<span className="row-glyph" aria-hidden="true">漢</span>} title={j.kanji.title} description={j.kanji.description}
            sub={stop < 8 && (
              <Check label={j.kanji.names} example={j.kanji.namesExample} checked={s[key("KanjiNames")]}
                onChange={(value) => set(key("KanjiNames"), value)} />
            )}>
            <span style={{ display: "grid", gap: 4 }}>
              <Slider label={j.kanji.title} value={stop} stops={kanjiStops.map((value, index) => [value, j.kanji.stops[index]])}
                onChange={setKanji} />
              <small className="muted">{j.kanji.examples[stop - 1]}</small>
            </span>
          </Row>
        ),
      }),
      both("spacing", "notation", "format_letter_spacing", j.spacing, "EnglishSpacing", { detail: true }),
      both("kanjiVariants", "notation", "text_format", j.kanjiVariants, "KanjiVariants", { detail: true }),

      // Candidate content (detail)
      both("firstPageSymbol", "list", "mood", words("firstPageSymbol"), "FirstPageSymbol", { detail: true }),
      both("typedForms", "list", "text_fields", j.typedForms, "TypedForms", { detail: true }),
      both("chunks", "list", "segment", j.chunks, "ChunkCandidates", { detail: true }),
      both("showTypedKeys", "list", "keyboard", j.showTypedKeys, "ShowTypedKeys", { detail: true }),

      // Mode-specific key behavior (detail)
      ...(page === "japanese" ? [
        toggle(id("kanaInput"), page, "keys", "keyboard", j.kanaInput, "japaneseKanaInput", {
          detail: true, tag: "kanaInput", keys: ["japaneseKanaInputKey"],
          sub: () => <Check label={j.kanaInput.key} checked={s.japaneseKanaInputKey} onChange={(value) => set("japaneseKanaInputKey", value)} />,
        }),
      ] : []),
      both("brackets", "keys", "data_object", g.brackets, "BracketPairs", { detail: true }),
      both("capsLock", "keys", "keyboard_capslock", j.capsLock, "IgnoreCapsLock", { detail: true }),
      both("numpad", "keys", "dialpad", j.numpad, "NumpadDirect", { detail: true }),
      ...(page === "japanese" ? [
        toggle(id("casedWords"), page, "keys", "match_case", j.casedWords, "japaneseCasedWords", { detail: true, tag: "casedWords" }),
      ] : []),
      both("escStepsBack", "keys", "undo", j.escStepsBack, "EscStepsBack", { detail: true }),
      both("shiftEnter", "keys", "keyboard_return", j.shiftEnter, "ShiftEnterToFocus", { detail: true }),
    ];
  };

  // Japanese and Mix need the Japanese data: downloaded once the user agrees.
  const addJapanese = () => ctx.setConfirm({
    title: t.modes.addTitle,
    message: t.modes.addBody(ctx.japaneseDataBytes),
    confirmLabel: t.modes.download,
    action: () => ctx.runAction("japaneseData.install", {}, t.modes.added),
  });

  return [
    // 入力と変換: 日本語 / まぜ打ち
    ...typingRows("japanese"),
    {
      id: "special", page: "japanese", group: "extra", keys: ["dateConversion", "symbolConversion", "calculatorEnabled"], title: t.special.title,
      find: [g.date.title, g.symbols.title, g.calculator.title],
      render: () => <SpecialRow settings={s} setSetting={set} />,
    },
    {
      id: "postal", page: "japanese", group: "extra", keys: [], title: j.postal.title,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed),
      render: () => <PostalCodes postalCodes={ctx.postalCodes} runAction={ctx.runAction} setConfirm={ctx.setConfirm} />,
    },
    ...typingRows("mixed"),

    // 入力と変換: Auto (英語)
    toggle("auto.englishCorrection", "auto", "slips", "spellcheck", a.correction, "correctionEnabled", {
      tag: "englishCorrection", keys: ["capitalizedCorrection"],
      sub: () => s.correctionEnabled && (
        <Check label={a.capitalized.title} example={t.slips.capitalizedExample} checked={s.capitalizedCorrection}
          onChange={(value) => set("capitalizedCorrection", value)} />
      ),
    }),
    choice("auto.spelling", "auto", "slips", "flag", a.spelling, "englishSpelling", spellings, { tag: "spelling" }),
    toggle("auto.spaceless", "auto", "slips", "space_bar", a.spaceless, "spacelessEnglish", { tag: "spaceless" }),
    toggle("auto.atBoundary", "auto", "slips", "wand_stars", a.atBoundary, "correctAtBoundary", { detail: true, tag: "atBoundary" }),
    toggle("auto.doubled", "auto", "slips", "repeat", a.doubled, "doubledWordCheck", { detail: true, tag: "doubled" }),
    toggle("auto.wordBefore", "auto", "slips", "history", a.wordBefore, "wordBeforeCheck", { detail: true, tag: "wordBefore" }),
    toggle("auto.completion", "auto", "predict", "short_text", a.completion, "completionEnabled", { tag: "completion" }),
    toggle("auto.nextWord", "auto", "predict", "text_select_end", a.next, "nextWordPrediction", { tag: "nextWord" }),
    row({
      id: "auto.casual", page: "auto", group: "predict", tag: "casual", keys: ["socialExpressionRange"], title: a.casual.title,
      render: () => (
        <Row icon="forum" title={a.casual.title} description={a.casual.description}>
          <Slider label={a.casual.title} value={s.socialExpressionRange} stops={a.casual.stops.map((name, value) => [value, name])}
            onChange={(value) => set("socialExpressionRange", value)} />
        </Row>
      ),
    }),
    toggle("auto.phonetic", "auto", "predict", "record_voice_over", a.phonetic, "japanesePhoneticSuggestionsEnabled",
      { detail: true, tag: "phonetic" }),
    toggle("auto.allFullWidth", "auto", "notation", "text_format", t.allFullWidth, "englishAllFullWidth", { tag: "allFullWidth" }),
    toggle("auto.doubleSpace", "auto", "notation", "space_bar", a.doubleSpace, "doubleSpacePeriod", { detail: true, tag: "doubleSpace" }),
    toggle("auto.smart", "auto", "notation", "format_quote", a.smart, "smartPunctuation", { detail: true, tag: "smart" }),
    toggle("auto.downSelects", "auto", "keys", "keyboard_arrow_down", a.downSelects, "englishDownSelectsCandidate", { tag: "downSelects" }),
    toggle("auto.brackets", "auto", "keys", "data_object", g.brackets, "bracketPairs", { detail: true, tag: "brackets" }),

    // キーと切り替え
    {
      id: "switchKey", page: "keys", group: "switching", keys: ["toggleKey", "customToggleKey"], title: g.switchKey.title,
      render: () => (
        <Row icon="keyboard" title={g.switchKey.title} sub={s.toggleKey === 4 ? (
          <CustomSwitchKeyControl value={s.customToggleKey || ""} japaneseKeyboard={ctx.japaneseKeyboard}
            onChange={(value) => set("customToggleKey", value)} />
        ) : null}>
          <Segmented label={g.switchKey.title} value={s.toggleKey} options={toggleKeys} onChange={(value) => set("toggleKey", value)} />
        </Row>
      ),
    },
    {
      id: "switchOrder", page: "keys", group: "switching", keys: ["switchOrder", "switchModes", "japaneseEnabled", "mixedTypingEnabled"],
      title: g.order.title, find: [t.modes.find(t.modeNames.japanese), t.modes.find(t.modeNames.mixed), t.modes.add],
      render: () => (
        <SwitchOrder settings={s} setSetting={set} japaneseInstalled={ctx.japaneseInstalled} japaneseInstalling={ctx.japaneseInstalling}
          addJapanese={ctx.japaneseAddable ? addJapanese : null} japaneseError={ctx.japaneseDataError} />
      ),
    },
    toggle("altSwitches", "keys", "switching", "switch_left", g.altSwitches, "altSwitches", {
      detail: ctx.japaneseKeyboard, keys: ["altLeftMode", "altRightMode"],
      sub: () => s.altSwitches && (() => {
        const alt = g.altSwitches;
        const modes = [
          ...(ctx.japaneseInstalled && ctx.on.japanese ? [[0, alt.japanese]] : []),
          ...(ctx.japaneseInstalled && ctx.on.mixed ? [[1, alt.mixed]] : []),
          [2, alt.auto], [3, alt.direct], [4, alt.none],
        ];
        return (
          <div className="alt-modes">
            <label>{alt.left}</label>
            <Segmented label={alt.left} value={s.altLeftMode} options={modes} onChange={(value) => set("altLeftMode", value)} />
            <label>{alt.right}</label>
            <Segmented label={alt.right} value={s.altRightMode} options={modes} onChange={(value) => set("altRightMode", value)} />
          </div>
        );
      })(),
    }),
    {
      id: "startMode", page: "keys", group: "switching", keys: ["startMode"], title: g.startMode.title, detail: true,
      render: () => (
        <Row icon="power_settings_new" title={g.startMode.title}>
          <Select label={g.startMode.title} value={startModes.some(([value]) => value === s.startMode) ? s.startMode : 0}
            options={startModes} onChange={(value) => set("startMode", value)} />
        </Row>
      ),
    },
    toggle("modePerApp", "keys", "switching", "apps", g.modePerApp, "modePerApp", { detail: true }),
    {
      id: "ctrlShift", page: "keys", group: "switching", keys: [], title: g.ctrlShift.title, about: g.ctrlShift.description, detail: true,
      render: () => (
        <Row icon="keyboard_command_key" title={g.ctrlShift.title} description={g.ctrlShift.description}>
          <Toggle label={g.ctrlShift.title} checked={ctx.windowsInput.ctrlShift}
            onChange={(value) => ctx.runAction("windows.ctrlShift", { on: value })} />
        </Row>
      ),
    },
    choice("keyboard", "keys", "keyboard", "keyboard_alt", g.keyboard, "keyboardType",
      [[0, g.keyboard.detect], [1, g.keyboard.japanese], [2, g.keyboard.us]]),
    {
      id: "keyboardLayout", page: "keys", group: "keyboard", keys: [], title: t.keyboardLayout.title,
      about: t.keyboardLayout.description, detail: !ctx.keyboardLayout?.installed,
      find: ["QWERTY", "Dvorak", "Colemak", "Oonishi", "大西配列", "Astarte", "QMK", "Vial", "VIA", "KLE", "分割", "split"],
      render: () => (
        <KeyboardLayoutEntryRow keyboardLayout={ctx.keyboardLayout} runAction={ctx.runAction}
          setConfirm={ctx.setConfirm} openPage={ctx.openKeyboardLayout} />
      ),
    },
    {
      id: "keyPreset", page: "keys", group: "keyboard", keys: ["keyPreset"], title: t.keymap.preset.title, about: t.keymap.preset.description,
      render: () => (
        <Row icon="keyboard" title={t.keymap.preset.title} description={t.keymap.preset.description}>
          <Select label={t.keymap.preset.title} value={s.keyPreset ?? 0} options={t.keymap.preset.names.map((name, i) => [i, name])}
            onChange={(value) => set("keyPreset", value)} />
        </Row>
      ),
    },
    {
      id: "romaji", page: "keys", group: "typing", keys: [], title: j.romaji.title,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed),
      render: () => <LinkRow icon="table" title={j.romaji.title} description={j.romaji.description} onClick={ctx.openRomaji} />,
    },
    {
      id: "keyList", page: "keys", group: "typing", keys: [], title: t.keysRow,
      render: () => <LinkRow icon="keyboard_command_key" title={t.keysRow} onClick={() => ctx.showKeys("all")} />,
    },
    {
      id: "keymap", page: "keys", group: "typing", keys: ["keyChanges"], title: t.keymap.edit.title, about: t.keymap.edit.description,
      render: () => <LinkRow icon="edit" title={t.keymap.edit.title} description={t.keymap.edit.description} onClick={ctx.openKeymap} />,
    },

    // 見た目と表示
    {
      id: "looks", page: "appearance", group: "look", keys: ["candidateWindowStyle"], title: g.candidates, bare: true,
      render: () => (
        <div className="looks" role="radiogroup" aria-label={g.candidates}>
          {["glass", "simple"].map((look, value) => (
            <button key={look} type="button" role="radio" aria-checked={s.candidateWindowStyle === value} className="look"
              onClick={() => set("candidateWindowStyle", value)}>
              <picture>
                <source media="(prefers-color-scheme: dark)" srcSet={`./assets/candidates/${look}-dark.png`} />
                <img src={`./assets/candidates/${look}-light.png`} alt="" />
              </picture>
              {g.styles[look]}
            </button>
          ))}
        </div>
      ),
    },
    {
      id: "lookPreset", page: "appearance", group: "look", keys: [], title: g.lookPreset.title, about: g.lookPreset.description,
      render: () => {
        const presets = ctx.lookPresets || [];
        const current = presets.findIndex((preset) => Object.entries(preset).every(([key, value]) => s[key] === value));
        const options = g.lookPreset.names.slice(0, presets.length).map((name, i) => [i, name]);
        if (current < 0) options.push([-1, g.lookPreset.custom]);
        return (
          <Row icon="palette" title={g.lookPreset.title} description={g.lookPreset.description}>
            <Select label={g.lookPreset.title} value={current} options={options}
              onChange={(value) => value >= 0 && ctx.applyLookPreset(value)} />
          </Row>
        );
      },
    },
    choice("windowSize", "appearance", "look", "text_fields", g.windowSize, "candidateWindowScale",
      [[90, g.windowSize.small], [100, g.windowSize.normal], [120, g.windowSize.large], [145, g.windowSize.larger]]),
    {
      id: "rows", page: "appearance", group: "look", keys: ["candidateRows"], title: g.rows.title,
      render: () => <RowsRow settings={s} setSetting={set} title={g.rows.title} description={g.rows.description} />,
    },
    toggle("numberKeys", "appearance", "look", "format_list_numbered", g.numberKeys, "candidateNumberKeys"),
    toggle("meanings", "appearance", "look", "menu_book", g.meanings, "meaningsEnabled", {
      keys: ["meaningsInUiLanguage"],
      sub: () => s.meaningsEnabled && ctx.japaneseInstalled && (
        <Check label={g.meaningsLanguage.title} example={g.meaningsLanguage.description} checked={s.meaningsInUiLanguage}
          onChange={(value) => set("meaningsInUiLanguage", value)} />
      ),
    }),
    toggle("candidateWindow", "appearance", "look", "list_alt", g.candidateList, "candidateWindowEnabled", { detail: true }),
    toggle("indicator", "appearance", "display", "tooltip", g.indicator, "modeIndicatorEnabled", {
      keys: ["modeBadgeOnFocus"],
      sub: () => s.modeIndicatorEnabled && (
        <Check label={g.indicator.onFocus} checked={s.modeBadgeOnFocus} onChange={(value) => set("modeBadgeOnFocus", value)} />
      ),
    }),
    toggle("underline", "appearance", "display", "format_underlined", g.underline, "modeUnderlineColors"),
    toggle("taskbarText", "appearance", "display", "abc", g.taskbarText, "taskbarModeText", { detail: true }),
    toggle("companion", "appearance", "companion", "rubi", g.companion, "desktopCompanion", { detail: true }),
    toggle("companionElsewhere", "appearance", "companion", "keyboard", g.companionElsewhere, "companionHideElsewhere",
      { detail: true, show: !!s.desktopCompanion }),
    toggle("companionLocked", "appearance", "companion", "keep", g.companionLocked, "companionLocked",
      { detail: true, show: !!s.desktopCompanion }),
    choice("companionLook", "appearance", "companion", "style", g.companionLook, "companionLook",
      [[0, g.companionLook.character], [1, g.companionLook.text]], { detail: true, show: !!s.desktopCompanion }),
    choice("companionSize", "appearance", "companion", "format_size", g.companionSize, "companionSize",
      [[0, g.companionSize.small], [1, g.companionSize.medium], [2, g.companionSize.large]],
      { detail: true, show: !!s.desktopCompanion }),
    { ...toggle("rainbow", "appearance", "general", "palette", g.rainbow, "rainbowAccent", { detail: true }), hidden: "rainbow",
      find: ["rainbow", "レインボー", "にじ", "虹"] },
    { ...toggle("cat", "appearance", "general", "pets", g.cat, "catSounds", { detail: true }), hidden: "cat",
      find: ["cat", "ねこ", "猫", "ネコ"] },

    // 辞書と学習 (rendered by DictionaryPage; listed here for search & All settings)
    {
      id: "learn", page: "dictionary", group: "learning", keys: ["learningEnabled"], title: t.dictionary.learn.title,
      render: () => (
        <Row icon="school" title={t.dictionary.learn.title} description={t.dictionary.learn.description}>
          <Toggle label={t.dictionary.learn.title} checked={s.learningEnabled}
            onChange={async (value) => {
              if (await set("learningEnabled", value) && Boolean(s.socialPersonalization) !== value) await set("socialPersonalization", value ? 1 : 0);
            }} />
        </Row>
      ),
    },
    toggle("secret", "dictionary", "learning", "eye_off", t.dictionary.secret, "secretMode"),
    toggle("private", "dictionary", "learning", "globe_shield", t.dictionary.private, "noLearningInPrivate"),
    {
      id: "liveWords", page: "dictionary", group: "learning", keys: ["liveWords"], title: t.dictionary.liveWords.title,
      about: t.dictionary.liveWords.description, detail: true,
      render: () => <LiveWordsRow settings={s} setSetting={set} runAction={ctx.runAction} />,
    },
    {
      id: "encryption", page: "dictionary", group: "learning", keys: [], title: t.dictionary.encryption.title, detail: true,
      render: () => <EncryptionRow encryption={ctx.encryption} runAction={ctx.runAction} setConfirm={ctx.setConfirm} />,
    },

    // システム
    {
      id: "defaultIme", page: "system", group: "systemApps", keys: [], title: g.defaultIme.title, about: g.defaultIme.description,
      render: () => (
        <Row icon="stars" title={g.defaultIme.title} description={g.defaultIme.description}>
          <Toggle label={g.defaultIme.title} checked={ctx.windowsInput.tekitoDefault}
            disabled={ctx.windowsInput.tekitoDefault && !ctx.windowsInput.canTurnOffDefault}
            onChange={(on) => ctx.runAction(on ? "windows.default.set" : "windows.default.restore", {}, on ? g.defaultIme.made : g.defaultIme.putBackDone)} />
        </Row>
      ),
    },
    {
      id: "englishProfile", page: "system", group: "systemApps", keys: [], title: g.englishProfile.title, about: g.englishProfile.description,
      show: ctx.japaneseInstalled && ctx.windowsInput.englishProfileEnabled,
      render: () => (
        <Row icon="delete" title={g.englishProfile.title} description={g.englishProfile.description}>
          <Button variant="quiet" onClick={() => ctx.runAction("windows.englishProfile.remove", {}, g.englishProfile.removed)}>
            {g.englishProfile.remove}
          </Button>
        </Row>
      ),
    },
    {
      id: "excludedApps", page: "system", group: "systemApps", keys: ["excludedApps"], title: g.excluded.title,
      render: () => <ExcludedApps settings={s} runAction={ctx.runAction} />,
    },
    {
      id: "aiModel", page: "system", group: "ai", keys: ["aiModel", "aiDevice"], title: t.ai.title, detail: true,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed),
      render: () => <AiModelRow settings={s} setSetting={set} runAction={ctx.runAction} setConfirm={ctx.setConfirm} aiModels={ctx.aiModels} />,
    },
    {
      id: "aiGpu", page: "system", group: "ai", keys: ["aiGpu"], title: t.ai.device.gpu, detail: true,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed) && (s.aiModel || 0) > 0 && ctx.aiModels.runtime?.windowsMl &&
        s.aiDevice === 2 && gpus.length > 1,
      render: () => (
        <Row icon="memory" title={t.ai.device.gpu}>
          <Select label={t.ai.device.gpu} value={gpus.some((gpu) => gpu.id === s.aiGpu) ? s.aiGpu : 0}
            options={[[0, t.ai.device.auto], ...gpus.map((gpu) => [gpu.id, gpu.name])]} onChange={(value) => set("aiGpu", value)} />
        </Row>
      ),
    },
    {
      id: "settingsCode", page: "system", group: "systemGeneral", keys: [], title: t.settingsCode.title, about: t.settingsCode.description,
      render: () => ctx.settingsCodeRow(),
    },
    choice("language", "system", "systemGeneral", "language", g.language, "uiLanguage", [[0, g.language.system], [1, "English"], [2, "日本語"]]),
  ];
}

// What is shown: its mode on, its own condition met, and an easter egg
// only once found.
export function visible(entry, ctx) {
  if (entry.show === false) return false;
  if (entry.mode && !ctx.on[entry.mode]) return false;
  if (entry.hidden) return Boolean(entry.keys.some((key) => ctx.settings[key])) || wasFound(entry.hidden);
  return true;
}

export function RowWrap({ entry }) {
  return <div className="row-wrap" id={`row-${entry.id}`}>{entry.render()}</div>;
}

// A catalog page: its groups, with the finer ones under 詳細.
export function CatalogPage({ page, ctx, groupAction }) {
  const t = ctx.t;
  const entries = catalog(ctx).filter((entry) => entry.page === page && visible(entry, ctx));
  const groups = pageGroups[page];
  const section = (detail) => groups.map((group) => {
    const rows = entries.filter((entry) => entry.group === group && Boolean(entry.detail) === detail);
    if (rows.length === 0) return null;
    const action = !detail && groupAction ? groupAction(group) : null;
    return (
      <React.Fragment key={group}>
        {action ? (
          <div className="section-heading-row">
            <Heading>{t.groups[group]}</Heading>
            {action}
          </div>
        ) : (
          <Heading>{t.groups[group]}</Heading>
        )}
        {rows.every((entry) => entry.bare)
          ? rows.map((entry) => <RowWrap key={entry.id} entry={entry} />)
          : <Card label={t.groups[group]}>{rows.map((entry) => <RowWrap key={entry.id} entry={entry} />)}</Card>}
      </React.Fragment>
    );
  });
  return (
    <>
      {section(false)}
      {entries.some((entry) => entry.detail) && <Details id={page} title={t.details}>{section(true)}</Details>}
    </>
  );
}

// Unified Typing & conversion page: switches between mode tabs
// (Japanese, Mix, Auto) without crowding the left navigation. Mix stays
// visible whenever Japanese data is installed so users can turn it on
// right from Typing & conversion.
export function TypingPage({ ctx, activeMode, setActiveMode }) {
  const t = ctx.t;
  const available = modePages.filter((id) => (id === "mixed" ? ctx.japaneseInstalled : ctx.on[id]));
  const mode = available.includes(activeMode) ? activeMode : available[0] || "auto";
  const tabOptions = available.map((id) => [
    id,
    <span className="typing-tab-label"><ModeIcon id={id} size={16} />{t.pages[id]}</span>,
  ]);
  const copyButton = mode === "mixed" && ctx.on.japanese && ctx.on.mixed && (
    <Button variant="quiet" icon="content_copy" onClick={ctx.copyJapaneseToMix}>{t.mixed.copyFromJapanese.button}</Button>
  );
  const toggleMix = async (value) => {
    await ctx.setSetting("mixedTypingEnabled", value);
    if (value && (ctx.settings.switchModes & modeBits.mixed) === 0) {
      await ctx.setSetting("switchModes", ctx.settings.switchModes | modeBits.mixed);
    }
  };
  return (
    <>
      {available.length > 1 && (
        <div className="typing-bar">
          <Tabs label={t.pages.typing} size="small" value={mode} options={tabOptions} onChange={setActiveMode} />
        </div>
      )}
      {mode === "mixed" && (
        <Card label={t.pages.mixed}>
          <Row icon={<ModeIcon id="mixed" size={20} />} title={t.mixed.enable.title} description={t.mixed.enable.description}>
            <Toggle label={t.mixed.enable.title} checked={ctx.on.mixed} onChange={toggleMix} />
          </Row>
        </Card>
      )}
      {(mode !== "mixed" || ctx.on.mixed) && (
        <CatalogPage page={mode} ctx={ctx} groupAction={(group) => (group === "convert" ? copyButton : null)} />
      )}
    </>
  );
}
