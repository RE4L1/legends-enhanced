// settings.cpp - game settings kept in enhanced.ini (next to version.dll), applied by version.dll and edited in the
// overlay's Settings tab (F1). Replaces RLOnline.exe. Included from overlay.cpp (shares hook_import, say, g_ini).
//
// Display (decoded in findings/display_settings.md). The game reads its size/fullscreen from
// HKCU\Software\Ubisoft\Rayman Legends\Settings (ScreenWidth/ScreenHeight REG_SZ, FullScreen DWORD) and vsync from
// config.xml <Screen WaitVBL>. We never write either: the exe's own reads are answered from the ini instead.
//   [display] borderless_fullscreen=0|1   1 = when the game starts in fullscreen (its own setting), it runs as a
//                                  borderless window covering the main monitor instead (D3D windowed). Windowed
//                                  stays the game's own. (Until 2026-12-22: mode/width/height/monitor, no longer read.)
//             vsync=game|on|off    PresentationInterval ONE / IMMEDIATE
//             mailbox=0|1          no longer read (2026-12-26, see TODO.md "Later: mailbox")
//             refresh=60|max       exclusive fullscreen: the game only picks 59/60 Hz modes; max = highest rate
//             fps_limit=0          frame cap in the Present hook (0 = off); applies at once
// Online: [uplay] ubisoft_connect / steam_achievements (uplay_offline.c), [server] host / autostart,
//         <server folder>\server.json {"lan": true} = other PCs may join.

extern "C" const wchar_t *rl_server_dir(void);   /* server_boot.c */
extern "C" const char *rl_build_name(void);       /* server_boot.c */
extern "C" int rl_focus_keep_running(int on);     /* version_proxy.c: switch the two focus patches, returns sites */
extern "C" int rl_focus_state(void);              /* version_proxy.c: 1 = keep running when unfocused */
static int hook_import(BYTE *base, const char *dll, const char *name, void *fn, void **real);
static void say(const std::string &m);

enum { MODE_GAME, MODE_WINDOWED, MODE_BORDERLESS, MODE_FULLSCREEN };
enum { VSYNC_GAME, VSYNC_ON, VSYNC_OFF };
struct DisplaySettings { int mode, width, height, monitor, vsync, refresh_max, fps_limit, borderless_fs; };
static DisplaySettings g_ds;      /* what this game run uses (read once at start; fps_limit also live) */
static DisplaySettings g_edit;    /* the Settings tab's copy */
static DisplaySettings g_saved;   /* what enhanced.ini holds now */
static const char *k_modes[] = { "game", "windowed", "borderless", "fullscreen" };
static const char *k_vsync[] = { "game", "on", "off" };
static std::string g_running;
static const char *g_settings_report = "";   /* for version_proxy.log */     /* what the device was really created with, for the tab */
wchar_t g_ini_settings[MAX_PATH];

static int ini_pick(const wchar_t *sec, const wchar_t *key, const char **names, int n)
{
    wchar_t v[32]; char a[32];
    GetPrivateProfileStringW(sec, key, L"", v, 32, g_ini_settings);
    WideCharToMultiByte(CP_ACP, 0, v, -1, a, 32, NULL, NULL);
    for (int i = 0; i < n; i++) if (!_stricmp(a, names[i])) return i;
    return 0;
}
/* The game's own fullscreen setting: cmdline.txt fullscreen= if that file exists, else the registry FullScreen
   (missing = 1), as the exe itself decides (findings/display_settings.md). */
static bool game_wants_fullscreen()
{
    wchar_t exe[MAX_PATH]; DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n && n < MAX_PATH) {
        wchar_t *sl = wcsrchr(exe, L'\\');
        if (sl) {
            wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - exe), L"cmdline.txt");
            FILE *f = NULL;
            if (!_wfopen_s(&f, exe, L"r") && f) {
                char line[256]; int fs = -1;
                while (fgets(line, sizeof line, f)) {
                    char *p = strstr(line, "fullscreen=");
                    if (p && (p == line || p[-1] == ';' || p[-1] == ' ')) fs = atoi(p + 11);
                }
                fclose(f);
                return fs != 0;                     /* the file replaces the registry; no key = the game's default */
            }
        }
    }
    DWORD v = 1, cb = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Ubisoft\\Rayman Legends\\Settings", L"FullScreen", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS) v = 1;
    return v != 0;
}
static void settings_load(DisplaySettings &d)
{
    d.borderless_fs = GetPrivateProfileIntW(L"display", L"borderless_fullscreen", 0, g_ini_settings) ? 1 : 0;
    d.mode = d.borderless_fs && game_wants_fullscreen() ? MODE_BORDERLESS : MODE_GAME;
    d.width = d.height = d.monitor = 0;                   /* main monitor */
    d.vsync = ini_pick(L"display", L"vsync", k_vsync, 3);
    wchar_t r[16]; GetPrivateProfileStringW(L"display", L"refresh", L"60", r, 16, g_ini_settings);
    d.refresh_max = !_wcsicmp(r, L"max");
    d.fps_limit = GetPrivateProfileIntW(L"display", L"fps_limit", 0, g_ini_settings);
    if (d.fps_limit < 0 || d.fps_limit > 1000) d.fps_limit = 0;
}
static void ini_put(const wchar_t *sec, const wchar_t *key, const char *v)
{
    wchar_t w[128]; MultiByteToWideChar(CP_UTF8, 0, v, -1, w, 128);
    WritePrivateProfileStringW(sec, key, w, g_ini_settings);
}
static void ini_put_int(const wchar_t *sec, const wchar_t *key, int v) { char b[16]; sprintf_s(b, "%d", v); ini_put(sec, key, b); }

