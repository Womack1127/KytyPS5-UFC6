// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The self-test of tries.inc: made-up games, one after the other, with settings of its own. No game is started: LaunchStart stops before that (g_dryStart).
   9270 a start gives the game other switches than its arm has, or launcher-env.txt has not the last word     9271 the order of the games
   9272 what a check game is taken for                    9273 how a game is taken to have ended           9274 what a bad end locks, or the page after it
   9275 there is a try where there must be none           9276 a release sets a switch, or stores something
   9277 the first field of the report that goes by itself, and how many go in a day     9278 its measurements: the two lines, and that the others stay as they are
   9314 a game that lost its draw workers counts for or against an arm
   9279 the report that a player makes                    (9280 to 9282: the row in Settings, the card after a crash and "The picture looked wrong", ui.cpp) */
#define TT_LINE "draw-template: hits=61234/80123 (76.4%%) entries=1812 us/hit=1.31 us/miss=4.02 submits/f=12.3 patch-buf=1.75 patch-img=12 verify-diff=%s | miss: not-indexed=3 stages=812 unsupported=1 too-large=2 no-entry=1201 pipeline=4 rt-meta=5 rt-dirty=6 img-dirty=7 feedback=8 | " \
    "buf: kept=120345 same=20456 full=9034 (vsharp=4000 written=2034 formatted=1 no-rebind=2 map-gen=3 buf-alive=4 cpu-dirty=3000 clamped0=5) | rt-meta: c-valid=1 c-desc=2 c-meta=3 c-gpudirty=4 c-dcc=5 c-keys=6 d-dlgen=7 d-gen=8 d-stale=9 | new: cx=60.1%% prog=2.0%% topo=0.0%% vtx=1.2%% img=30.4%% smp=0.5%% combo=5.0%%"
static const char TT_HEAPS[] = "descriptor-buffer: blocks=160246 reuse=83.1% written=5.21MiB | cache(buf=99.1% img=99.9% smp=100.0%) getDesc=812 | offsets(emit=61234 skip=22.0%) grows=0 verify-diff=0";
static const char TT_OFF[] = "draw-template: KYTY_DRAW_TEMPLATE=1 requires KYTY_DESCRIPTOR_BUFFER=1; staying off";
static const char TT_BYE[] = "Closed by the player\n";

static struct { LaunchConfig c; wchar_t env[32768], envTxt[MAX_PATH], log[MAX_PATH], first[160]; int games, dump, disk, mt; LaunchSession s; } g_tt;
static double g_ttRan;

static void TtDisk(void)                                                 /* what a PC that freezes at this moment finds afterwards: this game, no end of an older one */
{
    wchar_t w[MAX_PATH]; TryGame g; DWORD e = 0, a = 0, r = 0;
    RegReadDword(L"launch.last_exit", &e); RegReadDword(L"launch.after_crash", &a); RegReadDword(L"launch.last_risk", &r);
    g_tt.disk += e == STILL_ACTIVE && a == 1 && r == (DWORD)(LRISK_SAVED | 6 | (g_tt.mt ? LRISK_MT : 0)) && RegReadStr(L"launch.last_log", w, MAX_PATH) && !wcscmp(w, g_tt.log) && TryGameRead(&g) && g.ended == TG_OPEN && !wcscmp(g.log, g_tt.log) ? 1 : 100;
}
static int TtArm(const wchar_t *env)                                     /* what the five switches of this environment are together, -1 = nothing that an arm has */
{
    static const char *const HAS[NTRIES] = { "00000", "11000", "11111", "11100" };      /* written down here once more, not taken from TRIES */
    static const wchar_t *const NAME[5] = { L"KYTY_DESCRIPTOR_BUFFER", L"KYTY_DEBUG_DESCRIPTOR_BUFFER", L"KYTY_DRAW_TEMPLATE", L"KYTY_VERIFY_DRAW_TEMPLATE", L"KYTY_VERIFY_DESCRIPTOR_BUFFER" };
    for (int a = 0; a < NTRIES; a++) { int same = 1; for (int i = 0; i < 5; i++) same &= EnvIs(env, NAME[i], HAS[a][i] == '1' ? L"1" : NULL); if (same) return a; }
    return -1;
}
/* PLAY: which switches the game gets, as LaunchStart leaves them. -2 = it does not start. */
static int TtStart(void)
{
    int v[NLOPTS]; wchar_t msg[300];
    for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 0; v[LO_MULTITHREAD] = g_tt.mt;
    if (LaunchStart(v, &g_tt.c, msg, 300)) return -2;                    /* (after a crash: the crash report run, unless LaunchSkipAfterCrash was called) */
    KytyEnv(g_tt.env, 32768);
    return TtArm(g_tt.env);
}
/* A whole game: PLAY, it starts with a log of its own, ends (code STILL_ACTIVE: nobody saw it) and the launcher looks at it. Returns the arm it had. */
static int TtGame(const char *log, DWORD code, double ran)
{
    wchar_t name[40]; Buf b = { 0 }; LaunchSkipAfterCrash(); const int arm = TtStart(), pick = TryPick(g_tt.envTxt, 0, g_tt.mt);
    if (g_tt.log[0]) DeleteFileW(g_tt.log);
    _snwprintf(name, 40, L"play_%d.log", ++g_tt.games); JoinPath(g_tt.log, MAX_PATH, g_tt.c.runDir, name);
    BufAdd(&b, log, strlen(log)); WriteBuf(g_tt.log, &b); free(b.p);
    g_ttRan = ran;
    g_tt.disk = 0; StartStored(L"2026-12-30 10:00", g_tt.log, 1, LRISK_SAVED | 6 | (g_tt.mt ? LRISK_MT : 0), pick);  /* as LaunchStart does it */
    if (g_tt.disk != (pick != TRY_NONE)) return -6;                      /* everything that the next look needs was there when it went to the disk, once */
    RegWriteDword(L"launch.after_crash", 0);
    LaunchGetLastSession(&g_tt.s);
    if (g_tt.s.tryOff) return -3;                                        /* not before its end */
    if (code != STILL_ACTIVE) RegWriteDword(L"launch.last_exit", code);
    LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s);
    LaunchTryEnded(&g_tt.s);                                             /* a second look changes nothing */
    TrySummary(&g_tt.s, g_tt.first);
    return pick < NTRIES && pick != arm ? -4 : pick >= NTRIES && arm != 0 && pick != TRY_MANUAL ? -5 : pick;
}
static int TtFirst(const wchar_t *want) { if (wcscmp(g_tt.first, want)) { if (g_tt.dump) printf("%ls\n  not %ls\n", g_tt.first, want); return 0; } return 1; }

/* Many games in a row. what: how each one ends; the letter behind it: the arm it must have had.
   H a difference in the descriptor buffers themselves (then also one in the draws)
   n normal, c crash with a code, f a fatal error in the log and code 0, s ended itself, u nobody saw it, but the log has a normal end, g nobody saw it and the log just stops
   o normal, but descriptor buffers did nothing
   t the Task Manager: code 1 and nothing in the log
   P normal, and the player says that the picture was wrong, X nobody saw it and the log is gone
   A check game has six times 30 seconds, two of them in menus, and 100,000 comparisons in the four of a fight:
   F fine, D one difference, L one only behind the last line, M one comparison less (and many in the menus), T only 3 windows of a fight, W ten minutes in menus,
   and at the end of a game's log a line with what became of the stored draws: V all drawn, Y many given up, the rest drawn, B three on their way (one for each
   thread), Q four that nobody drew, R the same in a check game that is fine but for that, J the same in a line that is cut in the middle of these counts, I in one that is not finished
   G all comparisons in menus, then a fight that adds none, S the same, but only 119 seconds, Z no gt-where lines, A no draw-template line, N the same, but it never drew, O the engine stays off
   arms: b d c w (draw) m (manual) - (none) */
