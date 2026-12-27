// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The UFC 6 launcher (its name: brand.h) - native Win32 + GDI+ interface.
   One portable window, no child controls: drawn into a 32-bit back buffer (GDI ClearType text + GDI+ anti-aliased
   shapes, gradients, and runtime-loaded key art) and blitted to the window.
     UFC6-Cheats.exe                 the launcher & cheats tool
     UFC6-Cheats.exe --selftest      backend self-check, exit code 0 = passed
     UFC6-Cheats.exe --readonly      shows everything, writes nothing into the game
     UFC6-Cheats.exe --demo [page]   demo data (0-4 cheats, 5 home, 6-12 settings tabs)
     UFC6-Cheats.exe --nvidia-fetch-test   fetches NVIDIA's files from NVIDIA into a temporary folder, exit code 0 = they arrived */
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <urlmon.h>
#include <tlhelp32.h>
#include "core.h"
#include "launch.h"
#include "brand.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comdlg32.lib")

using namespace Gdiplus;

#define APP_TITLE BRAND_NAME
#ifdef UFC6_PUBLIC
#define APP_VER   BRAND_VERSION
#define APP_BUILD L"public"
#else
#define APP_VER   L"v10"
#define APP_BUILD L"developer"
#endif
#define WM_CORE          (WM_APP + 1)
#define WM_X20_TEST_DONE (WM_APP + 2)
#define WM_X20_DLG_TEXT  (WM_APP + 3)
#define WM_DLSS_DONE     (WM_APP + 4)
#define WM_UPDATE_FOUND  (WM_APP + 5)
#define WM_UPDATE_READY  (WM_APP + 6)
#define WM_NV_PROGRESS   (WM_APP + 7)

/* Color palette: midnight-blue surfaces; blue corner = what you can press, red corner = the brand's other half
   (the mark, PLAY's slash, the hero). Red anywhere else means an error or a high cost. */
enum {
    BG0      = 0x0A0E17,   /* sidebar & chrome */
    BG1      = 0x0F1420,   /* main viewport */
    SURF     = 0x161D2C,   /* card surface */
    SURF2    = 0x1F283A,   /* hover / secondary control */
    SURF3    = 0x2A354B,   /* active segment */
    LINE     = 0x222C3F,   /* hairline border */
    LINE2    = 0x36445F,   /* highlighted border */
    TXT      = 0xF1F4F9,   /* primary text */
    TXT2     = 0x9CA8BD,   /* secondary text */
    TXT3     = 0x74819A,   /* muted text */
    ACC      = BRAND_BLUE, /* primary: buttons, switches, the open page */
    ACC_HI   = 0x5B93FF,   /* hover, and the accent as text */
    RED      = BRAND_RED,  /* brand red */
    OK       = 0x2ED573,   /* emerald connected/valid */
    WARN     = 0xF5A623,   /* amber experimental/warning */
    ERRC     = 0xFF4757,   /* red error */
    INFO     = 0x58A6FF,   /* blue info */
    WHITE    = 0xFFFFFF
};

enum {
    RAIL          = 220,
    HEAD          = 64,
    STRIP         = 34,
    PAGE_MOVES    = NGROUPS,
    PAGE_PLAY     = NGROUPS + 1,
    PAGE_SETTINGS = NGROUPS + 2,
    PAGE_CONTROLS = NGROUPS + 3
};

/* ---- device & typography */
static HWND g_wnd;
static HDC g_dc;
static HBITMAP g_bmp;
static void *g_bits;
static int g_w, g_h, g_dpi = 96, g_px = 1;
static Graphics *g_g;
static HFONT F_HERO, F_PLAY, F_TITLE, F_SECT, F_NAME, F_BODY, F_SMALL, F_SMALLB, F_ICON, F_NUM;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static COLORREF Rgb(unsigned c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static Color Gc(unsigned c, BYTE a = 255) { return Color(a, (BYTE)(c >> 16), (BYTE)(c >> 8), (BYTE)c); }

static unsigned Mix(unsigned a, unsigned b, float t)
{
    int r = (int)((a >> 16 & 255) + ((int)(b >> 16 & 255) - (int)(a >> 16 & 255)) * t + .5f);
    int g = (int)((a >> 8 & 255) + ((int)(b >> 8 & 255) - (int)(a >> 8 & 255)) * t + .5f);
    int bl = (int)((a & 255) + ((int)(b & 255) - (int)(a & 255)) * t + .5f);
    return (unsigned)((r << 16) | (g << 8) | bl);
}

static HFONT MkFont(int px, int weight, const wchar_t *face)
{
    return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static void MakeFonts(void)
{
    HFONT *f[] = { &F_HERO, &F_PLAY, &F_TITLE, &F_SECT, &F_NAME, &F_BODY, &F_SMALL, &F_SMALLB, &F_ICON, &F_NUM };
    for (int i = 0; i < 10; i++) if (*f[i]) DeleteObject(*f[i]);
    F_HERO   = MkFont(32, 700, L"Segoe UI");
    F_PLAY   = MkFont(15, 700, L"Segoe UI");
    F_TITLE  = MkFont(20, 600, L"Segoe UI Semibold");
    F_SECT   = MkFont(12, 600, L"Segoe UI Semibold");
    F_NAME   = MkFont(14, 600, L"Segoe UI Semibold");
    F_BODY   = MkFont(13, 400, L"Segoe UI");
    F_SMALL  = MkFont(11, 400, L"Segoe UI");
    F_SMALLB = MkFont(11, 600, L"Segoe UI Semibold");
    F_ICON   = MkFont(15, 400, L"Segoe MDL2 Assets");
    F_NUM    = MkFont(13, 600, L"Segoe UI Semibold");
    g_px = g_dpi >= 144 ? 2 : 1;
}

static void MakeBuffer(int w, int h)
{
    static HGDIOBJ first;
    if (!g_dc) g_dc = CreateCompatibleDC(NULL);
    if (g_bmp) { SelectObject(g_dc, first); DeleteObject(g_bmp); }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    g_bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &g_bits, NULL, 0);
    first = SelectObject(g_dc, g_bmp); SetBkMode(g_dc, TRANSPARENT);
    g_w = w; g_h = h;
}

/* ---- drawing primitives */
static void Fill(int x, int y, int w, int h, unsigned c)
{
    if (w <= 0 || h <= 0) return;
    RECT r = { x, y, x + w, y + h };
    g_g->Flush(FlushIntentionSync);
    SetDCBrushColor(g_dc, Rgb(c)); FillRect(g_dc, &r, (HBRUSH)GetStockObject(DC_BRUSH)); GdiFlush();
}

static void BuildRR(GraphicsPath &p, float x, float y, float w, float h, float r)
{
    float d = 2 * r; if (d > h) d = h; if (d > w) d = w;
    if (d <= 0) p.AddRectangle(RectF(x, y, w, h));
    else {
        p.AddArc(x, y, d, d, 180, 90);
        p.AddArc(x + w - d, y, d, d, 270, 90);
        p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        p.AddArc(x, y + h - d, d, d, 90, 90);
        p.CloseFigure();
    }
}

static void FillRR(float x, float y, float w, float h, float r, unsigned c, BYTE a = 255)
{
    if (w <= 0 || h <= 0) return;
    GraphicsPath p; BuildRR(p, x, y, w, h, r);
    SolidBrush b(Gc(c, a)); g_g->FillPath(&b, &p);
}

static void Box(int x, int y, int w, int h, int r, unsigned fill, unsigned border)
{
    FillRR((float)x, (float)y, (float)w, (float)h, (float)r, border);
    FillRR((float)(x + g_px), (float)(y + g_px), (float)(w - 2 * g_px), (float)(h - 2 * g_px), (float)(r > g_px ? r - g_px : 0), fill);
}

static void Dot(float cx, float cy, float rad, unsigned c)
{
    SolidBrush b(Gc(c)); g_g->FillEllipse(&b, cx - rad, cy - rad, 2 * rad, 2 * rad);
}

static int TextW(HFONT f, const wchar_t *s)
{
    SIZE z = { 0, 0 }; SelectObject(g_dc, f); GetTextExtentPoint32W(g_dc, s, lstrlenW(s), &z); return z.cx;
}

static int Text(HFONT f, unsigned c, int x, int y, int w, int h, const wchar_t *s, UINT fl)
{
    if (w <= 0 || h <= 0 || !s || !s[0]) return 0;
    RECT r = { x, y, x + w, y + h };
    g_g->Flush(FlushIntentionSync);
    SelectObject(g_dc, f); SetTextColor(g_dc, Rgb(c));
    DrawTextW(g_dc, s, -1, &r, fl | DT_NOPREFIX | DT_END_ELLIPSIS | (fl & DT_WORDBREAK ? 0 : DT_SINGLELINE | DT_VCENTER));
    GdiFlush();
    return TextW(f, s);
}

/* ---- runtime key art (loaded from <gameDir>\sce_sys\, never embedded) */
static Image *g_heroImg = NULL;
static wchar_t g_heroLoadedDir[MAX_PATH] = L"";

static void LoadHeroArt(const wchar_t *gameDir)
{
    if (!wcscmp(gameDir, g_heroLoadedDir)) return;
    lstrcpynW(g_heroLoadedDir, gameDir, MAX_PATH);
    if (g_heroImg) { delete g_heroImg; g_heroImg = NULL; }
    if (!gameDir || !gameDir[0]) return;

    static const wchar_t *CANDS[] = {
        L"sce_sys\\pic1.png", L"sce_sys\\pic0.png", L"sce_sys\\icon0.png",
        L"sce_sys\\pic1.jpg", L"sce_sys\\pic0.jpg"
    };
    for (int i = 0; i < (int)(sizeof CANDS / sizeof CANDS[0]); i++) {
        wchar_t path[MAX_PATH];
        _snwprintf(path, MAX_PATH, L"%s\\%s", gameDir, CANDS[i]); path[MAX_PATH - 1] = 0;
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) continue;
        Image *img = Image::FromFile(path);
        if (img && img->GetLastStatus() == Ok && img->GetWidth() > 0 && img->GetHeight() > 0) {
            g_heroImg = img;
            return;
        }
        delete img;
    }
}

/* Parsectagon overlay (thyaguster, GPL-2.0), shipped beside the engine with his OK: credit + logo.
   Shown when its files sit in the run folder; the logo is parsectagon.png beside the launcher. */
static Image *g_ptgImg = NULL;
static int g_ptgLoaded = 0;
static Image *PtgLogo(void)
{
    if (g_ptgLoaded) return g_ptgImg;
    g_ptgLoaded = 1;
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(NULL, path, MAX_PATH)) return NULL;
    wchar_t *sl = wcsrchr(path, L'\\');
    if (!sl) return NULL;
    lstrcpyW(sl + 1, L"parsectagon.png");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return NULL;
    g_ptgImg = Image::FromFile(path);
    if (g_ptgImg && g_ptgImg->GetLastStatus() != Ok) { delete g_ptgImg; g_ptgImg = NULL; }
    return g_ptgImg;
}

/* ---- application state */
static Snap g_s;
static int g_page = PAGE_PLAY, g_setTab = LTAB_DISPLAY, g_advOpen = 0;
static int g_demo = 0, g_ro = 0, g_scriptMode = 0;
static float g_tog[32];
static struct { float from, to; DWORD t0; int on; } g_an[32];
static int g_scroll = 0, g_contentH = 0, g_viewH = 0;
static int g_lvlSel = 5;
static int g_dragMoney = -1, g_dragOpt = -1;
static int g_sliderX = 0, g_sliderW = 0;
static int g_dragThumb = 0, g_dragY0 = 0, g_dragS0 = 0, g_dragTrack = 0, g_dragMax = 0;
static wchar_t g_toast[240]; static unsigned g_toastSeq; static DWORD g_toastUntil;
static int g_autoFind = 0;

/* launcher state */
static int g_lv[NLOPTS];
static LaunchConfig g_cfg;
static LaunchPathStatus g_pstat;
static wchar_t g_gameVer[32];   /* the chosen game folder's version, "" = not known */
static int g_gameNoInfo;        /* that folder has no readable sce_sys\\param.json (LaunchGameInfoMissing) */
static LaunchGpuList g_gpus;
static LaunchSession g_sess;
static wchar_t g_launchMsg[300]; static int g_launchErr = 0;
static int g_editName = 0;
static wchar_t g_nameBuf[32];
static X20Status g_x20st;
static int g_x20TestBusy = 0;
static int g_dlssBusy = 0;             /* NVIDIA's files are being fetched: 1 = nvngx_dlss.dll, 2 = the Streamline package */
static wchar_t g_dlssTarget[MAX_PATH];
static volatile LONG g_nvPct = -1;     /* how far the download is, in percent; -1 = not known */
static volatile LONG g_nvStep = 0;     /* 0 = downloading, 1 = checking and unpacking */
static int g_nvNeed = 0;               /* LaunchNvNeed for the chosen options, as of RefreshPaths */
/* Updates: only a release folder (version.txt from make_release.py) checks GitHub for a newer release. */
static wchar_t g_myVer[32], g_updTag[32], g_updZipName[96], g_updApply[MAX_PATH];
static wchar_t g_updNotes[16384];                       /* notes that do not fit are not shown at all: v1.3.6's 2,351 were too long for 2048 */
static char g_updHash[65];   /* the zip's SHA-256 from GitHub's release list; empty = none listed */
static int g_updAvail = 0, g_updBusy = 0, g_updAmd = 0;
static HWND g_bleDlg = NULL;

/* hit testing */
enum {
    H_NAV, H_TOGGLE, H_WHO, H_SLIDER, H_ALLOFF, H_LEVEL, H_SETALL, H_FIND, H_SETGROUP, H_PIP, H_THUMB,
    H_PLAY, H_LOGS, H_LASTLOG, H_GOTO_SET, H_GOTO_CHEATS,
    H_STAB, H_PRESET, H_RESTORE_TAB, H_RESTORE_ALL,
    H_LTOG, H_LSEG, H_LSLIDER, H_LANG_MENU, H_GPU_MENU,
    H_COLOR_SWATCH, H_COLOR_PICK, H_NAME_BOX,
    H_BROWSE_PATH, H_DETECT_PATHS, H_ADV_TOGGLE,
    H_X20_TEST, H_X20_LOG, H_DLSS_DOWNLOAD, H_UPDATE, H_CHEATS_FOLDER, H_REPORT, H_AUTO, H_PTG_LOBBY, H_PTG_SOURCE,
    H_NVFG_SL, H_NVFG_UNLOCK, H_NVFG_DIR, H_NVFG_GET, H_BROWSE_ZAR,
    H_CTL_TAB, H_CTL_KEY, H_CTL_PAD, H_CTL_RESET, H_CTL_SPEED
};
static int g_cheatsOpen = 0;   /* the sidebar's Cheats folder starts closed */

struct Hot { RECT r; int kind, a, b; };
static Hot g_hot[1600]; static int g_nhot = 0, g_over = -1;

static void AddHot(int x, int y, int w, int h, int kind, int a, int b)
{
    if (g_nhot < (int)(sizeof g_hot / sizeof g_hot[0])) {
        Hot &t = g_hot[g_nhot++];
        t.r.left = x; t.r.top = y; t.r.right = x + w; t.r.bottom = y + h;
        t.kind = kind; t.a = a; t.b = b;
    }
}

static BOOL Over(int kind, int a, int b)
{
    return g_over >= 0 && g_over < g_nhot &&
           g_hot[g_over].kind == kind && g_hot[g_over].a == a && g_hot[g_over].b == b;
}

static void Money(wchar_t *out, int v)
{
    wchar_t n[32]; int len = 0; _snwprintf(n, 32, L"%d", v); n[31] = 0;
    int digits = lstrlenW(n); out[len++] = L'$';
    for (int i = 0; i < digits; i++) { if (i && (digits - i) % 3 == 0) out[len++] = L','; out[len++] = n[i]; }
    out[len] = 0;
}

static void RefreshPaths(void)
{
    if (g_demo) {
        ZeroMemory(&g_pstat, sizeof g_pstat);
        g_pstat.ok = 1;
        for (int i = 0; i < NLPATHS; i++) g_pstat.itemOk[i] = 1;
        wcscpy(g_pstat.itemMsg[LPATH_RUN], L"Ready (kyty_emulator.exe)");
        wcscpy(g_pstat.itemMsg[LPATH_GAME], L"Ready (eboot.bin found)");
        wcscpy(g_pstat.itemMsg[LPATH_DLSS], g_lv[LO_PRO] == 2 ? L"Ready (AMD FSR)" : g_lv[LO_PRO] ? L"Ready" : L"Not needed (PS5 Pro is Off)");
        wcscpy(g_pstat.itemMsg[LPATH_SHADERS], g_lv[LO_TUNED] ? L"Ready" : L"Not needed (Optimized shaders is Off)");
        wcscpy(g_pstat.itemMsg[LPATH_X20], L"Ready");
        if (!g_lv[LO_PRO]) g_pstat.itemOk[LPATH_DLSS] = 2;
        if (!g_lv[LO_TUNED]) g_pstat.itemOk[LPATH_SHADERS] = 2;
        g_x20st.state = g_lv[LO_X20] ? X20_RUNNING : X20_STOPPED;
        wcscpy(g_gameVer, L"01.006.000");
        return;
    }
    LaunchValidatePaths(g_lv, &g_cfg, &g_pstat);
    {
        LaunchPc pc; LaunchDetectPc(g_lv, &g_cfg, &pc);
        g_nvNeed = LaunchNvNeed(g_lv, &g_cfg, &pc);
    }
    LaunchGameVersion(g_cfg.gameDir, g_gameVer, 32);
    g_gameNoInfo = LaunchGameInfoMissing(g_cfg.gameDir);
    X20GetStatus(&g_cfg, &g_x20st);
    LoadHeroArt(g_cfg.gameDir);
}

/* PS5 Pro + DLSS is chosen on a card that can run it, and the only thing in the way is NVIDIA's nvngx_dlss.dll */
static int NvDlssOnlyMissing(void)
{
    return !g_demo && !g_pstat.ok && (g_nvNeed & LNV_DLSS) && g_pstat.itemOk[LPATH_RUN] && g_pstat.itemOk[LPATH_GAME] &&
           !g_pstat.itemOk[LPATH_DLSS] && g_pstat.itemOk[LPATH_SHADERS];
}

/* What a button says while NVIDIA's files are fetched */
static const wchar_t *NvBusyText(wchar_t *buf, int n)
{
    LONG pct = g_nvPct;
    if (g_nvStep) lstrcpynW(buf, L"Unpacking...", n);
    else if (pct >= 0) _snwprintf(buf, n, L"Downloading %ld%%", pct);
    else lstrcpynW(buf, L"Downloading...", n);
    buf[n - 1] = 0;
    return buf;
}

/* ---- reusable UI components */
static void Toggle(int x, int y, float v, int dim)
{
    int w = S(42), h = S(22); float k = (float)S(16), in = (h - k) / 2.f;
    unsigned on = dim ? Mix(SURF, ACC, .45f) : ACC, track = Mix(SURF2, on, v), knob = Mix(TXT2, WHITE, v);
    FillRR((float)x, (float)y, (float)w, (float)h, h / 2.f, Mix(LINE2, on, v));
    FillRR((float)x + g_px, (float)y + g_px, (float)w - 2 * g_px, (float)h - 2 * g_px, h / 2.f - g_px, track);
    Dot(x + in + k / 2 + (w - 2 * in - k) * v, y + h / 2.f, k / 2, knob);
}

static int Pill(int xr, int y, const wchar_t *s, unsigned col, int dot)
{
    int tw = TextW(F_SMALLB, s), h = S(22), w = tw + S(16) + (dot ? S(12) : 0), x = xr - w;
    FillRR((float)x, (float)y, (float)w, (float)h, h / 2.f, Mix(SURF, col, .16f));
    if (dot) Dot((float)(x + S(8) + S(3)), y + h / 2.f, (float)S(3), col);
    Text(F_SMALLB, col, x + S(8) + (dot ? S(12) : 0), y, tw + S(4), h, s, 0);
    return w;
}

static int BadgeL(int x, int y, const wchar_t *s, unsigned col)
{
    int tw = TextW(F_SMALLB, s) + S(14), h = S(19);
    Box(x, y, tw, h, S(9), Mix(SURF, col, .10f), Mix(SURF, col, .55f));
    Text(F_SMALLB, col, x, y, tw, h, s, DT_CENTER);
    return tw;
}

static void Segmented(int x, int y, const wchar_t **items, int n, int sel, int segw, int kind, int a, int disabled = 0)
{
    int h = S(30);
    Box(x, y, n * segw + 2 * S(2), h, S(7), BG0, disabled ? LINE : LINE);
    for (int i = 0; i < n; i++) {
        int sx = x + S(2) + i * segw;
        if (!disabled && i == sel)
            FillRR((float)sx, (float)(y + S(2)), (float)segw, (float)(h - 2 * S(2)), (float)S(5), SURF3);
        else if (!disabled && Over(kind, a, i))
            FillRR((float)sx, (float)(y + S(2)), (float)segw, (float)(h - 2 * S(2)), (float)S(5), SURF2);
        unsigned tc = disabled ? TXT3 : (i == sel ? TXT : TXT2);
        Text(i == sel && !disabled ? F_SMALLB : F_SMALL, tc, sx, y, segw, h, items[i], DT_CENTER);
        if (!disabled) AddHot(sx, y, segw, h, kind, a, i);
    }
}

static void Button(int x, int y, int w, int h, const wchar_t *s, int style, int kind, int a, int b = 0, int disabled = 0)
{
    int over = !disabled && Over(kind, a, b);
    if (style == 0) {
        unsigned bg = disabled ? SURF2 : (over ? ACC_HI : ACC);
        FillRR((float)x, (float)y, (float)w, (float)h, (float)S(7), bg);
    } else if (style == 1) {
        Box(x, y, w, h, S(7), over ? SURF3 : SURF2, over ? LINE2 : LINE);
    } else if (style == 3) { /* subtle accent outline */
        Box(x, y, w, h, S(7), over ? Mix(SURF, ACC, .22f) : Mix(SURF, ACC, .12f), Mix(SURF, ACC, .55f));
    }
    unsigned tc = disabled ? TXT3 : (style == 0 ? WHITE : style == 1 ? TXT : style == 3 ? ACC_HI : (over ? TXT : TXT2));
    Text(F_SMALLB, tc, x, y, w, h, s, DT_CENTER);
    if (!disabled) AddHot(x, y, w, h, kind, a, b);
}

/* ---- the brand's mark: a tile cut by a slash, red left and blue right, with a white W */
static const float MARK_W[][2] = {   /* the W's left half in a 1 x 1 tile, the right half mirrors it; makeicon.py reads it */
    { .10f, .27f }, { .26f, .27f }, { .345f, .555f }, { .425f, .27f }, { .50f, .27f },
    { .50f, .485f }, { .425f, .74f }, { .265f, .74f }
};
enum { NMARK = sizeof MARK_W / sizeof MARK_W[0] };

