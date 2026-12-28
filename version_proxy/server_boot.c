/* server_boot.c - runs before the game starts (Lumline itself runs inside this DLL: lumrelay.cpp, no local server):
 *
 *   1. first start: one window with the Terms and the choice of Legendary Upgrade (the mod pack) and Lumline online.
 *      "No" to online (boot.ini [boot] server=no) = the in-DLL relay isn't started; the game plays offline.
 *   2. Legendary Upgrade: its signed patch set from RE4L1/legendary-upgrade, the 8 mods from GameBanana (SHA-256
 *      checked), rebuilt and installed by rcplib.cpp. Later starts install a newer signed release, and apply the
 *      library again if Steam restored the game files.
 *   3. let the game start.
 *
 * The game waits: DllMain points the exe's entry point at boot_entry, which runs all this on the game's main
 * thread (outside the loader lock), puts the 5 original entry bytes back and jumps to them.
 * Settings in enhanced.ini [server] next to version.dll: folder=<path> (the data folder, default %USERPROFILE%\.rl-server).
 * Answers are kept in <folder>\boot.ini [boot] server=no / mods=yes|no / terms=<version> (delete a line to be asked again).
 * Included from version_proxy.c (uses g_logpath, flog).
 */
#include <winsock2.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ws2_32.lib")

static HMODULE g_boot_self;
static wchar_t g_dir[MAX_PATH];       /* .rl-server folder (C:\Users\<user>\.rl-server) */
static wchar_t g_ini[MAX_PATH];       /* enhanced.ini next to version.dll */
static wchar_t g_state[MAX_PATH];     /* <g_dir>\boot.ini */

static void blog(const char *fmt, ...)
{
    char b[600]; va_list ap; va_start(ap, fmt); vsprintf_s(b, sizeof b, fmt, ap); va_end(ap);
    { char t[620]; sprintf_s(t, sizeof t, "boot: %s", b); flog(t); }
}
static void wpath(wchar_t *out, const wchar_t *a, const wchar_t *b) { swprintf_s(out, MAX_PATH, L"%s\\%s", a, b); }
static int wexists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void mkdirs(const wchar_t *dir)
{
    wchar_t t[MAX_PATH]; wchar_t *p;
    wcscpy_s(t, MAX_PATH, dir);
    for (p = t + 3; *p; p++) if (*p == L'\\') { *p = 0; CreateDirectoryW(t, NULL); *p = L'\\'; }
    CreateDirectoryW(t, NULL);
}

/* ---------- small windows (prompt / progress) on the calling thread ---------- */
#define UI_TEXT 10
#define UI_B1 1
#define UI_B2 2
#define WM_UI_TEXT (WM_APP + 1)
#define WM_UI_DONE (WM_APP + 2)
static struct { HWND wnd, text, b1, b2; HFONT font; HICON big_icon, small_icon; int result, done; wchar_t msg[512]; CRITICAL_SECTION cs; } g_ui;
#define BOOT_TITLE L"Legends Enhanced"
/* plain Windows colours (user, 2026-12-28: bare-bones, as before) */
#define C_BG GetSysColor(COLOR_BTNFACE)
#define C_GOLD GetSysColor(COLOR_HIGHLIGHT)
#define C_TEXT GetSysColor(COLOR_BTNTEXT)
#define C_DIM GetSysColor(COLOR_GRAYTEXT)
#define C_OK RGB(16, 124, 16)
#define C_LOGBG GetSysColor(COLOR_WINDOW)
static HBRUSH g_bg_brush;
static void dark_titlebar(HWND w)   /* Windows 10 1809+ / 11; ignored elsewhere */
{
    typedef HRESULT (WINAPI *DwmSet)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll"); DwmSet set = dwm ? (DwmSet)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL; BOOL on = TRUE;
    (void)set; (void)on; (void)w;      /* the plain look keeps the normal title bar */
}
/* text on the dark background, and owner-drawn buttons (gold_id: the gold one); 1 if handled */
static int dark_msg(UINT m, WPARAM w, LPARAM l, int gold_id, HFONT font, LRESULT *out)
{
    if (m == WM_CTLCOLORSTATIC) { SetTextColor((HDC)w, C_TEXT); SetBkColor((HDC)w, C_BG); *out = (LRESULT)g_bg_brush; return 1; }
    if (m == WM_DRAWITEM) {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)l; int gold = (int)d->CtlID == gold_id; wchar_t t[80];
        HBRUSH b = CreateSolidBrush(gold ? C_GOLD : RGB(58, 44, 29)); HPEN pen = CreatePen(PS_SOLID, 1, gold ? C_GOLD : RGB(140, 110, 60));
        HGDIOBJ op, ob;
        FillRect(d->hDC, &d->rcItem, g_bg_brush);
        op = SelectObject(d->hDC, pen); ob = SelectObject(d->hDC, b);
        RoundRect(d->hDC, d->rcItem.left, d->rcItem.top, d->rcItem.right, d->rcItem.bottom, 6, 6);
        SelectObject(d->hDC, op); SelectObject(d->hDC, ob); DeleteObject(pen); DeleteObject(b);
        GetWindowTextW(d->hwndItem, t, 80); SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, C_TEXT);
        SelectObject(d->hDC, font); DrawTextW(d->hDC, t, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        *out = TRUE; return 1;
    }
    return 0;
}

