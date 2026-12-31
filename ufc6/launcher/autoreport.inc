// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* Reports that a test version sends by itself after a game, when the player said yes. Included by launch.c (it uses the parts of
   the other report). Nothing of this exists without the form's ids in brand.h, nor in a release.
     what is sent   AutoFill: six texts
     the sweep      AutoSweep: the last step, everything goes through it; what it takes out is written at SweepText
     the way out    AutoSend: the check behind the sweep (AutoLeaks), the copy for the player, then one try (AutoPost) */
#include <winhttp.h>         /* its types and numbers; the functions are taken from Windows by name when the first report goes out (AutoHttpGet) */
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#include "logwords.inc"      /* LOG_WORDS: the engine's own words (logwords.py) */

enum { NAUTO = 6, AUTOFORMAT = 2, AUTOMAX = 30000, AUTOMIN = 120, AUTOFINE = 3, AUTOPLAIN = 2, AUTOBAD = 2 };
/* AUTOFORMAT: one more when a report sends more than before, or when an answer means something else: every player is asked again then, and a test
   version does not start the game until he said yes. 2: since then a no keeps PLAY shut (LaunchPlayNeedsYes); what is sent is the same as in 1. AUTOMIN: seconds a game has to run for a report
   when nothing went wrong, AUTOFINE: how many of these a day, but only one for each arm of tries.inc, and AUTOPLAIN for games without one,
   AUTOBAD: how many a day after a crash or an error. Together they are the "at most five a day" that the player reads (ui.cpp) */
static const int AUTO_MOST[2][NAUTO] = {                                 /* characters in a field, counted as Windows and Google's sheets do (UTF-16) */
    { AUTOMAX, AUTOMAX, AUTOMAX, 11000, 6000, 8000 }, { AUTOMAX, AUTOMAX, AUTOMAX, AUTOMAX, AUTOMAX, AUTOMAX } };   /* [1]: after a crash or an error */
static const char *const AUTO_TITLE[NAUTO] = { "Summary", "This PC", "Settings", "Measurements and longest frames", "Start of the game's log", "End of the game's log" };

/* ---------------------------------------------------------------- whether there is such a thing, and what the player said */
typedef struct { const char *form, *entry[NAUTO]; } AutoForm;
static const AutoForm AUTO_FORM = { BRAND_REPORT_FORM, { BRAND_REPORT_ENTRIES } };
static const AutoForm *g_autoForm = &AUTO_FORM;                          /* the self-test puts others here */

/* 1 = usable, 0 = nothing filled in, -1 = something is wrong (the self-test fails then, so that no build goes out with it) */
static int AutoFormState(const AutoForm *f)
{
    int filled = f->form[0] != 0, good = strlen(f->form) >= 20 && strlen(f->form) <= 120;
    for (const char *p = f->form; *p; p++) good &= (isalnum((unsigned char)*p) || *p == '-' || *p == '_') != 0;
    for (int i = 0; i < NAUTO; i++) {
        const char *e = f->entry[i]; const int n = (int)strlen(e);
        filled |= n != 0; good &= n >= 3 && n <= 20;
        for (const char *p = e; *p; p++) good &= isdigit((unsigned char)*p) != 0;
        for (int k = 0; k < i; k++) good &= strcmp(e, f->entry[k]) != 0;
    }
    return !filled ? 0 : good ? 1 : -1;
}

int LaunchAutoReportThere(void) { return LaunchVerTest(g_ownVer) != NULL && AutoFormState(g_autoForm) == 1; }
/* -1 = not asked yet. An answer counts for the question that was asked then: a launcher with a newer one asks again, and sends nothing until then. */
static int AutoAnswer(void)
{
    DWORD d, format;
    if (!RegReadDword(L"launch.auto_report", &d) || d > 1) return -1;
    return !RegReadDword(L"launch.report_format", &format) || format < AUTOFORMAT ? -1 : (int)d;
}
int LaunchAutoReportAsk(void) { return LaunchAutoReportThere() && AutoAnswer() < 0; }
/* What he said in this run of the launcher: 1 = yes, -1 = no, 0 = nothing. It counts also when Windows could not store it: after a no nothing is sent
   and PLAY waits, after a yes he plays (but nothing is sent on a yes that is not stored, and the next start asks again). Two threads look at it. */
static volatile LONG g_autoRun;
int LaunchAutoReportOn(void)  { return LaunchAutoReportThere() && g_autoRun >= 0 && AutoAnswer() == 1; }

/* A test version starts the game only for a player who said yes to the reports. Only the yes counts, never whether a report arrived: no network,
   a firewall or a form that refuses keep nobody from playing. Not a lock: the launcher's own rule, which its question explains; the engine knows
   nothing of it, and a release or a build without the form has no such rule. */
int LaunchPlayNeedsYes(void)  { return LaunchAutoReportThere() && (g_autoRun ? g_autoRun < 0 : AutoAnswer() != 1); }
void LaunchAutoReportSay(int on) { if (LaunchAutoReportThere()) g_autoRun = on ? 1 : -1; }      /* for this run only, nothing is stored (--readonly) */

/* A game starts with this log: its report is due when it has ended. Without such reports (a release) nothing is stored. */
static void AutoReportDue(const wchar_t *log) { if (LaunchAutoReportThere()) RegWriteStr(L"launch.report_due", LaunchAutoReportOn() ? log : L""); }

static void AutoInstall(wchar_t id[17], int make);
static void TrySummary(const LaunchSession *s, wchar_t out[160]);            /* tries.inc */
static int TrySlot(const wchar_t *log);
static int TryBadEnd(const wchar_t *log);
void LaunchAutoReportSet(int on)
{
    wchar_t id[17], log[MAX_PATH];
    if (!LaunchAutoReportThere()) return;
    LaunchAutoReportSay(on);
    /* the no first, then to which question, and the yes last: a launcher that ends in between leaves a no or no answer, never a yes that nobody gave */
    RegWriteDword(L"launch.auto_report", 0); RegWriteDword(L"launch.report_format", AUTOFORMAT); if (on) RegWriteDword(L"launch.auto_report", 1);
    RegWriteDword(L"launch.report_skipped", 0);
    if (on) AutoInstall(id, 1); else RegWriteStr(L"launch.report_id", L"");      /* the number goes with the no; a later yes gets another one */
    if (!on || !LaunchRunning() || !RegReadStr(L"launch.last_log", log, MAX_PATH)) log[0] = 0;
    RegWriteStr(L"launch.report_due", log);                              /* a game that runs now is the first one, never one from before the yes */
}

/* ---------------------------------------------------------------- the sweep */
/* What stands in place of what is taken out. */
enum { SW_KEEP, SW_PATH, SW_LINK, SW_CODED, SW_MAIL, SW_ID, SW_ADDRESS, SW_ENV, SW_USER, SW_PC, SW_PLAYER, SW_WORD, SW_ADDR, SW_VALUE, SW_NOTHING, SW_LINE };
static const char *const SW_MARK[] = { "", "<path>", "<link>", "<coded>", "<mail>", "<id>", "<address>", "<env>", "<user>", "<pc>", "<player>", "<...>", "<addr>", "<value>", "", "" };

/* t: folded. whole: only as a word of its own. split: has a space, - and the like. weak: so short that it is taken for a name only where
   a name stands (SweepPlace) */
typedef struct { wchar_t *t; int n; unsigned char kind, whole, split, weak; } SweepName;
typedef struct { unsigned char *b; int n; } SweepBytes;                  /* a name as it lies in memory */
typedef struct { SweepName *a; int n, cap; SweepBytes *h; int hn, hcap; wchar_t *raw[16]; int rn; } SweepNames;   /* raw: the user, PC and player names as they are, for the check behind the sweep */

static int SwAscii(wchar_t c) { return c < 128 && isalnum((int)c); }
static int SwHex(wchar_t c) { return c < 128 && isxdigit((int)c); }
static int SwDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }
/* A letter or digit of any script (what is not punctuation, also halves of a surrogate pair). "_" is none: "fork_draws" is two words. */
static int SwWord(wchar_t c)
{
    if (c < 128) return isalnum((int)c) != 0;
    if (c < 0xC0) return c == 0xAA || c == 0xB5 || c == 0xBA;
    return c != 0xD7 && c != 0xF7 && !(c >= 0x2000 && c <= 0x2BFF) && !(c >= 0x3000 && c <= 0x303F) && !(c >= 0xFE00 && c <= 0xFE6F) &&
           !(c >= 0xE000 && c <= 0xF8FF) && !(c >= 0xFF00 && c <= 0xFF0F) && c < 0xFFF0;
}
/* One letter as names are compared: small, without its accents. 0 = a mark that belongs to the letter in front of it. */
static wchar_t SwFold(wchar_t c)
{
    if (c < 128) return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c;
    if (c >= 0x300 && c <= 0x36F) return 0;
    if (c == 0x130 || c == 0x131) return L'i';                           /* Turkish: I with a dot and i without one */
    if (c >= 0x1100 && (c < 0x1E00 || c > 0x1FFF)) return c >= 0xFF21 && c <= 0xFF3A ? (wchar_t)(c + 32) : c;   /* no small letters, and a Hangul syllable must not fall apart */
    wchar_t part[8]; int n = FoldStringW(MAP_COMPOSITE, &c, 1, part, 8);
    if (n > 0) c = part[0];
    return (wchar_t)(ULONG_PTR)CharLowerW((LPWSTR)(ULONG_PTR)c);
}

static int SwCmp(const void *key, const void *row) { return strcmp((const char *)key, *(const char *const *)row); }
static int SwOwn(const wchar_t *w, int n)                                /* one of the engine's own words, spelled as there */
{
    char k[64];
    if (n < 2 || n > 60) return 0;
    for (int i = 0; i < n; i++) { if (!SwAscii(w[i])) return 0; k[i] = (char)w[i]; }
    k[n] = 0;
    return bsearch(k, LOG_WORDS, sizeof LOG_WORDS / sizeof LOG_WORDS[0], sizeof LOG_WORDS[0], SwCmp) != NULL;
}
static int SwNumber(const wchar_t *w, int n)                             /* 1234 or 0x12ab */
{
    int i = n > 2 && w[0] == L'0' && (w[1] == L'x' || w[1] == L'X') ? 2 : 0; const int hex = i;
    for (; i < n; i++) if (hex ? !SwHex(w[i]) : !SwDigit(w[i])) return 0;
    return n > 0;
}

/* Adds a name (text: as Windows gives it) and, when it has several parts ("John Smith", "DESKTOP-4F2A9B1"), its parts. */
static void SweepAddOne(SweepNames *s, const wchar_t *text, int n, int kind, int part)
{
    int k = 0, ascii = 1, digits = 1, split = 0, word = 0;
    while (n && text[0] <= L' ') { text++; n--; }
    while (n && text[n - 1] <= L' ') n--;
    if (kind == SW_ENV && n < 6 && text[0] == L'.') return;               /* .EXE and the like (PATHEXT) */
    wchar_t *t = n > 0 && n < 4096 ? (wchar_t *)malloc(n * sizeof *t) : NULL;
    if (!t) return;
    for (int i = 0; i < n; i++) {
        const wchar_t f = SwFold(text[i]);
        if (!f) continue;
        ascii &= f < 128; digits &= SwDigit(f); split |= !SwWord(f); word |= SwWord(f);
        t[k++] = f;
    }
    /* Too short to be told from the log's own letters and numbers: a name of one or two letters or under five digits is one only where
       names stand; a value of the environment under four letters and a part of a name under three are none */
    const int weak = (ascii && k < 3) || (digits && k < 5);
    if (!word || (kind == SW_ENV && ascii && k < 4) || (weak && (kind == SW_ENV || part))) { free(t); return; }
    for (int i = 0; i < s->n; i++) if (s->a[i].n == k && !memcmp(s->a[i].t, t, k * sizeof *t)) { free(t); return; }
    if (s->n == s->cap) {
        SweepName *a = (SweepName *)realloc(s->a, (s->cap * 2 + 32) * sizeof *a);
        if (!a) { free(t); return; }
        s->a = a; s->cap = s->cap * 2 + 32;
    }
    SweepName *e = &s->a[s->n++];
    e->t = t; e->n = k; e->kind = (unsigned char)kind; e->split = (unsigned char)split; e->weak = (unsigned char)weak;
    e->whole = (unsigned char)(digits || (ascii ? k < (kind == SW_ENV ? 6 : part ? 4 : 3) : k < 2));
}
/* How a name lies in memory: as UTF-8 and with two bytes a letter, as it is written, in small and in big letters. */
static void SweepAddBytes(SweepNames *s, const wchar_t *text)
{
    wchar_t w[MAX_PATH];
    for (int v = 0; v < 6; v++) {
        lstrcpynW(w, text, MAX_PATH);
        if (v / 2 == 1) CharLowerW(w); else if (v / 2 == 2) CharUpperW(w);
        const int n = v & 1 ? (int)wcslen(w) * 2 : WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL) - 1;
        unsigned char *b = n > 2 ? (unsigned char *)malloc((size_t)n + 1) : NULL;
        if (!b) continue;
        if (v & 1) memcpy(b, w, (size_t)n); else WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)b, n + 1, NULL, NULL);
        if (s->hn == s->hcap) {
            SweepBytes *h = (SweepBytes *)realloc(s->h, (s->hcap * 2 + 32) * sizeof *h);
            if (!h) { free(b); return; }
            s->h = h; s->hcap = s->hcap * 2 + 32;
        }
        s->h[s->hn].b = b; s->h[s->hn++].n = n;
    }
}
static void SweepAdd(SweepNames *s, const wchar_t *text, int kind)
{
    const int n = (int)wcslen(text);
    SweepAddOne(s, text, n, kind, 0);
    if (kind == SW_ENV) return;
    SweepAddBytes(s, text);
    if (n > 0 && n < MAX_PATH && s->rn < (int)(sizeof s->raw / sizeof s->raw[0])) {
        int k = 0; while (k < s->rn && wcscmp(s->raw[k], text)) k++;
        if (k == s->rn && (s->raw[k] = _wcsdup(text)) != NULL) s->rn++;
    }
    for (int i = 0, from = 0; i <= n; i++) if (i == n || !(SwWord(text[i]) || !SwFold(text[i]))) {
        if (i > from && i - from < n) SweepAddOne(s, text + from, i - from, kind, 1);
        from = i + 1;
    }
}
static void SweepFree(SweepNames *s) { for (int i = 0; i < s->n; i++) free(s->a[i].t); for (int i = 0; i < s->hn; i++) free(s->h[i].b); for (int i = 0; i < s->rn; i++) free(s->raw[i]); free(s->a); free(s->h); ZeroMemory(s, sizeof *s); }

