// The keys as the text service has them (the key settings, the switch key
// and order, the user's own changes; Settings' host sends the rows): listed
// by when they apply, and changed key by key (Article 3).
import React, { useEffect, useState } from "react";
import { Checkbox } from "@fluentui/react-components";
import { useText } from "./i18n.js";
import { Button, Card, Dialog, Heading, IconButton, Keycaps, Row, Select } from "./ui.jsx";

// When a row applies, in the order listed (the names Keymap.cpp writes).
const japaneseStates = ["Idle", "Composing", "Composition", "Suggestion", "Prediction", "LiveConversion", "Conversion", "CandidateList"];
const englishStates = ["EnglishIdle", "EnglishWord", "EnglishCandidates"];
const statesFor = (japanese) => ["Any", ...(japanese ? japaneseStates : []), ...englishStates];

// What a key can do: the text being typed, then the mode.
const textActions = [
  "Convert", "NextCandidate", "PreviousCandidate", "NextPage", "PreviousPage", "FirstCandidate", "LastCandidate",
  "NextColumn", "PreviousColumn", "FocusLeft", "FocusRight", "FocusFirst", "FocusLast", "Shrink", "Grow",
  "CaretLeft", "CaretRight", "CaretStart", "CaretEnd", "DeleteForward", "Backspace", "Cancel", "Commit", "CommitToFocus",
  "ShowCandidates", "NextPrediction", "PreviousPrediction", "ClearPrediction", "CycleKana", "ToHiragana", "ToKatakana",
  "ToHalfKatakana", "ToWideAlphanumeric", "ToHalfAlphanumeric", "UndoCommit", "Forget", "Reconvert", "InsertSpace",
  "InsertOtherSpace", "Nothing",
];
const modeActions = [
  "NextMode", "ToJapanese", "ToMix", "ToAuto", "ToDirect", "ToEnglish", "JapaneseOn", "JapaneseOff", "InputHiragana", "InputKatakana",
];
// Without Japanese, only what Auto and Direct have.
const englishActions = ["Convert", "NextCandidate", "PreviousCandidate", "Backspace", "Cancel", "Commit", "Nothing",
  "NextMode", "ToAuto", "ToDirect", "ToEnglish"];
// A NextMode round's modes, as the argument names them, with their names here.
const roundModes = [["japanese", "japanese"], ["mix", "mixed"], ["auto", "auto"], ["direct", "direct"]];

// The keys named by a US keyboard's character, as a Japanese keyboard labels
// them (the key is the same place on the keyboard).
const jisLabels = { "[": "@", "]": "[", "\\": "]", "=": "^", "'": ":" };
const arrows = { Left: "←", Right: "→", Up: "↑", Down: "↓" };

// "Ctrl+Shift+Left" as keycaps.
export function chordCaps(text, japaneseKeyboard, t) {
  const parts = text.split("+");
  // A chord on the + key itself never comes (keys are named unshifted).
  const key = parts.pop();
  const names = t.keymap.keyNames;
  const label = arrows[key] || names[key] || (japaneseKeyboard && jisLabels[key]) || (key === "`" && japaneseKeyboard ? names.HankakuZenkaku : key);
  return [...parts, label];
}

