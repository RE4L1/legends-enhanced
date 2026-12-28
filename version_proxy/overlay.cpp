// In-game overlay of Legends Enhanced: Lumline (online), mods and options (part of version.dll).
//
// F1 opens/closes a Dear ImGui window drawn into the game's own Direct3D 9 frames (Present hook):
//   Server  - status, start (python logger.py --local in the server folder) / stop (POST /api/shutdown)
//   Profile - log in / log out / create profile
//   Friends - list, incoming requests (accept / decline), sent requests (cancel), add by name
// It talks to the local server's control API (http://127.0.0.1:69/api/..., header X-RLOnline). While the overlay is open the game gets no keyboard/mouse input. A short notice is shown when a friend request
// arrives while the overlay is closed.
//   Settings - display (borderless fullscreen, vsync) and online options (settings.cpp)
// Settings: enhanced.ini next to version.dll. The server lives in %USERPROFILE%\.rl-server (server_boot.c).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <winhttp.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <mutex>
#include <deque>
#include <functional>
#include <algorithm>
#include "imgui_internal.h"     /* focus a tab / button for the controller */
#include <thread>
#include <shellapi.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "shell32.lib")
#include "../third_party/imgui/imgui.h"

extern "C" wchar_t g_server_hostw[64];   /* version_proxy.c: enhanced.ini [server] host */
#include "../third_party/imgui/backends/imgui_impl_dx9.h"
#include "../third_party/imgui/backends/imgui_impl_win32.h"
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "imm32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#include <wincrypt.h>
#include <shlobj.h>

extern "C" void rl_save_name(char *out, size_t outsz);   /* version_proxy.c */
extern "C" int rl_player_key(char *out, size_t outsz);   /* playerkey.c */
extern "C" const char *rl_build_name(void);              /* server_boot.c: steam / aio / unknown */
extern "C" const char *rl_terms_version(void);           /* server_boot.c: the Terms version in this DLL */
extern "C" int rl_online_wanted(void);                  /* server_boot.c: not turned down in the first-start window */
extern "C" int rl_lumline_allowed(void);                /* server_boot.c: shipping build only on the legit Steam exe */
extern "C" int rl_lumline_state(void);                  /* server_boot.c: 0 legit, 1 not the legit Steam game, 2 no Ubisoft Connect */
#ifdef RL_PUBLISH
extern "C" unsigned long long rl_licensed_steam_id(void);   /* below: the owning Steam account, or 0 */
extern "C" void rl_steam_session_save(unsigned long long id);   /* playerkey.c: cache for the development build */
#endif
extern "C" unsigned long long rl_steam_account(void);    /* below: the Steam account the game runs on, or 0 */
extern "C" int rl_dev_keep_name(void);                /* playerkey.c: development login as the Steam profile */
extern "C" int rl_ubisoft_tag(char *out);                /* playerkey.c: publishing build only, else "" */
/* ', "ubi": "<tag>"' for login requests: the server keeps one Ubisoft account on one profile and takes the profile's name
   from it (accounts._set_name). Empty in the own build. */
static std::string ubi_field()
{
    char tag[65];
    return rl_ubisoft_tag(tag) ? std::string(", \"ubi\": \"") + tag + "\"" : std::string();
}
extern "C" void netpad_set(int on, int slot);            /* netpad.c */
extern "C" int overlay_is_open(void);
extern "C" int netpad_blocks_input(void);   /* netpad.c: lockstep session running */
struct OvPad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };   /* = XINPUT_GAMEPAD */
extern "C" int rl_pad_poll(OvPad *out);      /* netpad.c: this PC's pads, merged, unblocked */
extern "C" int rl_test_pad(OvPad *out);
extern "C" void rl_pad_block(int on);
extern "C" int netpad_active(void);
static bool g_focus_overlay, g_pad_busy_last_frame, g_pad_seen;
#ifdef RL_COOP
enum { TAB_ONLINE, TAB_LAN, TAB_MODS, TAB_SETTINGS, TAB_COUNT };
#else
enum { TAB_ONLINE, TAB_MODS, TAB_SETTINGS, TAB_COUNT, TAB_LAN = -2 };   /* LAN co-op shelved (TODO.md) */
#endif
static void set_open(bool open);

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static char g_ov_log[MAX_PATH];
static void olog(const char *s)
{
    FILE *f = NULL;
    if (g_ov_log[0] && fopen_s(&f, g_ov_log, "a") == 0 && f) { fprintf(f, "overlay: %s\n", s); fclose(f); }
}

extern "C" const unsigned short g_http_port;   /* version_proxy.c: 69 */

/* minimal JSON readers for the server's flat replies */
static std::string jstr(const std::string &j, const char *key)
{
    std::string k = std::string("\"") + key + "\":";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    while (p < j.size() && j[p] == ' ') p++;
    if (p >= j.size() || j[p] != '"') return "";
    std::string v;
    for (p++; p < j.size() && j[p] != '"'; p++) {
        if (j[p] == '\\' && p + 1 < j.size()) { p++; v += j[p] == 'n' ? '\n' : j[p]; }
        else v += j[p];
    }
    return v;
}
static std::string jnum(const std::string &j, const char *key)
{
    std::string k = std::string("\"") + key + "\": ";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    size_t e = p;
    while (e < j.size() && isdigit((unsigned char)j[e])) e++;
    return j.substr(p, e - p);
}
static std::vector<std::string> jarr(const std::string &j, const char *key)
{
    std::vector<std::string> v;
    std::string k = std::string("\"") + key + "\":";
    size_t p = j.find(k);
    if (p == std::string::npos) return v;
    p = j.find('[', p);
    size_t e = j.find(']', p);
    if (p == std::string::npos || e == std::string::npos) return v;
    for (size_t q = j.find('"', p); q != std::string::npos && q < e; q = j.find('"', q)) {
        size_t r = j.find('"', q + 1);
        if (r == std::string::npos || r > e) break;
        v.push_back(j.substr(q + 1, r - q - 1));
        q = r + 1;
    }
    return v;
}
static std::string jesc(const char *s)
{
    std::string o;
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') o += '\\';
        if ((unsigned char)*s >= 0x20) o += *s;
    }
    return o;
}
/* the "name" of each object in a list (Lumline: "friends":[{"name":"A","pid":1},...]) */
static std::vector<std::string> jnames(const std::string &j, const char *key)
{
    std::vector<std::string> v;
    size_t p = j.find(std::string("\"") + key + "\":");
    if (p == std::string::npos || (p = j.find('[', p)) == std::string::npos) return v;
    size_t e = j.find(']', p);
    for (size_t q = j.find('{', p); q != std::string::npos && q < e; q = j.find('{', q + 1)) {
        size_t r = j.find('}', q);
        if (r == std::string::npos || r > e) break;
        std::string n = jstr(j.substr(q, r - q + 1), "name");
        if (!n.empty()) v.push_back(n);
    }
    return v;
}

/* ---------------- Lumline, straight from the DLL (CLOUD_PLAN section 8, step 1) ----------------
   The DLL signs in with Lumline itself (the game's Steam ticket) and keeps the token, DPAPI-protected, in
   %LOCALAPPDATA%\RLOnline\lumline.bin together with the Steam account it belongs to. The overlay's account, friends,
   unlink and delete calls go to Lumline over HTTPS. The local relay only gets the token (POST /api/lumline/use) so it
   can answer the game as that player; Log out / Delete take it back (POST /api/lumline/forget). */
static std::mutex g_lum_mx;
static std::string g_lum_token, g_lum_sid;     /* guarded by g_lum_mx */
static volatile bool g_lum_handed;              /* the relay has the token */

static volatile unsigned g_ds_pid;              /* the signed-in Lumline player for the in-DLL relay (0 = ask Lumline) */
static std::string lum_http(const wchar_t *method, const std::string &path, const std::string &body,
                            const std::string &token, int *status, const std::string &extra = std::string(), DWORD tmo = 10000)
{
    std::string out; *status = 0;
    wchar_t base[256] = L"https://rl-server.lumline.workers.dev";
#ifndef RL_PUBLISH
    GetEnvironmentVariableW(L"RLONLINE_LUMLINE_URL", base, 256);    /* development: the local Worker */
#endif
    URL_COMPONENTS uc = { sizeof uc }; wchar_t host[128];
    uc.lpszHostName = host; uc.dwHostNameLength = 128; uc.dwSchemeLength = (DWORD)-1;
    if (!WinHttpCrackUrl(base, 0, 0, &uc)) return out;
    std::wstring wpath(path.begin(), path.end());
    HINTERNET ses = WinHttpOpen(L"LegendsEnhanced", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!ses) return out;
    WinHttpSetTimeouts(ses, 5000, 5000, tmo, tmo);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, method, wpath.c_str(), NULL, NULL, NULL,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    std::wstring h = L"Content-Type: application/json\r\n";
    if (!token.empty()) h += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
    h += std::wstring(extra.begin(), extra.end());
    if (req && WinHttpSendRequest(req, h.c_str(), (DWORD)-1L, (LPVOID)(body.empty() ? NULL : body.data()),
                                  (DWORD)body.size(), (DWORD)body.size(), 0) && WinHttpReceiveResponse(req, NULL)) {
        DWORD code = 0, sz = sizeof code, n = 0, got = 0;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &sz, NULL);
        *status = (int)code;
        while (WinHttpQueryDataAvailable(req, &n) && n && out.size() < 262144) {
            std::string chunk(n, '\0');
            if (!WinHttpReadData(req, &chunk[0], n, &got) || !got) break;
            out.append(chunk, 0, got);
        }
    }
    SecureZeroMemory(&h[0], h.size() * sizeof(wchar_t));
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return out;
}