/* This PC's names, and what its environment variables hold (whole, and each part of a list with ";"). */
static void SweepThisPc(SweepNames *s, const wchar_t *player)
{
    wchar_t w[MAX_PATH]; DWORD n;
    n = GetEnvironmentVariableW(L"USERPROFILE", w, MAX_PATH);
    if (n && n < MAX_PATH) { const wchar_t *sl = wcsrchr(w, L'\\'); SweepAdd(s, sl ? sl + 1 : w, SW_USER); }
    n = MAX_PATH; if (GetUserNameW(w, &n)) SweepAdd(s, w, SW_USER);
    n = MAX_PATH; if (GetComputerNameW(w, &n)) SweepAdd(s, w, SW_PC);
    for (int i = 0; i < 3; i++) { n = MAX_PATH; if (GetComputerNameExW(i == 0 ? ComputerNamePhysicalDnsHostname : i == 1 ? ComputerNameDnsHostname : ComputerNameDnsDomain, w, &n)) SweepAdd(s, w, SW_PC); }
    static const wchar_t *const MORE[3] = { L"USERNAME", L"USERDOMAIN", L"COMPUTERNAME" };
    for (int i = 0; i < 3; i++) { n = GetEnvironmentVariableW(MORE[i], w, MAX_PATH); if (n && n < MAX_PATH) SweepAdd(s, w, i ? SW_PC : SW_USER); }
    SweepAdd(s, player, SW_PLAYER);
    wchar_t *env = GetEnvironmentStringsW();
    for (const wchar_t *p = env; p && *p; p += wcslen(p) + 1) {
        const wchar_t *v = wcschr(p + 1, L'=');                          /* (some names start with "=") */
        if (!v) continue;
        SweepAdd(s, ++v, SW_ENV);
        for (const wchar_t *e; (e = wcschr(v, L';')) != NULL; v = e + 1) SweepAddOne(s, v, (int)(e - v), SW_ENV, 0);
        SweepAddOne(s, v, (int)wcslen(v), SW_ENV, 0);
    }
    if (env) FreeEnvironmentStringsW(env);
}

/* A log or a text as wide characters, one letter each: what is no UTF-8 becomes "?" (names in another code page cannot come through),
   colours, letters that nobody sees and line ends of two letters go. */
static wchar_t *SweepWide(const Buf *b, int *len)
{
    const int n = (int)b->n; int k = 0;
    wchar_t *w = (wchar_t *)malloc(((size_t)n + 2) * sizeof *w);
    if (!w) return NULL;
    const int got = n ? MultiByteToWideChar(CP_UTF8, 0, b->p, n, w, n + 1) : 0;
    for (int i = 0; i < got; i++) {
        const wchar_t c = w[i];
        if (c == 27 && i + 1 < got && w[i + 1] == L'[') {                /* a colour (ESC [ 91 m), and only that: another letter may belong to a word */
            int x = i + 2;
            while (x < got && (SwDigit(w[x]) || w[x] == L';')) x++;
            i = x < got && w[x] == L'm' ? x : i + 1;
            continue;
        }
        if (c == L'\r' || c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF) continue;
        w[k++] = c == L'\n' ? c : c < 32 || c == 127 || (c >= 0x80 && c <= 0xA0) || c == 0x2028 || c == 0x2029 ? L' ' : c == 0xFFFD || c == 0xFFFE || c == 0xFFFF ? L'?' : c;
    }
    w[k] = 0; *len = k;
    return w;
}

/* Whether a name stands at a..e: behind "player", "user name:" and the like, or in front of "has joined". A name that is one of the
   engine's own words ("Shadow"), or as short as "J" and "Al", is only taken out there: anywhere else it is the engine's word. */
static int SweepPlace(const wchar_t *w, const wchar_t *f, int a, int e, int len)
{
    static const char *const FRONT[] = { "player", "user", "name", "username", "nick", "nickname", "host", "computer", "pc", "welcome", "hello", "hi", "dear" };
    static const char *const BEHIND[] = { "'s ", " has ", " joined", " won ", " lost ", " connected", " disconnected", " wrote", " says", " said " };
    int k = a, s;
    while (k > 0 && a - k < 4 && f[k - 1] < 128 && strchr(" :=\"'([<,", (int)f[k - 1]) && f[k - 1]) k--;
    for (s = k; s > 0 && SwAscii(w[s - 1]); s--) { }
    if (k < a) for (int i = 0; i < (int)(sizeof FRONT / sizeof FRONT[0]); i++) if ((int)strlen(FRONT[i]) == k - s) {
        int same = 1; for (int x = s; x < k; x++) same &= f[x] == (wchar_t)FRONT[i][x - s];
        if (same) return 1;
    }
    for (int i = 0; i < (int)(sizeof BEHIND / sizeof BEHIND[0]); i++) {
        int x = 0; while (BEHIND[i][x] && e + x < len && f[e + x] == (wchar_t)BEHIND[i][x]) x++;
        if (!BEHIND[i][x]) return 1;
    }
    return 0;
}
static int SweepIsMark(const wchar_t *w, int a, int e, int len)         /* the word a..e stands in one of our own marks: "<player>" */
{
    if (!a || e >= len || w[a - 1] != L'<' || w[e] != L'>') return 0;
    for (int k = 1; k < SW_NOTHING; k++) if ((int)strlen(SW_MARK[k]) == e - a + 2) {
        int x = 0; while (x < e - a && w[a + x] == (wchar_t)SW_MARK[k][x + 1]) x++;
        if (x == e - a) return 1;
    }
    return 0;
}
static void SweepFind(const wchar_t *w, const wchar_t *f, unsigned char *m, int len, const SweepName *s)
{
    for (int i = 0; i < len; i++) {
        if (f[i] != s->t[0]) continue;
        int j = i, k = 0;
        while (k < s->n && j < len) { if (!f[j]) { j++; continue; } if (f[j] != s->t[k]) break; j++; k++; }
        if (k < s->n) continue;
        while (j < len && !f[j]) j++;
        int a = i, e = j;                                                /* the whole word that has it */
        if (SwWord(w[a])) while (a > 0 && (SwWord(w[a - 1]) || !f[a - 1])) a--;
        if (SwWord(w[e - 1]) || !f[e - 1]) while (e < len && (SwWord(w[e]) || !f[e])) e++;
        if ((s->whole && (a != i || e != j)) || SweepIsMark(w, a, e, len)) continue;
        if (!s->split && (a != i || e != j) && SwNumber(w + a, e - a)) continue;
        if ((s->weak || (!s->split && SwOwn(w + a, e - a))) && !SweepPlace(w, f, a, e, len)) continue;
        for (int x = a; x < e; x++) if (m[x] == SW_KEEP) m[x] = s->kind;
    }
}

static void SweepMark(unsigned char *m, int from, int to, int kind) { for (int i = from; i < to; i++) m[i] = (unsigned char)kind; }
static int SwIs(const wchar_t *f, int at, int to, const char *what)      /* the folded text at `at` starts so */
{
    for (; *what; what++, at++) if (at >= to || f[at] != (wchar_t)(unsigned char)*what) return 0;
    return 1;
}
static int SwOneOf(wchar_t c, const char *set) { return c && c < 128 && strchr(set, (int)c) != NULL; }

static int SwStarts(const wchar_t *w, int from, int to, const char *what)      /* the same, letter by letter */
{
    for (; *what; what++, from++) if (from >= to || w[from] != (wchar_t)(unsigned char)*what) return 0;
    return 1;
}

/* The end of a program's file name at `at` ("nvoglv64.dll", "lastWords.cpp") with what may stand behind it ("+0x12ab", ":402"), 0 = there is none. */
static int SweepFileName(const wchar_t *w, const wchar_t *f, int at, int to)
{
    static const char *const ENDS[] = { ".dll", ".sys", ".cpp", ".h", ".inc", ".exe" };
    int e = at, dot = -1, good = 0;
    while (e < to && (SwAscii(w[e]) || SwOneOf(w[e], "._-"))) { if (w[e] == L'.') dot = e; e++; }
    if (dot <= at || e - at > 40 || (e < to && SwWord(w[e]))) return 0;
    for (int i = 0; i < (int)(sizeof ENDS / sizeof ENDS[0]); i++) good |= (int)strlen(ENDS[i]) == e - dot && SwIs(f, dot, e, ENDS[i]);
    if (!good || (SwIs(f, dot, e, ".exe") && !SwIs(f, e, to, "+0x"))) return 0;      /* a program only with a place in it */
    int x = e;
    if (SwIs(f, e, to, "+0x")) { for (x = e + 3; x < to && SwHex(w[x]); x++) { } return x > e + 3 && x <= e + 19 ? x : e; }
    if (e < to && w[e] == L':') { for (x = e + 1; x < to && SwDigit(w[x]); x++) { } return x > e + 1 && x <= e + 7 ? x : e; }
    return e;
}
/* Where the path that starts at s and has a \\ or / at `at` ends. It may have spaces: so it goes on to the last file extension of the line that has a space, a
   bracket or the like behind it and no \\ or / any more, and without one to the end of the line, or to the next path that starts with a drive, or to
   the next place in a line of "thread-stacks:" (" < ": no name of a file has a "<"). */
static int SweepPathEnd(const wchar_t *w, const wchar_t *f, int s, int at, int to)
{
    static const char *const EXT[] = { "dll", "exe", "sys", "bin", "json", "txt", "log", "png", "jpg", "bmp", "csv", "cfg", "ini", "toml", "xml", "zar", "pkg", "elf", "self", "prx", "sprx", "spv", "comp", "frag", "vert",
                                       "cpp", "h", "inc", "cmd", "bat", "lua", "zip", "dat", "dmp", "pak", "map", "cas", "cat", "sb", "toc", "tmp", "old", "cache", "at9", "bk2", "sfo" };
    int next = to, last = s, e = 0;
    for (int i = s + 3; i + 2 < to && next == to; i++)
        if (w[i - 1] == L' ' && ((i > at && w[i] == L'<' && w[i + 1] == L' ') || (w[i] < 128 && isalpha((int)w[i]) && w[i + 1] == L':' && (w[i + 2] == L'\\' || w[i + 2] == L'/')) || (w[i] == L'\\' && w[i + 1] == L'\\'))) next = i - 1;
    for (int i = s; i < next; i++) if (w[i] == L'\\' || w[i] == L'/') last = i;
    for (int i = last; i < next; i++) if (w[i] == L'.') for (int k = 0; k < (int)(sizeof EXT / sizeof EXT[0]); k++) {
        const int x = i + 1 + (int)strlen(EXT[k]);
        if (SwIs(f, i + 1, next, EXT[k]) && (x == next || SwOneOf(w[x], " ()[]{}<>,;:+!'\"=|") || (w[x] == L'.' && (x + 1 == next || w[x + 1] == L' ')))) e = x;
    }
    return e ? e : next;
}
/* Takes a path out. Of its last name a program's file is kept. log = 0: no word list looks at what stands behind it, so all of the line goes.
   Returns where the text goes on. */
static int SweepPath(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int s, int at, int to, int log)
{
    int e = to, last = -1, end;
    if (s > from && w[s - 1] == L'"') for (e = s; e < to && w[e] != L'"'; e++) { }
    else if (log) e = SweepPathEnd(w, f, s, at, to);
    SweepMark(m, s, e, SW_PATH);
    for (int i = s; i < e; i++) if (w[i] == L'\\' || w[i] == L'/') last = i;
    end = last >= 0 ? SweepFileName(w, f, last + 1, to) : 0;
    if (!end || end < e) { end = last >= 0 ? SweepFileName(w, f, last + 1, e) : 0; if (end) SweepMark(m, end, e, SW_NOTHING); }
    if (end) { SweepMark(m, last + 1, end, SW_KEEP); return end > e ? end : e; }
    return e;
}
static int SwRun(const wchar_t *w, int i, int from) { while (i > from && w[i - 1] != L' ' && w[i - 1] != L'"') i--; return i; }   /* where the run of letters without a space begins */