/* fills the clip's left part up to a slash through (cut, middle), leaning right at the top */
static void Slash(float x, float y, float cut, float h, float lean, Color c)
{
    PointF p[4] = { PointF(x, y), PointF(cut + lean, y), PointF(cut - lean, y + h), PointF(x, y + h) };
    SolidBrush b(c); g_g->FillPolygon(&b, p, 4);
}

static void MarkW(float x, float y, float size, Color left, Color right)
{
    PointF p[NMARK];
    for (int side = 0; side < 2; side++) {
        for (int i = 0; i < NMARK; i++) p[i] = PointF(x + (side ? 1 - MARK_W[i][0] : MARK_W[i][0]) * size, y + MARK_W[i][1] * size);
        SolidBrush b(side ? right : left); g_g->FillPolygon(&b, p, NMARK);
    }
}

static void Mark(int x, int y, int size)
{
    GraphicsPath tile; BuildRR(tile, (float)x, (float)y, (float)size, (float)size, size * .22f);
    SolidBrush blue(Gc(BRAND_BLUE)); g_g->FillPath(&blue, &tile);
    GraphicsState st = g_g->Save();
    g_g->SetClip(&tile);
    Slash((float)x, (float)y, x + size * .5f, (float)size, size * .12f, Gc(RED));
    MarkW((float)x, (float)y, (float)size, Gc(WHITE), Gc(WHITE));
    g_g->Restore(st);
}

/* PLAY and CHOOSE GAME: the icon in the red corner, the word on blue */
static void PlayButton(int x, int y, int w, int h, const wchar_t *icon, const wchar_t *word, int kind, int a)
{
    int over = Over(kind, a, 0);
    GraphicsPath box; BuildRR(box, (float)x, (float)y, (float)w, (float)h, (float)S(10));
    SolidBrush blue(Gc(over ? ACC_HI : ACC)); g_g->FillPath(&blue, &box);
    GraphicsState st = g_g->Save();
    g_g->SetClip(&box);
    Slash((float)x, (float)y, (float)(x + S(50)), (float)h, (float)S(8), Gc(over ? Mix(RED, WHITE, .16f) : RED));
    g_g->Restore(st);
    Text(F_ICON, WHITE, x, y, S(48), h, icon, DT_CENTER);
    Text(F_PLAY, WHITE, x + S(54), y, w - S(60), h, word, DT_CENTER);
    AddHot(x, y, w, h, kind, a, 0);
}

/* ---- HOME / PLAY HERO SCREEN */
static void DrawHeroBackdrop(int x, int y, int w, int h)
{
    GraphicsPath clip; BuildRR(clip, (float)x, (float)y, (float)w, (float)h, (float)S(12));
    GraphicsState st = g_g->Save();
    g_g->SetClip(&clip);

    if (g_heroImg) {
        g_g->SetInterpolationMode(InterpolationModeHighQualityBicubic);
        float iw = (float)g_heroImg->GetWidth(), ih = (float)g_heroImg->GetHeight();
        float sx = (float)w / iw, sy = (float)h / ih, sc = sx > sy ? sx : sy;
        float dw = iw * sc, dh = ih * sc;
        float dx = x + (w - dw) * 0.5f, dy = y + (h - dh) * 0.35f;
        g_g->DrawImage(g_heroImg, RectF(dx, dy, dw, dh));
        /* cinematic gradient scrim over key art */
        LinearGradientBrush scrim(Point(x, y), Point(x, y + h), Gc(BG0, 70), Gc(BG0, 240));
        g_g->FillRectangle(&scrim, x, y, w, h);
        LinearGradientBrush side(Point(x, y), Point(x + w, y), Gc(BG0, 210), Gc(BG0, 35));
        g_g->FillRectangle(&side, x, y, w, h);
    } else {
        /* no game art: the two corners, red light from the left and blue from the right, and the W large on the right */
        LinearGradientBrush bg(Point(x, y), Point(x + w, y + h), Gc(SURF), Gc(BG0));
        g_g->FillRectangle(&bg, x, y, w, h);
        for (int k = 0; k < 2; k++) {
            unsigned c = k ? ACC : RED;
            GraphicsPath gp; gp.AddEllipse(k ? x + w * .42f : x - w * .38f, y - h * .55f, w * .92f, h * 2.1f);
            PathGradientBrush glow(&gp);
            glow.SetCenterColor(Gc(c, k ? 74 : 58));
            Color rim = Gc(c, 0); int cnt = 1; glow.SetSurroundColors(&rim, &cnt);
            g_g->FillPath(&glow, &gp);
        }
        MarkW(x + w - h * 1.62f, y - h * .34f, h * 1.62f, Gc(RED, 60), Gc(ACC, 82));
    }

    g_g->Restore(st);
    /* crisp 1px outer border */
    Pen border(Gc(LINE2, 160), (REAL)g_px);
    g_g->DrawPath(&border, &clip);
}

/* The settings as they are, for the advice after a crash. */
static unsigned RiskNow(void)
{
    unsigned b = LaunchRiskBits(g_lv);
    for (int c = 0; c < NCHEATS; c++) if (g_s.want[c]) b |= strcmp(CHEATS[c].id, LAUNCH_GEAR_CHEAT_ID) ? LRISK_CHEATS : LRISK_CHEATS | LRISK_GEAR;
    return b;
}

/* The last game, with the one cause that needs the game folder: the game ended itself. */
static void ReadSession(void)
{
    LaunchGetLastSession(&g_sess);
    if (g_sess.selfExit && !g_sess.why[0]) LaunchSelfExitText(LaunchGameInfoMissing(g_cfg.gameDir), g_sess.why, 240);
}

static void PagePlay(int x, int y0, int w)
{
    int y = y0 - g_scroll;
    int running = !g_demo && LaunchRunning();
    int elsewhere = !running && g_s.game == G_CONNECTED;

    /* 1. Hero banner */
    int hh = S(248);
    DrawHeroBackdrop(x, y, w, hh);

    /* Top-left tag */
    wchar_t idle[64]; _snwprintf(idle, 64, g_gameVer[0] ? L"KYTY PS5  \x00B7  %.6s" : L"KYTY PS5", g_gameVer); idle[63] = 0;
    const wchar_t *tag = running ? L"RUNNING" : (elsewhere ? L"RUNNING (EXTERNAL)" : idle);
    unsigned tagCol = (running || elsewhere) ? OK : TXT2;
    int tagW = TextW(F_SMALLB, tag) + S(26);
    FillRR((float)(x + S(24)), (float)(y + S(22)), (float)tagW, (float)S(24), (float)S(12), BG0, 200);
    Dot((float)(x + S(36)), (float)(y + S(34)), S(7) / 2.f, (running || elsewhere) ? OK : ACC);
    Text(F_SMALLB, tagCol, x + S(44), y + S(22), tagW - S(20), S(24), tag, 0);

    /* Bottom-left title + active preset summary */
    wchar_t sum[220];
    LaunchFormatSummary(g_lv, sum, 220);
    Text(F_HERO, WHITE, x + S(24), y + hh - S(112), w - S(260), S(42), L"UFC 6", 0);
    Text(F_NAME, TXT, x + S(24), y + hh - S(64), w - S(260), S(24), sum, 0);
    wchar_t last[100]; LaunchLastStartText(&g_sess, last, 100);
    const wchar_t *sub = running ? L"Game launched from this launcher. Cheats apply automatically."
                       : elsewhere ? L"Game detected in memory. Cheats are connected and live."
                       : !g_pstat.ok && g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME]
                           ? L"Choose your UFC 6 game folder once (the folder with eboot.bin), then press PLAY."
                       : g_dlssBusy == 2 ? L"Getting NVIDIA's frame generation files. PLAY comes back when it is done."
                       : g_dlssBusy ? L"Getting NVIDIA's DLSS file. PLAY comes back when it is done."
                       : NvDlssOnlyMissing() ? L"One download is missing: NVIDIA's DLSS file. Press GET DLSS."
                       : !g_pstat.ok ? L"One or more required paths need attention before launching."
                       : last[0] ? last
                       : L"Ready to launch with tuned engine switches and active patches.";
    Text(F_BODY, (!g_pstat.ok || g_dlssBusy) && !running && !elsewhere ? WARN : TXT2, x + S(24), y + hh - S(38), w - S(260), S(22), sub, 0);

    /* Bottom-right big Play CTA */
    int pbw = S(196), pbh = S(50), pbx = x + w - S(24) - pbw, pby = y + hh - S(24) - pbh;
    if (running || elsewhere) {
        Box(pbx, pby, pbw, pbh, S(10), Mix(BG0, OK, .16f), Mix(BG0, OK, .55f));
        Dot((float)(pbx + S(52)), pby + pbh / 2.f, (float)S(5), OK);
        Text(F_PLAY, OK, pbx + S(14), pby, pbw - S(14), pbh, L"RUNNING", DT_CENTER);
    } else if (!g_pstat.ok && g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME]) {
        /* first start: the one thing missing is the game folder, so the big button asks for it */
        PlayButton(pbx, pby, pbw, pbh, L"\xE8B7", L"CHOOSE GAME", H_BROWSE_PATH, LPATH_GAME);
    } else if (g_dlssBusy) {
        /* NVIDIA's files are on their way: how far, where PLAY is */
        wchar_t busy[32];
        Box(pbx, pby, pbw, pbh, S(10), SURF2, LINE2);
        Text(F_NAME, TXT2, pbx, pby, pbw, pbh, NvBusyText(busy, 32), DT_CENTER);
    } else if (NvDlssOnlyMissing()) {
        /* PS5 Pro + DLSS on an RTX card and only NVIDIA's file is missing: the big button gets it */
        PlayButton(pbx, pby, pbw, pbh, L"\xE896", L"GET DLSS", H_DLSS_DOWNLOAD, 0);
    } else if (!g_pstat.ok) {
        Box(pbx, pby, pbw, pbh, S(10), SURF2, LINE2);
        Text(F_PLAY, TXT3, pbx, pby, pbw, pbh, L"PLAY", DT_CENTER);
    } else {
        PlayButton(pbx, pby, pbw, pbh, L"\xE768", L"PLAY", H_PLAY, 0);
    }
    y += hh + S(16);

    /* 2. Path error banner if any required path is missing */
    if (!g_pstat.ok) {
        int eh = S(52);
        Box(x, y, w, eh, S(8), Mix(SURF, ERRC, .14f), Mix(SURF, ERRC, .55f));
        Text(F_ICON, ERRC, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        Text(F_BODY, TXT, x + S(44), y, w - S(190), eh,
             NvDlssOnlyMissing() && LaunchBaseUpscale(g_lv) ? L"DLSS needs NVIDIA's file (about 60 MB). Download it, or turn Upscaling off."
             : NvDlssOnlyMissing() ? L"PS5 Pro + DLSS needs NVIDIA's DLSS file (about 60 MB). Download it, or turn off PS5 Pro."
                                 : g_pstat.summary, 0);
        if (g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME])
            Button(x + w - S(130), y + S(10), S(116), S(32), L"Choose folder", 3, H_BROWSE_PATH, LPATH_GAME);
        else if (NvDlssOnlyMissing()) {
            wchar_t busy[32];
            Button(x + w - S(130), y + S(10), S(116), S(32), g_dlssBusy ? NvBusyText(busy, 32) : L"Download", 3, H_DLSS_DOWNLOAD, 0, 0, g_dlssBusy);
        } else
            Button(x + w - S(130), y + S(10), S(116), S(32), L"Fix paths", 3, H_GOTO_SET, LTAB_ADVANCED);
        y += eh + S(14);
    }

    /* 2b. An older game version: what does not fit it is left out, and we want to hear about it */
    if (g_pstat.ok && !running && !elsewhere && LaunchGameVersionOld(g_gameVer)) {
        int eh = S(58); wchar_t vm[64];
        _snwprintf(vm, 64, L"Your game is version %.6s", g_gameVer); vm[63] = 0;
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), y + S(8), w - S(60), S(22), vm, 0);
        Text(F_SMALL, TXT2, x + S(44), y + S(30), w - S(60), S(20),
             L"It should work as well as 01.006, and we are still testing that. If something is missing or it crashes, please click Report a problem.", 0);
        y += eh + S(14);
    }

    /* 2c. A game folder without its sce_sys files: PLAY still works, but players with such folders reported
       crashes at the start (GitHub #13, #36, #38) */
    if (g_pstat.ok && !running && !elsewhere && g_gameNoInfo) {
        int eh = S(76);
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), y + S(8), w - S(190), S(22), g_gameNoInfo == 1 ? L"One game file is missing" : L"This may not be UFC 6", 0);
        Text(F_SMALL, TXT2, x + S(44), y + S(31), w - S(190), S(38),
             g_gameNoInfo == 1 ? L"The game should start without sce_sys\\param.json, too. If it crashes, copy the whole sce_sys folder from your game dump "
                                 L"next to eboot.bin."
                               : L"The file sce_sys\\param.json is missing, and eboot.bin is not from a UFC 6 version we know. The game may crash at the "
                                 L"start. Please check that this is your UFC 6 folder.", DT_WORDBREAK);
        Button(x + w - S(130), y + (eh - S(32)) / 2, S(116), S(32), L"Choose folder", 3, H_BROWSE_PATH, LPATH_GAME);
        y += eh + S(14);
    }

    /* 3. Launch result message (if any) */
    if (g_launchMsg[0]) {
        int mh = S(42);
        unsigned mc = g_launchErr ? WARN : OK;
        Box(x, y, w, mh, S(8), Mix(SURF, mc, .10f), Mix(SURF, mc, .45f));
        Text(F_ICON, mc, x + S(14), y, S(20), mh, g_launchErr ? L"\xE7BA" : L"\xE73E", 0);
        Text(F_SMALL, TXT, x + S(40), y, w - S(56), mh, g_launchMsg, 0);
        y += mh + S(14);
    }

    /* 3b. The last game ended with an error: offer the report */
    if (!running && !elsewhere && g_sess.exitKnown && (g_sess.exitCode || g_sess.selfExit)) {
        wchar_t cm[160], adv[280];
        LaunchCrashAdvice(&g_sess, RiskNow(), adv, 280);                 /* which setting to turn off next, or empty */
        int eh = (g_sess.why[0] ? S(72) : adv[0] ? S(36) : S(52)) + (adv[0] ? S(38) : 0);
        _snwprintf(cm, 160, L"Your last game crashed (code 0x%08lX). Please report it: on GitHub, or on the Dynasty Team Discord server.", g_sess.exitCode); cm[159] = 0;
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        int ay = y + S(30);
        if (g_sess.why[0]) {                                             /* a cause we know: say what to do about it */
            Text(F_NAME, TXT, x + S(44), y + S(7), w - S(210), S(20), L"Why your last game closed", 0);
            Text(F_SMALL, TXT2, x + S(44), y + S(28), w - S(210), S(38), g_sess.why, DT_WORDBREAK);
            ay = y + S(68);
        } else if (adv[0])
            Text(F_SMALL, TXT2, x + S(44), y + S(8), w - S(210), S(20), cm, 0);
        else
            Text(F_BODY, TXT, x + S(44), y, w - S(210), eh, cm, 0);
        if (adv[0]) Text(F_SMALL, TXT, x + S(44), ay, w - S(210), S(38), adv, DT_WORDBREAK);
        Button(x + w - S(150), y + (eh - S(32)) / 2, S(136), S(32), L"Report a problem", 3, H_REPORT, 0);
        y += eh + S(14);
    }

    /* 4. Three overview cards: Last Session | Graphics Profile | Cheats Status */
    int gap = S(14), cw = (w - 2 * gap) / 3, ch = S(146);

    /* Card 1: Last Session */
    Box(x, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x + S(18), y + S(14), cw - S(36), S(20), L"LAST SESSION", 0);
    const wchar_t *ts = g_sess.timestamp[0] ? g_sess.timestamp : L"No sessions yet";
    Text(F_NAME, TXT, x + S(18), y + S(40), cw - S(36), S(24), ts, 0);
    Text(F_SMALL, TXT2, x + S(18), y + S(66), cw - S(36), S(20),
         g_sess.logName[0] ? g_sess.logName : L"Logs save to _Logs\\<time>_play.log", 0);
    if (g_sess.logFile[0]) {
        Button(x + S(18), y + ch - S(42), (cw - S(44)) / 2, S(28), L"Open log", 1, H_LASTLOG, 0);
        Button(x + S(26) + (cw - S(44)) / 2, y + ch - S(42), (cw - S(44)) / 2, S(28), L"Logs folder", 1, H_LOGS, 0);
    } else {
        Button(x + S(18), y + ch - S(42), cw - S(36), S(28), L"Open logs folder", 1, H_LOGS, 0);
    }

    /* Card 2: Graphics Profile */
    int x2 = x + cw + gap;
    Box(x2, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x2 + S(18), y + S(14), cw - S(36), S(20), L"GRAPHICS PROFILE", 0);
    int pre = LaunchDetectPreset(g_lv);
    wchar_t ptitle[64]; _snwprintf(ptitle, 64, L"%s Preset", LPRESET_NAME[pre]);
    Text(F_NAME, TXT, x2 + S(18), y + S(40), cw - S(36), S(24), ptitle, 0);
    wchar_t ginfo[96];
    _snwprintf(ginfo, 96, L"Shadows: %s  \x00B7  Crowd: %s",
               LOPTS[LO_SHADOWQ].vals[g_lv[LO_SHADOWQ]], LOPTS[LO_CROWD].vals[g_lv[LO_CROWD]]);
    Text(F_SMALL, TXT2, x2 + S(18), y + S(66), cw - S(36), S(20), ginfo, 0);
    Button(x2 + S(18), y + ch - S(42), cw - S(36), S(28), L"Graphics settings", 1, H_GOTO_SET, LTAB_GRAPHICS);

    /* Card 3: Cheats & Memory */
    int x3 = x2 + cw + gap;
    Box(x3, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x3 + S(18), y + S(14), cw - S(36), S(20), L"CHEATS", 0);
    int on = 0, want = 0;
    for (int c = 0; c < NCHEATS; c++) { if (g_s.state[c] == ST_ON) on++; if (g_s.want[c]) want++; }
    wchar_t ctitle[64];
    if (g_s.game == G_CONNECTED) _snwprintf(ctitle, 64, L"%d of %d active", on, NCHEATS);
    else _snwprintf(ctitle, 64, L"%d armed for launch", want);
    Text(F_NAME, TXT, x3 + S(18), y + S(40), cw - S(36), S(24), ctitle, 0);
    wchar_t conn[64]; _snwprintf(conn, 64, g_gameVer[0] ? L"Connected to UFC 6 (%.6s)" : L"Connected to UFC 6", g_gameVer); conn[63] = 0;
    const wchar_t *csub = g_s.game == G_CONNECTED ? conn
                        : g_s.game == G_DENIED ? L"Run as administrator to attach"
                        : L"Waiting for game process";
    Text(F_SMALL, g_s.game == G_CONNECTED ? OK : TXT2, x3 + S(18), y + S(66), cw - S(36), S(20), csub, 0);
    Button(x3 + S(18), y + ch - S(42), cw - S(36), S(28), L"Manage cheats", 1, H_GOTO_CHEATS, 0);

    y += ch + S(16);

    /* 4b. Parsectagon online overlay (only when its files are installed beside the engine) */
    wchar_t ptgFile[MAX_PATH];
    _snwprintf(ptgFile, MAX_PATH, L"%s\\ufc6_menu_layer.json", g_cfg.runDir); ptgFile[MAX_PATH - 1] = 0;
    if (g_demo || GetFileAttributesW(ptgFile) != INVALID_FILE_ATTRIBUTES) {
        int oh = S(84), lg = S(56);
        Box(x, y, w, oh, S(10), SURF, LINE);
        if (Image *logo = PtgLogo())
            g_g->DrawImage(logo, (REAL)(x + S(16)), (REAL)(y + (oh - lg) / 2), (REAL)lg, (REAL)lg);
        int tx = x + S(16) + lg + S(14), bw = S(132), tw = w - (tx - x) - 2 * bw - S(40);
        Text(F_NAME, TXT, tx, y + S(14), tw, S(24), L"Parsectagon Online", 0);
        Text(F_SMALL, TXT2, tx, y + S(40), tw, S(34),
             g_lv[LO_ONLINE] ? L"Online mode is on: press F10 in game for lobbies. Overlay by thyaguster."
                             : L"Casual, Ranked and Championship lobbies. Turn on Online mode in Settings > Game. Overlay by thyaguster.",
             DT_WORDBREAK);
        Button(x + w - S(16) - bw, y + (oh - S(32)) / 2, bw, S(32), L"Credits & source", 1, H_PTG_SOURCE, 0);
        Button(x + w - S(24) - 2 * bw, y + (oh - S(32)) / 2, bw, S(32), L"Online lobby", 3, H_PTG_LOBBY, 0);
        y += oh + S(16);
    }

    /* 5. Quick settings shortcuts row */
    int qh = S(54);
    Box(x, y, w, qh, S(10), SURF, LINE);
    Text(F_NAME, TXT, x + S(18), y, S(180), qh, L"Quick Settings", 0);
    int qx = x + S(160), qbw = S(102), qgap = S(8);
    for (int t = 0; t < NLTABS && qx + qbw <= x + w - S(16); t++) {
        Button(qx, y + S(12), qbw, S(30), LTAB_NAME[t], 1, H_GOTO_SET, t);
        qx += qbw + qgap;
    }
    y += qh + S(16);

    g_contentH = y + g_scroll - y0;
}

/* ---- SETTINGS SCREEN (6 PC-GAME TABS) */
static const unsigned COLOR_SWATCHES[8] = {
    0x000000, /* Default (unset) */
    0x00439C, /* PlayStation Blue */
    0xE5393F, /* UFC Crimson */
    0x2ED573, /* Emerald */
    0xF5A623, /* Amber Gold */
    0x8B5CF6, /* Violet */
    0x06B6D4, /* Cyan */
    0xF0F2F5  /* White */
};

static int SliderValAt(int mx, int sx, int sw, int minV, int maxV, int stepV)
{
    double t = sw > 0 ? (double)(mx - sx) / sw : 0.0;
    if (t < 0.0) t = 0.0; if (t > 1.0) t = 1.0;
    int v = minV + (int)(t * (maxV - minV) + stepV * 0.5);
    if (stepV > 1) v = ((v - minV) / stepV) * stepV + minV;
    if (v < minV) v = minV; if (v > maxV) v = maxV;
    return v;
}

