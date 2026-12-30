// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The self-test of tries.inc: made-up games, one after the other, with settings of its own. No game is started: LaunchStart stops before that (g_dryStart).
   9270 a start gives the game other switches than its arm has, or launcher-env.txt has not the last word     9271 the order of the games
   9272 what a check game is taken for                    9273 how a game is taken to have ended           9274 what a bad end locks, or the page after it
   9275 there is a try where there must be none           9276 a release sets a switch, or stores something
   9277 the first field of the report that goes by itself, and how many go in a day     9278 its measurements: the two lines, and that the others stay as they are
   9279 the report that a player makes                    (9280 to 9282: the row in Settings, the card after a crash and "The picture looked wrong", ui.cpp) */
#define TT_LINE "draw-template: hits=61234/80123 (76.4%%) entries=1812 us/hit=1.31 us/miss=4.02 submits/f=12.3 patch-buf=1.75 patch-img=12 verify-diff=%s | miss: not-indexed=3 stages=812 unsupported=1 too-large=2 no-entry=1201 pipeline=4 rt-meta=5 rt-dirty=6 img-dirty=7 feedback=8 | " \
    "buf: kept=120345 same=20456 full=9034 (vsharp=4000 written=2034 formatted=1 no-rebind=2 map-gen=3 buf-alive=4 cpu-dirty=3000 clamped0=5) | rt-meta: c-valid=1 c-desc=2 c-meta=3 c-gpudirty=4 c-dcc=5 c-keys=6 d-dlgen=7 d-gen=8 d-stale=9 | new: cx=60.1%% prog=2.0%% topo=0.0%% vtx=1.2%% img=30.4%% smp=0.5%% combo=5.0%%"
static const char TT_HEAPS[] = "descriptor-buffer: blocks=160246 reuse=83.1% written=5.21MiB | cache(buf=99.1% img=99.9% smp=100.0%) getDesc=812 | offsets(emit=61234 skip=22.0%) grows=0 verify-diff=0";
static const char TT_OFF[] = "draw-template: KYTY_DRAW_TEMPLATE=1 requires KYTY_DESCRIPTOR_BUFFER=1; staying off";
static const char TT_BYE[] = "Closed by the player\n";

static struct { LaunchConfig c; wchar_t env[32768], envTxt[MAX_PATH], log[MAX_PATH], first[160]; int games, dump; LaunchSession s; } g_tt;
static double g_ttRan;

static int TtArm(const wchar_t *env)                                     /* what the four switches of this environment are together, -1 = nothing that an arm has */
{
    static const char *const HAS[NTRIES] = { "0000", "1100", "1111", "1110" };      /* written down here once more, not taken from TRIES */
    static const wchar_t *const NAME[4] = { L"KYTY_DESCRIPTOR_BUFFER", L"KYTY_DEBUG_DESCRIPTOR_BUFFER", L"KYTY_DRAW_TEMPLATE", L"KYTY_VERIFY_DRAW_TEMPLATE" };
    for (int a = 0; a < NTRIES; a++) { int same = 1; for (int i = 0; i < 4; i++) same &= EnvIs(env, NAME[i], HAS[a][i] == '1' ? L"1" : NULL); if (same) return a; }
    return -1;
}
/* PLAY: which switches the game gets, as LaunchStart leaves them. -2 = it does not start. */
static int TtStart(void)
{
    int v[NLOPTS]; wchar_t msg[300];
    for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 0;
    if (LaunchStart(v, &g_tt.c, msg, 300)) return -2;                    /* (after a crash: the crash report run, unless LaunchSkipAfterCrash was called) */
    KytyEnv(g_tt.env, 32768);
    return TtArm(g_tt.env);
}
/* A whole game: PLAY, it starts with a log of its own, ends (code STILL_ACTIVE: nobody saw it) and the launcher looks at it. Returns the arm it had. */
static int TtGame(const char *log, DWORD code, double ran)
{
    wchar_t name[40]; Buf b = { 0 }; LaunchSkipAfterCrash(); const int arm = TtStart(), pick = TryPick(g_tt.envTxt, 0);
    if (g_tt.log[0]) DeleteFileW(g_tt.log);
    _snwprintf(name, 40, L"play_%d.log", ++g_tt.games); JoinPath(g_tt.log, MAX_PATH, g_tt.c.runDir, name);
    BufAdd(&b, log, strlen(log)); WriteBuf(g_tt.log, &b); free(b.p);
    g_ttRan = ran;
    RegWriteStr(L"launch.last_log", g_tt.log); AutoReportDue(g_tt.log); TryStarted(pick, g_tt.log); RegWriteDword(L"launch.last_exit", STILL_ACTIVE);
    LaunchGetLastSession(&g_tt.s);
    if (g_tt.s.tryOff) return -3;                                        /* not before its end */
    if (code != STILL_ACTIVE) RegWriteDword(L"launch.last_exit", code);
    LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s);
    LaunchTryEnded(&g_tt.s);                                             /* a second look changes nothing */
    TrySummary(g_tt.log, g_tt.first);
    return pick < NTRIES && pick != arm ? -4 : pick >= NTRIES && arm != 0 && pick != TRY_MANUAL ? -5 : pick;
}
static int TtFirst(const wchar_t *want) { if (wcscmp(g_tt.first, want)) { if (g_tt.dump) printf("%ls\n  not %ls\n", g_tt.first, want); return 0; } return 1; }

