// confighost.cpp - the game's OnlineConfigHost.txt without a file in the game folder. Included from overlay.cpp.
//
// The game (AIO 0x572ef0, file name pointer at 0xe4c1e0) reads "OnlineConfigHost.txt" from its folder: the host
// that answers its online-config request. Without it the game asks Ubisoft's real config server, never reaches ours,
// and Challenges show "Ubisoft servers are momentarily unavailable". Players who only add version.dll have no such
// file, so when the game opens it and it isn't there, the open goes to a copy in the .rl-server folder (written here,
// content 127.0.0.1; the connect hook sends 127.x.x.x on to the right server). A real file in the game folder still
// wins, so nothing changes for installs that have one.
extern "C" const wchar_t *rl_server_dir(void);   /* server_boot.c */
typedef HANDLE (WINAPI *CreateFileAFn)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI *CreateFileWFn)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef DWORD (WINAPI *GetAttrAFn)(LPCSTR);
typedef BOOL (WINAPI *GetAttrExAFn)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
static CreateFileAFn g_ch_cfa; static CreateFileWFn g_ch_cfw; static GetAttrAFn g_ch_ga; static GetAttrExAFn g_ch_gax;
static wchar_t g_ch_path[MAX_PATH];
static char g_ch_pathA[MAX_PATH];

static bool ch_is_name(const char *n)
{
    static const char want[] = "onlineconfighost.txt";
    size_t l = n ? strlen(n) : 0, w = sizeof want - 1;
    if (l < w || _stricmp(n + l - w, want)) return false;
    return l == w || n[l - w - 1] == '\\' || n[l - w - 1] == '/';
}
static bool ch_is_nameW(const wchar_t *n)
{
    char a[MAX_PATH];
    return n && WideCharToMultiByte(CP_ACP, 0, n, -1, a, sizeof a, NULL, NULL) > 0 && ch_is_name(a);
}
/* the fallback copy: .rl-server\OnlineConfigHost.txt (else %TEMP%), written once per run */
static bool ch_fallback(void)
{
    static LONG done; static bool ok;
    if (InterlockedExchange(&done, 1)) return ok;
    const wchar_t *dir = rl_server_dir();
    wchar_t d[MAX_PATH];
    if (dir && dir[0]) wcscpy_s(d, dir); else if (!GetTempPathW(MAX_PATH, d)) return false;
    size_t l = wcslen(d);
    swprintf_s(g_ch_path, L"%s%sOnlineConfigHost.txt", d, l && d[l - 1] == L'\\' ? L"" : L"\\");
    HANDLE f = g_ch_cfw(g_ch_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { olog("config host: could not write the fallback OnlineConfigHost.txt"); return false; }
    DWORD w = 0; ok = WriteFile(f, "127.0.0.1", 9, &w, NULL) && w == 9; CloseHandle(f);
    ok = ok && WideCharToMultiByte(CP_ACP, 0, g_ch_path, -1, g_ch_pathA, sizeof g_ch_pathA, NULL, NULL) > 0;
    olog(ok ? "config host: no OnlineConfigHost.txt in the game folder -> the game reads the .rl-server copy (127.0.0.1)"
            : "config host: could not write the fallback OnlineConfigHost.txt");
    return ok;
}
static HANDLE WINAPI ch_CreateFileA(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t)
{
    HANDLE h = g_ch_cfa(n, a, s, sa, c, f, t);
    if (h == INVALID_HANDLE_VALUE && ch_is_name(n) && ch_fallback()) {
        DWORD e = GetLastError(); h = g_ch_cfa(g_ch_pathA, a, s, sa, c, f, t); if (h == INVALID_HANDLE_VALUE) SetLastError(e);
    }
    return h;
}
static HANDLE WINAPI ch_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t)
{
    HANDLE h = g_ch_cfw(n, a, s, sa, c, f, t);
    if (h == INVALID_HANDLE_VALUE && ch_is_nameW(n) && ch_fallback()) {
        DWORD e = GetLastError(); h = g_ch_cfw(g_ch_path, a, s, sa, c, f, t); if (h == INVALID_HANDLE_VALUE) SetLastError(e);
    }
    return h;
}
static DWORD WINAPI ch_GetFileAttributesA(LPCSTR n)
{
    DWORD r = g_ch_ga(n);
    if (r == INVALID_FILE_ATTRIBUTES && ch_is_name(n) && ch_fallback()) r = g_ch_ga(g_ch_pathA);
    return r;
}
static BOOL WINAPI ch_GetFileAttributesExA(LPCSTR n, GET_FILEEX_INFO_LEVELS l, LPVOID i)
{
    BOOL r = g_ch_gax(n, l, i);
    if (!r && ch_is_name(n) && ch_fallback()) r = g_ch_gax(g_ch_pathA, l, i);
    return r;
}
static void confighost_install(BYTE *base)
{
    int n = hook_import(base, "kernel32.dll", "CreateFileA", (void *)ch_CreateFileA, (void **)&g_ch_cfa);
    n += hook_import(base, "kernel32.dll", "CreateFileW", (void *)ch_CreateFileW, (void **)&g_ch_cfw);
    n += hook_import(base, "kernel32.dll", "GetFileAttributesA", (void *)ch_GetFileAttributesA, (void **)&g_ch_ga);
    n += hook_import(base, "kernel32.dll", "GetFileAttributesExA", (void *)ch_GetFileAttributesExA, (void **)&g_ch_gax);
    if (!g_ch_cfw) g_ch_cfw = CreateFileW;
    char m[96]; sprintf_s(m, "config host: %d of 4 file hooks (OnlineConfigHost.txt fallback)", n); olog(m);
}