static bool lum_file(wchar_t *path)
{
    wchar_t la[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
    if (!n || n > MAX_PATH - 40) return false;
    swprintf_s(path, MAX_PATH, L"%s\\RLOnline", la);
    CreateDirectoryW(path, NULL);
    swprintf_s(path, MAX_PATH, L"%s\\RLOnline\\lumline.bin", la);
    return true;
}
static std::string lum_token() { std::lock_guard<std::mutex> lk(g_lum_mx); return g_lum_token; }

/* the token kept for this Steam account (sid), or ""; development build: sid "*" = whichever account signed in last
   (the AIO exe has no Steam: it plays as the Lumline profile the Steam version signed in to on this PC) */
static std::string lum_load(const char *sid)
{
    wchar_t p[MAX_PATH]; std::string tok, kept;
    if (!lum_file(p)) return tok;
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return tok;
    BYTE buf[2048]; DWORD n = 0;
    BOOL rd = ReadFile(f, buf, sizeof buf, &n, NULL); CloseHandle(f);
    DATA_BLOB in = { n, buf }, out = { 0, NULL };
    if (rd && n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        std::string s((char *)out.pbData, out.cbData);          /* "<SteamID64>\n<token>" */
        size_t nl = s.find('\n');
#ifndef RL_PUBLISH
        bool any = !strcmp(sid, "*");
#else
        bool any = false;
#endif
        if (nl != std::string::npos && (any || s.substr(0, nl) == sid) && s.size() - nl - 1 == 64) { tok = s.substr(nl + 1); kept = s.substr(0, nl); }
        SecureZeroMemory(&s[0], s.size()); SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    }
    if (!tok.empty()) { std::lock_guard<std::mutex> lk(g_lum_mx); g_lum_token = tok; g_lum_sid = kept; }
    return tok;
}
static void lum_save(const std::string &sid, const std::string &tok)
{
    { std::lock_guard<std::mutex> lk(g_lum_mx); g_lum_token = tok; g_lum_sid = sid; }
    g_lum_handed = false; g_ds_pid = 0;
    wchar_t p[MAX_PATH]; std::string s = sid + "\n" + tok;
    DATA_BLOB in = { (DWORD)s.size(), (BYTE *)&s[0] }, out = { 0, NULL };
    if (lum_file(p) && CryptProtectData(&in, L"Lumline sign-in", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD w = 0;
        if (f != INVALID_HANDLE_VALUE) { WriteFile(f, out.pbData, out.cbData, &w, NULL); CloseHandle(f); }
        LocalFree(out.pbData);
    }
    SecureZeroMemory(&s[0], s.size());
}
/* the relay plays as this player: hand it the token (the local server may start later: refresh_now tries again) */
static bool lum_hand_to_relay() { g_lum_handed = true; return true; }   /* the relay in this DLL reads the token itself */
static void lum_forget()
{
    { std::lock_guard<std::mutex> lk(g_lum_mx); if (!g_lum_token.empty()) SecureZeroMemory(&g_lum_token[0], g_lum_token.size());
      g_lum_token.clear(); g_lum_sid.clear(); }
    g_lum_handed = false; g_ds_pid = 0;
    wchar_t p[MAX_PATH];
    if (lum_file(p)) DeleteFileW(p);
}
/* a Lumline call with this PC's token -> (status, reply); 401 = the token is gone (deleted / signed out elsewhere) */
static std::string lum_call(const wchar_t *method, const std::string &path, const std::string &body, int *status)
{
    std::string t = lum_token();
    std::string r = t.empty() ? std::string() : lum_http(method, path, body, t, status);
    if (t.empty()) *status = 0;
    else SecureZeroMemory(&t[0], t.size());
    if (*status == 401) lum_forget();
    return r;
}

struct State {
    bool server = false;               // control API answers
    std::string user;                  // logged-in profile ("" = none)
    std::vector<std::string> friends, incoming, outgoing;
    std::string message;
    std::string tos;                   // Terms / Privacy version the server asks for
    bool discord = false;              // Discord login set up on the server
    bool discord_linked = false;       // the logged-in profile has Discord as a way in too
    bool steam_linked = false;         // ... and Steam (the development DLL logs in with the cached Steam login)
    /* Lumline: shared online with other PCs (GET /api/lumline/status, cloud.py) */
    bool lum_on = false, lum_linked = false;
    std::string lum_players, lum_error;
    bool busy = false;
    /* LAN co-op room (GET /api/room) */
    bool room_open = false;
    std::string room_code, room_port, room_max;
    std::vector<std::string> room_addrs, room_players, room_slots, room_online;
    /* joined room (GET /api/room -> "guest") */
    bool joined = false;
    std::string guest_state, guest_why, guest_host, guest_slot;
    std::vector<std::string> guest_players, guest_slots, guest_online;
    /* lockstep sync session (sync_* fields of the host part / guest part) */
    struct Sync { bool running = false; std::string frame, waits, wait_ms, delay, checked, desync, desync_player, why; } room_sync, guest_sync;
};
static std::mutex g_mx;
static State g_st;
static std::deque<std::function<void()>> g_jobs;
static HANDLE g_wake;
static bool g_open, g_auto_opened;
static volatile bool g_close_overlay;          /* the Terms were accepted in the overlay it opened by itself */
static volatile int g_force_tab = -1;           /* the tab to show when the overlay opens by itself */
static bool g_about, g_about_focus, g_delete_ok;   /* About window, Delete Account confirmation */
static std::string g_notice;
static DWORD g_notice_until;
static size_t g_seen_incoming;

static void refresh_now()
{
    if (!rl_lumline_allowed()) return;                   /* no Lumline calls at all */
    /* ask Lumline first, outside the lock: the overlay never shows a half-updated state (it flickered) */
    int ms = -1;
    std::string me = lum_token().empty() ? std::string() : lum_call(L"GET", "/v1/me", "", &ms);
    std::lock_guard<std::mutex> lk(g_mx);
    g_st.server = true;                          /* Lumline runs in this DLL (lumrelay.cpp) */
    std::string prev_user = g_st.user;
    g_st.user.clear();
    g_st.tos = rl_terms_version();
    g_st.discord = g_st.discord_linked = g_st.steam_linked = false;
    g_st.lum_on = g_st.lum_linked = false;
    if (ms >= 0) {                               /* signed in: Lumline says who we are */
        if (ms == 200 && !g_lum_handed) lum_hand_to_relay();
        if (ms == 200) {
            bool need = me.find("\"need_terms\":true") != std::string::npos;
            g_st.user = need ? "" : jstr(me, "name");
            if (!need && g_st.user.empty()) g_st.user = "Player";
            g_st.steam_linked = me.find("\"steam\":true") != std::string::npos;
            g_st.discord_linked = me.find("\"discord\":true") != std::string::npos;
            g_st.lum_on = g_st.lum_linked = true;
            g_st.lum_error.clear();
        } else if (ms == 0) {
            g_st.lum_error = "Lumline can't be reached.";
            g_st.user = prev_user;                   /* a dropped request: still signed in */
        }
    }
    if (!g_st.server || g_st.user.empty()) { g_st.friends.clear(); g_st.incoming.clear(); g_st.outgoing.clear(); }
}

int overlay_is_open(void) { return g_open ? 1 : 0; }

static void parse_sync(const std::string &part, State::Sync &y)
{
    y.running = jnum(part, "sync_running") == "1";
    y.frame = jnum(part, "sync_frame"); y.waits = jnum(part, "sync_waits"); y.wait_ms = jnum(part, "sync_wait_ms");
    y.delay = jnum(part, "sync_delay"); y.checked = jnum(part, "sync_checked");
    y.desync = jnum(part, "sync_desync_frame"); y.desync_player = jnum(part, "sync_desync_player");
    y.why = jstr(part, "sync_why");
}

#ifdef RL_COOP   /* LAN co-op (TODO.md) needs a room service again: the local server that had it is gone */
static void refresh_room()
{
    int st = 0;
    std::string r = api(L"GET", L"/api/room", "", &st);
    size_t gp = r.find("\"guest\": {");
    std::string hostpart = r.substr(0, gp), guestpart = gp == std::string::npos ? "" : r.substr(gp + 9);
    std::lock_guard<std::mutex> lk(g_mx);
    g_st.room_open = st == 200 && hostpart.find("\"open\": true") != std::string::npos;
    g_st.room_code = jstr(hostpart, "code");
    g_st.room_port = jnum(hostpart, "port");
    g_st.room_max = jnum(hostpart, "max_players");
    g_st.room_addrs = jarr(hostpart, "addresses");
    g_st.room_players = jarr(hostpart, "players");
    g_st.room_slots = jarr(hostpart, "player_slots");
    g_st.room_online = jarr(hostpart, "player_online");
    g_st.joined = guestpart.find("\"joined\": true") != std::string::npos;
    g_st.guest_state = jstr(guestpart, "state");
    g_st.guest_why = jstr(guestpart, "why");
    g_st.guest_host = jstr(guestpart, "host");
    g_st.guest_slot = jnum(guestpart, "slot");
    g_st.guest_players = jarr(guestpart, "players");
    g_st.guest_slots = jarr(guestpart, "player_slots");
    g_st.guest_online = jarr(guestpart, "player_online");
    parse_sync(hostpart, g_st.room_sync);
    parse_sync(guestpart, g_st.guest_sync);
    /* LAN co-op on = hosting an open room (player 1) or joined to one (its slot); virtual pads only then */
    {
        int on = g_st.room_open || (g_st.joined && g_st.guest_state == "joined");
        int slot = g_st.room_open ? 0 : atoi(g_st.guest_slot.c_str()) - 1;
        if (st != 200) on = 0;
        netpad_set(on, slot);
    }
}

#endif

static void refresh_friends()
{
    if (!rl_lumline_allowed()) return;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (!g_st.server || g_st.user.empty()) return;
    }
    int st = 0;
    std::string f = lum_call(L"GET", "/v1/friends", "", &st);
    if (st != 200) return;
    std::lock_guard<std::mutex> lk(g_mx);
    g_st.friends = jnames(f, "friends");
    g_st.incoming = jnames(f, "incoming");
    g_st.outgoing = jnames(f, "outgoing");
    if (g_st.incoming.size() > g_seen_incoming && !g_open) {
        g_notice = "Friend request from " + g_st.incoming.back() + "  -  press F1";
        g_notice_until = GetTickCount() + 8000;
    }
    g_seen_incoming = g_st.incoming.size();
}

static void post_job(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_jobs.push_back(fn);
    g_st.busy = true;
    SetEvent(g_wake);
}

static void say(const std::string &m) { std::lock_guard<std::mutex> lk(g_mx); g_st.message = m; }

static void call_and_say(const wchar_t *method, const wchar_t *path, const std::string &body, const char *fallback)
{
    int st = 0;
    std::string r;
    std::wstring wp(path);
    if (!lum_token().empty() && (wp.rfind(L"/api/friend/", 0) == 0 || wp == L"/api/unlink" || wp == L"/api/logout" ||
                                 wp == L"/api/account/delete")) {
        if (wp == L"/api/logout") { lum_forget(); say(fallback); return; }
        if (wp == L"/api/account/delete") {
            r = lum_call(L"DELETE", "/v1/me", "", &st);
            if (st == 200) { lum_forget(); say(fallback); }
            else say(st ? "Lumline refused: " + jstr(r, "message") : std::string("Lumline can't be reached."));
            return;
        }
        if (wp == L"/api/unlink") r = lum_call(L"POST", "/v1/me/unlink", "{\"kind\": \"" + jstr(body, "kind") + "\"}", &st);
        else {
            std::string action;
            for (size_t i = 12; i < wp.size(); i++) action += (char)wp[i];       /* /api/friend/<add|accept|remove> */
            r = lum_call(L"POST", "/v1/friend", "{\"action\": \"" + action + "\", \"name\": \"" +
                         jesc(jstr(body, "name").c_str()) + "\"}", &st);
        }
        std::string m = jstr(r, "message");
        say(st ? (m.empty() ? std::string(st == 200 ? fallback : "Lumline refused it.") : m) : std::string("Lumline can't be reached."));
        return;
    }
    (void)method;
    say("The game is offline.");
}

static DWORD WINAPI worker(LPVOID)
{
    DWORD last = 0;
    for (;;) {
        WaitForSingleObject(g_wake, 2000);
        for (;;) {
            std::function<void()> job;
            {
                std::lock_guard<std::mutex> lk(g_mx);
                if (g_jobs.empty()) { g_st.busy = false; break; }
                job = g_jobs.front(); g_jobs.pop_front();
            }
            job();
            refresh_now(); refresh_friends();
#ifdef RL_COOP
            refresh_room();
#endif
            last = GetTickCount();
        }
        if (GetTickCount() - last >= 2000) {
            refresh_now(); refresh_friends();
#ifdef RL_COOP
            refresh_room();
#endif
            last = GetTickCount();
        }
    }
}

/* ---------------- server process ---------------- */
static wchar_t g_ini[MAX_PATH];
#include "update.cpp"     /* auto update (Settings: Update automatically) */
#include "integrity.cpp"  /* signature self-check + the server's login challenge (needs update.cpp's key check) */
#include "settings.cpp"   /* game settings: display hooks + the Settings tab */
#include "mods.cpp"       /* Mods tab: Rayman Control Panel's mod library, turn mods on/off (applied at the next start) */
#include "rcplib.cpp"     /* Legendary Upgrade install and the mod library, without Python (server_boot.c calls it) */

/* ---------------- automatic login with the player key (playerkey.c) ---------------- */
static char g_save_name[64];
static bool g_save_name_read;

static bool same_name(const std::string &a, const std::string &b)
{
    return !a.empty() && _stricmp(a.c_str(), b.c_str()) == 0;
}

/* Log in (or register, the first time) as the save file's profile. The game already does this in its own login request
   (hk_off_GetPassword); this covers ubisoft_connect=1, a server started later, and logging in again after Log out. */
static bool g_login_failed, g_no_account;
static volatile bool g_auto_login_done, g_need_login;      /* the automatic login at start has answered (for the welcome message) */
#ifndef RL_PUBLISH
extern "C" int rl_dev_steam_session(char *out18);   /* playerkey.c: the cached Steam login (development DLL) */
#endif
static int game_steam_id(char *out18);       /* below */
static int ticket_login(const std::string &name, const std::string &tos, bool *need_terms);   /* below */
extern "C" const wchar_t *rl_server_dir(void);
/* The Terms version the player accepted in the first-start setup window (server_boot.c: boot.ini [boot] terms=), or "".
   The server takes it only if it is its current version; otherwise the Terms are asked here (F1) as before. */
static std::string setup_terms()
{
    const wchar_t *dir = rl_server_dir(); wchar_t ini[MAX_PATH], v[48] = L""; char a[48];
    if (!dir || !dir[0]) return "";
    swprintf_s(ini, MAX_PATH, L"%s\\boot.ini", dir);
    GetPrivateProfileStringW(L"boot", L"terms", L"", v, 48, ini);
    WideCharToMultiByte(CP_UTF8, 0, v, -1, a, sizeof a, NULL, NULL);
    return a;
}
static volatile bool g_ticket_failed;        /* Steam ticket login didn't work this run: Link Steam (browser) instead */
static void key_login_job(std::string name)
{
    char key[32];
#ifdef RL_PUBLISH
    if (!rl_player_key(key, sizeof key)) {               /* emulated Uplay or a changed loader: stay offline, quietly */
        g_no_account = true; g_auto_login_done = true;
        olog("no Ubisoft account: not logging in to the server");
        return;
    }
    if (!rl_self_signed()) {                             /* this version.dll was changed: stay offline */
        SecureZeroMemory(key, sizeof key);
        g_login_failed = g_auto_login_done = true;
        say("This copy of version.dll was changed or isn't signed, so online play is off. Reinstall it to go online.");
        return;
    }
#endif
    if (!rl_player_key(key, sizeof key)) {
        g_login_failed = g_auto_login_done = true;
#ifdef RL_PUBLISH
        if (strcmp(rl_build_name(), "steam") != 0) {
            say("Online play needs the Steam version of Rayman Legends for now. Other versions will come later.");
            return;
        }
        if (rl_steam_account() && !rl_licensed_steam_id()) {
            say("Online play needs the Steam version of Rayman Legends on a Steam account that owns it.");
            return;
        }
#endif
        say(strcmp(rl_build_name(), "steam") == 0 && !rl_steam_account()
            ? "Automatic login needs Steam: start the game from Steam, signed in to your account."
            : "Automatic login isn't possible: the player key could not be read or saved (see version_proxy.log).");
        return;
    }
#ifndef RL_PUBLISH
    const bool reuse_any = strcmp(rl_build_name(), "steam") != 0;   /* development, AIO exe: the sign-in kept on this PC */
#else
    const bool reuse_any = false;
#endif
    if (strcmp(rl_build_name(), "steam") == 0 || reuse_any) {   /* signed in with Lumline last time on this Steam account: keep it */
        char ls[18];
        if (reuse_any ? !lum_load("*").empty() : (game_steam_id(ls) && !lum_load(ls).empty())) {
            int ms = 0;
            std::string me = lum_call(L"GET", "/v1/me", "", &ms);
            if (reuse_any && ms == 200 && me.find("\"need_terms\":true") != std::string::npos) {
                SecureZeroMemory(key, sizeof key);              /* AIO: new Terms, accepted in the overlay (POST /v1/terms) */
                g_need_login = true; g_login_failed = false; g_auto_login_done = true;
                olog("automatic login: Lumline sign-in kept from last time; new Terms first");
                return;
            }
            if (ms == 200 && me.find("\"need_terms\":true") == std::string::npos) {
                int ps = 0;
                if (!name.empty()) lum_call(L"POST", "/v1/profile", "{\"name\": \"" + jesc(name.c_str()) + "\"}", &ps);
                lum_hand_to_relay();
                SecureZeroMemory(key, sizeof key); SecureZeroMemory(ls, sizeof ls);
                g_need_login = false; g_login_failed = false; g_auto_login_done = true;
                olog("automatic login: Lumline sign-in kept from last time");
                say("Logged in.");
                return;
            }
        }
        SecureZeroMemory(ls, sizeof ls);
    }
    if (strcmp(rl_build_name(), "steam") == 0) {   /* Steam exe: the game's Steam ticket, checked by Lumline with Steam */
        bool need = false;
        int t = ticket_login(name, setup_terms(), &need);   /* first start: the Terms ticked in the setup window */
        if (t == 200 || need) {
            SecureZeroMemory(key, sizeof key);
            g_need_login = need; g_login_failed = false; g_auto_login_done = true;
            olog(t == 200 ? "automatic login: Steam ticket checked by Lumline" : "automatic login: first time: the Terms first (F1)");
            return;
        }                                             /* Lumline / Steam not reachable: this PC's key as before */
    }
    SecureZeroMemory(key, sizeof key);
    g_login_failed = g_auto_login_done = true;          /* the overlay retries the Steam ticket every minute */
    olog(strcmp(rl_build_name(), "steam") == 0 ? "automatic login: Lumline or Steam can't be reached" : "automatic login: needs the Steam version");
}

/* ---------------- Steam / Discord login (server: auth.py) ---------------- */
extern "C" const char *rl_build_name(void);                         /* server_boot.c */
struct SteamId64 { unsigned long long v; SteamId64() : v(0) {} };     /* CSteamID: returned through a hidden pointer, as in Steam's own headers */
class ISteamUser016 { public: virtual int GetHSteamUser() = 0; virtual bool BLoggedOn() = 0; virtual SteamId64 GetSteamID() = 0; };

/* SteamID64 of the Steam account the game runs on (Steam exe, Steam signed in), or 0. playerkey.c makes this PC's key
   from it, so each Steam account on a PC logs in to its own profile. Stays on this PC (only inside the key's HMAC). */
extern "C" unsigned long long rl_steam_account(void)
{
    static unsigned long long id;
    if (id || strcmp(rl_build_name(), "steam") != 0) return id;
    HMODULE m = GetModuleHandleW(L"steam_api.dll");
    if (!m) return 0;
    typedef void *(__cdecl *GetFn)(void);
    GetFn gu = (GetFn)GetProcAddress(m, "SteamUser");
    unsigned long long v = 0;
    __try {
        ISteamUser016 *u = gu ? (ISteamUser016 *)gu() : NULL;
        if (u && u->BLoggedOn()) v = u->GetSteamID().v;
    } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; }
    if ((v >> 32) == 0x01100001ull) id = v;                   /* public universe, individual account */
    return id;
}