/* ---------------- monitors ---------------- */
struct Monitor { RECT r; wchar_t dev[32]; bool primary; };
static BOOL CALLBACK mon_cb(HMONITOR m, HDC, LPRECT, LPARAM p)
{
    MONITORINFOEXW mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(m, &mi)) {
        Monitor x; x.r = mi.rcMonitor; wcscpy_s(x.dev, mi.szDevice); x.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        ((std::vector<Monitor> *)p)->push_back(x);
    }
    return TRUE;
}
static std::vector<Monitor> monitors()
{
    std::vector<Monitor> v; EnumDisplayMonitors(NULL, NULL, mon_cb, (LPARAM)&v);
    for (size_t i = 0; i < v.size(); i++) if (v[i].primary && i) { std::swap(v[0], v[i]); break; }   /* 0 = primary */
    return v;
}
static RECT monitor_rect(int index)
{
    std::vector<Monitor> v = monitors();
    if (v.empty()) { RECT r = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) }; return r; }
    return v[(index >= 0 && index < (int)v.size()) ? index : 0].r;
}

/* ---------------- registry answers: ScreenWidth / ScreenHeight / FullScreen ---------------- */
typedef LONG (WINAPI *RegQueryFn)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static RegQueryFn g_real_regquery;
static LONG reg_answer_sz(int v, LPDWORD type, LPBYTE data, LPDWORD cb)
{
    wchar_t s[16]; swprintf_s(s, L"%d", v); DWORD need = (DWORD)(wcslen(s) + 1) * 2;
    if (type) *type = REG_SZ;
    if (data) { if (!cb || *cb < need) { if (cb) *cb = need; return ERROR_MORE_DATA; } memcpy(data, s, need); }
    if (cb) *cb = need;
    return ERROR_SUCCESS;
}
static LONG WINAPI hk_RegQueryValueExW(HKEY k, LPCWSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb)
{
    if (name && g_ds.mode != MODE_GAME) {
        RECT m = monitor_rect(g_ds.monitor);
        bool border = g_ds.mode == MODE_BORDERLESS;
        int w = border ? m.right - m.left : g_ds.width, h = border ? m.bottom - m.top : g_ds.height;
        if (!_wcsicmp(name, L"ScreenWidth") && w > 0) return reg_answer_sz(w, type, data, cb);
        if (!_wcsicmp(name, L"ScreenHeight") && h > 0) return reg_answer_sz(h, type, data, cb);
        if (!_wcsicmp(name, L"FullScreen")) {
            if (type) *type = REG_DWORD;
            if (data) { if (!cb || *cb < 4) { if (cb) *cb = 4; return ERROR_MORE_DATA; } *(DWORD *)data = g_ds.mode == MODE_FULLSCREEN; }
            if (cb) *cb = 4;
            return ERROR_SUCCESS;
        }
    }
    return g_real_regquery(k, name, res, type, data, cb);
}

/* ---------------- the game window: borderless / placed on the chosen monitor ---------------- */
static HWND g_game_wnd;
static const LONG k_frame = WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
typedef HWND (WINAPI *CreateWndFn)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef BOOL (WINAPI *AdjustFn)(LPRECT, DWORD, BOOL);
typedef BOOL (WINAPI *AdjustExFn)(LPRECT, DWORD, BOOL, DWORD);
typedef LONG (WINAPI *SetLongFn)(HWND, int, LONG);
typedef BOOL (WINAPI *SetPosFn)(HWND, HWND, int, int, int, int, UINT);
static CreateWndFn g_real_createwnd; static AdjustFn g_real_adjust; static AdjustExFn g_real_adjustex;
static SetLongFn g_real_setlong; static SetPosFn g_real_setpos;
static bool borderless() { return g_ds.mode == MODE_BORDERLESS; }

