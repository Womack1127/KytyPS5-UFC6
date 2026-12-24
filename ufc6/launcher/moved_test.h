// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* A made-up older game version for the tests (core.c self-test, fakegame.c "moved"): the table's code windows at other
   places, their calls and data loads pointing at moved targets, and decoys of the common function starts. */
#ifndef MOVED_TEST_H
#define MOVED_TEST_H
#include "reloc.inc"
/* code moves by a distance that changes along the file, once between the parts of "No injuries" and its neighbour below */
static unsigned long long MovedVa(unsigned long long va) { return va - (va < 0x5CC0000 ? 0x10A40 : va < 0x5D40000 ? 0x10900 : 0x107F0); }
static unsigned long long MovedTarget(unsigned long long t) { return t >= 0x8000000 ? t - 0x21000 : t < 0x5A00000 ? t - 0x12000 : MovedVa(t); }
static int MovedWindow(int c, int i, unsigned char *b, int (*hex)(const char *, unsigned char *, int))
{
    const Win *w = &CHEATS[c].w[i]; int n = hex(w->off, b, WMAX);
    for (int p = 0; p < 4 && RELOC[c][i].off[p][0]; p++) {
        int d = RELOC[c][i].off[p][0], e = RELOC[c][i].off[p][1], v; memcpy(&v, b + d, 4);
        v = (int)(MovedTarget(w->va + e + (long long)v) - (MovedVa(w->va) + e)); memcpy(b + d, &v, 4);
    }
    return n;
}
#endif