static void DrawSettingRow(int optIdx, int x, int &y, int w)
{
    const LaunchOpt *o = &LOPTS[optIdx];
    int locked = 0;
    const wchar_t *lockNote = NULL;
    if (optIdx == LO_WINSIZE && !g_lv[LO_WINDOW]) { locked = 1; lockNote = L"Active only in Windowed mode."; }
    if (optIdx == LO_RES && g_lv[LO_PRO]) {
        locked = 1;
        lockNote = LaunchBaseUpscale(g_lv) ? L"Set by Upscaler quality." : L"Set by DLSS quality (PS5 Pro).";
    }
    if (optIdx == LO_DLSS && !g_lv[LO_PRO]) { locked = 1; lockNote = g_lv[LO_BASEUP] ? L"Choose DLSS or FSR above first." : L"Turn on PS5 Pro above to choose upscaler quality."; }
    if (optIdx == LO_FSRVER && g_lv[LO_PRO] != 2) { locked = 1; lockNote = g_lv[LO_BASEUP] ? L"Only for FSR." : L"Only for PS5 Pro + FSR."; }
    if (optIdx == LO_FG && !g_lv[LO_PRO]) { locked = 1; lockNote = g_lv[LO_BASEUP] ? L"Choose DLSS or FSR above first." : L"Turn on PS5 Pro above to use frame generation."; }
    if (optIdx == LO_LOWLAT && g_lv[LO_PRO] && g_lv[LO_FG] == 2) { locked = 1; lockNote = L"NVIDIA frame generation already uses Reflex."; }
    if (optIdx == LO_BASEUP && !g_lv[LO_PRO]) { locked = 1; lockNote = L"Choose DLSS or FSR above first."; }
    int nvfg = optIdx == LO_FG && g_lv[LO_FG] == 2 && !locked;

    int h = S(o->kind == LK_COLOR ? 92 : nvfg ? 166 : 70);
    int isRowToggle = (o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV) && !locked;
    int over = isRowToggle && Over(H_LTOG, optIdx, 0);
    Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);

    /* Title + Experimental badge + Impact hint */
    int tx = x + S(16), ty = y + S(12);
    int nw = Text(F_NAME, locked ? TXT3 : TXT, tx, ty, w - S(340), S(22), o->name, 0);
    int bx = tx + nw + S(10);
    if (!o->sure) {
        bx += BadgeL(bx, ty + S(2), L"Experimental", WARN) + S(6);
    }
    if (o->impact && o->impact[0]) {
        unsigned ic = wcsstr(o->impact, L"Very High") ? ERRC : wcsstr(o->impact, L"High") ? WARN : INFO;
        BadgeL(bx, ty + S(2), o->impact, ic);
    }
    const wchar_t *note = o->note;
    if (optIdx == LO_BASEUP && g_lv[LO_BASEUP] && g_sess.upMode == LUP_KEPT)
        note = L"Your last start kept PS5 Pro mode: that copy of the game does not take this.";
    if (optIdx == LO_FG && LaunchBaseUpscale(g_lv)) note = L"Doubles shown frames (60 to 120). Needs DLSS or FSR and a 120 Hz+ screen.";
    Text(F_BODY, locked ? TXT3 : TXT2, tx, y + S(37), w - S(340), S(20), locked && lockNote ? lockNote : note, 0);

    /* Right-side control */
    int xr = x + w - S(16);
    if (o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV) {
        int dispOn = (o->kind == LK_TOGGLE_INV) ? !g_lv[optIdx] : g_lv[optIdx];
        Toggle(xr - S(42), y + S(24), (float)dispOn, locked);
        Text(F_SMALLB, dispOn ? OK : TXT3, xr - S(86), y + S(24), S(38), S(22), dispOn ? L"On" : L"Off", DT_RIGHT);
        if (!locked) AddHot(x, y, w, h, H_LTOG, optIdx, 0);
    } else if (optIdx == LO_PRO) {
        /* Special: Off | PS5 Pro + DLSS | PS5 Pro + FSR */
        int sw1 = S(64), sw2 = S(126), sw3 = S(112), totalW = sw1 + sw2 + sw3 + S(4);
        int sx0 = xr - totalW, sy = y + S(20), sh = S(30);
        Box(sx0, sy, totalW, sh, S(7), BG0, LINE);
        const wchar_t *labs[3] = { LaunchUpscalerName(g_lv, 0), LaunchUpscalerName(g_lv, 1), LaunchUpscalerName(g_lv, 2) };
        int ws[3] = { sw1, sw2, sw3 };
        int cx = sx0 + S(2);
        for (int i = 0; i < 3; i++) {
            int dis = 0;
            int sel = (!dis && g_lv[LO_PRO] == i);
            if (sel) FillRR((float)cx, (float)(sy + S(2)), (float)ws[i], (float)(sh - S(4)), (float)S(5), SURF3);
            else if (!dis && Over(H_LSEG, LO_PRO, i)) FillRR((float)cx, (float)(sy + S(2)), (float)ws[i], (float)(sh - S(4)), (float)S(5), SURF2);
            Text(sel ? F_SMALLB : F_SMALL, dis ? TXT3 : (sel ? TXT : TXT2), cx, sy, ws[i], sh, labs[i], DT_CENTER);
            if (!dis) AddHot(cx, sy, ws[i], sh, H_LSEG, LO_PRO, i);
            cx += ws[i];
        }
    } else if (o->kind == LK_SEG) {
        int segw = o->nvals > 9 ? S(50) : o->nvals > 5 ? S(56) : o->nvals == 5 ? S(64) : o->nvals == 4 ? S(72) : o->nvals == 3 ? S(82) : S(98);
        int cw = o->nvals * segw + S(4);
        const wchar_t **items = (const wchar_t **)o->vals;
        static wchar_t resLab[11][16]; static const wchar_t *resPtr[11];
        if (optIdx == LO_RES) {   /* the 3D height of each step at the chosen output */
            for (int i = 0; i < o->nvals && i < 11; i++) { LaunchResLabel(i, g_lv[LO_OUTPUT], resLab[i], 16); resPtr[i] = resLab[i]; }
            items = resPtr;
        }
        Segmented(xr - cw, y + S(20), items, o->nvals, g_lv[optIdx], segw, H_LSEG, optIdx, locked);
    } else if (o->kind == LK_SLIDER) {
        int val = g_lv[optIdx];
        int sw = S(200), sx = xr - S(58) - sw, cy = y + S(35), th = S(5);
        float frac = (float)(val - o->minVal) / (float)(o->maxVal - o->minVal);
        float fx = sx + sw * frac;
        FillRR((float)sx, cy - th / 2.f, (float)sw, (float)th, th / 2.f, SURF3);
        FillRR((float)sx, cy - th / 2.f, fx - sx, (float)th, th / 2.f, ACC);
        Dot(fx, (float)cy, (float)S(8), BG0);
        Dot(fx, (float)cy, (float)S(6), WHITE);
        AddHot(sx - S(10), y + S(16), sw + S(20), S(38), H_LSLIDER, optIdx, sx);
        /* store width via a global when drawing (all sliders share S(200)) */
        wchar_t vb[16]; _snwprintf(vb, 16, L"%d%%", val);
        Text(F_NUM, TXT, xr - S(50), y + S(22), S(50), S(26), vb, DT_RIGHT);
    } else if (o->kind == LK_LANG) {
        int bw = S(210), bx0 = xr - bw, by0 = y + S(20);
        int overB = Over(H_LANG_MENU, 0, 0);
        Box(bx0, by0, bw, S(30), S(7), overB ? SURF3 : SURF2, overB ? LINE2 : LINE);
        int idx = g_lv[LO_LANG]; if (idx < 0 || idx > 29) idx = 18;
        Text(F_SMALLB, TXT, bx0 + S(12), by0, bw - S(34), S(30), LLANG_NAME[idx], 0);
        Text(F_ICON, TXT2, bx0 + bw - S(24), by0, S(18), S(30), L"\xE70D", DT_CENTER);
        AddHot(bx0, by0, bw, S(30), H_LANG_MENU, 0, 0);
    } else if (o->kind == LK_GPU) {
        int bw = S(240), bx0 = xr - bw, by0 = y + S(20);
        int overB = Over(H_GPU_MENU, 0, 0);
        Box(bx0, by0, bw, S(30), S(7), overB ? SURF3 : SURF2, overB ? LINE2 : LINE);
        wchar_t gl[140];
        if (g_lv[LO_GPU] == 0) wcscpy(gl, L"Auto (default)");
        else if (g_lv[LO_GPU] - 1 < g_gpus.count) _snwprintf(gl, 140, L"%d: %s", g_lv[LO_GPU] - 1, g_gpus.names[g_lv[LO_GPU] - 1]);
        else _snwprintf(gl, 140, L"GPU %d", g_lv[LO_GPU] - 1);
        gl[139] = 0;
        Text(F_SMALLB, TXT, bx0 + S(12), by0, bw - S(34), S(30), gl, 0);
        Text(F_ICON, TXT2, bx0 + bw - S(24), by0, S(18), S(30), L"\xE70D", DT_CENTER);
        AddHot(bx0, by0, bw, S(30), H_GPU_MENU, 0, 0);
    } else if (o->kind == LK_COLOR) {
        int swSz = S(22), gap = S(6), customW = S(84);
        int totalW = 8 * swSz + 7 * gap + S(10) + customW;
        int cx = xr - totalW, cy = y + S(52);
        unsigned cur = (unsigned)g_lv[LO_CTRL_COLOR];
        int isSet = (cur & 0x01000000u) != 0;
        wchar_t clab[32];
        if (isSet) _snwprintf(clab, 32, L"#%06X", cur & 0xFFFFFFu);
        else wcscpy(clab, L"Default");
        Text(F_SMALLB, isSet ? TXT : TXT2, xr - S(120), y + S(16), S(120), S(20), clab, DT_RIGHT);
        for (int i = 0; i < 8; i++) {
            int sel = (i == 0 && !isSet) || (i > 0 && isSet && (cur & 0xFFFFFFu) == COLOR_SWATCHES[i]);
            unsigned col = i == 0 ? SURF2 : COLOR_SWATCHES[i];
            Box(cx, cy, swSz, swSz, S(11), col, sel ? WHITE : (Over(H_COLOR_SWATCH, i, 0) ? TXT2 : LINE2));
            if (i == 0) Text(F_SMALL, TXT2, cx, cy, swSz, swSz, L"\x2205", DT_CENTER);
            AddHot(cx, cy, swSz, swSz, H_COLOR_SWATCH, i, 0);
            cx += swSz + gap;
        }
        Button(cx + S(4), cy - S(3), customW, S(28), L"Custom...", 1, H_COLOR_PICK, 0);
    }
    if (nvfg) {
        /* NVIDIA DLSS frame generation: NVIDIA's Streamline files go in the dlss folder (players get them
           from NVIDIA); RTX 20/30 also need MFG Unlocker by dashdogy. Neither ships with this release. */
        wchar_t miss[160], line[260], busy[32]; int unl = 0;
        int nmiss = LaunchNvFgStatus(&g_cfg, miss, 160, &unl);
        if (nmiss == 6) wcscpy(line, L"NVIDIA's frame generation files are not in the dlss folder yet. Download gets them from NVIDIA (about 280 MB).");
        else if (nmiss) _snwprintf(line, 260, L"Missing in the dlss folder: %s. Download gets them from NVIDIA (about 280 MB).", miss);
        else wcscpy(line, L"NVIDIA frame generation files found in the dlss folder.");
        line[259] = 0;
        Text(F_SMALL, nmiss ? WARN : OK, tx, y + S(64), w - S(32), S(20), line, 0);
        Text(F_SMALL, unl ? OK : TXT2, tx, y + S(86), w - S(32), S(20),
             unl ? L"MFG Unlocker found: RTX 20/30 path on (experimental; turn on Hardware-accelerated GPU scheduling)."
                 : L"RTX 40/50 need nothing more. RTX 20/30 (experimental): add MFGUnlocker.dll to the dlss folder.", 0);
        int bw = S(170), by = y + S(118);
        /* missing: the launcher fetches and unpacks NVIDIA's package itself; there: NVIDIA's page, as before */
        if (nmiss && !g_demo) Button(tx, by, bw, S(32), g_dlssBusy ? NvBusyText(busy, 32) : L"Download (NVIDIA)", 3, H_NVFG_GET, 0, 0, g_dlssBusy);
        else Button(tx, by, bw, S(32), L"Streamline (NVIDIA's page)", 1, H_NVFG_SL, 0);
        Button(tx + bw + S(10), by, bw, S(32), L"Get MFG Unlocker", 1, H_NVFG_UNLOCK, 0);
        Button(tx + 2 * (bw + S(10)), by, bw, S(32), L"Open dlss folder", 1, H_NVFG_DIR, 0);
    }
    y += h + S(8);
}

static void PageSettings(int x, int y0, int w)
{
    /* Sticky tab bar at top of viewport */
    int barH = S(46);
    int ly = y0 + barH - g_scroll;
    int firstRow = g_nhot;

    /* ---- Tab-specific content ---- */
    if (g_setTab == LTAB_GRAPHICS) {
        /* Graphics Preset strip */
        int ph = S(78);
        Box(x, ly, w, ph, S(10), SURF, LINE);
        Text(F_NAME, TXT, x + S(16), ly + S(12), S(220), S(22), L"Graphics preset", 0);
        Text(F_BODY, TXT2, x + S(16), ly + S(38), w - S(600), S(20), L"Quality options in one click.", 0);
        int curPre = LaunchDetectPreset(g_lv);
        int segw = S(74), cw = NLPRESETS * segw + S(4);
        Segmented(x + w - S(16) - cw, ly + S(24), LPRESET_NAME, NLPRESETS, curPre, segw, H_PRESET, 0);
        Button(x + w - S(16) - cw - S(160), ly + S(24), S(148), S(32), L"Auto for my PC...", 1, H_AUTO, 0);
        ly += ph + S(12);
    }

    if (g_setTab == LTAB_GAME) {
        /* Player name text box card */
        int nh = S(70);
        Box(x, ly, w, nh, S(8), SURF, g_editName ? ACC : LINE);
        Text(F_NAME, TXT, x + S(16), ly + S(12), S(220), S(22), L"Player name", 0);
        Text(F_BODY, TXT2, x + S(16), ly + S(37), w - S(300), S(20), L"Local profile name passed to --user-name (1-16 bytes).", 0);
        int ibw = S(210), ibx = x + w - S(16) - ibw, iby = ly + S(20);
        Box(ibx, iby, ibw, S(30), S(7), BG0, g_editName ? ACC : (Over(H_NAME_BOX, 0, 0) ? LINE2 : LINE));
        wchar_t disp[40];
        if (g_editName) _snwprintf(disp, 40, L"%s|", g_nameBuf);
        else lstrcpynW(disp, g_cfg.userName[0] ? g_cfg.userName : L"Player", 40);
        Text(F_SMALLB, TXT, ibx + S(10), iby, ibw - S(20), S(30), disp, 0);
        AddHot(ibx, iby, ibw, S(30), H_NAME_BOX, 0, 0);
        ly += nh + S(8);
    }

    if (g_setTab == LTAB_ADVANCED) {
        /* Section A: Installation Paths (always visible) */
        Text(F_SECT, TXT3, x, ly, S(240), S(26), L"INSTALLATION PATHS", 0);
        Button(x + w - S(156), ly - S(2), S(156), S(26), L"Auto-detect defaults", 1, H_DETECT_PATHS, 0);
        ly += S(32);

        static const wchar_t *PLAB[4] = {
            L"Emulator run folder", L"Game folder (UFC 6)", L"Upscaler folder (PS5 Pro)", L"Optimized shaders folder"
        };
        const wchar_t *pvals[4] = { g_cfg.runDir, g_cfg.gameDir, g_cfg.dlssDir, g_cfg.shaderDir };
        for (int i = 0; i < 4; i++) {
#ifdef UFC6_PUBLIC
            if (i == LPATH_RUN || i == LPATH_SHADERS) continue;   /* always the launcher's own folder */
#endif
            int ph = S(72);
            int st = g_pstat.itemOk[i];
            unsigned bc = st == 0 ? Mix(SURF, ERRC, .55f) : LINE;
            Box(x, ly, w, ph, S(8), SURF, bc);
            int nw = Text(F_NAME, TXT, x + S(16), ly + S(12), S(260), S(22), PLAB[i], 0);
            unsigned sc = st == 1 ? OK : st == 0 ? ERRC : TXT2;
            BadgeL(x + S(16) + nw + S(10), ly + S(14), g_pstat.itemMsg[i], sc);
            /* No nvngx_dlss.dll: offer NVIDIA's own copy (github.com/NVIDIA/DLSS) into a dlss folder beside the launcher. */
            int dlBtn = i == LPATH_DLSS && st == 0 && g_lv[LO_PRO] == 1 && !g_demo;
            int zarBtn = i == LPATH_GAME;   /* the game as one packed .zar file instead of a folder (experimental) */
            int dlW = zarBtn ? S(104) : S(150);
            wchar_t busy[32];
            Text(F_SMALL, TXT2, x + S(16), ly + S(38), w - S(136) - (dlBtn || zarBtn ? dlW + S(8) : 0), S(22), pvals[i][0] ? pvals[i] : L"(not set)", 0);
            if (zarBtn) Button(x + w - S(108) - S(8) - dlW, ly + S(20), dlW, S(30), L".zar file...", 1, H_BROWSE_ZAR, 0);
            if (dlBtn)
                Button(x + w - S(108) - S(8) - dlW, ly + S(20), dlW, S(30), g_dlssBusy ? NvBusyText(busy, 32) : L"Download (NVIDIA)",
                       3, H_DLSS_DOWNLOAD, 0, 0, g_dlssBusy);
            Button(x + w - S(108), ly + S(20), S(92), S(30), L"Browse...", 1, H_BROWSE_PATH, i);
            ly += ph + S(8);
        }
        ly += S(10);

        /* Section B: Collapsible Engine & Diagnostics with warning banner */
        int wh = S(62);
        int overAdv = Over(H_ADV_TOGGLE, 0, 0);
        Box(x, ly, w, wh, S(10), overAdv ? Mix(SURF2, WARN, .10f) : Mix(SURF, WARN, .08f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), ly, S(22), wh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), ly + S(10), w - S(170), S(22), L"Engine & Diagnostics (Advanced)", 0);
        Text(F_SMALL, TXT2, x + S(44), ly + S(34), w - S(170), S(20),
             L"Warning: changing engine or pipeline flags can affect stability or frame pacing.", 0);
        Button(x + w - S(112), ly + S(16), S(96), S(30), g_advOpen ? L"Collapse" : L"Expand", 1, H_ADV_TOGGLE, 0);
        AddHot(x, ly, w, wh, H_ADV_TOGGLE, 0, 0);
        ly += wh + S(10);

        if (g_advOpen) {
            /* EasySMX X20 enhancement daemon card (toggle + status pill + path + Test BLE) */
            if (!LaunchOptHidden(LO_X20)) {
                int xh = S(142);
                int xPathOk = g_pstat.itemOk[LPATH_X20] == 1;
                int xDisabled = g_x20TestBusy || g_ro;
                unsigned xBorder = !xPathOk ? Mix(SURF, ERRC, .55f) : LINE;
                Box(x, ly, w, xh, S(8), SURF, xBorder);

                /* Top row: toggle + status pill + description */
                int overTog = !xDisabled && Over(H_LTOG, LO_X20, 0);
                if (overTog) FillRR((float)(x + g_px), (float)(ly + g_px), (float)(w - 2 * g_px), (float)S(70), (float)S(7), SURF2);

                int xr = x + w - S(16);
                int dispOn = g_lv[LO_X20] ? 1 : 0;
                Toggle(xr - S(42), ly + S(22), (float)dispOn, xDisabled);
                Text(F_SMALLB, dispOn ? OK : TXT3, xr - S(84), ly + S(22), S(36), S(22), dispOn ? L"On" : L"Off", DT_RIGHT);

                /* Status pill next to toggle */
                wchar_t pillTxt[48]; unsigned pillCol = TXT2; int pillDot = 0;
                if (g_x20TestBusy) { wcscpy(pillTxt, L"Testing BLE..."); pillCol = INFO; pillDot = 1; }
                else if (g_x20st.state == X20_RUNNING) { wcscpy(pillTxt, L"Running"); pillCol = OK; pillDot = 1; }
                else if (g_x20st.state == X20_NOT_FOUND) { wcscpy(pillTxt, L"Not found"); pillCol = ERRC; pillDot = 1; }
                else if (g_x20st.state == X20_EXITED) { _snwprintf(pillTxt, 48, L"Exited (code %lu)", g_x20st.exitCode); pillCol = WARN; pillDot = 1; }
                else { wcscpy(pillTxt, L"Stopped"); pillCol = TXT2; pillDot = 0; }
                pillTxt[47] = 0;
                int pillW = Pill(xr - S(94), ly + S(22), pillTxt, pillCol, pillDot);

                int rightReserve = S(110) + pillW + S(16);
                if (g_x20st.state == X20_EXITED && g_x20st.logFile[0]) {
                    int lw = TextW(F_SMALLB, L"Open log") + S(10);
                    int lx = xr - S(94) - pillW - S(8) - lw;
                    Text(F_SMALLB, Over(H_X20_LOG, 0, 0) ? WHITE : INFO, lx, ly + S(22), lw, S(22), L"Open log", DT_CENTER);
                    AddHot(lx, ly + S(18), lw, S(30), H_X20_LOG, 0, 0);
                    rightReserve += lw + S(10);
                }

                Text(F_NAME, TXT, x + S(16), ly + S(12), w - rightReserve - S(16), S(22), LOPTS[LO_X20].name, 0);
                Text(F_SMALL, TXT2, x + S(16), ly + S(38), w - rightReserve - S(16), S(20), LOPTS[LO_X20].note, 0);
                if (!xDisabled) AddHot(x, ly, w - (g_x20st.state == X20_EXITED && g_x20st.logFile[0] ? 0 : 0), S(70), H_LTOG, LO_X20, 0);
                /* Keep Open log hitbox above H_LTOG by re-registering it last if present */
                if (g_x20st.state == X20_EXITED && g_x20st.logFile[0]) {
                    int lw = TextW(F_SMALLB, L"Open log") + S(10);
                    int lx = xr - S(94) - pillW - S(8) - lw;
                    AddHot(lx, ly + S(18), lw, S(30), H_X20_LOG, 0, 0);
                }

                Fill(x + S(16), ly + S(70), w - S(32), g_px, LINE);

                /* Bottom row: X20 suite folder + Browse... + Test BLE */
                int by = ly + S(70);
                int nw = Text(F_NAME, TXT, x + S(16), by + S(10), S(160), S(22), L"X20 suite folder", 0);
                BadgeL(x + S(16) + nw + S(10), by + S(12), g_pstat.itemMsg[LPATH_X20], xPathOk ? OK : ERRC);
                Text(F_SMALL, TXT2, x + S(16), by + S(36), w - S(300), S(22), g_cfg.x20Dir[0] ? g_cfg.x20Dir : L"(not set)", 0);

                int testW = S(164), browseW = S(88);
                Button(xr - testW, by + S(20), testW, S(30),
                       g_x20TestBusy ? L"Testing BLE..." : L"Test BLE (buzzes pad)",
                       1, H_X20_TEST, 0, 0, g_x20TestBusy || !xPathOk);
                Button(xr - testW - S(8) - browseW, by + S(20), browseW, S(30), L"Browse...", 1, H_BROWSE_PATH, LPATH_X20);
                ly += xh + S(8);
            }

            for (int i = 0; i < NLOPTS; i++)
                if (LOPTS[i].tab == LTAB_ADVANCED && i != LO_X20 && !LaunchOptHidden(i)) DrawSettingRow(i, x, ly, w);
            /* Open logs folder row */
            int lh = S(62);
            Box(x, ly, w, lh, S(8), SURF, LINE);
            Text(F_NAME, TXT, x + S(16), ly + S(10), S(240), S(22), L"Session & GPU logs", 0);
            Text(F_BODY, TXT2, x + S(16), ly + S(34), w - S(180), S(20), L"Open <runDir>\\_Logs in Explorer.", 0);
            Button(x + w - S(146), ly + S(16), S(130), S(30), L"Open logs folder", 1, H_LOGS, 0);
            ly += lh + S(8);
        }
    } else {
        for (int i = 0; i < NLOPTS; i++)
            if (LOPTS[i].tab == g_setTab && !LaunchOptHidden(i)) DrawSettingRow(i, x, ly, w);
    }

    g_contentH = ly + g_scroll - y0 + S(12);

    /* Clip hitboxes scrolled behind sticky tab bar */
    for (int i = firstRow; i < g_nhot; i++) {
        if (g_hot[i].r.top < y0 + barH - S(4)) g_hot[i].r.top = y0 + barH - S(4);
        if (g_hot[i].r.bottom <= g_hot[i].r.top) g_hot[i].r.right = g_hot[i].r.left;
    }

    /* Draw sticky tab bar on top */
    Fill(x - S(12), y0 - S(20), w + S(24), barH + S(16), BG1);
    int tx = x;
    for (int t = 0; t < NLTABS; t++) {
        int sel = (g_setTab == t), over = Over(H_STAB, t, 0);
        int tw = TextW(F_NAME, LTAB_NAME[t]) + S(24) + (t == LTAB_ADVANCED && !g_pstat.ok ? S(12) : 0);
        if (sel) FillRR((float)tx, (float)(y0 + S(2)), (float)tw, (float)S(32), (float)S(7), SURF2);
        else if (over) FillRR((float)tx, (float)(y0 + S(2)), (float)tw, (float)S(32), (float)S(7), SURF);
        if (sel) FillRR((float)(tx + S(8)), (float)(y0 + S(32)), (float)(tw - S(16)), (float)S(3), S(3) / 2.f, ACC);
        Text(sel ? F_NAME : F_BODY, sel ? TXT : TXT2, tx, y0 + S(2), tw - (t == LTAB_ADVANCED && !g_pstat.ok ? S(10) : 0), S(32), LTAB_NAME[t], DT_CENTER);
        if (t == LTAB_ADVANCED && !g_pstat.ok) Dot((float)(tx + tw - S(10)), (float)(y0 + S(18)), S(7) / 2.f, ERRC);
        AddHot(tx, y0 + S(2), tw, S(32), H_STAB, t, 0);
        tx += tw + S(4);
    }
    /* Restore defaults buttons */
    int rb2 = S(86), rb1 = S(106);
    Button(x + w - rb2, y0 + S(3), rb2, S(30), L"Restore all", 2, H_RESTORE_ALL, 0);
    Button(x + w - rb2 - rb1 - S(4), y0 + S(3), rb1, S(30), L"Restore tab", 1, H_RESTORE_TAB, g_setTab);
    Fill(x - S(12), y0 + barH - S(6), w + S(24), g_px, LINE);
}

