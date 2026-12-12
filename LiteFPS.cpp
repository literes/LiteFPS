// LiteFPS - tiny FPS overlay for Windows games.
// Frames are counted with ETW present events, nothing is injected into the game.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <evntrace.h>
#include <evntcons.h>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// Release is built without the CRT, so the compiler needs these two.
#ifdef LITEFPS_NOCRT
extern "C" {
#pragma function(memset)
void* __cdecl memset(void* dst, int val, size_t n)
{
    volatile unsigned char* p = (volatile unsigned char*)dst;
    while (n--) *p++ = (unsigned char)val;
    return dst;
}
#pragma function(memcpy)
void* __cdecl memcpy(void* dst, const void* src, size_t n)
{
    volatile unsigned char* d = (volatile unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    while (n--) *d++ = *s++;
    return dst;
}
}
#endif

static const WCHAR kSessionName[]   = L"LiteFPS_Session";
static const WCHAR kHostClass[]     = L"LiteFPS_Host";
static const WCHAR kOverlayClass[]  = L"LiteFPS_Overlay";
static const WCHAR kSettingsClass[] = L"LiteFPS_Settings";
static const WCHAR kPreviewClass[]  = L"LiteFPS_Preview";
static const WCHAR kIniSection[]    = L"LiteFPS";

// Microsoft-Windows-DXGI / D3D9: Present_Start
static const GUID kDxgiProvider = { 0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 } };
static const GUID kD3d9Provider = { 0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 } };
static const USHORT kDxgiPresent = 42;
static const USHORT kD3d9Present = 1;

// Microsoft-Windows-DxgKrnl: fallback that also covers Vulkan/OpenGL
// and games that were already running before we started.
static const GUID kKrnlProvider = { 0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D } };
static const USHORT kKrnlPresentHistory   = 0x00AB;
static const USHORT kKrnlPresentHistoryEx = 0x00D7;
static const USHORT kKrnlPresentInfo      = 0x00B8;
static const ULONGLONG kKrnlKeywords = 0x1ULL | 0x8000000ULL | 0x4000000000000000ULL; // Base | Present | Performance

static const UINT WM_FPS           = WM_APP + 1;
static const UINT WM_TRAY          = WM_APP + 2;
static const UINT WM_SHOW_SETTINGS = WM_APP + 3;
static const ULONG kUpdateMs       = 500;

enum
{
    TIMER_TICK = 1, TIMER_APPLY = 2,
    ID_TRAY_SETTINGS = 1001, ID_TRAY_TOGGLE, ID_TRAY_EXIT,

    CID_PREVIEW = 100,
    CID_TEXT_SW, CID_TEXT_BTN, CID_BYFPS,
    CID_EFFECT, CID_EFF_SW, CID_EFF_BTN,
    CID_SIZE, CID_SIZE_V, CID_SPACING, CID_SPACING_V, CID_OPACITY, CID_OPACITY_V,
    CID_LABEL, CID_CORNER, CID_OFFX, CID_OFFX_V, CID_OFFY, CID_OFFY_V,
    CID_SHOW, CID_RESET, CID_FOOTER
};

// ---------------------------------------------------------------- settings

struct Settings
{
    int textColor;
    int colorByFps;
    int effect;         // 0 none, 1 outline, 2 shadow
    int effectColor;
    int pixelSize;
    int spacing;
    int opacity;        // stored as opacity, shown as transparency
    int showLabel;
    int corner;         // 0 TL, 1 TR, 2 BL, 3 BR
    int offsetX, offsetY;
    int overlayVisible;
};

static const int kSettingsVersion = 3;
static Settings g_set;
static WCHAR    g_iniPath[MAX_PATH + 32];

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void SetDefaults()
{
    g_set.textColor      = RGB(255, 214, 0);
    g_set.colorByFps     = 0;
    g_set.effect         = 1;
    g_set.effectColor    = RGB(0, 0, 0);
    g_set.pixelSize      = 2;
    g_set.spacing        = 1;
    g_set.opacity        = 100;
    g_set.showLabel      = 0;
    g_set.corner         = 0;
    g_set.offsetX        = 12;
    g_set.offsetY        = 12;
    g_set.overlayVisible = 1;
}