// The chord ChordText writes for a key pressed in the page (by where the key
// is, as the text service names it), or null for a modifier alone.
const codeKeys = {
  Backquote: "`", Minus: "-", Equal: "=", BracketLeft: "[", BracketRight: "]", Backslash: "\\", Semicolon: ";", Quote: "'",
  Comma: ",", Period: ".", Slash: "/", IntlRo: "Oem102", IntlBackslash: "Oem102", Space: "Space", Enter: "Enter",
  NumpadEnter: "Enter", Backspace: "Backspace", Escape: "Esc", Tab: "Tab", ArrowLeft: "Left", ArrowRight: "Right",
  ArrowUp: "Up", ArrowDown: "Down", Home: "Home", End: "End", PageUp: "PageUp", PageDown: "PageDown", Delete: "Delete",
  Insert: "Insert", Convert: "Henkan", NonConvert: "Muhenkan", KanaMode: "Hiragana",
};
function keyOfEvent(event) {
  if (["Zenkaku", "Hankaku", "ZenkakuHankaku", "HankakuZenkaku"].includes(event.key)) return "HankakuZenkaku";
  const code = event.code || "";
  if (/^Key[A-Z]$/.test(code)) return code.slice(3);
  if (/^Digit[0-9]$/.test(code)) return code.slice(5);
  if (/^F([1-9]|1[0-2])$/.test(code)) return code;
  return codeKeys[code] || null;
}
function chordOfEvent(event, key) {
  const held = [[event.ctrlKey, "Ctrl"], [event.altKey, "Alt"], [event.shiftKey, "Shift"], [event.metaKey, "Win"]];
  return [...held.filter(([down]) => down).map(([, name]) => name), key].join("+");
}

// The rows in groups by when they apply: [state, rows, removed rows].
function grouped(keys, japanese) {
  return statesFor(japanese).map((state) => [
    state,
    (keys.rows || []).filter((row) => row.state === state),
    (keys.removed || []).filter((row) => row.state === state),
  ]).filter(([, rows, removed]) => rows.length + removed.length > 0);
}

// What a row does, in words.
function actionText(row, t) {
  const name = t.keymap.actions[row.op] || row.op;
  if (row.op !== "NextMode" || !row.arg) return name;
  const modes = row.arg.split(",").map((id) => roundModes.find(([argId]) => argId === id)).filter(Boolean);
  return `${name}（${modes.map(([, id]) => t.modeNames[id]).join(" → ")}）`;
}

// Every key, read only (キー操作の一覧).
export function KeymapList({ keys, japaneseKeyboard, japanese }) {
  const t = useText();
  return (
    <>
      {grouped(keys, japanese).map(([state, rows]) => rows.length > 0 && (
        <React.Fragment key={state}>
          <h3 className="key-heading">{t.keymap.states[state]}</h3>
          <ul className="list key-list">
            {rows.map((row) => (
              <li key={row.key}><span className="text">{actionText(row, t)}</span><Keycaps keys={chordCaps(row.key, japaneseKeyboard, t)} /></li>
            ))}
          </ul>
        </React.Fragment>
      ))}
      <p className="muted key-note">{t.keymap.taskbar}</p>
    </>
  );
}

