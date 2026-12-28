// Optional keyboard-layouts Data Pack UI: preset picker, form-factor switch,
// easy paste / QMK / Vial / VIA / KLE / Windows OS layout import, and an
// interactive key-proximity preview backed directly by the engine's neighbor
// table.
import React, { useMemo, useState } from "react";
import { Textarea } from "@fluentui/react-components";
import { useText } from "./i18n.js";
import { Busy, Button, Card, Heading, LinkRow, Row, Segmented, Select } from "./ui.jsx";

const FORM_OPTIONS = (kl) => [
  ["staggered", kl.forms.staggered],
  ["ortho", kl.forms.ortho],
  ["split", kl.forms.split],
];

// Row shown inside Keys & switching:
// - Not installed: tucked under Details (detail: true) as a quiet add-on row
//   so general QWERTY users never see extra clutter.
// - Installed: a clean LinkRow displaying the active layout name and opening
//   the dedicated KeyboardLayoutPage subpage.
export function KeyboardLayoutEntryRow({ keyboardLayout, runAction, setConfirm, openPage }) {
  const t = useText();
  const kl = t.keyboardLayout;
  const installed = Boolean(keyboardLayout?.installed);
  const downloading = Boolean(keyboardLayout?.downloading);

  if (installed) {
    const active = keyboardLayout.active || {};
    const formLabel = kl.forms[active.form] || kl.forms.staggered;
    const summary = keyboardLayout.isDefault
      ? kl.defaultSummary
      : `${active.name || active.id || "Custom"}・${formLabel}`;
    return (
      <LinkRow icon="keyboard_alt" title={kl.title} description={summary} onClick={openPage} />
    );
  }

  const askInstall = () => setConfirm({
    title: kl.installTitle,
    message: kl.installBody,
    confirmLabel: kl.download,
    action: () => runAction("keyboardLayout.install", {}),
    link: { label: kl.useLocalFile, action: () => runAction("keyboardLayout.installLocal", {}, kl.installedNotice) },
  });

  return (
    <Row icon="keyboard_alt" title={kl.title}
      description={(
        <>
          {downloading ? "" : keyboardLayout?.error || kl.description}
          {downloading && <span className="row-status"><Busy />{kl.downloading}</span>}
        </>
      )}>
      <Button disabled={downloading} onClick={askInstall}>{kl.add}</Button>
    </Row>
  );
}

// Interactive physical keycap map driven by the real active geometry from C++.
function LayoutPreview({ active }) {
  const t = useText();
  const kl = t.keyboardLayout;
  const keys = active?.keys || [];
  const [selected, setSelected] = useState(null);

  const bounds = useMemo(() => {
    if (!keys.length) return { minX: 0, maxX: 10, minY: 0, maxY: 3 };
    let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
    for (const k of keys) {
      if (k.x < minX) minX = k.x;
      if (k.x > maxX) maxX = k.x;
      if (k.y < minY) minY = k.y;
      if (k.y > maxY) maxY = k.y;
    }
    return { minX, maxX, minY, maxY };
  }, [keys]);

  const activeKeyObj = useMemo(
    () => (selected ? keys.find((k) => k.key === selected) : null),
    [keys, selected],
  );
  const neighborSet = useMemo(
    () => new Set(activeKeyObj?.neighbors || []),
    [activeKeyObj],
  );

  if (!keys.length) return null;

  const pitch = 40;
  const keySize = 34;
  const pad = 12;
  const width = Math.max(240, (bounds.maxX - bounds.minX + 1) * pitch + pad * 2);
  const height = Math.max(120, (bounds.maxY - bounds.minY + 1) * pitch + pad * 2);

  return (
    <div className="kb-preview-wrap">
      <div className="kb-preview" style={{ width, height }} role="group" aria-label={kl.previewTitle}>
        {keys.map((k, idx) => {
          const left = pad + (k.x - bounds.minX) * pitch;
          const top = pad + (k.y - bounds.minY) * pitch;
          const isSelected = activeKeyObj && k.key === activeKeyObj.key;
          const isNeighbor = neighborSet.has(k.key);
          const handClass = active.form === "split" && k.hand ? `is-hand-${k.hand}` : "";
          return (
            <button
              key={`${k.key}-${idx}`}
              type="button"
              className={`kb-key ${isSelected ? "is-selected" : ""} ${isNeighbor ? "is-neighbor" : ""} ${handClass}`}
              style={{ left, top, width: keySize, height: keySize }}
              onClick={() => setSelected(isSelected ? null : k.key)}
              onMouseEnter={() => setSelected(k.key)}
              aria-pressed={isSelected}
              title={k.key.toUpperCase()}
            >
              {k.key.toUpperCase()}
            </button>
          );
        })}
      </div>
      <p className="muted kb-preview-note">
        {activeKeyObj
          ? kl.previewNeighbors(
              activeKeyObj.key.toUpperCase(),
              (activeKeyObj.neighbors || []).map((n) => n.toUpperCase()).join(" "),
            )
          : kl.previewHint}
      </p>
    </div>
  );
}