static void StrCopyW(WCHAR* dst, const WCHAR* src, int cap)
{
    int i = 0;
    for (; i < cap - 1 && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}

static void StrCatW(WCHAR* dst, const WCHAR* src, int cap)
{
    int i = 0;
    while (i < cap - 1 && dst[i]) ++i;
    StrCopyW(dst + i, src, cap - i);
}

static int IniGet(const WCHAR* key, int def)
{
    return (int)GetPrivateProfileIntW(kIniSection, key, def, g_iniPath);
}

static void IniSet(const WCHAR* key, int v)
{
    WCHAR b[16];
    wsprintfW(b, L"%d", v);
    WritePrivateProfileStringW(kIniSection, key, b, g_iniPath);
}

static void LoadSettings()
{
    g_iniPath[0] = 0;
    if (GetEnvironmentVariableW(L"APPDATA", g_iniPath, MAX_PATH))
    {
        StrCatW(g_iniPath, L"\\LiteFPS", MAX_PATH + 32);
        CreateDirectoryW(g_iniPath, NULL);
        StrCatW(g_iniPath, L"\\settings.ini", MAX_PATH + 32);
    }

    SetDefaults();
    if (!g_iniPath[0] || IniGet(L"Version", 0) != kSettingsVersion)
        return;

    g_set.textColor      = IniGet(L"TextColor", g_set.textColor) & 0xFFFFFF;
    g_set.colorByFps     = IniGet(L"ColorByFps", g_set.colorByFps) ? 1 : 0;
    g_set.effect         = Clamp(IniGet(L"Effect", g_set.effect), 0, 2);
    g_set.effectColor    = IniGet(L"EffectColor", g_set.effectColor) & 0xFFFFFF;
    g_set.pixelSize      = Clamp(IniGet(L"PixelSize", g_set.pixelSize), 1, 16);
    g_set.spacing        = Clamp(IniGet(L"Spacing", g_set.spacing), 0, 4);
    g_set.opacity        = Clamp(IniGet(L"Opacity", g_set.opacity), 10, 100);
    g_set.showLabel      = IniGet(L"ShowLabel", g_set.showLabel) ? 1 : 0;
    g_set.corner         = Clamp(IniGet(L"Corner", g_set.corner), 0, 3);
    g_set.offsetX        = Clamp(IniGet(L"OffsetX", g_set.offsetX), 0, 500);
    g_set.offsetY        = Clamp(IniGet(L"OffsetY", g_set.offsetY), 0, 500);
    g_set.overlayVisible = IniGet(L"OverlayVisible", g_set.overlayVisible) ? 1 : 0;
}

static void SaveSettings()
{
    if (!g_iniPath[0])
        return;
    IniSet(L"Version",        kSettingsVersion);
    IniSet(L"TextColor",      g_set.textColor);
    IniSet(L"ColorByFps",     g_set.colorByFps);
    IniSet(L"Effect",         g_set.effect);
    IniSet(L"EffectColor",    g_set.effectColor);
    IniSet(L"PixelSize",      g_set.pixelSize);
    IniSet(L"Spacing",        g_set.spacing);
    IniSet(L"Opacity",        g_set.opacity);
    IniSet(L"ShowLabel",      g_set.showLabel);
    IniSet(L"Corner",         g_set.corner);
    IniSet(L"OffsetX",        g_set.offsetX);
    IniSet(L"OffsetY",        g_set.offsetY);
    IniSet(L"OverlayVisible", g_set.overlayVisible);
}

// ---------------------------------------------------------------- state

static HINSTANCE     g_inst;
static HWND          g_host;        // hidden window: tray, timers, messages from ETW
static HWND          g_overlay;
static HWND          g_settingsWnd;
static HWINEVENTHOOK g_hook;
static UINT          g_msgTaskbarCreated;
static HICON         g_iconSmall, g_iconBig;

static int           g_fps = -1;
static ULONGLONG     g_lastFpsTick;
static bool          g_applyPending;

static ULONGLONG          g_qpcFreq;
static volatile ULONGLONG g_intervalTicks;
static volatile LONG      g_targetPid;

// ---------------------------------------------------------------- pixel font

// 5x7 glyphs, one byte per row, low 5 bits used.
static const BYTE kGlyphs[14][7] =
{
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, // 0
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, // 1
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, // 2
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, // 3
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, // 4
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, // 5
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, // 6
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, // 7
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, // 8
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, // 9
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, // F
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, // P
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, // S
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 }, // -
};

static const BYTE* Glyph(char c)
{
    if (c >= '0' && c <= '9') return kGlyphs[c - '0'];
    switch (c)
    {
    case 'F': return kGlyphs[10];
    case 'P': return kGlyphs[11];
    case 'S': return kGlyphs[12];
    case '-': return kGlyphs[13];
    }
    return NULL;
}

static UINT32 ToPixel(COLORREF c)
{
    return 0xFF000000u | ((UINT32)GetRValue(c) << 16) | ((UINT32)GetGValue(c) << 8) | GetBValue(c);
}

static void FillBlock(UINT32* px, int bw, int bh, int x, int y, int w, int h, UINT32 c)
{
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > bw) x1 = bw;
    if (y1 > bh) y1 = bh;
    for (int yy = y; yy < y1; ++yy)
    {
        UINT32* row = px + (SIZE_T)yy * bw;
        for (int xx = x; xx < x1; ++xx)
            row[xx] = c;
    }
}

static void DrawStr(UINT32* px, int bw, int bh, int x, int y, const char* s, int n,
                    int unit, int spacing, UINT32 color)
{
    const int adv = (5 + spacing) * unit;
    for (int i = 0; i < n; ++i, x += adv)
    {
        const BYTE* g = Glyph(s[i]);
        if (!g)
            continue;
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col)
                if (g[row] & (0x10 >> col))
                    FillBlock(px, bw, bh, x + col * unit, y + row * unit, unit, unit, color);
    }
}

static void DrawFancy(UINT32* px, int bw, int bh, int x, int y, const char* s, int n,
                      int unit, int spacing, int effect, int shift, UINT32 color, UINT32 effColor)
{
    if (effect == 1)
    {
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx || dy)
                    DrawStr(px, bw, bh, x + dx * shift, y + dy * shift, s, n, unit, spacing, effColor);
    }
    else if (effect == 2)
    {
        DrawStr(px, bw, bh, x + shift, y + shift, s, n, unit, spacing, effColor);
    }
    DrawStr(px, bw, bh, x, y, s, n, unit, spacing, color);
}

static void MeasureFancy(int n, int unit, int spacing, int effect, int* padL, int* w, int* h)
{
    const int pl = effect == 1 ? unit : 0;
    const int pr = effect != 0 ? unit : 0;
    const int textW = n > 0 ? n * (5 + spacing) * unit - spacing * unit : 0;
    *padL = pl;
    *w = pl + textW + pr;
    *h = pl + 7 * unit + pr;
}

static COLORREF FpsColor(int fps)
{
    if (g_set.colorByFps)
        return (fps < 0 || fps >= 60) ? RGB(0, 230, 118) : fps >= 30 ? RGB(255, 214, 0) : RGB(255, 82, 82);
    return (COLORREF)g_set.textColor;
}

static int FormatFps(char* buf, int fps)
{
    if (fps >= 0)
        return wsprintfA(buf, g_set.showLabel ? "%d FPS" : "%d", fps);
    return wsprintfA(buf, g_set.showLabel ? "-- FPS" : "--");
}

static HBITMAP CreateDib32(HDC dc, int w, int h, UINT32** bits)
{
    BITMAPINFO bi;
    SecureZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;    // top-down
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)bits, NULL, 0);
}

// ---------------------------------------------------------------- overlay

