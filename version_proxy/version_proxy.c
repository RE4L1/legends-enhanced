/* version.dll proxy for Rayman Legends (Steam, v1.3.140380, 32-bit).
 *
 * Forwards every export to the real system version.dll and, on load, applies the
 * in-memory patches that used to be made to "Rayman Legends.exe" on disk:
 *   - login URL  https://signupservice.ubi.com/...LogInAndGet  ->  http://127.0.0.1/<build>/...LogInAndGet
 *   - the game's HTTP connections to the server (login, online config, ghosts) go to TCP port 69, not 80:
 *     port 80 is often taken by other programs (connect() hook below, so OnlineConfigHost.txt stays as it is)
 *     <build> = steam / aio / unknown, from the SHA-256 of the exe file, so the local server can pick
 *     normal or test settings for this exe.
 *
 * Each patch first checks the original bytes, so an unknown exe version is left untouched.
 * A short report is written to version_proxy.log next to the exe.
 * Remove version.dll from the game folder to undo everything.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

/* ---------- forwarding to the real version.dll ---------- */
static const char *g_names[] = {
    "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA", "GetFileVersionInfoExW",
    "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA", "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW",
    "GetFileVersionInfoW", "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
    "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW",
};
static FARPROC g_real[17];
static HMODULE g_sys;

static FARPROC __cdecl resolve(int i)
{
    if (!g_real[i]) {
        if (!g_sys) {
            wchar_t path[MAX_PATH];
            UINT n = GetSystemDirectoryW(path, MAX_PATH);      /* WOW64: redirected to SysWOW64 */
            if (n == 0 || n > MAX_PATH - 20) ExitProcess(0xDEAD0001);
            wcscat_s(path, MAX_PATH, L"\\version.dll");
            g_sys = LoadLibraryW(path);
            if (!g_sys) ExitProcess(0xDEAD0002);
        }
        g_real[i] = GetProcAddress(g_sys, g_names[i]);
        if (!g_real[i]) ExitProcess(0xDEAD0003);
    }
    return g_real[i];
}

#define STUB(n, i) __declspec(naked) void n(void) { __asm { push i } __asm { call resolve } \
                                                    __asm { add esp, 4 } __asm { jmp eax } }
STUB(P_GetFileVersionInfoA, 0)      STUB(P_GetFileVersionInfoByHandle, 1) STUB(P_GetFileVersionInfoExA, 2)
STUB(P_GetFileVersionInfoExW, 3)    STUB(P_GetFileVersionInfoSizeA, 4)    STUB(P_GetFileVersionInfoSizeExA, 5)
STUB(P_GetFileVersionInfoSizeExW, 6) STUB(P_GetFileVersionInfoSizeW, 7)   STUB(P_GetFileVersionInfoW, 8)
STUB(P_VerFindFileA, 9)             STUB(P_VerFindFileW, 10)              STUB(P_VerInstallFileA, 11)
STUB(P_VerInstallFileW, 12)         STUB(P_VerLanguageNameA, 13)          STUB(P_VerLanguageNameW, 14)
STUB(P_VerQueryValueA, 15)          STUB(P_VerQueryValueW, 16)

/* ---------- patches ---------- */
typedef struct {
    const char *name;
    DWORD rva;                 /* hint for the Steam build; the bytes are searched for if not found there */
    const char *orig;          /* bytes that must be present (including the NUL) */
    const char *repl;          /* replacement, NUL-padded to the original length */
} Patch;

static const Patch g_patches[] = {
    { "login URL -> local server", 0x936748,
      "https://signupservice.ubi.com/PublicSignupService.svc/REST/LogInAndGet",
      NULL /* built at load time: http://127.0.0.1/<build>/PublicSignupService.svc/REST/LogInAndGet */ },
};

/* Find `pat` (len bytes) inside the exe's mapped sections; works across builds (Steam, Uplay/AIO). */
static BYTE *find_in_image(BYTE *base, const char *pat, size_t len)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    WORD i;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        BYTE *p = base + sec->VirtualAddress, *end = p + sec->Misc.VirtualSize;
        if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;      /* strings live in data sections */
        for (; p + len <= end; p++)
            if (*p == (BYTE)pat[0] && memcmp(p, pat, len) == 0) return p;
    }
    return NULL;
}

static void log_line(FILE *f, const char *s) { if (f) { fputs(s, f); fputc('\n', f); } }

/* Known builds of Rayman Legends.exe (v1.3.140380). */
static const struct { const char *name, *sha256; } g_builds[] = {
    { "steam", "06e22bc46cde3af82ce0715018d63be8aa19b349a9125fce4f3c8cd149d1a9a2" },
    { "aio",   "c321765187a4143f6d923e40b162a3c55f279b215f41514360f7a84a8bd2afa5" },
};

