// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* UFC 6 Launcher - backend interface. See launch.c. */
#ifndef UFC6_LAUNCH_H
#define UFC6_LAUNCH_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Settings tabs */
enum {
    LTAB_DISPLAY,
    LTAB_GRAPHICS,
    LTAB_AUDIO,
    LTAB_CONTROLS,
    LTAB_GAME,
    LTAB_ADVANCED,
    NLTABS
};

/* Control kinds for each LaunchOpt */
enum {
    LK_TOGGLE,      /* 0/1 switch (1 = On) */
    LK_TOGGLE_INV,  /* 0/1 switch where stored 1 = patch removes feature (UI displays 0 as On, 1 as Off) */
    LK_SEG,         /* segmented picker using vals[0..nvals-1] */
    LK_SLIDER,      /* integer slider minVal..maxVal with stepVal and unit suffix */
    LK_LANG,        /* console language picker (0..29) */
    LK_COLOR,       /* DualSense lightbar color (0 = Default, else 0x01000000 | RRGGBB) */
    LK_GPU          /* GPU adapter picker (0 = Auto, 1..N = enumerated adapter index + 1) */
};

/* Graphics presets */
enum {
    LPRE_LOW,
    LPRE_MEDIUM,
    LPRE_HIGH,
    LPRE_ULTRA,
    LPRE_CUSTOM,
    NLPRESETS
};

/* Option indices (registry IDs are preserved for existing keys) */
enum {
    /* Display */
    LO_WINDOW,
    LO_WINSIZE,
    LO_OUTPUT,
    LO_RES,
    LO_FPS,
    LO_PRESENT,
    LO_HDR,
    LO_GPU,
    /* Graphics */
    LO_PRO,
    LO_DLSS,
    LO_FSRVER,
    LO_FG,
    LO_LOWLAT,
    LO_FASTCOPY,
    LO_MULTITHREAD,
    LO_FASTPOLL,
    LO_SHADOWQ,
    LO_CROWD,
    LO_DOF,
    LO_BLUR,
    LO_FILM_GRAIN,
    LO_FILM_FILMIC,
    LO_FILM_VIGNETTE,
    LO_FILM_DIRT,
    LO_FXAA,
    LO_TUNED,
    /* Audio */
    LO_AUDIO_MASTER,
    LO_AUDIO_MAIN,
    LO_AUDIO_MUSIC,
    LO_AUDIO_PAD,
    /* Controls */
    LO_DUALSENSE,
    LO_CTRL_VIB,
    LO_CTRL_VOL,
    LO_CTRL_COLOR,
    LO_TWO_PLAYERS,
    /* Game */
    LO_LANG,
    LO_INTRO,
    LO_UNLOCK,
    LO_TROPHY,
    LO_ONLINE,
    /* Advanced */
    LO_ENGINE,
    LO_OVERLAY,
    LO_DIAG,
    LO_CRASHREP,
    LO_EXTRALOG,
    LO_ASYNC_PIPE,
    LO_SHADER_PRE,
    LO_X20,
    LO_BASEUP,   /* Graphics tab: DLSS or FSR without PS5 Pro mode */
    LO_PLAYER1,  /* Controls tab: with two players, 0 = controller, 1 = keyboard */
    NLOPTS
};

/* LO_RES values, in picker order */
enum { RES_360, RES_480, RES_540, RES_648, RES_720, RES_810, RES_900, RES_1080, RES_1080P, RES_1296, RES_1440 };
/* LO_OUTPUT values, in picker order (OUT_1080 = the game's own output) */
enum { OUT_720, OUT_900, OUT_1080, OUT_1440, OUT_2160 };