/* Many games in a row. what: how each one ends; the letter behind it: the arm it must have had.
   (a check game has 4 windows of 30 seconds in a fight if nothing else is said)
   n normal, c crash with a code, f a fatal error in the log and code 0, s ended itself, u nobody saw it, but the log has a normal end, g nobody saw it and the log just stops,
   F a check game that is fine, D one with a difference, M too few comparisons, T only 3 windows of a fight, W ten minutes in menus, Z no gt-where lines at all, A no line, O the engine stays off, L a difference only behind the last line, X nobody saw it and the log is gone
   P normal, and the player says that the picture was wrong
   arms: b d c w (draw) m (manual) - (none) */
static int TtRun(const char *what)
{
    static char log[8000]; char line[1200];
    for (int i = 0; what[i]; i += 3) {
        const char w = what[i]; const char *pair = w == 'D' ? "3/250000" : w == 'M' ? "0/99999" : w == 'T' || w == 'L' ? "0/250000" : w == 'W' || w == 'Z' ? "0/90000000" : "0/100000"; int k = sprintf(log, "Fork build x\n"), arm;
        if (w != 'O') k += sprintf(log + k, "%s\n", TT_HEAPS);
        if (w == 'O') k += sprintf(log + k, "%s\n", TT_OFF); else if (w != 'A') { sprintf(line, TT_LINE "\n", "0/7"); k += sprintf(log + k, "%s", line); sprintf(line, TT_LINE "\n", pair); k += sprintf(log + k, "%s", line); }
        for (int x = 0; x < (w == 'Z' ? 0 : w == 'W' ? 20 : 6); x++)     /* two of these six are menus */
            k += sprintf(log + k, "gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 | draws=%d disp=322 fps=54 looks=2670\n", w == 'W' ? 310 + x : x == 1 || x == 4 ? 999 : x == 5 && w == 'T' ? 400 : 1000 + 416 * x);
        if (w == 'L') k += sprintf(log + k, "draw-template verify-diff #1: bias: depth bias (tmpl=0x1 vs full=0x2)\n");
        if (w == 'f') k += sprintf(log + k, "--- Error ---\nsomething failed\n");
        if (w == 's') k += sprintf(log + k, "return from main = 0\n");
        if (!strchr("cfg", w)) sprintf(log + k, "%s", TT_BYE);
        if (w == 'X') {                                                  /* the log is taken away between the end and the look at it */
            wchar_t keep[MAX_PATH]; lstrcpynW(keep, g_tt.c.runDir, MAX_PATH);
            const int pick = TryPick(g_tt.envTxt, 0);
            TryStarted(pick, L"Z:\\no such folder\\x_play.log"); RegWriteStr(L"launch.last_log", L"Z:\\no such folder\\x_play.log"); RegWriteDword(L"launch.last_exit", STILL_ACTIVE);
            LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); arm = pick;
        } else arm = TtGame(log, w == 'c' ? 0xC0000005u : strchr("ugX", w) ? STILL_ACTIVE : 0, w == 'W' || w == 'Z' ? 600 : 120);
        if (w == 'P') { LaunchTryLooked(&g_tt.s); LaunchTryLooked(&g_tt.s); TrySummary(g_tt.log, g_tt.first); }
        if (arm < 0 || "bdcw-m"[arm] != what[i + 1]) { if (g_tt.dump) printf("%s\n  game %d (%c%c): arm %d\n", what, i / 3, w, what[i + 1], arm); return 0; }
        if (!what[i + 2]) break;
    }
    return 1;
}
/* From the very start: nothing is stored but the yes. */
static void TtNew(void) { LaunchAutoReportTest(3); LaunchAutoReportSet(1); LaunchTriesAllow(1); g_ttRan = 120; if (g_tt.log[0]) DeleteFileW(g_tt.log); g_tt.log[0] = 0; PutText(g_tt.envTxt, ""); }

