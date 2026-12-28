// Auto update (included by overlay.cpp). Settings tab "Update automatically" = enhanced.ini [update] auto=1 (default on).
//
// About 20 s after the game starts, the release list of RL_UPDATE_REPO on GitHub is read; the newest release that is not a
// pre-release and carries all three files below is used (the repo also has mod pack launcher releases). It must carry
//   rlonline-update.json  {"version": "1.2.3", "build": "publish", "size": n, "sha256": "..."}
//   rlonline-update.sig   ECDSA P-256 signature (64 bytes, r|s) of the SHA-256 of that json, by the project's release key
//   version.dll           the new DLL (size and SHA-256 as in the json)
// Nothing is installed unless the signature matches the public key below, the build matches this one and the version is newer.
// Install: version.dll.new is written next to this DLL, this DLL is renamed to version.dll.old (a loaded DLL may be
// renamed), the new one takes its name. It is used from the next start. Made with tools/make_release.py.
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include "rl_version.h"
#ifndef RL_UPDATE_KEY
#define RL_UPDATE_KEY "update_key.h"
#endif
#include RL_UPDATE_KEY                         /* static const unsigned char k_update_pub[64]: X | Y of the release key */
#define RL_UPDATE_REPO "RE4L1/legends-enhanced"
#ifdef RL_PUBLISH
#define RL_UPDATE_BUILD "publish"
#else
#define RL_UPDATE_BUILD "own"                 /* own build: never replaced by a publishing release */
#endif

static std::mutex g_upd_mx;
static std::string g_update_msg;               /* shown in the welcome message and the Settings tab */
static void upd_say(const std::string &m, void (*logf)(const char *)) { { std::lock_guard<std::mutex> lk(g_upd_mx); g_update_msg = m; } if (logf) logf(("update: " + m).c_str()); }

static bool upd_get(const std::string &url, size_t max, std::string *out, bool allow_http)
{
    URL_COMPONENTSW uc = { sizeof uc }; wchar_t host[256], path[2048];
    std::wstring w(url.begin(), url.end());
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    out->clear();
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) return false;
    bool tls = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!tls && !allow_http) return false;
    HINTERNET ses = WinHttpOpen(L"RLOnline-update/" TEXT(RL_VERSION), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, 10000, 10000, 20000, 60000);
    DWORD pol = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(ses, WINHTTP_OPTION_REDIRECT_POLICY, &pol, sizeof pol);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, NULL, NULL, NULL, tls ? WINHTTP_FLAG_SECURE : 0) : NULL;
    bool ok = false;
    if (req && WinHttpSendRequest(req, L"Accept: application/vnd.github+json, application/octet-stream\r\n", (DWORD)-1L, NULL, 0, 0, 0)
            && WinHttpReceiveResponse(req, NULL)) {
        DWORD code = 0, sz = sizeof code, n = 0, got = 0;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &sz, NULL);
        ok = code == 200;
        while (ok && WinHttpQueryDataAvailable(req, &n) && n) {
            if (out->size() + n > max) { ok = false; break; }
            std::string chunk(n, '\0');
            if (!WinHttpReadData(req, &chunk[0], n, &got) || !got) break;
            out->append(chunk, 0, got);
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

static bool upd_sha256(const std::string &data, unsigned char h[32])
{
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)data.data(), (ULONG)data.size(), h, 32) == 0;
}

static bool upd_signed(const std::string &manifest, const std::string &sig)
{
    unsigned char h[32], blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
    BCRYPT_ECCKEY_BLOB *b = (BCRYPT_ECCKEY_BLOB *)blob; BCRYPT_KEY_HANDLE key = NULL; bool ok = false;
    if (sig.size() != 64 || !upd_sha256(manifest, h)) return false;
    b->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC; b->cbKey = 32;
    memcpy(blob + sizeof *b, k_update_pub, 64);
    if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL, BCRYPT_ECCPUBLIC_BLOB, &key, blob, sizeof blob, 0) == 0) {
        ok = BCryptVerifySignature(key, NULL, h, 32, (PUCHAR)sig.data(), 64, 0) == 0;
        BCryptDestroyKey(key);
    }
    return ok;
}

static std::string upd_field(const std::string &j, const char *key)      /* "key": "text" or "key": 123 */
{
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos || (p = j.find(':', p + k.size())) == std::string::npos) return "";
    p = j.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos) return "";
    if (j[p] == '"') { size_t e = j.find('"', p + 1); return e == std::string::npos ? "" : j.substr(p + 1, e - p - 1); }
    size_t e = j.find_first_not_of("0123456789", p);
    return j.substr(p, e - p);
}

static bool upd_newer(const std::string &a, const std::string &b)          /* a > b, "1.2.3" */
{
    int x[3] = {0}, y[3] = {0};
    if (sscanf_s(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]) < 1 || sscanf_s(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]) < 1) return false;
    for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] > y[i];
    return false;
}

static std::string upd_asset(const std::string &rel, const char *name)   /* browser_download_url ending in /name */
{
    std::string k = "\"browser_download_url\"", want = std::string("/") + name;
    for (size_t p = rel.find(k); p != std::string::npos; p = rel.find(k, p + 1)) {
        size_t q = rel.find('"', rel.find(':', p + k.size()) + 1), e = q == std::string::npos ? q : rel.find('"', q + 1);
        if (e == std::string::npos) break;
        std::string u = rel.substr(q + 1, e - q - 1);
        if (u.size() > want.size() && u.compare(u.size() - want.size(), want.size(), want) == 0) return u;
    }
    return "";
}