static LRESULT CALLBACK ui_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == UI_B1 || LOWORD(w) == UI_B2) { g_ui.result = LOWORD(w) == UI_B1; DestroyWindow(h); }
        return 0;
    case WM_UI_TEXT:
        EnterCriticalSection(&g_ui.cs); SetWindowTextW(g_ui.text, g_ui.msg); LeaveCriticalSection(&g_ui.cs);
        return 0;
    case WM_UI_DONE: DestroyWindow(h); return 0;
    case WM_CTLCOLORSTATIC: case WM_DRAWITEM: { LRESULT o; if (dark_msg(m, w, l, UI_B1, g_ui.font, &o)) return o; break; }
    case WM_CLOSE: if (g_ui.b2 || g_ui.b1) { g_ui.result = 0; DestroyWindow(h); } return 0;   /* progress: no close */
    case WM_DESTROY: g_ui.done = 1; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ui_init(void)     /* once: the window class, the message font, the game's icon */
{
    static int registered;
    WNDCLASSW wc = {0}; NONCLIENTMETRICSW nm = { sizeof nm };
    if (!registered) {
        InitializeCriticalSection(&g_ui.cs); g_bg_brush = CreateSolidBrush(C_BG);
        wc.lpfnWndProc = ui_proc; wc.hInstance = g_boot_self; wc.lpszClassName = L"RLOnlineBoot";
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = g_bg_brush;
        { wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);      /* the game's own icon */
          if (!ExtractIconExW(exe, 0, &g_ui.big_icon, &g_ui.small_icon, 1) && GetModuleFileNameW(g_boot_self, exe, MAX_PATH)) {
              wchar_t *sl = wcsrchr(exe, L'\\');                              /* or Rayman Legends.exe next to this DLL */
              if (sl) { wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - exe), L"Rayman Legends.exe"); ExtractIconExW(exe, 0, &g_ui.big_icon, &g_ui.small_icon, 1); }
          } }
        wc.hIcon = g_ui.big_icon;
        RegisterClassW(&wc); registered = 1;
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0)) g_ui.font = CreateFontIndirectW(&nm.lfMessageFont);
    }
}
/* Creates the window; b1/b2 may be NULL (progress window without buttons). */
static void ui_open(const wchar_t *text, const wchar_t *b1, const wchar_t *b2)
{
    RECT r = { 0, 0, 480, 230 }; int x, y, bw = 200;
    ui_init();
    g_ui.result = 0; g_ui.done = 0; g_ui.b1 = g_ui.b2 = NULL;
    AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, 0);
    x = (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2; y = (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
    g_ui.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, L"RLOnlineBoot", BOOT_TITLE, WS_CAPTION | WS_SYSMENU,
                               x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, g_boot_self, NULL);
    dark_titlebar(g_ui.wnd);
    if (g_ui.big_icon) SendMessageW(g_ui.wnd, WM_SETICON, ICON_BIG, (LPARAM)g_ui.big_icon);
    if (g_ui.small_icon) SendMessageW(g_ui.wnd, WM_SETICON, ICON_SMALL, (LPARAM)g_ui.small_icon);
    g_ui.text = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE, 20, 16, 440, b1 ? 160 : 200, g_ui.wnd, (HMENU)UI_TEXT, g_boot_self, NULL);
    SendMessageW(g_ui.text, WM_SETFONT, (WPARAM)g_ui.font, TRUE);
    if (b1) {
        g_ui.b1 = CreateWindowW(L"BUTTON", b1, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 480 - 2 * bw - 30, 186, bw, 30, g_ui.wnd, (HMENU)UI_B1, g_boot_self, NULL);
        g_ui.b2 = CreateWindowW(L"BUTTON", b2, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 480 - bw - 20, 186, bw, 30, g_ui.wnd, (HMENU)UI_B2, g_boot_self, NULL);
        SendMessageW(g_ui.b1, WM_SETFONT, (WPARAM)g_ui.font, TRUE); SendMessageW(g_ui.b2, WM_SETFONT, (WPARAM)g_ui.font, TRUE);
    }
    /* the first ShowWindow of a process follows how it was started (hidden by some launchers): call it twice */
    ShowWindow(g_ui.wnd, SW_SHOWNORMAL); ShowWindow(g_ui.wnd, SW_SHOWNORMAL); SetForegroundWindow(g_ui.wnd); if (g_ui.b1) SetFocus(g_ui.b1);
}
static void ui_loop(void)
{
    MSG m;
    while (!g_ui.done && GetMessageW(&m, NULL, 0, 0) > 0)
        if (!IsDialogMessageW(g_ui.wnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
}
/* Modal question: 1 = first button, 0 = second button or closed. */
static int ui_ask(const wchar_t *text, const wchar_t *yes, const wchar_t *no)
{
#ifndef RL_PUBLISH
    char auto_ans[8];     /* tests (tests/boot): RLONLINE_BOOT_ANSWER=1 answers every prompt with its first button, 0 with the second */
    if (GetEnvironmentVariableA("RLONLINE_BOOT_ANSWER", auto_ans, sizeof auto_ans)) { blog("prompt answered by RLONLINE_BOOT_ANSWER=%s", auto_ans); return auto_ans[0] == '1'; }
#endif
    ui_open(text, yes, no); ui_loop(); return g_ui.result;
}
static void ui_progress(const wchar_t *fmt, ...)        /* from a worker thread */
{
    va_list ap; va_start(ap, fmt);
    EnterCriticalSection(&g_ui.cs); vswprintf_s(g_ui.msg, 512, fmt, ap); LeaveCriticalSection(&g_ui.cs);
    va_end(ap);
    PostMessageW(g_ui.wnd, WM_UI_TEXT, 0, 0);
}
/* ---------- the progress window (user, 2026-12-28: like a game installer): dark, a gold header with a red line, the
   steps with a tick / arrow / circle, the current action, a bar, the free space, and a log to show or hide ---------- */
#include "rl_version.h"
#define PW_LOGBTN 201
#define WM_PW_UPDATE (WM_APP + 3)
#define PW_W 720
#define PW_LOGH 190
static const wchar_t *const PW_PHASES[] = {
    L"Checking for the newest Legendary Upgrade release", L"Rebuilding the files that come from the game itself",
    L"Downloading GameBanana mods", L"Adding the mods to the mod library",
    L"Applying the mods to the game's archives", L"Saving the changes" };
#define PW_NPH 6
static void pw_luver(void);
static struct {
    HWND wnd, log, logbtn; HFONT f_title, f_sub, f_text, f_bold, f_sym, f_mono; HBRUSH logbg;
    int done, show_log, first_phase, phase, anim, pack, mod_i, mod_n; double frac; wchar_t mod_file[120], luver[40];            /* frac < 0: not known yet (moving block) */
    wchar_t title[200], status[400], space[200], *logtext; size_t loglen; CRITICAL_SECTION cs;
} g_pw;

static int pw_height(void) { return 150 + (PW_NPH - g_pw.first_phase) * 29 + 118 + (g_pw.show_log ? PW_LOGH + 12 : 0) + 58; }
static void pw_text(HDC dc, HFONT f, COLORREF c, int x, int y, int w, int h, const wchar_t *t, UINT fmt)
{
    RECT r = { x, y, x + w, y + h }; SelectObject(dc, f); SetTextColor(dc, c);
    DrawTextW(dc, t, -1, &r, fmt | DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER);
}
static void pw_fill(HDC dc, int x, int y, int w, int h, COLORREF c) { RECT r = { x, y, x + w, y + h }; HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); }
static void pw_paint(HDC dc, int W, int H)
{
    int y, i; wchar_t ver[64];
    pw_fill(dc, 0, 0, W, H, C_BG);
    pw_fill(dc, 20, 84, W - 40, 1, GetSysColor(COLOR_BTNSHADOW));
    SetBkMode(dc, TRANSPARENT);
    if (g_ui.big_icon) DrawIconEx(dc, 20, 22, g_ui.big_icon, 40, 40, 0, NULL, DI_NORMAL);
    pw_text(dc, g_pw.f_title, C_TEXT, 74, 14, W - 260, 34, L"Legendary Upgrade", DT_LEFT);
    pw_text(dc, g_pw.f_sub, C_TEXT, 74, 48, W - 260, 22, L"Legends Enhanced  \x00B7  Modpack setup", DT_LEFT);
    swprintf_s(ver, 64, L"LE %hs | LU %s", RL_VERSION_LABEL, g_pw.luver[0] ? g_pw.luver : L"-");   /* Legends Enhanced | Legendary Upgrade */
    pw_text(dc, g_pw.f_sub, C_DIM, W - 260, 30, 240, 24, ver, DT_RIGHT);
    EnterCriticalSection(&g_pw.cs);
    pw_text(dc, g_pw.f_bold, C_TEXT, 20, 100, W - 40, 26, g_pw.title, DT_LEFT);
    y = 134;
    for (i = g_pw.first_phase; i < PW_NPH; i++, y += 29) {
        int st = i < g_pw.phase ? 2 : i == g_pw.phase ? 1 : 0;                   /* 2 done, 1 now, 0 later */
        pw_text(dc, g_pw.f_sym, st == 2 ? C_OK : st == 1 ? C_GOLD : C_DIM, 22, y, 24, 26, st == 2 ? L"\x2714" : st == 1 ? L"\x25B6" : L"\x25CB", DT_CENTER);
        wchar_t lab[120]; wcscpy_s(lab, 120, PW_PHASES[i]);
        if (i == 2 && g_pw.mod_n) swprintf_s(lab, 120, L"%s (%d/%d)", PW_PHASES[i], st == 2 ? g_pw.mod_n : g_pw.mod_i, g_pw.mod_n);
        pw_text(dc, st == 1 ? g_pw.f_bold : g_pw.f_text, C_TEXT, 54, y, W - 80, 26, lab, DT_LEFT);
    }
    y += 12;
    pw_text(dc, g_pw.f_text, C_TEXT, 20, y, W - 40, 24, g_pw.status, DT_LEFT | DT_END_ELLIPSIS); y += 30;
    {   /* the bar: gold fill, or a moving block while the size of the step is not known */
        HPEN pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW)); HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        int bw = W - 40, fx;
        Rectangle(dc, 20, y, 20 + bw, y + 18); SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
        if (g_pw.frac >= 0) { fx = (int)((bw - 4) * (g_pw.frac > 1 ? 1 : g_pw.frac)); if (fx > 0) pw_fill(dc, 22, y + 2, fx, 14, C_GOLD); }
        else { int blk = 34, span = bw - 4 - blk, pos = g_pw.anim % (2 * span); if (pos > span) pos = 2 * span - pos; pw_fill(dc, 22 + pos, y + 2, blk, 14, C_GOLD); }
    }
    y += 30;
    pw_text(dc, g_pw.f_text, C_TEXT, 20, y, W - 40, 24, g_pw.space, DT_LEFT);
    LeaveCriticalSection(&g_pw.cs);
}
static LRESULT CALLBACK pw_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; RECT rc; HDC dc = BeginPaint(h, &ps), mem; HBITMAP bm; HGDIOBJ ob;
        GetClientRect(h, &rc); mem = CreateCompatibleDC(dc); bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom); ob = SelectObject(mem, bm);
        pw_paint(mem, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bm); DeleteDC(mem); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: if (g_pw.frac < 0) { RECT r; GetClientRect(h, &r); g_pw.anim += 6; r.top = 100; InvalidateRect(h, &r, FALSE); } return 0;
    case WM_PW_UPDATE: {
        EnterCriticalSection(&g_pw.cs);
        if (g_pw.log && g_pw.logtext) { SetWindowTextW(g_pw.log, g_pw.logtext); SendMessageW(g_pw.log, EM_LINESCROLL, 0, 100000); }
        LeaveCriticalSection(&g_pw.cs);
        InvalidateRect(h, NULL, FALSE); return 0; }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, C_TEXT); SetBkColor((HDC)w, C_LOGBG); return (LRESULT)g_pw.logbg;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)l; HBRUSH b = CreateSolidBrush(RGB(58, 44, 29)); HPEN pen = CreatePen(PS_SOLID, 1, RGB(140, 110, 60));
        HGDIOBJ op = SelectObject(d->hDC, pen), ob = SelectObject(d->hDC, b);
        RoundRect(d->hDC, d->rcItem.left, d->rcItem.top, d->rcItem.right, d->rcItem.bottom, 6, 6);
        SelectObject(d->hDC, op); SelectObject(d->hDC, ob); DeleteObject(pen); DeleteObject(b);
        SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, C_TEXT); SelectObject(d->hDC, g_pw.f_text);
        DrawTextW(d->hDC, g_pw.show_log ? L"Hide log" : L"Show log", -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return TRUE; }
    case WM_COMMAND:
        if (LOWORD(w) == PW_LOGBTN) {                       /* show / hide the log: the window grows or shrinks */
            RECT r = { 0, 0, PW_W, 0 }, wr; int top;
            g_pw.show_log = !g_pw.show_log;
            r.bottom = pw_height(); AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, 0); GetWindowRect(h, &wr);
            SetWindowPos(h, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
            top = pw_height() - 58 - PW_LOGH - 12;
            MoveWindow(g_pw.log, 20, top, PW_W - 40, PW_LOGH, TRUE); ShowWindow(g_pw.log, g_pw.show_log ? SW_SHOW : SW_HIDE);
            MoveWindow(g_pw.logbtn, 20, pw_height() - 46, 120, 30, TRUE); SetWindowTextW(g_pw.logbtn, g_pw.show_log ? L"Hide log" : L"Show log");
            InvalidateRect(h, NULL, FALSE); InvalidateRect(g_pw.logbtn, NULL, FALSE);
        }
        return 0;
    case WM_CLOSE: return 0;                                 /* an install is not cut off halfway */
    case WM_DESTROY: g_pw.done = 1; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static HFONT pw_font(const wchar_t *face, int px, int weight) { return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face); }