static HDC      g_ovDC;
static HBITMAP  g_ovBmp;
static HGDIOBJ  g_ovOld;
static UINT32*  g_ovBits;
static int      g_ovW, g_ovH;
static char     g_ovLastText[16];
static COLORREF g_ovLastColor;

static void FreeOverlayDib()
{
    if (g_ovBmp)
    {
        SelectObject(g_ovDC, g_ovOld);
        DeleteObject(g_ovBmp);
        g_ovBmp = NULL;
    }
}

static bool EnsureOverlayDib(int w, int h)
{
    if (g_ovBmp && w == g_ovW && h == g_ovH)
        return true;
    if (!g_ovDC)
        g_ovDC = CreateCompatibleDC(NULL);
    FreeOverlayDib();
    g_ovBmp = CreateDib32(g_ovDC, w, h, &g_ovBits);
    if (!g_ovBmp)
        return false;
    g_ovOld = SelectObject(g_ovDC, g_ovBmp);
    g_ovW = w;
    g_ovH = h;
    return true;
}

static void UpdateOverlay(bool force)
{
    char txt[16];
    const int n = FormatFps(txt, g_fps);

    if (!g_set.overlayVisible)
    {
        ShowWindow(g_overlay, SW_HIDE);
        g_ovLastText[0] = 0;
        return;
    }

    const COLORREF color = FpsColor(g_fps);
    if (!force && color == g_ovLastColor && lstrcmpA(txt, g_ovLastText) == 0 && IsWindowVisible(g_overlay))
        return;
    lstrcpynA(g_ovLastText, txt, sizeof(g_ovLastText));
    g_ovLastColor = color;

    const int unit = g_set.pixelSize;
    int pad, w, h;
    MeasureFancy(n, unit, g_set.spacing, g_set.effect, &pad, &w, &h);
    if (!EnsureOverlayDib(w, h))
        return;

    FillBlock(g_ovBits, w, h, 0, 0, w, h, 0);
    DrawFancy(g_ovBits, w, h, pad, pad, txt, n, unit, g_set.spacing, g_set.effect, unit,
              ToPixel(color), ToPixel((COLORREF)g_set.effectColor));

    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    POINT dst = { (g_set.corner & 1) ? sw - w - g_set.offsetX : g_set.offsetX,
                  (g_set.corner & 2) ? sh - h - g_set.offsetY : g_set.offsetY };
    SIZE  sz  = { w, h };
    POINT src = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, (BYTE)(g_set.opacity * 255 / 100), AC_SRC_ALPHA };

    HDC screen = GetDC(NULL);
    UpdateLayeredWindow(g_overlay, screen, &dst, &sz, g_ovDC, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, screen);

    if (!IsWindowVisible(g_overlay))
    {
        ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
        SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

// Same yellow "F" as LiteFPS.ico, drawn at runtime so it is sharp at any DPI.
static HICON MakeIcon(int size)
{
    size = Clamp(size, 16, 256);

    UINT32* px = NULL;
    HBITMAP color = CreateDib32(NULL, size, size, &px);
    if (!color)
        return NULL;
    FillBlock(px, size, size, 0, 0, size, size, 0);

    const int unit = size / 8 > 1 ? size / 8 : 1;
    const int outline = size / 32 > 1 ? size / 32 : 1;
    DrawFancy(px, size, size, (size - 5 * unit) / 2, (size - 7 * unit) / 2, "F", 1, unit, 0, 1, outline,
              ToPixel(RGB(255, 214, 0)), ToPixel(RGB(20, 20, 20)));
    GdiFlush();

    // Mask is unused for 32-bit icons but must exist and be empty.
    void* zeros = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)((size + 15) / 16) * 2 * size);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, zeros);
    HeapFree(GetProcessHeap(), 0, zeros);

    ICONINFO ii;
    ii.fIcon    = TRUE;
    ii.xHotspot = 0;
    ii.yHotspot = 0;
    ii.hbmMask  = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

// ---------------------------------------------------------------- ETW

struct TraceProps
{
    EVENT_TRACE_PROPERTIES p;
    WCHAR name[64];
};

static TraceProps  g_props;
static TRACEHANDLE g_session;
static TRACEHANDLE g_trace;
static bool        g_traceOpen;
static HANDLE      g_etwThread;

// Only touched from the ETW thread.
static ULONG     s_pid;
static ULONGLONG s_t0;
static ULONGLONG s_frames;
static int       s_mode;    // 0 unknown, 1 DXGI/D3D9, 2 kernel
static USHORT    s_krnlId;

static VOID WINAPI OnEvent(PEVENT_RECORD rec)
{
    const EVENT_HEADER& h = rec->EventHeader;
    const ULONG target = (ULONG)g_targetPid;
    if (h.ProcessId != target)
        return;

    const USHORT id = h.EventDescriptor.Id;
    int src = 0;
    if ((id == kDxgiPresent && InlineIsEqualGUID(h.ProviderId, kDxgiProvider)) ||
        (id == kD3d9Present && InlineIsEqualGUID(h.ProviderId, kD3d9Provider)))
        src = 1;
    else if (InlineIsEqualGUID(h.ProviderId, kKrnlProvider))
        src = 2;
    if (!src)
        return;

    if (target != s_pid)
    {
        s_pid = target;
        s_mode = 0;
        s_t0 = 0;
    }

    // One frame produces several events. Count a single source per game:
    // DXGI/D3D9 when available, otherwise one specific kernel event.
    if (src == 1)
    {
        if (s_mode != 1) { s_mode = 1; s_t0 = 0; }
    }
    else
    {
        if (s_mode == 1)
            return;
        if (s_mode == 0) { s_mode = 2; s_krnlId = id; s_t0 = 0; }
        else if (id != s_krnlId)
            return;
    }

    const ULONGLONG ts = (ULONGLONG)h.TimeStamp.QuadPart;
    if (s_t0 == 0)
    {
        s_t0 = ts;
        s_frames = 0;
        return;
    }
    if ((LONGLONG)(ts - s_t0) <= 0)
        return;

    ++s_frames;
    const ULONGLONG dt = ts - s_t0;
    const ULONGLONG interval = g_intervalTicks;
    if (dt < interval)
        return;

    ULONGLONG gap = interval * 3;
    if (gap < g_qpcFreq * 2)
        gap = g_qpcFreq * 2;
    if (dt <= gap)
    {
        const ULONGLONG fps10 = s_frames * g_qpcFreq * 10 / dt;
        PostMessageW(g_host, WM_FPS, (WPARAM)((fps10 + 5) / 10), 0);
    }
    s_t0 = ts;
    s_frames = 0;
}

