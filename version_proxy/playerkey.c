/* Player key: the secret a PC logs in with after Steam / Discord linking (included by version_proxy.c).
 *
 * "RLK-" + 26 base32 characters of HMAC-SHA-256(32 random bytes, "pc-user:" + "steam:<SteamID64>" on the Steam exe, else the
 * lowercase save name); the random bytes are made once per Windows user and PC and kept in %USERPROFILE%\.rl-server\player.key
 * (until 2026-12-22: %LOCALAPPDATA%\RLOnline\player.key, moved once), encrypted for this Windows user (DPAPI).
 * The save name is the game's user name = its save folder (Documents\Rayman Legends\<name>; with Ubisoft Connect the Ubisoft
 * name), so people sharing one Windows account but playing their own save each get their own key and profile. 30 characters:
 * the game keeps 31 of a password. Nobody can work the key out from anything public (the random bytes never leave the PC).
 * No save name yet (new game not started): no key until there is one. The first time on a PC the player links Steam or Discord
 * (overlay, server auth.py) and the server binds the key to that profile; later starts log in with the key alone.
 * (Until 2026-12-22 the key came from the Ubisoft account id. That id is not secret, so anybody who knew it could work out the
 * key: dropped. A RLOnline\account.bin left from then, the remembered account id, is deleted.)
 * The game sends the key as the Uplay password in its own login request (hk_off_GetPassword); the overlay sends it too.
 * Never write the key to a log.
 *
 * Publishing build (/DRL_PUBLISH): a real copy is still required. The genuine Uplay loader (valid Ubisoft signature) must be in
 * use, with ubisoft_connect=1, and it must give a Ubisoft account (UPLAY_USER_GetAccountId, or Connect's log). Without that
 * there is no key and no login to the server. The account only opens the gate: it is not used for the key or sent anywhere.
 * Since 2026-12-22 only Steam copies are supported (other versions: TODO.md): the game must also be the Steam exe, with
 * Valve's own steam_api.dll, on a signed-in Steam account that owns Rayman Legends (overlay.cpp rl_licensed_steam_id).
 * The own build (server development on the AIO copy) has neither gate. */
#include <wincrypt.h>
#include <bcrypt.h>
#include <tlhelp32.h>

static int g_offline;                  /* uplay_offline.c: 0 = the game uses the real Ubisoft Connect */
void rl_save_name(char *out, size_t outsz);   /* version_proxy.c: the game's user name = save folder name */
static BYTE g_pk_secret[32];
static int g_pk_ok;
static INIT_ONCE g_pk_once = INIT_ONCE_STATIC_INIT;

static int pk_read(const wchar_t *path)      /* 1 = loaded, 0 = no file, -1 = file not usable */
{
    BYTE buf[1024]; DWORD n = 0; int r = -1;
    DATA_BLOB in, out = { 0, NULL };
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? 0 : -2;
    if (!ReadFile(f, buf, sizeof buf, &n, NULL)) n = 0;
    CloseHandle(f);
    in.cbData = n; in.pbData = buf;
    if (n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (out.cbData == sizeof g_pk_secret) { memcpy(g_pk_secret, out.pbData, sizeof g_pk_secret); r = 1; }
        SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    }
    return r;
}

/* ---- C:\\Users\\<user>\\.rl-server: the server folder and this PC's key, everything in one place (2026-12-22) ----
   Until then: the server in %LOCALAPPDATA%\\_rl-server and the key in %LOCALAPPDATA%\\RLOnline. Both are moved here once.
   The old server folder is moved whole, or entry by entry if .rl-server already exists; it is first renamed to
   _rl-server.moving, which fails while a server still runs from it: then it is used one more time (rl_home_old_busy). */
static INIT_ONCE g_home_once = INIT_ONCE_STATIC_INIT;
static wchar_t g_home[MAX_PATH], g_home_old[MAX_PATH];
static int g_home_busy;