static int TtLog(char *log, char w)
{
    static const int DRAWS[6] = { 1000, 310, 1416, 1890, 999, 1200 };
    char line[1200], pair[60]; int k = sprintf(log, "Fork build x\ngt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\n"), d = 0;
    if (w != 'O' && w != 'o') k += sprintf(log + k, "%s\n", TT_HEAPS); else if (w == 'O') k += sprintf(log + k, "%s\n", TT_OFF);
    for (int x = 0; x < (w == 'W' ? 20 : 6); x++) {
        const int menu = w == 'W' || DRAWS[x % 6] < 1000 || (w == 'T' && x == 5);
        for (int e = 0; e < 2; e++) {                                    /* the first and the last line of these 30 seconds */
            if (e) d += menu ? 4000000 : w == 'G' || w == 'S' ? 0 : w == 'M' && x == 5 ? 24999 : w == 'T' ? 900000 : 25000; else d += 90000;      /* (90,000 across the border: nobody knows whose) */
            sprintf(pair, "%d/%d", w == 'D' && x == 5 && e, d); sprintf(line, TT_LINE "\n", pair);
            if (w != 'A' && w != 'N' && w != 'O') k += sprintf(log + k, "%s", line);
        }
        if (w != 'Z') k += sprintf(log + k, "gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 | draws=%d disp=322 fps=54 looks=2670\n", w == 'N' ? 99 : menu ? 999 - x : DRAWS[x]);
    }
    if (w == 'H') k += sprintf(log + k, "descriptor-buffer: blocks=1 reuse=2.0%% grows=0 verify-diff=2/900 | diff: hash=2\n");
    {   static const char *const HITS = "VYBQRJI"; const char *is = strchr(HITS, w);
        static const char *const SAYS[7] = { "drawn=61234 given-up=0 of=61234 | tables=3 MiB=178.4 mt=-\n", "drawn=41234 given-up=20000 of=61234 | tables=3 MiB=178.4 mt=-\n", "drawn=61200 given-up=31 of=61234 | tables=3 MiB=178.4 mt=-\n",
            "drawn=61200 given-up=30 of=61234 | tables=3 MiB=178.4 mt=-\n", "drawn=61200 given-up=30 of=61234 | tables=3 MiB=178.4 mt=-\n", "drawn=6120 given-up=30 of=61234\n", "drawn=61200 given-up=30 of=61234 | tables=3 M" };
        if (is) k += sprintf(log + k, "draw-template: hits=9/9 (100.0%%) entries=1 verify-diff=0/%d | miss: | %s", d, SAYS[is - HITS]); }
    if (w == 'L') k += sprintf(log + k, "draw-template verify-diff #1: bias: depth bias (tmpl=0x1 vs full=0x2)\n");
    if (w == 'f') k += sprintf(log + k, "--- Error ---\nsomething failed\n");
    if (w == 's') k += sprintf(log + k, "return from main = 0\n");
    if (!strchr("cfgtI", w)) k += sprintf(log + k, "%s", TT_BYE);
    return k;
}
static int TtRun(const char *what)
{
    static char log[60000];
    for (int i = 0; what[i]; i += 3) {
        const char w = what[i]; int arm;
        TtLog(log, w);
        if (w == 'X') {                                                  /* the log is taken away between the end and the look at it */
            wchar_t keep[MAX_PATH]; lstrcpynW(keep, g_tt.c.runDir, MAX_PATH);
            const int pick = TryPick(g_tt.envTxt, 0, g_tt.mt);
            TryStarted(pick, L"Z:\\no such folder\\x_play.log", g_tt.mt); RegWriteStr(L"launch.last_log", L"Z:\\no such folder\\x_play.log"); RegWriteDword(L"launch.last_exit", STILL_ACTIVE);
            LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); arm = pick;
        } else arm = TtGame(log, w == 'c' ? 0xC0000005u : w == 't' ? 1 : strchr("ugX", w) ? STILL_ACTIVE : 0, w == 'W' ? 600 : w == 'S' ? 119 : 180);
        if (w == 'P') { LaunchTryLooked(&g_tt.s, 1); LaunchTryLooked(&g_tt.s, 1); TrySummary(&g_tt.s, g_tt.first); }
        if (w != 'X' && arm >= 0 && !EnvIs(g_tt.env, L"KYTY_DEBUG_DEVICE_FAULT_LITE", arm == TRY_CHECK || arm == TRY_DRAW ? L"1" : NULL)) return 0;
        if (arm < 0 || "bdcw-m"[arm] != what[i + 1]) { if (g_tt.dump) printf("%s\n  game %d (%c%c): arm %d\n", what, i / 3, w, what[i + 1], arm); return 0; }
        if (!what[i + 2]) break;
    }
    return 1;
}
/* From the very start: nothing is stored but the yes. */
static void TtNew(void) { g_tt.mt = 0; LaunchAutoReportTest(3); LaunchAutoReportSet(1); LaunchTriesAllow(1); g_ttRan = 120; if (g_tt.log[0]) DeleteFileW(g_tt.log); g_tt.log[0] = 0; PutText(g_tt.envTxt, ""); }