#ifdef RL_PUBLISH
/* Publishing build: "Link Steam" only when the game is the Steam exe, its steam_api.dll is Valve's own signed file,
   Steam is logged in and that account owns Rayman Legends. The SteamID of that account goes to the server, which
   accepts the Steam link only for that same account. Interfaces of the game's steam_api.dll: SteamUser016, ISteamApps005. */
extern "C" int rl_signed_by(const wchar_t *path, const char *org);   /* playerkey.c */
class ISteamApps005 {
public:
    virtual bool BIsSubscribed() = 0; virtual bool BIsLowViolence() = 0; virtual bool BIsCybercafe() = 0;
    virtual bool BIsVACBanned() = 0; virtual const char *GetCurrentGameLanguage() = 0;
    virtual const char *GetAvailableGameLanguages() = 0; virtual bool BIsSubscribedApp(unsigned app) = 0;
};
#define RL_STEAM_APP 242550u
static unsigned long long steam_calls(HMODULE m)
{
    typedef void *(__cdecl *GetFn)(void);
    GetFn gu = (GetFn)GetProcAddress(m, "SteamUser"), ga = (GetFn)GetProcAddress(m, "SteamApps");
    unsigned long long id = 0;
    __try {
        ISteamUser016 *u = gu ? (ISteamUser016 *)gu() : NULL;
        ISteamApps005 *a = ga ? (ISteamApps005 *)ga() : NULL;
        if (u && a && u->BLoggedOn() && a->BIsSubscribed() && a->BIsSubscribedApp(RL_STEAM_APP)) id = u->GetSteamID().v;
    } __except (EXCEPTION_EXECUTE_HANDLER) { id = 0; }
    return (id >> 32) == 0x01100001ull ? id : 0;          /* public universe, individual account */
}
/* SteamID64 of the licensed Steam account running the game, or 0. Checked once (the signature check is slow), retried
   every 10 s until the game has started Steam. */
static unsigned long long licensed_steam_id(bool now = false)
{
    static unsigned long long id; static int valve = -1; static DWORD next;
    static std::mutex mx; std::lock_guard<std::mutex> lk(mx);      /* the overlay and the login thread both ask */
    if (id || valve == 0 || strcmp(rl_build_name(), "steam") != 0) return id;
    if (!now && GetTickCount() < next) return 0;
    next = GetTickCount() + 10000;
    HMODULE m = GetModuleHandleW(L"steam_api.dll");
    if (!m) return 0;
    if (valve < 0) {
        wchar_t p[MAX_PATH];
        DWORD n = GetModuleFileNameW(m, p, MAX_PATH);
        valve = n && n < MAX_PATH && rl_signed_by(p, "Valve");
        if (!valve) { olog("Link Steam: steam_api.dll is not Valve's own file"); return 0; }
    }
    id = steam_calls(m);
    if (id) { olog("Link Steam: the game runs on a Steam account that owns Rayman Legends"); rl_steam_session_save(id); }
    return id;
}
/* playerkey.c: only a Steam copy on an owning account gets a key (publishing build); waits up to 5 s for Steam */
extern "C" unsigned long long rl_licensed_steam_id(void)
{
    unsigned long long id = licensed_steam_id(true);
    for (int i = 0; !id && i < 5 && strcmp(rl_build_name(), "steam") == 0; i++) { Sleep(1000); id = licensed_steam_id(true); }
    return id;
}
#endif
/* the Steam account the game runs on, as a SteamID64 string: publishing build = the licensed account (Valve's
   steam_api.dll, owns the game); development = the Steam exe's account, else the cached Steam login. 0 = none. */
static int game_steam_id(char *out18)
{
    unsigned long long id = 0;
    out18[0] = 0;
#ifdef RL_PUBLISH
    id = licensed_steam_id();
#else
    if (strcmp(rl_build_name(), "steam") == 0) id = rl_steam_account();
    else return rl_dev_steam_session(out18) ? 1 : 0;
#endif
    if (!id) return 0;
    sprintf_s(out18, 18, "%llu", id);
    return 1;
}

/* Steam ticket login: the game's own Steam auth ticket (ISteamUser016::GetAuthSessionTicket, vtable slot 13 of the
   game's 2014 steam_api.dll interface) goes to the local server, which has Lumline check it with Steam
   (auth.ticket_login). No browser; nothing secret kept on this PC for it. Steam exe only (publishing: licensed
   account). tos: the overlay's tick, or "" (then only a profile that accepted the Terms already). -> HTTP status. */
