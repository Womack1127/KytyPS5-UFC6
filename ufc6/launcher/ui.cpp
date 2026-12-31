// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The UFC 6 launcher (its name: brand.h) - native Win32 + GDI+ interface.
   One portable window, no child controls: drawn into a 32-bit back buffer (GDI ClearType text + GDI+ anti-aliased
   shapes, gradients, and runtime-loaded key art) and blitted to the window.
     UFC6-Cheats.exe                 the launcher & cheats tool
     UFC6-Cheats.exe --selftest      backend self-check, exit code 0 = passed
     UFC6-Cheats.exe --readonly      shows everything, writes nothing into the game
     UFC6-Cheats.exe --demo [page]   demo data (0-4 cheats, 5 home, 6-12 settings tabs)
     UFC6-Cheats.exe --lang <code>   in this language, this time only (pt-BR, es, ru, ko, tr, en; test = the marked test language)
     UFC6-Cheats.exe --pages <folder> [--lang <code>] [--width <n>] [--dpi <n>]   every page as a PNG file, no window
     UFC6-Cheats.exe --send-test     sends one test report of made-up lines to the form in brand.h, exit code 0 = it was taken (LaunchSendTest)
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
#include <wctype.h>
#include <math.h>
#include <urlmon.h>
#include <tlhelp32.h>
#include "core.h"
#include "launch.h"
#include "lang.h"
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
#define WM_AUTO_REPORT   (WM_APP + 8)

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

/* The fonts for text. In English they are Segoe UI, as ever. Another language can name the family its letters need
   (lang\\ko.txt: Malgun Gothic, which every Windows 10 and 11 has): then nothing depends on how Windows replaces letters
   that a font does not have. When the PC lacks that family it is Segoe UI again, and Windows replaces them. */
static struct { HFONT *f; int px, weight; const wchar_t *face; HFONT smaller[3]; } g_type[] = {
    { &F_HERO, 32, 700, L"Segoe UI" }, { &F_PLAY, 15, 700, L"Segoe UI" }, { &F_TITLE, 20, 600, L"Segoe UI Semibold" },
    { &F_SECT, 12, 600, L"Segoe UI Semibold" }, { &F_NAME, 14, 600, L"Segoe UI Semibold" }, { &F_BODY, 13, 400, L"Segoe UI" },
    { &F_SMALL, 11, 400, L"Segoe UI" }, { &F_SMALLB, 11, 600, L"Segoe UI Semibold" }, { &F_ICON, 15, 400, L"Segoe MDL2 Assets" },
    { &F_NUM, 13, 600, L"Segoe UI Semibold" } };
enum { NTYPE = sizeof g_type / sizeof g_type[0] };

static int CALLBACK FamilySeen(const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM seen) { *(int *)seen = 1; return 0; }
static const wchar_t *FaceOf(int lang)   /* the family that language names, when this PC has it; NULL = the launcher's own */
{
    const wchar_t *want = UiLangFont(lang);
    if (!want[0]) return NULL;
    LOGFONTW lf; ZeroMemory(&lf, sizeof lf); lf.lfCharSet = DEFAULT_CHARSET; lstrcpynW(lf.lfFaceName, want, LF_FACESIZE);
    int seen = 0; HDC dc = CreateCompatibleDC(NULL);
    if (dc) { EnumFontFamiliesExW(dc, &lf, FamilySeen, (LPARAM)&seen, 0); DeleteDC(dc); }
    return seen ? want : NULL;
}
static const wchar_t *LangFace(void) { return FaceOf(UiLangGet()); }

static void MakeFonts(void)
{
    const wchar_t *own = LangFace();
    for (int i = 0; i < NTYPE; i++) {
        if (*g_type[i].f) DeleteObject(*g_type[i].f);
        for (int k = 0; k < 3; k++) if (g_type[i].smaller[k]) { DeleteObject(g_type[i].smaller[k]); g_type[i].smaller[k] = NULL; }
        *g_type[i].f = MkFont(g_type[i].px, g_type[i].weight, own && g_type[i].f != &F_ICON ? own : g_type[i].face);
    }
    g_px = g_dpi >= 144 ? 2 : 1;
}

/* The same font one, two or three pixels smaller, never under 9: for a longer language in a place that cannot grow. */
static HFONT Smaller(HFONT f, int step)
{
    for (int i = 0; i < NTYPE; i++) if (*g_type[i].f == f) {
        if (f == F_ICON || g_type[i].px - step < 9) return NULL;
        HFONT &h = g_type[i].smaller[step - 1];
        if (!h) { const wchar_t *own = LangFace(); h = MkFont(g_type[i].px - step, g_type[i].weight, own ? own : g_type[i].face); }
        return h;
    }
    return NULL;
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

/* ---- longer languages
   English is drawn exactly as before there were languages. In another one (Flex) a text can be longer than its place:
   rows and boxes grow with it, buttons get wider where there is room, and where neither is possible Text() takes a
   smaller font, then ends the text with "..." and shows all of it when the mouse is over it (g_tip). */
static int Flex(void) { return UiLangGet() != UILANG_EN; }

struct Tip { RECT r; const wchar_t *text; };
static Tip g_tip[128]; static int g_ntip;
static wchar_t g_tipText[32768]; static int g_tipUsed;
static int g_mx = -1, g_my = -1;   /* the mouse, -1 = not over the window */

static void AddTip(int x, int y, int w, int h, const wchar_t *s)
{
    int n = lstrlenW(s) + 1;
    if (g_ntip >= (int)(sizeof g_tip / sizeof g_tip[0]) || g_tipUsed + n > (int)(sizeof g_tipText / sizeof g_tipText[0])) return;
    Tip &t = g_tip[g_ntip++];
    SetRect(&t.r, x, y, x + w, y + h);
    t.text = (const wchar_t *)memcpy(g_tipText + g_tipUsed, s, n * sizeof(wchar_t)); g_tipUsed += n;
}
static int TipAt(int x, int y)
{
    POINT p = { x, y };
    for (int i = g_ntip - 1; i >= 0; i--) if (PtInRect(&g_tip[i].r, p)) return i;
    return -1;
}

/* What a page put on the screen, for the tests and --pages: every text with the place it really takes (NULL = not asked for).
   owner: texts of one control (a button, a picker) belong together; a control without a text has its place in here too. */
struct Seen { RECT r; int owner, cut; wchar_t *text; };
static Seen *g_seen; static int g_nseen, g_owner, g_owners;
enum { MAXSEEN = 4000 };
static void See(int x, int y, int w, int h, const wchar_t *text, int cut)
{
    if (!g_seen || g_nseen >= MAXSEEN) return;
    Seen &e = g_seen[g_nseen++];
    SetRect(&e.r, x, y, x + w, y + h); e.owner = g_owner ? g_owner : -++g_owners; e.cut = cut; e.text = text ? _wcsdup(text) : NULL;
}
/* One control: what is drawn while this exists belongs to it. */
struct Control {
    int was;
    Control(int x, int y, int w, int h) : was(g_owner) { if (!g_owner) { g_owner = ++g_owners; See(x, y, w, h, NULL, 0); } }
    ~Control() { g_owner = was; }
};

/* Korean: lines end between words. DrawText with DT_WORDBREAK also ends them between two syllables, in the middle of a word. Its flag
   against that (DT_NOFULLWIDTHCHARBREAK) does nothing in wine, so nobody could see here what it does; and measuring and drawing must
   agree to the letter. So the launcher ends the lines itself, for both: a space becomes a line break where the next word does not
   fit. The result has as many letters as the text, and no DT_WORDBREAK is used on it. */
static int SpaceWrap(void) { return UiLangGet() > UILANG_EN && !wcscmp(UiLangCode(UiLangGet()), L"ko"); }

static const wchar_t *WordLines(HFONT f, const wchar_t *s, int w)   /* valid until the next call */
{
    static wchar_t out[8192];
    lstrcpynW(out, s, 8192);
    SelectObject(g_dc, f);
    for (wchar_t *line = out; *line; ) {
        wchar_t *end = line, *fits = NULL;                 /* fits: the space behind the last word that fits */
        for (;;) {
            while (*end && *end != L' ' && *end != L'\n') end++;
            SIZE z = { 0, 0 }; GetTextExtentPoint32W(g_dc, line, (int)(end - line), &z);
            if (z.cx > w && fits) { *fits = L'\n'; end = fits; break; }
            if (*end != L' ') break;                       /* the end of the text or a line break of its own */
            if (end > line) fits = end;                    /* also a word too wide for w: it gets a line of its own */
            while (*end == L' ') end++;
        }
        if (!*end) break;
        line = end + 1;
    }
    return out;
}
/* The same, made to fit a place for good: a line that is still too wide, and the last line that there is room for, end with "...". */
static const wchar_t *WordLinesCut(HFONT f, const wchar_t *s, int w, int h)
{
    static wchar_t out[8192]; int k = 0, room;
    TEXTMETRICW tm; SelectObject(g_dc, f); GetTextMetricsW(g_dc, &tm);
    room = h / tm.tmHeight > 1 ? h / tm.tmHeight : 1;
    for (const wchar_t *line = WordLines(f, s, w); *line && k < 8000; ) {
        const wchar_t *end = wcschr(line, L'\n'); int n = end ? (int)(end - line) : lstrlenW(line);
        const int more = end && !--room;                   /* no room for the next line */
        if (n > 8000 - k) n = 8000 - k;
        memcpy(out + k, line, n * sizeof *out); out[k + n] = 0;
        SIZE z = { 0, 0 }; GetTextExtentPoint32W(g_dc, out + k, n, &z);
        for (int cut = more || z.cx > w; cut && n >= 0; n--) {
            wcscpy(out + k + n, L"...");
            GetTextExtentPoint32W(g_dc, out + k, n + 3, &z);
            if (z.cx <= w || !n) { n += 3; break; }
        }
        k += n;
        if (!end || more) break;
        out[k++] = L'\n'; line = end + 1;
    }
    out[k] = 0;
    return out;
}

static int WrapH(HFONT f, const wchar_t *s, int w)   /* how high a text is when it wraps at w */
{
    RECT r = { 0, 0, w, 0 };
    if (!s || !s[0]) return 0;
    if (SpaceWrap()) { s = WordLines(f, s, w); DrawTextW(g_dc, s, -1, &r, DT_NOPREFIX | DT_CALCRECT); return r.bottom; }
    SelectObject(g_dc, f); DrawTextW(g_dc, s, -1, &r, DT_NOPREFIX | DT_WORDBREAK | DT_CALCRECT);
    return r.bottom;
}
static int WrapW(HFONT f, const wchar_t *s, int w)   /* and how wide its longest line is: a long word can be wider than w */
{
    RECT r = { 0, 0, w, 0 };
    if (SpaceWrap()) { s = WordLines(f, s, w); DrawTextW(g_dc, s, -1, &r, DT_NOPREFIX | DT_CALCRECT); return r.right; }
    SelectObject(g_dc, f); DrawTextW(g_dc, s, -1, &r, DT_NOPREFIX | DT_WORDBREAK | DT_CALCRECT);
    return r.right;
}

static int Text(HFONT f, unsigned c, int x, int y, int w, int h, const wchar_t *s, UINT fl)
{
    if (w <= 0 || h <= 0 || !s || !s[0]) return 0;
    RECT r = { x, y, x + w, y + h };
    UINT how = fl | DT_NOPREFIX | DT_END_ELLIPSIS | (fl & DT_WORDBREAK ? 0 : DT_SINGLELINE | DT_VCENTER);
    int cut = 0;
    if (Flex() && f != F_ICON) {
        const HFONT full = f;
        for (int step = 0; ; step++) {
            HFONT t = step ? Smaller(full, step) : full;
            cut = !t || (fl & DT_WORDBREAK ? WrapH(t, s, w) > h || WrapW(t, s, w) > w : TextW(t, s) > w);
            if (t) f = t;
            if (!cut || !t || step == 3) break;
        }
        if (cut) { AddTip(x, y, w, h, s); if (fl & DT_WORDBREAK) how |= DT_EDITCONTROL | DT_WORD_ELLIPSIS; }
    }
    g_g->Flush(FlushIntentionSync);
    SelectObject(g_dc, f); SetTextColor(g_dc, Rgb(c));
    if (fl & DT_WORDBREAK && SpaceWrap()) DrawTextW(g_dc, cut ? WordLinesCut(f, s, w, h) : WordLines(f, s, w), -1, &r, (fl & ~DT_WORDBREAK) | DT_NOPREFIX);
    else DrawTextW(g_dc, s, -1, &r, how);
    GdiFlush();
    const int tw = TextW(f, s);
    if (g_seen) {
        int sw = fl & DT_WORDBREAK ? WrapW(f, s, w) : tw, sh = fl & DT_WORDBREAK ? WrapH(f, s, w) : WrapH(f, L"X", 1000);
        int cw = sw > w ? w : sw, ch = sh > h ? h : sh, up = fl & DT_WORDBREAK ? 0 : (h - ch) / 2;
        See(fl & DT_RIGHT ? x + w - cw : fl & DT_CENTER ? x + (w - cw) / 2 : x, y + up, cw, ch, s, fl & DT_WORDBREAK ? (sw > w || sh > h ? (cut ? 1 : 2) : 0) : sw > w);   /* one line that is too long ends with "..." */
    }
    return Flex() && tw > w ? w : tw;
}

/* A text of any length: wraps, and takes as much height as it needs. Only for longer languages. Returns that height. */
static int Para(HFONT f, unsigned c, int x, int y, int w, const wchar_t *s, UINT fl = 0)
{
    int h = WrapH(f, s, w);
    Text(f, c, x, y, w, h + S(1), s, fl | DT_WORDBREAK);
    return h;
}
/* The width of a button: what it has in English, more in a language that needs more, at most most. */
static int FitW(const wchar_t *s, int w, int most)
{
    if (!Flex()) return w;
    int need = TextW(F_SMALLB, s) + S(22);
    return need <= w ? w : need > most ? most : need;
}
static int Max(int a, int b) { return a > b ? a : b; }
static int Min(int a, int b) { return a < b ? a : b; }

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
static wchar_t g_toast[TOASTMAX]; static unsigned g_toastSeq; static DWORD g_toastUntil;
static int g_autoFind = 0;

/* launcher state */
static int g_lv[NLOPTS];
static LaunchConfig g_cfg;
static LaunchPathStatus g_pstat;
static wchar_t g_gameVer[32];   /* the chosen game folder's version, "" = not known */
static int g_gameNoInfo;        /* that folder has no readable sce_sys\\param.json (LaunchGameInfoMissing) */
static LaunchGpuList g_gpus;
static LaunchSession g_sess;
static wchar_t g_launchMsg[LLAUNCHMSG]; static int g_launchErr = 0;
static int g_editName = 0;
static wchar_t g_nameBuf[32], g_nameHalf;   /* the name while it is typed; the first half of a sign that comes as two WM_CHAR */
static int g_nameNo;                   /* the last letter did not fit: the counter is in the warning colour until the next key */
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
    H_CTL_TAB, H_CTL_KEY, H_CTL_PAD, H_CTL_RESET, H_CTL_SPEED, H_UILANG_MENU,
    H_ASK, H_AUTOREP, H_AUTOREP_OPEN, H_TRIES, H_LOOK
};
static int g_cheatsOpen = 0;   /* the sidebar's Cheats folder starts closed */
/* Test versions: the question whether reports may be sent after a game (LaunchAutoReport). Not 0 = it lies over the page and
   nothing else can be pressed; the number says from where: the launcher's start, the row in Settings, or PLAY without a yes.
   g_askKey: the button that Tab or an arrow key went to, -1 = none, so Enter alone answers nothing. */
enum { ASK_START = 1, ASK_ROW, ASK_PLAY };
enum { ANS_YES, ANS_NO, ANS_PAGE, ANS_CLOSE };   /* its buttons: NO also opens the release version's page; PAGE only that; CLOSE answers nothing */
static int g_ask = 0, g_askKey = -1, g_askUpdate = 0;
static int g_tourAuto;   /* LaunchAutoReportTest is on: the self-test and the pictures of the pages */
static int PlayShut(void) { return (!g_demo || g_tourAuto) && LaunchPlayNeedsYes(); }      /* PLAY shows that question first; made-up pages look into no registry */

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

/* Every message box goes through here. The tests read the text and answer No; nobody sees a box then. */
static void (*g_say)(const wchar_t *text, const wchar_t *title);
static int Say(HWND w, const wchar_t *text, const wchar_t *title, UINT how)
{
    if (g_say) { g_say(text, title); return IDNO; }
    return MessageBoxW(w, text, title, how);
}