static int TtStates(void)
{
    static const struct { const char *games; const wchar_t *says; int code; } RUNS[] = {
        { "nb", L"try=base | try-n=1 | try-mt=0", 9271 }, { "nb nb nc", L"try=check | try-n=1 | try-mt=0", 9271 },
        { "nb nb Fc nb nw nb nw nb nw nb", L"try=base | try-n=6 | try-mt=0", 9271 },                                  /* never "desc" by itself */
        { "nb nb Mc", L"try=check | try-n=1 | try-mt=0", 9272 }, { "nb nb Mc nb nb Tc nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=0", 9272 },      /* not enough: again, not in every game */
        { "nb nb Wc nb nb Wc nb nb Zc nb nb Wc", L"try=check | try-n=4 | try-mt=0", 9272 }, { "nb nb Wc nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=0", 9272 }, { "nb nb Gc nb nb Nc nb nb Gc", L"try=check | try-n=3 | try-mt=0", 9272 },
        { "nb nb Wc nb nb Wc nb nb Zc nb nb Gc nb nb Wc nb nb nb", L"try=base | try-n=13 | try-mt=0 | try-locked=check:undecided", 9272 },      /* the fifth without a decision is the last */
        { "nb nb Wc nb nb Wc nb nb Zc nb nb Gc nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=0", 9272 }, { "nb nb Wc nb nb Wc nb nb Zc nb nb Gc nb nb Dc nb nb", L"try=base | try-n=12 | try-mt=0 | try-locked=draw:diff", 9272 },
        { "nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Gc nb nb", L"try=base | try-n=16 | try-mt=0 | try-locked=check:undecided", 9272 },      /* a short one never is */
        { "nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb nb", L"try=base | try-n=23 | try-mt=0 | try-locked=check:undecided", 9272 },      /* but the tenth ends it */
        { "nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=0", 9272 }, { "nb nb Xc Xc Xc Xc Xc Xc Xc Xc Xc Xc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:undecided", 9272 },      /* also when no log is left */      /* menus never unlock it, however long and however much is compared */
        { "nb nb Fc nb Pw nb nb nb", L"try=base | try-n=6 | try-mt=0 | try-locked=draw:look", 9274 }, { "nb nb Pc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=desc:look", 9274 }, { "nb nb Fc nb nw nb Pw nb nb", L"try=base | try-n=6 | try-mt=0 | try-locked=draw:look", 9274 },
        { "Pb nb Pc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=desc:look", 9274 },                          /* not in a game without one; in a check game it was "desc" */
        { "nb nb Dc nb nb nb", L"try=base | try-n=5 | try-mt=0 | try-locked=draw:diff", 9272 }, { "nb nb Lc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=draw:diff", 9272 },
        /* what became of the stored draws: in a "draw" game, and in a check game; a line that says nothing is no fault */
        { "nb nb Fc nb Vw nb Yw nb Bw nb Jw nb Iw nb nw nb", L"try=base | try-n=9 | try-mt=0", 9272 }, { "nb nb Fc nb Qw nb nb nb", L"try=base | try-n=6 | try-mt=0 | try-locked=draw:undrawn", 9272 },
        { "nb nb Rc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=draw:undrawn", 9272 }, { "Qb nb Vc nb Vw", L"try=draw | try-n=1 | try-mt=0", 9272 }, { "nb nb Jc nb nw", L"try=draw | try-n=1 | try-mt=0", 9272 },
        { "nb nb Ac nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:absent", 9272 }, { "nb nb Oc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=desc:absent", 9272 },
        { "cb cb nb nb cc nb nb nb", L"try=base | try-n=7 | try-mt=0 | try-locked=check:crash", 9274 },               /* a crash in a game without a try: the same again */
        { "nb nb cc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:crash", 9274 }, { "nb nb Fc nb cw nb nb nb", L"try=base | try-n=6 | try-mt=0 | try-locked=draw:crash", 9274 }, { "nb nb Fc nb nw nb cw nb nb", L"try=base | try-n=6 | try-mt=0 | try-locked=draw:crash", 9274 },
        { "nb nb fc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:crash", 9273 }, { "nb nb sc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:unseen", 9273 }, { "nb nb gc nb", L"try=base | try-n=3 | try-mt=0 | try-locked=check:unseen", 9273 }, { "nb nb tc nb", L"try=base | try-n=3 | try-mt=0 | try-locked=check:unseen", 9273 }, { "nb nb Fc nb gw nb nb", L"try=base | try-n=5 | try-mt=0 | try-locked=draw:unseen", 9273 },
        { "ub nb uc ub uw ub", L"try=base | try-n=4 | try-mt=0", 9273 }, { "gb gb sb fb nb", L"try=base | try-n=5 | try-mt=0", 9273 }, { "nb nb Xc Fc nb Xw nw", L"try=draw | try-n=2 | try-mt=0", 9273 } };
    for (int i = 0; i < (int)(sizeof RUNS / sizeof RUNS[0]); i++) { TtNew(); if (!TtRun(RUNS[i].games) || !TtFirst(RUNS[i].says)) return RUNS[i].code; }

    /* the page after such a game, and only after it */
    TtNew(); if (!TtRun("nb") || g_tt.s.tryOff || !TtRun("nb cc") || !g_tt.s.tryOff) return 9274;
    {   wchar_t a[LADVICE]; LaunchCrashAdvice(&g_tt.s, LRISK_MT | LRISK_FG | LRISK_GEAR, a, LADVICE);
        if (!wcsstr(a, L"speed-up") || !wcsstr(a, L"is off on this PC now") || wcsstr(a, L"Multi-thread") || wcsstr(a, L"turn")) return 9274;
        LaunchGetLastSession(&g_tt.s); if (!g_tt.s.tryOff || g_tt.s.exitCode != 0xC0000005u) return 9274;      /* also when the launcher starts again */
        if (!TtRun("cb") || g_tt.s.tryOff) return 9274;                  /* without a try it is the setting again */
        LaunchCrashAdvice(&g_tt.s, LRISK_MT, a, LADVICE); if (wcsstr(a, L"speed-up")) return 9274; }

    /* Multi-thread rendering on and off: "+" and "-" change the setting. What a check game found stays with its setting, a bad end and a wrong picture count for both */
    static const struct { const char *games; const wchar_t *says; int code; } MT[] = {
        { "nb nb Fc nb nw + nb nb Wc nb nb Fc nb nw", L"try=draw | try-n=2 | try-mt=1", 9271 },                            /* not carried over: a check game of its own first */
        { "nb nb Fc nb + nb nb Wc - nw nb", L"try=base | try-n=6 | try-mt=0", 9271 }, { "+ nb nb Fc - nb + nb nw - nb Fc nb nw", L"try=draw | try-n=2 | try-mt=0", 9271 },      /* and kept */
        { "nb + nb - nb Wc nb + nb Fc nb nw - nb Fc", L"try=check | try-n=3 | try-mt=0", 9271 },                          /* both at their start */
        { "nb nb Fc nb nw + nb nb Dc nb nb - nb nw", L"try=draw | try-n=2 | try-mt=0", 9271 },                         /* a difference with it says nothing about games without it */
        { "nb nb Fc nb nw + nb nb Dc nb", L"try=base | try-n=6 | try-mt=1 | try-locked=draw:diff", 9271 }, { "nb nb Fc nb nw + nb nb Fc nb Qw nb nb - nb nw", L"try=draw | try-n=3 | try-mt=0", 9271 },
        { "nb nb Fc nb cw + nb nb nb", L"try=base | try-n=6 | try-mt=1 | try-locked=draw:crash", 9274 }, { "+ nb nb gc - nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=check:unseen", 9274 },
        { "nb nb Fc nb Pw + nb nb", L"try=base | try-n=5 | try-mt=1 | try-locked=draw:look", 9274 }, { "nb nb Fc nb + nb nb Fc nb cw - nb nb", L"try=base | try-n=8 | try-mt=0 | try-locked=draw:crash", 9274 },
        { "nb nb Dc nb + nb nb Pc - nb nb", L"try=base | try-n=7 | try-mt=0 | try-locked=desc:look,draw:diff", 9274 },   /* its own reason beside the other setting's */
        { "nb nb Wc nb nb Wc nb nb Wc nb nb Wc + nb nb Wc nb nb Wc nb nb Wc nb nb Wc - nb nb Wc nb nb", L"try=base | try-n=20 | try-mt=0 | try-locked=check:undecided", 9272 },      /* five for each */
        { "nb nb Wc nb nb Wc nb nb Wc nb nb Wc nb nb Wc + nb nb Fc nb nw - nb nb", L"try=base | try-n=15 | try-mt=0 | try-locked=check:undecided", 9272 },
        { "nb nb Hc nb nb + nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=1", 9272 }, { "nb nb Hc nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=desc:diff", 9272 } };
    for (int i = 0; i < (int)(sizeof MT / sizeof MT[0]); i++) {
        TtNew();
        for (const char *g = MT[i].games; *g; ) {
            if (*g == '+' || *g == '-') { g_tt.mt = *g == '+'; g += 2; continue; }
            const char one[3] = { g[0], g[1], 0 };
            if (!TtRun(one)) { if (g_tt.dump) printf("%s, at %s\n", MT[i].games, g); return MT[i].code; }
            if (!EnvIs(g_tt.env, L"KYTY_FORK_DRAWS", g_tt.mt ? L"3" : NULL)) return 9270;                       /* what it is about */
            g += g[2] ? 3 : 2;
        }
        if (!TtFirst(MT[i].says)) return MT[i].code;
    }
    TtNew(); if (!TtRun("nb")) return 9274;
    g_tt.mt = 1; if (!TtRun("nb nb nc")) return 9274;                       /* taken back: for both */
    LaunchTryLooked(&g_tt.s, 1); { TryState t; TryStateRead(&t, 0); if (t.lock[TRY_DESC] != TL_LOOK) return 9274; LaunchTryLooked(&g_tt.s, 0); TryStateRead(&t, 0); if (t.lock[TRY_DESC]) return 9274; }
    LaunchTriesSet(0); if (!TtRun("n-") || !TtFirst(L"try=none | try-n=0 | try-mt=1")) return 9275;              /* also of a game without an arm */

    /* "The picture looked wrong": to be said only of the last game, and of one with another picture that ended normally */
    {   static const struct { const char *games; int look; } LOOK[] = { { "nb", 0 }, { "nb nb nc", 1 }, { "nb nb uc", 1 }, { "nb nb Pc", 2 }, { "nb nb cc", 0 }, { "nb nb gc", 0 }, { "nb nb Fc", 1 }, { "nb nb oc", 0 }, { "nb nb Oc", 0 }, { "nb nb Ac", 0 }, { "nb nb Fc nb ow", 0 }, { "nb nb Fc nb nw", 1 }, { "nb nb Fc nb Pw", 2 }, { "nb nb Fc nb nw nb", 0 } };
        for (int i = 0; i < (int)(sizeof LOOK / sizeof LOOK[0]); i++) {
            TtNew(); if (!TtRun(LOOK[i].games) || g_tt.s.tryLook != LOOK[i].look) return 9274;
            LaunchGetLastSession(&g_tt.s); if (g_tt.s.tryLook != LOOK[i].look) return 9274;                /* also when the launcher starts again */
            RegWriteStr(L"launch.last_log", L"a game after it"); LaunchGetLastSession(&g_tt.s); LaunchTryLooked(&g_tt.s, 1); LaunchTryLooked(&g_tt.s, 0); if (g_tt.s.tryLook) return 9274; }
        TtNew(); if (!TtRun("nb nb nc")) return 9274;
        g_ownVer = L"v1.4-test2"; LaunchGetLastSession(&g_tt.s); LaunchTryLooked(&g_tt.s, 1); if (g_tt.s.tryLook) return 9274; }      /* another version's game */

    /* and taken back: the state is what it was, letter by letter, as often as he likes; not after the next game */
    static const char *const BACK[] = { "nb nb Mc", "nb nb Fc", "nb nb Dc", "nb nb Fc nb nw", "nb nb Fc nb nw nb nw" };
    for (int i = 0; i < 5; i++) {
        wchar_t was[200], now[200];
        TtNew(); if (!TtRun(BACK[i]) || !RegReadStr(L"launch.try_state", was, 200)) return 9274;
        LaunchTryLooked(&g_tt.s, 0); if (g_tt.s.tryLook != 1) return 9274;
        for (int k = 0; k < 2; k++) {
            LaunchTryLooked(&g_tt.s, 1); if (g_tt.s.tryLook != 2 || !RegReadStr(L"launch.try_state", now, 200) || !wcscmp(was, now)) return 9274;
            LaunchTryLooked(&g_tt.s, 0); if (g_tt.s.tryLook != 1 || !RegReadStr(L"launch.try_state", now, 200) || wcscmp(was, now)) return 9274;
        }
        LaunchTryLooked(&g_tt.s, 1); RegWriteStr(L"launch.try_undo", L"x"); LaunchTryLooked(&g_tt.s, 0); if (g_tt.s.tryLook != 2) return 9274;      /* nothing to go back to: the lock stays */
        if (!TtRun("nb")) return 9274;
        LaunchTryLooked(&g_tt.s, 0); if (g_tt.s.tryLook) return 9274;
    }

    /* a next version starts from the beginning; the last game of the old one says nothing about it */
    TtNew(); if (!TtRun("nb nb Dc cb")) return 9271;
    g_ownVer = L"v1.4-test10"; if (!TtRun("nb nb nc") || !TtFirst(L"try=check | try-n=1 | try-mt=0")) return 9271;
    TtNew(); if (!TtRun("nb")) return 9271;
    {   wchar_t p[MAX_PATH]; JoinPath(p, MAX_PATH, g_tt.c.runDir, L"old.log"); PutText(p, "x\n"); TryStarted(TRY_CHECK, p, g_tt.mt); RegWriteStr(L"launch.last_log", p); RegWriteDword(L"launch.last_exit", 5);
        g_ownVer = L"v1.4-test2"; LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); DeleteFileW(p);
        if (g_tt.s.tryOff || !TtRun("nb nb nc")) return 9271; }

    /* but descriptor buffers that crashed stay off, whichever arm had them; nothing else of an older version counts */
    static const struct { const wchar_t *state, *mt; const char *games; const wchar_t *says; } OLD[] = {
#define FRESH "nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=0"
#define OFF "nb nb nb nb", L"try=base | try-n=4 | try-mt=0 | try-locked=desc:crash"
        { L"v1.3.7-test8|2|0|0|0,1,1,1|4,1,0,0", NULL, OFF }, { L"v1.3.7-test8|2|0|0|0,0,1,1|4,1,1,0", NULL, OFF }, { L"v1.3.7-test8|2|0|0|0,1,1,2|4,1,1,0", NULL, OFF }, { L"v1.3.7-test9|2|0|0|0,0,1,1|4,0,2,0|0,0,2,0", NULL, OFF }, { L"v1.3.7-test9|1|0|0|0,0,0,0|4,0,2,0|0,0,1,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,4,1,1|4,1,1,0", NULL, OFF },
        { L"v1.3.7-test8|2|2|1|0,0,1,1|4,1,1,0", NULL, OFF }, { L"v1.3.7-test8|0|3|0|0,1,1,1|4,1,1,0", NULL, OFF },      /* places that its longer plans had */
        { NULL, L"v1.3.7-test8|2|0|0|0,1,1,1|4,1,0,0", OFF }, { L"v1.3.7-test8|2|0|1|0,0,0,0|4,1,0,0", L"v1.3.7-test8|2|0|0|0,0,1,1|4,1,0,0", OFF }, { L"v1.4-test1|1|2|0|0,0,0,0|0,0,0,0", L"v1.3.7-test8|2|0|0|0,0,1,1|4,1,0,0", OFF },      /* a crash counts for both settings */
        { L"v1.3.7-test8|2|0|0|0,5,5,5|4,1,0,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,0,5,5|4,1,1,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,0,0,2|4,1,1,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,2,2,2|4,1,1,0", NULL, FRESH },
        { L"v1.3.7-test8|2|0|1|0,0,0,1|4,1,1,1", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,4,4,4|4,1,1,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,0,6,6|4,1,5,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|1|0,0,0,0|4,1,1,0", NULL, FRESH },
        { L"v1.3.7-test8|2|0|0|0,1,1|4,1,0,0", NULL, FRESH }, { L"v1.3.7-test8|9|0|0|0,1,1,1|4,1,0,0", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,1,1,1|4,1,0,0x", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,1,1,99|4,1,0,0", NULL, FRESH },      /* damaged */
        { L"v1.3.7-test8|2|0|0|1,1,1,1|4,1,0,0", NULL, FRESH }, { L"|2|0|0|0,1,1,1|4,1,0,0", NULL, FRESH }, { L"v1.3.7-test8", NULL, FRESH }, { L"v1.3.7-test8|2|0|0|0,1,1,1", NULL, FRESH }, { L"v1.4-test1|2|7|0|0,1,1,1|4,1,0,0", NULL, FRESH } };
    for (int i = 0; i < (int)(sizeof OLD / sizeof OLD[0]); i++) {
        TtNew(); if (OLD[i].state) RegWriteStr(L"launch.try_state", OLD[i].state); if (OLD[i].mt) RegWriteStr(L"launch.try_state_mt", OLD[i].mt);
        if (!TtRun(OLD[i].games) || !TtFirst(OLD[i].says)) { if (g_tt.dump) printf("old %d\n", i); return 9274; }
        if (wcsstr(OLD[i].says, L"locked")) for (int k = 0; k < 2; k++) {                                       /* and in the version after that one, with either setting */
            g_ownVer = k ? L"v1.4-test3" : L"v1.4-test2"; g_tt.mt = k; if (!TtRun("nb nb nb") || !TtFirst(k ? L"try=base | try-n=3 | try-mt=1 | try-locked=desc:crash" : L"try=base | try-n=3 | try-mt=0 | try-locked=desc:crash")) return 9274; }
    }
#undef OFF
#undef FRESH

    /* what is stored is broken: from the start, never an arm out of the blue */
    static const wchar_t *const BROKEN[] = { L"", L"v1.4-test1", L"v1.4-test1|", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1", L"v1.4-test1|3|0|1|0,0,0,0|1,1,1,1", L"v1.4-test1|2|2|1|0,0,0,0|1,1,1,1", L"v1.4-test1|0|3|0|0,0,0,0|1,1,1,1", L"v1.4-test1|2|1|1|0,0,0,9|1,1,1,1", L"v1.4-test1|2|1|1|1,0,0,0|1,1,1,1",
        L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1x", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1|1,1", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1|1,1,1,x", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1|1,1,1,1,1", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,99999999999", L"v1.4-test|2|1|1|0,0,0,0|1,1,1,1", L"v1.4-test1|-1|1|1|0,0,0,0|1,1,1,1", L"v1.4-test10|2|1|1|0,0,0,0|1,1,1,1" };
    for (int i = 0; i < (int)(sizeof BROKEN / sizeof BROKEN[0]); i++) { TtNew(); RegWriteStr(L"launch.try_state", BROKEN[i]); if (!TtRun("nb nb nc")) return 9271; }
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1"); if (!TtRun("nw nb")) return 9271;
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1|0,1,0,3"); if (!TtRun("nw nb")) return 9271;
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|1|0,1,1,0|1,1,1,1"); if (!TtRun("nb nb")) return 9271;      /* contradictions: locked is what is built on something locked */
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|0|1|0|0,1,0,0|1,1,1,1"); if (!TtRun("nb nb")) return 9271;
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|0|0,0,0,0|1,1,1,1"); if (!TtRun("nb nb")) return 9271;      /* "draw" never without a check that was fine */
    return 0;
}

/* The lines of a check game, by themselves. */
static int TtChecks(void)
{
#define D(pair) "draw-template: hits=1/2 (5.0%) entries=1 verify-diff=" pair " | miss: stages=1\n"
#define G(draws) "gt-where: first=1 | draws=" draws " disp=1500 looks=1\n"
#define FIGHT3 "gt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\n" D("0/0") D("0/7") D("0/25000") G("1000") D("0/25000") D("0/50000") G("1000") D("0/50000") D("0/75000") G("1000")
#define IDLE4 D("0/900000") G("1500") D("0/900000") G("1500") D("0/900000") D("0/900000") G("1500") D("0/900000") G("1500")
    static const struct { const char *log; double ran; int is; } CHECKS[] = {
        { FIGHT3 D("0/75000") D("0/100000") G("1000"), 125, TC_FINE }, { FIGHT3 D("0/75000") D("0/99999") G("1500"), 9999, TC_LONG }, { FIGHT3 D("0/75000") D("0/9900000") G("999"), 600, TC_LONG }, { FIGHT3 D("0/75000") D("0/9900000"), 600, TC_LONG },
        { FIGHT3 D("0/75000") D("0/100000") G("?"), 600, TC_LONG }, { FIGHT3 G("1500") D("0/75000") D("0/100000"), 600, TC_LONG }, { FIGHT3 D("0/75000") D("1/100000") G("1000"), 600, TC_DIFF }, { FIGHT3 D("0/75000") D("0/100000") G("1000") D("1/100001"), 600, TC_DIFF },
        { FIGHT3 D("0/75000") D("0/18000000000000000000") G("1000"), 600, TC_FINE }, { FIGHT3 D("0/75000") D("0/100000") G("1000") "draw-template: new=1\n", 600, TC_LONG },
        { FIGHT3 "draw-template: new=5 verify-diff=0/75000 hits=1/2\ndraw-template: verify-diff=0/100000 | diff: none | tables=3 MiB=178.4\n" G("1000"), 600, TC_FINE },
        { FIGHT3 D("0/75000") D("0/100000") G("1000") "draw-template: a=1 verify-diff=2/2000", 600, TC_FINE },                          /* a line that is not finished */
        { FIGHT3 D("0/75000") "[... 5 MB cut from the middle of this log ...]\n" D("0/9900000") G("1000"), 600, TC_LONG },             /* nobody knows what was in between */
        { D("0/100000") G("310") D("0/100000") G("1500") D("0/100000") G("1500") D("0/100000") G("1500") D("0/100000") G("1500"), 600, TC_LONG },   /* all of them in menus */
        { D("0/7") D("0/900000") G("310") IDLE4, 600, TC_LONG }, { D("0/7") G("310") IDLE4 D("0/1800000") G("310"), 600, TC_LONG },     /* also when a menu's come just before the fight, or behind it */
        { D("0/0") D("0/7") G("1500") D("0/7") G("1500") D("0/7") D("0/7") G("1500") D("0/7") D("0/360007") G("1100"), 600, TC_LONG },             /* one window cannot bring what the others lack */
        { FIGHT3 D("0/75000") D("0/99999") D("0/100000") G("1000"), 119, TC_FINE }, { FIGHT3 D("0/75000") D("0/99999") G("1000"), 119, TC_MORE },
        { FIGHT3 D("0/200000") D("0/100000") G("1000"), 600, TC_LONG }, { FIGHT3 D("0/200000") D("0/7") D("0/900000") G("1000"), 600, TC_LONG },      /* the counter started again in these 30 seconds */
        { D("0/900000") D("0/7") D("0/900000") G("1000") FIGHT3, 600, TC_LONG }, { D("0/7") D("0/900000") G("1000") FIGHT3, 600, TC_FINE },          /* between two windows it hides nothing */
        { FIGHT3 D("5/75000") D("0/75000") D("0/100000") G("1000"), 600, TC_DIFF },                                                               /* and a difference from before that counts */
        /* the other count: in a line of any thread, with or without what it was compared with; a line without it says nothing */
#define H(end) "descriptor-buffer: blocks=1 reuse=2.0% grows=0" end "\n"
        { H(" verify-diff=0/900 | diff: none") FIGHT3 D("0/75000") D("0/100000") G("1000"), 600, TC_FINE }, { H("") FIGHT3 D("0/75000") D("0/100000") G("1000"), 600, TC_FINE }, { H(" verify-diff=?") FIGHT3 D("0/75000") D("0/100000") G("1000"), 600, TC_FINE },
        { H(" verify-diff=2/900 | diff: hash=2") H(" verify-diff=0/900") FIGHT3 D("0/75000") D("0/100000") G("1000"), 600, TC_HEAPS }, { H(" verify-diff=1") D("4/7"), 5, TC_HEAPS }, { "descriptor-buffer verify-diff #1: x\n" D("0/7"), 5, TC_HEAPS },
#undef H
        { FIGHT3 "draw-template: hits=1/2 (5.0%) verify-diff=270/900000 | miss: | diff: desc=43(descriptor-bytes-set0) buf=227(pre-sync-kept-cpu-dirty) | drawn=1 given-up=0 of=1 | tables=3\n" G("1500"), 600, TC_DIFF },      /* with a name of each kind */
        { D("0/") G("1500"), 600, TC_LONG }, { D("/100000"), 600, TC_LONG }, { D("0"), 600, TC_LONG }, { D("?/?"), 600, TC_LONG }, { D("1/7"), 5, TC_DIFF },
        { "x\n" G("1500"), 120, TC_NOTHING }, { "x\n" G("100"), 120, TC_NOTHING }, { "descriptor-buffer: x verify-diff=0/200000\nx draw-template: verify-diff=0/2\n" G("1500"), 120, TC_ABSENT },
        { "x\n" G("1500"), 119, TC_MORE }, { "x\n" G("1500"), -1, TC_MORE }, { "x\n" G("99"), 900, TC_LONG }, { "x\n" G("?"), 900, TC_LONG }, { "descriptor-buffer: x\n", 900, TC_LONG }, { "", 900, TC_LONG } };      /* it never drew: nobody knows */
    static char t[8000]; Buf b = { t, 0, 0 }; int k;
    for (int i = 0; i < (int)(sizeof CHECKS / sizeof CHECKS[0]); i++) {
        b.n = (size_t)sprintf(t, "%s", CHECKS[i].log);
        if (TryCheck(&b, CHECKS[i].ran) != CHECKS[i].is) { if (g_tt.dump) printf("check %d\n", i); return 9272; }
    }
    /* the counts of the stored draws, by themselves */
#define E(ends) "draw-template: hits=1/2 (5.0%) entries=1 verify-diff=0/0 | miss: stages=1 | " ends
#define TAIL " | tables=3 MiB=178.4 mt=-\n"
    static const struct { const char *log; int is; } HITS[] = {
        { E("drawn=61230 given-up=4 of=61234" TAIL), TH_FINE }, { E("drawn=61226 given-up=4 of=61234" TAIL), TH_LEFT }, { E("drawn=61227 given-up=4 of=61234" TAIL), TH_FINE }, { E("drawn=0 given-up=61234 of=61234" TAIL), TH_FINE },
        { E("drawn=0 given-up=0 of=0" TAIL), TH_FINE }, { E("drawn=0 given-up=0 of=4" TAIL), TH_LEFT }, { E("drawn=61236 given-up=4 of=61234" TAIL), TH_FINE },                      /* more than hits: the line was made in between */
        { D("0/0"), TH_UNKNOWN }, { E("tables=3 MiB=178.4 mt=-\n"), TH_UNKNOWN }, { "", TH_UNKNOWN }, { "gt-where: | drawn=1 given-up=1 of=900 |\n", TH_UNKNOWN },               /* an older engine's line, or none */
        { E("drawn=6\n"), TH_UNKNOWN }, { E("drawn=61230\n"), TH_UNKNOWN }, { E("drawn=61230 given-\n"), TH_UNKNOWN }, { E("drawn=61230 given-up=\n"), TH_UNKNOWN }, { E("drawn=6 given-up=4 of=61234\n"), TH_UNKNOWN },   /* cut */
        { E("drawn=61230 given-up=4 of=61234 |"), TH_UNKNOWN }, { E("drawn= given-up=4 of=61234" TAIL), TH_UNKNOWN }, { E("drawn=1 of=61234 given-up=4" TAIL), TH_UNKNOWN }, { E("drawn=x given-up=4 of=61234" TAIL), TH_UNKNOWN },
        { E("diff: desc=43(descriptor-bytes-set0) buf=227(pre-sync-kept-cpu-dirty) | drawn=5 given-up=0 of=5" TAIL), TH_FINE }, { E("diff: buf=227(pre-sync-kept-cpu-dirty) | drawn=5 given-up=0 of=50" TAIL), TH_LEFT },
        { E("drawn=5 given-up=0 of=5" TAIL) D("0/0") E("drawn=6\n"), TH_FINE }, { E("drawn=5 given-up=0 of=50" TAIL) E("drawn=100 given-up=0 of=100" TAIL), TH_LEFT },               /* what one line says, no other takes back */
        { E("drawn=18000000000000000000 given-up=0 of=18000000000000000000" TAIL), TH_FINE } };
    for (int i = 0; i < (int)(sizeof HITS / sizeof HITS[0]); i++) {
        b.n = (size_t)sprintf(t, "%s", HITS[i].log);
        if (TryHits(&b) != HITS[i].is) { if (g_tt.dump) printf("hits %d\n", i); return 9272; }
    }
    b.p = NULL; b.n = 0; if (TryHits(&b) != TH_UNKNOWN) return 9272;
    b.p = t;
#undef TAIL
#undef E
#undef D
#undef G
#undef FIGHT3
#undef IDLE4
#define TT(text) (b.n = (size_t)sprintf(t, "%s", text), &b)
    k = sprintf(t, "%s\n", TT_OFF); b.n = (size_t)k; if (TryCheck(&b, 5) != TC_NOTHING) return 9272;
    b.p = NULL; b.n = 0; if (TryCheck(&b, 5) != TC_MORE || TryCheck(&b, 500) != TC_LONG) return 9272;
    b.p = t;
    if (TryEnding(TT("Closed by the player\n"), 0, 0) != TE_NORMAL || TryEnding(TT("x\n"), 0, 0) != TE_UNSEEN || TryEnding(TT("x\n"), 1, 0) != TE_NORMAL || TryEnding(TT(TT_BYE), 1, 1) != TE_UNSEEN || TryEnding(NULL, 0, 0) != TE_UNKNOWN ||
        TryEnding(NULL, 1, 0) != TE_NORMAL || TryEnding(NULL, 1, 3) != TE_UNSEEN || TryEnding(TT("x\n"), 1, 1) != TE_UNSEEN || TryEnding(TT("--- Error ---\nx\n"), 1, 1) != TE_CRASH || TryEnding(TT("x\n"), 1, 0x40010004u) != TE_UNSEEN || TryEnding(TT("x\n"), 1, 0xC0000005u) != TE_CRASH ||
        TryEnding(TT("x\n"), 1, 0x80000003u) != TE_CRASH || TryEnding(TT("x\n"), 1, 321) != TE_CRASH || TryEnding(TT("x\n"), 1, 322) != TE_CRASH || TryEnding(TT("x\n"), 1, 320) != TE_UNSEEN || TryEnding(TT("--- Fatal Error ---\nx\nClosed by the player\n"), 1, 0) != TE_CRASH || TryEnding(TT("Last words (round 1): x\n"), 0, 0) != TE_CRASH ||
        TryEnding(TT("return from main = 0\nClosed by the player\n"), 1, 0) != TE_UNSEEN || TryEnding(TT("say: Closed by the player\n"), 0, 0) != TE_UNSEEN) return 9273;
#undef TT
    return 0;
}

/* No try at all, and what the player set by hand. Behind each the state is where it was: the next game is the one that was due. */
static int TtNone(void)
{
    static const char *const HAND[] = { "KYTY_DRAW_TEMPLATE=1\n", "KYTY_VERIFY_DRAW_TEMPLATE=0\n", "# x\nKYTY_WIN_POWER=1\r\nkyty_descriptor_buffer=1\r\n", "KYTY_DEBUG_DESCRIPTOR_BUFFER=\n" };
    static const char *const MARKED[] = { "\xEF\xBB\xBFKYTY_DRAW_TEMPLATE=1\r\nKYTY_WIN_POWER=0\r\n", " KYTY_DRAW_TEMPLATE=1\n\tKYTY_WIN_POWER=0\n", "\xEF\xBB\xBF \t KYTY_DRAW_TEMPLATE=1\n  \t# KYTY_WIN_POWER=1\n KYTY_WIN_POWER=0\n" };
    static const char *const NOHAND[] = { "", "# KYTY_DRAW_TEMPLATE=1\n", "KYTY_WIN_POWER=0\nKYTY_DRAW_TEMPLATES=1\n", "KYTY_DRAW_TEMPLATE\n" };
    DWORD d; TryState t; wchar_t w[200], was[200];
#define SAME() (RegReadStr(L"launch.try_state", w, 200) && !wcscmp(w, was))
    TtNew(); if (!TtRun("nb nb") || !RegReadStr(L"launch.try_state", was, 200)) return 9271;
    LaunchTriesSet(0); if (LaunchTriesOn() || !TtRun("n- c-") || !TtFirst(L"try=none | try-n=0 | try-mt=0") || g_tt.s.tryOff || !SAME()) return 9275;
    LaunchTriesSet(1); LaunchTriesAllow(0); if (!TtRun("n- c-") || !SAME()) return 9275;                 /* --readonly, --demo, --script */
    LaunchTriesAllow(1); LaunchAutoReportSet(0); if (!TtRun("n- c-") || !SAME()) return 9275;
    LaunchAutoReportSet(1);
    RegWriteDword(L"launch.last_exit", 5); RegWriteDword(L"launch.after_crash", 0); if (!LaunchAfterCrashPending() || TtStart() != 0 || TryPick(g_tt.envTxt, 1, 0) != TRY_NONE) return 9275;      /* the crash report run */
    if (!EnvIs(g_tt.env, L"KYTY_DEBUG_GPU_CHECKPOINTS", L"1")) return 9275;                              /* (it was one) */
    LaunchSkipAfterCrash(); if (TtStart() != TRY_CHECK || !SAME()) return 9275;                           /* and the same start without it */
    RegWriteDword(L"launch.last_exit", 0);
    for (int i = 0; i < 4; i++) {
        PutText(g_tt.envTxt, HAND[i]);
        if (TtGame("x\n", 5, 500) != TRY_MANUAL || !TtFirst(L"try=manual | try-n=0 | try-mt=0") || g_tt.s.tryOff || !SAME()) return 9275;
        if (!EnvIs(g_tt.env, L"KYTY_DRAW_TEMPLATE", i == 0 ? L"1" : NULL) || !EnvIs(g_tt.env, L"KYTY_VERIFY_DRAW_TEMPLATE", i == 1 ? L"0" : NULL) || !EnvIs(g_tt.env, L"KYTY_DEBUG_DESCRIPTOR_BUFFER", NULL)) return 9270;      /* what the file says, and nothing beside it */
    }
    RegWriteDword(L"launch.last_exit", 0);
    for (int i = 0; i < 3; i++) {                                        /* Notepad's mark, blanks and tabs: the line counts, for the game and for this */
        PutText(g_tt.envTxt, MARKED[i]);
        if (TtGame("x\n", 0, 500) != TRY_MANUAL || !SAME()) return 9270;
        if (!EnvIs(g_tt.env, L"KYTY_DRAW_TEMPLATE", L"1") || !EnvIs(g_tt.env, L"KYTY_WIN_POWER", L"0") || !EnvIs(g_tt.env, L"KYTY_DESCRIPTOR_BUFFER", NULL)) return 9270;
    }
    for (int i = 0; i < 4; i++) { PutText(g_tt.envTxt, NOHAND[i]); if (TtStart() != TRY_CHECK) return 9270; }
    PutText(g_tt.envTxt, "");
    if (!TtRun("Fc nb nw")) return 9275;                              /* it goes on where it was */
    if (!TtRun("nb cw")) return 9275;                                       /* a game without an arm: what is locked is said all the same */
    LaunchTriesSet(0); if (!TtRun("n-") || !TtFirst(L"try=none | try-n=0 | try-mt=0 | try-locked=draw:crash")) return 9275;

    /* switched off in the middle: a game that has a try crashes after the player said no: it stays off all the same */
    for (int how = 0; how < 2; how++) {
        TtNew(); if (!TtRun("nb nb") || TtStart() != TRY_CHECK) return 9275;
        TryStarted(TRY_CHECK, g_tt.log, g_tt.mt); RegWriteDword(L"launch.last_exit", STILL_ACTIVE); LaunchGetLastSession(&g_tt.s);
        if (how) LaunchTriesSet(0); else LaunchAutoReportSet(0);
        RegWriteDword(L"launch.last_exit", 321); LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); if (!g_tt.s.tryOff) return 9275;
        LaunchAutoReportSet(1); LaunchTriesSet(1); TryStateRead(&t, 0); if (t.lock[TRY_CHECK] != TL_CRASH || !TtRun("nb nb")) return 9275;
    }
    /* the launcher was closed and opened again while the game runs: nothing is decided, and a second start gets no try */
    TtNew(); if (!TtRun("nb nb") || !PutText(g_tt.log, "x\n")) return 9275;
    {   HANDLE h = CreateFileW(g_tt.log, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); if (h == INVALID_HANDLE_VALUE) return 9275;
        TryStarted(TRY_CHECK, g_tt.log, g_tt.mt); RegWriteDword(L"launch.last_exit", STILL_ACTIVE); LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); TryStateRead(&t, 0);
        const int bad = g_tt.s.tryOff || t.lock[TRY_CHECK] || TryPick(g_tt.envTxt, 0, g_tt.mt) != TRY_NONE || TtStart() != 0;
        CloseHandle(h); if (bad) return 9275;
        RegWriteStr(L"launch.last_log", L"another"); RegWriteDword(L"launch.last_exit", 0);              /* a game was started since: this one's end is in its own log */
        LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); TryStateRead(&t, 0); if (g_tt.s.tryOff || t.lock[TRY_CHECK] != TL_UNSEEN) return 9275; }

    /* never asked, no form, a release: no switch is set, whatever stands there, and nothing is stored */
    for (int k = 0; k < 3; k++) {
        TtNew(); if (!TtRun("nb")) return 9276;
        RegDeleteKeyW(HKEY_CURRENT_USER, Key());
        RegWriteDword(L"launch.auto_report", 1); if (k) RegWriteDword(L"launch.report_format", AUTOFORMAT);
        if (k == 1) g_autoForm = &AUTO_NONE; else if (k == 2) g_ownVer = L"v1.4";
        for (int i = 0; i < NTRYENV; i++) Env(TRY_ENV[i], L"1");
        if (TtRun("n- n- c- g-") == 0 || g_tt.s.tryOff || TtStart() != 0) return 9276;
        LaunchTriesSet(1); if (k && LaunchTriesOn()) return 9276;
        if (RegReadStr(L"launch.try_state", w, 200) || RegReadStr(L"launch.try_game", w, 200) || (k && RegReadDword(L"launch.try_on", &d))) return 9276;
    }