typedef struct {
    const char *id;                  /* registry value suffix: "launch.<id>" */
    const wchar_t *name;
    const wchar_t *note;
    const wchar_t *impact;           /* optional performance hint, e.g. L"Performance: High", or NULL */
    unsigned char tab;               /* LTAB_* */
    unsigned char kind;              /* LK_* */
    unsigned char sure;              /* 1 = verified in-game, 0 = Experimental badge */
    int def;                         /* default stored value */
    int minVal, maxVal, stepVal;     /* for LK_SLIDER */
    unsigned char nvals;             /* for LK_SEG */
    const wchar_t *vals[11];
} LaunchOpt;

typedef struct {
    wchar_t runDir[MAX_PATH];        /* folder with kyty_emulator*.exe & portheon-patch.json */
    wchar_t gameDir[MAX_PATH];       /* folder with eboot.bin & sce_sys\ */
    wchar_t dlssDir[MAX_PATH];       /* KYTY_DLSS_DIR (needed when PS5 Pro mode is On) */
    wchar_t shaderDir[MAX_PATH];     /* KYTY_SHADER_REPLACE (needed when Optimized shaders is On) */
    wchar_t x20Dir[MAX_PATH];        /* EasySMX X20 suite root (contains .venv\Scripts\python.exe & x20_daemon\) */
    wchar_t userName[32];            /* --user-name: always as LaunchNameCut leaves it (1..LNAMEMAX UTF-8 bytes) */
} LaunchConfig;

enum {
    LPATH_RUN,
    LPATH_GAME,
    LPATH_DLSS,
    LPATH_SHADERS,
    LPATH_X20,
    NLPATHS
};

/* Room for texts in every language: the longest English one and as much again (lang.py refuses a translation that is
   longer than twice the English text and 40 characters). */
enum { LPATHMSG = 320, LPATHSUM = 640, LWHY = 640, LADVICE = 720, LSUMMARY = 480, LLAUNCHMSG = 1200 };

typedef struct {
    int ok;                          /* 1 if all required paths are valid and ready to launch */
    int itemOk[NLPATHS];             /* 1 = valid, 0 = missing/invalid, 2 = optional (feature off) */
    wchar_t itemMsg[NLPATHS][LPATHMSG];   /* short per-path status message */
    wchar_t summary[LPATHSUM];       /* single-line blocker message if !ok */
} LaunchPathStatus;

typedef struct {
    wchar_t timestamp[64];           /* human-readable last launch time, or empty */
    wchar_t logFile[MAX_PATH];       /* full path to last play log, or empty */
    wchar_t logName[96];             /* short filename of last play log */
    int exitKnown;                   /* 1 = the last game has ended and exitCode is its exit code (0 = closed normally) */
    DWORD exitCode;
    wchar_t why[LWHY];               /* after a crash: the cause in plain words, or empty (LaunchCrashReason) */
    unsigned ran;                    /* LRISK_ bits: what that run really used. Without LRISK_SAVED: not known */
    int hint;                        /* LHINT_: which advice fits the crash (LaunchCrashAdvice) */
    int upMode;                      /* LUP_: whether that run had DLSS or FSR without PS5 Pro mode */
    int tryOff;                      /* 1 = that game ran with a speed-up in testing, ended badly, and it is off on this PC now (tries.inc) */
    int tryLook;                     /* 1 = it ran with one, ended normally, and the player can say that the picture was wrong; 2 = he did, and it is off now */
    int selfExit;                    /* 1 = the game's own code ended the game ("return from main"), no crash and no quit */
} LaunchSession;

/* The settings a crash is most often cured by turning off, as bits. Saved when a game starts, so that the advice after
   a crash goes by what that run used and not by what the player has changed since. */
enum { LRISK_MT = 1, LRISK_FG = 2, LRISK_DLSS = 4, LRISK_FSR = 8, LRISK_LOWLAT = 16, LRISK_ONLINE = 32, LRISK_FASTCOPY = 64,
       LRISK_FASTPOLL = 128, LRISK_HDR = 256, LRISK_CHEATS = 512, LRISK_GEAR = 1024,
       LRISK_BASEUP = 2048, LRISK_SAVED = 0x40000000 };