static BOOL CALLBACK home_init(PINIT_ONCE once, PVOID arg, PVOID *ctx)
{
    wchar_t up[MAX_PATH], la[MAX_PATH], tmp[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    DWORD n;
    (void)once; (void)arg; (void)ctx;
    n = GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
    if (!n || n > MAX_PATH - 40) { flog("no USERPROFILE folder"); return TRUE; }
    swprintf_s(g_home, MAX_PATH, L"%s\\.rl-server", up);
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
    if (n && n < MAX_PATH - 40) {
        DWORD oa;
        swprintf_s(g_home_old, MAX_PATH, L"%s\\_rl-server", la);
        oa = GetFileAttributesW(g_home_old);
        if (oa != INVALID_FILE_ATTRIBUTES && (oa & FILE_ATTRIBUTE_DIRECTORY)) {
            if (GetFileAttributesW(g_home) == INVALID_FILE_ATTRIBUTES) {
                if (MoveFileExW(g_home_old, g_home, 0)) flog("server folder moved from %LOCALAPPDATA%\\_rl-server to %USERPROFILE%\\.rl-server");
                else { g_home_busy = 1; flog("old server folder in use: moved at the next start"); }
            } else {
                swprintf_s(tmp, MAX_PATH, L"%s.moving", g_home_old);
                if (!MoveFileExW(g_home_old, tmp, 0)) { g_home_busy = 1; flog("old server folder in use: moved at the next start"); }
                else {
                    WIN32_FIND_DATAW fd; HANDLE h; wchar_t pat[MAX_PATH]; int left = 0;
                    swprintf_s(pat, MAX_PATH, L"%s\\*", tmp);
                    h = FindFirstFileW(pat, &fd);
                    if (h != INVALID_HANDLE_VALUE) {
                        do {
                            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                            swprintf_s(from, MAX_PATH, L"%s\\%s", tmp, fd.cFileName);
                            swprintf_s(to, MAX_PATH, L"%s\\%s", g_home, fd.cFileName);
                            if (!MoveFileExW(from, to, 0)) left++;              /* already there: the new one stays */
                        } while (FindNextFileW(h, &fd));
                        FindClose(h);
                    }
                    if (!left) RemoveDirectoryW(tmp);
                    flog(left ? "server folder moved into %USERPROFILE%\\.rl-server; names already there kept in _rl-server.moving"
                              : "server folder moved into %USERPROFILE%\\.rl-server");
                }
            }
        }
    }
    CreateDirectoryW(g_home, NULL);
    return TRUE;
}
/* %USERPROFILE%\\.rl-server, or NULL without USERPROFILE */
static const wchar_t *rl_home_dir(void)
{
    InitOnceExecuteOnce(&g_home_once, home_init, NULL, NULL);
    return g_home[0] ? g_home : NULL;
}
/* the old %LOCALAPPDATA%\\_rl-server if it couldn't be moved yet (a server still running from it), else NULL */
static const wchar_t *rl_home_old_busy(void)
{
    rl_home_dir();
    return g_home_busy ? g_home_old : NULL;
}

static BOOL CALLBACK pk_init(PINIT_ONCE once, PVOID arg, PVOID *ctx)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH], bad[MAX_PATH], la[MAX_PATH];
    DATA_BLOB in, out = { 0, NULL };
    HANDLE f; DWORD w = 0, n; int r;
    const wchar_t *home = rl_home_dir();
    (void)once; (void)arg; (void)ctx;
    if (!home) { flog("player key: no user folder"); return TRUE; }
    wcscpy_s(dir, MAX_PATH, home);
    swprintf_s(path, MAX_PATH, L"%s\\player.key", dir);
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);     /* until 2026-12-22: %LOCALAPPDATA%\\RLOnline\\player.key */
    if (n && n < MAX_PATH - 40 && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        wchar_t old[MAX_PATH], olddir[MAX_PATH];
        swprintf_s(olddir, MAX_PATH, L"%s\\RLOnline", la);
        swprintf_s(old, MAX_PATH, L"%s\\player.key", olddir);
        if (MoveFileExW(old, path, MOVEFILE_COPY_ALLOWED)) {
            flog("player key: moved into the .rl-server folder");
            swprintf_s(old, MAX_PATH, L"%s\\player.key.old", olddir); DeleteFileW(old);
            RemoveDirectoryW(olddir);                                      /* only if empty now */
        }
    }
    r = pk_read(path);
    if (r == 1) { g_pk_ok = 1; flog("player key: loaded"); return TRUE; }
    if (r == -2) { flog("player key: file can't be opened, no automatic login this time"); return TRUE; }   /* keep the file */
    if (r == -1) {                            /* made by another Windows user / damaged: keep it aside, make a new one */
        swprintf_s(bad, MAX_PATH, L"%s\\player.key.old", dir);
        MoveFileExW(path, bad, MOVEFILE_REPLACE_EXISTING);
        flog("player key: old file not readable (kept as player.key.old), making a new one");
    }
    if (BCryptGenRandom(NULL, g_pk_secret, sizeof g_pk_secret, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) { flog("player key: no random data"); return TRUE; }
    in.cbData = sizeof g_pk_secret; in.pbData = g_pk_secret;
    if (CryptProtectData(&in, L"RLOnline player key", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            if (WriteFile(f, out.pbData, out.cbData, &w, NULL) && w == out.cbData) g_pk_ok = 1;
            CloseHandle(f);
            if (!g_pk_ok) DeleteFileW(path);
        } else if (GetLastError() == ERROR_FILE_EXISTS) g_pk_ok = pk_read(path) == 1;    /* a second game made it just now */
        LocalFree(out.pbData);
    }
    flog(g_pk_ok ? "player key: made a new one" : "player key: could not be saved, no automatic login");
    return TRUE;
}