static void pw_open(const wchar_t *title, int pack)
{
    static int registered; RECT r; int x, y; WNDCLASSW wc = {0};
    ui_init();
    if (!registered) {
        InitializeCriticalSection(&g_pw.cs);
        wc.lpfnWndProc = pw_proc; wc.hInstance = g_boot_self; wc.lpszClassName = L"RLOnlineProgress";
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hIcon = g_ui.big_icon; RegisterClassW(&wc);
        g_pw.f_title = pw_font(L"Segoe UI", 20, FW_SEMIBOLD); g_pw.f_sub = pw_font(L"Segoe UI", 15, FW_NORMAL);
        g_pw.f_text = pw_font(L"Segoe UI", 16, FW_NORMAL); g_pw.f_bold = pw_font(L"Segoe UI", 16, FW_BOLD);
        g_pw.f_sym = pw_font(L"Segoe UI Symbol", 16, FW_NORMAL); g_pw.f_mono = pw_font(L"Consolas", 13, FW_NORMAL);
        g_pw.logbg = CreateSolidBrush(C_LOGBG); registered = 1;
    }
    g_pw.done = 0; g_pw.show_log = 0; g_pw.pack = pack; g_pw.first_phase = pack ? 0 : 4; g_pw.phase = g_pw.first_phase; g_pw.frac = -1; g_pw.anim = 0; g_pw.mod_i = g_pw.mod_n = 0; g_pw.mod_file[0] = 0; pw_luver();
    wcscpy_s(g_pw.title, 200, title); g_pw.status[0] = 0; g_pw.space[0] = 0;
    free(g_pw.logtext); g_pw.loglen = 0; g_pw.logtext = (wchar_t *)calloc(65536, sizeof(wchar_t));
    {   /* the free space on the game's drive (applying writes a new copy of Bundle_PC.ipk next to the old one) */
        wchar_t game[MAX_PATH], root[8] = L"?:\\"; ULARGE_INTEGER fr;
        GetModuleFileNameW(NULL, game, MAX_PATH); root[0] = game[0];
        if (GetDiskFreeSpaceExW(root, &fr, NULL, NULL))
            swprintf_s(g_pw.space, 200, L"Free space needed on %c: about %d GB (free: %.1f GB).", game[0], pack ? 9 : 5, fr.QuadPart / 1073741824.0);
    }
    r.left = 0; r.top = 0; r.right = PW_W; r.bottom = pw_height();
    AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, 0);
    x = (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2; y = (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2 - 60;
    g_pw.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, L"RLOnlineProgress", L"Legendary Upgrade Setup", WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                               x, y < 0 ? 0 : y, r.right - r.left, r.bottom - r.top, NULL, NULL, g_boot_self, NULL);
    if (g_ui.big_icon) SendMessageW(g_pw.wnd, WM_SETICON, ICON_BIG, (LPARAM)g_ui.big_icon);
    if (g_ui.small_icon) SendMessageW(g_pw.wnd, WM_SETICON, ICON_SMALL, (LPARAM)g_ui.small_icon);
    dark_titlebar(g_pw.wnd);
    g_pw.log = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                               20, 0, PW_W - 40, PW_LOGH, g_pw.wnd, NULL, g_boot_self, NULL);
    SendMessageW(g_pw.log, WM_SETFONT, (WPARAM)g_pw.f_mono, TRUE);
    g_pw.logbtn = CreateWindowW(L"BUTTON", L"Show log", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 20, pw_height() - 46, 120, 30, g_pw.wnd, (HMENU)PW_LOGBTN, g_boot_self, NULL);
    SendMessageW(g_pw.logbtn, WM_SETFONT, (WPARAM)g_ui.font, TRUE);
    SetTimer(g_pw.wnd, 1, 30, NULL);
    ShowWindow(g_pw.wnd, SW_SHOWNORMAL); ShowWindow(g_pw.wnd, SW_SHOWNORMAL); SetForegroundWindow(g_pw.wnd);
}
/* from the worker: one progress message -> the step it belongs to, the bar, the status line and the log */
static void pw_message(const char *m)
{
    wchar_t w[400]; const char *t = m; int x = 0, y = 0, n = 0, ph = -1; double sub = 0;
    char low[400]; size_t i;
    pw_luver();                               /* the release check may just have fetched a newer one */
    if (sscanf_s(m, "%d/%d steps completed - %n", &x, &y, &n) == 2 && n > 0) t = m + n;
    for (i = 0; t[i] && i < sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)t[i]); low[i] = 0;
    {   unsigned long long a, b; const char *of = strstr(low, ": ");          /* "downloading x: 12 of 520 MB" */
        if (of && sscanf_s(of + 2, "%llu of %llu mb", &a, &b) == 2 && b) sub = (double)a / (double)b; }
    if (strstr(low, "newest legendary upgrade")) ph = 0;
    else if (strstr(low, "rebuilding the files") || strstr(low, "files from the game itself")) ph = 1;
    else if (!strncmp(low, "mod ", 4) || !strncmp(low, "downloading", 11) || !strncmp(low, "extracting", 10) || !strncmp(low, "cached", 6) || strstr(low, "pack rebuilt")) ph = 2;
    else if (strstr(low, "adding the mods")) ph = 3;
    else if (!strncmp(low, "checking ", 9) || strstr(low, "loose files") || strstr(low, "applying")) ph = 4;
    else if (strstr(low, "saving the changes")) ph = 5;
    MultiByteToWideChar(CP_UTF8, 0, t, -1, w, 400);
    if (w[0]) w[0] = towupper(w[0]);
    wchar_t raw[400]; wcscpy_s(raw, 400, w);      /* the log keeps the full message (file names) */
    EnterCriticalSection(&g_pw.cs);
    if (ph > g_pw.phase && ph < PW_NPH) g_pw.phase = ph;
    {   int mi, mn; if (sscanf_s(low, "mod %d of %d", &mi, &mn) == 2 && mn > 0) { const char *nm = strstr(t, ": "); g_pw.mod_i = mi; g_pw.mod_n = mn;
          g_pw.mod_file[0] = 0; if (nm) MultiByteToWideChar(CP_UTF8, 0, nm + 2, -1, g_pw.mod_file, 120); } }
    if (ph == 2 && g_pw.mod_n) {          /* downloading: "Downloading GameBanana mods (3/10)", a real bar over all the mods */
        unsigned long long a = 0, b = 0; const char *of = strstr(low, ": "); wchar_t mb[60] = L"";
        int dl = !strncmp(low, "downloading", 11);
        if (dl && of && sscanf_s(of + 2, "%llu of %llu mb", &a, &b) == 2 && b) swprintf_s(mb, 60, L" \x00B7 %llu of %llu MB", a, b);
        swprintf_s(w, 400, L"Downloading GameBanana mods (%d/%d)%s%s%s", g_pw.mod_i, g_pw.mod_n, g_pw.mod_file[0] ? L" \x00B7 " : L"", g_pw.mod_file, mb);
        g_pw.frac = ((double)(g_pw.mod_i - 1) + (dl ? sub : !strncmp(low, "mod ", 4) ? 0 : 1)) / g_pw.mod_n;
    } else if (ph >= 0 || g_pw.phase != 2) g_pw.frac = -1;        /* converting and patching: no estimate, the moving block */
    wcscpy_s(g_pw.status, 400, w);
    if (g_pw.logtext) {
        size_t k = wcslen(raw);
        if (g_pw.loglen + k + 3 >= 65536) { size_t cut = 32768; memmove(g_pw.logtext, g_pw.logtext + cut, (g_pw.loglen - cut + 1) * sizeof(wchar_t)); g_pw.loglen -= cut; }
        wcscpy_s(g_pw.logtext + g_pw.loglen, 65536 - g_pw.loglen, raw); g_pw.loglen += k;
        wcscpy_s(g_pw.logtext + g_pw.loglen, 65536 - g_pw.loglen, L"\r\n"); g_pw.loglen += 2;
    }
    LeaveCriticalSection(&g_pw.cs);
    PostMessageW(g_pw.wnd, WM_PW_UPDATE, 0, 0);
}
/* Runs fn on a worker thread while the progress window shows its steps; returns fn's result. */
static DWORD ui_work(const wchar_t *first, LPTHREAD_START_ROUTINE fn, void *arg);
/* Runs fn on a worker thread while a progress window shows its messages; returns fn's result. */
static DWORD WINAPI pack_install_thread(LPVOID force);
static DWORD ui_work(const wchar_t *first, LPTHREAD_START_ROUTINE fn, void *arg)
{
    HANDLE t; DWORD rc = 0;
    pw_open(first, fn == pack_install_thread || wcsstr(first, L"Installing Legendary") != NULL);
    t = CreateThread(NULL, 0, fn, arg, 0, NULL);
    if (!t) { DestroyWindow(g_pw.wnd); g_pw.wnd = NULL; return 0; }
    for (;;) {
        DWORD w = MsgWaitForMultipleObjects(1, &t, FALSE, INFINITE, QS_ALLINPUT);
        MSG m;
        if (w == WAIT_OBJECT_0) break;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    GetExitCodeThread(t, &rc); CloseHandle(t);
    if (!g_pw.done) DestroyWindow(g_pw.wnd);
    g_pw.wnd = NULL;
    return rc;
}

/* ---------- 0. first start: one window for everything ---------- */
/* Shown once, when nothing was set up or answered yet: install the mod pack or not. Kept as boot.ini mods= (and
   server=yes: online needs nothing installed; the overlay asks for its Terms). */
#define SETUP_ALL 3
#define SETUP_MODS 1
#define SETUP_SERVER 2
#define SU_ALL 101
#define SU_MODS 102
#define SU_SERVER 103
#define SU_NONE 104
static struct { HWND wnd; int result, done; } g_su;
static int g_setup_mods, g_setup_later;   /* later: the window was closed */

static wchar_t *terms_text(void)         /* this DLL's Terms (UTF-8/ASCII, \n) as wide text with \r\n; free() it */
{
    HRSRC r = FindResourceW(g_boot_self, L"TERMS", (LPCWSTR)RT_RCDATA); HGLOBAL g; const char *d; DWORD n, i, o = 0; wchar_t *w;
    if (!r || !(g = LoadResource(g_boot_self, r)) || !(d = (const char *)LockResource(g))) return NULL;
    n = SizeofResource(g_boot_self, r);
    w = (wchar_t *)malloc((2 * n + 2) * sizeof(wchar_t));
    if (!w) return NULL;
    for (i = 0; i < n; i++) {
        if (d[i] == '\n' && (i == 0 || d[i - 1] != '\r')) w[o++] = L'\r';
        w[o++] = (wchar_t)(unsigned char)d[i];
    }
    w[o] = 0;
    return w;
}
static void terms_version_of(const wchar_t *text, wchar_t *out, int n)   /* the "Version X" line -> X */
{
    const wchar_t *v = text ? wcsstr(text, L"Version ") : NULL; int k = 0;
    out[0] = 0;
    if (!v) return;
    for (v += 8; *v && *v != L'\r' && *v != L'\n' && k < n - 1; v++) out[k++] = *v;
    out[k] = 0;
}

static LRESULT CALLBACK setup_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case SU_MODS: g_su.result = SETUP_MODS; DestroyWindow(h); return 0;
        case SU_NONE: g_su.result = 0; DestroyWindow(h); return 0;
        }
        break;
    case WM_CTLCOLORSTATIC: case WM_DRAWITEM: { LRESULT o; if (dark_msg(m, w, l, SU_MODS, g_ui.font, &o)) return o; break; }
    case WM_CLOSE: g_su.result = -1; DestroyWindow(h); return 0;     /* closed: asked again next time */
    case WM_DESTROY: g_su.done = 1; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* -1 = closed (ask again next start), else SETUP_MODS or 0. Only the mod pack: online needs nothing installed, and its
   Terms are accepted in the overlay (it opens by itself for a new player). */
