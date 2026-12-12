/* UFC 6 Cheats v5 (2026-11-17) - backend. An external trainer for EA SPORTS UFC 6 (PPSA23566, game 01.005 / 01.006)
   running in PORTHEON. Career mode, offline.

   Nothing of PORTHEON or the game is touched on disk. While the game's engine process runs, one worker thread here
   (the only code that ever touches the game) does two things:
   - code cheats: a few bytes of the game's own code (it runs natively at guest base 0x900000000 + eboot VA), written
     only where the bytes there are exactly the expected ones, and put back when a cheat is switched off;
   - move levels: the int level[195] array of the career's FighterGrowthManager object.

   What the audit of 2026-11-16 changed (19 + 23 findings, each re-checked by a second reader):
   - Every write happens with the game suspended AND only when no game thread stands inside the bytes that change
     (thread contexts are read; otherwise resume, wait, retry). Suspending alone left threads parked mid-patch.
   - The bytes are compared again while the game is suspended, right before writing.
   - A hook's code cave is written when switching on and never removed: a thread may still be inside it.
   - The practice flags the two fight cheats hold at 1 are set back to 0 when they are switched off.
   - A cheat that was already on when the game appeared and that the user did not tick (PORTHEON's own infinite
     stamina / no damage use the same bytes) is shown as PORTHEON's and left alone.
   - A failed write is reported as such and retried with a growing pause, not every tick.
   - Ticks are saved by cheat name, so a new version with more cheats cannot switch on the wrong ones.
   - The search for the move data reads only pages the game has in memory, in slices between ticks; the object must
     also have its slot table filled (182 entries), which rules out dead and half-built copies; all levels are written
     in one write with the game suspended.
   Self-check: UFC6-Cheats.exe --selftest (exit code 0 = passed; else step*100 + cheat index). */
#define _CRT_SECURE_NO_WARNINGS
#include "core.h"
#include <tlhelp32.h>
#include <psapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

typedef char assert_cheats_fit[NCHEATS <= 32 ? 1 : -1];
#define GUEST_BASE 0x900000000ULL
#ifdef UFC6_PUBLIC
#define REG_KEY    L"Software\\UFC6-Kyty-Launcher"   /* the public build keeps its own settings (cheats start off) */
#else
#define REG_KEY    L"Software\\UFC6-Cheats"
#endif
#define ST_STALE   100                 /* internal: every window is cleanly ours or the game's, but not all alike */

/* ---------------------------------------------------------------- bytes */
static int Hex(const char *s, unsigned char *out, int cap)
{
    int n = 0;
    for (; s[0] && s[1]; s += 2, n++) {
        unsigned v;
        if (n >= cap || sscanf(s, "%2x", &v) != 1) return -1;
        out[n] = (unsigned char)v;
    }
    return n;
}
static int OnBytes(const Win *w, unsigned value, unsigned char *b)
{
    int n = Hex(w->on, b, WMAX);
    if (n > 0 && w->imm1 >= 0) memcpy(b + w->imm1, &value, 4);
    if (n > 0 && w->imm2 >= 0) memcpy(b + w->imm2, &value, 4);
    return n;
}
enum { WS_OFF, WS_ON, WS_ONOTHER, WS_ALT, WS_DIFF, WS_UNREAD };
/* what the n bytes read from one window are: the game's, ours, ours with another amount, an older version's, or neither */
static int WinState(const unsigned char *cur, int n, const Win *w, unsigned value)
{
    unsigned char a[WMAX], b[WMAX], m[WMAX];
    if (Hex(w->off, a, WMAX) != n || OnBytes(w, value, b) != n) return WS_DIFF;
    if (!memcmp(cur, a, n)) return WS_OFF;
    if (!memcmp(cur, b, n)) return WS_ON;
    if (w->imm1 >= 0 || w->imm2 >= 0) {
        memcpy(m, cur, n);
        if (w->imm1 >= 0) memcpy(m + w->imm1, b + w->imm1, 4);
        if (w->imm2 >= 0) memcpy(m + w->imm2, b + w->imm2, 4);
        if (!memcmp(m, b, n)) return WS_ONOTHER;
    }
    if (w->alt[0] && Hex(w->alt, a, WMAX) == n && !memcmp(cur, a, n)) return WS_ALT;
    return WS_DIFF;
}
/* the cheat's state from its windows' states. *hookOn: every window that is not a kept cave holds some form of our bytes */
static int Classify(const Cheat *c, const int *ws, int *hookOn)
{
    int off = 0, on = 0, ours = 0, live = 0, caveOk = 1;
    for (int i = 0; i < c->nwin; i++) {
        if (ws[i] == WS_UNREAD) { if (hookOn) *hookOn = 0; return ST_WAIT; }
        if (ws[i] == WS_DIFF) { if (hookOn) *hookOn = 0; return ST_DIFF; }
    }
    for (int i = 0; i < c->nwin; i++) {
        if (c->w[i].keep) { if (ws[i] != WS_ON) caveOk = 0; continue; }
        live++; off += ws[i] == WS_OFF; on += ws[i] == WS_ON; ours += ws[i] != WS_OFF;
    }
    if (hookOn) *hookOn = live && ours == live;
    if (off == live) return ST_OFF;                    /* a cave left behind does not count */
    if (on == live && caveOk) return ST_ON;
    return ST_STALE;
}
static int CheatState(HANDLE h, unsigned long long base, int ci, unsigned value, int *hookOn)
{
    const Cheat *c = &CHEATS[ci]; int ws[NWMAX];
    for (int i = 0; i < c->nwin; i++) {
        unsigned char cur[WMAX]; SIZE_T got = 0; int n = (int)strlen(c->w[i].off) / 2;
        if (n <= 0 || n > WMAX) ws[i] = WS_DIFF;
        else if (!ReadProcessMemory(h, (LPCVOID)(ULONG_PTR)(base + c->w[i].va), cur, n, &got) || got != (SIZE_T)n) ws[i] = WS_UNREAD;
        else ws[i] = WinState(cur, n, &c->w[i], value);
    }
    return Classify(c, ws, hookOn);
}
/* first and last index where two byte strings differ; FALSE when they are equal */
static BOOL DiffSpan(const unsigned char *a, const unsigned char *b, int n, int *first, int *last)
{
    int f = -1, l = -1;
    for (int i = 0; i < n; i++) if (a[i] != b[i]) { if (f < 0) f = i; l = i; }
    *first = f; *last = l;
    return f >= 0;
}
static BOOL InSpans(unsigned long long rip, unsigned long long (*span)[2], int n)
{
    for (int k = 0; k < n; k++) if (rip >= span[k][0] && rip <= span[k][1]) return TRUE;
    return FALSE;
}