#ifdef RL_PUBLISH
static int is_guid(const char *t)                       /* 8-4-4-4-12 hex digits */
{
    int i;
    for (i = 0; i < 36; i++)
        if ((i == 8 || i == 13 || i == 18 || i == 23) ? t[i] != '-' : !isxdigit((unsigned char)t[i])) return 0;
    return 1;
}
static void put_guid(char *out, const char *t) { int i; for (i = 0; i < 36; i++) out[i] = (char)tolower((unsigned char)t[i]); out[36] = 0; }

/* account of the last sign-in to Ubisoft Connect, from its log */
static int pk_signed_in(char *out)
{
    char dir[MAX_PATH] = "", path[MAX_PATH]; DWORD sz = MAX_PATH - 40, got = 0; LARGE_INTEGER len, pos; HANDLE f; char *buf, *q; int ok = 0;
    if (!GetEnvironmentVariableA("RLONLINE_TEST_CONNECT", dir, MAX_PATH - 40)) {
        HKEY k;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Ubisoft\\Launcher", 0, KEY_READ | KEY_WOW64_32KEY, &k) != 0) return 0;
        if (RegQueryValueExA(k, "InstallDir", NULL, NULL, (BYTE *)dir, &sz) != 0) dir[0] = 0;
        RegCloseKey(k);
    }
    if (!dir[0]) return 0;
    sprintf_s(path, MAX_PATH, "%s\\logs\\launcher_log.txt", dir);
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (GetFileSizeEx(f, &len) && (buf = (char *)HeapAlloc(GetProcessHeap(), 0, (16 << 20) + 1)) != NULL) {
        pos.QuadPart = len.QuadPart > (16 << 20) ? len.QuadPart - (16 << 20) : 0;        /* the last 16 MB */
        if (SetFilePointerEx(f, pos, NULL, FILE_BEGIN) && ReadFile(f, buf, 16 << 20, &got, NULL)) {
            DWORD i;
            for (i = 0; i < got; i++) if (!buf[i]) buf[i] = ' ';
            buf[got] = 0;
            for (q = buf; (q = strstr(q, "AccountStartup")) != NULL; q++) {
                char *e = strchr(q, '\n'), *u = strstr(q, "User: ");
                if (u && (!e || u < e) && strlen(u) >= 42 && is_guid(u + 6)) { put_guid(out, u + 6); ok = 1; }
            }
        }
        HeapFree(GetProcessHeap(), 0, buf);
    }
    CloseHandle(f);
    return ok;
}

#endif

#ifdef RL_PUBLISH
#include <wintrust.h>
#include <softpub.h>
#pragma comment(lib, "wintrust.lib")
/* is this file signed by Ubisoft, signature valid? (cracked loaders are changed files: no or a broken signature) */
/* 1 if path carries a valid Authenticode signature whose signer's organization starts with org */
int rl_signed_by(const wchar_t *path, const char *org)
{
    GUID act = WINTRUST_ACTION_GENERIC_VERIFY_V2; WINTRUST_FILE_INFO fi = { sizeof fi }; WINTRUST_DATA wd = { sizeof wd };
    int ok = 0;
    fi.pcwszFilePath = path;
    wd.dwUIChoice = WTD_UI_NONE; wd.fdwRevocationChecks = WTD_REVOKE_NONE; wd.dwUnionChoice = WTD_CHOICE_FILE; wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY; wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    if (WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &wd) == 0) {
        CRYPT_PROVIDER_DATA *pd = WTHelperProvDataFromStateData(wd.hWVTStateData);
        CRYPT_PROVIDER_SGNR *sg = pd ? WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0) : NULL;
        CRYPT_PROVIDER_CERT *ct = sg ? WTHelperGetProvCertFromChain(sg, 0) : NULL;
        char signer[128] = "";
        if (ct) CertGetNameStringA(ct->pCert, CERT_NAME_ATTR_TYPE, 0, (void *)szOID_ORGANIZATION_NAME, signer, sizeof signer);
        ok = _strnicmp(signer, org, strlen(org)) == 0;
    }
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &wd);
    return ok;
}
static int signed_by_ubisoft(const wchar_t *path) { return rl_signed_by(path, "Ubisoft"); }

