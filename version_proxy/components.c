/* components.c - what version.dll downloads at its startup prompt, from its repository's releases:
 *   legendary-upgrade   RE4L1/legendary-upgrade  Legendary Upgrade's patch set -> <.rl-server>\pack (installed by rcplib.cpp)
 * A release carries <name>.json {"component", "version", "file", "size", "sha256"}, <name>.sig (ECDSA P-256 over the
 * SHA-256 of the json, the project's release key: the same key and check as the DLL's own auto update) and <name>.pak
 * (an RLPK bundle, tools/make_component.py). Nothing is installed unless the signature is valid, the json names this
 * component, the version is newer than the installed one and the .pak matches its size and SHA-256: a repository
 * that was taken over or replaced cannot push anything else.
 * The files come from https://github.com/<repo>/releases/latest/download/<file>, or, for testing and while the
 * repositories are private, from a folder: enhanced.ini [components] source=<folder> (<folder>\<name>.json, .sig,
 * .pak; the signature is checked the same way). Installed versions: <.rl-server>\components.ini.
 * Included by server_boot.c (uses g_dir, g_ini, blog, wpath, mkdirs, write_file, ui_progress).
 */
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include "rl_version.h"
#include "update_key.h"        /* k_update_pub: X | Y of the release key */

typedef struct { const char *name; const wchar_t *wname; const wchar_t *repo; } component;
static const component COMP_PACK = { "legendary-upgrade", L"legendary-upgrade", L"RE4L1/legendary-upgrade" };

/* ---- HTTPS GET into memory (small files) or a file; redirects are followed */
static int http_get(const wchar_t *url, DWORD max, BYTE **out, DWORD *outn)
{
    URL_COMPONENTSW uc = { sizeof uc }; wchar_t host[256], path[1024];
    HINTERNET ses = NULL, con = NULL, req = NULL; DWORD st = 0, sl = sizeof st, got = 0, n = 0; BYTE *b = NULL; int ok = 0;
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 1024;
    *out = NULL; *outn = 0;
    if (!WinHttpCrackUrl(url, 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return 0;
    ses = WinHttpOpen(L"Legends-Enhanced/" TEXT(RL_VERSION), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (ses) { WinHttpSetTimeouts(ses, 8000, 8000, 15000, 30000); con = WinHttpConnect(ses, host, uc.nPort, 0); }
    if (con) req = WinHttpOpenRequest(con, L"GET", path, NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!req || !WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(req, NULL)) goto done;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &st, &sl, NULL);
    if (st != 200) { blog("download %ls: HTTP %lu", url, st); goto done; }
    b = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max + 1);
    if (!b) goto done;
    while (WinHttpReadData(req, b + n, max + 1 - n, &got) && got) { n += got; if (n > max) goto done; }
    *out = b; *outn = n; b = NULL; ok = 1;
done:
    if (b) HeapFree(GetProcessHeap(), 0, b);
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    return ok;
}
static int read_small(const wchar_t *p, DWORD max, BYTE **out, DWORD *outn)
{
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); DWORD sz, got = 0;
    *out = NULL; *outn = 0;
    if (f == INVALID_HANDLE_VALUE) return 0;
    sz = GetFileSize(f, NULL);
    if (sz <= max && (*out = (BYTE *)HeapAlloc(GetProcessHeap(), 0, sz + 1)) != NULL && ReadFile(f, *out, sz, &got, NULL) && got == sz) *outn = sz;
    else { if (*out) HeapFree(GetProcessHeap(), 0, *out); *out = NULL; }
    CloseHandle(f);
    return *out != NULL;
}
/* <name> of a component release: from the source folder or GitHub */
static int comp_get(const component *c, const wchar_t *ext, DWORD max, BYTE **out, DWORD *outn)
{
    wchar_t src[MAX_PATH] = L"", p[MAX_PATH + 64], url[300];
    GetPrivateProfileStringW(L"components", L"source", L"", src, MAX_PATH, g_ini);
    if (src[0]) { swprintf_s(p, MAX_PATH + 64, L"%s\\%s%s", src, c->wname, ext); return read_small(p, max, out, outn); }
    swprintf_s(url, 300, L"https://github.com/%s/releases/latest/download/%s%s", c->repo, c->wname, ext);
    return http_get(url, max, out, outn);
}