static int TtStates(void)
{
    static const struct { const char *games; const wchar_t *says; int code; } RUNS[] = {
        { "nb", L"try=base | try-n=1", 9271 }, { "nb nd nd", L"try=desc | try-n=2", 9271 },
        { "nb nd nd Fc nb nw nd nb nw nd nb", L"try=base | try-n=4", 9271 },
        { "nb nd nd Mc", L"try=check | try-n=1", 9272 }, { "nb nd nd Mc nb nd Tc nb nd Fc nb nw", L"try=draw | try-n=1", 9272 },      /* not enough: again, not in every game */
        { "nb nd nd Wc nb nd Wc nb nd Zc nb nd Wc", L"try=check | try-n=4", 9272 }, { "nb nd nd Wc nb nd Fc nb nw", L"try=draw | try-n=1", 9272 },      /* menus never unlock it, however long and however much is compared */
        { "nb nd nd Fc nb Pw nb nd nb nd", L"try=desc | try-n=4 | try-locked=draw:look", 9274 }, { "nb Pd nb nb", L"try=base | try-n=3 | try-locked=desc:look", 9274 }, { "nb nd nd Fc nb nw Pd nb nb", L"try=base | try-n=4 | try-locked=desc:look", 9274 },
        { "nb nd nd Fc nb cw nb Pd nb", L"try=base | try-n=4 | try-locked=desc:look,draw:crash", 9274 }, { "Pb nd nd Pc nb nw", L"try=draw | try-n=1", 9274 },      /* not in a game without one, nor in a check game, whose picture is made the normal way */
        { "nb nd nd Dc nb nd nb nd", L"try=desc | try-n=4 | try-locked=draw:diff", 9272 }, { "nb nd nd Lc nb nd", L"try=desc | try-n=3 | try-locked=draw:diff", 9272 },
        { "nb nd nd Ac nb nd", L"try=desc | try-n=3 | try-locked=check:absent", 9272 }, { "nb nd nd Oc nb nb", L"try=base | try-n=3 | try-locked=desc:absent", 9272 },
        { "cb cb nb cd nb nb nb", L"try=base | try-n=6 | try-locked=desc:crash", 9274 },                 /* a crash in a game without a try: the same again */
        { "nb nd cd nb nb", L"try=base | try-n=3 | try-locked=desc:crash", 9274 }, { "nb nd nd cc nb nd nb", L"try=base | try-n=3 | try-locked=check:crash", 9274 },
        { "nb nd nd Fc nb cw nb nd nb nd", L"try=desc | try-n=4 | try-locked=draw:crash", 9274 }, { "nb nd nd Fc nb nw cd nb nb", L"try=base | try-n=4 | try-locked=desc:crash", 9274 },
        { "nb nd nd Dc nb cd nb nb", L"try=base | try-n=4 | try-locked=desc:crash,draw:diff", 9274 },
        { "nb fd nb nb", L"try=base | try-n=3 | try-locked=desc:crash", 9273 }, { "nb sd nb nb", L"try=base | try-n=3 | try-locked=desc:crash", 9273 }, { "nb gd nb", L"try=base | try-n=2 | try-locked=desc:crash", 9273 },
        { "ub ud ud nc", L"try=check | try-n=1", 9273 }, { "gb gb sb fb nb", L"try=base | try-n=5", 9273 }, { "nb Xd nd nd", L"try=desc | try-n=3", 9273 } };
    for (int i = 0; i < (int)(sizeof RUNS / sizeof RUNS[0]); i++) { TtNew(); if (!TtRun(RUNS[i].games) || !TtFirst(RUNS[i].says)) return RUNS[i].code; }

    /* the page after such a game, and only after it */
    TtNew(); if (!TtRun("nb") || g_tt.s.tryOff || !TtRun("cd") || !g_tt.s.tryOff) return 9274;
    {   wchar_t a[LADVICE]; LaunchCrashAdvice(&g_tt.s, LRISK_MT | LRISK_FG | LRISK_GEAR, a, LADVICE);
        if (!wcsstr(a, L"speed-up") || !wcsstr(a, L"is off on this PC now") || wcsstr(a, L"Multi-thread") || wcsstr(a, L"turn")) return 9274;
        LaunchGetLastSession(&g_tt.s); if (!g_tt.s.tryOff || g_tt.s.exitCode != 0xC0000005u) return 9274;      /* also when the launcher starts again */
        if (!TtRun("cb") || g_tt.s.tryOff) return 9274;                  /* without a try it is the setting again */
        LaunchCrashAdvice(&g_tt.s, LRISK_MT, a, LADVICE); if (wcsstr(a, L"speed-up")) return 9274; }

    /* "The picture looked wrong": to be said only of the last game, and of one with another picture that ended normally */
    {   static const struct { const char *games; int look; } LOOK[] = { { "nb", 0 }, { "nb nd", 1 }, { "nb ud", 1 }, { "nb Pd", 2 }, { "nb cd", 0 }, { "nb gd", 0 }, { "nb nd nd Fc", 0 }, { "nb nd nd Fc nb nw", 1 }, { "nb nd nd Fc nb Pw", 2 }, { "nb nd nd Fc nb nw nd nb", 0 } };
        for (int i = 0; i < (int)(sizeof LOOK / sizeof LOOK[0]); i++) {
            TtNew(); if (!TtRun(LOOK[i].games) || g_tt.s.tryLook != LOOK[i].look) return 9274;
            LaunchGetLastSession(&g_tt.s); if (g_tt.s.tryLook != LOOK[i].look) return 9274;                /* also when the launcher starts again */
            RegWriteStr(L"launch.last_log", L"a game after it"); LaunchGetLastSession(&g_tt.s); LaunchTryLooked(&g_tt.s); if (g_tt.s.tryLook) return 9274; }
        TtNew(); if (!TtRun("nb nd")) return 9274;
        g_ownVer = L"v1.4-test2"; LaunchGetLastSession(&g_tt.s); LaunchTryLooked(&g_tt.s); if (g_tt.s.tryLook) return 9274; }      /* another version's game */

    /* a next version starts from the beginning; the last game of the old one says nothing about it */
    TtNew(); if (!TtRun("nb nd nd Dc cb")) return 9271;
    g_ownVer = L"v1.4-test10"; if (!TtRun("nb nd") || !TtFirst(L"try=desc | try-n=1")) return 9271;
    TtNew(); if (!TtRun("nb")) return 9271;
    {   wchar_t p[MAX_PATH]; JoinPath(p, MAX_PATH, g_tt.c.runDir, L"old.log"); PutText(p, "x\n"); TryStarted(TRY_DESC, p); RegWriteStr(L"launch.last_log", p); RegWriteDword(L"launch.last_exit", 5);
        g_ownVer = L"v1.4-test2"; LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); DeleteFileW(p);
        if (g_tt.s.tryOff || !TtRun("nb nd")) return 9271; }

    /* what is stored is broken: from the start, never an arm out of the blue */
    static const wchar_t *const BROKEN[] = { L"", L"v1.4-test1", L"v1.4-test1|", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1", L"v1.4-test1|3|0|1|0,0,0,0|1,1,1,1", L"v1.4-test1|2|3|1|0,0,0,0|1,1,1,1", L"v1.4-test1|2|1|1|0,0,0,9|1,1,1,1", L"v1.4-test1|2|1|1|1,0,0,0|1,1,1,1",
        L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1x", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,99999999999", L"v1.4-test|2|1|1|0,0,0,0|1,1,1,1", L"v1.4-test1|-1|1|1|0,0,0,0|1,1,1,1", L"v1.4-test10|2|1|1|0,0,0,0|1,1,1,1" };
    for (int i = 0; i < (int)(sizeof BROKEN / sizeof BROKEN[0]); i++) { TtNew(); RegWriteStr(L"launch.try_state", BROKEN[i]); if (!TtRun("nb nd")) return 9271; }
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|1|0,0,0,0|1,1,1,1"); if (!TtRun("nw nd")) return 9271;
    TtNew(); RegWriteStr(L"launch.try_state", L"v1.4-test1|2|1|0|0,0,0,0|1,1,1,1"); if (!TtRun("nd nb")) return 9271;      /* "draw" never without a check that was fine */
    return 0;
}

