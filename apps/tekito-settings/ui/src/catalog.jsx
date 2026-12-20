// Every setting once: its page, group, the keys it stores, and its row. The
// pages, Home's search (with the tags in tags.js) and All settings are drawn
// from this list. Japanese, Mix and Auto each have their own page with their
// own settings (UserSettings::japanese, mix, english): what Japanese mode and
// Mix both have is drawn for each from one definition (typingRows), with
// each mode's own keys.
import React from "react";
import { Button, Card, Check, Details, Heading, Keycaps, LinkRow, Row, Segmented, Select, Slider, Toggle } from "./ui.jsx";
import {
  AiModelRow, ExcludedApps, kanjiStop, kanjiStops, NumbersRow, PostalCodes, RowsRow, SpecialRow,
  EncryptionRow, LiveWordsRow, SwitchOrder, switchKeyCaps, wasFound, WidthsRow,
} from "./rows.jsx";

// The pages in the list's order; All settings and About sit at its foot.
export const navPages = ["home", "general", "japanese", "mixed", "auto", "candidates", "keys", "dictionary"];
export const footPages = ["all", "about"];
// The pages of a mode, shown while the mode is on.
export const modePages = ["japanese", "mixed", "auto"];
// The other pages' icons (a mode's page has the mode's own).
export const navIcons = {
  home: "home", general: "settings", candidates: "list_alt", keys: "keyboard", dictionary: "menu_book", all: "checklist", about: "info",
};
// The pages drawn from the catalog, and their groups in order.
export const pageGroups = {
  general: ["switching", "display", "ai", "apps", "general"],
  japanese: ["convert", "predict", "slips", "notation", "list", "keys"],
  mixed: ["convert", "predict", "slips", "english", "notation", "list", "display", "keys"],
  auto: ["slips", "predict", "notation", "keys"],
  candidates: ["look", "list", "extra"],
  keys: ["keyboard", "typing"],
};