static int setup_window(void)
{
    static const wchar_t *intro =
        L"Welcome to Legends Enhanced!\n\n"
        L"Install the Legendary Upgrade modpack? 8 Rayman Legends mods from GameBanana (about 640 MB to download, "
        L"needs about 9 GB free), checked file by file and installed as Rayman Control Panel mods. You can turn each one "
        L"off again in the overlay (F1 > Mods). Your saves are never touched.\n\n"
        L"You are asked this only once (closing this window asks again next time).";
    WNDCLASSW wc = {0}; RECT r = { 0, 0, 560, 236 }; int x, y, i; MSG msg;
    HWND ctl[4], def; int nctl = 0;
#ifndef RL_PUBLISH
    char auto_ans[8];
    if (GetEnvironmentVariableA("RLONLINE_BOOT_ANSWER", auto_ans, sizeof auto_ans)) { blog("setup answered by RLONLINE_BOOT_ANSWER=%s", auto_ans); return auto_ans[0] == '1' ? SETUP_MODS : 0; }
#endif
    ui_init();
    wc.lpfnWndProc = setup_proc; wc.hInstance = g_boot_self; wc.lpszClassName = L"RLOnlineSetup";
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = g_bg_brush; wc.hIcon = g_ui.big_icon;
    RegisterClassW(&wc);
    g_su.result = -1; g_su.done = 0;
    AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, 0);
    x = (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2; y = (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
    g_su.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, L"RLOnlineSetup", BOOT_TITLE, WS_CAPTION | WS_SYSMENU,
                               x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, g_boot_self, NULL);
    dark_titlebar(g_su.wnd);
    if (g_ui.big_icon) SendMessageW(g_su.wnd, WM_SETICON, ICON_BIG, (LPARAM)g_ui.big_icon);
    if (g_ui.small_icon) SendMessageW(g_su.wnd, WM_SETICON, ICON_SMALL, (LPARAM)g_ui.small_icon);
    ctl[nctl++] = CreateWindowW(L"STATIC", intro, WS_CHILD | WS_VISIBLE, 20, 16, 520, 160, g_su.wnd, NULL, g_boot_self, NULL);
    def = ctl[nctl++] = CreateWindowW(L"BUTTON", L"Install Modpack", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                      232, 186, 150, 32, g_su.wnd, (HMENU)SU_MODS, g_boot_self, NULL);
    ctl[nctl++] = CreateWindowW(L"BUTTON", L"Not now", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 392, 186, 148, 32, g_su.wnd, (HMENU)SU_NONE, g_boot_self, NULL);
    for (i = 0; i < nctl; i++) SendMessageW(ctl[i], WM_SETFONT, (WPARAM)g_ui.font, TRUE);
    ShowWindow(g_su.wnd, SW_SHOWNORMAL); ShowWindow(g_su.wnd, SW_SHOWNORMAL); SetForegroundWindow(g_su.wnd); SetFocus(def);
    while (!g_su.done && GetMessageW(&msg, NULL, 0, 0) > 0)
        if (!IsDialogMessageW(g_su.wnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return g_su.result;
}

/* the Terms text carried in this DLL (resource TERMS, UTF-8), for the overlay; NULL if missing */
const char *rl_terms_doc(unsigned *len)
{
    HRSRC r = FindResourceW(g_boot_self, L"TERMS", (LPCWSTR)RT_RCDATA); HGLOBAL g;
    if (!r || !(g = LoadResource(g_boot_self, r))) return NULL;
    *len = SizeofResource(g_boot_self, r);
    return (const char *)LockResource(g);
}

/* the Terms version in this DLL ("Version X" line of the TERMS resource), for the overlay */
const char *rl_terms_version(void)
{
    static char v[48];
    if (!v[0]) {
        wchar_t w[48]; wchar_t *t = terms_text();
        terms_version_of(t, w, 48); free(t);
        WideCharToMultiByte(CP_UTF8, 0, w, -1, v, sizeof v, NULL, NULL);
    }
    return v;
}

/* online not turned down in the first-start window (boot.ini [boot] server=no): the overlay starts the in-DLL relay */
int rl_lumline_allowed(void);   /* below */
int rl_online_wanted(void)
{
    wchar_t a[16], st[MAX_PATH];
    if (!rl_lumline_allowed()) return 0;
    if (g_state[0]) wcscpy_s(st, MAX_PATH, g_state);
    else if (rl_home_dir()) wpath(st, rl_home_dir(), L"boot.ini");   /* the overlay asks before the start-up has run */
    else return 1;
    GetPrivateProfileStringW(L"boot", L"server", L"", a, 16, st);
    return _wcsicmp(a, L"no") != 0;
}

static int pack_in_library(void);
/* 1 = nothing was set up or answered yet (the setup window is shown) */
static int first_start(void)
{
    wchar_t a1[16], a2[16];
    GetPrivateProfileStringW(L"boot", L"server", L"", a1, 16, g_state);
    GetPrivateProfileStringW(L"boot", L"mods", L"", a2, 16, g_state);
    return !a1[0] && !a2[0] && !pack_in_library();
}

/* ---------- 1. unpack the bundle ---------- */
static int write_file(const wchar_t *path, const BYTE *data, DWORD size)
{
    wchar_t tmp[MAX_PATH]; HANDLE f; DWORD put = 0; int ok;
    swprintf_s(tmp, MAX_PATH, L"%s.new", path);
    f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(f, data, size, &put, NULL) && put == size;
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp);
    return ok;
}

#include "components.c"   /* signed downloads: Lumline's server, Legendary Upgrade's patch set */
/* the installed Legendary Upgrade version (components.ini; "pack-v1.0.0" -> "1.0.0"), for the header */
static void pw_luver(void)
{
    char v[40]; const char *t; wchar_t w[40];
    installed_version(&COMP_PACK, v, sizeof v); t = v;
    if (!strncmp(t, "pack-", 5)) t += 5;
    if (*t == 'v') t++;
    MultiByteToWideChar(CP_UTF8, 0, t, -1, w, 40);
    EnterCriticalSection(&g_pw.cs); wcscpy_s(g_pw.luver, 40, w); LeaveCriticalSection(&g_pw.cs);
}

/* native mod pack install / mod library (rcplib.cpp, in the overlay's C++ part) */
int rl_pack_install(const wchar_t *game, const wchar_t *pack_dir, const wchar_t *cache_dir, void (*say)(const char *), char *err, int errn);
int rl_lib_run(const wchar_t *game, const char *cmd, const wchar_t *pending, void (*say)(const char *), char *err, int errn);

static const wchar_t *g_work_title = L"";
static void boot_say(const char *m)       /* rcplib progress: the log and the progress window */
{
    wchar_t w[400];
    blog("%s", m);
    MultiByteToWideChar(CP_UTF8, 0, m, -1, w, 400);
    if (g_pw.wnd) pw_message(m);
    else if (g_ui.wnd) ui_progress(L"%s\n\n%s", g_work_title, w);
}
static void game_dir(wchar_t *out)
{
    wchar_t *sl; GetModuleFileNameW(NULL, out, MAX_PATH);
    if ((sl = wcsrchr(out, L'\\')) != NULL) *sl = 0;
}

/* ---------- 2. Legendary Upgrade (GameBanana) ---------- */
static char g_mods_err[600];
static const wchar_t *g_lib_cmd_pending;
static const char *g_lib_cmd;
static DWORD WINAPI lib_cmd_thread(LPVOID unused)
{
    wchar_t game[MAX_PATH]; (void)unused;
    game_dir(game);
    return (DWORD)rl_lib_run(game, g_lib_cmd, g_lib_cmd_pending, boot_say, g_mods_err, sizeof g_mods_err);
}
static DWORD WINAPI pack_install_thread(LPVOID force)
{
    wchar_t game[MAX_PATH], pack[MAX_PATH], cache[MAX_PATH], la[MAX_PATH] = L"", man[MAX_PATH]; char ver[32]; int r;
    game_dir(game); wpath(pack, g_dir, L"pack"); wpath(man, pack, L"pack_manifest.tsv");
    if (!wexists(man)) set_installed_version(&COMP_PACK, "");        /* the patch set is gone: fetch it again */
    boot_say("checking for the newest Legendary Upgrade release");
    r = comp_update(&COMP_PACK, g_dir, ver, sizeof ver);
    if (r < 0 || !wexists(man)) { strcpy_s(g_mods_err, sizeof g_mods_err, "Legendary Upgrade's release could not be downloaded or was not signed correctly."); return 1; }
    if (r == 0 && !force) return 2;                                   /* nothing newer: nothing to install */
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) wpath(cache, la, L"RLMergedPack\\downloads");   /* shared with the launcher */
    else wpath(cache, g_dir, L"downloads");
    return (DWORD)rl_pack_install(game, pack, cache, boot_say, g_mods_err, sizeof g_mods_err);
}
/* silent: is a newer signed Legendary Upgrade release there? (only its signed release note is downloaded) */
static char g_pack_new[32];
static DWORD WINAPI pack_check_thread(LPVOID unused)
{
    (void)unused; g_pack_new[0] = 0;
    return (DWORD)comp_update_ex(&COMP_PACK, g_dir, g_pack_new, sizeof g_pack_new, 1);
}
static void mods_failed(const wchar_t *what)
{
    wchar_t msg[1100], why[600];
    MultiByteToWideChar(CP_UTF8, 0, g_mods_err[0] ? g_mods_err : "(see version_proxy.log)", -1, why, 600);
    swprintf_s(msg, 1100, L"%s; the game files were left as they were.\n\n%s\n\nLog: version_proxy.log next to the game.", what, why);
    ui_ask(msg, L"Start the game", L"Close");
}
/* the library holds Legendary Upgrade's mods (installed before, by this DLL or the Steam launch options) */
static int pack_in_library(void)
{
    wchar_t game[MAX_PATH], mj[MAX_PATH]; BYTE *d; DWORD n; int yes;
    game_dir(game); wpath(mj, game, L".rcp_mods\\mods.json");
    if (!read_small(mj, 16u << 20, &d, &n)) return 0;
    d[n] = 0; yes = strstr((char *)d, "\"RLMergedPack.") != NULL;
    HeapFree(GetProcessHeap(), 0, d);
    return yes;
}