/* ---- CHEATS PAGES (restyled, core.c unchanged) */
static const wchar_t *StateText(int c, unsigned *col, int *dot)
{
    int st = g_s.state[c], want = g_s.want[c];
    *dot = 1;
    switch (st) {
    case ST_ON:      if (want) { *col = OK; return L"Active"; } break;
    case ST_FOREIGN: *col = INFO; return L"On, set by another tool";
    case ST_DIFF:    *col = TXT2; *dot = 0; return L"Not for this game version";
    case ST_FAILED:  *col = WARN; return L"Could not write, retrying";
    case ST_BUSY:    *col = WARN; return L"Applying";
    case ST_WAIT:    if (want) { *col = WARN; return L"Game is starting"; } break;
    case ST_NOGAME:  if (want) { *col = TXT2; *dot = 0; return L"Starts with the game"; } break;
    }
    return NULL;
}

/* ---- Controls page: which key, mouse button or controller button presses which button of the PS5 pad */
static LaunchControls g_ctl;
static int g_ctlTab = 0;        /* 0 = keyboard and mouse, 1 = controller */
static int g_capture = -1;      /* the control that waits for a key, -1 = none */
static wchar_t g_ctlNote[200];  /* why the last key was not taken */

static void CtlArrow(float cx, float cy, float r, int dir, unsigned c)   /* 0 up, 1 down, 2 left, 3 right */
{
    static const float D[4][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } };
    float dx = D[dir][0], dy = D[dir][1];
    PointF pts[3] = { PointF(cx + dx * r, cy + dy * r),
                      PointF(cx - dx * r * .6f - dy * r, cy - dy * r * .6f - dx * r),
                      PointF(cx - dx * r * .6f + dy * r, cy - dy * r * .6f + dx * r) };
    SolidBrush b(Gc(c)); g_g->FillPolygon(&b, pts, 3);
}

/* A small picture of the PS5 button, 44 x 30: the four shapes in their colours, a labelled key for the rest. */
static void CtlGlyph(int ctl, int x, int y)
{
    const LaunchCtl &c = LCTLS[ctl];
    int w = S(44), h = S(30);
    float cx = x + w / 2.f, cy = y + h / 2.f, r = (float)S(7);
    if (c.group == LCG_FACE) {
        static const unsigned COL[4] = { 0x7CB2E8, 0xFF6666, 0xE38CD0, 0x40E2A0 };   /* cross, circle, square, triangle */
        Dot(cx, cy, (float)S(15), LINE2); Dot(cx, cy, (float)S(15) - g_px, BG0);
        Pen pen(Gc(COL[ctl]), (float)S(2));
        if (ctl == 0) { g_g->DrawLine(&pen, cx - r * .8f, cy - r * .8f, cx + r * .8f, cy + r * .8f);
                        g_g->DrawLine(&pen, cx - r * .8f, cy + r * .8f, cx + r * .8f, cy - r * .8f); }
        else if (ctl == 1) g_g->DrawEllipse(&pen, cx - r, cy - r, 2 * r, 2 * r);
        else if (ctl == 2) g_g->DrawRectangle(&pen, cx - r * .85f, cy - r * .85f, r * 1.7f, r * 1.7f);
        else { PointF t[3] = { PointF(cx, cy - r), PointF(cx + r, cy + r * .75f), PointF(cx - r, cy + r * .75f) };
               g_g->DrawPolygon(&pen, t, 3); }
        return;
    }
    Box(x, y + S(2), w, h - S(4), S(6), SURF2, LINE2);
    if (c.group == LCG_DPAD || c.group == LCG_LSTICK || c.group == LCG_RSTICK) {
        int dir = !strcmp(c.id + strlen(c.id) - 2, "Up") ? 0 : !strcmp(c.id + strlen(c.id) - 4, "Down") ? 1
                : !strcmp(c.id + strlen(c.id) - 4, "Left") ? 2 : 3;
        if (c.group == LCG_DPAD) CtlArrow(cx, cy, (float)S(6), dir, TXT2);
        else { Text(F_SMALLB, TXT3, x + S(4), y + S(2), S(14), h - S(4), c.group == LCG_LSTICK ? L"L" : L"R", DT_CENTER);
               CtlArrow(cx + S(7), cy, (float)S(5), dir, TXT2); }
        return;
    }
    const wchar_t *t = !strcmp(c.id, "Options") ? L"OPT" : !strcmp(c.id, "TouchPad") ? L"PAD" : !strcmp(c.id, "TouchPadRight") ? L"PAD" : NULL;
    wchar_t id[8]; _snwprintf(id, 8, L"%S", c.id); id[7] = 0;
    Text(F_SMALLB, TXT2, x, y + S(2), w, h - S(4), t ? t : id, DT_CENTER);
}

static void CtlRow(int ctl, int x, int y, int w, int pad)
{
    int rh = S(44), cw = S(176), ch = S(30), kind = pad ? H_CTL_PAD : H_CTL_KEY;
    int over = Over(kind, ctl, 0), waiting = !pad && g_capture == ctl;
    if (over || waiting) FillRR((float)(x + S(8)), (float)(y + S(2)), (float)(w - S(16)), (float)(rh - S(4)), (float)S(8), SURF2);
    CtlGlyph(ctl, x + S(18), y + (rh - S(30)) / 2);
    Text(F_BODY, TXT, x + S(76), y, w - cw - S(110), rh,
         pad && !strcmp(LCTLS[ctl].id, "TouchPad") ? L"Touchpad click" : !pad && !strcmp(LCTLS[ctl].id, "TouchPad") ? L"Touchpad, left half" : LCTLS[ctl].label, 0);

    wchar_t txt[40];
    int changed;
    if (pad) {
        const LaunchPadIn *in = LaunchPadInput(g_ctl.pad[ctl]);
        lstrcpynW(txt, in ? in->chip : L"Not set", 40);
        changed = strcmp(g_ctl.pad[ctl], LCTLS[ctl].defPad) != 0;
    } else {
        if (waiting) wcscpy(txt, L"Press a key...");
        else LaunchKeyLabel(g_ctl.key[ctl], txt, 40);
        changed = wcscmp(g_ctl.key[ctl], LCTLS[ctl].defKey) != 0;
    }
    int bx = x + w - cw - S(18), by = y + (rh - ch) / 2;
    unsigned fill = waiting ? Mix(SURF, ACC, .28f) : over ? SURF3 : BG0;
    unsigned edge = waiting ? ACC : changed ? Mix(SURF, ACC, .70f) : LINE2;
    Box(bx, by, cw, ch, S(7), fill, edge);
    Text(F_SMALLB, waiting ? WHITE : changed ? ACC_HI : TXT, bx + S(8), by, cw - S(16) - (pad ? S(14) : 0), ch, txt, DT_CENTER);
    if (pad) CtlArrow((float)(bx + cw - S(16)), by + ch / 2.f + S(1), (float)S(4), 1, over ? TXT : TXT3);   /* it opens a list */
    AddHot(x + S(8), y + S(2), w - S(16), rh - S(4), kind, ctl, 0);
}

/* One group as a card; returns its height. */
static int CtlCard(int group, int x, int y, int w, int pad)
{
    int n = 0, rh = S(44), top = S(44);
    for (int i = 0; i < NLCTLS; i++) if (LCTLS[i].group == group && (!pad || LCTLS[i].defPad)) n++;
    int h = top + n * rh + S(10);
    Box(x, y, w, h, S(10), SURF, LINE);
    wchar_t title[40]; lstrcpynW(title, LCGROUP_NAME[group], 40); CharUpperW(title);
    Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), title, 0);
    int ry = y + top;
    for (int i = 0; i < NLCTLS; i++)
        if (LCTLS[i].group == group && (!pad || LCTLS[i].defPad)) { CtlRow(i, x, ry, w, pad); ry += rh; }
    return h;
}

static void PageControls(int x, int y0, int w)
{
    int y = y0 - g_scroll, pad = g_ctlTab == 1;
    static const wchar_t *tabs[2] = { L"Keyboard and mouse", L"Controller" };
    Segmented(x, y, tabs, 2, g_ctlTab, S(176), H_CTL_TAB, 0);
    int custom = pad ? LaunchPadCustom(&g_ctl) : (LaunchKeysCustom(&g_ctl) || g_ctl.mouseSpeed != 2);
    Button(x + w - S(150), y, S(150), S(30), L"Reset to default", 1, H_CTL_RESET, g_ctlTab, 0, !custom);
    {   /* which layout is in use, at a glance */
        const wchar_t *t = custom ? L"Your own layout" : L"Default layout";
        unsigned cc = custom ? ACC_HI : TXT2;
        int tw = TextW(F_SMALLB, t), pw = tw + S(34), px = x + w - S(150) - S(12) - pw;
        Box(px, y + S(2), pw, S(26), S(13), Mix(BG1, cc, .10f), Mix(BG1, cc, .38f));
        Dot((float)(px + S(13)), (float)(y + S(15)), (float)S(4), cc);
        Text(F_SMALLB, cc, px + S(23), y + S(2), tw + S(4), S(26), t, 0);
    }
    y += S(44);
    Text(F_BODY, TXT2, x, y, w, S(40),
         pad ? L"Click a control and choose which button of your controller presses it. If another control already has that button, "
               L"the two swap. The sticks stay as they are."
             : L"Click a control, then press the key you want for it. A mouse button works too (for the left one, click the same "
               L"row again). If another control already has that key, the two swap. Esc cancels.", DT_WORDBREAK);
    y += S(48);
    if (g_ctlNote[0]) {
        Box(x, y, w, S(36), S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_SMALL, TXT, x + S(16), y, w - S(32), S(36), g_ctlNote, 0);
        y += S(46);
    }

    int gap = S(14), cw = (w - gap) / 2, ly = y, ry = y;
    if (pad) {
        ly += CtlCard(LCG_FACE, x, ly, cw, 1) + gap;       ry += CtlCard(LCG_SHOULDER, x + cw + gap, ry, cw, 1) + gap;
        ly += CtlCard(LCG_DPAD, x, ly, cw, 1) + gap;       ry += CtlCard(LCG_OTHER, x + cw + gap, ry, cw, 1) + gap;
    } else {
        ly += CtlCard(LCG_FACE, x, ly, cw, 0) + gap;       ry += CtlCard(LCG_SHOULDER, x + cw + gap, ry, cw, 0) + gap;
        ly += CtlCard(LCG_LSTICK, x, ly, cw, 0) + gap;     ry += CtlCard(LCG_RSTICK, x + cw + gap, ry, cw, 0) + gap;
        ly += CtlCard(LCG_DPAD, x, ly, cw, 0) + gap;       ry += CtlCard(LCG_OTHER, x + cw + gap, ry, cw, 0) + gap;
    }
    y = ly > ry ? ly : ry;

    if (pad) {
        int h = S(118);
        Box(x, y, w, h, S(10), SURF, LINE);
        Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), L"GOOD TO KNOW", 0);
        Text(F_SMALL, TXT2, x + S(18), y + S(40), w - S(36), h - S(48),
             L"\x2022  This works with every controller the game sees: Xbox, DualSense, DualShock, Switch Pro and others.\n"
             L"\x2022  A trigger can press a normal button, and a normal button can pull a trigger all the way.\n"
             L"\x2022  On a controller without a touchpad, Back / View clicks the touchpad, unless you give Back another job here.\n"
             L"\x2022  The keyboard keeps working next to a controller.", DT_WORDBREAK);
        y += h + gap;
    } else {
        int h = S(124);
        Box(x, y, w, h, S(10), SURF, LINE);
        Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), L"MOUSE AS THE RIGHT STICK", 0);
        Text(F_SMALL, TXT2, x + S(18), y + S(38), w - S(36), S(34),
             L"In the game, F7 lets the mouse move the right stick, and F7 again gives the mouse back. "
             L"Esc, F1, F2, F3, F7, F9 and F11 belong to the engine and cannot be used above.", DT_WORDBREAK);
        Text(F_BODY, TXT, x + S(18), y + S(80), S(120), S(30), L"Mouse speed", 0);
        Segmented(x + S(140), y + S(80), (const wchar_t **)LMOUSESPEED_NAME, NLMOUSESPEED, g_ctl.mouseSpeed, S(92), H_CTL_SPEED, 0);
        y += h + gap;
    }
    g_contentH = y + g_scroll - y0;
}

static void CtlSave(void) { if (!g_demo) LaunchControlsSave(&g_ctl); }

/* The key or mouse button for the control that waits. */
static void CtlBind(const wchar_t *name)
{
    if (g_capture < 0) return;
    LaunchKeyAssign(&g_ctl, g_capture, name);
    g_capture = -1; g_ctlNote[0] = 0;
    CtlSave();
}

static void CtlKeyDown(WPARAM vk, LPARAM lp)
{
    wchar_t name[24];
    if (vk == VK_ESCAPE) { g_capture = -1; g_ctlNote[0] = 0; return; }
    int r = LaunchKeyName((unsigned)vk, (unsigned long)lp, name, 24);
    if (r == 1) CtlBind(name);
    else wcscpy(g_ctlNote, r < 0 ? L"F1, F2, F3, F7, F9 and F11 belong to the engine. Press another key, or Esc to cancel."
                                 : L"The game cannot use this key. Press another one, or Esc to cancel.");
}

/* The controller buttons as a list: the one in use is ticked, and each says which control has it now. */
static void ShowPadMenu(HWND owner, int ctl)
{
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < NLPADIN; i++) {
        wchar_t item[120]; const wchar_t *user = NULL;
        for (int k = 0; k < NLCTLS; k++) if (k != ctl && LCTLS[k].defPad && !strcmp(g_ctl.pad[k], LPADIN[i].id)) user = LCTLS[k].label;
        if (user) _snwprintf(item, 120, L"%s\tnow: %s", LPADIN[i].label, user); else lstrcpynW(item, LPADIN[i].label, 120);
        item[119] = 0;
        if (i == 16) AppendMenuW(m, MF_SEPARATOR, 0, NULL);   /* below: buttons that have no job by default */
        AppendMenuW(m, MF_STRING | (!strcmp(g_ctl.pad[ctl], LPADIN[i].id) ? MF_CHECKED : 0), 3000 + i, item);
    }
    POINT pt; GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, NULL);
    DestroyMenu(m);
    if (cmd >= 3000 && cmd < 3000 + NLPADIN) { LaunchPadAssign(&g_ctl, ctl, LPADIN[cmd - 3000].id); CtlSave(); }
}

static void PageCheats(int group, int x, int y0, int w)
{
    int y = y0 - g_scroll;
    for (int c = 0; c < NCHEATS; c++) {
        const Cheat *ch = &CHEATS[c];
        if (ch->group != group) continue;
        int h = S(ch->param ? 114 : 68), over = Over(H_TOGGLE, c, 0);
        Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);
        int nw = Text(F_NAME, TXT, x + S(16), y + S(12), w - S(300), S(22), ch->name, 0);
        if (ch->sure) Text(F_ICON, OK, x + S(16) + nw + S(6), y + S(12), S(20), S(22), L"\xE73E", 0);
        else BadgeL(x + S(16) + nw + S(10), y + S(14), L"Experimental", WARN);
        Text(F_BODY, TXT2, x + S(16), y + S(36), w - S(100), S(20), ch->note, 0);
        int tx = x + w - S(16) - S(42), ty = y + S(14);
        Toggle(tx, ty, g_tog[c], g_s.want[c] && g_s.state[c] != ST_ON && g_s.state[c] != ST_FOREIGN);
        AddHot(x, y, w, S(68), H_TOGGLE, c, 0);
        unsigned col; int dot; const wchar_t *t = StateText(c, &col, &dot);
        if (t) Pill(tx - S(14), ty, t, col, dot);
        if (ch->param) {
            Fill(x + S(16), y + S(68), w - S(32), g_px, LINE);
            if (ch->param == 1) {
                int sx = x + S(96), sw = S(300), amount = g_dragMoney >= 0 ? g_dragMoney : g_s.money;
                float v = (float)amount / MONEY_MAX;
                Text(F_SMALL, TXT2, x + S(16), y + S(76), S(80), S(28), L"Amount", 0);
                int cy = y + S(90), th = S(5); float fx = sx + sw * v;
                FillRR((float)sx, cy - th / 2.f, (float)sw, (float)th, th / 2.f, SURF3);
                FillRR((float)sx, cy - th / 2.f, fx - sx, (float)th, th / 2.f, ACC);
                Dot(fx, (float)cy, (float)S(8), BG0); Dot(fx, (float)cy, (float)S(6), WHITE);
                AddHot(sx - S(10), y + S(74), sw + S(20), S(32), H_SLIDER, sx, sw);
                wchar_t m[40]; Money(m, amount); Text(F_NAME, TXT, sx + sw + S(18), y + S(76), S(140), S(28), m, 0);
            } else {
                static const wchar_t *who[] = { L"Only you", L"Both fighters" };
                Text(F_SMALL, TXT2, x + S(16), y + S(76), S(80), S(28), L"Who", 0);
                Segmented(x + S(96), y + S(76), who, 2, g_s.both[c] ? 1 : 0, S(112), H_WHO, c);
            }
        }
        y += h + S(8);
    }
    g_contentH = y + g_scroll - y0;
}

