// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The launcher's languages. English is in the source code; every other language is a file in lang\ (see lang\README.md).
   - A text a player reads on screen goes through Tr() once, at the place where the English text stands:
         Text(..., Tr(L"Open log"), ...)      _snwprintf(b, n, Tr(L"Update to %s"), tag)
     A text in a table (LOPTS, LTAB_NAME ...) stays English there and goes through Tr() where it is drawn. The table is
     marked with a comment, { followed by tr, so that lang.py finds its texts.
   - A text without a translation comes back in English. In English, Tr() gives back the pointer it got.
   - Logs, reports, files, settings and what the game is told stay English: no Tr() there. Code that is used for the
     screen and for the report runs between UiLangReport(1) and UiLangReport(0) when the report uses it.
   After adding or changing a text: python -I lang/lang.py --update */
#ifndef UFC6_LANG_H
#define UFC6_LANG_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif

#define UILANG_EN      0          /* English: the default, and what a missing translation shows */
#define UILANG_TEST    (-1)       /* a made-up language for tests: marked and about 40 % longer, never in the player's list */
#define UILANG_UNKNOWN (-2)
#define UILANG_SAME    (-3)       /* for one test in the program, no switch gives it: every text without a % is the same word */

const wchar_t *Tr(const wchar_t *english);

int  UiLangCount(void);                          /* the languages a player can choose, English first */
const wchar_t *UiLangName(int lang);             /* its own name: "English", "Deutsch" */
const wchar_t *UiLangCode(int lang);             /* "en", "es", "pt-BR": how it is saved, and Windows' name for it */
const wchar_t *UiLangFont(int lang);             /* the font family its letters need, L"" = the launcher's own */
int  UiLangByCode(const wchar_t *code);          /* "test" gives UILANG_TEST */
int  UiLangOfWindows(void);                      /* the language Windows is shown in, English when we do not have it */
int  UiLangByWindowsId(unsigned langid);         /* the same for a given Windows language number */
int  UiLangGet(void);
void UiLangSet(int lang);
void UiLangReport(int on);                       /* 1 = this thread gets English until 0, whatever the player chose */

/* For the tests: is this English text one of the translatable ones, or one that stays English on screen on purpose? */
int  UiLangHasText(const wchar_t *english);
const wchar_t *UiLangKept(int i);                /* the texts of lang\kept.txt one by one, longest first, then NULL */
const unsigned short *UiLangSettings(int lang);  /* its word for "Settings" as numbers, NULL = not translated */
int  UiLangTexts(int lang);                      /* how many texts it has; English: all there are */
int  UiLangSelfTest(void);                       /* 0 = passed, 9200 to 9214 = what is wrong (the screen: ui.cpp, 9220 to 9224) */

#ifdef __cplusplus
}
#endif
#endif
