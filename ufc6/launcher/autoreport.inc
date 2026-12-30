// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* Reports that a test version sends by itself after a game, when the player said yes. Included by launch.c (it uses the parts of
   the other report). Nothing of this exists without the form's ids in brand.h, nor in a release.
     what is sent   AutoFill: six texts
     the sweep      AutoSweep: the last step, everything goes through it; what it takes out is written at SweepText
     the way out    AutoSend: the check behind the sweep (AutoLeaks), the copy for the player, then one try (AutoPost) */
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#include "logwords.inc"      /* LOG_WORDS: the engine's own words (logwords.py) */

enum { NAUTO = 6, AUTOFORMAT = 1, AUTOMAX = 30000, AUTOPERDAY = 20 };   /* AUTOMAX: characters in a field, counted as Windows and Google's sheets do (UTF-16) */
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
static int AutoAnswer(void) { DWORD d; return RegReadDword(L"launch.auto_report", &d) && d <= 1 ? (int)d : -1; }   /* -1 = not asked yet */
int LaunchAutoReportAsk(void) { return LaunchAutoReportThere() && AutoAnswer() < 0; }
int LaunchAutoReportOn(void)  { return LaunchAutoReportThere() && AutoAnswer() == 1; }

static void AutoInstall(wchar_t id[17], int make);
void LaunchAutoReportSet(int on)
{
    wchar_t id[17], log[MAX_PATH];
    if (!LaunchAutoReportThere()) return;
    RegWriteDword(L"launch.auto_report", on != 0);
    if (on) AutoInstall(id, 1); else RegWriteStr(L"launch.report_id", L"");      /* the number goes with the no; a later yes gets another one */
    if (!on || !LaunchRunning() || !RegReadStr(L"launch.last_log", log, MAX_PATH)) log[0] = 0;
    RegWriteStr(L"launch.report_due", log);                              /* a game that runs now is the first one, never one from before the yes */
}

/* ---------------------------------------------------------------- the sweep */
/* What stands in place of what is taken out. */
enum { SW_KEEP, SW_PATH, SW_LINK, SW_CODED, SW_MAIL, SW_ID, SW_ADDRESS, SW_ENV, SW_USER, SW_PC, SW_PLAYER, SW_WORD, SW_NOTHING, SW_LINE };
static const char *const SW_MARK[] = { "", "<path>", "<link>", "<coded>", "<mail>", "<id>", "<address>", "<env>", "<user>", "<pc>", "<player>", "<...>", "", "" };