/* ---- checks */
static int sha256_of(const BYTE *d, DWORD n, BYTE h[32])
{
    BCRYPT_ALG_HANDLE a = NULL; int ok;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, NULL, 0)) return 0;
    ok = BCryptHash(a, NULL, 0, (PUCHAR)d, n, h, 32) == 0;
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}
static int sig_ok(const BYTE *json, DWORD n, const BYTE *sig, DWORD sn)
{
    BYTE h[32], blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64]; BCRYPT_ECCKEY_BLOB *b = (BCRYPT_ECCKEY_BLOB *)blob;
    BCRYPT_ALG_HANDLE a = NULL; BCRYPT_KEY_HANDLE k = NULL; int ok = 0;
    if (sn != 64 || !sha256_of(json, n, h)) return 0;
    b->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC; b->cbKey = 32; memcpy(blob + sizeof *b, k_update_pub, 64);
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0)) return 0;
    if (BCryptImportKeyPair(a, NULL, BCRYPT_ECCPUBLIC_BLOB, &k, blob, sizeof blob, 0) == 0) {
        ok = BCryptVerifySignature(k, NULL, h, 32, (PUCHAR)sig, 64, 0) == 0;
        BCryptDestroyKey(k);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}
/* "key": "value" (the json is ours: one level, no escapes) */
static int json_str(const char *j, const char *key, char *out, size_t n)
{
    char pat[64]; const char *p, *q;
    sprintf_s(pat, sizeof pat, "\"%s\"", key);
    if (!(p = strstr(j, pat))) return 0;
    p += strlen(pat); while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p == '"') { p++; if (!(q = strchr(p, '"'))) return 0; }
    else { q = p; while (*q >= '0' && *q <= '9') q++; }
    if ((size_t)(q - p) >= n) return 0;
    memcpy(out, p, q - p); out[q - p] = 0; return 1;
}
static int ver_cmp(const char *a, const char *b)
{
    while (*a || *b) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if (!*a && !*b) break;
        if ((*a && (*a < '0' || *a > '9')) || (*b && (*b < '0' || *b > '9'))) break;
    }
    return 0;
}
static void installed_version(const component *c, char *out, size_t n)
{
    wchar_t p[MAX_PATH], w[32] = L"";
    wpath(p, g_dir, L"components.ini");
    GetPrivateProfileStringW(c->wname, L"version", L"", w, 32, p);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL);
}
static void set_installed_version(const component *c, const char *v)
{
    wchar_t p[MAX_PATH], w[32];
    wpath(p, g_dir, L"components.ini");
    MultiByteToWideChar(CP_UTF8, 0, v, -1, w, 32);
    WritePrivateProfileStringW(c->wname, L"version", w, p);
}

/* ---- RLPK bundle -> folder (flags 1 = program file, replaced; 0 = starting data, kept if present) */
static int rlpk_unpack(const BYTE *p, DWORD size, const wchar_t *dir)
{
    const BYTE *end = p + size; DWORD count, i; int failed = 0, wrote = 0, kept = 0;
    if (size < 40 || memcmp(p, "RLPK", 4)) return 0;
    count = *(const DWORD *)(p + 36); p += 40;
    mkdirs(dir);
    for (i = 0; i < count; i++) {
        WORD nlen; char name[MAX_PATH]; BYTE flags; DWORD dsize; wchar_t wname[MAX_PATH], full[MAX_PATH], *sl;
        if (p + 2 > end) { failed++; break; }
        nlen = *(const WORD *)p;
        if (p + 2 + nlen + 5 > end || nlen >= MAX_PATH) { failed++; break; }
        memcpy(name, p + 2, nlen); name[nlen] = 0; p += 2 + nlen;
        flags = *p; dsize = *(const DWORD *)(p + 1); p += 5;
        if (dsize > (DWORD)(end - p) || strstr(name, "..") || name[0] == '\\' || name[0] == '/' || strchr(name, ':')) { failed++; break; }
        MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, MAX_PATH);
        wpath(full, dir, wname);
        if ((sl = wcsrchr(full, L'\\')) != NULL) { *sl = 0; mkdirs(full); *sl = L'\\'; }
        if (!(flags & 1) && wexists(full)) kept++;
        else if (write_file(full, p, dsize)) wrote++;
        else { failed++; blog("could not write %s (error %lu, file in use?)", name, GetLastError()); }
        p += dsize;
    }
    blog("unpacked %lu files: %d written, %d kept, %d failed", count, wrote, kept, failed);
    return !failed;
}