static HWND WINAPI hk_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    bool game = !g_game_wnd && !parent && !(style & WS_CHILD);
    if (game && g_ds.mode != MODE_GAME) {
        RECT m = monitor_rect(g_ds.monitor);
        if (borderless()) {
            style = (style & ~k_frame) | WS_POPUP;
            x = m.left; y = m.top; w = m.right - m.left; h = m.bottom - m.top;
        } else if (w > 0 && h > 0 && w != CW_USEDEFAULT) {      /* centre on the chosen monitor */
            x = m.left + ((m.right - m.left) - w) / 2; y = m.top + ((m.bottom - m.top) - h) / 2;
            if (x < m.left) x = m.left; if (y < m.top) y = m.top;
        }
    }
    HWND r = g_real_createwnd(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    if (game && r) {
        g_game_wnd = r;
        char b[120]; sprintf_s(b, "game window %p %dx%d at %d,%d%s", (void *)r, w, h, x, y, borderless() ? " (borderless)" : ""); olog(b);
    }
    return r;
}
static BOOL WINAPI hk_AdjustWindowRect(LPRECT r, DWORD st, BOOL menu)
{ return borderless() ? TRUE : g_real_adjust(r, st, menu); }
static BOOL WINAPI hk_AdjustWindowRectEx(LPRECT r, DWORD st, BOOL menu, DWORD ex)
{ return borderless() ? TRUE : g_real_adjustex(r, st, menu, ex); }
static LONG WINAPI hk_SetWindowLongW(HWND w, int idx, LONG v)
{
    if (borderless() && w == g_game_wnd && idx == GWL_STYLE) v = (v & ~k_frame) | WS_POPUP;
    return g_real_setlong(w, idx, v);
}
static BOOL WINAPI hk_SetWindowPos(HWND w, HWND after, int x, int y, int cx, int cy, UINT fl)
{
    if (borderless() && w == g_game_wnd && (fl & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
        RECT m = monitor_rect(g_ds.monitor);
        x = m.left; y = m.top; cx = m.right - m.left; cy = m.bottom - m.top;
        fl &= ~(SWP_NOMOVE | SWP_NOSIZE);
    }
    return g_real_setpos(w, after, x, y, cx, cy, fl);
}

/* ---------------- Direct3D present parameters ---------------- */
static UINT best_refresh(IDirect3D9 *d3d, UINT adapter, UINT w, UINT h, D3DFORMAT f)
{
    UINT best = 0, n = d3d ? d3d->GetAdapterModeCount(adapter, f) : 0;
    for (UINT i = 0; i < n; i++) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(d3d->EnumAdapterModes(adapter, f, i, &m)) && m.Width == w && m.Height == h && m.RefreshRate > best) best = m.RefreshRate;
    }
    return best;
}
/* Called with the game's parameters right before CreateDevice(Ex)/Reset(Ex). ex = Direct3D 9Ex device. */
static int g_vsync_running = -1;     /* vsync as the game set it up: 1 on, 0 off, -1 not known yet */
static int g_exclusive_running = -1; /* the game runs in exclusive fullscreen: 1 yes, 0 no (window/borderless), -1 not known */
static void settings_adjust_pp(D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *mode, IDirect3D9 *d3d, UINT adapter, bool ex)
{
    if (!pp) return;
    if (g_ds.vsync == VSYNC_ON) pp->PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    else if (g_ds.vsync == VSYNC_OFF) pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    g_vsync_running = pp->PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? 0 : 1;   /* the VSync toggle shows this for "game" */
    g_exclusive_running = pp->Windowed ? 0 : 1;
    if (!pp->Windowed && g_ds.refresh_max) {
        UINT r = best_refresh(d3d, adapter, pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat);
        if (r) { pp->FullScreen_RefreshRateInHz = r; if (mode) mode->RefreshRate = r; }
    }
    char b[200];
    (void)ex;
    sprintf_s(b, "%ux%u %s%s, vsync %s%s", pp->BackBufferWidth, pp->BackBufferHeight,
              pp->Windowed ? (borderless() ? "borderless" : "windowed") : "fullscreen",
              pp->Windowed ? "" : (std::string(" ") + std::to_string(pp->FullScreen_RefreshRateInHz) + " Hz").c_str(),
              pp->PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? "off" : "on",
              pp->SwapEffect == D3DSWAPEFFECT_FLIPEX ? ", mailbox (flip model)" : "");
    g_running = b;
    olog((std::string("display: ") + b).c_str());
}

/* frame cap, called once per Present */
static void settings_frame_limit()
{
    static LARGE_INTEGER freq, next; static bool period;
    int fps = g_ds.fps_limit;
    if (fps <= 0) { next.QuadPart = 0; return; }
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    if (!period) { timeBeginPeriod(1); period = true; }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    LONGLONG step = freq.QuadPart / fps;
    if (!next.QuadPart || now.QuadPart - next.QuadPart > step * 4) next.QuadPart = now.QuadPart;
    next.QuadPart += step;
    for (;;) {
        QueryPerformanceCounter(&now);
        LONGLONG left = next.QuadPart - now.QuadPart;
        if (left <= 0) break;
        if (left * 1000 / freq.QuadPart >= 2) Sleep(1); else YieldProcessor();
    }
}

/* ---------------- skip intro ----------------
   enhanced.ini [game] skip_intro=1: the start-up logo video (video\ubilogo_lums_framework_720p.bik, Ubisoft and UbiArt
   logos) is swapped for a blank 752-byte Bink video when the game opens it (_BinkOpen@8 in binkw32.dll), so the game
   goes straight on. No game file is changed; read at start, so a change is used from the next start. */