static void pk_account(char *out)                       /* out: 64 bytes; "" = no real Ubisoft account: no login */
{
    typedef int (__cdecl *GetIdFn)(char *);
    HMODULE l = GetModuleHandleW(L"uplay_r1_loader.dll"); wchar_t path[MAX_PATH]; char id[1024] = ""; GetIdFn fn; DWORD n;
    out[0] = 0;
    if (g_offline) { flog("player key: Uplay is emulated (ubisoft_connect=0): no Ubisoft account, no login to the server"); return; }
    n = l ? GetModuleFileNameW(l, path, MAX_PATH) : 0;
    if (!n || n >= MAX_PATH || !signed_by_ubisoft(path)) {
        flog("player key: uplay_r1_loader.dll is not Ubisoft's own file: no Ubisoft account, no login to the server"); return;
    }
    fn = (GetIdFn)GetProcAddress(l, "UPLAY_USER_GetAccountId");
    __try { if (fn) fn(id); } __except (EXCEPTION_EXECUTE_HANDLER) { id[0] = 0; }
    id[sizeof id - 1] = 0;
    if (strlen(id) == 36 && is_guid(id)) { put_guid(out, id); flog("player key: for the Ubisoft account signed in to Ubisoft Connect"); }
    else if (pk_signed_in(out)) flog("player key: for the Ubisoft account signed in to Ubisoft Connect (from its log)");
    else flog("player key: Ubisoft Connect gave no account: no login to the server");
    SecureZeroMemory(id, sizeof id);
}
#endif
static char g_pk_account[64];
static BOOL CALLBACK pk_account_init(PINIT_ONCE once, PVOID arg, PVOID *ctx)
{
    (void)once; (void)arg; (void)ctx;
#ifdef RL_PUBLISH
    pk_account(g_pk_account);
#endif
    {   /* the remembered Ubisoft account id of the old key scheme: not needed any more */
        char p[MAX_PATH]; DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", p, MAX_PATH);
        if (n && n < MAX_PATH - 40) { strcat_s(p, MAX_PATH, "\\RLOnline\\account.bin"); if (DeleteFileA(p)) flog("player key: removed the remembered Ubisoft account id (old key)");
                                    *strrchr(p, '\\') = 0; RemoveDirectoryA(p); }   /* the old RLOnline folder, if empty now */
    }
    return TRUE;
}

/* Publishing build: the Ubisoft account as the server's name tag, hex SHA-256("RLOnline ubisoft:" + account id); the server
   keeps it keyed with its own secret (accounts._ubi_tag). out: 65 bytes. Returns 0 (and "") without a real account or in
   the own build. Used only to keep one Ubisoft account on one profile and its name: never as a login. */
int rl_ubisoft_tag(char *out)
{
    out[0] = 0;
#ifdef RL_PUBLISH
    {
        static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
        static const char salt[] = "RLOnline ubisoft:";
        BYTE d[32]; DWORD i; int ok;
        InitOnceExecuteOnce(&once, pk_account_init, NULL, NULL);
        if (!g_pk_account[0]) return 0;
        {
            BCRYPT_HASH_HANDLE h = NULL;
            ok = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &h, NULL, 0, NULL, 0, 0) == 0 &&
                 BCryptHashData(h, (PUCHAR)salt, sizeof salt - 1, 0) == 0 &&
                 BCryptHashData(h, (PUCHAR)g_pk_account, 36, 0) == 0 && BCryptFinishHash(h, d, 32, 0) == 0;
            if (h) BCryptDestroyHash(h);
        }
        if (!ok) return 0;
        for (i = 0; i < 32; i++) sprintf_s(out + 2 * i, 3, "%02x", d[i]);
        SecureZeroMemory(d, sizeof d);
        return 1;
    }
#else
    return 0;
#endif
}