/* Paths, links and percent-coded text of one line. */
static void SweepPaths(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to, int log)
{
    static const char *const OWN[] = { "_pipelinecache", "_logs", "_shaders", "_savedata", "_reports", "src", "shaders", "dlss", "fsr", "sce_sys" };   /* folders beside the engine */
    static const char *const HOMES[] = { "users", "home", "documents", "desktop", "downloads", "appdata" };
    for (int i = from; i < to; ) {
        const wchar_t c = w[i], before = i > from ? w[i - 1] : L' ';
        if (c == L'%' && i + 2 < to && SwHex(w[i + 1]) && SwHex(w[i + 2])) {
            int s = SwRun(w, i, from), e = i, path = 0;
            for (; e < to && w[e] != L' ' && w[e] != L'"'; e++) path |= SwIs(f, e, to, "%5c") || SwIs(f, e, to, "%2f") || SwIs(f, e, to, "%3a") || SwIs(f, e, to, "%25");
            if (path) e = to;
            SweepMark(m, s, e, SW_CODED); i = e; continue;
        }
        if (c == L':' && i + 2 < to && w[i + 1] == L'/' && w[i + 2] == L'/') {
            int s = i, e = to;
            while (s > from && (SwAscii(w[s - 1]) || SwOneOf(w[s - 1], "+.-"))) s--;
            if (!SwIs(f, s, to, "http")) { i = SweepPath(w, f, m, from, s, i, to, log); continue; }
            for (e = i; e < to && w[e] != L' ' && w[e] != L'"'; e++) { }
            SweepMark(m, s, e, SW_LINK); i = e; continue;
        }
        if (c != L'\\' && c != L'/') { i++; continue; }
        const int drive = i >= from + 2 && before == L':' && w[i - 2] < 128 && isalpha((int)w[i - 2]);
        int s = -1;
        if (drive) s = i - 2 == from || !SwWord(w[i - 3]) ? i - 2 : SwRun(w, i, from);
        else if (c == L'\\') {
            if (SwOneOf(before, " \"'=(<[{,;:>|/\\")) s = i;                     /* \\server, \Device, \\?\ */
            else {                                                       /* a folder's name in front of it: only our own are known not to have a space */
                for (s = i; s > from && (SwWord(w[s - 1]) || SwOneOf(w[s - 1], "._-~")); s--) { }
                int own = 0;
                for (int k = 0; k < (int)(sizeof OWN / sizeof OWN[0]); k++) own |= (int)strlen(OWN[k]) == i - s && SwIs(f, s, to, OWN[k]);
                if (!own) s = from;
            }
        }
        else if (before == L':') s = i;
        else if (SwOneOf(before, " \"'=(<[{,;>|") && i + 1 < to && ((SwWord(w[i + 1]) && !SwDigit(w[i + 1])) || SwOneOf(w[i + 1], "_~.$/"))) s = i;   /* /home, //server */
        else for (int k = 0; k < (int)(sizeof HOMES / sizeof HOMES[0]) && s < 0; k++) {
            const int n = (int)strlen(HOMES[k]);
            if (i - n >= from && SwIs(f, i - n, to, HOMES[k]) && (i - n == from || !SwWord(w[i - n - 1]) || SwDigit(w[i - n - 1]))) s = SwRun(w, i, from);
        }
        if (s < 0) { i++; continue; }
        const int e = SweepPath(w, f, m, from, s, i, to, log);
        i = e > i ? e : i + 1;
    }
}

static int SweepInPlace(const wchar_t *w, const unsigned char *m, int stack, int i, int to);      /* of a line of "thread-stacks:", below */
static int SweepWordGood(const wchar_t *w, int n);
/* A number can be a piece of the memory's content: eight letters of a name in one register. v: its bytes, as the number is written. */
static int SwScript(int u)                                               /* the script of a letter as a bit, 0 = one that no name has */
{
    return u < 0x80 ? 1 : (u >= 0xC0 && u < 0x180) || (u >= 0x1E00 && u < 0x1F00) ? 2 : u >= 0x370 && u < 0x400 ? 4 : u >= 0x400 && u < 0x530 ? 8 : u >= 0x5D0 && u < 0x700 ? 16 :
           u >= 0xE00 && u < 0xE80 ? 32 : (u >= 0x3040 && u < 0x3100) || (u >= 0x4E00 && u < 0xA000) ? 64 : u >= 0xAC00 && u < 0xD7A4 ? 128 : u >= 0x1F300 && u < 0x1FB00 ? 256 : 0;
}
static int SwOneScript(int s) { return !(s & (s - 1)); }                 /* a third of all numbers would be text if a name could mix them */
static int SwUtf8(const unsigned char *v, int n, int back)               /* all of it is text: plain signs; or letters of one other script, also with plain letters and digits, and two of them and more with one cut at each end */
{
    unsigned char b[64]; int k = 0, cut = 0, scripts = 0, i = 0, other = 0, signs = 0;
    for (int x = 0; x < n; x++) { const unsigned char c = v[back ? n - 1 - x : x]; if (c) b[k++] = c; }
    while (i < 3 && i < k && (b[i] & 0xC0) == 0x80) { i++; cut = 1; }
    while (i < k) {
        const int more = b[i] >= 0x20 && b[i] < 0x7F ? 0 : b[i] >= 0xC2 && b[i] < 0xE0 ? 1 : b[i] >= 0xE0 && b[i] < 0xF0 ? 2 : b[i] >= 0xF0 && b[i] < 0xF5 ? 3 : -1;
        int u = more < 0 ? 0 : more ? b[i] & (0x3F >> more) : b[i], x = 0;
        if (more < 0) return 0;
        for (i++; x < more && i < k; x++, i++) { if ((b[i] & 0xC0) != 0x80) return 0; u = u << 6 | (b[i] & 0x3F); }
        if (x < more) { cut = 1; break; }
        if (!SwScript(u)) return 0;
        scripts |= SwScript(u); other += more > 0; signs |= u < 0x80 && !isalnum(u) && !strchr(" .-_'", u);
    }
    return scripts && SwOneScript(scripts & ~1) && !(cut && other < 2) && !(signs && other);
}
static int SwUtf16(const unsigned char *v, int n, int back)              /* two bytes a letter. Of two letters none may be a plain one beside another script, and Korean needs three; Chinese only as a name's bytes */
{
    int letters = 0, scripts = 0;
    for (int i = -(n & 1); i < n; i += 2) {
        const int a = i < 0 ? 0 : v[i], u = back ? a * 256 + v[i + 1] : v[i + 1] * 256 + a, s = SwScript(u);
        if (!u) continue;
        if (!s || (u >= 0x4E00 && u < 0xA000) || (s == 1 && !isalnum(u) && !strchr(" .-_'", u))) return 0;
        letters++; scripts |= s;
    }
    if (letters > 2 || (scripts & 2)) scripts &= ~1;
    return letters >= (scripts & (32 | 64 | 128) ? 3 : 2) && SwOneScript(scripts);
}
static int SwSmall(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int SwNameBytes(const unsigned char *v, int n, const SweepNames *names)      /* three bytes in a row of a name, in either direction */
{
    for (int k = 0; k < names->hn; k++) for (int i = 0; i + 2 < names->h[k].n; i++) {
        const unsigned char *b = names->h[k].b + i;
        if ((b[0] != 0) + (b[1] != 0) + (b[2] != 0) < 2) continue;
        for (int x = 0; x + 2 < n; x++) {
            if (SwSmall(v[x + 1]) != SwSmall(b[1])) continue;
            if ((SwSmall(v[x]) == SwSmall(b[0]) && SwSmall(v[x + 2]) == SwSmall(b[2])) || (SwSmall(v[x]) == SwSmall(b[2]) && SwSmall(v[x + 2]) == SwSmall(b[0]))) return 1;
        }
    }
    return 0;
}
/* A number of n hex digits (8 or more) that reads as text, or has a piece of a name. word: it is a word of its own; then one of digits
   only is a count ("79267955 bytes"), and only a name's bytes speak against it. */
static int SweepHexText(const wchar_t *w, int n, int word, const SweepNames *names)
{
    unsigned char v[64]; int k = 0, some = 0, digits = 1;
    if (n < 8 || n > 126) return 0;
    for (int i = n & 1 ? -1 : 0; i < n; i += 2) {
        int b = 0;
        for (int x = i; x < i + 2; x++) { if (x < 0) continue; digits &= SwDigit(w[x]) != 0; b = b * 16 + (w[x] <= L'9' ? w[x] - L'0' : (w[x] | 32) - L'a' + 10); }
        v[k++] = (unsigned char)b; some += b != 0;
    }
    if (some < 2) return 0;
    if (SwNameBytes(v, k, names)) return 1;
    if (some < 3 || (word && digits && n < 16 && w[0] != L'0')) return 0;
    return SwUtf8(v, k, 0) || SwUtf8(v, k, 1) || SwUtf16(v, k, 0) || SwUtf16(v, k, 1);
}
/* A register's value: only a small one is kept, or a small one below zero (an error's number). All others say no more than what kind
   of number it was. The place in a program stands behind "pc module:", as "name.dll+0x12ab". */
static void SweepRegisters(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to)
{
    static const char *const REG[] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "rip", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "pc module", "stack module" };
    for (int i = from; i < to; i++) if (i == from || !SwWord(w[i - 1])) for (int k = 0; k < (int)(sizeof REG / sizeof REG[0]); k++) {
        if (!SwIs(f, i, to, REG[k])) continue;
        int x = i + (int)strlen(REG[k]), s, d, n;
        if (x >= to || !SwOneOf(w[x], " =:")) continue;
        while (x < to && w[x] == L' ') x++;
        if (x < to && (w[x] == L'=' || w[x] == L':')) x++;
        while (x < to && w[x] == L' ') x++;
        s = x; if (SwIs(f, x, to, "0x")) x += 2;
        while (x < to && w[x] == L'0') x++;
        for (d = x; x < to && SwHex(w[x]); x++) { }
        n = x - d;
        if (n <= 4 || (x < to && SwWord(w[x]))) continue;
        if (n == 16) { int high = 0; while (high < 12 && f[d + high] == L'f') high++; if (high == 12) continue; }
        SweepMark(m, s, x, n <= 12 ? SW_ADDR : SW_VALUE);
        i = x - 1; break;
    }
}
static int SwHexRun(const wchar_t *w, int i, int to, int n)              /* exactly n hex digits, and no letter or digit behind them */
{
    for (int k = 0; k < n; k++) if (i + k >= to || !SwHex(w[i + k])) return 0;
    return i + n >= to || !SwWord(w[i + n]);
}
/* Mail and network addresses, serial numbers and other numbers that belong to one PC, in one line. */
static void SweepIds(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to, const SweepNames *names, int source, int stack)
{
    static const char *const TELLS[] = { "serial", "guid", "uuid", "hwid", "machineid", "machine id", "device id", "deviceid", "mac addr", "macaddr", "hostname", "host name", "computer name",
                                         "computername", "user name", "user-name", "username", "ip addr", "ssid", "imei", "s/n", "password", "e-mail", "email" };
    for (int i = from; i < to; i++) if (i == from || !SwWord(w[i - 1])) for (int k = 0; k < (int)(sizeof TELLS / sizeof TELLS[0]); k++)
        if (SwIs(f, i, to, TELLS[k]) && !(stack && SweepInPlace(w, m, stack, i, to))) {      /* (a function can be called SerializeQueue) */
            if (!source) { SweepMark(m, from, to, SW_LINE); return; }
            for (int x = i, e; x < source; x = e) {                      /* a condition in the engine's source ("serial != 77"): the words stay, the numbers go */
                int num = 0;
                for (e = x; e < source && SwWord(w[e]); e++) num |= SwDigit(w[e]);
                if (num) for (int c = x; c < e; c++) if (!m[c]) m[c] = SW_ID;
                if (e == x) e++;
            }
            k = (int)(sizeof TELLS / sizeof TELLS[0]); i = to;
        }
    for (int i = from; i < to; i++) if ((w[i] == L'@' || w[i] == 0xFF20) && i > from && i + 1 < to && w[i - 1] != L' ' && w[i + 1] != L' ') {
        int s = i, e = i;
        while (s > from && w[s - 1] != L' ') s--;
        while (e < to && w[e] != L' ') e++;
        for (int x = s; x < e; x++) if (!m[x]) m[x] = SW_MAIL;
    }
    for (int i = from; i < to; i++) {
        const wchar_t before = i > from ? w[i - 1] : L' ';
        if (m[i]) continue;
        if ((SwHex(w[i]) || w[i] == L':') && !SwWord(before) && before != L':') {   /* aa:bb:cc:dd:ee:ff and fe80::1 */
            int e = i, colons = 0, two = 0, digits = 0, hex = 0;
            for (; e < to && (SwHex(w[e]) || w[e] == L':' || (colons > 1 && w[e] == L'.')); e++) {
                if (w[e] == L':') { colons++; two |= e > i && w[e - 1] == L':'; }
                else if (w[e] != L'.') { hex++; digits += SwDigit(w[e]) != 0; }
            }
            if (hex >= 2 && (colons >= 3 || (two && colons >= 2 && (digits || colons >= 3)))) {
                while (e < to && (SwAscii(w[e]) || SwOneOf(w[e], "%/"))) e++;
                SweepMark(m, i, e, SW_ADDRESS); i = e - 1; continue; }
        }
        if (SwDigit(w[i]) && !SwDigit(before) && !(before == L'.' && i - 1 > from && SwDigit(w[i - 2]))) {   /* 192.168.0.1 */
            int e = i, parts = 0, small_ = 1;
            for (; parts < 4; parts++) {
                int v = 0, n = 0;
                for (; e < to && SwDigit(w[e]) && n < 4; e++, n++) v = v * 10 + (int)(w[e] - L'0');
                if (!n || n > 3 || v > 255) break;
                small_ &= v < 100;
                if (parts < 3) { if (e >= to || w[e] != L'.') break; e++; }
            }
            if (parts == 4 && !(e < to && SwDigit(w[e])) && !(e + 1 < to && w[e] == L'.' && SwDigit(w[e + 1])) &&
                !((before == L'v' || before == L'V') && small_ && (i - 1 == from || !SwWord(w[i - 2])))) {   /* v1.3.5.1 is a version */
                SweepMark(m, i, e, SW_ADDRESS); i = e - 1; continue; }
        }
        if (!SwWord(w[i]) || SwWord(before)) continue;
        int e = i, n, hex = 1, digits = 0, same;
        while (e < to && SwWord(w[e]) && !m[e]) { hex &= SwHex(w[e]) != 0; digits += SwDigit(w[e]) != 0; e++; }
        n = e - i;
        if (n == 8 && hex && e + 27 < to + 0 && w[e] == L'-' && SwHexRun(w, e + 1, to, 4) && w[e + 5] == L'-' && SwHexRun(w, e + 6, to, 4) && w[e + 10] == L'-' &&
            SwHexRun(w, e + 11, to, 4) && w[e + 15] == L'-' && SwHexRun(w, e + 16, to, 12)) { SweepMark(m, i, e + 28, SW_ID); i = e + 27; continue; }
        if (n == 1 && f[i] == L's' && SwIs(f, e, to, "-1-")) {            /* a Windows account's number */
            for (e += 3; e < to && (SwDigit(w[e]) || w[e] == L'-'); e++) { }
            SweepMark(m, i, e, SW_ID); i = e - 1; continue; }
        if (n == 2 && hex && e < to && (w[e] == L'-' || w[e] == L':')) {  /* aa-bb-cc-dd-ee-ff */
            int x = e, pairs = 1;
            while (x < to && w[x] == w[e] && SwHexRun(w, x + 1, to, 2)) { x += 3; pairs++; }
            if (pairs >= 6) { SweepMark(m, i, x, SW_ADDRESS); i = x - 1; continue; }
        }
        if (n == 4 && hex && e < to && w[e] == L'.' && SwHexRun(w, e + 1, to, 4) && e + 5 < to && w[e + 5] == L'.' && SwHexRun(w, e + 6, to, 4)) {
            SweepMark(m, i, e + 10, SW_ADDRESS); i = e + 9; continue; }
        const int lead = n > 2 && w[i] == L'0' && f[i + 1] == L'x' ? 2 : 0;
        if (lead) { hex = 1; for (int x = i + 2; x < e; x++) hex &= SwHex(w[x]) != 0; }
        for (same = 0; same < n && w[i + same] == L'0'; same++) { }       /* 0000000000000246 is a small number */
        int text = 0;
        for (int x = i + lead, z; x < e && !text; x = z + 1) { for (z = x; z < e && SwHex(w[z]); z++) { } text = SweepHexText(w + x, z - x, x == i && z == e, names); }
        if ((digits == n && n - same >= 13) || (hex && !lead && digits < n && (n == 12 || n > 16) && n - same > 4) || (hex && lead && n > 18) || text) {
            SweepMark(m, i, e, SW_ID); i = e - 1; continue; }
        int x = i, count = 0, nums = 0;                                  /* S6Z2-NF0W512345: capitals and digits, ten or more */
        for (; x < to && !m[x] && ((w[x] >= L'A' && w[x] <= L'Z') || SwDigit(w[x]) || (w[x] == L'-' && x + 1 < to && SwAscii(w[x + 1]))); x++) { count += w[x] != L'-'; nums += SwDigit(w[x]) != 0; }
        if (count >= 10 && nums >= 3 && count - nums >= 2 && (x >= to || !SwWord(w[x])) && !SwOwn(w + i, x - i)) SweepMark(m, i, x, SW_ID);
        i = (x > e ? x : e) - 1;
    }
}