/* ---- MOVES PAGE */
static int g_order[NMGROUPS][NMOVES], g_count[NMGROUPS];
static int ByName(const void *a, const void *b)
{
    const Move *x = &MOVES[*(const int *)a], *y = &MOVES[*(const int *)b];
    if (x->sure != y->sure) return y->sure - x->sure;
    int c = lstrcmpW(x->label, y->label);
    return c ? c : *(const int *)a - *(const int *)b;
}
static void BuildOrder(void)
{
    for (int i = 0; i < NMOVES; i++) if (MOVES[i].group >= 0) g_order[MOVES[i].group][g_count[MOVES[i].group]++] = i;
    for (int g = 0; g < NMGROUPS; g++) qsort(g_order[g], g_count[g], sizeof(int), ByName);
}
static void CenterNote(int x, int y, int w, const wchar_t *a, const wchar_t *b, const wchar_t *button)
{
    Text(F_NAME, TXT, x, y, w, S(26), a, DT_CENTER);
    if (b) Text(F_BODY, TXT2, x, y + S(28), w, S(22), b, DT_CENTER);
    if (button) Button(x + w / 2 - S(64), y + S(66), S(128), S(34), button, 0, H_FIND, 0);
}
static void PageMoves(int x, int y0, int w)
{
    static const wchar_t *lv[] = { L"0", L"1", L"2", L"3", L"4", L"5" };
    int y = y0; g_contentH = 0;
    if (g_s.moves != M_FOUND) {
        int cy = y0 + S(120);
        if (g_s.moves == M_SEARCHING) {
            wchar_t b[120]; _snwprintf(b, 120, L"%d MB of the game's memory checked so far", g_s.searchedMB); b[119] = 0;
            CenterNote(x, cy, w, L"Looking for your career in the game", b, NULL);
            int bw = S(280), bx = x + (w - bw) / 2, by = cy + S(70); float t = (GetTickCount() % 1400) / 1400.f;
            FillRR((float)bx, (float)by, (float)bw, (float)S(4), S(2) * 1.f, SURF3);
            FillRR(bx + (bw - S(70)) * t, (float)by, (float)S(70), (float)S(4), S(2) * 1.f, ACC);
        } else if (g_s.game != G_CONNECTED) CenterNote(x, cy, w, L"UFC 6 is not running", L"Start the game and load your career. Then come back here.", NULL);
        else if (g_s.moves == M_NOTFOUND) CenterNote(x, cy, w, L"No career found in the game", L"Load your career and stay in the career menus, then try again.", L"Find again");
        else CenterNote(x, cy, w, L"Set the level of every move", L"Load your career in the game, then press Find.", L"Find");
        return;
    }
    int top = S(52), ly = y0 + top - g_scroll, cols = 2, gap = S(16), cw = (w - gap) / cols, rh = S(30), firstRow = g_nhot;
    for (int g = 0; g < NMGROUPS; g++) {
        wchar_t b[64];
        int nw = Text(F_NAME, TXT, x, ly, S(200), S(34), MGROUP_NAME[g], 0);
        _snwprintf(b, 64, L"%d moves", g_count[g]); Text(F_SMALL, TXT3, x + nw + S(10), ly + S(1), S(100), S(34), b, 0);
        _snwprintf(b, 64, L"Set all %s to %d", MGROUP_NAME[g], g_lvlSel);
        int tw = TextW(F_SMALLB, b) + S(16);
        Text(F_SMALLB, Over(H_SETGROUP, g, 0) ? TXT : TXT2, x + w - tw, ly, tw, S(34), b, DT_RIGHT);
        AddHot(x + w - tw, ly, tw, S(34), H_SETGROUP, g, 0);
        ly += S(34);
        int rows = (g_count[g] + cols - 1) / cols;
        for (int k = 0; k < g_count[g]; k++) {
            int i = g_order[g][k], col = k / rows, row = k % rows, rx = x + col * (cw + gap), ry = ly + row * rh, level = g_s.level[i];
            if (ry + rh < y0 + top || ry > g_h) continue;
            if (row & 1) FillRR((float)rx - S(6), (float)ry, (float)cw + S(12), (float)rh, (float)S(4), SURF);
            wchar_t name[96]; _snwprintf(name, 96, MOVES[i].sure ? L"%s" : L"%s ?", MOVES[i].label); name[95] = 0;
            int pw = S(18), pg = S(4), px0 = rx + cw - S(34) - 5 * (pw + pg);
            int lw = Text(F_BODY, level ? TXT : TXT2, rx, ry, px0 - rx - S(8), rh, name, 0);
            if (MOVES[i].sub[0] && rx + lw + S(8) < px0 - S(60)) Text(F_SMALL, TXT3, rx + lw + S(8), ry + S(1), px0 - rx - lw - S(16), rh, MOVES[i].sub, 0);
            for (int p = 1; p <= 5; p++) {
                int px = px0 + (p - 1) * (pw + pg), on = p <= level, over = Over(H_PIP, i, p);
                FillRR((float)px, ry + rh / 2.f - S(4), (float)pw, (float)S(8), (float)S(4), on ? (over ? ACC_HI : ACC) : over ? LINE2 : SURF2);
                AddHot(px - pg / 2, ry, pw + pg, rh, H_PIP, i, p);
            }
            wchar_t n[8]; _snwprintf(n, 8, L"%d", level); Text(F_NUM, level ? TXT : TXT3, rx + cw - S(28), ry, S(28), rh, n, DT_RIGHT);
        }
        ly += rows * rh + S(14);
    }
    g_contentH = ly + g_scroll - y0;
    for (int i = firstRow; i < g_nhot; i++) {
        if (g_hot[i].r.top < y0 + top - S(6)) g_hot[i].r.top = y0 + top - S(6);
        if (g_hot[i].r.bottom <= g_hot[i].r.top) g_hot[i].r.right = g_hot[i].r.left;
    }
    Fill(x - S(8), y0 - S(16), w + S(16), top + S(12), BG1);
    Text(F_SMALL, TXT2, x, y, S(40), S(30), L"Level", 0);
    Segmented(x + S(44), y, lv, 6, g_lvlSel, S(34), H_LEVEL, 0);
    wchar_t sb[48]; _snwprintf(sb, 48, L"Set all moves to %d", g_lvlSel);
    Button(x + S(268), y - S(1), S(150), S(32), sb, 1, H_SETALL, 0);
    Button(x + w - S(84), y - S(1), S(84), S(32), L"Find again", 2, H_FIND, 0);
    Fill(x - S(8), y0 + top - S(6), w + S(16), g_px, LINE);
}

/* ---- CHROME (SIDEBAR + HEADER + STATUS BAR) */
static int CountOn(int group) { int n = 0; for (int c = 0; c < NCHEATS; c++) if (CHEATS[c].group == group && g_s.want[c]) n++; return n; }

static void Chrome(int W, int H)
{
    int rail = S(RAIL), head = S(HEAD), strip = S(STRIP);
    Fill(0, 0, rail, H, BG0);
    Fill(rail, 0, W - rail, head, BG0);
    Fill(rail, 0, g_px, H, LINE);
    Fill(rail, head - g_px, W - rail, g_px, LINE);
    Fill(rail, H - strip, W - rail, strip, BG0);
    Fill(rail, H - strip, W - rail, g_px, LINE);

    /* Brand: the mark and the name */
    Mark(S(18), S(16), S(34));
    Text(F_PLAY, TXT, S(62), S(14), S(150), S(20), BRAND_SHORT, 0);
    Text(F_SMALL, TXT3, S(62), S(34), S(150), S(16), BRAND_TAG, 0);

    static const wchar_t *ico[] = { L"\xE945", L"\xE77B", L"\xE7BF", L"\xE7FC", L"\xE8FD", L"\xE768", L"\xE713", L"\xE765" };
    int y = S(72);
    auto badge = [&](int n, int yy, int right = 0) {   /* green count of cheats that are on; right = room kept free */
        if (!n) return;
        wchar_t b[8]; _snwprintf(b, 8, L"%d", n);
        int tw = TextW(F_SMALLB, b) + S(12), bx = rail - S(20) - right - tw;
        FillRR((float)bx, (float)(yy + S(10)), (float)tw, (float)S(18), (float)S(9), Mix(BG0, OK, .18f));
        Text(F_SMALLB, OK, bx, yy + S(10), tw, S(18), b, DT_CENTER);
    };
    auto nav = [&](int i, const wchar_t *label, int alertDot = 0, int indent = 0) {
        int sel = (g_page == i), over = Over(H_NAV, i, 0);
        if (sel || over) FillRR((float)(S(10) + indent), (float)y, (float)(rail - S(20) - indent), (float)S(38), (float)S(7), sel ? SURF2 : SURF);
        if (sel) FillRR((float)(S(10) + indent), (float)(y + S(10)), (float)S(3), (float)S(18), S(3) / 2.f, ACC);
        Text(F_ICON, sel ? ACC_HI : TXT2, S(22) + indent, y, S(22), S(38), ico[i], 0);
        Text(sel ? F_NAME : F_BODY, sel ? TXT : TXT2, S(50) + indent, y, S(112) - indent, S(38), label, 0);
        if (alertDot) Dot((float)(rail - S(24)), y + (float)S(19), (float)S(4), ERRC);
        badge(i < NGROUPS ? CountOn(i) : 0, y);
        AddHot(S(10) + indent, y, rail - S(20) - indent, S(38), H_NAV, i, 0);
        y += S(42);
    };

    Text(F_SMALLB, TXT3, S(22), y - S(4), S(160), S(20), L"LAUNCHER", 0); y += S(22);
    nav(PAGE_PLAY, L"Home");
    nav(PAGE_SETTINGS, L"Settings", !g_pstat.ok);
    nav(PAGE_CONTROLS, L"Controls");

    /* Cheats: one folder row; its pages (Training, Career, Economy, Fight, Moves) show only when it is open */
    {
        int over = Over(H_CHEATS_FOLDER, 0, 0), inside = g_page < PAGE_PLAY;
        if (over) FillRR((float)S(10), (float)y, (float)(rail - S(20)), (float)S(38), (float)S(7), SURF);
        Text(F_ICON, inside ? ACC_HI : TXT2, S(22), y, S(22), S(38), g_cheatsOpen ? L"\xE838" : L"\xE8B7", 0);
        Text(inside ? F_NAME : F_BODY, inside ? TXT : TXT2, S(50), y, S(90), S(38), L"Cheats", 0);
        int total = 0; for (int g = 0; g < NGROUPS; g++) total += CountOn(g);
        if (!g_cheatsOpen) badge(total, y, S(22));
        Text(F_ICON, over ? TXT : TXT3, rail - S(42), y, S(20), S(38), g_cheatsOpen ? L"\xE96E" : L"\xE974", DT_CENTER);
        AddHot(S(10), y, rail - S(20), S(38), H_CHEATS_FOLDER, 0, 0);
        y += S(42);
        if (g_cheatsOpen)
            for (int i = 0; i <= NGROUPS; i++) nav(i, i < NGROUPS ? CGROUP_NAME[i] : L"Moves", 0, S(14));
    }

    if (g_updAvail) {
        wchar_t ul[64];
        _snwprintf(ul, 64, g_updBusy ? L"Updating..." : L"Update to %s", g_updTag); ul[63] = 0;
        Button(S(14), H - S(112), rail - S(28), S(32), ul, 3, H_UPDATE, 0, 0, g_updBusy);
    }
    Button(S(14), H - S(74), rail - S(28), S(32), L"Report a problem", 1, H_REPORT, 0);
    Text(F_SMALL, TXT3, S(20), H - S(30), rail - S(40), S(20),
         g_ro ? APP_VER L"  \x00B7  read-only" : g_demo ? APP_VER L"  \x00B7  demo data" : APP_VER, 0);

    /* Top header title */
    const wchar_t *ht = g_page == PAGE_PLAY ? L"Home" : g_page == PAGE_SETTINGS ? L"Settings" : g_page == PAGE_CONTROLS ? L"Controls"
                      : g_page < NGROUPS ? CGROUP_NAME[g_page] : L"Moves";
    Text(F_TITLE, TXT, rail + S(24), 0, S(300), head, ht, 0);

    int bw = S(84);
    if (g_page < PAGE_PLAY) Button(W - S(24) - bw, S(16), bw, S(32), L"All off", 1, H_ALLOFF, 0);
    else bw = -S(12);

    const wchar_t *ct; unsigned cc;
    wchar_t conn[64]; _snwprintf(conn, 64, g_gameVer[0] ? L"Connected  \x00B7  game %.6s" : L"Connected", g_gameVer); conn[63] = 0;
    switch (g_s.game) {
    case G_CONNECTED:     ct = conn; cc = OK; break;
    case G_STARTING:      ct = L"Game is starting"; cc = WARN; break;
    case G_DENIED:        ct = L"No access  \x00B7  run as administrator"; cc = WARN; break;
    case G_OTHER_VERSION: ct = L"Another game version"; cc = WARN; break;
    default:              ct = L"Game not running"; cc = TXT2;
    }
    int px = W - S(24) - bw - S(12), ph = S(26), tw = TextW(F_SMALLB, ct), pw = tw + S(36);
    Box(px - pw, S(19), pw, ph, ph / 2, Mix(BG0, cc, .10f), Mix(BG0, cc, .38f));
    Dot((float)(px - pw + S(14)), S(19) + ph / 2.f, (float)S(4), cc);
    Text(F_SMALLB, cc, px - pw + S(24), S(19), tw + S(4), ph, ct, 0);

    /* Bottom status strip */
    wchar_t st[180]; int on = 0; for (int c = 0; c < NCHEATS; c++) on += g_s.state[c] == ST_ON;
    if (g_page == PAGE_SETTINGS && Over(H_X20_TEST, 0, 0))
        wcscpy(st, L"Test BLE runs x20_daemon --test-ble (buzzes the pad for 0.4 s, reads it over BLE, writes and restores its motor-strength setting; 30 s timeout). Pauses the daemon while testing.");
    else if (g_page == PAGE_SETTINGS)
        wcscpy(st, L"Changes are saved immediately and apply at the next launch. Experimental settings have not been verified in-game.");
    else if (g_page == PAGE_CONTROLS)
        wcscpy(st, L"Changes are saved at once and apply at the next start of the game.");
    else if (g_page == PAGE_PLAY)
        wcscpy(st, L"A/B-tested engine switches stay locked on. Cheats attach automatically once UFC 6 starts.");
    else if (g_page == PAGE_MOVES && g_s.moves == M_FOUND)
        wcscpy(st, g_s.namesVerified
            ? L"Buttons as the game names them: X Y A B = Square Triangle Cross Circle, LB RB = L1 R1, LT RT = L2 R2. A ? marks a guessed name."
            : L"Move names could not be confirmed against this career: check a move's level in-game before trusting its name.");
    else if (g_s.game == G_CONNECTED) _snwprintf(st, 180, L"UFC 6 is running. %d of %d cheats are active.", on, NCHEATS);
    else if (g_s.game == G_NONE) wcscpy(st, L"Start UFC 6: enabled cheats apply automatically.");
    else wcscpy(st, ct);
    st[179] = 0;

    Text(F_ICON, TXT2, rail + S(20), H - strip, S(20), strip, L"\xE946", 0);
    Text(F_SMALL, TXT2, rail + S(44), H - strip, W - rail - S(60), strip, st, 0);
}

static void Render(void)
{
    Graphics g(g_dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g_g = &g; g_nhot = 0;

    int W = g_w, H = g_h, x = S(RAIL) + S(24), y0 = S(HEAD) + S(20), w = W - x - S(24) - S(8);
    Fill(S(RAIL), 0, W - S(RAIL), H, BG1);
    g_viewH = H - y0 - S(STRIP) - S(8);

    int first = g_nhot;
    if (g_page == PAGE_PLAY) PagePlay(x, y0, w);
    else if (g_page == PAGE_SETTINGS) PageSettings(x, y0, w);
    else if (g_page == PAGE_CONTROLS) PageControls(x, y0, w);
    else if (g_page == PAGE_MOVES) PageMoves(x, y0, w);
    else PageCheats(g_page, x, y0, w);

    for (int i = first; i < g_nhot; i++) {
        if (g_hot[i].r.top < S(HEAD)) g_hot[i].r.top = S(HEAD);
        if (g_hot[i].r.bottom > H - S(STRIP)) g_hot[i].r.bottom = H - S(STRIP);
        if (g_hot[i].r.bottom <= g_hot[i].r.top) g_hot[i].r.right = g_hot[i].r.left;
    }

    int maxS = g_contentH - g_viewH; if (maxS < 0) maxS = 0;
    if (g_scroll > maxS) g_scroll = maxS;
    if (maxS > 0) {
        int track = g_viewH, th = track * g_viewH / g_contentH; if (th < S(32)) th = S(32);
        int ty = y0 + (track - th) * g_scroll / maxS, tx = W - S(14);
        FillRR((float)tx, (float)ty, (float)S(6), (float)th, (float)S(3), Over(H_THUMB, 0, 0) || g_dragThumb ? TXT2 : LINE2);
        AddHot(tx - S(6), ty, S(18), th, H_THUMB, track - th, maxS);
    }

    Chrome(W, H);

    if (g_toast[0] && (int)(g_toastUntil - GetTickCount()) > 0) {
        int tw = TextW(F_BODY, g_toast) + S(56), maxw = W - S(RAIL) - S(48); if (tw > maxw) tw = maxw;
        int tx = W - S(24) - tw, ty = H - S(STRIP) - S(16) - S(44);
        Box(tx, ty, tw, S(44), S(8), SURF2, LINE2);
        Text(F_ICON, INFO, tx + S(14), ty, S(20), S(44), L"\xE946", 0);
        Text(F_BODY, TXT, tx + S(40), ty, tw - S(48), S(44), g_toast, 0);
    }

    g.Flush(FlushIntentionSync); GdiFlush(); g_g = NULL;
}

/* ---- native dialogs (folder picker, color picker, popup menus) */
static int PickFolder(HWND owner, const wchar_t *title, wchar_t *out, int cap)
{
    IFileOpenDialog *dlg = NULL;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return 0;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title);
    int ok = 0;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem *it = NULL;
        if (SUCCEEDED(dlg->GetResult(&it))) {
            PWSTR p = NULL;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                lstrcpynW(out, p, cap);
                CoTaskMemFree(p);
                ok = 1;
            }
            it->Release();
        }
    }
    dlg->Release();
    return ok;
}

/* The game as one packed file: picks a .zar (see LaunchZarFile) */
static int PickZarFile(HWND owner, wchar_t *out, int cap)
{
    static const COMDLG_FILTERSPEC TYPES[1] = { { L"Packed game (*.zar)", L"*.zar" } };
    IFileOpenDialog *dlg = NULL;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return 0;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST);
    dlg->SetFileTypes(1, TYPES);
    dlg->SetTitle(L"Select UFC 6 Game File (.zar)");
    int ok = 0;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem *it = NULL;
        if (SUCCEEDED(dlg->GetResult(&it))) {
            PWSTR p = NULL;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                lstrcpynW(out, p, cap);
                CoTaskMemFree(p);
                ok = 1;
            }
            it->Release();
        }
    }
    dlg->Release();
    return ok;
}

static void PickCustomColor(HWND owner)
{
    static COLORREF custom[16] = { 0 };
    CHOOSECOLORW cc; ZeroMemory(&cc, sizeof cc);
    cc.lStructSize = sizeof cc;
    cc.hwndOwner = owner;
    cc.lpCustColors = custom;
    unsigned cur = (unsigned)g_lv[LO_CTRL_COLOR];
    cc.rgbResult = (cur & 0x01000000u) ? Rgb(cur & 0xFFFFFFu) : RGB(229, 57, 63);
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&cc)) {
        unsigned rgb = ((unsigned)GetRValue(cc.rgbResult) << 16) |
                       ((unsigned)GetGValue(cc.rgbResult) << 8) |
                       (unsigned)GetBValue(cc.rgbResult);
        g_lv[LO_CTRL_COLOR] = (int)(0x01000000u | rgb);
        if (!g_demo) LaunchSave(LO_CTRL_COLOR, g_lv[LO_CTRL_COLOR]);
    }
}

static void ShowLangMenu(HWND owner)
{
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < 30; i++)
        AppendMenuW(m, MF_STRING | (g_lv[LO_LANG] == i ? MF_CHECKED : 0), 1000 + i, LLANG_NAME[i]);
    POINT pt; GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, NULL);
    DestroyMenu(m);
    if (cmd >= 1000 && cmd < 1030) {
        g_lv[LO_LANG] = cmd - 1000;
        if (!g_demo) LaunchSave(LO_LANG, g_lv[LO_LANG]);
    }
}

static void ShowGpuMenu(HWND owner)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_lv[LO_GPU] == 0 ? MF_CHECKED : 0), 2000, L"Auto (default)");
    for (int i = 0; i < g_gpus.count; i++) {
        wchar_t buf[160]; _snwprintf(buf, 160, L"%d: %s", i, g_gpus.names[i]); buf[159] = 0;
        AppendMenuW(m, MF_STRING | (g_lv[LO_GPU] == i + 1 ? MF_CHECKED : 0), 2001 + i, buf);
    }
    POINT pt; GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, NULL);
    DestroyMenu(m);
    if (cmd >= 2000 && cmd <= 2000 + g_gpus.count) {
        g_lv[LO_GPU] = cmd - 2000;
        if (!g_demo) LaunchSave(LO_GPU, g_lv[LO_GPU]);
    }
}

/* ---- scrollable dark read-only dialog for Test BLE output */
struct BleTestCtx {
    LaunchConfig cfg;
    int resumeAfter;
    HWND dlg;
    HWND mainWnd;
};

static HWND g_bleEdit = NULL, g_bleStatus = NULL, g_bleClose = NULL;
static HBRUSH g_bleBgBrush = NULL, g_bleSurfBrush = NULL;
static HFONT g_bleMonoFont = NULL, g_bleUiFont = NULL;

static void SetBleDialogTextUtf8(HWND dlg, const char *utf8, const wchar_t *header)
{
    if (!dlg || !IsWindow(dlg)) return;
    if (header && g_bleStatus) SetWindowTextW(g_bleStatus, header);
    if (!utf8 || !g_bleEdit) return;
    int wn = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (wn <= 0) return;
    /* Normalize lone LF to CRLF for Win32 EDIT */
    wchar_t *wraw = (wchar_t *)malloc((size_t)wn * sizeof(wchar_t));
    wchar_t *wcrlf = (wchar_t *)malloc((size_t)(wn * 2 + 2) * sizeof(wchar_t));
    if (wraw && wcrlf) {
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wraw, wn);
        int j = 0;
        for (int i = 0; wraw[i]; i++) {
            if (wraw[i] == L'\n' && (i == 0 || wraw[i - 1] != L'\r')) wcrlf[j++] = L'\r';
            wcrlf[j++] = wraw[i];
        }
        wcrlf[j] = 0;
        SetWindowTextW(g_bleEdit, wcrlf);
    }
    free(wraw); free(wcrlf);
}

static LRESULT CALLBACK BleDlgProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_NCCREATE: {
        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(w, 20, &dark, sizeof dark))) DwmSetWindowAttribute(w, 19, &dark, sizeof dark);
        break; }
    case WM_SIZE: {
        int cw = LOWORD(lp), ch = HIWORD(lp);
        if (g_bleStatus) MoveWindow(g_bleStatus, S(16), S(12), cw - S(32), S(24), TRUE);
        if (g_bleEdit)   MoveWindow(g_bleEdit, S(16), S(44), cw - S(32), ch - S(104), TRUE);
        if (g_bleClose)  MoveWindow(g_bleClose, cw - S(106), ch - S(46), S(90), S(30), TRUE);
        return 0; }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        HWND ctrl = (HWND)lp;
        SetTextColor(hdc, Rgb(ctrl == g_bleStatus ? TXT : TXT2));
        SetBkColor(hdc, Rgb(ctrl == g_bleEdit ? SURF : BG1));
        return (LRESULT)(ctrl == g_bleEdit ? g_bleSurfBrush : g_bleBgBrush); }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) { DestroyWindow(w); return 0; }
        break;
    case WM_X20_DLG_TEXT: {
        char *txt = (char *)lp;
        const wchar_t *hdr = (const wchar_t *)wp;
        SetBleDialogTextUtf8(w, txt, hdr);
        free(txt);
        return 0; }
    case WM_DESTROY:
        g_bleDlg = NULL; g_bleEdit = NULL; g_bleStatus = NULL; g_bleClose = NULL;
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static void PostBleText(HWND dlg, const wchar_t *hdr, const char *txt)
{
    if (!dlg || !IsWindow(dlg)) return;
    char *copy = _strdup(txt ? txt : "");
    if (copy) PostMessageW(dlg, WM_X20_DLG_TEXT, (WPARAM)hdr, (LPARAM)copy);
}