typedef struct { wchar_t *t; int n; unsigned char kind, whole, digits, split; } SweepName;   /* t: folded. whole: only as a word of its own. split: has a space, - and the like */
typedef struct { SweepName *a; int n, cap; } SweepNames;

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
    /* Too short to be told from the log's own letters and numbers: one letter, a number under five digits, a value of the
       environment under four letters, a part of a name under three */
    if (!word || (ascii && k < (kind == SW_ENV ? 4 : part ? 3 : 2)) || (digits && k < 5)) { free(t); return; }
    for (int i = 0; i < s->n; i++) if (s->a[i].n == k && !memcmp(s->a[i].t, t, k * sizeof *t)) { free(t); return; }
    if (s->n == s->cap) {
        SweepName *a = (SweepName *)realloc(s->a, (s->cap * 2 + 32) * sizeof *a);
        if (!a) { free(t); return; }
        s->a = a; s->cap = s->cap * 2 + 32;
    }
    SweepName *e = &s->a[s->n++];
    e->t = t; e->n = k; e->kind = (unsigned char)kind; e->digits = (unsigned char)digits; e->split = (unsigned char)split;
    e->whole = (unsigned char)(digits || (ascii ? k < (kind == SW_ENV ? 6 : part ? 4 : 3) : k < 2));
}
static void SweepAdd(SweepNames *s, const wchar_t *text, int kind)
{
    const int n = (int)wcslen(text);
    SweepAddOne(s, text, n, kind, 0);
    if (kind == SW_ENV) return;
    for (int i = 0, from = 0; i <= n; i++) if (i == n || !(SwWord(text[i]) || !SwFold(text[i]))) {
        if (i > from && i - from < n) SweepAddOne(s, text + from, i - from, kind, 1);
        from = i + 1;
    }
}
static void SweepFree(SweepNames *s) { for (int i = 0; i < s->n; i++) free(s->a[i].t); free(s->a); ZeroMemory(s, sizeof *s); }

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
        if (s->whole && (a != i || e != j)) continue;
        if (!s->split && (SwOwn(w + a, e - a) || ((a != i || e != j) && SwNumber(w + a, e - a)))) continue;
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
    static const char *const ENDS[] = { ".dll", ".sys", ".cpp", ".h", ".inc" };
    int e = at, dot = -1, good = 0;
    while (e < to && (SwAscii(w[e]) || SwOneOf(w[e], "._-"))) { if (w[e] == L'.') dot = e; e++; }
    if (dot <= at || e - at > 40 || (e < to && SwWord(w[e]))) return 0;
    for (int i = 0; i < (int)(sizeof ENDS / sizeof ENDS[0]); i++) good |= (int)strlen(ENDS[i]) == e - dot && SwIs(f, dot, e, ENDS[i]);
    if (!good) return 0;
    int x = e;
    if (SwIs(f, e, to, "+0x")) { for (x = e + 3; x < to && SwHex(w[x]); x++) { } return x > e + 3 && x <= e + 19 ? x : e; }
    if (e < to && w[e] == L':') { for (x = e + 1; x < to && SwDigit(w[x]); x++) { } return x > e + 1 && x <= e + 7 ? x : e; }
    return e;
}
/* From here to the end of the line everything is a path (it may have spaces, so nobody can tell where it ends; only a path that began
   behind a " ends at the next one). Of its last name a program's file is kept. Returns where the text goes on. */
static int SweepPath(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int s, int to)
{
    int e = to, last = -1;
    if (s > from && w[s - 1] == L'"') for (e = s; e < to && w[e] != L'"'; e++) { }
    SweepMark(m, s, e, SW_PATH);
    for (int i = s; i < e; i++) if (w[i] == L'\\' || w[i] == L'/') last = i;
    const int end = last >= 0 ? SweepFileName(w, f, last + 1, e) : 0;
    if (end) { SweepMark(m, last + 1, end, SW_KEEP); SweepMark(m, end, e, SW_NOTHING); }
    return e;
}
static int SwRun(const wchar_t *w, int i, int from) { while (i > from && w[i - 1] != L' ' && w[i - 1] != L'"') i--; return i; }   /* where the run of letters without a space begins */

/* Paths, links and percent-coded text of one line. */
static void SweepPaths(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to)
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
            if (!SwIs(f, s, to, "http")) { i = SweepPath(w, f, m, from, s, to); continue; }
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
        const int e = SweepPath(w, f, m, from, s, to);
        i = e > i ? e : i + 1;
    }
}