/* A thread's line of the block "thread-stacks:" (threadSampler.cpp, LogThreadStacks): "  Thread_Gpu: ntdll!NtWaitForSingleObject < nvoglv64.dll+0x12ab3f < ...". Returns where its
   places start, 0 = another line. It is known by itself, without the block's first line: that one can be cut off. */
static int SweepStack(const wchar_t *w, int from, int to)
{
    static const char *const NAMES[] = { "  Thread_", "  DrawSpeculator:", "  GpuPriorityOps:", "  GpuQueueSubmit:", "  UploadAssist:", "  UploadHelper:" };      /* KYTY_PROFILER_THREAD, as far as LogThreadStacks takes them */
    int e = from + 2, k = 0;
    while (k < (int)(sizeof NAMES / sizeof NAMES[0]) && !SwStarts(w, from, to, NAMES[k])) k++;
    if (k == (int)(sizeof NAMES / sizeof NAMES[0])) return 0;
    while (e < to && (SwAscii(w[e]) || w[e] == L'_')) e++;
    return e + 2 < to && w[e] == L':' && w[e + 1] == L' ' ? e + 2 : 0;
}
static int SweepPlaceTo(const wchar_t *w, int at, int to)                /* where the place that starts at `at` ends: at " < ", or with the line */
{
    while (at < to && !(w[at] == L' ' && at + 2 < to && w[at + 1] == L'<' && w[at + 2] == L' ')) at++;
    return at;
}
/* Where the module's name of such a place ends ("name!function", "name.dll+0x12"), a = it has none. */
static int SweepModuleTo(const wchar_t *w, int a, int e)
{
    for (int i = a; i < e; i++) if ((w[i] == L'!' && !(i - a >= 8 && SwStarts(w, i - 8, i, "operator"))) || (w[i] == L'+' && (SwStarts(w, i, e, "+0x") || SwStarts(w, i, e, "+<")))) return i;      /* "+<id>": of an earlier round */
    return a;
}
/* The module's name a..e is a file's on this PC. Windows gives it in the PC's own code page: a letter that is not a plain one arrives as "?", and then no list of names knows it any
   more ("Jos?.dll"). So only plain letters, digits, dot, underscore and hyphen, at most 40 of them, beside the marks of what is taken out. "?" alone is the engine's word for no module. */
static int SweepModuleGood(const wchar_t *w, const unsigned char *m, int a, int e)
{
    int n = 0;
    if (e == a + 1 && w[a] == L'?') return 1;
    for (int i = a; i < e; i++) {
        int mark = m[i] ? 1 : 0;
        if (!mark && w[i] == L'<') for (int k = 1; k < SW_NOTHING && !mark; k++) if (SwStarts(w, i, e, SW_MARK[k])) mark = (int)strlen(SW_MARK[k]);      /* one of an earlier round */
        if (mark) { i += mark - 1; continue; }
        if ((!SwAscii(w[i]) && !SwOneOf(w[i], "._-")) || ++n > 40) return 0;
    }
    return 1;
}
/* Whether a..e, a place or what stands behind its module's name, looks like one: a function ("DrawForker::GiveUp", "NtWaitForSingleObject", "std::pair<int, int>::swap"), a module's bare
   name ("kyty_emulator"), "0x1234". Such names are the same on every PC that has the file, so they stay; what the sweep took out of them before (a folder, this PC's names) is gone already.
   Words with a space between them are none, but for what C++ has. */
static int SweepNameGood(const wchar_t *w, const unsigned char *m, int a, int e)
{
    static const char *const FRONT[] = { "unsigned", "signed", "class", "struct", "enum", "union", "const", "long", "short", "anonymous", "operator" };
    int inside = 0;                                                      /* how many < and ( are open */
    for (int i = a; i < e; ) {
        const int s = i;
        if (m[i]) { i++; continue; }
        while (i < e && !m[i] && (SwAscii(w[i]) || w[i] == L'_')) i++;
        if (i > s) {
            int space = 0;
            if (i - s > 120 || (SwDigit(w[s]) && !SweepWordGood(w + s, i - s))) return 0;
            for (int k = 0; k < (int)(sizeof FRONT / sizeof FRONT[0]); k++) space |= (int)strlen(FRONT[k]) == i - s && SwStarts(w, s, i, FRONT[k]);
            if (i - s == 8 && SwStarts(w, s, i, "operator")) while (i < e && !m[i] && SwOneOf(w[i], "=<>!+-*/%&|^~()[],")) i++;
            if (i < e && w[i] == L' ' && !(i + 4 == e && SwStarts(w, i, e, " ..."))) { if (!space && !SwStarts(w, i, e, " const") && !SwStarts(w, i, e, " >") && !SwStarts(w, i, e, " *") && !SwStarts(w, i, e, " &")) return 0; i++; }
        }
        else if (w[i] == L':') { if (i + 1 >= e || w[i + 1] != L':') return 0; i += 2; }
        else if (w[i] == L' ') {                                         /* " ...": AutoStuckLine cut the line behind this place */
            if (i + 4 == e && SwStarts(w, i, e, " ...")) return 1;
            if (i == a || !((w[i - 1] == L',' && inside > 0) || (SwOneOf(w[i - 1], ">)") && (SwStarts(w, i, e, " const") || SwStarts(w, i, e, " >"))))) return 0;
            i++;
        }
        else if (SwOneOf(w[i], ".<>,~`'()*&[]-$")) { inside += SwOneOf(w[i], "<(") - SwOneOf(w[i], ">)"); i++; }
        else return 0;
    }
    return 1;
}
static int SweepPlaceGood(const wchar_t *w, const unsigned char *m, int a, int e)
{
    const int k = SweepModuleTo(w, a, e);
    return k == a ? SweepNameGood(w, m, a, e) : SweepModuleGood(w, m, a, k) && SweepNameGood(w, m, k + 1, e);
}
/* Whether the letter i of such a line (its places start at `stack`) stands in a good place. */
static int SweepInPlace(const wchar_t *w, const unsigned char *m, int stack, int i, int to)
{
    for (int a = stack, e; a < to && a <= i; a = e + 3) { e = SweepPlaceTo(w, a, to); if (i < e) return SweepPlaceGood(w, m, a, e); }
    return 0;
}

/* Whether a word of a log may be sent: a number, one of the engine's own words, or one of these with a number. */
static int SweepWordGood(const wchar_t *w, int n)
{
    if (n == 1) return SwAscii(w[0]);
    if (SwNumber(w, n)) return n <= 18;
    if (SwOwn(w, n)) return 1;
    for (int k = n; k > 0 && n - k < 3 && SwOneOf(w[k - 1], "uUlL"); k--) if (SwNumber(w, k - 1)) return k - 1 <= 18;      /* 16u, 0xffffffffull: in a condition of the source */
    int low = 1, digits = 0, parts = 0;
    for (int i = 0; i < n; i++) { if (!SwAscii(w[i])) return 0; low &= SwDigit(w[i]) || (w[i] >= L'a' && w[i] <= L'f'); digits += SwDigit(w[i]) != 0; }
    if (low && n >= 5 && n <= 16) {                                      /* an address or a shader's number, also ffffffff */
        for (parts = 1; parts < n && w[parts] == w[0]; parts++) { }
        if (digits || parts == n || n > 10) return 1;
        parts = 0;
    }
    for (int k = 2; k <= 4 && n - k >= 12; k++) if (n - k <= 16 && SwOwn(w, k)) {   /* "ps62cbcbdc72ceec7e" */
        for (low = 1; k + low <= n; low++) if (!(SwDigit(w[k + low - 1]) || (w[k + low - 1] >= L'a' && w[k + low - 1] <= L'f'))) break;
        if (k + low > n) return 1;
    }
    for (int i = 0, e; i < n; i = e, parts++) {                          /* "360ms", "1920x1080", "Job1", "t2780" */
        const int d = SwDigit(w[i]) != 0;
        for (e = i; e < n && (SwDigit(w[e]) != 0) == d; e++) { }
        if (d ? e - i > (i == 0 && SwOwn(w + e, n - e) ? 12 : 6) : e - i > 1 && !SwOwn(w + i, e - i)) return 0;
    }
    for (int i = 0; i < n && parts > 3; i++) if (!SwDigit(w[i]) && w[i] != L'x') return 0;      /* 16x1x1, but no S6Z2NF0W */
    return 1;
}
/* Lines that carry a text from outside the engine whatever its words are: the game's message to the player, a layer's or NVIDIA's own
   lines, an error's text. cut = what of it goes: NULL = the whole line, "" = all behind the start, else all between the first and the last of these letters. */
static const struct { const char *start, *cut; } SWEEP_OUTSIDE[] = {
    { "mods:   ", "" }, { "mods: left out: ", "" }, { "game-folder: read-only for the game, refused to ", "" }, { "file-path: refused, it goes out of its folder: ", "" },      /* the names of a mod's files, and of files the game wanted to change or to reach */
    { "MsgDialog user message", NULL }, { "[Vulkan][", NULL }, { "DLSSG [SL INFO]", NULL }, { "ModLog: ", NULL },
    { "AudioDiag: ", "''" }, { "pad: gamepad ", "()" }, { "NpEntitlementAccessGetAddcontEntitlementInfo: ", "''" },
    { "Input mapping ignored: ", "::" }, { "Controller mapping ignored", "::" }, { "text keyboard: ", NULL },
    { "unknown option: ", "::" }, { "missing value for ", "" }, { "invalid boolean for ", "" }, { "invalid user ", "::" }, { "invalid screen ", "::" }, { "invalid controller ", "::" }, { "invalid gpu", "::" },
    { "invalid present mode", "::" }, { "invalid console language", "::" }, { "invalid printf direction", "::" }, { "invalid shader ", "::" } };   /* the last ones: the command line, which has the player's name */
static const char NID_LINE[] = "Unresolved import stub called: ";       /* and a console function's coded name, 11 letters: the same on every PC */

/* A line that ends with a place in the engine's source ("... in <path>swapchain.cpp:292") is the cause of a crash and never goes whole.
   Returns where that place starts, 0 = it is another line. */
static int SweepSource(const wchar_t *w, const wchar_t *f, const unsigned char *m, int from, int to)
{
    int s = to, colon = 0;
    while (s > from && !m[s - 1] && (SwAscii(w[s - 1]) || SwOneOf(w[s - 1], "._-:"))) { s--; colon |= w[s] == L':'; }
    return colon && s > from && SweepFileName(w, f, s, to) == to ? s : 0;
}

/* One line of a log: every word that is not the engine's own goes. Returns 0 when the line is not the engine's: more of its words went
   than stayed, or four and more than a fifth of them (somebody's sentence), or it is memory in hex. */