#include "blank_bik.h"
typedef void *(__stdcall *BinkOpenFn)(const char *name, unsigned flags);
static BinkOpenFn g_real_binkopen;
static int g_skip_intro;                      /* as saved in enhanced.ini */
static char g_blank_bik_path[MAX_PATH];       /* ANSI path of the blank video (BinkOpen takes a char path) */
static void *__stdcall hk_BinkOpen(const char *name, unsigned flags)
{
    const unsigned BINKFILEHANDLE = 0x00800000;   /* name is a file handle, not a path */
    if (name && !(flags & BINKFILEHANDLE)) {
        char low[MAX_PATH]; strncpy_s(low, name, _TRUNCATE); _strlwr_s(low);
        bool logo = strstr(low, "ubilogo") != NULL;
        { char m[MAX_PATH + 48]; sprintf_s(m, "video: %s%s", name, logo && g_skip_intro && g_blank_bik_path[0] ? " -> blank (skip intro)" : ""); olog(m); }
        if (logo && g_skip_intro && g_blank_bik_path[0]) {
            void *h = g_real_binkopen(g_blank_bik_path, flags);
            if (h) return h;
            olog("video: the blank video did not open - playing the logo");
        }
    }
    return g_real_binkopen(name, flags);
}
static void intro_install(BYTE *base)
{
    g_skip_intro = GetPrivateProfileIntW(L"game", L"skip_intro", 0, g_ini_settings) ? 1 : 0;
    if (!hook_import(base, "binkw32.dll", "_BinkOpen@8", (void *)hk_BinkOpen, (void **)&g_real_binkopen)) {
        olog("video: _BinkOpen@8 not imported - Skip intro not available"); return;
    }
    if (!g_skip_intro) return;
    /* the blank video lives in %TEMP%; written once (an ANSI-safe short path, the user name may not be ASCII) */
    wchar_t tmp[MAX_PATH], p[MAX_PATH], sp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp); swprintf_s(p, L"%srl_blank_intro.bik", tmp);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &fa) || fa.nFileSizeLow != sizeof g_blank_bik) {
        FILE *f = NULL;
        if (_wfopen_s(&f, p, L"wb") || !f) { olog("video: could not write the blank video - playing the logo"); return; }
        fwrite(g_blank_bik, 1, sizeof g_blank_bik, f); fclose(f);
    }
    DWORD n = GetShortPathNameW(p, sp, MAX_PATH);
    BOOL lost = FALSE;
    if (!n || n >= MAX_PATH || !WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, sp, -1, g_blank_bik_path, MAX_PATH, NULL, &lost) || lost) {
        g_blank_bik_path[0] = 0; olog("video: no usable path for the blank video - playing the logo");
    }
}

/* ---------------- install ---------------- */
/* overlay background opacity in %, enhanced.ini [overlay] opacity= (default 90); text and buttons stay solid */
static int g_bg_opacity = 90;
static void settings_install(BYTE *base, const wchar_t *ini)
{
    wcscpy_s(g_ini_settings, ini);
    g_bg_opacity = GetPrivateProfileIntW(L"overlay", L"opacity", 90, g_ini_settings);
    if (g_bg_opacity < 30) g_bg_opacity = 30; if (g_bg_opacity > 100) g_bg_opacity = 100;
    settings_load(g_ds); g_edit = g_saved = g_ds;
    int n = hook_import(base, "advapi32.dll", "RegQueryValueExW", (void *)hk_RegQueryValueExW, (void **)&g_real_regquery);
    n += hook_import(base, "user32.dll", "CreateWindowExW", (void *)hk_CreateWindowExW, (void **)&g_real_createwnd);
    n += hook_import(base, "user32.dll", "AdjustWindowRect", (void *)hk_AdjustWindowRect, (void **)&g_real_adjust);
    n += hook_import(base, "user32.dll", "AdjustWindowRectEx", (void *)hk_AdjustWindowRectEx, (void **)&g_real_adjustex);
    n += hook_import(base, "user32.dll", "SetWindowLongW", (void *)hk_SetWindowLongW, (void **)&g_real_setlong);
    n += hook_import(base, "user32.dll", "SetWindowPos", (void *)hk_SetWindowPos, (void **)&g_real_setpos);
    intro_install(base);
    static char b[200];
    sprintf_s(b, "settings: borderless fullscreen %s -> %s, vsync %s refresh %s fps_limit %d (%d/6 hooks)",
              g_ds.borderless_fs ? "on" : "off", g_ds.mode == MODE_BORDERLESS ? "borderless" : "game's own mode",
              k_vsync[g_ds.vsync],
              g_ds.refresh_max ? "max" : "60", g_ds.fps_limit, n);
    g_settings_report = b;
}

/* ---------------- Settings tab ---------------- */
struct Res { int w, h; };
static std::vector<Res> g_res; static int g_res_monitor = -1;
static void load_resolutions(int monitor)
{
    g_res.clear(); g_res_monitor = monitor;
    std::vector<Monitor> mons = monitors();
    const wchar_t *dev = (monitor >= 0 && monitor < (int)mons.size()) ? mons[monitor].dev : NULL;
    DEVMODEW dm; dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(dev, i, &dm); i++) {
        if (dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480) continue;
        bool have = false;
        for (auto &r : g_res) if (r.w == (int)dm.dmPelsWidth && r.h == (int)dm.dmPelsHeight) { have = true; break; }
        if (!have) g_res.push_back({ (int)dm.dmPelsWidth, (int)dm.dmPelsHeight });
    }
    std::sort(g_res.begin(), g_res.end(), [](const Res &a, const Res &b) { return a.w != b.w ? a.w > b.w : a.h > b.h; });
}