/* The one cheat that has closed a tester's game (see LaunchCrashAdvice): its id and name in table.inc. */
#define LAUNCH_GEAR_CHEAT_ID   "gpp_unlock"
#define LAUNCH_GEAR_CHEAT_NAME L"Unlock all gear, emotes and taunts"
/* What LaunchCrashReason leaves to say: LADDER = cause unknown, name the next setting to turn off; SAID = the reason
   already says what to do; VRAM = the card's memory was full; DRIVER = the graphics driver stopped answering. */
enum { LHINT_LADDER, LHINT_SAID, LHINT_VRAM, LHINT_DRIVER };

#define MAX_GPUS 4
typedef struct {
    int count;
    wchar_t names[MAX_GPUS][128];
} LaunchGpuList;

typedef struct {
    wchar_t gpu[128];
    unsigned vendor;          /* PCI vendor: 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel */
    int vramMb;               /* dedicated video memory */
    int dlss;                 /* NVIDIA RTX and nvngx_dlss.dll in the DLSS folder */
    int threads, ramGb, monW, monH;
} LaunchPc;
void LaunchDetectPc(const int *v, const LaunchConfig *cfg, LaunchPc *pc);
void LaunchAutoSettings(const LaunchPc *pc, int *v);
/* Whether the PC is below what the game needs: 0 = no, 1 = expect a bad time, 2 = expect it not to be playable.
   what lists the parts that are too small, one per line. */
int  LaunchWeakPc(const LaunchPc *pc, wchar_t *what, int n);
int  LaunchWeakPcNew(const LaunchPc *pc);                   /* 1 = the player was not told about this hardware yet; remembers it */
int  LaunchUsableUpscaler(const LaunchPc *pc, int pro, int fsrThere);   /* the LO_PRO a start uses */
/* 1 = the settings ask for DLSS or FSR without PS5 Pro mode. Whether a start really runs so, the engine decides: it looks
   for the game's own code first, and keeps PS5 Pro mode when that is not found (gamePatch.cpp, DecideUpscalerMode). */
int  LaunchBaseUpscale(const int *v);
/* Whether a start has two players. The option, or Online mode: the engine takes a guest's controller only as player 2's. Who turns Two
   players off while Online mode is on means it: that is LO_TWO_PLAYERS = LTWO_NEVER, until Online mode is turned off. */
enum { LTWO_OFF, LTWO_ON, LTWO_NEVER };
int  LaunchTwoPlayers(const int *v);
int  LaunchClickSwitch(int *v, int opt);                    /* one click on an On/Off option; returns the other option that it changed, too, or -1 */
/* What the engine's log says it did about that. */
enum { LUP_UNKNOWN, LUP_BASE, LUP_KEPT };
int  LaunchUpscalerMode(const char *log);
void LaunchLastStartText(const LaunchSession *s, wchar_t *out, int n);   /* Home: what the last start did about it, or empty */
/* The picker's text for the chosen value of LO_PRO, which is not "PS5 Pro + ..." without PS5 Pro mode. */
const wchar_t *LaunchUpscalerName(const int *v, int value);
void LaunchFormatSummaryRan(const int *v, int mode, wchar_t *out, int n);   /* mode: LUP_ of the run it is about */
const wchar_t *LaunchVerTest(const wchar_t *v);              /* the "-test<n>" in a tester version's name, NULL in a release's */
int  LaunchVerNewer(const wchar_t *a, const wchar_t *b);     /* version a is newer than b */
void LaunchLogEnding(const char *log, char *out, int cap);  /* the end of a play log, for the issue form */
/* why the game ended, in plain words, when the end of its log names a cause we know; else empty */
int  LaunchCrashReason(const char *log, wchar_t *out, int cap);   /* returns an LHINT_ */
unsigned LaunchRiskBits(const int *v);                      /* the LRISK_ bits of these settings (never LRISK_CHEATS) */
/* After a crash: which setting to turn off or change next, in one or two sentences, or empty. now = the settings as
   they are (LaunchRiskBits, plus LRISK_CHEATS when a cheat is on and LRISK_GEAR when LAUNCH_GEAR_CHEAT_ID is). */