export function catalog(ctx) {
  const { t, settings: s, setSetting: set } = ctx;
  const g = t.general;
  const j = t.japanese;
  const m = t.mixed;
  const a = t.auto;
  // A mode's page holds that mode's own settings: each one's row knows it.
  const modeOf = (page) => (modePages.includes(page) ? page : undefined);
  // A switch: [id, page, group, icon, text, key, options]. `tag`: the id
  // its tags are kept under (tags.js), when it is not `id`.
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
  // Any other row: its fields, with the page's mode.
  const row = (entry) => ({ ...entry, mode: modeOf(entry.page) });

  const startModes = [[0, g.startMode.last]].concat(
    (ctx.japaneseInstalled ? [[1, "japanese"], [2, "mixed"]] : []).concat([[3, "auto"], [4, "direct"]])
      .filter(([, mode]) => ctx.on[mode]).map(([value, mode]) => [value, t.modeNames[mode]]));
  const toggleKeys = [1, 2, 3].map((value) => {
    const caps = switchKeyCaps(value, ctx.japaneseKeyboard, t);
    return [value, <Keycaps keys={caps} />, caps.join(" + ")];
  }).concat([[0, g.switchKey.none]]);
  const gpus = ctx.aiModels.gpus || [];
  const delays = (values) => values.map((value, index) => [value, [j.delays.none, j.delays.short, j.delays.medium, j.delays.long][index]]);
  const spellings = a.spelling.options.map((name, value) => [value, name]);

  // What Japanese mode and Mix each have, as rows of the mode's page, set
  // with the mode's own keys (japaneseX for Japanese mode, mixX for Mix).
  const typingRows = (page) => {
    const prefix = page === "mixed" ? "mix" : "japanese";
    const key = (name) => `${prefix}${name}`;
    const id = (name) => `${page}.${name}`;
    // Mix's own wording where it has some.
    const words = (name) => (page === "mixed" ? { ...j[name], ...m[name] } : j[name]);
    const both = (name, group, icon, words, keyName, opts = {}) => toggle(id(name), page, group, icon, words, key(keyName), { ...opts, tag: name });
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
      // Digits typed as the style writes them: kanji and official documents'
      // 1億2,345万 start from half-width digits, not a width chosen before.
      await set(key("DigitWidth"), value <= 3 ? value - 1 : 0);
    };
    const kanjiDelays = delays([0, 300, 700, 1500]);
    const stop = kanjiStop(s, prefix);
    return [
      // 変換
      both("live", "convert", "bolt", words("live"), "LiveConversion", {
        keys: [key("LiveRefine")],
        sub: () => s[key("LiveConversion")] && (
          <Check label={j.live.refine} checked={s[key("LiveRefine")]} onChange={(value) => set(key("LiveRefine"), value)} />
        ),
      }),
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
      ...(page === "mixed" ? [
        choice(id("singleVowel"), page, "convert", "text_format", m.singleVowel, "mixSingleVowelKana",
          [[true, m.singleVowel.kana], [false, m.singleVowel.letter]], { detail: true, tag: "singleVowel" }),
        choice(id("either"), page, "convert", "translate", m.either, "mixEnglishFirst",
          [[false, m.either.japanese], [true, m.either.english]], { detail: true, tag: "either" }),
        toggle(id("rejudge"), page, "convert", "swap_horiz", m.rejudge, "mixRejudgeSettled", { detail: true, tag: "rejudge" }),
        toggle(id("sentence"), page, "convert", "notes", m.sentence, "mixSentenceCandidate", { detail: true, tag: "sentenceCandidate" }),
      ] : []),

      // 予測
      both("prediction", "predict", "lightbulb", words("prediction"), "PredictionEnabled"),

      // 入力ミス
      both("slipAutoApply", "slips", "spellcheck", j.slipAutoApply, "SlipAutoApply"),
      both("soundReadings", "slips", "record_voice_over", j.soundReadings, "SoundReadings", { detail: true }),
      both("spaceless", page === "mixed" ? "english" : "slips", "space_bar", m.spaceless, "SpacelessEnglish",
        { detail: page !== "mixed" }),
      ...(page === "mixed" ? [
        toggle(id("englishCorrection"), page, "english", "spellcheck", m.correction, "mixCorrection", { tag: "englishCorrection" }),
        choice(id("spelling"), page, "english", "flag", a.spelling, "mixEnglishSpelling", spellings, { tag: "spelling" }),
        toggle(id("doubled"), page, "english", "repeat", a.doubled, "mixDoubledWordCheck", { detail: true, tag: "doubled" }),
      ] : []),

      // 表記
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
      row({
        id: id("widths"), page, group: "notation", tag: "widths", title: t.widths.title,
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
      both("kanjiVariants", "notation", "ink_highlighter", j.kanjiVariants, "KanjiVariants", { detail: true }),

      // 候補
      both("firstPageSymbol", "list", "mood", words("firstPageSymbol"), "FirstPageSymbol", { detail: true }),
      both("typedForms", "list", "text_fields", j.typedForms, "TypedForms", { detail: true }),
      both("chunks", "list", "segment", j.chunks, "ChunkCandidates", { detail: true }),
      both("showTypedKeys", "list", "keyboard", j.showTypedKeys, "ShowTypedKeys", { detail: true }),

      // Mix's own look while typing.
      ...(page === "mixed" ? [
        toggle(id("mixMarker"), page, "display", "ink_highlighter", m.marker, "mixSettledMarker", { detail: true, tag: "mixMarker" }),
        toggle(id("mixEnglishUnderline"), page, "display", "format_underlined", m.englishUnderline, "mixEnglishUnderline",
          { detail: true, tag: "mixEnglishUnderline" }),
      ] : []),

      // キー
      ...(page === "japanese" ? [
        toggle(id("kanaInput"), page, "keys", "keyboard", j.kanaInput, "japaneseKanaInput", {
          tag: "kanaInput", keys: ["japaneseKanaInputKey"],
          sub: () => <Check label={j.kanaInput.key} checked={s.japaneseKanaInputKey} onChange={(value) => set("japaneseKanaInputKey", value)} />,
        }),
      ] : []),
      both("brackets", "keys", "data_object", g.brackets, "BracketPairs"),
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
    // 一般
    {
      id: "switchKey", page: "general", group: "switching", keys: ["toggleKey"], title: g.switchKey.title,
      render: () => (
        <Row icon="keyboard" title={g.switchKey.title}>
          <Segmented label={g.switchKey.title} value={s.toggleKey} options={toggleKeys} onChange={(value) => set("toggleKey", value)} />
        </Row>
      ),
    },
    {
      id: "switchOrder", page: "general", group: "switching", keys: ["switchOrder", "switchModes", "japaneseEnabled", "mixedTypingEnabled"],
      title: g.order.title, find: [t.modes.find(t.modeNames.japanese), t.modes.find(t.modeNames.mixed), t.modes.add],
      render: () => (
        <SwitchOrder settings={s} setSetting={set} japaneseInstalled={ctx.japaneseInstalled} japaneseInstalling={ctx.japaneseInstalling}
          addJapanese={ctx.japaneseAddable ? addJapanese : null} japaneseError={ctx.japaneseDataError} />
      ),
    },
    // Under the switch key and order; on a keyboard without the Japanese
    // keys shown at once, otherwise under 詳細.
    toggle("altSwitches", "general", "switching", "switch_left", g.altSwitches, "altSwitches", {
      detail: ctx.japaneseKeyboard, keys: ["altLeftMode", "altRightMode"],
      sub: () => s.altSwitches && (() => {
        // The modes there are, then none.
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
      id: "ctrlShift", page: "general", group: "switching", keys: [], title: g.ctrlShift.title, about: g.ctrlShift.description, detail: true,
      render: () => (
        <Row icon="keyboard_command_key" title={g.ctrlShift.title} description={g.ctrlShift.description}>
          <Toggle label={g.ctrlShift.title} checked={ctx.windowsInput.ctrlShift}
            onChange={(value) => ctx.runAction("windows.ctrlShift", { on: value })} />
        </Row>
      ),
    },
    {
      id: "defaultIme", page: "general", group: "switching", keys: [], title: g.defaultIme.title, about: g.defaultIme.description, detail: true,
      render: () => (
        <Row icon="stars" title={g.defaultIme.title} description={g.defaultIme.description}>
          {ctx.windowsInput.defaultSaved && (
            <Button variant="quiet" onClick={() => ctx.runAction("windows.default.restore", {}, g.defaultIme.putBackDone)}>{g.defaultIme.putBack}</Button>
          )}
          <Button disabled={ctx.windowsInput.tekitoDefault} onClick={() => ctx.runAction("windows.default.set", {}, g.defaultIme.made)}>
            {ctx.windowsInput.tekitoDefault ? g.defaultIme.isDefault : g.defaultIme.make}
          </Button>
        </Row>
      ),
    },
    {
      id: "startMode", page: "general", group: "switching", keys: ["startMode"], title: g.startMode.title, detail: true,
      render: () => (
        <Row icon="power_settings_new" title={g.startMode.title}>
          <Select label={g.startMode.title} value={startModes.some(([value]) => value === s.startMode) ? s.startMode : 0}
            options={startModes} onChange={(value) => set("startMode", value)} />
        </Row>
      ),
    },
    toggle("modePerApp", "general", "switching", "apps", g.modePerApp, "modePerApp", { detail: true }),
    {
      // A look preset puts several look settings at once; the one they match
      // is shown, Custom when none.
      id: "lookPreset", page: "general", group: "display", keys: [], title: g.lookPreset.title, about: g.lookPreset.description,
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
    toggle("indicator", "general", "display", "tooltip", g.indicator, "modeIndicatorEnabled", {
      keys: ["modeBadgeOnFocus"],
      sub: () => s.modeIndicatorEnabled && (
        <Check label={g.indicator.onFocus} checked={s.modeBadgeOnFocus} onChange={(value) => set("modeBadgeOnFocus", value)} />
      ),
    }),
    toggle("underline", "general", "display", "format_underlined", g.underline, "modeUnderlineColors", { detail: true }),
    toggle("taskbarText", "general", "display", "abc", g.taskbarText, "taskbarModeText", { detail: true }),
    // The AI model is one download for both Japanese typing modes.
    {
      id: "aiModel", page: "general", group: "ai", keys: ["aiModel", "aiDevice"], title: t.ai.title,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed),
      render: () => <AiModelRow settings={s} setSetting={set} runAction={ctx.runAction} setConfirm={ctx.setConfirm} aiModels={ctx.aiModels} />,
    },
    {
      id: "aiGpu", page: "general", group: "ai", keys: ["aiGpu"], title: t.ai.device.gpu, detail: true,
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
      id: "excludedApps", page: "general", group: "apps", keys: ["excludedApps"], title: g.excluded.title, detail: true,
      render: () => <ExcludedApps settings={s} runAction={ctx.runAction} />,
    },
    toggle("companion", "general", "general", "mood", g.companion, "desktopCompanion", { detail: true }),
    toggle("companionElsewhere", "general", "general", "keyboard", g.companionElsewhere, "companionHideElsewhere",
      { detail: true, show: !!s.desktopCompanion }),
    toggle("companionLocked", "general", "general", "keep", g.companionLocked, "companionLocked",
      { detail: true, show: !!s.desktopCompanion }),
    choice("companionLook", "general", "general", "style", g.companionLook, "companionLook",
      [[0, g.companionLook.character], [1, g.companionLook.text]], { detail: true, show: !!s.desktopCompanion }),
    choice("companionSize", "general", "general", "format_size", g.companionSize, "companionSize",
      [[0, g.companionSize.small], [1, g.companionSize.medium], [2, g.companionSize.large]],
      { detail: true, show: !!s.desktopCompanion }),
    {
      id: "settingsCode", page: "general", group: "general", keys: [], title: t.settingsCode.title, about: t.settingsCode.description,
      detail: true, render: () => ctx.settingsCodeRow(),
    },
    choice("language", "general", "general", "language", g.language, "uiLanguage", [[0, g.language.system], [1, "English"], [2, "日本語"]],
      { detail: true }),
    { ...toggle("rainbow", "general", "general", "palette", g.rainbow, "rainbowAccent", { detail: true }), hidden: "rainbow",
      find: ["rainbow", "レインボー", "にじ", "虹"] },
    { ...toggle("cat", "general", "general", "pets", g.cat, "catSounds", { detail: true }), hidden: "cat",
      find: ["cat", "ねこ", "猫", "ネコ"] },

    // 日本語、まぜ打ち
    ...typingRows("japanese"),
    ...typingRows("mixed"),

    // Auto
    toggle("auto.englishCorrection", "auto", "slips", "spellcheck", a.correction, "correctionEnabled", {
      tag: "englishCorrection", keys: ["capitalizedCorrection"],
      sub: () => s.correctionEnabled && (
        <Check label={a.capitalized.title} example={t.slips.capitalizedExample} checked={s.capitalizedCorrection}
          onChange={(value) => set("capitalizedCorrection", value)} />
      ),
    }),
    toggle("auto.atBoundary", "auto", "slips", "wand_stars", a.atBoundary, "correctAtBoundary", { detail: true, tag: "atBoundary" }),
    choice("auto.spelling", "auto", "slips", "flag", a.spelling, "englishSpelling", spellings, { tag: "spelling" }),
    toggle("auto.spaceless", "auto", "slips", "space_bar", a.spaceless, "spacelessEnglish", { tag: "spaceless" }),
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
    toggle("auto.doubleSpace", "auto", "notation", "space_bar", a.doubleSpace, "doubleSpacePeriod", { detail: true, tag: "doubleSpace" }),
    toggle("auto.smart", "auto", "notation", "format_quote", a.smart, "smartPunctuation", { detail: true, tag: "smart" }),
    toggle("auto.brackets", "auto", "keys", "data_object", g.brackets, "bracketPairs", { tag: "brackets" }),

    // 候補一覧
    {
      id: "looks", page: "candidates", group: "look", keys: ["candidateWindowStyle"], title: g.candidates, bare: true,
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
    choice("windowSize", "candidates", "look", "text_fields", g.windowSize, "candidateWindowScale",
      [[90, g.windowSize.small], [100, g.windowSize.normal], [120, g.windowSize.large], [145, g.windowSize.larger]], { detail: true }),
    {
      id: "rows", page: "candidates", group: "list", keys: ["candidateRows"], title: g.rows.title,
      render: () => <RowsRow settings={s} setSetting={set} title={g.rows.title} description={g.rows.description} />,
    },
    toggle("meanings", "candidates", "list", "menu_book", g.meanings, "meaningsEnabled", {
      keys: ["meaningsInUiLanguage"],
      sub: () => s.meaningsEnabled && ctx.japaneseInstalled && (
        <Check label={g.meaningsLanguage.title} example={g.meaningsLanguage.description} checked={s.meaningsInUiLanguage}
          onChange={(value) => set("meaningsInUiLanguage", value)} />
      ),
    }),
    toggle("candidateWindow", "candidates", "list", "list_alt", g.candidateList, "candidateWindowEnabled", { detail: true }),
    {
      id: "special", page: "candidates", group: "extra", keys: ["dateConversion", "symbolConversion", "calculatorEnabled"], title: t.special.title,
      find: [g.date.title, g.symbols.title, g.calculator.title],
      render: () => <SpecialRow settings={s} setSetting={set} />,
    },
    {
      id: "postal", page: "candidates", group: "extra", keys: [], title: j.postal.title,
      show: ctx.japaneseInstalled && (ctx.on.japanese || ctx.on.mixed),
      render: () => <PostalCodes postalCodes={ctx.postalCodes} runAction={ctx.runAction} setConfirm={ctx.setConfirm} />,
    },

    // 辞書と学習 (the page draws its own; these are for All settings, search and AI)
    {
      id: "learn", page: "dictionary", group: "learning", keys: ["learningEnabled"], title: t.dictionary.learn.title,
      render: () => (
        <Row icon="school" title={t.dictionary.learn.title} description={t.dictionary.learn.description}>
          <Toggle label={t.dictionary.learn.title} checked={s.learningEnabled}
            onChange={async (value) => {
              // One switch for everything learned from choices.
              if (await set("learningEnabled", value) && Boolean(s.socialPersonalization) !== value) await set("socialPersonalization", value ? 1 : 0);
            }} />
        </Row>
      ),
    },
    toggle("secret", "dictionary", "learning", "lock", t.dictionary.secret, "secretMode"),
    toggle("private", "dictionary", "learning", "lock", t.dictionary.private, "noLearningInPrivate"),
    {
      id: "liveWords", page: "dictionary", group: "learning", keys: ["liveWords"], title: t.dictionary.liveWords.title,
      about: t.dictionary.liveWords.description, detail: true,
      render: () => <LiveWordsRow settings={s} setSetting={set} runAction={ctx.runAction} />,
    },
    {
      id: "encryption", page: "dictionary", group: "learning", keys: [], title: t.dictionary.encryption.title, detail: true,
      render: () => <EncryptionRow encryption={ctx.encryption} runAction={ctx.runAction} setConfirm={ctx.setConfirm} />,
    },

    // キーと入力
    choice("keyboard", "keys", "keyboard", "keyboard_alt", g.keyboard, "keyboardType",
      [[0, g.keyboard.detect], [1, g.keyboard.japanese], [2, g.keyboard.us]]),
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
      id: "keymap", page: "keys", group: "typing", keys: ["keyChanges"], title: t.keymap.edit.title, about: t.keymap.edit.description, detail: true,
      render: () => <LinkRow icon="edit" title={t.keymap.edit.title} description={t.keymap.edit.description} onClick={ctx.openKeymap} />,
    },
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
export function CatalogPage({ page, ctx }) {
  const t = ctx.t;
  const entries = catalog(ctx).filter((entry) => entry.page === page && visible(entry, ctx));
  const groups = pageGroups[page];
  const section = (detail) => groups.map((group) => {
    const rows = entries.filter((entry) => entry.group === group && Boolean(entry.detail) === detail);
    if (rows.length === 0) return null;
    return (
      <React.Fragment key={group}>
        <Heading>{t.groups[group]}</Heading>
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