/* Bytes that are letters, as a number of the memory's content shows them (8 letters of a name in one register), also two bytes a letter. */
static int SweepHexText(const wchar_t *w, int n)
{
    int letters = 0, half = -1;
    if (n & 1) { half = 0; }
    for (int i = 0; i < n; i++) {
        const int v = w[i] <= L'9' ? w[i] - L'0' : (w[i] | 32) - L'a' + 10;
        if (half < 0) { half = v; continue; }
        const int b = half * 16 + v; half = -1;
        if (!b) continue;
        if (b > 126 || !(isalnum(b) || strchr(" ._-@", b))) return 0;
        letters++;
    }
    return letters >= 4;
}
static int SwHexRun(const wchar_t *w, int i, int to, int n)              /* exactly n hex digits, and no letter or digit behind them */
{
    for (int k = 0; k < n; k++) if (i + k >= to || !SwHex(w[i + k])) return 0;
    return i + n >= to || !SwWord(w[i + n]);
}
/* Mail and network addresses, serial numbers and other numbers that belong to one PC, in one line. */
static void SweepIds(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to)
{
    static const char *const TELLS[] = { "serial", "guid", "uuid", "hwid", "machineid", "machine id", "device id", "deviceid", "mac addr", "macaddr", "hostname", "host name", "computer name",
                                         "computername", "user name", "user-name", "username", "ip addr", "ssid", "imei", "s/n", "password", "e-mail", "email" };
    for (int i = from; i < to; i++) if (i == from || !SwWord(w[i - 1])) for (int k = 0; k < (int)(sizeof TELLS / sizeof TELLS[0]); k++)
        if (SwIs(f, i, to, TELLS[k])) { SweepMark(m, from, to, SW_LINE); return; }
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
        for (same = 1; same < n && w[i + same] == w[i]; same++) { }       /* 0000000000000000 is nobody's number */
        if ((digits == n && n >= 13 && same < n) || (hex && !lead && digits < n && (n == 12 || n > 16)) || (hex && lead && n > 18) || (hex && n - lead >= 8 && SweepHexText(w + i + lead, n - lead))) {
            SweepMark(m, i, e, SW_ID); i = e - 1; continue; }
        int x = i, count = 0, nums = 0;                                  /* S6Z2-NF0W512345: capitals and digits, ten or more */
        for (; x < to && !m[x] && ((w[x] >= L'A' && w[x] <= L'Z') || SwDigit(w[x]) || (w[x] == L'-' && x + 1 < to && SwAscii(w[x + 1]))); x++) { count += w[x] != L'-'; nums += SwDigit(w[x]) != 0; }
        if (count >= 10 && nums >= 3 && count - nums >= 2 && (x >= to || !SwWord(w[x])) && !SwOwn(w + i, x - i)) SweepMark(m, i, x, SW_ID);
        i = (x > e ? x : e) - 1;
    }
}