#undef SAME
    return 0;
}

/* What the reports have of it. */
/* a name of each kind of difference, and the longest of its kind */
#define NAMES "diff: pipe=1(pipeline) target=2(rt-depth-attachment) state=3(dynamic-state-is-not-there) bias=4(depth-bias) stencil=5(stencil-front) mask=6(color-write) push=7(upload-content) desc=43(descriptor-bytes-set0) buf=227(pre-sync-kept-cpu-dirty) image=8(image-layout-asked-for) write=9(write-stages) after=10(marks-of-the-dynamic-state)"
static int TtReports(const wchar_t *run)
{
    static char lg[24000], plain[MTEXT], text[MTEXT], line[1200]; static Measure m; AutoReport r; SweepNames none = { 0 }; Buf log = { 0 }, body = { 0 }; int k, n, bad = 0; char f0[600];
    AutoJob *j = (AutoJob *)calloc(1, sizeof *j); if (!j) return 9277;
    /* field 1: through LaunchAutoReport, as it goes out */
    TtNew(); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = g_tt.c;
    AtJob(j, run, L"", L"Player");
    if (!TtRun("nb nb Mc nb nb cc")) bad = 9277;
    LaunchAutoReport(j->v, &g_tt.c, j->extra, &g_tt.s, NULL, 0);
    for (int i = 0; i < 300 && !bad && !g_atPost.calls; i++) Sleep(20);
    AcquireSRWLockExclusive(&g_autoLock); ReleaseSRWLockExclusive(&g_autoLock);
    {   Buf t = { 0 }; if (!bad && (g_atPost.calls != 1 || !AutoDecode(g_atPost.last.p, g_autoForm, 0, &t) || !strstr(t.p, " | try=check | try-n=2 | try-mt=0 | try-locked=check:crash | skipped="))) bad = 9277; free(t.p); }
    free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost);
    if (bad) { free(j); return bad; }

    /* every arm reaches us: on one day one report of each after a normal end, three in all, two of games without an arm */
    static const struct { const char *games; const wchar_t *state; const char *sent; } DAY[] = {
        { "nw nb gw nb nb", L"2|1|1|0,0,0,0", "11100" }, { "gw nb nb", L"2|1|1|0,0,0,0", "110" }, { "gc nb nb", L"1|2|0|0,0,0,0", "110" }, { "sw nb", L"2|1|1|0,0,0,0", "11" }, { "cb nb", L"2|0|1|0,0,0,0", "11" },      /* what locks its arm is a bad end here, too, however short it was */
        { "nb nw nb nw", L"2|0|1|0,0,0,0", "1100" }, { "nb nb nb", L"2|0|1|0,1,1,1", "100" }, { "nb nb Fc nb nw nb nw", L"0|0|0|0,0,0,0", "1010100" }, { "n- n- n-", L"2|0|1|0,0,0,0", "110" }, { "n- n- nb nw", L"2|0|1|0,0,0,0", "1110" },
        { "nb nw n- n-", L"2|0|1|0,0,0,0", "1110" }, { "nb nw nb cw cb fb fb nb", L"2|0|1|0,0,0,0", "11010100" } };      /* the last one: the same crash goes once, two after a bad end */
    for (int i = 0; i < (int)(sizeof DAY / sizeof DAY[0]) && !bad; i++) {
        wchar_t w[200];
        TtNew(); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = g_tt.c;
        _snwprintf(w, 200, L"v1.4-test1|%s|1,1,1,1", DAY[i].state); w[199] = 0; RegWriteStr(L"launch.try_state", w);
        for (int x = 0; DAY[i].sent[x] && !bad; x++) {
            const char one[3] = { DAY[i].games[3 * x], DAY[i].games[3 * x + 1], 0 }; const int was = g_atPost.calls;
            LaunchTriesSet(one[1] != '-'); if (!TtRun(one)) bad = 9277;
            g_ttRan = strchr("cfgst", one[0]) ? 5 : 600; LaunchAutoReport(j->v, &g_tt.c, j->extra, &g_tt.s, NULL, 0);
            for (int q = 0; q < 300 && (!RegReadStr(L"launch.report_due", w, 200) || w[0]); q++) Sleep(10);
            AcquireSRWLockExclusive(&g_autoLock); ReleaseSRWLockExclusive(&g_autoLock);
            const int out = g_atPost.calls - was;
            if (out != DAY[i].sent[x] - '0') { bad = 9277; if (g_tt.dump) printf("day %d, game %d: %d sent\n", i, x, out); }
        }
        free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost);
    }
    if (bad) { free(j); return bad; }

    /* field 4: a run with two windows; the two lines among them change none of the others, and of each the last one is there, letter by letter behind the sweep */
    for (int with = 0; with < 2; with++) {
        k = sprintf(lg, "memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB\r\n");
        for (int i = 0; i < 3; i++) {
            k += SelfTestWindow(lg + k, i == 1 ? 1890 : 1600, 89, "15.3", 15);
            if (!with) continue;
            sprintf(line, "0/%d | " NAMES " | drawn=61200 given-up=31 of=61234 | tables=3", 1000 + i); k += sprintf(lg + k, TT_LINE "\r\n", line); k += sprintf(lg + k, "%s x=%d\r\n", TT_HEAPS, 2 * i); k += sprintf(lg + k, "%s x=%d\r\n%s", TT_HEAPS, 2 * i + 1, i == 2 ? "draw-template: hits=1/2 (5" : "");
        }
        n = MeasureFind(lg, (size_t)k, &m); MeasureText(&m, NML, 1, with ? text : plain);
        if (n != (with ? 10 : 6) || m.none) bad = 9278;
    }
    sprintf(line, "0/%d | " NAMES " | drawn=61200 given-up=31 of=61234 | tables=3", 1002); k = sprintf(lg + 12000, TT_LINE "\n%s x=3\n%s x=4\n%s x=5", line, TT_HEAPS, TT_HEAPS, TT_HEAPS);   /* the last three, one behind the other */
    n = (int)strlen(plain); if (strncmp(text, plain, (size_t)n) || text[n] != '\n' || strcmp(text + n + 1, lg + 12000)) bad = 9278;
    k = sprintf(lg, "%s\n%s\r\n%s\r\n", TT_BYE, TT_OFF, TT_HEAPS); BufAdd(&log, lg, (size_t)k);      /* also what it says when it stays off */
    lstrcpynW(j->tries, L"try=check | try-n=1 | try-mt=0 | try-locked=desc:absent", 160);
    ZeroMemory(&r, sizeof r); AutoFill(&r, j, &log); AutoSweep(&r, &none, 1); AutoBody(&r, &AUTO_MADE, &body);
    if (AutoLeaks(&body, &AUTO_MADE, &none)) bad = 9278;
    {   /* a lost graphics device: what the driver says of it is in the log's end */
        static const char LOST[] = "gpu-last: newest: cs=db39121662e3ed4a x20\ndevice-fault-gds: [0x0]=0x59\ndevice-fault: result=0 addresses=2 vendors=1 description=x\n"
            "device-fault-address: type=ReadInvalid address=0x0000000512340000 precision=0x1000\ndevice-fault-address: type=InstructionPointerFault address=0x00000002000be7a0 precision=0x20\n--- Error ---\nNot implemented (result != vk::Result::eSuccess) in masterSemaphore.cpp:422\n";
        static const char *const TYPES[] = { "None", "ReadInvalid", "WriteInvalid", "ExecuteInvalid", "InstructionPointerUnknown", "InstructionPointerInvalid", "InstructionPointerFault" };
        AutoReport q; Buf e = { 0 }; char end[2000]; BufAdd(&e, LOST, sizeof LOST - 1);
        for (int i = 0; i < 7; i++) { sprintf(line, "device-fault-address: type=%s address=0x1234\n", TYPES[i]); BufAdd(&e, line, strlen(line)); }
        LaunchLogEnding(LOST, end, sizeof end); if (!strstr(end, "device-fault-address: type=ReadInvalid address=0x0000000512340000 precision=0x1000\n") || !strstr(end, "device-fault: result=0")) bad = 9278;
        ZeroMemory(&q, sizeof q); AutoFill(&q, j, &e); AutoSweep(&q, &none, 1);
        if (!q.f[5].p || !strstr(q.f[5].p, "device-fault-address: type=ReadInvalid address=0x0000000512340000 precision=0x1000") || !strstr(q.f[5].p, "type=InstructionPointerFault address=0x00000002000be7a0 precision=0x20") || strchr(q.f[5].p, '<')) { bad = 9278; if (g_tt.dump) printf("%s", q.f[5].p); }
        AutoFree(&q); free(e.p); }
    if (!r.f[3].p || !strstr(r.f[3].p, TT_OFF) || !strstr(r.f[3].p, TT_HEAPS)) bad = 9278;
    lstrcpynA(f0, r.f[0].p ? r.f[0].p : "", 600); if (!strstr(f0, " | try=check | try-n=1 | try-mt=0 | try-locked=desc:absent | skipped=0")) bad = 9277;
    AutoFree(&r); free(body.p); free(log.p); ZeroMemory(&body, sizeof body);
    if (!AtSwept(text, &none, 2, text)) bad = 9278;
    static const char *const NOT[] = { "draw-template: x C:\\Users\\Name\\x\n", "draw-template: 50%% x\n", "draw-template: %20 5%20\n", "descriptor-buffer: \"x\" 5%\n", "draw-template: a%b\n" };
    for (int i = 0; i < 5; i++) if (MeasureFind(NOT[i], strlen(NOT[i]), &m)) bad = 9278;
    j->tries[0] = 0; ZeroMemory(&r, sizeof r); ZeroMemory(&log, sizeof log); AutoFill(&r, j, &log); if (!strstr(r.f[0].p, " | try=none | try-n=0 | try-mt=? | skipped=0")) bad = 9277;
    AutoFree(&r); free(j);
    if (bad) return bad;

    /* the player's own report: one line, only when that game had an arm */
    static const struct { const char *games, *hand, *says; } REP[] = {
        { "nb", "", "  Speed-up tried in that game  base (game 1 of this kind)\r\n" }, { "nb nb Dc", "", "  Speed-up tried in that game  check (game 1 of this kind), locked: draw:diff\r\n" },
        { "nm", "KYTY_DRAW_TEMPLATE=1\n", "  Speed-up tried in that game  manual (launcher-env.txt)\r\n" }, { NULL, "", "" } };
    for (int i = 0; i < 4 && !bad; i++) for (int release = 0; release < 2; release++) {
        Buf t = { 0 };
        TtNew(); PutText(g_tt.envTxt, REP[i].hand);
        if (REP[i].games ? !TtRun(REP[i].games) : (LaunchTriesSet(0), !TtRun("n-"))) return 9279;
        if (release) g_ownVer = L"v1.4";
        TryReportLine(&t, g_tt.log); const char *is = t.p ? t.p : "";
        if (strcmp(is, release ? "" : REP[i].says)) { bad = 9279; if (g_tt.dump) printf("%s", is); }
        free(t.p);
    }
    return bad;
}