#ifndef RL_PUBLISH
/* Own build only (development): off the Steam exe (AIO copy), log in as the Steam account last signed in on this PC, so
   the key is the one the Steam exe makes and the server logs in to that Steam-linked profile, without starting Steam.
   The SteamID64 comes from Steam's own config\loginusers.vdf (the account marked "MostRecent" "1", else the one with the
   newest "timestamp", i.e. the last Steam login); it stays in this
   process (only inside the key's HMAC) and is never logged. enhanced.ini [dev] steam_profile=0 turns it off.
   out: 18 bytes. Returns 1 and the id, or 0. */
/* Steam session cache (.rl-server\steam_session.dat, DPAPI: readable only by this Windows user). The publishing build
   writes it when the game runs from Steam on an account that owns the game; the development build logs in as that
   account off Steam without guessing from Steam's login list. */
static int steam_session_load(char *out)
{
    const wchar_t *home = rl_home_dir(); wchar_t path[MAX_PATH]; BYTE buf[512]; DWORD n = 0; HANDLE f;
    DATA_BLOB in, o = { 0, NULL }; int ok = 0;
    out[0] = 0;
    if (!home) return 0;
    swprintf_s(path, MAX_PATH, L"%s\\steam_session.dat", home);
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(f, buf, sizeof buf, &n, NULL)) n = 0;
    CloseHandle(f);
    in.pbData = buf; in.cbData = n;
    if (n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o)) {
        if (o.cbData == 17 && !memcmp(o.pbData, "7656119", 7)) { memcpy(out, o.pbData, 17); out[17] = 0; ok = 1; }
        SecureZeroMemory(o.pbData, o.cbData); LocalFree(o.pbData);
    }
    return ok;
}
#endif
#ifndef RL_PUBLISH
/* development DLL off Steam: the cached Steam login (only the saved session of a real Steam run, never a guess) */
int rl_dev_steam_session(char *out18) { return steam_session_load(out18); }
#endif
void rl_steam_session_save(unsigned long long id)
{
    const wchar_t *home = rl_home_dir(); wchar_t path[MAX_PATH]; char s[24]; DATA_BLOB in, o = { 0, NULL };
    static volatile LONG done;
    if (!home || !id || InterlockedExchange(&done, 1)) return;
    sprintf_s(s, sizeof s, "%llu", id);
    in.pbData = (BYTE *)s; in.cbData = (DWORD)strlen(s);
    if (CryptProtectData(&in, L"RLOnline Steam session", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o)) {
        HANDLE f; DWORD w = 0;
        swprintf_s(path, MAX_PATH, L"%s\\steam_session.dat", home);
        f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) { WriteFile(f, o.pbData, o.cbData, &w, NULL); CloseHandle(f); }
        LocalFree(o.pbData);
        flog(w ? "Steam session: saved for the development build (.rl-server\\steam_session.dat)" : "Steam session: could not save");
    }
    SecureZeroMemory(s, sizeof s);
}
#ifndef RL_PUBLISH
static int dev_steam_id(char *out)
{
    char ini[MAX_PATH], path[MAX_PATH], line[512], cur[18] = "";
    char *sl; DWORD n = sizeof path; FILE *f = NULL; int found = 0;
    unsigned long long best = 0;
    out[0] = 0;
    strcpy_s(ini, MAX_PATH, g_logpath);
    if (ini[0] && (sl = strrchr(ini, '\\')) != NULL) {
        strcpy_s(sl + 1, MAX_PATH - (sl + 1 - ini), "enhanced.ini");
        if (!GetPrivateProfileIntA("dev", "steam_profile", 1, ini)) return 0;
    }
    if (steam_session_load(out)) {                       /* the account a real Steam run checked as owning the game */
        static volatile LONG said;
        if (!InterlockedExchange(&said, 1)) flog("player key: development build: Steam account from the saved Steam session");
        return 3;
    }
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", RRF_RT_REG_SZ, NULL, path, &n) != ERROR_SUCCESS) return 0;
    strcat_s(path, sizeof path, "/config/loginusers.vdf");
    if (fopen_s(&f, path, "r") || !f) return 0;
    while (fgets(line, sizeof line, f)) {
        char *q = strchr(line, '"'), *e;
        if (!q || !(e = strchr(q + 1, '"'))) continue;
        if (e - q - 1 == 17 && !strncmp(q + 1, "7656119", 7)) { memcpy(cur, q + 1, 17); cur[17] = 0; continue; }
        if (cur[0] && !_strnicmp(q + 1, "MostRecent\"", 11)) {
            char *v = strchr(e + 1, '"');
            if (v && v[1] == '1') { strcpy_s(out, 18, cur); found = 2; break; }
        }
        if (cur[0] && !_strnicmp(q + 1, "timestamp\"", 10)) {
            char *v = strchr(e + 1, '"');
            unsigned long long t = 0; if (v) for (v++; *v >= '0' && *v <= '9'; v++) t = t * 10 + (unsigned)(*v - '0');
            if (t > best) { best = t; strcpy_s(out, 18, cur); found = 1; }
        }
    }
    SecureZeroMemory(cur, sizeof cur);
    fclose(f);
    return found;
}
#endif