typedef unsigned (__thiscall *SteamTicketFn)(void *self, void *buf, int max, unsigned *len);
typedef void (__thiscall *SteamCancelFn)(void *self, unsigned h);
static unsigned steam_get_ticket(void **pu, unsigned char *buf, int max, unsigned *len)   /* no C++ objects: __try */
{
    typedef void *(__cdecl *GetFn)(void);
    HMODULE m = GetModuleHandleW(L"steam_api.dll");
    unsigned h = 0;
    *pu = NULL; *len = 0;
    __try {
        GetFn gu = m ? (GetFn)GetProcAddress(m, "SteamUser") : NULL;
        void *u = gu ? gu() : NULL;
        if (u) { h = ((SteamTicketFn)(*(void ***)u)[13])(u, buf, max, len); *pu = u; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { h = 0; *len = 0; }
    return h;
}
static void steam_cancel_ticket(void *u, unsigned h)
{
    __try { if (u && h) ((SteamCancelFn)(*(void ***)u)[16])(u, h); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static int ticket_login(const std::string &name, const std::string &tos, bool *need_terms)
{
    char sid[18], key[32]; unsigned char buf[1024]; unsigned len = 0, handle = 0; int st = 0;
    if (need_terms) *need_terms = false;
    if (strcmp(rl_build_name(), "steam") != 0 || !game_steam_id(sid)) return 0;
    if (!rl_player_key(key, sizeof key)) { SecureZeroMemory(sid, sizeof sid); return 0; }
    void *u = NULL;
    handle = steam_get_ticket(&u, buf, (int)sizeof buf, &len);
    if (!handle || len < 20 || len > sizeof buf) {
        olog("Steam ticket: Steam gave none");
        SecureZeroMemory(key, sizeof key); SecureZeroMemory(sid, sizeof sid); return 0;
    }
    Sleep(1500);                                   /* Steam registers a new ticket with its servers first */
    std::string hex; hex.reserve(len * 2);
    for (unsigned i = 0; i < len; i++) { char h[3]; sprintf_s(h, sizeof h, "%02x", buf[i]); hex += h; }
    /* straight to Lumline (CLOUD_PLAN section 8, step 1): it checks the ticket with Steam and answers with a token */
    std::string sids = sid;
    std::string body = "{\"ticket\": \"" + hex + "\"" + (tos.empty() ? "" : ", \"tos\": \"" + jesc(tos.c_str()) + "\"") + "}";
    SecureZeroMemory(key, sizeof key); SecureZeroMemory(sid, sizeof sid);
    std::string r = lum_http(L"POST", "/auth/steam/ticket", body, "", &st);
    SecureZeroMemory(&body[0], body.size()); SecureZeroMemory(&hex[0], hex.size()); SecureZeroMemory(buf, sizeof buf);
    steam_cancel_ticket(u, handle);                 /* used: let it go */
    std::string tok = jstr(r, "token");
    bool need = st == 200 && r.find("\"need_terms\":true") != std::string::npos;
    if (st == 200 && (tok.size() != 64 || jstr(r, "steam_id") != sids)) {
        st = 401; need = false; r = "{\"message\": \"Steam confirmed a different account than the one running the game.\"}";
    }
    if (st == 200) {
        lum_save(sids, tok);                        /* kept even before the Terms: used once they are accepted */
        if (need) st = 401;
        else {
            int ps = 0;
            if (!name.empty()) lum_call(L"POST", "/v1/profile", "{\"name\": \"" + jesc(name.c_str()) + "\"}", &ps);
            lum_hand_to_relay();
            r = "{\"message\": \"Logged in.\"}";
        }
    }
    if (!tok.empty()) SecureZeroMemory(&tok[0], tok.size());
    if (need) r = "{\"message\": \"Accept the Terms to play online.\"}";
    if (need_terms) *need_terms = need;
    std::string msg = jstr(r, "message");
    olog(("Steam ticket login: " + std::to_string(st) + " " + msg).c_str());
    if (st == 200 || (tos.size() && st)) say(msg.empty() ? std::string(st == 200 ? "Logged in." : "Steam login failed.") : msg);
    if (st != 200 && !need) g_ticket_failed = true;
    return st;
}
/* Steam overlay browser: ISteamFriends013 (the game's steam_api.dll, SDK of 2012) method 23 =
   ActivateGameOverlayToWebPage(const char *url) (checked against open-steamworks ISteamFriends013.h). The Steam overlay's
   browser is already signed in to Steam, so Link Steam is one click there. Only methods 0-23 are declared; none of
   the others is ever called. */
struct ISteamFriends013 {
    virtual void m0() = 0;
    virtual void m1() = 0;
    virtual void m2() = 0;
    virtual void m3() = 0;
    virtual void m4() = 0;
    virtual void m5() = 0;
    virtual void m6() = 0;
    virtual void m7() = 0;
    virtual void m8() = 0;
    virtual void m9() = 0;
    virtual void m10() = 0;
    virtual void m11() = 0;
    virtual void m12() = 0;
    virtual void m13() = 0;
    virtual void m14() = 0;
    virtual void m15() = 0;
    virtual void m16() = 0;
    virtual void m17() = 0;
    virtual void m18() = 0;
    virtual void m19() = 0;
    virtual void m20() = 0;
    virtual void m21() = 0;
    virtual void m22() = 0;
    virtual void ActivateGameOverlayToWebPage(const char *url) = 0;
};
static bool steam_overlay_open(const std::string &url)
{
    HMODULE m = GetModuleHandleW(L"steam_api.dll");
    if (!m) return false;
    typedef void *(__cdecl *GetFn)(void);
    GetFn gf = (GetFn)GetProcAddress(m, "SteamFriends");
    bool ok = false;
    __try {
        ISteamFriends013 *f = gf ? (ISteamFriends013 *)gf() : NULL;
        if (f) { f->ActivateGameOverlayToWebPage(url.c_str()); ok = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}
/* the Profile button on My Card (profile_button.c): the player's Steam profile in the Steam overlay */
extern "C" int rl_steam_profile_open(void)
{
    unsigned long long id = rl_steam_account();
    if (!id) { olog("Profile: no Steam account (the Steam overlay needs the Steam exe with Steam running)"); return 0; }
    char url[96]; sprintf_s(url, sizeof url, "https://steamcommunity.com/profiles/%llu/", id);
    bool ok = steam_overlay_open(url);
    olog(ok ? "Profile: opened the Steam profile in the Steam overlay" : "Profile: the Steam overlay did not open");
    return ok;
}
/* the Terms carried in this DLL (the same text as in the first-start window), in a scrolling box */
extern "C" const char *rl_terms_doc(unsigned *len);      /* server_boot.c */
static void draw_doc()
{
    static std::string text;
    if (text.empty()) {
        unsigned n = 0; const char *d = rl_terms_doc(&n);
        if (d) text.assign(d, n);
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        if (text.empty()) { ImGui::TextDisabled("(The Terms are missing from this version.dll.)"); return; }
    }
    ImGui::BeginChild("##terms", ImVec2(470, 200), ImGuiChildFlags_Borders);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
}

/* the game's Uplay layer starts after the first frames: retry every 2 s until it gives a name */
static void read_save_name()
{
    static DWORD next_try;
    if (g_save_name[0] || GetTickCount() < next_try) return;
    next_try = GetTickCount() + 2000;
    rl_save_name(g_save_name, sizeof g_save_name);
    if (g_save_name[0] && !g_save_name_read) {
        g_save_name_read = true;
        char m[96]; sprintf_s(m, "save file name %s", g_save_name); olog(m);
    }
}

/* ---------------- UI ---------------- */
static char g_friend[32];

/* LAN co-op tab: placeholder while the feature is built (players on other PCs of the same network join this
   game as players 2-4). Nothing here talks to the network yet. */
/* lockstep session line(s); host gets the start/stop button */
static void draw_sync(const State::Sync &y, bool host, bool anyone_online, bool busy)
{
    if (y.running) {
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 1, 1), "Sync session: frame %s, input delay %s frames, waited on %s frames",
                           y.frame.c_str(), y.delay.c_str(), y.waits.c_str());
        if (!y.wait_ms.empty() && atoi(y.wait_ms.c_str()) > 200)
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Waiting for another player's input (%s ms)...", y.wait_ms.c_str());
        if (!y.desync.empty())
            ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Out of step with player %s since frame %s.", y.desync_player.c_str(), y.desync.c_str());
        else if (atoi(y.checked.c_str()) > 0)
            ImGui::TextDisabled("In step (%s checks passed).", y.checked.c_str());
    } else if (!y.why.empty()) {
        ImGui::TextColored(ImVec4(1, 0.6f, 0.4f, 1), "Sync session ended: %s", y.why.c_str());
    }
    if (!host) {
        if (!y.running) ImGui::TextDisabled("The host starts the sync session.");
        return;
    }
    ImGui::BeginDisabled(busy || (!y.running && !anyone_online));
    if (!y.running) {
        if (ImGui::Button("Start sync session"))
            post_job([] { call_and_say(L"POST", L"/api/room/sync", "{\"on\": true}", "Sync session started."); });
        ImGui::SameLine();
        ImGui::TextDisabled("Everyone should be on the same screen first (e.g. the title screen).");
    } else if (ImGui::Button("Stop sync session")) {
        post_job([] { call_and_say(L"POST", L"/api/room/sync", "{\"on\": false}", "Sync session stopped."); });
    }
    ImGui::EndDisabled();
}

static void draw_players(const std::vector<std::string> &names, const std::vector<std::string> &slots,
                         const std::vector<std::string> &online, const std::string &me)
{
    for (size_t i = 0; i < names.size(); i++) {
        bool on = i >= online.size() || online[i] == "1";
        std::string slot = i < slots.size() ? slots[i] : "?";
        std::string tag = slot == "1" ? "  (host)" : on ? "" : "  (away - slot kept)";
        if (!me.empty() && _stricmp(names[i].c_str(), me.c_str()) == 0) tag += "  (you)";
        ImVec4 col = on ? ImVec4(1, 1, 1, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1);
        ImGui::TextColored(col, "Player %s: %s%s", slot.c_str(), names[i].c_str(), tag.c_str());
    }
}

static char g_join_addr[64], g_join_code[16];

static void draw_lan_tab(const State &s)
{
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 400);
    ImGui::TextUnformatted("Play together on PCs in the same network: one PC hosts the room, the others join as players 2-4.");
    ImGui::PopTextWrapPos();
    ImGui::SeparatorText("Room");
    if (!s.room_open) {
        ImGui::BeginDisabled(!s.server || s.user.empty() || s.busy || s.joined);
        if (ImGui::Button("Create room"))
            post_job([] { call_and_say(L"POST", L"/api/room/create", "", "Room created."); });
        ImGui::EndDisabled();
        if (!s.server) { ImGui::SameLine(); ImGui::TextDisabled("Start the server first (Online tab)."); }
        else if (s.user.empty()) { ImGui::SameLine(); ImGui::TextDisabled("Log in first (Online tab)."); }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 400);
        ImGui::TextDisabled("The room is encrypted (TLS 1.3) and only players with the room code can join. "
                            "The first time, Windows may ask to allow Python on private networks: allow it, or nobody can reach the room.");
        ImGui::PopTextWrapPos();
    } else {
        ImGui::TextColored(ImVec4(0.4f, 1, 0.4f, 1), "Room open");
        ImGui::Text("Room code:");
        ImGui::SameLine();
        ImGui::PushFont(NULL, ImGui::GetStyle().FontSizeBase * 1.5f);
        ImGui::TextColored(ImVec4(1, 0.9f, 0.3f, 1), "%s", s.room_code.c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) { ImGui::SetClipboardText(s.room_code.c_str()); say("Room code copied."); }
        if (s.room_addrs.empty()) ImGui::TextDisabled("No network address found: other PCs can't reach this room.");
        for (auto &a : s.room_addrs) ImGui::Text("Address: %s  (port %s)", a.c_str(), s.room_port.c_str());
        draw_players(s.room_players, s.room_slots, s.room_online, s.user);
        ImGui::TextDisabled("You are always player 1. The first player to join is player 2, and keeps it while the room is open.");
        {
            bool anyone = false;
            for (size_t i = 1; i < s.room_online.size(); i++) if (s.room_online[i] == "1") anyone = true;
            draw_sync(s.room_sync, true, anyone, s.busy);
        }
        ImGui::BeginDisabled(s.busy);
        if (ImGui::Button("Close room")) post_job([] { call_and_say(L"POST", L"/api/room/close", "", "Room closed."); });
        ImGui::EndDisabled();
    }
    ImGui::SeparatorText("Join");
    if (s.joined) {
        ImGui::TextColored(ImVec4(0.4f, 1, 0.4f, 1), "In %s's room - you are player %s", s.guest_host.c_str(), s.guest_slot.c_str());
        draw_players(s.guest_players, s.guest_slots, s.guest_online, s.user);
        draw_sync(s.guest_sync, false, false, s.busy);
        ImGui::BeginDisabled(s.busy);
        if (ImGui::Button("Leave room")) post_job([] { call_and_say(L"POST", L"/api/room/leave", "", "Left the room."); });
        ImGui::EndDisabled();
    } else {
        if (!s.guest_why.empty() && (s.guest_state == "closed" || s.guest_state == "lost"))
            ImGui::TextColored(ImVec4(1, 0.6f, 0.4f, 1), "%s", s.guest_why.c_str());
        ImGui::BeginDisabled(s.room_open || !s.server || s.user.empty() || s.busy);
        ImGui::SetNextItemWidth(200); ImGui::InputTextWithHint("Host address", "e.g. 192.168.1.20", g_join_addr, sizeof g_join_addr);
        ImGui::SetNextItemWidth(200); ImGui::InputTextWithHint("Room code", "XXXXX-XXXXX", g_join_code, sizeof g_join_code,
                                                               ImGuiInputTextFlags_CharsUppercase);
        if (ImGui::Button("Join a game") && g_join_addr[0] && g_join_code[0]) {
            std::string body = std::string("{\"address\": \"") + jesc(g_join_addr) + "\", \"code\": \"" + jesc(g_join_code) + "\"}";
            post_job([body] { call_and_say(L"POST", L"/api/room/join", body, "Joining..."); });
        }
        ImGui::EndDisabled();
        if (s.room_open) { ImGui::SameLine(); ImGui::TextDisabled("Close your room to join another."); }
    }
}

/* Credits (About > Credits): who made what this uses */
static void draw_credits()
{
    auto head = [](const char *t) { ImGui::Spacing(); ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", t); };
    auto line = [](const char *what, const char *who) { ImGui::BulletText("%s", what); ImGui::SameLine(); ImGui::TextDisabled("%s", who); };
    head("Game");
    line("Rayman Legends and its online features", "Ubisoft Montpellier");
    head("Legendary Upgrade mods");
    line("Fixes & Improvements 2.0 and 1.3.2", "Michu0204");
    line("All Exclusive Characters Added [Switch Lightning]", "raypro");
    line("Definitive Edition title screen", "Blaster 3800");
    line("Uncompressed PS4 Assets", "icup321");
    line("Switch music, Rayman stele and PS4 button art", "Ubisoft (console versions), converted to PC");
    head("Software in version.dll");
    line("Dear ImGui (this overlay)", "Omar Cornut and contributors, MIT licence");
    line("ProggyClean font", "Tristan Grimmer, MIT licence");
    line("7z and LZMA formats (own unpacker)", "Igor Pavlov, 7-Zip");
    line("zlib / DEFLATE format (own code)", "Jean-loup Gailly and Mark Adler");
    line("Steamworks (sign-in ticket)", "Valve Corporation");
    line("Rayman Control Panel (mod library format)", "RayCarrot");
    head("Services");
    line("Lumline hosting: Cloudflare Workers and D1", "Cloudflare");
    line("Releases and source code", "GitHub");
    line("Mod downloads", "GameBanana and the mod authors above");
    head("Tools used to make it");
    line("Visual Studio Build Tools (C / C++ compiler)", "Microsoft");
    line("Python (build scripts and tests)", "Python Software Foundation");
    line("Node.js and Wrangler (Lumline)", "OpenJS Foundation, Cloudflare");
    line("fontTools and Pillow (website font and images)", "their contributors");
    line("Git", "Linus Torvalds and contributors");
    ImGui::Spacing();
    ImGui::TextUnformatted("I'm sorry if I forgot to add you!");
    ImGui::Spacing();
    ImGui::TextDisabled("Rayman Legends is a trademark of Ubisoft Entertainment.\nAll other names belong to their owners.");
}

/* About: a window in the middle of the game window */
static bool g_credits;          /* About shows the credits instead */
static void draw_about()
{
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.95f);
    if (g_about_focus) { ImGui::SetNextWindowFocus(); g_about_focus = false; }
    ImGui::Begin(g_credits ? "Credits###about" : "About###about", &g_about, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
    if (!g_about) g_credits = false;
    if (g_credits) draw_credits();
    else {
    ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "Legends Enhanced");
#ifdef RL_PUBLISH
    ImGui::TextDisabled("version " RL_VERSION_LABEL);
#else
    ImGui::TextDisabled("version " RL_VERSION_LABEL);
    ImGui::TextColored(ImVec4(1, 0.55f, 0.2f, 1), "Development build: for testing only, not for sharing.");
#endif
    ImGui::Spacing();
    ImGui::TextUnformatted("Improves Rayman Legends on Steam, all from this one file (version.dll):\n"
                           "- Lumline: the online challenges, leaderboards, ghosts and friends,\n"
                           "  brought back and connected to the Lumline online service;\n"
                           "- Legendary Upgrade: a mod pack, installed and turned on or off here;\n"
                           "- this overlay, with display and game options.");
    ImGui::Spacing();
    ImGui::TextUnformatted("A free, unofficial fan project. Not made, endorsed or supported\n"
                           "by Ubisoft or Valve. Rayman Legends is a trademark of\n"
                           "Ubisoft Entertainment.");
    }
    /* bottom row: Credits / Back (left), Close (right) */
    ImGui::Spacing();
    float w = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 2;
    float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - w;
    if (ImGui::Button(g_credits ? "Back" : "Credits")) g_credits = !g_credits;
    if (g_credits) {                              /* bottom right, next to Close */
        const char *by = "Made by Ilya Galinsky";
        ImGui::SameLine(right - ImGui::CalcTextSize(by).x - ImGui::GetStyle().ItemSpacing.x * 2);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(by);
    }
    ImGui::SameLine(right);
    if (ImGui::Button("Close")) { g_about = false; g_credits = false; }
    ImGui::End();
}

static void draw_ui()
{
    State s;
    { std::lock_guard<std::mutex> lk(g_mx); s = g_st; }
    ImGuiIO &io = ImGui::GetIO();
    static bool about_test = true;          /* tests: RLONLINE_TEST_ABOUT=about|credits opens that page once */
    if (about_test) { about_test = false; const char *t = getenv("RLONLINE_TEST_ABOUT");
        if (t) { g_about = true; g_credits = !strcmp(t, "credits"); } }

    if (!g_open) {
        /* welcome message, upper left, for a few seconds once the start-up login has answered */
        static DWORD welcome_from, first_frame;
        DWORD now = GetTickCount();
        if (!first_frame) first_frame = now;
        if (!welcome_from && !g_auto_opened && (g_auto_login_done || now - first_frame > 12000)) welcome_from = now;
        std::string upd; { std::lock_guard<std::mutex> lk(g_upd_mx); upd = g_update_msg; }
        static std::string shown_upd;
        if (!upd.empty() && upd != shown_upd && welcome_from && now - welcome_from > 9000) { shown_upd = upd; welcome_from = now; }
        if (welcome_from && now - welcome_from < 9000) {
            float a = now - welcome_from > 8000 ? (9000 - (now - welcome_from)) / 1000.0f : 1.0f;
            ImGui::SetNextWindowPos(ImVec2(12, 12), ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(0.75f * a);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, a);
            ImGui::Begin("##welcome", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
            ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "Legends Enhanced");
            if (!s.user.empty()) ImGui::Text("Welcome back, %s!", s.user.c_str());
            else if (g_no_account) ImGui::TextUnformatted("Playing offline: online needs Ubisoft Connect.");
            else if (g_need_login) ImGui::TextUnformatted("Welcome! The game is offline: accept the Terms (F1) to play online.");
            else ImGui::TextUnformatted("Welcome! The game is offline for now.");
            if (!upd.empty()) ImGui::TextColored(ImVec4(0.5f, 1, 0.5f, 1), "%s", upd.c_str());
            if (!(s.server && g_need_login && s.user.empty())) ImGui::TextDisabled("F1 or LB + D-pad down + R3: online and settings");
            ImGui::End();
            ImGui::PopStyleVar();
        }
        if (!g_notice.empty() && GetTickCount() < g_notice_until) {
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 12, 12), ImGuiCond_Always, ImVec2(1, 0));
            ImGui::SetNextWindowBgAlpha(0.8f);
            ImGui::Begin("##notice", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
            ImGui::TextUnformatted(g_notice.c_str());
            ImGui::End();
        }
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);   /* upper left corner; can still be dragged */
    ImGui::SetNextWindowSize(ImVec2(430, 0), ImGuiCond_FirstUseEver);
    bool keep = true;
    if (g_focus_overlay) { ImGui::SetNextWindowFocus(); g_focus_overlay = false; }
    ImGui::SetNextWindowBgAlpha(g_bg_opacity / 100.0f);   /* only the dark background; text stays solid */
#ifdef RL_PUBLISH
    ImGui::Begin("Legends Enhanced  (F1 / LB+Down+R3)###overlay",
#else
    ImGui::Begin("Legends Enhanced  [DEV]  (F1 / LB+Down+R3)###overlay",
#endif
                 &keep, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);

    /* controller: LB / RB switch tabs, B (with nothing to back out of) or Start closes */
    static int cur_tab, want_tab = -1;
    if (g_force_tab >= 0) { want_tab = g_force_tab; g_force_tab = -1; }
    /* the controller highlight on a tab follows LB/RB to the tab that opens */
    static bool tab_follow;
    const ImGuiID tabbar_id = ImGui::GetID("##tabs");
    auto nav_on_tab = [&]() {
        ImGuiContext &g = *GImGui; ImGuiTabBar *tb = g.TabBars.GetByKey(tabbar_id);
        if (!tb || !g.NavId || !g.NavCursorVisible) return false;
        for (int k = 0; k < tb->Tabs.Size; k++) if (tb->Tabs[k].ID == g.NavId) return true;
        return false;
    };
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) { want_tab = (cur_tab + TAB_COUNT - 1) % TAB_COUNT; tab_follow = nav_on_tab(); }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) { want_tab = (cur_tab + 1) % TAB_COUNT; tab_follow = nav_on_tab(); }
    if ((g_about || g_whatsnew) && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !g_pad_busy_last_frame) {
        if (g_whatsnew) g_whatsnew = false;   /* B: QR code / What's New / Credits / About first */
        else if (g_credits) g_credits = false; else g_about = false;
    }
    else if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) ||
        (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !g_pad_busy_last_frame)) keep = false;
    auto tab_flags = [&](int i, ImGuiTabItemFlags f) { return f | (want_tab == i ? ImGuiTabItemFlags_SetSelected : 0); };

    ImGui::BeginTabBar("##tabs");
    if (ImGui::BeginTabItem("Online", NULL, tab_flags(TAB_ONLINE, 0))) {
        cur_tab = TAB_ONLINE; if (want_tab == TAB_ONLINE) want_tab = -1;
    /* Lumline (user, 2026-12-27): the Terms (always there to read), then "Logged in as <name>" or a red "Offline Mode"
       (the reason on hover). Signing in is automatic, with the game's Steam ticket and the Terms accepted in the
       first-start window; no Log in / Log out / Link buttons. */
    ImGui::SeparatorText("Lumline");
    if (!rl_lumline_allowed()) {                         /* shipping build on another exe: nothing online here */
        /* shipping build: not the legit Steam game, or no genuine Ubisoft Connect (rl_lumline_state 1 or 2) */
        ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "Lumline requires a legit Steam copy with a valid Ubisoft Connect.");
        ImGui::Spacing();
        ImGui::TextDisabled("Other versions aren't supported for now.");
    } else {
    {
        const bool online = s.server && !s.user.empty() && s.lum_error.empty();
        const bool steam = strcmp(rl_build_name(), "steam") == 0;
        const char *why = "Connecting to Lumline...";
        if (!steam) why = "Online needs the Steam version of Rayman Legends, started from Steam.";
#ifdef RL_PUBLISH
        else if (licensed_steam_id() == 0) why = "Online needs a Steam account that owns Rayman Legends.";
#endif
        else if (!s.lum_error.empty()) why = "Lumline can't be reached right now. It reconnects by itself.";
        else if (g_need_login) why = "Accept the Terms below to play online.";
#ifndef RL_PUBLISH
        const bool terms_here = steam || !lum_token().empty();   /* development, AIO exe: the kept sign-in accepts them */
#else
        const bool terms_here = steam;
#endif
        const bool ask_terms = !online && terms_here && g_need_login;
        if (ask_terms) ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);   /* shown open: this is why the overlay opened */
        if (ImGui::TreeNode("Terms")) { draw_doc(); ImGui::TreePop(); }
        /* the first seconds: the automatic login has not answered yet, or it has and the name is still coming:
           "Logging in..." rather than a red "Offline Mode" that turns into "Logged in" a moment later */
        const bool logging_in = !online && terms_here && s.lum_error.empty() && !g_need_login && !g_no_account &&
                                (!g_auto_login_done || s.busy || (!lum_token().empty() && !g_login_failed));
        if (online) ImGui::Text("Logged in as %s", s.user.c_str());
        else if (logging_in) {
            static const char *const dots[] = { "Logging in", "Logging in.", "Logging in..", "Logging in..." };
            ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", dots[(GetTickCount() / 400) % 4]);
        } else {
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "Offline Mode");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", why);
        }
        /* signed out (Steam unreachable at start, a Lumline outage): try the Steam ticket again every minute */
        static DWORD next_try;
        if (!online && steam && !g_need_login && g_auto_login_done && lum_token().empty() && g_save_name[0] && !s.busy &&
            GetTickCount() - next_try < 0x80000000u) {
            next_try = GetTickCount() + 60000;
            std::string n = g_save_name, tos = setup_terms();
            post_job([n, tos] { ticket_login(n, tos, NULL); });
        }
        /* new Terms (or skipped in the first-start window): ticking them is all it takes, the sign-in follows */
        if (ask_terms) {
            static bool tos_ok;
            if (ImGui::Checkbox("I have read and agree to the Terms", &tos_ok) && tos_ok) {
                std::string n = g_save_name, tos = rl_terms_version();
                g_need_login = false; tos_ok = false;
                post_job([n, tos] {
                    bool need = false;
                    int t;
                    if (strcmp(rl_build_name(), "steam") == 0) t = ticket_login(n, tos, &need);
                    else {                                       /* development, AIO exe: no Steam ticket */
                        lum_call(L"POST", "/v1/terms", "{\"version\": \"" + tos + "\"}", &t);
                        need = t != 200;
                        if (t == 200) { int ps = 0; lum_call(L"POST", "/v1/profile", "{\"name\": \"" + jesc(n.c_str()) + "\"}", &ps); }
                    }
                    g_need_login = need;
                    if (t == 200 && g_auto_opened) g_close_overlay = true;   /* opened for the Terms: done, close it */
                });
            }
        }
    }

    ImGui::SeparatorText("Friends");
    ImGui::BeginDisabled(!s.server || s.user.empty() || s.busy);
    if (s.friends.empty() && s.incoming.empty() && s.outgoing.empty()) ImGui::TextDisabled("No friends yet.");
    int id = 0;
    for (auto &n : s.incoming) {
        ImGui::PushID(id++);
        ImGui::TextColored(ImVec4(1, 0.6f, 0.9f, 1), "%s wants to be your friend", n.c_str());
        ImGui::SameLine(260);
        std::string b = "{\"name\": \"" + jesc(n.c_str()) + "\"}";
        if (ImGui::SmallButton("Accept")) post_job([b] { call_and_say(L"POST", L"/api/friend/accept", b, "Accepted."); });
        ImGui::SameLine();
        if (ImGui::SmallButton("Decline")) post_job([b] { call_and_say(L"POST", L"/api/friend/remove", b, "Declined."); });
        ImGui::PopID();
    }
    for (auto &n : s.friends) {
        ImGui::PushID(id++);
        ImGui::TextColored(ImVec4(1, 0.9f, 0.3f, 1), "%s", n.c_str());
        ImGui::SameLine(260);
        std::string b = "{\"name\": \"" + jesc(n.c_str()) + "\"}";
        if (ImGui::SmallButton("Remove")) post_job([b] { call_and_say(L"POST", L"/api/friend/remove", b, "Removed."); });
        ImGui::PopID();
    }
    for (auto &n : s.outgoing) {
        ImGui::PushID(id++);
        ImGui::TextDisabled("%s (request sent)", n.c_str());
        ImGui::SameLine(260);
        std::string b = "{\"name\": \"" + jesc(n.c_str()) + "\"}";
        if (ImGui::SmallButton("Cancel")) post_job([b] { call_and_say(L"POST", L"/api/friend/remove", b, "Request cancelled."); });
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(220);
    bool enter = ImGui::InputText("##friend", g_friend, sizeof g_friend, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Add friend") || enter) && g_friend[0]) {
        std::string b = std::string("{\"name\": \"") + jesc(g_friend) + "\"}";
        post_job([b] { call_and_say(L"POST", L"/api/friend/add", b, "Request sent."); });
        g_friend[0] = 0;
    }
    ImGui::EndDisabled();
    }   /* rl_lumline_allowed */

    ImGui::EndTabItem();
    }
