// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* "Tries": a test version switches a speed-up of the engine on in some games by itself, and the report that it sends by itself
   (autoreport.inc) says in which. Included by launch.c. Only while the player lets it send reports, and only in a test version:
   in a release nothing of this happens and nothing is stored.
     which arm a game gets     TryPick, TryNext: the tables TRIES and TRY_PLAN
     what a game says of it    TryEnding (how it ended), TryCheck (what the check mode found), TryHits (whether each stored draw was drawn), TryMove: the only place where the state changes
     what the player and we read      TrySummary (the report's first field), TryReportLine (the report that a player makes), LaunchSession.tryOff (the page) */

/* The engine's five switches, and the arms of the one try there is, "draw": the engine's draw template. */
static const wchar_t *const TRY_ENV[] = { L"KYTY_DESCRIPTOR_BUFFER", L"KYTY_DEBUG_DESCRIPTOR_BUFFER", L"KYTY_DRAW_TEMPLATE", L"KYTY_VERIFY_DRAW_TEMPLATE",
    L"KYTY_VERIFY_DESCRIPTOR_BUFFER" };
enum { NTRYENV = sizeof TRY_ENV / sizeof TRY_ENV[0] };
enum { TRY_BASE, TRY_DESC, TRY_CHECK, TRY_DRAW, NTRIES, TRY_NONE = NTRIES, TRY_MANUAL };   /* manual: launcher-env.txt sets one of the switches */
/* sets: bit i = TRY_ENV[i] is "1". on: the arm that this one is built on: when that one is locked, this one is, too */
static const struct { const wchar_t *name; int sets, on; } TRIES[NTRIES] = {
    { L"base", 0, -1 }, { L"desc", 1 | 2, TRY_BASE }, { L"check", 1 | 2 | 4 | 8 | 16, TRY_DESC }, { L"draw", 1 | 2 | 4, TRY_CHECK } };

/* The order of the games, one row after the other, -1 = the row's end; what is locked is left out. TP_FIRST once; TP_CHECK round and round
   while no check game has said yes or no; TP_ROUND from then on. "desc" is in none of them any more: the engine's descriptor buffers alone brought no
   more frames a second, and in test 8 a game with them ended badly on three of six PCs. "check" and "draw" are built on them all the same: the engine
   takes no stored draw without them. So "desc" still says what is switched on and what is locked with what. */
enum { TP_FIRST, TP_CHECK, TP_ROUND, NTRYPLANS };
static const signed char TRY_PLAN[NTRYPLANS][5] = {
    { TRY_BASE, TRY_BASE, TRY_CHECK, -1 }, { TRY_BASE, TRY_BASE, TRY_CHECK, -1 }, { TRY_BASE, TRY_DRAW, -1 } };

/* When a check game is enough to switch "draw" on: this many of the 30 seconds of the "gt-where:" lines with so many draws a frame: a fight, menus
   have far fewer; and with so many draws compared in each of them.
   A check game is slower. After so many without a decision, and the last of them no short one, there will be none on this PC: no more of them.
   One that lost its draw workers counts as a long one (TrySettle). Twice as many end it however short they were.
   When a missing "draw-template:" line means that there is none: after so many seconds, with 30 of them that had so many draws a frame (the engine
   looks at its clock once in 4,096 draws). */
/* A game counts as faulty when more stored draws than this were neither drawn nor given up. The engine's counts are exact when no draw is on its way
   (its tests ask for that in every group). While it writes the line, each thread that draws may have one on its way: the main graphics thread and the two
   helpers of Multi-thread rendering, so three, however long the game was: the counts are those of the whole game, and what was on its way is in the next line. */
enum { TRY_HITS_OPEN = 3 };
enum { TRY_FIGHT_WINDOWS = 4, TRY_FIGHT_DRAWS = 1000, TRY_FIGHT_COMPARED = 25000, TRY_CHECK_GAMES = 5, TRY_CHECK_SECONDS = 120, TRY_SOME_DRAWS = 100 };
/* An arm is locked when its games lost the draw workers and ended badly so many times more than they would have if they did that as often as the games without a speed-up. */
enum { TRY_LOST_BAD = 2 };

/* why an arm is locked on this PC, for this version (the numbers are stored: a new one goes to the end). crash: a crash's exit code or a fatal error was
   seen; unseen: it ended badly without either; look: the player said that the picture was wrong; undecided: TRY_CHECK_GAMES; undrawn: the engine
   counted stored draws that were never drawn */
enum { TL_NO, TL_CRASH, TL_DIFF, TL_ABSENT, TL_LOOK, TL_UNSEEN, TL_UNDECIDED, TL_UNDRAWN, NTRYLOCKS };
static const wchar_t *const TRY_WHY[NTRYLOCKS] = { L"", L"crash", L"diff", L"absent", L"look", L"unseen", L"undecided", L"undrawn" };
/* fine: a check game was; n: games of this arm. There are two of these, one for games with Multi-thread rendering and one for games without it: the
   engine draws in other ways then, so what a check game found is only true for its own setting. A bad end and a wrong picture count for both (TryStateRead). */
typedef struct { int plan, at, fine, lock[NTRIES], n[NTRIES], bad[NTRIES]; } TryState;      /* bad: games of this arm that lost their draw workers and ended badly */

/* ---------------------------------------------------------------- the decisions: nothing here reads or stores anything */
static int TryPlanLength(int plan) { int n = 0; while (TRY_PLAN[plan][n] >= 0) n++; return n; }
static int TryLocked(const TryState *t, int arm) { while (arm >= 0 && !t->lock[arm]) arm = TRIES[arm].on; return arm >= 0; }      /* it, or one that it is built on */
/* The arm of the next game; t->at then stands on it. */
static int TryNext(TryState *t)
{
    for (int i = TryPlanLength(t->plan); i > 0; i--) {
        const int arm = TRY_PLAN[t->plan][t->at];
        if (!TryLocked(t, arm) && (arm != TRY_DRAW || t->fine) && (arm != TRY_CHECK || !t->lock[TRY_DRAW])) return arm;      /* (nothing to check for when "draw" is off anyway) */
        t->at = (t->at + 1) % TryPlanLength(t->plan);
    }
    return TRY_BASE;
}
static void TryLock(TryState *t, int arm, int why)                       /* and every arm that is built on it */
{
    for (int i = 0; i < NTRIES; i++) {
        int k = i; while (k >= 0 && k != arm) k = TRIES[k].on;
        if (k == arm && !t->lock[i]) t->lock[i] = why;
    }
}

/* TRY_LOST_BAD. By how often, not by how many: before a check game has decided there are two games without a speed-up for each of its. */
static int TryLostBad(const TryState *t, int arm)
{
    const double base = t->n[TRY_BASE] ? t->n[TRY_BASE] : 1;
    return t->bad[arm] * base >= t->bad[TRY_BASE] * (double)t->n[arm] + TRY_LOST_BAD * base;
}

enum { TE_UNKNOWN, TE_NORMAL, TE_CRASH, TE_UNSEEN };                     /* how a game ended; the last two: badly, see TL_ */
enum { TC_MORE, TC_LONG, TC_FINE, TC_DIFF, TC_HEAPS, TC_ABSENT, TC_NOTHING, TC_UNDRAWN };      /* what a check game found: too little to say, the same in TRY_CHECK_SECONDS or more, all the same, a difference, one in the descriptor buffers themselves, no line, not even descriptor buffers; and of a "draw" game, too: stored draws that were never drawn */
/* A game of this arm has ended. Only a normal end goes on to the next place; "draw" needs a check game that was fine. */
static void TryMove(TryState *t, int arm, int end, int check)
{
    const int many = arm == TRY_CHECK && t->n[TRY_CHECK] >= 2 * TRY_CHECK_GAMES;      /* also when each of them was short, or its log is gone */
    if (end >= TE_CRASH && arm != TRY_BASE) {
        TryLock(t, arm, end == TE_CRASH ? TL_CRASH : TL_UNSEEN);
        if (check == TC_HEAPS) TryLock(t, TRY_DESC, TL_DIFF);            /* a difference is one however the game ended (one in the draws: "draw" is locked already) */
    }
    else if (end != TE_NORMAL && !(end == TE_UNKNOWN && many)) return;   /* the same arm again */
    else if (arm == TRY_CHECK && check == TC_FINE) t->fine = 1;
    else if (arm == TRY_CHECK && check == TC_DIFF) TryLock(t, TRY_DRAW, TL_DIFF);
    else if ((arm == TRY_CHECK || arm == TRY_DRAW) && check == TC_UNDRAWN) TryLock(t, TRY_DRAW, TL_UNDRAWN);
    else if (arm == TRY_CHECK && check == TC_HEAPS) TryLock(t, TRY_DESC, TL_DIFF);
    else if (arm == TRY_CHECK && check == TC_ABSENT) TryLock(t, TRY_CHECK, TL_ABSENT);
    else if (arm == TRY_CHECK && check == TC_NOTHING) TryLock(t, TRY_DESC, TL_ABSENT);
    else if (many || (arm == TRY_CHECK && check == TC_LONG && t->n[TRY_CHECK] >= TRY_CHECK_GAMES)) TryLock(t, TRY_CHECK, TL_UNDECIDED);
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
/* What the log of a check game says. The counts in the line are those of the whole game. A difference in any line counts, and one that comes behind
   the last has a line of its own ("draw-template verify-diff #1: ..."). Of the comparisons only those of a fight count: a "gt-where:" line stands
   at the end of its 30 seconds, so what counts is by how much d grew from the first to the last "draw-template:" line in front of it and behind the
   one before it. (What it grew by across that border can be a menu's.) When d falls, the engine's counter started again: nobody knows how many
   there were, so these 30 seconds do not count. A "descriptor-buffer:" line (one for each thread) can have a count of differences, too. ran: seconds, below 0 = not known. */
static int TryCheck(const Buf *log, double ran)
{
    const char *l = log->p, *end = l + log->n; int n, lines = 0, pair = 0, off = 0, diff = 0, heaps = 0, buffers = 0, fight = 0, drawn = 0, here = 0, fell = 0; double c = 0, d = 0, first = 0, before = 0;
    while (log->n && end > l && end[-1] != '\n') end--;                  /* a last line without its line break is not finished */
    for (const char *next; log->n && l < end; l = next) {
        next = LogNextLine(l, end, &n);
        while (n && isspace((unsigned char)l[n - 1])) n--;
        if (LogStarts(l, n, "descriptor-buffer: ")) { buffers = 1; heaps |= MeasureValue(l, n, "verify-diff") > 0; }      /* without that field it is -1 */
        heaps |= LogStarts(l, n, "descriptor-buffer verify-diff #");
        if (LogStarts(l, n, "[... ")) here = 0;                          /* ReadTrimmed left the middle of the log out */
        if (LogStarts(l, n, "gt-where: ")) {
            const double draws = MeasureValue(l, n, "draws");
            drawn |= draws >= TRY_SOME_DRAWS;
            fight += draws >= TRY_FIGHT_DRAWS && here && !fell && before - first >= TRY_FIGHT_COMPARED;
            here = 0;
        }
        diff |= LogStarts(l, n, "draw-template verify-diff #");
        if (!LogStarts(l, n, "draw-template: ")) continue;
        if (n > 12 && !memcmp(l + n - 11, "staying off", 11)) { off = 1; continue; }
        lines++; pair = TryPair(l, n, &c, &d);
        if (!pair) continue;
        diff |= c > 0;
        if (!here) { here = 1; fell = 0; first = d; } else if (d < before) fell = 1;
        before = d;
    }
    if (heaps) return TC_HEAPS;
    if (diff) return TC_DIFF;
    if (off || (!lines && drawn && ran >= TRY_CHECK_SECONDS)) return buffers ? TC_ABSENT : TC_NOTHING;
    return pair && fight >= TRY_FIGHT_WINDOWS ? TC_FINE : ran >= TRY_CHECK_SECONDS ? TC_LONG : TC_MORE;
}
/* " | drawn=61230 given-up=4 of=61234 |" of a "draw-template:" line. Only when it is there whole, with what stands behind it: a line that was cut in the
   middle of a number says nothing. */
static int TryHitsOf(const char *l, int n, double *open)
{
    static const char *const NAME[3] = { " | drawn=", " given-up=", " of=" }; const int first = (int)strlen(NAME[0]);
    for (int i = 0; i + first < n; i++) if (!memcmp(l + i, NAME[0], (size_t)first)) {
        double v[3] = { 0, 0, 0 }; int x = i;
        for (int p = 0; p < 3; p++) {
            const int k = (int)strlen(NAME[p]); int from;
            if (x + k > n || memcmp(l + x, NAME[p], (size_t)k)) return 0;
            for (from = x += k; x < n && isdigit((unsigned char)l[x]); x++) v[p] = v[p] * 10 + (l[x] - '0');
            if (x == from) return 0;
        }
        if (x + 2 > n || memcmp(l + x, " |", 2)) return 0;
        *open = v[2] - v[0] - v[1];
        return 1;
    }
    return 0;
}
/* Whether every stored draw that the engine took ("hits") was drawn, or given up on purpose. The check mode cannot see one that is left out: it draws the
   normal way. An older engine does not count this: then nobody knows. */
enum { TH_UNKNOWN, TH_FINE, TH_LEFT };
static int TryHits(const Buf *log)
{
    const char *l = log->p, *end = l + log->n; int n, is = TH_UNKNOWN; double open;
    while (log->n && end > l && end[-1] != '\n') end--;                  /* as in TryCheck */
    for (const char *next; log->n && l < end; l = next) {
        next = LogNextLine(l, end, &n);
        if (!LogStarts(l, n, "draw-template: hits=") || !TryHitsOf(l, n, &open)) continue;
        if (open > TRY_HITS_OPEN) return TH_LEFT;
        is = TH_FINE;
    }
    return is;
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
static int TryCrashCode(DWORD code) { return code >= 0x80000000u || code == 321 || code == 322; }      /* Windows' exceptions; the engine's fatal errors (EXIT_HALT in common/assert.h, pageManager.cpp) */
static int TryEnding(const Buf *log, int known, DWORD code)
{
    wchar_t key[17];
    if ((known && TryCrashCode(code)) || (log && AutoFatal(log, 0, key))) return TE_CRASH;
    if (known && code) return TE_UNSEEN;                                 /* somebody else ended it: the Task Manager gives 1 */
    if (log && TryLine(log, "return from main =")) return TE_UNSEEN;      /* no crash was seen */
    if (known) return TE_NORMAL;
    return !log ? TE_UNKNOWN : TryLine(log, "Closed by the player") ? TE_NORMAL : TE_UNSEEN;
}

/* ---------------------------------------------------------------- what is stored: two texts beside the launcher's other values, and the setting
     launch.try_state   version|plan|at|fine|locks|games|bad      (the last three: one number for each arm) without Multi-thread rendering,
     launch.try_state_mt   the same with it
     launch.try_game    ended|arm|n|mt|version|log              the last game that had an arm, or switches of the player's own; ended: TG_
     launch.try_undo    the state before the player said that the picture was wrong */
enum { TG_OPEN, TG_ENDED, TG_OFF, TG_FINE, TG_LOOK, NTRYENDS };          /* off: it ended so that its arm is locked now; fine: normally, in a game of this version whose log shows that the switch did something; look: and then the player said that its picture was wrong */
typedef struct { int ended, arm, n, mt; wchar_t version[64], log[MAX_PATH]; } TryGame;

/* The next number of such a text; -1 = it is none, or over `most`. */
static int TryNumber(const wchar_t **p, int most)
{
    int v = 0; const wchar_t *from = *p;
    while (**p >= L'0' && **p <= L'9' && v <= most) v = v * 10 + *(*p)++ - L'0';
    if (*p == from || v > most || (**p && **p != L'|' && **p != L',')) return -1;
    if (**p) (*p)++;
    return v;
}
static int TryStateText(const wchar_t *text, const wchar_t *version, TryState *t, int old)      /* 0 = another version's, or no such text: everything from the start */
{
    const size_t k = wcslen(version); int bad;
    ZeroMemory(t, sizeof *t);
    if (wcsncmp(text, version, k) || text[k] != L'|') return 0;
    text += k + 1;
    bad = (t->plan = TryNumber(&text, NTRYPLANS - 1)) < 0; bad = bad || (t->at = TryNumber(&text, 9)) < 0 || (!old && t->at >= TryPlanLength(t->plan)) || (t->fine = TryNumber(&text, 1)) < 0;
    for (int i = 0; i < NTRIES; i++) bad = bad || (t->lock[i] = TryNumber(&text, NTRYLOCKS - 1)) < 0;
    for (int i = 0; i < NTRIES; i++) bad = bad || (t->n[i] = TryNumber(&text, 1000000)) < 0;
    const int more = !bad && *text;                                      /* a state from before there was the last group does not have it */
    for (int i = 0; more && i < NTRIES; i++) bad = bad || (t->bad[i] = TryNumber(&text, 1000000)) < 0;
    if (bad || *text || t->lock[TRY_BASE]) { ZeroMemory(t, sizeof *t); return 0; }
    return 1;
}
static int TryStateParse(const wchar_t *text, const wchar_t *version, TryState *t) { return TryStateText(text, version, t, 0); }
/* What an older version's state says about this one: descriptor buffers crash on this PC. That was "desc", or a check game, which has them, too. Else every new
   version would cost such a PC one more crash. Nothing else counts: "unseen" can be anything (such a PC played for more than an hour with them later), and what is
   built on them changes from version to version. In that version the plans had other lengths (old).
   When the descriptor buffers are repaired: TRY_CARRY 0 in that version, so that all PCs try them again, and 1 in the next. */
enum { TRY_CARRY = 1 };
static int TryStateCarry(const wchar_t *text, TryState *t)
{
    wchar_t version[64]; const wchar_t *e = wcschr(text, L'|'); TryState o;
    ZeroMemory(t, sizeof *t);
    if (!TRY_CARRY || !e || e == text || e - text > 63) return 0;
    lstrcpynW(version, text, (int)(e - text) + 1);
    if (!wcscmp(version, g_ownVer) || !TryStateText(text, version, &o, 1) || (o.lock[TRY_DESC] != TL_CRASH && o.lock[TRY_CHECK] != TL_CRASH)) return 0;
    TryLock(t, TRY_DESC, TL_CRASH); t->plan = TP_ROUND;
    return 1;
}
static const wchar_t *TryStateName(int mt) { return mt ? L"launch.try_state_mt" : L"launch.try_state"; }
static int TryStateOwn(TryState *t, int mt)                              /* as it is stored */
{
    wchar_t text[200];
    if (!RegReadStr(TryStateName(mt), text, 200)) text[0] = 0;
    return TryStateParse(text, g_ownVer, t) || TryStateCarry(text, t);
}
/* What holds for a game with this Multi-thread setting: its own state, and of the other one what does not depend on the setting. */
static void TryStateRead(TryState *t, int mt)
{
    TryState o; int off = 0;
    TryStateOwn(&o, !mt);
    if (!TryStateOwn(t, mt) && o.plan != TP_FIRST) t->plan = TP_CHECK;   /* a setting that was never used: base and a check game of its own */
    for (int i = 1; i < NTRIES; i++) if (o.lock[i] == TL_CRASH || o.lock[i] == TL_UNSEEN || o.lock[i] == TL_LOOK) { off = 1; if (!t->lock[i]) t->lock[i] = o.lock[i]; }
    if (off && t->plan != TP_ROUND) { t->plan = TP_ROUND; t->at = 0; }
}
static void TryStateWrite(const TryState *t, int mt)
{
    wchar_t text[200];
    _snwprintf(text, 200, L"%s|%d|%d|%d|%d,%d,%d,%d|%d,%d,%d,%d|%d,%d,%d,%d", g_ownVer, t->plan, t->at, t->fine, t->lock[0], t->lock[1], t->lock[2], t->lock[3], t->n[0], t->n[1], t->n[2], t->n[3], t->bad[0], t->bad[1], t->bad[2], t->bad[3]); text[199] = 0;
    RegWriteStr(TryStateName(mt), text);
}
/* The next game is base, also when the player changes the setting before it. */
static void TryOtherBase(int mt) { TryState o; if (TryStateOwn(&o, !mt)) { o.at = 0; TryStateWrite(&o, !mt); } }
static int TryGameRead(TryGame *g)
{
    wchar_t text[MAX_PATH + 100]; const wchar_t *p = text, *e;
    ZeroMemory(g, sizeof *g);
    if (!RegReadStr(L"launch.try_game", text, MAX_PATH + 100)) return 0;
    if ((g->ended = TryNumber(&p, NTRYENDS - 1)) < 0 || (g->arm = TryNumber(&p, TRY_MANUAL)) < 0 || (g->n = TryNumber(&p, 2000000)) < 0 || (g->mt = TryNumber(&p, 1)) < 0) return 0;
    e = wcschr(p, L'|');
    if (!e || e - p > 63 || g->arm == TRY_NONE) return 0;
    lstrcpynW(g->version, p, (int)(e - p) + 1); lstrcpynW(g->log, e + 1, MAX_PATH);
    return g->log[0] != 0;
}
static void TryGameWrite(const TryGame *g)
{
    wchar_t text[MAX_PATH + 100];
    _snwprintf(text, MAX_PATH + 100, L"%d|%d|%d|%d|%s|%s", g->ended, g->arm, g->n, g->mt, g->version, g->log); text[MAX_PATH + 99] = 0;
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
        const int there = ReadTrimmed(g.log, &log, 2u << 20, 20u << 20); int end = TryEnding(there ? &log : NULL, known, s->exitCode);
        TryStateRead(&t, g.mt);
        /* A game that lost its draw workers says little about its arm: no check that was fine, no question about the picture, and one bad end locks nothing. But a difference that was
           found, or stored draws that nobody drew, are a fault all the same (a lost worker has one draw on its way at most: TRY_HITS_OPEN). A check game of this kind ends the tries like a long
           one, at TRY_CHECK_GAMES, however short it was: a PC that loses them every time would get slow games without end. And an arm whose games end badly clearly more often is locked. */
        const int lost = there && WorkersLost(log.p ? log.p : "", log.n);
        if (lost && end >= TE_CRASH) { t.bad[g.arm]++; if (g.arm == TRY_BASE || !TryLostBad(&t, g.arm)) end = TE_NORMAL; }
        int check = g.arm == TRY_CHECK && there ? TryCheck(&log, AutoRanOf(own ? g_game : NULL, g.log)) : TC_MORE;
        if ((g.arm == TRY_CHECK || g.arm == TRY_DRAW) && there && check != TC_HEAPS && TryHits(&log) == TH_LEFT) check = TC_UNDRAWN;      /* (heaps: that locks more) */
        if (lost && g.arm == TRY_CHECK && check != TC_DIFF && check != TC_HEAPS && check != TC_UNDRAWN) check = TC_LONG;
        const int did = !lost && there && check != TC_ABSENT && check != TC_NOTHING && TryLine(&log, "descriptor-buffer: ");
        TryMove(&t, g.arm, end, check);
        TryStateWrite(&t, g.mt);
        if (end >= TE_CRASH && g.arm != TRY_BASE) TryOtherBase(g.mt);
        free(log.p);
        if (end >= TE_CRASH && g.arm != TRY_BASE) g.ended = TG_OFF; else if (end == TE_NORMAL && did) g.ended = TG_FINE;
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
    s->tryLook = g.arm == TRY_BASE || g.arm >= NTRIES ? 0 : g.ended == TG_FINE ? 1 : g.ended == TG_LOOK ? 2 : 0;
}
void LaunchTryEnded(LaunchSession *s) { TrySettle(s); TrySession(s); }
/* The player says that the picture of this game was wrong: as after a crash, its arm is off from now on, and the next game is base. A check game
   is drawn the normal way, so there it can only be "desc". wrong = 0: he takes it back, everything is as it was. */
void LaunchTryLooked(LaunchSession *s, int wrong)
{
    TryGame g; TryState t; wchar_t was[200];
    TrySession(s);
    if (s->tryLook != (wrong ? 1 : 2) || !TryGameRead(&g)) return;
    if (wrong) {
        if (!RegReadStr(TryStateName(g.mt), was, 200)) return;
        RegWriteStr(L"launch.try_undo", was);
        TryStateRead(&t, g.mt); TryLock(&t, g.arm == TRY_CHECK ? TRY_DESC : g.arm, TL_LOOK); t.plan = TP_ROUND; t.at = 0; TryOtherBase(g.mt);
    } else if (!RegReadStr(L"launch.try_undo", was, 200) || !TryStateParse(was, g_ownVer, &t)) return;
    TryStateWrite(&t, g.mt);
    g.ended = wrong ? TG_LOOK : TG_FINE; TryGameWrite(&g);
    TrySession(s);
}

/* ---------------------------------------------------------------- the start of a game */
static int g_tryAllowed;                                                 /* only the PLAY button of a launcher with a player in front of it (not --script, --readonly, --demo) */
void LaunchTriesAllow(int yes) { g_tryAllowed = yes; }

static int TryByHand(const wchar_t *envFile)                             /* launcher-env.txt says something about one of the five switches */
{
    FILE *f = _wfopen(envFile, L"rt"); wchar_t name[128], value[384]; int any = 0;
    if (!f) return 0;
    while (EnvFileNext(f, name, value)) for (int i = 0; i < NTRYENV; i++) any |= !_wcsicmp(name, TRY_ENV[i]);
    fclose(f);
    return any;
}
/* The arm of the game that starts now. crashRun: it is the crash report run. mt: it runs with Multi-thread rendering (not only what the player chose:
   crash report mode and a small CPU switch it off). */
static int TryPick(const wchar_t *envFile, int crashRun, int mt)
{
    TryState t; LaunchSession s;
    if (!g_tryAllowed || !LaunchAutoReportThere()) return TRY_NONE;
    LaunchGetLastSession(&s);
    if (!TrySettle(&s) || !LaunchAutoReportOn()) return TRY_NONE;
    if (TryByHand(envFile)) return TRY_MANUAL;
    if (crashRun || !LaunchTriesOn()) return TRY_NONE;
    TryStateRead(&t, mt);
    return TryNext(&t);
}
/* All five are set or taken away: this process keeps what the game before had. launcher-env.txt comes after this. */
static void TryEnv(int arm)
{
    for (int i = 0; i < NTRYENV; i++) Env(TRY_ENV[i], arm < NTRIES && TRIES[arm].sets >> i & 1 ? L"1" : NULL);
    /* When the graphics device is lost in such a game, the log has the address and what was done there ("device-fault-address: "). The engine only asks the driver
       after the loss. (Set or taken away for every game before this, see EXTRA_LOG.) */
    if (arm == TRY_CHECK || arm == TRY_DRAW) Env(L"KYTY_DEBUG_DEVICE_FAULT_LITE", L"1");
}
static void (*g_tryDisk)(void);                                          /* the self-test looks here at what is stored at this moment */
static void TryToDisk(void)
{
    HKEY k;
    if (g_tryDisk) { g_tryDisk(); return; }
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, Key(), 0, KEY_QUERY_VALUE, &k)) { RegFlushKey(k); RegCloseKey(k); }
}
static void TryStarted(int arm, const wchar_t *log, int mt)              /* the last step of StartStored */
{
    TryState t, o; TryGame g;
    if (arm == TRY_NONE) return;
    ZeroMemory(&g, sizeof g);
    if (arm < NTRIES) { TryStateRead(&t, mt); TryNext(&t); TryStateOwn(&o, !mt); g.n = ++t.n[arm] + o.n[arm]; TryStateWrite(&t, mt); }
    g.arm = arm; g.mt = mt; lstrcpynW(g.version, g_ownVer, 64); lstrcpynW(g.log, log, MAX_PATH);
    TryGameWrite(&g);
    TryToDisk();                                                         /* at once: a PC that freezes in this game must know it afterwards */
}

/* ---------------------------------------------------------------- what the reports say */
static void TryLocks(wchar_t out[80], int mt)                                 /* "desc:crash,draw:diff", without the arms that are locked only because of another */
{
    TryState t; TryStateRead(&t, mt); out[0] = 0;
    for (int i = 1; i < NTRIES; i++) if (t.lock[i] && t.lock[i] != t.lock[TRIES[i].on]) {
        if (out[0]) wcscat(out, L",");
        wcscat(wcscat(wcscat(out, TRIES[i].name), L":"), TRY_WHY[t.lock[i]]);
    }
}
static const wchar_t *TryName(int arm) { return arm < NTRIES ? TRIES[arm].name : arm == TRY_MANUAL ? L"manual" : L"none"; }
static int TryOf(const wchar_t *log, int *n, int *mt) { TryGame g; const int is = LaunchAutoReportThere() && TryGameRead(&g) && !wcscmp(g.log, log); *n = is ? g.n : 0; if (is) *mt = g.mt; return is ? g.arm : TRY_NONE; }
/* For the daily limits of the reports (AutoSend): 0 = a game without an arm, else its arm + 1. */
static int TrySlot(const wchar_t *log) { int n, mt; const int arm = TryOf(log, &n, &mt); return arm < NTRIES ? arm + 1 : 0; }
static int TryBadEnd(const wchar_t *log) { TryGame g; return LaunchAutoReportThere() && TryGameRead(&g) && g.ended == TG_OFF && !wcscmp(g.log, log); }      /* and that this game locked its arm */
/* For the report that goes by itself, about this game: "try=desc | try-n=2 | try-mt=1 | try-locked=draw:diff". try-mt: it ran with Multi-thread rendering, "?" = not known;
   the locks are those of that setting */
static void TrySummary(const LaunchSession *s, wchar_t out[160])
{
    wchar_t locks[80]; int n, mt = (s->ran & LRISK_MT) != 0; const int arm = TryOf(s->logFile, &n, &mt); TryLocks(locks, mt);
    _snwprintf(out, 160, L"try=%s | try-n=%d | try-mt=%s%s%s", TryName(arm), n, arm == TRY_NONE && !(s->ran & LRISK_SAVED) ? L"?" : mt ? L"1" : L"0", locks[0] ? L" | try-locked=" : L"", locks); out[159] = 0;
}
/* For the report that a player makes: one more line under the settings, only when that game had an arm. */
static void TryReportLine(Buf *r, const wchar_t *log)
{
    wchar_t locks[80]; int n, mt = 0; const int arm = TryOf(log, &n, &mt);
    if (arm == TRY_NONE) return;
    TryLocks(locks, mt);
    BufF(r, L"  %-28s %s", L"Speed-up tried in that game", TryName(arm));
    if (arm == TRY_MANUAL) BufF(r, L" (launcher-env.txt)"); else BufF(r, L" (game %d of this kind)", n);
    BufF(r, L"%s%s\r\n", locks[0] ? L", locked: " : L"", locks);
}
