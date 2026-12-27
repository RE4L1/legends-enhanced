/* ---------- Uplay offline mode + achievements (included by version_proxy.c) ----------
 *
 * enhanced.ini next to version.dll:
 *   [uplay]
 *   ubisoft_connect=0     0 (default): Ubisoft Connect is never started. Every Uplay call the game makes is answered
 *                          here, the way a signed-in Uplay would answer.  1: the real Uplay is used, as before.
 *   name=                 user name the game uses for its save folder (Documents\Rayman Legends\<name>).
 *                          Empty: the AIO exe keeps its loader's name; the Steam exe uses the newest save folder.
 *   steam_achievements=1  also unlock the game's Steam achievements (needs the Steam exe started by Steam).
 *
 * Achievements (see findings\achievements_uplay_to_steam.md):
 *   rewardlist.isg has 50 rewards, platformId 1..50. The game calls UPLAY_ACH_EarnAchievement(platformId, ov) when one
 *   is earned and UPLAY_ACH_GetAchievements(1, NULL, &list, ov) once at start to learn which are already earned
 *   (list = {count, Achievement **}; only Achievement+0 = id is read; every listed id counts as earned).
 *   Steam app 242550 has RaymanLegends_Ach_1..42 with the same numbers; 43..50 exist only on Uplay.
 *   Earned ids are kept in rlonline_achievements.ini (per user name) and, when Steam is there, unlocked on Steam
 *   through the game's own steam_api.dll (ISteamUserStats v011). GetAchievements answers with the union of both. */

#include <stdlib.h>
#ifdef RL_PUBLISH
#define UBI_CONNECT_DEFAULT 1    /* publishing build: the real Ubisoft Connect unless enhanced.ini says ubisoft_connect=0 */
#else
#define UBI_CONNECT_DEFAULT 0
#endif
static int  g_offline = 1;                /* set from enhanced.ini by offline_config() */
static int  g_ach_steam = 1;
static char g_build_name[16] = "unknown";  /* "steam" / "aio" / "unknown", from the exe's SHA-256 */
static char g_ini_path[MAX_PATH], g_ach_ini[MAX_PATH];
static char g_offline_name[64];
static const char *g_name_source = "";

static void offline_config(void)
{
    char *slash, v[64];
    strcpy_s(g_ini_path, MAX_PATH, g_logpath);
    if ((slash = strrchr(g_ini_path, '\\')) == NULL) { g_ini_path[0] = 0; return; }
    strcpy_s(slash + 1, MAX_PATH - (slash + 1 - g_ini_path), "enhanced.ini");
    strcpy_s(g_ach_ini, MAX_PATH, g_ini_path);
    slash = strrchr(g_ach_ini, '\\');
    strcpy_s(slash + 1, MAX_PATH - (slash + 1 - g_ach_ini), "rlonline_achievements.ini");
    g_offline = GetPrivateProfileIntA("uplay", "ubisoft_connect", UBI_CONNECT_DEFAULT, g_ini_path) ? 0 : 1;
#ifndef RL_PUBLISH
    /* development build on the AIO exe: its uplay_r1_loader.dll is the crack's, not Ubisoft Connect, so every Uplay
       call is answered here whatever ubisoft_connect says (an enhanced.ini left from a Steam setup has 1) */
    if (strcmp(g_build_name, "aio") == 0) g_offline = 1;
#endif
    g_ach_steam = GetPrivateProfileIntA("uplay", "steam_achievements", 1, g_ini_path) ? 1 : 0;
    GetPrivateProfileStringA("uplay", "name", "", v, sizeof v, g_ini_path);
    if (v[0]) { strncpy_s(g_offline_name, sizeof g_offline_name, v, 31); g_name_source = "enhanced.ini"; }
}

