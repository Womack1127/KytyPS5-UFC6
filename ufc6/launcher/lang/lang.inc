// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The one place that decides which text is shown for an English one: see lang.h. Included by core.c, so that the build
   commands need no other file. The tables (<code>.inc, texts.inc) are made by lang.py from the text files and hold
   plain ASCII with \x escapes: no compiler's idea of a source file's characters can change them. */
typedef struct { const wchar_t *en, *to; } LangText;       /* sorted by en, as wcscmp sorts */
typedef struct {
    const wchar_t *code, *name, *font;
    unsigned windows;                                      /* Windows' number of the language, without the country (PRIMARYLANGID) */
    const LangText *text; int count;
    /* for the self-test: a text whose translation has many letters of its own, that translation as numbers, and "Settings" */
    const wchar_t *sample; const unsigned short *codes, *settings;
} LangDef;

#include "texts.inc"         /* LANG_TEXTS: every translatable English text; LANG_KEPT: what stays English on screen */
#include "languages.inc"     /* the texts of each language */
static const LangDef LANGS[] = {
    { L"en", L"English", L"", 0x09, NULL, 0, NULL, NULL, NULL },
#define LANG_LIST
#include "languages.inc"     /* and what each language is called */
#undef LANG_LIST
};
#define NLANGS   ((int)(sizeof LANGS / sizeof LANGS[0]))
#define NTEXTS   ((int)(sizeof LANG_TEXTS / sizeof LANG_TEXTS[0]))
#define NKEPT    ((int)(sizeof LANG_KEPT / sizeof LANG_KEPT[0]))

static volatile LONG g_uiLang = UILANG_EN;
static volatile LONG g_uiLangReport[4];                    /* the threads that write a report just now: they get English */
static int LangReports(void) { const LONG me = (LONG)GetCurrentThreadId(); for (int i = 0; i < 4; i++) if (g_uiLangReport[i] == me) return 1; return 0; }

static const wchar_t *LangFind(const LangText *t, int n, const wchar_t *en)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = wcscmp(en, t[mid].en);
        if (!c) return t[mid].to;
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}

