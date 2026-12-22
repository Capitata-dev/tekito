// ホーム: search + tag filter at the top, and a calm Fluent 2 quick dashboard
// (input modes + high-frequency quick settings) when not searching.
// すべての設定: every setting on one page (with filter & Changed tab).
import React, { useEffect, useRef, useState } from "react";
import { Mascot } from "./mascot.jsx";
import { catalog, modePages, navPages, visible } from "./catalog.jsx";
import { revealHidden } from "./rows.jsx";
import { tagOrder, tagsOf } from "./tags.js";
import { Button, Card, Heading, LinkRow, ModeIcon, Symbol, Tabs, TextBox } from "./ui.jsx";

// Pages outside the catalog that Home also finds.
function otherEntries(t, japaneseInstalled) {
  const d = t.dictionary;
  const a = t.about;
  return [
    ...(japaneseInstalled ? [["japaneseWords", "dictionary", "book", d.japaneseWords.title]] : []),
    ["englishWords", "dictionary", "book", d.englishWords.title], ["dictionaryFiles", "dictionary", "folder", d.files.title],
    ["learned", "dictionary", "history", d.learned.title],
    ...(japaneseInstalled ? [["report", "about", "feedback", a.report.title]] : []), ["bug", "about", "bug_report", a.bug.title],
    ["feature", "about", "lightbulb", a.feature.title], ["releases", "about", "history", a.releases.title],
    ["diagnostics", "about", "content_copy", a.diagnostics], ["license", "about", "gavel", a.license],
  ].map(([id, page, icon, title, details]) => ({ id, page, icon, title, details, other: true }));
}

function findSettings(ctx, needle, picked) {
  const t = ctx.t;
  const matches = (entry) => !needle ||
    [entry.title, entry.about, ...(entry.find || []), ...tagsOf(entry).map((tag) => t.tags[tag])]
      .some((name) => typeof name === "string" && name.toLowerCase().includes(needle));
  const tagged = (entry) => picked.every((tag) => tagsOf(entry).includes(tag));
  const entries = catalog(ctx);
  const eggs = needle && picked.length === 0 ? entries.filter((entry) => entry.hidden && entry.find.includes(needle)) : [];
  const shown = entries.filter((entry) => !entry.hidden && !entry.bare && visible(entry, ctx) && tagged(entry) && matches(entry));
  const others = otherEntries(t, ctx.japaneseInstalled).filter((entry) => tagged(entry) && matches(entry));
  return [...eggs, ...shown, ...others];
}

// Destination label for a setting's page (shows the mode tab for Typing pages).
function pageLabel(t, entry) {
  if (modePages.includes(entry.page)) return t.home.openInMode(t.pages.typing, t.pages[entry.page]);
  return t.home.openIn(t.pages[entry.page]);
}

function goTo(ctx, entry) {
  if (entry.hidden) revealHidden(entry.hidden);
  if (modePages.includes(entry.page)) {
    ctx.open("typing", entry.other ? undefined : entry.id, entry.detail ? entry.page : entry.details, entry.page);
  } else {
    ctx.open(entry.page, entry.other ? undefined : entry.id, entry.detail ? entry.page : entry.details);
  }
}