/* newest Documents\Rayman Legends\<name>\RaymanSave_0; skips the AIO crack's "3DM" folder unless running the AIO exe */
static void newest_save_folder(char *out, size_t outsz)
{
    char docs[MAX_PATH], pat[MAX_PATH], save[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    FILETIME best = { 0, 0 };
    out[0] = 0;
    if (!GetEnvironmentVariableA("USERPROFILE", docs, MAX_PATH)) return;
    {   /* real Documents folder (may be moved): SHGetFolderPath without linking shell32 */
        typedef HRESULT (WINAPI *GetFolderFn)(HWND, int, HANDLE, DWORD, LPSTR);
        HMODULE sh = LoadLibraryA("shell32.dll");
        GetFolderFn fn = sh ? (GetFolderFn)GetProcAddress(sh, "SHGetFolderPathA") : NULL;
        if (!fn || fn(NULL, 5 /* CSIDL_PERSONAL */, NULL, 0, docs) != S_OK) strcat_s(docs, MAX_PATH, "\\Documents");
    }
    sprintf_s(pat, MAX_PATH, "%s\\Rayman Legends\\*", docs);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        if (strcmp(g_build_name, "aio") != 0 && strcmp(fd.cFileName, "3DM") == 0) continue;
        if (strlen(fd.cFileName) > 31) continue;
        sprintf_s(save, MAX_PATH, "%s\\Rayman Legends\\%s\\RaymanSave_0", docs, fd.cFileName);
        if (!GetFileAttributesExA(save, GetFileExInfoStandard, &a)) continue;
        if (CompareFileTime(&a.ftLastWriteTime, &best) > 0) { best = a.ftLastWriteTime; strcpy_s(out, outsz, fd.cFileName); }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static GetNameFn g_real_get_username;       /* defined here so offline_name() can ask the AIO loader */
#ifndef RL_PUBLISH
/* Development build on the AIO exe: the save folder is named after the server profile the last login reached
   (.rl-server\dev_profile_name.txt, written by overlay.cpp), so the AIO exe plays the same save as the Steam exe
   (Documents\Rayman Legends\<name>) instead of the crack's "3DM". enhanced.ini [uplay] name= still wins. */
static int dev_profile_name(char *out, size_t outsz)
{
    char path[MAX_PATH], v[64] = ""; DWORD n = GetEnvironmentVariableA("USERPROFILE", path, MAX_PATH); FILE *f = NULL;
    size_t i;
    out[0] = 0;
    if (!n || n > MAX_PATH - 40) return 0;
    strcat_s(path, MAX_PATH, "\\.rl-server\\dev_profile_name.txt");
    if (fopen_s(&f, path, "r") || !f) return 0;
    if (!fgets(v, sizeof v, f)) v[0] = 0;
    fclose(f);
    v[strcspn(v, "\r\n")] = 0;
    if (!v[0] || strlen(v) > 31) return 0;
    for (i = 0; v[i]; i++)
        if (!isalnum((unsigned char)v[i]) && v[i] != '_' && v[i] != '-' && v[i] != ' ') return 0;
    strcpy_s(out, outsz, v);
    return 1;
}
#endif
static void offline_name(char *out, size_t outsz)
{
    if (!g_offline_name[0]) {
        char buf[260] = "";
#ifndef RL_PUBLISH
        if (strcmp(g_build_name, "aio") == 0 && dev_profile_name(buf, sizeof buf)) {
            strcpy_s(g_offline_name, sizeof g_offline_name, buf); g_name_source = "development: server profile (same save as Steam)";
        }
        buf[0] = 0;
#endif
        if (!g_offline_name[0] && strcmp(g_build_name, "aio") == 0 && g_real_get_username) {   /* AIO loader answers without Uplay */
            g_real_get_username(buf); buf[31] = 0;
            if (buf[0]) { strcpy_s(g_offline_name, sizeof g_offline_name, buf); g_name_source = "AIO loader"; }
        }
        if (!g_offline_name[0]) {
            newest_save_folder(buf, sizeof buf);
            if (buf[0]) { strcpy_s(g_offline_name, sizeof g_offline_name, buf); g_name_source = "newest save folder"; }
        }
        if (!g_offline_name[0]) { strcpy_s(g_offline_name, sizeof g_offline_name, "Rayman"); g_name_source = "default"; }
        { char l[160]; sprintf_s(l, sizeof l, "uplay-offline: user name from %s (%u chars)", g_name_source,
                                 (unsigned)strlen(g_offline_name)); flog(l); }
    }
    strncpy_s(out, outsz, g_offline_name, _TRUNCATE);
}

/* ---- simple calls ---- */
static int __cdecl hk_off_Startup(unsigned game_id, unsigned version, const char *lang)
{
    char l[160];
    sprintf_s(l, sizeof l, "uplay-offline: UPLAY_Startup(%u, %u, %s) -> 0 (ok), Ubisoft Connect not started",
              game_id, version, lang ? lang : "-");
    flog(l);
    return 0;                       /* 0 = success: the game goes on to read the user name (0x406cfd) */
}
static int __cdecl hk_off_GetPassword(char *out)
{
    /* copied to 0xe46228 (31 characters) and sent in the game's login request: the server logs this player in by the key */
    char key[32];
    if (!out) return 1;
    if (rl_player_key(key, sizeof key)) {
        strcpy_s(out, 32, key); SecureZeroMemory(key, sizeof key);
        flog("uplay-offline: UPLAY_USER_GetPassword -> player key (automatic login)");
    } else strcpy_s(out, 32, "offline");      /* no key: never the real password */
    return 1;
}
static int __cdecl hk_off_IsConnected(void) { return 1; }      /* signed-in Uplay; 0 flags the menus as offline */
static int __cdecl hk_off_FriendsInit(unsigned flags) { (void)flags; return 1; }
static int __cdecl hk_off_Quit(void) { flog("uplay-offline: UPLAY_Quit"); return 1; }

/* ---- achievements ---- */
#define ACH_MAX 64
#define STEAM_ACH_COUNT 42
static CRITICAL_SECTION g_ach_cs;
static unsigned char g_earned[ACH_MAX + 1];      /* local record (rlonline_achievements.ini) */
static unsigned char g_steam_has[ACH_MAX + 1];   /* earned on Steam */
static unsigned char g_steam_todo[ACH_MAX + 1];  /* to unlock on Steam */
static int g_ach_loaded;
enum { STEAM_WAIT = 0, STEAM_READY = 1, STEAM_NONE = 2 };
static volatile LONG g_steam_state = STEAM_WAIT;

typedef struct { unsigned id; const char *name; const char *desc; unsigned char earned; unsigned char pad[3]; } UplayAch;
typedef struct { unsigned count; UplayAch **items; } UplayAchList;
static UplayAch g_ach_items[ACH_MAX];
static UplayAch *g_ach_ptrs[ACH_MAX];
static UplayAchList g_ach_list;
static void *g_list_ov;            /* the game's overlapped block for the pending GetAchievements */
static UplayAchList **g_list_out;
static volatile LONG g_list_done;
static DWORD g_list_t0;

static void ach_load(void)        /* g_ach_cs held */
{
    char name[64], v[400], *p, *ctx = NULL;
    if (g_ach_loaded) return;
    g_ach_loaded = 1;
    offline_name(name, sizeof name);
    GetPrivateProfileStringA("earned", name, "", v, sizeof v, g_ach_ini);
    for (p = strtok_s(v, ",", &ctx); p; p = strtok_s(NULL, ",", &ctx)) {
        int n = atoi(p);
        if (n >= 1 && n <= ACH_MAX) g_earned[n] = 1;
    }
}

static void ach_save(void)        /* g_ach_cs held */
{
    char name[64], v[400] = "", num[8];
    int n;
    offline_name(name, sizeof name);
    for (n = 1; n <= ACH_MAX; n++)
        if (g_earned[n]) { sprintf_s(num, sizeof num, v[0] ? ",%d" : "%d", n); strcat_s(v, sizeof v, num); }
    WritePrivateProfileStringA("earned", name, v, g_ach_ini);
}

static int __cdecl hk_off_Earn(unsigned id, void *ov)
{
    char l[160];
    (void)ov;                                   /* completes at once (hk_HasOverlappedOperationCompleted) */
    EnterCriticalSection(&g_ach_cs);
    ach_load();
    if (id >= 1 && id <= ACH_MAX) {
        int fresh = !g_earned[id];
        g_earned[id] = 1;
        if (fresh) ach_save();
        if (g_ach_steam && id <= STEAM_ACH_COUNT && !g_steam_has[id]) g_steam_todo[id] = 1;
    }
    LeaveCriticalSection(&g_ach_cs);
    sprintf_s(l, sizeof l, "achievements: game earned reward %u%s", id,
              id > STEAM_ACH_COUNT ? " (Uplay-only, no Steam achievement)" : g_ach_steam ? " -> Steam queued" : "");
    flog(l);
    return 1;
}

static int __cdecl hk_off_GetAchievements(unsigned filter, const char *account, UplayAchList **out, void *ov)
{
    char l[128];
    (void)account;
    g_list_ov = ov; g_list_out = out; g_list_t0 = GetTickCount();
    InterlockedExchange(&g_list_done, 0);
    if (out) *out = NULL;
    sprintf_s(l, sizeof l, "achievements: game asked for its earned list (filter %u)", filter); flog(l);
    return 1;                                   /* started; finished in ach_list_poll() */
}

/* the list is handed over once Steam has answered (or is not there / 15 s passed), like Uplay's async reply */
static int ach_list_poll(void)
{
    unsigned n = 0;
    int i;
    char l[128];
    if (g_list_done) return 1;
    if (g_steam_state == STEAM_WAIT && GetTickCount() - g_list_t0 < 15000) return 0;
    EnterCriticalSection(&g_ach_cs);
    ach_load();
    for (i = 1; i <= ACH_MAX; i++)
        if (g_earned[i] || g_steam_has[i]) {
            g_ach_items[n].id = i; g_ach_items[n].name = ""; g_ach_items[n].desc = ""; g_ach_items[n].earned = 1;
            g_ach_ptrs[n] = &g_ach_items[n]; n++;
        }
    g_ach_list.count = n; g_ach_list.items = g_ach_ptrs;
    if (g_list_out) *g_list_out = &g_ach_list;
    LeaveCriticalSection(&g_ach_cs);
    InterlockedExchange(&g_list_done, 1);
    sprintf_s(l, sizeof l, "achievements: told the game %u rewards are already earned (Steam %s)", n,
              g_steam_state == STEAM_READY ? "read" : "not available");
    flog(l);
    return 1;
}

static int __cdecl hk_off_Release(void *p) { (void)p; return 1; }   /* our list is static */

static int off_has_completed(void *ov) { return (ov && ov == g_list_ov) ? ach_list_poll() : 1; }

/* ---- Steam side: the game's steam_api.dll, ISteamUserStats v011 (thiscall -> __fastcall with a dummy edx) ---- */
typedef void *(__cdecl *SteamUserStatsFn)(void);
typedef void (__cdecl *RunCallbacksFn)(void);
typedef unsigned char (__fastcall *StatsNoArgFn)(void *self, void *edx);
typedef unsigned char (__fastcall *StatsNameFn)(void *self, void *edx, const char *name);
typedef unsigned char (__fastcall *StatsGetAchFn)(void *self, void *edx, const char *name, unsigned char *got);
enum { VT_REQUEST_CURRENT_STATS = 0, VT_GET_ACHIEVEMENT = 6, VT_SET_ACHIEVEMENT = 7, VT_STORE_STATS = 10 };

static int steam_call_get(void *st, const char *name, unsigned char *got)
{
    int ok = 0;
    __try { ok = ((StatsGetAchFn)(*(void ***)st)[VT_GET_ACHIEVEMENT])(st, NULL, name, got) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = -1; }
    return ok;
}
static int steam_call_name(void *st, int slot, const char *name)
{
    int ok = 0;
    __try { ok = ((StatsNameFn)(*(void ***)st)[slot])(st, NULL, name) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = -1; }
    return ok;
}
static int steam_call_noarg(void *st, int slot)
{
    int ok = 0;
    __try { ok = ((StatsNoArgFn)(*(void ***)st)[slot])(st, NULL) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = -1; }
    return ok;
}

static DWORD WINAPI steam_ach_thread(LPVOID unused)
{
    HMODULE sa = NULL;
    SteamUserStatsFn get_stats = NULL;
    RunCallbacksFn run = NULL;
    void *st = NULL;
    DWORD t0 = GetTickCount();
    char l[200], name[40];
    int i, requested = 0;
    (void)unused;
    /* this thread starts while the exe's imports are still loading: give steam_api.dll a moment to appear */
    while (g_ach_steam && !(sa = GetModuleHandleA("steam_api.dll")) && GetTickCount() - t0 < 10000) Sleep(100);
    if (sa) {
        get_stats = (SteamUserStatsFn)GetProcAddress(sa, "SteamUserStats");
        run = (RunCallbacksFn)GetProcAddress(sa, "SteamAPI_RunCallbacks");
    }
    t0 = GetTickCount();
    if (!g_ach_steam || !get_stats || !run) {
        InterlockedExchange(&g_steam_state, STEAM_NONE);
        flog(g_ach_steam ? "achievements: Steam not available (no steam_api.dll in this exe) - local record only"
                         : "achievements: Steam unlocks off in enhanced.ini - local record only");
        return 0;
    }
    for (;;) {                                         /* SteamUserStats() is NULL until the game's SteamAPI_Init */
        __try { st = get_stats(); } __except (EXCEPTION_EXECUTE_HANDLER) { st = NULL; }
        if (st) break;
        if (GetTickCount() - t0 > 120000) {
            InterlockedExchange(&g_steam_state, STEAM_NONE);
            flog("achievements: Steam stats interface never appeared (game not started by Steam?) - local record only");
            return 0;
        }
        Sleep(250);
    }
    t0 = GetTickCount();
    for (;;) {                                         /* wait for this user's stats */
        unsigned char got = 0;
        int r;
        if (!requested) { requested = 1; if (steam_call_noarg(st, VT_REQUEST_CURRENT_STATS) < 0) goto broken; }
        __try { run(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        r = steam_call_get(st, "RaymanLegends_Ach_1", &got);
        if (r < 0) goto broken;
        if (r > 0) break;
        if (GetTickCount() - t0 > 30000) {
            InterlockedExchange(&g_steam_state, STEAM_NONE);
            flog("achievements: Steam did not send this user's stats within 30 s - local record only");
            return 0;
        }
        Sleep(200);
    }
    {   /* layout check: slot 6 must accept a real achievement name and refuse a made-up one */
        unsigned char got = 0;
        if (steam_call_get(st, "RaymanLegends_Ach_0_not_real", &got) != 0) goto broken;
    }
    {
        int have = 0;
        EnterCriticalSection(&g_ach_cs);
        for (i = 1; i <= STEAM_ACH_COUNT; i++) {
            unsigned char got = 0;
            sprintf_s(name, sizeof name, "RaymanLegends_Ach_%d", i);
            if (steam_call_get(st, name, &got) > 0 && got) { g_steam_has[i] = 1; g_steam_todo[i] = 0; have++; }
        }
        LeaveCriticalSection(&g_ach_cs);
        InterlockedExchange(&g_steam_state, STEAM_READY);
        sprintf_s(l, sizeof l, "achievements: Steam ready, %d of %d achievements already unlocked", have, STEAM_ACH_COUNT);
        flog(l);
    }
    for (;;) {                                         /* unlock what the game earns */
        int todo[ACH_MAX + 1], nt = 0, stored;
        EnterCriticalSection(&g_ach_cs);
        for (i = 1; i <= STEAM_ACH_COUNT; i++) if (g_steam_todo[i]) { todo[nt++] = i; g_steam_todo[i] = 0; }
        LeaveCriticalSection(&g_ach_cs);
        for (i = 0; i < nt; i++) {
            int r;
            sprintf_s(name, sizeof name, "RaymanLegends_Ach_%d", todo[i]);
            r = steam_call_name(st, VT_SET_ACHIEVEMENT, name);
            if (r < 0) goto broken;
            if (r > 0) { EnterCriticalSection(&g_ach_cs); g_steam_has[todo[i]] = 1; LeaveCriticalSection(&g_ach_cs); }
            sprintf_s(l, sizeof l, "achievements: Steam SetAchievement(%s) %s", name, r > 0 ? "ok" : "refused");
            flog(l);
        }
        if (nt) {
            stored = steam_call_noarg(st, VT_STORE_STATS);
            if (stored < 0) goto broken;
            flog(stored ? "achievements: Steam StoreStats ok" : "achievements: Steam StoreStats refused");
        }
        __try { run(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        Sleep(250);
    }
broken:
    InterlockedExchange(&g_steam_state, STEAM_NONE);
    flog("achievements: Steam stats interface did not behave as expected - Steam unlocks stopped, local record only");
    return 0;
}

/* ---- Uplay install check (0x406b90, before UPLAY_Startup) ----
 * The game opens HKLM\Software\Microsoft\Windows\CurrentVersion\Uninstall\uplay. If that fails it shows a message box,
 * opens www.uplay.com and quits. It only tests the returned handle for non-NULL (0x406bc4) and never reads or closes
 * it. With Ubisoft Connect running the key always exists, so in offline mode a missing key is answered with
 * an open read-only HKLM\SOFTWARE handle. */
typedef LONG (WINAPI *RegOpenKeyExWFn)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
static RegOpenKeyExWFn g_real_RegOpenKeyExW;
static LONG WINAPI hk_off_RegOpenKeyExW(HKEY root, LPCWSTR sub, DWORD opt, REGSAM sam, PHKEY out)
{
    LONG r = g_real_RegOpenKeyExW(root, sub, opt, sam, out);
    if (r != ERROR_SUCCESS && root == HKEY_LOCAL_MACHINE && sub &&
        _wcsicmp(sub, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\uplay") == 0) {
        r = g_real_RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_READ, out);
        flog("uplay-offline: Uplay is not installed - answered the game's install check as installed");
    }
    return r;
}

/* replace one import of the exe (by DLL and function name); returns 1 if done */
static int iat_replace(BYTE *base, const char *dll, const char *func, void *fn, void **real)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);
    if (!dir->VirtualAddress) return 0;
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_stricmp((char *)(base + imp->Name), dll) != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            DWORD old;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, func) != 0) continue;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) return 0;
            if (real) *real = (void *)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)fn;
            VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
            return 1;
        }
    }
    return 0;
}

static void offline_start(void)
{
    InitializeCriticalSection(&g_ach_cs);
    CloseHandle(CreateThread(NULL, 0, steam_ach_thread, NULL, 0, NULL));
}