static void RefreshPaths(void)
{
    if (g_demo) {
        ZeroMemory(&g_pstat, sizeof g_pstat);
        g_pstat.ok = 1;
        for (int i = 0; i < NLPATHS; i++) g_pstat.itemOk[i] = 1;
        wcscpy(g_pstat.itemMsg[LPATH_RUN], Tr(L"Ready (kyty_emulator.exe)"));
        wcscpy(g_pstat.itemMsg[LPATH_GAME], Tr(L"Ready (eboot.bin found)"));
        wcscpy(g_pstat.itemMsg[LPATH_DLSS], g_lv[LO_PRO] == 2 ? Tr(L"Ready (AMD FSR)") : g_lv[LO_PRO] ? Tr(L"Ready") : Tr(L"Not needed (PS5 Pro is Off)"));
        wcscpy(g_pstat.itemMsg[LPATH_SHADERS], g_lv[LO_TUNED] ? Tr(L"Ready") : Tr(L"Not needed (Optimized shaders is Off)"));
        wcscpy(g_pstat.itemMsg[LPATH_X20], Tr(L"Ready"));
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
    if (g_nvStep) lstrcpynW(buf, Tr(L"Unpacking..."), n);
    else if (pct >= 0) _snwprintf(buf, n, Tr(L"Downloading %ld%%"), pct);
    else lstrcpynW(buf, Tr(L"Downloading..."), n);
    buf[n - 1] = 0;
    return buf;
}

/* ---- reusable UI components */
static void Toggle(int x, int y, float v, int dim)
{
    Control own(x, y, S(42), S(22));
    int w = S(42), h = S(22); float k = (float)S(16), in = (h - k) / 2.f;
    unsigned on = dim ? Mix(SURF, ACC, .45f) : ACC, track = Mix(SURF2, on, v), knob = Mix(TXT2, WHITE, v);
    FillRR((float)x, (float)y, (float)w, (float)h, h / 2.f, Mix(LINE2, on, v));
    FillRR((float)x + g_px, (float)y + g_px, (float)w - 2 * g_px, (float)h - 2 * g_px, h / 2.f - g_px, track);
    Dot(x + in + k / 2 + (w - 2 * in - k) * v, y + h / 2.f, k / 2, knob);
}

/* most: the room there is (0 = enough), for a longer language */
static int Pill(int xr, int y, const wchar_t *s, unsigned col, int dot, int most = 0)
{
    int tw = TextW(F_SMALLB, s), h = S(22), extra = S(16) + (dot ? S(12) : 0);
    if (most && Flex() && tw + extra > most) tw = most - extra;
    int w = tw + extra, x = xr - w;
    if (tw <= 0) return 0;
    Control own(x, y, w, h);
    FillRR((float)x, (float)y, (float)w, (float)h, h / 2.f, Mix(SURF, col, .16f));
    if (dot) Dot((float)(x + S(8) + S(3)), y + h / 2.f, (float)S(3), col);
    Text(F_SMALLB, col, x + S(8) + (dot ? S(12) : 0), y, tw + S(4), h, s, 0);
    return w;
}

static int BadgeL(int x, int y, const wchar_t *s, unsigned col, int most = 0)
{
    int tw = TextW(F_SMALLB, s) + S(14), h = S(19);
    if (most && Flex() && tw > most) tw = most;
    if (tw <= S(14)) return 0;
    Control own(x, y, tw, h);
    Box(x, y, tw, h, S(9), Mix(SURF, col, .10f), Mix(SURF, col, .55f));
    if (Flex()) Text(F_SMALLB, col, x + S(5), y, tw - S(10), h, s, DT_CENTER);
    else Text(F_SMALLB, col, x, y, tw, h, s, DT_CENTER);
    return tw;
}

/* The width of one choice of a picker: what it has in English; wider for a longer language, as far as most (all of them) allows. */
static int SegW(const wchar_t *const *items, int n, int segw, int most)
{
    if (!Flex()) return segw;
    int need = segw;
    for (int i = 0; i < n; i++) need = Max(need, TextW(F_SMALLB, items[i]) + S(14));
    return n * need + 2 * S(2) > most ? Max((most - 2 * S(2)) / n, S(20)) : need;
}

static void Segmented(int x, int y, const wchar_t *const *items, int n, int sel, int segw, int kind, int a, int disabled = 0)
{
    int h = S(30);
    Control own(x, y, n * segw + 2 * S(2), h);
    Box(x, y, n * segw + 2 * S(2), h, S(7), BG0, disabled ? LINE : LINE);
    for (int i = 0; i < n; i++) {
        int sx = x + S(2) + i * segw;
        if (!disabled && i == sel)
            FillRR((float)sx, (float)(y + S(2)), (float)segw, (float)(h - 2 * S(2)), (float)S(5), SURF3);
        else if (!disabled && Over(kind, a, i))
            FillRR((float)sx, (float)(y + S(2)), (float)segw, (float)(h - 2 * S(2)), (float)S(5), SURF2);
        unsigned tc = disabled ? TXT3 : (i == sel ? TXT : TXT2);
        int in = Flex() ? S(3) : 0;
        Text(i == sel && !disabled ? F_SMALLB : F_SMALL, tc, sx + in, y, segw - 2 * in, h, items[i], DT_CENTER);
        if (!disabled) AddHot(sx, y, segw, h, kind, a, i);
    }
}

static void Button(int x, int y, int w, int h, const wchar_t *s, int style, int kind, int a, int b = 0, int disabled = 0)
{
    Control own(x, y, w, h);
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
    int in = Flex() ? S(6) : 0;
    Text(F_SMALLB, tc, x + in, y, w - 2 * in, h, s, DT_CENTER);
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
    Control own(x, y, w, h);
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
    if (g_sess.selfExit && !g_sess.why[0]) LaunchSelfExitText(LaunchGameInfoMissing(g_cfg.gameDir), g_sess.why, LWHY);
}

/* The two texts about a game that crashed: the cause, and what to do. A speed-up in testing was on: that comes first, before any setting of the
   player's that the cause may name. */
static void CrashTwo(wchar_t first[LWHY], wchar_t second[LADVICE])
{
    wchar_t adv[LADVICE];
    LaunchCrashAdvice(&g_sess, RiskNow(), adv, LADVICE);
    const int turn = g_sess.tryOff && g_sess.why[0];
    lstrcpynW(first, turn ? adv : g_sess.why, LWHY); lstrcpynW(second, turn ? g_sess.why : adv, LADVICE);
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
    const wchar_t *tag = running ? Tr(L"RUNNING") : (elsewhere ? Tr(L"RUNNING (EXTERNAL)") : idle);
    unsigned tagCol = (running || elsewhere) ? OK : TXT2;
    int tagW = TextW(F_SMALLB, tag) + S(26);
    FillRR((float)(x + S(24)), (float)(y + S(22)), (float)tagW, (float)S(24), (float)S(12), BG0, 200);
    Dot((float)(x + S(36)), (float)(y + S(34)), S(7) / 2.f, (running || elsewhere) ? OK : ACC);
    Text(F_SMALLB, tagCol, x + S(44), y + S(22), tagW - S(20), S(24), tag, 0);

    /* Bottom-left title + active preset summary */
    wchar_t sum[LSUMMARY];
    LaunchFormatSummary(g_lv, sum, LSUMMARY);
    wchar_t last[200]; LaunchLastStartText(&g_sess, last, 200);
    const wchar_t *sub = running ? Tr(L"Game launched from this launcher. Cheats apply automatically.")
                       : elsewhere ? Tr(L"Game detected in memory. Cheats are connected and live.")
                       : !g_pstat.ok && g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME]
                           ? Tr(L"Choose your UFC 6 game folder once (the folder with eboot.bin), then press PLAY.")
                       : g_dlssBusy == 2 ? Tr(L"Getting NVIDIA's frame generation files. PLAY comes back when it is done.")
                       : g_dlssBusy ? Tr(L"Getting NVIDIA's DLSS file. PLAY comes back when it is done.")
                       : NvDlssOnlyMissing() ? Tr(L"One download is missing: NVIDIA's DLSS file. Press GET DLSS.")
                       : !g_pstat.ok ? Tr(L"One or more required paths need attention before launching.")
                       : PlayShut() ? Tr(L"Reports are off, so the game does not start. PLAY tells you why.")
                       : last[0] ? last
                       : Tr(L"Ready to launch with tuned engine switches and active patches.");
    unsigned subCol = (!g_pstat.ok || g_dlssBusy || PlayShut()) && !running && !elsewhere ? WARN : TXT2;
    int more = 0;   /* a longer language: the line below wraps, and what is above it moves up */
    if (Flex() && TextW(F_BODY, sub) > w - S(260)) {
        int sh = WrapH(F_BODY, sub, w - S(260));
        more = Max(sh - S(18), 0);
        Para(F_BODY, subCol, x + S(24), y + hh - S(18) - sh, w - S(260), sub);
    } else
        Text(F_BODY, subCol, x + S(24), y + hh - S(38), w - S(260), S(22), sub, 0);
    Text(F_HERO, WHITE, x + S(24), y + hh - S(112) - more, w - S(260), S(42), L"UFC 6", 0);
    Text(F_NAME, TXT, x + S(24), y + hh - S(64) - more, w - S(260), S(24), sum, 0);

    /* After a normal game with a speed-up in testing: the player can say that its picture was wrong, and take that back. In the banner's empty middle, between the
       tag and the title, so nothing else on the page is covered or moves. */
    if (g_sess.tryLook && !running && !elsewhere) {
        const wchar_t *text = g_sess.tryLook == 1 ? Tr(L"Your last game ran with a speed-up that we are still testing. Was the picture wrong?") :
                              Tr(L"Something went wrong in your last game, and a speed-up that we are still testing was on in it. The speed-up is off on this PC now: play again before you change a setting."), *label = g_sess.tryLook == 1 ? Tr(L"Yes, switch it off") : Tr(L"Undo");
        const int bw = FitW(label, g_sess.tryLook == 1 ? S(140) : S(80), S(220)), most = w - S(48) - S(24) - bw - S(12);
        const int tw = Min(most, WrapW(F_SMALL, text, most) + S(12)), th = WrapH(F_SMALL, text, tw), h = Max(S(36), th + S(10));
        const int ly = y + S(52), lw = tw + S(24) + bw + S(8);
        FillRR((float)(x + S(24)), (float)ly, (float)lw, (float)h, (float)S(8), BG0, 215);
        Para(F_SMALL, TXT, x + S(36), ly + (h - th) / 2, tw, text, DT_NOCLIP);      /* (a letter can be painted a little wider than it is measured; there is air behind it) */
        Button(x + S(24) + lw - S(4) - bw, ly + (h - S(28)) / 2, bw, S(28), label, 1, H_LOOK, g_sess.tryLook == 1, 0, g_ro);
    }

    /* Bottom-right big Play CTA */
    int pbw = S(196), pbh = S(50), pbx = x + w - S(24) - pbw, pby = y + hh - S(24) - pbh;
    if (running || elsewhere) {
        Box(pbx, pby, pbw, pbh, S(10), Mix(BG0, OK, .16f), Mix(BG0, OK, .55f));
        Control own(pbx, pby, pbw, pbh);
        Dot((float)(Flex() ? pbx + S(20) : pbx + S(52)), pby + pbh / 2.f, (float)S(5), OK);
        Text(F_PLAY, OK, pbx + S(14), pby, pbw - S(14), pbh, Tr(L"RUNNING"), DT_CENTER);
    } else if (!g_pstat.ok && g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME]) {
        /* first start: the one thing missing is the game folder, so the big button asks for it */
        PlayButton(pbx, pby, pbw, pbh, L"\xE8B7", Tr(L"CHOOSE GAME"), H_BROWSE_PATH, LPATH_GAME);
    } else if (g_dlssBusy) {
        /* NVIDIA's files are on their way: how far, where PLAY is */
        wchar_t busy[96];
        Box(pbx, pby, pbw, pbh, S(10), SURF2, LINE2);
        Text(F_NAME, TXT2, pbx, pby, pbw, pbh, NvBusyText(busy, 96), DT_CENTER);
    } else if (NvDlssOnlyMissing()) {
        /* PS5 Pro + DLSS on an RTX card and only NVIDIA's file is missing: the big button gets it */
        PlayButton(pbx, pby, pbw, pbh, L"\xE896", Tr(L"GET DLSS"), H_DLSS_DOWNLOAD, 0);
    } else if (!g_pstat.ok) {
        Box(pbx, pby, pbw, pbh, S(10), SURF2, LINE2);
        Text(F_PLAY, TXT3, pbx, pby, pbw, pbh, Tr(L"PLAY"), DT_CENTER);
    } else {
        PlayButton(pbx, pby, pbw, pbh, L"\xE768", Tr(L"PLAY"), H_PLAY, 0);
    }
    y += hh + S(16);

    /* 2. Path error banner if any required path is missing */
    if (!g_pstat.ok) {
        const wchar_t *text = NvDlssOnlyMissing() && LaunchBaseUpscale(g_lv) ? Tr(L"DLSS needs NVIDIA's file (about 60 MB). Download it, or turn Upscaling off.")
             : NvDlssOnlyMissing() ? Tr(L"PS5 Pro + DLSS needs NVIDIA's DLSS file (about 60 MB). Download it, or turn off PS5 Pro.")
                                 : g_pstat.summary;
        wchar_t busy[96];
        const int choose = g_pstat.itemOk[LPATH_RUN] && !g_pstat.itemOk[LPATH_GAME];
        const wchar_t *label = choose ? Tr(L"Choose folder") : NvDlssOnlyMissing() ? (g_dlssBusy ? NvBusyText(busy, 96) : Tr(L"Download")) : Tr(L"Fix paths");
        int bw = FitW(label, S(116), S(200)), tw = w - bw - S(74), eh = S(52);
        if (Flex()) eh = Max(eh, WrapH(F_BODY, text, tw) + S(22));
        Box(x, y, w, eh, S(8), Mix(SURF, ERRC, .14f), Mix(SURF, ERRC, .55f));
        Text(F_ICON, ERRC, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        if (Flex()) Para(F_BODY, TXT, x + S(44), y + (eh - WrapH(F_BODY, text, tw)) / 2, tw, text);
        else Text(F_BODY, TXT, x + S(44), y, tw, eh, text, 0);
        const int by = Flex() ? y + (eh - S(32)) / 2 : y + S(10);
        if (choose)
            Button(x + w - S(14) - bw, by, bw, S(32), label, 3, H_BROWSE_PATH, LPATH_GAME);
        else if (NvDlssOnlyMissing())
            Button(x + w - S(14) - bw, by, bw, S(32), label, 3, H_DLSS_DOWNLOAD, 0, 0, g_dlssBusy);
        else
            Button(x + w - S(14) - bw, by, bw, S(32), label, 3, H_GOTO_SET, LTAB_ADVANCED);
        y += eh + S(14);
    }

    /* 2b. An older game version: what does not fit it is left out, and we want to hear about it */
    if (g_pstat.ok && !running && !elsewhere && LaunchGameVersionOld(g_gameVer)) {
        const wchar_t *text = Tr(L"It should work as well as 01.006, and we are still testing that. If something is missing or it crashes, please click Report a problem.");
        int eh = Flex() ? S(42) + WrapH(F_SMALL, text, w - S(60)) : S(58); wchar_t vm[160];
        _snwprintf(vm, 160, Tr(L"Your game is version %.6s"), g_gameVer); vm[159] = 0;
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), y + S(8), w - S(60), S(22), vm, 0);
        if (Flex()) Para(F_SMALL, TXT2, x + S(44), y + S(32), w - S(60), text);
        else Text(F_SMALL, TXT2, x + S(44), y + S(30), w - S(60), S(20), text, 0);
        y += eh + S(14);
    }

    /* 2c. A game folder without its sce_sys files: PLAY still works, but players with such folders reported
       crashes at the start (GitHub #13, #36, #38) */
    if (g_pstat.ok && !running && !elsewhere && g_gameNoInfo) {
        const wchar_t *text = g_gameNoInfo == 1 ? Tr(L"The game should start without sce_sys\\param.json, too. If it crashes, copy the whole sce_sys folder from your game dump "
                                 L"next to eboot.bin.")
                               : Tr(L"The file sce_sys\\param.json is missing, and eboot.bin is not from a UFC 6 version we know. The game may crash at the "
                                 L"start. Please check that this is your UFC 6 folder.");
        int bw = FitW(Tr(L"Choose folder"), S(116), S(200)), tw = w - bw - S(74), eh = Flex() ? Max(S(76), S(44) + WrapH(F_SMALL, text, tw)) : S(76);
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), y + S(8), tw, S(22), g_gameNoInfo == 1 ? Tr(L"One game file is missing") : Tr(L"This may not be UFC 6"), 0);
        if (Flex()) Para(F_SMALL, TXT2, x + S(44), y + S(31), tw, text);
        else Text(F_SMALL, TXT2, x + S(44), y + S(31), tw, S(38), text, DT_WORDBREAK);
        Button(x + w - S(14) - bw, y + (eh - S(32)) / 2, bw, S(32), Tr(L"Choose folder"), 3, H_BROWSE_PATH, LPATH_GAME);
        y += eh + S(14);
    }

    /* 3. Launch result message (if any) */
    if (g_launchMsg[0]) {
        int mh = Flex() ? Max(S(42), WrapH(F_SMALL, g_launchMsg, w - S(56)) + S(18)) : S(42);
        unsigned mc = g_launchErr ? WARN : OK;
        Box(x, y, w, mh, S(8), Mix(SURF, mc, .10f), Mix(SURF, mc, .45f));
        Text(F_ICON, mc, x + S(14), y, S(20), mh, g_launchErr ? L"\xE7BA" : L"\xE73E", 0);
        if (Flex()) Para(F_SMALL, TXT, x + S(40), y + (mh - WrapH(F_SMALL, g_launchMsg, w - S(56))) / 2, w - S(56), g_launchMsg);
        else Text(F_SMALL, TXT, x + S(40), y, w - S(56), mh, g_launchMsg, 0);
        y += mh + S(14);
    }

    /* 3b. The last game ended with an error: offer the report */
    if (!running && !elsewhere && (g_sess.tryOff || (g_sess.exitKnown && (g_sess.exitCode || g_sess.selfExit)))) {
        wchar_t cm[360], advice[LADVICE], why[LWHY]; const wchar_t *adv = advice;
        CrashTwo(why, advice);                                           /* the cause, and which setting to turn off next: either can be empty */
        int eh = (why[0] ? S(72) : adv[0] ? S(36) : S(52)) + (adv[0] ? S(38) : 0);
        _snwprintf(cm, 360, Tr(L"Your last game crashed (code 0x%08lX). Please report it: on GitHub, or on the Dynasty Team Discord server."), g_sess.exitCode); cm[359] = 0;
        int bw = FitW(Tr(L"Report a problem"), S(136), S(220)), tw = w - bw - S(74);
        const wchar_t *what = why[0] ? why : cm;
        if (!why[0] && !g_sess.exitKnown) { what = adv; adv = L""; }      /* nobody saw it end: there is no code to name */
        const unsigned c1 = g_sess.tryOff && why[0] ? TXT : TXT2, c2 = g_sess.tryOff && why[0] ? TXT2 : TXT;      /* what to do is the brighter one */
        int wh = 0, ah = 0;
        if (Flex()) {   /* as high as its texts */
            wh = WrapH(F_SMALL, what, tw); ah = WrapH(F_SMALL, adv, tw);
            eh = Max(S(52), S(20) + (why[0] ? S(21) : 0) + wh + (adv[0] ? ah + S(6) : 0));
        }
        Box(x, y, w, eh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), y, S(22), eh, L"\xE7BA", 0);
        if (Flex()) {
            int ty = y + S(9);
            if (why[0]) { Text(F_NAME, TXT, x + S(44), ty - S(2), tw, S(20), Tr(L"Why your last game closed"), 0); ty += S(21); }
            else if (!adv[0]) ty = y + (eh - wh) / 2;
            ty += Para(F_SMALL, c1, x + S(44), ty, tw, what, DT_NOCLIP) + S(6);
            if (adv[0]) Para(F_SMALL, c2, x + S(44), ty, tw, adv);
        } else {
            int ay = y + S(30);
            if (why[0]) {                                                /* a cause we know: say what to do about it */
                Text(F_NAME, TXT, x + S(44), y + S(7), tw, S(20), Tr(L"Why your last game closed"), 0);
                Text(F_SMALL, c1, x + S(44), y + S(28), tw, S(38), why, DT_WORDBREAK | DT_NOCLIP);      /* (a letter can be painted a little wider than it is measured: the button is further away) */
                ay = y + S(68);
            } else if (adv[0])
                Text(F_SMALL, TXT2, x + S(44), y + S(8), tw, S(20), cm, 0);
            else if (what != cm)
                Para(F_SMALL, TXT, x + S(44), y + (eh - WrapH(F_SMALL, what, tw)) / 2, tw, what);
            else
                Text(F_BODY, TXT, x + S(44), y, tw, eh, cm, 0);
            if (adv[0]) Text(F_SMALL, c2, x + S(44), ay, tw, S(38), adv, DT_WORDBREAK);
        }
        Button(x + w - S(14) - bw, y + (eh - S(32)) / 2, bw, S(32), Tr(L"Report a problem"), 3, H_REPORT, 0);
        y += eh + S(14);
    }

    /* 4. Three overview cards: Last Session | Graphics Profile | Cheats Status */
    int gap = S(14), cw = (w - 2 * gap) / 3, ch = S(146);

    /* Card 1: Last Session */
    Box(x, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x + S(18), y + S(14), cw - S(36), S(20), Tr(L"LAST SESSION"), 0);
    const wchar_t *ts = g_sess.timestamp[0] ? g_sess.timestamp : Tr(L"No sessions yet");
    Text(F_NAME, TXT, x + S(18), y + S(40), cw - S(36), S(24), ts, 0);
    Text(F_SMALL, TXT2, x + S(18), y + S(66), cw - S(36), S(20),
         g_sess.logName[0] ? g_sess.logName : Tr(L"Logs save to _Logs\\<time>_play.log"), 0);
    if (g_sess.logFile[0]) {
        Button(x + S(18), y + ch - S(42), (cw - S(44)) / 2, S(28), Tr(L"Open log"), 1, H_LASTLOG, 0);
        Button(x + S(26) + (cw - S(44)) / 2, y + ch - S(42), (cw - S(44)) / 2, S(28), Tr(L"Logs folder"), 1, H_LOGS, 0);
    } else {
        Button(x + S(18), y + ch - S(42), cw - S(36), S(28), Tr(L"Open logs folder"), 1, H_LOGS, 0);
    }

    /* Card 2: Graphics Profile */
    int x2 = x + cw + gap;
    Box(x2, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x2 + S(18), y + S(14), cw - S(36), S(20), Tr(L"GRAPHICS PROFILE"), 0);
    int pre = LaunchDetectPreset(g_lv);
    wchar_t ptitle[160]; ptitle[159] = 0; _snwprintf(ptitle, 159, Tr(L"%s Preset"), Tr(LPRESET_NAME[pre]));
    Text(F_NAME, TXT, x2 + S(18), y + S(40), cw - S(36), S(24), ptitle, 0);
    wchar_t ginfo[240]; ginfo[239] = 0;
    _snwprintf(ginfo, 239, Tr(L"Shadows: %s  \x00B7  Crowd: %s"),
               Tr(LOPTS[LO_SHADOWQ].vals[g_lv[LO_SHADOWQ]]), Tr(LOPTS[LO_CROWD].vals[g_lv[LO_CROWD]]));
    if (Flex() && TextW(F_SMALL, ginfo) > cw - S(36)) Text(F_SMALL, TXT2, x2 + S(18), y + S(66), cw - S(36), S(34), ginfo, DT_WORDBREAK);   /* two lines */
    else Text(F_SMALL, TXT2, x2 + S(18), y + S(66), cw - S(36), S(20), ginfo, 0);
    Button(x2 + S(18), y + ch - S(42), cw - S(36), S(28), Tr(L"Graphics settings"), 1, H_GOTO_SET, LTAB_GRAPHICS);

    /* Card 3: Cheats & Memory */
    int x3 = x2 + cw + gap;
    Box(x3, y, cw, ch, S(10), SURF, LINE);
    Text(F_SECT, TXT3, x3 + S(18), y + S(14), cw - S(36), S(20), Tr(L"CHEATS"), 0);
    int on = 0, want = 0;
    for (int c = 0; c < NCHEATS; c++) { if (g_s.state[c] == ST_ON) on++; if (g_s.want[c]) want++; }
    wchar_t ctitle[160]; ctitle[159] = 0;
    if (g_s.game == G_CONNECTED) _snwprintf(ctitle, 159, Tr(L"%d of %d active"), on, NCHEATS);
    else _snwprintf(ctitle, 159, Tr(L"%d armed for launch"), want);
    Text(F_NAME, TXT, x3 + S(18), y + S(40), cw - S(36), S(24), ctitle, 0);
    wchar_t conn[160]; _snwprintf(conn, 160, g_gameVer[0] ? Tr(L"Connected to UFC 6 (%.6s)") : Tr(L"Connected to UFC 6"), g_gameVer); conn[159] = 0;
    const wchar_t *csub = g_s.game == G_CONNECTED ? conn
                        : g_s.game == G_DENIED ? Tr(L"Run as administrator to attach")
                        : Tr(L"Waiting for game process");
    Text(F_SMALL, g_s.game == G_CONNECTED ? OK : TXT2, x3 + S(18), y + S(66), cw - S(36), S(20), csub, 0);
    Button(x3 + S(18), y + ch - S(42), cw - S(36), S(28), Tr(L"Manage cheats"), 1, H_GOTO_CHEATS, 0);

    y += ch + S(16);

    /* 4b. Parsectagon online overlay (only when its files are installed beside the engine) */
    wchar_t ptgFile[MAX_PATH];
    _snwprintf(ptgFile, MAX_PATH, L"%s\\ufc6_menu_layer.json", g_cfg.runDir); ptgFile[MAX_PATH - 1] = 0;
    if (g_demo || GetFileAttributesW(ptgFile) != INVALID_FILE_ATTRIBUTES) {
        const wchar_t *about = g_lv[LO_ONLINE] ? Tr(L"Online mode is on: press F10 in game for lobbies. Overlay by thyaguster.")
                             : Tr(L"Casual, Ranked and Championship lobbies. Turn on Online mode in Settings > Game. Overlay by thyaguster.");
        const wchar_t *lab1 = Tr(L"Credits & source"), *lab2 = Tr(L"Online lobby");
        int oh = S(84), lg = S(56), bw = Max(FitW(lab1, S(132), S(180)), FitW(lab2, S(132), S(180)));
        int tx = x + S(16) + lg + S(14), tw = w - (tx - x) - 2 * bw - S(40);
        if (Flex()) oh = Max(oh, S(52) + WrapH(F_SMALL, about, tw));
        Box(x, y, w, oh, S(10), SURF, LINE);
        if (Image *logo = PtgLogo())
            g_g->DrawImage(logo, (REAL)(x + S(16)), (REAL)(y + (oh - lg) / 2), (REAL)lg, (REAL)lg);
        Text(F_NAME, TXT, tx, y + S(14), tw, S(24), Tr(L"Parsectagon Online"), 0);
        Text(F_SMALL, TXT2, tx, y + S(40), tw, oh - S(50), about, DT_WORDBREAK);
        Button(x + w - S(16) - bw, y + (oh - S(32)) / 2, bw, S(32), lab1, 1, H_PTG_SOURCE, 0);
        Button(x + w - S(24) - 2 * bw, y + (oh - S(32)) / 2, bw, S(32), lab2, 3, H_PTG_LOBBY, 0);
        y += oh + S(16);
    }

    /* 5. Quick settings shortcuts row */
    int qh = S(54);
    int qx = x + S(160), qbw = S(102), qgap = S(8);
    if (Flex()) {   /* each button as wide as its text, in as many rows as they need */
        qx = Max(qx, x + S(34) + TextW(F_NAME, Tr(L"Quick Settings")));
        int bx = qx, rows = 1;
        for (int t = 0; t < NLTABS; t++) {
            int bw = Max(S(78), TextW(F_SMALLB, Tr(LTAB_NAME[t])) + S(22));
            if (bx > qx && bx + bw > x + w - S(16)) { bx = qx; rows++; }
            bx += bw + qgap;
        }
        qh += (rows - 1) * S(38);
        Box(x, y, w, qh, S(10), SURF, LINE);
        Text(F_NAME, TXT, x + S(18), y, qx - x - S(24), qh, Tr(L"Quick Settings"), 0);
        bx = qx; int by = y + S(12);
        for (int t = 0; t < NLTABS; t++) {
            int bw = Max(S(78), TextW(F_SMALLB, Tr(LTAB_NAME[t])) + S(22));
            if (bx > qx && bx + bw > x + w - S(16)) { bx = qx; by += S(38); }
            Button(bx, by, bw, S(30), Tr(LTAB_NAME[t]), 1, H_GOTO_SET, t);
            bx += bw + qgap;
        }
    } else {
        Box(x, y, w, qh, S(10), SURF, LINE);
        Text(F_NAME, TXT, x + S(18), y, S(180), qh, Tr(L"Quick Settings"), 0);
        for (int t = 0; t < NLTABS && qx + qbw <= x + w - S(16); t++) {
            Button(qx, y + S(12), qbw, S(30), LTAB_NAME[t], 1, H_GOTO_SET, t);
            qx += qbw + qgap;
        }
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
    if (optIdx == LO_WINSIZE && !g_lv[LO_WINDOW]) { locked = 1; lockNote = Tr(L"Active only in Windowed mode."); }
    if (optIdx == LO_RES && g_lv[LO_PRO]) {
        locked = 1;
        lockNote = LaunchBaseUpscale(g_lv) ? Tr(L"Set by Upscaler quality.") : Tr(L"Set by Upscaler quality (PS5 Pro).");
    }
    if (optIdx == LO_DLSS && !g_lv[LO_PRO]) { locked = 1; lockNote = g_lv[LO_BASEUP] ? Tr(L"Choose DLSS or FSR above first.") : Tr(L"Turn on PS5 Pro above to choose upscaler quality."); }
    if (optIdx == LO_FSRVER && g_lv[LO_PRO] != 2) { locked = 1; lockNote = g_lv[LO_BASEUP] ? Tr(L"Only for FSR.") : Tr(L"Only for PS5 Pro + FSR."); }
    if (optIdx == LO_FG && !g_lv[LO_PRO]) { locked = 1; lockNote = g_lv[LO_BASEUP] ? Tr(L"Choose DLSS or FSR above first.") : Tr(L"Turn on PS5 Pro above to use frame generation."); }
    if (optIdx == LO_LOWLAT && g_lv[LO_PRO] && g_lv[LO_FG] == 2) { locked = 1; lockNote = Tr(L"NVIDIA frame generation already uses Reflex."); }
    if (optIdx == LO_BASEUP && !g_lv[LO_PRO]) { locked = 1; lockNote = Tr(L"Choose DLSS or FSR above first."); }
    if (optIdx == LO_PLAYER1 && !LaunchTwoPlayers(g_lv)) { locked = 1; lockNote = Tr(L"Only for two players. Turn on Two players above first."); }
    const wchar_t *note = Tr(o->note);
    if (optIdx == LO_BASEUP && g_lv[LO_BASEUP] && g_sess.upMode == LUP_KEPT)
        note = Tr(L"Your last start kept PS5 Pro mode: that copy of the game does not take this.");
    if (optIdx == LO_FG && LaunchBaseUpscale(g_lv)) note = Tr(L"Doubles shown frames (60 to 120). Needs DLSS or FSR and a 120 Hz+ screen.");
    if (optIdx == LO_TWO_PLAYERS && g_lv[LO_ONLINE])
        note = LaunchTwoPlayers(g_lv) ? Tr(L"For Online mode: your guest is player 2. To swap: Esc in the game, Swap players. Or: both controllers off, wait 15 seconds, player 1's on first.") : Tr(L"Off: in Online mode your guest's controller does nothing.");
    if (optIdx == LO_TWO_PLAYERS && g_lv[LO_PLAYER1] && LaunchTwoPlayers(g_lv)) note = Tr(L"Player 1 has the keyboard. The first controller is player 2.");   /* no row to swap in the game's menu then */
    if (locked && lockNote) note = lockNote;
    const wchar_t *name = Tr(o->name), *onOff[2] = { Tr(L"Off"), Tr(L"On") };

    /* What a picker offers, and how wide it is */
    const wchar_t *items[11]; static wchar_t resLab[11][16];
    int nitem = o->kind == LK_SEG ? o->nvals : 0, segw = 0;
    for (int i = 0; i < nitem && i < 11; i++) {
        if (optIdx == LO_RES) { LaunchResLabel(i, g_lv[LO_OUTPUT], resLab[i], 16); items[i] = resLab[i]; }   /* the 3D height of each step at the chosen output */
        else items[i] = Tr(optIdx == LO_PRO ? LaunchUpscalerName(g_lv, i) : o->vals[i]);
    }
    if (nitem) segw = nitem > 9 ? S(50) : nitem > 5 ? S(56) : nitem == 5 ? S(64) : nitem == 4 ? S(72) : nitem == 3 ? S(82) : S(98);
    int proW[3] = { S(64), S(126), S(112) };                             /* Off | PS5 Pro + DLSS | PS5 Pro + FSR */
    const int onW = Flex() ? Max(S(38), Max(TextW(F_SMALLB, onOff[0]), TextW(F_SMALLB, onOff[1])) + S(4)) : S(38);

    /* English: one line for the name and its badges, one for the help text, the control on the right.
       A longer language: name, badges and help text take the lines they need beside the control, or above it when the
       control leaves too little room. */
    int nvfg = optIdx == LO_FG && g_lv[LO_FG] == 2 && !locked;
    const int h0 = S(o->kind == LK_COLOR ? 92 : 70), tx = x + S(16), ty = y + S(12);
    int h = h0, tw = w - S(340), cy0 = y, nameH = S(22), badgeRow = 0, noteH = S(20);
    const wchar_t *bad1 = o->sure ? NULL : Tr(L"Experimental"), *bad2 = o->impact && o->impact[0] ? Tr(o->impact) : NULL;
    if (Flex()) {
        if (nitem) segw = SegW(items, nitem, segw, w - S(32));
        if (optIdx == LO_PRO) for (int i = 0; i < 3; i++) proW[i] = Max(proW[i], TextW(F_SMALLB, items[i]) + S(16));
        const int ctl = o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV ? S(48) + onW : optIdx == LO_PRO ? proW[0] + proW[1] + proW[2] + S(4)
                      : nitem ? nitem * segw + S(4) : o->kind == LK_SLIDER ? S(268) : o->kind == LK_LANG ? S(210) : o->kind == LK_GPU ? S(240)
                      : 8 * S(22) + 7 * S(6) + S(10) + FitW(Tr(L"Custom..."), S(84), S(140));
        const int stacked = w - S(32) - ctl - S(16) < S(220);
        tw = stacked ? w - S(32) : w - S(32) - ctl - S(16);
        nameH = Max(S(22), WrapH(F_NAME, name, tw) + S(3));
        int nw = WrapW(F_NAME, name, tw), bw = (bad1 ? TextW(F_SMALLB, bad1) + S(20) : 0) + (bad2 ? TextW(F_SMALLB, bad2) + S(14) : 0);
        badgeRow = bw && (nw + S(10) + bw > tw || nameH > S(24));
        noteH = WrapH(F_BODY, note, tw);
        const int text = S(12) + nameH + (badgeRow ? S(24) : 0) + S(3) + noteH + S(13);
        h = stacked ? text + S(o->kind == LK_COLOR ? 62 : 42) : Max(h0, text);
        cy0 = stacked ? y + text - S(20) : y + (h - h0) / 2;
        if (stacked && o->kind == LK_COLOR) cy0 += S(4);
    }
    const int rowH = h;                                                  /* below it: what only NVIDIA frame generation has */
    wchar_t miss[160], line[400], busy[96]; int unl = 0, nmiss = 0;
    const wchar_t *unlText = NULL, *nvLab[3] = { NULL, NULL, NULL }; int nvW[3] = { S(170), S(170), S(170) };
    if (nvfg) {
        /* NVIDIA DLSS frame generation: NVIDIA's Streamline files go in the dlss folder (players get them
           from NVIDIA); RTX 20/30 also need MFG Unlocker by dashdogy. Neither ships with this release. */
        nmiss = LaunchNvFgStatus(&g_cfg, miss, 160, &unl);
        if (nmiss == 6) lstrcpynW(line, Tr(L"NVIDIA's frame generation files are not in the dlss folder yet. Download gets them from NVIDIA (about 280 MB)."), 400);
        else if (nmiss) _snwprintf(line, 400, Tr(L"Missing in the dlss folder: %s. Download gets them from NVIDIA (about 280 MB)."), miss);
        else lstrcpynW(line, Tr(L"NVIDIA frame generation files found in the dlss folder."), 400);
        line[399] = 0;
        unlText = unl ? Tr(L"MFG Unlocker found: RTX 20/30 path on (experimental; turn on Hardware-accelerated GPU scheduling).")
                      : Tr(L"RTX 40/50 need nothing more. RTX 20/30 (experimental): add MFGUnlocker.dll to the dlss folder.");
        /* missing: the launcher fetches and unpacks NVIDIA's package itself; there: NVIDIA's page, as before */
        nvLab[0] = nmiss && !g_demo ? (g_dlssBusy ? NvBusyText(busy, 96) : Tr(L"Download (NVIDIA)")) : Tr(L"Streamline (NVIDIA's page)");
        nvLab[1] = Tr(L"Get MFG Unlocker"); nvLab[2] = Tr(L"Open dlss folder");
        for (int i = 0; i < 3; i++) nvW[i] = FitW(nvLab[i], S(170), (w - S(52)) / 3);
        h = rowH + (Flex() ? WrapH(F_SMALL, line, w - S(32)) + WrapH(F_SMALL, unlText, w - S(32)) + S(56) : S(96));
    }
    int isRowToggle = (o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV) && !locked;
    int over = isRowToggle && Over(H_LTOG, optIdx, 0);
    Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);

    /* Title + Experimental badge + Impact hint */
    int nw;
    if (Flex()) { nw = WrapW(F_NAME, name, tw); Para(F_NAME, locked ? TXT3 : TXT, tx, ty + S(2), tw, name); }
    else nw = Text(F_NAME, locked ? TXT3 : TXT, tx, ty, tw, S(22), name, 0);
    int bx = badgeRow ? tx : tx + nw + S(10), by = badgeRow ? ty + nameH : ty;
    if (bad1) bx += BadgeL(bx, by + S(2), bad1, WARN, tx + tw - bx) + S(6);
    if (bad2) {
        unsigned ic = wcsstr(o->impact, L"Very High") ? ERRC : wcsstr(o->impact, L"High") ? WARN : INFO;
        BadgeL(bx, by + S(2), bad2, ic, tx + tw - bx);
    }
    if (Flex()) Para(F_BODY, locked ? TXT3 : TXT2, tx, ty + nameH + (badgeRow ? S(24) : 0) + S(3), tw, note);
    else Text(F_BODY, locked ? TXT3 : TXT2, tx, y + S(37), tw, S(20), note, 0);

    /* Right-side control */
    int xr = x + w - S(16);
    if (o->kind == LK_TOGGLE || o->kind == LK_TOGGLE_INV) {
        int dispOn = optIdx == LO_TWO_PLAYERS ? LaunchTwoPlayers(g_lv) : (o->kind == LK_TOGGLE_INV) ? !g_lv[optIdx] : g_lv[optIdx];
        Toggle(xr - S(42), cy0 + S(24), (float)dispOn, locked);
        Text(F_SMALLB, dispOn ? OK : TXT3, xr - S(48) - onW, cy0 + S(24), onW, S(22), onOff[dispOn ? 1 : 0], DT_RIGHT);
        if (!locked) AddHot(x, y, w, h, H_LTOG, optIdx, 0);
    } else if (optIdx == LO_PRO) {
        /* Special: Off | PS5 Pro + DLSS | PS5 Pro + FSR */
        int totalW = proW[0] + proW[1] + proW[2] + S(4);
        int sx0 = xr - totalW, sy = cy0 + S(20), sh = S(30);
        Control own(sx0, sy, totalW, sh);
        Box(sx0, sy, totalW, sh, S(7), BG0, LINE);
        const int *ws = proW;
        int cx = sx0 + S(2);
        for (int i = 0; i < 3; i++) {
            int dis = 0;
            int sel = (!dis && g_lv[LO_PRO] == i);
            if (sel) FillRR((float)cx, (float)(sy + S(2)), (float)ws[i], (float)(sh - S(4)), (float)S(5), SURF3);
            else if (!dis && Over(H_LSEG, LO_PRO, i)) FillRR((float)cx, (float)(sy + S(2)), (float)ws[i], (float)(sh - S(4)), (float)S(5), SURF2);
            Text(sel ? F_SMALLB : F_SMALL, dis ? TXT3 : (sel ? TXT : TXT2), cx, sy, ws[i], sh, items[i], DT_CENTER);
            if (!dis) AddHot(cx, sy, ws[i], sh, H_LSEG, LO_PRO, i);
            cx += ws[i];
        }
    } else if (o->kind == LK_SEG) {
        int cw = nitem * segw + S(4);
        Segmented(xr - cw, cy0 + S(20), items, nitem, g_lv[optIdx], segw, H_LSEG, optIdx, locked);
    } else if (o->kind == LK_SLIDER) {
        int val = g_lv[optIdx];
        int sw = S(200), sx = xr - S(58) - sw, cy = cy0 + S(35), th = S(5);
        Control own(sx - S(8), cy0 + S(24), sw + S(66), S(22));
        float frac = (float)(val - o->minVal) / (float)(o->maxVal - o->minVal);
        float fx = sx + sw * frac;
        FillRR((float)sx, cy - th / 2.f, (float)sw, (float)th, th / 2.f, SURF3);
        FillRR((float)sx, cy - th / 2.f, fx - sx, (float)th, th / 2.f, ACC);
        Dot(fx, (float)cy, (float)S(8), BG0);
        Dot(fx, (float)cy, (float)S(6), WHITE);
        AddHot(sx - S(10), cy0 + S(16), sw + S(20), S(38), H_LSLIDER, optIdx, sx);
        /* store width via a global when drawing (all sliders share S(200)) */
        wchar_t vb[16]; _snwprintf(vb, 16, L"%d%%", val);
        Text(F_NUM, TXT, xr - S(50), cy0 + S(22), S(50), S(26), vb, DT_RIGHT);
    } else if (o->kind == LK_LANG) {
        int bw = S(210), bx0 = xr - bw, by0 = cy0 + S(20);
        Control own(bx0, by0, bw, S(30));
        int overB = Over(H_LANG_MENU, 0, 0);
        Box(bx0, by0, bw, S(30), S(7), overB ? SURF3 : SURF2, overB ? LINE2 : LINE);
        int idx = g_lv[LO_LANG]; if (idx < 0 || idx > 29) idx = 18;
        Text(F_SMALLB, TXT, bx0 + S(12), by0, bw - S(34), S(30), Tr(LLANG_NAME[idx]), 0);
        Text(F_ICON, TXT2, bx0 + bw - S(24), by0, S(18), S(30), L"\xE70D", DT_CENTER);
        AddHot(bx0, by0, bw, S(30), H_LANG_MENU, 0, 0);
    } else if (o->kind == LK_GPU) {
        int bw = S(240), bx0 = xr - bw, by0 = cy0 + S(20);
        Control own(bx0, by0, bw, S(30));
        int overB = Over(H_GPU_MENU, 0, 0);
        Box(bx0, by0, bw, S(30), S(7), overB ? SURF3 : SURF2, overB ? LINE2 : LINE);
        wchar_t gl[140];
        if (g_lv[LO_GPU] == 0) lstrcpynW(gl, Tr(L"Auto (default)"), 140);
        else if (g_lv[LO_GPU] - 1 < g_gpus.count) _snwprintf(gl, 140, L"%d: %s", g_lv[LO_GPU] - 1, g_gpus.names[g_lv[LO_GPU] - 1]);
        else _snwprintf(gl, 140, L"GPU %d", g_lv[LO_GPU] - 1);
        gl[139] = 0;
        Text(F_SMALLB, TXT, bx0 + S(12), by0, bw - S(34), S(30), gl, 0);
        Text(F_ICON, TXT2, bx0 + bw - S(24), by0, S(18), S(30), L"\xE70D", DT_CENTER);
        AddHot(bx0, by0, bw, S(30), H_GPU_MENU, 0, 0);
    } else if (o->kind == LK_COLOR) {
        int swSz = S(22), gap = S(6), customW = FitW(Tr(L"Custom..."), S(84), S(140));
        int totalW = 8 * swSz + 7 * gap + S(10) + customW;
        int cx = xr - totalW, cy = cy0 + S(52);
        if (Flex() && w - S(32) - totalW - S(16) < S(220)) cx = x + w - S(16) - totalW;
        unsigned cur = (unsigned)g_lv[LO_CTRL_COLOR];
        int isSet = (cur & 0x01000000u) != 0;
        wchar_t clab[64];
        if (isSet) _snwprintf(clab, 32, L"#%06X", cur & 0xFFFFFFu);
        else lstrcpynW(clab, Tr(L"Default"), 64);
        Text(F_SMALLB, isSet ? TXT : TXT2, xr - S(120), cy0 + S(16), S(120), S(20), clab, DT_RIGHT);
        for (int i = 0; i < 8; i++) {
            int sel = (i == 0 && !isSet) || (i > 0 && isSet && (cur & 0xFFFFFFu) == COLOR_SWATCHES[i]);
            unsigned col = i == 0 ? SURF2 : COLOR_SWATCHES[i];
            Box(cx, cy, swSz, swSz, S(11), col, sel ? WHITE : (Over(H_COLOR_SWATCH, i, 0) ? TXT2 : LINE2));
            if (i == 0) Text(F_SMALL, TXT2, cx, cy, swSz, swSz, L"\x2205", DT_CENTER);
            AddHot(cx, cy, swSz, swSz, H_COLOR_SWATCH, i, 0);
            cx += swSz + gap;
        }
        Button(cx + S(4), cy - S(3), customW, S(28), Tr(L"Custom..."), 1, H_COLOR_PICK, 0);
    }
    if (nvfg) {
        int by = y + rowH + S(48), l1 = 0;
        if (Flex()) {
            l1 = Para(F_SMALL, nmiss ? WARN : OK, tx, y + rowH - S(6), w - S(32), line) + S(4);
            by = y + rowH + S(6) + l1 + Para(F_SMALL, unl ? OK : TXT2, tx, y + rowH - S(6) + l1, w - S(32), unlText);
        } else {
            Text(F_SMALL, nmiss ? WARN : OK, tx, y + S(64), w - S(32), S(20), line, 0);
            Text(F_SMALL, unl ? OK : TXT2, tx, y + S(86), w - S(32), S(20), unlText, 0);
        }
        const int nx1 = tx + nvW[0] + S(10), nx2 = nx1 + nvW[1] + S(10);
        if (nmiss && !g_demo) Button(tx, by, nvW[0], S(32), nvLab[0], 3, H_NVFG_GET, 0, 0, g_dlssBusy);
        else Button(tx, by, nvW[0], S(32), nvLab[0], 1, H_NVFG_SL, 0);
        Button(nx1, by, nvW[1], S(32), nvLab[1], 1, H_NVFG_UNLOCK, 0);
        Button(nx2, by, nvW[2], S(32), nvLab[2], 1, H_NVFG_DIR, 0);
    }
    y += h + S(8);
}