struct OnlineSettings { bool ubi, steam_ach, autostart, lan; char host[64]; int prompts; };   /* prompts: 0 Xbox, 1 PS3, 2 PS4 */
static int prompt_mod_state(int *avail); static bool prompt_mod_pending(); static void prompt_mod_set(int choice);   /* mods.cpp */
static int g_prompt_avail;                /* bit k: prompt mod kind k (mods.cpp) in the mod library */
static OnlineSettings g_on, g_on_saved; static bool g_on_loaded;
static std::wstring server_file(const wchar_t *name) { return std::wstring(rl_server_dir()) + L"\\" + name; }
static bool read_lan()
{
    FILE *f = NULL; char b[512] = ""; std::wstring p = server_file(L"server.json");
    if (_wfopen_s(&f, p.c_str(), L"rb") || !f) return false;
    size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f);
    std::string s; for (char c : std::string(b)) if (c != ' ') s += c;
    return s.find("\"lan\":true") != std::string::npos;
}
static void load_online()
{
    g_on.ubi = GetPrivateProfileIntW(L"uplay", L"ubisoft_connect",
#ifdef RL_PUBLISH
                                    1,
#else
                                    0,
#endif
                                    g_ini_settings) != 0;
    g_on.steam_ach = GetPrivateProfileIntW(L"uplay", L"steam_achievements", 1, g_ini_settings) != 0;
    g_on.autostart = GetPrivateProfileIntW(L"server", L"autostart", 1, g_ini_settings) != 0;
    wchar_t h[64]; GetPrivateProfileStringW(L"server", L"host", L"", h, 64, g_ini_settings);
    WideCharToMultiByte(CP_UTF8, 0, h, -1, g_on.host, sizeof g_on.host, NULL, NULL);
    if (!strcmp(g_on.host, "127.0.0.1")) g_on.host[0] = 0;
    g_on.lan = read_lan();
    g_on.prompts = prompt_mod_state(&g_prompt_avail);       /* which prompt mod the next start has on */
    g_on_loaded = true;
    g_on_saved = g_on;
}
static void save_all()
{
    /* Quit / Restart can be pressed before the Options tab was ever shown: the online settings must be read first,
       or their empty defaults (all off) would be written over the file */
    if (!g_on_loaded) load_online();
    ini_put(L"display", L"borderless_fullscreen", g_edit.borderless_fs ? "1" : "0");
    ini_put(L"display", L"vsync", k_vsync[g_edit.vsync]);
    ini_put(L"display", L"refresh", g_edit.refresh_max ? "max" : "60");
    ini_put_int(L"display", L"fps_limit", g_edit.fps_limit);
    g_ds.fps_limit = g_edit.fps_limit;                     /* live */
    ini_put(L"uplay", L"ubisoft_connect", g_on.ubi ? "1" : "0");
    ini_put(L"uplay", L"steam_achievements", g_on.steam_ach ? "1" : "0");
    ini_put(L"server", L"autostart", g_on.autostart ? "1" : "0");
    ini_put(L"server", L"host", g_on.host[0] ? g_on.host : "127.0.0.1");
    if (g_on.prompts != g_on_saved.prompts) prompt_mod_set(g_on.prompts);   /* applied at the next start */
    if (g_on.lan != read_lan()) {
        FILE *f = NULL; std::wstring p = server_file(L"server.json");
        if (!_wfopen_s(&f, p.c_str(), L"wb") && f) { fputs(g_on.lan ? "{\"lan\": true}\n" : "{\"lan\": false}\n", f); fclose(f); }
    }
    g_on_saved = g_on;
    g_saved = g_edit;
}

/* settings that only take effect when the game starts (everything except the FPS limit) */
static bool needs_restart()
{
    DisplaySettings a = g_edit, b = g_saved;
    a.fps_limit = b.fps_limit = 0;
    return memcmp(&a, &b, sizeof a) || g_on.ubi != g_on_saved.ubi || g_on.steam_ach != g_on_saved.steam_ach ||
           g_on.autostart != g_on_saved.autostart || g_on.lan != g_on_saved.lan || strcmp(g_on.host, g_on_saved.host) ||
           g_on.prompts != g_on_saved.prompts || prompt_mod_pending();
}

/* Save, close the game and start it again: a second copy of the game exe is started with RLONLINE_RESTART_AFTER=<this
   pid>; our DLL in it waits for this process to end, then starts the game the way it was started (Steam exe: through
   Steam, whose DRM would hand over to Steam anyway; other exes: it carries on as the game, same arguments).
   server_boot.c restart_waiter. The game is asked to close (WM_CLOSE); if it is still running after 8 s it is ended. */