export function HomePage({ ctx, defaults, currentMode }) {
  const t = ctx.t;
  const h = t.home;
  const [query, setQuery] = useState("");
  const [picked, setPicked] = useState([]);
  const [showTags, setShowTags] = useState(false);
  const input = useRef(null);
  const needle = query.trim().toLowerCase();
  const searching = needle.length > 0 || picked.length > 0;
  const found = searching ? findSettings(ctx, needle, picked) : [];
  const toggleTag = (tag) => setPicked((list) => (list.includes(tag) ? list.filter((one) => one !== tag) : [...list, tag]));
  const onKeyDown = (event) => {
    if (event.key === "Escape") {
      setQuery("");
      setPicked([]);
    }
    if (event.key === "Enter" && !event.nativeEvent.isComposing && found[0]) goTo(ctx, found[0]);
  };

  const allEntries = catalog(ctx).filter((entry) => visible(entry, ctx) && !entry.bare);
  const changedCount = allEntries.filter((entry) =>
    entry.keys.some((key) => key in defaults && JSON.stringify(ctx.settings[key]) !== JSON.stringify(defaults[key]))
  ).length;

  // High-frequency settings surfaced directly on Home for instant access.
  const quickIds = [
    ...(!ctx.windowsInput.tekitoDefault ? ["defaultIme"] : []),
    "switchKey",
    ctx.on.japanese ? "japanese.live" : "auto.englishCorrection",
    "lookPreset",
    "learn",
  ];
  const quickEntries = quickIds.map((id) => allEntries.find((entry) => entry.id === id)).filter(Boolean);

  const modes = [
    ...(ctx.japaneseInstalled ? ["japanese", "mixed"] : []),
    "auto",
    "direct",
  ];

  const openModeCard = (id) => {
    if (id === "direct") {
      ctx.open("keys");
      return;
    }
    if (!ctx.on[id]) {
      ctx.open("keys", "switchOrder");
      return;
    }
    ctx.open("typing", undefined, undefined, id);
  };

  return (
    <div className="home">
      <div className="home-top">
        <div className="home-search-row">
          <Mascot follow size={34} mood={needle ? "listening" : "idle"} />
          <TextBox ref={input} className="home-search" aria-label={t.search} placeholder={t.search}
            value={query} onChange={(event) => setQuery(event.target.value)} onKeyDown={onKeyDown}
            onPointerDown={() => setShowTags(true)}
            before={<Symbol name="search" size={18} />} />
        </div>
        {(showTags || searching) && (
          <div className="tag-chips" role="group" aria-label={t.search}>
            {tagOrder.filter((tag) => (tag !== "japanese" && tag !== "mixed") || ctx.japaneseInstalled).map((tag) => (
              <button key={tag} type="button" className={`tag-chip ${picked.includes(tag) ? "is-on" : ""}`} aria-pressed={picked.includes(tag)}
                onClick={() => toggleTag(tag)}>
                {picked.includes(tag) && <Symbol name="check" size={12} />}{t.tags[tag]}
              </button>
            ))}
          </div>
        )}
      </div>

      {searching && found.length > 0 && (
        <Card label={t.search} className="home-tagged">
          {found.map((entry) => (entry.other ? (
            <div key={entry.id} className="row-wrap">
              <LinkRow icon={entry.icon} title={entry.title} description={t.pages[entry.page]} onClick={() => goTo(ctx, entry)} />
            </div>
          ) : (
            <div key={entry.id} className="row-wrap">
              {entry.render()}
              <div className="answer-foot">
                <Button variant="quiet" onClick={() => goTo(ctx, entry)}>{pageLabel(t, entry)}</Button>
              </div>
            </div>
          )))}
        </Card>
      )}
      {searching && found.length === 0 && <Card label={t.search} className="home-results"><p className="result-empty">{t.noResults}</p></Card>}

      {!searching && (
        <>
          <div className="home-section">
            <Heading>{h.modesTitle}</Heading>
            <div className="mode-cards">
              {modes.map((id) => {
                const isOn = Boolean(ctx.on[id]);
                const isCurrent = currentMode === id;
                const stateText = isCurrent ? t.inUse : isOn ? h.modeActive : h.modeOff;
                return (
                  <button key={id} type="button"
                    className={`mode-card ${isCurrent ? "is-current" : ""} ${isOn ? "" : "is-off"}`}
                    onClick={() => openModeCard(id)}>
                    <span className="mode-card-head">
                      <span className="mode-card-left">
                        <ModeIcon id={id} size={18} />
                        <span>{t.modeNames[id]}</span>
                      </span>
                      <span className="mode-card-state">{stateText}</span>
                    </span>
                    <small>{h.modeDesc[id]}</small>
                  </button>
                );
              })}
            </div>
          </div>

          {quickEntries.length > 0 && (
            <div className="home-section">
              <Heading>{h.quickTitle}</Heading>
              <Card label={h.quickTitle}>
                {quickEntries.map((entry) => (
                  <div key={entry.id} className="row-wrap">{entry.render()}</div>
                ))}
              </Card>
            </div>
          )}

          <nav className="home-links" aria-label={t.settings}>
            <Button variant="quiet" icon="checklist" onClick={() => ctx.open("all")}>
              {changedCount > 0 ? `${t.pages.all}（${h.changedCount(changedCount)}）` : t.pages.all}
            </Button>
          </nav>
        </>
      )}
    </div>
  );
}