static DWORD WINAPI EtwThread(LPVOID)
{
    ProcessTrace(&g_trace, 1, NULL, NULL);
    return 0;
}

static void InitProps()
{
    SecureZeroMemory(&g_props, sizeof(g_props));
    g_props.p.Wnode.BufferSize    = sizeof(g_props);
    g_props.p.Wnode.Flags         = WNODE_FLAG_TRACED_GUID;
    g_props.p.Wnode.ClientContext = 1;      // QPC timestamps
    g_props.p.LogFileMode         = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING;
    g_props.p.BufferSize          = 8;      // KB
    g_props.p.MinimumBuffers      = 4;
    g_props.p.MaximumBuffers      = 16;
    g_props.p.FlushTimer          = 1;
    g_props.p.LoggerNameOffset    = sizeof(EVENT_TRACE_PROPERTIES);
}

static void EnableProvider(const GUID& provider, const USHORT* ids, USHORT count,
                           UCHAR level, ULONGLONG keywords)
{
    struct { EVENT_FILTER_EVENT_ID f; USHORT more[4]; } filter;
    SecureZeroMemory(&filter, sizeof(filter));
    filter.f.FilterIn = TRUE;
    filter.f.Count    = count;
    for (USHORT i = 0; i < count; ++i)
        filter.f.Events[i] = ids[i];

    EVENT_FILTER_DESCRIPTOR fd;
    fd.Ptr  = (ULONGLONG)(ULONG_PTR)&filter;
    fd.Size = (ULONG)(FIELD_OFFSET(EVENT_FILTER_EVENT_ID, Events) + sizeof(USHORT) * count);
    fd.Type = EVENT_FILTER_TYPE_EVENT_ID;

    ENABLE_TRACE_PARAMETERS etp;
    SecureZeroMemory(&etp, sizeof(etp));
    etp.Version          = ENABLE_TRACE_PARAMETERS_VERSION_2;
    etp.EnableFilterDesc = &fd;
    etp.FilterDescCount  = 1;

    if (EnableTraceEx2(g_session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                       level, keywords, 0, 0, &etp) != ERROR_SUCCESS)
    {
        // Old Windows without event id filtering.
        EnableTraceEx2(g_session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                       level, keywords, 0, 0, NULL);
    }
}

static ULONG StartEtw()
{
    // A crashed previous run can leave the session behind.
    InitProps();
    ControlTraceW(0, kSessionName, &g_props.p, EVENT_TRACE_CONTROL_STOP);

    InitProps();
    ULONG st = StartTraceW(&g_session, kSessionName, &g_props.p);
    if (st == ERROR_INVALID_PARAMETER)
    {
        InitProps();
        g_props.p.LogFileMode    = EVENT_TRACE_REAL_TIME_MODE;
        g_props.p.MinimumBuffers = 0;
        g_props.p.MaximumBuffers = 0;
        st = StartTraceW(&g_session, kSessionName, &g_props.p);
    }
    if (st != ERROR_SUCCESS)
    {
        g_session = 0;
        return st;
    }

    EVENT_TRACE_LOGFILEW log;
    SecureZeroMemory(&log, sizeof(log));
    log.LoggerName          = (LPWSTR)kSessionName;
    log.ProcessTraceMode    = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD |
                              PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback = OnEvent;

    g_trace = OpenTraceW(&log);
    if (g_trace == INVALID_PROCESSTRACE_HANDLE)
    {
        st = GetLastError();
        InitProps();
        ControlTraceW(g_session, NULL, &g_props.p, EVENT_TRACE_CONTROL_STOP);
        g_session = 0;
        return st ? st : ERROR_GEN_FAILURE;
    }
    g_traceOpen = true;
    g_etwThread = CreateThread(NULL, 0, EtwThread, NULL, 0, NULL);

    static const USHORT dxgiIds[] = { kDxgiPresent };
    static const USHORT d3d9Ids[] = { kD3d9Present };
    static const USHORT krnlIds[] = { kKrnlPresentHistoryEx, kKrnlPresentHistory, kKrnlPresentInfo };
    EnableProvider(kDxgiProvider, dxgiIds, 1, TRACE_LEVEL_VERBOSE, ~0ULL);
    EnableProvider(kD3d9Provider, d3d9Ids, 1, TRACE_LEVEL_VERBOSE, ~0ULL);
    EnableProvider(kKrnlProvider, krnlIds, 3, TRACE_LEVEL_INFORMATION, kKrnlKeywords);
    return ERROR_SUCCESS;
}

static void StopEtw()
{
    if (g_session)
    {
        InitProps();
        ControlTraceW(g_session, NULL, &g_props.p, EVENT_TRACE_CONTROL_STOP);
        g_session = 0;
    }
    if (g_traceOpen)
    {
        CloseTrace(g_trace);
        g_traceOpen = false;
    }
    if (g_etwThread)
    {
        WaitForSingleObject(g_etwThread, 2000);
        CloseHandle(g_etwThread);
        g_etwThread = NULL;
    }
}

// ---------------------------------------------------------------- settings window
// Everything here (fonts, brushes, preview bitmap) only lives while the window is open.

static int    g_dpi = 96;
static HFONT  g_uiFont, g_uiBold;
static HBRUSH g_brText, g_brEffect;

static HDC     g_pvDC;
static HBITMAP g_pvBmp;
static HGDIOBJ g_pvOld;
static UINT32* g_pvBits;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