// キーの割り当て: every key, each changed, taken away or put back.
export function KeymapPage({ keys, japaneseKeyboard, japanese, runAction, setConfirm, back }) {
  const t = useText();
  const k = t.keymap;
  const [form, setForm] = useState(null);
  const own = (keys.rows || []).some((row) => row.own) || (keys.removed || []).length > 0;
  const edit = (row) => setForm({ from: row, state: row.state, key: row.key, op: row.op, arg: row.arg });
  return (
    <>
      <Button icon="chevron_left" variant="quiet" className="back" onClick={back}>{k.back}</Button>
      <Card label={k.edit.title}>
        <Row icon="edit" title={k.edit.title} description={k.edit.description}>
          <Button disabled={!own} onClick={() => setConfirm({
            title: k.putAllBackTitle, message: k.putAllBackMessage, confirmLabel: k.putBack, danger: true,
            action: () => runAction("keys.reset", {}, k.allPutBack),
          })}>{k.putAllBack}</Button>
          <Button variant="primary" onClick={() => setForm({ from: null, state: "Any", key: "", op: "Nothing", arg: "" })}>{k.add}</Button>
        </Row>
      </Card>
      {grouped(keys, japanese).map(([state, rows, removed]) => (
        <React.Fragment key={state}>
          <Heading>{k.states[state]}</Heading>
          <Card label={k.states[state]}>
            <ul className="list key-list is-editable" aria-label={k.states[state]}>
              {rows.map((row) => {
                const name = actionText(row, t);
                return (
                  <li key={row.key}>
                    <span className="text">{name}</span>
                    {row.own && <span className="tag">{k.changed}</span>}
                    <Keycaps keys={chordCaps(row.key, japaneseKeyboard, t)} />
                    <IconButton icon="edit" label={k.change(name)} onClick={() => edit(row)} />
                    {row.own
                      ? <IconButton icon="undo" label={k.putBack} onClick={() => runAction("keys.restore", { state: row.state, key: row.key }, k.saved)} />
                      : <IconButton icon="close" label={k.remove(name)} onClick={() => runAction("keys.remove", { state: row.state, key: row.key }, k.saved)} />}
                  </li>
                );
              })}
              {removed.map((row) => (
                <li key={`removed-${row.key}`} className="is-off">
                  <span className="text">{actionText(row, t)}</span>
                  <span className="tag">{k.removed}</span>
                  <Keycaps keys={chordCaps(row.key, japaneseKeyboard, t)} />
                  <IconButton icon="undo" label={k.putBack} onClick={() => runAction("keys.restore", { state: row.state, key: row.key }, k.saved)} />
                </li>
              ))}
            </ul>
          </Card>
        </React.Fragment>
      ))}
      <Dialog open={Boolean(form)} title={form?.from ? k.change(actionText(form.from, t)) : k.add} onClose={() => setForm(null)}>
        {form && (
          <KeyForm form={form} setForm={setForm} keys={keys} japaneseKeyboard={japaneseKeyboard} japanese={japanese}
            save={async () => {
              const response = await runAction("keys.assign", {
                state: form.state, key: form.key, op: form.op, arg: form.arg,
                fromState: form.from?.state || "", fromKey: form.from?.key || "",
              }, k.saved);
              if (response.ok) setForm(null);
            }} />
        )}
      </Dialog>
    </>
  );
}

// Standalone modifier keys + special keys available in key pickers.
const pickerSpecialKeys = [
  "Shift", "LeftShift", "RightShift", "LeftAlt", "RightAlt", "LeftCtrl", "RightCtrl",
  "HankakuZenkaku", "Henkan", "Muhenkan", "Hiragana", "Katakana", "ImeOn", "ImeOff",
];

// Captures the next key chord (or standalone Shift / Alt / Ctrl tap) when active.
export function useKeyCapture(recording, onCapture, onStop, { cancelOnEscape = false } = {}) {
  useEffect(() => {
    if (!recording) return undefined;
    let modAlone = null;
    const down = (event) => {
      event.preventDefault();
      event.stopPropagation();
      if (cancelOnEscape && event.key === "Escape") {
        onStop();
        return;
      }
      if (event.key === "Alt") {
        if (!event.repeat) {
          modAlone = !modAlone && !event.ctrlKey && !event.shiftKey && !event.metaKey
            ? (event.code === "AltRight" ? "RightAlt" : "LeftAlt")
            : null;
        }
        return;
      }
      if (event.key === "Shift") {
        if (!event.repeat) {
          modAlone = !modAlone && !event.ctrlKey && !event.altKey && !event.metaKey ? "Shift" : null;
        }
        return;
      }
      if (event.key === "Control") {
        if (!event.repeat) {
          modAlone = !modAlone && !event.altKey && !event.shiftKey && !event.metaKey
            ? (event.code === "ControlRight" ? "RightCtrl" : "LeftCtrl")
            : null;
        }
        return;
      }
      modAlone = null;
      const key = keyOfEvent(event);
      if (!key) return;
      onCapture(chordOfEvent(event, key));
      onStop();
    };
    const up = (event) => {
      event.preventDefault();
      event.stopPropagation();
      if ((event.key === "Alt" || event.key === "Shift" || event.key === "Control") && modAlone) {
        onCapture(modAlone);
        onStop();
      }
    };
    window.addEventListener("keydown", down, true);
    window.addEventListener("keyup", up, true);
    return () => {
      window.removeEventListener("keydown", down, true);
      window.removeEventListener("keyup", up, true);
    };
  }, [recording, onCapture, onStop, cancelOnEscape]);
}