/* Mods tab (overlay mods.cpp): on/off changes wait in <g_dir>\mods_pending.txt until the next start, because the game
   keeps its archives open while it runs. They are applied here, before the game opens them (rcplib.cpp, the same
   library Rayman Control Panel uses). The file is removed once applied. */
static void apply_pending_mods(void)
{
    wchar_t pf[MAX_PATH]; DWORD rc;
    wpath(pf, g_dir, L"mods_pending.txt");
    if (!wexists(pf)) return;
    blog("mods: applying the changes from the Mods tab");
    g_lib_cmd = "apply"; g_lib_cmd_pending = pf; g_mods_err[0] = 0; g_work_title = L"Applying the changes from the Mods tab...";
    rc = ui_work(g_work_title, lib_cmd_thread, NULL);
    g_lib_cmd_pending = NULL;
    blog("mods: apply exit %lu%s", rc, wexists(pf) ? " (changes still pending)" : "");
    if (rc != 0 && wexists(pf)) mods_failed(L"The mod changes from the Mods tab could not be applied (they are tried again at the next start; undo them in the Mods tab to stop that)");
}

static void ask_mods(void)
{
    wchar_t ans[16]; DWORD rc;
    GetPrivateProfileStringW(L"boot", L"mods", L"", ans, 16, g_state);
    /* the pack's mods in the library (installed by this DLL, the Steam launch options or by hand) = installed, also
       after a "no" to the offer: mods=no only stops the offer */
    if (!_wcsicmp(ans, L"yes") || !_wcsicmp(ans, L"launch-options") || pack_in_library()) {
        /* installed before: a newer signed release is installed; otherwise the library is checked (and applied again
           if Steam restored the game files) */
        wchar_t man[MAX_PATH], pk[MAX_PATH];
        if (_wcsicmp(ans, L"yes")) WritePrivateProfileStringW(L"boot", L"mods", L"yes", g_state);
        wpath(pk, g_dir, L"pack"); wpath(man, pk, L"pack_manifest.tsv");
        g_mods_err[0] = 0; g_work_title = L"Updating Legendary Upgrade...";
        if (!wexists(man)) {                    /* the patch set is gone: fetched again, as at the install */
            rc = ui_work(L"Checking Legendary Upgrade...", pack_install_thread, (LPVOID)0);
            if (rc == 1) { mods_failed(L"Legendary Upgrade could not be updated"); return; }
            if (rc == 0) { blog("Legendary Upgrade updated"); return; }
        } else {
            /* the check is silent (no window, at most 20 s); a newer version is only installed if the player says so */
            HANDLE t = CreateThread(NULL, 0, pack_check_thread, NULL, 0, NULL); DWORD cr = 0;
            if (t) {
                if (WaitForSingleObject(t, 20000) == WAIT_TIMEOUT) { blog("Legendary Upgrade update check is slow: skipped this time"); cr = 0; }   /* left to finish on its own */
                else GetExitCodeThread(t, &cr);
                CloseHandle(t);
            }
            if (cr == 2) {
                char have[32]; wchar_t q[700], wn[32], wh[32];
                installed_version(&COMP_PACK, have, sizeof have);
                MultiByteToWideChar(CP_UTF8, 0, g_pack_new, -1, wn, 32); MultiByteToWideChar(CP_UTF8, 0, have, -1, wh, 32);
                swprintf_s(q, 700, L"A new version of Legendary Upgrade is available: %s (you have %s).\n\n"
                           L"Update now? It downloads what changed, checks every file and installs the new version.\n\n"
                           L"Not now: the game starts with the version you have; you are asked again next time.", wn, wh);
                if (ui_ask(q, L"Update", L"Not now")) {
                    blog("Legendary Upgrade %s: update", g_pack_new);
                    rc = ui_work(g_work_title, pack_install_thread, (LPVOID)0);
                    if (rc == 1) { mods_failed(L"Legendary Upgrade could not be updated"); return; }
                    if (rc == 0) { blog("Legendary Upgrade updated"); return; }
                } else blog("Legendary Upgrade %s: not now", g_pack_new);
            }
        }
        g_lib_cmd = "check"; g_lib_cmd_pending = NULL;
        rc = (DWORD)lib_cmd_thread(NULL);
        if (rc == 3) {
            blog("mods: the game files differ from the mod library: applying it again");
            g_lib_cmd = "apply"; g_work_title = L"Putting the mods back (the game files were restored)...";
            rc = ui_work(g_work_title, lib_cmd_thread, NULL);
            if (rc) mods_failed(L"The mods could not be applied again");
        }
        return;
    }
    if (!_wcsicmp(ans, L"no") || g_setup_later) return;
    if (!g_setup_mods && !ui_ask(L"Install Legendary Upgrade, the Rayman Legends mod pack?\n\n"
                L"It downloads 8 mods from GameBanana (about 640 MB), checks every file by its SHA-256 and installs them "
                L"as Rayman Control Panel mods: each one shows in Rayman Control Panel's Mod Loader and in the Mods tab (F1), "
                L"where it can be turned off again (the original files are kept in the game folder under .rcp_mods). "
                L"It takes a few minutes and needs about 9 GB free.\n\n"
                L"You are asked this only once.", L"Download mods", L"No, start the game")) {
        WritePrivateProfileStringW(L"boot", L"mods", L"no", g_state);
        blog("mods prompt: no"); return;
    }
    blog("mods prompt: install");
    mkdirs(g_dir);
    g_mods_err[0] = 0; g_work_title = L"Installing Legendary Upgrade...";
    rc = ui_work(g_work_title, pack_install_thread, (LPVOID)1);
    blog("Legendary Upgrade install: exit %lu", rc);
    if (rc == 0) WritePrivateProfileStringW(L"boot", L"mods", L"yes", g_state);
    else mods_failed(L"Legendary Upgrade could not be installed (you will be asked again next time)");
}