#ifdef RL_COOP
    static bool lan_first = getenv("RLONLINE_OVERLAY_TAB") && !strcmp(getenv("RLONLINE_OVERLAY_TAB"), "lan");  /* tests */
    if (ImGui::BeginTabItem("LAN co-op", NULL, tab_flags(TAB_LAN, lan_first ? ImGuiTabItemFlags_SetSelected : 0))) {
        lan_first = false; cur_tab = TAB_LAN; if (want_tab == TAB_LAN) want_tab = -1;
        draw_lan_tab(s);
        ImGui::EndTabItem();
    }
#endif
    static bool mods_first = getenv("RLONLINE_OVERLAY_TAB") && !strcmp(getenv("RLONLINE_OVERLAY_TAB"), "mods");   /* tests */
    if (ImGui::BeginTabItem("Mods", NULL, tab_flags(TAB_MODS, mods_first ? ImGuiTabItemFlags_SetSelected : 0))) {
        if (cur_tab != TAB_MODS) g_mods_loaded = false;      /* read the library again each time the tab is opened */
        mods_first = false; cur_tab = TAB_MODS; if (want_tab == TAB_MODS) want_tab = -1;
        draw_mods_tab();
        ImGui::EndTabItem();
    }
    static bool settings_first = getenv("RLONLINE_OVERLAY_TAB") && !strcmp(getenv("RLONLINE_OVERLAY_TAB"), "settings");
    if (ImGui::BeginTabItem("Options", NULL, tab_flags(TAB_SETTINGS, settings_first ? ImGuiTabItemFlags_SetSelected : 0))) {
        settings_first = false; cur_tab = TAB_SETTINGS; if (want_tab == TAB_SETTINGS) want_tab = -1;
        draw_settings_tab();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    if (tab_follow && want_tab < 0) {             /* the new tab is open: put the highlight on it */
        ImGuiTabBar *tb = GImGui->TabBars.GetByKey(tabbar_id);
        if (tb && tb->SelectedTabId) { ImGui::SetFocusID(tb->SelectedTabId, ImGui::GetCurrentWindow()); GImGui->NavCursorVisible = true; }
        tab_follow = false;
    }

    if (!s.message.empty() && s.message.rfind("Logged in as ", 0) != 0) {   /* the Lumline line already says who */
        ImGui::Separator(); ImGui::TextWrapped("%s", s.message.c_str());
    }
    if (g_pad_seen) ImGui::TextDisabled("Controller: A select, B back, LB/RB tabs, LB+Down+R3 or Start close");

    /* bottom row: Options: Delete Account (left), About (right); the other tabs: What's New? (left), Restart and Quit (right) */
    ImGui::Separator();
    game_buttons_tests();
    if (cur_tab != TAB_SETTINGS) draw_game_buttons();
    else {
    float row_right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(s.user.empty() || s.busy);
    if (ImGui::Button("Delete Account")) { g_delete_ok = false; ImGui::OpenPopup("Delete account?"); }
    ImGui::EndDisabled();
    if (s.user.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Only while the game is online.");
    {
        float w = ImGui::CalcTextSize("About").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine(row_right - w);
        if (ImGui::Button("About")) { g_about = !g_about; g_about_focus = g_about; }
    }
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete account?", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete the profile \"%s\" from this server?", s.user.c_str());
        ImGui::TextUnformatted("This removes for good: its scores, ghosts, friends and its link to\n"
                               "your Steam / Discord login. It cannot be undone.\n"
                               "Your game save is not touched. You can log in again later as a new player.");
        ImGui::Checkbox("I understand, delete it", &g_delete_ok);
        ImGui::BeginDisabled(!g_delete_ok);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.15f, 0.15f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.8f, 0.2f, 0.2f, 1));
        if (ImGui::Button("Delete")) {
            std::string n = s.user;
            post_job([n] {
                std::string body = "{\"name\": \"" + jesc(n.c_str()) + "\"}";
                call_and_say(L"POST", L"/api/account/delete", body, "Profile deleted.");
                olog("account deleted from the overlay");
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    /* B backs out of a popup or a text field first; it closes the overlay only when there was nothing to back out of */
    g_pad_busy_last_frame = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    ImGui::End();
    if (g_about) draw_about();
    if (g_whatsnew) draw_whatsnew();
    if (!keep) { g_about = false; g_whatsnew = false; set_open(false); }
}

/* ---------------- window + input ---------------- */
static WNDPROC g_orig_wndproc;

/* Mouse pointer: the real Windows pointer while the overlay is open. A pointer drawn by ImGui inside the game's
   picture moves only when the game renders a frame, several frames behind the mouse (vsync + queued frames): that
   felt like input lag. The game hides, moves and clips the pointer itself (ShowCursor, SetCursor, SetCursorPos,
   ClipCursor): while the overlay is open those calls are held back, and its state is put back when it closes.
   ShowCursor counts per thread, so the changes are made on the window's thread (WM_RL_CURSOR). */
#define WM_RL_CURSOR (WM_APP + 0x51)
typedef int (WINAPI *ShowCursorFn)(BOOL);
typedef HCURSOR (WINAPI *SetCursorFn)(HCURSOR);
typedef BOOL (WINAPI *SetCursorPosFn)(int, int);
typedef BOOL (WINAPI *ClipCursorFn)(const RECT *);
static ShowCursorFn g_real_showcursor = ShowCursor;
static SetCursorFn g_real_setcursor = SetCursor;
static SetCursorPosFn g_real_setcursorpos = SetCursorPos;
static ClipCursorFn g_real_clipcursor = ClipCursor;
static bool g_cursor_ours;             /* the real pointer is shown for the overlay */
static int g_cursor_raised;            /* ShowCursor(TRUE) calls made for that */
static int g_game_show_delta;          /* the game's ShowCursor calls held back meanwhile */
static HCURSOR g_game_cursor;          /* the game's last SetCursor */
static bool g_game_clip_set; static RECT g_game_clip; static bool g_game_clip_null;
static HWND g_hwnd;

static void cursor_apply(bool open)    /* window thread only */
{
    if (open && !g_cursor_ours) {
        g_cursor_ours = true; g_cursor_raised = 0; g_game_show_delta = 0; g_game_clip_set = false;
        while (g_real_showcursor(TRUE) < 0 && g_cursor_raised < 64) g_cursor_raised++;
        g_cursor_raised++;
        g_real_clipcursor(NULL);
        g_real_setcursor(LoadCursorA(NULL, IDC_ARROW));
    } else if (!open && g_cursor_ours) {
        g_cursor_ours = false;
        for (int i = 0; i < g_cursor_raised; i++) g_real_showcursor(FALSE);
        for (; g_game_show_delta > 0; g_game_show_delta--) g_real_showcursor(TRUE);
        for (; g_game_show_delta < 0; g_game_show_delta++) g_real_showcursor(FALSE);
        g_real_setcursor(g_game_cursor);
        if (g_game_clip_set) g_real_clipcursor(g_game_clip_null ? NULL : &g_game_clip);
    }
}
static int WINAPI hk_ShowCursor(BOOL show)
{
    if (!g_cursor_ours) return g_real_showcursor(show);
    g_game_show_delta += show ? 1 : -1;
    return show ? 0 : -1;               /* what the game expects to see */
}
static HCURSOR WINAPI hk_SetCursor(HCURSOR c)
{
    if (!g_cursor_ours) { g_game_cursor = c; return g_real_setcursor(c); }
    HCURSOR old = g_game_cursor; g_game_cursor = c; return old;
}
static BOOL WINAPI hk_SetCursorPos(int x, int y) { return g_cursor_ours ? TRUE : g_real_setcursorpos(x, y); }
static BOOL WINAPI hk_ClipCursor(const RECT *r)
{
    if (!g_cursor_ours) return g_real_clipcursor(r);
    g_game_clip_set = true; g_game_clip_null = !r; if (r) g_game_clip = *r;
    return TRUE;
}

static void set_open(bool open)
{
    g_open = open;
    ImGuiIO &io = ImGui::GetIO();
    io.MouseDrawCursor = false;         // real Windows pointer: no frame delay
    if (g_hwnd) PostMessageW(g_hwnd, WM_RL_CURSOR, open, 0);
}

static void devinput_trace(UINT msg, WPARAM wp, LPARAM lp);   /* devinput.cpp */
static SHORT devinput_keystate(int vk, SHORT real);           /* devinput.cpp: posted keys held (development build) */
static LRESULT CALLBACK hk_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    devinput_trace(msg, wp, lp);
    if ((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F4) {   /* Alt+F4 always closes the game, overlay open or not */
        if (msg == WM_SYSKEYDOWN) olog("Alt+F4");
        return CallWindowProcW(g_orig_wndproc, h, msg, wp, lp);
    }
    if (msg == WM_CLOSE) olog("window close asked (WM_CLOSE)");
    if (msg == WM_KEYDOWN && wp == VK_F1 && !(lp & (1 << 30))) { set_open(!g_open); olog(g_open ? "F1: open" : "F1: closed"); return 0; }
    if (msg == WM_KEYUP && wp == VK_F1) return 0;
    if (msg == WM_RL_CURSOR) { cursor_apply(wp != 0 && g_open); return 0; }
    if (g_open) {
        ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp);
        if ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_INPUT)
            return 0;                   // the game gets no keyboard/mouse while the overlay is open
        if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) { g_real_setcursor(LoadCursorA(NULL, IDC_ARROW)); return TRUE; }
    } else if (netpad_blocks_input() &&
               ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_INPUT)) {
        return 0;                       // lockstep session: only the shared inputs may reach the game
    }
    return CallWindowProcW(g_orig_wndproc, h, msg, wp, lp);
}