/* The page after a game whose window did not answer: that it was so, and no setting to turn off; what the log says goes before it. 9316 */
static int TtNoAnswer(void)
{
    static const char *const LOG[3] = { "Fork build x\n", "Fork build x\nfork-draws: the second drawing thread does not come back (x)\n", "Fork build x\nreturn from main = 0\n" };
    for (int i = 0; i < 3; i++) for (int release = 0; release < 2; release++) {
        wchar_t a[LADVICE], want[LWHY];
        TtNew(); if (TtGame(LOG[i], 0xCFFFFFFFu, 20) != TRY_BASE) return 9316;
        if (release) { g_ownVer = L"v1.4"; LaunchGetLastSession(&g_tt.s); }
        LaunchExitReason(0xCFFFFFFFul, want, LWHY); LaunchCrashAdvice(&g_tt.s, LRISK_MT | LRISK_FG | LRISK_GEAR, a, LADVICE);
        if (!g_tt.s.exitKnown || g_tt.s.exitCode != 0xCFFFFFFFu || g_tt.s.hint != LHINT_SAID || a[0] || !g_tt.s.why[0] || (wcscmp(g_tt.s.why, want) != 0) != (i == 1) || (i == 1 && !wcsstr(g_tt.s.why, L"Multi-thread rendering got stuck"))) return 9316;
    }
    return 0;
}