/* for the overlay */
const char *rl_build_name(void) { return g_build_name; }   /* steam / aio / unknown */
/* Shipping build: what Lumline needs, checked once. 0 = all legit; 1 = not the legit Steam game (the exe's SHA-256 is
   not the Steam one, or steam_api.dll next to it is not signed by Valve): the Online tab is disabled; 2 = Steam is
   legit but uplay_r1_loader.dll is not Ubisoft's signed file: the Online tab says Lumline needs Ubisoft Connect.
   Not 0: no online redirects, no in-DLL server, no Lumline calls. The development build: always 0. */
#ifdef RL_PUBLISH
static int g_lum_state = -1;                 /* -1: not checked yet (before the start-up) */
void online_install_late(void);              /* version_proxy.c */
static void lumline_check(void)              /* at the start-up, before the game's code runs */
{
    int st;
    {
        wchar_t dir[MAX_PATH], p[MAX_PATH], *sl;
        DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
        if (!n || n >= MAX_PATH || !(sl = wcsrchr(dir, L'\\'))) st = 1;
        else {
            sl[1] = 0;
            swprintf_s(p, MAX_PATH, L"%ssteam_api.dll", dir);
            if (strcmp(g_build_name, "steam") != 0 || !rl_signed_by(p, "Valve")) st = 1;
            else { swprintf_s(p, MAX_PATH, L"%suplay_r1_loader.dll", dir); st = rl_signed_by(p, "Ubisoft") ? 0 : 2; }
        }
        blog(st == 0 ? "lumline: Steam game and Ubisoft Connect are legit" : st == 1 ? "lumline: not the legit Steam game (exe or steam_api.dll): online off"
                                                                       : "lumline: uplay_r1_loader.dll is not Ubisoft's: online off");
    }
    g_lum_state = st;
    if (st == 0) online_install_late();
}
#endif
int rl_lumline_state(void)
{
#ifdef RL_PUBLISH
    if (g_lum_state < 0) return strcmp(g_build_name, "steam") ? 1 : 3;   /* 3: not checked yet: nothing online */
    return g_lum_state;
#else
    return 0;
#endif
}
int rl_lumline_allowed(void) { return rl_lumline_state() == 0; }
const wchar_t *rl_server_dir(void) { return g_dir; }