/* Development build logging in as the Steam account off Steam: the server keeps the profile's name (logins say so). */
const char *rl_build_name(void);              /* server_boot.c */
int rl_dev_keep_name(void)
{
#ifndef RL_PUBLISH
    static int v = -1;
    if (v < 0) { char sid[18]; v = strcmp(rl_build_name(), "steam") != 0 && dev_steam_id(sid); SecureZeroMemory(sid, sizeof sid); }
    return v;
#else
    return 0;
#endif
}

/* out: at least 31 bytes. Returns 1 and the key, or 0 and "". (Publishing build: the account gate is checked once per start.) */
unsigned long long rl_steam_account(void);   /* overlay.cpp: the Steam account the game runs on, or 0 */
#ifdef RL_PUBLISH
unsigned long long rl_licensed_steam_id(void);   /* overlay.cpp: that account if it owns the game (Valve's steam_api.dll), or 0 */
#endif
const char *rl_build_name(void);              /* server_boot.c */

int rl_player_key(char *out, size_t outsz)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static const char b32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE h = NULL;
    BYTE d[32]; int i, ok = 0;
    out[0] = 0;
    if (outsz < 31) return 0;
    InitOnceExecuteOnce(&once, pk_account_init, NULL, NULL);
#ifdef RL_PUBLISH
    if (!g_pk_account[0]) return 0;                     /* no real copy with a Ubisoft account: no login */
#endif
    InitOnceExecuteOnce(&g_pk_once, pk_init, NULL, NULL);
    if (!g_pk_ok) return 0;
    {
        char who[128] = "pc-user:"; size_t w = strlen(who);
        if (strcmp(rl_build_name(), "steam") == 0) {
            /* Steam exe: one key per Steam account on this PC, so each logs in to its own profile by itself */
            static volatile LONG waited;
            unsigned long long sid = rl_steam_account();
            if (!sid && !InterlockedExchange(&waited, 1))       /* the game starts Steam early; wait once, 10 s at most */
                for (i = 0; i < 40 && !(sid = rl_steam_account()); i++) Sleep(250);
            if (!sid) return 0;                                 /* Steam not signed in: no automatic login */
#ifdef RL_PUBLISH
            if (rl_licensed_steam_id() != sid) return 0;        /* not Valve's steam_api.dll, or the account doesn't own the game */
#endif
            sprintf_s(who + w, sizeof who - w, "steam:%llu", sid);
        } else {
#ifdef RL_PUBLISH
            return 0;                                           /* only Steam copies are supported for now */
#else
            char sid[18];
            if (dev_steam_id(sid)) {                            /* development: the Steam account's own key */
                static volatile LONG said;
                if (!InterlockedExchange(&said, 1)) flog("player key: own build off Steam: using the Steam account last signed in on this PC ([dev] steam_profile)");
                sprintf_s(who + w, sizeof who - w, "steam:%s", sid);
                SecureZeroMemory(sid, sizeof sid);
                goto make;
            }
#endif
            rl_save_name(who + w, sizeof who - w);
            if (!who[w]) return 0;                          /* no save profile yet: the overlay tries again later */
            for (i = (int)w; who[i]; i++) who[i] = (char)tolower((unsigned char)who[i]);
        }
#ifndef RL_PUBLISH
    make:
#endif
        ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) == 0 &&
             BCryptCreateHash(alg, &h, NULL, 0, g_pk_secret, sizeof g_pk_secret, 0) == 0 &&
             BCryptHashData(h, (BYTE *)who, (ULONG)strlen(who), 0) == 0 && BCryptFinishHash(h, d, sizeof d, 0) == 0;
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return 0;
    memcpy(out, "RLK-", 4);
    for (i = 0; i < 26; i++) {
        int bit = i * 5, v = ((d[bit / 8] << 8) | d[bit / 8 + 1]) >> (11 - bit % 8);
        out[4 + i] = b32[v & 31];
    }
    out[30] = 0;
    SecureZeroMemory(d, sizeof d);
    return 1;
}