static DWORD WINAPI restart_thread(LPVOID)
{
    wchar_t exe[MAX_PATH], dir[MAX_PATH], cmd[4096], pid[16];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy_s(dir, exe); wchar_t *sl = wcsrchr(dir, L'\\'); if (sl) *sl = 0;
    std::wstring args = GetCommandLineW();                 /* strip the exe part */
    if (!args.empty() && args[0] == L'"') { size_t q = args.find(L'"', 1); args = q == std::wstring::npos ? L"" : args.substr(q + 1); }
    else { size_t sp = args.find(L' '); args = sp == std::wstring::npos ? L"" : args.substr(sp + 1); }
    while (!args.empty() && args[0] == L' ') args.erase(0, 1);
    swprintf_s(cmd, L"\"%s\"%s%s", exe, args.empty() ? L"" : L" ", args.c_str());
    swprintf_s(pid, L"%lu", GetCurrentProcessId());
    SetEnvironmentVariableW(L"RLONLINE_RESTART_AFTER", pid);     /* inherited by the new copy only */
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_BREAKAWAY_FROM_JOB, NULL, dir, &si, &pi);
    if (!ok) ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi);   /* job without breakaway */
    SetEnvironmentVariableW(L"RLONLINE_RESTART_AFTER", NULL);
    if (!ok) {
        say("Could not restart the game (error " + std::to_string(GetLastError()) + "). The settings are saved: close and start the game yourself.");
        return 0;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    { char m[64]; sprintf_s(m, "restart: helper pid %lu", pi.dwProcessId); olog(m); }
    { char m[1200]; WideCharToMultiByte(CP_UTF8, 0, cmd, -1, m, sizeof m, NULL, NULL); olog((std::string("restart: ") + m).c_str()); }
    olog("restart: settings saved, closing the game");
    if (g_game_wnd) PostMessageW(g_game_wnd, WM_CLOSE, 0, 0);
    Sleep(8000);
    olog("restart: the game did not close by itself, ending it");
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

/* Quit: the game is asked to close (WM_CLOSE), as with its own window's close button; ended after 8 s if it is still
   running. */
static DWORD WINAPI quit_thread(LPVOID)
{
    olog("quit: closing the game");
    if (g_game_wnd) PostMessageW(g_game_wnd, WM_CLOSE, 0, 0);
    Sleep(8000);
    olog("quit: the game did not close by itself, ending it");
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

static void forget_answer(const wchar_t *key, const char *what)
{
    std::wstring b = server_file(L"boot.ini");
    WritePrivateProfileStringW(L"boot", key, NULL, b.c_str());
    say(std::string("You will be asked about ") + what + " the next time the game starts.");
}

static int g_skip_intro_ui = -1;              /* the checkbox; saved at once, used from the next start */
static bool g_skip_intro_edit() { if (g_skip_intro_ui < 0) g_skip_intro_ui = g_skip_intro; return g_skip_intro_ui == 1; }
static void g_skip_intro_set(bool on) { g_skip_intro_ui = on; ini_put(L"game", L"skip_intro", on ? "1" : "0"); }

/* What's New? (Options, top left): a window in the middle of the game window */
static bool g_whatsnew, g_whatsnew_focus;
static void draw_whatsnew()
{
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.95f);
    if (g_whatsnew_focus) { ImGui::SetNextWindowFocus(); g_whatsnew_focus = false; }
    ImGui::Begin("What's New###whatsnew", &g_whatsnew, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
    ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "Legends Enhanced " RL_VERSION_LABEL);
    ImGui::Spacing();
    static const char *const items[] = {
        "This overlay: F1, or LB + D-pad down + R3 on a controller. Tabs: Server, Mods and Options.",
        "Online on the Lumline server: daily and weekly challenges, leaderboards, ghosts,\nfriends and the online news. Sign in with Steam.",
        "Mods tab: every mod of the Legendary Upgrade pack on its own; turn any mod on or off.",
        "Button prompts: Xbox 360, PlayStation 3, PlayStation 4, Switch Pro Controller or Switch handheld.",
        "Display: borderless fullscreen, VSync.",
        "Game: skip the intro video, keep playing when the window loses focus.",
        "Automatic updates, only from releases signed by the project.",
    };
    for (const char *t : items) ImGui::BulletText("%s", t);
    ImGui::Spacing();
    float cw = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - cw);
    if (ImGui::Button("Close")) g_whatsnew = false;
    ImGui::End();
}