/* Whether a word of a log may be sent: a number, one of the engine's own words, or one of these with a number. */
static int SweepWordGood(const wchar_t *w, int n)
{
    if (n == 1) return SwAscii(w[0]);
    if (SwNumber(w, n)) return n <= 18;
    if (SwOwn(w, n)) return 1;
    int low = 1, digits = 0, parts = 0;
    for (int i = 0; i < n; i++) { if (!SwAscii(w[i])) return 0; low &= SwDigit(w[i]) || (w[i] >= L'a' && w[i] <= L'f'); digits += SwDigit(w[i]) != 0; }
    if (low && n >= 5 && n <= 16) {                                      /* an address or a shader's number, also ffffffff */
        for (parts = 1; parts < n && w[parts] == w[0]; parts++) { }
        if (digits || parts == n) return 1;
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
   lines, an error's text. cut = what of it goes: NULL = the whole line, else all between the first and the last of these letters. */
static const struct { const char *start, *cut; } SWEEP_OUTSIDE[] = {
    { "MsgDialog user message", NULL }, { "[Vulkan][", NULL }, { "DLSSG [SL INFO]", NULL }, { "ModLog: ", NULL },
    { "AudioDiag: ", "''" }, { "pad: gamepad ", "()" }, { "NpEntitlementAccessGetAddcontEntitlementInfo: ", "''" },
    { "Input mapping ignored: ", "::" }, { "Controller mapping ignored", "::" }, { "text keyboard: ", NULL } };
static const char NID_LINE[] = "Unresolved import stub called: ";       /* and a console function's coded name, 11 letters: the same on every PC */

/* One line of a log: every word that is not the engine's own goes. Returns 0 when the line is not the engine's: more of its words went
   than stayed, or four and more than a fifth of them (somebody's sentence), or it is memory in hex. */
static int SweepLogLine(const wchar_t *w, const wchar_t *f, unsigned char *m, int from, int to)
{
    int known = 0, unknown = 0, bytes = 0, last = -1, blank = 1, nid = -1;
    for (int k = 0; k < (int)(sizeof SWEEP_OUTSIDE / sizeof SWEEP_OUTSIDE[0]); k++) if (SwStarts(w, from, to, SWEEP_OUTSIDE[k].start)) {
        const char *cut = SWEEP_OUTSIDE[k].cut; int a = from, e = to;
        if (!cut) return 0;
        while (a < to && w[a] != (wchar_t)cut[0]) a++;
        while (e > a + 1 && w[e - 1] != (wchar_t)cut[1]) e--;
        if (a < to && cut[0] == ':') e = to + 1;                         /* all of the rest */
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
        if (m[i]) { if (m[i] != SW_PATH && m[i] != SW_NOTHING && (i == from || m[i - 1] != m[i])) unknown++; last = -1; i++; continue; }
        if (!SwWord(w[i])) { if (w[i] > 126) m[i] = SW_WORD; i++; continue; }
        int e = i;
        const int file = SweepFileName(w, f, i, to);
        if (file) { for (e = i; e < file && !m[e]; e++) { } if (e == file) { known++; last = -1; i = file; continue; } }
        for (e = i; e < to && SwWord(w[e]) && !m[e]; e++) { }
        bytes = e - i == 2 && SwHex(w[i]) && SwHex(w[i + 1]) ? bytes + 1 : 0;
        if (bytes >= 8) return 0;
        if (SweepWordGood(w + i, e - i)) { known += SwOwn(w + i, e - i); last = -1; }
        else {
            unknown++;
            if (last >= 0 && i - last <= 3) SweepMark(m, last, i, SW_WORD);      /* "<...>" once for several in a row */
            SweepMark(m, i, e, SW_WORD); last = e;
        }
        i = e;
    }
    return blank || (known && known >= unknown && (unknown < 4 || unknown * 5 <= known));
}

/* THE SWEEP of one text (UTF-8), in place. log: 0 = a text that the launcher put together, 1 = a part of the game's log, the count of
   the lines left out goes in front, 2 = the same, behind. What may not leave the PC and what happens to it, in this order:
     a path (C:\, C:/, \\server, \\?\, \Device, /home, a folder in front of a \, file://)  from there to the end of the line: <path>;
                                             only the last name stays, and only of a program's file (.dll .sys .cpp .h .inc)
     a link                                  <link>
     text in percent code (%20)              the whole run <coded>, with a coded \ / or : to the end of the line
     a line that speaks of a serial number, a user name, a MAC address and the like      the whole line goes
     mail, IP and MAC addresses              <mail>, <address>
     GUIDs, account numbers, serial numbers, very long numbers, letters written as hex   <id>
     user, PC and player name, what environment variables hold      the whole word that has it, in any case, with or without accents:
                                             <user> <pc> <player> <env>. The engine's own words stay (a player called "Cache")
     in a log: the text in lines that quote one from outside (SWEEP_OUTSIDE: the game's messages, names of sound devices and controllers)
     in a log: every word that is not in the engine's source code (LOG_WORDS)            <...>
     in a log: a line with more such words than others, somebody's sentence, memory in hex   the whole line goes
   So after it no text has a \, and a log has only the engine's words, numbers and these marks. */
static void SweepText(Buf *b, const SweepNames *names, int log)
{
    int len = 0, gone = 0; wchar_t *w = SweepWide(b, &len);
    wchar_t *f = (wchar_t *)malloc(((size_t)len + 1) * sizeof *f); unsigned char *m = (unsigned char *)calloc(1, (size_t)len + 2);
    Buf o = { 0 }; char u[8], note[80];
    free(b->p); ZeroMemory(b, sizeof *b);                                /* without memory nothing is left, not the raw text */
    if (!w || !f || !m) { free(w); free(f); free(m); return; }
    for (int i = 0; i < len; i++) f[i] = SwFold(w[i]);
    for (int from = 0, to; from < len; from = to + 1) {
        for (to = from; to < len && w[to] != L'\n'; to++) { }
        SweepPaths(w, f, m, from, to);
        SweepIds(w, f, m, from, to);
    }
    for (int i = 0; i < names->n; i++) SweepFind(w, f, m, len, &names->a[i]);
    for (int from = 0, to; from < len; from = to + 1) {
        for (to = from; to < len && w[to] != L'\n'; to++) { }
        if (m[from] == SW_LINE || (log && !SweepLogLine(w, f, m, from, to))) { SweepMark(m, from, to + (to < len), SW_LINE); gone++; }
    }
    sprintf(note, "launcher: %d lines left out, not the engine's own words\n", gone);
    if (log == 1 && gone) BufAdd(&o, note, strlen(note));
    for (int i = 0; i < len; i++) {
        if (m[i]) { if (w[i] == L'\n' && m[i] != SW_LINE) BufAdd(&o, "\n", 1); else if (!i || m[i] != m[i - 1]) BufAdd(&o, SW_MARK[m[i]], strlen(SW_MARK[m[i]])); continue; }
        const int two = w[i] >= 0xD800 && w[i] <= 0xDBFF && i + 1 < len && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF;
        const int k = !two && w[i] >= 0xD800 && w[i] <= 0xDFFF ? 0 : WideCharToMultiByte(CP_UTF8, 0, w + i, 1 + two, u, sizeof u, NULL, NULL);
        if (k > 0) BufAdd(&o, u, (size_t)k); else BufAdd(&o, "?", 1);
        i += two;
    }
    if (log == 2 && gone) { if (o.n && o.p[o.n - 1] != '\n') BufAdd(&o, "\n", 1); BufAdd(&o, note, strlen(note)); }
    while (o.n && (o.p[o.n - 1] == '\n' || o.p[o.n - 1] == ' ')) o.p[--o.n] = 0;
    free(w); free(f); free(m);
    *b = o;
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

/* What is sent. log: the play log, or a start and an end of it (ReadTrimmed). In English, whatever the launcher's language is. */
static void AutoFill(AutoReport *r, const AutoJob *j, const Buf *log)
{
    wchar_t game[96], cpu[128], winv[96], gpu[192], sum[220], ran[32] = L"unknown", code[32] = L"unknown", w[800];
    const char *p = log->p ? log->p : "", *end = p + log->n; int n;
    UiLangReport(1);
    ReportGame(&j->cfg, game);
    if (j->ran >= 0) { _snwprintf(ran, 32, L"%.0f s", j->ran); ran[31] = 0; }
    if (j->s.exitKnown) { _snwprintf(code, 32, L"0x%08lX", j->s.exitCode); code[31] = 0; }
    BufF(&r->f[0], L"format=%d | launcher=%s | game=%s | ran=%s | exit=%s | install=%s | language=%s", AUTOFORMAT, g_ownVer, game, ran, code, j->id, j->lang);

    ReportPc(&r->f[1], j->v, &j->cfg, cpu, winv, gpu);

    LaunchFormatSummaryRan(j->v, j->s.upMode, sum, 220);
    const wchar_t *cheats = wcsstr(j->extra, L"Cheats on: ");
    BufF(&r->f[2], L"Summary:  %s\r\n%s", sum, cheats ? cheats : L"");
    ReportSettings(&r->f[2], j->v, j->s.upMode);
    UiLangReport(0);

    static const char NOLINES[] = "(no measuring lines in this log)";
    Measure *m = (Measure *)malloc(sizeof *m); char *lines = (char *)malloc(MTEXT);
    if (m && lines && MeasureFind(p, log->n, m)) BufAdd(&r->f[3], lines, (size_t)MeasureText(m, NML, 1, lines));
    else BufAdd(&r->f[3], NOLINES, sizeof NOLINES - 1);
    free(m); free(lines);
    char hitch[NHITCH][HITCHLINE + 1]; int counted[2]; n = LaunchWorstHitches(p, hitch, counted);
    if (HitchText(hitch, n, counted, w, 800)) BufF(&r->f[3], L"\n\n%s", w);

    size_t k = log->n < 200000 ? log->n : 200000;                        /* more than enough for AUTOMAX letters; a line that is cut here goes */
    while (k < log->n && k > 0 && p[k - 1] != '\n') k--;
    BufAdd(&r->f[4], p, k);
    const char *l = log->n > 400000 ? end - 400000 : p;
    if (l > p) { const char *nl = (const char *)memchr(l, '\n', (size_t)(end - l)); l = nl ? nl + 1 : end; }   /* never from the middle of a line: half a path is not seen as one */
    for (const char *next; l < end; l = next) { next = LogNextLine(l, end, &n); if (!LogLineIdle(l, n)) { BufAdd(&r->f[5], l, (size_t)n); BufAdd(&r->f[5], "\n", 1); } }
}

/* The last step before the texts are sent. Nothing is added behind it. */
static void AutoSweep(AutoReport *r, const SweepNames *names)
{
    for (int i = 0; i < NAUTO; i++) {
        SweepText(&r->f[i], names, i < 3 ? 0 : i == 4 ? 1 : 2);
        AutoCap(&r->f[i], AUTOMAX, i == 5);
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

/* The check behind the sweep, on what would really be sent: when anything is left that must not leave the PC, nothing is sent.
   0 = clean, 1 = a path or percent code, 2 = an address, 3 = a name or a value of the environment, 4 = the body is broken. */
static int AutoLeaks(const Buf *body, const AutoForm *form, const SweepNames *names)
{
    int bad = 0;
    for (int i = 0; i < NAUTO && !bad; i++) {
        Buf t = { 0 }; int len = 0;
        if (!body->p || !AutoDecode(body->p, form, i, &t)) { free(t.p); return 4; }
        wchar_t *w = SweepWide(&t, &len), *f = w ? (wchar_t *)malloc(((size_t)len + 1) * sizeof *f) : NULL; unsigned char *m = (unsigned char *)calloc(1, (size_t)len + 2);
        if (!w || !f || !m) bad = 4;
        for (int k = 0; !bad && k < len; k++) {
            f[k] = SwFold(w[k]);
            if (w[k] == L'\\' || (w[k] == L':' && w[k + 1] == L'/') || (w[k] == L'%' && SwHex(w[k + 1]) && SwHex(w[k + 2]))) bad = 1;
            if (w[k] == L'@' && k && w[k - 1] > L' ' && w[k + 1] > L' ') bad = 2;
        }
        for (int k = 0; !bad && k < names->n; k++) SweepFind(w, f, m, len, &names->a[k]);
        for (int k = 0; !bad && k < len; k++) if (m[k]) bad = 3;
        free(w); free(f); free(m); free(t.p);
    }
    return bad;
}

/* ---------------------------------------------------------------- sending */
static const char AUTO_HEAD[] = "Womack Launcher: the last report that it sent, or tried to send, by itself. These six texts are all of it, letter by letter.\r\n";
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

/* One POST. The work is done by a thread of its own, because each of WinHTTP's steps has its own time limit and nothing limits all of
   them together: after AUTOTIME the request is closed, which ends the step it is in, and it counts as failed. */
enum { AUTOCONNECT = 10000, AUTOTIME = 20000 };
typedef struct { wchar_t host[80], path[200]; INTERNET_PORT port; int secure; char *body; DWORD n; HINTERNET volatile h[3]; volatile LONG status, refs; } AutoCall;
static void AutoCallEnd(AutoCall *c) { if (!InterlockedDecrement(&c->refs)) { free(c->body); free(c); } }
static void AutoCallClose(AutoCall *c) { for (int i = 2; i >= 0; i--) { HINTERNET h = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&c->h[i], NULL); if (h) WinHttpCloseHandle(h); } }

static DWORD WINAPI AutoCallWork(void *arg)
{
    AutoCall *c = (AutoCall *)arg; HINTERNET ses, con, req; DWORD code = 0, size = sizeof code;
    /* no cookies, no other address to go on to (a form that wants a sign-in answers with one: that is a failure), and Windows' own name and password for nobody */
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    c->h[0] = ses = WinHttpOpen(L"UFC6-Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) c->h[0] = ses = WinHttpOpen(L"UFC6-Launcher", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (ses && WinHttpSetTimeouts(ses, AUTOCONNECT, AUTOCONNECT, AUTOTIME, AUTOTIME) && (c->h[1] = con = WinHttpConnect(ses, c->host, c->port, 0)) != NULL &&
        (c->h[2] = req = WinHttpOpenRequest(con, L"POST", c->path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, c->secure ? WINHTTP_FLAG_SECURE : 0)) != NULL &&
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) &&
        WinHttpSendRequest(req, L"Content-Type: application/x-www-form-urlencoded; charset=utf-8", (DWORD)-1, c->body, c->n, c->n, 0) && WinHttpReceiveResponse(req, NULL) &&
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX))
        InterlockedExchange(&c->status, (LONG)code);
    AutoCallClose(c);
    AutoCallEnd(c);
    return 0;
}
static int AutoCallRun(const wchar_t *host, INTERNET_PORT port, int secure, const wchar_t *path, const Buf *body)   /* the answer's number, 200 = taken, 0 = none */
{
    AutoCall *c = (AutoCall *)calloc(1, sizeof *c); int status = 0;
    if (!c) return 0;
    lstrcpynW(c->host, host, 80); lstrcpynW(c->path, path, 200); c->port = port; c->secure = secure; c->n = (DWORD)body->n; c->refs = 2;
    c->body = (char *)malloc(body->n + 1);
    if (c->body) memcpy(c->body, body->p, body->n);
    HANDLE th = c->body ? CreateThread(NULL, 0, AutoCallWork, c, 0, NULL) : NULL;
    if (th) {
        if (WaitForSingleObject(th, AUTOTIME) == WAIT_OBJECT_0) status = (int)c->status;
        CloseHandle(th);
    } else AutoCallEnd(c);
    AutoCallClose(c);
    AutoCallEnd(c);
    return status;
}
static int g_autoNever;                                                  /* 1 = this is the self-test: whatever goes wrong in it, nothing reaches the real form */
static int AutoPost(const Buf *body, const AutoForm *form)
{
    wchar_t path[200];
    if (g_autoNever) return 0;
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

/* One report, from the log to the answer. 1 = sent, 0 = could not be sent, -1 = not tried (switched off, twenty today). */
static int AutoSend(const AutoJob *j)
{
    AutoReport r; SweepNames names = { 0 }; Buf log = { 0 }, body = { 0 }; wchar_t now[32], due[MAX_PATH]; DWORD day, was = 0, count = 0; int status = 0;
    AutoNow(now, &day);
    if (!RegReadDword(L"launch.report_day", &was) || was != day || !RegReadDword(L"launch.report_count", &count)) count = 0;
    if (!LaunchAutoReportOn() || count >= AUTOPERDAY) return -1;
    ZeroMemory(&r, sizeof r);
    ReadTrimmed(j->s.logFile, &log, 2u << 20, 20u << 20);
    AutoFill(&r, j, &log);
    free(log.p);
    SweepThisPc(&names, j->cfg.userName);
    AutoSweep(&r, &names);
    AutoBody(&r, g_autoForm, &body);
    AutoFree(&r);
    const int clean = !AutoLeaks(&body, g_autoForm, &names) && AutoCopy(&j->cfg, &body, g_autoForm);   /* the copy comes first: no copy, no report */
    SweepFree(&names);
    if (!LaunchAutoReportOn()) { free(body.p); return -1; }              /* switched off in the meantime */
    if (RegReadStr(L"launch.report_due", due, MAX_PATH) && !wcscmp(due, j->s.logFile)) RegWriteStr(L"launch.report_due", L"");   /* one try */
    RegWriteDword(L"launch.report_day", day); RegWriteDword(L"launch.report_count", count + 1);
    RegWriteStr(L"launch.report_time", now); RegWriteDword(L"launch.report_sent", 0);   /* until the answer is there (the launcher may be closed before) */
    if (clean) status = g_autoPost(&body, g_autoForm);
    free(body.p);
    if (status == 200) RegWriteDword(L"launch.report_sent", 1);
    return status == 200;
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
static double AutoRan(const LaunchSession *s)
{
    FILETIME a, e, k, u; WIN32_FILE_ATTRIBUTE_DATA fa; ULARGE_INTEGER x, y;
    if (g_game && GetProcessTimes(g_game, &a, &e, &k, &u)) { }
    else if (GetFileAttributesExW(s->logFile, GetFileExInfoStandard, &fa)) { a = fa.ftCreationTime; e = fa.ftLastWriteTime; }
    else return -1;
    x.LowPart = a.dwLowDateTime; x.HighPart = a.dwHighDateTime; y.LowPart = e.dwLowDateTime; y.HighPart = e.dwHighDateTime;
    return y.QuadPart > x.QuadPart ? (double)(y.QuadPart - x.QuadPart) / 1e7 : -1;
}

void LaunchAutoReport(const int *v, const LaunchConfig *cfg, const wchar_t *extra, const LaunchSession *s, HWND tell, UINT msg)
{
    wchar_t due[MAX_PATH];
    if (!LaunchAutoReportOn() || LaunchRunning() || !s->logFile[0] || !RegReadStr(L"launch.report_due", due, MAX_PATH) || wcscmp(due, s->logFile)) return;
    AutoJob *j = (AutoJob *)calloc(1, sizeof *j);
    if (!j) return;
    memcpy(j->v, g_game ? g_playV : v, sizeof j->v); j->cfg = *cfg; j->s = *s;   /* the settings of that start, not what was changed since */
    lstrcpynW(j->extra, extra, 2048); lstrcpynW(j->lang, UiLangCode(UiLangGet()), 16);
    AutoInstall(j->id, 1);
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

/* --send-test: one report of made-up lines, as long as a real one can be, to the real form. Nothing in it is from this PC.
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
    AutoSweep(&r, &none); AutoBody(&r, g_autoForm, &body); AutoFree(&r);
    const int bad = AutoLeaks(&body, g_autoForm, &none);
    if (!bad) status = g_autoPost(&body, g_autoForm);
    free(body.p);
    return bad ? 5 : status == 200 ? 0 : status ? status : 6;
}

/* For the tests of the screen and the pictures of the pages: a form with made-up ids, settings of its own in the registry, and nothing is
   ever sent. 0 = as always; 1 = the player said yes and the last report was sent; 2 = no, and the last one was not; 3 = not asked yet;
   4 = as 3 in a release; 5 = as 3 without a form. */
static const AutoForm AUTO_MADE = { "1FAIpQLSc-made-up_form-for-tests-0123456789", { "1000001", "1000002", "1000003", "1000004", "1000005", "1000006" } };
static const AutoForm AUTO_NONE = { "", { "", "", "", "", "", "" } };
static int AutoPostNothing(const Buf *body, const AutoForm *form) { (void)body; (void)form; return 0; }
void LaunchAutoReportTest(int what)
{
    g_autoForm = !what ? &AUTO_FORM : what == 5 ? &AUTO_NONE : &AUTO_MADE; g_autoPost = what ? AutoPostNothing : AutoPost;
    g_ownVer = !what ? BRAND_VERSION : what == 4 ? L"v1.4" : L"v1.4-test1";
    g_testKey = 1; RegDeleteKeyW(HKEY_CURRENT_USER, Key()); g_testKey = what != 0;
    if (what != 1 && what != 2) return;
    LaunchAutoReportSet(what == 1); RegWriteStr(L"launch.report_time", L"2026-12-06 14:02"); RegWriteDword(L"launch.report_sent", what == 1);
}