/* ---------------------------------------------------------------- writing into the game */
typedef LONG (NTAPI *NtProcFn)(HANDLE);
typedef LONG (NTAPI *NtNextFn)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
static NtProcFn g_susp, g_resu; static NtNextFn g_next;
static BOOL IsSelf(HANDLE h) { return GetProcessId(h) == GetCurrentProcessId(); }
static void NtInit(void)
{
    HMODULE n = GetModuleHandleW(L"ntdll.dll");
    g_susp = (NtProcFn)(void *)GetProcAddress(n, "NtSuspendProcess");
    g_resu = (NtProcFn)(void *)GetProcAddress(n, "NtResumeProcess");
    g_next = (NtNextFn)(void *)GetProcAddress(n, "NtGetNextThread");
}
/* stops or restarts every thread of the game; FALSE when it could not be stopped (then nothing is written) */
static BOOL Freeze(HANDLE h, BOOL stop)
{
    if (IsSelf(h)) return TRUE;                        /* the self-check works on our own memory */
    if (!g_susp || !g_resu) return FALSE;
    return (stop ? g_susp : g_resu)(h) >= 0;
}
/* with the game suspended: does any of its threads stand inside one of the spans? Reading a thread's context also
   waits until that thread has really stopped (suspension is asynchronous). */