/* SHA-256 of the running exe's file as lowercase hex (65 bytes incl. NUL); returns 0 on failure. */
static int exe_sha256(char *hex)
{
    WCHAR path[MAX_PATH];
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE h = NULL;
    BYTE digest[32], *chunk = NULL; DWORD got, i; int ok = 0;
    HANDLE file;
    if (!GetModuleFileNameW(NULL, path, MAX_PATH)) return 0;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    chunk = (BYTE *)HeapAlloc(GetProcessHeap(), 0, 1 << 20);
    if (chunk && BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0) {
        ok = 1;
        while (ReadFile(file, chunk, 1 << 20, &got, NULL) && got)
            if (BCryptHashData(h, chunk, got, 0) != 0) { ok = 0; break; }
        if (ok && BCryptFinishHash(h, digest, 32, 0) == 0)
            for (i = 0; i < 32; i++) sprintf_s(hex + 2 * i, 3, "%02x", digest[i]);
        else ok = 0;
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (chunk) HeapFree(GetProcessHeap(), 0, chunk);
    CloseHandle(file);
    return ok;
}

/* ---------- code patches (found by byte pattern in executable sections; '?' bytes = wildcard) ---------- */
typedef struct {
    const char *name;
    const char *pat;           /* hex pattern, "??" = any byte */
    int off;                   /* offset of the change inside the match */
    const char *orig, *repl;   /* hex bytes expected at off / written at off */
} CodePatch;

static const CodePatch g_code_patches[] = {
    /* Window proc WM_ACTIVATEAPP(wParam=0): mov [app+0x314],ebx sets the "inactive" flag that stops the game
       update (checked at 0xc4e58c AIO) and the next je skips the pause-menu call 0x4173a0. Keep running instead. */
    /* pause-menu jump first: the other patch overwrites the start of the shared pattern */
    { "no pause menu when the window loses focus",
      "89 99 14 03 00 00 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 ?? 25", 19, "74", "EB" },
    { "keep running when the window loses focus",
      "89 99 14 03 00 00 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 ?? 25", 0,  "89 99 14 03 00 00", "90 90 90 90 90 90" },
    /* Challenge gravestones (GetLeaderboard 2nd list): the show step hides a gravestone whose name tag overlaps a
       later one, but it compares the tags' boxes in their own local space (always about -1..0.6, never moved to the
       gravestone's position), so every one "overlaps" and only the last is ever shown. Skip that jne; the server
       spaces gravestones out instead. AIO 0xaecfb3 / Steam 0xaed6d3. */
    { "show every challenge gravestone",
      "D9 05 ?? ?? ?? ?? D9 1C 24 52 E8 ?? ?? ?? ?? 85 C0 0F 85 CB 00 00 00 8B 4D F0", 17,
      "0F 85 CB 00 00 00", "90 90 90 90 90 90" },
};

static int parse_hex(const char *s, BYTE *out, BYTE *mask, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') { out[n] = 0; if (mask) mask[n] = 0; }
        else { unsigned v; sscanf_s(s, "%2x", &v); out[n] = (BYTE)v; if (mask) mask[n] = 1; }
        n++; s += 2;
    }
    return n;
}

static BYTE *find_code(BYTE *base, const BYTE *pat, const BYTE *mask, int len, int *count)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    BYTE *hit = NULL; WORD i; int k;
    *count = 0;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        BYTE *p = base + sec->VirtualAddress, *end = p + sec->Misc.VirtualSize;
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        for (; p + len <= end; p++) {
            if (*p != pat[0]) continue;
            for (k = 1; k < len; k++) if (mask[k] && p[k] != pat[k]) break;
            if (k == len) { if (!hit) hit = p; (*count)++; }
        }
    }
    return hit;
}

/* The two focus patches can be switched while the game runs (Options tab, [game] keep_running_unfocused, default 1). */
static char g_logpath[MAX_PATH];       /* defined below (tentative) */
static BYTE *g_focus_at[2]; static BYTE g_focus_orig[2][16], g_focus_repl[2][16]; static int g_focus_len[2];
static int g_focus_on;
int rl_focus_keep_running(int on)            /* 1 = keep running / no pause menu when unfocused, 0 = stock; returns sites */
{
    int i, n = 0; DWORD old;
    for (i = 0; i < 2; i++) {
        BYTE *at = g_focus_at[i]; int len = g_focus_len[i];
        if (!at || !VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) continue;
        memcpy(at, on ? g_focus_repl[i] : g_focus_orig[i], len);
        VirtualProtect(at, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, len);
        n++;
    }
    g_focus_on = on;
    return n;
}
int rl_focus_state(void) { return g_focus_on; }

