<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/header-dark.png">
    <img src="docs/images/header-light.png" alt="TEKITO, a simple input method" width="600">
  </picture>
</p>

<p align="center">
  English and Japanese input for Windows.<br>
  English typos fixed on Space, romaji into Japanese that reads the whole sentence,<br>
  and nothing touched when you meant what you typed.
</p>

<p align="center">
  <a href="README_JP.md">日本語</a> ·
  <a href="#install">Install</a> ·
  <a href="#build">Build</a> ·
  <a href="https://capitata.dev">capitata.dev</a>
</p>

<p align="center">
  <img src="docs/images/typing-demo.png" alt="Typing “Thank you for your quivk reoly, I recived the flie and will check it tomorow.”: the candidate list appears under each word, and Space, the comma and the period put each slip right, so the line ends up as “Thank you for your quick reply, I received the file and will check it tomorrow.”" width="800"><br>
  <sub>English (Auto): Space, a comma or a period puts each slip right.</sub>
</p>

TEKITO is an input method (a TSF text service), so it works in ordinary
Windows apps without plugins. One input method types both languages: English
gets its spelling fixed as you go, and romaji becomes kana and kanji.
Everything runs on your PC. See [the compatibility notes](docs/compatibility.md)
for the apps it has been tried in.

## Modes

The button in the taskbar shows the mode. Click it to switch, or right-click
it to pick a mode, turn on Secret mode or open Settings.

<table>
  <tr>
    <td align="center"><img src="docs/images/mode-auto.png" width="48" alt=""></td>
    <td><b>Auto</b><br>Corrects English spelling and suggests words as you type.</td>
  </tr>
  <tr>
    <td align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/images/mode-direct-dark.png">
        <img src="docs/images/mode-direct-light.png" width="48" alt="">
      </picture>
    </td>
    <td><b>Direct</b><br>Types exactly the keys you press.</td>
  </tr>
  <tr>
    <td width="72" align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/images/mode-japanese-dark.png">
        <img src="docs/images/mode-japanese-light.png" width="48" alt="">
      </picture>
    </td>
    <td><b>Japanese</b><br>Turns romaji into kana and kanji.</td>
  </tr>
  <tr>
    <td align="center"><img src="docs/images/mode-mixed.png" width="48" alt=""></td>
    <td><b>Mix</b><br>Types Japanese and English without switching, a Space after each part.</td>
  </tr>
</table>