static int SweepLogLine(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to, int source)
{
    int known = 0, unknown = 0, bytes = 0, last = -1, blank = 1, nid = -1, place = SweepStack(w, from, to), places = 0;
    for (int i = from, a = 0, n = 0; i < to; i++) {                      /* "J o h n": three letters and more, each on its own */
        const int one = SwWord(w[i]) && !SwDigit(w[i]) && (i == from || !SwWord(w[i - 1])) && (i + 1 >= to || !SwWord(w[i + 1])) && !m[i];
        if (one) { if (!n++) a = i; if (n >= 3) SweepMark(m, a, i + 1, SW_WORD); }
        else if (!(n && SwOneOf(w[i], " ._-") && i + 1 < to && SwWord(w[i + 1]))) n = 0;
    }
    for (int k = 0; k < (int)(sizeof SWEEP_OUTSIDE / sizeof SWEEP_OUTSIDE[0]); k++) if (SwStarts(w, from, to, SWEEP_OUTSIDE[k].start)) {
        const char *cut = SWEEP_OUTSIDE[k].cut; int a = from, e = to;
        if (!cut) return 0;
        if (!cut[0]) { SweepMark(m, from + (int)strlen(SWEEP_OUTSIDE[k].start), to, SW_WORD); continue; }
        while (a < to && w[a] != (wchar_t)cut[0]) a++;
        while (e > a + 1 && w[e - 1] != (wchar_t)cut[1]) e--;
        if (a < to && cut[0] == ':') { e = to + 1; if (a + 1 < to && w[a + 1] == L' ') a++; }      /* all of the rest */
        if (e - 1 > a + 1) SweepMark(m, a + 1, e - 1, SW_WORD);
    }
    if (SwStarts(w, from, to, NID_LINE)) {
        const int at = from + (int)sizeof NID_LINE - 1; int n = 0;
        while (at + n < to && !m[at + n] && (SwAscii(w[at + n]) || SwOneOf(w[at + n], "+-"))) n++;
        if (n == 11 && at + n < to && w[at + n] == L'[') nid = at;
    }
    for (int i = from; i < to; ) {
        blank &= w[i] == L' ';
        if (i == nid) { i += 11; continue; }
        if (place && i >= place) {                                       /* a thread's line in "thread-stacks:": of each place the module's name and what stands behind it stay as they are, or go whole */
            const int e = SweepPlaceTo(w, i, to), k = SweepModuleTo(w, i, e), module = k > i && SweepModuleGood(w, m, i, k), at = k > i ? k + 1 : i, name = at < e && SweepNameGood(w, m, at, e);
            if (k > i && !module) for (int x = i; x < k; x++) if (!m[x]) m[x] = SW_WORD;
            if (!name) for (int x = at; x < e; x++) if (!m[x]) m[x] = SW_WORD;
            places += module || name; last = -1; place = e + 3; i = e;
            continue;
        }
        if (m[i]) { if (m[i] != SW_PATH && m[i] != SW_NOTHING && m[i] != SW_ADDR && m[i] != SW_VALUE && (i == from || m[i - 1] != m[i])) unknown++; last = -1; i++; continue; }
        if (!SwWord(w[i])) { if (w[i] > 126) m[i] = SW_WORD; i++; continue; }
        int e = i;
        const int file = i > from && w[i - 1] == L'?' ? 0 : SweepFileName(w, f, i, to);      /* "M?ller.dll": a name with a letter that got lost (SweepModuleGood) */
        if (file) { for (e = i; e < file && !m[e]; e++) { } if (e == file) { known++; last = -1; i = file; continue; } }
        for (e = i; e < to && SwWord(w[e]) && !m[e]; e++) { }
        bytes = e - i == 2 && SwHex(w[i]) && SwHex(w[i + 1]) ? bytes + 1 : 0;
        if (bytes >= 8 && !source) return 0;
        if (SweepWordGood(w + i, e - i)) { known += SwOwn(w + i, e - i); last = -1; }
        else {
            unknown++;
            if (last >= 0 && i - last <= 3) SweepMark(m, last, i, SW_WORD);      /* "<...>" once for several in a row */
            SweepMark(m, i, e, SW_WORD); last = e;
        }
        i = e;
    }
    return source || blank || places || (known && known >= unknown && (unknown < 4 || unknown * 5 <= known));
}

/* THE SWEEP of one text (UTF-8), in place. log: 0 = a text that the launcher put together, 1 = a part of the game's log, the count of
   the lines left out goes in front, 2 = the same, behind. What may not leave the PC and what happens to it, in this order:
     a path (C:\, C:/, \\server, \\?\, \Device, /home, a folder in front of a \, file://)  <path>, from there to the line's last file
                                             extension, without one to its end; only the last name stays, and only of a program's file
     a link                                  <link>
     text in percent code (%20)              the whole run <coded>, with a coded \ / or : to the end of the line
     a line that speaks of a serial number, a user name, a MAC address and the like      the whole line goes
     mail, IP and MAC addresses              <mail>, <address>
     the registers of a crash                <addr>, <value>; only small numbers stay
     GUIDs, account numbers, serial numbers, very long numbers, hex numbers that read as text or have a piece of a name   <id>
     user, PC and player name, what environment variables hold      the whole word that has it, in any case, with or without accents:
                                             <user> <pc> <player> <env>. The engine's own words and names of one or two letters
                                             only where a name stands (SweepPlace)
     in a log: the text in lines that quote one from outside (SWEEP_OUTSIDE: the game's messages, names of sound devices and controllers)
     in a log: every word that is not in the engine's source code (LOG_WORDS)            <...>
                                             but the places in a thread's line of "thread-stacks:" stay (SweepPlaceGood)
     in a log: single letters in a row ("J o h n")                               <...>
     in a log: a line with more such words than others, somebody's sentence, memory in hex   the whole line goes, but never one that
                                             ends with a place in the engine's source
   So after it no text has a \, and a log has only the engine's words, numbers and these marks. */
static int SweepOnce(const Buf *in, Buf *o, const SweepNames *names, int log)      /* the lines left out, -1 = no memory */
{
    int len = 0, gone = 0; wchar_t *w = SweepWide(in, &len);
    wchar_t *f = (wchar_t *)malloc(((size_t)len + 1) * sizeof *f); unsigned char *m = (unsigned char *)calloc(1, (size_t)len + 2);
    char u[8];
    if (!w || !f || !m) { free(w); free(f); free(m); return -1; }
    for (int i = 0; i < len; i++) f[i] = SwFold(w[i]);
    for (int from = 0, to; from < len; from = to + 1) {
        for (to = from; to < len && w[to] != L'\n'; to++) { }
        SweepPaths(w, f, m, from, to, log);
        SweepRegisters(w, f, m, from, to);
        SweepIds(w, f, m, from, to, names, log ? SweepSource(w, f, m, from, to) : 0, log ? SweepStack(w, from, to) : 0);
    }
    for (int i = 0; i < names->n; i++) SweepFind(w, f, m, len, &names->a[i]);
    for (int from = 0, to; from < len; from = to + 1) {
        for (to = from; to < len && w[to] != L'\n'; to++) { }
        if (m[from] == SW_LINE || (log && !SweepLogLine(w, f, m, from, to, SweepSource(w, f, m, from, to)))) { SweepMark(m, from, to + (to < len), SW_LINE); gone++; }
    }
    for (int i = 0; i < len; i++) {
        if (m[i]) { if (w[i] == L'\n' && m[i] != SW_LINE) BufAdd(o, "\n", 1); else if (!i || m[i] != m[i - 1]) BufAdd(o, SW_MARK[m[i]], strlen(SW_MARK[m[i]])); continue; }
        const int two = w[i] >= 0xD800 && w[i] <= 0xDBFF && i + 1 < len && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF;
        const int k = !two && w[i] >= 0xD800 && w[i] <= 0xDFFF ? 0 : WideCharToMultiByte(CP_UTF8, 0, w + i, 1 + two, u, sizeof u, NULL, NULL);
        if (k > 0) BufAdd(o, u, (size_t)k); else BufAdd(o, "?", 1);
        i += two;
    }
    while (o->n && (o->p[o->n - 1] == '\n' || o->p[o->n - 1] == ' ')) o->p[--o->n] = 0;
    free(w); free(f); free(m);
    return gone;
}
/* Again and again until nothing changes any more: what was taken out can bring two pieces together. */
static void SweepText(Buf *b, const SweepNames *names, int log)
{
    int gone = 0; char note[80]; Buf o = { 0 };
    for (int k = 0; k < 6; k++) {
        Buf next = { 0 }; const int n = SweepOnce(b, &next, names, log);
        const int same = n >= 0 && next.n == b->n && (!next.n || !memcmp(next.p, b->p, next.n));
        free(b->p); *b = next;                                           /* without memory nothing is left, not the raw text */
        if (n < 0) { free(b->p); ZeroMemory(b, sizeof *b); return; }
        gone += n;
        if (same) break;
    }
    if (!gone || !log) return;
    sprintf(note, "launcher: %d lines left out, not the engine's own words\n", gone);
    if (log == 1) BufAdd(&o, note, strlen(note));
    if (b->n) BufAdd(&o, b->p, b->n);
    if (log == 2) { if (o.n) BufAdd(&o, "\n", 1); BufAdd(&o, note, strlen(note)); }
    while (o.n && o.p[o.n - 1] == '\n') o.p[--o.n] = 0;
    free(b->p); *b = o;
}

/* At most `most` characters (UTF-16), whole lines: its start, or its end. */
static void AutoCap(Buf *b, int most, int end)
{
    size_t a = 0, e = b->n, i, line; int k = 0;
#define UNITS(c) (((unsigned char)(c) & 0xC0) == 0x80 ? 0 : (unsigned char)(c) >= 0xF0 ? 2 : 1)
    if (!end) {
        for (i = 0, line = 0; i < b->n; i++) { k += UNITS(b->p[i]); if (k > most) break; if (b->p[i] == '\n') line = i; }
        if (i == b->n) return;
        e = line ? line : i;
    } else {
        for (i = b->n, line = b->n; i > 0; i--) { k += UNITS(b->p[i - 1]); if (k > most) break; if (b->p[i - 1] == '\n') line = i; }
        if (!i) return;
        a = line < b->n ? line : i;
        while (!(line < b->n) && a < b->n && UNITS(b->p[a]) == 0) a++;
    }
#undef UNITS
    memmove(b->p, b->p + a, e - a); b->n = e - a; b->p[b->n] = 0;
}

/* ---------------------------------------------------------------- the six texts */
typedef struct { Buf f[NAUTO]; } AutoReport;
typedef struct {
    int v[NLOPTS]; LaunchConfig cfg; LaunchSession s;
    wchar_t extra[2048], lang[16], id[17];
    double ran;                                                          /* seconds, below 0 = not known */
    DWORD skipped;                                                       /* games without a report since the last one that arrived */
    wchar_t tries[160];                                                  /* TrySummary (tries.inc) */
    int slot, off;                                                       /* TrySlot: 0 = a game without a speed-up in testing; TryBadEnd: that one is off now, because the game ended badly */
    int now;                                                             /* 1 = v is not of that start: another launcher started the game */
    HWND tell; UINT msg;
} AutoJob;

static void AutoFree(AutoReport *r) { for (int i = 0; i < NAUTO; i++) free(r->f[i].p); ZeroMemory(r, sizeof *r); }

/* 64 random bits as 16 letters: made at the yes, from Windows' random numbers and nothing else. One in some thousand looks like a
   number that the sweep takes out; then another one is made. */
static void AutoInstall(wchar_t id[17], int make)
{
    int good = RegReadStr(L"launch.report_id", id, 17) && wcslen(id) == 16;
    for (int i = 0; good && i < 16; i++) good = SwDigit(id[i]) || (id[i] >= L'a' && id[i] <= L'f');
    if (good) return;
    id[0] = 0;
    for (int tries = 0; make && !id[0] && tries < 100; tries++) {
        BYTE b[8]; HCRYPTPROV prov = 0; char t[17]; Buf x = { 0 }; SweepNames none = { 0 };
        if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return;
        const BOOL ok = CryptGenRandom(prov, sizeof b, b);
        CryptReleaseContext(prov, 0);
        if (!ok) return;
        for (int i = 0; i < 8; i++) sprintf(t + 2 * i, "%02x", b[i]);
        BufAdd(&x, t, 16); SweepText(&x, &none, 0);
        if (x.p && !strcmp(x.p, t)) { for (int i = 0; i < 17; i++) id[i] = (wchar_t)t[i]; RegWriteStr(L"launch.report_id", id); }
        free(x.p);
    }
}

/* What the engine says when it gives up on its draw workers, and when no new frame comes: one line, and behind it the block "thread-stacks:" with the places where its graphics
   threads stand (drawForker.cpp, threadSampler.cpp). They stand in the middle of the log, which the fields 5 and 6 do not have. So field 4 gets them:
     in front of everything    the first loss of the workers, then a freeze that the game did not come out of: also a report that Google's form made smaller has the start of the field
     behind the long frames    a freeze that ended: a loading screen makes one, too
   A block has at most STUCKBLOCK letters, a freeze's beside the workers' STUCKSECOND: the workers' own threads first (a freeze: Thread_Gpu first; the workers' block does not have it,
   because Thread_Gpu writes that one itself), then the others as they come; each line ends behind a whole place. */
