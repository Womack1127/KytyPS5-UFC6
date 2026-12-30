// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* "Tries": a test version switches a speed-up of the engine on in some games by itself, and the report that it sends by itself
   (autoreport.inc) says in which. Included by launch.c. Only while the player lets it send reports, and only in a test version:
   in a release nothing of this happens and nothing is stored.
     which arm a game gets     TryPick, TryNext: the tables TRIES and TRY_PLAN
     what a game says of it    TryEnding (how it ended), TryCheck (what the check mode found), TryMove: the only place where the state changes
     what the player and we read      TrySummary (the report's first field), TryReportLine (the report that a player makes), LaunchSession.tryOff (the page) */

/* The engine's four switches, and the arms of the one try there is, "draw": the engine's draw template. */
static const wchar_t *const TRY_ENV[] = { L"KYTY_DESCRIPTOR_BUFFER", L"KYTY_DEBUG_DESCRIPTOR_BUFFER", L"KYTY_DRAW_TEMPLATE", L"KYTY_VERIFY_DRAW_TEMPLATE" };
enum { NTRYENV = sizeof TRY_ENV / sizeof TRY_ENV[0] };
enum { TRY_BASE, TRY_DESC, TRY_CHECK, TRY_DRAW, NTRIES, TRY_NONE = NTRIES, TRY_MANUAL };   /* manual: launcher-env.txt sets one of the switches */
/* sets: bit i = TRY_ENV[i] is "1". on: the arm that this one is built on: when that one is locked, this one is, too */
static const struct { const wchar_t *name; int sets, on; } TRIES[NTRIES] = {
    { L"base", 0, -1 }, { L"desc", 1 | 2, TRY_BASE }, { L"check", 1 | 2 | 4 | 8, TRY_DESC }, { L"draw", 1 | 2 | 4, TRY_CHECK } };

/* The order of the games, one row after the other, -1 = the row's end; what is locked is left out. TP_FIRST once; TP_CHECK round and round
   while no check game has said yes or no; TP_ROUND from then on. */
enum { TP_FIRST, TP_CHECK, TP_ROUND, NTRYPLANS };
static const signed char TRY_PLAN[NTRYPLANS][5] = {
    { TRY_BASE, TRY_DESC, TRY_DESC, TRY_CHECK, -1 }, { TRY_BASE, TRY_DESC, TRY_CHECK, -1 }, { TRY_BASE, TRY_DRAW, TRY_DESC, -1 } };

/* When a check game is enough to switch "draw" on: this many draws compared, and this many of the 30 seconds of the "gt-where:" lines with so many
   draws a frame: a fight, menus have far fewer (and pass the first number in seconds). TRY_CHECK_SECONDS: after so long a missing line means that there is none. */
enum { TRY_CHECK_DRAWS = 100000, TRY_FIGHT_WINDOWS = 4, TRY_FIGHT_DRAWS = 1000, TRY_CHECK_SECONDS = 120 };

enum { TL_NO, TL_CRASH, TL_DIFF, TL_ABSENT, TL_LOOK, NTRYLOCKS };        /* why an arm is locked on this PC, for this version. look: the player said that the picture was wrong */
static const wchar_t *const TRY_WHY[NTRYLOCKS] = { L"", L"crash", L"diff", L"absent", L"look" };
typedef struct { int plan, at, fine, lock[NTRIES], n[NTRIES]; } TryState;   /* fine: a check game was; n: games of this arm */

/* ---------------------------------------------------------------- the decisions: nothing here reads or stores anything */
static int TryPlanLength(int plan) { int n = 0; while (TRY_PLAN[plan][n] >= 0) n++; return n; }
/* The arm of the next game; t->at then stands on it. */
static int TryNext(TryState *t)
{
    for (int i = TryPlanLength(t->plan); i > 0; i--) {
        const int arm = TRY_PLAN[t->plan][t->at];
        if (!t->lock[arm] && (arm != TRY_DRAW || t->fine)) return arm;
        t->at = (t->at + 1) % TryPlanLength(t->plan);
    }
    return TRY_BASE;
}
static void TryLock(TryState *t, int arm, int why)                       /* and every arm that is built on it */
{
    for (int i = 0; i < NTRIES; i++) {
        int k = i; while (k > arm) k = TRIES[k].on;
        if (k == arm && !t->lock[i]) t->lock[i] = why;
    }
}

enum { TE_UNKNOWN, TE_NORMAL, TE_BAD };                                  /* how a game ended */
enum { TC_MORE, TC_FINE, TC_DIFF, TC_ABSENT, TC_NOTHING };               /* what a check game found: too little to say, all the same, a difference, no line, not even descriptor buffers */
/* A game of this arm has ended. Only a normal end goes on to the next place; "draw" needs a check game that was fine. */
static void TryMove(TryState *t, int arm, int end, int check)
{
    if (end == TE_BAD && arm != TRY_BASE) TryLock(t, arm, TL_CRASH);
    else if (end != TE_NORMAL) return;                                   /* the same arm again */
    else if (arm == TRY_CHECK && check == TC_FINE) t->fine = 1;
    else if (arm == TRY_CHECK && check == TC_DIFF) TryLock(t, TRY_DRAW, TL_DIFF);
    else if (arm == TRY_CHECK && check == TC_ABSENT) TryLock(t, TRY_CHECK, TL_ABSENT);
    else if (arm == TRY_CHECK && check == TC_NOTHING) TryLock(t, TRY_DESC, TL_ABSENT);
    else {
        if (++t->at >= TryPlanLength(t->plan)) { t->at = 0; if (t->plan == TP_FIRST) t->plan = TP_CHECK; }
        return;
    }
    t->plan = TP_ROUND; t->at = 0;                                       /* decided: from here on round and round, base first */
}

/* " verify-diff=c/d" of a line, wherever it stands in it (other fields come and go). */
static int TryPair(const char *l, int n, double *c, double *d)
{
    static const char NAME[] = " verify-diff="; const int k = (int)sizeof NAME - 1;
    for (int i = 0; i + k < n; i++) if (!memcmp(l + i, NAME, (size_t)k)) {
        double v[2] = { 0, 0 }; int x = i + k;
        for (int p = 0; p < 2; p++) {
            const int from = x;
            for (; x < n && isdigit((unsigned char)l[x]); x++) v[p] = v[p] * 10 + (l[x] - '0');
            if (x == from || (!p && (x >= n || l[x++] != '/'))) return 0;
        }
        *c = v[0]; *d = v[1];
        return 1;
    }
    return 0;
}
/* What the log of a check game says. The counts in the line are those of the whole game, so the last line has them all. A difference that
   comes behind that line has a line of its own ("draw-template verify-diff #1: ..."). ran: seconds, below 0 = not known. */
static int TryCheck(const Buf *log, double ran)
{
    const char *l = log->p, *end = l + log->n; int n, lines = 0, pair = 0, off = 0, diff = 0, buffers = 0, fight = 0; double c = 0, d = 0;
    while (log->n && end > l && end[-1] != '\n') end--;                  /* a last line without its line break is not finished */
    for (const char *next; log->n && l < end; l = next) {
        next = LogNextLine(l, end, &n);
        while (n && isspace((unsigned char)l[n - 1])) n--;
        buffers |= LogStarts(l, n, "descriptor-buffer: ");
        fight += LogStarts(l, n, "gt-where: ") && MeasureValue(l, n, "draws") >= TRY_FIGHT_DRAWS;
        diff |= LogStarts(l, n, "draw-template verify-diff #");
        if (!LogStarts(l, n, "draw-template: ")) continue;
        if (n > 12 && !memcmp(l + n - 11, "staying off", 11)) { off = 1; continue; }
        lines++; pair = TryPair(l, n, &c, &d);
    }
    if (diff || (pair && c > 0)) return TC_DIFF;
    if (off || (!lines && ran >= TRY_CHECK_SECONDS)) return buffers ? TC_ABSENT : TC_NOTHING;
    return pair && d >= TRY_CHECK_DRAWS && fight >= TRY_FIGHT_WINDOWS ? TC_FINE : TC_MORE;
}
static int TryLine(const Buf *log, const char *start)                    /* a line starts so */
{
    const char *l = log->p, *end = l + log->n; int n;
    for (const char *next; log->n && l < end; l = next) { next = LogNextLine(l, end, &n); if (LogStarts(l, n, start)) return 1; }
    return 0;
}
/* How a game ended. code: its exit code, when known. log NULL: it cannot be read. As the launcher and its reports see it: an exit code, a
   fatal error in the log (AutoFatal), or that the game ended itself ("return from main", LaunchGetLastSession). Nobody saw it end (the launcher
   was closed): then the engine's last line of a normal end has to be there, for a PC that froze leaves neither a code nor an error. */
static int TryEnding(const Buf *log, int known, DWORD code)
{
    wchar_t key[17];
    if (known && code) return TE_BAD;
    if (log && (AutoFatal(log, 0, key) || TryLine(log, "return from main ="))) return TE_BAD;
    if (known) return TE_NORMAL;
    return !log ? TE_UNKNOWN : TryLine(log, "Closed by the player") ? TE_NORMAL : TE_BAD;
}

/* ---------------------------------------------------------------- what is stored: two texts beside the launcher's other values, and the setting
     launch.try_state   version|plan|at|fine|locks|games      (locks and games: one number for each arm)
     launch.try_game    ended|arm|n|version|log               the last game that had an arm, or switches of the player's own; ended: TG_ */
enum { TG_OPEN, TG_ENDED, TG_OFF, TG_FINE, TG_LOOK, NTRYENDS };          /* off: it ended so that its arm is locked now; fine: normally, in a game of this version; look: and then the player said that its picture was wrong */
typedef struct { int ended, arm, n; wchar_t version[64], log[MAX_PATH]; } TryGame;

/* The next number of such a text; -1 = it is none, or over `most`. */
static int TryNumber(const wchar_t **p, int most)
{
    int v = 0; const wchar_t *from = *p;
    while (**p >= L'0' && **p <= L'9' && v <= most) v = v * 10 + *(*p)++ - L'0';
    if (*p == from || v > most || (**p && **p != L'|' && **p != L',')) return -1;
    if (**p) (*p)++;
    return v;
}
static int TryStateParse(const wchar_t *text, const wchar_t *version, TryState *t)      /* 0 = another version's, or no such text: everything from the start */
{
    const size_t k = wcslen(version); int bad;
    ZeroMemory(t, sizeof *t);
    if (wcsncmp(text, version, k) || text[k] != L'|') return 0;
    text += k + 1;
    bad = (t->plan = TryNumber(&text, NTRYPLANS - 1)) < 0; bad = bad || (t->at = TryNumber(&text, 9)) < 0 || t->at >= TryPlanLength(t->plan) || (t->fine = TryNumber(&text, 1)) < 0;
    for (int i = 0; i < NTRIES; i++) bad = bad || (t->lock[i] = TryNumber(&text, NTRYLOCKS - 1)) < 0;
    for (int i = 0; i < NTRIES; i++) bad = bad || (t->n[i] = TryNumber(&text, 1000000)) < 0;
    if (bad || *text || t->lock[TRY_BASE]) { ZeroMemory(t, sizeof *t); return 0; }
    return 1;
}
static void TryStateRead(TryState *t)
{
    wchar_t text[200];
    if (!RegReadStr(L"launch.try_state", text, 200)) text[0] = 0;
    TryStateParse(text, g_ownVer, t);
}
static void TryStateWrite(const TryState *t)
{
    wchar_t text[200];
    _snwprintf(text, 200, L"%s|%d|%d|%d|%d,%d,%d,%d|%d,%d,%d,%d", g_ownVer, t->plan, t->at, t->fine, t->lock[0], t->lock[1], t->lock[2], t->lock[3], t->n[0], t->n[1], t->n[2], t->n[3]); text[199] = 0;
    RegWriteStr(L"launch.try_state", text);
}
static int TryGameRead(TryGame *g)
{
    wchar_t text[MAX_PATH + 100]; const wchar_t *p = text, *e;
    ZeroMemory(g, sizeof *g);
    if (!RegReadStr(L"launch.try_game", text, MAX_PATH + 100)) return 0;
    if ((g->ended = TryNumber(&p, NTRYENDS - 1)) < 0 || (g->arm = TryNumber(&p, TRY_MANUAL)) < 0 || (g->n = TryNumber(&p, 1000000)) < 0) return 0;
    e = wcschr(p, L'|');
    if (!e || e - p > 63 || g->arm == TRY_NONE) return 0;
    lstrcpynW(g->version, p, (int)(e - p) + 1); lstrcpynW(g->log, e + 1, MAX_PATH);
    return g->log[0] != 0;
}
static void TryGameWrite(const TryGame *g)
{
    wchar_t text[MAX_PATH + 100];
    _snwprintf(text, MAX_PATH + 100, L"%d|%d|%d|%s|%s", g->ended, g->arm, g->n, g->version, g->log); text[MAX_PATH + 99] = 0;
    RegWriteStr(L"launch.try_game", text);
}

int LaunchTriesOn(void) { DWORD d; return LaunchAutoReportThere() && !(RegReadDword(L"launch.try_on", &d) && d == 0); }      /* on until the player switches it off */
void LaunchTriesSet(int on) { if (LaunchAutoReportThere()) RegWriteDword(L"launch.try_on", on != 0); }

/* The engine still writes this log: it was started by a launcher that was closed since. */
static int TryLogHeld(const wchar_t *log)
{
    HANDLE h = CreateFileW(log, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return 0; }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}
/* The last game with an arm has ended: what it says goes into the state, once. Also when the player switched the reports or the tries off since:
   what crashed stays off. Returns 0 while that game still runs. */
static int TrySettle(const LaunchSession *s)
{
    TryGame g; TryState t; Buf log = { 0 };
    if (!LaunchAutoReportThere() || !TryGameRead(&g) || g.ended != TG_OPEN) return 1;
    const int own = !wcscmp(s->logFile, g.log), known = own && s->exitKnown;      /* own: no game was started since */
    if (LaunchRunning() || (!known && TryLogHeld(g.log))) return 0;
    if (g.arm < NTRIES && !wcscmp(g.version, g_ownVer)) {                /* a game of another version says nothing about this one */
        const int there = ReadTrimmed(g.log, &log, 2u << 20, 20u << 20), end = TryEnding(there ? &log : NULL, known, s->exitCode);
        TryStateRead(&t);
        TryMove(&t, g.arm, end, g.arm != TRY_CHECK ? TC_MORE : there ? TryCheck(&log, AutoRanOf(own ? g_game : NULL, g.log)) : TC_MORE);
        TryStateWrite(&t);
        free(log.p);
        if (end == TE_BAD && g.arm != TRY_BASE) g.ended = TG_OFF; else if (end == TE_NORMAL) g.ended = TG_FINE;
    }
    if (g.ended == TG_OPEN) g.ended = TG_ENDED;
    TryGameWrite(&g);
    return 1;
}
/* What the page says about this game: only while it is the last one. */
static void TrySession(LaunchSession *s)
{
    TryGame g; s->tryOff = s->tryLook = 0;
    if (!LaunchAutoReportThere() || !TryGameRead(&g) || wcscmp(g.log, s->logFile) || wcscmp(g.version, g_ownVer)) return;
    s->tryOff = g.ended == TG_OFF;
    s->tryLook = g.arm != TRY_DESC && g.arm != TRY_DRAW ? 0 : g.ended == TG_FINE ? 1 : g.ended == TG_LOOK ? 2 : 0;      /* (the picture of a check game is made the normal way) */
}
void LaunchTryEnded(LaunchSession *s) { TrySettle(s); TrySession(s); }
/* The player says that the picture of this game was wrong: as after a crash, its arm is off from now on, and the next game is base. */
void LaunchTryLooked(LaunchSession *s)
{
    TryGame g; TryState t;
    TrySession(s);
    if (s->tryLook != 1 || !TryGameRead(&g)) return;
    TryStateRead(&t); TryLock(&t, g.arm, TL_LOOK); t.plan = TP_ROUND; t.at = 0; TryStateWrite(&t);
    g.ended = TG_LOOK; TryGameWrite(&g);
    TrySession(s);
}

/* ---------------------------------------------------------------- the start of a game */
static int g_tryAllowed;                                                 /* only the PLAY button of a launcher with a player in front of it (not --script, --readonly, --demo) */
void LaunchTriesAllow(int yes) { g_tryAllowed = yes; }

static int TryByHand(const wchar_t *envFile)                             /* launcher-env.txt says something about one of the four switches */
{
    FILE *f = _wfopen(envFile, L"rt"); wchar_t name[128], value[384]; int any = 0;
    if (!f) return 0;
    while (EnvFileNext(f, name, value)) for (int i = 0; i < NTRYENV; i++) any |= !_wcsicmp(name, TRY_ENV[i]);
    fclose(f);
    return any;
}
/* The arm of the game that starts now. crashRun: it is the crash report run. */
static int TryPick(const wchar_t *envFile, int crashRun)
{
    TryState t; LaunchSession s;
    if (!g_tryAllowed || !LaunchAutoReportThere()) return TRY_NONE;
    LaunchGetLastSession(&s);
    if (!TrySettle(&s) || !LaunchAutoReportOn()) return TRY_NONE;
    if (TryByHand(envFile)) return TRY_MANUAL;
    if (crashRun || !LaunchTriesOn()) return TRY_NONE;
    TryStateRead(&t);
    return TryNext(&t);
}
/* All four are set or taken away: this process keeps what the game before had. launcher-env.txt comes after this. */
static void TryEnv(int arm) { for (int i = 0; i < NTRYENV; i++) Env(TRY_ENV[i], arm < NTRIES && TRIES[arm].sets >> i & 1 ? L"1" : NULL); }
static void TryStarted(int arm, const wchar_t *log)
{
    TryState t; TryGame g;
    if (arm == TRY_NONE) return;
    ZeroMemory(&g, sizeof g);
    if (arm < NTRIES) { TryStateRead(&t); TryNext(&t); g.n = ++t.n[arm]; TryStateWrite(&t); }
    g.arm = arm; lstrcpynW(g.version, g_ownVer, 64); lstrcpynW(g.log, log, MAX_PATH);
    TryGameWrite(&g);
    HKEY k;                                                              /* on the disk at once: a PC that freezes in this game must know it afterwards */
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, Key(), 0, KEY_QUERY_VALUE, &k)) { RegFlushKey(k); RegCloseKey(k); }
}