The switch key is Hankaku/Zenkaku on a Japanese keyboard and Alt+\` on a US
one, and can be set to Ctrl+Space, Ctrl+Shift+Space, any custom shortcut, or
a standalone Shift, Alt or Ctrl tap under **Settings → Keys & switching**. It
cycles through the modes checked under **Switch order**, in that order.
On a Japanese keyboard, Henkan switches to Japanese, Muhenkan to English, and
Hiragana to Japanese in hiragana (katakana with Shift).
**Settings → Keys & switching → Key settings** makes the keys work like the
Japanese input you know (AT style, MS style), and individual bindings can be
changed under **Settings → Keys & switching → Change the keys**.

Japanese input is optional. Without it, TEKITO provides Auto and Direct only.
TEKITO stays off in terminals, in apps running as administrator, and in any
apps listed under **Settings → System**.

**Secret mode**: until you turn it off, nothing you type is learned or kept,
in every app. It turns off when you sign out or restart.

## Typing English

In Auto, type as usual. The word you are typing is underlined and a short
list of choices appears under it.

| Key | What it does |
| --- | --- |
| Space | Applies a confident correction and adds the space. Press again to step through the choices. |
| Shift+Space | Goes back to the previous choice. |
| Tab, ↑, ↓ | Moves through the list without committing. |
| Backspace | Right after a correction, puts back what you typed. |
| Esc | Keeps what you typed. |
| Enter | Commits the choice you picked in the list (with Tab, the arrows or Space again); otherwise ends the line as usual. |

TEKITO leaves alone words it knows, chat abbreviations like “brb”, anything
you capitalize yourself, anything that looks like code, URLs and addresses,
and fields marked as passwords, numbers or email.

Space also writes English the usual way: “i” becomes “I”, “dont” gets its
apostrophe, and days, months and names like “iPhone” get their capitals.
Where what you typed is a word too, like “cant”, it stays, with the other
spelling next in the list. The list also offers the word that often comes
next (“to” for “I want t”), and “today”, “heart” and “1+2=” offer the date,
♡ and 3. Each of these can be turned on or off in Settings.

![The TEKITO candidate list, glass and simple, in light and dark, with the meaning of the highlighted word beside it](docs/images/candidate-list.png)

## Typing Japanese

Type romaji in Japanese mode; it shows as hiragana, underlined. Space
converts the whole line, split into phrases, and pressing Space again (or ↓)
opens the candidate list for the phrase in focus.

<p align="center">
  <img src="docs/images/japanese-demo.png" alt="Typing the romaji of a Japanese message with slips in it (nattermasu, sousin, simasira) in two goes: Space converts each to お世話になっております、 and 本日の会議の資料をメールで送信しました。" width="671"><br>
  <sub>Japanese: Space converts, with the slips put right.</sub>
</p>

<p align="center">
  <img src="docs/images/live-demo.png" alt="The same message with live conversion on: converted while typing, and put right as a whole when typing pauses (お世話になってリマス becomes お世話になっております)" width="606"><br>
  <sub>Live conversion: converted as you type, put right when you pause.</sub>
</p>

| Key | What it does |
| --- | --- |
| Space | Converts; then moves to the next candidate. Shift+Space goes back. |
| ↓ / ↑ | Before converting, moves through predictions. After converting, ↓ opens the candidate list and moves down; ↑ moves up (wrapping to the typed forms at the end). Holding an arrow key stops cleanly at the list edge. |
| ← → | Before converting, moves the caret. After converting, moves between phrases (or across columns when a multi-column candidate list is open). |
| Shift+← → | Makes the phrase in focus shorter or longer. |
| 1–9 | Picks a candidate from the list. |
| Tab | Picks a prediction while typing, or steps through candidates when the list is open. |
| Enter | Commits what is shown. |
| Esc | After converting, goes back to the kana; before, clears what you typed. |
| F6–F8 | Hiragana, katakana, half-width katakana. |
| F9, F10 | The letters you typed, full-width or as typed. |
| Shift+letter | Starts English inside Japanese (NHKの, Windows11). |
| Ctrl+F7 | Opens Quick Register to save the selected or recent word to your user dictionary. |
| Henkan | With nothing typed, converts the selected text again. |
| Ctrl+Backspace | Right after entering text, takes it back to the conversion. |
| Ctrl+Delete | Stops suggesting a candidate TEKITO learned. |

- **The whole sentence counts.** Conversion weighs how words fit together
  along with the sentence before the cursor (or the sentence you just
  committed), choosing the phrasing that reads most naturally.
- **Slips fixed.** When the keys look like a slip of the finger (a
  neighboring key, a key dropped or doubled, two swapped), Space converts
  what you meant (arigayou → ありがとう). What you typed stays in the list.
- **Joined phrases and typed forms at the end.** Contextual choices and
  joined phrases (きしゃにきいた → 記者に聞いた, 貴社に聞いた) stay near the
  top, while hiragana, katakana and width variations are grouped cleanly at
  the end (reachable right away with ↑).
- **Meanings beside the list.** The highlighted candidate's meaning shows
  beside the list in Japanese or English, so you can tell 初め from 始め.
  Slang such as エモい has one too.
- **Katakana with its English.** Loanwords and names offer the English word
  too (ミーティング → meeting, グーグル → Google).
- **Your words and your way.** The conversion you pick comes first next
  time, and words you piece together from other conversions are learned
  automatically for matching contexts. Search, filter, pin or add words
  (including readings with digits or symbols) under **Settings → Dictionary
  & learning**, press **Ctrl+F7** while typing to register a word right
  away, or import words from Microsoft IME, Google Japanese Input or ATOK.
- **Words from files.** Words in TSV files (reading, tab, word) show as
  candidates as soon as a file changes, so a script of yours can keep words
  such as the weather up to date (**Settings → Dictionary & learning →
  More settings**).
- **Numbers, dates and symbols.** 3こ becomes 3個 and 100えん 100円, in the
  style set under **Settings → Typing & conversion → Japanese**, where the
  kanji range (by school year, 常用, 人名用) is set too. きょう and いま offer
  the date and time, やじるし symbols, ねこ emoji, にこにこ emoticons and
  1+2= its answer.
- **Postal codes.** Turn on **Postal codes to addresses** under
  **Settings → Typing & conversion → Japanese**, and 1000001 converts to its
  address.
- **Live conversion.** Turn it on under **Settings → Typing & conversion →
  Japanese** (or **Mix**) to see text converted as you type.
- **Kana input and romaji table.** Kana input is under
  **Settings → Typing & conversion → Japanese → More settings**, and the
  romaji table is under **Settings → Keys & switching**.
- **Everywhere you type.** TEKITO works in Start menu search, Windows
  Settings and Store apps too, and a katakana field (furigana) types
  katakana.

### Mix

Check Mix under **Settings → Keys & switching → Switch order**, and type Japanese and
English without switching, a Space after each part: `kyouha github ni push
suru` becomes 今日はGitHubにpushする. Each part is taken as Japanese or
English on its own; names are written the way they are (GitHub), and a part
that reads both ways follows the sentence. Space again gives the other one.
A capital typed after Japanese starts English (`kyouhaZoom` → 今日はZoom),
and Enter enters what is shown.

<p align="center">
  <img src="docs/images/mix-demo.png" alt="Four lines typed in Mix, a Space after each part: the Japanese message, the English sentence, 新しいAPIの仕様書をGitHubにアップしたので、URLを確認してください。 typed as api, gothub and url with slips, and the same sentence typed without spaces" width="762"><br>
  <sub>Mix: Japanese, English, the two together, and typed without spaces.</sub>
</p>

Live conversion works in Mix too, so a sentence typed without spaces
converts as you type:

<p align="center">
  <img src="docs/images/mix-live-demo.png" alt="Mix with live conversion on: atarasiiapinosiyousyowogithubniappusitanode,urlwokakuninsitekudasai. typed without spaces becomes 新しいAPIの仕様書をGitHubにアップしたので、URLを確認してください。 as it is typed" width="637"><br>
  <sub>Mix with live conversion, typed without spaces.</sub>
</p>

### Check with AI (deprecated)

**Check with AI** remains available under **Settings → System → More
settings**, but is currently deprecated now that the built-in conversion
engine handles context-aware conversion on its own. Leaving it off is
recommended until a dedicated retrained model is ready. When enabled, it
runs locally on your CPU, GPU or NPU and nothing you type leaves your PC.

Microsoft IME, Google Japanese Input and ATOK are trademarks of their
owners; they are named here only to say which files TEKITO reads. TEKITO
is not affiliated with them.

## Settings

![TEKITO Settings](docs/images/settings.png)

Settings is organized into six purpose-based pages:

- **Home** — Search settings by name or tag, check active input modes, and toggle common options at a glance.
- **Typing & conversion** — Mode tabs for **Japanese**, **Mix** (with one-click copy from Japanese settings) and **Auto**.
- **Keys & switching** — Mode switch key and order, key presets (AT / MS style), key bindings and the romaji table.
- **Look & display** — Candidate list style, meanings, underlines and **Rubi**, TEKITO's optional desktop companion.
- **Dictionary & learning** — User words, imports, live TSV word files, learning history and optional encryption with a recovery code.
- **System** — Windows' default input method, apps where TEKITO is off, settings sharing (settings code), display language and More settings (deprecated AI review).

Each page keeps everyday options up front with **More settings** at the end;
**All settings** lists every option on one page. Settings, the setup program
and TEKITO's messages are available in English and Japanese.

## Privacy

Everything TEKITO does happens on your PC. It does not send your typing
anywhere, it has no account and no telemetry, and it does not use the
network while you type. What it learns stays in `%LOCALAPPDATA%\TEKITO` and
can be cleared from Settings. It downloads only what you choose: the
Japanese data, postal codes, an AI model, and what runs it on a GPU or an
NPU. See [the privacy notice](PRIVACY.md).

## Install

Download `TEKITO-1.3.0-full-installer.exe` from
[Releases](https://github.com/Capitata-dev/tekito/releases/latest) and run it.

- **Add Japanese input** (on when Windows shows Japanese) downloads the
  Japanese dictionary and language data, about 183 MB, from the same release
  and checks it before installing. TEKITO then appears in the Japanese
  keyboard list.
- Without Japanese, TEKITO appears in the English keyboard list with Auto
  and Direct. Japanese can be added later from Settings.
- It needs the Microsoft Edge WebView2 Runtime, which Windows 11 already has.

After installing, restart the apps you type in (or sign out and back in),
then pick TEKITO with Win+Space.

The installer is not code-signed, so Windows SmartScreen may ask you to
confirm before it runs. To install without a network, see
[the installer notes](installer/README.md).

## Build

You need Windows 11, Visual Studio 2026 (or 2022) with the C++ desktop
workload, CMake 3.24 or later, Python 3, and Node.js for the Settings page.

```powershell
cd apps\tekito-settings\ui
npm ci
npm run build
cd ..\..\..
cmake --preset windows-x64-debug
cmake --build --preset windows-x64-debug
.\scripts\verify.ps1
```

`verify.ps1` builds everything, runs the tests and checks
[the rules](CONTRIBUTING.md#rules). To try your build, register it from an
administrator PowerShell with `scripts\register-debug.ps1`, and remove it
with `unregister-debug.ps1`.

The language data lives in `data/`. The large packs are built from their
public sources: `scripts\ja\prepare-japanese-packs.ps1` for the Japanese
dictionary and language data (without it, Japanese types kana but does not
convert), and `scripts\en\prepare-full-data-packs.ps1` for the English
phrase statistics. See [Data Packs](docs/data-packs.md) for every pack, its
source and its license, and [the installer notes](installer/README.md) for
making a release.

| Path | Contents |
| --- | --- |
| `src/Foundation` | UTF-8, Data Pack lookup, data files and keyboard geometry. |
| `src/English` | English candidates, spelling, typos and ranking. |
| `src/Japanese` | Japanese text, romaji, dictionaries, conversion, slips, learning and composition. |
| `src/Special` | Dates, numbers, symbols and sums, for both languages. |
| `src/Attribution` | Mix: whether each chunk is Japanese or English. |
| `src/Ai`, `src/Modes` | The optional AI judge; the English Auto state machine. |
| `src/Tsf` | The TSF text service, the candidate window and the taskbar menu. |
| `src/UserData` | Settings, the user dictionary and learning, in SQLite. |
| `apps/tekito-settings` | The Settings window: a Win32 host and a React page in WebView2. |
| `installer` | The setup program and packaging scripts. |
| `data` | Language data packs: `en`, `ja`, and `common` for both. |
| `tests`, `eval`, `benchmarks` | Unit tests, and accuracy and speed measurements. |
| `scripts` | Build, install and check scripts, and the ones that build each language's data. |

How the parts work together, with diagrams: [How TEKITO works](docs/architecture.md).

## Contributing

Bug reports, ideas and pull requests are welcome. See
[Contributing](CONTRIBUTING.md).

## License

The source code is available under the
[Functional Source License 1.1](LICENSE.md) (FSL-1.1-ALv2): use it, change
it and share it for anything except a competing commercial product. Each
release becomes Apache 2.0 two years after it is published. The installer we
publish is covered by [the TEKITO License Agreement](installer/TEKITO_LICENSE.md),
and each data pack keeps the license of its source. The details are in
[Licensing](LICENSING.md) and [third-party notices](THIRD_PARTY_NOTICES.md).

TEKITO is made by [Capitata](https://capitata.dev) and
[its contributors](CONTRIBUTORS.md).

<p align="center">
  <a href="https://capitata.dev">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/images/capitata-dark.png">
      <img src="docs/images/capitata-light.png" alt="Capitata" width="160">
    </picture>
  </a>
</p>