/* The launcher's own language: first row of the first tab, with a globe, so that a player who cannot read the present
   one finds it. Not one of LOPTS: it is no setting of the game, "Restore defaults" leaves it alone and reports do not list it. */
static void LangRow(int x, int &y, int w)
{
    const wchar_t *name = Tr(L"Launcher language"), *note = Tr(L"Only this window. The game's own language is on the Game tab.");
    const int tw = w - S(300), noteH = Flex() ? WrapH(F_BODY, note, tw) : S(20), h = Flex() ? Max(S(70), S(12) + S(25) + noteH + S(13)) : S(70);
    Box(x, y, w, h, S(8), SURF, LINE);
    Text(F_ICON, ACC_HI, x + S(16), y + S(12), S(22), S(22), L"\xE774", 0);
    int nw = Text(F_NAME, TXT, x + S(42), y + S(12), tw - S(26), S(22), name, 0);
    if (Flex() && nw + S(96) < tw) Text(F_SMALL, TXT3, x + S(42) + nw + S(10), y + S(13), S(60), S(22), L"Language", 0);
    if (Flex()) Para(F_BODY, TXT2, x + S(16), y + S(37), tw, note);
    else Text(F_BODY, TXT2, x + S(16), y + S(37), tw, S(20), note, 0);
    int bw = S(210), bx = x + w - S(16) - bw, by = y + (h - S(30)) / 2, over = Over(H_UILANG_MENU, 0, 0);
    Control own(bx, by, bw, S(30));
    Box(bx, by, bw, S(30), S(7), over ? SURF3 : SURF2, over ? LINE2 : LINE);
    Text(F_SMALLB, TXT, bx + S(12), by, bw - S(34), S(30), UiLangName(UiLangGet()), 0);
    Text(F_ICON, TXT2, bx + bw - S(24), by, S(18), S(30), L"\xE70D", DT_CENTER);
    AddHot(bx, by, bw, S(30), H_UILANG_MENU, 0, 0);
    y += h + S(8);
}

/* Room for the word beside a switch: "Desactivado" is longer than "Off". */
static int OnOffW(void) { return Flex() ? Max(S(38), Max(TextW(F_SMALLB, Tr(L"Off")), TextW(F_SMALLB, Tr(L"On"))) + S(4)) : S(38); }

/* Test versions with a form (brand.h): whether reports are sent, how the last one went, and its copy. Not one of LOPTS: "Restore
   defaults" leaves it alone and reports do not list it. */
static void AutoReportRow(int x, int &y, int w)
{
    wchar_t when[40], state[200] = L"";
    const int on = LaunchAutoReportOn(), sent = LaunchAutoReportState(when, 40), copy = LaunchAutoReportCopy(&g_cfg, 0);
    const wchar_t *name = Tr(L"Send reports by itself"), *open = Tr(L"Open the last report");
    const wchar_t *note = on ? Tr(L"After a game, this test version sends us a report, at most five a day. It takes out your names and folder paths first. If you switch this off, this test version does not start the game any more.")
                             : Tr(L"Off: this test version does not start the game. Switching it on shows what is sent, and asks you again. The release version starts the game without reports.");
    if (sent == 1) _snwprintf(state, 200, Tr(L"Last report: sent %s"), when);
    else if (!sent) _snwprintf(state, 200, Tr(L"Last report: could not be sent (%s)"), when);
    state[199] = 0;
    const int onW = OnOffW(), bw = FitW(open, S(150), S(240)), tw = w - S(32) - bw - S(74) - onW, noteH = WrapH(F_BODY, note, tw), nameH = Flex() ? Max(S(22), WrapH(F_NAME, name, tw) + S(3)) : S(22);
    const int h = S(12) + nameH + S(3) + noteH + (state[0] ? S(24) : 0) + S(13), over = Over(H_AUTOREP, 0, 0), xr = x + w - S(16);
    Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);
    if (Flex()) Para(F_NAME, TXT, x + S(16), y + S(14), tw, name); else Text(F_NAME, TXT, x + S(16), y + S(12), tw, S(22), name, 0);
    Para(F_BODY, TXT2, x + S(16), y + S(15) + nameH, tw, note);
    if (state[0]) Text(F_SMALL, TXT3, x + S(16), y + S(19) + nameH + noteH, tw, S(20), state, 0);
    Toggle(xr - S(42), y + (h - S(22)) / 2, (float)on, 0);
    Text(F_SMALLB, on ? OK : TXT3, xr - S(48) - onW, y + (h - S(22)) / 2, onW, S(22), on ? Tr(L"On") : Tr(L"Off"), DT_RIGHT);
    AddHot(x, y, w, h, H_AUTOREP, 0, 0);
    Button(xr - S(58) - onW - bw, y + (h - S(30)) / 2, bw, S(30), open, 1, H_AUTOREP_OPEN, 0, 0, !copy);
    y += h + S(8);
}

/* Under it: whether this version may switch a speed-up in testing on in some games (tries.inc). Without the reports nobody would learn from
   it, so then it is off and grey. */
static void TryRow(int x, int &y, int w)
{
    const int there = LaunchAutoReportOn(), on = there && LaunchTriesOn();
    const wchar_t *name = Tr(L"Try speed-ups by itself");
    const wchar_t *note = there ? Tr(L"In some games, this test version switches on a speed-up that we are still testing, and the report says which one. Games with it can stutter or run slower. If the launcher takes it for the cause of a bad end, or you say that the picture was wrong, that speed-up stays off on this PC at least until the next version.")
                                : Tr(L"Only while the launcher sends reports by itself: without them nobody sees what a speed-up does.");
    const int onW = OnOffW(), tw = w - S(32) - S(74) - onW, noteH = WrapH(F_BODY, note, tw), nameH = Flex() ? Max(S(22), WrapH(F_NAME, name, tw) + S(3)) : S(22);
    const int h = S(12) + nameH + S(3) + noteH + S(13), over = there && Over(H_TRIES, 0, 0), xr = x + w - S(16);
    Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);
    if (Flex()) Para(F_NAME, there ? TXT : TXT3, x + S(16), y + S(14), tw, name); else Text(F_NAME, there ? TXT : TXT3, x + S(16), y + S(12), tw, S(22), name, 0);
    Para(F_BODY, there ? TXT2 : TXT3, x + S(16), y + S(15) + nameH, tw, note);
    Toggle(xr - S(42), y + (h - S(22)) / 2, (float)on, !there);
    Text(F_SMALLB, on ? OK : TXT3, xr - S(48) - onW, y + (h - S(22)) / 2, onW, S(22), on ? Tr(L"On") : Tr(L"Off"), DT_RIGHT);
    if (there) AddHot(x, y, w, h, H_TRIES, 0, 0);
    y += h + S(8);
}

/* The question itself: a card over the dimmed page. The same explanation from everywhere; only its first lines say why it is there. */
static const wchar_t *AskText(void)
{
    static wchar_t text[8192];
    const wchar_t *why = g_ask == ASK_PLAY ? Tr(L"The game was not started: this test version starts it only when it may send us a report after a game, at most five a day. Test versions are there to find faults before a release, and that only works when our testers' reports reach us.")
                                           : Tr(L"This is a test version. Test versions are there to find faults before a release, and that only works when our testers' reports reach us. So this one sends us a report by itself after a game, at most five a day. May it?");
    const wchar_t *what = Tr(
              L"What is sent, as text:\n"
              L"  - the parts of your PC: CPU, graphics card and driver, memory, Windows version, screen\n"
              L"  - the launcher's version, language and settings, and the cheats that are on\n"
              L"  - the game's version, how long it ran and how it ended\n"
              L"  - the start and the end of the game's log, its speed measurements, and, if the game or a part of it got stuck, the lines that say where "
              L"(with names of program files and functions)\n"
              L"  - a random number, so that we can tell which reports come from the same launcher, and how many reports were left out\n\n"
              L"Before that, the launcher takes out your Windows user name, your PC's name, your player name and all folder paths. "
              L"Nothing else from your PC is sent: no saves, no pictures, no other files.\n\n"
              L"The reports go to a Google form that belongs to this project, and the project's developers read them. As with any website, Google's servers see the internet address of your PC. "
              L"We do not get it. Google also stores the time of each report.\n\n"
              L"If the launcher was closed when the game ended, the report goes out at the launcher's next start. If a report cannot get through, you can play all the same.\n\n"
              L"In some games this test version also switches on a speed-up that is still being tested; the report says which one, in how many games so far, and whether it was switched off again and why. "
              L"You can switch that off on its own under Settings > Advanced.\n\n"
              L"You can change your answer at any time under Settings > Advanced. There you can also read the last report that was sent.\n\n"
              L"If you would rather not send reports, that is fine. Please use the release version instead: this test version does not start the game without them. "
              L"The release version is at github.com/Womack1127/KytyPS5-UFC6/releases/latest");
    _snwprintf(text, 8192, L"%s\n\n%s", why, what); text[8191] = 0;
    return text;
}
/* Its buttons, from left to right, and what they answer. */
static int AskButtons(const wchar_t *label[3], int answer[3])
{
    answer[0] = ANS_YES; label[0] = g_ask == ASK_PLAY ? Tr(L"Turn reports on and play") : Tr(L"Yes, send reports");
    if (g_ask == ASK_START) { answer[1] = ANS_NO; label[1] = Tr(L"No, open the release page"); return 2; }
    answer[1] = ANS_PAGE; label[1] = Tr(L"Open the release page");
    answer[2] = ANS_CLOSE; label[2] = Tr(L"Close");
    return 3;
}
static int g_askH; static int AskHeight(void) { return g_askH; }
static void AskCard(int W, int H)
{
    const wchar_t *head = Tr(L"This test version needs your reports"), *text = AskText(), *label[3]; int answer[3];
    const int nb = AskButtons(label, answer), most = H - S(16) - (S(20) + S(34) + S(18) + S(36) + S(20));
    int cw = Min(S(760), W - S(32)), tw = cw - S(56), th = WrapH(F_BODY, text, tw), bw = S(nb == 2 ? 200 : 160);
    if (th > most) { cw = Min(S(900), W - S(32)); tw = cw - S(56); th = WrapH(F_BODY, text, tw); }      /* a low window: wider first, */
    HFONT f = F_BODY;                                                    /* then smaller letters, never a cut text */
    for (int step = 1; step <= 3 && th > most; step++) { HFONT less = Smaller(F_BODY, step); if (!less) break; f = less; th = WrapH(f, text, tw); }
    for (int i = 0; i < nb; i++) bw = Max(bw, TextW(F_SMALLB, label[i]) + S(28));
    bw = Min(bw, (tw - (nb - 1) * S(12)) / nb);
    const int ch = S(20) + S(34) + th + S(18) + S(36) + S(20), x = (W - cw) / 2, y = Max(S(4), (H - ch) / 2), by = y + ch - S(56);
    Control own(x, y, cw, ch);
    FillRR(0, 0, (float)W, (float)H, 0, BG0, 205);
    Box(x, y, cw, ch, S(12), SURF, LINE2);
    Text(F_TITLE, TXT, x + S(28), y + S(18), tw, S(30), head, 0);
    Text(f, TXT, x + S(28), y + S(54), tw, th + S(1), text, DT_WORDBREAK);
    for (int i = 0; i < nb; i++) {                                       /* the same look and size for all */
        const int bx = x + S(28) + i * (bw + S(12));
        if (g_askKey == i) FillRR((float)(bx - S(3)), (float)(by - S(3)), (float)(bw + S(6)), (float)S(42), (float)S(9), ACC_HI);
        Button(bx, by, bw, S(36), label[i], 1, H_ASK, answer[i]);
    }
    g_askH = ch;
}

static void PageSettings(int x, int y0, int w)
{
    /* Sticky tab bar at top of viewport */
    int barH = S(46);
    int tabPad = S(24), tabGap = S(4), rb2 = S(86), rb1 = S(106), tabRows = 1;
    if (Flex()) {   /* a longer language: less air between the tabs, then the two buttons go to a line of their own */
        int sum = 0;
        rb2 = FitW(Tr(L"Restore all"), rb2, S(200)); rb1 = FitW(Tr(L"Restore tab"), rb1, S(200));
        for (int t = 0; t < NLTABS; t++) sum += TextW(F_NAME, Tr(LTAB_NAME[t])) + tabGap;
        sum += g_pstat.ok ? 0 : S(12);
        if (sum + NLTABS * tabPad + rb1 + rb2 + S(12) > w) tabPad = S(14);
        if (sum + NLTABS * tabPad + rb1 + rb2 + S(12) > w) { tabRows = 2; barH += S(36); tabPad = S(24); }
        if (sum + NLTABS * tabPad > w) tabPad = S(10);
        if (sum + NLTABS * tabPad > w) { tabPad = S(6); tabGap = S(1); }
    }
    int ly = y0 + barH - g_scroll;
    int firstRow = g_nhot;

    /* ---- Tab-specific content ---- */
    if (g_setTab == LTAB_GRAPHICS) {
        /* Graphics Preset strip */
        const wchar_t *pre[NLPRESETS], *about = Tr(L"Quality options in one click."), *autoLab = Tr(L"Auto for my PC...");
        for (int i = 0; i < NLPRESETS; i++) pre[i] = Tr(LPRESET_NAME[i]);
        int ph = S(78), ab = FitW(autoLab, S(148), S(220)), segw = SegW(pre, NLPRESETS, S(74), w - S(44) - ab), cw = NLPRESETS * segw + S(4), cy = ly + S(24);
        if (Flex() && w - S(32) - cw - ab - S(28) < Max(TextW(F_NAME, Tr(L"Graphics preset")), S(160))) {   /* no room beside: below */
            int ah = WrapH(F_BODY, about, w - S(32));
            ph = S(94) + ah; cy = ly + S(50) + ah;
            Box(x, ly, w, ph, S(10), SURF, LINE);
            Text(F_NAME, TXT, x + S(16), ly + S(12), w - S(32), S(22), Tr(L"Graphics preset"), 0);
            Para(F_BODY, TXT2, x + S(16), ly + S(38), w - S(32), about);
        } else {
            Box(x, ly, w, ph, S(10), SURF, LINE);
            Text(F_NAME, TXT, x + S(16), ly + S(12), S(220), S(22), Tr(L"Graphics preset"), 0);
            if (Flex()) Text(F_BODY, TXT2, x + S(16), ly + S(36), w - S(32) - cw - ab - S(28), S(36), about, DT_WORDBREAK);
            else Text(F_BODY, TXT2, x + S(16), ly + S(38), w - S(600), S(20), about, 0);
        }
        int curPre = LaunchDetectPreset(g_lv);
        Segmented(x + w - S(16) - cw, cy, pre, NLPRESETS, curPre, segw, H_PRESET, 0);
        Button(x + w - S(16) - cw - S(12) - ab, cy, ab, S(32), autoLab, 1, H_AUTO, 0);
        ly += ph + S(12);
    }

    if (g_setTab == LTAB_DISPLAY) LangRow(x, ly, w);

    if (g_setTab == LTAB_GAME) {
        /* Player name text box card */
        const wchar_t *about = Tr(L"Your name in the game has 16 places. A to Z, digits and spaces take 1, most other letters 2, Korean, Japanese and Chinese letters 3, emoji 4.");
        int nh = Max(S(70), S(50) + WrapH(F_BODY, about, w - S(300)));
        Box(x, ly, w, nh, S(8), SURF, g_editName ? ACC : LINE);
        Text(F_NAME, TXT, x + S(16), ly + S(12), S(220), S(22), Tr(L"Player name"), 0);
        Para(F_BODY, TXT2, x + S(16), ly + S(37), w - S(300), about);
        int ibw = S(210), ibx = x + w - S(16) - ibw, iby = ly + (nh - S(30)) / 2;
        const wchar_t *name = g_editName ? g_nameBuf : g_cfg.userName;
        if (g_editName || LaunchNameBytes(name) >= LNAMEMAX) {           /* the free strip between the text and the box, where other rows have their On and Off */
            wchar_t count[16]; LaunchNameCount(name, count, 16);
            Text(F_SMALLB, g_editName && g_nameNo ? WARN : TXT2, ibx - S(58), iby, S(50), S(30), count, DT_RIGHT);
        }
        Control own(ibx, iby, ibw, S(30));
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
        Text(F_SECT, TXT3, x, ly, S(240), S(26), Tr(L"INSTALLATION PATHS"), 0);
        int adw = FitW(Tr(L"Auto-detect defaults"), S(156), S(280));
        Button(x + w - adw, ly - S(2), adw, S(26), Tr(L"Auto-detect defaults"), 1, H_DETECT_PATHS, 0);
        ly += S(32);

        static const wchar_t *PLAB[4] = {   /*tr*/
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
            /* No nvngx_dlss.dll: offer NVIDIA's own copy (github.com/NVIDIA/DLSS) into a dlss folder beside the launcher. */
            int dlBtn = i == LPATH_DLSS && st == 0 && g_lv[LO_PRO] == 1 && !g_demo;
            int zarBtn = i == LPATH_GAME;   /* the game as one packed .zar file instead of a folder (experimental) */
            wchar_t busy[96];
            const wchar_t *lab = zarBtn ? Tr(L".zar file...") : g_dlssBusy ? NvBusyText(busy, 96) : Tr(L"Download (NVIDIA)");
            int brw = FitW(Tr(L"Browse..."), S(92), S(150)), dlW = FitW(lab, zarBtn ? S(104) : S(150), S(200));
            int room = w - S(44) - brw - (dlBtn || zarBtn ? dlW + S(8) : 0);
            int nw = Text(F_NAME, TXT, x + S(16), ly + S(12), Flex() ? room : S(260), S(22), Tr(PLAB[i]), 0);
            unsigned sc = st == 1 ? OK : st == 0 ? ERRC : TXT2;
            if (nw + S(60) < room || !Flex()) BadgeL(x + S(16) + nw + S(10), ly + S(14), g_pstat.itemMsg[i], sc, room - nw - S(10));
            Text(F_SMALL, TXT2, x + S(16), ly + S(38), room, S(22), pvals[i][0] ? pvals[i] : Tr(L"(not set)"), 0);
            if (zarBtn) Button(x + w - S(16) - brw - S(8) - dlW, ly + S(20), dlW, S(30), lab, 1, H_BROWSE_ZAR, 0);
            if (dlBtn)
                Button(x + w - S(16) - brw - S(8) - dlW, ly + S(20), dlW, S(30), lab, 3, H_DLSS_DOWNLOAD, 0, 0, g_dlssBusy);
            Button(x + w - S(16) - brw, ly + S(20), brw, S(30), Tr(L"Browse..."), 1, H_BROWSE_PATH, i);
            ly += ph + S(8);
        }
        if (LaunchAutoReportThere()) { AutoReportRow(x, ly, w); TryRow(x, ly, w); }
        ly += S(10);

        /* Section B: Collapsible Engine & Diagnostics with warning banner */
        const wchar_t *warnText = Tr(L"Warning: changing engine or pipeline flags can affect stability or frame pacing."), *advLab = g_advOpen ? Tr(L"Collapse") : Tr(L"Expand");
        int abw = FitW(advLab, S(96), S(180)), wtw = w - S(74) - abw, wh = Flex() ? Max(S(62), S(46) + WrapH(F_SMALL, warnText, wtw)) : S(62);
        int overAdv = Over(H_ADV_TOGGLE, 0, 0);
        Box(x, ly, w, wh, S(10), overAdv ? Mix(SURF2, WARN, .10f) : Mix(SURF, WARN, .08f), Mix(SURF, WARN, .50f));
        Text(F_ICON, WARN, x + S(16), ly, S(22), wh, L"\xE7BA", 0);
        Text(F_NAME, TXT, x + S(44), ly + S(10), wtw, S(22), Tr(L"Engine & Diagnostics (Advanced)"), 0);
        if (Flex()) Para(F_SMALL, TXT2, x + S(44), ly + S(35), wtw, warnText);
        else Text(F_SMALL, TXT2, x + S(44), ly + S(34), wtw, S(20), warnText, 0);
        Button(x + w - S(16) - abw, ly + (wh - S(30)) / 2, abw, S(30), advLab, 1, H_ADV_TOGGLE, 0);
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
            const wchar_t *logText = Tr(L"Open the _Logs folder next to the launcher in Explorer.");
            int lbw = FitW(Tr(L"Open logs folder"), S(130), S(240)), lh = Flex() ? Max(S(62), S(46) + WrapH(F_BODY, logText, w - S(50) - lbw)) : S(62);
            Box(x, ly, w, lh, S(8), SURF, LINE);
            Text(F_NAME, TXT, x + S(16), ly + S(10), Flex() ? w - S(50) - lbw : S(240), S(22), Tr(L"Session & GPU logs"), 0);
            if (Flex()) Para(F_BODY, TXT2, x + S(16), ly + S(34), w - S(50) - lbw, logText);
            else Text(F_BODY, TXT2, x + S(16), ly + S(34), w - S(180), S(20), logText, 0);
            Button(x + w - S(16) - lbw, ly + (lh - S(30)) / 2, lbw, S(30), Tr(L"Open logs folder"), 1, H_LOGS, 0);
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
        const wchar_t *name = Tr(LTAB_NAME[t]);
        int tw = TextW(F_NAME, name) + tabPad + (t == LTAB_ADVANCED && !g_pstat.ok ? S(12) : 0);
        if (Flex() && tx + tw > x + w) tw = Max(x + w - tx, S(20));
        Control own(tx, y0 + S(2), tw, S(32));
        if (sel) FillRR((float)tx, (float)(y0 + S(2)), (float)tw, (float)S(32), (float)S(7), SURF2);
        else if (over) FillRR((float)tx, (float)(y0 + S(2)), (float)tw, (float)S(32), (float)S(7), SURF);
        if (sel) FillRR((float)(tx + S(8)), (float)(y0 + S(32)), (float)(tw - S(16)), (float)S(3), S(3) / 2.f, ACC);
        Text(sel ? F_NAME : F_BODY, sel ? TXT : TXT2, tx, y0 + S(2), tw - (t == LTAB_ADVANCED && !g_pstat.ok ? S(10) : 0), S(32), name, DT_CENTER);
        if (t == LTAB_ADVANCED && !g_pstat.ok) Dot((float)(tx + tw - S(10)), (float)(y0 + S(18)), S(7) / 2.f, ERRC);
        AddHot(tx, y0 + S(2), tw, S(32), H_STAB, t, 0);
        tx += tw + tabGap;
    }
    /* Restore defaults buttons */
    int rby = y0 + S(3) + (tabRows - 1) * S(36);
    Button(x + w - rb2, rby, rb2, S(30), Tr(L"Restore all"), 2, H_RESTORE_ALL, 0);
    Button(x + w - rb2 - rb1 - S(4), rby, rb1, S(30), Tr(L"Restore tab"), 1, H_RESTORE_TAB, g_setTab);
    Fill(x - S(12), y0 + barH - S(6), w + S(24), g_px, LINE);
}

/* ---- CHEATS PAGES (restyled, core.c unchanged) */
static const wchar_t *StateText(int c, unsigned *col, int *dot)
{
    int st = g_s.state[c], want = g_s.want[c];
    *dot = 1;
    switch (st) {
    case ST_ON:      if (want) { *col = OK; return Tr(L"Active"); } break;
    case ST_FOREIGN: *col = INFO; return Tr(L"On, set by another tool");
    case ST_DIFF:    *col = TXT2; *dot = 0; return Tr(L"Not for this game version");
    case ST_FAILED:  *col = WARN; return Tr(L"Could not write, retrying");
    case ST_BUSY:    *col = WARN; return Tr(L"Applying");
    case ST_WAIT:    if (want) { *col = WARN; return Tr(L"Game is starting"); } break;
    case ST_NOGAME:  if (want) { *col = TXT2; *dot = 0; return Tr(L"Starts with the game"); } break;
    }
    return NULL;
}