typedef struct { const char *l, *block; int n, open; } AutoStuck;        /* the line, and the first line of its block, NULL = it has none (the engine writes four in a game). open: the block may still come */
typedef struct { AutoStuck lost, freeze; const char *on, *end; int onN; } AutoStucks;      /* on: the newest "the game goes on"; end: behind the last finished line */
enum { STUCKLINE = 400, STUCKBLOCK = 1500, STUCKSECOND = 750, STUCKWORKER = 700, STUCKOTHER = 400, STUCKTHREADS = 64, STUCKFIELD = 7000 };
static int AutoTrim(const char *l, int n) { while (n && isspace((unsigned char)l[n - 1])) n--; return n; }
static int AutoStuckShort(const char *l, int n) { if (n <= STUCKLINE) return n; for (n = STUCKLINE; n > 0 && l[n] != ' '; n--) { } return n ? n : STUCKLINE; }      /* (the engine's own are shorter) */
static void AutoStuckFind(const char *log, size_t size, AutoStucks *s)
{
    static const char STOOD[] = "freeze: no new frame", ON[] = "freeze: the game goes on", *const BLOCK[2] = { "thread-stacks: the second drawing thread is stuck", "thread-stacks: no new frame" };
    const char *end = log + size; int n; AutoStuck *const who[2] = { &s->lost, &s->freeze };
    ZeroMemory(s, sizeof *s);
    while (end > log && end[-1] != '\n') end--;                          /* a last line without its line break is not finished */
    s->end = end;
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        if (*l != 'f' && *l != 't' && *l != '[') continue;
        n = AutoTrim(l, n);
        if (LogStarts(l, n, LOST_LINE)) { s->lost.open = !s->lost.l; if (!s->lost.l) { s->lost.l = l; s->lost.n = n; } }      /* only the first; a block behind the second is that one's */
        else if (LogStarts(l, n, STOOD)) { ZeroMemory(&s->freeze, sizeof s->freeze); s->freeze.l = l; s->freeze.n = n; s->freeze.open = 1; }
        else if (LogStarts(l, n, ON)) { s->on = l; s->onN = AutoStuckShort(l, n); }
        else if (LogStarts(l, n, "[... ")) s->lost.open = s->freeze.open = 0;      /* ReadTrimmed left the middle of the log out */
        else for (int i = 0; i < 2; i++) if (who[i]->open && n == (int)strlen(BLOCK[i]) && LogStarts(l, n, BLOCK[i])) { who[i]->block = l; who[i]->open = 0; }
    }
}
static int AutoStuckThread(const char *l, int n)                         /* a thread's line of such a block: "  Name: ...". Returns its rank, 0 = another line */
{
    static const char *const FIRST[] = { "  Thread_ForkWorker:", "  Thread_ForkWorker2:", "  Thread_Gpu:" }; enum { RANKS = 3 };
    int e = 2;
    if (n < 4 || l[0] != ' ' || l[1] != ' ') return 0;
    while (e < n && (isalnum((unsigned char)l[e]) || l[e] == '_')) e++;
    if (e == 2 || e >= n || l[e] != ':' || (e + 1 < n && l[e + 1] != ' ')) return 0;
    for (int i = 0; i < RANKS; i++) if (LogStarts(l, n, FIRST[i])) return i + 1;
    return RANKS + 1;
}
/* One line, at most `most` letters: all of it, or whole places and " ...". Returns how many letters it took, 0 = not even one place has room. */
static int AutoStuckLine(Buf *f, const char *l, int n, int most)
{
    int k = n;
    if (n + 1 > most) for (k = most - 5; k > 0 && memcmp(l + k, " < ", 3); k--) { }
    if (k <= 0) return 0;
    BufAdd(f, l, (size_t)k); if (k < n) { BufAdd(f, " ...", 4); k += 4; }
    BufAdd(f, "\n", 1);
    return k + 1;
}
static void AutoStuckText(Buf *f, const AutoStuck *s, const char *end, int freeze, int left)      /* left: the letters for the block */
{
    static const signed char ORDER[2][4] = { { 1, 2, 3, 4 }, { 3, 1, 2, 4 } };
    const char *l = s->l, *line[STUCKTHREADS]; int len[STUCKTHREADS], rank[STUCKTHREADS], count = 0, gone = 0, n = AutoStuckShort(l, s->n); char t[80];
    BufAdd(f, l, (size_t)n); BufAdd(f, "\n", 1);
    if (!s->block) return;
    l = LogNextLine(s->block, end, &n); n = AutoTrim(s->block, n);
    BufAdd(f, s->block, (size_t)n); BufAdd(f, "\n", 1); left -= n + 1 + 45;      /* 45: the last line */
    for (const char *next; l < end; l = next) {
        next = LogNextLine(l, end, &n); n = AutoTrim(l, n); const int is = AutoStuckThread(l, n);
        if (!is) break;
        if (count == STUCKTHREADS) { gone++; continue; }                 /* (the engine has 12) */
        line[count] = l; len[count] = n; rank[count++] = is;
    }
    for (int r = 0; r < 4; r++) for (int i = 0; i < count; i++) if (rank[i] == ORDER[freeze][r]) {
        const int most = !freeze && r < 2 ? STUCKWORKER : STUCKOTHER, took = AutoStuckLine(f, line[i], len[i], most < left ? most : left);
        left -= took; gone += !took;
    }
    if (gone) { sprintf(t, "launcher: no room here for %d more threads\n", gone); BufAdd(f, t, strlen(t)); }
}
/* front: what stands in front of the measuring lines, else what stands behind the long frames. */
static void AutoStuckAdd(Buf *f, const AutoStucks *s, int front)
{
    const size_t was = f->n; const int over = s->on && (!s->freeze.l || s->on > s->freeze.l);
    if (!front && over) BufAdd(f, "\n\n", 2);
    if (front && s->lost.l) AutoStuckText(f, &s->lost, s->end, 0, STUCKBLOCK);
    if (front && !over && s->on && s->freeze.l) { BufAdd(f, s->on, (size_t)s->onN); BufAdd(f, "\n", 1); }      /* of an earlier one: in the order of the log */
    if (front == !over && s->freeze.l) AutoStuckText(f, &s->freeze, s->end, 1, s->lost.block ? STUCKSECOND : STUCKBLOCK);
    if (!front && over) BufAdd(f, s->on, (size_t)s->onN);
    if (front && f->n > was) BufAdd(f, "\n", 1);
}

/* Two more windows of the draw workers' lines (MeasureForks), last in field 4: they are the first that give way. The room is that of a game without a
   crash, so that the sizes of the two kinds of report are the same thing to think about. m: MeasureFind has filled it, or found nothing. */
static void AutoForks(Buf *f, const Measure *m, char *lines, int stuck)      /* stuck: the field has AutoStuckAdd's lines. They take the room of these windows, so that the report stays as large as it was */
{
    enum { FORKFIELD = 9500 };                                           /* the extra windows end here, below the field's own limit: the fullest report (two players, a speed-up in testing, every kind of line) is then about 30,100 bytes on the way and not 31,800; of 21 real reports one loses a window by it */
    const int room = (stuck ? STUCKFIELD : FORKFIELD) - (int)f->n - 2;
    if (!m || !lines || room <= 0 || !MeasureForks(m, room, lines)) return;
    BufAdd(f, "\n\n", 2); BufAdd(f, lines, strlen(lines));
}

/* What is sent. log: the play log, or a start and an end of it (ReadTrimmed). In English, whatever the launcher's language is. */
static void AutoFill(AutoReport *r, const AutoJob *j, const Buf *log)
{
    wchar_t game[96], cpu[128], winv[96], gpu[192], sum[220], ran[32] = L"unknown", code[32] = L"unknown", w[800];
    const char *p = log->p ? log->p : "", *end = p + log->n; int n;
    UiLangReport(1);
    ReportGame(&j->cfg, game);
    if (j->ran >= 0) { _snwprintf(ran, 32, L"%.0f s", j->ran); ran[31] = 0; }
    if (j->s.exitKnown) { _snwprintf(code, 32, L"0x%08lX", j->s.exitCode); code[31] = 0; }
    BufF(&r->f[0], L"format=%d | launcher=%s | game=%s | ran=%s | exit=%s | install=%s | language=%s | %s%s | skipped=%lu", AUTOFORMAT, g_ownVer, game, ran, code, j->id, j->lang, j->tries[0] ? j->tries : L"try=none | try-n=0 | try-mt=?",
         WorkersLost(p, log->n) ? L" | mt-lost=1" : L"", j->skipped);    /* mt-lost: only then */

    ReportPc(&r->f[1], j->v, &j->cfg, cpu, winv, gpu);

    LaunchFormatSummaryRan(j->v, j->s.upMode, sum, 220);
    const wchar_t *cheats = wcsstr(j->extra, L"Cheats on: ");
    if (j->now) BufF(&r->f[2], L"settings as they are now; the launcher was restarted since that game\r\n");
    BufF(&r->f[2], L"Summary:  %s\r\n%s", sum, cheats ? cheats : L"");
    ReportSettings(&r->f[2], j->v, j->s.upMode);
    UiLangReport(0);

    static const char NOLINES[] = "(no measuring lines in this log)";
    Measure *m = (Measure *)malloc(sizeof *m); char *lines = (char *)malloc(MTEXT); AutoStucks stuck;
    AutoStuckFind(p, log->n, &stuck); AutoStuckAdd(&r->f[3], &stuck, 1);
    if (m && lines && MeasureFind(p, log->n, m)) BufAdd(&r->f[3], lines, (size_t)MeasureText(m, NML, 1, lines));
    else BufAdd(&r->f[3], NOLINES, sizeof NOLINES - 1);
    char hitch[NHITCH][HITCHLINE + 1]; int counted[2]; n = LaunchWorstHitches(p, hitch, counted);
    if (HitchText(hitch, n, counted, w, 800)) BufF(&r->f[3], L"\n\n%s", w);
    AutoStuckAdd(&r->f[3], &stuck, 0);
    AutoForks(&r->f[3], m, lines, stuck.lost.l || stuck.freeze.l);
    free(m); free(lines);

    size_t k = log->n < 200000 ? log->n : 200000;                        /* more than enough for AUTOMAX letters; a line that is cut here goes */
    while (k < log->n && k > 0 && p[k - 1] != '\n') k--;
    BufAdd(&r->f[4], p, k);
    const char *l = log->n > 400000 ? end - 400000 : p;
    if (l > p) { const char *nl = (const char *)memchr(l, '\n', (size_t)(end - l)); l = nl ? nl + 1 : end; }   /* never from the middle of a line: half a path is not seen as one */
    for (const char *next; l < end; l = next) { next = LogNextLine(l, end, &n); if (!LogLineIdle(l, n)) { BufAdd(&r->f[5], l, (size_t)n); BufAdd(&r->f[5], "\n", 1); } }
}

/* The last step before the texts are sent. Nothing is added behind it (but " | resent=N" in the first field, which AutoPostSmaller writes itself). */
static int AutoLog(int i) { return i < 3 ? 0 : i == 4 ? 1 : 2; }         /* SweepText's log for field i */
static void AutoSweep(AutoReport *r, const SweepNames *names, int bad)
{
    for (int i = 0; i < NAUTO; i++) {
        SweepText(&r->f[i], names, AutoLog(i));
        AutoCap(&r->f[i], AUTO_MOST[bad != 0][i], i == 5);
    }
}

/* "entry.<id>=<text>&...", as a form of a web page sends it. */
static void AutoBody(const AutoReport *r, const AutoForm *form, Buf *out)
{
    static const char HEX[] = "0123456789ABCDEF";
    for (int i = 0; i < NAUTO; i++) {
        BufAdd(out, i ? "&entry." : "entry.", i ? 7 : 6); BufAdd(out, form->entry[i], strlen(form->entry[i])); BufAdd(out, "=", 1);
        for (size_t k = 0; k < r->f[i].n; k++) {
            const unsigned char c = (unsigned char)r->f[i].p[k]; char x[3] = { '%', HEX[c >> 4], HEX[c & 15] };
            if (c < 128 && (isalnum(c) || strchr("-._*", c)) && c) BufAdd(out, (const char *)&c, 1);
            else if (c == ' ') BufAdd(out, "+", 1);
            else BufAdd(out, x, 3);
        }
    }
}
/* Field i of such a body, decoded. 0 = it is not there. */
static int AutoDecode(const char *body, const AutoForm *form, int i, Buf *out)
{
    char key[40]; sprintf(key, "entry.%.20s=", form->entry[i]);
    const char *p = body;
    while (p && strncmp(p, key, strlen(key))) { p = strchr(p, '&'); if (p) p++; }
    if (!p) return 0;
    BufAdd(out, "", 0);
    for (p += strlen(key); *p && *p != '&'; p++) {
        char c = *p == '+' ? ' ' : *p;
        if (*p == '%') { char h[3] = { p[1], p[1] ? p[2] : 0, 0 }; if (!isxdigit((unsigned char)h[0]) || !isxdigit((unsigned char)h[1])) return 0; c = (char)strtol(h, NULL, 16); p += 2; }
        BufAdd(out, &c, 1);
    }
    return 1;
}

/* The check behind the sweep, on what would really be sent: when anything is left that must not leave the PC, nothing is sent. First a
   look of its own for each kind of thing, then the sweep once more: it must not find anything to do.
   0 = clean, 1 = a path or percent code, 2 = a mail, IP or MAC address, 3 = a serial number, 4 = the body is broken, 5 = a register's
   value, 7 = a piece of a name in a hex number, 6 = the sweep finds something: a name, a value of the environment, a number that reads as text ... */
/* A piece of a name (3 bytes in a row, not two of them 0) in a number of 8 hex digits and more. On purpose nothing here is the sweep's: it
   writes each piece as hex letters, in both directions, and looks for them in the number's text. */
static int AutoHexName(const char *num, int n, const SweepNames *names)
{
    static const char HEX[] = "0123456789abcdef";
    for (int k = 0; k < names->rn; k++) for (int form = 0; form < 6; form++) {
        wchar_t w[MAX_PATH]; unsigned char b[MAX_PATH * 4]; int bytes = 0;
        lstrcpynW(w, names->raw[k], MAX_PATH);
        if (form >= 4) CharUpperBuffW(w, (DWORD)wcslen(w)); else if (form >= 2) CharLowerBuffW(w, (DWORD)wcslen(w));
        if (form & 1) for (const wchar_t *p = w; *p; p++) { b[bytes++] = (unsigned char)(*p & 255); b[bytes++] = (unsigned char)(*p >> 8); }
        else bytes = WideCharToMultiByte(CP_UTF8, 0, w, (int)wcslen(w), (char *)b, sizeof b, NULL, NULL);
        for (int i = 0; i + 3 <= bytes; i++) {
            char there[6], back[6];
            if (!b[i] + !b[i + 1] + !b[i + 2] > 1) continue;
            for (int x = 0; x < 3; x++) { there[2 * x] = back[4 - 2 * x] = HEX[b[i + x] >> 4]; there[2 * x + 1] = back[5 - 2 * x] = HEX[b[i + x] & 15]; }
            for (int at = n & 1; at + 6 <= n; at += 2) {                 /* (a byte's two letters count from the end of the number) */
                int a = 1, z = 1;
                for (int x = 0; x < 6; x++) { const char c = (char)tolower((unsigned char)num[at + x]); a &= c == there[x]; z &= c == back[x]; }
                if (a || z) return 1;
            }
        }
    }
    return 0;
}
/* How long an IPv6 address at t is, 0 = there is none: groups of up to four hex digits with ":" between them, three and more of these, or "::"
   and a digit. Also what is left of one when some of its groups were taken for foreign words ("fe80::<...>:fe23:4567"). */