void LaunchCrashAdvice(const LaunchSession *s, unsigned now, wchar_t *out, int cap);
/* The game ended itself: what to tell the player. infoMissing = LaunchGameInfoMissing of the game folder. */
void LaunchSelfExitText(int infoMissing, wchar_t *out, int cap);
/* The same from the exit code alone, for a game that never started: Windows could not load one of its files. */
void LaunchExitReason(unsigned long code, wchar_t *out, int cap);
void LaunchLogSkipped(const char *log, char *out, int cap); /* the game patches the engine left out on this game version: "No crowd, Pace v3" */
int  LaunchUpscaler(const LaunchPc *pc);                    /* what the presets upscale with: 1 = DLSS, 2 = FSR */
double LaunchScreenHz(void);                                /* the primary screen's exact refresh rate, 0 = unknown */
void LaunchFrameMs(int opt, double hz, wchar_t *out, int n); /* the engine's frame cap in ms, empty = none */
int  LaunchAssetSha256(const char *json, const wchar_t *file, char hex[65]);   /* from GitHub's release JSON */
char *LaunchNewerRelease(const char *json, const wchar_t *mine, const wchar_t *suffix, wchar_t *tag, int n);   /* from GitHub's list of releases */
int  LaunchFileSha256(HANDLE h, char hex[65]);
void LaunchFsrDir(const LaunchConfig *cfg, wchar_t *out, int n);   /* AMD FSR runtime folder */
void LaunchFgDir(const LaunchConfig *cfg, wchar_t *out, int n);
/* NVIDIA frame generation files in the dlss folder: returns how many are missing (names in missing),
   *unlocker = 1 when MFGUnlocker.dll is there too. */
int  LaunchNvFgStatus(const LaunchConfig *cfg, wchar_t *missing, int n, int *unlocker);
/* NVIDIA's files that the chosen options need and the dlss folder lacks, on a card that can use them (an RTX card):
   LNV_DLSS = nvngx_dlss.dll for PS5 Pro + DLSS, LNV_STREAMLINE = the Streamline files for NVIDIA frame generation.
   The launcher fetches them on the player's PC from NVIDIA's own GitHub; they are never shipped here. */
#define LNV_DLSS       1
#define LNV_STREAMLINE 2
int  LaunchNvNeed(const int *v, const LaunchConfig *cfg, const LaunchPc *pc);
/* NVIDIA's Streamline SDK package, the version the engine is built for (3rdparty/Streamline/include/sl_version.h):
   where it is, its SHA-256 as GitHub lists it, and its size in bytes. */
extern const wchar_t *const LAUNCH_SL_URL;
extern const char *const LAUNCH_SL_SHA256;
#define LAUNCH_SL_BYTES 276016170u
/* Takes NVIDIA's files out of the downloaded package zip into dir (the dlss folder): the zip must have the SHA-256
   sha, run starts Windows' tar on it (0 = it worked) to unpack bin\x64 into the empty folder work, and every file
   must have the size NVIDIA's has before any of them moves into dir. Reflex's NvLowLatencyVk.dll and NVIDIA's license
   texts come with them. withDlss: nvngx_dlss.dll as well.
   0 = done, 1 = not NVIDIA's package (damaged or changed), 2 = could not unpack it, 3 = a file is missing or has
   another size, 4 = could not write into dir. */
int  LaunchNvUnpack(const wchar_t *zip, const char *sha, const wchar_t *work, const wchar_t *dir, int withDlss,
                    int (*run)(wchar_t *cmd));    /* AMD frame generation runtime folder */   /* sets the hardware-dependent options in v (no save) */