static bool g_restarting, g_quitting;
/* right after a confirm button: it gets the highlight when its popup opens (A confirms at once) */
static void start_restart()
{
    save_all(); g_restarting = true; say("Restarting the game...");
    CloseHandle(CreateThread(NULL, 0, restart_thread, NULL, 0, NULL));
}
static void start_quit()
{
    save_all(); g_quitting = true; say("Closing the game...");   /* changes in Options apply at the next start */
    CloseHandle(CreateThread(NULL, 0, quit_thread, NULL, 0, NULL));
}
/* the button just pressed was clicked with the mouse (not A on a controller or Enter): no confirm popup then */
static bool clicked_by_mouse() { return ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::IsItemHovered(); }
static void default_focus_here()
{
    ImGui::SetItemDefaultFocus();
    if (ImGui::IsWindowAppearing()) { ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow()); GImGui->NavCursorVisible = true; }
}
/* What's New? (left), Restart and Quit (right), each asks first: the bottom row of every tab but Options */
static void draw_game_buttons()
{
    {
        const float bw = 90, gap = ImGui::GetStyle().ItemSpacing.x;
        const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - bw * 2 - gap;
        if (ImGui::Button("What's New?")) { g_whatsnew = !g_whatsnew; g_whatsnew_focus = g_whatsnew; }
        ImGui::SameLine(right);
        ImGui::BeginDisabled(g_restarting || g_quitting);
        if (ImGui::Button(g_restarting ? "Restarting..." : "Restart", ImVec2(bw, 0))) {
            if (clicked_by_mouse()) start_restart(); else ImGui::OpenPopup("Restart the game now?");
        }
        ImGui::SameLine();
        if (ImGui::Button(g_quitting ? "Quitting..." : "Quit", ImVec2(bw, 0))) {
            if (clicked_by_mouse()) start_quit(); else ImGui::OpenPopup("Quit the game?");
        }
        ImGui::EndDisabled();
        if (ImGui::BeginPopupModal("Restart the game now?", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(needs_restart()
                ? "The game closes and starts again, with your changes in Options.\nProgress since the last checkpoint or save is lost."
                : "The game closes and starts again.\nProgress since the last checkpoint or save is lost.");
            const bool hit_0 = ImGui::Button("Restart now", ImVec2(120, 0)); default_focus_here();
            if (hit_0) {
                start_restart();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopupModal("Quit the game?", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Progress since the last checkpoint or save is lost.");
            if (needs_restart()) ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "Changes will be saved.");
            const bool hit_2 = ImGui::Button("Quit now", ImVec2(120, 0)); default_focus_here();
            if (hit_2) {
                start_quit();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
}
static void game_buttons_tests()      /* every frame while the overlay is open */
{
    if (!g_quitting && GetEnvironmentVariableA("RLONLINE_TEST_QUIT", NULL, 0)) {     /* tests: quit as "Quit now" does */
        static DWORD at = GetTickCount() + 3000;
        if (GetTickCount() >= at) { g_quitting = true; CloseHandle(CreateThread(NULL, 0, quit_thread, NULL, 0, NULL)); }
    }
}

static void draw_settings_tab()
{
    if (!g_on_loaded) load_online();
    if (g_res_monitor != g_edit.monitor) load_resolutions(g_edit.monitor);
    const float w = 230;

    ImGui::SeparatorText("Display");
    if (!g_running.empty()) ImGui::TextDisabled("Now: %s", g_running.c_str());
    bool bfs = g_edit.borderless_fs != 0;
    if (ImGui::Checkbox("Borderless fullscreen", &bfs)) g_edit.borderless_fs = bfs;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("When the game runs in fullscreen, it becomes a borderless window covering the screen:\n"
                          "Alt+Tab and other windows work instantly. Windowed mode is not changed. Needs a restart.");
    bool vs_on = g_edit.vsync == VSYNC_ON || (g_edit.vsync == VSYNC_GAME && g_vsync_running != 0);
    if (ImGui::Checkbox("VSync", &vs_on)) g_edit.vsync = vs_on ? VSYNC_ON : VSYNC_OFF;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("On: the picture waits for the screen (no tearing). Off: no waiting.\nNeeds a restart.");
    /* no FPS limit or refresh rate controls here: enhanced.ini [display] fps_limit (0 = off) and refresh (60 / max)
       still work */

    ImGui::SeparatorText("Controls");
    static const char *prompt_kinds[] = { "Xbox 360 (default)", "PlayStation 3", "PlayStation 4",
                                          "Switch Pro Controller", "Switch handheld" };
    const int nk = (int)(sizeof prompt_kinds / sizeof *prompt_kinds);
    ImGui::BeginDisabled(!g_prompt_avail);
    ImGui::SetNextItemWidth(w);
    if (ImGui::BeginCombo("Button prompts", prompt_kinds[g_on.prompts >= 0 && g_on.prompts < nk ? g_on.prompts : 0])) {
        for (int k = 0; k < nk; k++) {
            bool can = k == 0 || (g_prompt_avail & (1 << k));
            if (ImGui::Selectable(prompt_kinds[k], g_on.prompts == k, can ? 0 : ImGuiSelectableFlags_Disabled)) g_on.prompts = k;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(g_prompt_avail
            ? "Which buttons the game shows in prompts and tutorials. Only the pictures change:\n"
              "the game still reads your controller the same way. Needs a restart.\n"
              "Each choice is a mod in the Mods tab (only one can be on): PlayStation 3 = \"DualShock 3 HUD\",\n"
              "PlayStation 4 = \"DualShock 4 HUD\", Switch = \"Switch Pro Controller HUD\" / \"Switch Handheld HUD\".\n"
              "A choice is grey when its mod isn't installed."
            : "Other button prompts come as mods: the Legendary Upgrade mod pack has \"DualShock 3 HUD\"\n"
              "and \"DualShock 4 HUD\"; \"Switch Pro Controller HUD\" and \"Switch Handheld HUD\" are on GameBanana.\n"
              "Install one to use it.");
    ImGui::SeparatorText("Game");
    bool si = g_skip_intro_edit();
    if (ImGui::Checkbox("Skip the intro logo video", &si)) { g_skip_intro_set(si); }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Skips the Ubisoft / UbiArt logo video at start-up. No game file is changed.\nSaved at once; used from the next start.");
    if (g_skip_intro_edit() != (g_skip_intro != 0)) { ImGui::SameLine(); ImGui::TextDisabled("(next start)"); }
    bool kr = rl_focus_state() != 0;
    static bool focus_test_done;              /* tests: RLONLINE_TEST_FOCUS=1|0 sets the checkbox once, as a click would */
    char ft[4] = "";
    bool focus_test = !focus_test_done && GetEnvironmentVariableA("RLONLINE_TEST_FOCUS", ft, sizeof ft) > 0;
    if (focus_test) { focus_test_done = true; kr = ft[0] == '1'; }
    if (ImGui::Checkbox("Keep playing when the game window loses focus", &kr) || focus_test) {      /* live, saved at once */
        int n = rl_focus_keep_running(kr ? 1 : 0);
        ini_put(L"game", L"keep_running_unfocused", kr ? "1" : "0");
        olog(kr ? "focus: keep running when unfocused" : "focus: stock (pause when unfocused)");
        if (!n) say("This game version has no focus switch (see version_proxy.log).");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("On: the game keeps running and doesn't open the pause menu when you click another window.\n"
                          "Off: the game's own behaviour (it pauses). Applies at once.");
    /* Online options (Ubisoft Connect, Steam achievements, server start / LAN / address) are no longer shown here:
       enhanced.ini [uplay] and [server] still hold them */

    if (g_edit.fps_limit != g_ds.fps_limit) {          /* the FPS limit needs no restart: saved and used at once */
        g_ds.fps_limit = g_edit.fps_limit; ini_put_int(L"display", L"fps_limit", g_edit.fps_limit);
    }
    ImGui::Spacing();
    static DWORD test_at;                    /* tests: RLONLINE_TEST_RESTART=1 changes vsync, then restarts after 4 s */
    if (!test_at && GetEnvironmentVariableA("RLONLINE_TEST_RESTART", NULL, 0)) {
        g_edit.vsync = g_saved.vsync == VSYNC_ON ? VSYNC_OFF : VSYNC_ON; test_at = GetTickCount() + 4000;
    }
    bool dirty = needs_restart();
    if (dirty) ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "These changes need a restart of the game.");
    else ImGui::TextDisabled("No changes that need a restart.");
    ImGui::BeginDisabled(!dirty || g_restarting);
    if (ImGui::Button("Restart to apply", ImVec2(150, 0))) {
        if (clicked_by_mouse()) start_restart(); else ImGui::OpenPopup("Restart the game?");
    }
    ImGui::SameLine();
    if (ImGui::Button("Undo changes", ImVec2(110, 0))) { int f = g_edit.fps_limit; g_edit = g_saved; g_edit.fps_limit = f; load_online(); say("Back to the saved settings."); }
    ImGui::EndDisabled();
    if (test_at && GetTickCount() >= test_at && !g_restarting) {
        SetEnvironmentVariableA("RLONLINE_TEST_RESTART", NULL);   /* the restarted copy must not do it again */
        test_at = 1; save_all(); g_restarting = true; say("Restarting the game...");
        CloseHandle(CreateThread(NULL, 0, restart_thread, NULL, 0, NULL));
    }
    if (ImGui::BeginPopupModal("Restart the game?", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The settings are saved and the game closes and starts again.\n"
                               "Progress since the last checkpoint or save is lost.");
        const bool hit_1 = ImGui::Button("Restart now", ImVec2(120, 0)); default_focus_here();
        if (hit_1) {
            start_restart();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (ImGui::CollapsingHeader("More")) {
        ImGui::SeparatorText("Updates");
        static int auto_upd = -1;
        if (auto_upd < 0) auto_upd = GetPrivateProfileIntW(L"update", L"auto", 1, g_ini_settings) ? 1 : 0;
        bool au = auto_upd == 1;
        if (ImGui::Checkbox("Update automatically", &au)) { auto_upd = au; ini_put(L"update", L"auto", au ? "1" : "0"); }   /* saved at once */
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Installs new versions of this mod from its official release page.\nOnly releases signed by the project are installed; the new version is used from the next start.");
        ImGui::SameLine(); ImGui::TextDisabled("version " RL_VERSION_LABEL);
        { std::lock_guard<std::mutex> lk(g_upd_mx); if (!g_update_msg.empty()) ImGui::TextColored(ImVec4(0.5f, 1, 0.5f, 1), "%s", g_update_msg.c_str()); }
        ImGui::SeparatorText("Overlay");
        ImGui::SetNextItemWidth(w);
        if (ImGui::SliderInt("Background opacity", &g_bg_opacity, 30, 100, "%d%%")) {}
        if (ImGui::IsItemDeactivatedAfterEdit()) ini_put_int(L"overlay", L"opacity", g_bg_opacity);   /* live, no restart */
        ImGui::Separator();
        if (ImGui::Button("Ask about mods again")) forget_answer(L"mods", "Legendary Upgrade");
        if (ImGui::Button("Open the data folder")) ShellExecuteW(NULL, L"open", rl_server_dir(), NULL, NULL, SW_SHOWNORMAL);
        ImGui::SameLine();
        if (ImGui::Button("Open enhanced.ini")) ShellExecuteW(NULL, L"open", L"notepad.exe", (std::wstring(L"\"") + g_ini_settings + L"\"").c_str(), NULL, SW_SHOWNORMAL);
    }
}
