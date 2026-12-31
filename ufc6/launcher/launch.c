// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

/* UFC 6 Launcher - backend implementation.
   Starts our KytyPS5 build of UFC 6 with the A/B-measured engine switch set and the user's chosen settings:
   - BuildPatch() derives _launcher-patch.json from portheon-patch.json (never modified) by filtering disabled mods,
     patching the fixed render-scale displacement, and appending native-1440p and PS5 Pro/DLSS rows as needed.
   - LaunchStart() applies the exact A/B-tested environment variables, builds the emulator command line, redirects
     output to <runDir>\_Logs\<timestamp>_play.log, optionally spawns nvidia-smi CSV logging in a kill-on-close job,
     and records the last session in HKCU\Software\UFC6-Cheats.
   - Existing registry keys ("launch.<id>") are preserved and migrated seamlessly (including splitting legacy
     "launch.film" into the four individual film-effect switches). */
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#include <dxgi.h>
#include <tlhelp32.h>
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "launch.h"
#include "lang.h"
#include "brand.h"
#include <intrin.h>
#include "../../src/common/ufc6Code.h"   /* UFC 6 by the code in its eboot.bin */

/* The engine is built with AVX2 (and PGO): on a CPU or OS without AVX2 it would crash at start. */
static int CpuHasAvx2(void)
{
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    if (!(r[2] & (1 << 27)) || !(r[2] & (1 << 28))) return 0;     /* OSXSAVE, AVX */
    if ((_xgetbv(0) & 6) != 6) return 0;                           /* OS saves the YMM registers */
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 5)) != 0;                                  /* AVX2 */
}

#pragma comment(lib, "dxgi.lib")

const wchar_t *LTAB_NAME[NLTABS] = {   /*tr*/
    L"Display", L"Graphics", L"Audio", L"Controls", L"Game", L"Advanced"
};

const wchar_t *LPRESET_NAME[NLPRESETS] = {   /*tr*/
    L"Low", L"Medium", L"High", L"Ultra", L"Custom"
};

/* Standard PS4/PS5 SceSystemParamLang table (0..29).
   1 (English US) verified in emulator_help.txt:36; 18 (English UK) used in original launch.c:216. */
const wchar_t *LLANG_NAME[30] = {   /*tr*/
    L"Japanese (0)",            L"English - US (1)",       L"French (2)",
    L"Spanish - Spain (3)",     L"German (4)",             L"Italian (5)",
    L"Dutch (6)",               L"Portuguese - PT (7)",    L"Russian (8)",
    L"Korean (9)",              L"Chinese - Trad (10)",    L"Chinese - Simp (11)",
    L"Finnish (12)",            L"Swedish (13)",           L"Danish (14)",
    L"Norwegian (15)",          L"Polish (16)",            L"Portuguese - BR (17)",
    L"English - UK (18)",       L"Turkish (19)",           L"Spanish - LatAm (20)",
    L"Arabic (21)",             L"French - Canada (22)",   L"Czech (23)",
    L"Hungarian (24)",          L"Greek (25)",             L"Romanian (26)",
    L"Thai (27)",               L"Vietnamese (28)",        L"Indonesian (29)"
};

static const struct { int w, h; } WIN_SIZES[4] = {
    { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 }
};

static const wchar_t *PRESENT_NAMES[3] = { L"Mailbox", L"Fifo", L"Immediate" };

const LaunchOpt LOPTS[NLOPTS] = {   /*tr*/
    /* ---- Display ---- */
    { "window", L"Display mode",
      L"Borderless fullscreen matches your desktop; windowed uses the size below.",
      NULL, LTAB_DISPLAY, LK_SEG, 1, 0, 0, 0, 0, 2, { L"Fullscreen", L"Windowed" } },
    { "winsize", L"Window size",
      L"Window dimensions when running in Windowed mode.",
      NULL, LTAB_DISPLAY, LK_SEG, 1, 2, 0, 0, 0, 4, { L"1280x720", L"1600x900", L"1920x1080", L"2560x1440" } },
    { "output2", L"Output resolution",
      L"Picture and menu size; pick your monitor's. 720p, 900p, 4K untested.",
      L"Performance: Medium", LTAB_DISPLAY, LK_SEG, 1, OUT_1080, 0, 0, 0, 5, { L"720p", L"900p", L"1080p", L"1440p", L"4K" } },
    { "res3d", L"Render resolution",
      L"3D detail; menus stay sharp. Lower is faster.",
      L"Performance: High", LTAB_DISPLAY, LK_SEG, 1, RES_720, 0, 0, 0, 11,
      { L"360p", L"480p", L"540p", L"648p", L"720p", L"810p", L"900p", L"1080p", L"1080p+", L"1296p", L"1440p" } },
    { "fps", L"Frame-rate cap",
      L"60 FPS keeps frame pacing even. If your PC cannot hold 60, a cap it can hold feels smoother.",
      NULL, LTAB_DISPLAY, LK_SEG, 1, 0, 0, 0, 0, 5, { L"60 FPS", L"Off", L"50", L"40", L"30" } },   /* saved by index: append only */
    { "present", L"VSync / Present mode",
      L"Mailbox: low lag, no tearing. Fifo: strict VSync. Immediate: can tear.",   /* (longer was cut off on the page) */
      NULL, LTAB_DISPLAY, LK_SEG, 0, 0, 0, 0, 0, 3, { L"Mailbox", L"Fifo", L"Immediate" } },
    { "hdr", L"HDR10 output",
      L"Enable HDR10 presentation when supported by your display and Windows.",
      NULL, LTAB_DISPLAY, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "gpu", L"GPU adapter",
      L"Vulkan physical device index (--gpu). Auto lets Kyty choose the default adapter.",
      NULL, LTAB_DISPLAY, LK_GPU, 0, 0, 0, MAX_GPUS, 1, 0, { 0 } },

    /* ---- Graphics ---- */
    { "pro", L"Upscaling / PS5 Pro mode",
      L"Upscaler: DLSS for NVIDIA RTX, FSR for any card.",
      L"Performance: High", LTAB_GRAPHICS, LK_SEG, 1, 0, 0, 0, 0, 3, { L"Off", L"PS5 Pro + DLSS", L"PS5 Pro + FSR" } },
    { "dlss", L"Upscaler quality",
      L"Size drawn inside (DLAA = full size). FSR up to 1080p: use Quality or DLAA.",
      L"Performance: High", LTAB_GRAPHICS, LK_SEG, 1, 3, 0, 0, 0, 5, { L"DLAA", L"Quality", L"Balanced", L"Performance", L"Ultra Perf." } },
    { "fsr_ver", L"FSR version",
      L"Auto picks the newest for your card. If FSR is slow, try FSR 3.",
      NULL, LTAB_GRAPHICS, LK_SEG, 0, 0, 0, 0, 0, 2, { L"Auto", L"FSR 3" } },
    { "fg", L"Frame generation",
      L"Doubles shown frames (60 to 120). Needs PS5 Pro mode and a 120 Hz+ screen.",
      L"Smoothness: High", LTAB_GRAPHICS, LK_SEG, 0, 0, 0, 0, 0, 3, { L"Off", L"AMD FSR", L"NVIDIA" } },
    { "lowlat", L"Low latency",
      L"Less controller lag: the game runs at most 2 frames ahead, plus AMD Anti-Lag where the driver has it (new, please tell us how it feels). May cost a little FPS. NVIDIA Reflex is left out for now: with it the game closed while starting on a tester's PC.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "fastcopy", L"Faster screen copy",
      L"Each frame reaches the screen about 2.5 ms sooner (less controller lag). In our tests it cost 0 to 0.5 FPS. On AMD it may also lift a 30 FPS lock (untested). Does nothing with frame generation on.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "multithread", L"Multi-thread rendering",
      L"Two extra CPU threads prepare part of each frame's draws, so the GPU thread does less: more FPS and steadier frames in fights. Turn it off if the game crashes. Needs 6 or more CPU cores (8 or more threads); untested on AMD graphics cards.",
      L"Performance: High", LTAB_GRAPHICS, LK_TOGGLE, 0, 1, 0, 1, 1, 0, { 0 } },
    { "fastpoll", L"Faster controller reading",
      L"The game reads the controller every 2 ms instead of every 8 ms, so a press reaches the game about 3 ms sooner on average (up to 6 ms). Not yet checked by hand for combo and repeat timing. Made for game version 01.006; on other versions it is used when its code is found there.",
      NULL, LTAB_CONTROLS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "shadowq", L"Shadow quality",
      L"Quarter renders shadow maps at 1/4 resolution, whatever shadow level the game uses, for higher FPS.",
      L"Performance: High", LTAB_GRAPHICS, LK_SEG, 1, 1, 0, 0, 0, 2, { L"Full", L"Quarter" } },
    { "crowd", L"Crowd",
      L"Off saves the most FPS. Reduced: same people, a small saving.",
      L"Performance: Very High", LTAB_GRAPHICS, LK_SEG, 1, 1, 0, 0, 0, 3, { L"On", L"Off", L"Reduced" } },   /* saved by index: 1 = off since it was a switch */
    { "dof", L"Depth of field",
      L"Background blur during fights, walkouts, and replays.",
      L"Performance: Low", LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "blur", L"Motion blur",
      L"Per-object and camera motion blur during fast strikes.",
      L"Performance: Low", LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "film_grain", L"Film grain",
      L"Broadcast film grain noise overlay.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "film_filmic", L"Filmic pass",
      L"Cinematic tone-mapping post-process pass.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "film_vignette", L"Vignette",
      L"Darkened edges around the screen corners.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "film_dirt", L"Lens dirt",
      L"Broadcast camera lens dirt and bloom smudges.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE_INV, 1, 1, 0, 1, 1, 0, { 0 } },
    { "fxaa", L"FXAA (post)",
      L"Emulator-level post-process anti-aliasing on the presented frame.",
      L"Performance: Low", LTAB_GRAPHICS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "tuned", L"Optimized shaders",
      L"Hand-tuned faster rewrites of heavy shadows, anti-aliasing, and cloth shaders.",
      L"Performance: High", LTAB_GRAPHICS, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },

    /* ---- Audio ---- */
    { "audio_master", L"Master volume",
      L"Overall volume on the main PC output (0-200%).",
      NULL, LTAB_AUDIO, LK_SLIDER, 0, 100, 0, 200, 5, 0, { 0 } },
    { "audio_main", L"Game sound",
      L"Main game effects and commentary volume (0-200%).",
      NULL, LTAB_AUDIO, LK_SLIDER, 0, 100, 0, 200, 5, 0, { 0 } },
    { "audio_music", L"Music (BGM)",
      L"Menu and walkout music volume on BGM ports (0-200%).",
      NULL, LTAB_AUDIO, LK_SLIDER, 0, 100, 0, 200, 5, 0, { 0 } },
    { "audio_pad", L"Controller speaker on PC",
      L"Controller-speaker audio routed to PC speakers when no DualSense handles it (0-200%).",
      NULL, LTAB_AUDIO, LK_SLIDER, 0, 30, 0, 200, 5, 0, { 0 } },

    /* ---- Controls ---- */
    { "dualsense", L"DualSense features",
      L"Enable native DualSense vibration, adaptive triggers, and controller speaker (--dualsense-fix).",
      NULL, LTAB_CONTROLS, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },
    { "ctrl_vib", L"Vibration intensity",
      L"DualSense rumble strength (0-100%).",
      NULL, LTAB_CONTROLS, LK_SLIDER, 0, 100, 0, 100, 5, 0, { 0 } },
    { "ctrl_vol", L"Controller speaker volume",
      L"Built-in DualSense speaker volume (0-100%).",
      NULL, LTAB_CONTROLS, LK_SLIDER, 0, 50, 0, 100, 5, 0, { 0 } },
    { "ctrl_color", L"Lightbar color",
      L"Override the DualSense lightbar color (--controller-color #RRGGBB).",
      NULL, LTAB_CONTROLS, LK_COLOR, 0, 0, 0, 0, 0, 0, { 0 } },
    { "two_players", L"Two players",
      L"The second controller is player 2. To swap: Esc in the game, Swap players. Or: both controllers off, wait 15 seconds, player 1's on first. Connect both first.",
      NULL, LTAB_CONTROLS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },

    /* ---- Game ---- */
    { "lang", L"Console language",
      L"System language reported to the game (18 = English UK is our tested default).",
      NULL, LTAB_GAME, LK_LANG, 0, 18, 0, 29, 1, 0, { 0 } },
    { "intro", L"Skip intro logos",
      L"Shortens startup legal timers and intro movies.",
      NULL, LTAB_GAME, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },
    { "unlock", L"Unlock all fighters and skins",
      L"Unlocks all roster fighters and cosmetic skins in-game.",
      NULL, LTAB_GAME, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },
    { "trophy", L"Trophy notifications",
      L"Show trophy unlock toast banners and play their sound.",
      NULL, LTAB_GAME, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    { "online", L"Online mode (Parsectagon)",
      L"Online lobbies (F10). Turns on Two players, too, for your guest's controller. Off keeps the overlay's menu and hotkeys out of the game.",
      NULL, LTAB_GAME, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },

    /* ---- Advanced ---- */
    { "engine", L"Engine build",
      L"Daily is the tested build. Test build (kyty_emulator-merge.exe) is for trying new changes.",
      NULL, LTAB_ADVANCED, LK_SEG, 1, 0, 0, 0, 0, 2, { L"Daily", L"Test build" } },
    { "overlay", L"Performance overlay",
      L"Show FPS and frame-time telemetry in a corner of the game (F2).",
      NULL, LTAB_ADVANCED, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },
    { "diag", L"Diagnostics log",
      L"Every 30 seconds, log how often the engine waited for the graphics card, plus nvidia-smi clocks/temps, to _Logs.",
      NULL, LTAB_ADVANCED, LK_TOGGLE, 1, 1, 0, 1, 1, 0, { 0 } },
    { "crash_report", L"Crash report mode",
      L"If the game crashes, the log names the exact GPU step. Costs about a third of the FPS in fights and turns Multi-thread rendering off for that run: turn it on only to send us a crash log.",
      NULL, LTAB_ADVANCED, LK_TOGGLE, 1, 0, 0, 1, 1, 0, { 0 } },
    { "extra_logs", L"Extra logs",
      L"Writes much more to the play log (frame pacing, each step of a frame, stuck GPU work, FSR and frame generation checks). Turn it on to send us a log of slow motion, flashing or stutter.",
      NULL, LTAB_ADVANCED, LK_TOGGLE, 1, 0, 0, 1, 1, 0, { 0 } },
    { "async_pipe", L"Async pipelines",
      L"Skip draws whose pipeline is still compiling instead of stalling.",
      L"Performance: High", LTAB_ADVANCED, LK_TOGGLE, 0, 1, 0, 1, 1, 0, { 0 } },
    { "shader_pre", L"Shader precompile",
      L"Replay recorded shaders before drawing to reduce in-fight stutter.",
      L"Performance: Medium", LTAB_ADVANCED, LK_TOGGLE, 0, 1, 0, 1, 1, 0, { 0 } },
    { "x20", L"EasySMX X20 enhancement daemon",
      L"Starts the X20 helper in the background, reads the controller passively, and changes nothing about how the game gets input.",
      NULL, LTAB_ADVANCED, LK_TOGGLE, 1, 0, 0, 1, 1, 0, { 0 } },

    /* ---- Graphics, added later: new options go at the end ---- */
    { "baseup", L"Upscaler without PS5 Pro mode",
      L"Only helps if your graphics card is the limit. No ray-traced shadows. In its one test, the game crashed.",
      NULL, LTAB_GRAPHICS, LK_TOGGLE, 0, 0, 0, 1, 1, 0, { 0 } },
    /* ---- Controls, under Two players ---- */
    { "player1", L"Player 1 plays with",
      L"Keyboard: the first controller is player 2, so one controller is enough.",
      NULL, LTAB_CONTROLS, LK_SEG, 0, 0, 0, 0, 0, 2, { L"Controller", L"Keyboard" } }
};

/* ---------------------------------------------------------------- registry & paths */
#ifdef UFC6_PUBLIC
#define LAUNCH_KEY L"Software\\UFC6-Kyty-Launcher"   /* the public build keeps its own settings */
#else
#define LAUNCH_KEY L"Software\\UFC6-Cheats"
#endif
static int g_testKey;   /* the self-test of the reports that go by themselves: settings of its own, never the player's */
static const wchar_t *Key(void)
{
    if (g_testKey) return LAUNCH_KEY L"-selftest";
    return GetEnvironmentVariableW(L"UFC6CHEATS_TESTKEY", NULL, 0)
        ? LAUNCH_KEY L"-test" : LAUNCH_KEY;
}

/* options the public build does not show: one engine build ships, and the X20 helper is a separate project */
int LaunchOptHidden(int opt)
{
#ifdef UFC6_PUBLIC
    return opt == LO_ENGINE || opt == LO_X20;
#else
    (void)opt; return 0;
#endif
}

static int RegReadDword(const wchar_t *name, DWORD *out)
{
    DWORD sz = sizeof(*out);
    return RegGetValueW(HKEY_CURRENT_USER, Key(), name, RRF_RT_REG_DWORD, NULL, out, &sz) == ERROR_SUCCESS;
}

static int g_regLeft = -1;   /* the self-test: how many more values are stored before Windows refuses; -1 = no such thing */
static int RegRefuses(void) { return g_regLeft >= 0 && g_regLeft-- == 0 ? (g_regLeft = 0, 1) : 0; }

static void RegWriteDword(const wchar_t *name, DWORD val)
{
    HKEY k;
    if (RegRefuses()) return;
    if (!RegCreateKeyExW(HKEY_CURRENT_USER, Key(), 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) {
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&val, sizeof val);
        RegCloseKey(k);
    }
}

static int RegReadStr(const wchar_t *name, wchar_t *buf, DWORD cap)
{
    DWORD sz = cap * sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, Key(), name, RRF_RT_REG_SZ, NULL, buf, &sz) == ERROR_SUCCESS) {
        buf[cap - 1] = 0;
        return 1;
    }
    return 0;
}

static void RegWriteStr(const wchar_t *name, const wchar_t *val)
{
    HKEY k;
    if (RegRefuses()) return;
    if (!RegCreateKeyExW(HKEY_CURRENT_USER, Key(), 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) {
        RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
        RegCloseKey(k);
    }
}

static void TrimTrailingSlash(wchar_t *p)
{
    size_t n = wcslen(p);
    while (n > 3 && (p[n - 1] == L'\\' || p[n - 1] == L'/')) p[--n] = 0;
}

static int PathExists(const wchar_t *p)
{
    return p && p[0] && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static int DirExists(const wchar_t *p)
{
    if (!p || !p[0]) return 0;
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* The game as one packed file instead of a folder: a ZArchive (.zar), which the engine reads in place
   (kyty_emulator --game file.zar). 0 = the path is not named .zar, 1 = a .zar file that ends as a ZArchive does
   (version 0x61bf3a01 and magic 0x169f52d6, big-endian), -1 = named .zar, but missing or not a ZArchive.
   The launcher does not look inside: that takes the engine's unpacking code. */
int LaunchZarFile(const wchar_t *p)
{
    static const unsigned char END[8] = { 0x61, 0xbf, 0x3a, 0x01, 0x16, 0x9f, 0x52, 0xd6 };
    unsigned char tail[8]; DWORD got = 0; LARGE_INTEGER at;
    const size_t n = p ? wcslen(p) : 0;
    if (n < 5 || _wcsicmp(p + n - 4, L".zar")) return 0;
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    at.QuadPart = -8;
    const int ok = SetFilePointerEx(h, at, NULL, FILE_END) && ReadFile(h, tail, 8, &got, NULL) && got == 8 && !memcmp(tail, END, 8);
    CloseHandle(h);
    return ok ? 1 : -1;
}

static void JoinPath(wchar_t *out, int cap, const wchar_t *a, const wchar_t *b)
{
    size_t la = wcslen(a);
    if (la > 0 && (a[la - 1] == L'\\' || a[la - 1] == L'/'))
        _snwprintf(out, cap, L"%s%s", a, b);
    else
        _snwprintf(out, cap, L"%s\\%s", a, b);
    out[cap - 1] = 0;
}

int LaunchNvFgStatus(const LaunchConfig *cfg, wchar_t *missing, int n, int *unlocker)
{
    static const wchar_t *const need[] = { L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll",
                                           L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll" };
    wchar_t p[MAX_PATH];
    int count = 0;
    if (missing && n > 0) missing[0] = 0;
    for (int i = 0; i < (int)(sizeof need / sizeof need[0]); i++) {
        JoinPath(p, MAX_PATH, cfg->dlssDir, need[i]);
        if (PathExists(p)) continue;
        if (missing && n > 0) {
            size_t len = wcslen(missing);
            _snwprintf(missing + len, n - len, L"%s%s", count ? L", " : L"", need[i]);
            missing[n - 1] = 0;
        }
        count++;
    }
    JoinPath(p, MAX_PATH, cfg->dlssDir, L"MFGUnlocker.dll");
    if (unlocker) *unlocker = PathExists(p);
    return count;
}

/* NVIDIA's files in bin\x64 of the Streamline SDK 2.14.16 package, with their sizes there. The first six are the
   ones LaunchNvFgStatus asks for. Then what Reflex needs on Vulkan, NVIDIA's license texts for these files, and last
   the same nvngx_dlss.dll that NVIDIA's DLSS repository has (only when the dlss folder has none). */
const wchar_t *const LAUNCH_SL_URL =
    L"https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.16/streamline-sdk-v2.14.16.zip";
const char *const LAUNCH_SL_SHA256 = "32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b";
#define SL_NFILES 10
static const struct { const wchar_t *name; unsigned size; } SL_FILES[SL_NFILES] = {
    { L"sl.interposer.dll", 652928 }, { L"sl.common.dll", 843904 },       { L"sl.dlss_g.dll", 637056 },
    { L"sl.reflex.dll", 388736 },     { L"sl.pcl.dll", 360064 },          { L"nvngx_dlssg.dll", 7506544 },
    { L"NvLowLatencyVk.dll", 57840 }, { L"reflex.license.txt", 20504 },   { L"nvngx_dlss.license.txt", 26727 },
    { L"nvngx_dlss.dll", 58956912 } };

int LaunchNvNeed(const int *v, const LaunchConfig *cfg, const LaunchPc *pc)
{
    if (!v[LO_PRO] || LaunchUpscaler(pc) != 1) return 0;   /* a GTX, Radeon or Intel card can use neither */
    int need = 0;
    wchar_t probe[MAX_PATH];
    JoinPath(probe, MAX_PATH, cfg->dlssDir, L"nvngx_dlss.dll");
    if (v[LO_PRO] == 1 && !PathExists(probe)) need |= LNV_DLSS;
    if (v[LO_FG] == 2 && LaunchNvFgStatus(cfg, NULL, 0, NULL) > 0) need |= LNV_STREAMLINE;
    return need;
}

int LaunchNvUnpack(const wchar_t *zip, const char *sha, const wchar_t *work, const wchar_t *dir, int withDlss,
                   int (*run)(wchar_t *cmd))
{
    const int count = withDlss ? SL_NFILES : SL_NFILES - 1;
    char hex[65];
    wchar_t cmd[1400], from[MAX_PATH], to[MAX_PATH];
    /* open until it is unpacked: other programs can read the zip but not change it after the check */
    HANDLE zh = CreateFileW(zip, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (zh == INVALID_HANDLE_VALUE) return 1;
    int why = LaunchFileSha256(zh, hex) && !strcmp(hex, sha) ? 0 : 1;
    if (!why) {
        int len = _snwprintf(cmd, 1400, L"tar.exe -xf \"%s\" -C \"%s\"", zip, work);
        for (int i = 0; i < count && len > 0 && len < 1300; i++)
            len += _snwprintf(cmd + len, 1400 - len, L" bin/x64/%s", SL_FILES[i].name);
        cmd[1399] = 0;
        if (len <= 0 || len >= 1300 || run(cmd) != 0) why = 2;
    }
    CloseHandle(zh);
    for (int i = 0; i < count && !why; i++) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        _snwprintf(from, MAX_PATH, L"%s\\bin\\x64\\%s", work, SL_FILES[i].name); from[MAX_PATH - 1] = 0;
        if (!GetFileAttributesExW(from, GetFileExInfoStandard, &fa) || fa.nFileSizeHigh || fa.nFileSizeLow != SL_FILES[i].size) why = 3;
    }
    if (!why) CreateDirectoryW(dir, NULL);
    for (int i = 0; i < count && !why; i++) {
        _snwprintf(from, MAX_PATH, L"%s\\bin\\x64\\%s", work, SL_FILES[i].name); from[MAX_PATH - 1] = 0;
        JoinPath(to, MAX_PATH, dir, SL_FILES[i].name);
        if (!MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) why = 4;
    }
    return why;
}

static void ParentDir(const wchar_t *dir, wchar_t *out, int cap)
{
    lstrcpynW(out, dir ? dir : L"", cap);
    TrimTrailingSlash(out);
    wchar_t *sl = wcsrchr(out, L'\\');
    if (!sl) sl = wcsrchr(out, L'/');
    if (sl && sl > out) {
        if (sl == out + 2 && out[1] == L':') sl[1] = 0;
        else *sl = 0;
    }
}

void LaunchDetectDefaultPaths(LaunchConfig *cfg, int overwriteExisting)
{
    wchar_t home[MAX_PATH] = { 0 };
    if (!GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) wcscpy(home, L"C:\\Users\\Public");
    TrimTrailingSlash(home);

    wchar_t exeDir[MAX_PATH] = { 0 };
    if (GetModuleFileNameW(NULL, exeDir, MAX_PATH)) {
        wchar_t *sl = wcsrchr(exeDir, L'\\');
        if (sl) *sl = 0;
    }

#ifdef UFC6_PUBLIC
    /* Extract-and-play: the engine, patch and shaders sit beside the launcher; only the game folder is the user's. */
    JoinPath(cfg->runDir, MAX_PATH, exeDir, L"");
    TrimTrailingSlash(cfg->runDir);
    JoinPath(cfg->shaderDir, MAX_PATH, exeDir, L"shaders");
    if (overwriteExisting || !cfg->dlssDir[0]) {
        /* nvngx_dlss.dll: the dlss folder beside the launcher, else PORTHEON's copy if it is installed */
        wchar_t probe[MAX_PATH], portheon[MAX_PATH];
        JoinPath(cfg->dlssDir, MAX_PATH, exeDir, L"dlss");
        JoinPath(probe, MAX_PATH, cfg->dlssDir, L"nvngx_dlss.dll");
        _snwprintf(portheon, MAX_PATH, L"%s\\Desktop\\PORTHEON-5.1.1\\games\\UFC6\\novo\\dlss", home); portheon[MAX_PATH - 1] = 0;
        if (!PathExists(probe) && DirExists(portheon)) lstrcpynW(cfg->dlssDir, portheon, MAX_PATH);
    }
    if (overwriteExisting) {
        wchar_t probe[MAX_PATH];
        JoinPath(probe, MAX_PATH, cfg->gameDir, L"eboot.bin");
        if (!PathExists(probe) && LaunchZarFile(cfg->gameDir) != 1) cfg->gameDir[0] = 0;   /* no guessing: Home asks for the folder */
    }
    cfg->x20Dir[0] = 0;
    if (overwriteExisting || !cfg->userName[0]) lstrcpynW(cfg->userName, L"Player", 32);
    return;
#endif
    if (overwriteExisting || !cfg->runDir[0]) {
        wchar_t probe[MAX_PATH];
        JoinPath(probe, MAX_PATH, exeDir, L"kyty_emulator.exe");
        if (PathExists(probe)) lstrcpynW(cfg->runDir, exeDir, MAX_PATH);
        else _snwprintf(cfg->runDir, MAX_PATH, L"%s\\kyty-ufc6\\run", home);
        cfg->runDir[MAX_PATH - 1] = 0;
        TrimTrailingSlash(cfg->runDir);
    }
    if (overwriteExisting || !cfg->gameDir[0]) {
        if (DirExists(L"E:\\Games\\ufc 6 (2)")) lstrcpynW(cfg->gameDir, L"E:\\Games\\ufc 6 (2)", MAX_PATH);
        else _snwprintf(cfg->gameDir, MAX_PATH, L"%s\\Games\\UFC 6", home);
        cfg->gameDir[MAX_PATH - 1] = 0;
        TrimTrailingSlash(cfg->gameDir);
    }
    if (overwriteExisting || !cfg->dlssDir[0]) {
        _snwprintf(cfg->dlssDir, MAX_PATH, L"%s\\Desktop\\PORTHEON-5.1.1\\games\\UFC6\\novo\\dlss", home);
        cfg->dlssDir[MAX_PATH - 1] = 0;
        TrimTrailingSlash(cfg->dlssDir);
    }
    if (overwriteExisting || !cfg->shaderDir[0]) {
        _snwprintf(cfg->shaderDir, MAX_PATH, L"%s\\kyty-ufc6\\lab\\study5\\replace", home);
        cfg->shaderDir[MAX_PATH - 1] = 0;
        TrimTrailingSlash(cfg->shaderDir);
    }
    if (overwriteExisting || !cfg->x20Dir[0]) {
        ParentDir(cfg->runDir, cfg->x20Dir, MAX_PATH);
        TrimTrailingSlash(cfg->x20Dir);
    }
    if (overwriteExisting || !cfg->userName[0]) {
        lstrcpynW(cfg->userName, L"Kyty", 32);
    }
}

static int ClampOpt(int i, int val)
{
    const LaunchOpt *o = &LOPTS[i];
    if (o->kind == LK_COLOR) return val;
    if (o->kind == LK_SEG) return (val >= 0 && val < o->nvals) ? val : o->def;
    if (i == LO_TWO_PLAYERS && val == LTWO_NEVER) return val;
    if (o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV) return (val == 0 || val == 1) ? val : o->def;
    if (o->kind == LK_SLIDER || o->kind == LK_LANG || o->kind == LK_GPU)
        return (val >= o->minVal && val <= o->maxVal) ? val : o->def;
    return o->def;
}

void LaunchLoad(int *v, LaunchConfig *cfg)
{
    DWORD legacyFilm = 1;
    int hasLegacyFilm = RegReadDword(L"launch.film", &legacyFilm) && (legacyFilm == 0 || legacyFilm == 1);

    for (int i = 0; i < NLOPTS; i++) {
        wchar_t name[64]; DWORD d;
        _snwprintf(name, 64, L"launch.%S", LOPTS[i].id); name[63] = 0;
        if (RegReadDword(name, &d)) {
            v[i] = ClampOpt(i, (int)d);
        } else if (i == LO_RES && RegReadDword(L"launch.output", &d) && d == 1) {
            v[i] = RES_1080;   /* the old 1440p native rendered the 3D at 1.0 of it, whatever "launch.res" held */
        } else if (i == LO_RES && RegReadDword(L"launch.res", &d) && d < 5) {
            static const int OLD_RES[5] = { RES_720, RES_900, RES_1080, RES_1080P, RES_1440 };
            v[i] = OLD_RES[d];
        } else if (i == LO_OUTPUT && RegReadDword(L"launch.output", &d) && d < 2) {
            v[i] = d ? OUT_1440 : OUT_1080;   /* "launch.output" was 1080p / 1440p native */
        } else if (hasLegacyFilm && (i == LO_FILM_GRAIN || i == LO_FILM_FILMIC || i == LO_FILM_VIGNETTE || i == LO_FILM_DIRT)) {
            v[i] = (int)legacyFilm;   /* seamless migration from single "launch.film" key */
        } else {
            v[i] = LOPTS[i].def;
        }
    }
    if (cfg) {
        ZeroMemory(cfg, sizeof(*cfg));
        RegReadStr(L"launch.path_run", cfg->runDir, MAX_PATH);
        RegReadStr(L"launch.path_game", cfg->gameDir, MAX_PATH);
        RegReadStr(L"launch.path_dlss", cfg->dlssDir, MAX_PATH);
        RegReadStr(L"launch.path_shaders", cfg->shaderDir, MAX_PATH);
        RegReadStr(L"launch.path_x20", cfg->x20Dir, MAX_PATH);
        wchar_t name[512] = L"";                         /* (a value of no bytes at all is read, but writes nothing) one that an older launcher or a hand wrote can be too long, or hold half a letter */
        if (RegReadStr(L"launch.user_name", name, 512)) LaunchNameCut(name, cfg->userName);
        LaunchDetectDefaultPaths(cfg, 0);
    }
#ifdef UFC6_PUBLIC
    v[LO_ENGINE] = 0;   /* kyty_emulator.exe is the only engine in the release */
    v[LO_X20] = 0;
#endif
}

/* Public build, very first start: a better picture than the safe Low/720p defaults, decided once. */
void LaunchFirstRun(int *v, const LaunchConfig *cfg)
{
#ifdef UFC6_PUBLIC
    DWORD done;
    if (RegReadDword(L"launch.first_run_done", &done)) return;
    wchar_t probe[MAX_PATH];
    JoinPath(probe, MAX_PATH, cfg->dlssDir, L"nvngx_dlss.dll");
    LaunchPc pc; LaunchDetectPc(v, cfg, &pc);
    int upscaler = LaunchUpscaler(&pc);
    /* the DLSS file can be there on a card that cannot run it (a copied folder, a changed card) */
    if (PathExists(probe) && upscaler == 1) LaunchApplyPreset(LPRE_HIGH, upscaler, v, 1);   /* PS5 Pro + DLSS Quality, crowd on */
    else { v[LO_RES] = RES_1080; LaunchSave(LO_RES, RES_1080); }  /* no DLSS: 3D at the output size */
    RegWriteDword(L"launch.first_run_done", 1);
#else
    (void)v; (void)cfg;
#endif
}

void LaunchSave(int opt, int value)
{
    if (opt < 0 || opt >= NLOPTS) return;
    wchar_t name[64];
    _snwprintf(name, 64, L"launch.%S", LOPTS[opt].id); name[63] = 0;
    RegWriteDword(name, (DWORD)value);
}

static const wchar_t *PATH_REG_KEYS[NLPATHS] = {
    L"launch.path_run", L"launch.path_game", L"launch.path_dlss", L"launch.path_shaders", L"launch.path_x20"
};

void LaunchSavePath(int which, const wchar_t *path)
{
    if (which < 0 || which >= NLPATHS || !path) return;
    wchar_t clean[MAX_PATH];
    lstrcpynW(clean, path, MAX_PATH);
    TrimTrailingSlash(clean);
    RegWriteStr(PATH_REG_KEYS[which], clean);
}

/* The launcher's own language, "launch.ui_lang" = "ko" and so on (the console language "launch.lang" is the game's). Not
   saved until the player chooses one: until then the launcher follows the language Windows is shown in. */
int LaunchLoadUiLang(void)
{
    wchar_t code[16];
    int lang = RegReadStr(L"launch.ui_lang", code, 16) ? UiLangByCode(code) : UILANG_UNKNOWN;
    return lang >= 0 ? lang : UiLangOfWindows();   /* a language of a newer launcher: as if none was chosen */
}

void LaunchSaveUiLang(int lang) { if (lang >= 0) RegWriteStr(L"launch.ui_lang", UiLangCode(lang)); }

/* The letter at s: how many wchar_t it has (2 = a surrogate pair) and how many bytes in UTF-8. 0 bytes = it cannot be in a name: half a
   pair (the engine cannot make UTF-8 of it), a quote (it would end the name on the command line) and control characters. */
static int NameLetter(const wchar_t *s, int *bytes)
{
    const unsigned c = s[0];
    if (c >= 0xD800 && c < 0xE000) {
        const int pair = c < 0xDC00 && s[1] >= 0xDC00 && s[1] < 0xE000;
        *bytes = pair ? 4 : 0;
        return pair ? 2 : 1;
    }
    *bytes = c < 32 || c == 127 || c == L'"' ? 0 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
    return 1;
}

int LaunchNameBytes(const wchar_t *name)
{
    int all = 0, b;
    while (*name) { name += NameLetter(name, &b); all += b; }
    return all;
}

int LaunchNameCut(const wchar_t *name, wchar_t out[32])
{
    int all = 0, k = 0, b;
    while (*name) {
        const int n = NameLetter(name, &b);
        if (all + b > LNAMEMAX) break;
        for (int i = 0; b && i < n; i++) out[k++] = name[i];
        all += b; name += n;
    }
    out[k] = 0;
    return all;
}

int LaunchNameType(wchar_t name[32], wchar_t *half, wchar_t ch)
{
    wchar_t letter[3] = { ch, 0, 0 }; int b;
    if (ch >= 0xD800 && ch < 0xDC00) { *half = ch; return 1; }           /* Windows sends the second half next */
    if (*half && ch >= 0xDC00 && ch < 0xE000) { letter[0] = *half; letter[1] = ch; }
    *half = 0;
    NameLetter(letter, &b);
    if (!b || LaunchNameBytes(name) + b > LNAMEMAX) return 0;
    wcscat(name, letter);
    return 1;
}

void LaunchNameBack(wchar_t name[32], wchar_t *half)
{
    int n = (int)wcslen(name), b;
    *half = 0;
    if (n) name[n > 1 && NameLetter(name + n - 2, &b) == 2 ? n - 2 : n - 1] = 0;
}

void LaunchNameCount(const wchar_t *name, wchar_t *out, int n)
{
    _snwprintf(out, n, L"%d/%d", LaunchNameBytes(name), LNAMEMAX); out[n - 1] = 0;
}

void LaunchSaveUserName(const wchar_t *name)
{
    if (!name || !name[0]) return;
    wchar_t clean[32];
    LaunchNameCut(name, clean);
#ifdef UFC6_PUBLIC
    if (!clean[0]) wcscpy(clean, L"Player");
#else
    if (!clean[0]) wcscpy(clean, L"Kyty");
#endif
    RegWriteStr(L"launch.user_name", clean);
}

/* ---------------------------------------------------------------- graphics presets */
/* Output resolution is not part of a preset: it follows the player's monitor (LaunchFirstRun), not the quality. */
typedef struct {
    int pro;   /* PS5 Pro mode; which upscaler it uses (DLSS or FSR) follows the card, see LaunchUpscaler */
    int dlss, res, shadowq, crowd, dof, blur, grain, filmic, vignette, dirt, fxaa, tuned;
} GfxPreset;

static const GfxPreset PRESETS[4] = {
    /* Low    */ { 0, 3, RES_720, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1 },
    /* Medium */ { 1, 3, RES_720, 1, 1, 1, 1, 1, 0, 1, 1, 0, 1 },
    /* High   */ { 1, 1, RES_1080, 1, 0, 1, 1, 1, 0, 0, 0, 0, 1 },
    /* Ultra  */ { 1, 0, RES_1440, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1 }   /* dof=1: DoF off, as the daily (DoF on broke menu shaders in the v1.0 live test) */
};

int LaunchDetectPreset(const int *v)
{
    for (int p = 0; p < 4; p++) {
        const GfxPreset *g = &PRESETS[p];
        if (!v[LO_PRO] != !g->pro) continue;   /* DLSS and FSR both count */
        if (g->pro && v[LO_DLSS] != g->dlss) continue;
        if (!g->pro && v[LO_RES] != g->res) continue;
        if (v[LO_SHADOWQ] == g->shadowq && v[LO_CROWD] == g->crowd &&
            v[LO_DOF] == g->dof && v[LO_BLUR] == g->blur &&
            v[LO_FILM_GRAIN] == g->grain && v[LO_FILM_FILMIC] == g->filmic &&
            v[LO_FILM_VIGNETTE] == g->vignette && v[LO_FILM_DIRT] == g->dirt &&
            v[LO_FXAA] == g->fxaa && v[LO_TUNED] == g->tuned)
            return p;
    }
    return LPRE_CUSTOM;
}

/* The upscaler a preset uses, as LO_PRO counts them: 1 = DLSS on NVIDIA RTX cards, 2 = FSR on every other card.
   1 also when no card was found, as before. */
int LaunchUpscaler(const LaunchPc *pc)
{
    if (!pc->vendor) return 1;
    return pc->vendor == 0x10DE && wcsstr(pc->gpu, L"RTX") ? 1 : 2;
}

/* The LO_PRO to start with: DLSS chosen on a card that cannot run it (a GTX, Radeon or Intel card, or a changed one)
   would leave PS5 Pro mode with a plain stretch, so it starts with FSR when AMD's files are there. */
int LaunchUsableUpscaler(const LaunchPc *pc, int pro, int fsrThere)
{
    return pro == 1 && fsrThere && LaunchUpscaler(pc) == 2 ? 2 : pro;
}

/* DLSS or FSR without PS5 Pro mode. The patch rows and everything else stay as they are with PS5 Pro mode: only
   KYTY_TRINITY_MODE says 0, so the game draws its base PS5 picture and the upscaler still gets it. */
int LaunchBaseUpscale(const int *v) { return v[LO_PRO] && v[LO_BASEUP]; }

int LaunchTwoPlayers(const int *v) { return v[LO_TWO_PLAYERS] == LTWO_ON || (v[LO_ONLINE] && v[LO_TWO_PLAYERS] != LTWO_NEVER); }

int LaunchClickSwitch(int *v, int opt)
{
    if (opt == LO_TWO_PLAYERS) { v[opt] = !LaunchTwoPlayers(v) ? LTWO_ON : v[LO_ONLINE] ? LTWO_NEVER : LTWO_OFF; return -1; }
    v[opt] = !v[opt];
    if (opt != LO_ONLINE || v[LO_TWO_PLAYERS] != LTWO_NEVER) return -1;
    v[LO_TWO_PLAYERS] = LTWO_OFF;   /* Online mode turned off or on: the next time it brings Two players again */
    return LO_TWO_PLAYERS;
}

int LaunchUpscalerMode(const char *log)
{
    static const char LINE[] = "Upscaler without PS5 Pro mode: ";   /* gamePatch.cpp, DecideUpscalerMode */
    const char *p = strstr(log, LINE);
    if (!p) return LUP_UNKNOWN;
    p += sizeof LINE - 1;
    return !strncmp(p, "on", 2) ? LUP_BASE : !strncmp(p, "not found", 9) ? LUP_KEPT : LUP_UNKNOWN;
}

const wchar_t *LaunchUpscalerName(const int *v, int value)
{
    static const wchar_t *const PLAIN[3] = { /*tr*/ L"Off", L"DLSS", L"FSR" };
    return v[LO_BASEUP] ? PLAIN[value] : LOPTS[LO_PRO].vals[value];
}

void LaunchApplyPreset(int preset, int upscaler, int *v, int save)
{
    if (preset < 0 || preset >= 4) return;
    const GfxPreset *g = &PRESETS[preset];
    static const int opts[] = {
        LO_PRO, LO_DLSS, LO_RES, LO_SHADOWQ, LO_CROWD,
        LO_DOF, LO_BLUR, LO_FILM_GRAIN, LO_FILM_FILMIC, LO_FILM_VIGNETTE,
        LO_FILM_DIRT, LO_FXAA, LO_TUNED
    };
    int vals[] = {
        g->pro ? upscaler : 0, g->dlss, g->res, g->shadowq, g->crowd,
        g->dof, g->blur, g->grain, g->filmic, g->vignette,
        g->dirt, g->fxaa, g->tuned
    };
    for (int i = 0; i < (int)(sizeof opts / sizeof opts[0]); i++) {
        v[opts[i]] = vals[i];
        if (save) LaunchSave(opts[i], vals[i]);
    }
}

void LaunchRestoreTabDefaults(int tab, int *v, LaunchConfig *cfg, int save)
{
    for (int i = 0; i < NLOPTS; i++) {
        if (LOPTS[i].tab == tab) {
            v[i] = LOPTS[i].def;
            if (save) LaunchSave(i, v[i]);
        }
    }
    if (tab == LTAB_GAME && cfg) {
#ifdef UFC6_PUBLIC
        lstrcpynW(cfg->userName, L"Player", 32);
#else
        lstrcpynW(cfg->userName, L"Kyty", 32);
#endif
        if (save) LaunchSaveUserName(cfg->userName);
    }
    if (tab == LTAB_ADVANCED && cfg) {
        LaunchDetectDefaultPaths(cfg, 1);
        if (save) {
            LaunchSavePath(LPATH_RUN, cfg->runDir);
            LaunchSavePath(LPATH_GAME, cfg->gameDir);
            LaunchSavePath(LPATH_DLSS, cfg->dlssDir);
            LaunchSavePath(LPATH_SHADERS, cfg->shaderDir);
            LaunchSavePath(LPATH_X20, cfg->x20Dir);
        }
    }
}

void LaunchRestoreAllDefaults(int *v, LaunchConfig *cfg, int save)
{
    for (int t = 0; t < NLTABS; t++) LaunchRestoreTabDefaults(t, v, cfg, save);
}

/* ---------------------------------------------------------------- GPU enumeration (DXGI) */
void LaunchEnumGpus(LaunchGpuList *out)
{
    ZeroMemory(out, sizeof(*out));
    IDXGIFactory1 *fac = NULL;
    static const GUID kIID_IDXGIFactory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
    if (FAILED(CreateDXGIFactory1(&kIID_IDXGIFactory1, (void **)&fac)) || !fac) return;
    for (UINT i = 0; out->count < MAX_GPUS; i++) {
        IDXGIAdapter1 *ad = NULL;
        if (fac->lpVtbl->EnumAdapters1(fac, i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        if (!ad) break;
        DXGI_ADAPTER_DESC1 desc;
        if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            lstrcpynW(out->names[out->count], desc.Description, 128);
            out->count++;
        }
        ad->lpVtbl->Release(ad);
    }
    fac->lpVtbl->Release(fac);
}

/* Which of the PC's graphics cards the game uses, as far as the launcher can tell: the one picked in GPU adapter
   (picked = that setting: 0 = automatic), else the one with the most video memory. Asked once per card in DXGI's
   order: n = how many came before, mb = this one's video memory, bestMb = the most so far (the report starts at -1
   and so names a chip without memory of its own when there is nothing else). On a
   laptop DXGI lists the built-in chip first, and the report named that one (#51, #53: "Intel(R) UHD Graphics, 0 GB"
   for a game that ran on an RTX 3050). */
static int GpuIsUsed(int picked, int n, int mb, int bestMb)
{
    return picked > 0 ? n == picked - 1 : mb > bestMb;
}

/* ---------------------------------------------------------------- "Auto for my PC" (only on the player's click) */
void LaunchDetectPc(const int *v, const LaunchConfig *cfg, LaunchPc *pc)
{
    ZeroMemory(pc, sizeof(*pc));
    /* GPU: the one picked in GPU adapter, else the one with the most video memory */
    IDXGIFactory1 *fac = NULL;
    static const GUID kIID_IDXGIFactory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
    if (SUCCEEDED(CreateDXGIFactory1(&kIID_IDXGIFactory1, (void **)&fac)) && fac) {
        int n = 0;
        for (UINT i = 0;; i++) {
            IDXGIAdapter1 *ad = NULL;
            if (fac->lpVtbl->EnumAdapters1(fac, i, &ad) == DXGI_ERROR_NOT_FOUND || !ad) break;
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                int mb = (int)(d.DedicatedVideoMemory >> 20);
                if (GpuIsUsed(v[LO_GPU], n, mb, pc->vramMb)) {   /* vramMb starts at 0: a chip without memory of its own is no card */
                    pc->vramMb = mb; pc->vendor = d.VendorId; lstrcpynW(pc->gpu, d.Description, 128);
                }
                n++;
            }
            ad->lpVtbl->Release(ad);
        }
        fac->lpVtbl->Release(fac);
    }
    wchar_t probe[MAX_PATH];
    JoinPath(probe, MAX_PATH, cfg->dlssDir, L"nvngx_dlss.dll");
    pc->dlss = pc->vendor == 0x10DE && wcsstr(pc->gpu, L"RTX") != NULL && PathExists(probe);
    pc->threads = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) pc->ramGb = (int)((ms.ullTotalPhys + (1023ull << 20)) >> 30);   /* Windows reserves some: round up */
    DEVMODEW dm; ZeroMemory(&dm, sizeof dm); dm.dmSize = sizeof dm;   /* real pixels, not DPI-scaled */
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm)) { pc->monW = (int)dm.dmPelsWidth; pc->monH = (int)dm.dmPelsHeight; }
}

/* The rules (a starting point, tuned on an RTX 3090 only): video memory sets the tier, DLSS or the render scale
   follows it, crowd needs memory, CPU threads and RAM. Output = the monitor (4K screens: 1440p, 4K untested).
   Personal options (audio, controls, language, game, overlay/log, X20, GPU pick) are left alone. */
void LaunchAutoSettings(const LaunchPc *pc, int *v)
{
    int tier = pc->vramMb >= 10000 ? 3 : pc->vramMb >= 7500 ? 2 : pc->vramMb >= 5500 ? 1 : 0;
    int h = pc->monH;
    v[LO_OUTPUT]  = h >= 1440 ? OUT_1440 : h >= 1080 || h == 0 ? OUT_1080 : h >= 900 ? OUT_900 : OUT_720;
    v[LO_WINSIZE] = v[LO_OUTPUT] == OUT_1440 ? 3 : v[LO_OUTPUT] == OUT_1080 ? 2 : v[LO_OUTPUT] == OUT_900 ? 1 : 0;
    v[LO_WINDOW] = 0; v[LO_FPS] = 0; v[LO_PRESENT] = 0; v[LO_HDR] = 0;
    v[LO_PRO] = pc->dlss;
    if (pc->dlss) v[LO_DLSS] = tier == 3 ? (v[LO_OUTPUT] == OUT_1440 ? 1 : 0) : tier == 2 ? 2 : tier == 1 ? 3 : 4;
    v[LO_RES] = tier == 3 ? RES_1080 : tier == 2 ? RES_810 : tier == 1 ? RES_720 : RES_540;   /* x the output */
    v[LO_SHADOWQ] = tier == 3 ? 0 : 1;
    v[LO_CROWD] = !((tier == 3 || (tier == 2 && pc->threads >= 12)) && pc->threads >= 8 && pc->ramGb >= 16);
    v[LO_DOF] = 1;                  /* off, as every preset */
    v[LO_BLUR] = tier == 3 ? 0 : 1;
    v[LO_FILM_GRAIN] = 1;
    v[LO_FILM_FILMIC] = v[LO_FILM_VIGNETTE] = v[LO_FILM_DIRT] = tier == 0;
    v[LO_FXAA] = 0; v[LO_TUNED] = 1;
    v[LO_ENGINE] = 0; v[LO_ASYNC_PIPE] = 1; v[LO_SHADER_PRE] = 1;
}

/* The limits go by the problem reports: the three from cards with 4 GB are all about the game closing (#16, #27, #33),
   the two with 6 GB about it not starting (#31) or lag and a crash (#25); the engine alone asks Windows for 13.5 GB of
   memory. The limits for the processor are an estimate. The age of a card is not judged: an RX 580 with 8 GB reached
   60 FPS (#43). */
int LaunchWeakPc(const LaunchPc *pc, wchar_t *what, int n)
{
    int level = 0, k = 0;
    if (n > 0) what[0] = 0;
#define WEAK(l, ...) do { if ((l) > level) level = (l); \
        if (k >= 0 && k < n - 1) { int w = _snwprintf(what + k, n - k - 1, __VA_ARGS__); k = w < 0 ? n - 1 : k + w; what[k] = 0; } } while (0)
    if (!pc->gpu[0] || pc->vramMb < 1024)
        WEAK(2, Tr(L"  Graphics: %s. The game needs a real graphics card with 8 GB or more.\n"), pc->gpu[0] ? pc->gpu : Tr(L"only built-in graphics found"));
    else if (pc->vramMb < 7500)
        WEAK(pc->vramMb < 5500 ? 2 : 1, Tr(L"  Graphics: %s with %d GB of video memory. 8 GB or more is recommended.\n"), pc->gpu, (pc->vramMb + 512) / 1024);
    if (pc->ramGb > 0 && pc->ramGb < 14)
        WEAK(pc->ramGb < 10 ? 2 : 1, Tr(L"  Memory: %d GB of RAM. 16 GB or more is recommended.\n"), pc->ramGb);
    if (pc->threads > 0 && pc->threads < 8)
        WEAK(pc->threads < 6 ? 2 : 1, Tr(L"  Processor: %d threads. 8 or more is recommended.\n"), pc->threads);
#undef WEAK
    return level;
}

int LaunchWeakPcNew(const LaunchPc *pc)
{
    wchar_t now[192], told[192] = L"";
    _snwprintf(now, 192, L"%s|%d|%d|%d", pc->gpu, pc->vramMb, pc->ramGb, pc->threads); now[191] = 0;
    if (RegReadStr(L"launch.weak_pc_told", told, 192) && !wcscmp(told, now)) return 0;
    RegWriteStr(L"launch.weak_pc_told", now);
    return 1;
}

/* AMD's FSR runtime (amd_fidelityfx_loader_vk.dll + amd_fidelityfx_upscaler_vk.dll): the fsr folder beside
   the dlss folder (the launcher's own, or PORTHEON's novo\fsr beside novo\dlss). */
static void SiblingOfDlss(const LaunchConfig *cfg, const wchar_t *name, wchar_t *out, int n)
{
    lstrcpynW(out, cfg->dlssDir, n);
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) slash[1] = 0; else out[0] = 0;
    wcsncat(out, name, n - (int)wcslen(out) - 1);
}
void LaunchFsrDir(const LaunchConfig *cfg, wchar_t *out, int n) { SiblingOfDlss(cfg, L"fsr", out, n); }
/* amd_fidelityfx_vk.dll (FidelityFX SDK 1.1.4: FSR 3.1 frame generation for Vulkan), beside fsr */
/* AMD FSR SDK 2.4.0: one loader in the fsr folder serves both the upscaler and frame generation. */
void LaunchFgDir(const LaunchConfig *cfg, wchar_t *out, int n) { SiblingOfDlss(cfg, L"fsr", out, n); }

/* ---------------------------------------------------------------- path validation */
/* What a game folder holds (GameInfo). GAME_PARAM and GAME_CODE: UFC 6 as far as we can tell */
enum { GAME_UNKNOWN, GAME_PARAM, GAME_CODE, GAME_OTHER, GAME_ZAR };   /* GAME_ZAR: a .zar file, not looked into */
static int GameInfo(const wchar_t *gameDir, wchar_t *title, int nt, wchar_t *ver, int nv);

void LaunchValidatePaths(const int *v, const LaunchConfig *cfg, LaunchPathStatus *st)
{
    ZeroMemory(st, sizeof(*st));
    st->ok = 1;
    const wchar_t *exe = v[LO_ENGINE] ? L"kyty_emulator-merge.exe" : L"kyty_emulator.exe";
    wchar_t probe[MAX_PATH], patchProbe[MAX_PATH], other[96] = L"";   /* other: the game that is not UFC 6 */

    /* 1. Run folder */
    JoinPath(probe, MAX_PATH, cfg->runDir, exe);
    JoinPath(patchProbe, MAX_PATH, cfg->runDir, L"portheon-patch.json");
    if (!DirExists(cfg->runDir)) {
        st->itemOk[LPATH_RUN] = 0;
        _snwprintf(st->itemMsg[LPATH_RUN], LPATHMSG - 1, Tr(L"Folder not found"));
    } else if (!PathExists(probe)) {
        st->itemOk[LPATH_RUN] = 0;
        _snwprintf(st->itemMsg[LPATH_RUN], LPATHMSG - 1, Tr(L"Missing %s"), exe);
    } else if (!PathExists(patchProbe)) {
        st->itemOk[LPATH_RUN] = 0;
        _snwprintf(st->itemMsg[LPATH_RUN], LPATHMSG - 1, Tr(L"Missing portheon-patch.json"));
    } else {
        st->itemOk[LPATH_RUN] = 1;
        _snwprintf(st->itemMsg[LPATH_RUN], LPATHMSG - 1, Tr(L"Ready (%s)"), exe);
    }

    /* 2. Game folder */
    JoinPath(probe, MAX_PATH, cfg->gameDir, L"eboot.bin");
    if (!cfg->gameDir[0]) {
        st->itemOk[LPATH_GAME] = 0;
        _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"Not chosen yet"));
    } else if (LaunchZarFile(cfg->gameDir) == 1) {   /* one packed file: the engine reads it in place */
        st->itemOk[LPATH_GAME] = 1;
        _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"Ready (.zar file, experimental)"));
    } else if (LaunchZarFile(cfg->gameDir) == -1) {
        st->itemOk[LPATH_GAME] = 0;
        _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, PathExists(cfg->gameDir) ? Tr(L"Not a .zar game file") : Tr(L"Game file not found"));
    } else if (!DirExists(cfg->gameDir)) {
        st->itemOk[LPATH_GAME] = 0;
        _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"Game folder not found"));
#ifdef UFC6_PUBLIC
    } else if (!PathExists(probe)) {   /* the engine needs the folder that holds eboot.bin */
        st->itemOk[LPATH_GAME] = 0;
        _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"No eboot.bin in this folder"));
#endif
    } else {
        wchar_t title[32], ver[32];
        const int game = GameInfo(cfg->gameDir, title, 32, ver, 32);
        st->itemOk[LPATH_GAME] = 1;
        JoinPath(probe, MAX_PATH, cfg->gameDir, L"eboot.bin");
        if (game == GAME_OTHER) {   /* #39, #40: a UFC 5 folder was "Ready", and the engine crashed */
            st->itemOk[LPATH_GAME] = 0;
            if (!wcscmp(title, L"PPSA03541")) lstrcpynW(other, L"UFC 5", 96);
            else _snwprintf(other, 95, Tr(L"another game (%s)"), title);
            _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"This is %s, not UFC 6"), other);
        } else if (!PathExists(probe)) {
            _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"Folder found"));
        } else if (game == GAME_UNKNOWN) {   /* it still starts: a version that is not known yet */
            _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"eboot.bin found, but it does not look like UFC 6"));
        } else {
            _snwprintf(st->itemMsg[LPATH_GAME], LPATHMSG - 1, Tr(L"Ready (eboot.bin found)"));
        }
    }

    /* 3. DLSS folder (required only when PS5 Pro + DLSS is On): it must hold NVIDIA's nvngx_dlss.dll.
       PS5 Pro + FSR needs AMD's runtime in the fsr folder beside it instead. */
    JoinPath(probe, MAX_PATH, cfg->dlssDir, L"nvngx_dlss.dll");
    int dlssOk = DirExists(cfg->dlssDir) && PathExists(probe);
    if (v[LO_PRO] == 2) {
        wchar_t fsr[MAX_PATH]; LaunchFsrDir(cfg, fsr, MAX_PATH);
        JoinPath(probe, MAX_PATH, fsr, L"amd_fidelityfx_loader_vk.dll");
        st->itemOk[LPATH_DLSS] = PathExists(probe) ? 1 : 0;
        _snwprintf(st->itemMsg[LPATH_DLSS], LPATHMSG - 1, PathExists(probe) ? Tr(L"Ready (AMD FSR)") : Tr(L"No AMD FSR files in the fsr folder"));
    } else if (!v[LO_PRO]) {
        st->itemOk[LPATH_DLSS] = dlssOk ? 1 : 2;
        _snwprintf(st->itemMsg[LPATH_DLSS], LPATHMSG - 1, dlssOk ? Tr(L"Ready") : Tr(L"Not needed (PS5 Pro is Off)"));
    } else if (!dlssOk) {
        st->itemOk[LPATH_DLSS] = 0;
        _snwprintf(st->itemMsg[LPATH_DLSS], LPATHMSG - 1, DirExists(cfg->dlssDir) ? Tr(L"No nvngx_dlss.dll in this folder")
                                                  : LaunchBaseUpscale(v) ? Tr(L"Missing (required for DLSS)") : Tr(L"Missing (required for PS5 Pro + DLSS)"));
    } else {
        st->itemOk[LPATH_DLSS] = 1;
        _snwprintf(st->itemMsg[LPATH_DLSS], LPATHMSG - 1, Tr(L"Ready"));
    }

    /* 4. Shader replacement folder (required only when Optimized shaders is On) */
    if (!v[LO_TUNED]) {
        st->itemOk[LPATH_SHADERS] = DirExists(cfg->shaderDir) ? 1 : 2;
        _snwprintf(st->itemMsg[LPATH_SHADERS], LPATHMSG - 1, DirExists(cfg->shaderDir) ? Tr(L"Ready") : Tr(L"Not needed (Optimized shaders is Off)"));
    } else if (!DirExists(cfg->shaderDir)) {
        st->itemOk[LPATH_SHADERS] = 0;
        _snwprintf(st->itemMsg[LPATH_SHADERS], LPATHMSG - 1, Tr(L"Missing (required for Optimized shaders)"));
    } else {
        st->itemOk[LPATH_SHADERS] = 1;
        _snwprintf(st->itemMsg[LPATH_SHADERS], LPATHMSG - 1, Tr(L"Ready"));
    }

    /* 5. EasySMX X20 suite folder (optional; never blocks launching UFC 6) */
    {
        wchar_t pyProbe[MAX_PATH], pkgProbe[MAX_PATH];
        JoinPath(pyProbe, MAX_PATH, cfg->x20Dir, L".venv\\Scripts\\python.exe");
        JoinPath(pkgProbe, MAX_PATH, cfg->x20Dir, L"x20_daemon\\__main__.py");
        if (!DirExists(cfg->x20Dir)) {
            st->itemOk[LPATH_X20] = 0;
            _snwprintf(st->itemMsg[LPATH_X20], LPATHMSG - 1, Tr(L"Folder not found"));
        } else if (!PathExists(pyProbe)) {
            st->itemOk[LPATH_X20] = 0;
            _snwprintf(st->itemMsg[LPATH_X20], LPATHMSG - 1, L"Missing .venv\\Scripts\\python.exe");
        } else if (!PathExists(pkgProbe)) {
            st->itemOk[LPATH_X20] = 0;
            _snwprintf(st->itemMsg[LPATH_X20], LPATHMSG - 1, L"Missing x20_daemon\\__main__.py");
        } else {
            st->itemOk[LPATH_X20] = 1;
            _snwprintf(st->itemMsg[LPATH_X20], LPATHMSG - 1, Tr(L"Ready"));
        }
    }

    int errs = 0;
    for (int i = 0; i < LPATH_X20; i++) if (st->itemOk[i] == 0) errs++;
    if (errs) {
        st->ok = 0;
#ifdef UFC6_PUBLIC
        if (!st->itemOk[LPATH_RUN])
            _snwprintf(st->summary, LPATHSUM - 1, Tr(L"Launcher files are incomplete (%s). Extract the whole zip again into one folder."), st->itemMsg[LPATH_RUN]);
        else if (!st->itemOk[LPATH_GAME] && other[0])
            _snwprintf(st->summary, LPATHSUM - 1, Tr(L"The folder you chose is %s. Choose your UFC 6 folder (the one with eboot.bin)."), other);
        else if (!st->itemOk[LPATH_GAME])
            _snwprintf(st->summary, LPATHSUM - 1, LaunchZarFile(cfg->gameDir) == -1 ? Tr(L"That .zar file is missing or is not a game archive. Choose your UFC 6 folder or .zar file again.")
                                         : cfg->gameDir[0] ? Tr(L"That folder has no eboot.bin. Choose your UFC 6 folder (the one with eboot.bin).")
                                                          : Tr(L"Choose your UFC 6 game folder (the one with eboot.bin) to play."));
        else if (!st->itemOk[LPATH_DLSS])
            _snwprintf(st->summary, LPATHSUM - 1, LaunchBaseUpscale(v) ? (v[LO_PRO] == 2 ? Tr(L"FSR needs AMD's files in the fsr folder beside the launcher. Extract the zip again or turn Upscaling off.")
                                                                              : Tr(L"DLSS needs nvngx_dlss.dll in the dlss folder beside the launcher. Add it or turn Upscaling off."))
                                         : v[LO_PRO] == 2 ? Tr(L"PS5 Pro + FSR needs AMD's FSR files in the fsr folder beside the launcher. Extract the zip again or turn off PS5 Pro.")
                                                        : Tr(L"PS5 Pro + DLSS needs nvngx_dlss.dll in the dlss folder beside the launcher. Add it or turn off PS5 Pro."));
        else
            _snwprintf(st->summary, LPATHSUM - 1, Tr(L"The shaders folder beside the launcher is missing. Extract the zip again or turn off Optimized shaders."));
#else
        if (!st->itemOk[LPATH_RUN])
            _snwprintf(st->summary, LPATHSUM - 1, L"Emulator path error: %s. Open Settings > Advanced to configure paths.", st->itemMsg[LPATH_RUN]);
        else if (!st->itemOk[LPATH_GAME])
            _snwprintf(st->summary, LPATHSUM - 1, L"Game folder is missing. Open Settings > Advanced to set the UFC 6 folder.");
        else if (!st->itemOk[LPATH_DLSS])
            _snwprintf(st->summary, LPATHSUM - 1, LaunchBaseUpscale(v) ? L"DLSS folder is missing. Fix path or turn Upscaling off."
                                                                   : L"DLSS folder is missing while PS5 Pro mode is enabled. Fix path or turn off PS5 Pro.");
        else
            _snwprintf(st->summary, LPATHSUM - 1, L"Optimized shaders folder is missing. Fix path or turn off Optimized shaders.");
#endif
        st->summary[LPATHSUM - 1] = 0;
    }
}

/* ---------------------------------------------------------------- the patch file */
/* "Render scale (fixed)" is lea rdx,[rip+disp] at eboot 0x1B57CA2 (next instruction 0x1B57CA9), pointing at a
   float in the eboot's read-only data that the game multiplies 1080 by. The floats for each resolution
   (in the order of the "res3d" picker): 0.3333 0.4444 0.5 0.6 0.6667 0.75 0.8334 1.0 1.0125 1.2 1.3333
   (360p and 480p: PORTHEON's constants, ufc6.c SCALE_BITS) */
static const unsigned SCALE_VA[11] = { 0x94E374C, 0x951B050, 0x94E3B10, 0x94E3750, 0x94E3C58, 0x94E480C, 0x956123C,
                                      0x94E3234, 0x94E4810, 0x94E3948, 0x94E3B8C };
static void DispHex(int res, char out[9])
{
    unsigned d = SCALE_VA[res] - 0x1B57CA9u;
    sprintf(out, "%02X%02X%02X%02X", d & 255, d >> 8 & 255, d >> 16 & 255, d >> 24 & 255);
}

/* PS5 Pro mode: PORTHEON's DLSS rows (its ufc6.c for 01.006), byte-exact. "upscaler available" is optional: on a PS5
   Pro, which this mode reports, the game's own check already answers yes, and on another game version the call it
   replaces is not found (gamePatch.cpp RelocateFeature). Without PS5 Pro mode the engine takes it as needed. */
static const struct { unsigned off; const char *field; } UPSAMPLE[19] = {
    { 0x1B5895E, "44" }, { 0x1B5897E, "70" }, { 0x1B5899E, "68" }, { 0x1B589BE, "3C" }, { 0x1B589DE, "54" },
    { 0x1B589FE, "60" }, { 0x1B58A1E, "34" }, { 0x1B58A3E, "4C" }, { 0x1B58A5E, "6C" }, { 0x1B58A7E, "50" },
    { 0x1B58A9E, "2C" }, { 0x1B58ABE, "48" }, { 0x1B58ADE, "74" }, { 0x1B58AF7, "58" }, { 0x1B58B17, "64" },
    { 0x1B58B37, "5C" }, { 0x1B58B57, "28" }, { 0x1B58B84, "38" }, { 0x1B58BA4, "30" } };
static const int DLSS_Q[5] = { 5, 3, 2, 1, 0 };   /* DLAA (native), Quality, Balanced, Performance, Ultra Performance */
#define PRO_MODS 21

static char *ProMods(char *o, const int *v)
{
    for (int i = 0; i < 19; i++)
        o += sprintf(o, ",\n    {\"name\": \"DLSS: temporal upsample %d\", \"type\": \"checkbox\", \"memory\": [{\"offset\": \"0x%X\", "
                     "\"off\": \"418B8E%s0500008988E0010000\", \"on\": \"C780E0010000020000000F1F00\"}]}", i + 1, UPSAMPLE[i].off, UPSAMPLE[i].field);
    o += sprintf(o, ",\n    {\"name\": \"DLSS: quality mode\", \"type\": \"checkbox\", \"memory\": [{\"offset\": \"0x1B58CB2\", "
                 "\"off\": \"498D8EE80300008B09\", \"on\": \"B9%02X090000EB02EBF7\"}]}", DLSS_Q[v[LO_DLSS]]);
    o += sprintf(o, ",\n    {\"name\": \"DLSS: upscaler available\", \"type\": \"checkbox\", \"memory\": [{\"offset\": \"0x3DCE919\", "
                 "\"off\": \"E842A5110485C07453\", \"on\": \"B80100000085C07453\", \"optional\": true}]}");
    return o;
}

/* Output size: the game picks 4K mode ? 3840x2160 : 1920x1080 at 0x3B46914 (make_native1440.py); the Full-HD
   pair's immediates (mov ecx,780h / mov edx,438h) become the chosen size. 1080p adds no row. */
static const int OUT_W[5] = { 1280, 1600, 1920, 2560, 3840 }, OUT_H[5] = { 720, 900, 1080, 1440, 2160 };
/* The render scale multiplies the output height (1440p native at 1.0 renders 2560x1440), so each picker step is
   labelled with the 3D height it gives at the chosen output. */
static const float SCALE_F[11] = { 1.f / 3, 0.444361f, 0.5f, 0.6f, 2.f / 3, 0.75f, 0.83343f, 1.f, 1.0125f, 1.2f, 4.f / 3 };
void LaunchResLabel(int res, int out, wchar_t *buf, int n)
{
    if (res == RES_1080P) _snwprintf(buf, n, L"%dp+", OUT_H[out]);
    else _snwprintf(buf, n, L"%dp", (int)(OUT_H[out] * SCALE_F[res] + 0.5f));
    buf[n - 1] = 0;
}
static char *NativeRow(char *o, int out)
{
    unsigned w = (unsigned)OUT_W[out], h = (unsigned)OUT_H[out];
    return o + sprintf(o, ",\n    {\"name\": \"Output %ux%u (native %up)\", \"type\": \"checkbox\", \"memory\": ["
        "{\"offset\": \"0x3B46914\", \"off\": \"BA000F0000B980070000BE70080000\", \"on\": \"BA000F0000B9%02X%02X0000BE70080000\"}, "
        "{\"offset\": \"0x3B4692D\", \"off\": \"BA38040000\", \"on\": \"BA%02X%02X0000\"}]}",
        w, h, h, w & 255, w >> 8, h & 255, h >> 8);
}

static void ScaleHex(const int *v, char out[9])
{
    if (v[LO_PRO]) strcpy(out, "8BB59807");   /* 1.0: DLSS picks the 3D size */
    else DispHex(v[LO_RES], out);
}

static int Keep(const char *line, const int *v)
{
    static const struct { const char *prefix; int opt; } MAP[] = {
        { "No depth of field", LO_DOF },
        { "No motion blur", LO_BLUR },
        { "No film grain", LO_FILM_GRAIN },
        { "No film effects: filmic pass", LO_FILM_FILMIC },
        { "No film effects: vignette", LO_FILM_VIGNETTE },
        { "No film effects: lens dirt", LO_FILM_DIRT },
        { "No crowd", LO_CROWD },
        { "Shadows quarter", LO_SHADOWQ },
        { "Unlock all", LO_UNLOCK },
        { "Skip intro logos", LO_INTRO },
        { "Faster controller reading", LO_FASTPOLL }
    };
    const char *n = strstr(line, "{\"name\": \"");
    if (!n) return 1;
    n += 10;
    for (int i = 0; i < (int)(sizeof MAP / sizeof MAP[0]); i++)
        if (!strncmp(n, MAP[i].prefix, strlen(MAP[i].prefix))) return MAP[i].opt == LO_CROWD ? v[LO_CROWD] == 1 : v[MAP[i].opt];
    return 1;
}

static char *BuildPatchFromBuf(const char *in, const int *v, int *nmods)
{
    size_t n = strlen(in);
    char *out = (char *)malloc(n + 8192);
    if (!out) return NULL;
    const char *p = in; char *o = out; int inMods = 0, kept = 0, scaled = 0; *nmods = 0;
    while (*p) {
        const char *e = strchr(p, '\n'); size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[4096]; if (len >= sizeof line) { free(out); return NULL; }
        memcpy(line, p, len); line[len] = 0; p += len + (e ? 1 : 0);
        if (inMods && strncmp(line, "    {", 5)) {
            inMods = 0;
            if (v[LO_OUTPUT] != OUT_1080 && kept) { o = NativeRow(o, v[LO_OUTPUT]); (*nmods)++; }
            if (v[LO_PRO] && kept) { o = ProMods(o, v); *nmods += PRO_MODS; }
            if (kept) *o++ = '\n';
        }
        if (inMods) {
            if (len > 0 && line[strlen(line) - 1] == ',') line[strlen(line) - 1] = 0;
            if (!Keep(line, v)) continue;
            if (strstr(line, "\"Render scale (fixed)\"")) {
                char *on = strstr(line, "\"on\": \""), *lea = on ? strstr(on, "488D15") : NULL;
                if (!lea) { free(out); return NULL; }
                char hex[9]; ScaleHex(v, hex); memcpy(lea + 6, hex, 8); scaled = 1;
                /* the constant's value: on another game version the engine looks it up (gamePatch.cpp PointAtConstant) */
                char *at = strstr(line, "\"offset\""), rest[4096];
                if (!at || strlen(line) + 32 >= sizeof line) { free(out); return NULL; }
                strcpy(rest, at);
                int f = v[LO_PRO] ? 1000000 : (int)(SCALE_F[v[LO_RES]] * 1000000.f + 0.5f);   /* no %f: some locales write a comma */
                sprintf(at, "\"float\": %d.%06d, %s", f / 1000000, f % 1000000, rest);
            }
            if (kept++) { *o++ = ','; *o++ = '\n'; }
            size_t l = strlen(line); memcpy(o, line, l); o += l; (*nmods)++;
            continue;
        }
        memcpy(o, line, len); o += len; if (e) *o++ = '\n';
        if (strstr(line, "\"mods\": [")) inMods = 1;
    }
    *o = 0;
    if (!scaled) { free(out); return NULL; }
    return out;
}

static char *BuildPatch(const wchar_t *path, const int *v, int *nmods)
{
    FILE *f = _wfopen(path, L"rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *in = (char *)malloc(n + 1);
    if (!in || fread(in, 1, n, f) != (size_t)n) { fclose(f); free(in); return NULL; }
    fclose(f); in[n] = 0;
    char *out = BuildPatchFromBuf(in, v, nmods);
    free(in);
    return out;
}

/* Physical CPU cores (all groups); 0 if Windows cannot tell. */
static int PhysicalCores(void)
{
    DWORD n = 0; GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &n);
    BYTE *b = n ? (BYTE *)malloc(n) : NULL; int cores = 0;
    if (b && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)b, &n))
        for (DWORD o = 0; o < n; o += ((PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(b + o))->Size) cores++;
    free(b);
    return cores;
}

/* ---------------------------------------------------------------- command line & summary */
static void BuildCommandLine(const int *v, const LaunchConfig *cfg, const wchar_t *exePath,
                             const wchar_t *outPatch, int screenW, int screenH, wchar_t *cmd, int cap)
{
    int w = v[LO_WINDOW] ? WIN_SIZES[v[LO_WINSIZE]].w : screenW;
    int h = v[LO_WINDOW] ? WIN_SIZES[v[LO_WINSIZE]].h : screenH;
    wchar_t uname[64];
    lstrcpynW(uname, cfg->userName[0] ? cfg->userName : L"Kyty", 32);
    for (int n = (int)wcslen(uname), k = n; k && uname[k - 1] == L'\\'; k--, n++) { uname[n] = L'\\'; uname[n + 1] = 0; }   /* \" would be a quote inside the name, and the switches behind it a part of it */

    wchar_t gpuArg[32] = L"";
    if (v[LO_GPU] > 0) _snwprintf(gpuArg, 32, L" --gpu %d", v[LO_GPU] - 1);

    wchar_t colorArg[48] = L"";
    if ((unsigned)v[LO_CTRL_COLOR] & 0x01000000u)
        _snwprintf(colorArg, 48, L" --controller-color #%06X", (unsigned)v[LO_CTRL_COLOR] & 0xFFFFFFu);

    /* First launch (no Vulkan pipeline cache yet): async pipelines skip every draw whose pipeline is
       still compiling, which showed as broken menus. Compile them in line once; later launches go async. */
    wchar_t pipeCache[MAX_PATH];
    JoinPath(pipeCache, MAX_PATH, cfg->runDir, L"_PipelineCache\\PPSA23566.bin");
    const int asyncPipes = v[LO_ASYNC_PIPE] && PathExists(pipeCache);

    _snwprintf(cmd, cap,
        L"\"%s\" --game \"%s\" --screen-width %d --screen-height %d%s"
        L" --present-mode %s%s%s"
        L" --fxaa %s"
        L" --audio-master-volume %d --audio-main-volume %d --audio-music-volume %d --audio-pad-speaker-volume %d"
        L"%s --controller-vibration %d --controller-volume %d%s"
        L" --console-language %d --user-name \"%s\" --trophy-notifications %s"
        L" --redzone --hide-cursor --no-splash"
        L" --perf-overlay %s --gpu-timestamp-scale 100"
        L" --async-pipelines %s --shader-precompile %s"
        L" --game-patch \"%s\" --vblank-frequency 120%s",
        exePath, cfg->gameDir, w, h, v[LO_WINDOW] ? L"" : L" --fullscreen",
        PRESENT_NAMES[v[LO_PRESENT]], v[LO_HDR] ? L" --hdr" : L"", gpuArg,
        v[LO_FXAA] ? L"true" : L"false",
        v[LO_AUDIO_MASTER], v[LO_AUDIO_MAIN], v[LO_AUDIO_MUSIC], v[LO_AUDIO_PAD],
        v[LO_DUALSENSE] ? L" --dualsense-fix" : L"", v[LO_CTRL_VIB], v[LO_CTRL_VOL], colorArg,
        v[LO_LANG], uname, v[LO_TROPHY] ? L"true" : L"false",
        v[LO_OVERLAY] ? L"true" : L"false",
        asyncPipes ? L"true" : L"false", v[LO_SHADER_PRE] ? L"true" : L"false",
        outPatch, v[LO_DIAG] ? L" --drain-stats 30" : L"");
    cmd[cap - 1] = 0;
}

/* LO_FPS: 60 FPS, Off, 50, 40, 30 */
static const wchar_t *const FRAME_MS[5] = { L"16.668", NULL, L"20", L"25", L"33.334" };
/* The primary screen's exact refresh rate (59.94 is not 60 here, unlike in EnumDisplaySettings), 0 = unknown. */
double LaunchScreenHz(void)
{
    UINT32 np = 0, nm = 0; double hz = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np || !nm) return 0;
    DISPLAYCONFIG_PATH_INFO *p = calloc(np, sizeof *p); DISPLAYCONFIG_MODE_INFO *m = calloc(nm, sizeof *m);
    if (p && m && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, p, &nm, m, NULL) == ERROR_SUCCESS)
        for (UINT32 i = 0; i < np && !hz; i++) {
            UINT32 s = p[i].sourceInfo.modeInfoIdx;
            if (s >= nm || m[s].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
            if (m[s].sourceMode.position.x || m[s].sourceMode.position.y) continue;   /* the primary is at 0,0 */
            DISPLAYCONFIG_RATIONAL r = p[i].targetInfo.refreshRate;
            if (r.Denominator) hz = (double)r.Numerator / r.Denominator;
        }
    free(p); free(m);
    return hz;
}

/* The engine's frame cap in ms for LO_FPS, empty = none. "60 FPS" is a hair under 60; on a screen just under 60 Hz
   (59.94, 59.95) that is faster than the screen, and with VSync the frames then queue up and add lag, so there it is
   a hair under the screen instead. */
void LaunchFrameMs(int opt, double hz, wchar_t *out, int n)
{
    lstrcpynW(out, FRAME_MS[opt] ? FRAME_MS[opt] : L"", n);
    if (opt != 0 || hz < 58.9 || hz >= 60.0) return;
    if (hz < 59.5) hz = 60000.0 / 1001.0;   /* some drivers cut 59.94 down to 59 */
    _snwprintf(out, n, L"%.3f", 1000.0 / hz + 0.0013); out[n - 1] = 0;
}

static const wchar_t *LaunchFpsLabel(int i)
{
    static const wchar_t *const L[5] = { /*tr*/ L"60 FPS", L"Uncapped", L"50 FPS", L"40 FPS", L"30 FPS" };
    return L[i];
}

void LaunchFormatSummary(const int *v, wchar_t *out, int n) { LaunchFormatSummaryRan(v, LUP_UNKNOWN, out, n); }

void LaunchFormatSummaryRan(const int *v, int mode, wchar_t *out, int n)
{
    int pre = LaunchDetectPreset(v);
    wchar_t look[LSUMMARY];
    if (LaunchBaseUpscale(v) && mode != LUP_KEPT)   /* before a start nobody knows whether the game takes it */
        _snwprintf(look, LSUMMARY, mode == LUP_BASE ? Tr(L"Base PS5 \x00B7 %s %s \x00B7 %s") : Tr(L"%s %s \x00B7 %s \x00B7 without PS5 Pro if possible"),
                   v[LO_PRO] == 2 ? L"FSR" : L"DLSS", Tr(LOPTS[LO_DLSS].vals[v[LO_DLSS]]), LOPTS[LO_OUTPUT].vals[v[LO_OUTPUT]]);
    else if (v[LO_PRO])
        _snwprintf(look, LSUMMARY, L"PS5 Pro \x00B7 %s %s \x00B7 %s", v[LO_PRO] == 2 ? L"FSR" : L"DLSS",
                   Tr(LOPTS[LO_DLSS].vals[v[LO_DLSS]]), LOPTS[LO_OUTPUT].vals[v[LO_OUTPUT]]);
    else
    {
        wchar_t r[16]; LaunchResLabel(v[LO_RES], v[LO_OUTPUT], r, 16);
        if (v[LO_OUTPUT] == OUT_1080) _snwprintf(look, LSUMMARY, L"%s", r);
        else _snwprintf(look, LSUMMARY, Tr(L"%s native \x00B7 %s 3D"), LOPTS[LO_OUTPUT].vals[v[LO_OUTPUT]], r);
    }
    look[LSUMMARY - 1] = 0;
    _snwprintf(out, n, L"%s  \x00B7  %s  \x00B7  %s  \x00B7  %s",
               Tr(LPRESET_NAME[pre]), look,
               Tr(LaunchFpsLabel(v[LO_FPS])),
               Tr(LOPTS[LO_WINDOW].vals[v[LO_WINDOW]]));
    out[n - 1] = 0;
}

/* ---------------------------------------------------------------- controls */
const wchar_t *const LCGROUP_NAME[NLCGROUPS] = {   /*tr*/
    L"Face buttons", L"Shoulders and triggers", L"D-pad", L"Left stick", L"Right stick", L"Other"
};
/* The keys are the engine's own layout (hostInput.cpp, DefaultKeyboardInput): with nothing changed no --keymap is
   passed and that layout is used as it is. */
const LaunchCtl LCTLS[NLCTLS] = {   /*tr*/
    { "Cross",           L"Cross",                 LCG_FACE,     L"J",          "South" },
    { "Circle",          L"Circle",                LCG_FACE,     L"L",          "East" },
    { "Square",          L"Square",                LCG_FACE,     L"K",          "West" },
    { "Triangle",        L"Triangle",              LCG_FACE,     L"I",          "North" },
    { "L1",              L"L1",                    LCG_SHOULDER, L"Q",          "LeftShoulder" },
    { "R1",              L"R1",                    LCG_SHOULDER, L"E",          "RightShoulder" },
    { "L2",              L"L2",                    LCG_SHOULDER, L"Z",          "LeftTrigger" },
    { "R2",              L"R2",                    LCG_SHOULDER, L"C",          "RightTrigger" },
    { "Up",              L"Up",                    LCG_DPAD,     L"Up",         "DpadUp" },
    { "Down",            L"Down",                  LCG_DPAD,     L"Down",       "DpadDown" },
    { "Left",            L"Left",                  LCG_DPAD,     L"Left",       "DpadLeft" },
    { "Right",           L"Right",                 LCG_DPAD,     L"Right",      "DpadRight" },
    { "LeftStickUp",     L"Up",                    LCG_LSTICK,   L"W",          NULL },
    { "LeftStickDown",   L"Down",                  LCG_LSTICK,   L"S",          NULL },
    { "LeftStickLeft",   L"Left",                  LCG_LSTICK,   L"A",          NULL },
    { "LeftStickRight",  L"Right",                 LCG_LSTICK,   L"D",          NULL },
    { "RightStickUp",    L"Up",                    LCG_RSTICK,   L"T",          NULL },
    { "RightStickDown",  L"Down",                  LCG_RSTICK,   L"G",          NULL },
    { "RightStickLeft",  L"Left",                  LCG_RSTICK,   L"F",          NULL },
    { "RightStickRight", L"Right",                 LCG_RSTICK,   L"H",          NULL },
    { "L3",              L"L3 (left stick click)", LCG_OTHER,    L"Left Shift", "LeftStick" },
    { "R3",              L"R3 (right stick click)", LCG_OTHER,   L"Left Ctrl",  "RightStick" },
    { "Options",         L"Options",               LCG_OTHER,    L"Return",     "Start" },
    { "TouchPad",        L"Touchpad",              LCG_OTHER,    L"Backspace",  "Touchpad" },
    { "TouchPadRight",   L"Touchpad, right half",  LCG_OTHER,    L"Tab",        NULL },
};
/* By their place on the pad, with the names both kinds of pad print on them. */
const LaunchPadIn LPADIN[NLPADIN] = {   /*tr*/
    { "South",         L"A  /  Cross   (bottom button)",      L"A / Cross" },
    { "East",          L"B  /  Circle   (right button)",      L"B / Circle" },
    { "West",          L"X  /  Square   (left button)",       L"X / Square" },
    { "North",         L"Y  /  Triangle   (top button)",      L"Y / Triangle" },
    { "LeftShoulder",  L"LB  /  L1",                          L"LB / L1" },
    { "RightShoulder", L"RB  /  R1",                          L"RB / R1" },
    { "LeftTrigger",   L"LT  /  L2",                          L"LT / L2" },
    { "RightTrigger",  L"RT  /  R2",                          L"RT / R2" },
    { "DpadUp",        L"D-pad up",                           L"D-pad up" },
    { "DpadDown",      L"D-pad down",                         L"D-pad down" },
    { "DpadLeft",      L"D-pad left",                         L"D-pad left" },
    { "DpadRight",     L"D-pad right",                        L"D-pad right" },
    { "LeftStick",     L"Left stick click",                   L"Left stick click" },
    { "RightStick",    L"Right stick click",                  L"Right stick click" },
    { "Start",         L"Start  /  Menu  /  Options",         L"Start / Options" },
    { "Touchpad",      L"Touchpad click",                     L"Touchpad click" },
    { "Back",          L"Back  /  View  /  Create",           L"Back / Create" },
    { "Paddle1",       L"Paddle, upper right",                L"Paddle upper right" },
    { "Paddle2",       L"Paddle, upper left",                 L"Paddle upper left" },
    { "Paddle3",       L"Paddle, lower right",                L"Paddle lower right" },
    { "Paddle4",       L"Paddle, lower left",                 L"Paddle lower left" },
    { "Misc",          L"Extra button (mic or capture)",      L"Extra button" },
};
const wchar_t *const LMOUSESPEED_NAME[NLMOUSESPEED] = { /*tr*/ L"Slowest", L"Slow", L"Normal", L"Fast", L"Fastest" };
static const wchar_t *const MOUSE_SPEED_ARG[NLMOUSESPEED] = { L"0.5", L"0.75", L"1", L"1.5", L"2" };

void LaunchControlsDefault(LaunchControls *c)
{
    ZeroMemory(c, sizeof *c);
    for (int i = 0; i < NLCTLS; i++) {
        lstrcpynW(c->key[i], LCTLS[i].defKey, 24);
        if (LCTLS[i].defPad) lstrcpynA(c->pad[i], LCTLS[i].defPad, 16);
    }
    c->mouseSpeed = 2;
}

const LaunchPadIn *LaunchPadInput(const char *id)
{
    for (int i = 0; id && id[0] && i < NLPADIN; i++) if (!strcmp(LPADIN[i].id, id)) return &LPADIN[i];
    return NULL;
}

/* Saved as one line each: "Cross=J;Circle=L;" (a control that is not named keeps its default, an empty value means
   no key). A key name never has a ';' beside it but the ';' key itself, which is written as "Semicolon". */
static int CtlById(const wchar_t *id, int n)
{
    for (int i = 0; i < NLCTLS; i++) {
        wchar_t w[24]; _snwprintf(w, 24, L"%S", LCTLS[i].id); w[23] = 0;
        if ((int)wcslen(w) == n && !wcsncmp(w, id, n)) return i;
    }
    return -1;
}

void LaunchControlsLoad(LaunchControls *c)
{
    static wchar_t line[1400];
    LaunchControlsDefault(c);
    for (int what = 0; what < 2; what++) {
        if (!RegReadStr(what ? L"launch.pad" : L"launch.keys", line, 1400)) continue;
        for (wchar_t *p = line; *p; ) {
            wchar_t *eq = wcschr(p, L'='), *end = wcschr(p, L';');
            if (!end) end = p + wcslen(p);
            if (eq && eq < end) {
                int ctl = CtlById(p, (int)(eq - p)), n = (int)(end - eq - 1);
                wchar_t val[24]; if (n > 23) n = 23;
                memcpy(val, eq + 1, n * sizeof(wchar_t)); val[n] = 0;
                if (ctl >= 0 && !what) lstrcpynW(c->key[ctl], !wcscmp(val, L"Semicolon") ? L";" : val, 24);
                else if (ctl >= 0 && LCTLS[ctl].defPad) {
                    char id[16]; _snprintf(id, 16, "%S", val); id[15] = 0;
                    if (LaunchPadInput(id)) lstrcpynA(c->pad[ctl], id, 16);   /* a name from a newer launcher: the default stays */
                }
            }
            p = *end ? end + 1 : end;
        }
    }
    DWORD d;
    if (RegReadDword(L"launch.mouse_speed", &d) && d < NLMOUSESPEED) c->mouseSpeed = (int)d;
}

void LaunchControlsSave(const LaunchControls *c)
{
    static wchar_t line[1400];
    int k = 0;
    for (int i = 0; i < NLCTLS && k < 1300; i++)
        k += _snwprintf(line + k, 1400 - k, L"%S=%s;", LCTLS[i].id, !wcscmp(c->key[i], L";") ? L"Semicolon" : c->key[i]);
    line[k] = 0; RegWriteStr(L"launch.keys", line);
    k = 0;
    for (int i = 0; i < NLCTLS && k < 1300; i++)
        if (LCTLS[i].defPad) k += _snwprintf(line + k, 1400 - k, L"%S=%S;", LCTLS[i].id, c->pad[i]);
    line[k] = 0; RegWriteStr(L"launch.pad", line);
    RegWriteDword(L"launch.mouse_speed", (DWORD)c->mouseSpeed);
}

int LaunchKeysCustom(const LaunchControls *c)
{
    for (int i = 0; i < NLCTLS; i++) if (wcscmp(c->key[i], LCTLS[i].defKey)) return 1;
    return 0;
}

int LaunchPadCustom(const LaunchControls *c)
{
    for (int i = 0; i < NLCTLS; i++) if (LCTLS[i].defPad && strcmp(c->pad[i], LCTLS[i].defPad)) return 1;
    return 0;
}

void LaunchKeyAssign(LaunchControls *c, int ctl, const wchar_t *key)
{
    if (ctl < 0 || ctl >= NLCTLS || !wcscmp(c->key[ctl], key)) return;
    for (int i = 0; key[0] && i < NLCTLS; i++)
        if (i != ctl && !wcscmp(c->key[i], key)) { lstrcpynW(c->key[i], c->key[ctl], 24); break; }
    lstrcpynW(c->key[ctl], key, 24);
}

void LaunchPadAssign(LaunchControls *c, int ctl, const char *input)
{
    if (ctl < 0 || ctl >= NLCTLS || !LCTLS[ctl].defPad || !LaunchPadInput(input) || !strcmp(c->pad[ctl], input)) return;
    for (int i = 0; i < NLCTLS; i++)
        if (i != ctl && !strcmp(c->pad[i], input)) { lstrcpynA(c->pad[i], c->pad[ctl], 16); break; }
    lstrcpynA(c->pad[ctl], input, 16);
}

int LaunchKeyName(unsigned vk, unsigned long lparam, wchar_t *out, int cap)
{
    static const struct { unsigned vk; const wchar_t *name; } NAMED[] = {
        { VK_SPACE, L"Space" }, { VK_BACK, L"Backspace" }, { VK_TAB, L"Tab" }, { VK_CAPITAL, L"CapsLock" },
        { VK_SHIFT, L"Left Shift" }, { VK_LSHIFT, L"Left Shift" }, { VK_RSHIFT, L"Left Shift" },   /* the engine reads both sides as one */
        { VK_CONTROL, L"Left Ctrl" }, { VK_LCONTROL, L"Left Ctrl" }, { VK_RCONTROL, L"Left Ctrl" },
        { VK_MENU, L"Left Alt" }, { VK_LMENU, L"Left Alt" }, { VK_RMENU, L"Left Alt" },
        { VK_UP, L"Up" }, { VK_DOWN, L"Down" }, { VK_LEFT, L"Left" }, { VK_RIGHT, L"Right" },
        { VK_INSERT, L"Insert" }, { VK_DELETE, L"Delete" }, { VK_HOME, L"Home" }, { VK_END, L"End" },
        { VK_PRIOR, L"PageUp" }, { VK_NEXT, L"PageDown" },
        { VK_MULTIPLY, L"Keypad *" }, { VK_ADD, L"Keypad +" }, { VK_SUBTRACT, L"Keypad -" }, { VK_DIVIDE, L"Keypad /" },
        { VK_DECIMAL, L"Keypad ." },
    };
    out[0] = 0;
    if (vk == VK_ESCAPE || vk == VK_F1 || vk == VK_F2 || vk == VK_F3 || vk == VK_F7 || vk == VK_F9 || vk == VK_F11) return -1;
    if (vk >= 'A' && vk <= 'Z') _snwprintf(out, cap, L"%c", (wchar_t)vk);
    else if (vk >= VK_F1 && vk <= VK_F12) _snwprintf(out, cap, L"F%u", vk - VK_F1 + 1);
    else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) _snwprintf(out, cap, L"Keypad %u", vk - VK_NUMPAD0);
    else if (vk == VK_RETURN) lstrcpynW(out, lparam & 0x01000000ul ? L"Keypad Enter" : L"Return", cap);   /* bit 24: the keypad's */
    else {
        for (int i = 0; i < (int)(sizeof NAMED / sizeof NAMED[0]); i++)
            if (NAMED[i].vk == vk) { lstrcpynW(out, NAMED[i].name, cap); break; }
        if (!out[0]) {   /* digits and punctuation, by what this keyboard layout gives without Shift: SDL knows the key by that */
            unsigned ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFFu;
            if (!ch && vk >= '0' && vk <= '9') ch = vk;
            if (ch >= 'a' && ch <= 'z') ch -= 32;
            if (ch > 32 && ch < 127) _snwprintf(out, cap, L"%c", (wchar_t)ch);
        }
    }
    out[cap - 1] = 0;
    return out[0] != 0;
}

void LaunchKeyLabel(const wchar_t *key, wchar_t *out, int cap)
{
    static const wchar_t *const NICE[][2] = {   /*tr: the second of each pair*/
        { L"", L"Not set" }, { L"Return", L"Enter" }, { L"Left Shift", L"Shift" }, { L"Left Ctrl", L"Ctrl" },
        { L"Left Alt", L"Alt" }, { L"Up", L"Arrow up" }, { L"Down", L"Arrow down" }, { L"Left", L"Arrow left" },
        { L"Right", L"Arrow right" }, { L"Mouse:Left", L"Left click" }, { L"Mouse:Right", L"Right click" },
        { L"Mouse:Middle", L"Middle click" }, { L"Mouse:X1", L"Mouse back" }, { L"Mouse:X2", L"Mouse forward" },
        { L"CapsLock", L"Caps Lock" }, { L"PageUp", L"Page Up" }, { L"PageDown", L"Page Down" },
        { L"Space", L"Space" },
    };
    for (int i = 0; i < (int)(sizeof NICE / sizeof NICE[0]); i++)
        if (!wcscmp(key, NICE[i][0])) { lstrcpynW(out, Tr(NICE[i][1]), cap); return; }
    if (!wcsncmp(key, L"Keypad ", 7)) _snwprintf(out, cap, Tr(L"Num %s"), key + 7);
    else lstrcpynW(out, key, cap);
    out[cap - 1] = 0;
}

/* One " --keymap "Control=Key"" (or --padmap). The quotes are for names with a space. On Windows' command line a
   backslash in front of the closing quote would swallow it, so that key is doubled, and the quote key gets one. */
static int ControlsArg(wchar_t *out, int cap, int k, const wchar_t *opt, const wchar_t *control, const wchar_t *value)
{
    if (k < 0) return k;
    const wchar_t *safe = !wcscmp(value, L"\\") ? L"\\\\" : !wcscmp(value, L"\"") ? L"\\\"" : value;   /* \ and " alone */
    int n = _snwprintf(out + k, cap - k, L" %s \"%s=%s\"", opt, control, safe);
    return n < 0 || k + n >= cap ? -1 : k + n;
}

int LaunchControlsArgs(const LaunchControls *c, wchar_t *out, int cap)
{
    /* the engine's three keys that step through the pad's speaker, vibration and trigger strength: one custom key
       replaces its whole layout, so they go along while their keys are free */
    static const wchar_t *const EXTRA[3][2] = { { L"SpeakerVolume", L"1" }, { L"VibrationIntensity", L"2" },
                                                { L"TriggerEffectIntensity", L"3" } };
    int k = 0;
    wchar_t id[24];
    out[0] = 0;
    if (LaunchKeysCustom(c)) {
        for (int i = 0; i < NLCTLS; i++) {
            if (!c->key[i][0]) continue;
            _snwprintf(id, 24, L"%S", LCTLS[i].id); id[23] = 0;
            k = ControlsArg(out, cap, k, L"--keymap", id, c->key[i]);
        }
        for (int e = 0; e < 3; e++) {
            int taken = 0;
            for (int i = 0; i < NLCTLS; i++) if (!wcscmp(c->key[i], EXTRA[e][1])) taken = 1;
            if (!taken) k = ControlsArg(out, cap, k, L"--keymap", EXTRA[e][0], EXTRA[e][1]);
        }
    }
    if (c->mouseSpeed != 2 && c->mouseSpeed >= 0 && c->mouseSpeed < NLMOUSESPEED)
        k = ControlsArg(out, cap, k, L"--keymap", L"MouseSensitivity", MOUSE_SPEED_ARG[c->mouseSpeed]);
    if (LaunchPadCustom(c))
        for (int i = 0; i < NLCTLS; i++) {
            if (!LCTLS[i].defPad || !c->pad[i][0]) continue;
            wchar_t in[24];
            _snwprintf(id, 24, L"%S", LCTLS[i].id); id[23] = 0;
            _snwprintf(in, 24, L"%S", c->pad[i]); in[23] = 0;
            k = ControlsArg(out, cap, k, L"--padmap", id, in);
        }
    if (k < 0) { out[0] = 0; return 0; }
    out[k] = 0;
    return 1;
}

/* ---------------------------------------------------------------- sessions & starting */
static HANDLE g_game, g_gpuJob;
int LaunchRunning(void) { return g_game && WaitForSingleObject(g_game, 0) == WAIT_TIMEOUT; }

static int CmpUlong(const void *a, const void *b) { ULONG x = *(const ULONG *)a, y = *(const ULONG *)b; return (x > y) - (x < y); }

/* The engine asks other programs off its cores (KYTY_CORE_KEEP_OTHERS) and undoes that when it closes. After a
   crash its _core-keep.txt is left with the CPU sets it gave out: take them back from every program that still has
   exactly those. The file cannot be opened while an engine runs. Returns the number of programs, -1 = nothing to do. */
int LaunchCoreKeepCleanup(const wchar_t *runDir)
{
    wchar_t path[MAX_PATH]; JoinPath(path, MAX_PATH, runDir, L"_core-keep.txt");
    HANDLE h = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    char text[4096]; DWORD got = 0;
    if (!ReadFile(h, text, sizeof text - 1, &got, NULL)) got = 0;
    text[got] = 0; CloseHandle(h);
    ULONG want[512], have[512], n = 0, m; int undone = 0;
    for (char *t = strtok(text, " "); t && n < 512; t = strtok(NULL, " ")) want[n++] = strtoul(t, NULL, 10);
    qsort(want, n, sizeof *want, CmpUlong);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e; e.dwSize = sizeof e;
    for (BOOL more = n && Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) {
        HANDLE p = OpenProcess(PROCESS_SET_LIMITED_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        if (!p) continue;
        if (GetProcessDefaultCpuSets(p, have, 512, &m) && m == n) {
            qsort(have, m, sizeof *have, CmpUlong);
            if (!memcmp(have, want, n * sizeof *want) && SetProcessDefaultCpuSets(p, NULL, 0)) undone++;
        }
        CloseHandle(p);
    }
    CloseHandle(snap);
    DeleteFileW(path);
    return undone;
}

static wchar_t g_gameRunDir[MAX_PATH];
static void AutoReportDue(const wchar_t *log);   /* autoreport.inc */
static int TryPick(const wchar_t *envFile, int crashRun, int mt);   /* tries.inc: a speed-up in testing for this game, its switches, that it has started, and whether it ended the last game */
static void TryEnv(int arm);
static void TryStarted(int arm, const wchar_t *log, int mt);
static void TrySession(LaunchSession *s);
static int g_playV[NLOPTS];   /* the settings the last game was started with, as the player had them (autoreport.inc) */

static DWORD WINAPI Watch(void *arg)
{
    (void)arg;
    WaitForSingleObject(g_game, INFINITE);
    LaunchCoreKeepCleanup(g_gameRunDir);
    DWORD code;
    if (GetExitCodeProcess(g_game, &code)) RegWriteDword(L"launch.last_exit", code);   /* 0 = closed normally */
    if (g_gpuJob) { TerminateJobObject(g_gpuJob, 0); CloseHandle(g_gpuJob); g_gpuJob = NULL; }
    return 0;
}

static void Env(const wchar_t *name, const wchar_t *value) { SetEnvironmentVariableW(name, value); }

/* Test versions tell in the log where the main graphics thread's time goes ("gt-where:" and "gt-stops:", engine gtWhere.h), so
   that every tester's log has it. A release does not: it costs that thread a little. launcher-env.txt can set it either way. */
static void EnvGtWhere(const wchar_t *version) { Env(L"KYTY_GT_WHERE", LaunchVerTest(version) ? L"1" : NULL); }

/* A file of KYTY_NAME=value lines (# = comment, empty value = unset). */
static int EnvFileNext(FILE *ef, wchar_t wn[128], wchar_t wv[384])      /* 0 = no more */
{
    char line[512];
    while (fgets(line, sizeof line, ef)) {
        char *name = strncmp(line, "\xEF\xBB\xBF", 3) ? line : line + 3;     /* the mark that Notepad can put at the start of a file */
        name += strspn(name, " \t");
        name[strcspn(name, "\r\n")] = 0;
        char *eq = strchr(name, '=');
        if (!eq || name[0] == '#') continue;
        *eq = 0;
        if (MultiByteToWideChar(CP_UTF8, 0, name, -1, wn, 128) && MultiByteToWideChar(CP_UTF8, 0, eq + 1, -1, wv, 384)) return 1;
    }
    return 0;
}
static void EnvFile(const wchar_t *path)
{
    FILE *ef = _wfopen(path, L"rt"); wchar_t wn[128], wv[384];
    if (!ef) return;
    while (EnvFileNext(ef, wn, wv)) Env(wn, wv[0] ? wv : NULL);
    fclose(ef);
}

static BOOL Spawn(wchar_t *cmd, const wchar_t *workDir, HANDLE out, DWORD flags, HANDLE *proc)
{
    STARTUPINFOW si; PROCESS_INFORMATION pi; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    if (out) { si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = out; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE); }
    if (!CreateProcessW(NULL, cmd, NULL, NULL, out != NULL, flags, NULL, workDir, &si, &pi)) return FALSE;
    CloseHandle(pi.hThread); *proc = pi.hProcess; return TRUE;
}

typedef struct { char *p; size_t n, cap; } Buf;
static int ReadTrimmed(const wchar_t *path, Buf *b, size_t head, size_t tail);

static void TryReportLine(Buf *r, const wchar_t *log);   /* tries.inc */
static int CrashReason(const char *log, int up, wchar_t *out, int cap);
enum { ASKED_NOT, ASKED_BASE, ASKED_KEPT };   /* CrashReason's up: Upscaler without PS5 Pro mode was off, on, on without effect */

/* The engine says near the top of its log whether the run had DLSS or FSR without PS5 Pro mode. A run that kept PS5 Pro
   mode did not use the option, whatever was asked for. */
static void ReadUpscalerMode(LaunchSession *s)
{
    Buf top = { 0 };
    if (!(s->ran & LRISK_BASEUP) || !s->logFile[0]) return;
    if (ReadTrimmed(s->logFile, &top, 131072, 0) && top.p) s->upMode = LaunchUpscalerMode(top.p);
    free(top.p);
    if (s->upMode == LUP_KEPT) s->ran &= ~(unsigned)LRISK_BASEUP;
}

/* A game that ends while the video driver is asked ends before the engine's line: the option counts as used then. */
static int SessionAsked(const LaunchSession *s) { return s->upMode == LUP_KEPT ? ASKED_KEPT : s->ran & LRISK_BASEUP ? ASKED_BASE : ASKED_NOT; }

void LaunchLastStartText(const LaunchSession *s, wchar_t *out, int n)
{
    lstrcpynW(out, s->upMode == LUP_KEPT ? Tr(L"Last start: PS5 Pro mode kept, this game's code was not recognised.") :
                   s->upMode != LUP_BASE ? L"" : s->ran & LRISK_FSR ? Tr(L"Last start: FSR on base PS5.") : Tr(L"Last start: DLSS on base PS5."), n);
}

/* The self-test writes real reports (ui.cpp, ReportScreenTest): about this made-up last game, and without the zip, because
   no other program may run then. version: the launcher's version as the report sees it. NULL = as always. */
static const wchar_t *g_testLog;
static const wchar_t *g_ownVer = BRAND_VERSION;   /* the self-test puts other names here */
void LaunchReportTest(const wchar_t *log, const wchar_t *version) { g_testLog = log; g_ownVer = version ? version : BRAND_VERSION; }

void LaunchGetLastSession(LaunchSession *out)
{
    ZeroMemory(out, sizeof(*out));
    if (g_testLog) { lstrcpynW(out->timestamp, L"2026-12-30 10:00", 64); lstrcpynW(out->logFile, g_testLog, MAX_PATH); }
    else {
        RegReadStr(L"launch.last_run", out->timestamp, 64);
        RegReadStr(L"launch.last_log", out->logFile, MAX_PATH);
    }
    if (out->logFile[0]) {
        const wchar_t *sl = wcsrchr(out->logFile, L'\\');
        lstrcpynW(out->logName, sl ? sl + 1 : out->logFile, 96);
    }
    DWORD c;
    if (g_testLog) { out->exitCode = 3; out->exitKnown = 1; }
    else if (g_game && !LaunchRunning() && GetExitCodeProcess(g_game, &c)) { out->exitCode = c; out->exitKnown = 1; }
    else if (!LaunchRunning() && RegReadDword(L"launch.last_exit", &c) && c != STILL_ACTIVE) { out->exitCode = c; out->exitKnown = 1; }
    if (g_testLog) out->ran = LRISK_SAVED | LRISK_MT;
    else if (RegReadDword(L"launch.last_risk", &c)) out->ran = c;
    TrySession(out);
    ReadUpscalerMode(out);
    if (out->exitKnown && out->logFile[0]) {
        Buf end = { 0 };
        if (ReadTrimmed(out->logFile, &end, 0, 32768) && end.p) {
            if (out->exitCode) out->hint = CrashReason(end.p, SessionAsked(out), out->why, LWHY);
            /* The game's own main() came back: the game gave up by itself. The engine ends as it would after a quit. */
            out->selfExit = !out->why[0] && strstr(end.p, "return from main =") != NULL;
        }
        free(end.p);
    }
    if (out->exitKnown && !out->why[0]) {
        LaunchExitReason(out->exitCode, out->why, LWHY);
        if (out->why[0]) out->hint = LHINT_SAID;
    }
}

/* A game has started: what the next look at it needs. TryStarted comes last, because it writes all of this to the disk: a PC that freezes in this
   game must not find the end of the game before it. */
static void StartStored(const wchar_t *when, const wchar_t *log, int afterCrash, unsigned ran, int tryArm)
{
    RegWriteStr(L"launch.last_run", when);
    RegWriteStr(L"launch.last_log", log);
    AutoReportDue(log);   /* a report goes out when this game has ended (autoreport.inc) */
    RegWriteDword(L"launch.last_exit", STILL_ACTIVE);
    RegWriteDword(L"launch.after_crash", (DWORD)afterCrash);
    RegWriteDword(L"launch.last_risk", ran);
    TryStarted(tryArm, log, (ran & LRISK_MT) != 0);
}

static int g_skipAfterCrash;
static int g_testCores;  /* the self-test: as if the CPU was big enough for Multi-thread rendering */
static int g_dryStart;   /* the self-test: LaunchStart writes the patch file, sets the environment and stops there */

/* 1 when the next start would be a crash report run: the last engine exit was a crash and the run before it was not
   already one. */
int LaunchAfterCrashPending(void)
{
    DWORD lastExit = 0, prev = 0;
    RegReadDword(L"launch.after_crash", &prev);
    return RegReadDword(L"launch.last_exit", &lastExit) && lastExit != 0 && lastExit != STILL_ACTIVE && !prev;
}

void LaunchSkipAfterCrash(void) { g_skipAfterCrash = 1; }

int LaunchStart(const int *v, const LaunchConfig *cfg, wchar_t *msg, int n)
{
    if (LaunchRunning()) { _snwprintf(msg, n, Tr(L"The game is already running.")); return 1; }
    if (!g_dryStart && !CpuHasAvx2()) { _snwprintf(msg, n, Tr(L"This CPU does not support AVX2, which the emulator needs (Intel Haswell / AMD Ryzen or newer).")); return 3; }
    {   /* the engine commits 13824 MB of guest memory up front: with less commit left it can only exit. Warn once per
           launcher run, then let PLAY through: a system-managed paging file may still grow enough (GM 2026-12-19). */
        static int warned;
        MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
        if (!warned && !g_dryStart && GlobalMemoryStatusEx(&ms) && ms.ullAvailPageFile < 14336ull << 20) {
            warned = 1;
            _snwprintf(msg, n, Tr(L"Only %.1f GB of memory is left for programs (RAM + paging file); the game needs about 14 GB. "
                       L"Set a custom paging file of at least 16384 MB (Advanced system settings > Performance > Virtual memory; "
                       L"System managed is often too small) and restart Windows, or click PLAY again to try anyway."), (double)ms.ullAvailPageFile / (1024.0 * 1024.0 * 1024.0));
            return 6;
        }
    }
    int start[NLOPTS], useFsr = 0; const int *const asked = v;
    if (v[LO_PRO] == 1) {
        wchar_t dir[MAX_PATH], loader[MAX_PATH]; LaunchPc pc;
        LaunchDetectPc(v, cfg, &pc);
        LaunchFsrDir(cfg, dir, MAX_PATH); JoinPath(loader, MAX_PATH, dir, L"amd_fidelityfx_loader_vk.dll");
        memcpy(start, v, sizeof start);
        start[LO_PRO] = LaunchUsableUpscaler(&pc, v[LO_PRO], PathExists(loader));
        useFsr = start[LO_PRO] != v[LO_PRO];
        v = start;   /* this start only: the saved choice stays */
    }
    LaunchPathStatus pst;
    LaunchValidatePaths(v, cfg, &pst);
    if (!pst.ok) { lstrcpynW(msg, pst.summary, n); return 2; }

    const wchar_t *exe = v[LO_ENGINE] ? L"kyty_emulator-merge.exe" : L"kyty_emulator.exe";
    wchar_t exePath[MAX_PATH], tplPath[MAX_PATH], outPatch[MAX_PATH], logsDir[MAX_PATH];
    JoinPath(exePath, MAX_PATH, cfg->runDir, exe);
    JoinPath(tplPath, MAX_PATH, cfg->runDir, L"portheon-patch.json");
    JoinPath(outPatch, MAX_PATH, cfg->runDir, L"_launcher-patch.json");
    JoinPath(logsDir, MAX_PATH, cfg->runDir, L"_Logs");

    int nmods; char *patch = BuildPatch(tplPath, v, &nmods);
    if (!patch) { _snwprintf(msg, n, Tr(L"Could not read the patch file %s"), tplPath); return 4; }
    FILE *f = _wfopen(outPatch, L"wb");
    if (!f) { free(patch); _snwprintf(msg, n, Tr(L"Could not write %s"), outPatch); return 5; }
    fwrite(patch, 1, strlen(patch), f); fclose(f); free(patch);

    /* Exact A/B-measured engine switch set (preserved verbatim from Play-perf.cmd / launch.c) */
    Env(L"KYTY_TRINITY_MODE", v[LO_PRO] && !LaunchBaseUpscale(v) ? L"1" : L"0");   /* a tester: KYTY_TRINITY_MODE=0 in launcher-env.txt does the same */
    Env(L"KYTY_OVERLAY_NAME", BRAND_OVERLAY);
    Env(L"KYTY_TWO_PLAYERS", LaunchTwoPlayers(v) ? L"1" : NULL);
    Env(L"KYTY_PLAYER1_KEYBOARD", LaunchTwoPlayers(v) && v[LO_PLAYER1] ? L"1" : NULL);
    Env(L"KYTY_PARSECTAGON", v[LO_ONLINE] ? L"1" : NULL);   /* the overlay stays off in the engine without it */
    Env(L"KYTY_DLSS_DIR", v[LO_PRO] == 1 ? cfg->dlssDir : NULL);
    wchar_t fsrDir[MAX_PATH]; LaunchFsrDir(cfg, fsrDir, MAX_PATH);
    Env(L"KYTY_FSR_DIR", v[LO_PRO] == 2 ? fsrDir : NULL);   /* the engine checks AMD's signature itself */
    /* Frame generation takes its inputs from the game's upscale request, so only with an upscaler chosen. */
    wchar_t fgDir[MAX_PATH]; LaunchFgDir(cfg, fgDir, MAX_PATH);
    Env(L"KYTY_FRAMEGEN_DIR", v[LO_PRO] && v[LO_FG] == 1 ? fgDir : NULL);
    /* NVIDIA DLSS frame generation (Streamline): the player puts NVIDIA's files in the dlss folder. RTX 20/30
       also need dashdogy's MFG Unlocker (MFGUnlocker.dll, not shipped) there; the engine loads it first. */
    int nvfg = v[LO_PRO] && v[LO_FG] == 2;
    wchar_t unlocker[MAX_PATH]; JoinPath(unlocker, MAX_PATH, cfg->dlssDir, L"MFGUnlocker.dll");
    Env(L"KYTY_DLSSG", nvfg ? L"1" : NULL);
    /* Low latency: the engine caps frames ahead on any card and adds Anti-Lag when AMD's driver offers it
       (antiLag.h). NVIDIA frame generation already runs Reflex by itself. Reflex without frame generation is left
       out (KYTY_REFLEX=0): with it the game closed while starting on a tester's RTX 4090 (#50). Until v1.3.7-test4 its
       mode never reached the driver either (dlssg.cpp, ApplyReflexMode). A tester turns it on with KYTY_REFLEX=1 in
       launcher-env.txt, which is applied last; the dlss folder is passed for that. */
    int lowlat = v[LO_LOWLAT] && !nvfg;
    Env(L"KYTY_LOW_LATENCY", lowlat ? L"1" : NULL);
    Env(L"KYTY_REFLEX", lowlat ? L"0" : NULL);
    Env(L"KYTY_DLSSG_DIR", nvfg || lowlat ? cfg->dlssDir : NULL);
    Env(L"KYTY_DLSSG_UNLOCKER", nvfg && PathExists(unlocker) ? unlocker : NULL);
    Env(L"KYTY_DLSSG_LOG", nvfg || lowlat ? L"1" : NULL);   /* Streamline's own messages in the play log: why it did not start */
    Env(L"KYTY_BDA_ZERO_PAGE", L"0");
    Env(L"KYTY_VIDEO_OUT_FHD", L"1");
    Env(L"KYTY_DEBUG_SKIP_SHADERS", L"f09e3f823e353e6f");
    wchar_t frameMs[16]; LaunchFrameMs(v[LO_FPS], LaunchScreenHz(), frameMs, 16);
    Env(L"KYTY_DEBUG_FRAME_LIMIT_MS", frameMs[0] ? frameMs : NULL);
    static const wchar_t *const ON[] = {
        L"KYTY_READBACK_QUEUE", L"KYTY_UNMAP_SKIP_DRAIN", L"KYTY_STAGING_DEVICE",
        L"KYTY_GLOBAL_BARRIER_LITE", L"KYTY_COMPUTE_CHAIN", L"KYTY_CHAIN_IMAGE_SKIP", L"KYTY_SAMPLE_GENERAL",
        L"KYTY_INDIRECT_IN_CHAIN", L"KYTY_LATER_ACCESS", L"KYTY_GPU_WRITE_RANGES", L"KYTY_DEFER_DIRTY_READS",
        L"KYTY_GPU_DIRTY_TRACK", L"KYTY_LABEL_JOIN_UPLOADS", L"KYTY_INDIRECT_THREADS_GPU", L"KYTY_WRITE_DATA_BACKED",
        L"KYTY_UNIFORM_BUFFERS", L"KYTY_WAVE64_PROJECTION", L"KYTY_HALF_UNIFORM",
        /* Proved A/B wins (2026-12-06 tracy01 + idle01 + rt01; 0 regressions) */
        L"KYTY_VB_IB_CACHE", L"KYTY_DYNAMIC_STATE_CHAIN", L"KYTY_WRITE_DATA_SPLIT",
        L"KYTY_FILL_BATCH", L"KYTY_THREADCOUNT_MERGE", L"KYTY_THREADCOUNT_CPU",
        L"KYTY_BVH8_WIDE_LOAD", L"KYTY_BVH8_FAST_SORT", L"KYTY_BVH8_FAST_STACK",
        /* barriers19 (cloud-19a): narrow upscaler/upload/fill/tiler/shader barriers (A/B 001127: +0.28 fps median, p99 34.8 -> 32.1 ms, 0 glitches) */
        L"KYTY_UPSCALER_BARRIER_NARROW", L"KYTY_UPLOAD_BATCH_NARROW", L"KYTY_FILL_BATCH_NARROW",
        L"KYTY_TILER_BARRIER_NARROW", L"KYTY_SHADER_BARRIER_NARROW",
        /* Daily defaults since 12-07 (tcbatch/tctrust blind A/B 102321, cloud-22 four blind A/B 125451) */
        L"KYTY_THREADCOUNT_BATCH", L"KYTY_THREADCOUNT_BATCH_TRUST_CHAIN", L"KYTY_CROSS_BUFFER_CACHE",
        L"KYTY_REFRESH_FAST", L"KYTY_SAMPLER_GROUP", L"KYTY_STAGE_RECORD_FAST",
        /* OPT3 (Play-c29 test default since 12-08). Replay 31.4 vs 28.7-30.0 fps.
           KYTY_CROSS_BUFFER_CACHE_V2: the 12-08 black menu bar came from its CPU-dirty rebind shortcut,
           removed by cloud-31f; menu bar white with it on (the user 12-11), replay verify-diff 0. */
        L"KYTY_CROSS_BUFFER_CACHE_V2", L"KYTY_VB_IB_CACHE_V2", L"KYTY_STATS_THROTTLE",
        L"KYTY_DEPTH_STENCIL_REUSE", L"KYTY_SAMPLE_DEPTH_CLEAN", L"KYTY_DEPTH_EPOCH_EXACT",
        L"KYTY_TRANSIT_INLINE" };
    for (int i = 0; i < (int)(sizeof ON / sizeof ON[0]); i++) Env(ON[i], L"1");
    Env(L"KYTY_SUBMIT_MIN_INTERVAL_US", L"1000");
    Env(L"KYTY_WAVE64_WARPS", NULL);
    Env(L"KYTY_WAVE64_WARPS_ONLY", NULL);
    Env(L"KYTY_SHADER_REPLACE", v[LO_TUNED] ? cfg->shaderDir : NULL);
    Env(L"KYTY_CROWD_REDUCED", v[LO_CROWD] == 2 ? L"1" : NULL);   /* the crowd stays on in the game, the engine leaves a pass out (crowd.h) */
    Env(L"KYTY_GPU_ZONES", NULL);
    /* Code-free shader map (offsets + digests into the user's own game files): an empty journal
       (first launch) is rebuilt from it, so the shaders translate before the first draw. */
    wchar_t shaderMap[MAX_PATH];
    JoinPath(shaderMap, MAX_PATH, cfg->runDir, L"shader_map.json");
    Env(L"KYTY_SHADER_MAP", PathExists(shaderMap) ? shaderMap : NULL);
    wchar_t mapRoot[MAX_PATH + 2];   /* /app0 is not mounted yet at that point. A .zar: its root is "file.zar!" */
    _snwprintf(mapRoot, MAX_PATH + 2, LaunchZarFile(cfg->gameDir) == 1 ? L"%s!" : L"%s", cfg->gameDir); mapRoot[MAX_PATH + 1] = 0;
    Env(L"KYTY_SHADER_MAP_ROOT", cfg->gameDir[0] ? mapRoot : NULL);

    /* 1.3.4: cheaper draws (cloud-46..49, replay +1.26 +-0.88 fps over 1.3.3), shorter waits when the game frees memory
       and other programs kept off the reserved cores (fight 20261212_214747: p95 -1.4 ms, 6 of 7 stretches) */
    static const wchar_t *const SET[][2] = {
        { L"KYTY_SKIP_SAME_REGS", L"1" }, { L"KYTY_REFRESH_ADOPT_FAST", L"1" }, { L"KYTY_COMPUTE_FAST_PATH", L"1" },
        { L"KYTY_DETILE_DIRECT", L"1" }, { L"KYTY_DESC_POOL_PREALLOC", L"1" }, { L"KYTY_LATE_UPLOAD_JOIN", L"1" },
        { L"KYTY_PM4_FAST_REGS", L"2" }, { L"KYTY_DRAW_LEAN", L"2" }, { L"KYTY_COMPUTE_ADOPT_FAST", L"2" },
        { L"KYTY_BIND_PLAN", L"2" }, { L"KYTY_GPU_MARK_SKIP", L"2" }, { L"KYTY_REBIND_TIGHT", L"1" },
        { L"KYTY_IMAGE_REFRESH_NARROW", L"1" }, { L"KYTY_UNMAP_DRAIN_NEEDED", L"3" }, { L"KYTY_GPU_READ_QUEUE", L"1" },
        /* 1.3.5: read queue on again. The slow ray-traced menu it caused is repaired (engine 4577a8fe writers by address,
           5b10e66c published reads no longer in flight); fights 20261215_224225: 57.2-57.7 fps, p99 22.5-23.0 ms
           against 49-52 fps, p99 26-34 ms with it off. Untested on AMD. */
        { L"KYTY_CORE_KEEP_OTHERS", L"1" },
        /* full graphics cards (8 GB): the buffer cleanup waits for the GPU once in 30 frames, not in every frame */
        { L"KYTY_GC_DIRTY_INTERVAL", L"30" },
        /* 1.3.5: the Pro ray-tracing sort holds its pages before it runs, so no sort waits up to 0.5 s for a lost result
           (the user's two test sessions 2026-12-15, 28 + 13 min: 0 freezes over 150 ms; 25 of 29 older logs had them) */
        { L"KYTY_SORT_PREFETCH", L"1" },
        /* 1.3.5: the draw helpers see unchanged guest memory by one counter instead of re-reading it, with a second
           helper thread on 8+ thread CPUs (fights 2026-12-17, 3 alternating rounds: 53.5 vs 50.7 fps, input delay same) */
        { L"KYTY_SPEC_BACKING_GEN", L"1" },
        /* 1.3.5: dispatch look-ahead stops after 8 empty walks (fights 2026-12-18: 48.1 -> 48.7 fps, 1% low 31 -> 34) */
        { L"KYTY_LOOKAHEAD_EMPTY_STOP", L"1" },
        /* 1.3.5: WRITE_DATA waits only for overlapping queued copies (fights 2026-12-18: 47.5 -> 48.7 fps, join 13.8 -> 6.4 ms) */
        { L"KYTY_UPLOAD_JOIN_RANGE", L"1" },
        /* 1.3.5: texture staging, with the c182 'slotVector is_allocated' exit fixed (stagetex-fix1: 2 of 2 full fights,
           were 6 of 6 exits) */
        { L"KYTY_SET_RETICK", L"1" }, { L"KYTY_EMPTY_STAGE_FAST", L"1" }, { L"KYTY_REVALIDATE_EPOCH", L"1" },
        /* 1.3.5: stencil copies recorded once while clean (base arm of all multi-thread fights 2026-12-18) */
        { L"KYTY_STENCIL_RECORD_FAST", L"1" } };
    for (int i = 0; i < (int)(sizeof SET / sizeof SET[0]); i++) Env(SET[i][0], SET[i][1]);
    Env(L"KYTY_SPECULATE_THREADS", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) >= 8 ? L"2" : NULL);
    /* 1.3.5 (off): the frame copy to the screen on its own GPU queue, not behind the next frame's work (fights
       2026-12-18 on c181, 6 rounds: copy done 3.8-4.8 -> 1.3-1.7 ms, fps -0.5 median, lower in 6 of 6) */
    Env(L"KYTY_PRESENT_OWN_QUEUE", v[LO_FASTCOPY] ? L"1" : NULL);
    /* low queue priority: no FPS loss with it (fights 2026-12-18: 47.3 -> 48.3 fps, input delay 29.0 -> 28.3 ms) */
    Env(L"KYTY_PRESENT_QUEUE_PRIORITY", v[LO_FASTCOPY] ? L"0" : NULL);
    /* 1.3.5: multi-thread draws, a worker records part of a draw run, fed by its own helper (fj3-test9 fights
       2026-12-18, 3+3: 47.5 -> 51.4 fps, 1% low 30.9 -> 34.2, 0 crashes). Needs 8+ threads. Untested on AMD. */
    /* 6+ physical cores too (GM 2026-12-19): on 4-core/8-thread CPUs the engine reserves no cores, and the worker,
       its feed and 2 speculators would share 8 threads with the game; never tested there. */
    /* The run after a crash (the last engine exit code was not 0; unknown = launcher closed first, not counted) gets
       crash report mode and extra logs once, so its log names the crash. Never twice in a row: if that run crashes
       too, the next one is normal (1.3.5 hotfix: before, every run after a crash was a crash report run). */
    /* The UI asks first (LaunchAfterCrashPending); No = LaunchSkipAfterCrash, this start is a normal one. */
    const int afterCrash = !g_skipAfterCrash && LaunchAfterCrashPending();
    g_skipAfterCrash = 0;
    /* Crash report mode puts a GPU marker on every draw; the multi-thread worker's recording cannot hold it (the engine
       stops at commandHooks.cpp 'Capture() != nullptr'), so multi-thread is off for that run (1.3.5 hotfix). */
    const int checkpoints = v[LO_CRASHREP] || afterCrash;
    const int mt = v[LO_MULTITHREAD] && !checkpoints && (g_testCores || (GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) >= 8 && PhysicalCores() >= 6));
    Env(L"KYTY_FORK_DRAWS", mt ? L"3" : NULL);
    Env(L"KYTY_FORK_FEED", mt ? L"1" : NULL);
    Env(L"KYTY_FSR_VERSION", v[LO_PRO] == 2 && v[LO_FSRVER] ? L"3" : NULL);

    /* Extra logs (any card, off): pacing every 120 flips, latency stages and stalled GPU queues every 5 s, AMD's own
       error checks in FSR and frame generation, the address of a lost device. */
    static const wchar_t *const EXTRA_LOG[] = { L"KYTY_DEBUG_PACING", L"KYTY_DEBUG_LATENCY", L"KYTY_DEBUG_QUEUES", L"KYTY_FSR_LOG",
                                                L"KYTY_FRAMEGEN_LOG", L"KYTY_DEBUG_DEVICE_FAULT_LITE" };
    for (int i = 0; i < (int)(sizeof EXTRA_LOG / sizeof EXTRA_LOG[0]); i++) Env(EXTRA_LOG[i], v[LO_EXTRALOG] || afterCrash ? L"1" : NULL);
    /* Crash report mode (any card): the lost device names its draw or dispatch; a marker per draw, about 13% FPS in replays
       (34.8 / 36.7 against 41.7 / 40.4 fps). */
    Env(L"KYTY_DEBUG_GPU_CHECKPOINTS", checkpoints ? L"1" : NULL);

    EnvGtWhere(BRAND_VERSION);
    /* Test versions only: Windows is asked not to save power on the game (src/common/windowsSchedule.h). Nobody has seen
       Windows' answer yet; the log's "windows-sched:" line brings it. KYTY_WIN_POWER=0 in launcher-env.txt turns it off. */
    Env(L"KYTY_WIN_POWER", LaunchVerTest(g_ownVer) ? L"1" : NULL);
    /* Test versions only: a graphics card that is short of room gets back what the engine only keeps for later (src/graphics/host_gpu/giveBack.h).
       The log's "card-memory:" lines say how much ("freed"). KYTY_CARD_GIVE_BACK=0 in launcher-env.txt turns it off. */
    Env(L"KYTY_CARD_GIVE_BACK", LaunchVerTest(g_ownVer) ? L"1" : NULL);
    /* Test versions only: with two players, a "pad-player" line for each every 30 seconds (src/libs/controller.h, ReportPlayers). */
    Env(L"KYTY_PAD_PLAYERS", LaunchVerTest(g_ownVer) ? L"1" : NULL);

    /* Test hook for switch bisects: <runDir>\launcher-env.txt, one KYTY_NAME=value per line (# = comment,
       empty value = unset), applied after everything above. */
    wchar_t envFile[MAX_PATH];
    JoinPath(envFile, MAX_PATH, cfg->runDir, L"launcher-env.txt");
    const int tryArm = TryPick(envFile, afterCrash, mt);   /* test versions: a speed-up in testing, in some games (tries.inc); that file has the last word */
    TryEnv(tryArm);
    EnvFile(envFile);

    if (g_dryStart) return 0;

    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t stamp[32], pretty[64];
    _snwprintf(stamp, 32, L"%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    _snwprintf(pretty, 64, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    CreateDirectoryW(logsDir, NULL);
    wchar_t log[MAX_PATH]; _snwprintf(log, MAX_PATH, L"%s\\%s_play.log", logsDir, stamp); log[MAX_PATH - 1] = 0;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE out = CreateFileW(log, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) { _snwprintf(msg, n, Tr(L"Could not create the log %s"), log); return 6; }

    static wchar_t cmd[4096];
    BuildCommandLine(v, cfg, exePath, outPatch, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), cmd, 4096);
    {   /* the Controls page: nothing is added while keyboard and controller are as the engine has them */
        static wchar_t ctlArgs[2400];
        LaunchControls lc; LaunchControlsLoad(&lc);
        size_t have = wcslen(cmd);
        if (LaunchControlsArgs(&lc, ctlArgs, 2400) && have + wcslen(ctlArgs) < 4095) wcscpy(cmd + have, ctlArgs);
    }
    HANDLE game;
    BOOL ok = Spawn(cmd, cfg->runDir, out, CREATE_NO_WINDOW, &game);
    CloseHandle(out);
    if (!ok) { _snwprintf(msg, n, Tr(L"Could not start %s (error %lu)."), exe, GetLastError()); return 7; }
    if (g_game) CloseHandle(g_game);
    g_game = game;
    lstrcpynW(g_gameRunDir, cfg->runDir, MAX_PATH);

    memcpy(g_playV, asked, sizeof g_playV);
    {   /* what this run really uses (v is this start's: DLSS may have become FSR), for the advice after a crash */
        unsigned ran = LaunchRiskBits(v) | LRISK_SAVED;
        if (!mt) ran &= ~(unsigned)LRISK_MT;
        if (!lowlat) ran &= ~(unsigned)LRISK_LOWLAT;
        StartStored(pretty, log, afterCrash, ran, tryArm);
    }

    if (v[LO_DIAG]) {
        static wchar_t smi[1024];
        _snwprintf(smi, 1024, L"nvidia-smi --query-gpu=timestamp,pstate,clocks.gr,clocks.mem,temperature.gpu,power.draw,enforced.power.limit,"
                   L"utilization.gpu,memory.used,clocks_event_reasons.active --format=csv -lms 2000 -f \"%s\\%s_gpu.csv\"", logsDir, stamp);
        smi[1023] = 0;
        HANDLE job = CreateJobObjectW(NULL, NULL), p;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; ZeroMemory(&li, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) && Spawn(smi, cfg->runDir, NULL, CREATE_NO_WINDOW, &p)) {
            AssignProcessToJobObject(job, p);
            CloseHandle(p); g_gpuJob = job;
        } else if (job) CloseHandle(job);
    }
    CloseHandle(CreateThread(NULL, 0, Watch, NULL, 0, NULL));
    _snwprintf(msg, n, Tr(L"Started %s with %d patches%s. Log: _Logs\\%s_play.log%s"), exe, nmods,
               useFsr ? Tr(L" and FSR (this graphics card cannot run DLSS)") : L"", stamp,
               afterCrash ? Tr(L". Crash report run (this run only): slower, Multi-thread rendering off; your settings are unchanged") : L"");
    return 0;
}

void LaunchOpenLogs(const LaunchConfig *cfg)
{
    wchar_t logsDir[MAX_PATH];
    JoinPath(logsDir, MAX_PATH, cfg->runDir, L"_Logs");
    CreateDirectoryW(logsDir, NULL);
    ShellExecuteW(NULL, L"open", logsDir, NULL, NULL, SW_SHOWNORMAL);
}

void LaunchOpenLastLog(void)
{
    LaunchSession s;
    LaunchGetLastSession(&s);
    if (s.logFile[0] && PathExists(s.logFile))
        ShellExecuteW(NULL, L"open", s.logFile, NULL, NULL, SW_SHOWNORMAL);
}

/* ---------------------------------------------------------------- problem report */
/* The measuring lines of a test version that go into its report (MeasureFind). One row for each kind, the most important first:
   when the link to the issue form has no room for all, the last one goes first. The first three are what
   ufc6/lab/tools/gtdecide.py needs and stay in this order; the others can change places.
     MK_WINDOW  one of the lines that the engine writes together every 30 seconds (gtWhere.cpp). They are periodic, so
                LogLineIdle keeps them out of the end of the log. `last` = the last name in the line, then the line has to be
                "name=number" and "|" and nothing else; NULL = only its letters are looked at (MeasurePlain)
     MK_NEWEST  the newest line that starts like this
     MK_BEFORE  the newest one in front of the 30 seconds; `last` = how it ends
     MK_COUNT   the launcher's own line: how many card-memory lines said "tight" and "failed"
     MK_PERCENT as MK_NEWEST, for a line that can have "76.4%" and the name of a switch in it
     MK_THREE   as MK_PERCENT, but the last three of them, in the order of the log (each drawing thread writes its own): two rows MK_MORE behind it hold the others */
enum { MK_WINDOW, MK_NEWEST, MK_BEFORE, MK_COUNT, MK_PERCENT, MK_THREE, MK_MORE };
enum { MW_WHERE, MW_CACHE, MW_BUFFERS, MW_NEED };                         /* the first three rows */
static const struct { const char *start, *name; int kind; const char *last; } MEASURES[] = {
    { "gt-where:",             "gt-where",          MK_WINDOW, "looks" },
    { "gt-cache:",             "gt-cache",          MK_WINDOW, "pso" },
    { "gt-buffers:",           "gt-buffers",        MK_WINDOW, "newKiB" },
    { "memroutes: v=",         "memroutes",         MK_NEWEST, NULL },
    { "launcher: card-memory", "card-memory count", MK_COUNT,  NULL },
    { "card-memory: now at ",  "card-memory",       MK_NEWEST, NULL },
    { "latency: n ",           "latency",           MK_NEWEST, NULL },
    { "gt-stops:",             "gt-stops",          MK_WINDOW, "looked" },
    { "gt-draw:",              "gt-draw",           MK_WINDOW, NULL },
    { "windows-sched: ",       "windows-sched",     MK_NEWEST, NULL },
    { "fork-runs: s=",         "fork-runs",         MK_BEFORE, "| end" },
    { "draw-template: ",       "draw-template",     MK_PERCENT, NULL },   /* only with the switches of tries.inc */
    { "descriptor-buffer: ",   "descriptor-buffer", MK_THREE,   NULL }, { "descriptor-buffer: ", "descriptor-buffer", MK_MORE, NULL }, { "descriptor-buffer: ", "descriptor-buffer", MK_MORE, NULL },
    /* From here on (MW_EXTRA): for report.txt and the report that goes by itself. They are in the link when all others are, too; when they
       are not, no word says so: that word took room from a line that was in the link before there were these rows. */
    { "pad-player 1: ",        "pad-player 1",      MK_NEWEST, NULL }, { "pad-player 2: ", "pad-player 2", MK_NEWEST, NULL },   /* only games with two players have them */
    { "gt-time:",              "gt-time",           MK_WINDOW, NULL },            /* how long the frames took: here and in all fights of the game so far (engine gtTime.h) */
    { "gt-threads:",           "gt-threads",        MK_WINDOW, NULL },            /* which threads used the processor (gtThreads.h) */
    { "gt-frame:",             "gt-frame",          MK_WINDOW, NULL },            /* what one whole frame of these 30 seconds was made of (engine frameCensus.h, framewhat.py) */
    { "gt-frame-passes:",      "gt-frame-passes",   MK_WINDOW, NULL },
    { "gt-frame-shaders:",     "gt-frame-shaders",  MK_WINDOW, NULL },
    { "gt-frame-steps:",       "gt-frame-steps",    MK_WINDOW, NULL },
    { "core reserve: ",        "core reserve",      MK_NEWEST, NULL },
    { "fork-draws: forks=",    "fork-draws",        MK_BEFORE, "" },
    { "gt-fork:",              "gt-fork",           MK_WINDOW, "all" },           /* these two only with Multi-thread rendering, in this order (forkwhat.py) */
    { "gt-fork2:",             "gt-fork2",          MK_WINDOW, "both-prepared" },
};
enum { NML = sizeof MEASURES / sizeof MEASURES[0], MW_EXTRA = NML - 12, MW_PAD = MW_EXTRA, MW_TIME = MW_PAD + 2, MW_FRAME = MW_TIME + 2, MW_CORE = MW_FRAME + 4, MW_DRAWS, MW_FORK, MW_RUNS = 10, NMORE = 3 };

/* A line of the play log that says nothing about why the game ended: empty, one of the two fixed lines, the counts
   behind a "hitch:" line (the long frames have a field of their own in the form, see LaunchWorstHitches), or one of the
   lines that come every few seconds with a measurement (they would push out what stands before them, also behind a freeze:
   those of MEASURES come every 30 seconds, see EnvGtWhere, and have a field of their own). "draw-template: " and
   "descriptor-buffer: " have other lines, too, that come once and stay: only the ones with the counts go. */
static int LogLineIdle(const char *l, int n)
{
    static const char *const DROP[] = { "Please send this report", "--- Build ---", "gt-thread-name: ", "hitch-detail: ", "latency: ", "latency-order: ", "card-memory: ", "pad-player 1: ", "pad-player 2: ",
        "draw-template: hits=", "descriptor-buffer: blocks=", "descriptor-buffer: all heaps=" };
    int blank = 1;
    for (int i = 0; i < n && blank; i++) blank = isspace((unsigned char)l[i]) != 0;
    if (blank) return 1;
    for (int i = 0; i < (int)(sizeof DROP / sizeof DROP[0]); i++) { int k = (int)strlen(DROP[i]); if (n >= k && !memcmp(l, DROP[i], (size_t)k)) return 1; }
    for (int i = 0; i < NML; i++) { int k = (int)strlen(MEASURES[i].start); if (MEASURES[i].kind == MK_WINDOW && n >= k && !memcmp(l, MEASURES[i].start, (size_t)k)) return 1; }
    return 0;
}
/* Copies one log line without '\r' and without the build machine's folder in a file path
   ("D:\a\KytyPS5-UFC6\KytyPS5-UFC6\src\x.cpp:402" to "src\x.cpp:402"). At most max bytes; returns how many. */
static int LogLineCopy(const char *l, int n, char *out, int max)
{
    int k = 0, cutFrom = -1, cutTo = -1;
    for (int i = 1; i + 1 < n; i++) if (l[i] == ':' && l[i + 1] == '\\' && isalpha((unsigned char)l[i - 1]) && (i == 1 || !isalnum((unsigned char)l[i - 2]))) {
        for (int j = i + 1; j + 5 <= n; j++) if (!memcmp(l + j, "\\src\\", 5)) { cutFrom = i - 1; cutTo = j + 1; break; }
        break;
    }
    for (int i = 0; i < n && k < max; i++) if ((i < cutFrom || i >= cutTo) && l[i] != '\r') out[k++] = l[i];
    return k;
}
static int NoHalfUtf8(const char *out, int k)
{
    while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;
    if (k > 0 && (unsigned char)out[k - 1] >= 0xC0) k--;
    return k;
}
/* The first line behind l, or end; *n: the length of l without its line break. */
static const char *LogNextLine(const char *l, const char *end, int *n)
{
    const char *nl = (const char *)memchr(l, '\n', (size_t)(end - l));
    *n = (int)((nl ? nl : end) - l);
    return nl ? nl + 1 : end;
}
static int LogStarts(const char *l, int n, const char *start)
{
    int k = (int)strlen(start);
    return n >= k && !memcmp(l, start, (size_t)k);
}
/* What a line takes in the form (its line break included) when at most max bytes are left, 0: it does not fit. */
static int LogLineCost(const char *l, int n, int lineMax, int left)
{
    char tmp[1024];
    int w = LogLineCopy(l, n, tmp, lineMax < (int)sizeof tmp ? lineMax : (int)sizeof tmp) + 1;
    return w <= left && w <= (int)sizeof tmp ? w : 0;
}
/* What the log says about the end of the game, for the issue form (many reports come without the zip, and the form's
   text is all that everyone who answers can read): from the last "Last words" on, else what matters most, as many whole
   lines as fit. Lines that say nothing about the cause are left out and the build machine's folder is cut from file
   paths. The room goes to, in this order:
     1. what failed: the last "--- Error ---" or "--- Fatal Error ---" and the lines behind it (#52 arrived without them);
     2. the first 12 calls of the "stack:" line (an engine stack has up to 48);
     3. what the graphics card was doing: CAUSE, in its order. They stand far above the end. The "gpu-last" lines come best
        clue first: when one does not fit, it loses the shaders at its end, and the ones behind it stay out;
        Last among them, how the graphics card's memory splits, and only when what failed says that memory was full, or
        when nothing says what failed: the last request that found no memory, else the newest line of a card that is over
        the engine's limit. (After any other crash it would only take room from the engine's last work.)
     4. the lines in front of what failed, from the build's name upwards, then what came behind the stack.
   The form has them in the order of the log. A log without 1 keeps at least half of the room for its end.
   At most cap - 1 bytes. */
void LaunchLogEnding(const char *log, char *out, int cap)
{
    static const struct { const char *start; int most; } CAUSE[] = {
        { "vkQueueSubmit failed", 1 }, { "gpu-checkpoint: ", 2 }, { "device-fault-address: ", 1 }, { "gpu-last: ", 6 },
        { "device-fault: ", 1 }, { "gpu-wait: ", 1 }, { "card-memory: ", 1 } };
    enum { NCAUSE = 7, GPULAST = 3, CARDMEM = 6, MAXC = 13, LINEMAX = 160, CARDMAX = 200, FRAMES = 12 };
    const char *from = NULL, *end = log + strlen(log), *why = NULL, *stack = NULL, *behind, *fill, *tail, *cl[MAXC];
    int cn[MAXC], ck[MAXC], cw[MAXC], got[NCAUSE] = { 0 }, nc = 0, k = 0, n, left, took = 0, stackN = 0, stackCut = 0, noMemory = 0;
    out[0] = 0;
    if (cap < 2) return;
    for (const char *p = log; (p = strstr(p, "Last words")) != NULL; p++) from = p;
    while (end > log && isspace((unsigned char)end[-1])) end--;
    if (from && from < end) {                                           /* the engine's own summary, from its start */
        for (const char *l = from, *next; l < end && k < cap - 1; l = next) {
            next = LogNextLine(l, end, &n);
            if (!LogLineIdle(l, n)) {
                if (k) out[k++] = '\n';
                k += LogLineCopy(l, n, out + k, cap - 1 - k);
            }
        }
        k = NoHalfUtf8(out, k); out[k] = 0;
        return;
    }
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        if (LogStarts(l, n, "--- Error ---") || LogStarts(l, n, "--- Fatal Error ---")) { why = l; stack = NULL; }
        else if (why && !stack && LogStarts(l, n, "stack:")) {
            stack = l; stackN = n;
            for (int i = 0, words = 0; i < n; i++) if (l[i] == ' ' && ++words > FRAMES) { stackN = i; stackCut = l[i + 1] != '\r' && i + 1 < n; break; }
        }
        else if (*l == 'v' || *l == 'g' || *l == 'd' || *l == 'c') for (int c = 0; c < NCAUSE && nc < MAXC; c++) if (LogStarts(l, n, CAUSE[c].start)) {
            if (c == CARDMEM) {                                         /* the newest one counts, "now" never does */
                int failed = LogStarts(l, n, "card-memory: failed ");
                if (why || (!failed && (noMemory || !LogStarts(l, n, "card-memory: tight ")))) break;
                noMemory |= failed;
                for (int i = 0; i < nc; i++) if (ck[i] == c) { cl[i] = l; cn[i] = n; }
            }
            if (got[c] < CAUSE[c].most) { got[c]++; cl[nc] = l; cn[nc] = n; ck[nc] = c; cw[nc++] = 0; }
            break;
        }
    }
    if (why && !strstr(why, "OutOfDeviceMemory") && !strstr(why, "OutOfHostMemory")) for (int i = 0; i < nc; i++) if (ck[i] == CARDMEM) ck[i] = NCAUSE;
    left = cap;                                                         /* every line with its line break, which the last one has not */
    behind = end;
    if (why) {                                                          /* 1 and 2 */
        for (const char *l = why, *next; l < end && l != stack; l = next) {
            next = LogNextLine(l, end, &n);
            if (!LogLineIdle(l, n)) left -= LogLineCopy(l, n, out, cap - 1) + 1;
        }
        if (stack) { behind = LogNextLine(stack, end, &n); left -= stackN + (stackCut ? 4 : 0) + 1; }
    } else left = cap / 2;
    for (int c = 0; c < NCAUSE; c++) for (int i = 0; i < nc; i++) if (ck[i] == c && (!why || cl[i] < why)) {        /* 3 */
        cw[i] = LogLineCost(cl[i], cn[i], c == CARDMEM ? CARDMAX : LINEMAX, left);
        if (!cw[i] && c == GPULAST) {                                   /* its first shaders alone */
            int m = cn[i];
            while (m > 0 && !cw[i]) {
                do m--; while (m > 0 && (cl[i][m] != ',' || cl[i][m + 1] != ' '));
                if (m > 0 && !memchr(cl[i], '=', (size_t)m)) m = 0;      /* no shader left */
                if (m > 0) cw[i] = LogLineCost(cl[i], m, LINEMAX, left - 4);
            }
            if (cw[i]) { cn[i] = -m; left -= cw[i] + 4; }
            break;
        }
        left -= cw[i];
    }
    if (!why) left += cap - cap / 2;
    fill = tail = why ? why : end;                                      /* 4: whole lines, up to the first that does not fit */
    for (const char *stop = fill; stop > log; stop = fill) {
        const char *l = stop - (stop[-1] == '\n');
        const char *lineEnd = l;
        int have = 0, w = 0;
        while (l > log && l[-1] != '\n') l--;
        n = (int)(lineEnd - l);
        for (int i = 0; i < nc; i++) if (cl[i] == l && cw[i]) have = 1;
        if (!have && !LogLineIdle(l, n)) {
            w = LogLineCost(l, n, cap, left);
            if (!w) {
                if (!why && !took) {                                    /* the last line is longer than everything: its end */
                    const char *f = end - log > cap - 1 ? end - (cap - 1) : log;
                    for (const char *p = f; p < end && k < cap - 1; p++) if (*p != '\r') out[k++] = *p;
                    k = NoHalfUtf8(out, k); out[k] = 0;
                    return;
                }
                break;
            }
        }
        left -= w; took |= w; fill = l;
    }
    tail = behind;
    for (const char *l = behind, *next; l < end; l = next) {
        int w;
        next = LogNextLine(l, end, &n);
        w = LogLineIdle(l, n) ? 0 : LogLineCost(l, n, cap, left);
        if (!w && !LogLineIdle(l, n)) break;
        left -= w; tail = next;
    }
    for (const char *l = log, *next; l < end && k < cap - 1; l = next) {   /* in the order of the log */
        int c = -1, max = cap - 1 - k, dots = 0;
        next = LogNextLine(l, end, &n);
        for (int i = 0; i < nc; i++) if (cl[i] == l && cw[i]) c = i;
        if (c >= 0 && ck[c] == CARDMEM) { if (max > CARDMAX) max = CARDMAX; }
        else if (c >= 0 && l < fill) { if (cn[c] < 0) { n = -cn[c]; dots = 1; } if (max > LINEMAX) max = LINEMAX; }
        else if (l < fill || l >= tail || LogLineIdle(l, n)) continue;
        else if (l == stack) { n = stackN; dots = stackCut; }
        k += LogLineCopy(l, n, out + k, max);
        k = NoHalfUtf8(out, k);
        if (dots && k + 4 < cap) { memcpy(out + k, " ...", 4); k += 4; }
        if (k < cap - 1) out[k++] = '\n';
    }
    while (k > 0 && out[k - 1] == '\n') k--;
    out[k] = 0;
}

/* The length in ms of the long frame that a log line tells about ("hitch: frame 8341 took 61 ms: ..."), -1: no such line. */
static long HitchMs(const char *l, int n)
{
    static const char FRAME[] = "hitch: frame ", TOOK[] = " took ";
    int i = sizeof FRAME - 1, digits = 0; long ms = 0;
    if (!LogStarts(l, n, FRAME)) return -1;
    for (; i < n && isdigit((unsigned char)l[i]); i++) digits++;
    if (!digits || digits > 20 || !LogStarts(l + i, n - i, TOOK)) return -1;
    for (i += sizeof TOOK - 1, digits = 0; i < n && isdigit((unsigned char)l[i]) && digits < 10; i++, digits++) ms = digits < 9 ? ms * 10 + l[i] - '0' : 999999999;
    return digits && LogStarts(l + i, n - i, " ms:") ? ms : -1;
}
/* A long frame with at least this many draws was in play; one with fewer was a loading screen, which is always longer than
   any stutter in a fight. A fight frame has about 2,400 to 3,600. What a menu has is not known: this number needs a real
   log to confirm it. */
enum { HITCHDRAWS = 1000 };
/* The draws of a long frame's line ("... ms: draws=4100 ...", also in the longer lines of older engines), 0: it does not say. */
static long HitchDraws(const char *l, int n)
{
    static const char KEY[] = " draws=";
    for (int i = 0; i + (int)sizeof KEY - 1 < n; i++) if (l[i] == ' ' && !memcmp(l + i, KEY, sizeof KEY - 1)) {
        long v = 0;
        for (i += sizeof KEY - 1; i < n && isdigit((unsigned char)l[i]) && v < 100000000; i++) v = v * 10 + l[i] - '0';
        return v;
    }
    return 0;
}
/* The longest frames of a play log, longest first (of two that are as long, the earlier one), for the issue form: the
   longest in play, or, when none was in play, the longest of all. count[0]: how many long frames were in play, count[1]: how
   many were not. A line over HITCHLINE characters loses its middle: its start has the draws, and its end says what the frame
   was busy with. Returns how many lines. */
enum { NHITCH = 3, HITCHLINE = 150 };
static int LaunchWorstHitches(const char *log, char out[NHITCH][HITCHLINE + 1], int counted[2])
{
    static const char *const LAST[] = { " mostly: ", " largest: " };
    const char *end = log + strlen(log), *at[NHITCH] = { NULL };
    long ms[NHITCH] = { 0 };
    int len[NHITCH] = { 0 }, count = 0, n;
    counted[0] = counted[1] = 0;
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        long t = *l == 'h' ? HitchMs(l, n) : -1;
        if (t < 0) continue;
        int play = HitchDraws(l, n) >= HITCHDRAWS;
        if (!counted[!play]++ && play) count = 0;                        /* the first one in play: what was there is loading */
        if (!play && counted[0]) continue;
        int i = count;
        while (i > 0 && ms[i - 1] < t) i--;
        if (i == NHITCH) continue;
        if (count < NHITCH) count++;
        for (int j = count - 1; j > i; j--) { at[j] = at[j - 1]; len[j] = len[j - 1]; ms[j] = ms[j - 1]; }
        at[i] = l; len[i] = n; ms[i] = t;
    }
    for (int i = 0; i < count; i++) {
        const char *l = at[i];
        int k = 0, head, tail;
        n = len[i];
        while (n > 0 && isspace((unsigned char)l[n - 1])) n--;
        head = tail = n;
        if (n > HITCHLINE) {
            for (int j = 0; j < n; j++) if (l[j] == ' ' && (LogStarts(l + j, n - j, LAST[0]) || LogStarts(l + j, n - j, LAST[1]))) tail = j;
            if (n - tail > 80) tail = n;                                 /* (the engine's own are shorter) */
            for (head = HITCHLINE - 4 - (n - tail); l[head] != ' '; head--) { }     /* whole words ("hitch: frame ..." has some) */
            for (int names = 0; names < 2; names++) {                    /* and no name without its number */
                int j = head - 1, number = 0;
                for (; l[j] != ' '; j--) number |= isdigit((unsigned char)l[j]) || l[j] == ':';
                if (number) break;
                head = j;
            }
        }
        for (int j = 0; j < head; j++) out[i][k++] = (unsigned char)l[j] < ' ' ? ' ' : l[j];
        if (n > HITCHLINE) { memcpy(out[i] + k, " ...", 4); k += 4; }
        for (int j = tail; j < n; j++) out[i][k++] = (unsigned char)l[j] < ' ' ? ' ' : l[j];
        out[i][k] = 0;
    }
    return count;
}

/* ---- The measuring lines of a test version, for the issue form's field "Measurements" and the end of report.txt: MEASURES,
   copied as the engine wrote them. The "gt-" lines are the heaviest 30 seconds of the run. */
enum { MR_WHOLE, MR_DRAWS, MR_CORE, MR_LIMIT, MR_LOST, MR_MARKS, NMR };   /* why 30 seconds are no evidence */
enum { MLINE = 2000 };                                                 /* a longer line is none of the engine's */
typedef struct { const char *l[NML]; int n[NML]; int refused[NMR], none; char cards[96], game[300];                    /* game: see MeasureGame */
    struct { double draws; const char *l[3]; int n[3]; } heavy[2][NMORE]; } Measure;   /* heavy: see MeasureForks */   /* none: no 30 seconds count; cards: 74 with the largest numbers */

static int MeasureNumber(const char *l, int n)   /* the length of "12", "9.4", "12k" or "?" at the start of l, 0: no number */
{
    int i = 0, d;
    if (n && l[0] == '?') return 1;
    while (i < n && isdigit((unsigned char)l[i])) i++;
    if (!i) return 0;
    if (i < n && l[i] == '.') {
        for (d = ++i; i < n && isdigit((unsigned char)l[i]); i++) { }
        if (i == d) return 0;
    }
    return i < n && l[i] == 'k' ? i + 1 : i;
}
/* Behind `start` there is nothing but "name=number", "name=number/number" and "|", and the last name is `last`: the whole
   line is there, and nothing of another line stands in it. */
static int MeasurePairs(const char *l, int n, const char *start, const char *last)
{
    int i = (int)strlen(start) + 1, name = 0, len = 0, d;
    if (n < i || l[i - 1] != ' ') return 0;                              /* (that it starts with `start` is known) */
    for (; i < n; i++) {
        if (l[i] == '|') i++;
        else {
            for (name = i; i < n && (isalpha((unsigned char)l[i]) || l[i] == '-'); i++) { }
            len = i - name;
            if (!len || i >= n || l[i] != '=') return 0;
            if (!(d = MeasureNumber(l + i + 1, n - i - 1))) return 0;
            i += 1 + d;
            if (i < n && l[i] == '/') { if (!(d = MeasureNumber(l + i + 1, n - i - 1))) return 0; i += 1 + d; }
        }
        if (i < n && l[i] != ' ') return 0;
    }
    return len == (int)strlen(last) && !memcmp(l + name, last, (size_t)len);
}
/* The first number behind " name=", -1: there is none, or it is "?". */
static double MeasureValue(const char *l, int n, const char *name)
{
    int k = (int)strlen(name);
    for (int i = 0; i + k + 2 < n; i++) if (l[i] == ' ' && l[i + k + 1] == '=' && !memcmp(l + i + 1, name, (size_t)k)) {
        double v = 0, digit = 1;
        for (i += k + 2; i < n && isdigit((unsigned char)l[i]); i++) if (v < 1e9) v = v * 10 + (l[i] - '0');   /* no number of the engine's has more, and MeasureGame has room for ten letters each */
        if (l[i - 1] == '=') return -1;
        if (i < n && l[i] == '.') for (i++; i < n && isdigit((unsigned char)l[i]); i++) v += (l[i] - '0') * (digit /= 10);
        return v;
    }
    return -1;
}
/* A line in words and numbers has only letters that such lines have: no \, no quotes, no "C:/" (< and >: "<user>", see Redact). What a player wrote behind
   KYTY_WIN_POWER= in launcher-env.txt comes back in the "windows-sched:" line; such a line stays out. */
static int MeasurePlain(const char *l, int n)
{
    for (int i = 0; i < n; i++) if (!isalnum((unsigned char)l[i]) && (!l[i] || !strchr(" .,:;=|/()+-~?<>", l[i]))) return 0;
    for (int i = 0; i + 1 < n; i++) if (l[i] == ':' && l[i + 1] == '/') return 0;
    return n <= MLINE;
}
static int MeasurePercent(const char *l, int n)   /* the same, with "KYTY_DRAW_TEMPLATE", and with "%" behind a number and a blank, a bracket or nothing behind it */
{
    char t[MLINE + 1];
    if (n > MLINE) return 0;
    for (int i = 0; i < n; i++) t[i] = l[i] == '_' || (l[i] == '%' && i && isdigit((unsigned char)l[i - 1]) && (i + 1 == n || l[i + 1] == ' ' || l[i + 1] == ')')) ? '.' : l[i];
    return MeasurePlain(t, n);
}
/* Which 30 seconds count as evidence (ufc6/lab/tools/gtdecide.py, refusal() and contradiction(), has the same rules but MR_LOST; forkwhat.py has that one): -1, or
   the first MR_ that speaks against them. A line that this run never has is not missed: older engines do not write it
   (has[]; MeasureFind sets it, too, when the log ends inside the write).
   *marks: the two lines contradict each other, then the marks in the engine are wrong. */
static int MeasureRefused(const char *const l[NML], const int n[NML], const int has[NML], int *marks)
{
    static const char *const SHARES[6] = { "range", "miss", "make", "slow", "written", "vi" }, *const COUNTS[5] = { "map", "dead", "back", "both", "new" };
    static const char *const NEED[5] = { "draws", "wait", "idle", "card", "cap" };
    double w[5], cpu = MeasureValue(l[MW_WHERE], n[MW_WHERE], "cpu"), all, sum = 0, misses = 0, miss = 0;
    for (int i = 0; i < 5; i++) if ((w[i] = MeasureValue(l[MW_WHERE], n[MW_WHERE], NEED[i])) < 0) return MR_WHOLE;
    if ((has[MW_CACHE] && !l[MW_CACHE]) || (has[MW_BUFFERS] && !l[MW_BUFFERS])) return MR_WHOLE;
    if (l[MW_BUFFERS]) {
        if ((all = MeasureValue(l[MW_BUFFERS], n[MW_BUFFERS], "all")) < 0) return MR_WHOLE;
        for (int i = 0; i < 6; i++) { double v = MeasureValue(l[MW_BUFFERS], n[MW_BUFFERS], SHARES[i]); if (v < 0) return MR_WHOLE; sum += v; if (i == 1) miss = v; }
        for (int i = 0; i < 5; i++) { double v = MeasureValue(l[MW_BUFFERS], n[MW_BUFFERS], COUNTS[i]); if (v < 0) return MR_WHOLE; misses += v; }
        if (l[MW_CACHE]) {
            double same = MeasureValue(l[MW_CACHE], n[MW_CACHE], "buffers");
            if (same < 0) return MR_WHOLE;
            if (all - same > 0.1001 || same - all > 0.1001) *marks = 1;
        }
        if (sum > all + 0.3501 || (misses == 0 && miss > 0.5)) *marks = 1;
    }
    if (w[0] < 1500) return MR_DRAWS;                                    /* a menu */
    if (l[MW_FORK] && MeasureValue(l[MW_FORK], n[MW_FORK], "off") > 0) return MR_LOST;      /* the draw workers were given up, in these 30 seconds or before: this is neither a game with them nor one without */
    if (cpu >= 0 && cpu < 0.85 * (100 - w[1])) return MR_CORE;            /* the thread had no core for much of its work */
    return w[2] + w[3] + w[4] >= 20 ? MR_LIMIT : -1;                     /* something else was slower than this thread */
}
/* The whole game in one line, from all its 30 seconds and not only the heaviest: b holds the numbers of each, the fights in front. */
enum { MG_FPS, MG_LOW, MG_CPU, MG_DRAWS, NMG, MBLOCKS = 1000, MFIGHT = 1000 };        /* MFIGHT: draws a frame that make a fight, as TRY_FIGHT_DRAWS (tries.inc) and the engine's FightDraws (gtTime.h). MBLOCKS: more than 8 hours */
typedef struct { double v[NMG][MBLOCKS]; } MeasureBlocks;
static int MeasureOrder(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static double MeasureMiddle(double *v, int n)                             /* sorts the known ones and gives the one in the middle, -1: none is known */
{
    int k = 0;
    for (int i = 0; i < n; i++) if (v[i] >= 0) v[k++] = v[i];
    qsort(v, (size_t)k, sizeof *v, MeasureOrder);
    return !k ? -1 : k & 1 ? v[k / 2] : (v[k / 2 - 1] + v[k / 2]) / 2;
}
/* n: how many 30 seconds, fights: so many of them are fights. total: the 1% low of all fights, by the last "gt-time:" line, -1: not known. */
static void MeasureGame(MeasureBlocks *b, int n, int fights, double total, char out[300])
{
    const int of = fights ? fights : n;
    double low, cpu, draws, slow = -1, fast = -1; int k;
    out[0] = 0;
    if (!n) return;
    for (int i = 0; i < of; i++) { const double f = b->v[MG_FPS][i]; if (f >= 0 && (slow < 0 || f < slow)) slow = f; if (f > fast) fast = f; }
    k = fights ? sprintf(out, "launcher: whole game: %d of %d windows of 30 seconds are fights", fights, n) : sprintf(out, "launcher: whole game: no fight in %d windows of 30 seconds", n);
    if (fast >= 0) k += sprintf(out + k, " | FPS median %.0f, lowest %.0f, highest %.0f", MeasureMiddle(b->v[MG_FPS], of), slow, fast);
    if ((low = MeasureMiddle(b->v[MG_LOW], of)) >= 0) k += sprintf(out + k, " | 1%% low %.1f ms median", low);
    if (fights && low >= 0 && total >= 0) k += sprintf(out + k, ", %.1f ms all fights", total);
    if ((cpu = MeasureMiddle(b->v[MG_CPU], of)) >= 0) k += sprintf(out + k, " | main graphics thread %.0f%%", cpu);
    if ((draws = MeasureMiddle(b->v[MG_DRAWS], of)) >= 0) sprintf(out + k, " | %.0f draws a frame", draws);
}
/* Finds the lines in a play log of `size` bytes. They point into the log and into m. Returns how many there are, without those from MW_EXTRA on. */
static int MeasureFind(const char *log, size_t size, Measure *m)
{
    const char *end = log + size, *fork[NML] = { NULL };
    double heaviest[2] = { -1, -1 };                                     /* [1]: of those that count */
    Measure best[2]; MeasureBlocks *blocks = (MeasureBlocks *)malloc(sizeof *blocks); int windows = 0, fights = 0; double total = -1;
    int has[NML] = { 0 }, n, forkN[NML] = { 0 }, tight = 0, failed = 0, cards = 0, marks = 0, lines = 0;
    ZeroMemory(m, sizeof *m); ZeroMemory(best, sizeof best);
    while (end > log && end[-1] != '\n') end--;                          /* a last line without its line break is not finished */
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        if (*l == 'g') for (int i = 0; i < NML; i++) if (MEASURES[i].kind == MK_WINDOW) has[i] |= LogStarts(l, n, MEASURES[i].start);
    }
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        while (n > 0 && isspace((unsigned char)l[n - 1])) n--;
        if (!n) continue;
        if (LogStarts(l, n, "gt-where: first=")) {
            const char *part[NML] = { l }, *q = next, *after; int len[NML] = { n }, need[NML], k, why, ended = 0;
            if (n > MLINE || !MeasurePairs(l, n, MEASURES[MW_WHERE].start, MEASURES[MW_WHERE].last)) { m->refused[MR_WHOLE]++; continue; }
            while (q < end) {                                            /* the lines that came in the same write */
                int i = 1;
                after = LogNextLine(q, end, &k);
                while (k > 0 && isspace((unsigned char)q[k - 1])) k--;
                while (i < NML && (MEASURES[i].kind != MK_WINDOW || !LogStarts(q, k, MEASURES[i].start))) i++;
                if (k && (i < NML ? part[i] != NULL : !LogStarts(q, k, "gt-") || LogStarts(q, k, MEASURES[MW_WHERE].start))) break;   /* another "gt-" line: a newer engine's */
                if (i < NML && k <= MLINE && (MEASURES[i].last ? MeasurePairs(q, k, MEASURES[i].start, MEASURES[i].last) : MeasurePlain(q, k))) { part[i] = q; len[i] = k; ended = i >= MW_NEED; }
                q = after;
            }
            memcpy(need, has, sizeof need);
            if (q >= end && !ended) need[MW_CACHE] = need[MW_BUFFERS] = 1;   /* the log ends here, perhaps in the middle of the write */
            why = MeasureRefused(part, len, need, &marks);
            if (why >= 0) m->refused[why]++;
            if (blocks && windows < MBLOCKS) {
                double v[NMG]; const char *const time = part[MW_TIME], *const bar = time ? (const char *)memchr(time, '|', (size_t)len[MW_TIME]) : NULL;
                const int here = bar ? (int)(bar - time) : 0;                                                                 /* in front of the bar: these 30 seconds. Behind it: all fights so far */
                v[MG_DRAWS] = MeasureValue(l, n, "draws"); v[MG_CPU] = MeasureValue(l, n, "cpu"); v[MG_LOW] = bar ? MeasureValue(time, here, "p99") : -1;
                if (!bar || (v[MG_FPS] = MeasureValue(time, here, "fps")) < 0) v[MG_FPS] = MeasureValue(l, n, "fps");
                if (bar) total = MeasureValue(bar, len[MW_TIME] - here, "p99");
                const int fight = v[MG_DRAWS] >= MFIGHT, at = fight ? fights : windows;
                for (int x = 0; x < NMG; x++) { if (fight) blocks->v[x][windows] = blocks->v[x][at]; blocks->v[x][at] = v[x]; }
                windows++; fights += fight;
            }
            for (int b = 0; b < (why < 0 ? 2 : 1); b++) {
                double draws = MeasureValue(l, n, "draws");
                if (part[MW_FORK] && part[MW_FORK + 1]) {                 /* the heaviest with these two lines, the first of equals in front */
                    int at = NMORE;
                    while (at > 0 && (!m->heavy[b][at - 1].l[0] || draws > m->heavy[b][at - 1].draws)) at--;
                    if (at < NMORE) {
                        memmove(&m->heavy[b][at + 1], &m->heavy[b][at], (size_t)(NMORE - 1 - at) * sizeof m->heavy[b][0]);
                        m->heavy[b][at].draws = draws;
                        for (int i = 0; i < 3; i++) { const int row = i ? MW_FORK + i - 1 : MW_WHERE; m->heavy[b][at].l[i] = part[row]; m->heavy[b][at].n[i] = len[row]; }
                    }
                }
                if (draws <= heaviest[b]) continue;
                heaviest[b] = draws;
                for (int i = 0; i < NML; i++) if (MEASURES[i].kind == MK_WINDOW) { best[b].l[i] = part[i]; best[b].n[i] = len[i]; }
                else if (MEASURES[i].kind == MK_BEFORE) { best[b].l[i] = fork[i]; best[b].n[i] = forkN[i]; }
            }
            continue;
        }
        tight += LogStarts(l, n, "card-memory: tight ");
        failed += LogStarts(l, n, "card-memory: failed ");
        cards |= LogStarts(l, n, "card-memory: now at ") && MeasurePlain(l, n);
        for (int i = 0; i < NML; i++) {
            const int kind = MEASURES[i].kind, tail = kind == MK_BEFORE ? (int)strlen(MEASURES[i].last) : 0;
            if ((kind != MK_NEWEST && kind != MK_BEFORE && kind != MK_PERCENT && kind != MK_THREE) || !LogStarts(l, n, MEASURES[i].start) || n < tail || !(kind == MK_PERCENT || kind == MK_THREE ? MeasurePercent(l, n) : MeasurePlain(l, n))) continue;
            if (kind == MK_THREE) {
                for (int x = 0; x < 2; x++) { m->l[i + x] = m->l[i + x + 1]; m->n[i + x] = m->n[i + x + 1]; }
                m->l[i + 2] = l; m->n[i + 2] = n;
            }
            else if (kind != MK_BEFORE) { m->l[i] = l; m->n[i] = n; }
            else if (!memcmp(l + n - tail, MEASURES[i].last, (size_t)tail)) { fork[i] = l; forkN[i] = n; }
        }
    }
    m->refused[MR_MARKS] = marks;                                        /* wrong marks make the whole log worthless */
    m->none = heaviest[0] >= 0 && (heaviest[1] < 0 || marks);
    for (int i = 0; i < NML; i++) {
        const Measure *b = &best[!m->none];
        const int kind = MEASURES[i].kind;
        if (kind == MK_BEFORE && heaviest[0] < 0) { m->l[i] = fork[i]; m->n[i] = forkN[i]; }
        else if (kind == MK_WINDOW || kind == MK_BEFORE) { m->l[i] = b->l[i]; m->n[i] = b->n[i]; }
        else if (kind == MK_COUNT) {
            if (!tight && !failed && !cards) continue;
            m->n[i] = sprintf(m->cards, "%s lines in this run: %d tight, %d failed", MEASURES[i].start, tight, failed);
            m->l[i] = m->cards;
        }
    }
    if (blocks) MeasureGame(blocks, windows, fights, total, m->game);
    free(blocks);
    for (int i = 0; i < MW_EXTRA; i++) lines += m->l[i] != NULL;         /* the extra rows alone are no reason for a field */
    return lines;
}
/* The text of the form: the first `most` kinds of line, and which ones are left out (names = 0: only how many). The launcher's
   own lines start with "launcher: ". */
enum { MTEXT = NML * (MLINE + 1) + 600 };
/* With all kinds of line (report.txt, the report that goes by itself) the text begins with the whole game (MeasureGame), and the lines
   have an order of their own. A report that goes by itself keeps the start of this text when the form finds the report too large (4,000 letters, or 1,500
   when the log has nothing left to give): first what every report is read for, how fast the game was and what the limit is; then the draw workers; then the
   short lines; then the four about one whole frame, of which a few reports are enough; then the two long ones. x: the place in the text; gives the row. */
static int MeasureRow(int x, int most)
{
    static const unsigned char ORDER[] = { MW_WHERE, MW_TIME, MW_TIME + 1, MW_CACHE, MW_BUFFERS, MW_FORK, MW_FORK + 1, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, MW_PAD, MW_PAD + 1, MW_CORE,
                                           MW_FRAME, MW_FRAME + 1, MW_FRAME + 2, MW_FRAME + 3, MW_DRAWS, MW_RUNS };
    typedef char all_rows[sizeof ORDER == NML ? 1 : -1];
    (void)sizeof(all_rows);
    return most < NML ? x : ORDER[x];
}
static int MeasureText(const Measure *m, int most, int names, char out[MTEXT])
{
    static const char *const WHY[NMR] = { "not whole", "few draws", "no core", "not the limit", "workers lost", "" };
    int k = most == NML && m->game[0] ? sprintf(out, "%s\n", m->game) : 0, left = 0;
    if (m->none && most > MW_WHERE) {
        k += sprintf(out + k, "launcher: no 30 seconds of this run count as evidence (");
        if (m->refused[MR_MARKS]) k += sprintf(out + k, "the marks contradict each other");
        else for (int i = 0, any = 0; i < MR_MARKS; i++) if (m->refused[i]) k += sprintf(out + k, "%s%d %s", any++ ? ", " : "", m->refused[i], WHY[i]);
        k += sprintf(out + k, "), these are the heaviest\n");
    }
    for (int x = 0, i; x < most; x++) if (m->l[i = MeasureRow(x, most)]) { memcpy(out + k, m->l[i], (size_t)m->n[i]); k += m->n[i]; out[k++] = '\n'; }
    for (int i = most; i < MW_EXTRA; i++) if (m->l[i] && ++left && names) k += sprintf(out + k, "%s%s", left > 1 ? ", " : "launcher: no room here for ", MEASURES[i].name);
    if (left) k += names ? sprintf(out + k, " (see report.txt)") : sprintf(out + k, "launcher: %d more in report.txt", left);
    else if (k) k--;
    out[k] = 0;
    return k;
}

/* For the report that goes by itself: "gt-where:", "gt-fork:" and "gt-fork2:" of the heaviest 30 seconds that MeasureText does not have (it has the
   heaviest one whole), so that a game shows three of them. The heaviest first, whole windows only, at most `room` bytes: the lightest gives way first. The
   same choice as for the one: if there are 30 seconds that count, only those. */
enum { MFORKS = NMORE * 3 * (MLINE + 1) + 1 };
static int MeasureForks(const Measure *m, int room, char out[MFORKS])
{
    int k = 0;
    for (int i = 0; i < NMORE; i++) {
        int all = 0;
        if (!m->heavy[!m->none][i].l[0]) break;
        if (m->heavy[!m->none][i].l[0] == m->l[MW_WHERE]) continue;
        for (int x = 0; x < 3; x++) all += m->heavy[!m->none][i].n[x] + 1;
        if (k + all > room) break;
        for (int x = 0; x < 3; x++) { memcpy(out + k, m->heavy[!m->none][i].l[x], (size_t)m->heavy[!m->none][i].n[x]); k += m->heavy[!m->none][i].n[x]; out[k++] = '\n'; }
    }
    out[k] = 0;
    return k;
}

/* The engine gave up on its draw workers in this game (drawForker.cpp, GiveUp): its line says so, or, when that one is not in the part of the log that was read,
   a "gt-fork:" line behind it (off=1). */
static const char LOST_LINE[] = "fork-draws: the second drawing thread does not come back";
static int WorkersLost(const char *log, size_t size)
{
    const char *end = log + size; int n;
    while (end > log && end[-1] != '\n') end--;                          /* a last line without its line break is not finished */
    for (const char *l = log, *next; l < end; l = next) {
        next = LogNextLine(l, end, &n);
        if (LogStarts(l, n, LOST_LINE) || (LogStarts(l, n, "gt-fork: ") && MeasureValue(l, n, "off") > 0)) return 1;
    }
    return 0;
}

void LaunchLogSkipped(const char *log, char *out, int cap)
{
    static const char KEY[] = "Game cheat skipped: ";
    int k = 0; out[0] = 0;
    for (const char *p = log; (p = strstr(p, KEY)) != NULL; ) {
        char name[80]; int n = 0;
        for (p += sizeof KEY - 1; *p && *p != '(' && *p != ':' && *p != '\r' && *p != '\n' && n < 79; p++) name[n++] = *p;
        while (n && name[n - 1] == ' ') n--;
        {   int d = n; while (d && isdigit((unsigned char)name[d - 1])) d--;               /* "No crowd 1" to "4" are one patch, "Pace v3" is a name */
            if (d && d < n && name[d - 1] == ' ') { n = d; while (n && name[n - 1] == ' ') n--; } }
        name[n] = 0;
        if (!n || strstr(out, name)) continue;
        if (k + n + 3 > cap) break;
        k += sprintf(out + k, "%s%s", k ? ", " : "", name);
    }
}

const wchar_t *LaunchVerTest(const wchar_t *v) { return wcsstr(v, L"-test"); }

/* v1.3.5.1 has a 4th number (the 1.3.5 hotfix). The 5th tells a tester version (1, 2, ...) from the release it leads to,
   which is newer: before, players of "v1.3.5-test3" were never offered v1.3.5. "-AMD" is no version. */
static void VerNums(const wchar_t *v, int out[5])
{
    const wchar_t *test = LaunchVerTest(v);
    ZeroMemory(out, 5 * sizeof *out);
    out[4] = test ? _wtoi(test + 5) : INT_MAX;                       /* "-testing1" (old AMD builds) reads as 0 */
    if (*v == L'v' || *v == L'V') v++;
    for (int i = 0; i < 4 && *v; i++) {
        out[i] = _wtoi(v);
        while (*v >= L'0' && *v <= L'9') v++;
        if (*v != L'.') break;
        v++;
    }
}

int LaunchVerNewer(const wchar_t *a, const wchar_t *b)
{
    int x[5], y[5]; VerNums(a, x); VerNums(b, y);
    for (int i = 0; i < 5; i++) if (x[i] != y[i]) return x[i] > y[i];
    return 0;
}

/* The log ends inside a step that belongs to NVIDIA or AMD: DLSS, FSR or frame generation starting (report #41). The
   engine says when each begins and how it went, and it says so when a crash there left Windows stuck. */
enum { DIED_NO, DIED_DLSS, DIED_FSR, DIED_FG, DIED_STREAMLINE };
static int DiedStarting(const char *log)
{
    static const struct { int what; const char *start, *good, *bad; } STEP[] = {
        { DIED_DLSS, "DLSS: asking the video driver", "DLSS: graphics device ready", "vkCreateDevice failed" },
        { DIED_DLSS, "DLSS: starting NVIDIA's DLSS", "DLSS: on, ", "WARNING: DLSS: " },
        { DIED_DLSS, "DLSS: creating ", "DLSS: feature ", "WARNING: DLSS: " },
        { DIED_FSR, "FSR: starting AMD's FSR", "FSR: on, ", "FSR: not loaded" },
        { DIED_FSR, "FSR: creating ", "FSR: context ", "WARNING: FSR: " },
        { DIED_FG, "FG: starting AMD's", "FG: ready", "FG: not loaded" },
        { DIED_FG, "FG: making AMD's", "FG: on, ", "FG: not loaded" },
        { DIED_FG, "FG: creating ", "FG: context ", "WARNING: FG: " },
        { DIED_STREAMLINE, "Streamline: starting", "Streamline: Result", "not loaded: slInit failed" } };
    static const struct { int what; const char *line; } STUCK[] = {
        { DIED_DLSS, "WARNING: DLSS: NVIDIA's DLSS crashed" }, { DIED_DLSS, "WARNING: the video driver crashed" },
        { DIED_FSR, "WARNING: FSR: AMD's code crashed" }, { DIED_FG, "WARNING: FG: AMD's code crashed" } };
    for (int i = 0; i < (int)(sizeof STEP / sizeof STEP[0]); i++) {
        const char *last = NULL;
        for (const char *p = log; (p = strstr(p, STEP[i].start)) != NULL; p++) last = p;
        if (last && !strstr(last, STEP[i].good) && !strstr(last, STEP[i].bad)) return STEP[i].what;
    }
    if (strstr(log, "Windows cannot load files or start threads"))
        for (int i = 0; i < (int)(sizeof STUCK / sizeof STUCK[0]); i++) if (strstr(log, STUCK[i].line)) return STUCK[i].what;
    return DIED_NO;
}

/* Windows' codes for "a DLL of this program is missing, damaged, blocked or the wrong kind". The engine needs the files
   beside it (the overlay's version.dll and winmm.dll among them), and antivirus programs are known to take such files.
   0xCFFFFFFF: Windows' code for a program that was closed because its window did not answer any more. Who closed it is not in the code. */
void LaunchExitReason(unsigned long code, wchar_t *out, int cap)
{
    out[0] = 0;
    if (code == 0xC0000135ul || code == 0xC0000139ul || code == 0xC000007Bul || code == 0xC0000142ul || code == 0xC000012Ful)
        _snwprintf(out, cap, Tr(L"Windows could not load one of the game's files, so it never started. An antivirus may have removed or "
                   L"blocked one (version.dll, winmm.dll). Extract the zip again into a new folder and allow that folder in your antivirus."));
    else if (code == 0xCFFFFFFFul)
        _snwprintf(out, cap, Tr(L"The game's window stopped answering, so it was closed. If this was the first start after an update, wait longer "
                   L"next time: the shaders are rebuilt then."));
    out[cap - 1] = 0;
}

/* The causes players can do something about. Only the engine's last error counts: a warning far up in a long log is not
   why the game ended. */
int LaunchCrashReason(const char *log, wchar_t *out, int cap)
{
    const int mode = LaunchUpscalerMode(log);
    return CrashReason(log, mode == LUP_BASE ? ASKED_BASE : mode == LUP_KEPT ? ASKED_KEPT : ASKED_NOT, out, cap);
}

static int CrashReason(const char *log, int up, wchar_t *out, int cap)
{
    const char *end = log + strlen(log), *from = end - log > 16384 ? end - 16384 : log;
    for (const char *p = from; (p = strstr(p, "--- Error ---")) != NULL; p++) from = p;
    const char *no = strstr(from, "Could not find suitable device:");
    const char *pkt = NULL;
    int died, hint = LHINT_SAID;   /* every cause below says itself what to do, but for the three that set another hint */
    out[0] = 0;
    for (const char *p = end - log > 16384 ? end - 16384 : log; (p = strstr(p, "draw-packet: ")) != NULL; p++) pkt = p;
    if (no) {                                                        /* one line per card: "name: what it lacks; what else" */
        char lacks[96]; wchar_t wide[96]; int n = 0;
        for (no = strchr(no, ':') + 1; *no && isspace((unsigned char)*no); no++) { }
        for (; *no && *no != ';' && *no != '\r' && *no != '\n' && n < 95; no++) lacks[n++] = *no;
        lacks[n] = 0;
        _snwprintf(wide, 96, L"%S", lacks); wide[95] = 0;
        _snwprintf(out, cap, Tr(L"This graphics card cannot run the game (%s). Update its driver first. If that does not help, "
                   L"the game needs a newer card."), n ? wide : Tr(L"it lacks something the game needs"));
    } else if (strstr(from, "Could not load Vulkan") || strstr(from, "Unable to find a compatible Vulkan Driver") ||
               strstr(from, "but loader supports only") || strstr(from, "Could not query Vulkan loader")) {
        _snwprintf(out, cap, Tr(L"Windows has no working Vulkan driver. Install the newest driver of your graphics card, then restart Windows."));
    } else if (strstr(from, "failed to create buffer in the PC's memory: ErrorOutOf")) {   /* the driver says "device" for that, too */
        _snwprintf(out, cap, Tr(L"The PC's memory was full. Close other programs and browsers, then start the game again."));
    } else if (strstr(from, "failed to create buffer: ErrorOutOf")) {          /* the engine cannot tell which of the two */
        _snwprintf(out, cap, Tr(L"The memory was full. Close other games and browsers, or choose a lower quality or resolution."));
        hint = LHINT_VRAM;
    } else if (strstr(from, "ErrorOutOfDeviceMemory") || strstr(from, "ErrorOutOfHostMemory")) {
        _snwprintf(out, cap, Tr(L"The graphics card's memory was full. Choose a lower quality or resolution, and close other games and browsers."));
        hint = LHINT_VRAM;
    } else if (strstr(from, "ErrorDeviceLost")) {
        _snwprintf(out, cap, Tr(L"The graphics driver stopped answering. Update the driver and undo any overclock. If it keeps happening, please report it."));
        hint = LHINT_DRIVER;
    } else if (strstr(log, "Archive does not contain eboot.bin")) {
        _snwprintf(out, cap, Tr(L"This .zar file has no eboot.bin at its top. Pack the game's own folder (the one with eboot.bin), "
                   L"not a folder around it, or choose the game folder instead."));
    } else if (strstr(from, "Failed to apply game cheat") || strstr(from, "Failed to apply pending game cheat")) {
        _snwprintf(out, cap, Tr(L"A cheat or patch does not fit your game version. Turn the cheats off and start again."));
    } else if (((died = DiedStarting(log)) == DIED_DLSS || died == DIED_FSR) && up == ASKED_BASE) {
        _snwprintf(out, cap, Tr(L"The game closed while %s started. Turn Upscaler without PS5 Pro mode off under Settings > Graphics. "
                   L"If it closes again, choose %s under Upscaling. Please report it with the log."),
                   died == DIED_DLSS ? Tr(L"NVIDIA's DLSS") : Tr(L"AMD's FSR"), died == DIED_DLSS ? Tr(L"FSR or Off") : Tr(L"Off"));
    } else if ((died == DIED_DLSS || died == DIED_FSR) && up == ASKED_KEPT) {   /* the picker's names while the option is on */
        _snwprintf(out, cap, Tr(L"The game closed while %s started. Choose %s under Settings > Graphics > Upscaling. Please report it with the log."),
                   died == DIED_DLSS ? Tr(L"NVIDIA's DLSS") : Tr(L"AMD's FSR"), died == DIED_DLSS ? Tr(L"FSR or Off") : Tr(L"Off"));
    } else if (died == DIED_DLSS) {
        _snwprintf(out, cap, Tr(L"The game closed while NVIDIA's DLSS started. Choose PS5 Pro + FSR or Off under Settings > Graphics. "
                   L"Please report it with the log."));
    } else if (died == DIED_FSR) {
        _snwprintf(out, cap, Tr(L"The game closed while AMD's FSR started. Turn PS5 Pro mode off under Settings > Graphics. "
                   L"Please report it with the log."));
    } else if (died == DIED_FG) {
        _snwprintf(out, cap, Tr(L"The game closed while frame generation started. Turn Frame generation off under Settings > Graphics. "
                   L"Please report it with the log."));
    } else if (died == DIED_STREAMLINE) {
        _snwprintf(out, cap, Tr(L"The game closed while NVIDIA's Streamline started. Turn Frame generation off under "
                   L"Settings > Graphics (and take KYTY_REFLEX=1 out of launcher-env.txt if you added it). Please report it with the log."));
    } else if (strstr(log, "fork-draws: the ") && strstr(log, " does not come back")) {   /* in play or at the end */
        _snwprintf(out, cap, Tr(L"Multi-thread rendering got stuck. Please report it with the log, and turn Multi-thread rendering off "
                   L"under Settings until then."));
    } else if (pkt) {   /* the engine's line in front of a draw command it then stops on (pm4Handlers.cpp) */
        const char *eol = strchr(pkt, '\n'), *second = strstr(pkt, "thread=second");
        if (second && (!eol || second < eol))
            _snwprintf(out, cap, Tr(L"Multi-thread rendering read a draw command that the game had already replaced. Turn Multi-thread "
                       L"rendering off under Settings > Graphics, and please report it with the log."));
        else
            _snwprintf(out, cap, Tr(L"The game used a draw command in a way this engine does not know yet. No setting changes that: "
                       L"please report it with the log."));
    } else hint = LHINT_LADDER;
    out[cap - 1] = 0;
    return hint;
}

unsigned LaunchRiskBits(const int *v)
{
    unsigned b = 0;
    if (LaunchBaseUpscale(v)) b |= LRISK_BASEUP;
    if (v[LO_MULTITHREAD]) b |= LRISK_MT;
    if (v[LO_PRO] && v[LO_FG]) b |= LRISK_FG;
    if (v[LO_PRO] == 1) b |= LRISK_DLSS;
    if (v[LO_PRO] == 2) b |= LRISK_FSR;
    if (v[LO_LOWLAT]) b |= LRISK_LOWLAT;
    if (v[LO_ONLINE]) b |= LRISK_ONLINE;
    if (v[LO_FASTCOPY]) b |= LRISK_FASTCOPY;
    if (v[LO_FASTPOLL]) b |= LRISK_FASTPOLL;
    if (v[LO_HDR]) b |= LRISK_HDR;
    return b;
}

/* In the order to try them: what has ended the most games in the reports comes first (Multi-thread rendering: #50 and
   the test 1 freezes; frame generation and DLSS: #40, #41), then the newer extras. Every one is off by default but
   Multi-thread rendering. The upscaler without PS5 Pro mode stands before all of them (only the gear cheat comes first):
   its only fight so far ended with the graphics card lost, and turning it off gives back PS5 Pro mode, which players have
   used all along. */
static const struct { unsigned bit; const wchar_t *off, *isOff; } RISK_STEPS[] = {   /*tr*/
    { LRISK_BASEUP,   L"turn Upscaler without PS5 Pro mode off (Settings > Graphics)",   L"Upscaler without PS5 Pro mode is off now" },
    { LRISK_MT,       L"turn Multi-thread rendering off (Settings > Graphics)",          L"Multi-thread rendering is off now" },
    { LRISK_FG,       L"turn Frame generation off (Settings > Graphics)",                L"Frame generation is off now" },
    { LRISK_DLSS,     L"choose PS5 Pro + FSR in place of DLSS (Settings > Graphics)",    L"DLSS is off now" },
    { LRISK_FSR,      L"turn Upscaling / PS5 Pro mode off (Settings > Graphics)",        L"FSR is off now" },
    { LRISK_LOWLAT,   L"turn Low latency off (Settings > Graphics)",                     L"Low latency is off now" },
    { LRISK_ONLINE,   L"turn Online mode (Parsectagon) off (Settings > Game)",           L"Online mode is off now" },
    { LRISK_FASTCOPY, L"turn Faster screen copy off (Settings > Graphics)",              L"Faster screen copy is off now" },
    { LRISK_FASTPOLL, L"turn Faster controller reading off (Settings > Controls)",       L"Faster controller reading is off now" },
    { LRISK_HDR,      L"turn HDR10 output off (Settings > Display)",                     L"HDR10 output is off now" },
};
#define RISK_STEP_FG 2   /* its place in the list */
#define N_RISK_STEPS ((int)(sizeof RISK_STEPS / sizeof RISK_STEPS[0]))

void LaunchCrashAdvice(const LaunchSession *s, unsigned now, wchar_t *out, int cap)
{
    out[0] = 0;
    if (s->tryOff) {                                                     /* before every setting of the player's: this one he did not switch on himself, and it is off already */
        lstrcpynW(out, Tr(L"Something went wrong in your last game, and a speed-up that we are still testing was on in it. The speed-up is off on this PC now: play again before you change a setting."), cap);
        return;
    }
    if (!s->exitKnown || !s->exitCode || s->selfExit || s->hint == LHINT_SAID) return;
    /* a run an older launcher started: go by the settings as they are */
    unsigned ran = s->ran & LRISK_SAVED ? s->ran : now;
    if (s->hint == LHINT_VRAM) {
        _snwprintf(out, cap, Tr(L"Settings that free memory: %sa lower Output resolution (Settings > Display)%s."),
                   ran & LRISK_FG ? Tr(L"Frame generation off, ") : L"",
                   ran & (LRISK_DLSS | LRISK_FSR) ? Tr(L", an Upscaler quality further right") : Tr(L", a lower Render resolution"));
        out[cap - 1] = 0;
        return;
    }
    /* Before every setting. A tester on game 01.005 (RTX 4090, test 4, #52): the game closed when he changed menu tabs,
       after fights and on loading screens for as long as this cheat was on, and not once in the hour after he turned it
       off. The launcher had named Multi-thread rendering. Turning a cheat off costs no FPS, so it is the cheapest try. */
    if (now & LRISK_GEAR) {
        _snwprintf(out, cap, Tr(L"Try this: turn the cheat \"%s\" off (Cheats page), then play again. "
                   L"If it still crashes, the launcher names the next thing to try."), Tr(LAUNCH_GEAR_CHEAT_NAME));
        out[cap - 1] = 0;
        return;
    }
    int pick = -1;
    /* the driver stopped answering: frame generation hands frames to the driver itself, so that one first */
    if (s->hint == LHINT_DRIVER && (ran & LRISK_FG) && !(ran & LRISK_BASEUP)) pick = RISK_STEP_FG;
    for (int i = 0; i < N_RISK_STEPS && pick < 0; i++) if (ran & RISK_STEPS[i].bit) pick = i;
    if (pick >= 0 && !(now & RISK_STEPS[pick].bit))
        _snwprintf(out, cap, Tr(L"%s. Play again: if the crash is gone, that was the cause."), Tr(RISK_STEPS[pick].isOff));
    else if (pick >= 0)
        _snwprintf(out, cap, Tr(L"Try this: %s, then play again. If it still crashes, the launcher names the next thing to try."),
                   RISK_STEPS[pick].bit == LRISK_DLSS && now & LRISK_BASEUP ? Tr(L"choose FSR in place of DLSS (Settings > Graphics)") : Tr(RISK_STEPS[pick].off));
    else if (now & LRISK_CHEATS)
        _snwprintf(out, cap, Tr(L"Try this: turn the cheats off, then play again."));
    else
        _snwprintf(out, cap, Tr(L"None of the settings known to cause crashes was on, so there is nothing to turn off. The report is what helps here."));
    out[cap - 1] = 0;
}

void LaunchSelfExitText(int infoMissing, wchar_t *out, int cap)
{
    if (infoMissing)
        _snwprintf(out, cap, Tr(L"The game closed by itself. Its folder has no sce_sys\\param.json, so this copy of the game is probably "
                   L"not complete. Choose the folder with the complete game under Settings > Advanced."));
    else
        _snwprintf(out, cap, Tr(L"The game closed by itself, and the engine saw no error. If you did not get to play, the game's files "
                   L"may be incomplete. Please report it."));
    out[cap - 1] = 0;
}


#define REPO_URL L"https://github.com/Womack1127/KytyPS5-UFC6"

static void BufAdd(Buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *p = (char *)realloc(b->p, cap);
        if (!p) return;
        b->p = p; b->cap = cap;
    }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}

static void BufF(Buf *b, const wchar_t *fmt, ...)   /* formatted wide, stored as UTF-8 */
{
    wchar_t w[2048]; char u[6144];
    va_list ap; va_start(ap, fmt); _vsnwprintf(w, 2047, fmt, ap); va_end(ap); w[2047] = 0;
    int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL);
    if (k > 1) BufAdd(b, u, (size_t)k - 1);
}

static int WordCh(char c) { return isalnum((unsigned char)c) || (unsigned char)c >= 0x80; }

/* every whole-word, case-insensitive match of a name becomes its stand-in */
static void Redact(Buf *b, char names[][128], const char *const *repl, int count)
{
    for (int k = 0; k < count; k++) {
        size_t ln = strlen(names[k]), lr = strlen(repl[k]), i = 0, start = 0;
        if (ln < 3 || !b->n) continue;
        Buf o = { 0 };
        int c0 = tolower((unsigned char)names[k][0]);
        while (i + ln <= b->n) {
            if (tolower((unsigned char)b->p[i]) == c0 && !_strnicmp(b->p + i, names[k], ln) &&
                (i == 0 || !WordCh(b->p[i - 1])) && (i + ln == b->n || !WordCh(b->p[i + ln]))) {
                BufAdd(&o, b->p + start, i - start); BufAdd(&o, repl[k], lr);
                i += ln; start = i;
            } else i++;
        }
        if (o.p) { BufAdd(&o, b->p + start, b->n - start); free(b->p); *b = o; }
    }
}

/* a log over head+tail bytes keeps its start and its end (the end has the crash) */
static int ReadTrimmed(const wchar_t *path, Buf *b, size_t head, size_t tail)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz; GetFileSizeEx(h, &sz);
    size_t n = (size_t)sz.QuadPart, at[2] = { 0, 0 }, len[2] = { n, 0 };
    if (n > head + tail) { len[0] = head; at[1] = n - tail; len[1] = tail; }
    for (int i = 0; i < 2; i++) {
        if (!len[i]) continue;
        if (i) BufF(b, L"\r\n\r\n[... %u MB cut from the middle of this log ...]\r\n\r\n", (unsigned)((n - head - tail) >> 20));
        LARGE_INTEGER pos; pos.QuadPart = (LONGLONG)at[i]; SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
        char *tmp = (char *)malloc(len[i]); DWORD got = 0;
        if (tmp && ReadFile(h, tmp, (DWORD)len[i], &got, NULL)) BufAdd(b, tmp, got);
        free(tmp);
    }
    CloseHandle(h);
    return 1;
}

static int WriteBuf(const wchar_t *path, const Buf *b)
{
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 0;
    if (b->n) fwrite(b->p, 1, b->n, f);
    fclose(f);
    return 1;
}

static void JsonStr(const char *s, const char *key, wchar_t *out, int cap)   /* "key": "value" -> value */
{
    out[0] = 0;
    const char *p = strstr(s, key);
    if (!p || !(p = strchr(p + strlen(key), ':')) || !(p = strchr(p, '"'))) return;
    const char *e = strchr(++p, '"');
    if (e) { int k = MultiByteToWideChar(CP_UTF8, 0, p, (int)(e - p), out, cap - 1); out[k > 0 ? k : 0] = 0; }
}

/* val as a link has it, at most max characters, cut between two characters of the text. Returns the length; out can be NULL. */
static int UrlText(const wchar_t *val, wchar_t *out, int max)
{
    static const char HEX[] = "0123456789ABCDEF";
    static char u[4096]; int k = 0;
    if (WideCharToMultiByte(CP_UTF8, 0, val, -1, u, sizeof u, NULL, NULL) <= 0) u[0] = 0;
    for (const unsigned char *c = (const unsigned char *)u; *c; ) {
        int n = 1, w = 0;
        while ((c[n] & 0xC0) == 0x80) n++;
        for (int i = 0; i < n; i++) w += isalnum(c[i]) || c[i] == '-' || c[i] == '.' || c[i] == '_' || c[i] == '~' ? 1 : 3;
        if (k + w > max) break;
        if (out && w == 1) out[k] = *c;
        else if (out) for (int i = 0; i < n; i++) { out[k + 3 * i] = '%'; out[k + 3 * i + 1] = HEX[c[i] >> 4]; out[k + 3 * i + 2] = HEX[c[i] & 15]; }
        c += n; k += w;
    }
    if (out) out[k] = 0;
    return k;
}

/* What the form says about long frames: how many there were, then the first n lines. Returns 0 when there was none. */
static int HitchText(char lines[NHITCH][HITCHLINE + 1], int n, const int counted[2], wchar_t *out, int cap)
{
    char text[NHITCH * (HITCHLINE + 2) + 120];
    if (!counted[0] && !counted[1]) return 0;
    int t = sprintf(text, "Long frames: %d in play, %d while loading%s", counted[0], counted[1], counted[0] ? "" : " (none in play, so these are probably loading)");
    for (int i = 0; i < n; i++) t += sprintf(text + t, "\n%s", lines[i]);
    out[MultiByteToWideChar(CP_UTF8, 0, text, t, out, cap - 1)] = 0;
    return 1;
}

/* Windows opens links up to about 2,080 characters; a longer one opens nothing. */
enum { LINKMAX = 2040, LINKLOG = 790, NLINKFIELDS = 6 };
/* The measuring lines of a test version: never more of the link than this. */
enum { LINKMEASURE = 1500 };
/* Text of the measuring lines as the link has it: by UrlText, like every other field. out can be NULL. A text that is longer than
   a whole link gives LINKMAX + 1. */
static int UrlMeasure(const char *s, wchar_t *out)
{
    static wchar_t wide[LINKMAX + 1];
    if ((int)strlen(s) > LINKMAX) return LINKMAX + 1;
    wide[MultiByteToWideChar(CP_UTF8, 0, s, (int)strlen(s), wide, LINKMAX)] = 0;
    return UrlText(wide, out, INT_MAX);
}
/* The link to the issue form with what we know filled in, at most LINKMAX characters. val: the values of LINK, in its order.
   m: the measuring lines, NULL = none (every release). Everything whole, when it fits. Else the room is shared:
     1. the PC and the settings. When less than LINKLOG would be left, each is cut to its `most` (together 1,242 with the address);
     2. after a crash the end of the log. It is made for the room there is (LaunchLogEnding), so what failed is always in it,
        whole, however long the rest is. m never changes it: it says why the game ended, and m only how fast it was;
     3. how many long frames there were, and the longest, as many whole lines as still fit. Without a crash all three do. With m
        the third and then the second give way when that is enough for the three lines of m that belong together (MW_NEED);
     4. m, in what is left, at most LINKMEASURE: whole lines, the most important ones. After a crash only when those three are
        among them, else one line says where they are, when there is room for that. */
static void IssueUrl(wchar_t url[LINKMAX + 1], const wchar_t *const val[NLINKFIELDS], const char *log, int crashed, const Measure *m)
{
    static const struct { const wchar_t *key; int most; } LINK[NLINKFIELDS] = {
        { L"&launcher=", 70 }, { L"&gpu=", 180 }, { L"&cpu=", 130 }, { L"&windows=", 90 }, { L"&game=", 250 }, { L"&settings=", 400 } };
    static const wchar_t ERR[] = L"&error=", HITCHES[] = L"&hitches=", MEASURE[] = L"&measure=";
    static const char ELSEWHERE[] = "launcher: the measurements are in report.txt";
    static char text[800], lines[MTEXT]; static wchar_t w[800];
    char hitch[NHITCH][HITCHLINE + 1]; int counted[2], n = LaunchWorstHitches(log, hitch, counted);
    int k = _snwprintf(url, LINKMAX, L"%s/issues/new?template=bug_report.yml", REPO_URL), all = k, room;
    for (int i = 0; i < NLINKFIELDS; i++) all += (int)wcslen(LINK[i].key) + UrlText(val[i], NULL, LINKMAX);
    int cut = all > LINKMAX - LINKLOG;
    if (cut) {                                                           /* less than the log may need: how much does it need? */
        int need = HitchText(hitch, n, counted, w, 800) ? (int)wcslen(HITCHES) + UrlText(w, NULL, INT_MAX) : 0;
        if (crashed) {
            LaunchLogEnding(log, text, sizeof text);
            w[MultiByteToWideChar(CP_UTF8, 0, text, (int)strlen(text), w, 799)] = 0;
            need += (int)wcslen(ERR) + UrlText(w, NULL, INT_MAX);
        }
        cut = all + need > LINKMAX;
    }
    for (int i = 0; i < NLINKFIELDS; i++) {
        wcscpy(url + k, LINK[i].key); k += (int)wcslen(LINK[i].key);
        k += UrlText(val[i], url + k, cut ? LINK[i].most : LINKMAX);
    }
    room = LINKMAX - k - (int)wcslen(ERR);
    for (int cap = sizeof text; crashed && cap > 1; ) {
        LaunchLogEnding(log, text, cap);
        w[MultiByteToWideChar(CP_UTF8, 0, text, (int)strlen(text), w, 799)] = 0;     /* (half a character at the end would take the 0 with it) */
        int need = UrlText(w, NULL, INT_MAX);
        if (!need) break;
        if (need <= room) { wcscpy(url + k, ERR); k += (int)wcslen(ERR); k += UrlText(w, url + k, room); break; }
        cap = (int)(strlen(text) + 1) * room / need;                      /* less each time: room < need */
    }
    room = LINKMAX - k - (int)wcslen(HITCHES);
    while (n >= 0 && HitchText(hitch, n, counted, w, 800) && UrlText(w, NULL, INT_MAX) > room) n--;
    const int whole = m && m->l[MW_WHERE] && m->l[MW_CACHE] && m->l[MW_BUFFERS];
    if (whole && !m->none) {     /* only for a window that counts: a refused one is no reason to lose a long frame */
        int need, frames = n;
        MeasureText(m, MW_NEED, 0, lines); need = (int)wcslen(MEASURE) + UrlMeasure(lines, NULL);
        while (frames > 1 && HitchText(hitch, frames, counted, w, 800) && UrlText(w, NULL, INT_MAX) + need > room) frames--;
        if (need <= LINKMEASURE && frames >= 0 && (HitchText(hitch, frames, counted, w, 800) ? UrlText(w, NULL, INT_MAX) + need <= room : k + need <= LINKMAX)) n = frames;
    }
    if (n >= 0 && HitchText(hitch, n, counted, w, 800)) { wcscpy(url + k, HITCHES); k += (int)wcslen(HITCHES); k += UrlText(w, url + k, room); }
    if (!m) return;
    room = (LINKMAX - k < LINKMEASURE ? LINKMAX - k : LINKMEASURE) - (int)wcslen(MEASURE);
    for (int most = crashed && !whole ? -1 : NML; most >= (crashed ? MW_NEED : 0); most--) {     /* the last line goes first */
        if (most && !m->l[most - 1]) continue;
        MeasureText(m, most, 1, lines);
        if (most == MW_NEED && UrlMeasure(lines, NULL) > room) MeasureText(m, most, 0, lines);
        if (UrlMeasure(lines, NULL) > room) continue;
        wcscpy(url + k, MEASURE); UrlMeasure(lines, url + k + wcslen(MEASURE));
        return;
    }
    if (!crashed || UrlMeasure(ELSEWHERE, NULL) > room) return;
    wcscpy(url + k, MEASURE); UrlMeasure(ELSEWHERE, url + k + wcslen(MEASURE));
}

static void ToUtf8(const wchar_t *w, char *out, int cap)
{
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL) <= 0) out[0] = 0;
}

static int EbootRead(void *file, uint64_t offset, void *out, uint32_t size)
{
    LARGE_INTEGER at; DWORD got = 0;
    at.QuadPart = (LONGLONG)offset;
    return at.QuadPart >= 0 && SetFilePointerEx((HANDLE)file, at, NULL, FILE_BEGIN) && ReadFile((HANDLE)file, out, size, &got, NULL) && got == size;
}

/* The game in a folder: its title ID and version from sce_sys\param.json. Some copies of UFC 6 come without that file
   (#13, #14, #36, #38): then from the code in eboot.bin, as the engine does. */
static int GameInfo(const wchar_t *gameDir, wchar_t *title, int nt, wchar_t *ver, int nv)
{
    wchar_t path[MAX_PATH]; Buf pj = { 0 }; int from = GAME_UNKNOWN;
    title[0] = ver[0] = 0;
    if (!gameDir[0]) return from;
    if (LaunchZarFile(gameDir) == 1) return GAME_ZAR;   /* title and version are inside; the engine's log has them */
    JoinPath(path, MAX_PATH, gameDir, L"sce_sys\\param.json");
    if (ReadTrimmed(path, &pj, 65536, 0) && pj.p) {
        JsonStr(pj.p, "\"titleId\"", title, nt);
        JsonStr(pj.p, "\"contentVersion\"", ver, nv);
        if (title[0] || ver[0]) from = GAME_PARAM;
    }
    free(pj.p);
    if (!wcscmp(title, L"PPSA23566") && ver[0]) return from;
    JoinPath(path, MAX_PATH, gameDir, L"eboot.bin");
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return from;
    const char *code = Ufc6VersionFromCode(EbootRead, h);
    CloseHandle(h);
    if (code) {
        if (!title[0]) lstrcpynW(title, L"PPSA23566", nt);
        if (!ver[0]) _snwprintf(ver, nv, L"%S", code);
        return from == GAME_PARAM ? GAME_PARAM : GAME_CODE;
    }
    return title[0] && wcscmp(title, L"PPSA23566") ? GAME_OTHER : from;
}

void LaunchGameVersion(const wchar_t *gameDir, wchar_t *ver, int n)
{
    wchar_t title[32]; GameInfo(gameDir, title, 32, ver, n);
}

int LaunchGameInfoMissing(const wchar_t *gameDir)
{
    wchar_t title[32], ver[64];
    switch (GameInfo(gameDir, title, 32, ver, 64)) {
    case GAME_CODE:    return 1;
    case GAME_UNKNOWN: return 2;
    default:           return 0;
    }
}

int LaunchGameVersionOld(const wchar_t *ver)
{
    int a, b;
    return swscanf(ver, L"%d.%d", &a, &b) == 2 && a * 1000 + b < 1006;
}

/* The settings line of the issue form, with the cheats that are on (extra's "Cheats on: " line) at its end. They stood
   only in the zip, and one of them was what closed a tester's game (#52). */
static void SettingsWithCheats(const wchar_t *sum, const wchar_t *extra, wchar_t *out, int cap)
{
    const wchar_t *ch = extra ? wcsstr(extra, L"Cheats on: ") : NULL;
    lstrcpynW(out, sum, cap);
    if (ch && wcsncmp(ch + 11, L"none", 4)) {
        int at = (int)wcslen(out), nch = 0;
        for (ch += 11; ch[nch] && ch[nch] != L'\r' && ch[nch] != L'\n'; nch++) { }
        if (nch && at < cap - 1) _snwprintf(out + at, cap - at, L"  \x00B7  Cheats: %.*s%s", nch > 150 ? 150 : nch, ch, nch > 150 ? L"..." : L"");
        out[cap - 1] = 0;
    }
}

/* The parts of a report that the one a player makes and the one a test version sends by itself (autoreport.inc) have in common.
   ReportPc also gives the PC for the issue form: cpu, winv, and gpu1 = the card that the game uses. */
static void ReportPc(Buf *r, const int *v, const LaunchConfig *cfg, wchar_t cpu[128], wchar_t winv[96], wchar_t gpu1[192])
{
    cpu[0] = winv[0] = gpu1[0] = 0;
    /* Windows, CPU, RAM, screen */
    OSVERSIONINFOW os; ZeroMemory(&os, sizeof os); os.dwOSVersionInfoSize = sizeof os;
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    RtlGetVersionFn rgv = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (rgv) rgv(&os);
    wchar_t disp[32] = L"";
    DWORD cb = sizeof disp;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion", RRF_RT_REG_SZ, NULL, disp, &cb);
    cb = 128 * sizeof *cpu;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, NULL, cpu, &cb);
    _snwprintf(winv, 96, L"Windows %s %s (build %lu)", os.dwBuildNumber >= 22000 ? L"11" : L"10", disp, os.dwBuildNumber); winv[95] = 0;
    SYSTEM_INFO si; GetSystemInfo(&si);
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms);
    wchar_t cpuLine[160]; _snwprintf(cpuLine, 160, L"%s (%lu threads)", cpu, si.dwNumberOfProcessors); cpuLine[159] = 0;
    BufF(r, L"Windows:  %s\r\nCPU:      %s\r\nRAM:      %.0f GB\r\n", winv, cpuLine, ms.ullTotalPhys / 1073741824.0);
    {
        LaunchPc pc; wchar_t what[512]; LaunchDetectPc(v, cfg, &pc);
        int weak = LaunchWeakPc(&pc, what, 512);
        if (weak) BufF(r, L"PC check: %s\r\n%s", weak == 2 ? L"far below what the game needs" : L"below what the game needs", what);
    }
    DEVMODEW dm; ZeroMemory(&dm, sizeof dm); dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm))
        BufF(r, L"Screen:   %lux%lu @ %lu Hz\r\n", dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency);

    /* graphics cards with their driver versions */
    int gpuN = 0, gpuBestMb = -1;
    IDXGIFactory1 *fac = NULL;
    static const GUID kFac1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
    static const GUID kDev = { 0x54ec77fa, 0x1377, 0x44e6, { 0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c } };   /* IDXGIDevice */
    if (SUCCEEDED(CreateDXGIFactory1(&kFac1, (void **)&fac)) && fac) {
        IDXGIAdapter1 *ad = NULL;
        for (UINT i = 0; fac->lpVtbl->EnumAdapters1(fac, i, &ad) != DXGI_ERROR_NOT_FOUND && ad; i++) {
            DXGI_ADAPTER_DESC1 d; LARGE_INTEGER umd; wchar_t drv[64] = L"unknown", line[192];
            if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                if (SUCCEEDED(ad->lpVtbl->CheckInterfaceSupport(ad, &kDev, &umd))) {
                    unsigned a = HIWORD(umd.HighPart), b = LOWORD(umd.HighPart), c = HIWORD(umd.LowPart), e = LOWORD(umd.LowPart);
                    if (d.VendorId == 0x10DE)   /* NVIDIA: 32.0.15.6094 is driver 560.94 */
                        _snwprintf(drv, 64, L"%u.%02u (%u.%u.%u.%u)", (c % 10 * 10000 + e) / 100, (c % 10 * 10000 + e) % 100, a, b, c, e);
                    else _snwprintf(drv, 64, L"%u.%u.%u.%u", a, b, c, e);
                    drv[63] = 0;
                }
                _snwprintf(line, 192, L"%s, %.0f GB, driver %s", d.Description, d.DedicatedVideoMemory / 1073741824.0, drv); line[191] = 0;
                BufF(r, L"GPU %u:    %s\r\n", i + 1, line);
                {   int mb = (int)(d.DedicatedVideoMemory >> 20);
                    if (GpuIsUsed(v[LO_GPU], gpuN, mb, gpuBestMb)) { gpuBestMb = mb; lstrcpynW(gpu1, line, 192); }
                    gpuN++; }
            }
            ad->lpVtbl->Release(ad); ad = NULL;
        }
        fac->lpVtbl->Release(fac);
    }
}
static void ReportGame(const LaunchConfig *cfg, wchar_t game[96])
{
    wchar_t gameVer[64], title[32];
    switch (GameInfo(cfg->gameDir, title, 32, gameVer, 64)) {
    case GAME_UNKNOWN: lstrcpynW(gameVer, L"not found: no param.json, and eboot.bin is not a known UFC 6", 64); break;
    case GAME_ZAR:     lstrcpynW(gameVer, L"in a .zar file (see the log for title and version)", 64); break;
    case GAME_CODE:    wcsncat(gameVer, L" (by eboot.bin, no param.json)", 63 - wcslen(gameVer)); break;
    default:           if (!gameVer[0]) lstrcpynW(gameVer, L"unknown", 64);
    }
    _snwprintf(game, 96, L"%s %s", title, gameVer); game[95] = 0;
}
static void ReportSettings(Buf *r, const int *v, int upMode)
{
    BufF(r, L"\r\nSETTINGS\r\n");
    for (int i = 0; i < NLOPTS; i++) {
        if (LaunchOptHidden(i)) continue;
        const LaunchOpt *o = &LOPTS[i]; int x = v[i]; wchar_t val[64];
        switch (o->kind) {
        case LK_TOGGLE:     lstrcpynW(val, x ? L"On" : L"Off", 64); break;
        case LK_TOGGLE_INV: lstrcpynW(val, x ? L"Off" : L"On", 64); break;
        case LK_SEG:        lstrcpynW(val, x >= 0 && x < o->nvals ? o->vals[x] : L"?", 64); break;
        case LK_LANG:       lstrcpynW(val, x >= 0 && x < 30 ? LLANG_NAME[x] : L"?", 64); break;
        case LK_COLOR:      if (x) _snwprintf(val, 64, L"#%06X", x & 0xFFFFFF); else lstrcpynW(val, L"Default", 64); break;
        case LK_GPU:        if (x) _snwprintf(val, 64, L"GPU %d", x); else lstrcpynW(val, L"Auto", 64); break;
        default:            _snwprintf(val, 64, L"%d", x); break;
        }
        if (i == LO_TWO_PLAYERS) lstrcpynW(val, x == LTWO_ON ? L"On" : LaunchTwoPlayers(v) ? L"On (by Online mode)" : v[LO_ONLINE] ? L"Off (turned off by hand with Online mode on)" : L"Off", 64);
        if (i == LO_PRO && x >= 0 && x < o->nvals) lstrcpynW(val, LaunchUpscalerName(v, x), 64);
        if (i == LO_BASEUP && x && upMode == LUP_KEPT) lstrcpynW(val, L"On (not found in this game: PS5 Pro mode kept)", 64);
        val[63] = 0;
        BufF(r, L"  %-28s %s\r\n", o->name, val);
    }
}

int LaunchMakeReport(const int *v, const LaunchConfig *cfg, const wchar_t *extra, int open, wchar_t *msg, int n)
{
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t stamp[32], dir[MAX_PATH], rep[MAX_PATH], path[MAX_PATH], zip[MAX_PATH];
    _snwprintf(stamp, 32, L"%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    JoinPath(dir, MAX_PATH, cfg->runDir, L"_Reports");
    CreateDirectoryW(dir, NULL);
    _snwprintf(path, MAX_PATH, L"UFC6-Report-%s", stamp);
    JoinPath(rep, MAX_PATH, dir, path);
    if (!CreateDirectoryW(rep, NULL)) { _snwprintf(msg, n, Tr(L"Could not create %s"), rep); return 1; }
    UiLangReport(1);   /* from here to UiLangReport(0) every text is English, also from functions the screen uses, too */

    /* names that never leave the PC: Windows user (and its profile folder), PC name, player name */
    char names[4][128]; wchar_t w[MAX_PATH]; DWORD wn;
    static const char *const REPL[4] = { "<user>", "<user>", "<pc>", "<player>" };
    GetEnvironmentVariableW(L"USERPROFILE", w, MAX_PATH);
    const wchar_t *sl = wcsrchr(w, L'\\');
    ToUtf8(sl ? sl + 1 : L"", names[0], 128);
    wn = MAX_PATH; if (!GetUserNameW(w, &wn)) w[0] = 0;
    ToUtf8(w, names[1], 128);
    wn = MAX_PATH; if (!GetComputerNameW(w, &wn)) w[0] = 0;
    ToUtf8(w, names[2], 128);
    ToUtf8(cfg->userName, names[3], 128);
    for (int i = 0; i < 4; i++)   /* plain words would wreck the log text: they say nothing about who you are */
        if (!_stricmp(names[i], "user") || !_stricmp(names[i], "admin") || !_stricmp(names[i], "player")) names[i][0] = 0;

    Buf r = { 0 };
    BufF(&r, BRAND_NAME L": problem report, made %04d-%02d-%02d %02d:%02d\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    BufF(&r, L"This zip holds this file, the log of your last game and your launcher's patch file.\r\n"
             L"Your Windows user name, PC name and player name were replaced by <user>, <pc> and <player>.\r\n\r\n");
    if (extra) BufF(&r, L"%s", extra);

    wchar_t cpu[128], winv[96], gpu1[192], game[96];
    ReportPc(&r, v, cfg, cpu, winv, gpu1);

    /* game and engine */
    ReportGame(cfg, game);
    BufF(&r, L"Game:     %s\r\n", game);
    const wchar_t *exe = v[LO_ENGINE] ? L"kyty_emulator-merge.exe" : L"kyty_emulator.exe";
    WIN32_FILE_ATTRIBUTE_DATA fa; SYSTEMTIME ft;
    JoinPath(path, MAX_PATH, cfg->runDir, exe);
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) && FileTimeToSystemTime(&fa.ftLastWriteTime, &ft))
        BufF(&r, L"Engine:   %s, %lu bytes, %04d-%02d-%02d %02d:%02d\r\n", exe, fa.nFileSizeLow, ft.wYear, ft.wMonth, ft.wDay, ft.wHour, ft.wMinute);
    else BufF(&r, L"Engine:   %s not found\r\n", exe);

    /* last game */
    LaunchSession s; LaunchGetLastSession(&s);
    wchar_t ended[96];
    if (LaunchRunning()) lstrcpynW(ended, L"still running", 96);
    else if (!s.exitKnown) lstrcpynW(ended, L"unknown", 96);
    else if (!s.exitCode) lstrcpynW(ended, L"closed normally (exit code 0)", 96);
    else _snwprintf(ended, 96, L"closed with an error, exit code 0x%08lX", s.exitCode);
    ended[95] = 0;
    BufF(&r, L"Last game: %s, %s, %s\r\n", s.timestamp[0] ? s.timestamp : L"none", s.logName[0] ? s.logName : L"no log", ended);
    wchar_t sum[220]; LaunchFormatSummaryRan(v, s.upMode, sum, 220);   /* as that game ran */
    BufF(&r, L"Summary:  %s\r\n\r\nFOLDERS\r\n", sum);

    LaunchPathStatus pst; LaunchValidatePaths(v, cfg, &pst);
    static const wchar_t *PN[NLPATHS] = { L"Launcher", L"Game", L"DLSS", L"Shaders", L"X20" };
    const wchar_t *pv[NLPATHS] = { cfg->runDir, cfg->gameDir, cfg->dlssDir, cfg->shaderDir, cfg->x20Dir };
    for (int i = 0; i < NLPATHS; i++) {
        if (i == LPATH_X20 && LaunchOptHidden(LO_X20)) continue;
        BufF(&r, L"  %-9s %s  %s  (%s)\r\n", PN[i], pst.itemOk[i] == 1 ? L"ok  " : pst.itemOk[i] == 2 ? L"off " : L"BAD ",
             pv[i][0] ? pv[i] : L"-", pst.itemMsg[i]);
    }

    ReportSettings(&r, v, s.upMode);
    TryReportLine(&r, s.logFile);

    /* the files: report.txt, the last game's log and GPU log, the patch the game ran with */
    int nf = 1;
    Buf lg = { 0 }; wchar_t skipped[240] = L"";
    static Measure measure; const Measure *m = NULL;
    Redact(&r, names, REPL, 4);
    if (s.logFile[0]) {
        if (ReadTrimmed(s.logFile, &lg, 2u << 20, 20u << 20)) {
            Redact(&lg, names, REPL, 4);
            char skip[200]; LaunchLogSkipped(lg.p ? lg.p : "", skip, sizeof skip);
            if (skip[0]) _snwprintf(skipped, 240, L" (left out: %S)", skip);
            skipped[239] = 0;
            JoinPath(path, MAX_PATH, rep, s.logName); WriteBuf(path, &lg); nf++;
            if (LaunchVerTest(g_ownVer) && lg.p && MeasureFind(lg.p, lg.n, &measure)) m = &measure;   /* only from here on: the names are out */
        }
        wchar_t csv[MAX_PATH]; lstrcpynW(csv, s.logFile, MAX_PATH);
        wchar_t *p = wcsstr(csv, L"_play.log");
        if (p && p - csv + 9 < MAX_PATH - 1) {
            wcscpy(p, L"_gpu.csv");
            Buf g = { 0 };
            if (ReadTrimmed(csv, &g, 0, 8u << 20)) { JoinPath(path, MAX_PATH, rep, wcsrchr(csv, L'\\') + 1); WriteBuf(path, &g); nf++; }
            free(g.p);
        }
    }
    if (m) {
        static char lines[MTEXT]; MeasureText(m, NML, 1, lines);
        BufF(&r, L"\r\nMEASUREMENTS (test versions: the heaviest 30 seconds of the last game, and the newest of the other lines)\r\n");
        for (char *l = lines, *nl; l; l = nl ? nl + 1 : NULL) {
            nl = strchr(l, '\n');
            BufAdd(&r, l, nl ? (size_t)(nl - l) : strlen(l)); BufAdd(&r, "\r\n", 2);
        }
    }
    JoinPath(path, MAX_PATH, rep, L"report.txt"); WriteBuf(path, &r); free(r.p);
    JoinPath(path, MAX_PATH, cfg->runDir, L"_launcher-patch.json");
    Buf pb = { 0 };
    if (ReadTrimmed(path, &pb, 8u << 20, 0)) { JoinPath(path, MAX_PATH, rep, L"_launcher-patch.json"); WriteBuf(path, &pb); nf++; }
    free(pb.p);

    /* zip it with Windows' own tar (Windows 10 1803 and newer) */
    static wchar_t cmd[2048]; wchar_t sys[MAX_PATH]; HANDLE proc; DWORD code = 1;
    GetSystemDirectoryW(sys, MAX_PATH);
    _snwprintf(zip, MAX_PATH, L"%s.zip", rep); zip[MAX_PATH - 1] = 0;
    _snwprintf(cmd, 2048, L"\"%s\\tar.exe\" -a -c -f \"%s\" -C \"%s\" \"UFC6-Report-%s\"", sys, zip, dir, stamp); cmd[2047] = 0;
    if (!g_testLog && Spawn(cmd, dir, NULL, CREATE_NO_WINDOW, &proc)) {
        if (WaitForSingleObject(proc, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(proc, &code);
        CloseHandle(proc);
    }
    int zipped = code == 0 && PathExists(zip);
    if (!open) ;
    else if (zipped) {
        _snwprintf(cmd, 2048, L"/select,\"%s\"", zip); cmd[2047] = 0;
        ShellExecuteW(NULL, L"open", L"explorer.exe", cmd, NULL, SW_SHOWNORMAL);
    } else ShellExecuteW(NULL, L"open", rep, NULL, NULL, SW_SHOWNORMAL);

    /* the issue form, with what we know filled in */
    static wchar_t url[LINKMAX + 1];
    wchar_t lv[64] = L""; if (extra) { const wchar_t *e = wcschr(extra, L'\r'); lstrcpynW(lv, extra, e && e - extra < 63 ? (int)(e - extra) + 1 : 64); }
    wchar_t gameUrl[340]; _snwprintf(gameUrl, 340, L"%s%s", game, skipped); gameUrl[339] = 0;
    static wchar_t setUrl[420]; SettingsWithCheats(sum, extra, setUrl, 420);
    const wchar_t *const val[NLINKFIELDS] = { lv, gpu1, cpu, winv, gameUrl, setUrl };
    IssueUrl(url, val, lg.p ? lg.p : "", s.exitKnown && s.exitCode, m);
    free(lg.p);
    if (open) ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
    else {
        Buf u = { 0 }; BufF(&u, L"%s", url);
        JoinPath(path, MAX_PATH, dir, L"_issue_url.txt"); WriteBuf(path, &u); free(u.p);
    }

    UiLangReport(0);   /* the report is written: the message is for the screen again */
    if (zipped) _snwprintf(msg, n, Tr(L"Report saved: _Reports\\UFC6-Report-%s.zip (%d files). Describe the problem in the GitHub page that opened and drag the zip into it."), stamp, nf);
    else _snwprintf(msg, n, Tr(L"Report saved in _Reports\\UFC6-Report-%s. Zip that folder and attach it to the GitHub page that opened."), stamp);
    msg[n - 1] = 0;
    return 0;
}

#include "autoreport.inc"   /* reports that a test version sends by itself */
#include "tries.inc"        /* a speed-up in testing that a test version switches on in some games, and what the reports say of it */

/* ---------------------------------------------------------------- EasySMX X20 daemon */
static INIT_ONCE g_x20CsOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_x20Cs;
static HANDLE g_x20Proc = NULL;
static HANDLE g_x20Job = NULL;
static HANDLE g_x20StopEv = NULL;
static DWORD  g_x20Seq = 0;
static DWORD  g_x20LastExit = 0;
static int    g_x20Died = 0;
static int    g_x20UserStopped = 0;
static wchar_t g_x20Log[MAX_PATH] = L"";

static BOOL CALLBACK X20InitCs(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_x20Cs);
    return TRUE;
}

static void X20Lock(void)   { InitOnceExecuteOnce(&g_x20CsOnce, X20InitCs, NULL, NULL); EnterCriticalSection(&g_x20Cs); }
static void X20Unlock(void) { LeaveCriticalSection(&g_x20Cs); }

int X20ValidateDir(const wchar_t *x20Dir)
{
    if (!DirExists(x20Dir)) return 0;
    wchar_t py[MAX_PATH], pkg[MAX_PATH];
    JoinPath(py, MAX_PATH, x20Dir, L".venv\\Scripts\\python.exe");
    JoinPath(pkg, MAX_PATH, x20Dir, L"x20_daemon\\__main__.py");
    return PathExists(py) && PathExists(pkg);
}

static void BuildX20CommandLine(const wchar_t *x20Dir, const wchar_t *stopEventName, wchar_t *cmd, int cap)
{
    wchar_t py[MAX_PATH], cfgPath[MAX_PATH];
    JoinPath(py, MAX_PATH, x20Dir, L".venv\\Scripts\\python.exe");
    JoinPath(cfgPath, MAX_PATH, x20Dir, L"config.json");
    _snwprintf(cmd, cap, L"\"%s\" -m x20_daemon --config \"%s\" --stop-event %s", py, cfgPath, stopEventName);
    cmd[cap - 1] = 0;
}

int X20Start(const LaunchConfig *cfg, wchar_t *msg, int n)
{
    if (!cfg || !X20ValidateDir(cfg->x20Dir)) {
        if (msg && n > 0) _snwprintf(msg, n, L"X20 suite folder is missing .venv\\Scripts\\python.exe or x20_daemon\\__main__.py.");
        return 1;
    }

    X20Lock();
    if (g_x20Proc && WaitForSingleObject(g_x20Proc, 0) == WAIT_TIMEOUT) {
        X20Unlock();
        if (msg && n > 0) _snwprintf(msg, n, L"X20 daemon is already running.");
        return 0;
    }
    if (g_x20Proc)   { CloseHandle(g_x20Proc);   g_x20Proc = NULL; }
    if (g_x20StopEv) { CloseHandle(g_x20StopEv); g_x20StopEv = NULL; }
    if (g_x20Job)    { CloseHandle(g_x20Job);    g_x20Job = NULL; }

    wchar_t logsDir[MAX_PATH];
    JoinPath(logsDir, MAX_PATH, cfg->runDir, L"_Logs");
    CreateDirectoryW(logsDir, NULL);

    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t stamp[32];
    _snwprintf(stamp, 32, L"%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    _snwprintf(g_x20Log, MAX_PATH, L"%s\\%s_x20.log", logsDir, stamp);
    g_x20Log[MAX_PATH - 1] = 0;

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE logH = CreateFileW(g_x20Log, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (logH == INVALID_HANDLE_VALUE) {
        X20Unlock();
        if (msg && n > 0) _snwprintf(msg, n, L"Could not create X20 log %s", g_x20Log);
        return 2;
    }

    wchar_t evName[96];
    _snwprintf(evName, 96, L"Local\\UFC6-Cheats-x20-stop-%lu-%lu", GetCurrentProcessId(), ++g_x20Seq);
    evName[95] = 0;
    HANDLE stopEv = CreateEventW(NULL, TRUE, FALSE, evName);
    if (!stopEv) {
        CloseHandle(logH);
        X20Unlock();
        if (msg && n > 0) _snwprintf(msg, n, L"Could not create stop event (error %lu).", GetLastError());
        return 3;
    }

    wchar_t cmd[2048];
    BuildX20CommandLine(cfg->x20Dir, evName, cmd, 2048);

    STARTUPINFOW si; PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si); ZeroMemory(&pi, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = logH;
    si.hStdError = logH;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             NULL, cfg->x20Dir, &si, &pi);
    CloseHandle(logH);
    if (!ok) {
        DWORD err = GetLastError();
        CloseHandle(stopEv);
        X20Unlock();
        if (msg && n > 0) _snwprintf(msg, n, L"Could not start X20 daemon (error %lu).", err);
        return 4;
    }

    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; ZeroMemory(&li, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
        AssignProcessToJobObject(job, pi.hProcess);
    } else if (job) {
        CloseHandle(job);
        job = NULL;
    }

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    g_x20Proc = pi.hProcess;
    g_x20Job = job;
    g_x20StopEv = stopEv;
    g_x20Died = 0;
    g_x20UserStopped = 0;
    g_x20LastExit = 0;
    X20Unlock();

    if (msg && n > 0) _snwprintf(msg, n, L"X20 daemon started. Log: _Logs\\%s_x20.log", stamp);
    return 0;
}

void X20Stop(void)
{
    X20Lock();
    HANDLE proc = g_x20Proc;
    HANDLE ev = g_x20StopEv;
    HANDLE job = g_x20Job;
    g_x20Proc = NULL;
    g_x20StopEv = NULL;
    g_x20Job = NULL;
    g_x20UserStopped = 1;
    g_x20Died = 0;
    X20Unlock();

    if (proc) {
        if (WaitForSingleObject(proc, 0) == WAIT_TIMEOUT) {
            if (ev) SetEvent(ev);
            if (WaitForSingleObject(proc, 5000) == WAIT_TIMEOUT) {
                TerminateProcess(proc, 1);
                WaitForSingleObject(proc, 500);
            }
        }
        CloseHandle(proc);
    }
    if (ev) CloseHandle(ev);
    if (job) CloseHandle(job);
}

void X20GetStatus(const LaunchConfig *cfg, X20Status *out)
{
    ZeroMemory(out, sizeof(*out));
    X20Lock();
    lstrcpynW(out->logFile, g_x20Log, MAX_PATH);
    if (g_x20Proc) {
        if (WaitForSingleObject(g_x20Proc, 0) == WAIT_TIMEOUT) {
            out->state = X20_RUNNING;
            X20Unlock();
            return;
        }
        GetExitCodeProcess(g_x20Proc, &g_x20LastExit);
        CloseHandle(g_x20Proc);   g_x20Proc = NULL;
        if (g_x20StopEv) { CloseHandle(g_x20StopEv); g_x20StopEv = NULL; }
        if (g_x20Job)    { CloseHandle(g_x20Job);    g_x20Job = NULL; }
        g_x20Died = 1;
    }
    int died = g_x20Died && !g_x20UserStopped;
    DWORD code = g_x20LastExit;
    X20Unlock();

    if (!cfg || !X20ValidateDir(cfg->x20Dir)) {
        out->state = X20_NOT_FOUND;
        return;
    }
    if (died) {
        out->state = X20_EXITED;
        out->exitCode = code;
        return;
    }
    out->state = X20_STOPPED;
}

void X20OpenLog(void)
{
    wchar_t path[MAX_PATH];
    X20Lock();
    lstrcpynW(path, g_x20Log, MAX_PATH);
    X20Unlock();
    if (path[0] && PathExists(path))
        ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
}

int X20RunBleTest(const LaunchConfig *cfg, char *outBuf, int outCap, DWORD *exitCode, int *timedOut)
{
    if (outBuf && outCap > 0) outBuf[0] = 0;
    if (exitCode) *exitCode = 1;
    if (timedOut) *timedOut = 0;

    if (!cfg || !X20ValidateDir(cfg->x20Dir)) {
        if (outBuf && outCap > 0)
            _snprintf(outBuf, outCap, "X20 suite folder is missing .venv\\Scripts\\python.exe or x20_daemon\\__main__.py.\r\n");
        return 1;
    }

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return 2;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    wchar_t py[MAX_PATH], cmd[1024];
    JoinPath(py, MAX_PATH, cfg->x20Dir, L".venv\\Scripts\\python.exe");
    _snwprintf(cmd, 1024, L"\"%s\" -X utf8 -u -m x20_daemon --test-ble", py);  /* utf8: pipe is cp1252 otherwise (battery glyphs crashed); -u: keep print() output if the 30 s timeout kills it */
    cmd[1023] = 0;

    STARTUPINFOW si; PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si); ZeroMemory(&pi, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             NULL, cfg->x20Dir, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        DWORD err = GetLastError();
        CloseHandle(hRead);
        if (outBuf && outCap > 0) _snprintf(outBuf, outCap, "Could not start --test-ble (error %lu).\r\n", err);
        return 3;
    }

    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; ZeroMemory(&li, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li))
        AssignProcessToJobObject(job, pi.hProcess);
    else if (job) { CloseHandle(job); job = NULL; }

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    DWORD t0 = GetTickCount();
    int used = 0;
    int didTimeout = 0;
    for (;;) {
        DWORD avail = 0;
        while (PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            char tmp[512];
            DWORD want = avail < sizeof tmp ? avail : (DWORD)sizeof tmp;
            DWORD got = 0;
            if (!ReadFile(hRead, tmp, want, &got, NULL) || got == 0) break;
            if (outBuf && outCap > 1 && used < outCap - 1) {
                int take = (int)got;
                if (used + take > outCap - 1) take = outCap - 1 - used;
                memcpy(outBuf + used, tmp, take);
                used += take;
                outBuf[used] = 0;
            }
        }
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
        if (GetTickCount() - t0 >= 30000) {
            didTimeout = 1;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 500);
            break;
        }
    }
    /* Final drain */
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
        char tmp[512];
        DWORD want = avail < sizeof tmp ? avail : (DWORD)sizeof tmp;
        DWORD got = 0;
        if (!ReadFile(hRead, tmp, want, &got, NULL) || got == 0) break;
        if (outBuf && outCap > 1 && used < outCap - 1) {
            int take = (int)got;
            if (used + take > outCap - 1) take = outCap - 1 - used;
            memcpy(outBuf + used, tmp, take);
            used += take;
            outBuf[used] = 0;
        }
    }

    DWORD rc = 1;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hProcess);
    CloseHandle(hRead);
    if (job) CloseHandle(job);

    if (exitCode) *exitCode = rc;
    if (timedOut) *timedOut = didTimeout;
    return 0;
}

/* ---------------------------------------------------------------- update check */
/* The SHA-256 GitHub lists for a release file ("digest": "sha256:<64 hex>" after the file's "name") in the JSON of
   /releases/latest, in lower case. 0 = not listed. Quotes inside the release notes are escaped there, so text in the
   notes cannot pass for a file entry. */
int LaunchAssetSha256(const char *json, const wchar_t *file, char hex[65])
{
    char want[128];
    hex[0] = 0;
    if (!json || WideCharToMultiByte(CP_UTF8, 0, file, -1, want, sizeof want, NULL, NULL) <= 1) return 0;
    size_t wl = strlen(want);
    for (const char *p = json; (p = strstr(p, "\"name\"")) != NULL;) {
        p += 6; p += strspn(p, " \t\r\n:");
        if (*p != '"' || strncmp(p + 1, want, wl) || p[1 + wl] != '"') continue;
        const char *end = strstr(p, "\"browser_download_url\""), *d = strstr(p, "\"digest\"");
        if (!end || !d || d > end) return 0;
        d += 8; d += strspn(d, " \t\r\n:");
        if (strncmp(d, "\"sha256:", 8)) return 0;   /* null on files uploaded before mid-2025 */
        d += 8;
        for (int i = 0; i < 64; i++) {
            if (!isxdigit((unsigned char)d[i])) { hex[0] = 0; return 0; }
            hex[i] = (char)tolower((unsigned char)d[i]);
        }
        hex[64] = 0;
        if (d[64] == '"') return 1;
        hex[0] = 0; return 0;
    }
    return 0;
}

/* For a tester version: the newest entry of GitHub's list of releases (/releases, test versions included) that is newer
   than `mine` and has the zip for this card ("UFC6-Kyty-<tag><suffix>.zip") with a checksum. Its part of the JSON, from its
   tag on (free it), and the tag; NULL = none. The tag becomes part of a file name and an address: only plain ones count. */
char *LaunchNewerRelease(const char *json, const wchar_t *mine, const wchar_t *suffix, wchar_t *tag, int n)
{
    static const char KEY[] = "\"tag_name\"";
    char *best = NULL;
    for (const char *p = json ? strstr(json, KEY) : NULL, *next; p; p = next) {
        next = strstr(p + sizeof KEY - 1, KEY);
        const char *v = p + sizeof KEY - 1; v += strspn(v, " \t\r\n:");
        size_t len = *v == '"' ? strspn(v + 1, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") : 0;
        if (!len || v[1 + len] != '"' || len >= 32 || (int)len >= n) continue;
        wchar_t t[32]; char hex[65];
        for (size_t i = 0; i <= len; i++) t[i] = i < len ? (wchar_t)v[1 + i] : 0;
        if (!LaunchVerNewer(t, best ? tag : mine)) continue;
        size_t size = next ? (size_t)(next - p) : strlen(p);
        char *part = malloc(size + 1);
        if (!part) break;
        memcpy(part, p, size); part[size] = 0;
        wchar_t zip[104]; _snwprintf(zip, 104, L"UFC6-Kyty-%s%s.zip", t, suffix); zip[103] = 0;
        if (!LaunchAssetSha256(part, zip, hex)) { free(part); continue; }
        free(best); best = part;
        lstrcpynW(tag, t, n);
    }
    return best;
}

/* SHA-256 of an open file, from its start, in lower-case hex. 0 = could not read it. */
int LaunchFileSha256(HANDLE h, char hex[65])
{
    HCRYPTPROV prov = 0; HCRYPTHASH hash = 0; int ok = 0;
    BYTE *buf = malloc(1 << 20);
    hex[0] = 0;
    if (buf && SetFilePointer(h, 0, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
        CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        DWORD got = 0;
        ok = 1;
        while (ok && (ok = ReadFile(h, buf, 1 << 20, &got, NULL)) && got) ok = CryptHashData(hash, buf, got, 0);
        BYTE sum[32]; DWORD len = sizeof sum;
        ok = ok && CryptGetHashParam(hash, HP_HASHVAL, sum, &len, 0) && len == 32;
        for (int i = 0; ok && i < 32; i++) sprintf(hex + 2 * i, "%02x", sum[i]);
    }
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
    free(buf);
    return ok != 0;
}

/* ---------------------------------------------------------------- self-test */
/* Self-test stand-in for Windows' tar: makes the files that the command names, in the folder after -C, with the sizes
   NVIDIA's have (g_fakeTarShort: the last one a byte short). g_fakeTarCode is what it answers. */
static int g_fakeTarCode, g_fakeTarShort, g_fakeTarCalls;
static int FakeTar(wchar_t *cmd)
{
    wchar_t work[MAX_PATH], path[MAX_PATH];
    g_fakeTarCalls++;
    if (g_fakeTarCode) return g_fakeTarCode;
    const wchar_t *c = wcsstr(cmd, L" -C \"");
    if (!c || wcsncmp(cmd, L"tar.exe -xf \"", 13)) return 99;
    lstrcpynW(work, c + 5, MAX_PATH);
    wchar_t *q = wcschr(work, L'"');
    if (!q) return 99;
    *q = 0;
    JoinPath(path, MAX_PATH, work, L"bin"); CreateDirectoryW(path, NULL);
    JoinPath(path, MAX_PATH, work, L"bin\\x64"); CreateDirectoryW(path, NULL);
    for (int i = 0; i < SL_NFILES; i++) {
        wchar_t member[64]; _snwprintf(member, 64, L" bin/x64/%s", SL_FILES[i].name); member[63] = 0;
        const wchar_t *m = wcsstr(cmd, member);
        if (!m || (m[wcslen(member)] != 0 && m[wcslen(member)] != L' ')) continue;
        wchar_t rel[96]; _snwprintf(rel, 96, L"bin\\x64\\%s", SL_FILES[i].name); rel[95] = 0;
        JoinPath(path, MAX_PATH, work, rel);
        HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 98;
        SetFilePointer(h, (LONG)SL_FILES[i].size - (g_fakeTarShort && i == 5 ? 1 : 0), NULL, FILE_BEGIN);
        SetEndOfFile(h); CloseHandle(h);
    }
    return 0;
}

/* A field of the issue form's link, decoded to UTF-8 (the tests). Returns its length, -1: not in the link, -2: no such text can be sent. */
static int SelfTestLink(const wchar_t *url, const wchar_t *key, char *out, int cap)
{
    const wchar_t *p = wcsstr(url, key); int k = 0; wchar_t wide[2100];
    out[0] = 0;
    if (!p) return -1;
    for (p += wcslen(key); *p && *p != L'&'; p++) {
        int hi = 0, lo = 0;
        if (k + 1 >= cap || *p > 126) return -2;
        if (*p != L'%') { if (!isalnum(*p) && !wcschr(L"-._~", *p)) return -2; out[k++] = (char)*p; continue; }
        if (!isxdigit(p[1]) || !isxdigit(p[2]) || p[1] > 126 || p[2] > 126) return -2;
        hi = isdigit(p[1]) ? p[1] - '0' : toupper(p[1]) - 'A' + 10; lo = isdigit(p[2]) ? p[2] - '0' : toupper(p[2]) - 'A' + 10;
        out[k++] = (char)(hi * 16 + lo); p += 2;
    }
    out[k] = 0;
    return !k || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out, k, wide, 2100) > 0 ? k : -2;
}

static int SelfTestNext(int below)   /* the same numbers in every run */
{
    static unsigned seed = 20261227;
    seed = seed * 1103515245u + 12345u;
    return (int)(seed >> 16) % below;
}

/* The long frames in the problem report (9140 to 9149). rounds: how many made-up logs. 0 = all fine. */
static int SelfTestHitches(int rounds)
{
    static char lg[16000], got[2100], ending[800], h[NHITCH][HITCHLINE + 1]; int count[2]; static wchar_t url[LINKMAX + 2], big[NLINKFIELDS][420];
    static const wchar_t *const PLAIN[NLINKFIELDS] = { L"Launcher: v1.4 (public)", L"NVIDIA GeForce RTX 3090, 24 GB, driver 566.36 (32.0.15.6636)", L"AMD Ryzen 7 7800X3D 8-Core Processor",
        L"Windows 11 24H2 (build 26100)", L"PPSA23566 01.006.000", L"High  \x00B7  PS5 Pro \x00B7 DLSS Quality \x00B7 1440p  \x00B7  60 FPS  \x00B7  Fullscreen" };
    const wchar_t *full[NLINKFIELDS];
    static const char CRASH[] = "gpu-last: newest: dispatch cs=3f91ba716ed23ce2 x3, dispatch cs=a15a40b7ef87c0cd x3 +343 more\r\n--- Fatal Error ---\r\n"
        "Not implemented (result != vk::Result::eSuccess) in D:\\a\\KytyPS5-UFC6\\KytyPS5-UFC6\\src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:410\r\n"
        "stack: 0x7ff85db80000 0x7ff85db80001 0x7ff85db80002 0x7ff85db80003 0x7ff85db80004 0x7ff85db80005 0x7ff85db80006 0x7ff85db80007 0x7ff85db80008 "
        "0x7ff85db80009 0x7ff85db8000a 0x7ff85db8000b 0x7ff85db8000c\r\nPlease send this report\r\n";
    static const char WHY[] = "--- Fatal Error ---\nNot implemented (result != vk::Result::eSuccess) in src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:410\nstack: 0x7ff85db80000 0x7ff85db80001";
    /* the longest the engine writes, and what is left of it */
    static const char LONGEST[] = "hitch: frame 99999999 took 999999 ms: draws=99999 write-faults 99999.9ms+ n=99999 no-work 99999.9ms+ n=99999 "
        "largest: the game writing to watched memory, waiting for the card or the game";
    static const char LONGCUT[] = "hitch: frame 99999999 took 999999 ms: draws=99999 ... largest: the game writing to watched memory, waiting for the card or the game";
    int k, n;

    /* no long frame, and lines that only look like one */
    if (LaunchWorstHitches("", h, count) || LaunchWorstHitches("Fork build x\nhitch-detail: frame 5 took 80 ms: x\n hitch: frame 5 took 80 ms: x\nhitch: frame  took 80 ms: x\nhitch: frame 5 took ms: x\n"
        "hitch: frame 5 took 80 s: x\nhitch: frame 5 took 80 ms\nhitch: frame 123456789012345678901 took 80 ms: x\nhitch: frame 5 took -8 ms: x\nhitch: fram", h, count)) return 9140;
    IssueUrl(url, PLAIN, "nothing long here\n", 0, NULL);
    if (wcsstr(url, L"&hitches=") || wcsstr(url, L"&error=") || wcslen(url) > LINKMAX) return 9140;
    if (SelfTestLink(url, L"&settings=", got, sizeof got) < 0 || strcmp(got, "High  \xC2\xB7  PS5 Pro \xC2\xB7 DLSS Quality \xC2\xB7 1440p  \xC2\xB7  60 FPS  \xC2\xB7  Fullscreen")) return 9140;
    if (SelfTestLink(url, L"&gpu=", got, sizeof got) < 0 || strcmp(got, "NVIDIA GeForce RTX 3090, 24 GB, driver 566.36 (32.0.15.6636)")) return 9140;

    /* many: the three longest, longest first; the earlier of two that are as long */
    k = 0;
    for (int i = 0; i < 200; i++) k += sprintf(lg + k, "hitch: frame %d took %d ms: other 50.0ms mostly: x\r\nhitch-detail: frame %d: y\r\n", i, 50 + i * 37 % 101, i);
    n = LaunchWorstHitches(lg, h, count);                                       /* 150 ms: i * 37 % 101 is 100 at 30 and 131 */
    if (n != 3 || strcmp(h[0], "hitch: frame 30 took 150 ms: other 50.0ms mostly: x") || strcmp(h[1], "hitch: frame 131 took 150 ms: other 50.0ms mostly: x") || strncmp(h[2], "hitch: frame 60 took 149 ms:", 28)) return 9141;
    n = LaunchWorstHitches("x\nhitch: frame 1 took 50 ms: a\nhitch: frame 2 took 4000000000 ms: b\nhitch: frame 3 took 1000 ms: c", h, count);
    if (n != 3 || strcmp(h[0], "hitch: frame 2 took 4000000000 ms: b") || strcmp(h[1], "hitch: frame 3 took 1000 ms: c") || strcmp(h[2], "hitch: frame 1 took 50 ms: a")) return 9141;

    /* loading screens are longer than every stutter in a fight: a frame in play goes first, whatever its length */
    k = 0;
    for (int i = 0; i < 6; i++) k += sprintf(lg + k, "hitch: frame %d took %d ms: draws=%d no-work 900.0ms mostly: x\r\n", i, 9000 - i, i * 199 + 4);
    n = LaunchWorstHitches(lg, h, count);                                /* 999 draws are not enough */
    if (n != 3 || count[0] || count[1] != 6 || strncmp(h[0], "hitch: frame 0 took 9000 ms:", 28)) return 9141;
    IssueUrl(url, PLAIN, lg, 0, NULL);
    if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strncmp(got, "Long frames: 0 in play, 6 while loading (none in play, so these are probably loading)\nhitch: frame 0 took 9000 ms:", 114)) return 9141;
    k += sprintf(lg + k, "hitch: frame 60 took 60 ms: draws=1000 shader 40.0ms n=1 mostly: a\nhitch: frame 61 took 70 ms: draws=4100 b\nhitch: frame 62 took 7000 ms: draws=12 c\n");
    n = LaunchWorstHitches(lg, h, count);
    if (n != 2 || count[0] != 2 || count[1] != 7 || strcmp(h[0], "hitch: frame 61 took 70 ms: draws=4100 b") || strcmp(h[1], "hitch: frame 60 took 60 ms: draws=1000 shader 40.0ms n=1 mostly: a")) return 9141;
    IssueUrl(url, PLAIN, lg, 0, NULL);
    if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strncmp(got, "Long frames: 2 in play, 7 while loading\nhitch: frame 61 took 70 ms: draws=4100 b\nhitch: frame 60", 96)) return 9141;
    n = LaunchWorstHitches("hitch: frame 1 took 90 ms: full-drain n=2 21.9ms | frame draws=4100 (usual 3900) dispatches=1\nhitch: frame 2 took 95 ms: draws= x\n", h, count);   /* an older engine's line */
    if (n != 1 || count[0] != 1 || count[1] != 1 || strncmp(h[0], "hitch: frame 1 ", 15)) return 9141;

    /* a line over the cut keeps its start and its last words; 150 characters stay as they are */
    if (LaunchWorstHitches(LONGEST, h, count) != 1 || strcmp(h[0], LONGCUT) || strlen(LONGCUT) > HITCHLINE) return 9142;
    k = sprintf(lg, "hitch: frame 1 took 50 ms:"); while (k < HITCHLINE) { lg[k] = k % 9 ? 'x' : ' '; k++; }
    strcpy(lg + k, "\r\n"); if (LaunchWorstHitches(lg, h, count) != 1 || strlen(h[0]) != HITCHLINE || strncmp(h[0], lg, HITCHLINE)) return 9142;
    strcpy(lg + k, "y\r\n"); if (LaunchWorstHitches(lg, h, count) != 1 || strcmp(h[0] + strlen(h[0]) - 5, "x ...") || strlen(h[0]) > HITCHLINE || strlen(h[0]) < HITCHLINE - 30) return 9142;   /* (engines before this one had no last words) */
    k = sprintf(lg, "hitch: frame 1 took 50 ms: a 1.0ms n=1"); while (k < 114) lg[k++] = 'x';
    strcpy(lg + k, " gc-wait 99999.9ms n=12345 cards other parts 1234567890 mostly: building a shader");
    if (LaunchWorstHitches(lg, h, count) != 1 || strcmp(h[0] + 114, " ... mostly: building a shader")) return 9142;                              /* no name without its time */
    k = sprintf(lg, "hitch: frame 1 took 50 ms: mostly: "); while (k < 400) lg[k++] = 'x';
    lg[k] = 0; if (LaunchWorstHitches(lg, h, count) != 1 || strcmp(h[0], "hitch: frame 1 took 50 ms: mostly: ...")) return 9142;                /* last words without an end */

    /* the link without a crash: all three, whole */
    k = sprintf(lg, "a\r\n%s\r\nhitch: frame 7 took 90 ms: draws=4100 shader 61.0ms n=2 mostly: building a shader\r\n%s", LONGEST, CRASH);
    IssueUrl(url, PLAIN, lg, 0, NULL);
    sprintf(ending, "Long frames: 2 in play, 0 while loading\n%s\nhitch: frame 7 took 90 ms: draws=4100 shader 61.0ms n=2 mostly: building a shader", LONGCUT);
    if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strcmp(got, ending) || wcsstr(url, L"&error=")) return 9143;

    /* a crash and long frames: the end of the log has its room first, and it is all there; what is left is for the frames */
    IssueUrl(url, PLAIN, lg, 1, NULL);
    LaunchLogEnding(lg, ending, sizeof ending);
    if (SelfTestLink(url, L"&error=", got, sizeof got) < 0 || strcmp(got, ending) || !strstr(got, WHY) || !strstr(got, "gpu-last: newest") || wcslen(url) > LINKMAX) return 9144;
    k = sprintf(lg, "hitch: frame 7 took 90 ms: shader n=2 61.0ms mostly: building a shader\nhitch: frame 9 took 80 ms: x\n--- Error ---\nit failed\n");
    IssueUrl(url, PLAIN, lg, 1, NULL);
    if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strcmp(got, "Long frames: 0 in play, 2 while loading (none in play, so these are probably loading)\nhitch: frame 7 took 90 ms: shader n=2 61.0ms mostly: building a shader\nhitch: frame 9 took 80 ms: x")) return 9144;
    if (SelfTestLink(url, L"&error=", got, sizeof got) < 0 || !strstr(got, "--- Error ---\nit failed")) return 9144;

    int seen = 0;
    for (int pad = 0; pad < 40; pad++) {                                 /* less and less room: as many lines as fit, the longest frame first */
        k = sprintf(lg, "%s\n%s\n%s\n--- Error ---\nit failed\n", LONGEST, LONGEST, LONGEST);
        for (int i = 0; i < pad; i++) k += sprintf(lg + k, "a line of the report\n");
        IssueUrl(url, PLAIN, lg, 1, NULL);
        int f = SelfTestLink(url, L"&hitches=", got, sizeof got), sent = f < 0 ? -1 : (f - 39) / (int)(sizeof LONGCUT);
        if (wcslen(url) > LINKMAX || (sent >= 0 && strncmp(got, "Long frames: 3 in play, 0 while loading", 39)) || (sent > 0 && strncmp(got + 40, LONGCUT, sizeof LONGCUT - 1))) return 9144;
        wchar_t line[HITCHLINE + 1]; line[MultiByteToWideChar(CP_UTF8, 0, LONGCUT, -1, line, HITCHLINE)] = 0;
        if (sent >= 0 && sent < 3 && (int)wcslen(url) + 3 + UrlText(line, NULL, INT_MAX) <= LINKMAX) return 9144;
        if (sent >= 0) seen |= 1 << sent;
    }
    if (seen < 6 || !(seen & 2) || !(seen & 4)) return 9144;             /* one line and two lines were among them */
    IssueUrl(url, PLAIN, "x\xE2\xE2", 1, NULL);                                  /* half a character at the end: nothing of the log before is left behind it */
    n = SelfTestLink(url, L"&error=", got, sizeof got); if (n < 1 || n > 8 || got[0] != 'x') return 9144;

    /* the longest value of every field, in letters that take 1, 3, 6 and 9 characters in a link */
    for (int letter = 0; letter < 4; letter++) for (int crashed = 0; crashed < 2; crashed++) {
        static const int CAP[NLINKFIELDS] = { 64, 192, 128, 96, 340, 420 };    /* as in LaunchMakeReport */
        for (int i = 0; i < NLINKFIELDS; i++) { for (n = 0; n < CAP[i] - 1; n++) big[i][n] = L"a(\x00B7\x2122"[letter]; big[i][n] = 0; full[i] = big[i]; }
        k = 0;
        for (int i = 0; i < 3; i++) k += sprintf(lg + k, "%s\r\n", LONGEST);
        for (int i = 0; i < 100; i++) k += sprintf(lg + k, "ring line %d of the report\r\n", i);
        strcpy(lg + k, CRASH);
        IssueUrl(url, full, lg, crashed, NULL);
        if (wcslen(url) > LINKMAX) return 9145;
        if (crashed && (SelfTestLink(url, L"&error=", got, sizeof got) < 0 || !strstr(got, WHY))) return 9145;
        if (!crashed && (SelfTestLink(url, L"&hitches=", got, sizeof got) != 3 * (int)sizeof LONGCUT + 39 || strncmp(got + 40, LONGCUT, strlen(LONGCUT)))) return 9146;
        if (SelfTestLink(url, L"&launcher=", got, sizeof got) < 8 || SelfTestLink(url, L"&gpu=", got, sizeof got) < 40 || SelfTestLink(url, L"&cpu=", got, sizeof got) < 40 ||
            SelfTestLink(url, L"&windows=", got, sizeof got) < 30 || SelfTestLink(url, L"&game=", got, sizeof got) < 80 || SelfTestLink(url, L"&settings=", got, sizeof got) < 130) return 9146;
    }

    /* no field is cut when everything fits, and none more than it has to when it does not: fields of 1,300 characters */
    for (int i = 0; i < NLINKFIELDS; i++) full[i] = PLAIN[i];
    for (n = 0; n < 419; n++) { big[4][n] = n < 339 ? L'g' : 0; big[5][n] = L'(';  }
    big[4][339] = 0; big[5][270] = 0; full[4] = big[4]; full[5] = big[5];
    IssueUrl(url, full, "hitch: frame 1 took 90 ms: draws=4100 other 90.0ms mostly: x\n--- Error ---\nit failed\n", 1, NULL);
    if (SelfTestLink(url, L"&game=", got, sizeof got) != 339 || SelfTestLink(url, L"&settings=", got, sizeof got) != 270 || SelfTestLink(url, L"&error=", got, sizeof got) < 23 ||
        SelfTestLink(url, L"&hitches=", got, sizeof got) < 90 || wcslen(url) < LINKMAX - LINKLOG || wcslen(url) > LINKMAX) return 9146;
    k = 0; for (int i = 0; i < 100; i++) k += sprintf(lg + k, "ring line %d of the report\n", i);
    strcpy(lg + k, CRASH);
    IssueUrl(url, full, lg, 1, NULL); LaunchLogEnding(lg, ending, sizeof ending);  /* the end of this log does not: the fields give way */
    if (SelfTestLink(url, L"&game=", got, sizeof got) >= 339 || SelfTestLink(url, L"&error=", got, sizeof got) < 600 || !strstr(got, WHY) || wcslen(url) > LINKMAX) return 9146;

    /* the counts behind a long frame's line are not what a crash report is about */
    LaunchLogEnding("gpu-last: 1\nhitch: frame 1 took 50 ms: x\nhitch-detail: frame 1: y\n--- Error ---\nit failed\n", ending, sizeof ending);
    if (strcmp(ending, "gpu-last: 1\nhitch: frame 1 took 50 ms: x\n--- Error ---\nit failed")) return 9148;

    /* made-up logs against a slow way that is easy to check: take the longest that is left, three times */
#define NEXT(m) SelfTestNext(m)
    for (int r = 0; r < rounds; r++) {
        static const char *const PART[] = { "hitch: frame 12 took 61 ms:", " mostly: building a shader", " shader n=2 31.9ms", "hitch: ", "hitch-detail: frame 12:", "\r", "\xC3\xA9", "%&=#", " ",
                                            "--- Error ---", "stack: 0x1 0x2", "hitch: frame 3 took 5", "0 ms:", "Please send this report", "Last words", "\x01", "\xE2", " draws=999 ", " draws=4100 ", " draws=" };
        int crashed = NEXT(2), lines = NEXT(30), used[NHITCH] = { -1, -1, -1 };
        for (k = 0; lines > 0; lines--) {
            if (NEXT(3) == 0) k += sprintf(lg + k, "hitch: frame %d took %d ms:", NEXT(9999), NEXT(6) ? NEXT(300) : NEXT(4));
            for (int i = NEXT(NEXT(8) ? 8 : 40); i > 0; i--) k += sprintf(lg + k, "%s", PART[NEXT(20)]);
            if (lines > 1 || NEXT(2)) k += sprintf(lg + k, "%s", NEXT(2) ? "\n" : "\r\n");
        }
        lg[k] = 0;
        n = LaunchWorstHitches(lg, h, count);
        int play = 0, all[2] = { 0, 0 };                                 /* a first look for a frame in play, then only those count */
        for (int i = -1; i <= NHITCH; i++) {
            int best = -1; unsigned long bestMs = 0; const char *l = lg;
            for (int at = 0; *l; at++) {
                unsigned frame, ms; int len = 0;
                const char *nl = strchr(l, '\n');
                if (!strncmp(l, "hitch: frame ", 13) && isdigit((unsigned char)l[13]) && sscanf(l, "hitch: frame %u took %u ms:%n", &frame, &ms, &len) == 2 && len > 0 &&
                    (!nl || l + len <= nl)) {
                    char one[1200]; int m = nl ? (int)(nl - l) : (int)strlen(l); memcpy(one, l, (size_t)m); one[m] = 0;
                    const char *d = strstr(one, " draws="); int in = d && atol(d + 7) >= 1000;
                    if (i < 0) { play |= in; all[!in]++; }
                    else if ((in || !play) && at != used[0] && at != used[1] && at != used[2] && (best < 0 || ms > bestMs)) { best = at; bestMs = ms; }
                }
                if (!nl) break;
                l = nl + 1;
            }
            if (i < 0 && (all[0] != count[0] || all[1] != count[1])) return 9147;
            if (i < 0) continue;
            if (i == NHITCH) break;
            if ((best >= 0) != (i < n)) return 9147;
            if (best < 0) break;
            used[i] = best; l = lg;
            for (int at = 0; at < best; at++) l = strchr(l, '\n') + 1;
            int len = (int)strcspn(l, "\n"), same = 0;
            while (len > 0 && isspace((unsigned char)l[len - 1])) len--;
            if (strlen(h[i]) > HITCHLINE || (int)strlen(h[i]) > len) return 9147;
            while (h[i][same] && (h[i][same] == l[same] || ((unsigned char)l[same] < ' ' && h[i][same] == ' '))) same++;
            if (len <= HITCHLINE ? same != len || h[i][same] : !strstr(h[i], " ...") || same < (int)(strstr(l, " ms:") + 4 - l)) return 9147;   /* whole, or its start */
        }
        IssueUrl(url, r % 7 ? PLAIN : full, lg, crashed, NULL);
        if (wcslen(url) > LINKMAX) return 9149;
        LaunchLogEnding(lg, ending, sizeof ending);
        int e = SelfTestLink(url, L"&error=", got, sizeof got), f = SelfTestLink(url, L"&hitches=", got, sizeof got);
        if (e == -2 || f == -2 || (!crashed && e != -1) || (crashed && ending[0] && e <= 0) || (!n && f != -1) || (n && !crashed && f <= 0)) return 9149;
        int sent = 0; for (int i = 0; i < f; i++) sent += got[i] == '\n';
        if (sent < n && !crashed && r % 7) return 9149;                  /* as many lines as fit: the next one does not */
        if (f > 0 && sent < n && !strchr(lg, '\xE2')) {                           /* (half characters are as long as their neighbours make them) */
            wchar_t line[HITCHLINE + 1]; line[MultiByteToWideChar(CP_UTF8, 0, h[sent], (int)strlen(h[sent]), line, HITCHLINE)] = 0;
            if ((int)wcslen(url) + 3 + UrlText(line, NULL, INT_MAX) <= LINKMAX) return 9149;
        }
    }
#undef NEXT
    return 0;
}

/* 30 seconds of a test version's log, as the engine writes them (parts: 1 = gt-cache, 2 = gt-buffers, 4 = gt-stops, 8 = gt-draw, 16 = gt-fork and gt-fork2, 32 = gt-time, gt-threads and the four gt-frame lines). all: gt-buffers' first number */
static int SelfTestWindow(char *out, int draws, int cpu, const char *all, int parts)
{
    int k = sprintf(out, "gt-where: first=21.9 wait=18.8 cpu=%d | regs=8.1 tests=1.1 find=8.6 start=1.3 cache=38 record=9.4 events=13 fork=1.3 | idle=9.0 card=0.7 upload=2.6 join=4.6 cap=0.0 other=1.8 "
                         "| draws=%d disp=322 fps=54 looks=2670\r\n", cpu, draws);
    if (parts & 1) k += sprintf(out + k, "gt-cache: cache=38.0 targets=4.1 textures=9.8 views=1.2 buffers=15.3 bda=2.4 pipeline=3.1 rest=2.1 | buf=9412/8105 vtx=3120 tex=5210/4822 rt=2301/1650 pso=%d/1240\r\n", draws);
    if (parts & 2) k += sprintf(out + k, "gt-buffers: all=%s range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=30 new=178 void=0.0 maps=36 slows=790 vis=75 made=0.3/0.1 gone=0.2 newKiB=%d\r\n", all, draws);
    if (parts & 8) k += sprintf(out + k, "gt-draw: record=9.4 bind=6.1 cmds=3.3 | refused none=12 regs=130 | color missed=%d last8=120 stale=3.0\r\n", draws);
    if (parts & 4) k += sprintf(out + k, "gt-stops: stops=9.1 | regs=3751 stops=0.0 queue=0.0/108 card=0.0/24 | vertex=%d stops=0.0 queue=0.0/6.0 card=0.0/0.0 | shader=12k stops=9.1 queue=9.1/304 card=0.0/0.0 "
                                 "| writes=233 by-address=0.0 looked=0.26\r\n", draws);
    if (parts & 16) k += sprintf(out + k, "gt-fork: s=30.0 frames=1620 draws=%d workers=2 off=0 given=981200 | now=1210400/1236800 third=1613800/1649000 quarter=1815600/1855100 fifth=1936600/1978800 | short=1402233/310876 "
                                 "label=294612/338916 flush=88123/40210 compute=0/0 other-draws=150342/9120 wait=12/0 write=310/88 buffer=1866/240 state=0/0 rest=1866 | sync=402310 sync-compute=402310 all=431200\r\n"
                                 "gt-fork2: handed=19236/981200 kept=15300/741100 | dropped=3711/190000 drop-not-started=2473/126700 drop-look-up=324/16500 drop-prune=360/18000 drop-submit=14/800 drop-command=540/28000 "
                                 "| runs-short=3100/900 late-short=700/14000 runs-middle=6200/1300 late-middle=880/42000 runs-long=9936/1511 late-long=893/70700 | again=94000/83600 again-times=3300/3100 again-held=12/240 redone=91000/88000 "
                                 "no-first=310 no-second=1903 no-both=260 ready=47000 | stopped=1301/50100 stop-program=81/2100 stop-texel=1000/40000 stop-texel-start=220/8000 "
                                 "| never-began=570/2163 began=4.1/61 began-second=9.0/88 first=38/112 first-second=71/160 cost-ns=6120/3410 | join-ms=2560/540 guard-ms=33 last=2900/9100 "
                                 "| work-ms=4535 replay-ms=512/804 ahead-ms=390 replayed=12100400/16000000 copyKiB=640000 both-prepared=88000\r\n", draws * 1620);
    if (parts & 32) k += sprintf(out + k, "gt-time: n=1620 fps=%.1f avg=18.5 p50=17.9 p95=24.1 p99=%.1f p99.9=48.0 max=61.4 shown=108 | fights=6 n=9720 fps=53.1 avg=18.8 p50=18.1 p95=25.0 p99=%.1f p99.9=52.3 max=92.0\r\n"
                                 "gt-threads: threads=143 cores=5.2/12 speed=112 | gpu=%d game-482133=71 worker=44 worker2=41 ahead=33 Job1=28 Job2=27 submit=14 present=12 rest=63\r\n", draws / 35.0, draws / 60.0, draws / 50.0, cpu);
    if (parts & 32) k += sprintf(out + k, "gt-frame: draws=%d/%d steps=322/322 passes=79 indices=5448k indirect=0 instanced=212/4120 vertex=688 pipes=203 targets=67 | shadow=14/16/604/1893k depth=1/1/88/402k scene=6/9/523/3121k "
                                 "screen=41/44/71/231 flat=5/6/18/9120 ui=1/2/109/22k none=1/1/3/9 | crowd=236/3980/118\r\n"
                                 "gt-frame-passes: shadow 8192x8192:2048x2048=4/4/402 1024x1024=1/1/11 | scene 2560x1440x5=1/2/410 rest=2/113\r\n"
                                 "gt-frame-shaders: kinds=219 | shadow-52b4cf2=118/1960 scene-600d0a1-9e3779b=%d rest=217/1206\r\n"
                                 "gt-frame-steps: kinds=74 groups=2210k | 0df4001=36/0/518k a15a40b=18/18/0 rest=72/268\r\n", draws, draws, draws);
    return k;
}

static int SelfTestFind(const char *log, Measure *m) { return MeasureFind(log, strlen(log), m); }
static int SelfTestTake(char *out, const char *from, const char *start)   /* the line of `from` that starts so, with "\n" */
{
    const char *l = strstr(from, start); const int n = (int)strcspn(l, "\r\n");
    memcpy(out, l, (size_t)n); strcpy(out + n, "\n");
    return n + 1;
}
static int SelfTestRow(const char *name) { int i = 0; while (i < NML && strcmp(MEASURES[i].name, name)) i++; return i; }

/* "Longest frames" of a link with measuring lines against the link without them (plain): the count and the longest frame stay; the
   others go only for the three lines, and no more of them than it takes; without the three they could not have made room. 1 = some
   went, 0 = none, -1 = wrong. */
static int SelfTestFrames(const wchar_t *url, const wchar_t *plain, const Measure *m, int three)
{
    static char now[2100], was[2100], text[MTEXT]; static wchar_t w[800];
    const wchar_t *h = wcsstr(plain, L"&hitches="), *u = wcsstr(url, L"&hitches="), *me = wcsstr(url, L"&measure=");
    const int whole = m->l[MW_WHERE] && m->l[MW_CACHE] && m->l[MW_BUFFERS];
    size_t a = u ? (me ? (size_t)(me - u) : wcslen(u)) : 0, b = h ? wcslen(h) : 0;
    if ((h != NULL) != (u != NULL) || a > b || (u && wcsncmp(u, h, a))) return -1;
    MeasureText(m, MW_NEED, 0, text);
    const int need = 9 + UrlMeasure(text, NULL);
    if (!u) return three || !whole || (int)wcslen(plain) + need > LINKMAX ? 0 : -1;
    SelfTestLink(url, L"&hitches=", now, sizeof now); SelfTestLink(plain, L"&hitches=", was, sizeof was);
    char *next = strchr(was, '\n');                                      /* behind the count and the longest frame */
    next = next ? strchr(next + 1, '\n') : NULL;
    if (a == b) {
        if (three || !whole) return 0;
        if (next) *next = 0;
        w[MultiByteToWideChar(CP_UTF8, 0, was, (int)strlen(was), w, 799)] = 0;
        return (int)(h - plain) + 9 + UrlText(w, NULL, INT_MAX) + need > LINKMAX ? 0 : -1;
    }
    if (!three || !next || (int)strlen(now) < (int)(next - was)) return -1;
    next = strchr(was + strlen(now) + 1, '\n'); if (next) *next = 0;     /* with one frame more */
    w[MultiByteToWideChar(CP_UTF8, 0, was, (int)strlen(was), w, 799)] = 0;
    return (int)(h - plain) + 9 + UrlText(w, NULL, INT_MAX) + need > LINKMAX ? 1 : -1;
}

/* The measuring lines in the problem report (9240 to 9249). 0 = all fine. */
static int SelfTestMeasure(int rounds)
{
    static char lg[60000], want[MTEXT], got[6000], other[2100], text[MTEXT]; static wchar_t url[LINKMAX + 2], plain[LINKMAX + 2], big[420]; static Measure m;
    static const wchar_t *const FIELDS[NLINKFIELDS] = { L"Launcher: v1.4-test1 (public)", L"Card, 8 GB", L"CPU", L"Windows 11", L"PPSA23566 01.006.000", L"High" };
    const wchar_t *full[NLINKFIELDS];
    static const char HEAD[] = "Fork build x 1\r\nwindows-sched: power saving off: asked speed+timers, Windows said yes, now: speed+timers; priority: asked above normal, Windows said yes, now: above normal\r\n"
        "memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB\r\ngt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\r\n";
    static const char FORK[] = "fork-runs: s=5.0 frames=%d draws=418875 gpu-thread=291787 workers-kept=127088 thrown-away=5551 | min-run=25 long-enough=334961 long-missed=142 could-fork=161750 | not-forkable: draw-auto=25057 "
        "| runs(count/draws): 1=44508/44508 64+=2516/303240 | ended-by(runs/draws-in-short-runs): release-mem=49102/56486 | end\r\n";
    static const char LAT[] = "latency: n %d, out 0, fg 227, draws 1860, all 49/57/119, pad 4.4/7.4/8.1, game 22/26/85, wait 0.0/0.0/0.0, card 22/26/86, show 0.6/1.0/7.6~\r\nlatency-order: n 222, sp 0/0/111/111 t111\r\n";
    static const char CARD[] = "card-memory: %s at %ds, 4916+ of 7321 MiB, limit 5909: cached buffers 659 textures 1340 engine copies 174 driver 480; PC 1220\r\n";
    static const char DRAWS[] = "fork-draws: forks=%d worker-draws=127088 gpu-thread-draws=291787 whole-runs=2100 wait=41.3 ms stamps-moved=0 dropped-forks=610 dropped-draws=15551 fed=120000 left=0 taken-back=400 forks2=2900 "
        "worker2-draws=60000 dropped2=210 | stops: end=2100 worker not started=410 image lookup=54 texel buffer=203 | not forked (draws in such runs 81234): short run=9000 image upload=12\r\n";
    static const char CORE[] = "core reserve: 6 physical cores, 6 fast: gpu=1 spec=1 worker=0\r\n";
    static const char PADS[] = "pad-player 1: ps5, reads 3750 (list 0), longest pause 17 ms, presses %d, lost 0, full 0, unplugs 0 | run: presses 1212, lost 0, unplugs 1\r\n"
        "pad-player 2: xbox360, reads 3750 (list 0), longest pause 17 ms, presses %d, lost 0, full 0, unplugs 0 | run: presses 1212, lost 0, unplugs 1 | waiting 0, their presses 0\r\n";
    static const char CRASH[] = "--- Error ---\r\nit failed\r\n";
    int k, n, all;

    /* a run with a menu, two fights, 30 seconds without a core (the heaviest of all), a menu */
    k = sprintf(lg, "%s%s", CORE, HEAD); k += sprintf(lg + k, FORK, 1); k += sprintf(lg + k, LAT, 1);
    k += SelfTestWindow(lg + k, 310, 89, "15.3", 15); k += sprintf(lg + k, DRAWS, 2); k += sprintf(lg + k, FORK, 2); k += sprintf(lg + k, CARD, "now", 30); k += sprintf(lg + k, "hitch: frame 1 took 90 ms: draws=4100 x\r\n");
    k += SelfTestWindow(lg + k, 1700, 89, "15.3", 63); k += sprintf(lg + k, DRAWS, 3); k += sprintf(lg + k, FORK, 3); k += sprintf(lg + k, PADS, 1, 2); k += sprintf(lg + k, LAT, 2); k += sprintf(lg + k, CARD, "tight", 60);
    k += SelfTestWindow(lg + k, 1890, 89, "15.3", 63); k += sprintf(lg + k, DRAWS, 4); k += sprintf(lg + k, FORK, 4); k += sprintf(lg + k, CARD, "failed", 61); k += sprintf(lg + k, CARD, "tight", 90);
    k += SelfTestWindow(lg + k, 4000, 50, "15.3", 63); k += sprintf(lg + k, CARD, "now", 120);
    k += SelfTestWindow(lg + k, 320, 89, "15.3", 15); k += sprintf(lg + k, PADS, 3, 4); k += sprintf(lg + k, LAT, 3); k += sprintf(lg + k, FORK, 5); sprintf(lg + k, "latency: n 4, out");
    SelfTestWindow(text, 1890, 89, "15.3", 63);
    n = sprintf(want, "launcher: whole game: 3 of 5 windows of 30 seconds are fights | FPS median 54, lowest 49, highest 114 | 1%% low 31.5 ms median, 80.0 ms all fights | main graphics thread 89%% | 1890 draws a frame\n");
    n += SelfTestTake(want + n, text, "gt-where: "); n += SelfTestTake(want + n, text, "gt-time: "); n += SelfTestTake(want + n, text, "gt-threads: "); n += SelfTestTake(want + n, text, "gt-cache: ");
    n += SelfTestTake(want + n, text, "gt-buffers: "); n += SelfTestTake(want + n, text, "gt-fork: "); n += SelfTestTake(want + n, text, "gt-fork2: "); n += SelfTestTake(want + n, HEAD, "memroutes: ");
    n += sprintf(want + n, "launcher: card-memory lines in this run: 2 tight, 1 failed\n");
    n += SelfTestTake(want + n, strstr(lg, "now at 120s") - 13, "card-memory: "); n += SelfTestTake(want + n, lg, "latency: n 3,"); n += SelfTestTake(want + n, text, "gt-stops: ");
    n += SelfTestTake(want + n, text, "gt-draw: "); n += SelfTestTake(want + n, HEAD, "windows-sched: "); sprintf(got, PADS, 3, 4); n += SelfTestTake(want + n, got, "pad-player 1: "); n += SelfTestTake(want + n, got, "pad-player 2: ");   /* the newest */
    n += SelfTestTake(want + n, CORE, "core reserve: ");
    n += SelfTestTake(want + n, text, "gt-frame: "); n += SelfTestTake(want + n, text, "gt-frame-passes: "); n += SelfTestTake(want + n, text, "gt-frame-shaders: "); n += SelfTestTake(want + n, text, "gt-frame-steps: ");
    n += SelfTestTake(want + n, lg, "fork-draws: forks=3 "); n += SelfTestTake(want + n, lg, "fork-runs: s=5.0 frames=3 ");
    want[n - 1] = 0;
    if (SelfTestFind(lg, &m) != MW_EXTRA - 4 || m.none) return 9240;           /* all kinds but those of a speed-up in testing (tries_test.inc) */
    if (MeasureText(&m, NML, 1, text) != (int)strlen(want) || strcmp(text, want)) return 9240;
    {   int rows = 0; for (int x = 0; x < NML; x++) { const int i = MeasureRow(x, NML); rows |= 1 << i; if (strncmp(MEASURES[i].start, x == 5 ? "gt-fork:" : x == NML - 1 ? "fork-runs:" : "", x == 5 ? 8 : x == NML - 1 ? 10 : 0)) return 9240; }
        if (rows != (1 << NML) - 1) return 9240; }                         /* each row has its place */
    IssueUrl(url, FIELDS, lg, 0, &m);                                     /* all of it is over LINKMEASURE: the last lines went */
    if ((n = SelfTestLink(url, L"&measure=", got, sizeof got)) < 0 || wcslen(url) > LINKMAX || UrlMeasure(got, NULL) + 9 > LINKMEASURE) return 9241;
    SelfTestWindow(text, 1890, 89, "15.3", 63);                           /* the link has the order of MEASURES, and no line about the whole game */
    n = SelfTestTake(want, text, "gt-where: "); n += SelfTestTake(want + n, text, "gt-cache: "); n += SelfTestTake(want + n, text, "gt-buffers: "); n += SelfTestTake(want + n, HEAD, "memroutes: ");
    n += sprintf(want + n, "launcher: card-memory lines in this run: 2 tight, 1 failed\n"); n += SelfTestTake(want + n, strstr(lg, "now at 120s") - 13, "card-memory: "); want[n - 1] = 0;
    strcat(want, "\nlauncher: no room here for latency, gt-stops, gt-draw, windows-sched, fork-runs (see report.txt)");
    if (strcmp(got, want)) return 9241;
    if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strcmp(got, "Long frames: 1 in play, 0 while loading\nhitch: frame 1 took 90 ms: draws=4100 x")) return 9241;

    /* no measuring lines: no field, and the link is the one from before there was one */
    if (SelfTestFind("", &m) || SelfTestFind("Fork build x\r\ngt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\r\nlatency-order: n 1\r\n latency: n 1\r\nfork-draws: the second\r\ncore reserve: 1\r\ngt-fork2: handed=1/1 both-prepared=1\r\ngt-stops: stops=1\r\ncard-memory: x\r\n", &m)) return 9242;
    sprintf(lg, "a\r\nhitch: frame 7 took 90 ms: draws=4100 x\r\n%s", CRASH);
    IssueUrl(url, FIELDS, lg, 1, NULL);
    if (wcscmp(url, REPO_URL L"/issues/new?template=bug_report.yml&launcher=Launcher%3A%20v1.4-test1%20%28public%29&gpu=Card%2C%208%20GB&cpu=CPU&windows=Windows%2011&game=PPSA23566%2001.006.000&settings=High"
        L"&error=a%0Ahitch%3A%20frame%207%20took%2090%20ms%3A%20draws%3D4100%20x%0A---%20Error%20---%0Ait%20failed&hitches=Long%20frames%3A%201%20in%20play%2C%200%20while%20loading%0A"
        L"hitch%3A%20frame%207%20took%2090%20ms%3A%20draws%3D4100%20x")) return 9242;

    /* which 30 seconds count */
    {   static const struct { int draws, cpu, parts, more; const char *all, *say; } ONE[] = {   /* more: parts of a menu in front */
            { 1500, 89, 7, 7, "15.3", NULL }, { 1499, 89, 7, 7, "15.3", "2 few draws" }, { 1800, 69, 7, 7, "15.3", "1 few draws, 1 no core" }, { 1800, 70, 7, 7, "15.3", NULL },
            { 1800, 89, 4, 4, "15.3", NULL }, { 1800, 89, 5, 7, "15.3", "1 not whole, 1 few draws" }, { 1800, 89, 6, 7, "15.3", "1 not whole, 1 few draws" }, { 1800, 89, 5, 5, "15.3", NULL },
            { 1800, 89, 7, 7, "15.4", NULL }, { 1800, 89, 7, 7, "15.5", "the marks contradict each other" }, { 1800, 89, 7, 7, "5.0", "the marks contradict each other" } };
        for (int i = 0; i < (int)(sizeof ONE / sizeof ONE[0]); i++) {
            k = SelfTestWindow(lg, 200, 89, "15.3", ONE[i].more); SelfTestWindow(lg + k, ONE[i].draws, ONE[i].cpu, ONE[i].all, ONE[i].parts);
            if (!SelfTestFind(lg, &m) || m.none != (ONE[i].say != NULL)) return 9243;
            MeasureText(&m, NML, 1, text);
            n = ONE[i].say ? sprintf(want, "launcher: no 30 seconds of this run count as evidence (%s), these are the heaviest\ngt-where: ", ONE[i].say) : sprintf(want, "gt-where: ");
            const char *const behind1 = strchr(text, '\n') + 1;           /* the whole game stands in front */
            if (strncmp(text, "launcher: whole game: ", 22) || !strstr(text, ONE[i].draws >= MFIGHT ? "1 of 2 windows of 30 seconds are fights | FPS median 54, lowest 54, highest 54 | main graphics thread " : "?") || strncmp(behind1, want, (size_t)n)) return 9243;
            sprintf(want, "| draws=%d disp", ONE[i].draws); if (!strstr(text, want)) return 9243;
        }
        SelfTestWindow(lg, 1900, 89, "15.3", 7); memcpy(strstr(lg, "idle=9.0"), "idle=19.", 8);                                    /* 19. is no number: not a whole line */
        if (SelfTestFind(lg, &m) || m.refused[MR_WHOLE] != 1) return 9243;
        SelfTestWindow(lg, 1900, 89, "15.3", 7); memcpy(strstr(lg, "cap=0.0"), "cap=9.9", 7);                                      /* 9.0 + 0.7 + 9.9: this thread is not the limit */
        if (!SelfTestFind(lg, &m) || m.none) return 9243;
        memcpy(strstr(lg, "join=4.6 cap=9.9"), "join=4 cap=10.30", 16);
        if (!SelfTestFind(lg, &m) || !m.none || m.refused[MR_LIMIT] != 1) return 9243;
    }

    /* 30 seconds in which the draw workers were given up are none that counts, one without them that is lighter does; and what says that they were */
    {   k = SelfTestWindow(lg, 1900, 89, "15.3", 31); n = k; k += SelfTestWindow(lg + k, 2500, 89, "15.3", 31); memcpy(strstr(lg + n, "workers=2 off=0"), "workers=1 off=1", 15);
        if (!SelfTestFind(lg, &m) || m.none || m.refused[MR_LOST] != 1 || !strstr(m.l[MW_WHERE], "draws=1900 ") || !m.l[SelfTestRow("gt-fork")] || m.l[SelfTestRow("gt-fork")] >= lg + n || m.heavy[1][0].l[0] != lg || m.heavy[1][1].l[0]) return 9313;
        if (!SelfTestFind(lg + n, &m) || !m.none) return 9313;           /* no others: the heaviest there is, and why */
        MeasureText(&m, NML, 1, text); if (!strstr(text, "\nlauncher: no 30 seconds of this run count as evidence (1 workers lost), these are the heaviest\ngt-where: ")) return 9313;
        SelfTestWindow(lg + n, 1499, 89, "15.3", 31); memcpy(strstr(lg + n, "workers=2 off=0"), "workers=1 off=1", 15); if (!SelfTestFind(lg + n, &m) || m.refused[MR_LOST] || m.refused[MR_DRAWS] != 1) return 9313;      /* a menu is a menu */
        static const struct { const char *log; int lost; } LOST[] = { { "", 0 }, { "x\n", 0 }, { "a\nfork-draws: the second drawing thread does not come back (stopping for: -; its last wait: none). x\r\nb\n", 1 }, { "fork-draws: the second drawing thread does not come back", 0 },
            { "gt-fork: s=30.0 frames=1 draws=2 workers=1 off=1 given=0 | now=0/0\n", 1 }, { "gt-fork: s=30.0 frames=1 draws=2 workers=2 off=0 given=0 | now=0/0\n", 0 }, { "gt-fork: s=30.0 frames=1 draws=2 workers=1 off=1", 0 },
            { "x fork-draws: the second drawing thread does not come back\nfork-draws: forks=1 off=1\ngt-fork2: off=1\n", 0 }, { "fork-draws: the worker does not come back (window open, stopping for: submit)\n", 0 } };      /* the last one: before 1.3.5's hotfix the game ended there */
        for (int i = 0; i < (int)(sizeof LOST / sizeof LOST[0]); i++) if (WorkersLost(LOST[i].log, strlen(LOST[i].log)) != LOST[i].lost) return 9313;
    }

    /* the whole game: windows in any order, without the new lines (test 7), a window without a frame, and only menus */
    {   static const struct { int draws[6], parts[6]; const char *more, *want; } WHOLE[] = {
            { { 300, 1750, 1400, 350, 2100, 1050 }, { 63, 63, 63, 63, 63, 63 }, "", "launcher: whole game: 4 of 6 windows of 30 seconds are fights | FPS median 45, lowest 30, highest 60 | 1% low 26.2 ms median, 21.0 ms all fights | main graphics thread 89% | 1575 draws a frame" },
            { { 1750, 999 }, { 15, 15 }, "", "launcher: whole game: 1 of 2 windows of 30 seconds are fights | FPS median 54, lowest 54, highest 54 | main graphics thread 89% | 1750 draws a frame" },
            { { 350, 700 }, { 63, 63 }, "", "launcher: whole game: no fight in 2 windows of 30 seconds | FPS median 15, lowest 10, highest 20 | 1% low 8.8 ms median | main graphics thread 89% | 525 draws a frame" },
            { { 1750 }, { 63 }, "gt-where: first=1 cpu=80 draws=1200 fps=50 looks=1\r\ngt-time: n=0 | fights=1 n=9 fps=99.0 p99=70.0 max=70.0\r\n",
              "launcher: whole game: 2 of 2 windows of 30 seconds are fights | FPS median 50, lowest 50, highest 50 | 1% low 29.2 ms median, 70.0 ms all fights | main graphics thread 84% | 1475 draws a frame" } };
        for (int i = 0; i < (int)(sizeof WHOLE / sizeof WHOLE[0]); i++) {
            for (k = 0, n = 0; n < 6 && WHOLE[i].draws[n]; n++) k += SelfTestWindow(lg + k, WHOLE[i].draws[n], 89, "15.3", WHOLE[i].parts[n]);
            strcpy(lg + k, WHOLE[i].more); SelfTestFind(lg, &m);
            if (strcmp(m.game, WHOLE[i].want) || strlen(m.game) >= 290) return 9243;
        }
        for (k = 0, n = 0; n < MBLOCKS + 20; n++) k += sprintf(lg + k, "gt-where: first=1 draws=%d looks=1\r\n", n % 2 ? 1100 : 9);      /* more than there is room for */
        SelfTestFind(lg, &m); if (strcmp(m.game, "launcher: whole game: 500 of 1000 windows of 30 seconds are fights | 1100 draws a frame")) return 9243;
        if (SelfTestFind("gt-where: on\r\ngt-time: n=5 fps=9.0 | fights=0\r\n", &m) || m.game[0]) return 9243;
    }

    /* only whole lines of the engine: none with another line in it, with a path, or with what a player wrote */
    {   static const char *const NO[] = { "latency: n 1, out 0 C:\\Users\\Name\\x\r\n", "latency: n 1, out \"x\"\r\n", "card-memory: now at 5s C:/Users/Name\r\n", "latency: n 1, out 0",
            "windows-sched: power saving off: asked; KYTY_WIN_POWER=Name not understood, use 0 or 1\r\n", "memroutes: v=1 a_b\r\n", " memroutes: v=1\r\n", "fork-runs: s=5.0 frames=2\r\n", "latency: n 1, na\xC3\xAFve\r\n",
            "gt-where: first=1 draws=1800 Name looks=1\r\n", "gt-where: first=1 draws=1800 looks=1latency: n 1\r\n", "gt-where: first=1 draws=1800 look\r\n", "gt-where: first=1 draws= looks=1\r\n", "gt-where: first=1  looks=1\r\n",
            "gt-where: first=1 draws=1800 a1=2 looks=1\r\n", "latency: n 1&error=2\r\n", "latency: n 1%20\r\n", "latency: n 1#\r\n" };
        for (int i = 0; i < (int)(sizeof NO / sizeof NO[0]); i++) if (SelfTestFind(NO[i], &m)) return 9244;
        k = SelfTestWindow(lg, 1900, 89, "15.3", 1); k += sprintf(lg + k, "Name\r\n"); SelfTestWindow(lg + k, 200, 89, "15.3", 7);   /* the menu's lines are not the fight's */
        *strstr(lg + k, "gt-where") = 'x';
        if (!SelfTestFind(lg, &m) || !m.l[MW_CACHE] || m.l[MW_BUFFERS] || m.l[SelfTestRow("gt-stops")]) return 9244;
        k = SelfTestWindow(lg, 1900, 89, "15.3", 1); SelfTestWindow(lg + k, 200, 89, "15.3", 1);                                 /* 30 seconds whose first line is lost */
        memmove(lg + k, strstr(lg + k, "gt-cache"), strlen(strstr(lg + k, "gt-cache")) + 1);
        if (!SelfTestFind(lg, &m) || m.l[MW_CACHE] != strstr(lg, "gt-cache")) return 9244;
        k = SelfTestWindow(lg, 1900, 89, "15.3", 0); k += sprintf(lg + k, "Name\r\n"); SelfTestWindow(lg + k, 200, 89, "15.3", 1);
        memmove(lg + k, strstr(lg + k, "gt-cache"), strlen(strstr(lg + k, "gt-cache")) + 1);                                      /* behind another line it belongs to nobody */
        if (!SelfTestFind(lg, &m) || m.l[MW_CACHE] || !m.none) return 9244;
        k = SelfTestWindow(lg, 1900, 89, "15.3", 3); k += sprintf(lg + k, "gt-new: a=1 b\r\n"); SelfTestWindow(text, 1900, 89, "15.3", 4);  /* a kind of line that a newer engine puts in between */
        strcpy(lg + k, strstr(text, "gt-stops")); if (!SelfTestFind(lg, &m) || m.none || !m.l[SelfTestRow("gt-stops")]) return 9244;
        for (int parts = 0; parts < 64; parts++) {                        /* the log ends inside its only write */
            SelfTestWindow(lg, 1900, 89, "15.3", parts);
            if (!SelfTestFind(lg, &m) || m.none != ((parts & 3) != 3 && !(parts & 60))) return 9244;
            if (!m.l[SelfTestRow("gt-fork")] != !(parts & 16) || !m.l[SelfTestRow("gt-fork2")] != !(parts & 16)) return 9244;   /* an engine without them is taken as it is */
            for (int i = 0; i < 6; i++) if (!m.l[MW_TIME + i] != !(parts & 32)) return 9244;
        }
        for (int i = 0; i < 2; i++) {                                     /* one of the two cut short, or with something else in it: that one stays out, the rest counts */
            k = SelfTestWindow(lg, 1900, 89, "15.3", 31); char *at = strstr(lg, i ? "both-prepared=" : "sync-compute=");
            memcpy(at, "C:/Users/Name", 13); if (!SelfTestFind(lg, &m) || m.none || m.l[SelfTestRow("gt-fork")] != (i ? strstr(lg, "gt-fork: ") : NULL) || m.l[SelfTestRow("gt-fork2")] != (i ? NULL : strstr(lg, "gt-fork2: "))) return 9244;
        }
        k = SelfTestWindow(lg, 1900, 89, "15.3", 15); lg[k++] = 0; lg[k++] = '\n'; k += SelfTestWindow(lg + k, 2100, 89, "15.3", 15);                 /* a letter 0 does not end the search */
        if (!MeasureFind(lg, (size_t)k, &m) || !strstr(m.l[MW_WHERE], "draws=2100")) return 9244;
        for (k = n = 0; n < 1100; n++) k += sprintf(lg + k, "card-memory: tight at 1\r\ncard-memory: failed at 1\r\n");                       /* many: the text has room */
        if (!SelfTestFind(lg, &m) || strcmp(m.cards, "launcher: card-memory lines in this run: 1100 tight, 1100 failed")) return 9244;
        /* a request that was rescued is no failure */
        if (!SelfTestFind("card-memory: rescued at 20s, 5990 of 7168 MiB, emptied 12 idle, 3 kept, retry ok: cached buffers 812; freed 1576\r\ncard-memory: tight at 1\r\n", &m) ||
            strcmp(m.cards, "launcher: card-memory lines in this run: 1 tight, 0 failed")) return 9244;
        memset(&m, 0x7F, sizeof m); if (snprintf(NULL, 0, "%s lines in this run: %d tight, %d failed", "launcher: card-memory", INT_MIN, INT_MIN) >= (int)sizeof m.cards) return 9244;
    }

    /* three heaviest windows of a game: the one that is whole, and two more */
    {   static const struct { int draws[6], cpu[6], parts[6], want[4], none; } GAME[] = {
            { { 1600, 2100, 1700, 310, 4000, 1890 }, { 89, 89, 89, 89, 50, 89 }, { 31, 31, 31, 31, 31, 31 }, { 1890, 1700 }, 0 },          /* neither the menu nor the one without a core */
            { { 1890, 2100, 1700, 1600, 1890, 1500 }, { 89, 89, 89, 89, 89, 89 }, { 31, 31, 31, 31, 31, 31 }, { 1890, 1890 }, 0 },         /* two of the same weight are two */
            { { 1600, 2100, 1700, 310, 2500, 1890 }, { 89, 89, 89, 89, 89, 89 }, { 31, 31, 31, 31, 15, 31 }, { 2100, 1890, 1700 }, 0 },    /* the whole one has no such lines */
            { { 310, 2100, 330, 320, 340, 0 }, { 89, 89, 89, 89, 89, 0 }, { 31, 15, 31, 31, 31, 0 }, { 340, 330, 320 }, 0 },               /* a menu is none that counts: see below */
            { { 310, 330, 320, 0, 0, 0 }, { 89, 89, 89, 0, 0, 0 }, { 31, 31, 31, 0, 0, 0 }, { 320, 310 }, 1 },                              /* nothing counts: the heaviest of all, as for the whole one */
            { { 1890, 0, 0, 0, 0, 0 }, { 89, 0, 0, 0, 0, 0 }, { 31, 0, 0, 0, 0, 0 }, { 0 }, 0 } };
        for (int g = 0; g < (int)(sizeof GAME / sizeof GAME[0]); g++) for (int room = 0; room < 3; room++) {
            int size = 0, one = 0, windows = 0;
            for (k = 0, n = 0; n < 6 && GAME[g].draws[n]; n++) { k += SelfTestWindow(lg + k, GAME[g].draws[n], GAME[g].cpu[n], "15.3", GAME[g].parts[n]); k += sprintf(lg + k, "x\r\n"); }
            if (!SelfTestFind(lg, &m) || m.none != GAME[g].none) return 9244;
            while (g != 3 && windows < 4 && GAME[g].want[windows]) windows++;
            for (want[0] = 0, n = 0; n < windows; n++) {
                char at[60]; sprintf(at, "| draws=%d disp", GAME[g].want[n]);
                const int first = size; SelfTestWindow(got, GAME[g].want[n], 89, "15.3", 31);
                if (!strstr(got, at)) return 9244;
                size += SelfTestTake(want + size, got, "gt-where: "); size += SelfTestTake(want + size, got, "gt-fork: "); size += SelfTestTake(want + size, got, "gt-fork2: ");
                if (!n) one = size - first;
            }
            /* all the room there is, one letter too little (the lightest goes), and one too little for a single one */
            n = MeasureForks(&m, room == 0 ? size : room == 1 ? size - 1 : one - 1, text);
            if (room == 1 && size) { char *cut = want; for (int w = 0, x = 0; x < 3 * (windows - 1); x++) { cut = strchr(cut, '\n') + 1; (void)w; } *cut = 0; }
            if (room == 2) want[0] = 0;
            if (n != (int)strlen(want) || strcmp(text, want)) return 9244;
        }
    }

    /* less and less room, without a crash: the third and the second long frame give way to the three lines; whole lines, the last one goes first */
    for (int pad = 0, seen = 0, given = 0; pad < 420; pad++) {
        for (n = 0; n < NLINKFIELDS; n++) full[n] = FIELDS[n];
        for (n = 0; n < pad; n++) big[n] = L'('; big[n] = 0; full[5] = big;
        k = sprintf(lg, "%s", HEAD);
        for (int i = 0; i < 4; i++) k += sprintf(lg + k, "hitch: frame %d took 90 ms: draws=4100 shader 61.0ms n=2 no-work 11.0ms n=2 mostly: building a shader\r\n", i);
        k += SelfTestWindow(lg + k, 1890, 89, "15.3", 15); k += sprintf(lg + k, LAT, 3); sprintf(lg + k, CARD, "now", 120);
        SelfTestFind(lg, &m); IssueUrl(url, full, lg, 0, &m); IssueUrl(plain, full, lg, 0, NULL);
        if (wcslen(url) > LINKMAX || wcsstr(plain, L"&measure=") || wcsncmp(url, plain, (size_t)(wcsstr(plain, L"&hitches=") - plain) + 9)) return 9245;
        n = SelfTestLink(url, L"&measure=", got, sizeof got);
        if (n == -2) return 9247;
        const int given1 = SelfTestFrames(url, plain, &m, n > 0 && strstr(got, "\ngt-buffers: ") != NULL), base = (int)(n >= 0 ? wcsstr(url, L"&measure=") - url : (int)wcslen(url));
        if (given1 < 0) return 9247;
        given += given1;
        for (all = NML; all >= 0; all--) {                                /* the most that fits, and nothing else */
            if (all && !m.l[all - 1]) continue;
            MeasureText(&m, all, 1, text);
            if (n >= 0 && !strcmp(text, got)) break;
            if (base + UrlMeasure(text, NULL) + 9 <= LINKMAX && UrlMeasure(text, NULL) + 9 <= LINKMEASURE) return 9247;
            if (all != MW_NEED) continue;
            MeasureText(&m, all, 0, text);                                /* the three, and only how many are left out */
            if (n >= 0 && !strcmp(text, got) && strstr(got, "\nlauncher: 7 more in report.txt")) { seen |= 1 << NML; break; }
            if (base + UrlMeasure(text, NULL) + 9 <= LINKMAX) return 9247;
        }
        if (n >= 0 && all < 0) return 9247;
        if (n >= 0) seen |= 1 << all;
        if (pad == 0 && !(n > 0 && !strncmp(got, "gt-where: ", 10) && strstr(got, "\ngt-buffers: "))) return 9247;
        if (pad == 419 && (!(seen & (seen - 1)) || !(seen & 1 << NML) || !given)) return 9247;              /* there were several lengths */
    }
    /* the same with a real PC, 3 long frames, a short and a long list of cheats: the three lines are there, and the longest frame */
    for (int cheats = 0; cheats < 2; cheats++) {
        static const wchar_t *const PC[NLINKFIELDS] = { L"Launcher: v1.4-test1 (public)", L"NVIDIA GeForce RTX 5060, 8 GB, driver 566.36 (32.0.15.6636)", L"AMD Ryzen 5 1600 Six-Core Processor (12 threads)",
            L"Windows 11 24H2 (build 26100)", L"PPSA23566 01.006.000", L"High  \x00B7  PS5 Pro \x00B7 DLSS Quality \x00B7 1440p  \x00B7  60 FPS  \x00B7  Fullscreen  \x00B7  Cheats: Money" };
        for (n = 0; n < NLINKFIELDS; n++) full[n] = PC[n];
        if (cheats) { _snwprintf(big, 420, L"%s, Weekly points, No injuries, Unlock everything, Gear for everyone, No crowd, Pace, Longer fights, Max stamina for both fighters", PC[5]); full[5] = big; }
        k = sprintf(lg, "%s", HEAD); k += SelfTestWindow(lg + k, 1890, 89, "15.3", 15); k += sprintf(lg + k, LAT, 3); k += sprintf(lg + k, FORK, 1);
        for (int i = 0; i < 3; i++) k += sprintf(lg + k, "hitch: frame 895%d took 92 ms: draws=1846 other 91.0ms card-busy 17.5ms write-faults 1.2ms n=56 upload-wait 0.7ms n=2 no-work 0.1ms n=2 upload=5MiB mostly: drawing and other work\r\n", i);
        SelfTestFind(lg, &m); IssueUrl(url, full, lg, 0, &m); IssueUrl(plain, full, lg, 0, NULL);
        if (SelfTestLink(url, L"&measure=", got, sizeof got) < 0 || strncmp(got, "gt-where: ", 10) || !strstr(got, "\ngt-cache: ") || !strstr(got, "\ngt-buffers: ") || wcslen(url) > LINKMAX) return 9249;
        if (SelfTestLink(url, L"&hitches=", got, sizeof got) < 0 || strncmp(got, "Long frames: 3 in play, 0 while loading\nhitch: frame 8950 ", 58) || SelfTestFrames(url, plain, &m, 1) != 1) return 9249;
    }

    /* after a crash "End of the log" is the one without the field, letter for letter. The endings are as the engine writes them */
    {   static const char OTHER[] = "TextureCache: extent differs #1 addr=0x12b0329000 req=256x256 cached=256x256\r\n";
        static const char STACK[] = "stack: 0x7ff7a1b20000 0x7ff7a1b21357 0x7ff7a1b226ae 0x7ff7a1b23a05 0x7ff7a1b24d5c 0x7ff7a1b260b3 0x7ff7a1b2740a 0x7ff7a1b28761 0x7ff7a1b29ab8 0x7ff7a1b2ae0f 0x7ff7a1b2c166 0x7ff7a1b2d4bd 0x7ff7a1b2e814\r\nPlease send this report\r\n";
        static const char LOST[] = "gpu-last: new shaders, oldest first: draw ps=600d000000000000 vs=1111222233334444 n=5120, dispatch cs=3f91ba716ed23ce2\r\ngpu-last: oldest: draw ps=9e3779b97f4a7c15 vs=a6eaf652ba3f2e1d x3 n=36\r\n"
            "gpu-last: finished tick 1201, submitted 1203: 523 draws, 90 dispatches, 41 other unfinished\r\ngpu-last: newest: dispatch cs=3f91ba716ed23ce2 x3, dispatch cs=a15a40b7ef87c0cd x3 +343 more\r\ngpu-wait: tick 88231 not reached after 5000 ms\r\n"
            "--- Build ---\r\nv1.4-test1\r\n--- Fatal Error ---\r\nError: condition (result == vk::Result::eErrorDeviceLost) is true in D:\\a\\K\\K\\src\\graphics\\masterSemaphore.cpp:410\r\n";
        static const struct { const char *text, *more; int stack; const char *see[3]; } END[] = {
            { "--- Error ---\r\nit failed\r\n", "", 0, { "it failed" } },
            { "--- Build ---\r\nv1.4-test1\r\n--- Fatal Error ---\r\nNot implemented (x) in D:\\a\\K\\K\\src\\graphics\\streamBuffer.cpp:410\r\n", "", 1, { "streamBuffer.cpp:410", "stack: 0x7ff7a1b20000" } },
            { "--- Error ---\r\nshader info collection failed: the shader writes a buffer whose address is not known at this point:\r\n  pc 0x0100: buffer_store_dword v0, s[0:3], 0x0 offen idxen: descriptor from s_load_dwordx4\r\n"
              "  pc 0x0108: buffer_store_dword v1, s[4:7], 0x10 offen idxen: descriptor from s_load_dwordx4\r\n  pc 0x0110: buffer_store_dword v2, s[8:11], 0x20 offen idxen: descriptor from s_load_dwordx4\r\n",
              "CAUSE: no descriptor for set 3 binding 17 in D:\\a\\K\\K\\src\\graphics\\ShaderInfoCollection.cpp:13\r\n", 1, { "CAUSE: no descriptor", "stack: 0x7ff7a1b20000" } },
            { "\r\nLast words (round 125): an exception that nothing handled on thread 8812 (Thread_Gpu), exception 0xc0000005, access violation, at 0x00007ff7a1b2c3d4 kyty_emulator.exe+0x12c3d4\r\n  a read of 0x0000000000000028\r\n--- Stack of that thread ---\r\n"
              "  #0  0x00007ff7a1b20000 kyty_emulator.exe+0x120000 Libs::Graphics::TextureCache::FindTexture+0x5\r\n  #1  0x00007ff7a1b21357 kyty_emulator.exe+0x121357 Libs::Graphics::RenderDraw::BindImages+0xc\r\n"
              "  #2  0x00007ff7a1b226ae kyty_emulator.exe+0x1226ae Libs::Graphics::RenderDraw::Record+0x13\r\n  #3  0x00007ff7a1b23a05 kyty_emulator.exe+0x123a05 Libs::Graphics::CommandProcessor::DrawIndex+0x1a\r\n",
              "The process ends now (Windows ends it after this report).\r\n", 0, { "#0  0x", "#3  0x" } },
            { "freeze: no new frame for 12 s (a long loading screen does that, too)\r\nthread-stacks: no new frame\r\n  Thread_Gpu: ntdll.dll+0x9f1e4 < KERNELBASE.dll+0x4a2ee < Libs::Graphics::MasterSemaphore::Wait+0x8a < Libs::Graphics::CommandScheduler::Finish+0x41\r\n"
              "  Thread_Present: ntdll.dll+0x9f1e4 < nvoglv64.dll+0xd12f00 < Libs::Graphics::Presenter::Present+0x3b1\r\n", "  GpuReadback: ntdll.dll+0x9f1e4 < KERNELBASE.dll+0x4a2ee < Libs::Graphics::Readback::Run+0x71\r\n"
              "  DrawWorker0: ntdll.dll+0x9f1e4 < Common::Semaphore::Wait+0x15 < Libs::Graphics::DrawForker::Worker+0x90\r\n", 0, { "Thread_Gpu: ntdll", "Thread_Present: ", "DrawWorker0: " } },
            { "vkQueueSubmit failed: result=eErrorDeviceLost tick=88231\r\ngpu-checkpoint: stage=TopOfPipe checkpoint=918273 zone=draw key=9e3779b97f4a7c15\r\ndevice-fault: result=0 addresses=1 vendors=1 description=Unknown fault\r\n"
              "device-fault-address: type=eReadInvalid address=0x00000011c1580000 precision=0x1000\r\n", LOST, 1, { "vkQueueSubmit failed", "device-fault-address: ", "gpu-last: new shaders" } },
            { "", LOST, 1, { "gpu-last: new shaders", "gpu-last: finished", "gpu-last: newest" } },
            { "card-memory: failed at 812s, 7090 of 7168 MiB, limit 5760: cached buffers 812 textures 2310 targets 1030 driver 70; spilled 96; PC 1180\r\nCannot allocate image: result=eErrorOutOfDeviceMemory size=0x870000 1920x1080 fmt=37\r\n",
              "--- Error ---\r\nfailed to create image: ErrorOutOfDeviceMemory, size=0x870000 usage=7 in D:\\a\\K\\K\\src\\graphics\\textureCache.cpp:138\r\n", 1, { "card-memory: failed at 812s", "Cannot allocate image", "failed to create image" } } };
        int with = 0, elsewhere = 0, given = 0;
        for (int c = 0; c < (int)(sizeof END / sizeof END[0]); c++) for (int frames = 0; frames < 4; frames++) for (int fill = 0; fill < 3; fill++) for (int parts = 0; parts < 3; parts++) for (int pad = 0; pad < 420; pad += pad < 12 ? 1 : 37) {
            const int PARTS[3] = { 15, 7, 1 };
            for (n = 0; n < NLINKFIELDS; n++) full[n] = FIELDS[n];
            for (n = 0; n < pad; n++) big[n] = L'('; big[n] = 0; full[5] = big;
            k = sprintf(lg, "%s", HEAD); k += SelfTestWindow(lg + k, 1890, 89, "15.3", PARTS[parts]); k += sprintf(lg + k, LAT, 3); all = sprintf(other, LAT, 3);
            for (int i = 0; i < frames; i++) k += sprintf(lg + k, "hitch: frame 89%d took 92 ms: draws=1846 other 91.0ms card-busy 17.5ms write-faults 1.2ms n=56 mostly: drawing and other work\r\n", i);
            for (int i = 0; i < 6 * fill; i++) k += sprintf(lg + k, "%s", OTHER);
            k += SelfTestWindow(lg + k, 1500, 89, "15.3", PARTS[parts]);
            k += sprintf(lg + k, "%s%s%s", END[c].text, END[c].more, END[c].stack ? STACK : ""); if (fill == 2) SelfTestWindow(lg + k, 200, 89, "15.3", PARTS[parts]);
            SelfTestFind(lg, &m); IssueUrl(url, full, lg, 1, &m); IssueUrl(plain, full, lg, 1, NULL);
            if (wcslen(url) > LINKMAX) return 9245;
            const wchar_t *e = wcsstr(plain, L"&error="), *h = wcsstr(plain, L"&hitches=");
            n = (int)(h ? h - plain : (int)wcslen(plain));
            if (!e || wcsncmp(url, plain, (size_t)n)) return 9246;        /* everything up to "Longest frames" */
            if (wcslen(url) > (size_t)n && url[n] != L'&') return 9246;
            if (SelfTestLink(url, L"&error=", got, sizeof got) < 0 || strstr(got, "gt-")) return 9246;
            for (int i = 0; i < 3 && pad == 0 && END[c].see[i]; i++) if (!strstr(got, END[c].see[i])) return 9246;
            n = SelfTestLink(url, L"&measure=", got, sizeof got);
            if (n == -2) return 9246;
            const int three = n > 0 && strstr(got, "gt-where: ") && strstr(got, "\ngt-cache: ") && strstr(got, "\ngt-buffers: ");
            const int more = (int)wcslen(plain) + 9 + UrlMeasure("launcher: the measurements are in report.txt", NULL);
            if (three) { with++; if (strncmp(got, "gt-where: ", 10) || (parts == 2)) return 9246; }
            else {                                                       /* then the link is the one without the field, and a line when it fits */
                if (wcsncmp(url, plain, wcslen(plain)) || (n >= 0 && strcmp(got, "launcher: the measurements are in report.txt")) || (n >= 0) != (more <= LINKMAX)) return 9246;
                if (n >= 0) elsewhere++;
            }
            n = SelfTestFrames(url, plain, &m, three); if (n < 0) return 9246;
            given += n;
        }
        if (!with || !elsewhere || !given) return 9246;                  /* all three happened */
    }

    /* made-up logs of pieces: whatever stands in them, only whole lines with these starts are copied */
    for (int r = 0; r < rounds; r++) {
        static const char *const START[] = { "gt-where: first=", "gt-cache: ", "gt-buffers: ", "gt-stops: ", "gt-draw: ", "fork-runs: s=", "latency: n ", "card-memory: now at ", "windows-sched: ", "memroutes: v=",
            "gt-fork: ", "gt-fork2: ", "fork-draws: forks=", "core reserve: ", "gt-frame: ", "gt-frame-passes: ", "gt-frame-shaders: ", "gt-frame-steps: ", "gt-time: ", "gt-threads: " };
        enum { STARTS = sizeof START / sizeof START[0] };
        for (k = 0, n = SelfTestNext(12); n > 0; n--) {
            int kind = SelfTestNext(8);
            if (kind < 3) k += SelfTestWindow(lg + k, SelfTestNext(4000), 40 + SelfTestNext(60), "15.3", SelfTestNext(64));
            else if (kind == 3) k += sprintf(lg + k, FORK, n);
            else if (kind == 4) k += sprintf(lg + k, CARD, SelfTestNext(2) ? "now" : "tight", n);
            else if (kind == 5) k += sprintf(lg + k, SelfTestNext(2) ? LAT : DRAWS, n);
            else k += sprintf(lg + k, "%sC:\\Users\\Name%s", START[SelfTestNext(STARTS)], SelfTestNext(2) ? "\n" : "");
            for (int cut = SelfTestNext(6) ? 0 : SelfTestNext(200); cut > 0 && k > 0; cut--) lg[--k] = 0;
        }
        lg[k] = 0;
        all = SelfTestFind(lg, &m);
        IssueUrl(url, FIELDS, lg, r & 1, all ? &m : NULL);
        n = SelfTestLink(url, L"&measure=", got, sizeof got);
        if (wcslen(url) > LINKMAX || n == -2 || (r & 1 ? n >= 0 && !all : (n >= 0) != (all > 0)) || strstr(got, "Name")) return 9248;
        for (char *l = got, *nl; n > 0 && l; l = nl ? nl + 1 : NULL) {
            nl = strchr(l, '\n'); if (nl) *nl = 0;
            int known = !strncmp(l, "launcher: ", 10);
            for (int i = 0; i < STARTS && !known; i++) if (!strncmp(l, START[i], strlen(START[i]))) for (const char *p = lg; (p = strstr(p, l)) != NULL && !known; p++)
                known = (p == lg || p[-1] == '\n') && (p[strlen(l)] == '\r' || p[strlen(l)] == '\n');
            if (!known) return 9248;
        }
    }
    return 0;
}

static void SelfTestWipe(const wchar_t *dir)   /* a test folder with NVIDIA's file names in it, and its bin\x64 */
{
    static const wchar_t *const sub[] = { L"bin\\x64", L"" };
    wchar_t d[MAX_PATH], f[MAX_PATH];
    for (int k = 0; k < 2; k++) {
        JoinPath(d, MAX_PATH, dir, sub[k]);
        for (int i = 0; i < SL_NFILES; i++) { JoinPath(f, MAX_PATH, d, SL_FILES[i].name); DeleteFileW(f); }
        if (k == 0) { RemoveDirectoryW(d); JoinPath(d, MAX_PATH, dir, L"bin"); RemoveDirectoryW(d); }
    }
    JoinPath(f, MAX_PATH, dir, L"package.zip"); DeleteFileW(f);
    RemoveDirectoryW(dir);
}

/* What a start would hand to the engine: every KYTY_ variable, sorted, one per line. */
static int CmpWs(const void *a, const void *b) { return wcscmp(*(wchar_t *const *)a, *(wchar_t *const *)b); }
static void KytyEnv(wchar_t *out, int cap)
{
    wchar_t *e = GetEnvironmentStringsW(), *v[512]; int n = 0, k = 0;
    out[0] = 0;
    if (!e) return;
    for (wchar_t *p = e; *p; p += wcslen(p) + 1) if (!wcsncmp(p, L"KYTY_", 5) && n < 512) v[n++] = p;
    qsort(v, n, sizeof v[0], CmpWs);
    for (int i = 0; i < n && k + (int)wcslen(v[i]) + 2 < cap; i++) k += _snwprintf(out + k, cap - k, L"%s\n", v[i]);
    out[k] = 0;
    FreeEnvironmentStringsW(e);
}
/* The variable's value in KytyEnv's text is exactly this one (NULL: the variable is not there). */
static int EnvIs(const wchar_t *env, const wchar_t *name, const wchar_t *value)
{
    wchar_t line[700]; const size_t k = wcslen(name);
    for (const wchar_t *p = env; *p; p = wcschr(p, L'\n') + 1)
        if (!wcsncmp(p, name, k) && p[k] == L'=') {
            if (!value) return 0;
            _snwprintf(line, 700, L"%s=%s\n", name, value); line[699] = 0;
            return !wcsncmp(p, line, wcslen(line));
        }
    return !value;
}
static int PutText(const wchar_t *path, const char *text)
{
    FILE *f = _wfopen(path, L"wb"); if (!f) return 0;
    fputs(text, f); fclose(f); return 1;
}
static int CountOf(const char *t, const char *what)
{
    int n = 0;
    for (const char *p = t; (p = strstr(p, what)) != NULL; p++) n++;
    return n;
}
/* Folders of this run's own (two self-tests can run at once), and how they go again. */
static const wchar_t *const BASEUP_MADE[] = {
    L"run\\portheon-patch.json", L"run\\kyty_emulator.exe", L"run\\_launcher-patch.json", L"run\\launcher-env.txt", L"run\\play.log",
    L"game\\eboot.bin", L"dlss\\nvngx_dlss.dll", L"fsr\\amd_fidelityfx_loader_vk.dll", L"run", L"game", L"dlss", L"fsr", L"shaders" };
#define BASEUP_FILES 8
static void BaseUpscaleFolders(const wchar_t *root, int make)
{
    const int all = (int)(sizeof BASEUP_MADE / sizeof BASEUP_MADE[0]); wchar_t p[MAX_PATH];
    if (make) CreateDirectoryW(root, NULL);
    for (int i = make ? BASEUP_FILES : 0; i < all; i++) {
        JoinPath(p, MAX_PATH, root, BASEUP_MADE[i]);
        if (make) CreateDirectoryW(p, NULL); else if (i < BASEUP_FILES) DeleteFileW(p); else RemoveDirectoryW(p);
    }
    if (!make) RemoveDirectoryW(root);
}

/* Real starts, up to the start itself: what the option changes in the environment and in the patch file. */
static int BaseUpscaleStarts(const wchar_t *root, const char *miniPatch)
{
    static wchar_t env[2][32768]; static char patch[2][32768];
    wchar_t p[MAX_PATH], loader[MAX_PATH], envTxt[MAX_PATH], fsrDir[MAX_PATH], msg[300];
    LaunchConfig c; ZeroMemory(&c, sizeof c);
    JoinPath(c.runDir, MAX_PATH, root, L"run"); JoinPath(c.gameDir, MAX_PATH, root, L"game"); JoinPath(c.dlssDir, MAX_PATH, root, L"dlss");
    JoinPath(c.shaderDir, MAX_PATH, root, L"shaders"); wcscpy(c.userName, L"Player");
    LaunchFsrDir(&c, fsrDir, MAX_PATH);
    JoinPath(loader, MAX_PATH, fsrDir, L"amd_fidelityfx_loader_vk.dll"); JoinPath(envTxt, MAX_PATH, c.runDir, L"launcher-env.txt");
    JoinPath(p, MAX_PATH, c.runDir, L"portheon-patch.json");  if (!PutText(p, miniPatch)) return 9131;
    JoinPath(p, MAX_PATH, c.runDir, L"kyty_emulator.exe");    if (!PutText(p, "x")) return 9131;
    JoinPath(p, MAX_PATH, c.gameDir, L"eboot.bin");           if (!PutText(p, "x")) return 9131;
    JoinPath(p, MAX_PATH, c.dlssDir, L"nvngx_dlss.dll");      if (!PutText(p, "x")) return 9131;
    JoinPath(p, MAX_PATH, c.runDir, L"_launcher-patch.json");
    for (int up = 0; up < 3; up++) for (int fg = 0; fg < 3; fg++) for (int low = 0; low < 2; low++) {
        /* without AMD's file a card that cannot run DLSS (the build machine's) does not turn DLSS into FSR */
        if (up == 2) { if (!PutText(loader, "x")) return 9131; } else DeleteFileW(loader);
        for (int on = 0; on < 2; on++) {
            int v[NLOPTS]; for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
            v[LO_PRO] = up; v[LO_FG] = fg; v[LO_LOWLAT] = low; v[LO_FSRVER] = 0; v[LO_BASEUP] = on;
            if (LaunchStart(v, &c, msg, 300)) return 9131;
            FILE *f = _wfopen(p, L"rb"); if (!f) return 9131;
            patch[on][fread(patch[on], 1, sizeof patch[on] - 1, f)] = 0; fclose(f);
            KytyEnv(env[on], 32768);
            const wchar_t *e = env[on];
            const int nv = up && fg == 2;
            /* one table for all: what each choice sets, and that nothing else of the upscaler's is there */
            if (!EnvIs(e, L"KYTY_TRINITY_MODE", up && !on ? L"1" : L"0") ||
                !EnvIs(e, L"KYTY_DLSS_DIR", up == 1 ? c.dlssDir : NULL) || !EnvIs(e, L"KYTY_FSR_DIR", up == 2 ? fsrDir : NULL) ||
                !EnvIs(e, L"KYTY_FRAMEGEN_DIR", up && fg == 1 ? fsrDir : NULL) || !EnvIs(e, L"KYTY_DLSSG", nv ? L"1" : NULL) ||
                !EnvIs(e, L"KYTY_DLSSG_DIR", nv || low ? c.dlssDir : NULL) || !EnvIs(e, L"KYTY_LOW_LATENCY", low && !nv ? L"1" : NULL) ||
                !EnvIs(e, L"KYTY_FSR_VERSION", NULL) || !EnvIs(e, L"KYTY_VIDEO_OUT_FHD", L"1")) return on ? 9134 : 9132;
            /* the upscaler's rows: all with an upscaler, none without */
            if (CountOf(patch[on], "{\"name\": \"DLSS: ") != (up ? PRO_MODS : 0)) return on ? 9135 : 9132;
        }
        if (strcmp(patch[0], patch[1])) return 9135;                         /* the option never touches the patch file */
        wchar_t *a = wcsstr(env[0], L"KYTY_TRINITY_MODE=1\n");
        if (a) a[wcslen(L"KYTY_TRINITY_MODE=")] = L'0';                      /* the one difference it makes, */
        if (wcscmp(env[0], env[1])) return up ? 9134 : 9133;                 /* and none without an upscaler */
    }
    /* the switch: the same start from launcher-env.txt with the option off */
    int v[NLOPTS]; for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    DeleteFileW(loader);
    v[LO_PRO] = 1; v[LO_BASEUP] = 1; if (LaunchStart(v, &c, msg, 300)) return 9137;
    KytyEnv(env[1], 32768);
    v[LO_BASEUP] = 0; if (!PutText(envTxt, "KYTY_TRINITY_MODE=0\n") || LaunchStart(v, &c, msg, 300)) return 9137;
    KytyEnv(env[0], 32768);
    return wcscmp(env[0], env[1]) ? 9137 : 0;
}

/* What the engine's log says a run did (gamePatch.cpp, DecideUpscalerMode), and what the launcher makes of it. */
static int BaseUpscaleLog(const wchar_t *root)
{
    static const struct { const char *log; int mode; } LOGS[] = {
        { "Settings: x\nUpscaler without PS5 Pro mode: on (the game's check at 0x3dce919 calls import x)\nTitle profile\n", LUP_BASE },
        { "Game cheat scan: x\nUpscaler without PS5 Pro mode: not found, PS5 Pro mode kept (this copy of the game does not take all of the upscaler's edits)\n", LUP_KEPT },
        { "Title profile PPSA23566: PS5 Pro switches\n", LUP_UNKNOWN } };
    int v[NLOPTS]; wchar_t sum[220];
    for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 1; v[LO_DLSS] = 3; v[LO_OUTPUT] = OUT_1080; v[LO_BASEUP] = 1;
    for (int k = 0; k < 3; k++) {
        LaunchSession s; ZeroMemory(&s, sizeof s);
        JoinPath(s.logFile, MAX_PATH, root, L"run\\play.log"); if (!PutText(s.logFile, LOGS[k].log)) return 9131;
        s.ran = LRISK_SAVED | LRISK_DLSS | LRISK_BASEUP;
        ReadUpscalerMode(&s);
        if (LaunchUpscalerMode(LOGS[k].log) != LOGS[k].mode || s.upMode != LOGS[k].mode) return 9136;
        if (s.ran != (LRISK_SAVED | LRISK_DLSS | (unsigned)(LOGS[k].mode == LUP_KEPT ? 0 : LRISK_BASEUP))) return 9136;   /* a run that kept PS5 Pro mode did not use it */
        LaunchLastStartText(&s, sum, 220);
        if (wcscmp(sum, LOGS[k].mode == LUP_BASE ? L"Last start: DLSS on base PS5." : LOGS[k].mode == LUP_KEPT ? L"Last start: PS5 Pro mode kept, this game's code was not recognised." : L"")) return 9136;
        LaunchFormatSummaryRan(v, s.upMode, sum, 220);
        if (!wcsstr(sum, LOGS[k].mode == LUP_BASE ? L"  \x00B7  Base PS5 \x00B7 DLSS Performance" : LOGS[k].mode == LUP_KEPT ? L"  \x00B7  PS5 Pro \x00B7 DLSS Performance"
                                                  : L"  \x00B7  DLSS Performance \x00B7 1080p \x00B7 without PS5 Pro if possible")) return 9136;
    }
    v[LO_BASEUP] = 0;
    LaunchFormatSummaryRan(v, LUP_BASE, sum, 220); if (!wcsstr(sum, L"PS5 Pro \x00B7 DLSS")) return 9136;   /* the option is off now */

    /* DLSS or FSR ended the game while it started: the option is named, and nobody who had PS5 Pro mode off is told to turn it off */
    for (int fsr = 0; fsr < 2; fsr++) for (int k = 0; k < 3; k++) {
        char log[600]; wchar_t w[240];
        sprintf(log, "%s%s", LOGS[k].log, fsr ? "FSR: starting AMD's FSR\n" : "DLSS: starting NVIDIA's DLSS\n");
        if (LaunchCrashReason(log, w, 240) != LHINT_SAID || wcslen(w) > 238 || !wcsstr(w, L"report it with the log.")) return 9138;
        if (!wcsstr(w, L"Turn Upscaler without PS5 Pro mode off") != (LOGS[k].mode != LUP_BASE)) return 9138;
        if (LOGS[k].mode == LUP_UNKNOWN ? !wcsstr(w, fsr ? L"Turn PS5 Pro mode off under" : L"Choose PS5 Pro + FSR or Off under")
                                        : wcsstr(w, L"Turn PS5 Pro mode off") || wcsstr(w, L"PS5 Pro + ") || !wcsstr(w, fsr ? L"hoose Off" : L"hoose FSR or Off")) return 9138;
    }
    {   /* the video driver is asked before the engine's line: what the start asked for counts */
        LaunchSession s; wchar_t w[240], a[280]; ZeroMemory(&s, sizeof s); s.exitKnown = 1; s.exitCode = 1;
        s.ran = LRISK_SAVED | LRISK_DLSS | LRISK_BASEUP;
        if (CrashReason("DLSS: asking the video driver for the graphics device\n", SessionAsked(&s), w, 240) != LHINT_SAID ||
            !wcsstr(w, L"Turn Upscaler without PS5 Pro mode off") || wcsstr(w, L"PS5 Pro + ")) return 9138;
        s.ran = LRISK_SAVED | LRISK_DLSS;
        CrashReason("DLSS: asking the video driver for the graphics device\n", SessionAsked(&s), w, 240); if (!wcsstr(w, L"Choose PS5 Pro + FSR or Off")) return 9138;
        LaunchCrashAdvice(&s, LRISK_DLSS | LRISK_BASEUP, a, 280); if (!wcsstr(a, L"choose FSR in place of DLSS") || wcsstr(a, L"PS5 Pro +")) return 9138;   /* a kept start, the option still on */
        LaunchCrashAdvice(&s, LRISK_DLSS, a, 280); if (!wcsstr(a, L"choose PS5 Pro + FSR in place of DLSS")) return 9138;
    }
    return 0;
}

/* this process gets its own variables back (both texts are used up) */
static void KytyEnvBack(wchar_t *before, wchar_t *after)
{
    for (int back = 0; back < 2; back++)
        for (wchar_t *l = back ? before : after; *l; ) {
            wchar_t *nl = wcschr(l, L'\n'), *eq = wcschr(l, L'='); *nl = 0;
            if (eq && eq < nl) { *eq = 0; Env(l, back ? eq + 1 : NULL); }
            l = nl + 1;
        }
}

/* Real starts, up to the start itself: a test version asks Windows not to save power, a release does not, and
   launcher-env.txt has the last word in both. */
static int WinPowerStarts(const wchar_t *root, const char *miniPatch)
{
    static const struct { const wchar_t *ver; const char *file; const wchar_t *power; int code; } STARTS[] = {
        { L"v1.3.7-test5", "", L"1", 9171 }, { L"v1.3.7-test12-AMD", "", L"1", 9171 },
        { L"v1.3.7", "", NULL, 9172 }, { L"v1.3.7-AMD", "", NULL, 9172 }, { L"v1.3.5.1", "", NULL, 9172 },
        { L"v1.3.7-test5", "KYTY_WIN_POWER=0\n", L"0", 9173 }, { L"v1.3.7-test5", "KYTY_WIN_POWER=\n", NULL, 9173 },
        { L"v1.3.7", "KYTY_WIN_POWER=1\n", L"1", 9174 } };
    static wchar_t env[32768];
    wchar_t p[MAX_PATH], envTxt[MAX_PATH], msg[300];
    LaunchConfig c; ZeroMemory(&c, sizeof c);
    JoinPath(c.runDir, MAX_PATH, root, L"run"); JoinPath(c.gameDir, MAX_PATH, root, L"game"); JoinPath(c.dlssDir, MAX_PATH, root, L"dlss");
    JoinPath(c.shaderDir, MAX_PATH, root, L"shaders"); wcscpy(c.userName, L"Player");
    JoinPath(envTxt, MAX_PATH, c.runDir, L"launcher-env.txt");
    JoinPath(p, MAX_PATH, c.runDir, L"portheon-patch.json"); if (!PutText(p, miniPatch)) return 9170;
    JoinPath(p, MAX_PATH, c.runDir, L"kyty_emulator.exe");   if (!PutText(p, "x")) return 9170;
    JoinPath(p, MAX_PATH, c.gameDir, L"eboot.bin");          if (!PutText(p, "x")) return 9170;
    int v[NLOPTS]; for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 0;
    for (int i = 0; i < (int)(sizeof STARTS / sizeof STARTS[0]); i++) {
        g_ownVer = STARTS[i].ver;
        Env(L"KYTY_WIN_POWER", i & 1 ? L"1" : NULL);         /* left from outside: a release does not pass it on */
        if (!PutText(envTxt, STARTS[i].file) || LaunchStart(v, &c, msg, 300)) return 9170;
        KytyEnv(env, 32768);
        if (!EnvIs(env, L"KYTY_WIN_POWER", STARTS[i].power)) return STARTS[i].code;
        if (!EnvIs(env, L"KYTY_WIN_PRIORITY", NULL)) return 9175;                /* only by hand */
        if (!EnvIs(env, L"KYTY_CARD_GIVE_BACK", LaunchVerTest(STARTS[i].ver) ? L"1" : NULL)) return 9177;   /* test versions only */
        if (!EnvIs(env, L"KYTY_PAD_PLAYERS", LaunchVerTest(STARTS[i].ver) ? L"1" : NULL)) return 9417;
    }
    return 0;
}

static int SelfTestWinPower(const char *miniPatch)
{
    static wchar_t before[32768], after[32768];
    wchar_t tmp[MAX_PATH], name[64], root[MAX_PATH]; int bad;
    if (wcscmp(g_ownVer, BRAND_VERSION)) return 9176;                          /* a real start goes by this launcher's own name */
    GetTempPathW(MAX_PATH, tmp); _snwprintf(name, 64, L"_ufc6-winpower-%lu", GetCurrentProcessId()); name[63] = 0;
    JoinPath(root, MAX_PATH, tmp, name);
    BaseUpscaleFolders(root, 1); KytyEnv(before, 32768);
    g_dryStart = 1; bad = WinPowerStarts(root, miniPatch); g_dryStart = 0; g_ownVer = BRAND_VERSION;
    KytyEnv(after, 32768); KytyEnvBack(before, after);
    BaseUpscaleFolders(root, 0);
    return bad;
}

/* Real starts, up to the start itself: who gets KYTY_TWO_PLAYERS. Then the switches as a player clicks them (9410 to 9416). */
static int TwoPlayersStarts(const wchar_t *root, const char *miniPatch)
{
    static const struct { int two, online; const char *file; const wchar_t *want; } STARTS[] = {
        { LTWO_OFF, 0, "", NULL }, { LTWO_ON, 0, "", L"1" }, { LTWO_OFF, 1, "", L"1" }, { LTWO_ON, 1, "", L"1" }, { LTWO_NEVER, 1, "", NULL },
        { LTWO_NEVER, 0, "", NULL }, { LTWO_OFF, 1, "KYTY_TWO_PLAYERS=\n", NULL }, { LTWO_OFF, 0, "KYTY_TWO_PLAYERS=1\n", L"1" } };
    static wchar_t env[32768];
    wchar_t p[MAX_PATH], envTxt[MAX_PATH], msg[300];
    LaunchConfig c; ZeroMemory(&c, sizeof c);
    JoinPath(c.runDir, MAX_PATH, root, L"run"); JoinPath(c.gameDir, MAX_PATH, root, L"game"); JoinPath(c.dlssDir, MAX_PATH, root, L"dlss");
    JoinPath(c.shaderDir, MAX_PATH, root, L"shaders"); wcscpy(c.userName, L"Player");
    JoinPath(envTxt, MAX_PATH, c.runDir, L"launcher-env.txt");
    JoinPath(p, MAX_PATH, c.runDir, L"portheon-patch.json"); if (!PutText(p, miniPatch)) return 9410;
    JoinPath(p, MAX_PATH, c.runDir, L"kyty_emulator.exe");   if (!PutText(p, "x")) return 9410;
    JoinPath(p, MAX_PATH, c.gameDir, L"eboot.bin");          if (!PutText(p, "x")) return 9410;
    int v[NLOPTS]; for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 0;
    for (int i = 0; i < (int)(sizeof STARTS / sizeof STARTS[0]); i++) {
        v[LO_TWO_PLAYERS] = STARTS[i].two; v[LO_ONLINE] = STARTS[i].online;
        Env(L"KYTY_TWO_PLAYERS", STARTS[i].want ? NULL : L"1");   /* left from outside: does not count */
        if (!PutText(envTxt, STARTS[i].file) || LaunchStart(v, &c, msg, 300)) return 9410;
        KytyEnv(env, 32768);
        if (!EnvIs(env, L"KYTY_TWO_PLAYERS", STARTS[i].want)) return 9411;
        if (!EnvIs(env, L"KYTY_PLAYER1_KEYBOARD", NULL)) return 9418;
        v[LO_PLAYER1] = 1; Env(L"KYTY_PLAYER1_KEYBOARD", L"1"); const int up = LaunchTwoPlayers(v);   /* only where there are two players */
        if (LaunchStart(v, &c, msg, 300)) return 9410;
        KytyEnv(env, 32768); v[LO_PLAYER1] = 0;
        if (!EnvIs(env, L"KYTY_PLAYER1_KEYBOARD", up ? L"1" : NULL)) return 9418;
    }
    v[LO_TWO_PLAYERS] = v[LO_ONLINE] = 0;
    if (LaunchClickSwitch(v, LO_ONLINE) != -1 || v[LO_TWO_PLAYERS] != LTWO_OFF || !LaunchTwoPlayers(v)) return 9412;       /* Online on: two players, and nothing else is stored */
    if (LaunchClickSwitch(v, LO_ONLINE) != -1 || LaunchTwoPlayers(v)) return 9412;                                       /* off again: as before */
    LaunchClickSwitch(v, LO_ONLINE); LaunchClickSwitch(v, LO_TWO_PLAYERS); if (LaunchTwoPlayers(v)) return 9413;           /* off by hand, Online on: off */
    LaunchClickSwitch(v, LO_TWO_PLAYERS); if (!LaunchTwoPlayers(v)) return 9413;
    LaunchClickSwitch(v, LO_ONLINE); if (!LaunchTwoPlayers(v)) return 9413;                                               /* on by hand: stays without Online */
    LaunchClickSwitch(v, LO_TWO_PLAYERS); if (v[LO_TWO_PLAYERS] != LTWO_OFF) return 9414;
    LaunchClickSwitch(v, LO_ONLINE); LaunchClickSwitch(v, LO_TWO_PLAYERS);
    if (LaunchClickSwitch(v, LO_ONLINE) != LO_TWO_PLAYERS || v[LO_TWO_PLAYERS] != LTWO_OFF) return 9414;                   /* the "off by hand" ends with Online mode */
    LaunchClickSwitch(v, LO_ONLINE); if (!LaunchTwoPlayers(v)) return 9414;
    if (LaunchClickSwitch(v, LO_INTRO) != -1 || v[LO_INTRO] == LOPTS[LO_INTRO].def) return 9414;                           /* any other switch */
    if (ClampOpt(LO_TWO_PLAYERS, LTWO_NEVER) != LTWO_NEVER || ClampOpt(LO_TWO_PLAYERS, 3) || ClampOpt(LO_ONLINE, 2)) return 9415;
    {   static const struct { int two, online; const char *say; } SAYS[] = { { LTWO_OFF, 0, "Off\r\n" }, { LTWO_ON, 1, "On\r\n" }, { LTWO_OFF, 1, "On (by Online mode)\r\n" },
            { LTWO_NEVER, 1, "Off (turned off by hand with Online mode on)\r\n" } };
        for (int i = 0; i < 4; i++) {
            Buf r = { 0 }; char line[120]; v[LO_TWO_PLAYERS] = SAYS[i].two; v[LO_ONLINE] = SAYS[i].online;
            ReportSettings(&r, v, LUP_UNKNOWN); sprintf(line, "  %-28s %s", "Two players", SAYS[i].say);
            const int ok = r.p && strstr(r.p, line); free(r.p); if (!ok) return 9416;
        } }
    return 0;
}

static int SelfTestTwoPlayers(const char *miniPatch)
{
    static wchar_t before[32768], after[32768];
    wchar_t tmp[MAX_PATH], name[64], root[MAX_PATH]; int bad;
    GetTempPathW(MAX_PATH, tmp); _snwprintf(name, 64, L"_ufc6-two-%lu", GetCurrentProcessId()); name[63] = 0;
    JoinPath(root, MAX_PATH, tmp, name);
    BaseUpscaleFolders(root, 1); KytyEnv(before, 32768);
    g_dryStart = 1; bad = TwoPlayersStarts(root, miniPatch); g_dryStart = 0;
    KytyEnv(after, 32768); KytyEnvBack(before, after);
    BaseUpscaleFolders(root, 0);
    return bad;
}

static int SelfTestBaseUpscale(const char *miniPatch)
{
    const LaunchOpt *o = &LOPTS[LO_BASEUP];
    if (strcmp(o->id, "baseup") || o->def != 0 || o->tab != LTAB_GRAPHICS || o->kind != LK_TOGGLE || o->sure != 0 || LO_BASEUP <= LO_X20) return 9130;

    static wchar_t before[32768], after[32768];
    wchar_t tmp[MAX_PATH], name[64], root[MAX_PATH]; int bad;
    GetTempPathW(MAX_PATH, tmp); _snwprintf(name, 64, L"_ufc6-baseup-%lu", GetCurrentProcessId()); name[63] = 0;
    JoinPath(root, MAX_PATH, tmp, name);
    BaseUpscaleFolders(root, 1);
    KytyEnv(before, 32768);
    g_dryStart = 1; bad = BaseUpscaleStarts(root, miniPatch); g_dryStart = 0;
    KytyEnv(after, 32768); KytyEnvBack(before, after);
    if (!bad) bad = BaseUpscaleLog(root);
    BaseUpscaleFolders(root, 0);
    if (bad) return bad;

    /* the advice after a crash: the gear cheat first where it is on, then this option, then everything else that was on */
    LaunchSession s; wchar_t a[280]; ZeroMemory(&s, sizeof s); s.exitKnown = 1; s.exitCode = 0xC0000005ul;
    const unsigned all = LRISK_BASEUP | LRISK_MT | LRISK_FG | LRISK_DLSS | LRISK_LOWLAT | LRISK_FASTPOLL;
    static const wchar_t OFF[] = L"Try this: turn Upscaler without PS5 Pro mode off (Settings > Graphics), then play again.";
    for (int hint = 0; hint < 2; hint++) {
        s.hint = hint ? LHINT_DRIVER : LHINT_LADDER; s.ran = LRISK_SAVED | all;
        LaunchCrashAdvice(&s, all, a, 280);              if (wcsncmp(a, OFF, wcslen(OFF)) || wcslen(a) > 200) return 9138;
        LaunchCrashAdvice(&s, all | LRISK_CHEATS, a, 280); if (wcsncmp(a, OFF, wcslen(OFF))) return 9138;
        LaunchCrashAdvice(&s, all | LRISK_GEAR | LRISK_CHEATS, a, 280); if (!wcsstr(a, L"Unlock all gear") || wcsstr(a, L"Upscaler")) return 9138;
        LaunchCrashAdvice(&s, all & ~(unsigned)LRISK_BASEUP, a, 280);
        if (!wcsstr(a, L"Upscaler without PS5 Pro mode is off now") || wcsstr(a, L"Multi-thread")) return 9138;
        s.ran &= ~(unsigned)LRISK_BASEUP;                                    /* it crashed without it as well: as before */
        LaunchCrashAdvice(&s, all, a, 280);              if (!wcsstr(a, hint ? L"turn Frame generation off" : L"turn Multi-thread rendering off")) return 9138;
    }
    /* what counts as on, the words on the page, and that presets and "Auto for my PC" leave the player's choice alone */
    int v[NLOPTS]; for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    v[LO_PRO] = 0; v[LO_DLSS] = 3; v[LO_OUTPUT] = OUT_1080; v[LO_BASEUP] = 1;
    LaunchFormatSummary(v, a, 280);
    if (LaunchBaseUpscale(v) || LaunchRiskBits(v) & LRISK_BASEUP || wcsstr(a, L"PS5 Pro")) return 9139;
    v[LO_PRO] = 2; LaunchFormatSummary(v, a, 280);
    if (!LaunchBaseUpscale(v) || !(LaunchRiskBits(v) & LRISK_BASEUP) || !wcsstr(a, L"FSR Performance \x00B7 1080p \x00B7 without PS5 Pro if possible")) return 9139;
    for (int x = 1; x < 3; x++) if (wcsstr(LaunchUpscalerName(v, x), L"PS5 Pro")) return 9139;
    v[LO_BASEUP] = 0;
    if (wcscmp(LaunchUpscalerName(v, 1), L"PS5 Pro + DLSS") || wcscmp(LaunchUpscalerName(v, 2), L"PS5 Pro + FSR")) return 9139;
    LaunchPc pc; ZeroMemory(&pc, sizeof pc); pc.vramMb = 24000; pc.dlss = 1; pc.threads = 16; pc.ramGb = 32; pc.monH = 1440;
    for (int on = 0; on < 2; on++) {
        v[LO_BASEUP] = on;
        for (int pr = 0; pr < 4; pr++) { LaunchApplyPreset(pr, 1, v, 0); if (v[LO_BASEUP] != on || LaunchDetectPreset(v) != pr) return 9139; }
        LaunchAutoSettings(&pc, v); if (v[LO_BASEUP] != on) return 9139;
    }
    LaunchRestoreTabDefaults(LTAB_GRAPHICS, v, NULL, 0); if (v[LO_BASEUP]) return 9139;
    return 0;
}

#include "autoreport_test.inc"   /* SelfTestAutoReport */
#include "tries_test.inc"        /* SelfTestTries */

/* The player's name, 9150 to 9157. The letters are numbers here: the source is plain ASCII. */
#define CYR L"\x0416"                 /* a Cyrillic letter, 2 bytes */
#define KOR L"\xD55C"                 /* a Korean one, 3 */
#define BIGA L"\xD83E"                /* a sign outside the basic plane, 4 bytes: its two halves */
#define BIGB L"\xDD4A"
static int NameTyped(wchar_t name[32], const wchar_t *keys)   /* types keys as Windows sends them; how many were refused */
{
    wchar_t half = 0; int no = 0;
    for (; *keys; keys++) no += !LaunchNameType(name, &half, *keys);
    return no;
}
static int NameIs(const wchar_t *name, const wchar_t *want, const wchar_t *count)
{
    wchar_t c[16]; LaunchNameCount(name, c, 16);
    return !wcscmp(name, want) && !wcscmp(c, count) && LaunchNameBytes(name) == WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL) - 1;
}
/* The name that the engine gets for this one: the command line as Windows splits it, 0 = the switch behind the name is lost. */
static int NamePassed(const wchar_t *userName, wchar_t got[32])
{
    static wchar_t cmd[4096]; int v[NLOPTS], n = 0, ok = 0; LaunchConfig c; ZeroMemory(&c, sizeof c);
    for (int i = 0; i < NLOPTS; i++) v[i] = LOPTS[i].def;
    wcscpy(c.runDir, L"C:\\kyty\\run"); wcscpy(c.gameDir, L"E:\\Games\\UFC6"); lstrcpynW(c.userName, userName, 32);
    BuildCommandLine(v, &c, L"C:\\kyty\\run\\kyty_emulator.exe", L"C:\\kyty\\run\\_launcher-patch.json", 2560, 1440, cmd, 4096);
    LPWSTR *a = CommandLineToArgvW(cmd, &n);
    for (int i = 0; a && i + 2 < n; i++) if (!wcscmp(a[i], L"--user-name")) { lstrcpynW(got, a[i + 1], 32); ok = !wcscmp(a[i + 2], L"--trophy-notifications"); }
    if (a) LocalFree(a);
    return ok;
}
static int SelfTestName(void)
{
    wchar_t s[32] = L"", t[32], half = 0;
    if (NameTyped(s, L"ABCDEFGHIJKLMNOP") || !NameIs(s, L"ABCDEFGHIJKLMNOP", L"16/16") || NameTyped(s, L"Q") != 1 || !NameIs(s, L"ABCDEFGHIJKLMNOP", L"16/16")) return 9150;
    s[0] = 0;
    if (NameTyped(s, CYR CYR CYR CYR CYR CYR CYR) || !NameIs(s, CYR CYR CYR CYR CYR CYR CYR, L"14/16") || NameTyped(s, CYR) ||
        !NameIs(s, CYR CYR CYR CYR CYR CYR CYR CYR, L"16/16") || NameTyped(s, CYR) != 1 || !NameIs(s, CYR CYR CYR CYR CYR CYR CYR CYR, L"16/16")) return 9151;
    s[0] = 0;   /* Korean: five are 15 bytes, so there is room for one Latin letter and for nothing else */
    if (NameTyped(s, KOR KOR KOR KOR KOR) || !NameIs(s, KOR KOR KOR KOR KOR, L"15/16") || NameTyped(s, KOR CYR BIGA BIGB) != 3 || !NameIs(s, KOR KOR KOR KOR KOR, L"15/16") ||
        NameTyped(s, L"x") || !NameIs(s, KOR KOR KOR KOR KOR L"x", L"16/16") || NameTyped(s, L"y" KOR) != 2 || !NameIs(s, KOR KOR KOR KOR KOR L"x", L"16/16")) return 9152;
    s[0] = 0;   /* two halves are one letter: at 12 bytes it fits, at 13 it does not, and no half of it stays */
    if (NameTyped(s, L"ABCDEFGHIJKL" BIGA) || !NameIs(s, L"ABCDEFGHIJKL", L"12/16")) return 9153;
    if (!LaunchNameType(s, &half, BIGA[0]) || !LaunchNameType(s, &half, BIGB[0]) || !NameIs(s, L"ABCDEFGHIJKL" BIGA BIGB, L"16/16")) return 9153;
    LaunchNameBack(s, &half); if (!NameIs(s, L"ABCDEFGHIJKL", L"12/16")) return 9153;
    if (NameTyped(s, L"M" BIGA BIGB) != 1 || !NameIs(s, L"ABCDEFGHIJKLM", L"13/16")) return 9153;
    LaunchNameBack(s, &half); if (!NameIs(s, L"ABCDEFGHIJKL", L"12/16")) return 9153;
    wcscpy(s, KOR CYR L"a"); LaunchNameBack(s, &half); LaunchNameBack(s, &half); if (!NameIs(s, KOR, L"3/16")) return 9153;
    LaunchNameBack(s, &half); LaunchNameBack(s, &half); if (!NameIs(s, L"", L"0/16")) return 9153;
    if (NameTyped(s, BIGB) != 1 || NameTyped(s, BIGA L"a") || NameTyped(s, L"\"") != 1 || !NameIs(s, L"a", L"1/16")) return 9153;   /* a half alone and a quote are none */
    if (NameTyped(s, BIGA L"b" BIGB) != 1 || !NameIs(s, L"ab", L"2/16")) return 9153;   /* a first half does not wait behind another letter or a Backspace */
    if (!LaunchNameType(s, &half, BIGA[0])) return 9153;
    LaunchNameBack(s, &half); if (LaunchNameType(s, &half, BIGB[0]) || !NameIs(s, L"a", L"1/16")) return 9153;
    static const struct { const wchar_t *stored, *name, *count; } OLD[] = {
        { L"ABCDE" KOR KOR KOR KOR KOR, L"ABCDE" KOR KOR KOR, L"14/16" },                          /* 20 bytes, the 16th is in the middle of a letter */
        { L"AB" CYR CYR CYR CYR CYR CYR CYR CYR CYR, L"AB" CYR CYR CYR CYR CYR CYR CYR, L"16/16" }, /* 20 bytes, the 16th ends one */
        { L"ABCDEFGHIJKLM" BIGA BIGB L"NOP", L"ABCDEFGHIJKLM", L"13/16" },                         /* 20 bytes, cut in front of a pair */
        { L"ABCDEFGHIJKLM" BIGA, L"ABCDEFGHIJKLM", L"13/16" },                                     /* what older launchers kept of that sign */
        { BIGB L"A\"B\x7F\tC", L"ABC", L"3/16" }, { L" A B ", L" A B ", L"5/16" }, { L"ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ", L"ABCDEFGHIJKLMNOP", L"16/16" } };
    for (int i = 0; i < (int)(sizeof OLD / sizeof OLD[0]); i++) if (LaunchNameCut(OLD[i].stored, t) != LaunchNameBytes(t) || !NameIs(t, OLD[i].name, OLD[i].count)) return 9154;
    /* what the help text under "Player name" says of each group */
    static const struct { const wchar_t *text; int bytes; } GROUP[] = { { L"A", 1 }, { L"z", 1 }, { L"7", 1 }, { L" ", 1 },
        { L"\xE9", 2 }, { L"\x0131", 2 }, { L"\x03A9", 2 }, { CYR, 2 }, { KOR, 3 }, { L"\x3042", 3 }, { L"\x30AB", 3 }, { L"\x4E2D", 3 }, { BIGA BIGB, 4 } };
    for (int i = 0; i < (int)(sizeof GROUP / sizeof GROUP[0]); i++) if (LaunchNameBytes(GROUP[i].text) != GROUP[i].bytes) return 9154;
    int bad = 0, v[NLOPTS]; static LaunchConfig c;
    g_testKey = 1; RegDeleteKeyW(HKEY_CURRENT_USER, Key());              /* the same names in the registry (its own key), as the launcher starts */
    for (int i = 0; i < (int)(sizeof OLD / sizeof OLD[0]) && !bad; i++) {
        RegWriteStr(L"launch.user_name", OLD[i].stored); LaunchLoad(v, &c);
        if (!NameIs(c.userName, OLD[i].name, OLD[i].count)) bad = 9155;
        LaunchSaveUserName(OLD[i].stored);
        if (!RegReadStr(L"launch.user_name", t, 32) || wcscmp(t, OLD[i].name)) bad = 9155;
    }
    RegWriteStr(L"launch.user_name", L""); LaunchLoad(v, &c); wcscpy(s, c.userName);   /* no name, or nothing that can be one: as ever */
    RegWriteStr(L"launch.user_name", BIGA L"\""); LaunchLoad(v, &c); wcscpy(t, c.userName);
    HKEY hk;                                                             /* and a value of no bytes at all, which RegWriteStr cannot write */
    if (RegOpenKeyExW(HKEY_CURRENT_USER, Key(), 0, KEY_SET_VALUE, &hk) || RegSetValueExW(hk, L"launch.user_name", 0, REG_SZ, (const BYTE *)L"", 0)) bad = 9155;
    else RegCloseKey(hk);
    LaunchLoad(v, &c);
#ifdef UFC6_PUBLIC
    if (!bad && (wcscmp(s, L"Player") || wcscmp(t, L"Player") || wcscmp(c.userName, L"Player"))) bad = 9155;
#else
    if (!bad && (wcscmp(s, L"Kyty") || wcscmp(t, L"Kyty") || wcscmp(c.userName, L"Kyty"))) bad = 9155;
#endif
    RegDeleteKeyW(HKEY_CURRENT_USER, Key()); g_testKey = 0;
    if (bad) return bad;
    static const wchar_t *const PASS[] = { L"ABCDEFGHIJKLMNOP", KOR KOR KOR KOR KOR L"x", BIGA BIGB BIGA BIGB BIGA BIGB BIGA BIGB, L" A B ", L"AB\\", L"A\\\\B\\\\\\", L"\\\\\\\\\\\\\\\\\\\\\\\\\\\\\\\\" };
    static const char *const REPL[1] = { "<player>" };
    for (int i = 0; i < (int)(sizeof PASS / sizeof PASS[0]); i++) {
        if (!NamePassed(PASS[i], t) || wcscmp(t, PASS[i])) return 9156;
        /* both reports take out the name that was passed */
        char names[1][128], u[64]; SweepNames sw = { 0 }; Buf b = { 0 }; int there = 0;
        ToUtf8(t, u, 64); BufAdd(&b, "name: ", 6); BufAdd(&b, u, strlen(u)); BufAdd(&b, " x", 2);
        ToUtf8(PASS[i], names[0], 128); Redact(&b, names, REPL, 1);
        BufAdd(&b, "", 1);
        SweepThisPc(&sw, PASS[i]); for (int k = 0; k < sw.rn; k++) there |= !wcscmp(sw.raw[k], t);
        const int same = b.p && !strcmp(b.p, "name: <player> x") && there;
        SweepFree(&sw); free(b.p);
        if (!same) return 9157;
    }
    return 0;
}

int LaunchSelfTest(void)
{
    g_autoNever = 1;   /* no report is sent from here on (autoreport.inc) */
    /* 1. Render-scale displacement hex bytes (byte-exact with original checks 9001, 9002, 9006) */
    char hex[9];
    DispHex(RES_720, hex); if (strcmp(hex, "AFBF9807")) return 9001;
    DispHex(RES_900, hex); if (strcmp(hex, "9395A007")) return 9002;
    DispHex(RES_1440, hex); if (strcmp(hex, "E3BE9807")) return 9006;
    DispHex(RES_1080, hex); if (strcmp(hex, "8BB59807")) return 9019;   /* the 1.0 that Pro / native use */
    DispHex(RES_360, hex); if (strcmp(hex, "A3BA9807")) return 9022;   /* PORTHEON's 1/3 (SCALE_DISP_1005) */
    DispHex(RES_480, hex); if (strcmp(hex, "A7339C07")) return 9023;   /* PORTHEON's 0.444 */
    DispHex(RES_540, hex); if (strcmp(hex, "67BE9807")) return 9024;   /* PORTHEON's 0.5 */
    {   const int bad = SelfTestName(); if (bad) return bad; }

    /* 2. Synthetic patch test: verifies independent film switches even without local portheon-patch.json */
    static const char MINI_PATCH[] =
        "{\n  \"mods\": [\n"
        "    {\"name\": \"Render scale (fixed)\", \"type\": \"checkbox\", \"memory\": [{\"offset\": \"0x1B57C96\", \"off\": \"00\", \"on\": \"488D15AFBF980700\"}]},\n"
        "    {\"name\": \"No film grain\", \"type\": \"checkbox\", \"memory\": []},\n"
        "    {\"name\": \"No film effects: filmic pass\", \"type\": \"checkbox\", \"memory\": []},\n"
        "    {\"name\": \"No film effects: vignette\", \"type\": \"checkbox\", \"memory\": []},\n"
        "    {\"name\": \"No film effects: lens dirt\", \"type\": \"checkbox\", \"memory\": []}\n"
        "  ]\n}\n";
    int tv[NLOPTS], nm = 0;
    for (int i = 0; i < NLOPTS; i++) tv[i] = LOPTS[i].def;
    tv[LO_PRO] = 0; tv[LO_OUTPUT] = OUT_1080; tv[LO_RES] = RES_720;
    tv[LO_FILM_GRAIN] = 1; tv[LO_FILM_FILMIC] = 0; tv[LO_FILM_VIGNETTE] = 1; tv[LO_FILM_DIRT] = 0;
    char *mp = BuildPatchFromBuf(MINI_PATCH, tv, &nm);
    if (!mp || nm != 3 || !strstr(mp, "No film grain") || strstr(mp, "filmic pass") ||
        !strstr(mp, "vignette") || strstr(mp, "lens dirt") || strstr(mp, "},\n  ]") ||
        !strstr(mp, "[{\"float\": 0.666667, \"offset\": \"0x1B57C96\"")) { free(mp); return 9010; }
    free(mp);
    tv[LO_PRO] = 1;
    mp = BuildPatchFromBuf(MINI_PATCH, tv, &nm);
    if (!mp || nm != 3 + PRO_MODS || !strstr(mp, "[{\"float\": 1.000000, ") || !strstr(mp, "488D158BB59807") ||
        !strstr(mp, "\"B80100000085C07453\", \"optional\": true}]}")) { free(mp); return 9010; }
    free(mp);
    tv[LO_PRO] = 0;

    /* 3. Graphics preset apply + detect + Custom fallback */
    for (int pr = 0; pr < 4; pr++) {
        for (int up = 1; up <= 2; up++) {   /* with DLSS and with FSR */
            LaunchApplyPreset(pr, up, tv, 0);
            if (LaunchDetectPreset(tv) != pr || tv[LO_PRO] != (pr == LPRE_LOW ? 0 : up)) return 9011;
        }
    }
    LaunchApplyPreset(LPRE_ULTRA, 1, tv, 0);
    tv[LO_CROWD] = !tv[LO_CROWD];
    if (LaunchDetectPreset(tv) != LPRE_CUSTOM) return 9012;
    {   /* Auto for my PC: three PCs */
        LaunchPc big = { L"NVIDIA GeForce RTX 3090", 0x10DE, 24311, 1, 16, 32, 2560, 1440 };
        LaunchPc lo = { L"NVIDIA GeForce RTX 3050", 0x10DE, 6144, 1, 8, 16, 1920, 1080 };
        LaunchPc amd = { L"AMD Radeon RX 6600", 0x1002, 8176, 0, 12, 16, 1920, 1080 };
        int a[NLOPTS]; memcpy(a, tv, sizeof a);
        LaunchAutoSettings(&big, a);
        if (a[LO_OUTPUT] != OUT_1440 || !a[LO_PRO] || a[LO_DLSS] != 1 || a[LO_CROWD] || a[LO_SHADOWQ]) return 9031;
        LaunchAutoSettings(&lo, a);
        if (a[LO_OUTPUT] != OUT_1080 || !a[LO_PRO] || a[LO_DLSS] != 3 || !a[LO_CROWD] || !a[LO_SHADOWQ]) return 9032;
        LaunchAutoSettings(&amd, a);
        if (a[LO_PRO] || a[LO_RES] != RES_810 || a[LO_CROWD] || a[LO_OUTPUT] != OUT_1080) return 9033;
        LaunchPc gtx = { L"NVIDIA GeForce GTX 1080", 0x10DE, 8192, 0, 12, 16, 1920, 1080 }, none; ZeroMemory(&none, sizeof none);
        {   /* the message for PCs that are too weak */
            struct { const wchar_t *gpu; int mb, ram, threads, level; const wchar_t *says; } weak[] = {
                { L"NVIDIA GeForce RTX 3090", 24340, 32, 24, 0, L"" },       { L"NVIDIA GeForce RTX 5060", 7957, 16, 12, 0, L"" },
                { L"AMD Radeon RX 580", 8148, 32, 12, 0, L"" },              { L"NVIDIA GeForce RTX 3060 Ti", 8018, 15, 8, 0, L"" },
                { L"NVIDIA GeForce GTX 1060 6GB", 6052, 16, 12, 1, L"with 6 GB of video memory" },
                { L"NVIDIA GeForce GTX 1650", 3964, 16, 8, 2, L"with 4 GB of video memory" },
                { L"Intel(R) UHD Graphics", 128, 16, 12, 2, L"real graphics card" }, { L"", 0, 16, 12, 2, L"only built-in graphics found" },
                { L"NVIDIA GeForce RTX 4070", 11994, 12, 12, 1, L"12 GB of RAM" }, { L"NVIDIA GeForce RTX 4070", 11994, 8, 12, 2, L"8 GB of RAM" },
                { L"AMD Radeon RX 6750 XT", 12272, 16, 6, 1, L"6 threads" },  { L"AMD Radeon RX 6750 XT", 12272, 16, 4, 2, L"4 threads" } };
            for (int i = 0; i < (int)(sizeof weak / sizeof weak[0]); i++) {
                LaunchPc w; wchar_t what[512], tiny[8];
                ZeroMemory(&w, sizeof w); lstrcpynW(w.gpu, weak[i].gpu, 128);
                w.vramMb = weak[i].mb; w.ramGb = weak[i].ram; w.threads = weak[i].threads;
                if (LaunchWeakPc(&w, what, 512) != weak[i].level || (weak[i].level && !wcsstr(what, weak[i].says)) || (!weak[i].level && what[0])) return 9090 + i;
                if (LaunchWeakPc(&w, tiny, 8) != weak[i].level || wcslen(tiny) > 7) return 9089;
            }
        }
        if (LaunchUsableUpscaler(&gtx, 1, 1) != 2 || LaunchUsableUpscaler(&amd, 1, 1) != 2 || LaunchUsableUpscaler(&amd, 1, 0) != 1 ||
            LaunchUsableUpscaler(&big, 1, 1) != 1 || LaunchUsableUpscaler(&amd, 0, 1) != 0 || LaunchUsableUpscaler(&big, 2, 1) != 2) return 9056;
        {
            char o[24];
            LaunchLogEnding("a\nLast words: x\nb\nLast words: y\r\nz\n\n", o, sizeof o); if (strcmp(o, "Last words: y\nz")) return 9057;
            LaunchLogEnding("first line that is long\nsecond line\nthe end\n", o, sizeof o); if (strcmp(o, "second line\nthe end")) return 9058;
            LaunchLogEnding("", o, sizeof o); if (o[0]) return 9058;
            LaunchLogEnding("Last words: 1234567890\xc3\xa9", o, sizeof o); if (strcmp(o, "Last words: 1234567890")) return 9059;
        }
        {   /* the end of a real crash: the reason line arrives, the two idle lines do not, and what the card was doing comes first */
            static char lg[6000], o[800], little[300]; int k = 0;
            k += sprintf(lg + k, "gpu-checkpoints: graphics queue, 3 entries (newest checkpoint 9)\r\n"
                                 "gpu-checkpoint: stage=TopOfPipe checkpoint=8 zone=draw key=00000000deadbeef\r\n"
                                 "gpu-checkpoint: stage=BottomOfPipe checkpoint=7 zone=dispatch key=0000000000000001\r\n"
                                 "gpu-checkpoint: stage=TopOfPipe checkpoint=3 zone=blit key=0000000000000002\r\n"
                                 "device-fault: result=0 addresses=1 vendors=0 description=x\r\n"
                                 "device-fault-address: type=ReadInvalid address=0x0000000000001000 precision=0x1000\r\n");
            for (int i = 0; i < 150; i++) k += sprintf(lg + k, "ring line %d of the report\r\n", i);
            k += sprintf(lg + k, "--- Build ---\r\nFork build Womack1127/KytyPS5-UFC6 d9196d9\r\n--- Fatal Error ---\r\n"
                                 "Not implemented (result != vk::Result::eSuccess) in D:\\a\\KytyPS5-UFC6\\KytyPS5-UFC6\\src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:402\r\n"
                                 "stack: 0x1410b64a2 0x1409aac89 0x140840838 0x1407f918f 0x14081443c 0x7ff85db8cd30 0x7ff85f20dda7 0x7ff860979c6c\r\n"
                                 "Please send this report, with the log, to the Dynasty Team Discord server (https://discord.gg/dynasty-team-1471891718155669779) "
                                 "or to https://github.com/Womack1127/KytyPS5-UFC6/issues\r\n");
            LaunchLogEnding(lg, o, sizeof o);
            const char *fatal = strstr(o, "--- Fatal Error ---\nNot implemented (result != vk::Result::eSuccess) in src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:402\nstack: 0x1410b64a2");
            const char *draw = strstr(o, "gpu-checkpoint: stage=TopOfPipe checkpoint=8 zone=draw key=00000000deadbeef\ngpu-checkpoint: stage=BottomOfPipe");
            const char *addr = strstr(o, "device-fault-address: type=ReadInvalid address=0x0000000000001000");
            if (!fatal || !draw || !addr || draw != o || addr > fatal || !strstr(o, "Fork build Womack1127/KytyPS5-UFC6 d9196d9\n--- Fatal")) return 9121;
            if (strstr(o, "Please send") || strstr(o, "--- Build ---") || strstr(o, "D:\\a") || strstr(o, "zone=blit") || strchr(o, '\r')) return 9121;
            if (!strstr(o, "ring line 149 of the report\nFork build") || strlen(o) > 799 || o[strlen(o) - 1] != 'c') return 9121;
            LaunchLogEnding(lg, little, sizeof little);                  /* little room: the end keeps its lines whole */
            if (!strstr(little, "masterSemaphore.cpp:402\nstack: 0x1410b64a2") || strstr(little, "Please send") || strlen(little) > 299 || little[strlen(little) - 1] != 'c') return 9122;
            if (strstr(little, "device-fault: result=0 addresses=1 vendors=0 description=x\n--- Fatal Error ---\nNot implemented") != little) return 9122;   /* the one cause that fits */
            LaunchLogEnding("gpu-checkpoint: a\nvkQueueSubmit failed: ErrorDeviceLost (-4), tick=7\n--- Fatal Error ---\nstack: 0x1\n", o, sizeof o);
            if (strcmp(o, "gpu-checkpoint: a\nvkQueueSubmit failed: ErrorDeviceLost (-4), tick=7\n--- Fatal Error ---\nstack: 0x1")) return 9123;   /* nothing twice */
            LaunchLogEnding("\r\n\r\nPlease send this report\r\n", o, sizeof o); if (o[0]) return 9123;
        }
        {   /* a silent end: the controller lag's lines every 5 seconds take no room from the others */
            static char lg[8000], plain[8000], o[800], p[800]; int k = 0, m = 0;
            for (int i = 0; i < 12; i++) {
                k += sprintf(lg + k, "latency: n 285, out 3, fg 240, draws 4012, all 62/81/140, pad 4.0/7.6/8.0, game 20/25/99, wait 0.0/1.0/100, card 30/40/50, show 5.0/9.0/20, ahead 1/1/2\r\n"
                                     "latency-order: n 285, sp 285/0/0/0 t285, irq 280/0/0/5 t280 early 0, vo 0/0/0/285 t0, pad 3/0/277/0/5 t0, reads 610, irqs 285\r\n"
                                     "flips: %d a second\r\n", 60 - i);
                m += sprintf(plain + m, "flips: %d a second\r\n", 60 - i);
            }
            LaunchLogEnding(lg, o, sizeof o); LaunchLogEnding(plain, p, sizeof p);
            if (strcmp(o, p) || !strstr(o, "flips: 60 a second") || !strstr(o, "flips: 49 a second") || strstr(o, "latency")) return 9160;
            LaunchLogEnding("Last words: x\nlatency: n 1\nlatency-order: n 1\ny\n", o, sizeof o); if (strcmp(o, "Last words: x\ny")) return 9160;
            LaunchLogEnding("latency-debug (5.0s\nhigh latency: x\n", o, sizeof o); if (strcmp(o, "latency-debug (5.0s\nhigh latency: x")) return 9160;   /* only these two, only at the start */
        }
        {   /* a test of the draw template (launcher-env.txt): its three lines every 5 seconds take no room either, its other lines stay */
            static const char DT[] = "draw-template: hits=61234/80123 (76.4%) entries=1812 us/hit=1.31 us/miss=4.02 submits/f=12.3 patch-buf=1.75 patch-img=12 verify-diff=3/61234 | miss: stages=812 no-entry=1201 | "
                                     "buf: kept=120345 same=20456 full=9034 (vsharp=4000 written=2034 cpu-dirty=3000) | new: cx=60.1% prog=2.0% topo=0.0% vtx=1.2% img=30.4% smp=0.5% combo=5.0% | "
                                     "diff: bias=2 push=1 | tables=3 MiB=178.4\r\n";
            static const char DB[] = "descriptor-buffer: blocks=160246 reuse=83.1% written=5.21MiB | cache(buf=99.1% img=99.9% smp=100.0%) getDesc=812 | offsets(emit=61234 skip=22.0%) grows=0 verify-diff=0/61234 | diff: none\r\n"
                                     "descriptor-buffer: all heaps=3 blocks=460246 reuse=83.1% grows=0 verify-diff=0/161234 | diff: none\r\n";
            static const char STAY[] = "draw-template: KYTY_DRAW_TEMPLATE=1 requires KYTY_DESCRIPTOR_BUFFER=1; staying off\r\n"
                                       "draw-template verify-diff #1: bias: depth bias (tmpl=0x1 vs full=0x2)\r\ndescriptor-buffer verify-diff #1: cache: block-reuse-hash (0x0, 0x0)\r\n";
            static char lg[16000], plain[8000], o[800], p[800];
            for (int fail = 0; fail < 2; fail++) {                       /* a silent end, and one that says what failed: before and behind it */
                int k = sprintf(lg, "%s", STAY), m = sprintf(plain, "%s", STAY);
                for (int i = 0; i < 12; i++) {
                    if (fail && i == 9) { k += sprintf(lg + k, "--- Error ---\r\nsomething failed\r\n"); m += sprintf(plain + m, "--- Error ---\r\nsomething failed\r\n"); }
                    k += sprintf(lg + k, "%s%sflips: %d a second\r\n", DT, DB, 60 - i);
                    m += sprintf(plain + m, "flips: %d a second\r\n", 60 - i);
                }
                LaunchLogEnding(lg, o, sizeof o); LaunchLogEnding(plain, p, sizeof p);
                if (strcmp(o, p) || !strstr(o, "flips: 60 a second") || !strstr(o, "flips: 49 a second") || strstr(o, "hits=") || strstr(o, "blocks=")) return 9162;
                if (!strstr(o, "staying off\ndraw-template verify-diff #1: bias: depth bias") || !strstr(o, "\ndescriptor-buffer verify-diff #1: ")) return 9162;
            }
        }
        {   /* a long stack: what failed stays, then 12 calls, then what the card was doing in the order of CAUSE */
            static char lg[12000], o[800]; int k, head;
            static const char SUBMIT[] = "vkQueueSubmit failed: ErrorDeviceLost (-4), tick=1204 debug_op=5 debug_submit=77 args=0,0,0,0,0x0000000000000000";
            static const char FIRST[] = "gpu-last: new shaders, oldest first: draw ps=badbadbadbadbad0 vs=1111222233334444";
            static const char WHY[] = "--- Fatal Error ---\nNot implemented (result != vk::Result::eSuccess) in src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:410\nstack: 0x7ff85db80000";
            for (int all = 0; all < 2; all++) for (int frames = 8; frames <= 48; frames++) {
                k = sprintf(lg, "%s\r\n", SUBMIT);
                if (all) k += sprintf(lg + k, "gpu-checkpoint: stage=TopOfPipe checkpoint=1234567 zone=draw key=00000000deadbeef\r\n"
                                              "gpu-checkpoint: stage=BottomOfPipe checkpoint=1234567 zone=dispatch key=0000000000000001\r\n");
                k += sprintf(lg + k, "%s n=5120, draw ps=600d000000000000 vs=1111222233334444 n=36\r\ngpu-last: oldest: draw ps=9e3779b97f4a7c15 vs=a6eaf652ba3f2e1d x3 n=36\r\n"
                                     "gpu-last: finished tick 1201, submitted 1203: 523 draws, 90 dispatches, 41 other unfinished\r\n"
                                     "gpu-last: newest: dispatch cs=3f91ba716ed23ce2 x3, dispatch cs=a15a40b7ef87c0cd x3 +343 more\r\ngpu-last-more: x\r\n", FIRST);
                if (all) k += sprintf(lg + k, "device-fault: result=0 addresses=1 vendors=0 description=x\r\ngpu-wait: tick 7 not reached after 5000 ms\r\n"
                                              "device-fault-address: type=ReadInvalid address=0x0000000000001000 precision=0x1000\r\n");
                k += sprintf(lg + k, "--- Build ---\r\nFork build Womack1127/KytyPS5-UFC6 fbf8d0d9\r\n--- Fatal Error ---\r\n"
                                     "Not implemented (result != vk::Result::eSuccess) in D:\\a\\KytyPS5-UFC6\\KytyPS5-UFC6\\src\\graphics\\host_gpu\\renderer\\masterSemaphore.cpp:410\r\nstack:");
                for (int i = 0; i < frames; i++) k += sprintf(lg + k, " 0x7ff85db8%04x", i);
                sprintf(lg + k, "\r\nPlease send this report, with the log\r\n");
                LaunchLogEnding(lg, o, sizeof o);
                if (!strstr(o, WHY) || !strstr(o, FIRST) || strlen(o) > 799 || strstr(o, "Please")) return 9126;
                if (frames > 12 ? strcmp(o + strlen(o) - 19, " 0x7ff85db8000b ...") : !strstr(o, "0007") || strstr(o, "...\n--- Build")) return 9126;
                if (strncmp(o, SUBMIT, sizeof SUBMIT - 1)) return 9126;
                if (all && (!strstr(o, "gpu-checkpoint: stage=Top") || !strstr(o, "gpu-checkpoint: stage=Bottom") || !strstr(o, "device-fault-address: ") || strstr(o, "gpu-last: newest"))) return 9126;
                if (all && frames > 12 && !strstr(o, " n=5120 ...\n")) return 9126;
                if (!all && (!strstr(o, "gpu-last: oldest: draw ps=9e3779b97f4a7c15 vs=a6eaf652ba3f2e1d x3 n=36\n") || strstr(o, "gpu-last-more: x\nFork build"))) return 9126;
            }
            head = sprintf(lg, "gpu-wait: a\ndevice-fault: b\ngpu-last: 1\ngpu-last: 2\ngpu-last: 3\ngpu-last: 4\ngpu-last: 5\ngpu-last: 6\ngpu-last: 7\ngpu-last-more: 8\n");
            for (k = head; k < 4000; ) k += sprintf(lg + k, "ring line %d of the report\n", k);
            sprintf(lg + k, "--- Error ---\nit failed\nin two lines in x.cpp:1\nstack: 0x1\nbehind it\n");
            LaunchLogEnding(lg, o, sizeof o);                            /* the order of the log, and the room behind that for its end */
            if (strstr(o, "gpu-wait: a\ndevice-fault: b\ngpu-last: 1\ngpu-last: 2\ngpu-last: 3\ngpu-last: 4\ngpu-last: 5\ngpu-last: 6\nring line ") != o) return 9126;
            if (!strstr(o, " of the report\n--- Error ---\nit failed\nin two lines in x.cpp:1\nstack: 0x1") || strlen(o) > 799 || strlen(o) < 760) return 9126;
            LaunchLogEnding("--- Error ---\nold\nstack: 0x9\nx\n--- Error ---\nnew\nstack: 0x1\n", o, 34); if (strcmp(o, "x\n--- Error ---\nnew\nstack: 0x1")) return 9126;   /* the last one */
            LaunchLogEnding("y\ngpu-last: 1\nx\n--- Error ---\nw\n", o, 32); if (strcmp(o, "y\ngpu-last: 1\nx\n--- Error ---\nw")) return 9126;   /* no line counts twice */
            LaunchLogEnding("gpu-last: 1\ngpu-last: 2\ngpu-last: 3\nb\na\nthe very end\n", o, 30); if (strcmp(o, "gpu-last: 1\nb\na\nthe very end")) return 9126;   /* nothing failed: half for the end */
            LaunchLogEnding("one\n--- Error ---\nit failed\nstack: 0x1\nbehind it\n", o, sizeof o); if (strcmp(o, "one\n--- Error ---\nit failed\nstack: 0x1\nbehind it")) return 9126;
            LaunchLogEnding(lg, o, 100);                                 /* gpu-last before device-fault before gpu-wait */
            if (strcmp(o, "gpu-last: 1\ngpu-last: 2\ngpu-last: 3\n--- Error ---\nit failed\nin two lines in x.cpp:1\nstack: 0x1")) return 9126;
        }
        {   int bad = SelfTestHitches(2000); if (bad) return bad; }
        {   int bad = SelfTestMeasure(2000); if (bad) return bad; }
        {   /* a card that is short of room: the form gets the newest split, however far above, and only when memory was the end of it */
            static char lg[16000], plain[8000], o[800], p[800]; wchar_t w[240]; int k, m = 0;
            static const char NOW[] = "card-memory: now at 30s, 5120 of 7168 MiB, limit 5760: cached buffers 512 textures 1800 targets 900 engine copies 676 table 780 driver 452; PC 640\r\n";
            static const char LAST[] = "card-memory: tight at 1830s, 5990 of 7168 MiB, limit 5760: cached buffers 812 textures 2210 targets 1030 engine copies 676 table 780 scratch 112 idle 100 kept 123 other 36 gaps 41 driver 70; spilled 9";
            static const char FAIL[] = "card-memory: failed at 1500s, 7101 of 7168 MiB, limit 5760: cached buffers 9 driver 7092";
            static const char ENDS[2][300] = { "--- Error ---\r\nfailed to create buffer on the graphics card: ErrorOutOfDeviceMemory, size=0x4000000 usage=0\n in D:\\a\\x\\src\\y.cpp:130\r\nstack:",
                                               "--- Fatal Error ---\r\nNot implemented (x) in D:\\a\\x\\src\\pm4.cpp:77\r\nstack:" };
            for (int t = 0; t < 3; t++) {                                /* 0: tight, 1: and one that failed, 2: another crash */
                k = sprintf(lg, "card-memory: tight at 30s, 5800 of 7168 MiB, limit 5760: cached buffers 1\r\n%s%s", t == 1 ? FAIL : "", t == 1 ? "\r\n" : "");
                k += sprintf(lg + k, "card-memory: tight at 60s, 5800 of 7168 MiB, limit 5760: cached buffers 2\r\n%s\r\n", LAST);
                for (int i = 0; i < 40; i++) k += sprintf(lg + k, "%sring line %d of the report\r\n", i % 3 ? "" : NOW, i);
                k += sprintf(lg + k, "--- Build ---\r\nFork build x 1\r\n%s", ENDS[t == 2]);
                for (int i = 0; i < 40; i++) k += sprintf(lg + k, " 0x7ff85db8%04x", i);
                LaunchLogEnding(lg, o, sizeof o);
                if (strlen(o) > 799 || !strstr(o, "ring line 39 of the report\nFork build x 1\n---") || strstr(o, "now at") || strstr(o, "at 30s") || strstr(o, "at 60s")) return 9180;
                if (t == 0 && (strncmp(o, LAST, sizeof LAST - 1) || o[sizeof LAST - 1] != '\n')) return 9180;
                if (t == 1 && (strncmp(o, FAIL, sizeof FAIL - 1) || o[sizeof FAIL - 1] != '\n' || strstr(o, "tight"))) return 9180;
                if (t < 2 && (LaunchCrashReason(lg, w, 240) != LHINT_VRAM || !wcsstr(w, L"graphics card's memory was full"))) return 9181;
                if (t < 2) continue;
                for (int i = m = 0; i < 40; i++) m += sprintf(plain + m, "ring line %d of the report\r\n", i);     /* as if the lines did not exist */
                m += sprintf(plain + m, "%s", strstr(lg, "--- Build ---"));
                LaunchLogEnding(plain, p, sizeof p); if (strcmp(o, p)) return 9182;
            }
            for (int i = k = m = 0; i < 40; i++) { k += sprintf(lg + k, "%squiet line %d\r\n", NOW, i); m += sprintf(plain + m, "quiet line %d\r\n", i); }
            LaunchLogEnding(lg, o, sizeof o); LaunchLogEnding(plain, p, sizeof p); if (strcmp(o, p) || !strstr(o, "quiet line 39")) return 9183;   /* a silent end */
            sprintf(lg + k, "%s\r\nthe end\r\n", LAST); LaunchLogEnding(lg, o, sizeof o); if (!strstr(o, LAST) || !strstr(o, "quiet line 39\ncard-memory: tight at 1830s") || strcmp(o + strlen(o) - 8, "\nthe end")) return 9183;
            static const char SAVED[] = "card-memory: rescued at 1900s, 5990 of 7168 MiB, emptied 12 idle, 3 kept, retry ok: cached buffers 812; freed 1576\r\n";
            sprintf(lg + k, "%s%s\r\n%sthe end\r\n", SAVED, LAST, SAVED);
            LaunchLogEnding(lg, p, sizeof p); if (strcmp(o, p)) return 9186;   /* a rescued request, before or after it, does not take the place of a "tight" line */
            k = sprintf(lg, "vkQueueSubmit failed: a\ngpu-checkpoint: 1\ngpu-checkpoint: 2\ndevice-fault-address: a\ngpu-last: 1\ngpu-last: 2\ngpu-last: 3\ngpu-last: 4\n"
                            "gpu-last: 5\ngpu-last: 6\ndevice-fault: a\ngpu-wait: a\ncard-memory: tight 1\n");
            for (int i = 0; i < 60; i++) k += sprintf(lg + k, "ring line %d of the report\n", i);
            sprintf(lg + k, "--- Error ---\nErrorOutOfDeviceMemory\n"); LaunchLogEnding(lg, o, sizeof o); if (!strstr(o, "gpu-wait: a\ncard-memory: tight 1\nring line ")) return 9184;   /* with every other cause */
            if (LaunchCrashReason("--- Error ---\nfailed to create buffer in the PC's memory: ErrorOutOfDeviceMemory, size=0x20000000 usage=1\n", w, 240) != LHINT_SAID ||
                !wcsstr(w, L"The PC's memory was full") || wcsstr(w, L"graphics card")) return 9185;
            if (LaunchCrashReason("--- Error ---\nfailed to create buffer: ErrorOutOfDeviceMemory, size=0x2000000 usage=3\n", w, 240) != LHINT_VRAM ||
                !wcsstr(w, L"The memory was full") || wcsstr(w, L"graphics card")) return 9185;
        }
        {   /* the card the game uses: a laptop lists its built-in chip first */
            static const int gpusLaptop[] = { 128, 6052 }, gpusDesktop[] = { 24135 }, gpusTwo[] = { 8031, 11994 }, gpusNone[] = { 0, 0 };
            static const struct { const int *mb; int n, picked, want; } gpuCases[] = {
                { gpusLaptop, 2, 0, 1 }, { gpusLaptop, 2, 1, 0 }, { gpusLaptop, 2, 2, 1 }, { gpusDesktop, 1, 0, 0 }, { gpusTwo, 2, 0, 1 }, { gpusTwo, 2, 1, 0 },
                { gpusNone, 2, 0, 0 }, { gpusLaptop, 2, 5, -1 } };                /* a pick that is not there: no card, as before */
            for (int t = 0; t < (int)(sizeof gpuCases / sizeof gpuCases[0]); t++) {
                int used = -1, best = -1;
                for (int i = 0; i < gpuCases[t].n; i++) if (GpuIsUsed(gpuCases[t].picked, i, gpuCases[t].mb[i], best)) { used = i; best = gpuCases[t].mb[i]; }
                if (used != gpuCases[t].want) return 9125;
            }
        }
        {   /* the issue form's settings line names the cheats that are on */
            wchar_t w[420], many[400] = L"Launcher: x\r\nCheats on: "; int k = (int)wcslen(many);
            SettingsWithCheats(L"High", L"Launcher: v1 (public)\r\nCheats on: none\r\n", w, 420); if (wcscmp(w, L"High")) return 9124;
            SettingsWithCheats(L"High", NULL, w, 420); if (wcscmp(w, L"High")) return 9124;
            SettingsWithCheats(L"High", L"Launcher: v1 (public)\r\nCheats on: Unlock all gear, emotes and taunts, No injuries\r\nmore", w, 420);
            if (wcscmp(w, L"High  \x00B7  Cheats: Unlock all gear, emotes and taunts, No injuries")) return 9124;
            for (int i = 0; i < 300; i++) many[k++] = L'a' + i % 26;
            many[k] = 0; SettingsWithCheats(L"High", many, w, 420);
            if (wcslen(w) != 4 + 13 + 150 + 3 || wcscmp(w + wcslen(w) - 3, L"...")) return 9124;
        }
        {   /* newer first: each version is newer than all after it, and not newer than itself */
            static const wchar_t *const V[] = { L"v1.4", L"v1.3.7", L"v1.3.7-test12-AMD", L"v1.3.7-test2", L"v1.3.7-test1-AMD", L"v1.3.6-AMD", L"v1.3.5.1", L"v1.3.5",
                                                L"v1.3.5-test3" };
            for (int i = 0; i < 9; i++) for (int j = 0; j < 9; j++) if (LaunchVerNewer(V[i], V[j]) != (i < j)) return 9066;
            if (LaunchVerNewer(L"v1.3.6", L"v1.3.6-AMD") || LaunchVerNewer(L"v1.3.6-AMD", L"v1.3.6")) return 9066;
        }
        {   /* test versions say where the main graphics thread's time goes, a release does not, and launcher-env.txt has the last word */
            static const wchar_t *const ON_[] = { L"v1.3.7-test5", L"v1.3.7-test6-AMD", L"v2.0-test1" }, *const OFF_[] = { L"v1.3.7", L"v1.3.7-AMD", L"v1.4", L"" };
            wchar_t w[MAX_PATH], envPath[MAX_PATH], was[32]; DWORD had = GetEnvironmentVariableW(L"KYTY_GT_WHERE", was, 32);
            for (int i = 0; i < 3; i++) { EnvGtWhere(ON_[i]); if (GetEnvironmentVariableW(L"KYTY_GT_WHERE", w, 32) != 1 || w[0] != L'1') return 9190; }
            for (int i = 0; i < 4; i++) { Env(L"KYTY_GT_WHERE", L"1"); EnvGtWhere(OFF_[i]); if (GetEnvironmentVariableW(L"KYTY_GT_WHERE", w, 32)) return 9191; }
            EnvGtWhere(BRAND_VERSION);                                                    /* this very launcher */
            if ((GetEnvironmentVariableW(L"KYTY_GT_WHERE", w, 32) != 0) != (wcsstr(BRAND_VERSION, L"-test") != NULL)) return 9192;
            GetTempPathW(MAX_PATH, w); JoinPath(envPath, MAX_PATH, w, L"_ufc6-selftest-env.txt");
            static const struct { const char *text; const wchar_t *version, *want; } FILES[] = {
                { "KYTY_GT_WHERE=0\r\n", L"v1.3.7-test5", L"0" }, { "# x\nKYTY_GT_WHERE=\n", L"v1.3.7-test5", L"" }, { "#KYTY_GT_WHERE=0\n", L"v1.3.7-test5", L"1" },
                { "KYTY_GT_WHERE=1", L"v1.3.7", L"1" }, { "KYTY_GT_WHERE=2\n", L"v1.3.7-test5", L"2" }, { "KYTY_GT_WHERE\n", L"v1.3.7", L"" } };
            for (int i = 0; i < 6; i++) {
                FILE *f = _wfopen(envPath, L"wb"); if (!f) return 9193;
                fputs(FILES[i].text, f); fclose(f);
                EnvGtWhere(FILES[i].version); EnvFile(envPath);
                w[0] = 0; GetEnvironmentVariableW(L"KYTY_GT_WHERE", w, 32); if (wcscmp(w, FILES[i].want)) return 9194;
            }
            DeleteFileW(envPath); EnvGtWhere(L"v1.3.7-test5"); EnvFile(envPath);           /* no file: the rule stands */
            if (GetEnvironmentVariableW(L"KYTY_GT_WHERE", w, 32) != 1 || w[0] != L'1') return 9195;
            Env(L"KYTY_GT_WHERE", had ? was : NULL);
        }
        {   /* the numbers of test versions stay out of the issue form: behind a freeze it holds the freeze and the stacks, as without them */
            static const char GT[] = "gt-where: first=31.7 wait=4.2 cpu=93 | regs=5.5 tests=2.0 find=6.9 start=4.4 cache=41 record=5.1 events=2.6 fork=1.7 | idle=0.3 card=2.0 "
                "upload=0.9 join=0.9 cap=0.0 other=0.1 | draws=3884 disp=820 fps=57 looks=2914\r\ngt-stops: stops=212 | regs=8901 stops=12 queue=12/340 card=3.0/77 | vertex=7600 "
                "stops=3.1 queue=3.1/20 card=0.0/5.5 | shader=52000 stops=197 queue=190/2100 card=60/900 | writes=1640 by-address=1.2 looked=1.9\r\n"
                "gt-draw: record=9.4 | color missed=12 last8=9.1\r\ngt-cache: cache=38.0 targets=4.1 rest=2.1 | buf=9412/8105 pso=1392/1240\r\ngt-buffers: all=15.3 range=0.4 | map=610 newKiB=120\r\n"
                "gt-fork: s=30.0 frames=1620 | all=0\r\ngt-fork2: handed=1/16 | both-prepared=0\r\n"
                "gt-frame: draws=9/9 | crowd=0/0/0\r\ngt-frame-passes: shadow 64x64=1/1/9/27\r\ngt-frame-shaders: kinds=1 | rest=1/9\r\ngt-frame-steps: kinds=0\r\ngt-time: n=0 | fights=0\r\ngt-threads: threads=9 | rest=1\r\n";
            static const char FREEZE[] = "freeze: no new frame for 12 s (a long loading screen does that, too)\r\nthread-stacks: no new frame\r\n  Thread_Gpu: MasterSemaphore::Wait < "
                "CommandScheduler::Finish\r\n  Thread_Present: vkQueuePresentKHR\r\n", CRASH[] = "--- Error ---\r\nvkQueueSubmit failed\r\nstack: 0x1 0x2\r\n";
            static char lg[8192]; char want[800], o[800];
            for (int crash = 0; crash < 2; crash++) {
                sprintf(lg, "GPU: a card\r\nfight: loading arena 14\r\n%s", crash ? CRASH : FREEZE); LaunchLogEnding(lg, want, sizeof want);
                if (!strstr(want, "fight: loading arena 14\n") || !strstr(want, crash ? "stack: 0x1 0x2" : "freeze: no new frame for 12 s") || (!crash && !strstr(want, "  Thread_Present: vkQueuePresentKHR"))) return 9196;
                sprintf(lg, "gt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\r\nGPU: a card\r\n%sfight: loading arena 14\r\n%s%s%s%s%s", GT, GT, GT, crash ? CRASH : FREEZE, GT, GT);
                LaunchLogEnding(lg, o, sizeof o); if (strcmp(o, want)) return 9197;
            }
        }
        {   /* the causes in plain words */
            wchar_t w[240];
            LaunchCrashReason("--- Error ---\nCould not find suitable device:\nNVIDIA GeForce GTX 1060 6GB: meshShader is not supported; depthBounds is not supported\n x.cpp:12\n", w, 240);
            if (!wcsstr(w, L"(NVIDIA GeForce GTX 1060 6GB: meshShader is not supported)") || !wcsstr(w, L"newer card")) return 9063;
            LaunchCrashReason("--- Error ---\nCould not find suitable device:", w, 240); if (!wcsstr(w, L"(it lacks something")) return 9063;
            LaunchCrashReason("--- Error ---\nUnable to find a compatible Vulkan Driver\n", w, 240); if (!wcsstr(w, L"no working Vulkan driver")) return 9064;
            LaunchCrashReason("--- Error ---\nvkQueueSubmit returned vk::Result::eErrorDeviceLost\n", w, 240); if (!wcsstr(w, L"stopped answering")) return 9064;
            LaunchCrashReason("--- Error ---\nvkAllocateMemory returned vk::Result::eErrorOutOfDeviceMemory\n", w, 240); if (!wcsstr(w, L"memory was full")) return 9064;
            /* a retried allocation long before the end is not the cause, nor is anything in a log that ends without an error */
            LaunchCrashReason("vk::Result::eErrorOutOfDeviceMemory, retrying\n--- Error ---\nNot implemented (x)\n", w, 240); if (w[0]) return 9065;
            LaunchCrashReason("", w, 240); if (w[0]) return 9065;
            LaunchExitReason(0xC0000135ul, w, 240); if (!wcsstr(w, L"never started") || wcslen(w) > 238) return 9102;   /* a DLL is missing */
            LaunchExitReason(0xC0000139ul, w, 240); if (!wcsstr(w, L"never started")) return 9102;
            LaunchExitReason(0xC0000005ul, w, 240); if (w[0]) return 9102;                    /* a plain crash says nothing here */
            LaunchExitReason(1, w, 240); if (w[0]) return 9102;
            LaunchExitReason(0xCFFFFFFFul, w, 240); if (!wcsstr(w, L"stopped answering") || !wcsstr(w, L"If this was the first start after an update, wait longer") || wcslen(w) > 238) return 9316;      /* its window did not answer */
            static const unsigned long NOTHUNG[] = { 0xCFFFFFFEul, 0xD0000000ul, 0xFFFFFFFFul, 0x0FFFFFFFul };
            for (int i = 0; i < 4; i++) { LaunchExitReason(NOTHUNG[i], w, 240); if (w[0]) return 9316; }
            {   static const struct { const char *log; const wchar_t *want; } DIED[] = {
                    { "DLSS: asking the video driver for the graphics device; 1.0 of 20.0 GB left\n", L"DLSS started" },
                    { "DLSS: asking the video driver for the graphics device\nDLSS: graphics device ready\nx\n", NULL },
                    { "DLSS: graphics device ready\nDLSS: starting NVIDIA's DLSS\nDLSS start: thread 1: exception\n", L"DLSS started" },
                    { "DLSS: starting NVIDIA's DLSS\nDLSS: on, model folder x\nDLSS: creating 1x1 to 2x2\n", L"DLSS started" },
                    { "DLSS: starting NVIDIA's DLSS\nWARNING: DLSS: NVIDIA's DLSS crashed\nx\n", NULL },
                    { "DLSS: starting NVIDIA's DLSS\nWARNING: DLSS: NVIDIA's DLSS crashed\nWindows cannot load files or start threads\n", L"DLSS started" },
                    { "DLSS: on, model folder x\nDLSS: creating 1x1 to 2x2\nDLSS: feature DLSS quality\nx\n", NULL },
                    { "FSR: starting AMD's FSR\nFSR: upscalers on this device: 3.1.6\n", L"FSR started" },
                    { "FSR: starting AMD's FSR\nFSR: on, sharpness 0.30\nFG: starting AMD's frame generation\n", L"frame generation started" },
                    { "FG: starting AMD's frame generation\nFG: ready\nFG: making AMD's frame-generation swapchain\n", L"frame generation started" },
                    { "FG: making AMD's frame-generation swapchain\nFG: on, 1x1\nFG: creating 1x1\n", L"frame generation started" },
                    { "FG: making AMD's frame-generation swapchain\nFG: on, 1x1\nFG: creating 1x1\nFG: context 3.1 1x1\n", NULL },
                    { "FG: creating 1x1\nWARNING: FG: AMD's code crashed (create)\nx\n", NULL },
                    { "FG: creating 1x1\nWARNING: FG: AMD's code crashed (create)\nWindows cannot load files or start threads\n", L"frame generation started" },
                    { "Streamline: starting\nStreamline start: thread 1\n", L"Streamline started" },
                    { "Streamline: starting\nStreamline: Result::eErrorNoPlugins\nReflex: not loaded: slInit failed\n", NULL } };
                for (int i = 0; i < (int)(sizeof DIED / sizeof DIED[0]); i++) {
                    LaunchCrashReason(DIED[i].log, w, 240);
                    if (DIED[i].want ? !wcsstr(w, DIED[i].want) || !wcsstr(w, L"with the log.") : w[0]) return 9069;   /* whole, not cut */
                }
            }
            LaunchCrashReason("fork-draws: the second drawing thread does not come back (x)\nfps\n--- Error ---\nNot implemented (x)\n", w, 240);
            if (!wcsstr(w, L"Multi-thread rendering off")) return 9064;
            LaunchCrashReason("fork-draws: forks=1 dropped-forks=0\n--- Error ---\nNot implemented (x)\n", w, 240); if (w[0]) return 9065;
        }
        {   /* the game's version from param.json */
            wchar_t dir[MAX_PATH], sce[MAX_PATH], file[MAX_PATH], ver[32];
            if (LaunchGameVersionOld(L"") || LaunchGameVersionOld(L"unknown") || LaunchGameVersionOld(L"01.006.000") || LaunchGameVersionOld(L"01.010.000")
                || LaunchGameVersionOld(L"02.000.000") || !LaunchGameVersionOld(L"01.005.000") || !LaunchGameVersionOld(L"01.004.000")) return 9060;
            GetTempPathW(MAX_PATH, dir); JoinPath(sce, MAX_PATH, dir, L"sce_sys"); JoinPath(file, MAX_PATH, sce, L"param.json");
            LaunchGameVersion(L"", ver, 32); if (ver[0]) return 9061;
            CreateDirectoryW(sce, NULL);
            if (!LaunchGameInfoMissing(L"") || !LaunchGameInfoMissing(dir)) return 9072;   /* the folder alone is not enough */
            FILE *pf = _wfopen(file, L"wb"); if (!pf) return 9061;
            fputs("{\n  \"contentId\": \"X\",\n  \"contentVersion\": \"01.005.000\",\n  \"titleId\": \"PPSA23566\"\n}\n", pf); fclose(pf);
            const int missing = LaunchGameInfoMissing(dir);
            LaunchGameVersion(dir, ver, 32); DeleteFileW(file); RemoveDirectoryW(sce);
            if (missing) return 9072;
            if (wcscmp(ver, L"01.005.000")) return 9061;
        }
        {   /* the game without its param.json, and another game */
            static const unsigned char CLK[] = { 0x48,0x8B,0x43,0x20,0x4D,0x89,0xEC,0x4C,0x2B,0x63,0x38,0x48,0x8D,0x7D,0xC8,0x48,0x89,0x45,0xC8 },
                                       CLK3[] = { 0xC4,0xC1,0x7A,0x10,0x47,0x04 };
            wchar_t tmp[MAX_PATH], dir[MAX_PATH], sce[MAX_PATH], file[MAX_PATH], eboot[MAX_PATH], ver[64], title[32]; int bad = 0;
            GetTempPathW(MAX_PATH, tmp); JoinPath(dir, MAX_PATH, tmp, L"EA SPORTS\x2122 UFC\xAE 6 selftest"); JoinPath(sce, MAX_PATH, dir, L"sce_sys");
            JoinPath(file, MAX_PATH, sce, L"param.json"); JoinPath(eboot, MAX_PATH, dir, L"eboot.bin");
            CreateDirectoryW(dir, NULL); CreateDirectoryW(sce, NULL); DeleteFileW(file);
            unsigned char *e = (unsigned char *)calloc(1, 0x4000 + 0x36000);
            if (!e) return 9068;
            e[0] = 0x7F; e[1] = 'E'; e[2] = 'L'; e[3] = 'F'; e[32] = 64; e[54] = 56; e[56] = 1; e[64] = 1; e[64 + 9] = 0x40; e[64 + 33] = 0x60; e[64 + 34] = 3;
            for (int pass = 0; pass < 2 && !bad; pass++) {   /* any program, then with UFC 6's clock */
                if (pass) { memcpy(e + 0x4000 + 0x35156, CLK, 19); memcpy(e + 0x4000 + 0x3517B, CLK, 4); memcpy(e + 0x4000 + 0x3538F, CLK3, 6); }
                FILE *f = _wfopen(eboot, L"wb"); if (!f) { bad = 9068; break; }
                fwrite(e, 1, 0x4000 + 0x36000, f); fclose(f);
                int g = GameInfo(dir, title, 32, ver, 64);
                if (pass ? g != GAME_CODE || wcscmp(title, L"PPSA23566") || wcscmp(ver, L"01.004.000") : g != GAME_UNKNOWN || title[0] || ver[0]) bad = 9069;
                f = _wfopen(file, L"wb"); if (!f) { bad = 9068; break; }
                fputs("{\"titleId\": \"PPSA03541\", \"contentVersion\": \"01.031.000\"}", f); fclose(f);
                g = GameInfo(dir, title, 32, ver, 64);   /* UFC 5; with UFC 6's code: another region's title ID */
                if (g != (pass ? GAME_PARAM : GAME_OTHER) || wcscmp(title, L"PPSA03541")) bad = 9070;
                LaunchConfig gc = { 0 }; int gv[NLOPTS] = { 0 }; LaunchPathStatus gs;
                lstrcpynW(gc.gameDir, dir, MAX_PATH); LaunchValidatePaths(gv, &gc, &gs);
                if (gs.itemOk[LPATH_GAME] != pass || (!pass && wcscmp(gs.itemMsg[LPATH_GAME], L"This is UFC 5, not UFC 6"))) bad = 9071;
                DeleteFileW(file);
            }
            free(e); DeleteFileW(eboot); RemoveDirectoryW(sce); RemoveDirectoryW(dir);
            if (bad) return bad;
        }
        {   char o[40];
            LaunchLogSkipped("x\nGame cheat skipped: No crowd 1 (its bytes differ in this copy of the game)\nGame cheat skipped: No crowd 2 (its bytes)\r\n"
                             "Game cheat skipped: Pace v3: code 1 (its bytes)\nGame cheat skipped: A very long name that does not fit (x)\n", o, sizeof o);
            if (strcmp(o, "No crowd, Pace v3")) return 9062;
            LaunchLogSkipped("Game cheat moved: No crowd 1\n", o, sizeof o); if (o[0]) return 9062;
        }
        if (LaunchUpscaler(&big) != 1 || LaunchUpscaler(&amd) != 2 || LaunchUpscaler(&gtx) != 2 || LaunchUpscaler(&none) != 1) return 9050;
    }
    {   /* PS5 Pro + FSR: summary and the fsr folder beside the dlss folder */
        int a[NLOPTS]; memcpy(a, tv, sizeof a); a[LO_PRO] = 2; a[LO_DLSS] = 1;
        wchar_t s[128], d[MAX_PATH]; LaunchFormatSummary(a, s, 128);
        if (!wcsstr(s, L"FSR Quality")) return 9034;
        LaunchConfig c; ZeroMemory(&c, sizeof c); lstrcpyW(c.dlssDir, L"C:\\x\\novo\\dlss"); LaunchFsrDir(&c, d, MAX_PATH);
        if (wcscmp(d, L"C:\\x\\novo\\fsr")) return 9035;
        LaunchFgDir(&c, d, MAX_PATH);
        if (wcscmp(d, L"C:\\x\\novo\\fsr")) return 9036;
        if (LOPTS[LO_FG].def != 0 || strcmp(LOPTS[LO_FG].id, "fg")) return 9037;
        if (LOPTS[LO_LOWLAT].def != 0 || strcmp(LOPTS[LO_LOWLAT].id, "lowlat")) return 9041;
        {   /* NVIDIA frame generation: all six NVIDIA files missing, no unlocker, in an empty folder */
            wchar_t miss[160]; int unl = 1;
            if (LOPTS[LO_FG].nvals != 3 || LaunchNvFgStatus(&c, miss, 160, &unl) != 6 || unl ||
                !wcsstr(miss, L"sl.interposer.dll") || !wcsstr(miss, L"nvngx_dlssg.dll")) return 9038;
        }
    }
    tv[LO_OUTPUT] = OUT_720; LaunchApplyPreset(LPRE_ULTRA, 1, tv, 0);   /* a preset keeps the monitor's output */
    if (tv[LO_OUTPUT] != OUT_720 || LaunchDetectPreset(tv) != LPRE_ULTRA) return 9030;

    /* 4. Command-line builder verifies all new emulator flags */
    LaunchConfig cfg; ZeroMemory(&cfg, sizeof cfg);
    wcscpy(cfg.runDir, L"C:\\kyty\\run"); wcscpy(cfg.gameDir, L"E:\\Games\\UFC6");
    wcscpy(cfg.userName, L"Champ01");
    for (int i = 0; i < NLOPTS; i++) tv[i] = LOPTS[i].def;
    tv[LO_WINDOW] = 1; tv[LO_WINSIZE] = 3; tv[LO_PRESENT] = 1; tv[LO_HDR] = 1; tv[LO_GPU] = 2;
    tv[LO_FXAA] = 1; tv[LO_AUDIO_MASTER] = 140; tv[LO_AUDIO_MAIN] = 110; tv[LO_AUDIO_MUSIC] = 80; tv[LO_AUDIO_PAD] = 45;
    tv[LO_DUALSENSE] = 1; tv[LO_CTRL_VIB] = 75; tv[LO_CTRL_VOL] = 60; tv[LO_CTRL_COLOR] = 0x01E5393F;
    tv[LO_LANG] = 1; tv[LO_TROPHY] = 1; tv[LO_ASYNC_PIPE] = 0; tv[LO_SHADER_PRE] = 0;
    wchar_t cmd[4096];
    BuildCommandLine(tv, &cfg, L"C:\\kyty\\run\\kyty_emulator.exe", L"C:\\kyty\\run\\_launcher-patch.json", 2560, 1440, cmd, 4096);
    if (!wcsstr(cmd, L"--screen-width 2560 --screen-height 1440") || wcsstr(cmd, L"--fullscreen") ||
        !wcsstr(cmd, L"--present-mode Fifo") || !wcsstr(cmd, L"--hdr") || !wcsstr(cmd, L"--gpu 1") ||
        !wcsstr(cmd, L"--fxaa true") || !wcsstr(cmd, L"--audio-master-volume 140") ||
        !wcsstr(cmd, L"--audio-main-volume 110") || !wcsstr(cmd, L"--audio-music-volume 80") ||
        !wcsstr(cmd, L"--audio-pad-speaker-volume 45") || !wcsstr(cmd, L"--dualsense-fix") ||
        !wcsstr(cmd, L"--controller-vibration 75") || !wcsstr(cmd, L"--controller-volume 60") ||
        !wcsstr(cmd, L"--controller-color #E5393F") || !wcsstr(cmd, L"--console-language 1") ||
        !wcsstr(cmd, L"--user-name \"Champ01\"") || !wcsstr(cmd, L"--trophy-notifications true") ||
        !wcsstr(cmd, L"--async-pipelines false") || wcsstr(cmd, L"--gpu-frames-ahead") ||
        !wcsstr(cmd, L"--shader-precompile false"))
        return 9013;

    /* 5. Path validation rejects non-existent paths */
    LaunchPathStatus pst;
    LaunchValidatePaths(tv, &cfg, &pst);
    if (pst.ok || pst.itemOk[LPATH_RUN] != 0 || pst.itemOk[LPATH_GAME] != 0 || pst.itemOk[LPATH_X20] != 0) return 9014;

    /* 5a. The frame cap reaches the engine; "Off" sets none (index 1 is what older versions saved for it) */
    for (int i = 0; i < 5; i++) {
        wchar_t ms[16]; const double want[5] = { 60, 0, 50, 40, 30 };
        const wchar_t *t = FRAME_MS[i];
        if (t ? fabs(1000.0 / _wtof(lstrcpynW(ms, t, 16)) - want[i]) > 0.02 : want[i] != 0) return 9045;
        /* never faster than a screen just under 60 Hz, never more than 0.02 FPS under it, unchanged on other screens */
        const double hz[6] = { 60000.0 / 1001.0, 59.951, 59.0, 0, 60.0, 143.98 };
        for (int k = 0; k < 6; k++) {
            wchar_t got[16]; LaunchFrameMs(i, hz[k], got, 16);
            double fps = got[0] ? 1000.0 / _wtof(got) : 0, screen = k == 2 ? hz[0] : hz[k];
            if (i || k > 2) { if (wcscmp(got, t ? t : L"")) return 9051; }
            else if (fps >= screen || fps < screen - 0.02) return 9052;
        }
    }
    {   /* what a tester is offered: the newest that has his card's zip, whatever the order; never an older one, one named in
           the notes, or a tag that is no plain version */
#define REL(t, z) "{\"tag_name\": \"" t "\", \"draft\": false, \"assets\": [{\"name\": \"UFC6-Kyty-" z ".zip\", \"digest\": \"sha256:" \
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\", \"browser_download_url\": \"x\"}], \"body\": \"n " t " \\\"tag_name\\\": \\\"v9\\\"\"}"
        static const char L1[] = "[" REL("v1.3.6", "v1.3.6-AMD") "," REL("v1.3.7-test3", "v1.3.7-test3-AMD") "," REL("v1.3.8-test1", "v1.3.8-test1") ","
                                 REL("v1.3.7-test2", "v1.3.7-test2-AMD") "," REL("v9 & x", "v9 & x-AMD") "]";
        static const char L2[] = "[" REL("v1.3.7", "v1.3.7") "," REL("v1.3.7-test4", "v1.3.7-test4") "]";
#undef REL
        wchar_t t[32]; char *r = LaunchNewerRelease(L1, L"v1.3.7-test1-AMD", L"-AMD", t, 32);
        int ok = r && !wcscmp(t, L"v1.3.7-test3") && strstr(r, "n v1.3.7-test3 ") && !strstr(r, "v1.3.8"); free(r);
        r = LaunchNewerRelease(L1, L"v1.3.7-test1", L"", t, 32); ok = ok && r && !wcscmp(t, L"v1.3.8-test1"); free(r);
        r = LaunchNewerRelease(L2, L"v1.3.7-test4", L"", t, 32); ok = ok && r && !wcscmp(t, L"v1.3.7"); free(r);
        if (!ok || LaunchNewerRelease(L1, L"v1.3.7-test3-AMD", L"-AMD", t, 32) || LaunchNewerRelease(L2, L"v1.3.7", L"", t, 32) ||
            LaunchNewerRelease("{\"message\": \"rate limit\"}", L"v1.0-test1", L"", t, 32) || LaunchNewerRelease(NULL, L"v1.0-test1", L"", t, 32)) return 9067;
    }
    {   /* the update's checksum: the right file's, not another one's or one quoted in the notes; and the hash itself */
        static const char J[] = "{\"tag_name\": \"v9.9\", \"name\": \"v9.9\", \"assets\": [{\"name\": \"N.zip\", \"browser_download_url\": \"x\"}, {\"name\": \"A-AMD.zip\", \"size\": 1, \"digest\": "
            "\"sha256:BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD\", \"browser_download_url\": \"x\"}, "
            "{\"name\":\"A.zip\",\"digest\":null,\"browser_download_url\":\"x\"}], \"body\": \"\\\"name\\\": \\\"B.zip\\\", \\\"digest\\\"\"}";
        static const char ABC[] = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        char hex[65]; wchar_t tmp[MAX_PATH], file[MAX_PATH]; DWORD wrote;
        if (!LaunchAssetSha256(J, L"A-AMD.zip", hex) || strcmp(hex, ABC)) return 9053;
        if (LaunchAssetSha256(J, L"N.zip", hex) || LaunchAssetSha256(J, L"A.zip", hex) || hex[0] || LaunchAssetSha256(J, L"B.zip", hex) || LaunchAssetSha256("{}", L"A.zip", hex)) return 9054;
        GetTempPathW(MAX_PATH, tmp); JoinPath(file, MAX_PATH, tmp, L"_ufc6-sha.txt");
        HANDLE h = CreateFileW(file, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (h == INVALID_HANDLE_VALUE) return 9055;
        int ok = WriteFile(h, "abc", 3, &wrote, NULL) && LaunchFileSha256(h, hex) && !strcmp(hex, ABC);
        CloseHandle(h);
        if (!ok) return 9055;
    }
    {   /* the game as one .zar file: told apart by its name and its last eight bytes */
        static const unsigned char END[8] = { 0x61, 0xbf, 0x3a, 0x01, 0x16, 0x9f, 0x52, 0xd6 };
        wchar_t tmp[MAX_PATH], good[MAX_PATH], bad[MAX_PATH], gone[MAX_PATH], title[32], ver[32]; DWORD wrote;
        GetTempPathW(MAX_PATH, tmp);
        JoinPath(good, MAX_PATH, tmp, L"_ufc6-selftest-game.ZAR"); JoinPath(bad, MAX_PATH, tmp, L"_ufc6-selftest-bad.zar");
        JoinPath(gone, MAX_PATH, tmp, L"_ufc6-selftest-gone.zar"); DeleteFileW(gone);
        HANDLE h = CreateFileW(good, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 9103;
        WriteFile(h, "packed game data", 16, &wrote, NULL); WriteFile(h, END, 8, &wrote, NULL); CloseHandle(h);
        h = CreateFileW(bad, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 9103;
        WriteFile(h, "a zip named zar", 15, &wrote, NULL); CloseHandle(h);
        if (LaunchZarFile(good) != 1 || LaunchZarFile(bad) != -1 || LaunchZarFile(gone) != -1 || LaunchZarFile(tmp) != 0 ||
            LaunchZarFile(L"") != 0 || LaunchZarFile(L".zar") != 0 || LaunchZarFile(L"C:\\Games\\UFC 6") != 0) return 9104;
        if (GameInfo(good, title, 32, ver, 32) != GAME_ZAR || title[0] || ver[0] || LaunchGameInfoMissing(good)) return 9105;
        LaunchConfig zc = { 0 }; LaunchPathStatus zs; int zv[NLOPTS] = { 0 };
        lstrcpynW(zc.gameDir, good, MAX_PATH); LaunchValidatePaths(zv, &zc, &zs);
        if (zs.itemOk[LPATH_GAME] != 1 || !wcsstr(zs.itemMsg[LPATH_GAME], L".zar")) return 9106;
        lstrcpynW(zc.gameDir, bad, MAX_PATH); LaunchValidatePaths(zv, &zc, &zs);
        if (zs.itemOk[LPATH_GAME] != 0 || wcscmp(zs.itemMsg[LPATH_GAME], L"Not a .zar game file")) return 9106;
        lstrcpynW(zc.gameDir, gone, MAX_PATH); LaunchValidatePaths(zv, &zc, &zs);
        if (zs.itemOk[LPATH_GAME] != 0 || wcscmp(zs.itemMsg[LPATH_GAME], L"Game file not found")) return 9106;
        wchar_t w[240];
        LaunchCrashReason("Archive does not contain eboot.bin: D:/games/ufc.zar\n", w, 240);
        if (!wcsstr(w, L"no eboot.bin at its top") || wcslen(w) > 238) return 9107;
        DeleteFileW(good); DeleteFileW(bad);
    }
    {   /* after a crash: which setting to turn off next */
        int rv[NLOPTS]; LaunchSession s; wchar_t a[280], w[240];
        for (int i = 0; i < NLOPTS; i++) rv[i] = LOPTS[i].def;
        if (LaunchRiskBits(rv) != LRISK_MT) return 9108;                          /* the defaults: only Multi-thread rendering */
        rv[LO_PRO] = 1; rv[LO_FG] = 2; rv[LO_LOWLAT] = 1; rv[LO_HDR] = 1;
        if (LaunchRiskBits(rv) != (LRISK_MT | LRISK_FG | LRISK_DLSS | LRISK_LOWLAT | LRISK_HDR)) return 9108;
        rv[LO_PRO] = 0;                                                          /* frame generation needs PS5 Pro mode */
        if (LaunchRiskBits(rv) != (LRISK_MT | LRISK_LOWLAT | LRISK_HDR)) return 9108;
        if (RISK_STEPS[RISK_STEP_FG].bit != LRISK_FG) return 9108;
        ZeroMemory(&s, sizeof s); s.exitKnown = 1; s.exitCode = 0xC0000005ul;
        s.ran = LRISK_SAVED | LRISK_MT | LRISK_FG | LRISK_DLSS;
        LaunchCrashAdvice(&s, LRISK_MT | LRISK_FG | LRISK_DLSS, a, 280);         /* unknown cause: the first step */
        if (!wcsstr(a, L"turn Multi-thread rendering off") || !wcsstr(a, L"next thing to try") || wcslen(a) > 200) return 9109;
        LaunchCrashAdvice(&s, LRISK_FG | LRISK_DLSS, a, 280);                    /* the player did it: say so, not the next step */
        if (!wcsstr(a, L"Multi-thread rendering is off now") || wcsstr(a, L"Frame generation")) return 9109;
        s.ran = LRISK_SAVED | LRISK_FG | LRISK_DLSS;                             /* it crashed again without it */
        LaunchCrashAdvice(&s, LRISK_FG | LRISK_DLSS, a, 280);
        if (!wcsstr(a, L"turn Frame generation off")) return 9109;
        s.ran = LRISK_SAVED | LRISK_DLSS; LaunchCrashAdvice(&s, LRISK_DLSS, a, 280);
        if (!wcsstr(a, L"PS5 Pro + FSR in place of DLSS")) return 9109;
        s.ran = LRISK_SAVED | LRISK_FSR; LaunchCrashAdvice(&s, LRISK_FSR, a, 280);
        if (!wcsstr(a, L"turn Upscaling / PS5 Pro mode off")) return 9109;
        s.ran = LRISK_SAVED; LaunchCrashAdvice(&s, LRISK_CHEATS, a, 280);
        if (!wcsstr(a, L"turn the cheats off")) return 9109;
        s.ran = LRISK_SAVED | LRISK_MT | LRISK_FG | LRISK_DLSS;                  /* the gear cheat: before every setting */
        LaunchCrashAdvice(&s, s.ran | LRISK_CHEATS | LRISK_GEAR, a, 280);
        if (!wcsstr(a, L"turn the cheat \"Unlock all gear, emotes and taunts\" off (Cheats page)") || wcsstr(a, L"Multi-thread") ||
            !wcsstr(a, L"next thing to try") || wcslen(a) > 200) return 9109;
        LaunchCrashAdvice(&s, s.ran | LRISK_CHEATS, a, 280);                     /* another cheat: the settings first, as before */
        if (!wcsstr(a, L"turn Multi-thread rendering off")) return 9109;
        s.ran = LRISK_SAVED; LaunchCrashAdvice(&s, 0, a, 280);
        if (!wcsstr(a, L"nothing to turn off")) return 9109;
        s.ran = 0; LaunchCrashAdvice(&s, LRISK_MT, a, 280);                      /* started by an older launcher */
        if (!wcsstr(a, L"turn Multi-thread rendering off")) return 9109;
        s.ran = LRISK_SAVED | LRISK_MT | LRISK_FG | LRISK_DLSS; s.hint = LHINT_DRIVER;
        LaunchCrashAdvice(&s, s.ran, a, 280);                                    /* the driver stopped answering: frame generation first */
        if (!wcsstr(a, L"turn Frame generation off")) return 9110;
        LaunchCrashAdvice(&s, s.ran | LRISK_GEAR, a, 280);                       /* and the gear cheat before that */
        if (!wcsstr(a, L"Unlock all gear") || wcsstr(a, L"Frame generation")) return 9110;
        s.ran = LRISK_SAVED | LRISK_MT; LaunchCrashAdvice(&s, LRISK_MT, a, 280);
        if (!wcsstr(a, L"turn Multi-thread rendering off")) return 9110;
        s.ran = LRISK_SAVED | LRISK_MT | LRISK_FG | LRISK_FSR; s.hint = LHINT_VRAM; LaunchCrashAdvice(&s, s.ran, a, 280);
        if (!wcsstr(a, L"Frame generation off, a lower Output resolution") || !wcsstr(a, L"Upscaler quality")) return 9110;
        s.ran = LRISK_SAVED | LRISK_MT; LaunchCrashAdvice(&s, s.ran, a, 280);
        if (wcsstr(a, L"Frame generation") || !wcsstr(a, L"Render resolution")) return 9110;
        s.hint = LHINT_SAID; LaunchCrashAdvice(&s, LRISK_MT, a, 280); if (a[0]) return 9110;   /* the reason said it already */
        s.hint = LHINT_LADDER; s.exitCode = 0; LaunchCrashAdvice(&s, LRISK_MT, a, 280); if (a[0]) return 9110;   /* no crash */
        s.exitCode = 1; s.selfExit = 1; LaunchCrashAdvice(&s, LRISK_MT, a, 280); if (a[0]) return 9110;
        /* the hints of the reasons */
        if (LaunchCrashReason("frame 1\nsomething we never saw\n", w, 240) != LHINT_LADDER || w[0]) return 9111;
        if (LaunchCrashReason("--- Error ---\nvk::Queue::submit: ErrorDeviceLost\n", w, 240) != LHINT_DRIVER || !w[0]) return 9111;
        if (LaunchCrashReason("--- Error ---\nErrorOutOfDeviceMemory\n", w, 240) != LHINT_VRAM || !w[0]) return 9111;
        if (LaunchCrashReason("--- Error ---\nfailed to create image: ErrorOutOfDeviceMemory, extent=1024x1024x1 format=141 layers=1 levels=11\n in src\\x.cpp:1\n", w, 240) != LHINT_VRAM ||
            !wcsstr(w, L"memory was full")) return 9111;
        if (LaunchCrashReason("--- Error ---\nfailed to create image: ErrorOutOfHostMemory, extent=1x1x1 format=37 layers=1 levels=1\n", w, 240) != LHINT_VRAM) return 9111;
        if (LaunchCrashReason("--- Error ---\nFailed to apply game cheat x\n", w, 240) != LHINT_SAID || !w[0]) return 9111;
        if (LaunchCrashReason("draw-packet: cmd=0xc0042700 flags=0x3f800000 known=0x20 count=9 max=6 thread=second\n--- Error ---\n"
                              "Not implemented ((flags & ~0x20u) != 0) in pm4Handlers.cpp:1740\n", w, 240) != LHINT_SAID ||
            !wcsstr(w, L"Turn Multi-thread rendering off") || wcslen(w) > 238) return 9112;
        if (LaunchCrashReason("draw-packet: cmd=0xc0042700 flags=0x00000040 known=0x20 count=6 max=6 thread=gpu\nlater: thread=second\n"
                              "--- Error ---\nNot implemented\n", w, 240) != LHINT_SAID ||
            !wcsstr(w, L"No setting changes that") || wcsstr(w, L"Multi-thread")) return 9112;
        LaunchSelfExitText(1, w, 240); if (!wcsstr(w, L"sce_sys\\param.json") || !wcsstr(w, L"Settings > Advanced") || wcslen(w) > 238) return 9113;
        LaunchSelfExitText(0, w, 240); if (wcsstr(w, L"param.json") || !wcsstr(w, L"closed by itself") || wcslen(w) > 238) return 9113;
    }
    {   /* Controls page: defaults, swaps, the game's arguments, key names */
        static LaunchControls lc; static wchar_t a[2400]; wchar_t k[24], lab[40]; int n;
        LaunchControlsDefault(&lc);
        if (LaunchKeysCustom(&lc) || LaunchPadCustom(&lc) || lc.mouseSpeed != 2) return 9114;
        if (!LaunchControlsArgs(&lc, a, 2400) || a[0]) return 9114;                 /* nothing changed: nothing is passed */
        if (wcscmp(lc.key[0], L"J") || strcmp(lc.pad[0], "South") || lc.pad[12][0]) return 9114;   /* Cross; a stick direction has no button */
        for (int i = 0; i < NLCTLS; i++) {
            if (!LCTLS[i].defKey[0] || (LCTLS[i].defPad && !LaunchPadInput(LCTLS[i].defPad))) return 9114;
            for (int j = 0; j < i; j++)
                if (!wcscmp(LCTLS[i].defKey, LCTLS[j].defKey) || !strcmp(LCTLS[i].id, LCTLS[j].id) ||
                    (LCTLS[i].defPad && LCTLS[j].defPad && !strcmp(LCTLS[i].defPad, LCTLS[j].defPad))) return 9114;
        }
        for (int i = 0; i < NLPADIN; i++) for (int j = 0; j < i; j++) if (!strcmp(LPADIN[i].id, LPADIN[j].id)) return 9114;
        if (strcmp(LPADIN[16].id, "Back")) return 9114;                             /* the menu's line is drawn above it */

        LaunchKeyAssign(&lc, 0, L"Space");                                          /* a free key */
        if (wcscmp(lc.key[0], L"Space") || !LaunchKeysCustom(&lc) || LaunchPadCustom(&lc)) return 9115;
        LaunchKeyAssign(&lc, 1, L"Space");                                          /* Circle takes it: Cross gets Circle's L */
        if (wcscmp(lc.key[1], L"Space") || wcscmp(lc.key[0], L"L")) return 9115;
        if (!LaunchControlsArgs(&lc, a, 2400)) return 9116;
        if (!wcsstr(a, L" --keymap \"Cross=L\"") || !wcsstr(a, L" --keymap \"Circle=Space\"") ||
            !wcsstr(a, L" --keymap \"L3=Left Shift\"") || !wcsstr(a, L" --keymap \"LeftStickUp=W\"") ||
            !wcsstr(a, L" --keymap \"SpeakerVolume=1\"") || !wcsstr(a, L" --keymap \"TriggerEffectIntensity=3\"") ||
            wcsstr(a, L"--padmap") || wcsstr(a, L"MouseSensitivity")) return 9116;
        n = 0; for (const wchar_t *p = a; (p = wcsstr(p, L"--keymap")) != NULL; p++) n++;
        if (n != NLCTLS + 3) return 9116;                                           /* the whole layout, as the engine needs it */
        LaunchKeyAssign(&lc, 2, L"1"); LaunchKeyAssign(&lc, 3, L"\\"); LaunchKeyAssign(&lc, 4, L"\""); LaunchKeyAssign(&lc, 5, L"Mouse:Left");
        LaunchKeyAssign(&lc, 6, L"");                                               /* and a control without a key */
        if (!LaunchControlsArgs(&lc, a, 2400)) return 9117;
        if (wcsstr(a, L"SpeakerVolume") || !wcsstr(a, L"VibrationIntensity=2") || !wcsstr(a, L" --keymap \"Square=1\"") ||
            !wcsstr(a, L" --keymap \"Triangle=\\\\\"") || !wcsstr(a, L" --keymap \"L1=\\\"\"") ||
            !wcsstr(a, L" --keymap \"R1=Mouse:Left\"") || wcsstr(a, L"\"L2=")) return 9117;
        if (LaunchControlsArgs(&lc, a, 40) || a[0]) return 9117;                    /* too little room: nothing, not half */
        LaunchControlsDefault(&lc); lc.mouseSpeed = 4;
        if (!LaunchControlsArgs(&lc, a, 2400) || wcscmp(a, L" --keymap \"MouseSensitivity=2\"")) return 9117;

        LaunchControlsDefault(&lc);
        LaunchPadAssign(&lc, 0, "East");                                            /* Cross on B: Circle gets A */
        if (strcmp(lc.pad[0], "East") || strcmp(lc.pad[1], "South") || !LaunchPadCustom(&lc) || LaunchKeysCustom(&lc)) return 9118;
        LaunchPadAssign(&lc, 4, "Paddle2");                                         /* L1 on a paddle: LB is free then */
        LaunchPadAssign(&lc, 12, "North"); LaunchPadAssign(&lc, 0, "Elbow"); LaunchPadAssign(&lc, 0, "");   /* none of these does anything */
        if (strcmp(lc.pad[4], "Paddle2") || lc.pad[12][0] || strcmp(lc.pad[0], "East") || strcmp(lc.pad[3], "North")) return 9118;
        if (!LaunchControlsArgs(&lc, a, 2400)) return 9118;
        if (!wcsstr(a, L" --padmap \"Cross=East\"") || !wcsstr(a, L" --padmap \"Circle=South\"") ||
            !wcsstr(a, L" --padmap \"L1=Paddle2\"") || !wcsstr(a, L" --padmap \"R2=RightTrigger\"") ||
            !wcsstr(a, L" --padmap \"TouchPad=Touchpad\"") || wcsstr(a, L"--keymap") || wcsstr(a, L"LeftShoulder")) return 9118;
        n = 0; for (const wchar_t *p = a; (p = wcsstr(p, L"--padmap")) != NULL; p++) n++;
        if (n != 16) return 9118;

        if (LaunchKeyName('A', 0, k, 24) != 1 || wcscmp(k, L"A")) return 9119;
        if (LaunchKeyName(VK_RETURN, 0, k, 24) != 1 || wcscmp(k, L"Return")) return 9119;
        if (LaunchKeyName(VK_RETURN, 0x01000000ul, k, 24) != 1 || wcscmp(k, L"Keypad Enter")) return 9119;
        if (LaunchKeyName(VK_F5, 0, k, 24) != 1 || wcscmp(k, L"F5")) return 9119;
        if (LaunchKeyName(VK_NUMPAD3, 0, k, 24) != 1 || wcscmp(k, L"Keypad 3")) return 9119;
        if (LaunchKeyName(VK_RSHIFT, 0, k, 24) != 1 || wcscmp(k, L"Left Shift")) return 9119;
        if (LaunchKeyName(VK_SPACE, 0, k, 24) != 1 || wcscmp(k, L"Space")) return 9119;
        if (LaunchKeyName('7', 0, k, 24) != 1 || !k[0] || k[1]) return 9119;        /* one character, whatever the layout prints */
        if (LaunchKeyName(VK_F7, 0, k, 24) != -1 || LaunchKeyName(VK_ESCAPE, 0, k, 24) != -1 || LaunchKeyName(VK_F11, 0, k, 24) != -1) return 9119;
        if (LaunchKeyName(VK_SNAPSHOT, 0, k, 24) != 0 || LaunchKeyName(VK_LWIN, 0, k, 24) != 0 || k[0]) return 9119;
        LaunchKeyLabel(L"Return", lab, 40); if (wcscmp(lab, L"Enter")) return 9120;
        LaunchKeyLabel(L"", lab, 40); if (wcscmp(lab, L"Not set")) return 9120;
        LaunchKeyLabel(L"Keypad 3", lab, 40); if (wcscmp(lab, L"Num 3")) return 9120;
        LaunchKeyLabel(L"Mouse:X1", lab, 40); if (wcscmp(lab, L"Mouse back")) return 9120;
        LaunchKeyLabel(L"Q", lab, 40); if (wcscmp(lab, L"Q")) return 9120;
    }
    {   /* NVIDIA's files: what is asked for, and the unpack step with a stand-in for tar */
        LaunchPc rtx, amd; ZeroMemory(&rtx, sizeof rtx); ZeroMemory(&amd, sizeof amd);
        rtx.vendor = 0x10DE; wcscpy(rtx.gpu, L"NVIDIA GeForce RTX 4070"); amd.vendor = 0x1002; wcscpy(amd.gpu, L"AMD Radeon RX 6700 XT");
        wchar_t tmp[MAX_PATH], work[MAX_PATH], dest[MAX_PATH], zip[MAX_PATH], probe[MAX_PATH]; char hex[65]; DWORD wrote;
        GetTempPathW(MAX_PATH, tmp); JoinPath(work, MAX_PATH, tmp, L"_ufc6-nv-work"); JoinPath(dest, MAX_PATH, tmp, L"_ufc6-nv-dlss");
        SelfTestWipe(work); SelfTestWipe(dest);
        CreateDirectoryW(work, NULL);
        LaunchConfig c; ZeroMemory(&c, sizeof c); lstrcpynW(c.dlssDir, dest, MAX_PATH);
        int a[NLOPTS]; ZeroMemory(a, sizeof a);
        if (LaunchNvNeed(a, &c, &rtx)) return 9094;                                   /* PS5 Pro off: nothing */
        a[LO_PRO] = 1;
        if (LaunchNvNeed(a, &c, &rtx) != LNV_DLSS || LaunchNvNeed(a, &c, &amd)) return 9094;
        a[LO_FG] = 2;
        if (LaunchNvNeed(a, &c, &rtx) != (LNV_DLSS | LNV_STREAMLINE)) return 9094;
        a[LO_PRO] = 2;                                                              /* FSR with NVIDIA frame generation */
        if (LaunchNvNeed(a, &c, &rtx) != LNV_STREAMLINE || LaunchNvNeed(a, &c, &amd)) return 9094;
        a[LO_FG] = 1;
        if (LaunchNvNeed(a, &c, &rtx)) return 9094;
        if (strlen(LAUNCH_SL_SHA256) != 64 || !wcsstr(LAUNCH_SL_URL, L"/v2.14.16/")) return 9095;

        JoinPath(zip, MAX_PATH, work, L"package.zip");
        HANDLE h = CreateFileW(zip, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 9096;
        int ok = WriteFile(h, "not a real zip", 14, &wrote, NULL) && LaunchFileSha256(h, hex);
        CloseHandle(h);
        if (!ok) return 9096;
        g_fakeTarCalls = 0; g_fakeTarCode = 0; g_fakeTarShort = 0;
        if (LaunchNvUnpack(zip, LAUNCH_SL_SHA256, work, dest, 0, FakeTar) != 1 || g_fakeTarCalls) return 9097;   /* not NVIDIA's package: tar never runs */
        g_fakeTarCode = 1;
        if (LaunchNvUnpack(zip, hex, work, dest, 0, FakeTar) != 2 || g_fakeTarCalls != 1) return 9098;
        g_fakeTarCode = 0; g_fakeTarShort = 1;
        if (LaunchNvUnpack(zip, hex, work, dest, 0, FakeTar) != 3) return 9099;
        JoinPath(probe, MAX_PATH, dest, L"sl.interposer.dll");
        if (PathExists(probe)) return 9099;                                         /* one wrong file: none of them moves */
        g_fakeTarShort = 0;
        if (LaunchNvUnpack(zip, hex, work, dest, 0, FakeTar) != 0 || LaunchNvFgStatus(&c, NULL, 0, NULL) != 0) return 9100;
        JoinPath(probe, MAX_PATH, dest, L"NvLowLatencyVk.dll");
        if (!PathExists(probe)) return 9100;                                        /* Reflex's file comes with them */
        JoinPath(probe, MAX_PATH, dest, L"nvngx_dlss.dll");
        a[LO_PRO] = 1; a[LO_FG] = 2;
        if (PathExists(probe) || LaunchNvNeed(a, &c, &rtx) != LNV_DLSS) return 9100;   /* without withDlss the DLSS file stays out */
        if (LaunchNvUnpack(zip, hex, work, dest, 1, FakeTar) != 0 || !PathExists(probe) || LaunchNvNeed(a, &c, &rtx)) return 9101;
        SelfTestWipe(work); SelfTestWipe(dest);
    }
    /* 5b. X20 option defaults, parent-dir derivation, and command-line format (no processes started) */
    if (strcmp(LOPTS[LO_X20].id, "x20") || LOPTS[LO_X20].def != 0) return 9016;
    if (strcmp(LOPTS[LO_ONLINE].id, "online") || LOPTS[LO_ONLINE].def != 0) return 9040;   /* Online mode starts off */
    if (strcmp(LOPTS[LO_TWO_PLAYERS].id, "two_players") || LOPTS[LO_TWO_PLAYERS].def != 0 || LOPTS[LO_TWO_PLAYERS].tab != LTAB_CONTROLS) return 9046;
    if (strcmp(LOPTS[LO_FSRVER].id, "fsr_ver") || LOPTS[LO_FSRVER].def != 0 || LOPTS[LO_FSRVER].nvals != 2) return 9047;
    if (strcmp(LOPTS[LO_CRASHREP].id, "crash_report") || LOPTS[LO_CRASHREP].def != 0 || LOPTS[LO_CRASHREP].tab != LTAB_ADVANCED) return 9048;   /* costs FPS: off */
    if (strcmp(LOPTS[LO_FASTPOLL].id, "fastpoll") || LOPTS[LO_FASTPOLL].def != 0) return 9093;
    if (strcmp(LOPTS[LO_MULTITHREAD].id, "multithread") || LOPTS[LO_MULTITHREAD].def != 1) return 9092;
    if (strcmp(LOPTS[LO_FASTCOPY].id, "fastcopy") || LOPTS[LO_FASTCOPY].def != 0 || LOPTS[LO_FASTCOPY].sure != 0) return 9091;   /* costs FPS: off, Experimental */
    if (wcsstr(LOPTS[LO_FASTCOPY].note, L"Low latency") || !wcsstr(LOPTS[LO_FASTCOPY].note, L"frame generation")) return 9161;   /* it works with Low latency (KYTY_REFLEX=0) */
    if (strcmp(LOPTS[LO_EXTRALOG].id, "extra_logs") || LOPTS[LO_EXTRALOG].def != 0 || LOPTS[LO_EXTRALOG].tab != LTAB_ADVANCED) return 9090;   /* heavier logs: off */
    {   /* a crashed engine's CPU sets are taken back, others stay; this process plays the other program */
        wchar_t tmp[MAX_PATH], file[MAX_PATH]; ULONG sz = 0, ids[2], got[8], cnt = 0;
        GetSystemCpuSetInformation(NULL, 0, &sz, GetCurrentProcess(), 0);
        BYTE *cs = malloc(sz + 1); ULONG k = 0;
        if (cs && GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)cs, sz, &sz, GetCurrentProcess(), 0))
            for (ULONG o = 0; o < sz && k < 2; o += ((PSYSTEM_CPU_SET_INFORMATION)(cs + o))->Size) ids[k++] = ((PSYSTEM_CPU_SET_INFORMATION)(cs + o))->CpuSet.Id;
        free(cs);
        GetTempPathW(MAX_PATH, tmp); JoinPath(file, MAX_PATH, tmp, L"_core-keep.txt");
        for (int round = 0; k == 2 && round < 2; round++) {   /* 0: another set stays, 1: the same set goes */
            FILE *cf = _wfopen(file, L"wb"); if (!cf) return 9048;
            fprintf(cf, round ? "%lu %lu " : "%lu ", ids[1], ids[0]); fclose(cf);
            SetProcessDefaultCpuSets(GetCurrentProcess(), ids, 2);
            int undone = LaunchCoreKeepCleanup(tmp);
            if (!GetProcessDefaultCpuSets(GetCurrentProcess(), got, 8, &cnt)) cnt = 99;
            SetProcessDefaultCpuSets(GetCurrentProcess(), NULL, 0);
            if (undone != round || cnt != (round ? 0u : 2u) || PathExists(file)) return 9049;
        }
    }
    {
        LaunchConfig xcfg; ZeroMemory(&xcfg, sizeof xcfg);
        wcscpy(xcfg.runDir, L"C:\\Users\\Demo\\kyty-ufc6\\run");
        LaunchDetectDefaultPaths(&xcfg, 0);
#ifdef UFC6_PUBLIC
        if (xcfg.x20Dir[0]) return 9017;   /* the public build has no X20 support: the folder stays empty (LaunchDetectDefaultPaths) */
#else
        if (wcscmp(xcfg.x20Dir, L"C:\\Users\\Demo\\kyty-ufc6")) return 9017;
#endif
        wchar_t xcmd[1024];
        BuildX20CommandLine(L"C:\\Users\\Demo\\kyty-ufc6", L"Local\\UFC6-Cheats-x20-stop-1", xcmd, 1024);
        if (!wcsstr(xcmd, L"\"C:\\Users\\Demo\\kyty-ufc6\\.venv\\Scripts\\python.exe\" -m x20_daemon --config \"C:\\Users\\Demo\\kyty-ufc6\\config.json\" --stop-event Local\\UFC6-Cheats-x20-stop-1"))
            return 9018;
    }

    {
        const int bu = SelfTestBaseUpscale(MINI_PATCH);
        if (bu) return bu;
        const int wp = SelfTestWinPower(MINI_PATCH);
        if (wp) return wp;
        const int tp = SelfTestTwoPlayers(MINI_PATCH);
        if (tp) return tp;
        const int ar = SelfTestAutoReport();
        if (ar) return ar;
        const int tr = SelfTestTries(MINI_PATCH);
        if (tr) return tr;
    }

    /* 6. Real portheon-patch.json byte-for-byte check (if present on this PC) */
    LaunchConfig liveCfg; LaunchLoad(tv, &liveCfg);
    wchar_t tpl[MAX_PATH]; JoinPath(tpl, MAX_PATH, liveCfg.runDir, L"portheon-patch.json");
    if (!PathExists(tpl)) return 0;

    int all[NLOPTS], v[NLOPTS];
    for (int i = 0; i < NLOPTS; i++) all[i] = (LOPTS[i].kind == LK_TOGGLE || LOPTS[i].kind == LK_TOGGLE_INV) ? 1 : LOPTS[i].def;
    all[LO_PRO] = 0; all[LO_OUTPUT] = OUT_1080; all[LO_RES] = RES_720; all[LO_SHADOWQ] = 1;
    char *p = BuildPatch(tpl, all, &nm);
    FILE *f = _wfopen(tpl, L"rb"); if (!f || !p) { free(p); return 9003; }
    static char t[1 << 20]; size_t n = fread(t, 1, sizeof t - 1, f); fclose(f); t[n] = 0;
    static const char FLOAT[] = "\"float\": 0.666667, ";   /* the only addition */
    char *fl = strstr(p, FLOAT);
    if (fl) memmove(fl, fl + sizeof FLOAT - 1, strlen(fl + sizeof FLOAT - 1) + 1);
    if (!fl || strcmp(p, t) || nm < 34) { free(p); return 9004; }
    free(p);
    const int mods = nm;   /* 34 in the first releases' file, 35 with "Faster controller reading" */

    memcpy(v, all, sizeof v); v[LO_CROWD] = 0; v[LO_RES] = RES_900; v[LO_PRO] = 0;
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 5 || strstr(p, "No crowd") || !strstr(p, "488D159395A007") || strstr(p, "},\n  ]")) { free(p); return 9005; }
    free(p);

    v[LO_CROWD] = 2;   /* Reduced: the game keeps its crowd */
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 5 || strstr(p, "No crowd")) { free(p); return 9005; }
    free(p);
    v[LO_CROWD] = 0;

    v[LO_PRO] = 1; v[LO_DLSS] = 3;
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 5 + PRO_MODS || !strstr(p, "488D158BB59807") || strstr(p, "488D159395A007") || !strstr(p, "B901090000EB02EBF7")
        || !strstr(p, "upsample 19\", \"type\": \"checkbox\", \"memory\": [{\"offset\": \"0x1B58BA4\"") || strstr(p, "},\n  ]")) { free(p); return 9007; }
    free(p);

    v[LO_PRO] = 0; v[LO_OUTPUT] = OUT_1440; v[LO_RES] = RES_1080;
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 4 || !strstr(p, "488D158BB59807") || strstr(p, "488D159395A007") || !strstr(p, "B9000A0000BE70080000")
        || !strstr(p, "\"on\": \"BAA0050000\"}]}") || strstr(p, "},\n  ]")) { free(p); return 9008; }
    free(p);

    v[LO_RES] = RES_810;   /* 1440p output, 3D at 0.75 = 1080p: the scale is free with a native output */
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 4 || !strstr(p, "488D1563CB9807") || !strstr(p, "B9000A0000BE70080000")) { free(p); return 9025; }
    free(p);
    {
        wchar_t r[16];
        LaunchResLabel(RES_810, OUT_1440, r, 16); if (wcscmp(r, L"1080p")) return 9026;
        LaunchResLabel(RES_900, OUT_1080, r, 16); if (wcscmp(r, L"900p")) return 9027;
        LaunchResLabel(RES_480, OUT_1080, r, 16); if (wcscmp(r, L"480p")) return 9028;
        LaunchResLabel(RES_1080P, OUT_1440, r, 16); if (wcscmp(r, L"1440p+")) return 9029;
    }

    v[LO_PRO] = 1;
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 4 + PRO_MODS || !strstr(p, "488D158BB59807") || !strstr(p, "B9000A0000BE70080000") || !strstr(p, "B901090000EB02EBF7")) { free(p); return 9009; }
    free(p);

    v[LO_PRO] = 0; v[LO_OUTPUT] = OUT_2160;   /* 4K: 3840x2160 = 0F00h x 0870h */
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 4 || !strstr(p, "B9000F0000BE70080000") || !strstr(p, "\"on\": \"BA70080000\"}]}") || !strstr(p, "Output 3840x2160")) { free(p); return 9020; }
    free(p);
    v[LO_OUTPUT] = OUT_720;                    /* 1280x720 = 0500h x 02D0h */
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 4 || !strstr(p, "B900050000BE70080000") || !strstr(p, "\"on\": \"BAD0020000\"}]}")) { free(p); return 9021; }
    free(p);

    /* 7. Individual film-effect toggle on real template: turning off 2 of 4 film mods removes exactly 2 mods */
    memcpy(v, all, sizeof v); v[LO_FILM_GRAIN] = 0; v[LO_FILM_DIRT] = 0;
    p = BuildPatch(tpl, v, &nm);
    if (!p || nm != mods - 2 || strstr(p, "No film grain") || strstr(p, "lens dirt") ||
        !strstr(p, "filmic pass") || !strstr(p, "vignette")) { free(p); return 9015; }
    free(p);

    return 0;
}
