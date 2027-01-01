// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* UFC 6 Cheats v5 - the backend's interface. See core.c for what it does and why. */
#ifndef UFC6_CORE_H
#define UFC6_CORE_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif

/* one patched stretch of game code */
typedef struct {
    unsigned long long va;          /* eboot VA of the window */
    const char *off, *on, *alt;     /* hex: the game's bytes, ours, and what an older version of this tool wrote ("" = none) */
    short imm1, imm2;               /* offsets of a 4-byte value filled in at run time, -1 = none */
    unsigned char keep;             /* 1 = a code cave: written when switching on, never restored (nothing reaches it without its hook) */
} Win;
#define NWMAX 6                     /* most windows one cheat can have */
typedef struct {
    const char *id;                 /* the name the setting is saved under: never changes between versions */
    const wchar_t *name, *note;
    unsigned char group;            /* index into CGROUP_NAME (windows.h owns the name GROUP_NAME) */
    unsigned char param;            /* 0 none, 1 an amount of money, 2 who: only you / both fighters */
    unsigned char sure;             /* 1 = the user confirmed it in the game */
    unsigned char nwin;
    unsigned both, one;             /* param 2: the 4 bytes for "both fighters" and for "only you" */
    unsigned long long flag;        /* param 2: eboot VA of the practice flag object the code holds at 1 (cleared when switched off) */
    Win w[NWMAX];
} Cheat;
typedef struct {
    const wchar_t *label, *sub;
    signed char group;              /* index into MGROUP_NAME, -1 = not shown and never written (no slot in the game) */
    short slot;
    unsigned char sure;             /* 1 = the name is solid, 0 = a best guess */
} Move;
#include "table.inc"
#define NCHEATS ((int)(sizeof(CHEATS) / sizeof(CHEATS[0])))

#define MONEY_MAX  5000000
#define MONEY_STEP 50000

/* what the interface shows for one cheat */
enum { ST_NOGAME, ST_WAIT, ST_OFF, ST_ON, ST_DIFF, ST_FOREIGN, ST_FAILED, ST_BUSY };
/* the game */
enum { G_NONE, G_STARTING, G_CONNECTED, G_DENIED, G_OTHER_VERSION };
/* the search for the career's move data */
enum { M_IDLE, M_SEARCHING, M_FOUND, M_NOTFOUND };

#define TOASTMAX 480            /* room for longer languages (lang.h) */
typedef struct {
    unsigned seq;                   /* goes up whenever anything below changes */
    int game;
    int state[32], want[32];
    int money, both[32];
    int moves, searchedMB, namesVerified;
    int level[NMOVES], xp[NMOVES];
    wchar_t toast[TOASTMAX]; unsigned toastSeq;   /* the latest message for the user */
} Snap;

void CoreStart(HWND notify, UINT msg, int readOnly);   /* starts the worker; it posts msg to notify when the snapshot changes */
void CoreStop(void);
void CoreGet(Snap *out);
void CoreSetWant(int cheat, int on);
void CoreSetMoney(int amount);
void CoreSetBoth(int cheat, int both);
void CoreAllOff(void);
void CoreFind(void);                                   /* look for the career's move data (again) */
void CoreSetLevels(const unsigned char *take, int level);   /* take[NMOVES]: 1 = set this slot */
int  CoreSelfTest(void);                               /* 0 = every check passed; else a number that names the check */

#ifdef __cplusplus
}
#endif
#endif