static BOOL ThreadInside(HANDLE h, unsigned long long (*span)[2], int n)
{
    HANDLE t = NULL, nx; BOOL in = FALSE;
    if (IsSelf(h) || !g_next || !n) return FALSE;
    while (!in && g_next(h, t, THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &nx) >= 0) {
        CONTEXT c;
        if (t) CloseHandle(t);
        t = nx; c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(t, &c) && InSpans(c.Rip, span, n)) in = TRUE;
    }
    if (t) CloseHandle(t);
    return in;
}
static BOOL Poke(HANDLE h, unsigned long long addr, const void *b, int n)
{
    SIZE_T put = 0; DWORD old = 0, tmp; LPVOID at = (LPVOID)(ULONG_PTR)addr;
    if (!VirtualProtectEx(h, at, n, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    BOOL ok = WriteProcessMemory(h, at, b, n, &put) && put == (SIZE_T)n;
    VirtualProtectEx(h, at, n, old, &tmp);             /* if this fails the page stays writable: harmless for the game */
    FlushInstructionCache(h, at, n);
    return ok;
}
enum { SW_OK, SW_DIFF, SW_BUSY, SW_FAIL };
/* Switches one cheat on or off. On: windows in table order (a hook's code cave before the hook). Off: in reverse, and a
   kept cave is left as it is. The game is suspended for each attempt; the bytes are compared again while it is stopped;
   and nothing is written while a game thread stands inside bytes that would change. */
static int Switch(HANDLE h, unsigned long long base, int ci, BOOL on, unsigned value)
{
    const Cheat *c = &CHEATS[ci]; unsigned char tgt[NWMAX][WMAX]; int len[NWMAX], use[NWMAX], r = SW_FAIL;
    for (int i = 0; i < c->nwin; i++) {
        use[i] = on || !c->w[i].keep;
        len[i] = on ? OnBytes(&c->w[i], value, tgt[i]) : Hex(c->w[i].off, tgt[i], WMAX);
        if (len[i] <= 0) return SW_DIFF;
    }
    for (int attempt = 0; attempt < 40; attempt++) {
        unsigned long long span[NWMAX][2]; int nspan = 0, skip[NWMAX] = { 0 };
        if (!Freeze(h, TRUE)) return SW_FAIL;
        r = SW_OK;
        for (int i = 0; i < c->nwin && r == SW_OK; i++) {
            unsigned char cur[WMAX]; SIZE_T got = 0; int f, l;
            if (!use[i]) { skip[i] = 1; continue; }
            if (!ReadProcessMemory(h, (LPCVOID)(ULONG_PTR)(base + c->w[i].va), cur, len[i], &got) || got != (SIZE_T)len[i]) { r = SW_FAIL; break; }
            if (WinState(cur, len[i], &c->w[i], value) == WS_DIFF) { r = SW_DIFF; break; }
            if (!DiffSpan(cur, tgt[i], len[i], &f, &l)) { skip[i] = 1; continue; }
            span[nspan][0] = base + c->w[i].va + f; span[nspan][1] = base + c->w[i].va + l; nspan++;
        }
        if (r == SW_OK && ThreadInside(h, span, nspan)) r = SW_BUSY;
        for (int k = 0; k < c->nwin && r == SW_OK; k++) {
            int i = on ? k : c->nwin - 1 - k;
            if (!skip[i] && !Poke(h, base + c->w[i].va, tgt[i], len[i])) r = SW_FAIL;
        }
        Freeze(h, FALSE);
        if (r != SW_BUSY) break;
        Sleep(3);
    }
    return r;
}
static BOOL Rd(HANDLE h, unsigned long long a, void *b, SIZE_T n)
{
    SIZE_T got = 0;
    return ReadProcessMemory(h, (LPCVOID)(ULONG_PTR)a, b, n, &got) && got == n;
}
/* The two fight cheats make the game's code store 1 into a practice flag (one int per fighter). Nothing sets it back, so
   this does, following the same pointers the patched code follows: object = [flag]; table = [object+60h];
   offset = word [table+1Ch]; the ints are at table+offset+4 (first fighter) and +8 (second). Only a 1 is cleared. */
static void ClearFlag(HANDLE h, unsigned long long base, unsigned long long flag, BOOL first, BOOL second)
{
    unsigned long long p = 0, q = 0; unsigned short o = 0; int v, zero = 0; SIZE_T put;
    if (!flag || !Rd(h, base + flag, &p, 8) || !p || !Rd(h, p + 0x60, &q, 8) || !q || !Rd(h, q + 0x1C, &o, 2) || !o) return;
    if (first && Rd(h, q + o + 4, &v, 4) && v == 1) WriteProcessMemory(h, (LPVOID)(ULONG_PTR)(q + o + 4), &zero, 4, &put);
    if (second && Rd(h, q + o + 8, &v, 4) && v == 1) WriteProcessMemory(h, (LPVOID)(ULONG_PTR)(q + o + 8), &zero, 4, &put);
}

/* ---------------------------------------------------------------- the career's move data */
#define GROWTH_SIZE 0x840              /* through the end of xp[195] */
#define OFF_VEC     0x1F0              /* mPropIdxBySlotIds: begin, end (int[182] once a career is loaded) */
#define OFF_LEVEL   0x224
#define OFF_XP      0x530
static BOOL GrowthFieldsOk(const unsigned char *p)
{
    unsigned long long vt = GUEST_BASE + GROWTH_VTABLE;
    const int *lv = (const int *)(p + OFF_LEVEL), *xp = (const int *)(p + OFF_XP);
    if (memcmp(p, &vt, 8)) return FALSE;
    for (int i = 0; i < NMOVES; i++) if (lv[i] < 0 || lv[i] > 5 || xp[i] < 0 || xp[i] > 1000000) return FALSE;
    return TRUE;
}
/* the slot table of a loaded career: every entry a slot type 0..181, most of them filled; *named = the entries the move
   names were derived from are what the names assume */
static BOOL VecOk(const int *vec, BOOL *named)
{
    int filled = 0; BOOL ok = TRUE;
    for (int i = 0; i < NSLOTTYPES; i++) { if (vec[i] < 0 || vec[i] >= NSLOTTYPES) return FALSE; filled += vec[i] != 0; }
    if (filled < 100) return FALSE;
    for (int k = 0; k < NANCHORS; k++) if (vec[SLOT_ANCHOR[k][0]] != SLOT_ANCHOR[k][1]) ok = FALSE;
    if (named) *named = ok;
    return TRUE;
}
typedef struct { unsigned long long at, vec; int score; int lv[NMOVES], xp[NMOVES]; BOOL named; } Hit;
#define MAXHITS 48
/* reads and checks the object at addr; fills x. The object of a closed career has an empty slot table (its destructor
   empties it), and a freshly built one has it all zero: both are refused. */
static BOOL GrowthRead(HANDLE h, unsigned long long addr, Hit *x)
{
    static unsigned char g[GROWTH_SIZE]; int vec[NSLOTTYPES]; unsigned long long b, e;
    if (!Rd(h, addr, g, GROWTH_SIZE) || !GrowthFieldsOk(g)) return FALSE;
    memcpy(&b, g + OFF_VEC, 8); memcpy(&e, g + OFF_VEC + 8, 8);
    if (e - b != NSLOTTYPES * 4ull || !Rd(h, b, vec, sizeof vec) || !VecOk(vec, &x->named)) return FALSE;
    x->at = addr; x->vec = b; x->score = 0;
    memcpy(x->lv, g + OFF_LEVEL, sizeof x->lv); memcpy(x->xp, g + OFF_XP, sizeof x->xp);
    for (int i = 0; i < NMOVES; i++) x->score += x->lv[i] + (x->xp[i] != 0);
    return TRUE;
}
/* the fullest hit, plus every hit that is the same object seen through the engine's second mapping of guest memory
   (same levels, same XP, same slot-table pointer) */
static int PickBest(const Hit *h, int n, unsigned long long *out, int max)
{
    int best = -1, cnt = 0;
    for (int i = 0; i < n; i++) if (best < 0 || h[i].score > h[best].score) best = i;
    if (best < 0) return 0;
    for (int i = 0; i < n && cnt < max; i++)
        if (h[i].vec == h[best].vec && !memcmp(h[i].lv, h[best].lv, sizeof h[i].lv) && !memcmp(h[i].xp, h[best].xp, sizeof h[i].xp)) out[cnt++] = h[i].at;
    return cnt;
}

/* ---------------------------------------------------------------- settings */
/* the end-to-end test (e2e.ps1) sets UFC6CHEATS_TESTKEY so it never touches the user's own ticks */
static const wchar_t *RegKeyName(void)
{
    static int test = -1;
    if (test < 0) test = GetEnvironmentVariableW(L"UFC6CHEATS_TESTKEY", NULL, 0) != 0;
    return test ? REG_KEY L"-test" : REG_KEY;
}
static void RegPut(const wchar_t *name, DWORD v)
{
    HKEY k;
    if (!RegCreateKeyExW(HKEY_CURRENT_USER, RegKeyName(), 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) {
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v); RegCloseKey(k);
    }
}
static BOOL RegGet(const wchar_t *name, DWORD *v)
{
    DWORD sz = sizeof *v;
    return !RegGetValueW(HKEY_CURRENT_USER, RegKeyName(), name, RRF_RT_REG_DWORD, NULL, v, &sz);
}
static void KeyName(wchar_t *out, const wchar_t *kind, int c) { _snwprintf(out, 64, L"%s.%S", kind, CHEATS[c].id); out[63] = 0; }
/* the first versions saved one bit per cheat in table order; this turns such a mask into ticks by name */
static void LegacyWants(DWORD mask, int *want)
{
    for (int b = 0; b < (int)(sizeof LEGACY_BITS / sizeof LEGACY_BITS[0]); b++)
        if (mask >> b & 1) for (int c = 0; c < NCHEATS; c++) if (!strcmp(CHEATS[c].id, LEGACY_BITS[b])) want[c] = 1;
}
static void LoadSettings(Snap *s)
{
    DWORD v; wchar_t n[64]; int any = 0;
    s->money = 1000000;
    for (int c = 0; c < NCHEATS; c++) {
        KeyName(n, L"want", c); if (RegGet(n, &v)) { s->want[c] = v != 0; any = 1; }
        KeyName(n, L"both", c); if (RegGet(n, &v)) s->both[c] = v != 0;
    }
    if (RegGet(L"Money", &v) && v <= MONEY_MAX) s->money = (int)v;
    if (!any && RegGet(L"On", &v)) {                   /* a setting of version 1-4 */
        DWORD b;
        LegacyWants(v, s->want);
        if (RegGet(L"StaminaBoth", &b)) for (int c = 0; c < NCHEATS; c++) if (!strcmp(CHEATS[c].id, "stamina")) s->both[c] = b != 0;
        for (int c = 0; c < NCHEATS; c++) { KeyName(n, L"want", c); RegPut(n, s->want[c]); KeyName(n, L"both", c); RegPut(n, s->both[c]); }
    }
}

/* ---------------------------------------------------------------- the worker */
static CRITICAL_SECTION g_cs; static Snap g_snap; static HWND g_notify; static UINT g_msg; static int g_ro;
static HANDLE g_thread, g_wake; static volatile LONG g_quit;
static int g_reqFind, g_reqLevels, g_reqLevel; static unsigned char g_reqTake[NMOVES];
/* worker only */
static HANDLE g_game; static DWORD g_pid;
static int g_seen[32], g_foreign[32], g_fail[32], g_shown[32]; static DWORD g_next_try[32];
static unsigned long long g_gaddr[4]; static int g_gn, g_gmiss;
static int g_scan; static unsigned long long g_cursor, g_scanned; static Hit g_hits[MAXHITS]; static int g_nhits; static DWORD g_scanEnd;

static void Toast(const wchar_t *fmt, ...)
{
    va_list a; wchar_t b[240];
    va_start(a, fmt); _vsnwprintf(b, 240, fmt, a); va_end(a); b[239] = 0;
    EnterCriticalSection(&g_cs); wcscpy(g_snap.toast, b); g_snap.toastSeq++; g_snap.seq++; LeaveCriticalSection(&g_cs);
    if (g_notify) PostMessageW(g_notify, g_msg, 0, 0);
}
static DWORD FindGame(void)
{
    static const wchar_t *names[] = { L"UFC 6.exe", L"UFC 6 compat.exe", L"UFC 6 novo.exe", L"UFC 6 Parsec.exe", L"kyty_emulator.exe", L"kyty_emulator-merge.exe" /* our own engine builds: daily and test */ };
    DWORD pid = 0; PROCESSENTRY32W e; HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    e.dwSize = sizeof e;
    if (s == INVALID_HANDLE_VALUE) return 0;
    if (Process32FirstW(s, &e)) do {
        for (int i = 0; i < (int)(sizeof names / sizeof *names) && !pid; i++) if (!_wcsicmp(e.szExeFile, names[i])) pid = e.th32ProcessID;
    } while (!pid && Process32NextW(s, &e));
    CloseHandle(s);
    return pid;
}
static void DropGame(void)
{
    if (g_game) CloseHandle(g_game);
    g_game = NULL; g_pid = 0; g_gn = 0; g_gmiss = 0; g_scan = M_IDLE;
    memset(g_seen, 0, sizeof g_seen); memset(g_foreign, 0, sizeof g_foreign); memset(g_fail, 0, sizeof g_fail); memset(g_next_try, 0, sizeof g_next_try);
}
static unsigned ParamVal(const Snap *s, int c)
{
    return CHEATS[c].param == 1 ? (unsigned)s->money : CHEATS[c].param == 2 ? (s->both[c] ? CHEATS[c].both : CHEATS[c].one) : 0;
}

/* ---- the search for the growth manager: only pages the game has in memory, a slice at a time */
static unsigned char *g_buf; static PSAPI_WORKING_SET_EX_INFORMATION *g_ws;
#define SLICE_PAGES 4096               /* 16 MB of address space per step */
static void ScanFinish(void)
{
    Hit keep; int n = 0;
    for (int i = 0; i < g_nhits; i++) if (GrowthRead(g_game, g_hits[i].at, &keep)) g_hits[n++] = keep;   /* the short-lived ones are gone by now */
    g_gn = PickBest(g_hits, n, g_gaddr, 4); g_gmiss = 0; g_scanEnd = GetTickCount();
    g_scan = g_gn ? M_FOUND : M_NOTFOUND;
    if (g_gn) Toast(L"Found your career's move data.");
    else Toast(L"No career found in the game. Load your career (be in the career menus), then press Find.");
}
static void ScanStart(void)
{
    unsigned char b[16], want[16]; int n = Hex(GROWTH_CTOR_BYTES, want, 16);
    if (!g_game) { Toast(L"UFC 6 is not running. Start it and load your career first."); return; }
    if (g_scan == M_SEARCHING) return;
    if (n <= 0 || !Rd(g_game, GUEST_BASE + GROWTH_CTOR_VA, b, n) || memcmp(b, want, n)) {   /* the object's address is version-bound */
        g_scan = M_NOCAREER_VERSION; Toast(L"The Moves page is made for game 01.005 / 01.006: this game is another version."); return;
    }
    if (!g_buf) g_buf = (unsigned char *)VirtualAlloc(NULL, SLICE_PAGES * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_ws) g_ws = (PSAPI_WORKING_SET_EX_INFORMATION *)VirtualAlloc(NULL, SLICE_PAGES * sizeof *g_ws, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_buf || !g_ws) return;
    g_scan = M_SEARCHING; g_cursor = 0x10000; g_scanned = 0; g_nhits = 0; g_gn = 0;
}
static void ScanRun(unsigned long long at, SIZE_T len)   /* one run of pages that are in memory */
{
    SIZE_T got = 0; unsigned long long want = GUEST_BASE + GROWTH_VTABLE;
    if (!ReadProcessMemory(g_game, (LPCVOID)(ULONG_PTR)at, g_buf, len, &got) || got < 8) return;
    const unsigned long long *q = (const unsigned long long *)g_buf;
    for (SIZE_T i = 0; i < got / 8; i++) if (q[i] == want && g_nhits < MAXHITS && GrowthRead(g_game, at + i * 8, &g_hits[g_nhits])) g_nhits++;
    g_scanned += got;
}
static void ScanSlice(void)
{
    DWORD t0 = GetTickCount();
    while (g_scan == M_SEARCHING && GetTickCount() - t0 < 60) {
        MEMORY_BASIC_INFORMATION m; unsigned long long base, end; DWORD p;
        if (g_cursor >= 0x7FFFFFFE0000ULL || VirtualQueryEx(g_game, (LPCVOID)(ULONG_PTR)g_cursor, &m, sizeof m) != sizeof m) { ScanFinish(); return; }
        base = (unsigned long long)(ULONG_PTR)m.BaseAddress; end = base + m.RegionSize; p = m.Protect & 0xff;
        if (m.State != MEM_COMMIT || (p != PAGE_READWRITE && p != PAGE_EXECUTE_READWRITE) || (m.Protect & PAGE_GUARD) || m.Type == MEM_IMAGE) { g_cursor = end; continue; }
        if (g_cursor < base) g_cursor = base;
        {   unsigned long long from = g_cursor & ~0xFFFULL, np = (end - from + 0xFFF) >> 12; int pages, run = -1;
            pages = np > SLICE_PAGES ? SLICE_PAGES : (int)np;
            for (int i = 0; i < pages; i++) g_ws[i].VirtualAddress = (PVOID)(ULONG_PTR)(from + ((unsigned long long)i << 12));
            BOOL known = QueryWorkingSetEx(g_game, g_ws, pages * (DWORD)sizeof *g_ws);
            for (int i = 0; i <= pages; i++) {             /* runs of pages that are in memory; all of them if that is unknown */
                BOOL in = i < pages && (!known || g_ws[i].VirtualAttributes.Valid);
                if (in && run < 0) run = i;
                if (!in && run >= 0) { ScanRun(from + ((unsigned long long)run << 12), (SIZE_T)(i - run) << 12); run = -1; }
            }
            g_cursor = from + ((unsigned long long)pages << 12);
        }
    }
}
static void RefreshMoves(Snap *s)
{
    Hit x; int kept = 0;
    if (!g_gn) return;
    for (int k = 0; k < g_gn; k++) if (GrowthRead(g_game, g_gaddr[k], &x)) g_gaddr[kept++] = g_gaddr[k];
    if (!kept) {                                           /* one bad read is not the end: only several in a row are */
        if (++g_gmiss >= 6) { g_gn = 0; g_scan = M_IDLE; Toast(L"The career's move data is gone (career or game closed). Load your career and press Find."); }
        return;
    }
    g_gn = kept; g_gmiss = 0;
    if (GrowthRead(g_game, g_gaddr[0], &x)) { memcpy(s->level, x.lv, sizeof s->level); memcpy(s->xp, x.xp, sizeof s->xp); s->namesVerified = x.named; }
}
/* writes the chosen level into the chosen slots: one write per address of the object, with the game stopped, after the
   object was read and checked again while stopped */
static void ApplyLevels(const unsigned char *take, int level)
{
    static unsigned char g[GROWTH_SIZE]; int done = 0, wrote = 0;
    if (g_ro) { Toast(L"Read-only mode: nothing is written."); return; }
    if (!g_game || !g_gn) { Toast(L"Press Find first, with your career loaded in the game."); return; }
    if (level < 0 || level > 5) return;
    if (!Freeze(g_game, TRUE)) { Toast(L"The game could not be paused for the write. Nothing was changed."); return; }
    for (int k = 0; k < g_gn; k++) {
        int lv[NMOVES], n = 0; SIZE_T put = 0;
        if (!Rd(g_game, g_gaddr[k], g, GROWTH_SIZE) || !GrowthFieldsOk(g)) continue;
        memcpy(lv, g + OFF_LEVEL, sizeof lv);
        for (int i = 0; i < NMOVES; i++) if (take[i] && MOVES[i].group >= 0 && lv[i] != level) { lv[i] = level; n++; }
        if (WriteProcessMemory(g_game, (LPVOID)(ULONG_PTR)(g_gaddr[k] + OFF_LEVEL), lv, sizeof lv, &put) && put == sizeof lv) { wrote++; if (n > done) done = n; }
    }
    Freeze(g_game, FALSE);
    if (!wrote) Toast(L"The move data could not be written. Press Find and try again.");
    else if (!done) Toast(L"Those moves already are level %d.", level);
    else Toast(L"%d %s set to level %d. Save the career to keep it.", done, done == 1 ? L"move" : L"moves", level);
}

static void Tick(void)
{
    Snap s; int st[32], game = G_NONE, wait = 0, diff = 0, find, lev, level; unsigned char take[NMOVES]; DWORD now = GetTickCount();
    EnterCriticalSection(&g_cs);
    s = g_snap; find = g_reqFind; g_reqFind = 0; lev = g_reqLevels; g_reqLevels = 0; level = g_reqLevel; memcpy(take, g_reqTake, sizeof take);
    LeaveCriticalSection(&g_cs);

    if (g_game && WaitForSingleObject(g_game, 0) == WAIT_OBJECT_0) DropGame();
    if (!g_game) {
        DWORD pid = FindGame();
        if (pid) {
            if (pid != g_pid) { DropGame(); g_pid = pid; }
            g_game = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION | PROCESS_SUSPEND_RESUME | SYNCHRONIZE, FALSE, pid);
            if (!g_game) game = G_DENIED;
        } else g_pid = 0;
    }
    for (int c = 0; c < NCHEATS; c++) {
        unsigned v = ParamVal(&s, c); int hook = 0, cs, need;
        if (!g_game) { st[c] = ST_NOGAME; g_shown[c] = 0; continue; }
        cs = CheatState(g_game, GUEST_BASE, c, v, &hook);
        if (cs == ST_WAIT) { st[c] = ST_WAIT; wait++; continue; }
        if (cs == ST_DIFF) { st[c] = ST_DIFF; diff++; continue; }
        if (!g_seen[c]) { g_seen[c] = 1; if (hook && !s.want[c]) g_foreign[c] = 1; }   /* on before we ever touched it: PORTHEON's own */
        if (g_foreign[c]) { if (s.want[c]) g_foreign[c] = 0; else { st[c] = ST_FOREIGN; continue; } }
        need = s.want[c] ? (cs != ST_ON) : (cs != ST_OFF);
        st[c] = cs == ST_ON ? ST_ON : ST_OFF;
        if (!need) { g_fail[c] = 0; g_shown[c] = 0; continue; }
        if (g_ro) continue;
        if ((int)(now - g_next_try[c]) < 0) { st[c] = g_shown[c] ? g_shown[c] : st[c]; continue; }
        switch (Switch(g_game, GUEST_BASE, c, s.want[c], v)) {
        case SW_OK:
            if (CHEATS[c].flag) ClearFlag(g_game, GUEST_BASE, CHEATS[c].flag, !s.want[c], !s.want[c] || !s.both[c]);
            cs = CheatState(g_game, GUEST_BASE, c, v, NULL);
            st[c] = cs == ST_ON ? ST_ON : cs == ST_DIFF ? ST_DIFF : ST_OFF; g_fail[c] = 0; g_shown[c] = 0;
            break;
        case SW_DIFF: st[c] = ST_DIFF; diff++; break;
        case SW_BUSY: st[c] = g_shown[c] = ST_BUSY; g_next_try[c] = now + 400; break;
        default:
            st[c] = g_shown[c] = ST_FAILED; if (g_fail[c] < 5) g_fail[c]++;
            g_next_try[c] = now + (1000u << g_fail[c]);        /* 2 s, 4 s ... 32 s */
            if (g_fail[c] == 1) Toast(L"\"%s\" could not be written into the game. Trying again; if it stays, start this tool as administrator.", CHEATS[c].name);
        }
    }
    if (g_game) game = wait == NCHEATS ? G_STARTING : diff == NCHEATS ? G_OTHER_VERSION : G_CONNECTED;

    if (find) ScanStart();
    if (g_game && lev) ApplyLevels(take, level);
    if (g_game) RefreshMoves(&s);

    EnterCriticalSection(&g_cs);
    {   int changed = g_snap.game != game || memcmp(g_snap.state, st, sizeof(int) * NCHEATS) || g_snap.moves != g_scan ||
                      g_snap.searchedMB != (int)(g_scanned >> 20) || memcmp(g_snap.level, s.level, sizeof s.level) ||
                      memcmp(g_snap.xp, s.xp, sizeof s.xp) || g_snap.namesVerified != s.namesVerified;
        g_snap.game = game; memcpy(g_snap.state, st, sizeof(int) * NCHEATS); g_snap.moves = g_scan; g_snap.searchedMB = (int)(g_scanned >> 20);
        memcpy(g_snap.level, s.level, sizeof s.level); memcpy(g_snap.xp, s.xp, sizeof s.xp); g_snap.namesVerified = s.namesVerified;
        if (changed) g_snap.seq++;
        LeaveCriticalSection(&g_cs);
        if (changed && g_notify) PostMessageW(g_notify, g_msg, 0, 0);
    }
}
static DWORD WINAPI Worker(LPVOID arg)
{
    DWORD last = 0;
    (void)arg;
    while (!g_quit) {
        DWORD woke = WaitForSingleObject(g_wake, g_scan == M_SEARCHING ? 0 : 500);
        if (g_quit) break;
        if (woke == WAIT_OBJECT_0 || GetTickCount() - last >= 500) { Tick(); last = GetTickCount(); }
        if (g_scan == M_SEARCHING && g_game) ScanSlice();
        else if (g_scan == M_SEARCHING) g_scan = M_IDLE;
    }
    if (g_game) CloseHandle(g_game);
    g_game = NULL;
    return 0;
}

/* ---------------------------------------------------------------- what the interface calls */
void CoreStart(HWND notify, UINT msg, int readOnly)
{
    InitializeCriticalSection(&g_cs); NtInit();
    g_notify = notify; g_msg = msg; g_ro = readOnly;
    LoadSettings(&g_snap);
    g_wake = CreateEventW(NULL, FALSE, TRUE, NULL);
    g_thread = CreateThread(NULL, 0, Worker, NULL, 0, NULL);
}
void CoreStop(void)
{
    InterlockedExchange(&g_quit, 1);
    if (g_wake) SetEvent(g_wake);
    if (g_thread) { WaitForSingleObject(g_thread, 3000); CloseHandle(g_thread); g_thread = NULL; }
}
void CoreGet(Snap *out) { EnterCriticalSection(&g_cs); *out = g_snap; LeaveCriticalSection(&g_cs); }
static void Changed(void) { g_snap.seq++; LeaveCriticalSection(&g_cs); SetEvent(g_wake); }
void CoreSetWant(int c, int on)
{
    wchar_t n[64];
    if (c < 0 || c >= NCHEATS) return;
    EnterCriticalSection(&g_cs); g_snap.want[c] = on != 0; Changed();
    if (!g_ro) { KeyName(n, L"want", c); RegPut(n, on != 0); }
}
void CoreSetMoney(int amount)
{
    if (amount < 0) amount = 0;
    if (amount > MONEY_MAX) amount = MONEY_MAX;
    EnterCriticalSection(&g_cs); g_snap.money = amount; Changed();
    if (!g_ro) RegPut(L"Money", (DWORD)amount);
}
void CoreSetBoth(int c, int both)
{
    wchar_t n[64];
    if (c < 0 || c >= NCHEATS) return;
    EnterCriticalSection(&g_cs); g_snap.both[c] = both != 0; Changed();
    if (!g_ro) { KeyName(n, L"both", c); RegPut(n, both != 0); }
}
void CoreAllOff(void)
{
    wchar_t n[64];
    EnterCriticalSection(&g_cs); memset(g_snap.want, 0, sizeof g_snap.want); Changed();
    if (!g_ro) for (int c = 0; c < NCHEATS; c++) { KeyName(n, L"want", c); RegPut(n, 0); }
}
void CoreFind(void) { EnterCriticalSection(&g_cs); g_reqFind = 1; LeaveCriticalSection(&g_cs); SetEvent(g_wake); }
void CoreSetLevels(const unsigned char *take, int level)
{
    EnterCriticalSection(&g_cs); memcpy(g_reqTake, take, NMOVES); g_reqLevel = level; g_reqLevels = 1; LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
}

/* ---------------------------------------------------------------- self-check: the same code on our own memory */
#define FAILCODE(step, c) ((step) * 100 + (c))
int CoreSelfTest(void)
{
    unsigned long long lo = ~0ULL, hi = 0; HANDLE me = GetCurrentProcess();
    NtInit();
    for (int c = 0; c < NCHEATS; c++) for (int i = 0; i < CHEATS[c].nwin; i++) {
        const Win *w = &CHEATS[c].w[i]; int n = (int)strlen(w->off) / 2;
        if (n <= 0 || n > WMAX || strlen(w->on) != strlen(w->off) || (w->alt[0] && strlen(w->alt) != strlen(w->off))) return FAILCODE(1, c);
        if ((w->imm1 >= 0 && w->imm1 + 4 > n) || (w->imm2 >= 0 && w->imm2 + 4 > n)) return FAILCODE(1, c);
        if (w->va < lo) lo = w->va;
        if (w->va + WMAX > hi) hi = w->va + WMAX;
    }
    unsigned char *mem = (unsigned char *)VirtualAlloc(NULL, (SIZE_T)(hi - lo), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return FAILCODE(2, 0);
    unsigned long long base = (unsigned long long)(ULONG_PTR)mem - lo;
    for (int c = 0; c < NCHEATS; c++) {
        const Cheat *ch = &CHEATS[c]; unsigned v = ch->param == 1 ? 1234567u : ch->param == 2 ? ch->both : 0, v2 = ch->param == 1 ? 50000u : ch->one;
        int hook = 0, hasKeep = 0;
        if (CheatState(me, base, c, v, NULL) != ST_DIFF) return FAILCODE(3, c);            /* zero bytes are neither the game's nor ours */
        for (int i = 0; i < ch->nwin; i++) { if (Hex(ch->w[i].off, mem + (ch->w[i].va - lo), WMAX) <= 0) return FAILCODE(4, c); hasKeep |= ch->w[i].keep; }
        if (CheatState(me, base, c, v, &hook) != ST_OFF || hook) return FAILCODE(5, c);
        if (Switch(me, base, c, TRUE, v) != SW_OK || CheatState(me, base, c, v, &hook) != ST_ON || !hook) return FAILCODE(6, c);
        if (ch->param) {                                                                    /* another amount / the other choice */
            int imm; if (CheatState(me, base, c, v2, &hook) != ST_STALE || !hook) return FAILCODE(7, c);
            if (Switch(me, base, c, TRUE, v2) != SW_OK || CheatState(me, base, c, v2, NULL) != ST_ON) return FAILCODE(8, c);
            for (int i = 0; i < ch->nwin; i++) if (ch->w[i].imm1 >= 0) { memcpy(&imm, mem + (ch->w[i].va - lo) + ch->w[i].imm1, 4); if ((unsigned)imm != v2) return FAILCODE(9, c); }
        }
        if (Switch(me, base, c, FALSE, v) != SW_OK || CheatState(me, base, c, v, &hook) != ST_OFF || hook) return FAILCODE(10, c);
        for (int i = 0; i < ch->nwin; i++) {                                                /* off: a cave stays, everything else is the game's again */
            unsigned char a[WMAX], b[WMAX]; int n = Hex(ch->w[i].off, a, WMAX); OnBytes(&ch->w[i], ch->param ? v2 : v, b);
            if (memcmp(mem + (ch->w[i].va - lo), ch->w[i].keep ? b : a, n)) return FAILCODE(11, c);
        }
        if (hasKeep && (Switch(me, base, c, TRUE, v) != SW_OK || CheatState(me, base, c, v, NULL) != ST_ON)) return FAILCODE(12, c);   /* on again over a kept cave */
        if (hasKeep && Switch(me, base, c, FALSE, v) != SW_OK) return FAILCODE(12, c);
        for (int i = 0; i < ch->nwin; i++) if (ch->w[i].alt[0]) {                           /* an older version's bytes: seen as ours, replaced either way */
            if (Hex(ch->w[i].alt, mem + (ch->w[i].va - lo), WMAX) <= 0) return FAILCODE(13, c);
            if (CheatState(me, base, c, v, &hook) != ST_STALE) return FAILCODE(14, c);
            if (Switch(me, base, c, TRUE, v) != SW_OK || CheatState(me, base, c, v, NULL) != ST_ON) return FAILCODE(15, c);
            if (Hex(ch->w[i].alt, mem + (ch->w[i].va - lo), WMAX) <= 0 || Switch(me, base, c, FALSE, v) != SW_OK || CheatState(me, base, c, v, NULL) != ST_OFF) return FAILCODE(16, c);
        }
        if (ch->nwin >= 2 && !hasKeep) {                                                    /* one window on, the rest off: stale, fixed either way */
            unsigned char b[WMAX]; int n = OnBytes(&ch->w[0], v, b);
            memcpy(mem + (ch->w[0].va - lo), b, n);
            if (CheatState(me, base, c, v, NULL) != ST_STALE) return FAILCODE(17, c);
            if (Switch(me, base, c, FALSE, v) != SW_OK || CheatState(me, base, c, v, NULL) != ST_OFF) return FAILCODE(18, c);
        }
        mem[ch->w[ch->nwin - 1].va - lo] ^= 0xff;                                           /* a different game version: refused, nothing written */
        if (CheatState(me, base, c, v, NULL) != ST_DIFF || Switch(me, base, c, TRUE, v) != SW_DIFF) return FAILCODE(19, c);
        mem[ch->w[ch->nwin - 1].va - lo] ^= 0xff;
    }
    if (CheatState(me, 0x10000, 0, 0, NULL) != ST_WAIT) return FAILCODE(20, 0);             /* unreadable memory: wait */
    {   unsigned char b[4]; int f, l; unsigned long long sp[2][2] = { { 100, 105 }, { 200, 200 } };
        if (Hex("0102030405", b, 4) != -1 || Hex("01ff", b, 4) != 2 || b[1] != 0xff) return FAILCODE(21, 0);
        if (DiffSpan((const unsigned char *)"abcdef", (const unsigned char *)"abXdYf", 6, &f, &l) != TRUE || f != 2 || l != 4) return FAILCODE(22, 0);
        if (DiffSpan((const unsigned char *)"abc", (const unsigned char *)"abc", 3, &f, &l)) return FAILCODE(22, 1);
        if (!InSpans(100, sp, 2) || !InSpans(105, sp, 2) || InSpans(106, sp, 2) || InSpans(99, sp, 2) || !InSpans(200, sp, 2)) return FAILCODE(23, 0);
    }
    {   int want[32] = { 0 }, n = 0;                                                        /* a version-4 mask: bits 1,2,3,4,6,7,9 */
        LegacyWants(734, want);
        for (int c = 0; c < NCHEATS; c++) n += want[c];
        if (n != 7) return FAILCODE(24, n);
        for (int c = 0; c < NCHEATS; c++) if (want[c] != (!strcmp(CHEATS[c].id, "peak_fitness") || !strcmp(CHEATS[c].id, "top_rating") || !strcmp(CHEATS[c].id, "free_attributes") ||
            !strcmp(CHEATS[c].id, "free_skills") || !strcmp(CHEATS[c].id, "camp_hype_x5") || !strcmp(CHEATS[c].id, "move_xp") || !strcmp(CHEATS[c].id, "money"))) return FAILCODE(25, c);
    }
    {   /* move data: a loaded object is accepted through real reads; a bad level, a bad xp, another vtable, an empty or
           unfilled slot table are refused; the fullest object and its mirror are chosen */
        static unsigned char g[GROWTH_SIZE], g2[GROWTH_SIZE]; static int vec[NSLOTTYPES]; static Hit hs[3]; Hit x; unsigned long long out[4];
        unsigned long long vt = GUEST_BASE + GROWTH_VTABLE, b = (unsigned long long)(ULONG_PTR)vec, e = b + sizeof vec; BOOL named = FALSE;
        memset(g, 0, sizeof g); memcpy(g, &vt, 8); memcpy(g + OFF_VEC, &b, 8); memcpy(g + OFF_VEC + 8, &e, 8);
        ((int *)(g + OFF_LEVEL))[7] = 5; ((int *)(g + OFF_XP))[7] = 880;
        for (int i = 0; i < NSLOTTYPES; i++) vec[i] = i ? i - 1 : 0;
        for (int k = 0; k < NANCHORS; k++) vec[SLOT_ANCHOR[k][0]] = SLOT_ANCHOR[k][1];
        if (!GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x) || !x.named || x.lv[7] != 5 || x.score != 6) return FAILCODE(26, 0);
        vec[SLOT_ANCHOR[1][0]] = 5; if (!GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x) || x.named) return FAILCODE(27, 0);   /* usable, names not proven */
        vec[SLOT_ANCHOR[1][0]] = SLOT_ANCHOR[1][1];
        vec[9] = 999; if (GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x)) return FAILCODE(28, 0);
        vec[9] = 8;
        ((int *)(g + OFF_LEVEL))[194] = 6; if (GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x)) return FAILCODE(29, 0);
        ((int *)(g + OFF_LEVEL))[194] = 0; ((int *)(g + OFF_XP))[0] = -1; if (GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x)) return FAILCODE(30, 0);
        ((int *)(g + OFF_XP))[0] = 0; g[0] ^= 1; if (GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x)) return FAILCODE(31, 0);
        g[0] ^= 1;
        memcpy(g + OFF_VEC + 8, &b, 8); if (GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &x)) return FAILCODE(32, 0);         /* a closed career: empty table */
        memcpy(g + OFF_VEC + 8, &e, 8);
        {   static int zero[NSLOTTYPES]; if (VecOk(zero, &named)) return FAILCODE(33, 0); }                                         /* built but not loaded */
        memcpy(g2, g, sizeof g); ((int *)(g2 + OFF_LEVEL))[7] = 0; ((int *)(g2 + OFF_XP))[7] = 0;                                   /* an emptier object */
        if (!GrowthRead(me, (unsigned long long)(ULONG_PTR)g2, &hs[0]) || !GrowthRead(me, (unsigned long long)(ULONG_PTR)g, &hs[1])) return FAILCODE(34, 0);
        hs[2] = hs[1]; hs[2].at = 0x3000;
        if (PickBest(hs, 3, out, 4) != 2 || out[0] != hs[1].at || out[1] != 0x3000) return FAILCODE(35, 0);
        if (PickBest(hs, 1, out, 4) != 1 || PickBest(hs, 0, out, 4) != 0) return FAILCODE(36, 0);
    }
    return 0;
}

#ifdef CORE_TEST_MAIN
int main(void) { return CoreSelfTest(); }
#endif