/* ---------- the whole start-up, on the game's main thread ---------- */
/* Restart (Options tab, settings.cpp restart_thread): the game starts a second copy of itself with
   RLONLINE_RESTART_AFTER=<pid>. That copy gets here before any game code runs, waits for the old game to end, then:
   the Steam exe asks Steam to start the game and quits (it never loads the game or Steam's DRM; Steam would not start
   a game it still thinks is running); any other exe carries on as the restarted game. */
static void restart_waiter(void)
{
    char v[32]; HANDLE h;
    if (!GetEnvironmentVariableA("RLONLINE_RESTART_AFTER", v, sizeof v)) return;
    SetEnvironmentVariableA("RLONLINE_RESTART_AFTER", NULL);
    h = OpenProcess(SYNCHRONIZE, FALSE, strtoul(v, NULL, 10));
    if (h) { if (WaitForSingleObject(h, 60000) == WAIT_TIMEOUT) blog("restart: the old game is still running after 60 s"); CloseHandle(h); }
    Sleep(500);
    if (!strcmp(g_build_name, "steam")) {
        blog("restart: asking Steam to start the game");
        ShellExecuteW(NULL, L"open", L"steam://rungameid/242550", NULL, NULL, SW_SHOWNORMAL);
        ExitProcess(0);
    }
    blog("restart: the old game has ended, starting");
}