/* ---- Controls page: which key, mouse button or controller button presses which button of the PS5 pad */
static LaunchControls g_ctl;
static int g_ctlTab = 0;        /* 0 = keyboard and mouse, 1 = controller */
static int g_capture = -1;      /* the control that waits for a key, -1 = none */
static wchar_t g_ctlNote[400];  /* why the last key was not taken */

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
    int rh = S(44), cw = Flex() ? Max(S(120), Min(S(176), w - S(240))) : S(176), ch = S(30), kind = pad ? H_CTL_PAD : H_CTL_KEY;
    int over = Over(kind, ctl, 0), waiting = !pad && g_capture == ctl;
    if (over || waiting) FillRR((float)(x + S(8)), (float)(y + S(2)), (float)(w - S(16)), (float)(rh - S(4)), (float)S(8), SURF2);
    CtlGlyph(ctl, x + S(18), y + (rh - S(30)) / 2);
    const wchar_t *label = pad && !strcmp(LCTLS[ctl].id, "TouchPad") ? Tr(L"Touchpad click") : !pad && !strcmp(LCTLS[ctl].id, "TouchPad") ? Tr(L"Touchpad, left half") : Tr(LCTLS[ctl].label);
    int labW = w - cw - S(110), labH = WrapH(F_BODY, label, labW);
    if (Flex() && TextW(F_BODY, label) > labW && labH <= rh - S(4)) Text(F_BODY, TXT, x + S(76), y + (rh - labH) / 2, labW, labH + S(1), label, DT_WORDBREAK);   /* two lines */
    else Text(F_BODY, TXT, x + S(76), y, labW, rh, label, 0);

    wchar_t txt[80];
    int changed;
    if (pad) {
        const LaunchPadIn *in = LaunchPadInput(g_ctl.pad[ctl]);
        lstrcpynW(txt, in ? Tr(in->chip) : Tr(L"Not set"), 80);
        changed = strcmp(g_ctl.pad[ctl], LCTLS[ctl].defPad) != 0;
    } else {
        if (waiting) lstrcpynW(txt, Tr(L"Press a key..."), 80);
        else LaunchKeyLabel(g_ctl.key[ctl], txt, 80);
        changed = wcscmp(g_ctl.key[ctl], LCTLS[ctl].defKey) != 0;
    }
    int bx = x + w - cw - S(18), by = y + (rh - ch) / 2;
    unsigned fill = waiting ? Mix(SURF, ACC, .28f) : over ? SURF3 : BG0;
    unsigned edge = waiting ? ACC : changed ? Mix(SURF, ACC, .70f) : LINE2;
    Control own(bx, by, cw, ch);
    Box(bx, by, cw, ch, S(7), fill, edge);
    Text(F_SMALLB, waiting ? WHITE : changed ? ACC_HI : TXT, bx + S(8), by, cw - S(16) - (pad ? S(14) : 0), ch, txt, DT_CENTER);
    if (pad) CtlArrow((float)(bx + cw - S(16)), by + ch / 2.f + S(1), (float)S(4), 1, over ? TXT : TXT3);   /* it opens a list */
    AddHot(x + S(8), y + S(2), w - S(16), rh - S(4), kind, ctl, 0);
}

/* A title in capitals, by the rules of the chosen language (Turkish makes i to \x130, which is not what Windows does in another country). */
static void Upper(wchar_t *out, int n, const wchar_t *s)
{
    lstrcpynW(out, s, n);
    if (UiLangGet() > UILANG_EN && LCMapStringEx(UiLangCode(UiLangGet()), LCMAP_UPPERCASE | LCMAP_LINGUISTIC_CASING, s, -1, out, n, NULL, NULL, 0) > 0) return;
    CharUpperW(out);
}

/* One group as a card; returns its height. */
static int CtlCard(int group, int x, int y, int w, int pad)
{
    int n = 0, rh = S(44), top = S(44);
    for (int i = 0; i < NLCTLS; i++) if (LCTLS[i].group == group && (!pad || LCTLS[i].defPad)) n++;
    int h = top + n * rh + S(10);
    Box(x, y, w, h, S(10), SURF, LINE);
    wchar_t title[96]; Upper(title, 96, Tr(LCGROUP_NAME[group]));
    Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), title, 0);
    int ry = y + top;
    for (int i = 0; i < NLCTLS; i++)
        if (LCTLS[i].group == group && (!pad || LCTLS[i].defPad)) { CtlRow(i, x, ry, w, pad); ry += rh; }
    return h;
}

static void PageControls(int x, int y0, int w)
{
    int y = y0 - g_scroll, pad = g_ctlTab == 1;
    const wchar_t *tabs[2] = { Tr(L"Keyboard and mouse"), Tr(L"Controller") }, *resetLab = Tr(L"Reset to default");
    const int tabW = SegW(tabs, 2, S(176), w * 6 / 10), rw = FitW(resetLab, S(150), S(240));
    Segmented(x, y, tabs, 2, g_ctlTab, tabW, H_CTL_TAB, 0);
    int custom = pad ? LaunchPadCustom(&g_ctl) : (LaunchKeysCustom(&g_ctl) || g_ctl.mouseSpeed != 2);
    Button(x + w - rw, y, rw, S(30), resetLab, 1, H_CTL_RESET, g_ctlTab, 0, !custom);
    {   /* which layout is in use, at a glance */
        const wchar_t *t = custom ? Tr(L"Your own layout") : Tr(L"Default layout");
        unsigned cc = custom ? ACC_HI : TXT2;
        int tw = TextW(F_SMALLB, t), pw = tw + S(34), px = x + w - rw - S(12) - pw;
        if (Flex() && px < x + 2 * tabW + S(20)) { y += S(38); px = x; if (pw > w) { pw = w; tw = pw - S(34); } }   /* no room beside: a line of its own */
        Control own(px, y + S(2), pw, S(26));
        Box(px, y + S(2), pw, S(26), S(13), Mix(BG1, cc, .10f), Mix(BG1, cc, .38f));
        Dot((float)(px + S(13)), (float)(y + S(15)), (float)S(4), cc);
        Text(F_SMALLB, cc, px + S(23), y + S(2), tw + S(4), S(26), t, 0);
    }
    y += S(44);
    const wchar_t *how = pad ? Tr(L"Click a control and choose which button of your controller presses it. If another control already has that button, "
               L"the two swap. The sticks stay as they are.")
             : Tr(L"Click a control, then press the key you want for it. A mouse button works too (for the left one, click the same "
               L"row again). If another control already has that key, the two swap. Esc cancels.");
    if (Flex()) y += Para(F_BODY, TXT2, x, y, w, how) + S(14);
    else { Text(F_BODY, TXT2, x, y, w, S(40), how, DT_WORDBREAK); y += S(48); }
    if (g_ctlNote[0]) {
        int nh = Flex() ? Max(S(36), WrapH(F_SMALL, g_ctlNote, w - S(32)) + S(18)) : S(36);
        Box(x, y, w, nh, S(8), Mix(SURF, WARN, .12f), Mix(SURF, WARN, .50f));
        if (Flex()) Para(F_SMALL, TXT, x + S(16), y + (nh - WrapH(F_SMALL, g_ctlNote, w - S(32))) / 2, w - S(32), g_ctlNote);
        else Text(F_SMALL, TXT, x + S(16), y, w - S(32), S(36), g_ctlNote, 0);
        y += nh + S(10);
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
        const wchar_t *text = Tr(L"\x2022  This works with every controller the game sees: Xbox, DualSense, DualShock, Switch Pro and others.\n"
             L"\x2022  A trigger can press a normal button, and a normal button can pull a trigger all the way.\n"
             L"\x2022  On a controller without a touchpad, Back / View clicks the touchpad, unless you give Back another job here.\n"
             L"\x2022  The keyboard keeps working next to a controller.");
        int h = Flex() ? Max(S(118), S(56) + WrapH(F_SMALL, text, w - S(36))) : S(118);
        Box(x, y, w, h, S(10), SURF, LINE);
        Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), Tr(L"GOOD TO KNOW"), 0);
        Text(F_SMALL, TXT2, x + S(18), y + S(40), w - S(36), h - S(48), text, DT_WORDBREAK);
        y += h + gap;
    } else {
        const wchar_t *text = Tr(L"In the game, F7 lets the mouse move the right stick, and F7 again gives the mouse back. "
             L"Esc, F1, F2, F3, F7, F9 and F11 belong to the engine and cannot be used above."), *speedLab = Tr(L"Mouse speed");
        const wchar_t *speed[NLMOUSESPEED];
        for (int i = 0; i < NLMOUSESPEED; i++) speed[i] = Tr(LMOUSESPEED_NAME[i]);
        int th = Flex() ? Max(S(34), WrapH(F_SMALL, text, w - S(36))) : S(34), h = Flex() ? S(90) + th : S(124), sx = S(140);
        if (Flex()) sx = Max(sx, TextW(F_BODY, speedLab) + S(34));
        Box(x, y, w, h, S(10), SURF, LINE);
        Text(F_SECT, TXT3, x + S(18), y + S(14), w - S(36), S(20), Tr(L"MOUSE AS THE RIGHT STICK"), 0);
        Text(F_SMALL, TXT2, x + S(18), y + S(38), w - S(36), th, text, DT_WORDBREAK);
        const int sy = Flex() ? y + S(46) + th : y + S(80);
        Text(F_BODY, TXT, x + S(18), sy, sx - S(20), S(30), speedLab, 0);
        Segmented(x + sx, sy, speed, NLMOUSESPEED, g_ctl.mouseSpeed, SegW(speed, NLMOUSESPEED, S(92), w - sx - S(18)), H_CTL_SPEED, 0);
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
    else lstrcpynW(g_ctlNote, r < 0 ? Tr(L"F1, F2, F3, F7, F9 and F11 belong to the engine. Press another key, or Esc to cancel.")
                                    : Tr(L"The game cannot use this key. Press another one, or Esc to cancel."), 400);
}

static HMENU MenuStart(void);
static void MenuAdd(HMENU m, UINT flags, UINT id, const wchar_t *s, const wchar_t *face = NULL);
/* The controller buttons as a list: the one in use is ticked, and each says which control has it now. */
static void ShowPadMenu(HWND owner, int ctl)
{
    HMENU m = MenuStart();
    for (int i = 0; i < NLPADIN; i++) {
        wchar_t item[300]; const wchar_t *user = NULL;
        for (int k = 0; k < NLCTLS; k++) if (k != ctl && LCTLS[k].defPad && !strcmp(g_ctl.pad[k], LPADIN[i].id)) user = LCTLS[k].label;
        if (user) {
            wchar_t now[140]; _snwprintf(now, 140, Tr(L"now: %s"), Tr(user)); now[139] = 0;
            _snwprintf(item, 300, L"%s\t%s", Tr(LPADIN[i].label), now);
        } else lstrcpynW(item, Tr(LPADIN[i].label), 300);
        item[299] = 0;
        if (i == 16) AppendMenuW(m, MF_SEPARATOR, 0, NULL);   /* below: buttons that have no job by default */
        MenuAdd(m, (!strcmp(g_ctl.pad[ctl], LPADIN[i].id) ? MF_CHECKED : 0), 3000 + i, item);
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
        const wchar_t *name = Tr(ch->name), *note = Tr(ch->note);
        unsigned col = TXT2; int dot = 0; const wchar_t *t = StateText(c, &col, &dot);
        /* a longer language: the name ends before the state on the right, the help text wraps */
        const int pillW = t ? Min(TextW(F_SMALLB, t) + S(28), w / 3) : 0, nameW = Flex() ? w - S(102) - pillW - (ch->sure ? S(30) : TextW(F_SMALLB, Tr(L"Experimental")) + S(28)) : w - S(300);
        const int noteH = Flex() ? WrapH(F_BODY, note, w - S(100)) : S(20), top = Flex() ? Max(S(68), S(51) + noteH) : S(68);
        int h = ch->param ? top + S(46) : top, over = Over(H_TOGGLE, c, 0);
        Box(x, y, w, h, S(8), over ? SURF2 : SURF, over ? LINE2 : LINE);
        int nw = Text(F_NAME, TXT, x + S(16), y + S(12), nameW, S(22), name, 0);
        if (ch->sure) Text(F_ICON, OK, x + S(16) + nw + S(6), y + S(12), S(20), S(22), L"\xE73E", 0);
        else BadgeL(x + S(16) + nw + S(10), y + S(14), Tr(L"Experimental"), WARN);
        if (Flex()) Para(F_BODY, TXT2, x + S(16), y + S(36), w - S(100), note);
        else Text(F_BODY, TXT2, x + S(16), y + S(36), w - S(100), S(20), note, 0);
        int tx = x + w - S(16) - S(42), ty = y + S(14);
        Toggle(tx, ty, g_tog[c], g_s.want[c] && g_s.state[c] != ST_ON && g_s.state[c] != ST_FOREIGN);
        AddHot(x, y, w, top, H_TOGGLE, c, 0);
        if (t) Pill(tx - S(14), ty, t, col, dot, pillW);
        if (ch->param) {
            const int py = y + top;
            Fill(x + S(16), py, w - S(32), g_px, LINE);
            if (ch->param == 1) {
                const wchar_t *lab = Tr(L"Amount");
                int in = Flex() ? Max(S(96), TextW(F_SMALL, lab) + S(34)) : S(96);
                int sx = x + in, sw = S(300), amount = g_dragMoney >= 0 ? g_dragMoney : g_s.money;
                float v = (float)amount / MONEY_MAX;
                Text(F_SMALL, TXT2, x + S(16), py + S(8), in - S(16), S(28), lab, 0);
                int cy = py + S(22), th = S(5); float fx = sx + sw * v;
                FillRR((float)sx, cy - th / 2.f, (float)sw, (float)th, th / 2.f, SURF3);
                FillRR((float)sx, cy - th / 2.f, fx - sx, (float)th, th / 2.f, ACC);
                Dot(fx, (float)cy, (float)S(8), BG0); Dot(fx, (float)cy, (float)S(6), WHITE);
                AddHot(sx - S(10), py + S(6), sw + S(20), S(32), H_SLIDER, sx, sw);
                wchar_t m[40]; Money(m, amount); Text(F_NAME, TXT, sx + sw + S(18), py + S(8), S(140), S(28), m, 0);
            } else {
                const wchar_t *who[2] = { Tr(L"Only you"), Tr(L"Both fighters") }, *lab = Tr(L"Who");
                int in = Flex() ? Max(S(96), TextW(F_SMALL, lab) + S(34)) : S(96);
                Text(F_SMALL, TXT2, x + S(16), py + S(8), in - S(16), S(28), lab, 0);
                Segmented(x + in, py + S(8), who, 2, g_s.both[c] ? 1 : 0, SegW(who, 2, S(112), w - in - S(16)), H_WHO, c);
            }
        }
        y += h + S(8);
    }
    g_contentH = y + g_scroll - y0;
}

/* ---- MOVES PAGE */
static int g_order[NMGROUPS][NMOVES], g_count[NMGROUPS];
/* The name of a move as the page shows it. Most are made of a word, buttons, "(hold)" and a number ("Strike LT+X (hold) #1"):
   the words are translated and put together again. In English this is the label, letter for letter (tested). */
static void MoveName(const wchar_t *label, wchar_t *out, int n)
{
    static const struct { const wchar_t *start, *format; } PART[] = { /*tr: the second of each pair*/
        { L"Strike RT input slot ", L"Strike RT input slot %s" }, { L"Submission RT input slot ", L"Submission RT input slot %s" },
        { L"Strike ", L"Strike %s" }, { L"Takedown ", L"Takedown %s" }, { L"Clinch entry ", L"Clinch entry %s" } };
    for (int i = 0; i < (int)(sizeof PART / sizeof PART[0]); i++) {
        const int len = lstrlenW(PART[i].start);
        if (wcsncmp(label, PART[i].start, len)) continue;
        const wchar_t *p = label + len, *hold = wcsstr(p, L" (hold)"), *num = wcsstr(p, L" #"), *end = hold ? hold : num ? num : p + lstrlenW(p);
        wchar_t part[24], word[96], held[128]; int k = 0;
        for (; p < end && k < 23; p++) {
            if (!(*p >= L'0' && *p <= L'9') && !wcschr(L"XYABLRT+", *p)) break;   /* words, not buttons */
            part[k++] = *p;
        }
        part[k] = 0;
        if (p != end || !k) continue;
        _snwprintf(word, 96, Tr(PART[i].format), part); word[95] = 0;
        if (hold) { _snwprintf(held, 128, Tr(L"%s (hold)"), word); held[127] = 0; }
        _snwprintf(out, n, L"%s%s", hold ? held : word, num ? num : L""); out[n - 1] = 0;
        return;
    }
    lstrcpynW(out, Tr(label), n);
}
static int ByName(const void *a, const void *b)
{
    const Move *x = &MOVES[*(const int *)a], *y = &MOVES[*(const int *)b];
    if (x->sure != y->sure) return y->sure - x->sure;
    wchar_t nx[160], ny[160]; MoveName(x->label, nx, 160); MoveName(y->label, ny, 160);
    int c = lstrcmpW(nx, ny);
    return c ? c : *(const int *)a - *(const int *)b;
}
static void BuildOrder(void)   /* by name, so again when the language changes */
{
    ZeroMemory(g_count, sizeof g_count);
    for (int i = 0; i < NMOVES; i++) if (MOVES[i].group >= 0) g_order[MOVES[i].group][g_count[MOVES[i].group]++] = i;
    for (int g = 0; g < NMGROUPS; g++) qsort(g_order[g], g_count[g], sizeof(int), ByName);
}
static void CenterNote(int x, int y, int w, const wchar_t *a, const wchar_t *b, const wchar_t *button)
{
    Text(F_NAME, TXT, x, y, w, S(26), a, DT_CENTER);
    int more = 0;
    if (b && Flex()) more = Max(Para(F_BODY, TXT2, x, y + S(31), w, b, DT_CENTER) - S(18), 0);
    else if (b) Text(F_BODY, TXT2, x, y + S(28), w, S(22), b, DT_CENTER);
    int bw = button ? FitW(button, S(128), S(260)) : 0;
    if (button) Button(x + w / 2 - bw / 2, y + S(66) + more, bw, S(34), button, 0, H_FIND, 0);
}
static void PageMoves(int x, int y0, int w)
{
    static const wchar_t *lv[] = { L"0", L"1", L"2", L"3", L"4", L"5" };
    int y = y0; g_contentH = 0;
    if (g_s.moves != M_FOUND) {
        int cy = y0 + S(120);
        if (g_s.moves == M_SEARCHING) {
            wchar_t b[200]; _snwprintf(b, 200, Tr(L"%d MB of the game's memory checked so far"), g_s.searchedMB); b[199] = 0;
            CenterNote(x, cy, w, Tr(L"Looking for your career in the game"), b, NULL);
            int bw = S(280), bx = x + (w - bw) / 2, by = cy + S(70); float t = (GetTickCount() % 1400) / 1400.f;
            FillRR((float)bx, (float)by, (float)bw, (float)S(4), S(2) * 1.f, SURF3);
            FillRR(bx + (bw - S(70)) * t, (float)by, (float)S(70), (float)S(4), S(2) * 1.f, ACC);
        } else if (g_s.game != G_CONNECTED) CenterNote(x, cy, w, Tr(L"UFC 6 is not running"), Tr(L"Start the game and load your career. Then come back here."), NULL);
        else if (g_s.moves == M_NOTFOUND) CenterNote(x, cy, w, Tr(L"No career found in the game"), Tr(L"Load your career and stay in the career menus, then try again."), Tr(L"Find again"));
        else CenterNote(x, cy, w, Tr(L"Set the level of every move"), Tr(L"Load your career in the game, then press Find."), Tr(L"Find"));
        return;
    }
    int top = S(52), ly = y0 + top - g_scroll, cols = 2, gap = S(16), cw = (w - gap) / cols, rh = S(30), firstRow = g_nhot;
    for (int g = 0; g < NMGROUPS; g++) {
        wchar_t b[200]; b[199] = 0;
        int nw = Text(F_NAME, TXT, x, ly, S(200), S(34), Tr(MGROUP_NAME[g]), 0);
        _snwprintf(b, 199, Tr(L"%d moves"), g_count[g]); Text(F_SMALL, TXT3, x + nw + S(10), ly + S(1), S(100), S(34), b, 0);
        _snwprintf(b, 199, Tr(L"Set all %s to %d"), Tr(MGROUP_NAME[g]), g_lvlSel);
        int tw = TextW(F_SMALLB, b) + S(16);
        if (Flex()) tw = Min(tw, w - nw - S(130));
        Text(F_SMALLB, Over(H_SETGROUP, g, 0) ? TXT : TXT2, x + w - tw, ly, tw, S(34), b, DT_RIGHT);
        AddHot(x + w - tw, ly, tw, S(34), H_SETGROUP, g, 0);
        ly += S(34);
        int rows = (g_count[g] + cols - 1) / cols;
        for (int k = 0; k < g_count[g]; k++) {
            int i = g_order[g][k], col = k / rows, row = k % rows, rx = x + col * (cw + gap), ry = ly + row * rh, level = g_s.level[i];
            if (ry + rh < y0 + top || ry > g_h) continue;
            if (row & 1) FillRR((float)rx - S(6), (float)ry, (float)cw + S(12), (float)rh, (float)S(4), SURF);
            wchar_t label[160], name[170]; MoveName(MOVES[i].label, label, 160);
            _snwprintf(name, 170, MOVES[i].sure ? L"%s" : L"%s ?", label); name[169] = 0;
            int pw = S(18), pg = S(4), px0 = rx + cw - S(34) - 5 * (pw + pg);
            int lw = Text(F_BODY, level ? TXT : TXT2, rx, ry, px0 - rx - S(8), rh, name, 0);
            if (MOVES[i].sub[0] && rx + lw + S(8) < px0 - S(60)) Text(F_SMALL, TXT3, rx + lw + S(8), ry + S(1), px0 - rx - lw - S(16), rh, Tr(MOVES[i].sub), 0);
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
    const wchar_t *levelLab = Tr(L"Level");
    int in = Flex() ? Max(S(44), Min(TextW(F_SMALL, levelLab) + S(8), S(120))) : S(44);
    Text(F_SMALL, TXT2, x, y, in - S(4), S(30), levelLab, 0);
    Segmented(x + in, y, lv, 6, g_lvlSel, S(34), H_LEVEL, 0);
    wchar_t sb[120]; _snwprintf(sb, 120, Tr(L"Set all moves to %d"), g_lvlSel); sb[119] = 0;
    int fw = FitW(Tr(L"Find again"), S(84), S(160)), sw = FitW(sb, S(150), w - in - S(236) - fw);
    Button(x + in + S(224), y - S(1), sw, S(32), sb, 1, H_SETALL, 0);
    Button(x + w - fw, y - S(1), fw, S(32), Tr(L"Find again"), 2, H_FIND, 0);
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
        Text(sel ? F_NAME : F_BODY, sel ? TXT : TXT2, S(50) + indent, y, (Flex() ? rail - S(50) - S(16) - (alertDot || (i < NGROUPS && CountOn(i)) ? S(30) : 0) : S(112)) - indent, S(38), label, 0);
        if (alertDot) Dot((float)(rail - S(24)), y + (float)S(19), (float)S(4), ERRC);
        badge(i < NGROUPS ? CountOn(i) : 0, y);
        AddHot(S(10) + indent, y, rail - S(20) - indent, S(38), H_NAV, i, 0);
        y += S(42);
    };

    Text(F_SMALLB, TXT3, S(22), y - S(4), S(160), S(20), Tr(L"LAUNCHER"), 0); y += S(22);
    nav(PAGE_PLAY, Tr(L"Home"));
    nav(PAGE_SETTINGS, Tr(L"Settings"), !g_pstat.ok);
    nav(PAGE_CONTROLS, Tr(L"Controls"));

    /* Cheats: one folder row; its pages (Training, Career, Economy, Fight, Moves) show only when it is open */
    {
        int over = Over(H_CHEATS_FOLDER, 0, 0), inside = g_page < PAGE_PLAY;
        int total = 0; for (int g = 0; g < NGROUPS; g++) total += CountOn(g);
        if (over) FillRR((float)S(10), (float)y, (float)(rail - S(20)), (float)S(38), (float)S(7), SURF);
        Text(F_ICON, inside ? ACC_HI : TXT2, S(22), y, S(22), S(38), g_cheatsOpen ? L"\xE838" : L"\xE8B7", 0);
        Text(inside ? F_NAME : F_BODY, inside ? TXT : TXT2, S(50), y, Flex() && (g_cheatsOpen || !total) ? S(126) : S(90), S(38), Tr(L"Cheats"), 0);
        if (!g_cheatsOpen) badge(total, y, S(22));
        Text(F_ICON, over ? TXT : TXT3, rail - S(42), y, S(20), S(38), g_cheatsOpen ? L"\xE96E" : L"\xE974", DT_CENTER);
        AddHot(S(10), y, rail - S(20), S(38), H_CHEATS_FOLDER, 0, 0);
        y += S(42);
        if (g_cheatsOpen)
            for (int i = 0; i <= NGROUPS; i++) nav(i, i < NGROUPS ? Tr(CGROUP_NAME[i]) : Tr(L"Moves"), 0, S(14));
    }

    if (g_updAvail) {
        wchar_t ul[120];
        _snwprintf(ul, 120, g_updBusy ? Tr(L"Updating...") : Tr(L"Update to %s"), g_updTag); ul[119] = 0;
        Button(S(14), H - S(112), rail - S(28), S(32), ul, 3, H_UPDATE, 0, 0, g_updBusy);
    }
    Button(S(14), H - S(74), rail - S(28), S(32), Tr(L"Report a problem"), 1, H_REPORT, 0);
    wchar_t ver[120]; _snwprintf(ver, 120, g_ro || g_demo ? L"%s  \x00B7  %s" : L"%s", APP_VER, g_ro ? Tr(L"read-only") : Tr(L"demo data")); ver[119] = 0;
    Text(F_SMALL, TXT3, S(20), H - S(30), rail - S(40), S(20), ver, 0);

    /* Top header title */
    const wchar_t *ht = g_page == PAGE_PLAY ? Tr(L"Home") : g_page == PAGE_SETTINGS ? Tr(L"Settings") : g_page == PAGE_CONTROLS ? Tr(L"Controls")
                      : g_page < NGROUPS ? Tr(CGROUP_NAME[g_page]) : Tr(L"Moves");

    int bw = FitW(Tr(L"All off"), S(84), S(180));
    if (g_page < PAGE_PLAY) Button(W - S(24) - bw, S(16), bw, S(32), Tr(L"All off"), 1, H_ALLOFF, 0);
    else bw = -S(12);

    const wchar_t *ct; unsigned cc;
    wchar_t conn[160]; _snwprintf(conn, 160, g_gameVer[0] ? Tr(L"Connected  \x00B7  game %.6s") : Tr(L"Connected"), g_gameVer); conn[159] = 0;
    switch (g_s.game) {
    case G_CONNECTED:     ct = conn; cc = OK; break;
    case G_STARTING:      ct = Tr(L"Game is starting"); cc = WARN; break;
    case G_DENIED:        ct = Tr(L"No access  \x00B7  run as administrator"); cc = WARN; break;
    case G_OTHER_VERSION: ct = Tr(L"Another game version"); cc = WARN; break;
    default:              ct = Tr(L"Game not running"); cc = TXT2;
    }
    int px = W - S(24) - bw - S(12), ph = S(26), tw = TextW(F_SMALLB, ct), pw = tw + S(36), titleW = S(300);
    if (Flex()) {   /* the title takes what the state leaves, and the state no more than half */
        tw = Min(tw, (px - rail) / 2); pw = tw + S(36);
        titleW = px - pw - rail - S(40);
    }
    Text(F_TITLE, TXT, rail + S(24), 0, titleW, head, ht, 0);
    Control *own = new Control(px - pw, S(19), pw, ph);
    Box(px - pw, S(19), pw, ph, ph / 2, Mix(BG0, cc, .10f), Mix(BG0, cc, .38f));
    Dot((float)(px - pw + S(14)), S(19) + ph / 2.f, (float)S(4), cc);
    Text(F_SMALLB, cc, px - pw + S(24), S(19), tw + S(4), ph, ct, 0);
    delete own;

    /* Bottom status strip */
    wchar_t st[480]; int on = 0; for (int c = 0; c < NCHEATS; c++) on += g_s.state[c] == ST_ON;
    if (g_page == PAGE_SETTINGS && Over(H_X20_TEST, 0, 0))
        lstrcpynW(st, Tr(L"Test BLE runs x20_daemon --test-ble (buzzes the pad for 0.4 s, reads it over BLE, writes and restores its motor-strength setting; 30 s timeout). Pauses the daemon while testing."), 480);
    else if (g_page == PAGE_SETTINGS)
        lstrcpynW(st, Tr(L"Changes are saved immediately and apply at the next launch. Experimental settings have not been verified in-game."), 480);
    else if (g_page == PAGE_CONTROLS)
        lstrcpynW(st, Tr(L"Changes are saved at once and apply at the next start of the game."), 480);
    else if (g_page == PAGE_PLAY)
        lstrcpynW(st, Tr(L"A/B-tested engine switches stay locked on. Cheats attach automatically once UFC 6 starts."), 480);
    else if (g_page == PAGE_MOVES && g_s.moves == M_FOUND)
        lstrcpynW(st, g_s.namesVerified
            ? Tr(L"Buttons as the game names them: X Y A B = Square Triangle Cross Circle, LB RB = L1 R1, LT RT = L2 R2. A ? marks a guessed name.")
            : Tr(L"Move names could not be confirmed against this career: check a move's level in-game before trusting its name."), 480);
    else if (g_s.game == G_CONNECTED) _snwprintf(st, 480, Tr(L"UFC 6 is running. %d of %d cheats are active."), on, NCHEATS);
    else if (g_s.game == G_NONE) lstrcpynW(st, Tr(L"Start UFC 6: enabled cheats apply automatically."), 480);
    else lstrcpynW(st, ct, 480);
    st[479] = 0;

    Text(F_ICON, TXT2, rail + S(20), H - strip, S(20), strip, L"\xE946", 0);
    const int stw = W - rail - S(60), sth = WrapH(F_SMALL, st, stw);
    if (Flex() && TextW(F_SMALL, st) > stw) Text(F_SMALL, TXT2, rail + S(44), H - strip + Max(S(1), (strip - sth) / 2), stw, strip - S(2), st, DT_WORDBREAK);   /* two lines fit */
    else Text(F_SMALL, TXT2, rail + S(44), H - strip, stw, strip, st, 0);
}

static void Render(void)
{
    Graphics g(g_dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g_g = &g; g_nhot = 0; g_ntip = 0; g_tipUsed = 0;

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

    for (int i = 0; i < g_ntip; i++) {   /* a text that is scrolled out of the page shows nothing under the mouse */
        g_tip[i].r.top = Max(g_tip[i].r.top, S(HEAD)); g_tip[i].r.bottom = Min(g_tip[i].r.bottom, H - S(STRIP));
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
        int th = Flex() ? Max(S(44), WrapH(F_BODY, g_toast, tw - S(56)) + S(26)) : S(44);
        int tx = W - S(24) - tw, ty = H - S(STRIP) - S(16) - th;
        Box(tx, ty, tw, th, S(8), SURF2, LINE2);
        Text(F_ICON, INFO, tx + S(14), ty, S(20), th, L"\xE946", 0);
        if (Flex()) Para(F_BODY, TXT, tx + S(40), ty + S(13), tw - S(56), g_toast);
        else Text(F_BODY, TXT, tx + S(40), ty, tw - S(48), S(44), g_toast, 0);
    }

    if (g_ask) { g_nhot = 0; g_ntip = 0; AskCard(W, H); }                /* over everything, and only its buttons can be pressed */

    /* the whole of a shortened text, while the mouse is over it */
    int tip = TipAt(g_mx, g_my);
    if (tip >= 0) {
        const RECT r = g_tip[tip].r; const wchar_t *text = g_tip[tip].text;
        int most = Min(S(460), W - S(40)), tw = Min(WrapW(F_BODY, text, most), most), th = WrapH(F_BODY, text, most);
        int bw = tw + S(24), bh = th + S(18), bx = Max(S(8), Min((int)r.left, W - bw - S(8))), by = r.bottom + S(4);
        if (by + bh > H - S(4)) by = Max(S(4), r.top - bh - S(4));
        Box(bx, by, bw, bh, S(6), BG0, LINE2);
        Text(F_BODY, TXT, bx + S(12), by + S(8), tw + S(1), th + S(2), text, DT_WORDBREAK);
    }

    g.Flush(FlushIntentionSync); GdiFlush(); g_g = NULL;
}

/* ---- native dialogs (folder picker, color picker, popup menus) */
/* A popup menu's items. Windows draws them, in its menu font. Only where the letters need a font of their own (every item
   of the language list, and all menus in a language that names a font) the launcher draws them itself: then no letter
   depends on what Windows puts in for one that its menu font lacks. */
struct MenuText { wchar_t text[300]; const wchar_t *face; };
static MenuText g_menu[64]; static int g_nmenu;
static HMENU MenuStart(void) { g_nmenu = 0; return CreatePopupMenu(); }
static void MenuAdd(HMENU m, UINT flags, UINT id, const wchar_t *s, const wchar_t *face)
{
    if (!face) face = LangFace();
    if (!face || g_nmenu >= (int)(sizeof g_menu / sizeof g_menu[0])) { AppendMenuW(m, MF_STRING | flags, id, s); return; }
    MenuText &t = g_menu[g_nmenu++];
    lstrcpynW(t.text, s, 300); t.face = face;
    AppendMenuW(m, MF_OWNERDRAW | flags, id, (LPCWSTR)&t);
}
/* Size (when size is not NULL) or picture of an item; behind a tab stands a second text, at the right. */
static void MenuItemDraw(HDC dc, const MenuText *t, const RECT *r, UINT state, SIZE *size)
{
    HFONT f = MkFont(12, 400, t->face); HGDIOBJ was = SelectObject(dc, f);
    const wchar_t *tab = wcschr(t->text, L'\t'); const int n = tab ? (int)(tab - t->text) : lstrlenW(t->text);
    if (size) {
        SIZE a = { 0, 0 }, b = { 0, 0 };
        GetTextExtentPoint32W(dc, t->text, n, &a); if (tab) GetTextExtentPoint32W(dc, tab + 1, lstrlenW(tab + 1), &b);
        size->cx = a.cx + S(44) + (tab ? b.cx + S(24) : 0); size->cy = Max(a.cy + S(6), S(22));
    } else {
        const int on = (state & ODS_SELECTED) != 0; RECT c = *r;
        FillRect(dc, r, GetSysColorBrush(on ? COLOR_HIGHLIGHT : COLOR_MENU));
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, GetSysColor(on ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT));
        if (state & ODS_CHECKED) {
            HPEN pen = CreatePen(PS_SOLID, Max(S(2), 1), GetSysColor(on ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT)); HGDIOBJ old = SelectObject(dc, pen);
            const int y = (r->top + r->bottom) / 2;
            MoveToEx(dc, r->left + S(8), y, NULL); LineTo(dc, r->left + S(11), y + S(3)); LineTo(dc, r->left + S(17), y - S(4));
            SelectObject(dc, old); DeleteObject(pen);
        }
        c.left += S(26); c.right -= S(14);
        DrawTextW(dc, t->text, n, &c, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        if (tab) DrawTextW(dc, tab + 1, -1, &c, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_RIGHT);
    }
    SelectObject(dc, was); DeleteObject(f);
}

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
    const COMDLG_FILTERSPEC TYPES[1] = { { Tr(L"Packed game (*.zar)"), L"*.zar" } };
    IFileOpenDialog *dlg = NULL;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return 0;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST);
    dlg->SetFileTypes(1, TYPES);
    dlg->SetTitle(Tr(L"Select UFC 6 Game File (.zar)"));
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
    HMENU m = MenuStart();
    for (int i = 0; i < 30; i++)
        MenuAdd(m, (g_lv[LO_LANG] == i ? MF_CHECKED : 0), 1000 + i, Tr(LLANG_NAME[i]));
    POINT pt; GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, NULL);
    DestroyMenu(m);
    if (cmd >= 1000 && cmd < 1030) {
        g_lv[LO_LANG] = cmd - 1000;
        if (!g_demo) LaunchSave(LO_LANG, g_lv[LO_LANG]);
    }
}