// Inline recorder + picker for the Custom Switch Key row.
export function CustomSwitchKeyControl({ value, japaneseKeyboard, onChange }) {
  const t = useText();
  const k = t.keymap;
  const sw = t.general.switchKey;
  const [recording, setRecording] = useState(false);
  useKeyCapture(recording, onChange, () => setRecording(false), { cancelOnEscape: true });
  return (
    <div className="row-panel" style={{ gap: 8 }}>
      <div className="key-capture">
        {value ? <Keycaps keys={chordCaps(value, japaneseKeyboard, t)} /> : <span className="muted">{recording ? sw.recording : sw.none}</span>}
        <Button variant={recording ? "primary" : ""} onClick={() => setRecording(!recording)}>{recording ? sw.recording : sw.set}</Button>
        <Select label={k.otherKeys} placeholder={k.otherKeys} value=""
          options={pickerSpecialKeys.map((key) => [key, k.keyNames[key]])}
          onChange={(key) => { if (key) { setRecording(false); onChange(key); } }} />
      </div>
      <small className="muted">{sw.hint}</small>
    </div>
  );
}

// A key's when, which key and what it does.
function KeyForm({ form, setForm, keys, japaneseKeyboard, japanese, save }) {
  const t = useText();
  const k = t.keymap;
  const [recording, setRecording] = useState(false);
  const set = (changes) => setForm({ ...form, ...changes });
  useKeyCapture(recording, (key) => setForm((value) => ({ ...value, key })), () => setRecording(false));
  const actions = japanese ? [...textActions, ...modeActions] : englishActions;
  const other = pickerSpecialKeys;
  // Another row for this key, when it is now: saving puts this in its place.
  const taken = form.key && (keys.rows || []).find((row) => row.state === form.state && row.key === form.key &&
    !(form.from && row.state === form.from.state && row.key === form.from.key));
  const round = form.arg ? form.arg.split(",") : [];
  const toggleRound = (id, on) => set({ arg: roundModes.map(([argId]) => argId).filter((argId) => (argId === id ? on : round.includes(argId))).join(",") });
  const ready = form.key && (form.op !== "NextMode" || round.length > 1);
  return (
    <form className="key-form" onSubmit={(event) => { event.preventDefault(); if (ready) save(); }}>
      <label>{k.when}</label>
      <Select label={k.when} value={form.state} options={statesFor(japanese).map((state) => [state, k.states[state]])}
        onChange={(state) => set({ state })} />
      <label>{k.key}</label>
      <div className="key-capture">
        {form.key ? <Keycaps keys={chordCaps(form.key, japaneseKeyboard, t)} /> : <span className="muted">{recording ? k.recording : ""}</span>}
        <Button variant={recording ? "primary" : ""} onClick={() => setRecording(!recording)}>{recording ? k.recording : k.record}</Button>
        <Select label={k.otherKeys} placeholder={k.otherKeys} value=""
          options={other.map((key) => [key, k.keyNames[key]])}
          onChange={(key) => { if (key) { setRecording(false); set({ key }); } }} />
      </div>
      <label>{k.action}</label>
      <Select label={k.action} value={form.op} options={actions.map((op) => [op, k.actions[op]])}
        onChange={(op) => set({ op, arg: op === "NextMode" ? (form.arg || "japanese,auto") : "" })} />
      {form.op === "NextMode" && (
        <>
          <label>{k.round}</label>
          <div className="key-round">
            {roundModes.filter(([, id]) => japanese || id === "auto" || id === "direct").map(([argId, id]) => (
              <Checkbox key={argId} label={t.modeNames[id]} checked={round.includes(argId)}
                onChange={(event, data) => toggleRound(argId, Boolean(data.checked))} />
            ))}
          </div>
        </>
      )}
      {taken && <p className="key-warning">{k.inUse(actionText(taken, t))}</p>}
      <div className="dialog-actions">
        <Button variant="primary" type="submit" disabled={!ready}>{t.save}</Button>
        <Button onClick={() => setForm(null)}>{t.cancel}</Button>
      </div>
    </form>
  );
}