static void apply_code_patches(BYTE *base, FILE *f)
{
    char buf[256]; size_t i; int keep = 1;
    {   /* enhanced.ini [game] keep_running_unfocused (default 1, the behaviour since 2026-12) */
        char ini[MAX_PATH]; char *sl;
        strcpy_s(ini, MAX_PATH, g_logpath);
        if (ini[0] && (sl = strrchr(ini, '\\')) != NULL) {
            strcpy_s(sl + 1, MAX_PATH - (sl + 1 - ini), "enhanced.ini");
            keep = GetPrivateProfileIntA("game", "keep_running_unfocused", 1, ini) != 0;
        }
    }
    for (i = 0; i < sizeof g_code_patches / sizeof g_code_patches[0]; i++) {
        const CodePatch *c = &g_code_patches[i];
        BYTE pat[64], mask[64], orig[16], repl[16], *at; int plen, olen, rlen, count; DWORD old;
        plen = parse_hex(c->pat, pat, mask, 64);
        olen = parse_hex(c->orig, orig, NULL, 16);
        rlen = parse_hex(c->repl, repl, NULL, 16);
        at = find_code(base, pat, mask, plen, &count);
        if (!at || count != 1 || olen != rlen) {
            sprintf_s(buf, sizeof buf, "SKIP %s: pattern matched %d times", c->name, count); log_line(f, buf); continue;
        }
        at += c->off;
        if (memcmp(at, orig, olen) != 0) { sprintf_s(buf, sizeof buf, "SKIP %s: unexpected bytes", c->name); log_line(f, buf); continue; }
        if (i < 2) {                                         /* focus patches: remembered so they can be switched */
            g_focus_at[i] = at; g_focus_len[i] = rlen;
            memcpy(g_focus_orig[i], orig, olen); memcpy(g_focus_repl[i], repl, rlen);
            if (!keep) { sprintf_s(buf, sizeof buf, "OFF  %s (Options: off)", c->name); log_line(f, buf); continue; }
        }
        if (!VirtualProtect(at, rlen, PAGE_EXECUTE_READWRITE, &old)) {
            sprintf_s(buf, sizeof buf, "FAIL %s: VirtualProtect error %lu", c->name, GetLastError()); log_line(f, buf); continue;
        }
        memcpy(at, repl, rlen);
        VirtualProtect(at, rlen, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, rlen);
        sprintf_s(buf, sizeof buf, "OK   %s (rva %#lx)", c->name, (unsigned long)(at - base)); log_line(f, buf);
    }
    g_focus_on = keep;
}

/* ---------- friends: the game's Uplay friend calls answered by the local server ----------
 * The exe imports UPLAY_FRIENDS_Init / GetFriendList / RequestFriendship from uplay_r1_loader.dll.
 * GetFriendList(filter, list) fills list = {u32 count; Friend **friends}; the game only reads Friend+0 (char *id)
 * and sends the ids to the server (UbiAccountManagement.LookupPrincipalIds). We return the logged-in profile's
 * friends as "rlo:<name>" ids from GET /api/friendids. RequestFriendship(id, overlapped) -> POST /api/friend/add;
 * our overlapped operations complete at once (HasOverlappedOperationCompleted / GetOverlappedOperationResult). */
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

static char g_logpath[MAX_PATH];
static void flog(const char *s)
{
    FILE *f = NULL;
    if (g_logpath[0] && fopen_s(&f, g_logpath, "a") == 0 && f) { fputs(s, f); fputc('\n', f); fclose(f); }
}

/* small synchronous HTTP call to the local server's control API; returns bytes read into out (0-terminated) */
/* Server address: enhanced.ini [server] host= (default 127.0.0.1 = this PC). Another PC's address joins a shared
   server (its logger.py needs server.json {"lan": true}). Used for the game's login URL and the control API. */
char    g_server_host[64] = "127.0.0.1";
/* The server's HTTP port (login, online config, ghosts, control API). Was 80; other programs often hold 80. */
#define RL_HTTP_PORT 69
const unsigned short g_http_port = RL_HTTP_PORT;    /* for overlay.cpp */
wchar_t g_server_hostw[64] = L"127.0.0.1";

