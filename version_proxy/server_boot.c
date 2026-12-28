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
        InitializeCriticalSection(&g_ui.cs);
        wc.lpfnWndProc = ui_proc; wc.hInstance = g_boot_self; wc.lpszClassName = L"RLOnlineBoot";
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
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
/* Runs fn on a worker thread while a progress window shows its messages; returns fn's result. */
static DWORD ui_work(const wchar_t *first, LPTHREAD_START_ROUTINE fn, void *arg)
{
    HANDLE t; DWORD rc = 0;
    ui_open(first, NULL, NULL);
    t = CreateThread(NULL, 0, fn, arg, 0, NULL);
    if (!t) { DestroyWindow(g_ui.wnd); return 0; }
    for (;;) {
        DWORD w = MsgWaitForMultipleObjects(1, &t, FALSE, INFINITE, QS_ALLINPUT);
        MSG m;
        if (w == WAIT_OBJECT_0) break;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    GetExitCodeThread(t, &rc); CloseHandle(t);
    if (!g_ui.done) DestroyWindow(g_ui.wnd);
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
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.hIcon = g_ui.big_icon;
    RegisterClassW(&wc);
    g_su.result = -1; g_su.done = 0;
    AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, 0);
    x = (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2; y = (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
    g_su.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, L"RLOnlineSetup", BOOT_TITLE, WS_CAPTION | WS_SYSMENU,
                               x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, g_boot_self, NULL);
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

/* native mod pack install / mod library (rcplib.cpp, in the overlay's C++ part) */
int rl_pack_install(const wchar_t *game, const wchar_t *pack_dir, const wchar_t *cache_dir, void (*say)(const char *), char *err, int errn);
int rl_lib_run(const wchar_t *game, const char *cmd, const wchar_t *pending, void (*say)(const char *), char *err, int errn);

static const wchar_t *g_work_title = L"";
static void boot_say(const char *m)       /* rcplib progress: the log and the progress window */
{
    wchar_t w[400];
    blog("%s", m);
    MultiByteToWideChar(CP_UTF8, 0, m, -1, w, 400);
    if (g_ui.wnd) ui_progress(L"%s\n\n%s", g_work_title, w);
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

/* Test hook (exported as RLOnlineBootTest): run the start-up without a game; used by tests/boot_test. */
__declspec(dllexport) void __stdcall RLOnlineBootTest(void) { boot_run_all(); }