static int AutoIp6(const char *t, size_t n)
{
    size_t k = 0; int colons = 0, twice = 0, hex = 0, digit = 0, marks = 0, big = 0;
    while (k < n) {
        int group = 0;
        while (k < n && isxdigit((unsigned char)t[k])) { digit |= isdigit((unsigned char)t[k]) != 0; group++; k++; }
        hex += group; big += group == 3 || group == 4;
        if (group > 4) return 0;
        if (!group && n - k >= 5 && !memcmp(t + k, "<...>", 5)) { marks++; k += 5; }
        if (k >= n || t[k] != ':') break;
        colons++; k++;
        if (k < n && t[k] == ':') { twice = 1; colons++; k++; }
    }
    if (hex < 2 || (marks && (big < 2 || !digit))) return 0;
    return colons >= 3 || (twice && digit) ? (int)k : 0;
}
static int AutoShapes(const char *t, size_t n, const SweepNames *names)
{
#define AT(x) ((x) < n ? (unsigned char)t[x] : 0)
    for (size_t k = 0; k < n; k++) {
        const int c = AT(k), before = k ? AT(k - 1) : 0; int parts = 0;
        if (c == '\\' || (c == ':' && AT(k + 1) == '/') || (c == '%' && isxdigit(AT(k + 1)) && isxdigit(AT(k + 2)))) return 1;
        if (c == '@' && before > ' ' && AT(k + 1) > ' ') return 2;
        size_t e = k;
        if (!isxdigit(before) && isxdigit(c)) {
            while (isxdigit(AT(e))) e++;
            if (e - k >= 8 && AutoHexName(t + k, (int)(e - k), names)) return 7;
            e = k;
        }
        if (!isalnum(before) && before != ':' && AutoIp6(t + k, n - k)) return 2;
        if (isalnum(before) || before == '.' || !isalnum(c)) continue;
        for (int v = 0, some = 0; isdigit(c) && parts < 5; e++) {
            if (isdigit(AT(e))) { v = v < 1000 ? v * 10 + AT(e) - '0' : v; some = 1; continue; }
            if (!some || v > 255) break;
            parts++; v = some = 0;
            if (AT(e) != '.' || !isdigit(AT(e + 1))) break;
        }
        if (parts == 4) return 2;
        e = k; int pairs = 0, digits = 0, letters = 0;
        while (isxdigit(AT(e)) && isxdigit(AT(e + 1)) && !isalnum(AT(e + 2))) { pairs++; if (AT(e + 2) != ':' && AT(e + 2) != '-') break; e += 3; }
        if (pairs >= 6) return 2;
        for (e = k; isdigit(AT(e)) || (AT(e) >= 'A' && AT(e) <= 'Z') || (AT(e) == '-' && isalnum(AT(e + 1))); e++) { digits += isdigit(AT(e)) != 0; letters += isalpha(AT(e)) != 0; }
        if (digits >= 4 && letters >= 3 && digits + letters >= 10 && !isalnum(AT(e))) {
            wchar_t w[64]; size_t x = 0; for (; x < e - k && x < 63; x++) w[x] = (wchar_t)AT(k + x);
            if (!SwOwn(w, (int)x)) return 3;
        }
        if (c == 'r' && (isdigit(AT(k + 1)) || (AT(k + 1) && strchr("abcdsi", AT(k + 1)) && AT(k + 2) && strchr("xip", AT(k + 2)))) && !isalnum(AT(k + 3)) && (AT(k + 3) == '=' || AT(k + 4) == '=')) {      /* rax=0123... */
            for (e = k + (AT(k + 3) == '=' ? 4 : 5); AT(e) == '0' || AT(e) == 'x'; e++) { }
            size_t z = e; int high = 0; for (; isxdigit(AT(z)); z++) if (z < e + 12) high += AT(z) == 'f';
            if (z - e > 4 && !(z - e == 16 && high == 12)) return 5;
        }
    }
#undef AT
    return 0;
}
static int AutoLeaks(const Buf *body, const AutoForm *form, const SweepNames *names)
{
    int bad = 0;
    for (int i = 0; i < NAUTO && !bad; i++) {
        Buf t = { 0 }, again = { 0 };
        if (!body->p || !AutoDecode(body->p, form, i, &t)) { free(t.p); return 4; }
        if (t.n) {
            bad = AutoShapes(t.p, t.n, names);
            const int gone = SweepOnce(&t, &again, names, AutoLog(i));
            if (!bad && gone < 0) bad = 4;
            if (!bad && (gone || again.n != t.n || memcmp(again.p, t.p, t.n))) bad = 6;
        }
        free(t.p); free(again.p);
    }
    return bad;
}

/* ---------------------------------------------------------------- sending */
static const char AUTO_HEAD[] = "Haymaker by Womack: the last report that it sent, or tried to send, by itself. These six texts are all of it, letter by letter.\r\n";
static void AutoCopyPath(const LaunchConfig *cfg, int file, wchar_t out[MAX_PATH])
{
    wchar_t dir[MAX_PATH]; JoinPath(dir, MAX_PATH, cfg->runDir, L"_Reports");
    if (file) JoinPath(out, MAX_PATH, dir, L"last-sent-report.txt"); else lstrcpynW(out, dir, MAX_PATH);
}
/* The player's copy: what the body decodes to, field by field, with a headline each. */
static int AutoCopy(const LaunchConfig *cfg, const Buf *body, const AutoForm *form)
{
    wchar_t path[MAX_PATH]; Buf o = { 0 }; int ok = 1;
    BufAdd(&o, AUTO_HEAD, sizeof AUTO_HEAD - 1);
    for (int i = 0; i < NAUTO && ok; i++) {
        char head[120]; Buf t = { 0 };
        ok = AutoDecode(body->p, form, i, &t);
        sprintf(head, "\r\n===== %d of %d: %s =====\r\n", i + 1, NAUTO, AUTO_TITLE[i]);
        BufAdd(&o, head, strlen(head)); if (t.n) BufAdd(&o, t.p, t.n); BufAdd(&o, "\r\n", 2);
        free(t.p);
    }
    AutoCopyPath(cfg, 0, path); CreateDirectoryW(path, NULL);
    AutoCopyPath(cfg, 1, path);
    FILE *f = ok ? _wfopen(path, L"wb") : NULL;
    ok = f && fwrite(o.p, 1, o.n, f) == o.n;
    if (f) ok = !fclose(f) && ok;
    free(o.p);
    return ok;
}