static int api_call(const wchar_t *method, const wchar_t *path, const char *body, char *out, int outsz)
{
    HINTERNET ses = NULL, con = NULL, req = NULL;
    DWORD n = 0, got = 0;
    int total = 0;
    out[0] = 0;
    ses = WinHttpOpen(L"RLOnline-version.dll", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    if (!ses) return -1;
    WinHttpSetTimeouts(ses, 1000, 1000, 2000, 2000);
    con = WinHttpConnect(ses, g_server_hostw, RL_HTTP_PORT, 0);
    if (con) req = WinHttpOpenRequest(con, method, path, NULL, NULL, NULL, 0);
    if (req && WinHttpSendRequest(req, L"X-RLOnline: 1\r\nContent-Type: application/json\r\n", (DWORD)-1L,
                                  (LPVOID)body, body ? (DWORD)strlen(body) : 0, body ? (DWORD)strlen(body) : 0, 0)
            && WinHttpReceiveResponse(req, NULL)) {
        while (WinHttpQueryDataAvailable(req, &n) && n && total < outsz - 1) {
            if (n > (DWORD)(outsz - 1 - total)) n = outsz - 1 - total;
            if (!WinHttpReadData(req, out + total, n, &got) || !got) break;
            total += got;
        }
        out[total] = 0;
    } else total = -1;
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return total;
}

typedef struct { const char *id; const char *name; int relation; int pad[13]; } UplayFriend;   /* only id is read */
typedef struct { unsigned count; UplayFriend **friends; } UplayFriendList;

#define MAX_FRIENDS 64
static char g_friend_ids[MAX_FRIENDS][64];
static UplayFriend g_friends[MAX_FRIENDS];
static UplayFriend *g_friend_ptrs[MAX_FRIENDS];
static void *g_our_ops[16];

/* live friend list: the game re-reads its friends when Uplay sends event 0x2710 (friend list updated):
   UPLAY_GetNextEvent loop 0x406b40 -> 0x4cf810 sets the online manager's refresh flag (+0x1f8 = 1).
   A thread polls GET /api/friendids; when it differs from what GetFriendList last gave the game, we queue that event. */
#define UPLAY_EVENT_FRIEND_LIST_UPDATED 0x2710
static char g_served_ids[8192];          /* /api/friendids reply last given to the game ("" = game hasn't asked yet) */
static char g_notified_ids[8192];        /* reply we last raised the event for */
static volatile LONG g_friend_event;
static CRITICAL_SECTION g_ids_cs;

static int __cdecl hk_GetFriendList(unsigned filter, UplayFriendList *list)
{
    static char resp[8192];
    char buf[160], *p;
    unsigned n = 0;
    if (!list) return 0;
    if (api_call(L"GET", L"/api/friendids", NULL, resp, sizeof resp) > 0) {
        EnterCriticalSection(&g_ids_cs);
        strcpy_s(g_served_ids, sizeof g_served_ids, resp);
        strcpy_s(g_notified_ids, sizeof g_notified_ids, resp);
        LeaveCriticalSection(&g_ids_cs);
    }
    if (resp[0])
        for (p = strstr(resp, "\"rlo:"); p && n < MAX_FRIENDS; p = strstr(p, "\"rlo:")) {
            char *q = strchr(++p, '"');
            size_t len = q ? (size_t)(q - p) : 0;
            if (!q || len >= sizeof g_friend_ids[0]) break;
            memcpy(g_friend_ids[n], p, len); g_friend_ids[n][len] = 0;
            memset(&g_friends[n], 0, sizeof g_friends[n]);
            g_friends[n].id = g_friends[n].name = g_friend_ids[n];
            g_friend_ptrs[n] = &g_friends[n];
            n++; p = q + 1;
        }
    list->count = n;
    list->friends = g_friend_ptrs;
    sprintf_s(buf, sizeof buf, "friends: GetFriendList(filter %u) -> %u friends from the server", filter, n); flog(buf);
    return 1;
}

static int __cdecl hk_RequestFriendship(const char *who, void *overlapped)
{
    char body[160], resp[512], buf[400], clean[64];
    int i, j = 0;
    for (i = 0; who && who[i] && j < 63; i++)      /* names / ids only: letters, digits, _ - : . */
        if (isalnum((unsigned char)who[i]) || strchr("_-:.", who[i])) clean[j++] = who[i];
    clean[j] = 0;
    sprintf_s(body, sizeof body, "{\"name\": \"%s\"}", clean);
    api_call(L"POST", L"/api/friend/add", body, resp, sizeof resp);
    for (i = 0; i < 16; i++) if (!g_our_ops[i]) { g_our_ops[i] = overlapped; break; }
    sprintf_s(buf, sizeof buf, "friends: RequestFriendship(\"%s\") -> %s", clean, resp); flog(buf);
    return 1;
}

/* the game's own player name (results card, OLS method 2) comes from UPLAY_USER_GetUsername: answer with the profile
   logged in on the server, so it follows a profile switch; falls back to the real Uplay name when nobody is logged in */
static char g_profile_name[64];
static void refresh_profile_name(void)
{
    char resp[512], *p, *q;
    if (api_call(L"GET", L"/api/status", NULL, resp, sizeof resp) <= 0) return;
    p = strstr(resp, "\"user\": \"");
    if (!p) { EnterCriticalSection(&g_ids_cs); g_profile_name[0] = 0; LeaveCriticalSection(&g_ids_cs); return; }
    p += 9; q = strchr(p, '"');
    if (!q || q - p >= (int)sizeof g_profile_name) return;
    EnterCriticalSection(&g_ids_cs);
    memcpy(g_profile_name, p, q - p); g_profile_name[q - p] = 0;
    LeaveCriticalSection(&g_ids_cs);
}

#include <intrin.h>
#pragma intrinsic(_ReturnAddress)
typedef int (__cdecl *GetNameFn)(char *);
static char g_seen_save_name[64];    /* first real user name the game itself read (startup login / save path) */
#include "playerkey.c"               /* rl_player_key(): the unique id for the automatic login */
#include "uplay_offline.c"           /* Uplay offline mode + achievements; defines g_real_get_username */

/* the account name the game uses (save folder, login): from Uplay, or chosen here in offline mode */
static int uplay_name(char *out)
{
    if (g_offline) { if (out) offline_name(out, 32); return 1; }
    return g_real_get_username ? g_real_get_username(out) : 0;
}
/* Only the display getter (0xc4e040, both exes) gets the profile name. The save path builder (0xd1ae60) also calls
   GetUsername and names the save folder Documents\\Rayman Legends\\<name>, so every other caller keeps the real name.
   The getter is recognised by the bytes after its call: add esp,4 / lea ecx,[ebp-0x104] / push ecx / mov ecx,esi. */
static const BYTE g_name_getter_sig[12] = { 0x83, 0xC4, 0x04, 0x8D, 0x8D, 0xFC, 0xFE, 0xFF, 0xFF, 0x51, 0x8B, 0xCE };
static int __cdecl hk_GetUsername(char *out)
{
    static char last[64];
    char name[64];
    const BYTE *ret = (const BYTE *)_ReturnAddress();
    if (IsBadReadPtr(ret, sizeof g_name_getter_sig) || memcmp(ret, g_name_getter_sig, sizeof g_name_getter_sig) != 0) {
        int r = uplay_name(out);                                        /* save folder, login: account name */
        if (out && out[0] && !g_seen_save_name[0]) {                  /* trace the game's own read: the save name */
            char buf[128];
            strncpy_s(g_seen_save_name, sizeof g_seen_save_name, out, _TRUNCATE);
            sprintf_s(buf, sizeof buf, "friends: game read its save/user name '%s'", g_seen_save_name); flog(buf);
        }
        return r;
    }
    if (!g_profile_name[0]) refresh_profile_name();
    EnterCriticalSection(&g_ids_cs);
    strcpy_s(name, sizeof name, g_profile_name);
    LeaveCriticalSection(&g_ids_cs);
    if (!name[0] || !out) return uplay_name(out);
    strcpy_s(out, sizeof name, name);
    if (strcmp(last, name) != 0) {
        char buf[128];
        strcpy_s(last, sizeof last, name);
        sprintf_s(buf, sizeof buf, "friends: game asked for its user name -> profile %s", name); flog(buf);
    }
    return 1;
}

/* for overlay.cpp: the real Uplay user name = the game's save folder name (Documents\\Rayman Legends\\<name>) */
void rl_save_name(char *out, size_t outsz)
{
    char buf[260] = "";
    out[0] = 0;
    if (g_seen_save_name[0]) { strncpy_s(out, outsz, g_seen_save_name, _TRUNCATE); return; }
    uplay_name(buf); buf[sizeof buf - 1] = 0;                 /* the game ignores the return value too */
    if (buf[0]) strncpy_s(out, outsz, buf, _TRUNCATE);
}

static DWORD WINAPI friend_watch(LPVOID unused)
{
    static char now[8192];
    char buf[96];
    (void)unused;
    for (;;) {
        Sleep(3000);
        refresh_profile_name();
        if (api_call(L"GET", L"/api/friendids", NULL, now, sizeof now) <= 0 || !strstr(now, "\"ok\": true")) continue;
        EnterCriticalSection(&g_ids_cs);
        if (g_served_ids[0] && strcmp(now, g_notified_ids) != 0) {
            strcpy_s(g_notified_ids, sizeof g_notified_ids, now);
            InterlockedExchange(&g_friend_event, 1);
            sprintf_s(buf, sizeof buf, "friends: list changed on the server -> friend-list-updated event queued");
            LeaveCriticalSection(&g_ids_cs);
            flog(buf);
            continue;
        }
        LeaveCriticalSection(&g_ids_cs);
    }
}

typedef int (__cdecl *UpdateFn)(void);
typedef int (__cdecl *NextEventFn)(unsigned *);
static UpdateFn g_real_update;
static NextEventFn g_real_next_event;

/* 0x406b40, every frame: if (UPLAY_Update()) { UPLAY_GetNextEvent(&ev); if (ev == 0x2710) refresh friends; } */
static int __cdecl hk_UPLAY_Update(void)
{
    int r = g_offline ? 0 : g_real_update ? g_real_update() : 1;
    return r || g_friend_event;
}

static int __cdecl hk_UPLAY_GetNextEvent(unsigned *ev)
{
    if (ev && InterlockedExchange(&g_friend_event, 0)) {
        ev[0] = UPLAY_EVENT_FRIEND_LIST_UPDATED; ev[1] = 0;
        flog("friends: gave the game the friend-list-updated event");
        return 1;
    }
    if (g_offline) return 0;
    return g_real_next_event ? g_real_next_event(ev) : 0;
}

static int is_our_op(void *ov, int forget)
{
    int i;
    for (i = 0; i < 16; i++)
        if (ov && g_our_ops[i] == ov) { if (forget) g_our_ops[i] = NULL; return 1; }
    return 0;
}

typedef int (__cdecl *OvFn1)(void *);
typedef int (__cdecl *OvFn2)(void *, int *);
static OvFn1 g_real_has_completed;
static OvFn2 g_real_get_result;

static int __cdecl hk_HasOverlappedOperationCompleted(void *ov)
{
    if (g_offline) { is_our_op(ov, 0); return off_has_completed(ov); }
    if (is_our_op(ov, 0)) return 1;
    return g_real_has_completed ? g_real_has_completed(ov) : 0;
}

/* result 0 = success (the game's handlers test it, e.g. 0xd1a89d for the achievement list) */
static int __cdecl hk_GetOverlappedOperationResult(void *ov, int *result)
{
    if (g_offline) { is_our_op(ov, 1); if (result) *result = 0; return 1; }
    if (is_our_op(ov, 1)) { if (result) *result = 0; return 1; }
    return g_real_get_result ? g_real_get_result(ov, result) : 0;
}

/* replace the exe's IAT entries for uplay_r1_loader.dll functions */
static void hook_uplay(BYTE *base, FILE *f)
{
    static const struct { const char *name; void *fn; void **real; } hooks[] = {
        { "UPLAY_FRIENDS_GetFriendList", (void *)hk_GetFriendList, NULL },
        { "UPLAY_FRIENDS_RequestFriendship", (void *)hk_RequestFriendship, NULL },
        { "UPLAY_HasOverlappedOperationCompleted", (void *)hk_HasOverlappedOperationCompleted, (void **)&g_real_has_completed },
        { "UPLAY_GetOverlappedOperationResult", (void *)hk_GetOverlappedOperationResult, (void **)&g_real_get_result },
        { "UPLAY_Update", (void *)hk_UPLAY_Update, (void **)&g_real_update },
        { "UPLAY_GetNextEvent", (void *)hk_UPLAY_GetNextEvent, (void **)&g_real_next_event },
        { "UPLAY_USER_GetUsername", (void *)hk_GetUsername, (void **)&g_real_get_username },
        /* offline mode only (index >= FIRST_OFFLINE): Ubisoft Connect is never asked for anything */
        { "UPLAY_Startup", (void *)hk_off_Startup, NULL },
        { "UPLAY_USER_GetPassword", (void *)hk_off_GetPassword, NULL },
        { "UPLAY_USER_IsConnected", (void *)hk_off_IsConnected, NULL },
        { "UPLAY_FRIENDS_Init", (void *)hk_off_FriendsInit, NULL },
        { "UPLAY_ACH_EarnAchievement", (void *)hk_off_Earn, NULL },
        { "UPLAY_ACH_GetAchievements", (void *)hk_off_GetAchievements, NULL },
        { "UPLAY_Release", (void *)hk_off_Release, NULL },
        { "UPLAY_Quit", (void *)hk_off_Quit, NULL },
    };
    enum { FIRST_OFFLINE = 7 };
    int total = 0, wanted = 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);
    char buf[200];
    int done = 0;
    size_t h;
    if (!dir->VirtualAddress) return;
    offline_config();
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_stricmp((char *)(base + imp->Name), "uplay_r1_loader.dll") != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            const char *nm;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            nm = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
            total++;
            for (h = 0; h < sizeof hooks / sizeof hooks[0]; h++) {
                DWORD old;
                if (strcmp(nm, hooks[h].name) != 0) continue;
                if (hooks[h].real) *hooks[h].real = (void *)iat->u1.Function;   /* the real loader's function */
#ifdef RL_PUBLISH
                /* real Ubisoft Connect: friends and name from our server, and the player key instead of the real password
                   (the account password is never asked for); everything else stays with Ubisoft Connect */
                if (!g_offline && h >= FIRST_OFFLINE && hooks[h].fn != (void *)hk_off_GetPassword) continue;
#else
                if (!g_offline) continue;        /* ubisoft_connect=1: stock Steam copy, no Uplay call is touched */
#endif
                wanted++;
                if (VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) {
                    iat->u1.Function = (ULONG_PTR)hooks[h].fn;
                    VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
                    done++;
                }
            }
        }
    }
    (void)FIRST_OFFLINE;
    if (g_offline) {
        /* every Uplay import must be answered here, or the real loader would start Ubisoft Connect */
        if (done) { InitializeCriticalSection(&g_ids_cs); CloseHandle(CreateThread(NULL, 0, friend_watch, NULL, 0, NULL)); }
        if (done && done == wanted && done == total) offline_start();
        log_line(f, iat_replace(base, "ADVAPI32.dll", "RegOpenKeyExW", (void *)hk_off_RegOpenKeyExW,
                                (void **)&g_real_RegOpenKeyExW)
                    ? "OK   uplay: Uplay install check answered as installed if Uplay is missing"
                    : "SKIP uplay: Uplay install check import not found");
        sprintf_s(buf, sizeof buf, "%s uplay: ubisoft_connect=0, %d of %d Uplay imports answered here (Ubisoft Connect"
                  " not used; friends from the server; achievements -> %s)", done == total && total ? "OK  " : "FAIL",
                  done, total, g_ach_steam ? "rlonline_achievements.ini + Steam" : "rlonline_achievements.ini");
    } else