/* The lines of a check game, by themselves. */
static int TtChecks(void)
{
    static const struct { const char *end; int windows; const char *draws; int is; } CHECKS[] = {
        { "0/100000", 4, "1000", TC_FINE }, { "0/99999", 40, "1500", TC_MORE }, { "0/100000", 3, "1500", TC_MORE }, { "0/100000", 4, "999", TC_MORE }, { "0/90000000", 20, "310", TC_MORE }, { "0/90000000", 0, "", TC_MORE }, { "0/90000000", 20, "?", TC_MORE },
        { "1/100000", 4, "1500", TC_DIFF }, { "1/7", 0, "", TC_DIFF }, { "0/18000000000000000000", 4, "1500", TC_FINE },
        { "0/100000 | diff: none | tables=3 MiB=178.4", 4, "1500", TC_FINE }, { "9/100000 | diff: bias=2 push=7 | tables=3 MiB=178.4", 4, "1500", TC_DIFF }, { "0/", 4, "1500", TC_MORE }, { "/100000", 4, "1500", TC_MORE }, { "0", 4, "1500", TC_MORE }, { "?/?", 4, "1500", TC_MORE } };
#define TT_WHERE "gt-where: first=1 | draws=1500 looks=1\n"
#define TT_FIGHT TT_WHERE TT_WHERE TT_WHERE TT_WHERE
    static char t[8000]; Buf b = { t, 0, 0 }; int k;
    for (int i = 0; i < (int)(sizeof CHECKS / sizeof CHECKS[0]); i++) {
        k = sprintf(t, "gt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\r\n" TT_LINE "\r\n", "0/9"); k += sprintf(t + k, TT_LINE "\r\nx\r\n", CHECKS[i].end);
        for (int x = 0; x < CHECKS[i].windows; x++) k += sprintf(t + k, "gt-where: first=1 | draws=%s disp=1500 looks=1\r\n", CHECKS[i].draws);
        b.n = (size_t)k;
        if (TryCheck(&b, 600) != CHECKS[i].is) { if (g_tt.dump) printf("check %d\n", i); return 9272; }
    }
#define TT(text) (b.n = (size_t)sprintf(t, "%s", text), &b)
    k = sprintf(t, TT_FIGHT "draw-template: new=5 verify-diff=0/123456 hits=1/2\n"); b.n = (size_t)k; if (TryCheck(&b, 120) != TC_FINE) return 9272;            /* the names count, not the order */
    k = sprintf(t, TT_FIGHT "draw-template: a=1 verify-diff=0/200000\ndraw-template: a=1 verify-diff=2/2000"); b.n = (size_t)k; if (TryCheck(&b, 120) != TC_FINE) return 9272;      /* a line that is not finished */
    k = sprintf(t, "descriptor-buffer: x verify-diff=0/200000\nx draw-template: verify-diff=0/200000\n"); b.n = (size_t)k; if (TryCheck(&b, 120) != TC_ABSENT) return 9272;      /* not its line */
    if (TryCheck(TT("x\n"), 119) != TC_MORE || TryCheck(TT("x\n"), 120) != TC_NOTHING || TryCheck(TT("descriptor-buffer: x\n"), 120) != TC_ABSENT) return 9272;
    k = sprintf(t, "%s\n", TT_OFF); b.n = (size_t)k; if (TryCheck(&b, 5) != TC_NOTHING) return 9272;
    b.n = 0; if (TryCheck(&b, 5) != TC_MORE || TryCheck(&b, 500) != TC_NOTHING) return 9272;
    b.p = NULL; if (TryCheck(&b, 5) != TC_MORE) return 9272;
    b.p = t;
    if (TryEnding(TT("Closed by the player\n"), 0, 0) != TE_NORMAL || TryEnding(TT("x\n"), 0, 0) != TE_BAD || TryEnding(TT("x\n"), 1, 0) != TE_NORMAL || TryEnding(TT(TT_BYE), 1, 1) != TE_BAD || TryEnding(NULL, 0, 0) != TE_UNKNOWN ||
        TryEnding(NULL, 1, 0) != TE_NORMAL || TryEnding(NULL, 1, 3) != TE_BAD || TryEnding(TT("--- Fatal Error ---\nx\nClosed by the player\n"), 1, 0) != TE_BAD || TryEnding(TT("Last words (round 1): x\n"), 1, 0) != TE_BAD ||
        TryEnding(TT("return from main = 0\nClosed by the player\n"), 1, 0) != TE_BAD || TryEnding(TT("say: Closed by the player\n"), 0, 0) != TE_BAD) return 9273;
#undef TT
    return 0;
}