static void LangChanged(void);
static void ShowUiLangMenu(HWND owner)   /* the launcher's own language: each by its own name */
{
    HMENU m = MenuStart();
    for (int i = 0; i < UiLangCount(); i++)
        MenuAdd(m, (UiLangGet() == i ? MF_CHECKED : 0), 4000 + i, UiLangName(i), FaceOf(i) ? FaceOf(i) : L"Segoe UI");
    POINT pt; GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, NULL);
    DestroyMenu(m);
    if (cmd >= 4000 && cmd < 4000 + UiLangCount()) {
        UiLangSet(cmd - 4000);
        if (!g_demo) LaunchSaveUiLang(cmd - 4000);
        LangChanged();
    }
}

static void ShowGpuMenu(HWND owner)
{
    HMENU m = MenuStart();
    MenuAdd(m, (g_lv[LO_GPU] == 0 ? MF_CHECKED : 0), 2000, Tr(L"Auto (default)"));
    for (int i = 0; i < g_gpus.count; i++) {
        wchar_t buf[160]; _snwprintf(buf, 160, L"%d: %s", i, g_gpus.names[i]); buf[159] = 0;
        MenuAdd(m, (g_lv[LO_GPU] == i + 1 ? MF_CHECKED : 0), 2001 + i, buf);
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
    const int tester = LaunchVerTest(g_myVer) != NULL;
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

static void WriteUtf8(FILE *f, const wchar_t *s)   /* of any length: the script of an update names seven folders */
{
    int m = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *buf = m > 1 ? (char *)malloc((size_t)m) : NULL;
    if (!buf) return;
    WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, m, NULL, NULL);
    fwrite(buf, 1, (size_t)m - 1, f);
    free(buf);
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
        Say(w, Tr(L"Close UFC 6 first, then click Update again."), APP_TITLE, MB_OK | MB_ICONINFORMATION);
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

static void UpdateText(const wchar_t *tag, const wchar_t *mine, const wchar_t *notes, wchar_t *out, int n)
{
    _snwprintf(out, n,
               Tr(L"A new version is available: %s (you have %s).\n\nWhat's new:\n%.1600s%s\n\n"
               L"Update now? About 100 MB. The launcher closes, copies the new files over this folder and opens again. "
               L"Your settings, saves, shader cache and DLSS file stay.\n\n"
               L"Yes = update now     No = remind me next launch     Cancel = skip this version"),
               tag, mine, notes, wcslen(notes) > 1600 ? L"\n..." : L"");
    out[n - 1] = 0;
}

static void OfferUpdate(HWND w)
{
    wchar_t skip[32] = { 0 }; DWORD sz = sizeof skip;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\UFC6-Cheats", L"update.skip", RRF_RT_REG_SZ, NULL, skip, &sz) == ERROR_SUCCESS &&
        !wcscmp(skip, g_updTag))
        return;
    PlainNotes(g_updNotes);
    static wchar_t text[4096], title[100];
    UpdateText(g_updTag, g_myVer, g_updNotes, text, 4096);
    _snwprintf(title, 100, Tr(L"%s update"), APP_TITLE); title[99] = 0;
    int r = Say(w, text, title, MB_YESNOCANCEL | MB_ICONINFORMATION);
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

static void NvFilesText(int need, int atPlay, wchar_t *out, int n)
{
    if (need & LNV_STREAMLINE)
        _snwprintf(out, n,
                   Tr(L"NVIDIA frame generation needs NVIDIA's Streamline files, and they are not in the dlss folder yet.\n\n"
                   L"Download them now? The launcher gets NVIDIA's package (about 280 MB) from NVIDIA's GitHub, checks it and "
                   L"puts the files in the dlss folder beside the launcher. They are NVIDIA's software, under NVIDIA's license.\n\n"
                   L"RTX 40 and 50 cards need nothing more. RTX 20 and 30 cards also need the MFG Unlocker (Settings > Graphics).%s"),
                   atPlay ? Tr(L"\n\nYes = download now, then press PLAY again\nNo = start without frame generation") : L"");
    else
        _snwprintf(out, n,
                   Tr(L"%s needs NVIDIA's DLSS file (nvngx_dlss.dll), and it is not in the dlss folder yet.\n\n"
                   L"Download it now? The launcher gets it (about 60 MB) from NVIDIA's GitHub and puts it in the dlss folder "
                   L"beside the launcher. It is NVIDIA's software, under NVIDIA's license."), Tr(LaunchUpscalerName(g_lv, 1)));
    out[n - 1] = 0;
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
        if (atPlay) Say(g_wnd, Tr(L"NVIDIA's files are still being downloaded. Press PLAY again when it is done."), APP_TITLE, MB_OK | MB_ICONINFORMATION);
        return !atPlay;
    }
    if (atPlay && declined) return 1;
    wchar_t text[2400];
    NvFilesText(need, atPlay, text, 2400);
    if (Say(g_wnd, text, APP_TITLE, MB_YESNO | MB_ICONQUESTION) != IDYES) {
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
static void WeakPcText(const LaunchPc *pc, wchar_t *msg, int n)
{
    wchar_t what[1000];
    int weak = LaunchWeakPc(pc, what, 1000);
    _snwprintf(msg, n, weak == 2
                   ? Tr(L"This PC is too weak for UFC 6.\n\n%s\nExpect it to be unplayable: very low FPS, crashes, or it may not start at all. "
                     L"That is the hardware, so there is nothing we can do about it.\n\nTry it anyway?")
                   : Tr(L"This PC is below what UFC 6 needs.\n\n%s\nExpect low FPS, stutter and maybe crashes, even on the lowest settings. "
                     L"\"Auto for my PC\" in Settings picks the best ones for it.\n\nStart the game?"),
               what);
    msg[n - 1] = 0;
}
static int WarnWeakPc(void)
{
    LaunchPc pc; wchar_t what[1000], msg[2400];
    LaunchDetectPc(g_lv, &g_cfg, &pc);
    if (!LaunchWeakPc(&pc, what, 1000) || !LaunchWeakPcNew(&pc)) return 1;
    WeakPcText(&pc, msg, 2400);
    return Say(g_wnd, msg, APP_TITLE, MB_YESNO | MB_ICONWARNING) == IDYES;
}

static const wchar_t *AfterCrashText(wchar_t *out, int n)
{
    lstrcpynW(out, Tr(L"Your last game crashed.\n\n"
                     L"Start this one as a crash report run? The game then writes extra details, so \"Report a problem\" "
                     L"can show us exactly what went wrong.\n\n"
                     L"This run only: about a third less FPS and Multi-thread rendering off. Your settings stay as they are.\n\n"
                     L"Yes = crash report run\nNo = start normally"), n);
    return out;
}

static void OfferUpdate(HWND w);
static void PlayGame(void);
static const wchar_t RELEASE_PAGE[] = L"https://github.com/Womack1127/KytyPS5-UFC6/releases/latest";      /* GitHub shows the newest full release there, never a test version */
static void BrowserOpen(const wchar_t *url) { ShellExecuteW(g_wnd, L"open", url, NULL, NULL, SW_SHOWNORMAL); }
static void (*g_browser)(const wchar_t *url) = BrowserOpen;              /* the self-test puts its own here */
static void AskAnswer(int answer)
{
    const int from = g_ask, busy = g_updBusy;
    if (!from) return;
    g_ask = 0; g_askKey = -1;
    if (answer == ANS_YES || answer == ANS_NO) { if (g_ro) LaunchAutoReportSay(answer == ANS_YES); else LaunchAutoReportSet(answer == ANS_YES); }      /* --readonly stores nothing */
    Refresh();
    if (answer == ANS_NO || answer == ANS_PAGE) g_browser(RELEASE_PAGE);
    if (g_askUpdate) { g_askUpdate = 0; OfferUpdate(g_wnd); }
    if (answer == ANS_YES && from == ASK_PLAY && (busy || !g_updBusy)) PlayGame();      /* he had pressed PLAY; not when he just took the update instead. One that was on its way before stops PLAY no more than it does without the question */
}
/* What cheats are on, and the launcher's version: goes into reports, English in every language, so no Tr() here. */
static void ReportExtra(wchar_t *extra)   /* 2048 */
{
    int k = _snwprintf(extra, 2048, L"Launcher: %s (%s)\r\nCheats on: ", APP_VER, APP_BUILD), any = 0;
    for (int c = 0; c < NCHEATS && k > 0 && k < 1900; c++)
        if (g_s.want[c]) k += _snwprintf(extra + k, 2048 - k, L"%s%s", any++ ? L", " : L"", CHEATS[c].name);
    if (k > 0 && k < 1990) _snwprintf(extra + k, 2048 - k, L"%s\r\n", any ? L"" : L"none");
    extra[2047] = 0;
}
static void AutoReport(void)              /* the last game has ended: its report goes out by itself, if the player wants that */
{
    static wchar_t extra[2048];
    if (g_demo || g_ro || g_scriptMode || !LaunchAutoReportOn()) return;
    ReportExtra(extra);
    LaunchAutoReport(g_lv, &g_cfg, extra, &g_sess, g_wnd, WM_AUTO_REPORT);
}
static void TryEnded(void)                /* the last game has ended: what it says of a speed-up in testing; before its report and its page */
{
    if (!g_demo && !g_ro && !g_scriptMode) LaunchTryEnded(&g_sess);
}
static void AutoStart(int running)        /* the launcher starts: the question, or the report about a game that ended while the launcher was closed */
{
    if (g_demo || g_ro || g_scriptMode) return;
    TryEnded();
    g_ask = LaunchAutoReportAsk() ? ASK_START : 0;
    if (!running) AutoReport();
}

/* PLAY. The start itself is LaunchStart; the self-test puts its own there. */
static int (*g_start)(const int *v, const LaunchConfig *cfg, wchar_t *msg, int n) = LaunchStart;
static void PlayGame(void)
{
    if (!OfferNvFiles(1, LNV_STREAMLINE)) return;   /* NVIDIA frame generation without NVIDIA's files: fetch them first? */
    /* Never change how the game runs without telling the player: after a crash, ask (1.3.5 hotfix). */
    wchar_t ask[1600];
    if (LaunchAfterCrashPending() && Say(g_wnd,
            AfterCrashText(ask, 1600),
            APP_TITLE, MB_YESNO | MB_ICONQUESTION) == IDNO)
        LaunchSkipAfterCrash();
    if (!WarnWeakPc()) return;
    LaunchTriesAllow(!g_ro && !g_scriptMode);
    g_launchErr = g_start(g_lv, &g_cfg, g_launchMsg, LLAUNCHMSG) != 0; g_launchMsg[LLAUNCHMSG - 1] = 0;
    if (!g_launchErr) ReadSession();
    SetTimer(g_wnd, 5, 1000, NULL);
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
        if (Say(g_wnd, h.a ? Tr(L"Put the controller's buttons back to the default layout?")
                                   : Tr(L"Put the keyboard and mouse back to the default layout?"),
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
        { const int other = LaunchClickSwitch(g_lv, h.a); if (other >= 0 && !g_demo) LaunchSave(other, g_lv[other]); }
        if (!g_demo) LaunchSave(h.a, g_lv[h.a]);
        if (h.a == LO_PRO || h.a == LO_TUNED) RefreshPaths();
        if (h.a == LO_X20) {
            if (!g_demo && !g_ro && !g_scriptMode) {
                if (g_lv[LO_X20]) {
                    wchar_t xm[240] = L"";
                    if (X20Start(&g_cfg, xm, 240) != 0 && xm[0]) {
                        lstrcpynW(g_toast, xm, TOASTMAX); g_toastUntil = GetTickCount() + 5000; SetTimer(g_wnd, 3, 5100, NULL);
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
    case H_UILANG_MENU: ShowUiLangMenu(g_wnd); break;
    case H_ASK:        AskAnswer(h.a); break;
    case H_AUTOREP:                                                      /* off at once; on only through the question, which says what is sent */
        if (g_demo || g_ro) break;
        if (LaunchAutoReportOn()) LaunchAutoReportSet(0); else { g_ask = ASK_ROW; g_askKey = -1; }
        break;
    case H_TRIES:      if (!g_demo && !g_ro && LaunchAutoReportOn()) LaunchTriesSet(!LaunchTriesOn()); break;
    case H_LOOK:       if (!g_demo && !g_ro) LaunchTryLooked(&g_sess, h.a); break;
    case H_AUTOREP_OPEN: if (!g_demo) LaunchAutoReportCopy(&g_cfg, 1); break;
    case H_COLOR_SWATCH:
        g_lv[LO_CTRL_COLOR] = h.a == 0 ? 0 : (int)(0x01000000u | COLOR_SWATCHES[h.a]);
        if (!g_demo) LaunchSave(LO_CTRL_COLOR, g_lv[LO_CTRL_COLOR]);
        break;
    case H_COLOR_PICK: PickCustomColor(g_wnd); break;
    case H_NAME_BOX:
        if (g_editName) break;                                           /* a second click keeps what was typed */
        g_editName = 1; g_nameNo = 0; g_nameHalf = 0;
        LaunchNameCut(g_cfg.userName, g_nameBuf);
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
        static const wchar_t *TITLES[NLPATHS] = {   /*tr*/
            L"Select Emulator Run Folder", L"Select UFC 6 Game Folder",
            L"Select DLSS Folder", L"Select Optimized Shaders Folder",
            L"Select EasySMX X20 Suite Folder"
        };
        wchar_t picked[MAX_PATH];
        if (PickFolder(g_wnd, Tr(TITLES[h.a]), picked, MAX_PATH)) {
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
        if (PlayShut()) { g_ask = ASK_PLAY; g_askKey = -1; } else PlayGame();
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
static void OptText(int i, const int *v, wchar_t *b, int n)   /* in English: it is compared; Tr() where it is shown */
{
    static const wchar_t *const ONOFF[2] = { /*tr*/ L"Off", L"On" };
    const LaunchOpt *o = &LOPTS[i];
    if (i == LO_RES) LaunchResLabel(v[i], v[LO_OUTPUT], b, n);
    else if (i == LO_PRO) lstrcpynW(b, LaunchUpscalerName(v, v[i]), n);
    else if (o->kind == LK_SEG) lstrcpynW(b, o->vals[v[i]], n);
    else if (o->kind == LK_TOGGLE_INV) lstrcpynW(b, ONOFF[!v[i]], n);
    else lstrcpynW(b, ONOFF[v[i] != 0], n);
}
static int AutoText(const LaunchPc *found, const int *a, wchar_t *msg, int n)   /* returns how many settings change */
{
    const LaunchPc &pc = *found;
    int k = _snwprintf(msg, n, Tr(L"This PC:\n  %s, %d MB video memory%s\n  %d CPU threads, %d GB RAM, screen %dx%d\n\n"),
                       pc.gpu[0] ? pc.gpu : Tr(L"graphics card not found"), pc.vramMb, pc.dlss ? L", DLSS" : L"",
                       pc.threads, pc.ramGb, pc.monW, pc.monH);
    int changes = 0;
    for (int i = 0; i < NLOPTS && k > 0 && k < n - 700; i++) {
        if (a[i] == g_lv[i] && !(i == LO_RES && a[LO_OUTPUT] != g_lv[LO_OUTPUT])) continue;
        if (i == LO_DLSS && !a[LO_PRO]) continue;
        if (i == LO_RES && a[LO_PRO]) continue;            /* DLSS sets the 3D size */
        if (i == LO_WINSIZE && !a[LO_WINDOW]) continue;
        wchar_t was[32], now[32]; OptText(i, g_lv, was, 32); OptText(i, a, now, 32);
        if (!wcscmp(was, now)) continue;
        k += _snwprintf(msg + k, n - k, L"  %s: %s  \x2192  %s\n", Tr(LOPTS[i].name), Tr(was), Tr(now));
        changes++;
    }
    if (!changes) k += _snwprintf(msg + k, n - k, Tr(L"Your settings already match this PC.\n"));
    else k += _snwprintf(msg + k, n - k, Tr(L"\nApply these %d changes? Audio, controls, language and game options stay as they are."), changes);
    msg[n - 1] = 0;
    return changes;
}
static void AutoForPc(void)
{
    LaunchPc pc; LaunchDetectPc(g_lv, &g_cfg, &pc);
    int a[NLOPTS]; memcpy(a, g_lv, sizeof a);
    LaunchAutoSettings(&pc, a);
    static wchar_t msg[8192];
    const int changes = AutoText(&pc, a, msg, 8192);
    if (!changes) { Say(g_wnd, msg, Tr(L"Auto for my PC"), MB_OK | MB_ICONINFORMATION); return; }
    if (Say(g_wnd, msg, Tr(L"Auto for my PC"), MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (int i = 0; i < NLOPTS; i++) if (a[i] != g_lv[i]) { g_lv[i] = a[i]; if (!g_demo) LaunchSave(i, a[i]); }
    RefreshPaths();
}

/* The question in front of a report, for a launcher of this version. It comes before the log is read, so it has to be true for every log. */
static void ReportAskText(const wchar_t *version, wchar_t *out, int cap)
{
    const int tester = LaunchVerTest(version) != NULL;
    _snwprintf(out, cap, L"%s%s%s",
        tester ? Tr(L"This is a test version: if your last game wrote speed measurements, they are in the report, too.") : L"", tester ? L"\n\n" : L"",
        Tr(L"This saves a zip in the _Reports folder with:\n"
        L"  - your PC: Windows version, CPU, RAM, graphics card and driver, screen\n"
        L"  - your launcher settings and folders\n"
        L"  - the log of your last game\n\n"
        L"Your Windows user name, PC name and player name are taken out.\n\n"
        L"Then the GitHub issue page opens in your browser: say what happened and drag the zip into it. "
        L"(A free GitHub account is needed to post.)\n\nMake the report?"));
    out[cap - 1] = 0;
}

static void MakeReport(int ask)
{
    if (ask) {
        static wchar_t text[4096];
        ReportAskText(BRAND_VERSION, text, 4096);
        if (Say(g_wnd, text, Tr(L"Report a problem"), MB_YESNO | MB_ICONINFORMATION) != IDYES) return;
    }
    static wchar_t extra[2048]; ReportExtra(extra);
    g_launchErr = LaunchMakeReport(g_lv, &g_cfg, extra, ask, g_launchMsg, LLAUNCHMSG) != 0; g_launchMsg[LLAUNCHMSG - 1] = 0;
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

/* The game crashed while the launcher was open: what to tell the player. */
static void CrashText(wchar_t *out, int n)
{
    wchar_t why[LWHY], adv[LADVICE];
    CrashTwo(why, adv);                                                  /* the cause, and which setting to turn off next: either can be empty */
    _snwprintf(out, n, Tr(L"UFC 6 crashed.\n\n%s%s%s%s"
            L"Send us a report? The launcher collects everything we need by itself (your user name and PC name "
            L"are taken out) and opens the GitHub page to post it. You can also send it to the Dynasty Team Discord "
            L"server.\n\n"
            L"Yes = Report a problem\nNo = not now (the button stays on the Home page)"),
            why, why[0] ? L"\n\n" : L"", adv, adv[0] ? L"\n\n" : L"");
    out[n - 1] = 0;
}

/* Another language: everything that was made ready in the old one is made again. The page itself is drawn from the English
   texts each time, so it follows at once. A message that is already on the Home page stays as it is. */
static void LangChanged(void)
{
    MakeFonts();
    BuildOrder();
    RefreshPaths();
    if (!g_demo) ReadSession();
    Refresh();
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
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *mi = (MEASUREITEMSTRUCT *)lp; SIZE z = { 0, 0 };
        if (wp || mi->CtlType != ODT_MENU || !mi->itemData) break;
        HDC dc = GetDC(w); MenuItemDraw(dc, (const MenuText *)mi->itemData, NULL, 0, &z); ReleaseDC(w, dc);
        mi->itemWidth = z.cx; mi->itemHeight = z.cy;
        return TRUE; }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *)lp;
        if (wp || di->CtlType != ODT_MENU || !di->itemData) break;
        MenuItemDraw(di->hDC, (const MenuText *)di->itemData, &di->rcItem, di->itemState, NULL);
        return TRUE; }
    case WM_CORE: Pull(); Refresh(); return 0;
    case WM_UPDATE_FOUND:
        g_updAvail = 1;
        Refresh();
        if (g_ask) g_askUpdate = 1; else OfferUpdate(w);                 /* one question after the other */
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
        Say(w, lp == 2 ? Tr(L"The downloaded update is not the file that GitHub lists (its checksum is different), so it was "
                                 L"deleted and nothing was changed. Try again later. If it happens again, please report it on "
                                 L"github.com/Womack1127/KytyPS5-UFC6.")
                     : lp == 1 ? Tr(L"GitHub lists no checksum for this update, so the launcher cannot check it and changed nothing. You can "
                                 L"get it from github.com/Womack1127/KytyPS5-UFC6/releases instead.")
                     : Tr(L"The update could not be downloaded or unpacked. You can get it from "
                       L"github.com/Womack1127/KytyPS5-UFC6/releases instead."), APP_TITLE, MB_OK | MB_ICONWARNING);
        Refresh();
        return 0;
    case WM_AUTO_REPORT:
        if (!LaunchRunning()) Refresh();                                 /* how it went stands in Settings; no repaint beside a game (WM_TIMER 5) */
        return 0;
    case WM_CLOSE:
        g_askUpdate = 0; AskAnswer(ANS_CLOSE);                           /* the window closed without an answer: the next start asks again */
        break;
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
            lstrcpynW(g_toast, LOWORD(lp) == 2 ? Tr(L"NVIDIA's frame generation files are in the dlss folder. Ready to play.")
                                               : Tr(L"NVIDIA's DLSS file is in the dlss folder. Ready to play."), TOASTMAX);
            g_toastUntil = GetTickCount() + 5000; SetTimer(w, 3, 5100, NULL);
        } else if (LOWORD(lp) == 2) {
            static const wchar_t *const WHY[6] = {   /*tr*/
                L"", L"The download is not NVIDIA's package: it is damaged, or NVIDIA changed it.",
                L"Windows could not unpack NVIDIA's package.", L"A file in NVIDIA's package is missing or not as expected.",
                L"Could not write into the dlss folder beside the launcher. Put the launcher in a folder you can write to (not Program Files).",
                L"Could not download NVIDIA's Streamline package. Check your internet connection." };
            wchar_t text[1800];
            _snwprintf(text, 1800, Tr(L"%s\n\nYou can try again, or get the package yourself from github.com/NVIDIA-RTX/Streamline/releases "
                                  L"(version 2.14.16) and copy the sl.*.dll files and nvngx_dlssg.dll from its bin\\x64 folder into the dlss folder."),
                       Tr(WHY[HIWORD(lp) <= 5 ? HIWORD(lp) : 5]));
            text[1799] = 0;
            Say(w, text, APP_TITLE, MB_OK | MB_ICONWARNING);
        } else {
            Say(w, Tr(L"Could not download nvngx_dlss.dll from NVIDIA.\n\nCheck your internet connection and try again, or get it from "
                           L"github.com/NVIDIA/DLSS (lib\\Windows_x86_64\\rel) and choose its folder with Browse..."),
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
        const int tip = TipAt(g_mx, g_my); g_mx = p.x; g_my = p.y;
        if (over != g_over || tip != TipAt(g_mx, g_my)) { g_over = over; Refresh(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 }; TrackMouseEvent(&t);
        return 0; }
    case WM_MOUSELEAVE:
        if ((g_over >= 0 || TipAt(g_mx, g_my) >= 0) && !g_dragThumb && g_dragOpt < 0) { g_over = -1; g_mx = g_my = -1; Refresh(); }
        g_mx = g_my = -1;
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
            if (h.kind == H_LOOK && m == WM_LBUTTONDBLCLK) break;        /* "Undo" can stand where "Yes" stood: a second click must not take the first one back */
            if (h.kind == H_ASK && m == WM_LBUTTONDBLCLK) break;         /* two quick clicks on the row in Settings or on PLAY: the second one must not be a yes that nobody has read */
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
        if (g_ask) return 0;
        int maxS = g_contentH - g_viewH; if (maxS < 0) maxS = 0;
        g_scroll -= GET_WHEEL_DELTA_WPARAM(wp) * S(90) / WHEEL_DELTA;
        if (g_scroll < 0) g_scroll = 0; if (g_scroll > maxS) g_scroll = maxS;
        Refresh(); return 0; }
    case WM_CHAR:
        if (g_editName) {
            wchar_t ch = (wchar_t)wp;
            if (ch == L'\r') CommitUserName();
            else if (ch == 27) g_editName = 0;
            else if (ch == L'\b') { LaunchNameBack(g_nameBuf, &g_nameHalf); g_nameNo = 0; }
            else if (ch >= 32 && ch != 127) g_nameNo = !LaunchNameType(g_nameBuf, &g_nameHalf, ch);   /* 127: Ctrl+Backspace */
            Refresh();
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (g_ask) {                                                     /* Esc answers nothing. Enter and Space only press the button that Tab went to */
            const wchar_t *label[3]; int answer[3]; const int nb = AskButtons(label, answer);
            const int back = wp == VK_LEFT || wp == VK_UP || (wp == VK_TAB && GetKeyState(VK_SHIFT) < 0);
            if (wp == VK_ESCAPE) AskAnswer(ANS_CLOSE);
            else if (back || wp == VK_TAB || wp == VK_RIGHT || wp == VK_DOWN) { g_askKey = g_askKey < 0 ? (back ? nb - 1 : 0) : (g_askKey + (back ? nb - 1 : 1)) % nb; Refresh(); }
            else if ((wp == VK_RETURN || wp == VK_SPACE) && g_askKey >= 0 && !(lp & (1 << 30))) AskAnswer(answer[g_askKey]);
            return 0;
        }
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
        else if (wp == 5) { if (!LaunchRunning()) { KillTimer(w, 5); ReadSession(); TryEnded(); Refresh(); AutoReport();
            /* The game crashed while the launcher was open: say so at once and offer the report (1.3.5 hotfix). */
            wchar_t ask[4096]; CrashText(ask, 4096);
            if (g_sess.exitKnown && g_sess.exitCode && Say(w, ask,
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

/* ---- every page without a window: --pages makes pictures of them, the self-test reads their texts
   Made-up data as in --demo, plus the states a player meets: first start, a crash, missing files, an update ... */
static void TourStart(void)
{
    if (g_tourAuto) LaunchAutoReportTest(g_tourAuto = 0);
    g_ask = 0; g_askKey = -1; g_askUpdate = 0;
    ZeroMemory(&g_s, sizeof g_s); ZeroMemory(&g_sess, sizeof g_sess);
    for (int i = 0; i < NLOPTS; i++) g_lv[i] = LOPTS[i].def;
    g_demo = 1; g_ro = 0; g_scroll = 0; g_over = -1; g_advOpen = 0; g_cheatsOpen = 0; g_editName = 0; g_nameNo = 0; g_dlssBusy = 0; g_nvPct = -1; g_nvStep = 0; g_nvNeed = 0;
    g_updAvail = g_updBusy = 0; g_launchMsg[0] = 0; g_launchErr = 0; g_gameNoInfo = 0; g_toast[0] = 0; g_ctlNote[0] = 0; g_ctlTab = 0; g_capture = -1;
    LaunchControlsDefault(&g_ctl);
    DemoData();
}

/* The settings and folders of a real start whose folders are not there: the texts come from the code a player's start uses. */
static void TourFolders(int pro)
{
    g_lv[LO_PRO] = pro; g_s.game = G_NONE;
    lstrcpynW(g_cfg.gameDir, L"", MAX_PATH);
    LaunchValidatePaths(g_lv, &g_cfg, &g_pstat);
}

static void TourCrash(const char *log, unsigned ran, int code)
{
    g_s.game = G_NONE;
    for (int c = 0; c < NCHEATS; c++) g_s.want[c] = 0;
    g_sess.exitKnown = 1; g_sess.exitCode = code; g_sess.ran = LRISK_SAVED | ran;
    if (log) g_sess.hint = LaunchCrashReason(log, g_sess.why, LWHY);
}

/* Makes state i ready and says its name, NULL = there is no such state. over: something may lie on the page. */
static const char *TourPage(int i, int *over)
{
    static const char NVLOG[] = "--- Error ---\nCould not find suitable device:\nNVIDIA GeForce GTX 1060 6GB: meshShader is not supported\n";
    TourStart(); *over = 0; g_page = PAGE_SETTINGS; g_setTab = LTAB_GRAPHICS;
    switch (i) {
    case 0:  g_page = PAGE_PLAY; return "home-demo";
    case 1:  g_page = PAGE_PLAY; g_s.game = G_NONE; g_sess.upMode = LUP_KEPT; g_lv[LO_ONLINE] = 1; return "home-ready";
    case 2:  g_page = PAGE_PLAY; TourFolders(0); g_pstat.itemOk[LPATH_RUN] = 1; g_sess.timestamp[0] = g_sess.logName[0] = g_sess.logFile[0] = 0;
             lstrcpynW(g_pstat.summary, Tr(L"Choose your UFC 6 game folder (the one with eboot.bin) to play."), LPATHSUM); return "home-first-start";
    case 3:  g_page = PAGE_PLAY; TourFolders(1); g_demo = 0; for (int k = 0; k < NLPATHS; k++) g_pstat.itemOk[k] = k != LPATH_DLSS; g_nvNeed = LNV_DLSS; return "home-dlss-missing";
    case 4:  g_page = PAGE_PLAY; g_s.game = G_NONE; g_dlssBusy = 2; g_nvPct = 42; g_lv[LO_PRO] = 0; g_lv[LO_OUTPUT] = OUT_1440; return "home-download";
    case 5:  g_page = PAGE_PLAY; TourFolders(2); return "home-files-missing";
    case 6:  g_page = PAGE_PLAY; g_s.game = G_NONE; wcscpy(g_gameVer, L"01.004.000"); g_gameNoInfo = 1; g_lv[LO_BASEUP] = 1;
             _snwprintf(g_launchMsg, LLAUNCHMSG, Tr(L"Started %s with %d patches%s. Log: _Logs\\%s_play.log%s"), L"kyty_emulator.exe", 61, Tr(L" and FSR (this graphics card cannot run DLSS)"),
                        L"20261206_134200", Tr(L". Crash report run (this run only): slower, Multi-thread rendering off; your settings are unchanged"));
             return "home-old-game";
    case 7:  g_page = PAGE_PLAY; g_s.game = G_DENIED; g_gameNoInfo = 2; g_launchErr = 1; g_sess.upMode = LUP_BASE;
             _snwprintf(g_launchMsg, LLAUNCHMSG, Tr(L"Only %.1f GB of memory is left for programs (RAM + paging file); the game needs about 14 GB. "
                       L"Set a custom paging file of at least 16384 MB (Advanced system settings > Performance > Virtual memory; "
                       L"System managed is often too small) and restart Windows, or click PLAY again to try anyway."), 9.5);
             return "home-other-game";
    case 8:  g_page = PAGE_PLAY; TourCrash("--- Error ---\nvkAllocateMemory returned vk::Result::eErrorOutOfDeviceMemory\n", LRISK_FG | LRISK_DLSS, 1); return "home-crash-memory";
    case 9:  g_page = PAGE_PLAY; TourCrash("", LRISK_BASEUP, 0x40000015); g_lv[LO_BASEUP] = 1; return "home-crash-unknown";
    case 10: g_page = PAGE_PLAY; TourCrash(NVLOG, 0, 3); return "home-crash-card";
    case 11: g_page = PAGE_PLAY; TourCrash(NULL, 0, 0); g_sess.selfExit = 1; LaunchSelfExitText(1, g_sess.why, LWHY); return "home-closed-itself";
    case 12: g_page = PAGE_PLAY; TourCrash("fork-draws: the second drawing thread does not come back (x)\n--- Error ---\nx\n", 0, 5); return "home-crash-stuck";
    case 13: g_page = PAGE_PLAY; g_s.game = G_STARTING; g_updAvail = 1; wcscpy(g_updTag, L"v1.3.7-test12-AMD"); *over = 1; g_toastUntil = GetTickCount() + 60000;
             lstrcpynW(g_toast, Tr(L"\"%s\" could not be written into the game. Trying again; if it stays, start this tool as administrator."), TOASTMAX); return "home-update-message";
    case 14: g_setTab = LTAB_DISPLAY; return "settings-display";
    case 15: g_setTab = LTAB_DISPLAY; g_lv[LO_PRO] = 0; g_lv[LO_WINDOW] = 1; g_lv[LO_OUTPUT] = OUT_2160; g_lv[LO_GPU] = 0; g_s.game = G_NONE; return "settings-display-window";
    case 16: return "settings-graphics";
    case 17: g_lv[LO_PRO] = 0; g_lv[LO_FG] = 0; g_s.game = G_OTHER_VERSION; return "settings-graphics-off";
    case 18: g_lv[LO_PRO] = 2; g_lv[LO_FG] = 1; g_lv[LO_BASEUP] = 1; g_sess.upMode = LUP_KEPT; return "settings-graphics-fsr";
    case 19: g_demo = 0; g_dlssBusy = 2; g_nvStep = 1; return "settings-graphics-download";
    case 20: g_setTab = LTAB_AUDIO; return "settings-audio";
    case 21: g_setTab = LTAB_CONTROLS; g_lv[LO_CTRL_COLOR] = 0; return "settings-controls";
    case 22: g_setTab = LTAB_GAME; return "settings-game";
    case 23: g_setTab = LTAB_ADVANCED; return "settings-advanced";
    case 24: g_setTab = LTAB_ADVANCED; g_advOpen = 1; return "settings-advanced-open";
    case 25: g_setTab = LTAB_ADVANCED; TourFolders(1); g_demo = 0; return "settings-advanced-missing";
    case 26: g_setTab = LTAB_ADVANCED; TourFolders(0); g_cfg.dlssDir[0] = 0; LaunchValidatePaths(g_lv, &g_cfg, &g_pstat); return "settings-advanced-off";
    case 27: g_page = PAGE_CONTROLS; return "controls-keyboard";
    case 28: g_page = PAGE_CONTROLS; g_ctlTab = 1; LaunchPadAssign(&g_ctl, 0, "East"); LaunchPadAssign(&g_ctl, 4, "Paddle2"); LaunchPadAssign(&g_ctl, 5, "Misc"); return "controls-controller";
    case 29: g_page = PAGE_CONTROLS; LaunchKeyAssign(&g_ctl, 0, L"Space"); LaunchKeyAssign(&g_ctl, 6, L"Mouse:Right"); LaunchKeyAssign(&g_ctl, 7, L"Keypad Enter"); LaunchKeyAssign(&g_ctl, 8, L"");
             g_capture = 2; g_ctl.mouseSpeed = 3;
             lstrcpynW(g_ctlNote, Tr(L"F1, F2, F3, F7, F9 and F11 belong to the engine. Press another key, or Esc to cancel."), 400); return "controls-keyboard-changed";
    case 30: case 31: case 32: case 33: {
             static const char *const NAME[4] = { "cheats-training", "cheats-career", "cheats-economy", "cheats-fight" };
             g_page = i - 30; g_cheatsOpen = 1; return NAME[i - 30]; }
    case 34: g_page = 1; g_cheatsOpen = 1; g_s.game = G_NONE; for (int c = 0; c < NCHEATS; c++) { g_s.state[c] = c & 1 ? ST_NOGAME : ST_WAIT; g_s.want[c] = 1; } return "cheats-waiting";
    case 35: g_page = PAGE_MOVES; g_cheatsOpen = 1; return "moves";
    case 36: g_page = PAGE_MOVES; g_cheatsOpen = 1; g_s.namesVerified = 0; g_s.moves = M_SEARCHING; g_s.searchedMB = 1234; return "moves-searching";
    case 37: g_page = PAGE_MOVES; g_cheatsOpen = 1; g_s.moves = M_NOTFOUND; return "moves-not-found";
    case 38: g_page = PAGE_MOVES; g_cheatsOpen = 1; g_s.moves = M_IDLE; return "moves-start";
    case 39: g_page = PAGE_MOVES; g_cheatsOpen = 1; g_s.moves = M_IDLE; g_s.game = G_NONE; return "moves-no-game";
    case 40: g_page = PAGE_MOVES; g_s.namesVerified = 0; return "moves-guessed";
    case 41: g_ro = 1; g_setTab = LTAB_DISPLAY; return "settings-read-only";
    case 42: g_page = PAGE_PLAY; *over = 1; LaunchAutoReportTest(g_tourAuto = 3); g_ask = ASK_START; return "home-question-reports";
    case 43: g_setTab = LTAB_ADVANCED; LaunchAutoReportTest(g_tourAuto = 1); return "settings-advanced-reports-on";
    case 44: g_setTab = LTAB_ADVANCED; LaunchAutoReportTest(g_tourAuto = 2); return "settings-advanced-reports-off";
    case 45: g_setTab = LTAB_GAME; g_editName = 1; g_nameNo = 1; wcscpy(g_nameBuf, L"WWWWWWWWWWWWWWWW"); return "settings-game-name-full";   /* the widest name, and one letter more was typed */
    case 46: g_setTab = LTAB_ADVANCED; LaunchAutoReportTest(g_tourAuto = 1); LaunchTriesSet(0); return "settings-advanced-tries-off";
    case 47: g_page = PAGE_PLAY; TourCrash("", LRISK_MT, 0xC0000005); g_sess.tryOff = 1; return "home-crash-try";
    case 48: g_page = PAGE_PLAY; TourCrash("fork-draws: the second drawing thread does not come back (x)\n--- Error ---\nx\n", LRISK_MT, 5); g_sess.tryOff = 1; return "home-crash-try-cause";
    case 49: g_page = PAGE_PLAY; g_s.game = G_NONE; g_sess.tryOff = 1; return "home-try-end-not-seen";
    case 50: g_page = PAGE_PLAY; g_s.game = G_NONE; g_sess.upMode = LUP_KEPT; g_sess.tryLook = 1; return "home-try-picture";
    case 51: g_page = PAGE_PLAY; g_s.game = G_NONE; g_sess.upMode = LUP_KEPT; g_sess.tryLook = 2; return "home-try-picture-wrong";
    case 52: g_setTab = LTAB_CONTROLS; g_lv[LO_ONLINE] = 1; g_lv[LO_TWO_PLAYERS] = LTWO_OFF; return "settings-controls-online";
    case 53: g_setTab = LTAB_CONTROLS; g_lv[LO_ONLINE] = 1; g_lv[LO_TWO_PLAYERS] = LTWO_NEVER; return "settings-controls-online-one-player";
    case 54: g_setTab = LTAB_CONTROLS; g_lv[LO_TWO_PLAYERS] = LTWO_ON; g_lv[LO_PLAYER1] = 1; return "settings-controls-keyboard-player";
    case 55: g_page = PAGE_PLAY; g_s.game = G_NONE; LaunchAutoReportTest(g_tourAuto = 2); return "home-reports-off";
    case 56: g_page = PAGE_PLAY; g_s.game = G_NONE; *over = 1; LaunchAutoReportTest(g_tourAuto = 2); g_ask = ASK_PLAY; return "home-play-reports-off";
    case 57: g_setTab = LTAB_ADVANCED; *over = 1; LaunchAutoReportTest(g_tourAuto = 2); g_ask = ASK_ROW; return "settings-question-reports";
    case 58: g_page = PAGE_PLAY; TourCrash("", LRISK_MT, (int)0xCFFFFFFFu); LaunchExitReason(0xCFFFFFFFul, g_sess.why, LWHY); g_sess.hint = LHINT_SAID; return "home-window-no-answer";
    }
    TourStart();
    return NULL;
}

/* Draws the page into the buffer, at this width and as high as all of it needs. */
static void TourDraw(int width)
{
    MakeBuffer(width, S(760)); Render();
    MakeBuffer(width, Max(S(760), g_contentH + S(HEAD) + S(20) + S(STRIP) + S(12)));
    if (g_seen) { for (int i = 0; i < g_nseen; i++) free(g_seen[i].text); g_nseen = 0; g_owner = g_owners = 0; }
    Render();
}

/* Data of the made-up PC, not texts of the launcher: they are the same in every language. */
static const wchar_t *const TOUR_DATA[] = {
    L"C:\\Users\\Demo\\kyty-ufc6\\run", L"E:\\Games\\UFC 6", L"E:\\Games\\UFC6-Kyty\\dlss", L"OctagonChamp", L"WWWWWWWWWWWWWWWW", L"20261206_134200_play.log", L"20261206_134200",
    L"NVIDIA GeForce RTX 3090", L"NVIDIA GeForce GTX 1060 6GB", L"meshShader is not supported", L"v1.3.7-test12-AMD", L"0x40000015", L"0x00000001", L"0x00000003", L"0x00000005",
    L"kyty_emulator.exe", L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll", L"nvngx_dlssg.dll", L"Some notes", L"(test)", APP_VER };

/* In the test language: whether a text has two English letters side by side that did not come through Tr(). Data and the
   texts of lang\\kept.txt are taken out first. rest: what was found. */
static int Unmarked(const wchar_t *text, wchar_t *rest, int n)
{
    static wchar_t b[8192];
    lstrcpynW(b, text, 8192);
    for (int kept = 0; kept < 2; kept++)
        for (int i = 0; ; i++) {
            const wchar_t *t = kept ? UiLangKept(i) : i < (int)(sizeof TOUR_DATA / sizeof TOUR_DATA[0]) ? TOUR_DATA[i] : NULL;
            if (!t) break;
            const int len = lstrlenW(t);
            for (wchar_t *p = b; (p = wcsstr(p, t)) != NULL; p += len) {
                /* whole words only: "On" must not hide in "Only" */
                if ((p > b && iswalnum(p[-1]) && iswalnum(t[0])) || (iswalnum(p[len]) && iswalnum(t[len - 1]))) { p -= len - 1; continue; }
                for (int k = 0; k < len; k++) p[k] = 1;
            }
        }
    for (wchar_t *p = b; *p; p++)
        if (((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z')) && ((p[1] >= L'a' && p[1] <= L'z') || (p[1] >= L'A' && p[1] <= L'Z'))) {
            for (wchar_t *q = b; *q; q++) if (*q == 1) *q = L'~';
            lstrcpynW(rest, b, n); return 1;
        }
    return 0;
}

/* What is wrong with the page that was just drawn, one line each into f (may be NULL). found[]: how many texts bypass Tr()
   (test language only), lie on one another or outside, are cut without a sign, are shortened with "...". */
enum { FOUND_ENGLISH, FOUND_OVERLAP, FOUND_CUT, FOUND_SHORT, NFOUND };
static void TourLine(FILE *f, const char *page, const char *what, const wchar_t *a, const wchar_t *b)
{
    if (!f) return;
    fprintf(f, "%s: %s: ", page, what); WriteUtf8(f, a);
    if (b) { fputs("  |  ", f); WriteUtf8(f, b); }
    fputs("\r\n", f);
}
static void TourCheck(const char *page, int width, int over, int found[NFOUND], FILE *f)
{
    wchar_t rest[300];
    for (int i = 0; i < g_nseen; i++) {
        const Seen &a = g_seen[i];
        if (!a.text) {
            if (!over && a.r.left >= S(RAIL) - S(60) && a.r.right > S(RAIL) && (a.r.left < S(RAIL) + S(20) || a.r.right > width - S(15))) {
                found[FOUND_OVERLAP]++; TourLine(f, page, "a control reaches out of the page, before the text", i + 1 < g_nseen && g_seen[i + 1].text ? g_seen[i + 1].text : L"", NULL); }
            continue;
        }
        int icon = a.text[0] >= 0xE000 && a.text[0] < 0xF900;            /* a picture of the icon font */
        if (icon) continue;
        if (UiLangGet() == UILANG_TEST && Unmarked(a.text, rest, 300)) { found[FOUND_ENGLISH]++; TourLine(f, page, "not translated", a.text, rest); }
        if (a.cut == 2) { found[FOUND_CUT]++; TourLine(f, page, "cut without a sign", a.text, NULL); }
        if (a.cut == 1) { found[FOUND_SHORT]++; TourLine(f, page, Flex() ? "shortened, all of it under the mouse" : "shortened", a.text, NULL); }
        if (a.r.left < 0 || a.r.right > width || (!over && a.r.left >= S(RAIL) && (a.r.left < S(RAIL) + S(20) || a.r.right > width - S(15)))) { found[FOUND_OVERLAP]++; TourLine(f, page, "outside the page", a.text, NULL); }
        for (int k = 0; k < g_nseen && !over; k++) {
            const Seen &b = g_seen[k]; RECT r;
            if (k == i || b.owner == a.owner || (b.text && k < i)) continue;   /* two texts once, a text and a control always */
            if (IntersectRect(&r, &a.r, &b.r) && r.right - r.left > S(1) && r.bottom - r.top > S(3)) {
                found[FOUND_OVERLAP]++; TourLine(f, page, b.text ? "on another text" : "under a control", a.text, b.text);
            }
        }
    }
}

static int SavePng(const wchar_t *path)
{
    static const CLSID PNG = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    Bitmap b(g_w, g_h, g_w * 4, PixelFormat32bppRGB, (BYTE *)g_bits);
    return b.Save(path, &PNG, NULL) == Ok;
}

/* The message boxes that can be asked for without a game, a download or an update. */
static FILE *g_tourFile; static int g_tourSaid, g_tourEnglish;
static void TourSaid(const wchar_t *text, const wchar_t *title)
{
    wchar_t rest[300];
    g_tourSaid++;
    if (UiLangGet() == UILANG_TEST && (Unmarked(text, rest, 300) || (wcscmp(title, APP_TITLE) && Unmarked(title, rest, 300)))) { g_tourEnglish++; TourLine(g_tourFile, "message box", "not translated", text, rest); }
    if (g_tourFile) { fputs("----\r\n[", g_tourFile); WriteUtf8(g_tourFile, title); fputs("]\r\n", g_tourFile); WriteUtf8(g_tourFile, text); fputs("\r\n", g_tourFile); }
}
static void TourMessages(void)
{
    wchar_t b[4096]; LaunchPc pc; LaunchSession s;
    TourStart(); g_say = TourSaid; g_demo = 1;
    Hot h; ZeroMemory(&h, sizeof h); h.kind = H_CTL_RESET;
    for (h.a = 0; h.a < 2; h.a++) Click(h, 0);
    g_demo = 0;
    for (int k = 0; k < 3; k++) Proc(NULL, WM_UPDATE_READY, 0, k);
    for (int k = 1; k < 6; k++) Proc(NULL, WM_DLSS_DONE, 0, MAKELPARAM(2, k));
    Proc(NULL, WM_DLSS_DONE, 0, MAKELPARAM(1, 5));
    g_demo = 1;
    MakeReport(1);
    AfterCrashText(b, 4096); TourSaid(b, APP_TITLE);
    for (int k = 0; k < 4; k++) { NvFilesText(k & 1 ? LNV_STREAMLINE : LNV_DLSS, k > 1, b, 4096); TourSaid(b, APP_TITLE); }
    UpdateText(L"v1.3.7-test12-AMD", APP_VER, L"Some notes", b, 4096); TourSaid(b, APP_TITLE);
    ZeroMemory(&pc, sizeof pc); wcscpy(pc.gpu, L"NVIDIA GeForce GTX 1060 6GB"); pc.vramMb = 6144; pc.ramGb = 12; pc.threads = 6;
    WeakPcText(&pc, b, 4096); TourSaid(b, APP_TITLE);
    pc.gpu[0] = 0; WeakPcText(&pc, b, 4096); TourSaid(b, APP_TITLE);
    wcscpy(pc.gpu, L"NVIDIA GeForce RTX 3090"); pc.vendor = 0x10DE; pc.vramMb = 24576; pc.dlss = 1; pc.ramGb = 64; pc.threads = 16; pc.monW = 2560; pc.monH = 1440;
    int a[NLOPTS]; memcpy(a, g_lv, sizeof a); LaunchAutoSettings(&pc, a); AutoText(&pc, a, b, 4096); TourSaid(b, Tr(L"Auto for my PC"));
    memcpy(g_lv, a, sizeof a); AutoText(&pc, a, b, 4096); TourSaid(b, Tr(L"Auto for my PC"));
    TourCrash("--- Error ---\nvkQueueSubmit returned vk::Result::eErrorDeviceLost\n", LRISK_MT, 3); CrashText(b, 4096); TourSaid(b, APP_TITLE);
    /* why a game closed and what to try next: every answer, one per line */
    static const char *const LOG[] = {
        "Could not find suitable device:", "Unable to find a compatible Vulkan Driver", "failed to create buffer in the PC's memory: ErrorOutOf", "failed to create buffer: ErrorOutOf",
        "ErrorOutOfDeviceMemory", "ErrorDeviceLost", "Archive does not contain eboot.bin", "Failed to apply game cheat", "FG: starting AMD's", "Streamline: starting",
        "DLSS: starting NVIDIA's DLSS", "FSR: starting AMD's FSR", "Upscaler without PS5 Pro mode: on\nDLSS: starting NVIDIA's DLSS", "Upscaler without PS5 Pro mode: on\nFSR: starting AMD's FSR",
        "Upscaler without PS5 Pro mode: not found\nDLSS: starting NVIDIA's DLSS", "Upscaler without PS5 Pro mode: not found\nFSR: starting AMD's FSR",
        "fork-draws: the x does not come back", "draw-packet: thread=second", "draw-packet: thread=gpu" };
    int k = 0; b[0] = 0;
    for (int i = 0; i < (int)(sizeof LOG / sizeof LOG[0]); i++) {
        wchar_t why[LWHY]; LaunchCrashReason(LOG[i], why, LWHY);
        k += lstrlenW(lstrcpynW(b + k, why, 4000 - k)); if (k < 4000) b[k++] = L'\n'; b[k] = 0;
        if (k > 3000 || i + 1 == (int)(sizeof LOG / sizeof LOG[0])) { TourSaid(b, APP_TITLE); k = 0; b[0] = 0; }
    }
    ZeroMemory(&s, sizeof s); s.exitKnown = 1; s.exitCode = 1;
    for (int i = -2; i < 24; i++) {
        const unsigned bit = i < 10 ? i < 0 ? 0 : 1u << i : 1u << (i - 11);
        wchar_t adv[LADVICE];
        s.ran = LRISK_SAVED | bit; s.hint = i == -2 ? LHINT_VRAM : LHINT_LADDER;
        LaunchCrashAdvice(&s, i < 10 ? s.ran | (i == -1 ? LRISK_CHEATS : 0) : i == 10 ? LRISK_GEAR : 0, adv, LADVICE);
        k += lstrlenW(lstrcpynW(b + k, adv, 4000 - k)); if (k < 4000) b[k++] = L'\n'; b[k] = 0;
        if (k > 3000 || i == 23) { TourSaid(b, APP_TITLE); k = 0; b[0] = 0; }
    }
    LaunchExitReason(0xC0000135ul, b, LWHY); TourSaid(b, APP_TITLE); LaunchExitReason(0xCFFFFFFFul, b, LWHY); TourSaid(b, APP_TITLE); LaunchSelfExitText(0, b, LWHY); TourSaid(b, APP_TITLE);
    for (int c = 0; c < NCHEATS; c++) TourSaid(Tr(CHEATS[c].name), APP_TITLE);
    for (int i = 0; i < NLPADIN; i++) TourSaid(Tr(LPADIN[i].label), APP_TITLE);
    for (int i = 0; i < 30; i++) TourSaid(Tr(LLANG_NAME[i]), APP_TITLE);
    g_say = NULL;
    TourStart();
}

/* --pages <folder> [--lang <code>] [--width <n>] [--dpi <n>]: a PNG file of every page, and report.txt with what is cut,
   shortened or on top of another text, and with the message boxes, and screen.txt with every
   text that was drawn. Exit code: 0 = no text is cut, covered or (test
   language) untranslated, 1 = see report.txt, 2 = could not write. */
static int MakePages(const wchar_t *folder, int width)
{
    wchar_t path[MAX_PATH];
    int found[NFOUND] = { 0 }, n = 0, over = 0, failed = 0;
    CreateDirectoryW(folder, NULL);
    _snwprintf(path, MAX_PATH, L"%s\\report.txt", folder); path[MAX_PATH - 1] = 0;
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 2;
    _snwprintf(path, MAX_PATH, L"%s\\screen.txt", folder); path[MAX_PATH - 1] = 0;
    FILE *all = _wfopen(path, L"wb");
    g_seen = (Seen *)calloc(MAXSEEN, sizeof *g_seen);
    for (const char *name; (name = TourPage(n, &over)) != NULL; n++) {
        TourDraw(width);
        _snwprintf(path, MAX_PATH, L"%s\\%02d-%S.png", folder, n, name); path[MAX_PATH - 1] = 0;
        failed |= !SavePng(path);
        TourCheck(name, width, over, found, f);
        for (int i = 0; all && i < g_nseen; i++) if (g_seen[i].text) { fprintf(all, "%s: ", name); WriteUtf8(all, g_seen[i].text); fputs("\r\n", all); }
    }
    if (all) fclose(all);
    g_tourFile = f; TourMessages(); g_tourFile = NULL;
    fprintf(f, "----\r\n%d pages %d wide: %d texts not translated%s, %d on top of another or outside, %d cut without a sign, %d shortened%s\r\n",
            n, width, found[FOUND_ENGLISH] + g_tourEnglish, UiLangGet() == UILANG_TEST ? "" : " (only the test language knows)", found[FOUND_OVERLAP], found[FOUND_CUT], found[FOUND_SHORT], Flex() ? " (all of it under the mouse)" : " (as before there were languages)");
    fclose(f);
    return failed ? 2 : found[FOUND_ENGLISH] + g_tourEnglish + found[FOUND_OVERLAP] + found[FOUND_CUT] ? 1 : 0;
}

/* ---- the report is English in every language: the self-test writes real ones, as the button does, and compares them */
static char *ReadAll(const wchar_t *path)
{
    FILE *f = NULL;
    for (int i = 0; i < 20 && !(f = _wfopen(path, L"rb")) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; i++) Sleep(100);   /* a virus scanner may hold a new file */
    char *b = f ? (char *)calloc(1, 1 << 18) : NULL;
    if (b) fread(b, 1, (1 << 18) - 1, f);
    if (f) fclose(f);
    return b;
}
/* Report n into a folder of its own (root and a letter): Windows can remove a folder late, and a report's folder is named by the
   second, so two in the same place could meet. Gives its report.txt without the time in the first line and with the same letter
   for every n, and the address of the form. 0 = not written. */
static int OneReport(const wchar_t *root, int n, char **report, char **address)
{
    wchar_t dir[MAX_PATH], p[MAX_PATH], sub[MAX_PATH]; char mark[64]; WIN32_FIND_DATAW fd;
    _snwprintf(dir, MAX_PATH, L"%s%c", root, L'a' + n); dir[MAX_PATH - 1] = 0;
    CreateDirectoryW(dir, NULL);
    TourStart(); lstrcpynW(g_cfg.runDir, dir, MAX_PATH);
    wcscpy(g_cfg.userName, L"Zqxvy");                                    /* no report may have it */
    MakeReport(0);
    *report = *address = NULL;
    _snwprintf(p, MAX_PATH, L"%s\\_Reports\\_issue_url.txt", dir); p[MAX_PATH - 1] = 0;
    *address = ReadAll(p); DeleteFileW(p);
    _snwprintf(p, MAX_PATH, L"%s\\_Reports\\UFC6-Report-*", dir); p[MAX_PATH - 1] = 0;
    HANDLE h = FindFirstFileW(p, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        _snwprintf(sub, MAX_PATH, L"%s\\_Reports\\%s", dir, fd.cFileName); sub[MAX_PATH - 1] = 0;
        _snwprintf(p, MAX_PATH, L"%s\\report.txt", sub); p[MAX_PATH - 1] = 0;
        *report = ReadAll(p); DeleteFileW(p);
        _snwprintf(p, MAX_PATH, L"%s\\play.log", sub); p[MAX_PATH - 1] = 0; DeleteFileW(p);
        RemoveDirectoryW(sub);
    }
    _snwprintf(p, MAX_PATH, L"%s\\_Reports", dir); p[MAX_PATH - 1] = 0; RemoveDirectoryW(p); RemoveDirectoryW(dir);   /* one that stays harms nobody */
    if (*report) {
        for (char *c = *report; *c && *c != '\n'; c++) if (*c >= '0' && *c <= '9') *c = '0';
        _snprintf(mark, 64, "%S", wcsrchr(root, L'\\') + 1); mark[63] = 0;
        for (char *c = *report; (c = strstr(c, mark)) != NULL; ) { c += strlen(mark); if (*c) *c = '#'; }
    }
    return *report && *address && strstr(*report, "SETTINGS") && strstr(*address, "&settings=") && strstr(*address, "&error=");
}
/* The measuring lines in the address after a crash. How many fit goes by how long this PC's names are (IssueUrl): the three and which
   ones are left out, or only how many; else where they are; nothing only when that has no room either. */
static int MeasuresInAddress(const char *url)
{
    static const char FIELD[] = "&measure=gt-where%3A%20first%3D21.9%20wait%3D18.8%20cpu%3D89%20%7C%20regs%3D8.1%20%7C%20idle%3D9.0%20card%3D0.7%20cap%3D0.0%20other%3D1.8%20%7C%20draws%3D1816%20disp%3D322%20fps%3D54%20looks%3D2670%0A"
        "gt-cache%3A%20cache%3D38.0%20buffers%3D15.3%20%7C%20buf%3D9412%2F8105%20pso%3D1392%2F1240%0Agt-buffers%3A%20all%3D15.3%20";
    static const char ELSEWHERE[] = "&measure=launcher%3A%20the%20measurements%20are%20in%20report.txt";
    const char *at = strstr(url, "&measure=");
    if (!at) return strlen(url) + strlen(ELSEWHERE) > 2040;
    if (strncmp(at, FIELD, strlen(FIELD))) return !strcmp(at, ELSEWHERE);
    return strstr(at, "%0Alauncher%3A%20no%20room%20here%20for%20") || strstr(at, "%0Alauncher%3A%203%20more%20in%20report.txt");
}
/* 9225 = a report or the address of the GitHub form is not letter for letter the English one (the line is in
   %TEMP%\ufc6-lang-selftest.txt), 9226 = after a report the launcher stays English, 9227 = no report could be written. Three
   rounds: a test version whose last game wrote measuring lines, a release and that game, a test version and a game without such
   lines. 9218 = the first report has them not, or one of the others has them; 9219 = without them the reports of a release and
   of a test version are not the same; 9217 = the player's name is in one; 9216 = the question in front of a report is wrong. */
static int ReportScreenTest(void)
{
    wchar_t tmp[MAX_PATH], root[MAX_PATH], log[MAX_PATH], p[MAX_PATH];
    static const char LINES[] = "memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB\n"
        "gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 | idle=9.0 card=0.7 cap=0.0 other=1.8 | draws=1816 disp=322 fps=54 looks=2670\n"
        "gt-cache: cache=38.0 buffers=15.3 | buf=9412/8105 pso=1392/1240\n"
        "gt-buffers: all=15.3 range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=30 new=178 newKiB=120\nlatency: n 222, out 0, Zqxvy 1\n"
        "windows-sched: power saving off: asked speed+timers, Windows said yes, now: speed+timers; priority: asked above normal, Windows said yes, now: above normal\nwindows-sched: Zqxvy\n";
    char *en[2] = { NULL, NULL }, *now[2], *kept[2] = { NULL, NULL }; int bad = 0;
    GetTempPathW(MAX_PATH, tmp); _snwprintf(root, MAX_PATH - 1, L"%s_ufc6-report-%lu-%lu-", tmp, GetCurrentProcessId(), GetTickCount()); root[MAX_PATH - 2] = 0;
    _snwprintf(p, MAX_PATH, L"%slog", root); p[MAX_PATH - 1] = 0; CreateDirectoryW(p, NULL);
    _snwprintf(log, MAX_PATH, L"%slog\\play.log", root); log[MAX_PATH - 1] = 0;
    FILE *f = NULL;
    for (int round = 0; round < 3 && !bad; round++) {
        f = _wfopen(log, L"wb");
        if (f) { fprintf(f, "hitch: frame 900 took 90 ms: draws=4100 mostly: x\nGame cheat skipped: No crowd 1 (x)\n%s--- Error ---\nvkQueueSubmit returned vk::Result::eErrorDeviceLost\n", round == 2 ? "" : LINES); fclose(f); }
        LaunchReportTest(log, round == 1 ? L"v1.4" : L"v1.4-test1");
        UiLangSet(UILANG_EN);
        if (!OneReport(root, 0, &en[0], &en[1])) bad = 9227;
        else if (round == 0 ? !MeasuresInAddress(en[1]) || !strstr(en[0], "latency: n 222, out 0, <player> 1\r\nwindows-sched: <player>\r\n") || !strstr(en[0], "\r\nMEASUREMENTS") || !strstr(en[0], "\r\ngt-where: first=21.9")
                            : strstr(en[1], "&measure=") || strstr(en[0], "MEASUREMENTS") || strstr(en[0], "gt-where")) bad = 9218;
        if (!bad && (strstr(en[0], "Zqxvy") || strstr(en[1], "Zqxvy"))) bad = 9217;
        for (int l = 0; l < UiLangCount() && !bad && round < 2; l++) {   /* the test language, then every real one */
            UiLangSet(l ? l : UILANG_TEST);
            if (!OneReport(root, l + 1, &now[0], &now[1])) bad = 9227;
            for (int k = 0; k < 2 && !bad; k++) {
                const char *a = en[k], *b = now[k]; int at = 0;
                while (a[at] && a[at] == b[at]) at++;
                if (a[at] == b[at]) continue;
                bad = 9225;
                while (at && a[at - 1] != '\n' && a[at - 1] != '&') at--;
                _snwprintf(p, MAX_PATH, L"%sufc6-lang-selftest.txt", tmp); p[MAX_PATH - 1] = 0;
                f = _wfopen(p, L"wb");
                if (f) { fprintf(f, "%s, language %S\r\nEnglish: %.300s\r\nhere:    %.300s\r\n", k ? "address of the form" : "report.txt", UiLangCode(UiLangGet()), a + at, b + at); fclose(f); }
            }
            free(now[0]); free(now[1]);
            if (!bad && !l && (!wcschr(Tr(L"Settings"), 0xAB) || !wcschr(g_launchMsg, 0xAB))) bad = 9226;
        }
        if (round == 1) { kept[0] = en[0]; kept[1] = en[1]; }
        else {
            if (round == 2 && !bad && strcmp(kept[0], en[0])) bad = 9219;
            free(en[0]); free(en[1]);
        }
        en[0] = en[1] = NULL;
    }
    free(kept[0]); free(kept[1]);
    {   static wchar_t ask[2][4096];                                      /* the question before it: in a release it is the text alone */
        UiLangSet(UILANG_EN); ReportAskText(L"v1.4-test1", ask[0], 4096); ReportAskText(L"v1.4", ask[1], 4096);
        if (!bad && (wcsncmp(ask[0], L"This is a test version: ", 24) || wcsncmp(ask[1], L"This saves a zip ", 17) || !wcsstr(ask[0], ask[1]))) bad = 9216;
    }
    LaunchReportTest(NULL, NULL);
    DeleteFileW(log);
    _snwprintf(p, MAX_PATH, L"%slog", root); p[MAX_PATH - 1] = 0; RemoveDirectoryW(p);
    TourStart();
    return bad;
}

/* Speed-ups in testing: 9280 = the row in Settings is there when it must not be, does something else than it says, or can be pressed without the
   reports; 9282 = the question "Was the picture wrong?" is there when it must not be, moves or covers something of the page, or its button does something else than it says, or another button loses the second of two quick clicks; 9281 = after a bad end a setting of the player's comes before the speed-up, or a launcher that only looks (--readonly, --demo, --script)
   decides something about it. */
static int SeenAt(const wchar_t *what) { for (int i = 0; i < g_nseen; i++) if (g_seen[i].text && wcsstr(g_seen[i].text, what)) return i; return -1; }
static int TryRowPress(void)                                             /* presses the row; returns how many there are */
{
    int rows = 0, at = 0;
    TourDraw(S(1120));
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_TRIES) { rows++; at = i; }
    if (rows) Proc(NULL, WM_LBUTTONDOWN, 0, MAKELPARAM(g_hot[at].r.left + S(20), (g_hot[at].r.top + g_hot[at].r.bottom) / 2));
    return rows;
}
static int TryScreenTest(void)
{
    static const wchar_t NAME[] = L"Try speed-ups by itself", WHY[] = L"Only while the launcher sends reports", TESTED[] = L"a speed-up that we are still testing was on";
    static wchar_t text[4096]; int over = 0;
    for (int what = 4; what <= 5; what++) { TourPage(23, &over); LaunchAutoReportTest(g_tourAuto = what); if (TryRowPress() || SeenAt(NAME) >= 0) return 9280; }      /* a release, and no form */
    TourPage(43, &over); g_demo = 0;
    if (!LaunchTriesOn() || TryRowPress() != 1 || LaunchTriesOn() || SeenAt(NAME) < SeenAt(L"Send reports by itself") || SeenAt(WHY) >= 0) return 9280;      /* on by default; under the reports; off */
    if (TryRowPress() != 1 || !LaunchTriesOn() || !LaunchAutoReportOn() || g_ask) return 9280;          /* on again; the reports as they were, and no question */
    g_ro = 1; if (TryRowPress() != 1 || !LaunchTriesOn()) return 9280; g_ro = 0;
    LaunchTriesSet(0); LaunchAutoReportSet(0); LaunchAutoReportSet(1); if (LaunchTriesOn()) return 9280;      /* a no of its own stays one */
    TourPage(44, &over); g_demo = 0; if (TryRowPress() || SeenAt(NAME) < 0 || SeenAt(WHY) < 0) return 9280;   /* no reports: grey, with the reason */

    TourPage(47, &over); TourDraw(S(1120)); if (SeenAt(TESTED) < 0 || SeenAt(L"Multi-thread rendering off") >= 0 || SeenAt(L"Your last game crashed (code 0xC0000005)") < 0) return 9281;
    TourPage(48, &over); TourDraw(S(1120)); if (SeenAt(TESTED) < 0 || SeenAt(L"Multi-thread rendering got stuck") < SeenAt(TESTED)) return 9281;
    CrashText(text, 4096); { const wchar_t *a = wcsstr(text, TESTED), *b = wcsstr(text, L"Multi-thread"); if (!a || !b || b < a) return 9281; }
    TourPage(49, &over); TourDraw(S(1120)); if (SeenAt(TESTED) < 0 || SeenAt(L"code 0x") >= 0) return 9281;
    TourPage(12, &over); TourDraw(S(1120)); if (SeenAt(TESTED) >= 0) return 9281;

    for (int k = 0; k < 5; k++) {                                        /* a start of the launcher after such a game crashed: with the yes, --readonly, --demo, --script, and while a game runs */
        TourPage(42, &over); LaunchAutoReportTest(g_tourAuto = 6); g_ask = 0; lstrcpynW(g_sess.logFile, L"test", MAX_PATH); g_sess.exitKnown = 1; g_sess.exitCode = 5;
        const int script = g_scriptMode;
        g_demo = k == 2; g_ro = k == 1; g_scriptMode = k == 3;
        AutoStart(k == 4); const int start = g_sess.tryOff; TryEnded();                                   /* (the second one: as when a game ends while the launcher is open) */
        g_demo = 1; g_ro = 0; g_scriptMode = script;
        if (start != (k == 0 || k == 4) || g_sess.tryOff != start) return 9281;
    }

    /* the line about the picture: the page has everything where it was, in English and in a longer language, and the line is on nothing */
    static Seen was[600]; static wchar_t texts[600][400];
    for (int l = 0; l < 2; l++) for (int with = 1; with < 3; with++) {
        int n = 0, bad = 0;
        UiLangSet(l ? UILANG_TEST : UILANG_EN); MakeFonts();
        TourPage(49 + with, &over); g_sess.tryLook = 0; TourDraw(S(960));
        for (int i = 0; i < g_nseen && n < 600; i++, n++) { was[n] = g_seen[i]; lstrcpynW(texts[n], g_seen[i].text ? g_seen[i].text : L"", 400); }
        const int high = g_contentH;
        TourPage(49 + with, &over); TourDraw(S(960));
        bad = g_contentH != high || g_nseen != n + 3;                        /* the line, the button and its text */
        for (int i = 0, k = 0; i < g_nseen && !bad; i++) {
            RECT r;
            if (k < n && EqualRect(&g_seen[i].r, &was[k].r) && !wcsncmp(g_seen[i].text ? g_seen[i].text : L"", texts[k], 399)) { k++; continue; }
            if (g_seen[i].cut) bad = 1;
            for (int q = 0; q < n; q++) bad |= IntersectRect(&r, &g_seen[i].r, &was[q].r) != 0;
        }
        UiLangSet(UILANG_EN); MakeFonts();
        if (bad) return 9282;
    }
    for (int k = 0; k < 4; k++) {                                        /* pressed after a normal game; --readonly; the game crashed; a game runs */
        TourPage(50, &over); LaunchAutoReportTest(g_tourAuto = k == 2 ? 6 : 8); lstrcpynW(g_sess.logFile, L"test", MAX_PATH); g_sess.exitKnown = 1; g_sess.exitCode = k == 2 ? 5 : 0; g_sess.tryLook = 0;
        g_demo = 0; TryEnded(); if (g_sess.tryLook != (k != 2)) return 9282;
        g_demo = 1; g_ro = k == 1; g_s.game = k == 3 ? G_CONNECTED : G_NONE; TourDraw(S(960)); g_demo = 0;
        int hot = -1; for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_LOOK) hot = i;
        if ((hot >= 0) != (k == 0) || (SeenAt(L"Was the picture wrong?") >= 0) != (k < 2)) return 9282;
        Proc(NULL, WM_KEYDOWN, VK_RETURN, 0); Proc(NULL, WM_KEYDOWN, VK_SPACE, 0); Proc(NULL, WM_CHAR, '\r', 0); Proc(NULL, WM_CHAR, ' ', 0);
        if (g_sess.tryLook != (k != 2)) return 9282;                     /* no key presses it */
        for (int press = 0; press < 3 && hot >= 0; press++) {            /* yes, undo, yes */
            const LPARAM at = MAKELPARAM((g_hot[hot].r.left + g_hot[hot].r.right) / 2, (g_hot[hot].r.top + g_hot[hot].r.bottom) / 2);
            Proc(NULL, WM_LBUTTONDBLCLK, 0, at); if (g_sess.tryLook != (press & 1) + 1) return 9282;      /* the second half of a double click does nothing */
            Proc(NULL, WM_LBUTTONDOWN, 0, at); LaunchTryEnded(&g_sess); if (g_sess.tryLook != 2 - (press & 1)) return 9282;
            g_demo = 1; TourDraw(S(960)); g_demo = 0;
            hot = -1; for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_LOOK) hot = i;
            if (hot < 0 || (SeenAt(L"Undo") >= 0) != !(press & 1) || (SeenAt(L"Yes, switch it off") >= 0) != (press & 1)) return 9282;
        }
        g_ro = 0; LaunchTryEnded(&g_sess); if (g_sess.tryLook != (k == 0 ? 2 : k == 2 ? 0 : 1)) return 9282;      /* as it is stored */
        g_demo = 1;
    }
    /* only there: an ordinary button takes two quick clicks as two */
    TourPage(23, &over); TourDraw(S(960));
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_ADV_TOGGLE) {
        const LPARAM at = MAKELPARAM((g_hot[i].r.left + g_hot[i].r.right) / 2, (g_hot[i].r.top + g_hot[i].r.bottom) / 2);
        Proc(NULL, WM_LBUTTONDOWN, 0, at); if (!g_advOpen) return 9282;
        Proc(NULL, WM_LBUTTONDBLCLK, 0, at); if (g_advOpen) return 9282;
        TourStart();
        return 0;
    }
    return 9282;
}

/* 9230: Korean lines end between words, a word that is too wide ends with "...", and what is measured is what is drawn. */
static int KoreanLinesTest(void)
{
    const int ko = UiLangByCode(L"ko"); int bad = 0;
    if (ko < 0) return 0;
    UiLangSet(ko); MakeFonts();
    static const wchar_t WORDS[] = L"\xBA40\xD2F0\xC2A4\xB808\xB4DC \xB80C\xB354\xB9C1\xC744 \xB044\xACE0 FPS\xAC00 60\xC744 \xC720\xC9C0\xD558\xB294\xC9C0\n\xD655\xC778\xD558\xC138\xC694. \xB2E4\xC74C";
    for (int i = -1; i < NLOPTS && !bad; i++) for (int w = 40; w <= 600 && !bad; w += 7) {
        const wchar_t *s = i < 0 ? WORDS : Tr(LOPTS[i].note), *t = WordLines(F_BODY, s, w); int widest = 0, lines = 1;
        for (int k = 0; !bad && (s[k] || t[k]); k++) {
            if (t[k] != s[k] && !(s[k] == L' ' && t[k] == L'\n')) bad = 9230;      /* only a space may become a line break */
            if (t[k] == L'\n') lines++;
        }
        for (const wchar_t *p = t; !bad && *p; ) {   /* a line is only too wide when it is one word */
            const wchar_t *e = wcschr(p, L'\n'); const int n = e ? (int)(e - p) : lstrlenW(p);
            SIZE z; SelectObject(g_dc, F_BODY); GetTextExtentPoint32W(g_dc, p, n, &z); widest = Max(widest, z.cx);
            const wchar_t *sp = wcschr(p, L' ');
            if (z.cx > w && sp && sp < p + n && sp[1] != L' ') bad = 9230;
            p += e ? n + 1 : n;
        }
        const int one = WrapH(F_BODY, L"X", 600);
        if (!bad && (WrapH(F_BODY, s, w) != lines * one || abs(WrapW(F_BODY, s, w) - widest) > 2)) bad = 9230;
        const wchar_t *c = WordLinesCut(F_BODY, s, w, 2 * one); lines = 1;
        for (const wchar_t *p = c; *p; p++) lines += *p == L'\n';
        RECT r = { 0, 0, 0, 0 }; DrawTextW(g_dc, c, -1, &r, DT_NOPREFIX | DT_CALCRECT);
        if (!bad && (lines > 2 || r.right > w + 2 || !c[0] || (WrapH(F_BODY, s, w) > 2 * one && wcscmp(c + lstrlenW(c) - 3, L"...")))) bad = 9230;
    }
    return bad;
}

/* PLAY and the reports (9283): a test version starts the game only after a yes. g_start and g_browser are replaced: no game starts, no browser opens. */
static int g_gateStarts, g_gatePages, g_gateBad;
static int GateStart(const int *, const LaunchConfig *, wchar_t *msg, int) { g_gateStarts++; msg[0] = 0; return 0; }
static void GatePage(const wchar_t *url) { g_gatePages++; g_gateBad |= wcscmp(url, L"https://github.com/Womack1127/KytyPS5-UFC6/releases/latest") != 0; }
static int g_gateTakes;                                                  /* 1 = he takes the update that is offered */
static void GateSay(const wchar_t *, const wchar_t *) { if (g_gateTakes) g_updBusy = 1; }      /* the answer is No */
/* Draws the page as it is and clicks the one thing of this kind (a < 0: with any number); returns how many of it there are. */
static int GateClick(int kind, int a, UINT m)
{
    int n = 0, at = 0;
    const int demo = g_demo; g_demo = 1; TourDraw(S(1120)); g_demo = demo;
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == kind && (a < 0 || g_hot[i].a == a)) { n++; at = i; }
    if (n) { const RECT r = g_hot[at].r; Proc(NULL, m, 0, MAKELPARAM(r.left + S(20), (r.top + r.bottom) / 2)); }
    return n;
}
/* A Home page that is ready to play, in the self-test's own registry key: what as in LaunchAutoReportTest, and this answer stored since this long. */
static void GateHome(int what, int answer, int older)
{
    int over;
    g_demo = 1; TourPage(1, &over); LaunchAutoReportTest(g_tourAuto = what); LaunchAutoReportStored(answer, older);
    g_lv[LO_PRO] = 0; g_lv[LO_FG] = 0; g_demo = 0;
    WarnWeakPc();                                                        /* this PC may be too weak: that box comes once, and not in the middle of this */
    g_gateStarts = g_gatePages = 0;
}
static int GateRun(void)
{
    static const wchar_t HOME[] = L"Reports are off, so the game does not start", WHY[] = L"The game was not started";
#define WANT(x) do { if (!(x)) { if (g_tourFile) fprintf(g_tourFile, "line %d: %s\r\n", __LINE__, #x); return 9283; } } while (0)
    /* a release and a build without the form: PLAY plays, whatever is stored, and no page says a word about it */
    for (int what = 4; what <= 5; what++) for (int a = -1; a < 3; a++) for (int older = 0; older < 2; older++) {
        GateHome(what, a, older);
        WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == 1 && !g_ask && !g_gatePages && SeenAt(HOME) < 0);
    }
    /* a test version: only the yes to today's question plays */
    for (int a = -1; a < 3; a++) for (int older = 0; older < 2; older++) {
        const int yes = a == 1 && !older;
        GateHome(3, a, older);
        WANT(LaunchAutoReportAsk() == !((a == 0 || a == 1) && !older));  /* an answer to the older question is asked again, the no as well */
        WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && (SeenAt(HOME) >= 0) == !yes && g_gateStarts == yes && g_ask == (yes ? 0 : ASK_PLAY) && !g_gatePages);
        if (yes) continue;
        const int on = LaunchAutoReportAsk();
        g_ask = 0; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDBLCLK) == 1 && g_ask == ASK_PLAY && !g_gateStarts);      /* the second half of a double click on PLAY */
        for (int from = ASK_START; from <= ASK_PLAY; from++) {           /* keys that are held down since before the question */
            g_ask = from; g_askKey = -1; Proc(NULL, WM_KEYDOWN, VK_TAB, 0); WANT(g_askKey == 0);
            Proc(NULL, WM_KEYDOWN, VK_RETURN, 1 << 30); Proc(NULL, WM_KEYDOWN, VK_SPACE, 1 << 30);
            WANT(g_ask == from && !g_gateStarts && LaunchAutoReportAsk() == on && LaunchPlayNeedsYes());
        }
        for (int way = 0; way < 8; way++) {                              /* what does not play: Enter alone, the second half of a double click on the yes, Esc, Close, the page, Left and Enter (Close), Right twice and Enter (the page), the window closed */
            static const WPARAM KEYS[8][3] = { { VK_RETURN }, { 0 }, { VK_ESCAPE }, { 0 }, { 0 }, { VK_LEFT, VK_RETURN }, { VK_RIGHT, VK_RIGHT, VK_RETURN }, { 0 } };
            const int open = way < 2, page = way == 4 || way == 6;
            g_ask = ASK_PLAY; g_askKey = -1; g_gatePages = 0;
            for (int k = 0; k < 3 && KEYS[way][k]; k++) Proc(NULL, WM_KEYDOWN, KEYS[way][k], 0);
            if (way == 1) WANT(GateClick(H_ASK, ANS_YES, WM_LBUTTONDBLCLK) == 1 && g_nhot == 3 && SeenAt(WHY) >= 0);
            if (way == 3) WANT(GateClick(H_ASK, ANS_CLOSE, WM_LBUTTONDOWN) == 1);
            if (way == 4) WANT(GateClick(H_ASK, ANS_PAGE, WM_LBUTTONDOWN) == 1);
            if (way == 7) Proc(NULL, WM_CLOSE, 0, 0);
            WANT((g_ask != 0) == open && g_gatePages == page && !g_gateBad && !g_gateStarts && LaunchAutoReportAsk() == on && !LaunchAutoReportOn() && LaunchPlayNeedsYes());
        }
        g_ask = 0; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_ask == ASK_PLAY && !g_gateStarts);      /* again */
        if (older) { Proc(NULL, WM_KEYDOWN, VK_TAB, 0); Proc(NULL, WM_KEYDOWN, VK_SPACE, 0); } else WANT(GateClick(H_ASK, ANS_YES, WM_LBUTTONDOWN) == 1);
        WANT(!g_ask && g_gateStarts == 1 && LaunchAutoReportOn() && !g_gatePages);      /* the yes there starts the game at once */
        WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && SeenAt(HOME) < 0 && g_gateStarts == 2 && !g_ask);
    }
    /* the start of the launcher: closed without an answer, no, yes */
    for (int k = 0; k < 4; k++) {
        GateHome(3, -1, 0); g_ask = LaunchAutoReportAsk() ? ASK_START : 0; WANT(g_ask);
        if (k < 2) Proc(NULL, k ? WM_KEYDOWN : WM_CLOSE, k ? VK_ESCAPE : 0, 0); else WANT(GateClick(H_ASK, k == 2 ? ANS_NO : ANS_YES, WM_LBUTTONDOWN) == 1 && g_nhot == 2 && SeenAt(WHY) < 0);
        WANT(!g_ask && !g_gateStarts && g_gatePages == (k == 2) && !g_gateBad && LaunchAutoReportAsk() == (k < 2) && LaunchAutoReportOn() == (k == 3));
        WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == (k == 3) && (g_ask == ASK_PLAY) == (k < 3));
    }
    /* the row in Settings: off says what it means and shuts PLAY; on goes through the question, plays nothing by itself, and opens PLAY again */
    GateHome(1, 1, 0); g_page = PAGE_SETTINGS; g_setTab = LTAB_ADVANCED;
    WANT(GateClick(H_AUTOREP, -1, WM_LBUTTONDOWN) == 1 && SeenAt(L"If you switch this off, this test version does not start the game") >= 0 && !LaunchAutoReportOn() && !g_ask);
    WANT(GateClick(H_AUTOREP, -1, WM_LBUTTONDBLCLK) == 1 && SeenAt(L"Off: this test version does not start the game.") >= 0 && g_ask == ASK_ROW && !LaunchAutoReportOn());
    g_ask = 0; g_page = PAGE_PLAY; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_ask == ASK_PLAY && !g_gateStarts);
    for (int k = 0; k < 3; k++) {
        static const int ANS[3] = { ANS_PAGE, ANS_CLOSE, ANS_YES };
        g_ask = 0; g_gatePages = 0; g_page = PAGE_SETTINGS; WANT(GateClick(H_AUTOREP, -1, WM_LBUTTONDOWN) == 1 && g_ask == ASK_ROW);
        WANT(GateClick(H_ASK, ANS[k], WM_LBUTTONDOWN) == 1 && g_nhot == 3 && SeenAt(WHY) < 0 && !g_ask && !g_gateStarts && g_gatePages == !k && LaunchAutoReportOn() == (k == 2) && g_page == PAGE_SETTINGS);
    }
    g_page = PAGE_PLAY; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == 1);
    /* the last report could not be sent, and Windows kept nothing of the yes: he plays */
    GateHome(2, 0, 0); LaunchAutoReportSet(1); wchar_t when[40]; WANT(LaunchAutoReportState(when, 40) == 0 && GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == 1 && !g_ask);
    /* an update was found while PLAY asked: it is offered, and the yes still plays; not when he takes the update */
    for (int takes = 0; takes < 2; takes++) {
        GateHome(2, 0, 0); GateClick(H_PLAY, -1, WM_LBUTTONDOWN); Proc(NULL, WM_UPDATE_FOUND, 0, 0); WANT(g_askUpdate); g_gateTakes = takes;
        WANT(GateClick(H_ASK, ANS_YES, WM_LBUTTONDOWN) == 1 && !g_askUpdate && LaunchAutoReportOn() && g_gateStarts == !takes); g_updBusy = g_gateTakes = 0;
    }
    /* one that is on its way already: PLAY plays, and so does the yes */
    GateHome(2, 0, 0); g_updBusy = 1; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && GateClick(H_ASK, ANS_YES, WM_LBUTTONDOWN) == 1 && LaunchAutoReportOn() && g_gateStarts == 1); g_updBusy = 0;
    /* --readonly: the same rule, and the yes counts without being stored */
    for (int a = -1; a < 1; a++) {
        GateHome(3, a, 0); g_ro = 1; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_ask == ASK_PLAY && !g_gateStarts);
        WANT(GateClick(H_ASK, ANS_YES, WM_LBUTTONDOWN) == 1 && g_gateStarts == 1 && LaunchAutoReportAsk() == (a < 0) && !LaunchAutoReportOn());
        WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == 2 && !g_ask); g_ro = 0;
    }
    /* Windows stores nothing: a yes in Settings over a stored no opens PLAY, reports switched off shut it */
    for (int a = 0; a < 2; a++) {
        GateHome(3, a, 0); g_page = PAGE_SETTINGS; g_setTab = LTAB_ADVANCED; LaunchRegTest(0);
        WANT(GateClick(H_AUTOREP, -1, WM_LBUTTONDOWN) == 1 && (a || GateClick(H_ASK, ANS_YES, WM_LBUTTONDOWN) == 1) && !g_ask && !LaunchAutoReportOn());
        g_page = PAGE_PLAY; WANT(GateClick(H_PLAY, -1, WM_LBUTTONDOWN) == 1 && g_gateStarts == !a && g_ask == (a ? ASK_PLAY : 0)); LaunchRegTest(-1);
    }
#undef WANT
    return 0;
}
static int GateScreenTest(void)
{
    wchar_t path[MAX_PATH]; GetTempPathW(MAX_PATH - 32, path); wcscat(path, L"ufc6-play-selftest.txt");      /* says which check failed */
    g_start = GateStart; g_browser = GatePage; g_say = GateSay; g_tourFile = _wfopen(path, L"wb"); g_gateBad = 0;
    const int bad = GateRun();
    if (g_tourFile) fclose(g_tourFile);
    if (!bad) DeleteFileW(path);
    g_tourFile = NULL; g_start = LaunchStart; g_browser = BrowserOpen; g_say = NULL; g_ro = g_updBusy = g_gateTakes = 0; LaunchTriesAllow(0);
    TourStart();
    return bad;
}

/* The question about reports: 9231 = it does not come when it should, or does when it should not, 9232 = a key or a closed window
   answers wrongly, or the row in Settings switches it on without the question, 9235 = the start sends a report that it must not, or none, 9233 = something else than its two buttons can be pressed, or they are not alike, 9234 = it is higher than the smallest window. */
static int AskScreenTest(void)
{
    static const struct { UINT m; WPARAM key[3]; int answer; } HOW[] = {  /* answer: -1 = none yet, 0 = no, 1 = yes */
        { WM_KEYDOWN, { VK_RETURN, VK_SPACE, '2' }, -1 }, { WM_KEYDOWN, { VK_RETURN, VK_ESCAPE }, -1 }, { WM_CLOSE, { 1 }, -1 }, { WM_LBUTTONDBLCLK, { 1 }, -1 }, { WM_KEYDOWN, { VK_TAB, VK_RETURN }, 1 }, { WM_KEYDOWN, { VK_TAB, VK_TAB, VK_RETURN }, 0 },
        { WM_KEYDOWN, { VK_LEFT, VK_ESCAPE }, -1 }, { WM_KEYDOWN, { VK_LEFT, VK_RETURN }, 0 }, { WM_LBUTTONDOWN, { 1 }, 1 }, { WM_LBUTTONDOWN, { 2 }, 0 } };
    int over = 0, bad = 0;
    for (int what = 4; what <= 5 && !bad; what++) {                      /* a release, and no form: neither the question nor the row */
        TourPage(23, &over); LaunchAutoReportTest(g_tourAuto = what);
        if (LaunchAutoReportAsk() || LaunchAutoReportThere()) bad = 9231;
        LaunchAutoReportSet(1);                                          /* whatever is stored */
        if (LaunchAutoReportOn()) bad = 9231;
        TourDraw(S(1120));
        for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_AUTOREP || g_hot[i].kind == H_AUTOREP_OPEN || g_hot[i].kind == H_ASK) bad = 9231;
    }
    TourPage(43, &over); TourDraw(S(1120)); int rows = 0;
    for (int i = 0; i < g_nhot; i++) rows += g_hot[i].kind == H_AUTOREP;
    if (!bad && rows != 1) bad = 9231;
    for (int k = 0; k < (int)(sizeof HOW / sizeof HOW[0]) && !bad; k++) {
        TourPage(42, &over); g_ask = LaunchAutoReportAsk() ? ASK_START : 0; g_browser = GatePage;
        const int stays = !k || HOW[k].m == WM_LBUTTONDBLCLK;            /* these leave the question where it is */
        if (!g_ask) return 9231;
        TourDraw(S(1120));
        if (g_nhot != 2 || g_hot[0].kind != H_ASK || g_hot[1].kind != H_ASK || g_hot[0].a == g_hot[1].a || g_hot[0].r.right - g_hot[0].r.left != g_hot[1].r.right - g_hot[1].r.left ||
            g_hot[0].r.bottom - g_hot[0].r.top != g_hot[1].r.bottom - g_hot[1].r.top) return 9233;
        for (int i = 0; i < 3 && HOW[k].key[i]; i++) {
            const RECT &r = g_hot[HOW[k].key[i] == 2].r;
            Proc(NULL, HOW[k].m, HOW[k].m == WM_KEYDOWN ? HOW[k].key[i] : 0, HOW[k].m == WM_LBUTTONDOWN || HOW[k].m == WM_LBUTTONDBLCLK ? MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2) : 0);
        }
        const int now = LaunchAutoReportAsk() ? -1 : LaunchAutoReportOn();
        if (now != HOW[k].answer || (g_ask != 0) != stays || g_page != PAGE_PLAY) bad = 9232;
        g_browser = BrowserOpen;
    }
    for (int k = 0; k < 4 && !bad; k++) {                                /* the row in Settings: 0 and 1 were off, 2 and 3 on */
        TourPage(k < 2 ? 44 : 43, &over); TourDraw(S(1120)); g_demo = 0;
        for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_AUTOREP) { Proc(NULL, WM_LBUTTONDOWN, 0, MAKELPARAM(g_hot[i].r.left + S(20), (g_hot[i].r.top + g_hot[i].r.bottom) / 2)); break; }
        if (LaunchAutoReportOn() || g_ask != (k < 2 ? ASK_ROW : 0)) bad = 9232;      /* on -> off at once; off -> only the question */
        if (g_ask) { if (!k) Proc(NULL, WM_KEYDOWN, VK_TAB, 0); Proc(NULL, WM_KEYDOWN, k ? VK_ESCAPE : VK_RETURN, 0); if (g_ask || LaunchAutoReportOn() != !k) bad = 9232; }
        g_demo = 1;
    }
    for (int k = 0; k < 6 && !bad; k++) {                                /* a start of the launcher after a game: with the yes, --readonly, --demo, --script, never asked, and while the game runs */
        TourPage(42, &over); LaunchAutoReportTest(g_tourAuto = k == 4 ? 7 : 6); g_ask = 0; lstrcpynW(g_sess.logFile, L"test", MAX_PATH);
        const int was = LaunchAutoReportStarted(), script = g_scriptMode;
        g_demo = k == 2; g_ro = k == 1; g_scriptMode = k == 3;
        AutoStart(k == 5);
        g_demo = 1; g_ro = 0; g_scriptMode = script;
        if (LaunchAutoReportStarted() - was != (k == 0) || g_ask != (k == 4 ? ASK_START : 0) || LaunchAutoReportOn() != (k != 4)) bad = 9235;
        ZeroMemory(&g_sess, sizeof g_sess); g_ask = 0;
    }
    for (int k = 0; k < 4 && !bad; k++) {                                /* never asked: --readonly, --demo and --script put no question up, where nobody may be to answer it */
        TourPage(42, &over); g_ask = 0; const int script = g_scriptMode;
        g_demo = k == 1; g_ro = k == 0; g_scriptMode = k == 2;
        AutoStart(0); if (g_ask != (k == 3 ? ASK_START : 0)) bad = 9235;
        g_demo = 1; g_ro = 0; g_scriptMode = script; g_ask = 0;
    }
    for (int l = -1; l < UiLangCount() && !bad; l++) for (int k = 0; k < 3; k++) {
        static const int PAGE[3] = { 42, 56, 57 };
        UiLangSet(l < 0 ? UILANG_TEST : l); MakeFonts(); TourPage(PAGE[k], &over);
        MakeBuffer(S(960), S(620)); Render();
        if (AskHeight() > S(620) || g_nhot != (k ? 3 : 2) || g_hot[g_nhot - 1].r.bottom > S(620)) bad = 9234;
        for (int i = 1; i < g_nhot; i++) if (g_hot[i].r.left < g_hot[i - 1].r.right || g_hot[i].r.right > S(960)) bad = 9234;
    }
    UiLangSet(UILANG_EN); MakeFonts();
    TourStart();
    return bad;
}