template <class T> static void DeleteGdi(T& obj)
{
    if (obj)
    {
        DeleteObject(obj);
        obj = NULL;
    }
}

// Preview is half dark, half light so you can see how the text reads on both.
static void PaintPreview(HWND hwnd, HDC dc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0)
        return;

    if (!g_pvBmp)
    {
        g_pvDC  = CreateCompatibleDC(dc);
        g_pvBmp = CreateDib32(dc, w, h, &g_pvBits);
        if (!g_pvDC || !g_pvBmp)
            return;
        g_pvOld = SelectObject(g_pvDC, g_pvBmp);
    }

    UINT32* px = g_pvBits;
    FillBlock(px, w, h, 0, 0, w / 2, h, ToPixel(RGB(28, 28, 32)));
    FillBlock(px, w, h, w / 2, 0, w - w / 2, h, ToPixel(RGB(205, 215, 225)));

    char txt[16];
    const int n = wsprintfA(txt, g_set.showLabel ? "%d FPS" : "%d", 144);
    const int unit = g_set.pixelSize;
    int pad, tw, th;
    MeasureFancy(n, unit, g_set.spacing, g_set.effect, &pad, &tw, &th);

    UINT32* tb = (UINT32*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)tw * th * 4);
    if (tb)
    {
        DrawFancy(tb, tw, th, pad, pad, txt, n, unit, g_set.spacing, g_set.effect, unit,
                  ToPixel(FpsColor(144)), ToPixel((COLORREF)g_set.effectColor));

        // Blend onto the background using the overlay opacity.
        const int ox = (w - tw) / 2, oy = (h - th) / 2;
        const UINT32 a = (UINT32)g_set.opacity * 255 / 100;
        for (int y = 0; y < th; ++y)
        {
            const int yy = oy + y;
            if (yy < 0 || yy >= h) continue;
            for (int x = 0; x < tw; ++x)
            {
                const int xx = ox + x;
                const UINT32 s = tb[y * tw + x];
                if (xx < 0 || xx >= w || !(s >> 24)) continue;
                UINT32& d = px[yy * w + xx];
                UINT32 r = (((s >> 16) & 255) * a + ((d >> 16) & 255) * (255 - a)) / 255;
                UINT32 g = (((s >> 8) & 255) * a + ((d >> 8) & 255) * (255 - a)) / 255;
                UINT32 b = ((s & 255) * a + (d & 255) * (255 - a)) / 255;
                d = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
        HeapFree(GetProcessHeap(), 0, tb);
    }
    GdiFlush();
    BitBlt(dc, 0, 0, w, h, g_pvDC, 0, 0, SRCCOPY);
}

static LRESULT CALLBACK PreviewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        PaintPreview(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        if (g_pvBmp) { SelectObject(g_pvDC, g_pvOld); DeleteObject(g_pvBmp); g_pvBmp = NULL; }
        if (g_pvDC)  { DeleteDC(g_pvDC); g_pvDC = NULL; }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND Ctl(HWND parent, const WCHAR* cls, const WCHAR* text, DWORD style,
                int x, int y, int w, int h, int id, DWORD exStyle = 0)
{
    HWND c = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
                             S(x), S(y), S(w), S(h), parent, (HMENU)(INT_PTR)id, g_inst, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_uiFont, FALSE);
    return c;
}

static void Label(HWND p, const WCHAR* text, int x, int y)
{
    Ctl(p, L"STATIC", text, SS_LEFT | SS_CENTERIMAGE, x, y, 118, 24, 0);
}

static void Header(HWND p, const WCHAR* text, int x, int y)
{
    HWND c = Ctl(p, L"STATIC", text, SS_LEFT, x, y, 340, 20, 0);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_uiBold, FALSE);
}

static void Slider(HWND p, int id, int x, int y, int lo, int hi)
{
    HWND t = Ctl(p, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x, y, 200, 26, id);
    SendMessageW(t, TBM_SETRANGEMIN, FALSE, lo);
    SendMessageW(t, TBM_SETRANGEMAX, TRUE, hi);
    Ctl(p, L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, x + 206, y, 60, 24, id + 1);   // value label
}

static void Combo(HWND p, int id, int x, int y, int w, const WCHAR* const* items, int count)
{
    HWND c = Ctl(p, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x, y, w, 200, id);
    for (int i = 0; i < count; ++i)
        SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)items[i]);
}

static void SetLabel(HWND w, int id, const WCHAR* fmt, int v)
{
    WCHAR b[24], cur[24];
    wsprintfW(b, fmt, v);
    GetDlgItemTextW(w, id, cur, 24);
    if (lstrcmpW(b, cur) != 0)
        SetDlgItemTextW(w, id, b);
}

static void UpdateValueLabels(HWND w)
{
    SetLabel(w, CID_SIZE_V,    L"%d px", g_set.pixelSize);
    SetLabel(w, CID_SPACING_V, L"%d",    g_set.spacing);
    SetLabel(w, CID_OPACITY_V, L"%d%%",  100 - g_set.opacity);
    SetLabel(w, CID_OFFX_V,    L"%d px", g_set.offsetX);
    SetLabel(w, CID_OFFY_V,    L"%d px", g_set.offsetY);
}