static const wchar_t *LangEntry(const wchar_t *en)       /* the same text in LANG_TEXTS, NULL = not there */
{
    int lo = 0, hi = NTEXTS - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = wcscmp(en, LANG_TEXTS[mid]);
        if (!c) return LANG_TEXTS[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}
int UiLangHasText(const wchar_t *en) { return LangEntry(en) != NULL; }

const wchar_t *UiLangKept(int i) { return i >= 0 && i < NKEPT ? LANG_KEPT[i] : NULL; }

/* The next printf placeholder in s, or NULL. *n = its length. "%%" is one, too. A % that starts none ("0-200%)") is text. */
static const wchar_t *LangHole(const wchar_t *s, int *n)
{
    for (; (s = wcschr(s, L'%')) != NULL; s++) {
        const wchar_t *p = s + 1;
        if (*p == L'%') { *n = 2; return s; }
        while (*p && wcschr(L"-+ #0", *p)) p++;
        while ((*p >= L'0' && *p <= L'9') || *p == L'.' || *p == L'*') p++;
        while (*p && wcschr(L"hlLqjzt", *p)) p++;
        if (*p && wcschr(L"diouxXeEfgGcCsSp", *p)) { *n = (int)(p - s) + 1; return s; }
    }
    return NULL;
}

/* A translation must have the English text's placeholders, all of them, in the same order. */
static int LangHolesMatch(const wchar_t *en, const wchar_t *to)
{
    if (!wcschr(en, L'%')) return !wcschr(to, L'%');       /* it may be used as a format: no % may appear in it */
    const wchar_t *a = en, *b = to; int na = 0, nb = 0, any = 0;
    for (;; a += na, b += nb, any = 1) {
        a = LangHole(a, &na); b = LangHole(b, &nb);
        if (!a && !any) return 1;                          /* the English one is no format ("0-200%"): % is free */
        if (!a || !b) return !a && !b;
        if (na != nb || wcsncmp(a, b, na)) return 0;
    }
}

static int LangShows(const wchar_t *s)                     /* it has something to see */
{
    for (; *s; s++) if (!iswspace(*s) && *s != 0xA0 && *s != 0x3164 && *s != 0xFEFF && !(*s >= 0x2000 && *s <= 0x200F) && *s != 0x3000) return 1;
    return 0;
}

/* ---- the test language: every letter with a mark on it, in \xAB and \xBB, and about 40 % longer. A letter without
   its mark on screen did not come through Tr(). */
static wchar_t LangMarked(wchar_t c)
{
    /* only letters that Windows' fonts have had for ever (WGL4) */
    static const wchar_t LOW[26] = { 0xE1, 0x3B2, 0xE7, 0x111, 0xE9, 0x192, 0x11D, 0x125, 0xED, 0x135, 0x137, 0x142, 0x43C, 0xF1, 0xF6, 0xFE, 0x11F, 0x159, 0x161, 0x163, 0xFC, 0x3BD, 0x175, 0x445, 0xFD, 0x17E };
    static const wchar_t UP[26] = { 0xC1, 0x392, 0xC7, 0x110, 0xC9, 0x20A3, 0x11C, 0x124, 0xCD, 0x134, 0x136, 0x141, 0x39C, 0xD1, 0xD6, 0xDE, 0xD8, 0x158, 0x160, 0x162, 0xDC, 0x221A, 0x174, 0x3A7, 0xDD, 0x17D };
    return c >= L'a' && c <= L'z' ? LOW[c - L'a'] : c >= L'A' && c <= L'Z' ? UP[c - L'A'] : c;
}

typedef struct LangMade { struct LangMade *next; const wchar_t *en; wchar_t to[1]; } LangMade;
static const wchar_t *LangTest(const wchar_t *en)
{
    static LangMade *volatile made[1024];
    unsigned h = 0; int n = (int)wcslen(en), k = 0, words = (n * 2 + 4) / 5, hole = 0;
    for (const wchar_t *p = en; *p; p++) h = h * 31 + *p;
    LangMade *volatile *slot = &made[h & 1023];
    for (LangMade *m = *slot; m; m = m->next) if (!wcscmp(m->en, en)) return m->to;
    const wchar_t *own = LangEntry(en);
    if (!own) return en;                                   /* no translator ever sees this text: it stays unmarked and is found */
    LangMade *m = (LangMade *)malloc(sizeof *m + (2 * (size_t)n + 16) * sizeof(wchar_t));
    if (!m) return en;
    int lead = 0, tail = n;                                /* spaces and line breaks at the ends stay at the ends */
    while (en[lead] == L' ' || en[lead] == L'\n') lead++;
    while (tail > lead && (en[tail - 1] == L' ' || en[tail - 1] == L'\n')) tail--;
    for (int i = 0; i < lead; i++) m->to[k++] = en[i];
    m->to[k++] = 0xAB;
    const wchar_t *next = LangHole(en, &hole);
    for (int i = lead; i < tail; i++) {
        if (next && en + i == next) {                      /* a placeholder is copied as it is */
            for (int j = 0; j < hole; j++) m->to[k++] = en[i + j];
            i += hole - 1; next = LangHole(en + i + 1, &hole);
        } else m->to[k++] = LangMarked(en[i]);
    }
    for (int i = 0; i < words; i++) m->to[k++] = i % 6 ? 0xF8 : L' ';
    m->to[k++] = 0xBB;
    for (int i = tail; i < n; i++) m->to[k++] = en[i];
    m->to[k] = 0; m->en = own;                             /* not en: the caller's text may be gone later */
    for (;;) {
        LangMade *head = *slot; m->next = head;
        if (InterlockedCompareExchangePointer((PVOID volatile *)slot, m, head) == head) return m->to;
    }
}

const wchar_t *Tr(const wchar_t *en)
{
    const int lang = (int)g_uiLang;
    if (lang == UILANG_EN || !en || !en[0] || LangReports()) return en;
    if (lang == UILANG_TEST) return LangTest(en);
    if (lang == UILANG_SAME) return wcschr(en, L'%') ? en : L"\xAB\xBB";
    const wchar_t *to = LangFind(LANGS[lang].text, LANGS[lang].count, en);
    return to && to[0] ? to : en;
}

int UiLangCount(void) { return NLANGS; }
int UiLangGet(void) { return (int)g_uiLang; }
void UiLangSet(int lang) { InterlockedExchange(&g_uiLang, lang == UILANG_TEST || lang == UILANG_SAME || (lang >= 0 && lang < NLANGS) ? lang : UILANG_EN); }
void UiLangReport(int on)                                  /* two at a time at most: the player's button and the report that goes by itself */
{
    const LONG me = (LONG)GetCurrentThreadId();
    if (on && LangReports()) return;
    for (int i = 0; i < 4; i++) if (InterlockedCompareExchange(&g_uiLangReport[i], on ? me : 0, on ? 0 : me) == (on ? 0 : me)) return;
}
const wchar_t *UiLangName(int lang) { return lang >= 0 && lang < NLANGS ? LANGS[lang].name : L"(test)"; }
const wchar_t *UiLangCode(int lang) { return lang >= 0 && lang < NLANGS ? LANGS[lang].code : L"test"; }
const wchar_t *UiLangFont(int lang) { return lang >= 0 && lang < NLANGS ? LANGS[lang].font : L""; }
int UiLangTexts(int lang) { return lang > 0 && lang < NLANGS ? LANGS[lang].count : NTEXTS; }

int UiLangByCode(const wchar_t *code)
{
    for (int i = 0; i < NLANGS; i++) if (!_wcsicmp(LANGS[i].code, code)) return i;
    return !wcscmp(code, L"test") ? UILANG_TEST : UILANG_UNKNOWN;
}

/* By the language alone: Spanish of any country gets our Spanish, Portuguese of Portugal our Brazilian Portuguese. */
int UiLangByWindowsId(unsigned langid)
{
    for (int i = 1; i < NLANGS; i++) if (LANGS[i].windows == (langid & 0x3FF)) return i;
    return UILANG_EN;
}
int UiLangOfWindows(void) { return UiLangByWindowsId(GetUserDefaultUILanguage()); }

const unsigned short *UiLangSettings(int lang) { return lang > 0 && lang < NLANGS && LANGS[lang].settings[0] ? LANGS[lang].settings : NULL; }

int UiLangSelfTest(void)
{
    const int was = UiLangGet();
    int bad = 0;
    /* the English list is sorted: Tr() finds everything in it */
    for (int i = 0; i + 1 < NTEXTS && !bad; i++) if (wcscmp(LANG_TEXTS[i], LANG_TEXTS[i + 1]) >= 0) bad = 9200;
    /* English is the English in the source: the very same text, not a copy */
    UiLangSet(UILANG_EN);
    for (int i = 0; i < NTEXTS && !bad; i++) if (Tr(LANG_TEXTS[i]) != LANG_TEXTS[i]) bad = 9201;
    for (int l = 1; l < NLANGS && !bad; l++) {
        const LangDef *d = &LANGS[l];
        UiLangSet(l);
        for (int i = 0; i < d->count && !bad; i++) {
            const LangText *t = &d->text[i];
            if (i && wcscmp(d->text[i - 1].en, t->en) >= 0) bad = 9202;
            else if (!t->to || !LangShows(t->to)) bad = 9203;                  /* never an empty text, nor one of spaces */
            else if (!LangHolesMatch(t->en, t->to)) bad = 9204;                /* the placeholders */
            else if (wcslen(t->to) > 2 * wcslen(t->en) + 40) bad = 9205;       /* the launcher's buffers are made for that */
            else if (wcscmp(Tr(t->en), t->to)) bad = 9206;
        }
        if (!bad && d->sample) {                                               /* letter by letter, as numbers */
            const wchar_t *s = Tr(d->sample); int k = 0;
            while (d->codes[k] && (unsigned)s[k] == d->codes[k]) k++;
            if (d->codes[k] || s[k]) bad = 9207;
        }
        if (!bad && (UiLangByCode(d->code) != l || UiLangByWindowsId(0x400 | d->windows) != l)) bad = 9208;
        if (!bad && wcscmp(Tr(L"No such text %d"), L"No such text %d")) bad = 9209;   /* a missing one shows the English */
    }
    /* The languages' own names as numbers, typed by hand here and not made by lang.py */
    {
        static const struct { const wchar_t *code; unsigned short name[20]; } HAND[] = {
            { L"ru",    { 0x420, 0x443, 0x441, 0x441, 0x43A, 0x438, 0x439, 0 } },
            { L"ko",    { 0xD55C, 0xAD6D, 0xC5B4, 0 } },
            { L"tr",    { 0x54, 0xFC, 0x72, 0x6B, 0xE7, 0x65, 0 } },
            { L"es",    { 0x45, 0x73, 0x70, 0x61, 0xF1, 0x6F, 0x6C, 0 } },
            { L"pt-BR", { 0x50, 0x6F, 0x72, 0x74, 0x75, 0x67, 0x75, 0xEA, 0x73, 0x20, 0x28, 0x42, 0x72, 0x61, 0x73, 0x69, 0x6C, 0x29, 0 } } };
        for (int i = 0; i < (int)(sizeof HAND / sizeof HAND[0]) && !bad; i++) {
            const wchar_t *s = UiLangName(UiLangByCode(HAND[i].code)); int k = 0;
            while (HAND[i].name[k] && (unsigned)s[k] == HAND[i].name[k]) k++;
            if (HAND[i].name[k] || s[k]) bad = 9210;
        }
    }
    /* English while a report is written, on that thread */
    if (!bad) {
        UiLangSet(UILANG_TEST);
        if (!wcscmp(Tr(L"Settings"), L"Settings")) bad = 9211;
        UiLangReport(1); if (wcscmp(Tr(L"Settings"), L"Settings")) bad = 9211;
        UiLangReport(0); if (!wcscmp(Tr(L"Settings"), L"Settings")) bad = 9211;
        for (int i = 0; i < NTEXTS && !bad; i++) {
            const wchar_t *t = Tr(LANG_TEXTS[i]);
            size_t en = wcslen(LANG_TEXTS[i]), n = wcslen(t);
            if (!wcschr(t, 0xAB) || !wcschr(t, 0xBB) || n < en + en / 3 || !LangHolesMatch(LANG_TEXTS[i], t)) bad = 9212;
        }
    }
    /* the check itself */
    if (!bad && (!LangHolesMatch(L"%d of %s", L"%d / %s") || LangHolesMatch(L"%d of %s", L"%s / %d") || LangHolesMatch(L"%d", L"x") ||
                 LangHolesMatch(L"x", L"%d") || LangHolesMatch(L"x", L"5 %") || !LangHolesMatch(L"(0-200%).", L"(0-200% d)") ||
                 LangHolesMatch(L"%ld%%", L"%ld%") || LangHolesMatch(L"%.6s", L"%s"))) bad = 9213;
    if (!bad && (UiLangByCode(L"xx") != UILANG_UNKNOWN || UiLangByWindowsId(0x0409) != UILANG_EN || UiLangByWindowsId(0x0407) != UILANG_EN)) bad = 9214;
    UiLangSet(was);
    return bad;
}