static DWORD WINAPI BleTestWorker(void *arg)
{
    BleTestCtx *ctx = (BleTestCtx *)arg;
    char buf[16384]; buf[0] = 0;
    char logOut[20480]; logOut[0] = 0;

    X20Status st;
    X20GetStatus(&ctx->cfg, &st);
    int wasRunning = (st.state == X20_RUNNING);
    if (wasRunning) {
        strcat(logOut, "X20 daemon is running; pausing it so Test BLE can open the single Xpert2 BLE link...\n");
        PostBleText(ctx->dlg, L"Pausing X20 daemon...", logOut);
        X20Stop();
    }

    strcat(logOut, "Running x20_daemon --test-ble (the pad buzzes for 0.4 s; 30 s timeout)...\n\n");
    PostBleText(ctx->dlg, L"Running --test-ble...", logOut);

    DWORD rc = 1; int timedOut = 0;
    X20RunBleTest(&ctx->cfg, buf, sizeof buf, &rc, &timedOut);
    strncat(logOut, buf, sizeof(logOut) - strlen(logOut) - 1);

    if (timedOut)
        strncat(logOut, "\n[Timed out after 30 seconds and terminated.]\n", sizeof(logOut) - strlen(logOut) - 1);

    if (wasRunning && ctx->resumeAfter && g_lv[LO_X20]) {   /* not if Restore defaults turned it off mid-test */
        strncat(logOut, "\nRestarting X20 daemon...\n", sizeof(logOut) - strlen(logOut) - 1);
        wchar_t rmsg[240] = L"";
        int sres = X20Start(&ctx->cfg, rmsg, 240);
        if (sres == 0) strncat(logOut, "X20 daemon restarted.\n", sizeof(logOut) - strlen(logOut) - 1);
        else strncat(logOut, "Could not restart X20 daemon.\n", sizeof(logOut) - strlen(logOut) - 1);
    }

    static wchar_t finalHdr[128];
    if (timedOut) _snwprintf(finalHdr, 128, L"Test BLE timed out after 30 s (exit code %lu)", rc);
    else if (rc == 0) _snwprintf(finalHdr, 128, L"Test BLE passed (exit code 0)");
    else _snwprintf(finalHdr, 128, L"Test BLE finished with exit code %lu", rc);
    finalHdr[127] = 0;

    PostBleText(ctx->dlg, finalHdr, logOut);
    PostMessageW(ctx->mainWnd, WM_X20_TEST_DONE, (WPARAM)rc, (LPARAM)timedOut);
    free(ctx);
    return 0;
}

/* ---- Updates ----------------------------------------------------------------------------------------------
   version.txt beside the launcher ("v1.3.2" or "v1.3.2-AMD", written by make_release.py) turns this on; dev folders
   have none. At start a thread reads GitHub's latest release (a test version: the newest of all, test versions too); a newer tag offers its notes once per launch (Cancel
   skips that version). Update downloads the matching zip, checks it against the SHA-256 GitHub lists for it (no match
   or no checksum = no update), unpacks it with Windows' tar, and a small script copies it over this folder after the launcher exits (user data: settings in the registry, _* folders, dlss are not in the
   zip, so they stay), then starts the new launcher. */
static const wchar_t *UPD_REPO = L"https://github.com/Womack1127/KytyPS5-UFC6";   /* + 19 = owner/repo */

static void ExeDir(wchar_t *out, int n)
{
    GetModuleFileNameW(NULL, out, n);
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) *slash = 0;
}


/* The string value of "key" in GitHub's JSON, unescaped (\n \r \t \" \\ \/; \uXXXX kept as one char if BMP). */
static int JsonStr(const char *json, const char *key, wchar_t *out, int n)
{
    char pat[64]; _snprintf(pat, 64, "\"%s\"", key); pat[63] = 0;
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p = strchr(p + strlen(pat), ':');
    if (!p) return 0;
    while (*++p == ' ') {}
    if (*p != '"') return 0;
    char *buf = (char *)malloc(strlen(p) + 1); int k = 0;
    if (!buf) return 0;
    for (p++; *p && *p != '"'; p++) {
        if (*p != '\\') { buf[k++] = *p; continue; }
        p++;
        if (*p == 'n') buf[k++] = '\n';
        else if (*p == 'r') {}
        else if (*p == 't') buf[k++] = ' ';
        else if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
            char hx[5] = { p[1], p[2], p[3], p[4], 0 };
            wchar_t wc = (wchar_t)strtol(hx, NULL, 16); char u8[8];
            int m = WideCharToMultiByte(CP_UTF8, 0, &wc, 1, u8, 8, NULL, NULL);
            for (int i = 0; i < m; i++) buf[k++] = u8[i];
            p += 4;
        } else if (*p) buf[k++] = *p;
        else break;
    }
    buf[k] = 0;
    int ok = MultiByteToWideChar(CP_UTF8, 0, buf, -1, out, n) > 0;
    out[n - 1] = 0;
    free(buf);
    return ok;
}

static DWORD WINAPI UpdateCheckWorker(LPVOID param)
{
    wchar_t url[256], tmp[MAX_PATH], file[MAX_PATH];
    /* a test version is offered newer test versions, too: /releases/latest never names one */
    const int tester = wcsstr(g_myVer, L"-test") != NULL;
    _snwprintf(url, 256, L"https://api.github.com/repos/%s/%s&t=%lu", UPD_REPO + 19,
               tester ? L"releases?per_page=10" : L"releases/latest?", GetTickCount()); url[255] = 0;
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(file, MAX_PATH, L"%sUFC6-update-check.json", tmp); file[MAX_PATH - 1] = 0;
    if (FAILED(URLDownloadToFileW(NULL, url, file, 0, NULL))) return 0;
    FILE *f = _wfopen(file, L"rb");
    if (!f) return 0;
    char *json = (char *)calloc(1, 1 << 20);
    size_t got = json ? fread(json, 1, (1 << 20) - 1, f) : 0;
    fclose(f); DeleteFileW(file);
    (void)got;
    wchar_t tag[32];
    if (tester) {
        char *newest = LaunchNewerRelease(json, g_myVer, g_updAmd ? L"-AMD" : L"", tag, 32);
        free(json);
        json = newest;
    }
    if (json && JsonStr(json, "tag_name", tag, 32) && LaunchVerNewer(tag, g_myVer)) {
        lstrcpynW(g_updTag, tag, 32);
        _snwprintf(g_updZipName, 96, L"UFC6-Kyty-%s%s", g_updTag, g_updAmd ? L"-AMD" : L""); g_updZipName[95] = 0;
        wchar_t asset[104]; _snwprintf(asset, 104, L"%s.zip", g_updZipName); asset[103] = 0;
        LaunchAssetSha256(json, asset, g_updHash);
        if (!JsonStr(json, "body", g_updNotes, 16384)) g_updNotes[0] = 0;
        PostMessageW((HWND)param, WM_UPDATE_FOUND, 0, 0);
    }
    free(json);
    return 0;
}

static void StartUpdateCheck(void)
{
    wchar_t dir[MAX_PATH], vf[MAX_PATH];
    ExeDir(dir, MAX_PATH);
    _snwprintf(vf, MAX_PATH, L"%s\\version.txt", dir); vf[MAX_PATH - 1] = 0;
    FILE *f = _wfopen(vf, L"rt");
    if (!f) return;
    char line[64] = { 0 };
    fgets(line, sizeof line, f); fclose(f);
    line[strcspn(line, "\r\n ")] = 0;
    if (!line[0]) return;
    MultiByteToWideChar(CP_UTF8, 0, line, -1, g_myVer, 32);
    g_updAmd = strstr(line, "-AMD") != NULL;
    HANDLE th = CreateThread(NULL, 0, UpdateCheckWorker, g_wnd, 0, NULL);
    if (th) CloseHandle(th);
}

static int GameRunning(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe; pe.dwSize = sizeof pe; int found = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsnicmp(pe.szExeFile, L"kyty_emulator", 13) == 0;
    CloseHandle(snap);
    return found;
}

static int RunWait(wchar_t *cmd)
{
    STARTUPINFOW si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

static void WriteUtf8(FILE *f, const wchar_t *s)
{
    char buf[2048];
    int m = WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, sizeof buf, NULL, NULL);
    if (m > 1) fwrite(buf, 1, (size_t)m - 1, f);
}

/* Downloads, checks and unpacks the release, writes the apply script; WM_UPDATE_READY says whether it worked, else why:
   0 = download or unpacking failed, 1 = GitHub lists no checksum, 2 = the download does not match it. */
static DWORD WINAPI UpdateApplyWorker(LPVOID param)
{
    wchar_t tmp[MAX_PATH], work[MAX_PATH], zip[MAX_PATH], url[384], cmd[1024], src[MAX_PATH], dst[MAX_PATH], probe[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(work, MAX_PATH, L"%sUFC6-update", tmp); work[MAX_PATH - 1] = 0;
    _snwprintf(cmd, 1024, L"cmd.exe /c rd /s /q \"%s\"", work); cmd[1023] = 0;
    RunWait(cmd);
    CreateDirectoryW(work, NULL);
    _snwprintf(zip, MAX_PATH, L"%s\\%s.zip", work, g_updZipName); zip[MAX_PATH - 1] = 0;
    _snwprintf(url, 384, L"%s/releases/download/%s/%s.zip", UPD_REPO, g_updTag, g_updZipName); url[383] = 0;
    int why = g_updHash[0] ? 0 : 1;
    int ok = !why && SUCCEEDED(URLDownloadToFileW(NULL, url, zip, 0, NULL));
    if (ok) {
        /* open until it is unpacked: other programs can read the zip but not change it after the check */
        HANDLE zh = CreateFileW(zip, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        char hex[65];
        ok = zh != INVALID_HANDLE_VALUE && LaunchFileSha256(zh, hex);
        if (ok && strcmp(hex, g_updHash)) { ok = 0; why = 2; }
        if (ok) {
            _snwprintf(cmd, 1024, L"tar.exe -xf \"%s\" -C \"%s\"", zip, work); cmd[1023] = 0;
            ok = RunWait(cmd) == 0;
        }
        if (zh != INVALID_HANDLE_VALUE) CloseHandle(zh);
        if (why) DeleteFileW(zip);
    }
    _snwprintf(src, MAX_PATH, L"%s\\%s", work, g_updZipName); src[MAX_PATH - 1] = 0;
    _snwprintf(probe, MAX_PATH, L"%s\\UFC6-Launcher.exe", src); probe[MAX_PATH - 1] = 0;
    ok = ok && GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES;
    if (ok) {
        ExeDir(dst, MAX_PATH);
        _snwprintf(g_updApply, MAX_PATH, L"%sUFC6-update-apply.cmd", tmp); g_updApply[MAX_PATH - 1] = 0;
        FILE *f = _wfopen(g_updApply, L"wb");
        ok = f != NULL;
        if (f) {
            wchar_t s[4096];
            _snwprintf(s, 4096,
                L"@echo off\r\nchcp 65001 >nul\r\n"
                L":wait\r\ntasklist /fi \"PID eq %lu\" | find \"%lu\" >nul && (timeout /t 1 /nobreak >nul & goto wait)\r\n"
                L"robocopy \"%s\" \"%s\" /E /XD shaders /R:5 /W:1 >nul\r\n"
                L"robocopy \"%s\\shaders\" \"%s\\shaders\" /MIR /R:5 /W:1 >nul\r\n"
                L"start \"\" \"%s\\UFC6-Launcher.exe\"\r\n"
                L"rd /s /q \"%s\"\r\n",
                GetCurrentProcessId(), GetCurrentProcessId(), src, dst, src, dst, dst, work);
            s[4095] = 0;
            WriteUtf8(f, s);
            fclose(f);
        }
    }
    PostMessageW((HWND)param, WM_UPDATE_READY, ok, why);
    return 0;
}

static void StartUpdate(HWND w)
{
    if (g_updBusy || !g_updAvail) return;
    if (GameRunning()) {
        MessageBoxW(w, L"Close UFC 6 first, then click Update again.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
        return;
    }
    g_updBusy = 1;
    HANDLE th = CreateThread(NULL, 0, UpdateApplyWorker, w, 0, NULL);
    if (th) CloseHandle(th);
    else g_updBusy = 0;
}

/* Release notes are Markdown: drop **, ` and heading #s, and turn "- " bullets into dots, for a plain message box. */
static void PlainNotes(wchar_t *s)
{
    wchar_t *o = s;
    int lineStart = 1;
    for (wchar_t *p = s; *p;) {
        if (lineStart) {
            wchar_t *q = p;
            while (*q == L'#') q++;
            if (q != p && *q == L' ') q++;
            p = q;
            if (p[0] == L'-' && p[1] == L' ') { *o++ = 0x2022; *o++ = L' '; p += 2; }
            lineStart = 0;
            continue;
        }
        if (*p == L'*' && p[1] == L'*') { p += 2; continue; }
        if (*p == L'`') { p++; continue; }
        lineStart = *p == L'\n';
        *o++ = *p++;
    }
    *o = 0;
}

static void OfferUpdate(HWND w)
{
    wchar_t skip[32] = { 0 }; DWORD sz = sizeof skip;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\UFC6-Cheats", L"update.skip", RRF_RT_REG_SZ, NULL, skip, &sz) == ERROR_SUCCESS &&
        !wcscmp(skip, g_updTag))
        return;
    PlainNotes(g_updNotes);
    static wchar_t text[3072];
    _snwprintf(text, 3072,
               L"A new version is available: %s (you have %s).\n\nWhat's new:\n%.1600s%s\n\n"
               L"Update now? About 100 MB. The launcher closes, copies the new files over this folder and opens again. "
               L"Your settings, saves, shader cache and DLSS file stay.\n\n"
               L"Yes = update now     No = remind me next launch     Cancel = skip this version",
               g_updTag, g_myVer, g_updNotes, wcslen(g_updNotes) > 1600 ? L"\n..." : L"");
    text[3071] = 0;
    int r = MessageBoxW(w, text, APP_TITLE L" update", MB_YESNOCANCEL | MB_ICONINFORMATION);
    if (r == IDYES) StartUpdate(w);
    else if (r == IDCANCEL)
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\UFC6-Cheats", L"update.skip", REG_SZ, g_updTag,
                        (DWORD)((wcslen(g_updTag) + 1) * sizeof(wchar_t)));
}

/* URLDownloadToFile tells this how far it is, and the window shows the percent. */
struct NvProgress : IBindStatusCallback {
    HWND wnd; LONG last;
    explicit NvProgress(HWND w) : wnd(w), last(-2) {}
    STDMETHODIMP QueryInterface(REFIID riid, void **out)
    {
        if (!out) return E_POINTER;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IBindStatusCallback))) { *out = this; return S_OK; }
        *out = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() { return 1; }    /* lives on the worker's stack for the whole download */
    STDMETHODIMP_(ULONG) Release() { return 1; }
    STDMETHODIMP OnStartBinding(DWORD, IBinding *) { return S_OK; }
    STDMETHODIMP GetPriority(LONG *) { return E_NOTIMPL; }
    STDMETHODIMP OnLowResource(DWORD) { return S_OK; }
    STDMETHODIMP OnProgress(ULONG done, ULONG total, ULONG, LPCWSTR)
    {
        LONG pct = total ? (LONG)((ULONGLONG)done * 100 / total) : -1;
        if (pct != last) {
            last = pct;
            InterlockedExchange(&g_nvPct, pct);
            if (wnd) PostMessageW(wnd, WM_NV_PROGRESS, 0, 0);
        }
        return S_OK;
    }
    STDMETHODIMP OnStopBinding(HRESULT, LPCWSTR) { return S_OK; }
    STDMETHODIMP GetBindInfo(DWORD *, BINDINFO *) { return E_NOTIMPL; }
    STDMETHODIMP OnDataAvailable(DWORD, DWORD, FORMATETC *, STGMEDIUM *) { return S_OK; }
    STDMETHODIMP OnObjectAvailable(REFIID, IUnknown *) { return S_OK; }
};

/* Fetches NVIDIA's files into <launcher folder>\dlss, from NVIDIA's own GitHub (official and signed; never shipped
   here). g_dlssBusy 1: nvngx_dlss.dll alone, from NVIDIA's DLSS repository. 2: the Streamline SDK package for NVIDIA
   frame generation, from which LaunchNvUnpack takes the files after checking that it is NVIDIA's package (and
   nvngx_dlss.dll with them, when the folder has none). The player starts it: with a Download button, or by saying yes
   when an option they chose needs the files (OfferNvFiles). It never runs by itself.
   Returns 0 when the files are there, else why: 5 = the download failed, 1 to 4 = LaunchNvUnpack's answer. */
static int NvFetch(HWND wnd, int what)
{
    wchar_t file[MAX_PATH], part[MAX_PATH], url[400];
    NvProgress progress(wnd);
    int why = 5;
    const DWORD fresh = GetTickCount();   /* ?t=: never Windows' stored copy of an earlier, maybe damaged, download */
    CreateDirectoryW(g_dlssTarget, NULL);
    _snwprintf(file, MAX_PATH, L"%s\\nvngx_dlss.dll", g_dlssTarget); file[MAX_PATH - 1] = 0;
    if (what == 2) {
        wchar_t tmp[MAX_PATH], base[MAX_PATH], work[MAX_PATH], zip[MAX_PATH], cmd[1024];
        GetTempPathW(MAX_PATH, tmp);
        _snwprintf(base, MAX_PATH, L"%sUFC6-nvidia", tmp); base[MAX_PATH - 1] = 0;
        _snwprintf(work, MAX_PATH, L"%s\\files", base); work[MAX_PATH - 1] = 0;
        _snwprintf(zip, MAX_PATH, L"%s\\streamline-sdk.zip", base); zip[MAX_PATH - 1] = 0;
        _snwprintf(cmd, 1024, L"cmd.exe /c rd /s /q \"%s\"", work); cmd[1023] = 0;
        RunWait(cmd);
        CreateDirectoryW(base, NULL);
        CreateDirectoryW(work, NULL);
        /* a whole package from an earlier try that could not be unpacked is not fetched again */
        WIN32_FILE_ATTRIBUTE_DATA fa;
        int have = GetFileAttributesExW(zip, GetFileExInfoStandard, &fa) && !fa.nFileSizeHigh && fa.nFileSizeLow == LAUNCH_SL_BYTES;
        if (!have) {
            DeleteFileW(zip);
            _snwprintf(url, 400, L"%s?t=%lu", LAUNCH_SL_URL, fresh); url[399] = 0;
            /* an error page or half a package has another size: that is a failed download, not a wrong package */
            have = SUCCEEDED(URLDownloadToFileW(NULL, url, zip, 0, &progress)) && GetFileAttributesExW(zip, GetFileExInfoStandard, &fa) &&
                   !fa.nFileSizeHigh && fa.nFileSizeLow == LAUNCH_SL_BYTES;
        }
        if (have) {
            InterlockedExchange(&g_nvStep, 1);
            if (wnd) PostMessageW(wnd, WM_NV_PROGRESS, 0, 0);
            why = LaunchNvUnpack(zip, LAUNCH_SL_SHA256, work, g_dlssTarget,
                                 GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES, RunWait);
        }
        if (why != 4) {   /* 4 = could not write into the dlss folder: the package stays for the next try */
            _snwprintf(cmd, 1024, L"cmd.exe /c rd /s /q \"%s\"", base); cmd[1023] = 0;
            RunWait(cmd);
        }
    } else {
        _snwprintf(part, MAX_PATH, L"%s\\nvngx_dlss.dll.part", g_dlssTarget); part[MAX_PATH - 1] = 0;
        _snwprintf(url, 400, L"%s?t=%lu", L"https://raw.githubusercontent.com/NVIDIA/DLSS/main/lib/Windows_x86_64/rel/nvngx_dlss.dll", fresh); url[399] = 0;
        HRESULT hr = URLDownloadToFileW(NULL, url, part, 0, &progress);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        int ok = SUCCEEDED(hr) && GetFileAttributesExW(part, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 10 * 1024 * 1024 &&
                 MoveFileExW(part, file, MOVEFILE_REPLACE_EXISTING);
        if (!ok) DeleteFileW(part);
        else why = 0;
    }
    return why;
}

/* WM_DLSS_DONE says whether it worked, and in its second number what was fetched (low) and why not (high). */
static DWORD WINAPI DlssDownloadWorker(LPVOID param)
{
    HWND wnd = (HWND)param;
    const int what = g_dlssBusy;
    const int why = NvFetch(wnd, what);
    PostMessageW(wnd, WM_DLSS_DONE, why == 0, MAKELPARAM(what, why));
    return 0;
}

/* --nvidia-fetch-test, for the build machine: the real thing. Fetches NVIDIA's package and then nvngx_dlss.dll alone
   from NVIDIA's GitHub into a temporary folder, with Windows' own tar, and answers 0 when every file is there.
   20 + why: the package failed, 30 + why: nvngx_dlss.dll alone failed (why as NvFetch), 27/28/38: a file is missing. */
static int NvFetchTest(void)
{
    wchar_t tmp[MAX_PATH], cmd[1024], dll[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(g_dlssTarget, MAX_PATH, L"%sUFC6-nvidia-fetch-test", tmp); g_dlssTarget[MAX_PATH - 1] = 0;
    _snwprintf(cmd, 1024, L"cmd.exe /c rd /s /q \"%s\"", g_dlssTarget); cmd[1023] = 0;
    RunWait(cmd);
    _snwprintf(dll, MAX_PATH, L"%s\\nvngx_dlss.dll", g_dlssTarget); dll[MAX_PATH - 1] = 0;
    int why = NvFetch(NULL, 2);   /* the folder has no nvngx_dlss.dll, so the package brings it */
    if (why) return 20 + why;
    LaunchConfig c; ZeroMemory(&c, sizeof c); lstrcpynW(c.dlssDir, g_dlssTarget, MAX_PATH);
    if (LaunchNvFgStatus(&c, NULL, 0, NULL) != 0) return 27;
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES || !DeleteFileW(dll)) return 28;
    why = NvFetch(NULL, 1);
    if (why) return 30 + why;
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) return 38;
    RunWait(cmd);
    return 0;
}

static void StartNvDownload(int what)   /* 1 = nvngx_dlss.dll, 2 = the Streamline package */
{
    if (g_dlssBusy || g_demo) return;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    _snwprintf(g_dlssTarget, MAX_PATH, L"%s\\dlss", exe); g_dlssTarget[MAX_PATH - 1] = 0;
    InterlockedExchange(&g_nvPct, -1);
    InterlockedExchange(&g_nvStep, 0);
    g_dlssBusy = what;
    HANDLE th = CreateThread(NULL, 0, DlssDownloadWorker, g_wnd, 0, NULL);
    if (th) CloseHandle(th);
    else g_dlssBusy = 0;
}

/* An option the player chose needs NVIDIA's files and the dlss folder lacks them: offers to fetch them, one question.
   ask: which of LNV_DLSS and LNV_STREAMLINE to ask about. atPlay: PLAY asks (frame generation only; without the DLSS
   file PLAY cannot be pressed), and No starts the game without frame generation, once asked per launcher run.
   Returns 1 = go on (with the start), 0 = not now. */