extern const LaunchOpt LOPTS[NLOPTS];
extern const wchar_t *LTAB_NAME[NLTABS];
extern const wchar_t *LPRESET_NAME[NLPRESETS];
extern const wchar_t *LLANG_NAME[30];

/* Settings persistence & migration */
void LaunchLoad(int *v, LaunchConfig *cfg);
void LaunchFirstRun(int *v, const LaunchConfig *cfg);   /* public build: picks starting graphics once */
void LaunchSave(int opt, int value);
void LaunchSavePath(int which, const wchar_t *path);
void LaunchSaveUserName(const wchar_t *name);

/* The player's name. The game keeps it in LNAMEMAX bytes of UTF-8: a Latin letter without accent takes 1, one with an accent and a
   Cyrillic one 2, a Korean one 3, a sign outside the basic plane (two wchar_t, a surrogate pair) 4. A name holds whole letters only.
   Every name goes through here before it gets into LaunchConfig.userName; the game, the box in Settings and both reports read that. */
enum { LNAMEMAX = 16 };
int  LaunchNameBytes(const wchar_t *name);                        /* its size in UTF-8 */
int  LaunchNameCut(const wchar_t *name, wchar_t out[32]);         /* the whole letters from its start that fit; without " and control characters. Its size */
int  LaunchNameType(wchar_t name[32], wchar_t *half, wchar_t ch); /* one WM_CHAR: 1 = taken (or the first half of a pair, kept in half), 0 = refused, name is as it was */
void LaunchNameBack(wchar_t name[32], wchar_t *half);             /* Backspace: without its last letter */
void LaunchNameCount(const wchar_t *name, wchar_t *out, int n);   /* "15/16" */

int  LaunchLoadUiLang(void);         /* the launcher's language (lang.h): the chosen one, else the one of Windows */
void LaunchSaveUiLang(int lang);
void LaunchDetectDefaultPaths(LaunchConfig *cfg, int overwriteExisting);

/* Defaults & graphics presets */
int  LaunchDetectPreset(const int *v);
void LaunchApplyPreset(int preset, int upscaler, int *v, int save);
void LaunchRestoreTabDefaults(int tab, int *v, LaunchConfig *cfg, int save);
void LaunchRestoreAllDefaults(int *v, LaunchConfig *cfg, int save);

/* The game's own version ("01.006.000", sce_sys\\param.json, else by the code in eboot.bin), "" when it cannot be read; old = before 01.006, which
   the game patches are made for (on older versions the engine leaves out the ones that do not fit). */
/* The game as one packed .zar file (a ZArchive) instead of a folder: 0 = not named .zar, 1 = a .zar file,
   -1 = named .zar but missing or not a ZArchive. gameDir holds the file's path then. */
int  LaunchZarFile(const wchar_t *path);
void LaunchGameVersion(const wchar_t *gameDir, wchar_t *ver, int n);
int  LaunchGameVersionOld(const wchar_t *ver);
int  LaunchGameInfoMissing(const wchar_t *gameDir);   /* no readable sce_sys\\param.json (GitHub #13, #14, #36, #38): 1 = but UFC 6
                                                         by its eboot.bin, where the engine gets title and version, too (only
                                                         a memory size is missing, if the file names one); 2 = not that either */

/* ---- Controls page: which key, mouse button or controller button presses which button of the PS5 pad.
   Keys are saved by SDL's key names, which the engine reads (--keymap); "Mouse:Left" and so on are mouse buttons.
   Controller buttons are saved by their place on the pad (--padmap, the engine's common/padMap.h). */