/* the game also polls the keyboard directly */
typedef SHORT (WINAPI *KeyStateFn)(int);
static KeyStateFn g_real_async, g_real_keystate;
static SHORT WINAPI hk_GetAsyncKeyState(int vk) { return (g_open || netpad_blocks_input()) ? 0 : devinput_keystate(vk, g_real_async(vk)); }
static SHORT WINAPI hk_GetKeyState(int vk) { return (g_open || netpad_blocks_input()) ? 0 : devinput_keystate(vk, g_real_keystate(vk)); }

/* ---------------- controller ----------------
 * L1 + D-pad down + R3 (LB/L1 shoulder, D-pad down, right stick click; same buttons on a DualShock) opens and closes
 * the overlay. While it is open the
 * pads drive the overlay and the game reads them as neutral (connected, nothing pressed): in a LAN co-op/lockstep
 * session netpad.c neutralises only this PC's input, otherwise the hook below does. After closing, the game gets
 * the pads back once every button has been let go, so the closing press never reaches it. */
#define OVERLAY_COMBO (0x0100 | 0x0002 | 0x0080)   /* L1 + D-pad down + R3 */
typedef DWORD (WINAPI *XGetFn)(DWORD, void *);
static XGetFn g_prev_xget;
static volatile bool g_pads_blocked;
static DWORD WINAPI hk_ov_XInputGetState(DWORD user, void *st)
{
    OvPad t = {}; DWORD r;
    if (user == 0 && rl_test_pad(&t)) { memset(st, 0, 16); *(DWORD *)st = GetTickCount(); memcpy((BYTE *)st + 4, &t, 12); r = 0; }
    else r = g_prev_xget ? g_prev_xget(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    { static LONG said; if (user == 0 && t.buttons && !InterlockedExchange(&said, 1)) olog("test pad: the game read a button press"); }
    { static LONG said2; if (!InterlockedExchange(&said2, 1)) olog("XInputGetState: the game polls the pads"); }
    if (r == ERROR_SUCCESS && !netpad_active() &&
        (g_pads_blocked || (*(WORD *)((BYTE *)st + 4) & OVERLAY_COMBO) == OVERLAY_COMBO))   /* the combo is the overlay's */
        memset((BYTE *)st + 4, 0, 12);
    return r;
}

static int hook_xinput(BYTE *base)       /* XInputGetState: by name or ordinal 2, in any xinput*.dll import */
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir->VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); imp->Name; imp++) {
        if (_strnicmp((char *)(base + imp->Name), "xinput", 6) != 0) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            bool hit = IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) ? IMAGE_ORDINAL(names->u1.Ordinal) == 2
                     : !strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, "XInputGetState");
            if (!hit) continue;
            DWORD old;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) return 0;
            g_prev_xget = (XGetFn)iat->u1.Function;      /* the DS4 / LAN co-op hooks when they are installed */
            iat->u1.Function = (ULONG_PTR)hk_ov_XInputGetState;
            VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
            return 1;
        }
    }
    return 0;
}