// Dedicated subpage opened from Keys & switching once the pack is installed.
export function KeyboardLayoutPage({ keyboardLayout, runAction, setConfirm, back }) {
  const t = useText();
  const kl = t.keyboardLayout;
  const active = keyboardLayout?.active || { id: "qwerty", name: "QWERTY", form: "staggered", keys: [] };
  const presets = keyboardLayout?.presets || [];
  const form = active.form || "staggered";

  const [pasteText, setPasteText] = useState("");
  const [pasteName, setPasteName] = useState("");

  const presetMatches = presets.some((p) => p.id === active.id);
  const presetOptions = presets.map((p) => [p.id, p.name]);
  if (!presetMatches) {
    presetOptions.push(["__custom__", `${active.name || kl.customLabel} (${kl.customLabel})`]);
  }

  const applyPaste = async (event) => {
    event.preventDefault();
    if (!pasteText.trim()) return;
    const response = await runAction(
      "keyboardLayout.importText",
      { text: pasteText, form, name: pasteName.trim() },
      (res) => res.text || kl.applied,
    );
    if (response.ok) {
      setPasteText("");
      setPasteName("");
    }
  };

  const askRemovePack = () => setConfirm({
    title: kl.removePackTitle,
    message: kl.removePackBody,
    confirmLabel: t.remove,
    danger: true,
    action: async () => {
      const res = await runAction("keyboardLayout.remove", {}, kl.removedNotice);
      if (res.ok) back();
    },
  });

  return (
    <>
      <Button icon="chevron_left" variant="quiet" className="back" onClick={back}>{kl.back}</Button>

      <Heading>{kl.presetSection}</Heading>
      <Card label={kl.presetSection}>
        <Row icon="keyboard_alt" title={kl.presetTitle} description={kl.presetDescription}>
          <Select
            label={kl.presetTitle}
            value={presetMatches ? active.id : "__custom__"}
            options={presetOptions}
            onChange={(id) => {
              if (id && id !== "__custom__") {
                runAction("keyboardLayout.selectPreset", { id }, kl.applied);
              }
            }}
          />
        </Row>
        <Row icon="keyboard" title={kl.formTitle} description={kl.formDescription}>
          <Segmented
            label={kl.formTitle}
            value={form}
            options={FORM_OPTIONS(kl)}
            onChange={(value) => runAction("keyboardLayout.setForm", { form: value }, kl.applied)}
          />
        </Row>
        <Row icon="spellcheck" title={kl.previewTitle} description={kl.previewDescription}
          sub={<LayoutPreview active={active} />}
        />
      </Card>

      <Heading>{kl.importSection}</Heading>
      <Card label={kl.importSection}>
        <Row icon="code" title={kl.pasteTitle} description={kl.pasteDescription}
          sub={(
            <form className="kb-paste-form" onSubmit={applyPaste}>
              <Textarea
                className="kb-paste-area"
                aria-label={kl.pasteTitle}
                placeholder={kl.pastePlaceholder}
                rows={5}
                value={pasteText}
                onChange={(event, data) => setPasteText(data.value)}
              />
              <div className="kb-paste-actions">
                <input
                  type="text"
                  className="kb-name-input"
                  aria-label={kl.namePlaceholder}
                  placeholder={kl.namePlaceholder}
                  value={pasteName}
                  onChange={(event) => setPasteName(event.target.value)}
                />
                <Button variant="primary" type="submit" disabled={!pasteText.trim()}>{kl.applyPaste}</Button>
              </div>
            </form>
          )}
        />
        <Row icon="upload_file" title={kl.fileTitle} description={kl.fileDescription}>
          <Button onClick={() => runAction("keyboardLayout.importFile", { form }, (res) => res.text || kl.applied)}>
            {kl.importFile}
          </Button>
          <Button variant="quiet" onClick={() => runAction("keyboardLayout.importQmkPair", {}, (res) => res.text || kl.applied)}>
            {kl.importQmkPair}
          </Button>
        </Row>
        <Row icon="language" title={kl.osTitle} description={kl.osDescription}>
          <Button onClick={() => runAction("keyboardLayout.readOs", { form }, (res) => res.text || kl.applied)}>
            {kl.readOs}
          </Button>
        </Row>
      </Card>

      <Heading>{kl.manageSection}</Heading>
      <Card label={kl.manageSection}>
        <Row icon="restart_alt" title={kl.resetTitle} description={kl.resetDescription}>
          <Button disabled={keyboardLayout?.isDefault} onClick={() => runAction("keyboardLayout.reset", {}, kl.resetDone)}>
            {kl.resetButton}
          </Button>
        </Row>
        <Row icon="delete" title={kl.removePackTitle} description={kl.removePackShort}>
          <Button variant="quiet" onClick={askRemovePack}>{kl.removePackButton}</Button>
        </Row>
      </Card>
    </>
  );
}
