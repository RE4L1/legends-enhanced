// devinput.cpp - DEVELOPMENT BUILD ONLY (not in the publishing DLL): let tests drive the game in the background.
// Included from overlay.cpp. Off unless the environment variable RLONLINE_TEST_BACKGROUND=1 is set when the game starts.
//
// The game takes keyboard input from its window messages (window proc AIO 0xc4f0b0: WM_KEYDOWN/UP -> key events), so
// a test can post WM_KEYDOWN/WM_KEYUP to the game window without bringing it to the front. But its input queries
// (AIO 0xcfa1f0 / 0xcfa3a0) report nothing unless GetActiveWindow() is the game window, and a check at AIO 0xc4fbd9
// does the same for the pause-on-focus-loss path. With the switch on, GetActiveWindow always answers the game window,
// so posted keys work while the game is in the background or minimised. Real keys typed into other programs never
// reach the game: Windows only sends the game window the keys meant for it.
#ifndef RL_PUBLISH
typedef HWND (WINAPI *ActiveFn)(void);
static ActiveFn g_di_real_active;
static const char *g_di_report = "";
static HWND WINAPI di_GetActiveWindow(void)
{
    HWND r = g_di_real_active();
    { static LONG first; if (!InterlockedExchange(&first, 1)) olog(g_di_report); }
    if (g_hwnd && r != g_hwnd) {
        static LONG said;
        if (!InterlockedExchange(&said, 1)) olog("dev input: game in the background, answered GetActiveWindow with the game window");
        return g_hwnd;
    }
    return r;
}
static bool g_di_on;
static volatile BYTE g_di_down[256];      /* keys held according to the key messages the window got */
/* GetKeyState / GetAsyncKeyState (switch on): also "down" while a posted WM_KEYDOWN has no WM_KEYUP yet. Posted
   messages don't change Windows' own key state, and some screens (title, menus) poll it instead of using messages. */
static SHORT devinput_keystate(int vk, SHORT real)
{
    return g_di_on && vk >= 0 && vk < 256 && g_di_down[vk] ? (SHORT)(real | 0xFF80) : real;   /* like Windows: 0xFF80 = down */
}
/* trace (switch on): key and focus messages the game window gets, at most 200 lines */
static void devinput_trace(UINT msg, WPARAM wp, LPARAM lp)
{
    static LONG n;
    if (!g_di_on) return;
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp < 256) g_di_down[wp] = 1;
    if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && wp < 256) g_di_down[wp] = 0;
    if (msg == WM_KEYDOWN && (lp & (1 << 30))) return;      /* auto-repeat: not traced */
    const char *name = msg == WM_KEYDOWN ? "KEYDOWN" : msg == WM_KEYUP ? "KEYUP" : msg == WM_ACTIVATE ? "ACTIVATE" :
                       msg == WM_ACTIVATEAPP ? "ACTIVATEAPP" : msg == WM_SETFOCUS ? "SETFOCUS" : msg == WM_KILLFOCUS ? "KILLFOCUS" :
                       msg == WM_SIZE ? "SIZE" : NULL;
    if (!name || InterlockedIncrement(&n) > 200) return;
    char m[128]; sprintf_s(m, "dev input: %s wp=%#lx lp=%#lx active=%d", name, (unsigned long)wp, (unsigned long)lp,
                           g_di_real_active ? (g_di_real_active() == g_hwnd) : -1);
    olog(m);
}
static void devinput_install(BYTE *base)
{
    char v[8] = "";
    if (!GetEnvironmentVariableA("RLONLINE_TEST_BACKGROUND", v, sizeof v) || v[0] != '1') return;
    g_di_on = true;
    g_di_report = hook_import(base, "user32.dll", "GetActiveWindow", (void *)di_GetActiveWindow, (void **)&g_di_real_active)
        ? "dev input: RLONLINE_TEST_BACKGROUND on (development build): the game takes posted keys in the background"
        : "dev input: RLONLINE_TEST_BACKGROUND on, but GetActiveWindow is not imported";
}
#else
static SHORT devinput_keystate(int, SHORT real) { return real; }
static void devinput_trace(UINT, WPARAM, LPARAM) {}
static void devinput_install(BYTE *) {}
#endif