static void pad_frame()                  /* once per frame, before ImGui::NewFrame */
{
    {   /* Alt+F4 while the overlay is open: the game reads the keyboard as raw input, which the overlay holds back
           while it is open, so the game never sees Alt+F4. Close the window for it (the game quits on WM_CLOSE). */
        static bool was;
        bool now = g_open && GetForegroundWindow() == g_hwnd &&
                   (GetAsyncKeyState(VK_MENU) & 0x8000) && (GetAsyncKeyState(VK_F4) & 0x8000);
        if (now && !was) { olog("Alt+F4 (overlay open): closing the game window"); PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }
        was = now;
    }
    static bool combo_held, hold, was_open, axes_masked;
    static WORD masked;                                         /* buttons held when the overlay opened */
    OvPad p;
    bool have = rl_pad_poll(&p) != 0;
    if (have && !g_pad_seen) g_pad_seen = true;
    bool combo = (p.buttons & OVERLAY_COMBO) == OVERLAY_COMBO;
    if (combo && !combo_held) { set_open(!g_open); olog(g_open ? "pad combo: open" : "pad combo: closed"); if (g_open) g_focus_overlay = true; }
    combo_held = combo;
    bool idle = !p.buttons && p.lt < 30 && p.rt < 30 && abs(p.lx) < 8000 && abs(p.ly) < 8000 && abs(p.rx) < 8000 && abs(p.ry) < 8000;
    if (was_open && !g_open) hold = true;                       /* just closed: wait for everything to be let go */
    if (hold && idle) hold = false;
    if (g_open && !was_open) { masked = p.buttons; axes_masked = !idle; }   /* just opened: what is held now isn't for us */
    masked &= p.buttons;                                        /* a button counts again once it has been let go */
    if (axes_masked && abs(p.lx) < 8000 && abs(p.ly) < 8000 && abs(p.rx) < 8000 && abs(p.ry) < 8000 && p.lt < 30 && p.rt < 30)
        axes_masked = false;
    was_open = g_open;
    bool block = g_open || hold || combo;
    g_pads_blocked = block; rl_pad_block(block);

    ImGuiIO &io = ImGui::GetIO();                               /* feed ImGui (all released while closed) */
    WORD b = g_open ? (WORD)(p.buttons & ~masked) : 0;
    const bool live = g_open && !axes_masked;                   /* sticks and triggers too, until they are back at rest */
    struct { ImGuiKey k; WORD m; } map[] = {
        { ImGuiKey_GamepadFaceDown, 0x1000 }, { ImGuiKey_GamepadFaceRight, 0x2000 }, { ImGuiKey_GamepadFaceLeft, 0x4000 },
        { ImGuiKey_GamepadFaceUp, 0x8000 }, { ImGuiKey_GamepadDpadUp, 0x1 }, { ImGuiKey_GamepadDpadDown, 0x2 },
        { ImGuiKey_GamepadDpadLeft, 0x4 }, { ImGuiKey_GamepadDpadRight, 0x8 }, { ImGuiKey_GamepadStart, 0x10 },
        { ImGuiKey_GamepadBack, 0x20 }, { ImGuiKey_GamepadL1, 0x100 }, { ImGuiKey_GamepadR1, 0x200 } };
    for (auto &e : map) io.AddKeyEvent(e.k, (b & e.m) != 0);
    auto axis = [&](ImGuiKey neg, ImGuiKey pos, SHORT v) {
        float f = live ? v / 32767.0f : 0.0f, dz = 0.3f;
        float n = f < -dz ? (-f - dz) / (1 - dz) : 0, q = f > dz ? (f - dz) / (1 - dz) : 0;
        io.AddKeyAnalogEvent(neg, n > 0, n > 1 ? 1 : n); io.AddKeyAnalogEvent(pos, q > 0, q > 1 ? 1 : q);
    };
    axis(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight, p.lx);
    axis(ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickUp, p.ly);
    axis(ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight, p.rx);
    axis(ImGuiKey_GamepadRStickDown, ImGuiKey_GamepadRStickUp, p.ry);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, live && p.lt > 30, live ? p.lt / 255.0f : 0);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, live && p.rt > 30, live ? p.rt / 255.0f : 0);
}

/* ---------------- Direct3D 9 hooks ---------------- */
typedef IDirect3D9 *(WINAPI *Create9Fn)(UINT);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT (STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static Create9Fn g_real_create9;
static CreateDeviceFn g_real_createdevice;
static PresentFn g_real_present;
static ResetFn g_real_reset;
static IDirect3DDevice9 *g_dev;
static bool g_imgui_ready;

static void patch_vtbl(void **vtbl, int idx, void *fn, void **orig)
{
    DWORD old;
    if (*orig) return;                  // already hooked (shared vtable)
    if (VirtualProtect(&vtbl[idx], sizeof(void *), PAGE_READWRITE, &old)) {
        *orig = vtbl[idx]; vtbl[idx] = fn;
        VirtualProtect(&vtbl[idx], sizeof(void *), old, &old);
    }
}

static void imgui_init(IDirect3DDevice9 *dev)
{
    if (g_imgui_ready || !g_hwnd) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;
    io.LogFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 6;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(dev);
    g_orig_wndproc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)hk_wndproc);
    g_imgui_ready = true;
    olog("ready (F1)");
}

static void on_frame(IDirect3DDevice9 *dev);
static HRESULT STDMETHODCALLTYPE hk_present(IDirect3DDevice9 *dev, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    on_frame(dev);
    return g_real_present(dev, a, b, w, r);
}

/* Direct3D 9Ex (the game asks GetProcAddress for Direct3DCreate9Ex): its device class has its own vtable */
typedef HRESULT (WINAPI *Create9ExFn)(UINT, IDirect3D9Ex **);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceExFn)(IDirect3D9Ex *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *, D3DDISPLAYMODEEX *, IDirect3DDevice9Ex **);
typedef HRESULT (STDMETHODCALLTYPE *PresentExFn)(IDirect3DDevice9Ex *, const RECT *, const RECT *, HWND, const RGNDATA *, DWORD);
typedef HRESULT (STDMETHODCALLTYPE *ResetExFn)(IDirect3DDevice9Ex *, D3DPRESENT_PARAMETERS *, D3DDISPLAYMODEEX *);
static Create9ExFn g_real_create9ex;
static CreateDeviceExFn g_real_createdeviceex;
static CreateDeviceFn g_real_createdevice_ex9;     /* CreateDevice on the 9Ex object (separate vtable) */
static PresentFn g_real_present_ex9, g_real_present_dev;   /* Present on the 9Ex device vtable */
static PresentExFn g_real_presentex;
static ResetFn g_real_reset_ex9;
static ResetExFn g_real_resetex;
static void hook_device(IDirect3DDevice9 *dev, bool ex, HWND w);

static HRESULT STDMETHODCALLTYPE hk_present_ex9(IDirect3DDevice9 *dev, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    on_frame(dev);
    return g_real_present_ex9(dev, a, b, w, r);
}
static HRESULT STDMETHODCALLTYPE hk_presentex(IDirect3DDevice9Ex *dev, const RECT *a, const RECT *b, HWND w, const RGNDATA *r, DWORD fl)
{
    on_frame(dev);
    return g_real_presentex(dev, a, b, w, r, fl);
}
static HRESULT STDMETHODCALLTYPE hk_reset_ex9(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp);
static HRESULT STDMETHODCALLTYPE hk_resetex(IDirect3DDevice9Ex *dev, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *m);

static void on_frame(IDirect3DDevice9 *dev)
{
    if (!g_dev) {                       /* hooked through the shared vtable: adopt the game's device */
        D3DDEVICE_CREATION_PARAMETERS cp;
        if (SUCCEEDED(dev->GetCreationParameters(&cp))) {
            g_dev = dev; g_hwnd = cp.hFocusWindow;
            char m[96]; sprintf_s(m, "adopted device from Present, window %p", (void *)g_hwnd); olog(m);
        }
    }
    if (dev == g_dev) {
        imgui_init(dev);
        if (g_imgui_ready) {
            State s;
            { std::lock_guard<std::mutex> lk(g_mx); s = g_st; }
            if (!g_auto_opened && GetEnvironmentVariableA("RLONLINE_OVERLAY_OPEN", NULL, 0)) {   /* tests */
                g_auto_opened = true; set_open(true);
                if (GetEnvironmentVariableA("RLONLINE_OVERLAY_ABOUT", NULL, 0)) g_about = true;
            }
            read_save_name();
            static bool auto_login_sent;
            if (!auto_login_sent && s.server && g_save_name[0] && rl_online_wanted()) {   /* once per start; not if online was turned down */
                auto_login_sent = true;
                std::string n = g_save_name; post_job([n] { key_login_job(n); });
            }
            /* a new player or new Terms: the overlay opens on the Online tab with the Terms; already accepted: nothing
               shows, the sign-in just happens */
            if (!g_auto_opened && g_need_login) { g_auto_opened = true; g_force_tab = TAB_ONLINE; set_open(true); }
            if (g_close_overlay) { g_close_overlay = false; if (g_open) set_open(false); }
            ImGui_ImplDX9_NewFrame();
            ImGui_ImplWin32_NewFrame();
            pad_frame();
            ImGui::NewFrame();
            draw_ui();
            ImGui::EndFrame();
            ImGui::Render();
            ImDrawData *dd = ImGui::GetDrawData();
            if (dd && dd->CmdLists.Size > 0 && SUCCEEDED(dev->BeginScene())) {
                ImGui_ImplDX9_RenderDrawData(dd);
                dev->EndScene();
            }
        }
    }
    if (dev == g_dev || !g_dev) settings_frame_limit();
}

static void before_reset(IDirect3DDevice9 *dev) { if (g_imgui_ready && dev == g_dev) ImGui_ImplDX9_InvalidateDeviceObjects(); }
static void after_reset(IDirect3DDevice9 *dev, HRESULT hr) { if (g_imgui_ready && dev == g_dev && SUCCEEDED(hr)) ImGui_ImplDX9_CreateDeviceObjects(); }
/* our display settings on Reset too (the game resets on focus/size changes) */
static void adjust_for_device(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *m, bool ex)
{
    IDirect3D9 *d3d = NULL; D3DDEVICE_CREATION_PARAMETERS cp = {};
    dev->GetDirect3D(&d3d); dev->GetCreationParameters(&cp);
    settings_adjust_pp(pp, m, d3d, cp.AdapterOrdinal, ex);
    if (d3d) d3d->Release();
}
static HRESULT STDMETHODCALLTYPE hk_reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{ before_reset(dev); if (pp) adjust_for_device(dev, pp, NULL, false); HRESULT hr = g_real_reset(dev, pp); after_reset(dev, hr); return hr; }
static HRESULT STDMETHODCALLTYPE hk_reset_ex9(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pp)
{
    before_reset(dev);
    D3DPRESENT_PARAMETERS orig = pp ? *pp : D3DPRESENT_PARAMETERS();
    if (pp) adjust_for_device(dev, pp, NULL, true);
    HRESULT hr = g_real_reset_ex9(dev, pp);
    if (FAILED(hr) && pp && memcmp(&orig, pp, sizeof orig)) { olog("Reset with our display settings failed: using the game's"); *pp = orig; hr = g_real_reset_ex9(dev, pp); }
    after_reset(dev, hr); return hr;
}
static HRESULT STDMETHODCALLTYPE hk_resetex(IDirect3DDevice9Ex *dev, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *m)
{
    before_reset(dev);
    D3DPRESENT_PARAMETERS orig = pp ? *pp : D3DPRESENT_PARAMETERS();
    if (pp) adjust_for_device(dev, pp, m, true);
    HRESULT hr = g_real_resetex(dev, pp, m);
    if (FAILED(hr) && pp && memcmp(&orig, pp, sizeof orig)) { olog("ResetEx with our display settings failed: using the game's"); *pp = orig; hr = g_real_resetex(dev, pp, m); }
    after_reset(dev, hr); return hr;
}

static void hook_device(IDirect3DDevice9 *dev, bool ex, HWND w)
{
    void **vt = *(void ***)dev;
    if (!g_dev) { g_dev = dev; g_hwnd = w; }
    if (ex) {
        patch_vtbl(vt, 17, (void *)hk_present_ex9, (void **)&g_real_present_ex9);
        patch_vtbl(vt, 16, (void *)hk_reset_ex9, (void **)&g_real_reset_ex9);
        patch_vtbl(vt, 121, (void *)hk_presentex, (void **)&g_real_presentex);
        patch_vtbl(vt, 132, (void *)hk_resetex, (void **)&g_real_resetex);
    } else {
        patch_vtbl(vt, 17, (void *)hk_present, (void **)&g_real_present);
        patch_vtbl(vt, 16, (void *)hk_reset, (void **)&g_real_reset);
    }
    char m[96]; sprintf_s(m, "Direct3D 9%s device hooked, window %p", ex ? "Ex" : "", (void *)w); olog(m);
}