#ifdef RL_PUBLISH
    {
        if (done) { InitializeCriticalSection(&g_ids_cs); CloseHandle(CreateThread(NULL, 0, friend_watch, NULL, 0, NULL)); }
        sprintf_s(buf, sizeof buf, "%s uplay: ubisoft_connect=1, real Ubisoft Connect; %d of %d hooks for friends, name and login",
                  done && done == wanted ? "OK  " : "FAIL", done, wanted);
    }
#else
        sprintf_s(buf, sizeof buf, "OK   uplay: ubisoft_connect=1, all %d Uplay imports left to the real Ubisoft Connect"
                  " (stock Steam behaviour)", total);
#endif
    log_line(f, buf);
}

/* No controller overrides in the game (2026-12-26, the user's request): the game reads pads on its own, as stock.
   The overlay still reads pads for itself; the development DLL adds a ViGEmBus pad (vigem_pad.c). The DS4 bridge
   (ds4_bridge.c's XInput / pad list overrides) stays in the source, not built. */

#include "netpad.c"   /* LAN co-op virtual pads (uses the DS4 HID reader from ds4_bridge.c) */
#ifndef RL_PUBLISH
#include "vigem_pad.c"   /* development DLL: DualShock 4 -> ViGEmBus virtual Xbox 360 pad */
#endif
void overlay_install(BYTE *base, HMODULE self, const char *logpath, char *report, size_t reportsz);   /* overlay.cpp */
/* ---------- game HTTP -> server port RL_HTTP_PORT ----------
   The game speaks HTTP over its own sockets (ws2_32 connect, ordinal 4). Its server URLs carry no port, so it
   connects to port 80; connections to port 80 on this PC or on the configured server go to RL_HTTP_PORT instead. */