/* Games that lost their draw workers: little for or against an arm (TrySettle). The letters are TtLog's; "!" behind the arm: this game lost them, "?": only the "gt-fork:" line says so. */
static int TtLost(void)
{
    static const struct { const char *games; const wchar_t *says; int look; } LOST[] = {
        { "nb nb nc!", L"try=check | try-n=1 | try-mt=1", 0 }, { "nb nb nc?", L"try=check | try-n=1 | try-mt=1", 0 }, { "nb nb nc ", L"try=check | try-n=1 | try-mt=1", 1 },      /* no question about the picture */
        { "nb nb Fc!nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=1", 1 }, { "nb nb Ac!nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 }, { "nb nb Oc?nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 },      /* what a check game did not find, or found fine, without the workers says nothing about a game with them */
        { "nb nb cc!nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 }, { "nb nb cc?nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 }, { "nb nb fc!nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 }, { "nb nb gc!nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 }, { "nb nb tc!nb nb nc", L"try=check | try-n=2 | try-mt=1", 1 },      /* one bad end never is a lock */
        { "cb!nb nc", L"try=check | try-n=1 | try-mt=1", 1 }, { "nb nb Fc nb cw!nb nw", L"try=draw | try-n=2 | try-mt=1", 1 }, { "nb nb cc nb nb", L"try=base | try-n=4 | try-mt=1 | try-locked=check:crash", 0 },      /* (the last one: the workers are there) */
        { "nb nb Dc!nb nb nb", L"try=base | try-n=5 | try-mt=1 | try-locked=draw:diff", 0 }, { "nb nb Hc!nb nb", L"try=base | try-n=4 | try-mt=1 | try-locked=desc:diff", 0 }, { "nb nb Hc?nb nb", L"try=base | try-n=4 | try-mt=1 | try-locked=desc:diff", 0 },      /* a fault that was found is one */
        { "nb nb Rc!nb nb", L"try=base | try-n=4 | try-mt=1 | try-locked=draw:undrawn", 0 }, { "nb nb Fc nb Qw!nb nb", L"try=base | try-n=5 | try-mt=1 | try-locked=draw:undrawn", 0 }, { "nb nb Fc nb Bw!nb nw", L"try=draw | try-n=2 | try-mt=1", 1 },
        { "nb nb cc!nb nb cc!nb nb", L"try=base | try-n=6 | try-mt=1 | try-locked=check:crash", 0 }, { "nb nb Fc nb cw!nb gw!nb nb", L"try=base | try-n=6 | try-mt=1 | try-locked=draw:unseen", 0 },      /* bad ends clearly more often than without a speed-up are a lock */
        { "nb nb Fc nb cw!nb nw!nb nw", L"try=draw | try-n=3 | try-mt=1", 1 }, { "nb nb nc!nb nb Fc nb nw!nb nw!nb nw", L"try=draw | try-n=3 | try-mt=1", 1 },      /* losses alone are none */
        { "nb nb nc!nb nb nc!nb nb cc!nb nb nc", L"try=check | try-n=4 | try-mt=1", 1 },
        { "cb!cb!cc!cb!cb!cc!nb", L"try=base | try-n=5 | try-mt=1", 0 }, { "cb!cb!Fc cb!cw!cb!cw!cb!cw!nb", L"try=base | try-n=6 | try-mt=1", 0 },      /* nor bad ends that games without one have as often, */
        { "cb!nb cc!cb!nb cc!cb!nb cc!nb", L"try=base | try-n=7 | try-mt=1", 0 }, { "cb!nb cc!cb!nb cc!cb!nb cc!cb!nb cc!nb", L"try=base | try-n=9 | try-mt=1 | try-locked=check:crash", 0 },      /* but always against every second time is one, though these are as many: there are two games without for each check game */
        { "nb nb Wc!nb nb Wc!nb nb nc!nb nb Wc!nb nb Wc!nb nb nb", L"try=base | try-n=13 | try-mt=1 | try-locked=check:undecided", 0 }, { "nb nb Wc!nb nb Wc!nb nb nc!nb nb Wc!nb nb Fc nb nw", L"try=draw | try-n=1 | try-mt=1", 1 },      /* five without a decision, and it is over: */
        { "nb nb Sc!nb nb Sc!nb nb Sc!nb nb Sc!nb nb Sc!nb nb nb", L"try=base | try-n=13 | try-mt=1 | try-locked=check:undecided", 0 }, { "nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc!nb nb nb", L"try=base | try-n=13 | try-mt=1 | try-locked=check:undecided", 0 },      /* also when they were short: the limit of ten is for games that kept the workers */
        { "nb nb Sc!nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Sc nb nb Wc nb nb nb", L"try=base | try-n=17 | try-mt=1 | try-locked=check:undecided", 0 },
        { "cb!cb!cc!cb!cb!cc!cb!cb!cc!cb!cb!cc!cb!cb!cc!cb!cb!cb!", L"try=base | try-n=13 | try-mt=1 | try-locked=check:undecided", 0 } };      /* a PC on which every game ends so */
    static char log[60000], line[1200];
    for (int i = 0; i < (int)(sizeof LOST / sizeof LOST[0]); i++) {
        TtNew(); g_tt.mt = 1;
        for (const char *g = LOST[i].games; *g; g += g[2] ? 3 : 2) {
            const char w = g[0]; const int k = TtLog(log, w);
            if (g[2] == '!') sprintf(line, "fork-draws: the second drawing thread does not come back (stopping for: submit; its last wait: none). The game goes on without it: Multi-thread rendering is off until the next start.\nthread-stacks: the second drawing thread is stuck\n  Thread_Gpu: a::b\n");
            else sprintf(line, "gt-fork: s=30.0 frames=1620 draws=100 workers=%d off=%d given=0 | now=0/0\n", g[2] != '?' ? 2 : 1, g[2] == '?');
            memmove(log + strlen(line) + 13, log + 13, (size_t)k - 12); memcpy(log + 13, line, strlen(line));      /* behind "Fork build x" */
            const int arm = TtGame(log, w == 'c' ? 0xC0000005u : w == 't' ? 1 : w == 'g' ? STILL_ACTIVE : 0, w == 'W' ? 600 : w == 'S' ? 119 : 180);
            if (arm < 0 || "bdcw"[arm] != g[1] || (g[2] && g[2] != ' ' && g_tt.s.tryLook)) { if (g_tt.dump) printf("%s, at %s: arm %d\n", LOST[i].games, g, arm); return 9314; }
            if (!g[2]) break;
        }
        if (!TtFirst(LOST[i].says) || g_tt.s.tryLook != LOST[i].look) { if (g_tt.dump) printf("%s: look %d\n", LOST[i].games, g_tt.s.tryLook); return 9314; }
    }
    /* a crash and a difference in one check game: both count, with and without the workers; and the crash goes into the next version */
    for (int lost = 0; lost < 2; lost++) {
        TryState t; const int k = TtLog(log, 'H'); TtNew(); g_tt.mt = 1;
        if (!TtRun("nb nb")) return 9314;
        if (lost) sprintf(log + k, "gt-fork: s=30.0 frames=1620 draws=100 workers=1 off=1 given=0 | now=0/0\n");
        if (TtGame(log, 0xC0000005u, 180) != TRY_CHECK) return 9314;
        TryStateRead(&t, 1); if (t.lock[TRY_DESC] != TL_DIFF || t.lock[TRY_CHECK] != (lost ? TL_DIFF : TL_CRASH) || t.bad[TRY_CHECK] != lost) return 9314;
        TryStateRead(&t, 0); if (t.lock[TRY_DESC] || t.lock[TRY_CHECK] != (lost ? TL_NO : TL_CRASH)) return 9314;      /* the crash counts for both settings */
        g_ownVer = L"v1.4-test2"; TryStateRead(&t, 1); if (t.lock[TRY_DESC] != (lost ? TL_NO : TL_CRASH)) return 9314;
    }
    /* the same after two bad ends of games that lost the workers; one of them goes nowhere, and neither does what was counted */
    for (int bad = 1; bad < 3; bad++) {
        TryState t; TtNew(); g_tt.mt = 1;
        for (int i = 0; i < bad; i++) {
            if (!TtRun("nb nb")) return 9314;
            sprintf(log + TtLog(log, 'c'), "gt-fork: s=30.0 frames=1620 draws=100 workers=1 off=1 given=0 | now=0/0\n");
            if (TtGame(log, 0xC0000005u, 180) != TRY_CHECK || g_tt.s.tryOff != (i == 1)) return 9314;
        }
        TryStateRead(&t, 1); if (t.bad[TRY_CHECK] != bad || (t.lock[TRY_CHECK] == TL_CRASH) != (bad == 2)) return 9314;
        g_ownVer = L"v1.4-test2"; TryStateRead(&t, 1); if (t.bad[TRY_CHECK] || (t.lock[TRY_DESC] == TL_CRASH) != (bad == 2)) return 9314;
    }
    return 0;
}