/* The counter at the name box as it was just drawn: NULL = none, amber: in the warning colour. */
static const Seen *NameCounter(const wchar_t *count, int *amber)
{
    long red = 0, blue = 0; const Seen *c = NULL;
    for (int i = 0; i < g_nseen; i++) if (g_seen[i].text && !wcscmp(g_seen[i].text, count)) c = &g_seen[i];
    if (!c) return NULL;
    for (int y = Max(c->r.top, 0); y < Min(c->r.bottom, g_h); y++) for (int x = Max(c->r.left, 0); x < Min(c->r.right, g_w); x++) {
        const unsigned p = ((const unsigned *)g_bits)[y * g_w + x]; red += p >> 16 & 255; blue += p & 255; }
    *amber = red > blue;                                                 /* the card and all other text on it are bluer than red */
    return c;
}
static int NameShows(const wchar_t *count, int warn)   /* the Game tab drawn anew shows this count, in this colour; NULL = no counter */
{
    int amber = 0;
    TourDraw(S(1120));
    if (count) return NameCounter(count, &amber) && amber == warn;
    for (int i = 0; i < g_nseen; i++) if (g_seen[i].text && wcsstr(g_seen[i].text, L"/16")) return 0;
    return 1;
}
static void NameKeys(const wchar_t *keys) { for (; *keys; keys++) Proc(NULL, WM_CHAR, *keys, 0); }
static void NameClick(void)
{
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_NAME_BOX) { Proc(NULL, WM_LBUTTONDOWN, 0, MAKELPARAM((g_hot[i].r.left + g_hot[i].r.right) / 2, (g_hot[i].r.top + g_hot[i].r.bottom) / 2)); return; }
}
/* The name box with real keys: 9236 = the name that is typed, kept or stored is wrong, 9237 = the counter is missing, wrong, in the wrong colour or
   there when it should not be, 9238 = in some language at the smallest window (100 % or 150 %) it is cut or on top of something. */