static void SyncControls(HWND w)
{
    CheckDlgButton(w, CID_BYFPS, g_set.colorByFps ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, CID_LABEL, g_set.showLabel ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, CID_SHOW,  g_set.overlayVisible ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(w, CID_EFFECT,  CB_SETCURSEL, g_set.effect, 0);
    SendDlgItemMessageW(w, CID_CORNER,  CB_SETCURSEL, g_set.corner, 0);
    SendDlgItemMessageW(w, CID_SIZE,    TBM_SETPOS, TRUE, g_set.pixelSize);
    SendDlgItemMessageW(w, CID_SPACING, TBM_SETPOS, TRUE, g_set.spacing);
    SendDlgItemMessageW(w, CID_OPACITY, TBM_SETPOS, TRUE, 100 - g_set.opacity);
    SendDlgItemMessageW(w, CID_OFFX,    TBM_SETPOS, TRUE, g_set.offsetX);
    SendDlgItemMessageW(w, CID_OFFY,    TBM_SETPOS, TRUE, g_set.offsetY);
    EnableWindow(GetDlgItem(w, CID_EFF_BTN), g_set.effect != 0);
    EnableWindow(GetDlgItem(w, CID_TEXT_BTN), !g_set.colorByFps);

    DeleteGdi(g_brText);
    DeleteGdi(g_brEffect);
    g_brText   = CreateSolidBrush((COLORREF)g_set.textColor);
    g_brEffect = CreateSolidBrush((COLORREF)g_set.effectColor);

    UpdateValueLabels(w);
    InvalidateRect(GetDlgItem(w, CID_TEXT_SW), NULL, TRUE);
    InvalidateRect(GetDlgItem(w, CID_EFF_SW), NULL, TRUE);
    InvalidateRect(GetDlgItem(w, CID_PREVIEW), NULL, FALSE);
}

// Sliders fire a lot of messages; redraw the overlay at most ~30 times a second.
static void ApplySettings()
{
    if (!g_applyPending)
    {
        g_applyPending = true;
        SetTimer(g_host, TIMER_APPLY, 33, NULL);
    }
    if (g_settingsWnd)
        InvalidateRect(GetDlgItem(g_settingsWnd, CID_PREVIEW), NULL, FALSE);
}

// comdlg32 is loaded only while the color picker is open.
static bool PickColor(HWND owner, int* color)
{
    typedef BOOL (WINAPI* ChooseColorFn)(LPCHOOSECOLORW);
    static COLORREF custom[16];

    HMODULE dlg = LoadLibraryW(L"comdlg32.dll");
    if (!dlg)
        return false;
    ChooseColorFn chooseColor = (ChooseColorFn)GetProcAddress(dlg, "ChooseColorW");

    CHOOSECOLORW cc;
    SecureZeroMemory(&cc, sizeof(cc));
    cc.lStructSize  = sizeof(cc);
    cc.hwndOwner    = owner;
    cc.rgbResult    = (COLORREF)*color;
    cc.lpCustColors = custom;
    cc.Flags        = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR;

    const bool ok = chooseColor && chooseColor(&cc);
    if (ok)
        *color = (int)(cc.rgbResult & 0xFFFFFF);
    FreeLibrary(dlg);
    return ok;
}

static void BuildSettingsUI(HWND w)
{
    static const WCHAR* const effects[] = { L"None", L"Outline", L"Shadow" };
    static const WCHAR* const corners[] = { L"Top left", L"Top right", L"Bottom left", L"Bottom right" };

    g_uiFont = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_uiBold = CreateFontW(-MulDiv(10, g_dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    Ctl(w, kPreviewClass, L"", 0, 16, 12, 744, 96, CID_PREVIEW, WS_EX_CLIENTEDGE);

    int x = 16, c = 136, y = 124;
    Header(w, L"Appearance", x, y);
    y += 26; Label(w, L"Text color", x, y);
    Ctl(w, L"STATIC", L"", SS_NOTIFY | WS_BORDER, c, y + 1, 44, 22, CID_TEXT_SW);
    Ctl(w, L"BUTTON", L"Choose...", BS_PUSHBUTTON | WS_TABSTOP, c + 52, y, 96, 26, CID_TEXT_BTN);
    y += 32; Ctl(w, L"BUTTON", L"Color by FPS", BS_AUTOCHECKBOX | WS_TABSTOP, c, y, 250, 24, CID_BYFPS);
    y += 30; Label(w, L"Effect", x, y);         Combo(w, CID_EFFECT, c, y, 148, effects, 3);
    y += 32; Label(w, L"Effect color", x, y);
    Ctl(w, L"STATIC", L"", SS_NOTIFY | WS_BORDER, c, y + 1, 44, 22, CID_EFF_SW);
    Ctl(w, L"BUTTON", L"Choose...", BS_PUSHBUTTON | WS_TABSTOP, c + 52, y, 96, 26, CID_EFF_BTN);
    y += 32; Label(w, L"Pixel size", x, y);     Slider(w, CID_SIZE, c - 4, y, 1, 16);
    y += 32; Label(w, L"Letter spacing", x, y); Slider(w, CID_SPACING, c - 4, y, 0, 4);
    y += 32; Label(w, L"Transparency", x, y);   Slider(w, CID_OPACITY, c - 4, y, 0, 90);
    y += 32; Ctl(w, L"BUTTON", L"Show \"FPS\" label", BS_AUTOCHECKBOX | WS_TABSTOP, c, y, 250, 24, CID_LABEL);

    x = 416; c = 536; y = 124;
    Header(w, L"Position", x, y);
    y += 26; Label(w, L"Corner", x, y);         Combo(w, CID_CORNER, c, y, 160, corners, 4);
    y += 32; Label(w, L"Offset X", x, y);       Slider(w, CID_OFFX, c - 4, y, 0, 500);
    y += 32; Label(w, L"Offset Y", x, y);       Slider(w, CID_OFFY, c - 4, y, 0, 500);
    y += 40; Ctl(w, L"BUTTON", L"Show overlay", BS_AUTOCHECKBOX | WS_TABSTOP, c, y, 220, 24, CID_SHOW);

    Ctl(w, L"BUTTON", L"Reset to defaults", BS_PUSHBUTTON | WS_TABSTOP, 560, 414, 200, 30, CID_RESET);
    Ctl(w, L"STATIC", L"Literes \u00A9", SS_CENTER, 16, 456, 744, 20, CID_FOOTER);

    SyncControls(w);
}

static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        g_settingsWnd = hwnd;
        BuildSettingsUI(hwnd);
        return 0;

    case WM_CTLCOLORSTATIC:
    {
        const int id = GetDlgCtrlID((HWND)lp);
        if (id == CID_TEXT_SW)
            return (LRESULT)(g_set.colorByFps ? GetSysColorBrush(COLOR_BTNFACE) : g_brText);
        if (id == CID_EFF_SW)
            return (LRESULT)(g_set.effect ? g_brEffect : GetSysColorBrush(COLOR_BTNFACE));
        if (id == CID_FOOTER)
        {
            SetTextColor((HDC)wp, RGB(120, 120, 120));
            SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    }

    case WM_HSCROLL:
    {
        const int id = GetDlgCtrlID((HWND)lp);
        int* field;
        switch (id)
        {
        case CID_SIZE:    field = &g_set.pixelSize; break;
        case CID_SPACING: field = &g_set.spacing;   break;
        case CID_OPACITY: field = &g_set.opacity;   break;
        case CID_OFFX:    field = &g_set.offsetX;   break;
        case CID_OFFY:    field = &g_set.offsetY;   break;
        default: return 0;
        }
        int pos = (int)SendMessageW((HWND)lp, TBM_GETPOS, 0, 0);
        if (id == CID_OPACITY)
            pos = 100 - pos;
        if (pos != *field)
        {
            *field = pos;
            UpdateValueLabels(hwnd);
            ApplySettings();
        }
        return 0;
    }

    case WM_COMMAND:
    {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        switch (id)
        {
        case CID_TEXT_BTN:
        case CID_TEXT_SW:
            if (!g_set.colorByFps && (id == CID_TEXT_BTN || code == STN_CLICKED) &&
                PickColor(hwnd, &g_set.textColor))
            {
                SyncControls(hwnd);
                ApplySettings();
            }
            return 0;
        case CID_EFF_BTN:
        case CID_EFF_SW:
            if (g_set.effect && (id == CID_EFF_BTN || code == STN_CLICKED) &&
                PickColor(hwnd, &g_set.effectColor))
            {
                SyncControls(hwnd);
                ApplySettings();
            }
            return 0;
        case CID_BYFPS:
            g_set.colorByFps = IsDlgButtonChecked(hwnd, id) == BST_CHECKED;
            SyncControls(hwnd);
            ApplySettings();
            return 0;
        case CID_LABEL:
            g_set.showLabel = IsDlgButtonChecked(hwnd, id) == BST_CHECKED;
            ApplySettings();
            return 0;
        case CID_SHOW:
            g_set.overlayVisible = IsDlgButtonChecked(hwnd, id) == BST_CHECKED;
            ApplySettings();
            return 0;
        case CID_EFFECT:
        case CID_CORNER:
            if (code == CBN_SELCHANGE)
            {
                const int sel = (int)SendDlgItemMessageW(hwnd, id, CB_GETCURSEL, 0, 0);
                if (id == CID_EFFECT) g_set.effect = Clamp(sel, 0, 2);
                else                  g_set.corner = Clamp(sel, 0, 3);
                SyncControls(hwnd);
                ApplySettings();
            }
            return 0;
        case CID_RESET:
            SetDefaults();
            SyncControls(hwnd);
            ApplySettings();
            return 0;
        case IDCANCEL:      // Esc
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);    // app keeps running in the tray
        return 0;

    case WM_DESTROY:
        g_settingsWnd = NULL;
        SaveSettings();
        return 0;

    case WM_NCDESTROY:      // children are gone by now
        DeleteGdi(g_brText);
        DeleteGdi(g_brEffect);
        DeleteGdi(g_uiFont);
        DeleteGdi(g_uiBold);
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowSettings()
{
    if (g_settingsWnd)
    {
        ShowWindow(g_settingsWnd, SW_RESTORE);
        SetForegroundWindow(g_settingsWnd);
        return;
    }

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, S(776), S(486) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    const int w = r.right - r.left, h = r.bottom - r.top;

    HWND wnd = CreateWindowExW(0, kSettingsClass, L"LiteFPS Settings", style,
                               (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                               (GetSystemMetrics(SM_CYSCREEN) - h) / 2,
                               w, h, NULL, NULL, g_inst, NULL);
    if (wnd)
    {
        ShowWindow(wnd, SW_SHOWNORMAL);
        SetForegroundWindow(wnd);
    }
}

// ---------------------------------------------------------------- tray

static NOTIFYICONDATAW g_nid;

static void TrayAdd()
{
    SecureZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize           = sizeof(g_nid);
    g_nid.hWnd             = g_host;
    g_nid.uID              = 1;
    g_nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon            = g_iconSmall;
    StrCopyW(g_nid.szTip, L"LiteFPS", 128);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}

static void TrayMenu(int x, int y)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_TRAY_SETTINGS, L"Settings...");
    AppendMenuW(m, MF_STRING | (g_set.overlayVisible ? MF_CHECKED : 0), ID_TRAY_TOGGLE, L"Show overlay");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(m, ID_TRAY_SETTINGS, FALSE);

    // Without this the menu doesn't close when you click elsewhere.
    SetForegroundWindow(g_host);
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN |
                     (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN),
                     x, y, g_host, NULL);
    PostMessageW(g_host, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static void ToggleOverlay()
{
    g_set.overlayVisible = !g_set.overlayVisible;
    if (g_settingsWnd)
        CheckDlgButton(g_settingsWnd, CID_SHOW, g_set.overlayVisible ? BST_CHECKED : BST_UNCHECKED);
    UpdateOverlay(true);
}

// ---------------------------------------------------------------- foreground tracking

static void SetTarget(HWND fg)
{
    DWORD pid = 0;
    if (fg)
        GetWindowThreadProcessId(fg, &pid);
    if (pid == 0 || pid == GetCurrentProcessId())
        return;     // our own windows: keep tracking the previous game

    if ((LONG)pid != g_targetPid)
    {
        InterlockedExchange(&g_targetPid, (LONG)pid);
        g_fps = -1;
        UpdateOverlay(false);
    }
    if (IsWindowVisible(g_overlay))
        SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD)
{
    SetTarget(hwnd);
}

// ---------------------------------------------------------------- host window

static LRESULT CALLBACK HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_msgTaskbarCreated && msg != 0)
    {
        TrayAdd();      // explorer restarted
        return 0;
    }

    switch (msg)
    {
    case WM_FPS:
        g_fps = (int)wp;
        g_lastFpsTick = GetTickCount64();
        UpdateOverlay(false);
        return 0;

    case WM_TIMER:
        if (wp == TIMER_APPLY)
        {
            KillTimer(hwnd, TIMER_APPLY);
            g_applyPending = false;
            UpdateOverlay(true);
        }
        else
        {
            static int ticks;
            if (g_fps >= 0 && GetTickCount64() - g_lastFpsTick > 3000)
            {
                g_fps = -1;     // game stopped presenting
                UpdateOverlay(false);
            }
            // Give back pages we touched once and don't need anymore.
            if (!g_settingsWnd && ++ticks % 15 == 0)
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        }
        return 0;

    case WM_TRAY:
        switch (LOWORD(lp))
        {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_LBUTTONDBLCLK:
            ShowSettings();
            break;
        case WM_CONTEXTMENU:
            TrayMenu((short)LOWORD(wp), (short)HIWORD(wp));
            break;
        }
        return 0;

    case WM_SHOW_SETTINGS:
        ShowSettings();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case ID_TRAY_SETTINGS: ShowSettings(); break;
        case ID_TRAY_TOGGLE:   ToggleOverlay(); break;
        case ID_TRAY_EXIT:     DestroyWindow(hwnd); break;
        }
        return 0;

    case WM_DISPLAYCHANGE:
        UpdateOverlay(true);
        return 0;

    case WM_ENDSESSION:
        if (wp)
        {
            SaveSettings();
            StopEtw();
        }
        return 0;

    case WM_DESTROY:
        if (g_settingsWnd)
            DestroyWindow(g_settingsWnd);
        SaveSettings();
        KillTimer(hwnd, TIMER_TICK);
        if (g_hook)
            UnhookWinEvent(g_hook);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        StopEtw();
        if (g_overlay)
            DestroyWindow(g_overlay);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- main

static void RegisterClasses()
{
    WNDCLASSEXW wc;
    SecureZeroMemory(&wc, sizeof(wc));
    wc.cbSize    = sizeof(wc);
    wc.hInstance = g_inst;
    wc.hCursor   = LoadCursorW(NULL, IDC_ARROW);

    wc.lpfnWndProc   = HostProc;
    wc.lpszClassName = kHostClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = DefWindowProcW;
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = PreviewProc;
    wc.lpszClassName = kPreviewClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = SettingsProc;
    wc.lpszClassName = kSettingsClass;
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.hIcon         = g_iconBig;
    wc.hIconSm       = g_iconSmall;
    RegisterClassExW(&wc);
}

static int AppMain()
{
    HANDLE mutex = CreateMutexW(NULL, FALSE, L"Local\\LiteFPS_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        HWND other = FindWindowW(kHostClass, NULL);
        if (other)
            PostMessageW(other, WM_SHOW_SETTINGS, 0, 0);
        return 0;
    }

    g_inst = GetModuleHandleW(NULL);
    SetProcessDPIAware();

    // Run on efficiency cores and let Windows drop our pages first when RAM is tight.
    PROCESS_POWER_THROTTLING_STATE pt;
    SecureZeroMemory(&pt, sizeof(pt));
    pt.Version     = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pt.StateMask   = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof(pt));

    MEMORY_PRIORITY_INFORMATION mp;
    mp.MemoryPriority = MEMORY_PRIORITY_LOW;
    SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &mp, sizeof(mp));

    LoadSettings();

    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpcFreq = (ULONGLONG)f.QuadPart;
    g_intervalTicks = g_qpcFreq * kUpdateMs / 1000;

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC  = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    HDC sdc = GetDC(NULL);
    g_dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(NULL, sdc);

    g_iconSmall = MakeIcon(GetSystemMetrics(SM_CXSMICON));
    g_iconBig   = MakeIcon(GetSystemMetrics(SM_CXICON));
    RegisterClasses();

    g_host = CreateWindowExW(WS_EX_TOOLWINDOW, kHostClass, L"LiteFPS", WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, g_inst, NULL);
    g_overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                kOverlayClass, L"LiteFPS Overlay", WS_POPUP,
                                0, 0, 1, 1, NULL, NULL, g_inst, NULL);
    if (!g_host || !g_overlay)
        return 1;

    ULONG st = StartEtw();
    if (st != ERROR_SUCCESS)
    {
        WCHAR msg[256];
        wsprintfW(msg, L"Could not start the ETW session (error %lu).\n\n"
                       L"Please run LiteFPS as Administrator.", st);
        MessageBoxW(NULL, msg, L"LiteFPS", MB_ICONERROR);
        DestroyWindow(g_host);
        if (mutex)
            CloseHandle(mutex);
        return 1;
    }

    // We run elevated, so explorer's broadcast has to be allowed explicitly.
    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(g_host, g_msgTaskbarCreated, MSGFLT_ALLOW, NULL);
    TrayAdd();

    g_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL,
                             OnForeground, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SetCoalescableTimer(g_host, TIMER_TICK, 1000, NULL, 500);

    SetTarget(GetForegroundWindow());
    UpdateOverlay(true);
    ShowSettings();

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0)
    {
        if (g_settingsWnd && IsDialogMessageW(g_settingsWnd, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    FreeOverlayDib();
    if (g_ovDC)      DeleteDC(g_ovDC);
    if (g_iconSmall) DestroyIcon(g_iconSmall);
    if (g_iconBig)   DestroyIcon(g_iconBig);
    if (mutex)       CloseHandle(mutex);
    return 0;
}

#ifdef LITEFPS_NOCRT
extern "C" void __cdecl EntryPoint()
{
    ExitProcess((UINT)AppMain());
}
#else
int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
    return AppMain();
}
#endif