#include <winsock2.h>
typedef int (WINAPI *ConnectFn)(SOCKET, const struct sockaddr *, int);
static ConnectFn g_real_connect;
static ULONG g_server_ip;        /* g_server_host as an IPv4 address (network order), 0 if not a plain address */
static int WINAPI hk_connect(SOCKET s, const struct sockaddr *name, int namelen)
{
    if (name && namelen >= (int)sizeof(struct sockaddr_in) && name->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)name;
        ULONG ip = in->sin_addr.s_addr;
        if (in->sin_port == htons(80) && ((ntohl(ip) >> 24) == 127 || (g_server_ip && ip == g_server_ip))) {
            struct sockaddr_in to = *in;
            to.sin_port = htons(RL_HTTP_PORT);
            return g_real_connect(s, (const struct sockaddr *)&to, sizeof to);
        }
    }
    return g_real_connect(s, name, namelen);
}
static void http_port_install(BYTE *base, FILE *f)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    int hooked = 0, a, b, c, d; char buf[160], tail; DWORD old;
    if (sscanf_s(g_server_host, "%d.%d.%d.%d%c", &a, &b, &c, &d, &tail, 1) == 4 &&
        a >= 0 && b >= 0 && c >= 0 && d >= 0 && a < 256 && b < 256 && c < 256 && d < 256)
        g_server_ip = htonl(((ULONG)a << 24) | ((ULONG)b << 16) | ((ULONG)c << 8) | (ULONG)d);
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_stricmp((char *)(base + imp->Name), "ws2_32.dll") != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            int is_connect = IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)
                ? IMAGE_ORDINAL(names->u1.Ordinal) == 4
                : !strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, "connect");
            if (is_connect && !hooked && VirtualProtect(&iat->u1.Function, 4, PAGE_READWRITE, &old)) {
                g_real_connect = (ConnectFn)iat->u1.Function;
                iat->u1.Function = (ULONG_PTR)hk_connect;
                VirtualProtect(&iat->u1.Function, 4, old, &old);
                hooked = 1;
            }
        }
    }
    if (hooked) sprintf_s(buf, sizeof buf, "OK   game HTTP port 80 -> %d (connect hook)", RL_HTTP_PORT);
    else        sprintf_s(buf, sizeof buf, "SKIP game HTTP port %d: connect import not found", RL_HTTP_PORT);
    log_line(f, buf);
}

