// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* A stand-in for the game, for the end-to-end test only (e2e.ps1). It is built as "UFC 6.exe" in the e2e folder, holds
   the exact bytes the real game holds at every cheat window (from table.inc) at the same addresses, a growth manager
   object like a loaded career's (plus a dead one and an unfinished one that must be refused), the practice-flag
   pointers, and a few busy threads. Every 100 ms it writes what it sees in its own memory to a status file, so the test
   can check what the tool did. It runs none of the game's code.
     "UFC 6.exe" <status file> [prepatch|moved]     prepatch = start with infinite stamina already on, as PORTHEON would
                                                    moved = an older game version: the same code at other places (moved_test.h) */
#define _CRT_SECURE_NO_WARNINGS
#include "core.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define GUEST 0x900000000ULL
static int g_moved;

static int Hex(const char *s, unsigned char *out)
{
    int n = 0; unsigned v;
    for (; s[0] && s[1]; s += 2, n++) { sscanf(s, "%2x", &v); out[n] = (unsigned char)v; }
    return n;
}
#include "moved_test.h"
static int HexN(const char *s, unsigned char *out, int cap) { (void)cap; return Hex(s, out); }
static unsigned long long Va(int c, int i) { return g_moved ? MovedVa(CHEATS[c].w[i].va) : CHEATS[c].w[i].va; }
static int Off(int c, int i, unsigned char *b) { return g_moved ? MovedWindow(c, i, b, HexN) : Hex(CHEATS[c].w[i].off, b); }
/* commits the 64 KiB blocks that hold [a, a+n) unless they are there already */
static void Need(unsigned long long a, size_t n)
{
    for (unsigned long long b = a & ~0xFFFFULL; b < a + n; b += 0x10000) {
        MEMORY_BASIC_INFORMATION m;
        if (VirtualQuery((LPCVOID)(ULONG_PTR)b, &m, sizeof m) && m.State == MEM_COMMIT) continue;
        if (!VirtualAlloc((LPVOID)(ULONG_PTR)b, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) { printf("cannot map %llx\n", b); exit(2); }
    }
}
static DWORD WINAPI Busy(LPVOID p) { volatile unsigned x = 0; (void)p; for (;;) { for (int i = 0; i < 200000; i++) x += i; Sleep(1); } }
static unsigned char *Growth(int levels, int vecMode)   /* vecMode 0 loaded, 1 closed (empty table), 2 built but not loaded */
{
    unsigned char *g = (unsigned char *)calloc(1, 0x1000); int *vec = (int *)calloc(NSLOTTYPES, 4);
    unsigned long long vt = GUEST + GROWTH_VTABLE - (g_moved ? 0x21000 : 0), b = (unsigned long long)(ULONG_PTR)vec, e = b + NSLOTTYPES * 4;
    memcpy(g, &vt, 8);
    if (vecMode == 0) { for (int i = 1; i < NSLOTTYPES; i++) vec[i] = i - 1; for (int k = 0; k < NANCHORS; k++) vec[SLOT_ANCHOR[k][0]] = SLOT_ANCHOR[k][1]; }
    if (vecMode == 1) e = b;
    memcpy(g + 0x1F0, &b, 8); memcpy(g + 0x1F8, &e, 8);
    for (int i = 0; i < NMOVES; i++) { ((int *)(g + 0x224))[i] = levels ? i % 4 : 0; ((int *)(g + 0x530))[i] = levels ? i * 3 : 0; }
    return g;
}
int wmain(int argc, wchar_t **argv)
{
    unsigned char b[WMAX], on[WMAX]; unsigned char *career; int *flagInts[2] = { NULL, NULL }, nflag = 0;
    if (argc < 2) return 1;
    g_moved = argc > 2 && !wcscmp(argv[2], L"moved");
    for (int c = 0; c < NCHEATS; c++) for (int i = 0; i < CHEATS[c].nwin; i++) {
        int n = Off(c, i, b);
        Need(GUEST + Va(c, i), n); memcpy((void *)(ULONG_PTR)(GUEST + Va(c, i)), b, n);
        if (g_moved) Need(GUEST + CHEATS[c].w[i].va, n);                /* the 01.006 places are there too, with other code */
    }
    if (!g_moved) { int n = Hex(GROWTH_CTOR_BYTES, b); Need(GUEST + GROWTH_CTOR_VA, n); memcpy((void *)(ULONG_PTR)(GUEST + GROWTH_CTOR_VA), b, n); }
    for (int c = 0; c < NCHEATS; c++) if (CHEATS[c].flag) {            /* [flag] -> object; [object+60h] -> table; word [table+1Ch] -> offset of the ints */
        unsigned char *obj = (unsigned char *)calloc(1, 0x100), *tab = (unsigned char *)calloc(1, 0x100);
        Need(GUEST + CHEATS[c].flag, 8);
        *(unsigned long long *)(ULONG_PTR)(GUEST + CHEATS[c].flag) = (unsigned long long)(ULONG_PTR)obj;
        *(unsigned long long *)(obj + 0x60) = (unsigned long long)(ULONG_PTR)tab; *(unsigned short *)(tab + 0x1C) = 0x20;
        flagInts[nflag++] = (int *)(tab + 0x20);
    }
    Growth(0, 2); Growth(1, 1); career = Growth(1, 0); Growth(0, 2);   /* an unfinished one, a closed one, the real one, another unfinished */
    if (argc > 2 && !wcscmp(argv[2], L"prepatch"))
        for (int c = 0; c < NCHEATS; c++) if (!strcmp(CHEATS[c].id, "stamina")) for (int i = 0; i < CHEATS[c].nwin; i++) {
            const Win *w = &CHEATS[c].w[i]; int n = Hex(w->on, on);
            if (w->imm1 >= 0) memcpy(on + w->imm1, &CHEATS[c].both, 4);
            memcpy((void *)(ULONG_PTR)(GUEST + w->va), on, n);
        }
    for (int i = 0; i < 4; i++) CreateThread(NULL, 0, Busy, NULL, 0, NULL);
    for (int tick = 0; tick < 3000; tick++) {                          /* at most five minutes */
        FILE *f; wchar_t tmp[MAX_PATH]; int nf = 0;
        _snwprintf(tmp, MAX_PATH, L"%s.tmp", argv[1]); f = _wfopen(tmp, L"w");
        if (f) {
            fprintf(f, "tick %d\n", tick);
            for (int c = 0; c < NCHEATS; c++) {
                fprintf(f, "%s", CHEATS[c].id);
                for (int i = 0; i < CHEATS[c].nwin; i++) {
                    const Win *w = &CHEATS[c].w[i]; int n = Off(c, i, b), m; const unsigned char *cur = (const unsigned char *)(ULONG_PTR)(GUEST + Va(c, i));
                    unsigned imm = 0; Hex(w->on, on);
                    if (w->imm1 >= 0) { memcpy(&imm, cur + w->imm1, 4); memcpy(on + w->imm1, cur + w->imm1, 4); }
                    if (w->imm2 >= 0) memcpy(on + w->imm2, cur + w->imm2, 4);
                    if (g_moved) {                                     /* moved: the displacements are the tool's to compute (the self-test checks them) */
                        const Rel *r = &RELOC[c][i];
                        for (int p = 0; p < 4 && r->on[p][0]; p++) memcpy(on + r->on[p][0], cur + r->on[p][0], 4);
                        for (int p = 0; p < 4 && r->off[p][0]; p++) if (on[r->off[p][0] - 1] == b[r->off[p][0] - 1]) memcpy(on + r->off[p][0], cur + r->off[p][0], 4);
                    }
                    m = !memcmp(cur, b, n) ? 0 : !memcmp(cur, on, n) ? 1 : 2;
                    fprintf(f, " %s", m == 0 ? "off" : m == 1 ? "on" : "other");
                    if (w->imm1 >= 0 && m == 1) fprintf(f, ":%u", imm);
                }
                fprintf(f, "\n");
                if (CHEATS[c].flag) {                                  /* what the game's patched code would do: hold the flag at 1 */
                    const Win *cave = &CHEATS[c].w[0], *hook = &CHEATS[c].w[1]; int n = Hex(hook->on, on); unsigned v;
                    if (!memcmp((void *)(ULONG_PTR)(GUEST + hook->va), on, n)) {
                        memcpy(&v, (void *)(ULONG_PTR)(GUEST + cave->va + cave->imm1), 4);
                        flagInts[nf][1] = 1; if (v == CHEATS[c].both) flagInts[nf][2] = 1;
                    }
                    fprintf(f, "flag_%s %d %d\n", CHEATS[c].id, flagInts[nf][1], flagInts[nf][2]); nf++;
                }
            }
            {   const int *lv = (const int *)(career + 0x224); int n5 = 0, sum = 0, hidden = 0;
                for (int i = 0; i < NMOVES; i++) { n5 += lv[i] == 5; sum += lv[i]; if (MOVES[i].group < 0 && lv[i] != i % 4) hidden++; }
                fprintf(f, "levels n5=%d sum=%d hidden_changed=%d\n", n5, sum, hidden);
            }
            fclose(f); MoveFileExW(tmp, argv[1], MOVEFILE_REPLACE_EXISTING);
        }
        Sleep(100);
    }
    return 0;
}