/* WinHTTP, by name: a launcher that sends no report (a release) never loads it. Only on the thread that sends. */
typedef struct {
    HINTERNET (WINAPI *Open)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
    BOOL (WINAPI *SetTimeouts)(HINTERNET, int, int, int, int);
    HINTERNET (WINAPI *Connect)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
    HINTERNET (WINAPI *OpenRequest)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
    BOOL (WINAPI *SetOption)(HINTERNET, DWORD, LPVOID, DWORD);
    BOOL (WINAPI *SendRequest)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
    BOOL (WINAPI *WriteData)(HINTERNET, LPCVOID, DWORD, LPDWORD);
    BOOL (WINAPI *ReceiveResponse)(HINTERNET, LPVOID);
    BOOL (WINAPI *QueryHeaders)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
    BOOL (WINAPI *Close)(HINTERNET);
} AutoHttp;
static int g_autoNever;                                                  /* 1 = this is the self-test: whatever goes wrong in it, nothing reaches the real form */
static const AutoHttp *g_autoFake;                                       /* the self-test's own WinHTTP, which sends nothing */
static HMODULE (WINAPI *g_autoLoad)(LPCWSTR, HANDLE, DWORD);              /* and its own LoadLibraryExW and clock; NULL = Windows' */
static ULONGLONG (WINAPI *g_autoClock)(void);
static ULONGLONG AutoClock(void) { return g_autoClock ? g_autoClock() : GetTickCount64(); }
static const AutoHttp *AutoHttpGet(void)
{
    static const char *const NAME[] = { "WinHttpOpen", "WinHttpSetTimeouts", "WinHttpConnect", "WinHttpOpenRequest", "WinHttpSetOption", "WinHttpSendRequest", "WinHttpWriteData",
                                        "WinHttpReceiveResponse", "WinHttpQueryHeaders", "WinHttpCloseHandle" };   /* in the order of AutoHttp */
    static AutoHttp h; static int there;
    FARPROC p[sizeof NAME / sizeof NAME[0]];
    if (g_autoFake) return g_autoFake;
    if (g_autoNever && !g_autoLoad) return NULL;
    if (there) return &h;
    const HMODULE dll = (g_autoLoad ? g_autoLoad : LoadLibraryExW)(L"winhttp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);      /* Windows' own, never one from the launcher's folder */
    if (!dll) return NULL;
    for (int i = 0; i < (int)(sizeof NAME / sizeof NAME[0]); i++) if (!(p[i] = GetProcAddress(dll, NAME[i]))) return NULL;
    memcpy(&h, p, sizeof h); there = 1;
    return &h;
}

/* One POST, on the calling thread. Returns the answer's number: 200 = taken, 0 = none. No other thread ever closes its handles: every step
   has a time limit of WinHTTP's own, and the text goes in pieces with a look at the clock, so it is over after about AUTOTIME. */
enum { AUTORESOLVE = 5000, AUTOCONNECT = 10000, AUTOSTEP = 5000, AUTOREPLY = 10000, AUTOTIME = 30000, AUTOPIECE = 8192 };
static int AutoCallRun(const wchar_t *host, INTERNET_PORT port, int secure, const wchar_t *path, const Buf *body)
{
    static const wchar_t TYPE[] = L"Content-Type: application/x-www-form-urlencoded; charset=utf-8";
    const AutoHttp *h = AutoHttpGet(); HINTERNET ses, con = NULL, req = NULL; DWORD code = 0, size = sizeof code, wrote, at = 0; const DWORD n = (DWORD)body->n; int ok = 0;
    /* no cookies, no other address to go on to (a form that wants a sign-in answers with one: that is a failure), and Windows' own name and password for nobody */
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD reply = AUTOREPLY;                                             /* the wait for the answer's first lines has a limit of its own, 90 s if nobody sets it */
    const ULONGLONG from = AutoClock();
    if (!h) return 0;
    ses = h->Open(L"UFC6-Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = h->Open(L"UFC6-Launcher", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (ses && h->SetTimeouts(ses, AUTORESOLVE, AUTOCONNECT, AUTOSTEP, AUTOREPLY)) con = h->Connect(ses, host, port, 0);
    if (con) req = h->OpenRequest(con, L"POST", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (req && h->SetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) && h->SetOption(req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &reply, sizeof reply) &&
        h->SendRequest(req, TYPE, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, n, 0)) {
        for (ok = 1; ok && at < n; at += wrote) {
            wrote = 0;
            ok = AutoClock() - from < AUTOTIME - AUTOSTEP - AUTOREPLY && h->WriteData(req, body->p + at, n - at < AUTOPIECE ? n - at : AUTOPIECE, &wrote) && wrote;
        }
        if (ok) ok = h->ReceiveResponse(req, NULL) && h->QueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
    }
    if (req) h->Close(req);
    if (con) h->Close(con);
    if (ses) h->Close(ses);
    return ok ? (int)code : 0;
}
static int AutoPost(const Buf *body, const AutoForm *form)
{
    wchar_t path[200];
    _snwprintf(path, 200, L"/forms/d/e/%S/formResponse", form->form); path[199] = 0;
    return AutoCallRun(L"docs.google.com", INTERNET_DEFAULT_HTTPS_PORT, 1, path, body);
}
static int (*g_autoPost)(const Buf *body, const AutoForm *form) = AutoPost;      /* the self-test puts its own here: it sends nothing */

static void AutoNow(wchar_t out[32], DWORD *day)
{
    SYSTEMTIME t; GetLocalTime(&t);
    _snwprintf(out, 32, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute); out[31] = 0;
    *day = t.wYear * 10000u + t.wMonth * 100u + t.wDay;
}

/* The cause of a crash as the log has it: the line behind the last "--- Error ---" or "--- Fatal Error ---", or the engine's "Last words".
   key: that line and the exit code as one number, without addresses (they are others each time). Returns 0 when there is none. */
static int AutoFatal(const Buf *log, DWORD code, wchar_t key[17])
{
    const char *l = log->p, *end = l + log->n, *why = NULL; int n, whyN = 0, next = 0; ULONGLONG h = 14695981039346656037ull;
#define HASH(c) (h = (h ^ (unsigned char)(c)) * 1099511628211ull)
    for (const char *go; log->n && l < end; l = go) {
        go = LogNextLine(l, end, &n);
        while (n && isspace((unsigned char)l[n - 1])) n--;
        if (LogStarts(l, n, "--- Error ---") || LogStarts(l, n, "--- Fatal Error ---")) { why = l; whyN = n; next = 1; }
        else if (LogStarts(l, n, "Last words") || (next && n)) { why = l; whyN = n; next = 0; }
    }
    for (int i = 0; i < 4; i++) HASH(code >> (8 * i));
    for (int i = 0, e; i < whyN; i = e) {
        int digits = 0;
        for (e = i; e < whyN && isalnum((unsigned char)why[e]); e++) digits += isdigit((unsigned char)why[e]) != 0;
        if (e == i) { HASH(why[i]); e++; }
        else if (digits && e - i > 6) HASH('#');
        else for (int x = i; x < e; x++) HASH(why[x]);
    }
#undef HASH
    _snwprintf(key, 17, L"%08lx%08lx", (unsigned long)(h >> 32), (unsigned long)(h & 0xFFFFFFFFu)); key[16] = 0;
    return why != NULL;
}

static const char *g_autoPlant;                                          /* the self-test: something the sweep did not see, which the check behind it has to stop */

/* What went out today. Tries count: a report without an answer may have arrived. arms: bit TrySlot = one about such a game was among the fine ones. */
typedef struct { DWORD day, fine, bad, arms; wchar_t seen[17 * AUTOBAD + 1]; } AutoToday;
static void AutoTodayRead(AutoToday *t)
{
    DWORD was = 0;
    if (!RegReadDword(L"launch.report_day", &was) || was != t->day) return;
    RegReadDword(L"launch.report_count", &t->fine); RegReadDword(L"launch.report_crashes", &t->bad); RegReadDword(L"launch.report_arms", &t->arms);
    if (!RegReadStr(L"launch.report_seen", t->seen, 17 * AUTOBAD + 1)) t->seen[0] = 0;
}

/* Whether today has no room for one more after a normal end. */
static int AutoFull(const AutoToday *t, int slot)
{
    DWORD plain = t->fine;
    for (DWORD a = t->arms; a; a &= a - 1) if (plain) plain--;           /* what is left: those without an arm */
    return t->fine >= AUTOFINE || (slot ? (t->arms >> slot & 1) != 0 : plain >= AUTOPLAIN);
}
/* Google's form answers 413 to a report that is too large, and the size that it takes is written down nowhere. Then the report goes again with
   less of the log, at most AUTOAGAIN times: each time the start and the end of the log lose half, in whole lines (the start keeps its first
   lines, the end its last ones), down to AUTOLEAST characters. The measurements lose half only while they are longer than AUTOMEASURE, or when
   the log has nothing left to give; "This PC" and the settings only when they are longer than AUTOKEEP, which they are not. The first field
   says how often it was sent again. Nothing new is in the texts: text only goes. The second check runs again each time, and the copy that
   the player can read (cfg, NULL = there is none) is written again: it is always what was sent last.
   Gives the last answer; 0 = the check or the copy said no; -1 = the player said no in the meantime. */
enum { AUTOAGAIN = 4, AUTOLEAST = 1500, AUTOMEASURE = 4000, AUTOKEEP = 8000 };
static int AutoUnits(const Buf *b)                                       /* characters as AutoCap counts them (UTF-16) */
{
    int k = 0;
    for (size_t i = 0; i < b->n; i++) { const unsigned char c = (unsigned char)b->p[i]; k += (c & 0xC0) == 0x80 ? 0 : c >= 0xF0 ? 2 : 1; }
    return k;
}
/* Every post of a player's report goes through here, the first and each smaller one: his answer is read again right before it. (cfg = NULL: --send-test, nobody's report) */
static int AutoPostAsked(const Buf *body, const LaunchConfig *cfg) { return cfg && !LaunchAutoReportOn() ? -1 : g_autoPost(body, g_autoForm); }
static int AutoPostSmaller(AutoReport *r, Buf *body, const SweepNames *names, const LaunchConfig *cfg, int status)
{
    for (int again = 1; status == 413 && again <= AUTOAGAIN; again++) {
        const int logs = AutoUnits(&r->f[4]) > AUTOLEAST || AutoUnits(&r->f[5]) > AUTOLEAST;
        int cut = 0;
        if (cfg && !LaunchAutoReportOn()) return -1;                     /* before the copy, too: it stays what was sent last */
        for (int i = 1; i < NAUTO; i++) {
            const int was = AutoUnits(&r->f[i]), least = i < 3 ? AUTOKEEP : i == 3 && logs ? AUTOMEASURE : AUTOLEAST;
            if (was > least) { AutoCap(&r->f[i], was / 2 > least ? was / 2 : least, i == 5); cut = 1; }
        }
        if (!cut) break;                                                 /* nothing left to take away: the same report again would get the same answer */
        BufF(&r->f[0], L" | resent=%d", again);
        free(body->p); ZeroMemory(body, sizeof *body);
        AutoBody(r, g_autoForm, body);
        if (AutoLeaks(body, g_autoForm, names) || (cfg && !AutoCopy(cfg, body, g_autoForm))) return 0;
        status = AutoPostAsked(body, cfg);
    }
    return status;
}
/* One report, from the log to the answer. 1 = sent, 0 = could not be sent, -1 = not tried (switched off, or enough today). */
static int AutoSend(AutoJob *j)
{
    AutoReport r; SweepNames names = { 0 }; Buf log = { 0 }, body = { 0 }; AutoToday today = { 0 }; wchar_t now[32], due[MAX_PATH], key[17]; int status = 0;
    if (!LaunchAutoReportOn()) return -1;
    AutoNow(now, &today.day); AutoTodayRead(&today);
    ReadTrimmed(j->s.logFile, &log, 2u << 20, 20u << 20);
    const int seen = AutoFatal(&log, j->s.exitKnown ? j->s.exitCode : 0, key) || (j->s.exitKnown && j->s.exitCode), bad = seen || j->off;
    if (!seen && j->off) key[0] = (wchar_t)(L'g' + j->slot);              /* nobody saw why: then only the same arm is the same again */
    const int left = bad ? today.bad >= AUTOBAD || wcsstr(today.seen, key) != NULL : AutoFull(&today, j->slot) || j->ran < AUTOMIN;
    if (!RegReadDword(L"launch.report_skipped", &j->skipped)) j->skipped = 0;
    if (RegReadStr(L"launch.report_due", due, MAX_PATH) && !wcscmp(due, j->s.logFile)) RegWriteStr(L"launch.report_due", L"");   /* one try */
    RegWriteDword(L"launch.report_skipped", j->skipped + 1);             /* until the answer is there */
    if (left) { free(log.p); return -1; }
    ZeroMemory(&r, sizeof r);
    AutoFill(&r, j, &log);
    free(log.p);
    SweepThisPc(&names, j->cfg.userName);
    AutoSweep(&r, &names, bad);
    if (g_autoPlant) BufAdd(&r.f[0], g_autoPlant, strlen(g_autoPlant));
    AutoBody(&r, g_autoForm, &body);
    const int clean = !AutoLeaks(&body, g_autoForm, &names) && AutoCopy(&j->cfg, &body, g_autoForm);   /* the copy comes first: no copy, no report */
    if (!LaunchAutoReportOn()) { AutoFree(&r); SweepFree(&names); free(body.p); return -1; }   /* switched off in the meantime */
    if (bad) today.bad++; else { today.fine++; if (j->slot) today.arms |= 1u << j->slot; }
    RegWriteDword(L"launch.report_day", today.day); RegWriteDword(L"launch.report_count", today.fine); RegWriteDword(L"launch.report_crashes", today.bad); RegWriteDword(L"launch.report_arms", today.arms); RegWriteStr(L"launch.report_seen", today.seen);
    RegWriteStr(L"launch.report_time", now); RegWriteDword(L"launch.report_sent", 0);   /* until the answer is there (the launcher may be closed before) */
    if (clean) status = AutoPostSmaller(&r, &body, &names, &j->cfg, AutoPostAsked(&body, &j->cfg));
    AutoFree(&r); SweepFree(&names); free(body.p);
    if (status == 200) {
        RegWriteDword(L"launch.report_sent", 1); RegWriteDword(L"launch.report_skipped", 0);
        if (bad && wcslen(today.seen) + 16 < sizeof today.seen / sizeof *today.seen) RegWriteStr(L"launch.report_seen", wcscat(today.seen, key));      /* only now: a crash without network goes out the next time it happens */
    }
    return status == 200 ? 1 : status < 0 ? -1 : 0;
}

static SRWLOCK g_autoLock = SRWLOCK_INIT;
static DWORD WINAPI AutoWork(void *arg)
{
    AutoJob *j = (AutoJob *)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    AcquireSRWLockExclusive(&g_autoLock);                                /* one after the other */
    AutoSend(j);
    ReleaseSRWLockExclusive(&g_autoLock);
    if (j->tell) PostMessageW(j->tell, j->msg, 0, 0);
    free(j);
    return 0;
}

/* The seconds a game ran: from its process, or, when it ended without the launcher, from the log's first and last writing. */
static const double *g_autoRan;                                          /* the self-test: how long its made-up games ran */
static double AutoRanOf(HANDLE game, const wchar_t *log)
{
    if (g_autoRan) return *g_autoRan;
    FILETIME a, e, k, u; WIN32_FILE_ATTRIBUTE_DATA fa; ULARGE_INTEGER x, y;
    if (game && GetProcessTimes(game, &a, &e, &k, &u)) { }
    else if (GetFileAttributesExW(log, GetFileExInfoStandard, &fa)) { a = fa.ftCreationTime; e = fa.ftLastWriteTime; }
    else return -1;
    x.LowPart = a.dwLowDateTime; x.HighPart = a.dwHighDateTime; y.LowPart = e.dwLowDateTime; y.HighPart = e.dwHighDateTime;
    return y.QuadPart > x.QuadPart ? (double)(y.QuadPart - x.QuadPart) / 1e7 : -1;
}
static double AutoRan(const LaunchSession *s) { return AutoRanOf(g_game, s->logFile); }

static int g_autoStarted, g_autoDry;                                     /* the self-test counts what would go out, and dry = 1 leaves it at that */
int LaunchAutoReportStarted(void) { return g_autoStarted; }
void LaunchAutoReport(const int *v, const LaunchConfig *cfg, const wchar_t *extra, const LaunchSession *s, HWND tell, UINT msg)
{
    wchar_t due[MAX_PATH];
    if (!LaunchAutoReportOn() || LaunchRunning() || !s->logFile[0] || !RegReadStr(L"launch.report_due", due, MAX_PATH) || wcscmp(due, s->logFile)) return;
    g_autoStarted++;
    if (g_autoDry) return;
    AutoJob *j = (AutoJob *)calloc(1, sizeof *j);
    if (!j) return;
    memcpy(j->v, g_game ? g_playV : v, sizeof j->v); j->cfg = *cfg; j->s = *s;   /* the settings of that start, when this launcher made it; else those of now */
    j->now = !g_game;
    lstrcpynW(j->extra, extra, 2048); lstrcpynW(j->lang, UiLangCode(UiLangGet()), 16);
    AutoInstall(j->id, 1); TrySummary(s, j->tries); j->slot = TrySlot(s->logFile); j->off = TryBadEnd(s->logFile);
    j->ran = AutoRan(s); j->tell = tell; j->msg = msg;
    HANDLE th = CreateThread(NULL, 0, AutoWork, j, 0, NULL);
    if (th) CloseHandle(th); else free(j);
}

int LaunchAutoReportState(wchar_t *when, int n)
{
    DWORD sent;
    when[0] = 0;
    if (!RegReadStr(L"launch.report_time", when, n) || !when[0] || !RegReadDword(L"launch.report_sent", &sent)) return -1;
    return sent == 1;
}
int LaunchAutoReportCopy(const LaunchConfig *cfg, int open)
{
    wchar_t path[MAX_PATH]; AutoCopyPath(cfg, 1, path);
    if (!PathExists(path)) return 0;
    if (open) ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
    return 1;
}

/* --send-test: one report of made-up lines, as long as a real one can be, to the real form. Nothing in it is from this PC. When the form
   finds that too large, the row that arrives says "resent=N" in its first field: how often the long fields had to be halved.
   0 = Google took it (HTTP 200), 2 = no ids in brand.h, 3 = this is a release, 4 = the ids are wrong, 5 = the made-up report did not
   pass the check, 6 = no answer in time, else the answer's number (400 = the form or a question's id is wrong, 401 or 302 = the form wants a sign-in). */
int LaunchSendTest(void)
{
    if (!AutoFormState(g_autoForm)) return 2;
    if (!LaunchVerTest(g_ownVer)) return 3;
    if (AutoFormState(g_autoForm) != 1) return 4;
    AutoReport r; SweepNames none = { 0 }; Buf body = { 0 }; int status = 0;
    ZeroMemory(&r, sizeof r);
    BufF(&r.f[0], L"TEST format=%d | launcher=%s | a test of the way to the form, no player's report", AUTOFORMAT, g_ownVer);
    for (int i = 1; i < NAUTO; i++) {
        BufF(&r.f[i], L"TEST %d of %d, made-up lines\n", i + 1, NAUTO);
        for (int k = 0; i > 2 && k < 700; k++) BufF(&r.f[i], L"latency: n %d, out 0, draws 1860 | upload=0%% \"a+b&c\" #\n", k);
        BufF(&r.f[i], L"TEST the last line\n");
    }
    AutoSweep(&r, &none, 1); AutoBody(&r, g_autoForm, &body);
    const int bad = AutoLeaks(&body, g_autoForm, &none);
    if (!bad) status = AutoPostSmaller(&r, &body, &none, NULL, AutoPostAsked(&body, NULL));   /* as a player's report: smaller when the form says "too large" */
    AutoFree(&r); free(body.p);
    return bad ? 5 : status == 200 ? 0 : status ? status : 6;
}

/* For the tests of the screen and the pictures of the pages: a form with made-up ids, settings of its own in the registry, and nothing is
   ever sent. 0 = as always; 1 = the player said yes and the last report was sent; 2 = no, and the last one was not; 3 = not asked yet;
   4 = as 3 in a release; 5 = as 3 without a form; 6 = yes, and the game with the log "test" has ended: LaunchAutoReport is only counted;
   7 = as 6, but it was never asked; 8 = as 6, and that its speed-up in testing did something is known already. */
static const AutoForm AUTO_MADE = { "1FAIpQLSc-made-up_form-for-tests-0123456789", { "1000001", "1000002", "1000003", "1000004", "1000005", "1000006" } };
static const AutoForm AUTO_NONE = { "", { "", "", "", "", "", "" } };
void LaunchAutoReportStored(int answer, int older)                       /* after LaunchAutoReportTest: as if this answer stood in the registry since a launcher whose question was so much older; -1 = none */
{
    RegDeleteKeyValueW(HKEY_CURRENT_USER, Key(), L"launch.auto_report"); RegDeleteKeyValueW(HKEY_CURRENT_USER, Key(), L"launch.report_format");
    if (answer >= 0) { RegWriteDword(L"launch.auto_report", answer); RegWriteDword(L"launch.report_format", AUTOFORMAT - older); }
    g_autoRun = 0;
}
void LaunchRegTest(int left) { g_regLeft = left; }                       /* so many more values are stored, then Windows refuses; -1 = it stores all */
static int AutoPostNothing(const Buf *body, const AutoForm *form) { (void)body; (void)form; return 0; }
void LaunchAutoReportTest(int what)
{
    g_autoForm = !what ? &AUTO_FORM : what == 5 ? &AUTO_NONE : &AUTO_MADE; g_autoPost = what ? AutoPostNothing : AutoPost;
    g_ownVer = !what ? BRAND_VERSION : what == 4 ? L"v1.4" : L"v1.4-test1";
    g_testKey = 1; RegDeleteKeyW(HKEY_CURRENT_USER, Key()); g_testKey = what != 0;
    g_autoDry = what >= 6; g_autoFake = NULL; g_autoRun = 0; g_regLeft = -1;
    if (what >= 6) { if (what != 7) LaunchAutoReportSet(1); RegWriteStr(L"launch.report_due", L"test"); RegWriteStr(L"launch.try_game", what == 8 ? L"3|2|1|0|v1.4-test1|test" : L"0|2|1|0|v1.4-test1|test"); if (what == 8) RegWriteStr(L"launch.try_state", L"v1.4-test1|1|0|0|0,0,0,0|1,0,1,0"); }   /* and it had the arm "check" (tries.inc) */
    if (what != 1 && what != 2) return;
    LaunchAutoReportSet(what == 1); RegWriteStr(L"launch.report_time", L"2026-12-06 14:02"); RegWriteDword(L"launch.report_sent", what == 1);
}