static void boot_run_all(void)
{
    wchar_t folder[MAX_PATH] = L"";
    int c;
#ifdef RL_PUBLISH
    lumline_check();             /* the Steam / Ubisoft signature checks; then the online parts, if legit */
#endif
    restart_waiter();
    MultiByteToWideChar(CP_ACP, 0, g_logpath, -1, g_ini, MAX_PATH);
    { wchar_t *sl = wcsrchr(g_ini, L'\\'); if (sl) wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - g_ini), L"enhanced.ini"); }
    GetPrivateProfileStringW(L"server", L"folder", L"", folder, MAX_PATH, g_ini);
    if (folder[0]) wcscpy_s(g_dir, MAX_PATH, folder);
    else if (rl_home_dir()) {
        /* C:\Users\<user>\.rl-server, with this PC's key (playerkey.c: rl_home_dir moves the old folders here once) */
        const wchar_t *busy = rl_home_old_busy();
        wcscpy_s(g_dir, MAX_PATH, busy ? busy : rl_home_dir());
        if (busy) blog("the old server folder is still in use: using it this time");
    }
    else { blog("USERPROFILE not set: nothing to do"); return; }
    wpath(g_state, g_dir, L"boot.ini");
    if (first_start()) {
        c = setup_window();
        blog("setup window: %s", c < 0 ? "closed" : c == SETUP_MODS ? "install the modpack" : "not now");
        g_setup_later = c < 0;                               /* closed: no other first-time prompt this start */
        if (c >= 0) {
            mkdirs(g_dir);                                   /* boot.ini lives there */
            g_setup_mods = !!(c & SETUP_MODS);
            WritePrivateProfileStringW(L"boot", L"server", L"yes", g_state);   /* online is on; its Terms: in the overlay */
            if (!g_setup_mods) WritePrivateProfileStringW(L"boot", L"mods", L"no", g_state);
        }
    }
    apply_pending_mods();        /* before ask_mods: its check then sees the files as the Mods tab left them */
    ask_mods();
    blog("starting the game");
}

static BYTE g_entry_orig[5];
static BYTE *g_entry;
static void __stdcall boot_run(void)
{
    DWORD old;
    __try { boot_run_all(); } __except (EXCEPTION_EXECUTE_HANDLER) { blog("start-up failed (exception %#lx), starting the game", GetExceptionCode()); }
    if (g_ui.wnd && IsWindow(g_ui.wnd)) DestroyWindow(g_ui.wnd);
    VirtualProtect(g_entry, 5, PAGE_EXECUTE_READWRITE, &old);
    memcpy(g_entry, g_entry_orig, 5);
    VirtualProtect(g_entry, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), g_entry, 5);
}
__declspec(naked) static void boot_entry(void)
{
    __asm {
        pushad
        pushfd
        call boot_run
        popfd
        popad
        jmp dword ptr [g_entry]
    }
}

static DWORD WINAPI boot_thread(LPVOID unused) { (void)unused; __try { boot_run_all(); } __except (EXCEPTION_EXECUTE_HANDLER) {} return 0; }

/* Called from DllMain (after the patches): make the game's entry point run boot_entry first. */
static void boot_install(HMODULE self)
{
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    DWORD old; LONG rel;
    g_boot_self = self;
    if (GetEnvironmentVariableA("RLONLINE_BOOT_TEST", NULL, 0)) return;        /* tests call boot_test() themselves */
    g_entry = base + nt->OptionalHeader.AddressOfEntryPoint;
    if (!VirtualProtect(g_entry, 5, PAGE_EXECUTE_READWRITE, &old)) {
        blog("cannot hold the game at its entry point (error %lu): running in the background", GetLastError());
        CloseHandle(CreateThread(NULL, 0, boot_thread, NULL, 0, NULL));
        return;
    }
    memcpy(g_entry_orig, g_entry, 5);
    rel = (LONG)((BYTE *)boot_entry - (g_entry + 5));
    g_entry[0] = 0xE9; memcpy(g_entry + 1, &rel, 4);
    VirtualProtect(g_entry, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), g_entry, 5);
}

#ifndef RL_PUBLISH
/* development only: shows the progress window with made-up steps (rundll32 version.dll,RLOnlineProgressDemo) */
static DWORD WINAPI pw_demo_thread(LPVOID u)
{
    static const char *msgs[] = { "checking for the newest Legendary Upgrade release", "0/16 steps completed - rebuilding the files that come from the game itself",
        "1/16 steps completed - mod 1 of 10: uncompressed_ps4_assets.7z", "1/16 steps completed - downloading uncompressed_ps4_assets.7z: 120 of 520 MB",
        "1/16 steps completed - downloading uncompressed_ps4_assets.7z: 380 of 520 MB", "1/16 steps completed - extracting uncompressed_ps4_assets.7z",
        "2/16 steps completed - mod 2 of 10: fa132.zip", "2/16 steps completed - downloading fa132.zip: 20 of 61 MB", "2/16 steps completed - downloading fa132.zip: 55 of 61 MB",
        "3/16 steps completed - mod 3 of 10: ultrawide_fix.zip", "3/16 steps completed - downloading ultrawide_fix.zip: 1 of 2 MB",
        "6/16 steps completed - mod 5 of 10: aeca_switch_lightning__8ce13.7z", "11/16 steps completed - pack rebuilt: 2412 files, all SHA-256 checked",
        "12/16 steps completed - adding the mods to the mod library", "13/16 steps completed - checking Bundle_PC.ipk" };
    int i; (void)u;
    for (i = 0; i < (int)(sizeof msgs / sizeof msgs[0]); i++) { Sleep(i ? 900 : 2500); boot_say(msgs[i]); }
    Sleep(4000);
    return 0;
}
__declspec(dllexport) void CALLBACK RLOnlineProgressDemo(HWND h, HINSTANCE i, LPSTR c, int n)
{
    (void)h; (void)i; (void)c; (void)n;
    g_work_title = L"Installing Legendary Upgrade"; ui_work(g_work_title, pack_install_thread == pack_install_thread ? pw_demo_thread : NULL, NULL);
}
#endif
/* Test hook (exported as RLOnlineBootTest): run the start-up without a game; used by tests/boot_test. */
__declspec(dllexport) void __stdcall RLOnlineBootTest(void) { boot_run_all(); }