/* The row of an On/Off option as it is drawn: 1 = On, 0 = Off, -1 = it is not there or says neither. click: presses it then. */
static int SwitchRow(int opt, int click)
{
    int at = -1, says = -1;
    TourDraw(S(1120));
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].kind == H_LTOG && g_hot[i].a == opt) at = i;
    if (at < 0) return -1;
    const RECT row = g_hot[at].r;
    for (int i = 0; i < g_nseen; i++) {
        const int mid = (g_seen[i].r.top + g_seen[i].r.bottom) / 2;
        if (!g_seen[i].text || mid < row.top || mid >= row.bottom) continue;
        if (!wcscmp(g_seen[i].text, L"On")) says = says < 0 ? 1 : -1; else if (!wcscmp(g_seen[i].text, L"Off")) says = says < 0 ? 0 : -1;
    }
    if (click) Proc(NULL, WM_LBUTTONDOWN, 0, MAKELPARAM(row.left + S(20), (row.top + row.bottom) / 2));
    return says;
}
/* Two players and Online mode as a player sees and clicks them, and what is stored then (9419). */
static int TwoPlayersScreenTest(void)
{
    static const wchar_t NEEDED[] = L"For Online mode:", OFF[] = L"Off: in Online mode", KEYS[] = L"Player 1 has the keyboard.", SWAP[] = L"Swap players";
    int over = 0, v[NLOPTS];
    LaunchConfig cfg;
    TourPage(21, &over); if (SwitchRow(LO_TWO_PLAYERS, 0) != 0 || SeenAt(NEEDED) >= 0 || SeenAt(OFF) >= 0) return 9419;        /* neither is on */
    TourPage(53, &over); if (SwitchRow(LO_TWO_PLAYERS, 0) != 0 || SeenAt(OFF) < 0) return 9419;                              /* stored as 2: Off */
    for (int online = 0; online < 2; online++) {                                                                             /* player 1 fixed to the keyboard: the help does not name the row that is not there */
        TourPage(54, &over); g_lv[LO_ONLINE] = online; g_lv[LO_TWO_PLAYERS] = online ? LTWO_OFF : LTWO_ON;
        if (SwitchRow(LO_TWO_PLAYERS, 0) != 1 || SeenAt(KEYS) < 0 || SeenAt(SWAP) >= 0) return 9419;
        g_lv[LO_PLAYER1] = 0; if (SwitchRow(LO_TWO_PLAYERS, 0) != 1 || SeenAt(KEYS) >= 0 || SeenAt(SWAP) < 0) return 9419;
    }
    TourPage(52, &over); LaunchAutoReportTest(g_tourAuto = 4); g_demo = 0;                                                   /* from here on settings are stored, under the self-test's own key */
    if (SwitchRow(LO_TWO_PLAYERS, 1) != 1 || SeenAt(NEEDED) < 0) return 9419;                                                /* stored as 0, and On because of Online mode; clicked: */
    if (SwitchRow(LO_TWO_PLAYERS, 0) != 0 || SeenAt(OFF) < 0 || LaunchTwoPlayers(g_lv)) return 9419;
    LaunchLoad(v, &cfg); if (v[LO_TWO_PLAYERS] != LTWO_NEVER) return 9419;
    g_setTab = LTAB_GAME; if (SwitchRow(LO_ONLINE, 1) != 1) return 9419;                                                     /* Online mode off: ends the "off by hand", stored, too */
    LaunchLoad(v, &cfg); if (v[LO_ONLINE] != 0 || v[LO_TWO_PLAYERS] != LTWO_OFF) return 9419;
    if (SwitchRow(LO_ONLINE, 1) != 0) return 9419;
    g_setTab = LTAB_CONTROLS; if (SwitchRow(LO_TWO_PLAYERS, 1) != 1 || SwitchRow(LO_TWO_PLAYERS, 1) != 0 || SwitchRow(LO_TWO_PLAYERS, 0) != 1) return 9419;   /* on again; off; on */
    LaunchLoad(v, &cfg); if (v[LO_ONLINE] != 1 || v[LO_TWO_PLAYERS] != LTWO_ON) return 9419;
    TourStart();
    return 0;
}