static int OfferNvFiles(int atPlay, int ask)
{
    static int declined;
    if (g_demo || g_ro || g_scriptMode) return 1;
    LaunchPc pc; LaunchDetectPc(g_lv, &g_cfg, &pc);
    const int need = LaunchNvNeed(g_lv, &g_cfg, &pc) & ask;
    if (!need) return 1;
    if (g_dlssBusy) {
        if (atPlay) MessageBoxW(g_wnd, L"NVIDIA's files are still being downloaded. Press PLAY again when it is done.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
        return !atPlay;
    }
    if (atPlay && declined) return 1;
    wchar_t text[900];
    if (need & LNV_STREAMLINE)
        _snwprintf(text, 900,
                   L"NVIDIA frame generation needs NVIDIA's Streamline files, and they are not in the dlss folder yet.\n\n"
                   L"Download them now? The launcher gets NVIDIA's package (about 280 MB) from NVIDIA's GitHub, checks it and "
                   L"puts the files in the dlss folder beside the launcher. They are NVIDIA's software, under NVIDIA's license.\n\n"
                   L"RTX 40 and 50 cards need nothing more. RTX 20 and 30 cards also need the MFG Unlocker (Settings > Graphics).%s",
                   atPlay ? L"\n\nYes = download now, then press PLAY again\nNo = start without frame generation" : L"");
    else
        _snwprintf(text, 900,
                   L"%s needs NVIDIA's DLSS file (nvngx_dlss.dll), and it is not in the dlss folder yet.\n\n"
                   L"Download it now? The launcher gets it (about 60 MB) from NVIDIA's GitHub and puts it in the dlss folder "
                   L"beside the launcher. It is NVIDIA's software, under NVIDIA's license.", LaunchUpscalerName(g_lv, 1));
    text[899] = 0;
    if (MessageBoxW(g_wnd, text, APP_TITLE, MB_YESNO | MB_ICONQUESTION) != IDYES) {
        if (atPlay) declined = 1;
        return 1;
    }
    StartNvDownload(need & LNV_STREAMLINE ? 2 : 1);
    return !atPlay;
}

static void StartBleTestDialog(HWND owner)
{
    if (g_x20TestBusy) return;
    if (!g_bleBgBrush)   g_bleBgBrush = CreateSolidBrush(Rgb(BG1));
    if (!g_bleSurfBrush) g_bleSurfBrush = CreateSolidBrush(Rgb(SURF));
    if (!g_bleMonoFont)  g_bleMonoFont = MkFont(12, 400, L"Consolas");
    if (!g_bleUiFont)    g_bleUiFont = MkFont(13, 600, L"Segoe UI Semibold");

    static int regDone = 0;
    if (!regDone) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof wc);
        wc.lpfnWndProc = BleDlgProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"UFC6X20BleDlg";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = g_bleBgBrush;
        RegisterClassW(&wc);
        regDone = 1;
    }

    if (g_bleDlg && IsWindow(g_bleDlg)) DestroyWindow(g_bleDlg);
    RECT pr; GetWindowRect(owner, &pr);
    int dw = S(620), dh = S(420);
    int dx = pr.left + (pr.right - pr.left - dw) / 2;
    int dy = pr.top + (pr.bottom - pr.top - dh) / 2;
    g_bleDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"UFC6X20BleDlg", L"EasySMX X20 \x2014 Test BLE",
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_VISIBLE,
                               dx, dy, dw, dh, owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_bleDlg) return;

    g_bleStatus = CreateWindowExW(0, L"STATIC", L"Starting BLE test...",
                                  WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  S(16), S(12), dw - S(48), S(24), g_bleDlg, NULL, GetModuleHandleW(NULL), NULL);
    g_bleEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                S(16), S(44), dw - S(48), dh - S(140), g_bleDlg, NULL, GetModuleHandleW(NULL), NULL);
    g_bleClose = CreateWindowExW(0, L"BUTTON", L"Close",
                                 WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                 dw - S(122), dh - S(82), S(90), S(30), g_bleDlg, (HMENU)IDOK, GetModuleHandleW(NULL), NULL);
    SendMessageW(g_bleStatus, WM_SETFONT, (WPARAM)g_bleUiFont, TRUE);
    SendMessageW(g_bleEdit, WM_SETFONT, (WPARAM)g_bleMonoFont, TRUE);
    SendMessageW(g_bleClose, WM_SETFONT, (WPARAM)g_bleUiFont, TRUE);

    RECT cr; GetClientRect(g_bleDlg, &cr);
    SendMessageW(g_bleDlg, WM_SIZE, 0, MAKELPARAM(cr.right, cr.bottom));

    if (g_demo) {
        SetBleDialogTextUtf8(g_bleDlg,
            "=== EasySMX X20 BLE Diagnostic (--test-ble) ===\n"
            "Demo mode: hardware BLE scan skipped.\n"
            "Controller       : EasySMX X20 (Xpert2)\n"
            "Battery          : 4/4 charging\n"
            "Motor check      : OK (written and restored)\n"
            "=== --test-ble PASSED ===\n",
            L"Test BLE passed (demo data)");
        return;
    }

    g_x20TestBusy = 1;
    BleTestCtx *ctx = (BleTestCtx *)calloc(1, sizeof(BleTestCtx));
    if (!ctx) { g_x20TestBusy = 0; return; }
    ctx->cfg = g_cfg;
    ctx->resumeAfter = (!g_ro && !g_scriptMode && g_lv[LO_X20]);
    ctx->dlg = g_bleDlg;
    ctx->mainWnd = owner;
    HANDLE th = CreateThread(NULL, 0, BleTestWorker, ctx, 0, NULL);
    if (th) CloseHandle(th);
    else { free(ctx); g_x20TestBusy = 0; }
}

/* ---- interaction & window lifecycle */
static float Ease(float t) { t = 1 - t; return 1 - t * t * t; }
static void Refresh(void) { InvalidateRect(g_wnd, NULL, FALSE); }

static void CommitUserName(void)
{
    if (!g_editName) return;
    g_editName = 0;
    if (g_nameBuf[0]) {
        lstrcpynW(g_cfg.userName, g_nameBuf, 32);
        if (!g_demo) LaunchSaveUserName(g_cfg.userName);
    }
}

static void DemoData(void)
{
    static const int st[] = { ST_ON, ST_ON, ST_ON, ST_OFF, ST_ON, ST_ON, ST_OFF, ST_BUSY, ST_OFF, ST_ON, ST_OFF, ST_DIFF, ST_OFF, ST_FOREIGN, ST_FAILED };
    g_s.game = G_CONNECTED; g_s.moves = M_FOUND; g_s.namesVerified = 1; g_s.money = 1250000;
    for (int c = 0; c < NCHEATS; c++) {
        g_s.state[c] = st[c % 15];
        g_s.want[c] = st[c % 15] != ST_OFF && st[c % 15] != ST_FOREIGN && st[c % 15] != ST_DIFF;
        g_tog[c] = (float)g_s.want[c];
    }
    for (int i = 0; i < NMOVES; i++) { g_s.level[i] = (i * 7 + i / 3) % 6; g_s.xp[i] = i * 13 % 900; }
    LaunchApplyPreset(LPRE_HIGH, 1, g_lv, 0);
    g_lv[LO_PRO] = 1; g_lv[LO_FG] = 2;   /* demo shows the NVIDIA frame generation setup */
    wcscpy(g_cfg.runDir, L"C:\\Users\\Demo\\kyty-ufc6\\run");
    wcscpy(g_cfg.gameDir, L"E:\\Games\\UFC 6");
    wcscpy(g_cfg.dlssDir, L"E:\\Games\\UFC6-Kyty\\dlss");
    wcscpy(g_cfg.shaderDir, L"C:\\Users\\Demo\\kyty-ufc6\\lab\\study5\\replace");
    wcscpy(g_cfg.x20Dir, L"C:\\Users\\Demo\\kyty-ufc6");
    g_lv[LO_X20] = 1;
    wcscpy(g_cfg.userName, L"OctagonChamp");
    wcscpy(g_sess.timestamp, L"2026-12-06 13:42");
    wcscpy(g_sess.logName, L"20261206_134200_play.log");
    wcscpy(g_sess.logFile, L"C:\\Users\\Demo\\kyty-ufc6\\run\\_Logs\\20261206_134200_play.log");
    g_gpus.count = 1; wcscpy(g_gpus.names[0], L"NVIDIA GeForce RTX 3090");
    RefreshPaths();
}

static void Pull(void)
{
    if (g_demo) return;
    int want[32]; memcpy(want, g_s.want, sizeof want);
    CoreGet(&g_s);
    for (int c = 0; c < NCHEATS; c++)
        if (g_s.want[c] != want[c] && !g_an[c].on) {
            g_an[c].from = g_tog[c]; g_an[c].to = (float)g_s.want[c]; g_an[c].t0 = GetTickCount(); g_an[c].on = 1;
            SetTimer(g_wnd, 2, 10, NULL);
        }
    if (g_s.toastSeq != g_toastSeq) { g_toastSeq = g_s.toastSeq; wcscpy(g_toast, g_s.toast); g_toastUntil = GetTickCount() + 5000; SetTimer(g_wnd, 3, 5100, NULL); }
    if (g_s.moves == M_SEARCHING) SetTimer(g_wnd, 4, 40, NULL);
}

static void SetWant(int c, int on)
{
    g_s.want[c] = on;
    g_an[c].from = g_tog[c]; g_an[c].to = (float)on; g_an[c].t0 = GetTickCount(); g_an[c].on = 1;
    SetTimer(g_wnd, 2, 10, NULL);
    if (!g_demo) CoreSetWant(c, on);
}

static void SetLevels(int group, int move, int level)
{
    unsigned char take[NMOVES];
    for (int i = 0; i < NMOVES; i++) take[i] = MOVES[i].group >= 0 && (move >= 0 ? i == move : group < 0 || MOVES[i].group == group);
    if (g_demo) { for (int i = 0; i < NMOVES; i++) if (take[i]) g_s.level[i] = level; return; }
    CoreSetLevels(take, level);
}

static int MoneyAt(int x, int sx, int sw)
{
    int v = (int)((double)(x - sx) / sw * MONEY_MAX + MONEY_STEP / 2);
    v = v / MONEY_STEP * MONEY_STEP;
    return v < 0 ? 0 : v > MONEY_MAX ? MONEY_MAX : v;
}

static void MakeReport(int ask);
static void AutoForPc(void);

static void GoPage(int p)
{
    CommitUserName();
    g_capture = -1; g_ctlNote[0] = 0;
    g_page = p; g_scroll = 0; g_autoFind = 0;
    if (p < PAGE_PLAY) g_cheatsOpen = 1;   /* e.g. "Manage cheats" on Home: show where you are */
    if (p == PAGE_MOVES && !g_demo && g_s.game == G_CONNECTED && (g_s.moves == M_IDLE || g_s.moves == M_NOTFOUND)) { g_autoFind = 1; CoreFind(); }
}

/* PLAY on a PC below what the game needs: say so before the first start, once for this hardware. 0 = the player chose
   not to start. */
static int WarnWeakPc(void)
{
    LaunchPc pc; wchar_t what[512], msg[1400];
    LaunchDetectPc(g_lv, &g_cfg, &pc);
    int weak = LaunchWeakPc(&pc, what, 512);
    if (!weak || !LaunchWeakPcNew(&pc)) return 1;
    _snwprintf(msg, 1400, weak == 2
                   ? L"This PC is too weak for UFC 6.\n\n%s\nExpect it to be unplayable: very low FPS, crashes, or it may not start at all. "
                     L"That is the hardware, so there is nothing we can do about it.\n\nTry it anyway?"
                   : L"This PC is below what UFC 6 needs.\n\n%s\nExpect low FPS, stutter and maybe crashes, even on the lowest settings. "
                     L"\"Auto for my PC\" in Settings picks the best ones for it.\n\nStart the game?",
               what);
    msg[1399] = 0;
    return MessageBoxW(g_wnd, msg, APP_TITLE, MB_YESNO | MB_ICONWARNING) == IDYES;
}

static void Click(const Hot &h, int x)
{
    if (h.kind != H_NAME_BOX) CommitUserName();
    switch (h.kind) {
    case H_NAV:        GoPage(h.a); break;
    case H_CTL_TAB:    g_ctlTab = h.b; g_capture = -1; g_ctlNote[0] = 0; g_scroll = 0; break;
    case H_CTL_KEY:    g_capture = h.a; g_ctlNote[0] = 0; SetFocus(g_wnd); break;
    case H_CTL_PAD:    ShowPadMenu(g_wnd, h.a); break;
    case H_CTL_SPEED:  g_ctl.mouseSpeed = h.b; CtlSave(); break;
    case H_CTL_RESET:
        if (MessageBoxW(g_wnd, h.a ? L"Put the controller's buttons back to the default layout?"
                                   : L"Put the keyboard and mouse back to the default layout?",
                        APP_TITLE, MB_YESNO | MB_ICONQUESTION) == IDYES) {
            LaunchControls d; LaunchControlsDefault(&d);
            if (h.a) memcpy(g_ctl.pad, d.pad, sizeof g_ctl.pad);
            else { memcpy(g_ctl.key, d.key, sizeof g_ctl.key); g_ctl.mouseSpeed = d.mouseSpeed; }
            CtlSave();
        }
        break;
    case H_CHEATS_FOLDER:
        g_cheatsOpen = !g_cheatsOpen;
        if (!g_cheatsOpen && g_page < PAGE_PLAY) GoPage(PAGE_PLAY);   /* closing the folder leaves its pages */
        break;
    case H_GOTO_SET:   g_page = PAGE_SETTINGS; g_setTab = h.a; g_scroll = 0; break;
    case H_GOTO_CHEATS: GoPage(0); break;
    case H_STAB:       g_setTab = h.a; g_scroll = 0; break;
    case H_PRESET:
        if (h.b < 4) {
            LaunchPc pc; ZeroMemory(&pc, sizeof pc);
            if (!g_demo) LaunchDetectPc(g_lv, &g_cfg, &pc);
            LaunchApplyPreset(h.b, LaunchUpscaler(&pc), g_lv, !g_demo); RefreshPaths();
        }
        break;
    case H_AUTO:       AutoForPc(); break;
    case H_RESTORE_TAB:
        LaunchRestoreTabDefaults(h.a, g_lv, &g_cfg, !g_demo);
        if (!g_demo && !g_ro && !g_scriptMode && !g_lv[LO_X20]) X20Stop();
        RefreshPaths(); break;
    case H_RESTORE_ALL:
        LaunchRestoreAllDefaults(g_lv, &g_cfg, !g_demo);
        if (!g_demo && !g_ro && !g_scriptMode && !g_lv[LO_X20]) X20Stop();
        RefreshPaths(); break;
    case H_TOGGLE:     SetWant(h.a, !g_s.want[h.a]); break;
    case H_WHO:        g_s.both[h.a] = h.b; if (!g_demo) CoreSetBoth(h.a, h.b); break;
    case H_SLIDER:     g_dragMoney = MoneyAt(x, h.a, h.b); SetCapture(g_wnd); break;
    case H_ALLOFF:
        for (int c = 0; c < NCHEATS; c++) if (g_s.want[c]) { g_s.want[c] = 0; g_an[c].from = g_tog[c]; g_an[c].to = 0; g_an[c].t0 = GetTickCount(); g_an[c].on = 1; }
        SetTimer(g_wnd, 2, 10, NULL); if (!g_demo) CoreAllOff(); break;
    case H_LEVEL:      g_lvlSel = h.b; break;
    case H_SETALL:     SetLevels(-1, -1, g_lvlSel); break;
    case H_SETGROUP:   SetLevels(h.a, -1, g_lvlSel); break;
    case H_PIP:        SetLevels(-1, h.a, g_s.level[h.a] == h.b ? h.b - 1 : h.b); break;
    case H_FIND:       if (!g_demo) CoreFind(); break;
    case H_LTOG:
        g_lv[h.a] = !g_lv[h.a];
        if (!g_demo) LaunchSave(h.a, g_lv[h.a]);
        if (h.a == LO_PRO || h.a == LO_TUNED) RefreshPaths();
        if (h.a == LO_X20) {
            if (!g_demo && !g_ro && !g_scriptMode) {
                if (g_lv[LO_X20]) {
                    wchar_t xm[240] = L"";
                    if (X20Start(&g_cfg, xm, 240) != 0 && xm[0]) {
                        lstrcpynW(g_toast, xm, 240); g_toastUntil = GetTickCount() + 5000; SetTimer(g_wnd, 3, 5100, NULL);
                    }
                } else {
                    X20Stop();
                }
            }
            RefreshPaths();
        }
        break;
    case H_LSEG:
        g_lv[h.a] = h.b;
        if (!g_demo) LaunchSave(h.a, h.b);
        if (h.a == LO_PRO || h.a == LO_ENGINE) RefreshPaths();
        /* the option just chosen needs NVIDIA's files: offer to fetch them right here */
        if (h.a == LO_PRO && h.b) OfferNvFiles(0, (h.b == 1 ? LNV_DLSS : 0) | LNV_STREAMLINE);
        else if (h.a == LO_FG && h.b == 2) OfferNvFiles(0, LNV_STREAMLINE);
        break;
    case H_LSLIDER: {
        const LaunchOpt *o = &LOPTS[h.a];
        g_dragOpt = h.a; g_sliderX = h.b; g_sliderW = S(200);
        g_lv[h.a] = SliderValAt(x, g_sliderX, g_sliderW, o->minVal, o->maxVal, o->stepVal);
        SetCapture(g_wnd);
        break; }
    case H_LANG_MENU:  ShowLangMenu(g_wnd); break;
    case H_GPU_MENU:   ShowGpuMenu(g_wnd); break;
    case H_COLOR_SWATCH:
        g_lv[LO_CTRL_COLOR] = h.a == 0 ? 0 : (int)(0x01000000u | COLOR_SWATCHES[h.a]);
        if (!g_demo) LaunchSave(LO_CTRL_COLOR, g_lv[LO_CTRL_COLOR]);
        break;
    case H_COLOR_PICK: PickCustomColor(g_wnd); break;
    case H_NAME_BOX:
        g_editName = 1;
        lstrcpynW(g_nameBuf, g_cfg.userName, 32);
        break;
    case H_BROWSE_ZAR: {
        wchar_t picked[MAX_PATH];
        if (PickZarFile(g_wnd, picked, MAX_PATH)) {
            lstrcpynW(g_cfg.gameDir, picked, MAX_PATH);
            if (!g_demo) LaunchSavePath(LPATH_GAME, picked);
            RefreshPaths();
        }
        break;
    }
    case H_BROWSE_PATH: {
        static const wchar_t *TITLES[NLPATHS] = {
            L"Select Emulator Run Folder", L"Select UFC 6 Game Folder",
            L"Select DLSS Folder", L"Select Optimized Shaders Folder",
            L"Select EasySMX X20 Suite Folder"
        };
        wchar_t picked[MAX_PATH];
        if (PickFolder(g_wnd, TITLES[h.a], picked, MAX_PATH)) {
            wchar_t *dst[NLPATHS] = { g_cfg.runDir, g_cfg.gameDir, g_cfg.dlssDir, g_cfg.shaderDir, g_cfg.x20Dir };
            lstrcpynW(dst[h.a], picked, MAX_PATH);
            if (!g_demo) LaunchSavePath(h.a, picked);
            if (h.a == LPATH_X20 && !g_demo && !g_ro && !g_scriptMode && g_lv[LO_X20]) {
                X20Stop();
                if (X20ValidateDir(g_cfg.x20Dir)) X20Start(&g_cfg, NULL, 0);
            }
            RefreshPaths();
        }
        break; }
    case H_DETECT_PATHS:
        LaunchDetectDefaultPaths(&g_cfg, 1);
        if (!g_demo) {
            LaunchSavePath(LPATH_RUN, g_cfg.runDir);
            LaunchSavePath(LPATH_GAME, g_cfg.gameDir);
            LaunchSavePath(LPATH_DLSS, g_cfg.dlssDir);
            LaunchSavePath(LPATH_SHADERS, g_cfg.shaderDir);
            LaunchSavePath(LPATH_X20, g_cfg.x20Dir);
        }
        RefreshPaths();
        break;
    case H_ADV_TOGGLE: g_advOpen = !g_advOpen; break;
    case H_X20_TEST:   StartBleTestDialog(g_wnd); break;
    case H_DLSS_DOWNLOAD: StartNvDownload(1); break;
    case H_NVFG_GET:   StartNvDownload(2); break;
    case H_UPDATE:     StartUpdate(g_wnd); break;
    case H_X20_LOG:    if (!g_demo) X20OpenLog(); break;
    case H_PLAY:
        if (g_demo) break;
        if (!OfferNvFiles(1, LNV_STREAMLINE)) break;   /* NVIDIA frame generation without NVIDIA's files: fetch them first? */
        /* Never change how the game runs without telling the player: after a crash, ask (1.3.5 hotfix). */
        if (LaunchAfterCrashPending() && MessageBoxW(g_wnd,
                L"Your last game crashed.\n\n"
                L"Start this one as a crash report run? The game then writes extra details, so \"Report a problem\" "
                L"can show us exactly what went wrong.\n\n"
                L"This run only: about a third less FPS and Multi-thread rendering off. Your settings stay as they are.\n\n"
                L"Yes = crash report run\nNo = start normally",
                APP_TITLE, MB_YESNO | MB_ICONQUESTION) == IDNO)
            LaunchSkipAfterCrash();
        if (!WarnWeakPc()) break;
        g_launchErr = LaunchStart(g_lv, &g_cfg, g_launchMsg, 300) != 0; g_launchMsg[299] = 0;
        if (!g_launchErr) ReadSession();
        SetTimer(g_wnd, 5, 1000, NULL);
        break;
    case H_LOGS:       LaunchOpenLogs(&g_cfg); break;
    case H_LASTLOG:    if (!g_demo) LaunchOpenLastLog(); break;
    case H_REPORT: {
        if (g_demo) break;
        MakeReport(1);
        break; }
    case H_PTG_LOBBY:  ShellExecuteW(g_wnd, L"open", L"https://parsectagon.cc/", NULL, NULL, SW_SHOWNORMAL); break;
    case H_PTG_SOURCE: ShellExecuteW(g_wnd, L"open", L"https://github.com/thyaguster/ufc6-parsectagon-overlay", NULL, NULL, SW_SHOWNORMAL); break;
    case H_NVFG_SL:     ShellExecuteW(g_wnd, L"open", L"https://github.com/NVIDIA-RTX/Streamline/releases/latest", NULL, NULL, SW_SHOWNORMAL); break;
    case H_NVFG_UNLOCK: ShellExecuteW(g_wnd, L"open", L"https://github.com/dashdogy/MFG-Unlocker/releases/latest", NULL, NULL, SW_SHOWNORMAL); break;
    case H_NVFG_DIR:
        if (g_demo || !g_cfg.dlssDir[0]) break;
        CreateDirectoryW(g_cfg.dlssDir, NULL);
        ShellExecuteW(g_wnd, L"open", g_cfg.dlssDir, NULL, NULL, SW_SHOWNORMAL);
        break;
    }
}