static HRESULT STDMETHODCALLTYPE hk_createdevice(IDirect3D9 *d3d, UINT ad, D3DDEVTYPE t, HWND focus, DWORD fl,
                                                 D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out)
{
    D3DPRESENT_PARAMETERS orig = pp ? *pp : D3DPRESENT_PARAMETERS();
    settings_adjust_pp(pp, NULL, d3d, ad, false);
    HRESULT hr = g_real_createdevice(d3d, ad, t, focus, fl, pp, out);
    if (FAILED(hr) && pp && memcmp(&orig, pp, sizeof orig)) { olog("CreateDevice with our display settings failed: using the game's"); *pp = orig; hr = g_real_createdevice(d3d, ad, t, focus, fl, pp, out); }
    { char m[96]; sprintf_s(m, "CreateDevice -> 0x%08lx", (unsigned long)hr); olog(m); }
    if (SUCCEEDED(hr) && out && *out && !g_dev) hook_device(*out, false, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_createdevice_ex9(IDirect3D9 *d3d, UINT ad, D3DDEVTYPE t, HWND focus, DWORD fl,
                                                     D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out)
{
    D3DPRESENT_PARAMETERS orig = pp ? *pp : D3DPRESENT_PARAMETERS();
    settings_adjust_pp(pp, NULL, d3d, ad, false);
    HRESULT hr = g_real_createdevice_ex9(d3d, ad, t, focus, fl, pp, out);
    if (FAILED(hr) && pp && memcmp(&orig, pp, sizeof orig)) { olog("CreateDevice with our display settings failed: using the game's"); *pp = orig; hr = g_real_createdevice_ex9(d3d, ad, t, focus, fl, pp, out); }
    { char m[96]; sprintf_s(m, "CreateDevice (9Ex) -> 0x%08lx", (unsigned long)hr); olog(m); }
    if (SUCCEEDED(hr) && out && *out && !g_dev) hook_device(*out, true, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_createdeviceex(IDirect3D9Ex *d3d, UINT ad, D3DDEVTYPE t, HWND focus, DWORD fl,
                                                   D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *mode, IDirect3DDevice9Ex **out)
{
    D3DPRESENT_PARAMETERS orig = pp ? *pp : D3DPRESENT_PARAMETERS();
    D3DDISPLAYMODEEX origm = mode ? *mode : D3DDISPLAYMODEEX();
    settings_adjust_pp(pp, mode, d3d, ad, true);
    HRESULT hr = g_real_createdeviceex(d3d, ad, t, focus, fl, pp, mode, out);
    if (FAILED(hr) && pp && memcmp(&orig, pp, sizeof orig)) {
        olog("CreateDeviceEx with our display settings failed: using the game's");
        *pp = orig; if (mode) *mode = origm; hr = g_real_createdeviceex(d3d, ad, t, focus, fl, pp, mode, out);
    }
    { char m[96]; sprintf_s(m, "CreateDeviceEx -> 0x%08lx", (unsigned long)hr); olog(m); }
    if (SUCCEEDED(hr) && out && *out && !g_dev) hook_device(*out, true, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    return hr;
}

static HRESULT WINAPI hk_Direct3DCreate9Ex(UINT sdk, IDirect3D9Ex **out)
{
    HRESULT hr = g_real_create9ex(sdk, out);
    { char m[80]; sprintf_s(m, "Direct3DCreate9Ex -> 0x%08lx", (unsigned long)hr); olog(m); }
    if (SUCCEEDED(hr) && out && *out) {
        void **vt = *(void ***)*out;
        patch_vtbl(vt, 16, (void *)hk_createdevice_ex9, (void **)&g_real_createdevice_ex9);
        patch_vtbl(vt, 20, (void *)hk_createdeviceex, (void **)&g_real_createdeviceex);
    }
    return hr;
}

static IDirect3D9 *WINAPI hk_Direct3DCreate9(UINT sdk);
/* the game looks Direct3DCreate9Ex up by name */
typedef FARPROC (WINAPI *GetProcFn)(HMODULE, LPCSTR);
static GetProcFn g_real_getproc;
static FARPROC WINAPI hk_GetProcAddress(HMODULE m, LPCSTR name)
{
    FARPROC p = g_real_getproc(m, name);
    if (p && (ULONG_PTR)name > 0xffff) {
        if (!strcmp(name, "Direct3DCreate9Ex")) { g_real_create9ex = (Create9ExFn)p; return (FARPROC)hk_Direct3DCreate9Ex; }
        if (!strcmp(name, "Direct3DCreate9") && !g_real_create9) { g_real_create9 = (Create9Fn)p; return (FARPROC)hk_Direct3DCreate9; }
    }
    return p;
}

static IDirect3D9 *WINAPI hk_Direct3DCreate9(UINT sdk)
{
    IDirect3D9 *d3d = g_real_create9(sdk);
    olog(d3d ? "Direct3DCreate9 called" : "Direct3DCreate9 failed");
    if (d3d) patch_vtbl(*(void ***)d3d, 16, (void *)hk_createdevice, (void **)&g_real_createdevice);
    return d3d;
}

/* Fallback when the import hook never sees CreateDevice: make a throwaway device on a hidden window and patch the
   device vtable that d3d9.dll shares between all its HAL devices, so the game's Present comes through hk_present. */
static void hook_by_dummy_device()
{
    HMODULE d9 = GetModuleHandleW(L"d3d9.dll");
    Create9Fn create = d9 ? (Create9Fn)GetProcAddress(d9, "Direct3DCreate9") : NULL;
    if (!create) { olog("fallback: d3d9.dll not loaded"); return; }
    WNDCLASSW wc = {}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"rlonline_ov_dummy";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 8, 8, NULL, NULL, wc.hInstance, NULL);
    IDirect3D9 *d3d = create(D3D_SDK_VERSION);
    IDirect3DDevice9 *dev = NULL;
    D3DPRESENT_PARAMETERS pp = {}; pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w;
    HRESULT hr = d3d ? d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w,
                                          D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_DISABLE_DRIVER_MANAGEMENT, &pp, &dev) : E_FAIL;
    if (SUCCEEDED(hr) && dev) {
        void **vt = *(void ***)dev;
        if (!g_real_present) patch_vtbl(vt, 17, (void *)hk_present, (void **)&g_real_present);
        if (!g_real_reset) patch_vtbl(vt, 16, (void *)hk_reset, (void **)&g_real_reset);
        olog("fallback: device vtable hooked (Present/Reset)");
        dev->Release();
    } else { char m[80]; sprintf_s(m, "fallback: dummy device failed 0x%08lx", (unsigned long)hr); olog(m); }
    if (d3d) d3d->Release();
    DestroyWindow(w);
}

static DWORD WINAPI fallback_thread(LPVOID)
{
    Sleep(8000);
    if (!g_dev) { olog("no Direct3D device seen after 8 s - using fallback"); hook_by_dummy_device(); }
    return 0;
}

/* ---------------- install ---------------- */
static int hook_import(BYTE *base, const char *dll, const char *name, void *fn, void **real)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir->VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); imp->Name; imp++) {
        if (_stricmp((char *)(base + imp->Name), dll) != 0) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, name) != 0) continue;
            DWORD old;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) return 0;
            *real = (void *)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)fn;
            VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
            return 1;
        }
    }
    return 0;
}
/* Lumline inside this DLL: the game's HTTP + PRUDP, no local server. lumrelay.cpp lives in RE4L1/lumline (the hub's
   lumline/ folder; view-only licence); without it the DLL builds and runs as usual, only without online play. */
#if __has_include("lumrelay.cpp")
#include "lumrelay.cpp"
#define RL_HAVE_LUMRELAY 1
#elif __has_include("../lumline/lumrelay.cpp")
#include "../lumline/lumrelay.cpp"
#define RL_HAVE_LUMRELAY 1
#else
#pragma message("lumrelay.cpp not found: this build has no online play (Lumline)")
#endif
/* the in-DLL relay's view of this PC: the Lumline token, the signed-in player (GET /v1/me, asked again after a
   sign-in change or every 30 s while it fails), the log */
static void dll_server_start()
{
#ifndef RL_HAVE_LUMRELAY
    olog("lumline: this build has no online part (lumrelay.cpp was not included)");
}
#else
    LumRelayHost h;
    h.lumline = [](const char *method, const std::string &path, const std::string &body, const std::string &extra,
                   unsigned tmo, int *status) -> std::string {
        std::string t = lum_token();
        if (t.empty()) { *status = 0; return std::string(); }
        std::wstring m(method, method + strlen(method));
        std::string r = lum_http(m.c_str(), path, body, t, status, extra, tmo);
        SecureZeroMemory(&t[0], t.size());
        return r;
    };
    h.player = [](unsigned *pid, std::string *name) -> bool {
        static std::mutex mx; static std::string nm; static DWORD next;
        std::lock_guard<std::mutex> lk(mx);
        if (lum_token().empty()) return false;
        if (!g_ds_pid && GetTickCount() >= next) {
            int st = 0;
            std::string me = lum_call(L"GET", "/v1/me", "", &st);
            size_t p = me.find("\"pid\":");
            if (st == 200 && p != std::string::npos && me.find("\"need_terms\":true") == std::string::npos) {
                nm = jstr(me, "name"); if (nm.empty()) nm = "Player";
                g_ds_pid = strtoul(me.c_str() + p + 6, NULL, 10);
            } else next = GetTickCount() + 30000;
        }
        if (!g_ds_pid) return false;
        *pid = g_ds_pid; *name = nm;
        return true;
    };
    h.log = [](const std::string &s) { olog(("lumline: " + s).c_str()); };
    wchar_t la[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) return;
    h.dir = std::wstring(la) + L"\\RLOnline";
    lumrelay_start(h);
}
#endif
#include "devinput.cpp"                     /* development build only: background keyboard for tests */
#include "confighost.cpp"                   /* OnlineConfigHost.txt without a file in the game folder */
#include "region.cpp"                       /* the game's own country: US when Windows' region has no flag */

#ifdef RL_PUBLISH
/* version_proxy.c online_install_late: legit Steam game and Ubisoft Connect, before the game's code runs */
extern "C" void overlay_online_late(BYTE *base)
{
    confighost_install(base);
    if (rl_online_wanted()) dll_server_start();
}
#endif
extern "C" void overlay_install(BYTE *base, HMODULE self, const char *logpath, char *report, size_t reportsz)
{
    wchar_t *slash;
    strcpy_s(g_ov_log, logpath);
    GetModuleFileNameW(self, g_ini, MAX_PATH);
    if ((slash = wcsrchr(g_ini, L'\\')) != NULL) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - g_ini), L"enhanced.ini");
    /* Lumline inside this DLL (CLOUD_PLAN section 8), unless the player said no to online in the first-start window */
    if (rl_online_wanted()) dll_server_start();
    int ok = hook_import(base, "d3d9.dll", "Direct3DCreate9", (void *)hk_Direct3DCreate9, (void **)&g_real_create9);
    ok |= hook_import(base, "kernel32.dll", "GetProcAddress", (void *)hk_GetProcAddress, (void **)&g_real_getproc);
    hook_import(base, "user32.dll", "GetAsyncKeyState", (void *)hk_GetAsyncKeyState, (void **)&g_real_async);
    hook_import(base, "user32.dll", "ShowCursor", (void *)hk_ShowCursor, (void **)&g_real_showcursor);
    hook_import(base, "user32.dll", "SetCursor", (void *)hk_SetCursor, (void **)&g_real_setcursor);
    hook_import(base, "user32.dll", "SetCursorPos", (void *)hk_SetCursorPos, (void **)&g_real_setcursorpos);
    hook_import(base, "user32.dll", "ClipCursor", (void *)hk_ClipCursor, (void **)&g_real_clipcursor);
    hook_import(base, "user32.dll", "GetKeyState", (void *)hk_GetKeyState, (void **)&g_real_keystate);
    settings_install(base, g_ini);
    { wchar_t me[MAX_PATH]; GetModuleFileNameW(self, me, MAX_PATH); update_start(g_ini, me, olog); }
    devinput_install(base);                    /* development build + RLONLINE_TEST_BACKGROUND=1 only */
    if (rl_lumline_allowed()) confighost_install(base);   /* online config host: only with Lumline */
    region_install(base);
    int xin = hook_xinput(base);
    if (ok) {
        g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        CloseHandle(CreateThread(NULL, 0, worker, NULL, 0, NULL));
        CloseHandle(CreateThread(NULL, 0, fallback_thread, NULL, 0, NULL));
    }
    sprintf_s(report, reportsz, ok ? "OK   overlay: online/settings overlay on F1 / LB+Down+R3%s\nOK   %s" : "SKIP overlay: Direct3DCreate9 import not found%s (%s)",
              xin ? "" : " (no XInputGetState import: pads not blocked while open)", g_settings_report);
}