static int NameScreenTest(void)
{
    static const wchar_t SIGN[] = L"\xD83E\xDD4A"; int over = 0, bad = 0;   /* outside the basic plane: two WM_CHAR, 4 bytes */
    UiLangSet(UILANG_EN); MakeFonts(); TourPage(22, &over);
    if (!NameShows(NULL, 0)) bad = 9237;
    NameClick(); if (!g_editName || !NameShows(L"12/16", 0)) bad = 9237;
    for (int i = 0; i < 13; i++) NameKeys(L"\b");
    if (!NameShows(L"0/16", 0)) bad = 9237;
    for (int i = 0; i < 4; i++) NameKeys(SIGN);
    if (!NameShows(L"16/16", 0)) bad = 9237;
    NameKeys(L"a"); if (!NameShows(L"16/16", 1)) bad = 9237;
    NameKeys(L"\b"); if (lstrlenW(g_nameBuf) != 6) bad = 9236;
    if (!NameShows(L"12/16", 0)) bad = 9237;
    NameKeys(L"x\x7F"); if (!NameShows(L"13/16", 0)) bad = 9237;          /* Ctrl+Backspace is no letter, so nothing is refused */
    NameKeys(SIGN); if (lstrlenW(g_nameBuf) != 7 || g_nameBuf[6] != L'x') bad = 9236;
    if (!NameShows(L"13/16", 1)) bad = 9237;
    NameClick(); if (lstrlenW(g_nameBuf) != 7) bad = 9236;               /* a second click into the box */
    Proc(NULL, WM_KEYDOWN, VK_RETURN, 0); if (g_editName || lstrlenW(g_cfg.userName) != 7 || g_cfg.userName[6] != L'x') bad = 9236;
    if (!NameShows(NULL, 0)) bad = 9237;
    NameClick(); NameKeys(L"abc"); if (!NameShows(L"16/16", 0)) bad = 9237;
    Proc(NULL, WM_KEYDOWN, VK_ESCAPE, 0); if (g_editName || lstrlenW(g_cfg.userName) != 7) bad = 9236;
    NameClick(); for (int i = 0; i < 4; i++) NameKeys(L"\b");
    Proc(NULL, WM_KEYDOWN, VK_RETURN, 0); if (lstrlenW(g_cfg.userName) != 7) bad = 9236;   /* an empty box keeps the name there was */
    wcscpy(g_cfg.userName, L"ABCDEFGHIJKLMNOP"); if (!NameShows(L"16/16", 0)) bad = 9237;   /* a full one says so without a click, too */
    {   /* a typed name is there at the next start. In the tests' own key: LaunchAutoReportTest chooses it, and TourStart deletes it */
        static LaunchConfig next; int v[NLOPTS];
        LaunchAutoReportTest(g_tourAuto = 1); wcscpy(g_cfg.userName, L"Old"); TourDraw(S(1120));
        NameClick(); NameKeys(L"\b\b\bNew"); g_demo = 0; Proc(NULL, WM_KEYDOWN, VK_RETURN, 0); g_demo = 1;
        LaunchLoad(v, &next); if (wcscmp(next.userName, L"New")) bad = 9236;
        TourStart();
    }
    const int dpi = g_dpi;
    for (int l = -1; l < UiLangCount() && !bad; l++) for (int d = 96; d <= 144 && !bad; d += 48) {
        UiLangSet(l < 0 ? UILANG_TEST : l); g_dpi = d; MakeFonts(); TourPage(45, &over); TourDraw(S(960));
        int amber = 0; const Seen *c = NameCounter(L"16/16", &amber); RECT r;
        if (!c || !amber || c->cut) { bad = 9238; break; }
        for (int i = 0; i < g_nseen; i++) if (&g_seen[i] != c && IntersectRect(&r, &g_seen[i].r, &c->r)) bad = 9238;
    }
    g_dpi = dpi; UiLangSet(UILANG_EN); MakeFonts(); TourStart();
    return bad;
}

/* The screen's part of the self-test. 0 = passed; 9220 = a text on screen or in a message box did not come through Tr()
   (in the test language it is still plain English; %TEMP%\ufc6-lang-selftest.txt names it), 9221 = a language's letters
   do not arrive on screen as they are in its file, 9222 = the name of a move is put together wrongly, 9223 = English is not
   the English of the source, 9216 to 9219, 9224 to 9227 = the report (ReportScreenTest), 9228 = WriteUtf8 loses
   text, 9229 = "Auto for my PC" lists other changes than in English, 9230 = Korean
   lines end in the middle of a word, 9231 to 9234 = the question about reports (AskScreenTest), 9236 to 9238 = the player's name (NameScreenTest),
   9283 = PLAY and the reports (GateScreenTest; %TEMP%\ufc6-play-selftest.txt names the check), 9280 to 9282 = the speed-ups in testing (TryScreenTest), 9419 = Two players and Online mode (TwoPlayersScreenTest). */
static int UiLangScreenTest(void)
{
    wchar_t path[MAX_PATH], name[160];
    int found[NFOUND] = { 0 }, over = 0, bad = 0;
    const int was = UiLangGet();
    UiLangSet(UILANG_EN);
    for (int i = 0; i < NMOVES; i++) { MoveName(MOVES[i].label, name, 160); if (wcscmp(name, MOVES[i].label)) return 9222; }
    GdiplusStartupInput gi; ULONG_PTR tok;
    if (GdiplusStartup(&tok, &gi, NULL) != Ok) return 0;                 /* nothing can be drawn on this machine */
    g_seen = (Seen *)calloc(MAXSEEN, sizeof *g_seen);
    BuildOrder(); MakeFonts();
    /* English: what is drawn has no letter of another language and no mark */
    for (int n = 0; !bad && TourPage(n, &over); n++) {
        TourDraw(S(1120));
        for (int i = 0; i < g_nseen; i++) for (const wchar_t *p = g_seen[i].text; p && *p; p++)
            if (*p > 126 && !(*p >= 0xE000 && *p < 0xF900) && !wcschr(L"\x00B7\x2022\x2205", *p)) bad = 9223;
    }
    /* the test language: no plain English is left on any page or in any message box */
    if (!bad) {
        UiLangSet(UILANG_TEST); MakeFonts();
        GetTempPathW(MAX_PATH - 32, path); wcscat(path, L"ufc6-lang-selftest.txt");
        FILE *f = _wfopen(path, L"wb");
        for (int n = 0; ; n++) {
            const char *page = TourPage(n, &over);
            if (!page) break;
            TourDraw(S(1120)); TourCheck(page, S(1120), over, found, f);
        }
        g_tourEnglish = 0; g_tourFile = f; TourMessages(); g_tourFile = NULL;
        if (f) fclose(f);
#ifdef UFC6_PUBLIC   /* the developer build has rows of its own (X20, engine choice), in English on purpose */
        if (found[FOUND_ENGLISH] || g_tourEnglish) bad = 9220; else
#endif
        DeleteFileW(path);
    }
    /* the texts that the report shares with the screen are English while it is written, whatever the screen shows */
    if (!bad) {
        wchar_t rest[300], b[1000]; LaunchPathStatus st; LaunchPc pc; ZeroMemory(&pc, sizeof pc); pc.ramGb = 8; pc.threads = 4;
        TourStart(); UiLangReport(1);
        LaunchFormatSummary(g_lv, b, LSUMMARY); if (wcschr(b, 0xAB) || !Unmarked(b, rest, 300)) bad = 9224;
        LaunchValidatePaths(g_lv, &g_cfg, &st); if (wcschr(st.itemMsg[LPATH_RUN], 0xAB) || !st.itemMsg[LPATH_RUN][0]) bad = 9224;
        LaunchWeakPc(&pc, b, 1000); if (wcschr(b, 0xAB) || !b[0]) bad = 9224;
        UiLangReport(0);
        LaunchWeakPc(&pc, b, 1000); if (!wcschr(b, 0xAB)) bad = 9224;
    }
    if (!bad) bad = KoreanLinesTest();
    if (!bad) bad = AskScreenTest();
    if (!bad) bad = GateScreenTest();
    if (!bad) bad = NameScreenTest();
    if (!bad) bad = TryScreenTest();
    if (!bad) bad = TwoPlayersScreenTest();
    if (!bad) bad = ReportScreenTest();
    /* a long text arrives whole in a file (Korean: three bytes a letter) */
    if (!bad) {
        static wchar_t big[5001]; for (int i = 0; i < 5000; i++) big[i] = 0xD55C;
        GetTempPathW(MAX_PATH - 32, path); wcscat(path, L"ufc6-long-text.txt");
        FILE *f = _wfopen(path, L"wb"); if (f) { WriteUtf8(f, big); if (ftell(f) != 15000) bad = 9228; fclose(f); DeleteFileW(path); }
    }
    /* "Auto for my PC" decides by the English values: a language where two choices have the same word still lists every change */
    if (!bad) {
        LaunchPc pc; ZeroMemory(&pc, sizeof pc); pc.vendor = 0x10DE; pc.dlss = 1; pc.ramGb = 32; pc.threads = 16; pc.monW = 2560; pc.monH = 1440;
        static wchar_t msg[8192];
        for (int mb = 4096; mb <= 24576 && !bad; mb += 4096) {
            int want = 0; pc.vramMb = mb;
            for (int l = 0; l <= UiLangCount(); l++) {   /* the last one: UILANG_SAME, where all choices have the same word */
                UiLangSet(UILANG_EN); TourStart();
                int a[NLOPTS]; memcpy(a, g_lv, sizeof a); LaunchAutoSettings(&pc, a);
                UiLangSet(l < UiLangCount() ? l : UILANG_SAME);
                const int n = AutoText(&pc, a, msg, 8192);
                if (!l) want = n; else if (n != want || !n) bad = 9229;
            }
        }
    }
    /* every language: "Settings" in the sidebar, letter by letter as the numbers lang.py wrote */
    for (int l = 1; l < UiLangCount() && !bad; l++) {
        const unsigned short *codes = UiLangSettings(l);
        if (!codes) continue;                                            /* not translated yet */
        UiLangSet(l); MakeFonts(); TourPage(0, &over); TourDraw(S(1120));
        int seen = 0;
        for (int i = 0; i < g_nseen && !seen; i++) if (g_seen[i].text) {
            int k = 0; while (codes[k] && (unsigned)g_seen[i].text[k] == codes[k]) k++;
            seen = !codes[k] && !g_seen[i].text[k];
        }
        if (!seen) bad = 9221;
    }
    for (int i = 0; i < g_nseen; i++) free(g_seen[i].text);
    free(g_seen); g_seen = NULL;
    UiLangSet(was);
    GdiplusShutdown(tok);
    return bad;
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
    if (cmd && wcsstr(cmd, L"--send-test")) return LaunchSendTest();
    if (cmd && wcsstr(cmd, L"--selftest")) { int r = CoreSelfTest(); if (!r) r = LaunchSelfTest(); if (!r) r = UiLangSelfTest(); return r ? r : UiLangScreenTest(); }
    /* the launcher's language: --lang for this time only, else the chosen one, else the one of Windows */
    int argn = 0, lang = UILANG_UNKNOWN, pagesW = 1120, pagesDpi = 96; const wchar_t *pages = NULL;
    LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &argn);
    for (int i = 1; args && i + 1 < argn; i++) {
        if (!wcscmp(args[i], L"--lang")) lang = UiLangByCode(args[i + 1]);
        else if (!wcscmp(args[i], L"--pages")) pages = args[i + 1];
        else if (!wcscmp(args[i], L"--width")) pagesW = _wtoi(args[i + 1]);
        else if (!wcscmp(args[i], L"--dpi")) pagesDpi = _wtoi(args[i + 1]);
    }
    if (pages) {
        GdiplusStartupInput in; ULONG_PTR t;
        if (GdiplusStartup(&t, &in, NULL) != Ok) return 2;
        UiLangSet(lang == UILANG_UNKNOWN ? UILANG_EN : lang);
        g_dpi = Max(72, Min(pagesDpi, 384)); MakeFonts(); BuildOrder();
        const int r = MakePages(pages, S(Max(700, Min(pagesW, 4000))));
        GdiplusShutdown(t);
        return r;
    }
    if (args) LocalFree(args);
    UiLangSet(lang == UILANG_UNKNOWN ? LaunchLoadUiLang() : lang);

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
        AutoStart(GameRunning());
    }

    ShowWindow(g_wnd, show);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    GdiplusShutdown(tok);
    CoUninitialize();
    return 0;
}
