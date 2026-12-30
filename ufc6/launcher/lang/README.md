<!-- KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6 -->
<!-- Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay. -->

# The launcher's languages

English is in the source code. Every other language is one text file here. A text without a translation is shown in English.

| File | What it is | Who writes it |
| :--- | :--- | :--- |
| `pt-BR.txt`, `es.txt`, `ru.txt`, `ko.txt`, `tr.txt` | the translations | translators |
| `GLOSSARY.md` | words that must be the same everywhere | translators and the owner |
| `texts.txt` | every English text, where it appears, notes | `lang.py`; only the `note:` lines by hand |
| `kept.txt` | texts that stay English, each with its reason | whoever adds one |
| `languages.inc` | which languages there are, one line each | whoever adds one |
| `<code>.inc`, `texts.inc` | the tables the launcher is built with | `lang.py`, never by hand |
| `lang.inc`, `../lang.h` | the code: `Tr()` | programmers |

## Translating

Open the file of your language in an editor that saves UTF-8. Each text looks like this:

```
# at: Home page, button
# note: Button, about 15 letters
en: Open log
to: 로그 열기
```

- Write behind `to:`. Never change an `en:` line: it is how the launcher finds the text.
- `to: =` keeps the English on purpose (a name). An empty `to:` shows the English and is listed as missing.
- `\n` is a new line, `\\` is one backslash. Keep the line breaks of the English text where a list depends on them.
- Placeholders like `%s`, `%d`, `%.6s`, `%ld` are filled in by the launcher. All of them must be there, in the same order,
  letter for letter. The note says what each one is. `%%` shows one `%`. A `%` that is no placeholder in English
  (`0-200%`) is free.
- A text in quotes has a space or a line break at an end that counts (it is put together with another one). Keep it.
- Yes, No and Cancel in message boxes are in the language of Windows. Where a text explains them, use the words Windows has
  in your language.
- Plain words and short sentences, as in the English. Most places grow with the text, so nothing breaks when it is longer.
  Buttons, the choices of a setting, On and Off and the badges do not grow for ever: keep those short. A text that does not
  fit is drawn smaller, then ends with "..." and shows all of it when the mouse is over it.
- One English text has one translation, wherever it stands; `# at:` lists the places. "On" and "Off" serve switches and sentences.
- Where a word changes with a number or with the word put in, write around it: "Moves: %d", "Preset: %s". The launcher knows only
  one and many, not the three forms of Russian.
- Refused, so that the English shows: placeholders that differ, only spaces, other spaces or line breaks at the ends than in English, more
  than twice the English length and 40 characters.

Check your file, as often as you like:

```
python3 -I lang.py ko.txt
```

It lists errors (a translation with an error is not used), missing texts, texts the launcher no longer has, texts that are the
same as English, texts more than 60 % longer, names that got lost, and settings that are called something else than on their
own row, and two choices of one setting with the same word. Then make the tables: `python3 -I lang.py --update`, and build the launcher.

## Looking at the pages

```
UFC6-Launcher.exe --pages C:\pages --lang ko            every page as a PNG file
UFC6-Launcher.exe --pages C:\pages --lang ko --width 960     in the smallest window (--dpi 144: at 150 %)
UFC6-Launcher.exe --lang ko                             the launcher itself, this time only
```

`report.txt` in that folder says which texts are shortened, cut or on top of another one, and has the message boxes.
`screen.txt` has every text that was drawn. The build on GitHub makes these pictures, too (artifact "Launcher-pages").
`--lang test` is a made-up language: every translatable text has marked letters, stands in « » and is about 40 % longer. A
plain English word on a page then is a text that does not go through `Tr()`.

## Adding a language

1. Write `fr.txt` with four lines: `language: fr`, `name: Français`, `windows: 0x0C` (Windows' number of the language without the
   country, see "Language Identifier Constants" at Microsoft), `font:` (empty; only for letters that Segoe UI does not
   have, a family that every Windows 10 and 11 has).
2. Add the line `#include "fr.inc"` to `languages.inc`.
3. `python3 -I lang.py --update` fills `fr.txt` with all texts and makes the tables. Translate, check, update again.

## Adding or changing a text in the launcher

- Put `Tr()` around a text a player reads, where the English stands: `Text(..., Tr(L"Open log"), ...)`,
  `_snwprintf(b, n, Tr(L"Update to %s"), tag)`. Never around a text that is put together already, and never in a `static`
  variable: it would keep the language it was made in.
- Texts in a table stay English there. Write `/*tr*/` behind the table's `{` and `Tr()` where the text is drawn.
- Everything for the log, the report, files and the game stays without `Tr()`. While a report is written, `Tr()` gives
  English anyway (`UiLangReport`), so functions that the screen uses, too, need no care there.
- A new line of the report: `BufF(&r, L"...")` needs nothing. Any other text that only the report gets: add it to `kept.txt`.
  The self-test writes a report in every language and fails (9225) when it is not the English one.
- Then `python3 -I lang.py --update`. `--sources` lists texts that are neither translatable nor known to stay English
  (`kept.txt`), also behind a `#define` and in narrow functions like `MessageBoxA`, and the self-test fails (9220) when one reaches the screen; `%TEMP%\ufc6-lang-selftest.txt` names it.