static int SelfTestTries(const char *miniPatch)
{
    static wchar_t before[32768], after[32768];
    wchar_t tmp[MAX_PATH], name[64], root[MAX_PATH], p[MAX_PATH]; int bad;
    GetTempPathW(MAX_PATH, tmp); _snwprintf(name, 64, L"_ufc6-tries-%lu", GetCurrentProcessId()); name[63] = 0;
    JoinPath(root, MAX_PATH, tmp, name);
    BaseUpscaleFolders(root, 1); KytyEnv(before, 32768);
    LaunchConfig *c = &g_tt.c; const int dump = g_tt.dump; ZeroMemory(&g_tt, sizeof g_tt); g_tt.dump = dump;
    JoinPath(c->runDir, MAX_PATH, root, L"run"); JoinPath(c->gameDir, MAX_PATH, root, L"game"); JoinPath(c->dlssDir, MAX_PATH, root, L"dlss"); JoinPath(c->shaderDir, MAX_PATH, root, L"shaders"); wcscpy(c->userName, L"Player");
    JoinPath(g_tt.envTxt, MAX_PATH, c->runDir, L"launcher-env.txt");
    JoinPath(p, MAX_PATH, c->runDir, L"portheon-patch.json"); bad = !PutText(p, miniPatch);
    JoinPath(p, MAX_PATH, c->runDir, L"kyty_emulator.exe");   bad |= !PutText(p, "x");
    JoinPath(p, MAX_PATH, c->gameDir, L"eboot.bin");          bad |= !PutText(p, "x");
    g_dryStart = 1; g_testCores = 1; g_autoRan = &g_ttRan; g_tryDisk = TtDisk; g_skipAfterCrash = 0;
    bad = bad ? 9270 : TtChecks();
    if (!bad) bad = TtStates();
    if (!bad) bad = TtLost();
    if (!bad) bad = TtNoAnswer();
    if (!bad) bad = TtNone();
    if (!bad) bad = TtReports(c->runDir);
    if (g_tt.log[0]) DeleteFileW(g_tt.log);
    JoinPath(p, MAX_PATH, c->runDir, L"_Reports\\last-sent-report.txt"); DeleteFileW(p); JoinPath(p, MAX_PATH, c->runDir, L"_Reports"); RemoveDirectoryW(p);
    g_dryStart = 0; g_testCores = 0; g_autoRan = NULL; g_tryDisk = NULL; g_skipAfterCrash = 0; LaunchTriesAllow(0); LaunchAutoReportTest(0);
    KytyEnv(after, 32768); KytyEnvBack(before, after);
    BaseUpscaleFolders(root, 0);
    return bad;
}