enum { LCG_FACE, LCG_SHOULDER, LCG_DPAD, LCG_LSTICK, LCG_RSTICK, LCG_OTHER, NLCGROUPS };
typedef struct {
    const char *id;          /* the engine's name of the control */
    const wchar_t *label;    /* on the page */
    int group;               /* LCG_ */
    const wchar_t *defKey;   /* the engine's own keyboard layout */
    const char *defPad;      /* the controller button that presses it, NULL = a stick direction (not remapped) */
} LaunchCtl;
#define NLCTLS 25
extern const LaunchCtl LCTLS[NLCTLS];
extern const wchar_t *const LCGROUP_NAME[NLCGROUPS];
typedef struct { const char *id; const wchar_t *label, *chip; } LaunchPadIn;   /* a controller button: menu text, short text */
#define NLPADIN 22
extern const LaunchPadIn LPADIN[NLPADIN];
#define NLMOUSESPEED 5
extern const wchar_t *const LMOUSESPEED_NAME[NLMOUSESPEED];
typedef struct {
    wchar_t key[NLCTLS][24];   /* "" = no key */
    char pad[NLCTLS][16];      /* "" = no button (always for the stick directions) */
    int mouseSpeed;            /* 0..NLMOUSESPEED-1, 2 = normal: how fast the mouse moves the right stick (F7 in the game) */
} LaunchControls;
void LaunchControlsDefault(LaunchControls *c);
void LaunchControlsLoad(LaunchControls *c);
void LaunchControlsSave(const LaunchControls *c);
int  LaunchKeysCustom(const LaunchControls *c);    /* the keyboard differs from the engine's own layout */
int  LaunchPadCustom(const LaunchControls *c);
/* Give a control a key or button. Whatever control had it gets this control's old one, so nothing is lost. */
void LaunchKeyAssign(LaunchControls *c, int ctl, const wchar_t *key);
void LaunchPadAssign(LaunchControls *c, int ctl, const char *input);
/* A Windows key (wParam and lParam of WM_KEYDOWN) as SDL's key name: 1 = ok, 0 = not a key the game can use,
   -1 = the engine keeps this key for itself (Esc, F1, F2, F3, F7, F9, F11). */
int  LaunchKeyName(unsigned vk, unsigned long lparam, wchar_t *out, int cap);
void LaunchKeyLabel(const wchar_t *key, wchar_t *out, int cap);   /* how the page shows a key: "Enter", "Left click", "Not set" */
const LaunchPadIn *LaunchPadInput(const char *id);              /* NULL = unknown or "" */
/* The game's arguments for all of it: "" while everything is as the engine has it. 0 = did not fit in cap. */
int  LaunchControlsArgs(const LaunchControls *c, wchar_t *out, int cap);

/* Validation, GPUs, sessions, launching */
void LaunchValidatePaths(const int *v, const LaunchConfig *cfg, LaunchPathStatus *st);
void LaunchEnumGpus(LaunchGpuList *out);
void LaunchGetLastSession(LaunchSession *out);
int  LaunchStart(const int *v, const LaunchConfig *cfg, wchar_t *msg, int n);
int  LaunchRunning(void);
int  LaunchCoreKeepCleanup(const wchar_t *runDir);   /* after an engine crash, also one with no launcher open */
void LaunchOpenLogs(const LaunchConfig *cfg);
/* After a crash: 1 if the next start would be a crash report run (the UI asks the player first); Skip = start normally. */
int  LaunchAfterCrashPending(void);
void LaunchSkipAfterCrash(void);
void LaunchOpenLastLog(void);
/* Problem report: _Reports\UFC6-Report-<time>.zip with PC info, settings and the last game's log (user and PC
   names removed), then opens the GitHub issue form, prefilled (a test version also with the log's measuring lines). extra = more report lines (launcher version, cheats).
   open = 0 (script tests): opens nothing and writes the issue link to _Reports\_issue_url.txt. */
void LaunchReportTest(const wchar_t *log, const wchar_t *version);   /* self-test only: reports about this log by a launcher of this version, nothing else is started; NULL = off */
void LaunchResLabel(int res, int out, wchar_t *buf, int n);   /* "1080p": the 3D height of a render step at an output */
int  LaunchMakeReport(const int *v, const LaunchConfig *cfg, const wchar_t *extra, int open, wchar_t *msg, int n);
/* Reports that a test version sends by itself after a game, if the player said yes (autoreport.inc). Without the form's ids
   in brand.h, and in a release, there is no such thing: There = 0, no question, nothing sent. */