#include "server_boot.c"   /* unpack + start the local server, Python / Merged Pack prompts, before the game starts */
#include "profile_button.c"   /* the console Profile button on My Card (Profile Button mod) */
/* PlayStation prompts: the mod pack's PlayStation 4 prompts mod, turned on and off by the overlay (settings.cpp);
   the earlier path-hash redirect (prompts.c) never took effect: the game finds those files by ids stored in other files */

static char g_login_url[128];

static void apply_one_patch(BYTE *base, const Patch *p, FILE *f)
{
    char buf[256];
    const char *repl = p->repl ? p->repl : g_login_url;
    size_t olen = strlen(p->orig) + 1, rlen = strlen(repl) + 1;
    BYTE *at = base + p->rva;
    DWORD old;
    const char *how = "at known address";
    if (rlen > olen) { sprintf_s(buf, sizeof buf, "SKIP %s: replacement too long", p->name); log_line(f, buf); return; }
    if (IsBadReadPtr(at, olen) || memcmp(at, p->orig, olen) != 0) {
        at = find_in_image(base, p->orig, olen);
        how = "found by search";
        if (!at) { sprintf_s(buf, sizeof buf, "SKIP %s: original bytes not found in the exe", p->name); log_line(f, buf); return; }
    }
    if (!VirtualProtect(at, olen, PAGE_READWRITE, &old)) {
        sprintf_s(buf, sizeof buf, "FAIL %s: VirtualProtect error %lu", p->name, GetLastError()); log_line(f, buf); return;
    }
    memset(at, 0, olen);
    memcpy(at, repl, rlen);
    VirtualProtect(at, olen, old, &old);
    sprintf_s(buf, sizeof buf, "OK   %s (%s, rva %#lx)", p->name, how, (unsigned long)(at - base));
    log_line(f, buf);
}

#ifdef RL_PUBLISH
void overlay_online_late(BYTE *base);   /* overlay.cpp */
/* Shipping build, legit Steam game and Ubisoft Connect (server_boot.c lumline_check): the online parts, before any game
   code runs (the game is held at its entry point). Not in DllMain: the signature checks must not run under the loader lock. */
void online_install_late(void)
{
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    FILE *f = NULL; size_t i;
    if (g_logpath[0]) fopen_s(&f, g_logpath, "a");
    for (i = 0; i < sizeof g_patches / sizeof g_patches[0]; i++) if (!g_patches[i].repl) apply_one_patch(base, &g_patches[i], f);
    http_port_install(base, f);
    hook_uplay(base, f);
    if (f) fclose(f);
    overlay_online_late(base);
}
#endif