/* Fetch the newest signed release of c; installs it if it is newer than what is there.
   Returns 1 installed now, 0 nothing newer / not reachable, -1 refused or failed. ver_out: the version now installed.
   check_only: nothing is downloaded but the signed release note; returns 2 when a newer version is there (ver_out:
   that version). */
static int comp_update_ex(const component *c, const wchar_t *dest, char *ver_out, size_t vn, int check_only)
{
    BYTE *js = NULL, *sig = NULL, *pak = NULL, h[32]; DWORD jn = 0, sn = 0, pn = 0; int rc = 0;
    char j[1024], comp[64], ver[32], file[96], size[24], sha[80], have[32], hex[65]; int i;
    installed_version(c, have, sizeof have);
    if (ver_out) strcpy_s(ver_out, vn, have);
    if (!comp_get(c, L".json", 1000, &js, &jn) || !comp_get(c, L".sig", 64, &sig, &sn)) { blog("%s: no release reachable", c->name); goto done; }
    if (!sig_ok(js, jn, sig, sn)) { blog("%s: release refused (signature does not match the release key)", c->name); rc = -1; goto done; }
    memcpy(j, js, jn); j[jn] = 0;
    if (!json_str(j, "component", comp, sizeof comp) || strcmp(comp, c->name) || !json_str(j, "version", ver, sizeof ver) ||
        !json_str(j, "file", file, sizeof file) || !json_str(j, "size", size, sizeof size) || !json_str(j, "sha256", sha, sizeof sha)) {
        blog("%s: release refused (it is not a %s release)", c->name, c->name); rc = -1; goto done;
    }
    if (have[0] && ver_cmp(ver, have) <= 0) { blog("%s %s is up to date", c->name, have); goto done; }
    if (check_only) { blog("%s: %s is available (have %s)", c->name, ver, have[0] ? have : "none"); if (ver_out) strcpy_s(ver_out, vn, ver); rc = 2; goto done; }
    blog("%s: installing %s (had %s)", c->name, ver, have[0] ? have : "none");
    if (!comp_get(c, L".pak", 64u << 20, &pak, &pn) || pn != (DWORD)strtoul(size, NULL, 10) || !sha256_of(pak, pn, h)) {
        blog("%s: download failed", c->name); rc = -1; goto done;
    }
    for (i = 0; i < 32; i++) sprintf_s(hex + 2 * i, 3, "%02x", h[i]);
    if (_stricmp(hex, sha)) { blog("%s: the download does not match the signed SHA-256", c->name); rc = -1; goto done; }
    if (!rlpk_unpack(pak, pn, dest)) { blog("%s: could not unpack", c->name); rc = -1; goto done; }
    set_installed_version(c, ver);
    if (ver_out) strcpy_s(ver_out, vn, ver);
    rc = 1;
done:
    if (js) HeapFree(GetProcessHeap(), 0, js);
    if (sig) HeapFree(GetProcessHeap(), 0, sig);
    if (pak) HeapFree(GetProcessHeap(), 0, pak);
    return rc;
}

static int comp_update(const component *c, const wchar_t *dest, char *ver_out, size_t vn)
{ return comp_update_ex(c, dest, ver_out, vn, 0); }