int  LaunchAutoReportThere(void);
int  LaunchAutoReportAsk(void);      /* 1 = there, and the player was not asked yet */
int  LaunchAutoReportOn(void);
int  LaunchPlayNeedsYes(void);       /* 1 = PLAY has to wait: a test version starts the game only after a yes to the reports. 0 in a release and without the form */
void LaunchAutoReportSet(int on);    /* the player's answer, or the row in Settings */
void LaunchAutoReportSay(int on);    /* the same for this run of the launcher only: nothing is stored */
/* For the last game s, when it was started with this on, has ended and has no report yet: sends one on a thread of its own and posts
   msg to tell when that is over. v: the settings now (those of the start are used when this launcher started the game); extra as in LaunchMakeReport. */
void LaunchAutoReport(const int *v, const LaunchConfig *cfg, const wchar_t *extra, const LaunchSession *s, HWND tell, UINT msg);
int  LaunchAutoReportState(wchar_t *when, int n);            /* the last one: 1 = sent, 0 = could not be sent, -1 = there was none; when = "2026-12-30 14:02" */
int  LaunchAutoReportCopy(const LaunchConfig *cfg, int open);   /* the copy of the last one: 0 = there is none; open = 1 shows it */
int  LaunchAutoReportStarted(void);  /* how many LaunchAutoReport has started: for the self-test */
/* A test version switches a speed-up of the engine on in some games by itself, only while it may send reports; they say in which (tries.inc). */
int  LaunchTriesOn(void);            /* the row in Settings: on until the player switches it off */
void LaunchTriesSet(int on);
void LaunchTriesAllow(int yes);      /* before LaunchStart: 0 = never in this start (as it is until somebody says 1) */
void LaunchTryEnded(LaunchSession *s);   /* the last game has ended, or a launcher starts: what that game says of the speed-up is remembered; sets s->tryOff and s->tryLook */
void LaunchTryLooked(LaunchSession *s, int wrong);   /* tryLook was 1, wrong = 1: the picture was wrong, that speed-up is off from now on; it was 2, wrong = 0: he takes that back */
int  LaunchSendTest(void);           /* --send-test: 0 = the form took a test report */
void LaunchAutoReportTest(int what); /* self-test and pictures of the pages: as if a form was filled in, with settings of its own; sends nothing. 0 = back to normal */
void LaunchAutoReportStored(int answer, int older);   /* self-test: the answer that is stored */
void LaunchRegTest(int left);        /* self-test: Windows stores so many more values and then refuses; -1 = it stores all */
void LaunchFormatSummary(const int *v, wchar_t *out, int n);
int  LaunchSelfTest(void);
int  LaunchOptHidden(int opt);       /* 1 = not shown in this build (public build: engine choice, X20) */

/* EasySMX X20 enhancement daemon */
enum {
    X20_STOPPED,
    X20_RUNNING,
    X20_NOT_FOUND,
    X20_EXITED
};

typedef struct {
    int state;                       /* X20_* */
    DWORD exitCode;                  /* valid when state == X20_EXITED */
    wchar_t logFile[MAX_PATH];       /* full path to latest _x20.log, or empty */
} X20Status;

int  X20ValidateDir(const wchar_t *x20Dir);
int  X20Start(const LaunchConfig *cfg, wchar_t *msg, int n);
void X20Stop(void);
void X20GetStatus(const LaunchConfig *cfg, X20Status *out);
void X20OpenLog(void);
int  X20RunBleTest(const LaunchConfig *cfg, char *outBuf, int outCap, DWORD *exitCode, int *timedOut);

#ifdef __cplusplus
}
#endif
#endif