static void apply_patches(HMODULE self)
{
    char logpath[MAX_PATH], buf[512];
    FILE *f = NULL;
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    size_t i;

    if (GetModuleFileNameA(self, logpath, MAX_PATH)) {
        char *slash = strrchr(logpath, '\\');
        if (slash) { strcpy_s(slash + 1, MAX_PATH - (slash + 1 - logpath), "version_proxy.log");
                     fopen_s(&f, logpath, "w"); strcpy_s(g_logpath, MAX_PATH, logpath); }
    }
    sprintf_s(buf, sizeof buf, "version_proxy: exe base %p", base); log_line(f, buf);
    {
        char hex[65] = "";
        const char *build = "unknown";
        size_t b;
        if (exe_sha256(hex))
            for (b = 0; b < sizeof g_builds / sizeof g_builds[0]; b++)
                if (strcmp(hex, g_builds[b].sha256) == 0) build = g_builds[b].name;
        strcpy_s(g_build_name, sizeof g_build_name, build);
        {
            char ini[MAX_PATH]; char *sl;
            strcpy_s(ini, MAX_PATH, g_logpath);
            if (ini[0] && (sl = strrchr(ini, '\\')) != NULL) {
                strcpy_s(sl + 1, MAX_PATH - (sl + 1 - ini), "enhanced.ini");
                GetPrivateProfileStringA("server", "host", "127.0.0.1", g_server_host, sizeof g_server_host, ini);
                if (!g_server_host[0]) strcpy_s(g_server_host, sizeof g_server_host, "127.0.0.1");
                MultiByteToWideChar(CP_ACP, 0, g_server_host, -1, g_server_hostw, 64);
            }
        }
        sprintf_s(g_login_url, sizeof g_login_url, "http://%s/%s/PublicSignupService.svc/REST/LogInAndGet", g_server_host, build);
        /* (2026-12-22: a "_dev" marker here broke the game's next step, the online config request; the overlay's
           login now tells the server to keep the name, see accounts.KEEP_NAME) */
        sprintf_s(buf, sizeof buf, "server %s%s", g_server_host,
                  strcmp(g_server_host, "127.0.0.1") ? " (shared server on another PC)" : " (this PC)"); log_line(f, buf);
        sprintf_s(buf, sizeof buf, "exe sha256 %s -> build %s", hex[0] ? hex : "(unreadable)", build); log_line(f, buf);
#ifdef RL_PUBLISH
        log_line(f, "version.dll: publishing build");
#else
        log_line(f, "version.dll: DEVELOPMENT build (testing only, not for sharing)");
#endif
    }

    for (i = 0; i < sizeof g_patches / sizeof g_patches[0]; i++) {
        if (!g_patches[i].repl) {                             /* the login URL: online */
#ifdef RL_PUBLISH
            sprintf_s(buf, sizeof buf, strcmp(g_build_name, "steam") ? "OFF  %s: Lumline needs the legit Steam game"
                                                                     : "LATER %s: after the Steam / Ubisoft signature checks", g_patches[i].name);
            log_line(f, buf); continue;
#endif
        }
        apply_one_patch(base, &g_patches[i], f);
    }
    apply_code_patches(base, f);
    profile_button_install(base, f);
#ifdef RL_PUBLISH   /* online parts: only after the signature checks, just before the game's code starts (online_install_late) */
    log_line(f, strcmp(g_build_name, "steam") ? "OFF  online: not the legit Steam game - the game's online requests and Uplay are left untouched, no Lumline"
                                              : "LATER online: port 69, Uplay and Lumline after the Steam / Ubisoft signature checks");
#else
    http_port_install(base, f);
    hook_uplay(base, f);
#endif
#ifdef RL_COOP   /* LAN / online co-op: shelved for now (see ../TODO.md); build with /DRL_COOP to bring it back */
    netpad_install(base, f);
#else
    InitializeCriticalSection(&g_ds4_lock);   /* netpad.c's code still compiles against it */
#ifndef RL_PUBLISH
    vigem_install(base, f);                    /* development DLL only: DS4 as a ViGEmBus Xbox 360 pad */
#endif
    log_line(f, "OFF  co-op: LAN / online co-op not built in (TODO.md)");
#endif
    { char rep[400] = ""; overlay_install(base, self, g_logpath, rep, sizeof rep); log_line(f, rep); }
    if (f) fclose(f);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        {   /* the settings file was rlonline.ini until 2026-12-27: renamed once, before anything reads it */
            wchar_t a[MAX_PATH], b[MAX_PATH], *sl;
            if (GetModuleFileNameW(inst, a, MAX_PATH) && (sl = wcsrchr(a, L'\\')) != NULL) {
                wcscpy_s(b, MAX_PATH, a);
                wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - a), L"rlonline.ini");
                wcscpy_s(b + (sl + 1 - a), MAX_PATH - (sl + 1 - a), L"enhanced.ini");
                if (GetFileAttributesW(b) == INVALID_FILE_ATTRIBUTES) MoveFileW(a, b);
            }
        }
        apply_patches(inst);   /* runs before the exe's entry point: static import */
        boot_install(inst);    /* the game waits for the start-up prompts and the server (server_boot.c) */
    }
    return TRUE;
}