/* ---------------------------------------------------------------- what the reports say */
static void TryLocks(wchar_t out[80])                                    /* "desc:crash,draw:diff", without the arms that are locked only because of another */
{
    TryState t; TryStateRead(&t); out[0] = 0;
    for (int i = 1; i < NTRIES; i++) if (t.lock[i] && t.lock[i] != t.lock[TRIES[i].on]) {
        if (out[0]) wcscat(out, L",");
        wcscat(wcscat(wcscat(out, TRIES[i].name), L":"), TRY_WHY[t.lock[i]]);
    }
}
static const wchar_t *TryName(int arm) { return arm < NTRIES ? TRIES[arm].name : arm == TRY_MANUAL ? L"manual" : L"none"; }
static int TryOf(const wchar_t *log, int *n) { TryGame g; const int is = LaunchAutoReportThere() && TryGameRead(&g) && !wcscmp(g.log, log); *n = is ? g.n : 0; return is ? g.arm : TRY_NONE; }
/* For the daily limits of the reports (AutoSend): 0 = a game without an arm, else its arm + 1. */
static int TrySlot(const wchar_t *log) { int n; const int arm = TryOf(log, &n); return arm < NTRIES ? arm + 1 : 0; }
/* For the report that goes by itself, about the game with this log: "try=desc | try-n=2 | try-locked=draw:diff" */
static void TrySummary(const wchar_t *log, wchar_t out[160])
{
    wchar_t locks[80]; int n; const int arm = TryOf(log, &n); TryLocks(locks);
    _snwprintf(out, 160, L"try=%s | try-n=%d%s%s", TryName(arm), n, locks[0] ? L" | try-locked=" : L"", locks); out[159] = 0;
}
/* For the report that a player makes: one more line under the settings, only when that game had an arm. */
static void TryReportLine(Buf *r, const wchar_t *log)
{
    wchar_t locks[80]; int n; const int arm = TryOf(log, &n);
    if (arm == TRY_NONE) return;
    TryLocks(locks);
    BufF(r, L"  %-28s %s", L"Speed-up tried in that game", TryName(arm));
    if (arm == TRY_MANUAL) BufF(r, L" (launcher-env.txt)"); else BufF(r, L" (game %d of this kind)", n);
    BufF(r, L"%s%s\r\n", locks[0] ? L", locked: " : L"", locks);
}