/* No try at all, and what the player set by hand. Behind each the state is where it was: the next game is the one that was due. */
static int TtNone(void)
{
    static const char *const HAND[] = { "KYTY_DRAW_TEMPLATE=1\n", "KYTY_VERIFY_DRAW_TEMPLATE=0\n", "# x\nKYTY_WIN_POWER=1\r\nkyty_descriptor_buffer=1\r\n", "KYTY_DEBUG_DESCRIPTOR_BUFFER=\n" };
    static const char *const NOHAND[] = { "", "# KYTY_DRAW_TEMPLATE=1\n", "KYTY_WIN_POWER=0\nKYTY_DRAW_TEMPLATES=1\n", "KYTY_DRAW_TEMPLATE\n" };
    DWORD d; TryState t; wchar_t w[200], was[200];
#define SAME() (RegReadStr(L"launch.try_state", w, 200) && !wcscmp(w, was))
    TtNew(); if (!TtRun("nb nd") || !RegReadStr(L"launch.try_state", was, 200)) return 9271;
    LaunchTriesSet(0); if (LaunchTriesOn() || !TtRun("n- c-") || !TtFirst(L"try=none | try-n=0") || g_tt.s.tryOff || !SAME()) return 9275;
    LaunchTriesSet(1); LaunchTriesAllow(0); if (!TtRun("n- c-") || !SAME()) return 9275;                 /* --readonly, --demo, --script */
    LaunchTriesAllow(1); LaunchAutoReportSet(0); if (!TtRun("n- c-") || !SAME()) return 9275;
    LaunchAutoReportSet(1);
    RegWriteDword(L"launch.last_exit", 5); RegWriteDword(L"launch.after_crash", 0); if (!LaunchAfterCrashPending() || TtStart() != 0 || TryPick(g_tt.envTxt, 1) != TRY_NONE) return 9275;      /* the crash report run */
    if (!EnvIs(g_tt.env, L"KYTY_DEBUG_GPU_CHECKPOINTS", L"1")) return 9275;                              /* (it was one) */
    LaunchSkipAfterCrash(); if (TtStart() != TRY_DESC || !SAME()) return 9275;                           /* and the same start without it */
    RegWriteDword(L"launch.last_exit", 0);
    for (int i = 0; i < 4; i++) {
        PutText(g_tt.envTxt, HAND[i]);
        if (TtGame("x\n", 5, 500) != TRY_MANUAL || !TtFirst(L"try=manual | try-n=0") || g_tt.s.tryOff || !SAME()) return 9275;
        if (!EnvIs(g_tt.env, L"KYTY_DRAW_TEMPLATE", i == 0 ? L"1" : NULL) || !EnvIs(g_tt.env, L"KYTY_VERIFY_DRAW_TEMPLATE", i == 1 ? L"0" : NULL) || !EnvIs(g_tt.env, L"KYTY_DEBUG_DESCRIPTOR_BUFFER", NULL)) return 9270;      /* what the file says, and nothing beside it */
    }
    RegWriteDword(L"launch.last_exit", 0);
    for (int i = 0; i < 4; i++) { PutText(g_tt.envTxt, NOHAND[i]); if (TtStart() != TRY_DESC) return 9270; }
    PutText(g_tt.envTxt, "");
    if (!TtRun("nd Fc nb nw")) return 9275;                              /* it goes on where it was */

    /* switched off in the middle: a game that has a try crashes after the player said no: it stays off all the same */
    for (int how = 0; how < 2; how++) {
        TtNew(); if (!TtRun("nb") || TtStart() != TRY_DESC) return 9275;
        TryStarted(TRY_DESC, g_tt.log); RegWriteDword(L"launch.last_exit", STILL_ACTIVE); LaunchGetLastSession(&g_tt.s);
        if (how) LaunchTriesSet(0); else LaunchAutoReportSet(0);
        RegWriteDword(L"launch.last_exit", 3); LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); if (!g_tt.s.tryOff) return 9275;
        LaunchAutoReportSet(1); LaunchTriesSet(1); TryStateRead(&t); if (t.lock[TRY_DESC] != TL_CRASH || !TtRun("nb nb")) return 9275;
    }
    /* the launcher was closed and opened again while the game runs: nothing is decided, and a second start gets no try */
    TtNew(); if (!TtRun("nb") || !PutText(g_tt.log, "x\n")) return 9275;
    {   HANDLE h = CreateFileW(g_tt.log, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); if (h == INVALID_HANDLE_VALUE) return 9275;
        TryStarted(TRY_DESC, g_tt.log); RegWriteDword(L"launch.last_exit", STILL_ACTIVE); LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); TryStateRead(&t);
        const int bad = g_tt.s.tryOff || t.lock[TRY_DESC] || TryPick(g_tt.envTxt, 0) != TRY_NONE || TtStart() != 0;
        CloseHandle(h); if (bad) return 9275;
        RegWriteStr(L"launch.last_log", L"another"); RegWriteDword(L"launch.last_exit", 0);              /* a game was started since: this one's end is in its own log */
        LaunchGetLastSession(&g_tt.s); LaunchTryEnded(&g_tt.s); TryStateRead(&t); if (g_tt.s.tryOff || t.lock[TRY_DESC] != TL_CRASH) return 9275; }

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
static int TtReports(const wchar_t *run)
{
    static char lg[24000], plain[MTEXT], text[MTEXT], line[1200]; static Measure m; AutoReport r; SweepNames none = { 0 }; Buf log = { 0 }, body = { 0 }; int k, n, bad = 0; char f0[600];
    AutoJob *j = (AutoJob *)calloc(1, sizeof *j); if (!j) return 9277;
    /* field 1: through LaunchAutoReport, as it goes out */
    TtNew(); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = g_tt.c;
    AtJob(j, run, L"", L"Player");
    if (!TtRun("nb nd cd")) bad = 9277;
    LaunchAutoReport(j->v, &g_tt.c, j->extra, &g_tt.s, NULL, 0);
    for (int i = 0; i < 300 && !bad && !g_atPost.calls; i++) Sleep(20);
    AcquireSRWLockExclusive(&g_autoLock); ReleaseSRWLockExclusive(&g_autoLock);
    {   Buf t = { 0 }; if (!bad && (g_atPost.calls != 1 || !AutoDecode(g_atPost.last.p, g_autoForm, 0, &t) || !strstr(t.p, " | try=desc | try-n=2 | try-locked=desc:crash | skipped="))) bad = 9277; free(t.p); }
    free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost);
    if (bad) { free(j); return bad; }

    /* every arm reaches us: on one day one report of each after a normal end, three in all, two of games without an arm */
    static const struct { const char *games; const wchar_t *state; const char *sent; } DAY[] = {
        { "nb nw nd nb", L"2|0|1|0,0,0,0", "1110" }, { "nb nb nb", L"2|0|1|0,1,1,1", "100" }, { "nb nd nd Fc nb nw", L"0|0|0|0,0,0,0", "110100" }, { "n- n- n-", L"2|0|1|0,0,0,0", "110" }, { "n- n- nb nw", L"2|0|1|0,0,0,0", "1110" },
        { "nb nw n- n-", L"2|0|1|0,0,0,0", "1110" }, { "nb nw cd cb fb fb nb", L"2|0|1|0,0,0,0", "1110100" } };      /* the last one: the same crash goes once, two after a bad end */
    for (int i = 0; i < (int)(sizeof DAY / sizeof DAY[0]) && !bad; i++) {
        wchar_t w[200];
        TtNew(); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = g_tt.c;
        _snwprintf(w, 200, L"v1.4-test1|%s|1,1,1,1", DAY[i].state); w[199] = 0; RegWriteStr(L"launch.try_state", w);
        for (int x = 0; DAY[i].sent[x] && !bad; x++) {
            const char one[3] = { DAY[i].games[3 * x], DAY[i].games[3 * x + 1], 0 }; const int was = g_atPost.calls;
            LaunchTriesSet(one[1] != '-'); if (!TtRun(one)) bad = 9277;
            g_ttRan = 600; LaunchAutoReport(j->v, &g_tt.c, j->extra, &g_tt.s, NULL, 0);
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
            sprintf(line, "0/%d | diff: none | tables=3", 1000 + i); k += sprintf(lg + k, TT_LINE "\r\n", line); k += sprintf(lg + k, "%s\r\n%s", TT_HEAPS, i == 2 ? "draw-template: hits=1/2 (5" : "");
        }
        n = MeasureFind(lg, (size_t)k, &m); MeasureText(&m, NML, 1, with ? text : plain);
        if (n != (with ? 8 : 6) || m.none) bad = 9278;
    }
    sprintf(line, "0/%d | diff: none | tables=3", 1002); k = sprintf(lg + 12000, TT_LINE "\n%s", line, TT_HEAPS);
    n = (int)strlen(plain); if (strncmp(text, plain, (size_t)n) || text[n] != '\n' || strcmp(text + n + 1, lg + 12000)) bad = 9278;
    k = sprintf(lg, "%s\n%s\r\n%s\r\n", TT_BYE, TT_OFF, TT_HEAPS); BufAdd(&log, lg, (size_t)k);      /* also what it says when it stays off */
    lstrcpynW(j->tries, L"try=check | try-n=1 | try-locked=desc:absent", 160);
    ZeroMemory(&r, sizeof r); AutoFill(&r, j, &log); AutoSweep(&r, &none, 1); AutoBody(&r, &AUTO_MADE, &body);
    if (AutoLeaks(&body, &AUTO_MADE, &none)) bad = 9278;
    if (!r.f[3].p || !strstr(r.f[3].p, TT_OFF) || !strstr(r.f[3].p, TT_HEAPS)) bad = 9278;
    lstrcpynA(f0, r.f[0].p ? r.f[0].p : "", 600); if (!strstr(f0, " | try=check | try-n=1 | try-locked=desc:absent | skipped=0")) bad = 9277;
    AutoFree(&r); free(body.p); free(log.p); ZeroMemory(&body, sizeof body);
    if (!AtSwept(text, &none, 2, text)) bad = 9278;
    static const char *const NOT[] = { "draw-template: x C:\\Users\\Name\\x\n", "draw-template: 50%% x\n", "draw-template: %20 5%20\n", "descriptor-buffer: \"x\" 5%\n", "draw-template: a%b\n" };
    for (int i = 0; i < 5; i++) if (MeasureFind(NOT[i], strlen(NOT[i]), &m)) bad = 9278;
    j->tries[0] = 0; ZeroMemory(&r, sizeof r); ZeroMemory(&log, sizeof log); AutoFill(&r, j, &log); if (!strstr(r.f[0].p, " | try=none | try-n=0 | skipped=0")) bad = 9277;
    AutoFree(&r); free(j);
    if (bad) return bad;

    /* the player's own report: one line, only when that game had an arm */
    static const struct { const char *games, *hand, *says; } REP[] = {
        { "nb", "", "  Speed-up tried in that game  base (game 1 of this kind)\r\n" }, { "nb nd nd Dc", "", "  Speed-up tried in that game  check (game 1 of this kind), locked: draw:diff\r\n" },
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
    g_dryStart = 1; g_autoRan = &g_ttRan; g_skipAfterCrash = 0;
    bad = bad ? 9270 : TtChecks();
    if (!bad) bad = TtStates();
    if (!bad) bad = TtNone();
    if (!bad) bad = TtReports(c->runDir);
    if (g_tt.log[0]) DeleteFileW(g_tt.log);
    JoinPath(p, MAX_PATH, c->runDir, L"_Reports\\last-sent-report.txt"); DeleteFileW(p); JoinPath(p, MAX_PATH, c->runDir, L"_Reports"); RemoveDirectoryW(p);
    g_dryStart = 0; g_autoRan = NULL; g_skipAfterCrash = 0; LaunchTriesAllow(0); LaunchAutoReportTest(0);
    KytyEnv(after, 32768); KytyEnvBack(before, after);
    BaseUpscaleFolders(root, 0);
    return bad;
}