/* "Auto for my PC": reads the PC, shows what it found and every change, applies only on Yes. */
static void OptText(int i, const int *v, wchar_t *b, int n)
{
    const LaunchOpt *o = &LOPTS[i];
    if (i == LO_RES) LaunchResLabel(v[i], v[LO_OUTPUT], b, n);
    else if (i == LO_PRO) lstrcpynW(b, LaunchUpscalerName(v, v[i]), n);
    else if (o->kind == LK_SEG) lstrcpynW(b, o->vals[v[i]], n);
    else if (o->kind == LK_TOGGLE_INV) lstrcpynW(b, v[i] ? L"Off" : L"On", n);
    else lstrcpynW(b, v[i] ? L"On" : L"Off", n);
}
static void AutoForPc(void)
{
    LaunchPc pc; LaunchDetectPc(g_lv, &g_cfg, &pc);
    int a[NLOPTS]; memcpy(a, g_lv, sizeof a);
    LaunchAutoSettings(&pc, a);
    static wchar_t msg[4096];
    int k = _snwprintf(msg, 4096, L"This PC:\n  %s, %d MB video memory%s\n  %d CPU threads, %d GB RAM, screen %dx%d\n\n",
                       pc.gpu[0] ? pc.gpu : L"graphics card not found", pc.vramMb, pc.dlss ? L", DLSS" : L"",
                       pc.threads, pc.ramGb, pc.monW, pc.monH);
    int changes = 0;
    for (int i = 0; i < NLOPTS && k > 0 && k < 3800; i++) {
        if (a[i] == g_lv[i] && !(i == LO_RES && a[LO_OUTPUT] != g_lv[LO_OUTPUT])) continue;
        if (i == LO_DLSS && !a[LO_PRO]) continue;
        if (i == LO_RES && a[LO_PRO]) continue;            /* DLSS sets the 3D size */
        if (i == LO_WINSIZE && !a[LO_WINDOW]) continue;
        wchar_t was[32], now[32]; OptText(i, g_lv, was, 32); OptText(i, a, now, 32);
        if (!wcscmp(was, now)) continue;
        k += _snwprintf(msg + k, 4096 - k, L"  %s: %s  \x2192  %s\n", LOPTS[i].name, was, now);
        changes++;
    }
    if (!changes) k += _snwprintf(msg + k, 4096 - k, L"Your settings already match this PC.\n");
    else k += _snwprintf(msg + k, 4096 - k, L"\nApply these %d changes? Audio, controls, language and game options stay as they are.", changes);
    msg[4095] = 0;
    if (!changes) { MessageBoxW(g_wnd, msg, L"Auto for my PC", MB_OK | MB_ICONINFORMATION); return; }
    if (MessageBoxW(g_wnd, msg, L"Auto for my PC", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (int i = 0; i < NLOPTS; i++) if (a[i] != g_lv[i]) { g_lv[i] = a[i]; if (!g_demo) LaunchSave(i, a[i]); }
    RefreshPaths();
}

static void MakeReport(int ask)
{
    if (ask && MessageBoxW(g_wnd,
            L"This saves a zip in the _Reports folder with:\n"
            L"  - your PC: Windows version, CPU, RAM, graphics card and driver, screen\n"
            L"  - your launcher settings and folders\n"
            L"  - the log of your last game\n\n"
            L"Your Windows user name, PC name and player name are taken out.\n\n"
            L"Then the GitHub issue page opens in your browser: say what happened and drag the zip into it. "
            L"(A free GitHub account is needed to post.)\n\nMake the report?",
            L"Report a problem", MB_YESNO | MB_ICONINFORMATION) != IDYES) return;
    static wchar_t extra[2048];
    int k = _snwprintf(extra, 2048, L"Launcher: %s (%s)\r\nCheats on: ", APP_VER, APP_BUILD), any = 0;
    for (int c = 0; c < NCHEATS && k > 0 && k < 1900; c++)
        if (g_s.want[c]) k += _snwprintf(extra + k, 2048 - k, L"%s%s", any++ ? L", " : L"", CHEATS[c].name);
    if (k > 0 && k < 1990) _snwprintf(extra + k, 2048 - k, L"%s\r\n", any ? L"" : L"none");
    extra[2047] = 0;
    g_launchErr = LaunchMakeReport(g_lv, &g_cfg, extra, ask, g_launchMsg, 300) != 0; g_launchMsg[299] = 0;
    GoPage(PAGE_PLAY);
}

/* ---- --script automation (unchanged for e2e.ps1) */
static wchar_t g_script[1024]; static const wchar_t *g_sp;
static BOOL IdIs(int c, const wchar_t *id)
{
    const char *a = CHEATS[c].id;
    while (*a && *id && (wchar_t)*a == *id) { a++; id++; }
    return !*a && !*id;
}
static void ScriptStep(void)
{
    while (g_sp && *g_sp) {
        const wchar_t *e = wcschr(g_sp, L';'); int n = e ? (int)(e - g_sp) : lstrlenW(g_sp); wchar_t cmd[128];
        lstrcpynW(cmd, g_sp, n + 1 < 128 ? n + 1 : 128); g_sp = e ? e + 1 : g_sp + n;
        if (!wcsncmp(cmd, L"wait:", 5)) { SetTimer(g_wnd, 9, _wtoi(cmd + 5), NULL); return; }
        if (!wcscmp(cmd, L"quit")) { DestroyWindow(g_wnd); return; }
        if (!wcscmp(cmd, L"find")) CoreFind();
        else if (!wcscmp(cmd, L"report")) { MakeReport(0); Refresh(); }
        else if (!wcsncmp(cmd, L"levels:", 7)) SetLevels(-1, -1, _wtoi(cmd + 7));
        else if (!wcsncmp(cmd, L"money:", 6)) CoreSetMoney(_wtoi(cmd + 6));
        else if (!wcsncmp(cmd, L"on:", 3) || !wcsncmp(cmd, L"off:", 4)) {
            int on = cmd[1] == L'n'; const wchar_t *id = cmd + (on ? 3 : 4);
            for (int c = 0; c < NCHEATS; c++) if (!wcscmp(id, L"all") || IdIs(c, id)) CoreSetWant(c, on);
        } else if (!wcsncmp(cmd, L"both:", 5)) {
            wchar_t *col = wcsrchr(cmd, L':');
            if (col > cmd + 5) { *col = 0; for (int c = 0; c < NCHEATS; c++) if (IdIs(c, cmd + 5)) CoreSetBoth(c, _wtoi(col + 1)); }
        }
    }
}

static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_NCCREATE: {
        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(w, 20, &dark, sizeof dark))) DwmSetWindowAttribute(w, 19, &dark, sizeof dark);
        break; }
    case WM_SIZE:
        if (LOWORD(lp) && HIWORD(lp)) { MakeBuffer(LOWORD(lp), HIWORD(lp)); Refresh(); }
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp); MakeFonts();
        const RECT *r = (const RECT *)lp;
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Refresh(); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps);
        if (g_dc) { Render(); BitBlt(dc, 0, 0, g_w, g_h, g_dc, 0, 0, SRCCOPY); }
        EndPaint(w, &ps); return 0; }
    case WM_CORE: Pull(); Refresh(); return 0;
    case WM_UPDATE_FOUND:
        g_updAvail = 1;
        Refresh();
        OfferUpdate(w);
        return 0;
    case WM_UPDATE_READY:
        if (wp) {
            wchar_t cmd[MAX_PATH + 32];
            _snwprintf(cmd, MAX_PATH + 32, L"cmd.exe /c \"%s\"", g_updApply); cmd[MAX_PATH + 31] = 0;
            STARTUPINFOW si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
            PROCESS_INFORMATION pi;
            if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
                CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
                PostMessageW(w, WM_CLOSE, 0, 0);
                return 0;
            }
        }
        g_updBusy = 0;
        MessageBoxW(w, lp == 2 ? L"The downloaded update is not the file that GitHub lists (its checksum is different), so it was "
                                 L"deleted and nothing was changed. Try again later. If it happens again, please report it on "
                                 L"github.com/Womack1127/KytyPS5-UFC6."
                     : lp == 1 ? L"GitHub lists no checksum for this update, so the launcher cannot check it and changed nothing. You can "
                                 L"get it from github.com/Womack1127/KytyPS5-UFC6/releases instead."
                     : L"The update could not be downloaded or unpacked. You can get it from "
                       L"github.com/Womack1127/KytyPS5-UFC6/releases instead.", APP_TITLE, MB_OK | MB_ICONWARNING);
        Refresh();
        return 0;
    case WM_NV_PROGRESS:
        Refresh();
        return 0;
    case WM_DLSS_DONE:
        g_dlssBusy = 0;
        Refresh();   /* the page behind a message below shows the end as well */
        if (wp) {
            lstrcpynW(g_cfg.dlssDir, g_dlssTarget, MAX_PATH);
            LaunchSavePath(LPATH_DLSS, g_cfg.dlssDir);
            RefreshPaths();
            lstrcpynW(g_toast, LOWORD(lp) == 2 ? L"NVIDIA's frame generation files are in the dlss folder. Ready to play."
                                               : L"NVIDIA's DLSS file is in the dlss folder. Ready to play.", 240);
            g_toastUntil = GetTickCount() + 5000; SetTimer(w, 3, 5100, NULL);
        } else if (LOWORD(lp) == 2) {
            static const wchar_t *const WHY[6] = {
                L"", L"The download is not NVIDIA's package: it is damaged, or NVIDIA changed it.",
                L"Windows could not unpack NVIDIA's package.", L"A file in NVIDIA's package is missing or not as expected.",
                L"Could not write into the dlss folder beside the launcher. Put the launcher in a folder you can write to (not Program Files).",
                L"Could not download NVIDIA's Streamline package. Check your internet connection." };
            wchar_t text[700];
            _snwprintf(text, 700, L"%s\n\nYou can try again, or get the package yourself from github.com/NVIDIA-RTX/Streamline/releases "
                                  L"(version 2.14.16) and copy the sl.*.dll files and nvngx_dlssg.dll from its bin\\x64 folder into the dlss folder.",
                       WHY[HIWORD(lp) <= 5 ? HIWORD(lp) : 5]);
            text[699] = 0;
            MessageBoxW(w, text, APP_TITLE, MB_OK | MB_ICONWARNING);
        } else {
            MessageBoxW(w, L"Could not download nvngx_dlss.dll from NVIDIA.\n\nCheck your internet connection and try again, or get it from "
                           L"github.com/NVIDIA/DLSS (lib\\Windows_x86_64\\rel) and choose its folder with Browse...",
                        APP_TITLE, MB_OK | MB_ICONWARNING);
        }
        Refresh();
        return 0;
    case WM_X20_TEST_DONE:
        g_x20TestBusy = 0;
        if (!g_demo) X20GetStatus(&g_cfg, &g_x20st);
        Refresh();
        return 0;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_dragMoney >= 0) { g_dragMoney = MoneyAt(p.x, g_sliderX, g_sliderW); Refresh(); return 0; }
        if (g_dragOpt >= 0) {
            const LaunchOpt *o = &LOPTS[g_dragOpt];
            g_lv[g_dragOpt] = SliderValAt(p.x, g_sliderX, g_sliderW, o->minVal, o->maxVal, o->stepVal);
            Refresh(); return 0;
        }
        if (g_dragThumb) {
            int track = g_dragTrack, maxS = g_dragMax;
            g_scroll = g_dragS0 + (track > 0 ? (p.y - g_dragY0) * maxS / track : 0);
            if (g_scroll < 0) g_scroll = 0; if (g_scroll > maxS) g_scroll = maxS;
            Refresh(); return 0;
        }
        int over = -1;
        for (int i = g_nhot - 1; i >= 0; i--) if (PtInRect(&g_hot[i].r, p)) { over = i; break; }
        if (over != g_over) { g_over = over; Refresh(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 }; TrackMouseEvent(&t);
        return 0; }
    case WM_MOUSELEAVE:
        if (g_over >= 0 && !g_dragThumb && g_dragOpt < 0) { g_over = -1; Refresh(); }
        return 0;
    case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        if (g_capture >= 0) {   /* Controls page: a mouse button for the control that waits */
            CtlBind(m == WM_RBUTTONDOWN ? L"Mouse:Right" : m == WM_MBUTTONDOWN ? L"Mouse:Middle"
                    : GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? L"Mouse:X1" : L"Mouse:X2");
            Refresh();
            return m == WM_XBUTTONDOWN ? TRUE : 0;
        }
        break;
    case WM_KILLFOCUS:
        if (g_capture >= 0) { g_capture = -1; g_ctlNote[0] = 0; Refresh(); }
        break;
    case WM_SYSKEYDOWN:   /* Alt and F10 come this way */
        if (g_capture >= 0) { CtlKeyDown(wp, lp); Refresh(); return 0; }
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int hit = 0;
        if (g_capture >= 0) {   /* Controls page: the same row again is the left mouse button, anywhere else lets go */
            int same = 0;
            for (int i = g_nhot - 1; i >= 0; i--) if (PtInRect(&g_hot[i].r, p)) {
                same = g_hot[i].kind == H_CTL_KEY && g_hot[i].a == g_capture; break; }
            if (same) { CtlBind(L"Mouse:Left"); Refresh(); return 0; }
            g_capture = -1; g_ctlNote[0] = 0;
        }
        for (int i = g_nhot - 1; i >= 0; i--) if (PtInRect(&g_hot[i].r, p)) {
            Hot h = g_hot[i]; hit = 1;
            if (h.kind == H_THUMB) { g_dragThumb = 1; g_dragY0 = p.y; g_dragS0 = g_scroll; g_dragTrack = h.a; g_dragMax = h.b; SetCapture(w); }
            else { if (h.kind == H_SLIDER) { g_sliderX = h.a; g_sliderW = h.b; } Click(h, p.x); }
            break;
        }
        if (!hit) CommitUserName();
        Refresh(); return 0; }
    case WM_LBUTTONUP:
        if (g_dragMoney >= 0) { g_s.money = g_dragMoney; if (!g_demo) CoreSetMoney(g_dragMoney); g_dragMoney = -1; ReleaseCapture(); Refresh(); }
        if (g_dragOpt >= 0) { if (!g_demo) LaunchSave(g_dragOpt, g_lv[g_dragOpt]); g_dragOpt = -1; ReleaseCapture(); Refresh(); }
        if (g_dragThumb) { g_dragThumb = 0; ReleaseCapture(); Refresh(); }
        return 0;
    case WM_MOUSEWHEEL: {
        int maxS = g_contentH - g_viewH; if (maxS < 0) maxS = 0;
        g_scroll -= GET_WHEEL_DELTA_WPARAM(wp) * S(90) / WHEEL_DELTA;
        if (g_scroll < 0) g_scroll = 0; if (g_scroll > maxS) g_scroll = maxS;
        Refresh(); return 0; }
    case WM_CHAR:
        if (g_editName) {
            wchar_t ch = (wchar_t)wp;
            int len = lstrlenW(g_nameBuf);
            if (ch == L'\r') CommitUserName();
            else if (ch == 27) g_editName = 0;
            else if (ch == L'\b') { if (len > 0) g_nameBuf[len - 1] = 0; }
            else if (ch >= 32 && ch != L'"' && len < 16) {
                g_nameBuf[len] = ch; g_nameBuf[len + 1] = 0;
                if (WideCharToMultiByte(CP_UTF8, 0, g_nameBuf, -1, NULL, 0, NULL, NULL) - 1 > 16) g_nameBuf[len] = 0;
            }
            Refresh();
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (g_capture >= 0) { CtlKeyDown(wp, lp); Refresh(); return 0; }
        if (g_editName) {
            if (wp == VK_RETURN) { CommitUserName(); Refresh(); }
            else if (wp == VK_ESCAPE) { g_editName = 0; Refresh(); }
            return 0;
        }
        if (wp >= '1' && wp <= '5') { GoPage((int)wp - '1'); Refresh(); }
        if (wp == VK_NEXT || wp == VK_PRIOR) SendMessageW(w, WM_MOUSEWHEEL, MAKEWPARAM(0, wp == VK_NEXT ? -3 * WHEEL_DELTA : 3 * WHEEL_DELTA), 0);
        return 0;
    case WM_TIMER:
        if (wp == 2) {
            int busy = 0; DWORD now = GetTickCount();
            for (int i = 0; i < NCHEATS; i++) if (g_an[i].on) {
                float t = (now - g_an[i].t0) / 140.f; if (t >= 1) { t = 1; g_an[i].on = 0; } else busy = 1;
                g_tog[i] = g_an[i].from + (g_an[i].to - g_an[i].from) * Ease(t);
            }
            if (!busy) KillTimer(w, 2);
            Refresh();
        } else if (wp == 3) { KillTimer(w, 3); Refresh(); }
        else if (wp == 4) { if (g_s.moves != M_SEARCHING) KillTimer(w, 4); Refresh(); }
        else if (wp == 9) { KillTimer(w, 9); ScriptStep(); }
        /* No repaint while the game runs: a full one costs ~90 ms of CPU, and Windows likes to run it on the other half
           of the emulator's busiest core, which slowed 4-5 frames every second (trace 2026-12-12). */
        else if (wp == 5) { if (!LaunchRunning()) { KillTimer(w, 5); ReadSession(); Refresh();
            /* The game crashed while the launcher was open: say so at once and offer the report (1.3.5 hotfix). */
            wchar_t ask[1024], adv[280];
            LaunchCrashAdvice(&g_sess, RiskNow(), adv, 280);             /* which setting to turn off next, or empty */
            _snwprintf(ask, 1024, L"UFC 6 crashed.\n\n%s%s%s%s"
                    L"Send us a report? The launcher collects everything we need by itself (your user name and PC name "
                    L"are taken out) and opens the GitHub page to post it. You can also send it to the Dynasty Team Discord "
                    L"server.\n\n"
                    L"Yes = Report a problem\nNo = not now (the button stays on the Home page)",
                    g_sess.why, g_sess.why[0] ? L"\n\n" : L"", adv, adv[0] ? L"\n\n" : L""); ask[1023] = 0;
            if (g_sess.exitKnown && g_sess.exitCode && MessageBoxW(w, ask,
                    APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND) == IDYES)
                MakeReport(1);
        } }
        else if (wp == 6) {
            if (!g_demo) {
                X20Status prev = g_x20st;
                X20GetStatus(&g_cfg, &g_x20st);
                if (prev.state != g_x20st.state || prev.exitCode != g_x20st.exitCode) Refresh();
            }
        }
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = S(960);
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = S(620);
        return 0;
    case WM_DESTROY:
        if (!g_demo && !g_ro && !g_scriptMode) X20Stop();
        if (!g_demo) CoreStop();
        if (g_bleDlg && IsWindow(g_bleDlg)) DestroyWindow(g_bleDlg);
        if (g_heroImg) { delete g_heroImg; g_heroImg = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR cmd, int show)
{
#ifndef UFC6_NO_DLL_GUARD   /* the build's test also makes a launcher without it, to show what it changes */
    /* From here on, Windows looks for system DLLs only in its own folder. The launcher's folder also holds the
       overlay's version.dll and winmm.dll, which are made for the engine, and players put mod DLLs (dxgi.dll) there.
       None of them belongs in the launcher: one that does not load on a PC must not keep the launcher from starting.
       The DLLs the launcher names itself are kept to Windows' folder by the linker (/DEPENDENTLOADFLAG:0x800). */
    {
        typedef BOOL (WINAPI *SetDirs)(DWORD);
        SetDirs setDirs = (SetDirs)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetDefaultDllDirectories");
        if (setDirs) setDirs(0x00000800);   /* LOAD_LIBRARY_SEARCH_SYSTEM32 */
    }
#endif
    if (cmd && wcsstr(cmd, L"--nvidia-fetch-test")) return NvFetchTest();
    if (cmd && wcsstr(cmd, L"--selftest")) { int r = CoreSelfTest(); return r ? r : LaunchSelfTest(); }
    g_ro = cmd && wcsstr(cmd, L"--readonly");
    g_demo = cmd && wcsstr(cmd, L"--demo");

    if (!g_ro && !g_demo) {
        HANDLE one = CreateMutexW(NULL, TRUE, L"UFC6-Cheats-one"); DWORD e = GetLastError();
        if (e == ERROR_ALREADY_EXISTS || (!one && e == ERROR_ACCESS_DENIED)) {
            HWND o = FindWindowW(L"UFC6Cheats", NULL);
            if (o) { ShowWindow(o, SW_RESTORE); SetForegroundWindow(o); }
            return 0;
        }
    }

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GdiplusStartupInput gi; ULONG_PTR tok; GdiplusStartup(&tok, &gi, NULL);
    BuildOrder();

    WNDCLASSW wc; ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = Proc; wc.hInstance = hi;
    wc.lpszClassName = g_demo || g_ro ? L"UFC6CheatsView" : L"UFC6Cheats";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(Rgb(BG1));
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    wc.style = CS_DBLCLKS;
    if (!RegisterClassW(&wc)) return 1;

    DWORD style = WS_OVERLAPPEDWINDOW;
    g_wnd = CreateWindowExW(0, wc.lpszClassName, APP_TITLE, style, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, NULL, NULL, hi, NULL);
    if (!g_wnd) return 1;
    g_dpi = GetDpiForWindow(g_wnd); MakeFonts();
    RECT r = { 0, 0, S(1120), S(760) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, g_dpi);
    SetWindowPos(g_wnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);

    LaunchLoad(g_lv, &g_cfg);
    if (g_demo) LaunchControlsDefault(&g_ctl); else LaunchControlsLoad(&g_ctl);
    if (!g_demo) LaunchCoreKeepCleanup(g_cfg.runDir);
    LaunchEnumGpus(&g_gpus);
    ReadSession();
    g_page = PAGE_PLAY;

    if (g_demo) {
        DemoData();
        const wchar_t *p = wcsstr(cmd, L"--demo");
        if (p && p[6] == L' ') {
            int pg = _wtoi(p + 7);
            if (pg >= 0 && pg <= 4) { g_page = pg; g_cheatsOpen = 1; }
            else if (pg == 5) g_page = PAGE_PLAY;
            else if (pg >= 6 && pg <= 11) { g_page = PAGE_SETTINGS; g_setTab = pg - 6; g_advOpen = 0; }
            else if (pg == 12) { g_page = PAGE_SETTINGS; g_setTab = LTAB_ADVANCED; g_advOpen = 1; }
            else if (pg >= 13 && pg <= 15) {   /* Controls: 13 keyboard, 14 controller, 15 keyboard with changes and a waiting row */
                g_page = PAGE_CONTROLS; g_ctlTab = pg == 14;
                if (pg == 14) { LaunchPadAssign(&g_ctl, 0, "East"); LaunchPadAssign(&g_ctl, 4, "Paddle2"); }
                if (pg == 15) { LaunchKeyAssign(&g_ctl, 0, L"Space"); LaunchKeyAssign(&g_ctl, 6, L"Mouse:Right"); g_capture = 2; g_ctl.mouseSpeed = 3; }
            }
        }
    } else {
        LaunchFirstRun(g_lv, &g_cfg);
        int argc; LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; i++)
            if (!wcscmp(argv[i], L"--script")) {
                g_scriptMode = 1;
                lstrcpynW(g_script, argv[i + 1], 1024); g_sp = g_script; SetTimer(g_wnd, 9, 300, NULL);
            }
        if (argv) LocalFree(argv);

        if (!g_ro && !g_scriptMode && g_lv[LO_X20] && X20ValidateDir(g_cfg.x20Dir))
            X20Start(&g_cfg, NULL, 0);

        RefreshPaths();
        if (!g_ro && !g_scriptMode) StartUpdateCheck();
        SetTimer(g_wnd, 6, 1000, NULL);
        CoreStart(g_wnd, WM_CORE, g_ro);
        CoreGet(&g_s);
        for (int c = 0; c < NCHEATS; c++) g_tog[c] = (float)g_s.want[c];
    }

    ShowWindow(g_wnd, show);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    GdiplusShutdown(tok);
    CoUninitialize();
    return 0;
}