/* In a release list (newest first): the newest non-pre-release (a beta DLL: or pre-release) with rlonline-update.json, .sig and version.dll, all three
   from that same release (same download folder). Fills the three URLs; false if there is none. */
static bool upd_pick(const std::string &list, std::string *um, std::string *us, std::string *ud)
{
    const std::string k = "\"browser_download_url\"", tail = "/rlonline-update.json", pre = "\"prerelease\"";
    for (size_t p = list.find(k); p != std::string::npos; p = list.find(k, p + 1)) {
        size_t q = list.find('"', list.find(':', p + k.size()) + 1), e = q == std::string::npos ? q : list.find('"', q + 1);
        if (e == std::string::npos) break;
        std::string u = list.substr(q + 1, e - q - 1);
        if (u.size() <= tail.size() || u.compare(u.size() - tail.size(), tail.size(), tail) != 0) continue;
        size_t f = list.rfind(pre, p);                                   /* this release's own flag comes before its assets */
        if (f != std::string::npos && RL_VERSION_LABEL[0] != 'b') {     /* a beta DLL (b...) takes pre-releases too */
            size_t v = list.find_first_not_of(" \t\r\n", f + pre.size() + 1);   /* skip ':' and spaces */
            if (v != std::string::npos && list.compare(v, 4, "true") == 0) continue;
        }
        std::string dir = u.substr(0, u.size() - tail.size());
        if (list.find('"' + dir + "/rlonline-update.sig\"") == std::string::npos || list.find('"' + dir + "/version.dll\"") == std::string::npos) continue;
        *um = u; *us = dir + "/rlonline-update.sig"; *ud = dir + "/version.dll";
        return true;
    }
    return false;
}

/* the whole check; dll = this DLL's path. Returns a message, "" = nothing new */
static std::string update_check(const std::wstring &dll, void (*logf)(const char *))
{
    char base[512] = "";
    bool test = GetEnvironmentVariableA("RLONLINE_TEST_UPDATE_BASE", base, sizeof base) > 0;   /* tests: a stand-in for GitHub */
    std::string list = test ? std::string(base) + "/releases" : "https://api.github.com/repos/" RL_UPDATE_REPO "/releases?per_page=30";
    std::string rel, man, sig, bin, um, us, ud;
    if (!upd_get(list, 4 << 20, &rel, test)) return "";                         /* no release / offline: quiet */
    if (!upd_pick(rel, &um, &us, &ud)) return "";
    if (!upd_get(um, 16384, &man, test) || !upd_get(us, 1024, &sig, test)) return "";
    if (!upd_signed(man, sig)) { if (logf) logf("update: release not signed with the project's key - ignored"); return ""; }
    std::string ver = upd_field(man, "version"), build = upd_field(man, "build"), want = upd_field(man, "sha256");
    long long size = _atoi64(upd_field(man, "size").c_str());
    if (build != RL_UPDATE_BUILD || !upd_newer(ver, RL_VERSION)) return "";
    if (size <= 0 || size > (16 << 20) || want.size() != 64) return "";
    if (!upd_get(ud, (size_t)size, &bin, test) || (long long)bin.size() != size) return "Update " + ver + " could not be downloaded.";
    unsigned char h[32]; char hex[65];
    if (!upd_sha256(bin, h)) return "";
    for (int i = 0; i < 32; i++) sprintf_s(hex + 2 * i, 3, "%02x", h[i]);
    if (_stricmp(hex, want.c_str()) != 0) return "Update " + ver + " was damaged on the way; not installed.";
    std::wstring nw = dll + L".new", old = dll + L".old";
    HANDLE f = CreateFileW(nw.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    bool wrote = f != INVALID_HANDLE_VALUE && WriteFile(f, bin.data(), (DWORD)bin.size(), &w, NULL) && w == bin.size();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!wrote) { DeleteFileW(nw.c_str()); return "Update " + ver + " could not be saved in the game folder."; }
    DeleteFileW(old.c_str());
    if (!MoveFileExW(dll.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(nw.c_str()); return "Update " + ver + " could not be installed."; }
    if (!MoveFileExW(nw.c_str(), dll.c_str(), 0)) { MoveFileExW(old.c_str(), dll.c_str(), 0); DeleteFileW(nw.c_str()); return "Update " + ver + " could not be installed."; }
    return "Updated to version " + ver + ": it is used from the next start.";
}

static wchar_t g_upd_dll[MAX_PATH];
static void (*g_upd_log)(const char *);
static DWORD WINAPI update_thread(LPVOID)
{
    Sleep(GetEnvironmentVariableA("RLONLINE_TEST_UPDATE_BASE", NULL, 0) ? 500 : 20000);   /* after the start-up */
    std::string m = update_check(g_upd_dll, g_upd_log);
    if (!m.empty()) upd_say(m, g_upd_log);
    return 0;
}
/* ini: enhanced.ini; dll: this DLL's path */
static void update_start(const wchar_t *ini, const wchar_t *dll, void (*logf)(const char *))
{
    wchar_t old[MAX_PATH + 8];
    swprintf_s(old, L"%s.old", dll); DeleteFileW(old);                  /* the one an update replaced last time */
    if (!GetPrivateProfileIntW(L"update", L"auto", 1, ini)) { if (logf) logf("update: automatic updates are off"); return; }
    wcscpy_s(g_upd_dll, dll); g_upd_log = logf;
    CloseHandle(CreateThread(NULL, 0, update_thread, NULL, 0, NULL));
}