// すべての設定: every page's settings, optionally filtered to changed ones or
// by text, each with its way back to how TEKITO comes.
const allPageOrder = ["japanese", "mixed", "auto", ...navPages.filter((p) => p !== "home" && p !== "typing")];

export function AllSettingsPage({ ctx, defaults }) {
  const t = ctx.t;
  const all = t.all;
  const [changedOnly, setChangedOnly] = useState(false);
  const [filter, setFilter] = useState("");
  const entries = catalog(ctx).filter((entry) => visible(entry, ctx) && !entry.bare);
  const resettable = (entry) => entry.keys.filter((key) => key in defaults && !Array.isArray(defaults[key]));
  const changed = (entry) => entry.keys.some((key) => key in defaults && JSON.stringify(ctx.settings[key]) !== JSON.stringify(defaults[key]));
  const needle = filter.trim().toLowerCase();
  const matches = (entry) => !needle ||
    [entry.title, entry.about, ...(entry.find || []), ...tagsOf(entry).map((tag) => t.tags[tag])]
      .some((name) => typeof name === "string" && name.toLowerCase().includes(needle));
  const shown = (changedOnly ? entries.filter(changed) : entries).filter(matches);
  const reset = async (entry) => {
    for (const key of resettable(entry)) {
      if (JSON.stringify(ctx.settings[key]) !== JSON.stringify(defaults[key])) await ctx.setSetting(key, defaults[key]);
    }
  };
  const count = entries.filter(changed).length;
  const sectionHeading = (page) => (modePages.includes(page) ? `${t.pages.typing} — ${t.pages[page]}` : t.pages[page]);
  const openSection = (page) => (modePages.includes(page) ? ctx.open("typing", undefined, undefined, page) : ctx.open(page));
  return (
    <>
      <div className="all-bar">
        <Tabs label={t.pages.all} value={changedOnly} options={[[false, all.every], [true, all.changed(count)]]} onChange={setChangedOnly} />
        <TextBox className="all-filter" aria-label={all.filter} placeholder={all.filter} value={filter}
          onChange={(event) => setFilter(event.target.value)} before={<Symbol name="search" size={18} />} />
      </div>
      {allPageOrder.filter((page) => shown.some((entry) => entry.page === page)).map((page) => (
        <React.Fragment key={page}>
          <Heading>
            <button type="button" className="heading-link" onClick={() => openSection(page)}>
              {sectionHeading(page)}<Symbol name="chevron_right" size={16} />
            </button>
          </Heading>
          <Card label={sectionHeading(page)}>
            {shown.filter((entry) => entry.page === page).map((entry) => (
              <div key={entry.id} className="row-wrap" id={`row-${entry.id}`}>
                {entry.render()}
                {changedOnly && resettable(entry).length > 0 && (
                  <div className="answer-foot"><Button variant="quiet" icon="restart_alt" onClick={() => reset(entry)}>{all.reset}</Button></div>
                )}
              </div>
            ))}
          </Card>
        </React.Fragment>
      ))}
      {shown.length === 0 && <Card label={t.pages.all}><p className="answer-status">{needle ? t.noResults : all.none}</p></Card>}
    </>
  );
}
