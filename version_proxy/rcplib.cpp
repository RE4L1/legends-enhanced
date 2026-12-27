/* rcplib.cpp - Legendary Upgrade without Python or PowerShell: the mod pack is rebuilt from its GameBanana downloads and
 * a small signed patch set, then installed into the game's Rayman Control Panel mod library (<game>\.rcp_mods).
 *
 * The library part is a line-by-line port of modpack_rebuild/tools/rcp_library.py and writes the same files the same
 * way (IPKs, secure_fat.gf, localisation.loc8, file_history, mods.json, file_history.json, rlpack.json, the
 * rlpack_commit.json journal, CRLF line endings as Python's text mode writes them), so either one can take over a
 * library the other made. The rebuild part follows modpack_rebuild/tools/emit_patches.py (pack_manifest.tsv,
 * pack_patches.bin): every file of the pack is checked against its SHA-256 before anything is installed.
 *
 * C entry points (server_boot.c, overlay):
 *   int rl_pack_install(game, pack_dir, cache_dir, say, err, errn)    rebuild + install; 0 = done
 *   int rl_lib_run(game, cmd, pending, say, err, errn)                 "apply" | "check" | "recover" | "uninstall"
 *       returns 0 = done/matches, 3 = check: the game files differ, 1 = failed (err holds the reason)
 * say(): one line of progress (UTF-8), may be NULL. Included by overlay.cpp; also builds alone (tests/rcplib).
 */
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <memory>
#include <functional>
#include "jsonv.h"
#include "unpack.c"
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace rcp {

typedef std::string S;
struct Fail { S msg; };
static void (*g_say)(const char *);
/* steps for the progress window: "5/16 steps completed - <what is happening>" */
static int g_steps, g_done, g_started;
static void say(const S &m)
{
    if (!g_say) return;
    if (!g_steps) { g_say(m.c_str()); return; }
    if (g_done > g_steps) g_steps = g_done;
    S o = std::to_string(g_done) + "/" + std::to_string(g_steps) + " steps completed - " + m;
    g_say(o.c_str());
}
static void step(const S &m) { if (g_started) g_done++; g_started = 1; say(m); }
static void steps_finished(const S &m) { if (g_steps) { g_done = g_steps; g_started = 0; } say(m); }
[[noreturn]] static void fail(const S &m) { throw Fail{ m }; }

static const char *PACK_PREFIX = "RLMergedPack.";
static const char *OLD_PACK_IDS[] = { "RaymanLegends.MergedPack.Local" };
static const char *LIB = ".rcp_mods";
static const char *LOC8 = "EngineData\\Localisation\\localisation.loc8";
static const struct { unsigned id; const char *name; } LOC_LANG[] = {
    { 0, "en-US" }, { 1, "fr-FR" }, { 3, "de-DE" }, { 4, "es-ES" }, { 5, "it-IT" }, { 10, "pl-PL" }, { 11, "ru-RU" },
    { 12, "nl-NL" }, { 13, "da-DK" }, { 14, "nb-NO" }, { 15, "sv-SE" }, { 16, "fi-FI" }, { 17, "pt-BR" } };
static const uint64_t NEW_TS = 0x01D9000000000000ULL;
static const char *KNOWN_ONLY[] = { "deltas", "bakesale-resources", "30th-dos-music" };   /* known, not supported */

/* ---------------------------------------------------------------- strings, paths, files */
static std::wstring wide(const S &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w((size_t)n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
static S utf8(const std::wstring &w)
{
    if (w.empty()) return S();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    S s((size_t)n, '\0'); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}
static S lower(S s) { for (auto &c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a'); return s; }
static S upper(S s) { for (auto &c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A'); return s; }
static S repl(S s, char a, char b) { for (auto &c : s) if (c == a) c = b; return s; }
static S strip(const S &s, const char *chars = " \t\r\n\f\v")
{
    size_t a = s.find_first_not_of(chars); if (a == S::npos) return S();
    size_t b = s.find_last_not_of(chars); return s.substr(a, b - a + 1);
}
static bool starts(const S &s, const S &p) { return s.compare(0, p.size(), p) == 0; }
static bool ends(const S &s, const S &p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
static S norm(const S &p) { return strip(lower(repl(p, '\\', '/')), "/"); }
static S J(const S &a, const S &b) { if (a.empty()) return b; return a.back() == '\\' ? a + b : a + "\\" + b; }
static S basename(const S &p) { size_t i = p.find_last_of("\\/"); return i == S::npos ? p : p.substr(i + 1); }
static S dirname(const S &p) { size_t i = p.find_last_of("\\/"); return i == S::npos ? S() : p.substr(0, i); }
/* \\?\ form for every Windows call: file_history paths can pass MAX_PATH */
static std::wstring W(const S &p)
{
    std::wstring w = wide(repl(p, '/', '\\'));
    if (w.size() > 2 && w[1] == L':' && w[2] == L'\\') return L"\\\\?\\" + w;
    return w;
}
static DWORD attrs(const S &p) { return GetFileAttributesW(W(p).c_str()); }
static bool exists(const S &p) { return attrs(p) != INVALID_FILE_ATTRIBUTES; }
static bool isdir(const S &p) { DWORD a = attrs(p); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static bool isfile(const S &p) { DWORD a = attrs(p); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static uint64_t fsize(const S &p)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(W(p).c_str(), GetFileExInfoStandard, &d)) fail("cannot read " + p);
    return (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
}
static long long mtime(const S &p)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(W(p).c_str(), GetFileExInfoStandard, &d)) return 0;
    uint64_t t = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
    return (long long)(t / 10000000ULL) - 11644473600LL;
}
static void mkdirs(const S &d)
{
    if (d.empty() || isdir(d)) return;
    mkdirs(dirname(d));
    if (!CreateDirectoryW(W(d).c_str(), NULL) && GetLastError() != ERROR_ALREADY_EXISTS) fail("cannot make the folder " + d);
}
static S read_all(const S &p)
{
    HANDLE f = CreateFileW(W(p).c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) fail("cannot open " + p);
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    if (sz.QuadPart > (512LL << 20)) { CloseHandle(f); fail(p + " is too large to read at once"); }
    S d((size_t)sz.QuadPart, '\0'); DWORD got = 0; size_t o = 0;
    while (o < d.size() && ReadFile(f, &d[o], (DWORD)std::min<size_t>(d.size() - o, 1 << 24), &got, NULL) && got) o += got;
    CloseHandle(f);
    if (o != d.size()) fail("cannot read " + p);
    return d;
}
static void write_all(const S &p, const S &d)
{
    HANDLE f = CreateFileW(W(p).c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) fail("cannot write " + p);
    size_t o = 0; DWORD put = 0;
    while (o < d.size() && WriteFile(f, d.data() + o, (DWORD)std::min<size_t>(d.size() - o, 1 << 24), &put, NULL) && put) o += put;
    CloseHandle(f);
    if (o != d.size()) fail("cannot write " + p + " (disk full?)");
}
static S crlf(const S &t) { S o; o.reserve(t.size() + t.size() / 16); for (char c : t) { if (c == '\n') o += '\r'; o += c; } return o; }
static void write_text(const S &p, const S &t) { write_all(p, crlf(t)); }      /* Python open(p, 'w') on Windows */
static void remove_file(const S &p)
{
    if (!DeleteFileW(W(p).c_str())) {
        SetFileAttributesW(W(p).c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(W(p).c_str()) && exists(p)) fail("cannot delete " + p);
    }
}
static void replace_file(const S &a, const S &b)     /* os.replace */
{
    if (!MoveFileExW(W(a).c_str(), W(b).c_str(), MOVEFILE_REPLACE_EXISTING)) fail("cannot move " + a + " to " + b + " (" + std::to_string(GetLastError()) + ")");
}
static void copy_file(const S &a, const S &b) { if (!CopyFileW(W(a).c_str(), W(b).c_str(), FALSE)) fail("cannot copy " + a); }
struct DirEnt { S name; bool dir; };
static std::vector<DirEnt> listdir(const S &d)
{
    std::vector<DirEnt> out; WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((W(d) + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        out.push_back({ utf8(fd.cFileName), (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}
static void rmtree(const S &d)
{
    for (auto &e : listdir(d)) { if (e.dir) rmtree(J(d, e.name)); else remove_file(J(d, e.name)); }
    if (!RemoveDirectoryW(W(d).c_str()) && isdir(d)) fail("cannot delete the folder " + d);
}
/* every file below d: paths relative to d with '\' */
static void walk(const S &d, std::vector<S> &out, const S &rel = S())
{
    for (auto &e : listdir(d)) {
        S r = rel.empty() ? e.name : rel + "\\" + e.name;
        if (e.dir) walk(J(d, e.name), out, r); else out.push_back(r);
    }
}
static void move_tree(const S &a, const S &b) { if (!MoveFileExW(W(a).c_str(), W(b).c_str(), 0)) fail("cannot move " + a + " to " + b); }
static void copy_tree(const S &a, const S &b)     /* shutil.copytree (keeps file times, as copy2 does) */
{
    mkdirs(b);
    for (auto &e : listdir(a)) { if (e.dir) copy_tree(J(a, e.name), J(b, e.name)); else copy_file(J(a, e.name), J(b, e.name)); }
}
static void link_or_copy(const S &a, const S &b)
{
    mkdirs(dirname(b));
    if (!CreateHardLinkW(W(b).c_str(), W(a).c_str(), NULL)) copy_file(a, b);
}
static uint64_t free_bytes(const S &p)
{
    ULARGE_INTEGER fr; std::wstring w = W(p); if (w.back() != L'\\') w += L'\\';
    return GetDiskFreeSpaceExW(w.c_str(), &fr, NULL, NULL) ? fr.QuadPart : ~0ULL;
}
static void set_hidden(const S &p) { DWORD a = attrs(p); if (a != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(W(p).c_str(), a | FILE_ATTRIBUTE_HIDDEN); }
static std::vector<S> splitlines(const S &t)
{
    std::vector<S> out; size_t i = 0, n = t.size();
    while (i < n) {
        size_t j = i; while (j < n && t[j] != '\n' && t[j] != '\r') j++;
        out.push_back(t.substr(i, j - i));
        if (j < n && t[j] == '\r' && j + 1 < n && t[j + 1] == '\n') j++;
        i = j + 1;
    }
    return out;
}
static S read_text(const S &p) { S d = read_all(p); return starts(d, "\xEF\xBB\xBF") ? d.substr(3) : d; }   /* utf-8-sig */

/* ---------------------------------------------------------------- SHA-256 */
struct Sha {
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE h = NULL;
    Sha() { if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) || BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0)) fail("SHA-256 unavailable"); }
    ~Sha() { if (h) BCryptDestroyHash(h); if (alg) BCryptCloseAlgorithmProvider(alg, 0); }
    void add(const void *p, size_t n) { while (n) { ULONG k = (ULONG)std::min<size_t>(n, 1u << 30); BCryptHashData(h, (PUCHAR)p, k, 0); p = (const char *)p + k; n -= k; } }
    S hex() { UCHAR d[32]; BCryptFinishHash(h, d, 32, 0); static const char *x = "0123456789abcdef"; S o; for (int i = 0; i < 32; i++) { o += x[d[i] >> 4]; o += x[d[i] & 15]; } return o; }
};
static S sha_file(const S &p)
{
    HANDLE f = CreateFileW(W(p).c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return S();
    Sha s; std::vector<char> b(1 << 20); DWORD got = 0;
    while (ReadFile(f, b.data(), (DWORD)b.size(), &got, NULL) && got) s.add(b.data(), got);
    CloseHandle(f);
    return s.hex();
}
static S sha_mem(const S &d) { Sha s; s.add(d.data(), d.size()); return s.hex(); }

/* ---------------------------------------------------------------- an ordered dict (Python dict semantics) */
template <class V> struct ODict {
    std::vector<std::pair<S, V>> items; std::vector<char> dead; std::map<S, size_t> idx;
    V *get(const S &k) { auto it = idx.find(k); return it == idx.end() ? nullptr : &items[it->second].second; }
    const V *get(const S &k) const { auto it = idx.find(k); return it == idx.end() ? nullptr : &items[it->second].second; }
    bool has(const S &k) const { return idx.count(k) != 0; }
    void set(const S &k, const V &v)          /* keeps an existing key's place */
    {
        auto it = idx.find(k);
        if (it != idx.end()) { items[it->second].second = v; return; }
        idx[k] = items.size(); items.emplace_back(k, v); dead.push_back(0);
    }
    void pop(const S &k) { auto it = idx.find(k); if (it == idx.end()) return; dead[it->second] = 1; idx.erase(it); }
    template <class F> void each(F f) const { for (size_t i = 0; i < items.size(); i++) if (!dead[i]) f(items[i].first, items[i].second); }
    std::vector<S> sorted_keys() const { std::vector<S> k; for (auto &p : idx) k.push_back(p.first); return k; }   /* std::map order */
    size_t size() const { return idx.size(); }
};
/* fkey(loc, inner): (norm(loc), norm(inner)); '\x01' sorts before every path character, so the string order is the tuple order */
static S fkey(const S &loc, const S &inner) { return norm(loc) + '\x01' + norm(inner); }
static S fk_loc(const S &k) { return k.substr(0, k.find('\x01')); }
static S hist_key(const S &loc, const S &inner) { S i = repl(inner, '/', '\\'); return loc.empty() ? i : loc + ":UBIART_IPK:" + i; }
static void parse_hist_key(const S &k, S &loc, S &inner)
{
    size_t a = k.find(':'), b = a == S::npos ? S::npos : k.find(':', a + 1);
    if (b == S::npos) { loc.clear(); inner = k; return; }
    loc = k.substr(0, a); inner = k.substr(b + 1);
}
static S hist_file(const S &root, const S &loc, const S &inner)
{
    S p = root;
    if (!loc.empty()) p = J(p, repl(loc, '/', '\\'));
    return J(p, repl(inner, '/', '\\'));
}

/* ---------------------------------------------------------------- IPK / secure_fat.gf */
static inline uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint64_t be64(const unsigned char *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void put32(S &o, uint32_t v) { char b[4] = { (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v }; o.append(b, 4); }
static void put64(S &o, uint64_t v) { put32(o, (uint32_t)(v >> 32)); put32(o, (uint32_t)v); }
static void put16(S &o, uint32_t v) { char b[2] = { (char)(v >> 8), (char)v }; o.append(b, 2); }
static void s32(S &o, const S &s) { put32(o, (uint32_t)s.size()); o += s; }

static void lk_mix(uint32_t &a, uint32_t &b, uint32_t &c)
{
    a -= b; a -= c; a ^= c >> 13; b -= c; b -= a; b ^= a << 8; c -= a; c -= b; c ^= b >> 13;
    a -= b; a -= c; a ^= c >> 12; b -= c; b -= a; b ^= a << 16; c -= a; c -= b; c ^= b >> 5;
    a -= b; a -= c; a ^= c >> 3; b -= c; b -= a; b ^= a << 10; c -= a; c -= b; c ^= b >> 15;
}
static uint32_t path_crc(const S &path)   /* Jenkins lookup2 of the upper-case path, seed 0 */
{
    S k = upper(path); uint32_t a = 0x9E3779B9u, b = a, c = 0; size_t i = 0, n = k.size();
    auto le = [&](size_t o) { const unsigned char *p = (const unsigned char *)k.data() + o; return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
    while (n - i >= 12) { a += le(i); b += le(i + 4); c += le(i + 8); lk_mix(a, b, c); i += 12; }
    unsigned char t[12] = { 0 }; memcpy(t, k.data() + i, n - i);
    c += (uint32_t)n;
    a += (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
    b += (uint32_t)t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
    c += ((uint32_t)t[8] | (uint32_t)t[9] << 8 | (uint32_t)t[10] << 16) << 8;
    lk_mix(a, b, c);
    return c;
}

struct Ent { uint32_t size = 0, csize = 0; uint64_t ts = 0, off = 0, newoff = 0; S dir, name; uint32_t crc = 0, flag = 0; S src; bool has_src = false; };
struct Ipk { S hdr; uint64_t base = 0; std::vector<Ent> ents; };

struct File {     /* Win32 file with 64-bit offsets */
    HANDLE h = INVALID_HANDLE_VALUE;
    File(const S &p, bool wr) { h = CreateFileW(W(p).c_str(), wr ? GENERIC_WRITE : GENERIC_READ, wr ? 0 : FILE_SHARE_READ, NULL, wr ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) fail((wr ? "cannot write " : "cannot open ") + p); }
    ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    void seek(uint64_t o) { LARGE_INTEGER l; l.QuadPart = (LONGLONG)o; SetFilePointerEx(h, l, NULL, FILE_BEGIN); }
    void read(void *p, size_t n) { char *q = (char *)p; DWORD got; while (n) { if (!ReadFile(h, q, (DWORD)std::min<size_t>(n, 1 << 24), &got, NULL) || !got) fail("read error (truncated file?)"); q += got; n -= got; } }
    void write(const void *p, size_t n) { const char *q = (const char *)p; DWORD put; while (n) { if (!WriteFile(h, q, (DWORD)std::min<size_t>(n, 1 << 24), &put, NULL) || !put) fail("write error (disk full?)"); q += put; n -= put; } }
};

static Ipk read_ipk(const S &path)
{
    Ipk r; File f(path, false); unsigned char h[0x30];
    f.read(h, 0x30);
    if (be32(h) != 0x50EC12BA || be32(h + 4) != 5) fail(path + ": not a version 5 IPK");
    r.hdr.assign((char *)h, 0x30); r.base = be32(h + 0x0C);
    uint32_t n = be32(h + 0x2C);
    std::vector<unsigned char> tab((size_t)(r.base - 0x30)); f.read(tab.data(), tab.size());
    size_t o = 0; auto need = [&](size_t k) { if (o + k > tab.size()) fail(path + ": damaged table"); };
    r.ents.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        Ent e; need(28);
        if (be32(&tab[o]) != 1) fail(path + ": entry with " + std::to_string(be32(&tab[o])) + " offsets");
        e.size = be32(&tab[o + 4]); e.csize = be32(&tab[o + 8]); e.ts = be64(&tab[o + 12]); e.off = be64(&tab[o + 20]); o += 28;
        need(4); uint32_t ld = be32(&tab[o]); o += 4; need(ld); e.dir.assign((char *)&tab[o], ld); o += ld;
        need(4); uint32_t ln = be32(&tab[o]); o += 4; need(ln); e.name.assign((char *)&tab[o], ln); o += ln;
        need(8); e.crc = be32(&tab[o]); e.flag = be32(&tab[o + 4]); o += 8;
        r.ents.push_back(std::move(e));
    }
    return r;
}
static S entry_bytes(File &f, uint64_t base, const Ent &e)
{
    S raw(e.csize ? e.csize : e.size, '\0'); f.seek(base + e.off); if (!raw.empty()) f.read(&raw[0], raw.size());
    if (!e.csize) return raw;
    S out(e.size, '\0');
    if (up_inflate((const uint8_t *)raw.data(), raw.size(), (uint8_t *)&out[0], out.size(), 1)) fail("a compressed IPK entry is damaged: " + e.dir + e.name);
    return out;
}
static void write_ipk(const Ipk &src_ipk, const S &src_path, std::vector<Ent> &ents, const S &out_path)
{
    uint64_t off = 0;
    for (auto &e : ents) {
        if (e.has_src) { uint64_t s = fsize(e.src); if (s > 0xFFFFFFFFu) fail(e.src + " is over 4 GB"); e.size = (uint32_t)s; e.csize = 0; }
        e.newoff = off; off += e.csize ? e.csize : e.size;
    }
    S tab;
    for (auto &e : ents) { put32(tab, 1); put32(tab, e.size); put32(tab, e.csize); put64(tab, e.ts); put64(tab, e.newoff); s32(tab, e.dir); s32(tab, e.name); put32(tab, e.crc); put32(tab, e.flag); }
    S h = src_ipk.hdr; uint32_t nb = (uint32_t)(0x30 + tab.size()), n = (uint32_t)ents.size();
    auto pk = [&](size_t at, uint32_t v) { h[at] = (char)(v >> 24); h[at + 1] = (char)(v >> 16); h[at + 2] = (char)(v >> 8); h[at + 3] = (char)v; };
    pk(0x0C, nb); pk(0x10, n); pk(0x2C, n);
    File fi(src_path, false), fo(out_path, true);
    fo.write(h.data(), h.size()); fo.write(tab.data(), tab.size());
    std::vector<char> buf(1 << 22);
    for (auto &e : ents) {
        if (e.has_src) {
            File fs(e.src, false); uint64_t left = e.size;
            while (left) { size_t k = (size_t)std::min<uint64_t>(left, buf.size()); fs.read(buf.data(), k); fo.write(buf.data(), k); left -= k; }
        } else {
            fi.seek(src_ipk.base + e.off); uint64_t left = e.csize ? e.csize : e.size;
            while (left) { size_t k = (size_t)std::min<uint64_t>(left, buf.size()); fi.read(buf.data(), k); fo.write(buf.data(), k); left -= k; }
        }
    }
}

struct Fat {
    S head; std::map<uint32_t, S> ents; std::map<S, uint32_t> dirs; std::map<uint32_t, std::pair<uint32_t, S>> files;
    std::map<S, unsigned char> bund;
    explicit Fat(const S &path)
    {
        S d = read_all(path); const unsigned char *p = (const unsigned char *)d.data(); size_t o = 0, n = d.size();
        auto need = [&](size_t k) { if (o + k > n) fail("secure_fat.gf: damaged"); };
        need(4); uint32_t nb = be32(p); o = 4;
        for (uint32_t i = 0; i < nb; i++) { need(5); uint32_t l = be32(p + o + 1); need(5 + l); bund[lower(S((char *)p + o + 5, l))] = p[o]; o += 5 + l; }
        head = d.substr(0, o);
        need(4); uint32_t ne = be32(p + o); o += 4;
        for (uint32_t i = 0; i < ne; i++) { need(8); uint32_t c = be32(p + o), l = be32(p + o + 4); need(8 + l); ents[c] = S((char *)p + o + 8, l); o += 8 + l; }
        need(4); uint32_t nd = be32(p + o); o += 4;
        for (uint32_t i = 0; i < nd; i++) { need(4); uint32_t l = be32(p + o); need(6 + l); dirs[S((char *)p + o + 4, l)] = (uint32_t)p[o + 4 + l] << 8 | p[o + 5 + l]; o += 6 + l; }
        for (uint32_t i = 0; i < ne; i++) { need(10); uint32_t c = be32(p + o), di = (uint32_t)p[o + 4] << 8 | p[o + 5], l = be32(p + o + 6); need(10 + l); files[c] = { di, S((char *)p + o + 10, l) }; o += 10 + l; }
        if (o != n) fail("secure_fat.gf: unexpected trailing data");
    }
    unsigned char bundle_id(const S &archive)
    {
        S b = lower(basename(repl(archive, '\\', '/')));
        if (ends(b, "_pc.ipk")) b = b.substr(0, b.size() - 7); else { size_t d = b.rfind('.'); if (d != S::npos) b = b.substr(0, d); }
        auto it = bund.find(b); if (it == bund.end()) fail("secure_fat.gf has no bundle \"" + b + "\"");
        return it->second;
    }
    uint32_t maxdir() const { uint32_t m = 0; for (auto &d : dirs) m = (std::max)(m, d.second); return m; }
    void add(const S &path, unsigned char bid)
    {
        uint32_t c = path_crc(path);
        auto it = ents.find(c);
        if (it != ents.end()) { if (it->second.find((char)bid) == S::npos) it->second += (char)bid; return; }
        size_t sl = path.rfind('/'); S dr = path.substr(0, sl) + "/", nm = path.substr(sl + 1);
        if (!dirs.count(dr)) dirs[dr] = maxdir() + 1;
        ents[c] = S(1, (char)bid); files[c] = { dirs[dr], nm };
    }
    void remove(const S &path, unsigned char bid)
    {
        uint32_t c = path_crc(path); auto it = ents.find(c);
        if (it == ents.end()) return;
        size_t at = it->second.find((char)bid); if (at == S::npos) return;
        it->second.erase(at, 1);
        if (!it->second.empty()) return;
        ents.erase(it); uint32_t di = files[c].first; files.erase(c);
        for (auto &f : files) if (f.second.first == di) return;
        uint32_t mx = maxdir();
        for (auto d = dirs.begin(); d != dirs.end();) { if (d->second == di && d->second == mx) d = dirs.erase(d); else ++d; }   /* only ids add() handed out */
    }
    void save(const S &path)
    {
        S o = head; put32(o, (uint32_t)ents.size());
        for (auto &e : ents) { put32(o, e.first); put32(o, (uint32_t)e.second.size()); o += e.second; }
        put32(o, (uint32_t)dirs.size());
        for (auto &d : dirs) { s32(o, d.first); put16(o, d.second); }
        for (auto &f : files) { put32(o, f.first); put16(o, f.second.first); put32(o, (uint32_t)f.second.second.size()); o += f.second.second; }
        write_all(path, o);
    }
};

/* ---------------------------------------------------------------- localisation.loc8 */
typedef std::map<S, std::map<uint32_t, S>> Texts;   /* locale -> id -> utf-8 */
static S loc8_patch(const S &data, const Texts &texts)
{
    const unsigned char *p = (const unsigned char *)data.data(); size_t o = 0, n = data.size();
    auto need = [&](size_t k) { if (o + k > n) fail("localisation.loc8: damaged"); };
    need(4); uint32_t nl = be32(p); o = 4;
    std::vector<std::pair<uint32_t, std::map<uint32_t, S>>> langs;
    for (uint32_t i = 0; i < nl; i++) {
        need(8); uint32_t lang = be32(p + o), cnt = be32(p + o + 4); o += 8; std::map<uint32_t, S> ents;
        for (uint32_t k = 0; k < cnt; k++) { need(8); uint32_t id = be32(p + o), ln = be32(p + o + 4); o += 8; need(ln); ents[id] = S((char *)p + o, ln); o += ln; }
        langs.emplace_back(lang, std::move(ents));
    }
    S out; put32(out, nl);
    for (auto &l : langs) {
        const char *name = ""; for (auto &m : LOC_LANG) if (m.id == l.first) name = m.name;
        auto t = texts.find(name);
        if (t != texts.end()) for (auto &kv : t->second) l.second[kv.first] = kv.second;
        put32(out, l.first); put32(out, (uint32_t)l.second.size());
        for (auto &kv : l.second) { put32(out, kv.first); put32(out, (uint32_t)kv.second.size()); out += kv.second; }
    }
    return out + data.substr(o);
}
static bool isdigits(const S &s) { if (s.empty()) return false; for (char c : s) if (c < '0' || c > '9') return false; return true; }
static Texts read_loc_texts(const S &folder)
{
    Texts t; std::vector<S> names;
    for (auto &e : listdir(folder)) if (!e.dir) names.push_back(e.name);
    std::sort(names.begin(), names.end());
    for (auto &f : names) {
        S lf = lower(f);
        if (!ends(lf, ".txt") || lf == "audio.txt") continue;
        std::map<uint32_t, S> m;
        for (auto &line : splitlines(read_text(J(folder, f)))) {
            size_t eq = line.find('='); if (eq == S::npos) continue;
            S k = line.substr(0, eq), v = line.substr(eq + 1);
            if (!isdigits(strip(k))) continue;
            S o; for (size_t i = 0; i < v.size(); i++) { if (v[i] == '\\' && i + 1 < v.size() && v[i + 1] == 'n') { o += '\n'; i++; } else o += v[i]; }
            m[(uint32_t)strtoul(strip(k).c_str(), NULL, 10)] = o;
        }
        t[f.substr(0, f.size() - 4)] = m;
    }
    return t;
}

/* ---------------------------------------------------------------- mods */
static JVal read_jsonc(const S &p)
{
    S d = read_text(p); JParse jp{ d.data(), d.data() + d.size() }; JVal v = jp.value();
    if (jp.bad) fail(p + ": not valid JSON");
    return v;
}
static bool truthy(const JVal *v, bool dflt)
{
    if (!v) return dflt;
    switch (v->t) { case JVal::NUL: return false; case JVal::BOOL: return v->b; case JVal::NUM: return v->n != 0;
                    case JVal::STR: return !v->s.empty(); case JVal::ARR: return !v->a.empty(); default: return !v->o.empty(); }
}
struct Add { S loc, inner, src; };
struct Rem { S loc, inner; };
struct Mod {
    S dir, id; JVal meta; std::vector<S> archives;
    explicit Mod(const S &folder) : dir(folder)
    {
        S p = J(folder, "metadata.jsonc");
        if (!exists(p)) fail(folder + ": no metadata.jsonc");
        meta = read_jsonc(p);
        const JVal *idv = meta.get("id"); if (!idv || idv->t != JVal::STR) fail(folder + ": metadata.jsonc has no id");
        id = idv->s;
        const JVal *fm = meta.get("format"); if (fm && fm->t == JVal::NUM && fm->n > 1) fail(id + ": mod format " + std::to_string((int)fm->n) + " is newer than supported");
        if (const JVal *ar = meta.get("archives")) for (auto &a : ar->a) if (a.str("id") == "UBIART_IPK") archives.push_back(a.str("path"));
        std::set<S> sub; for (auto &e : listdir(folder)) if (e.dir) sub.insert(lower(e.name));
        S bad; for (auto *k : KNOWN_ONLY) if (sub.count(k)) bad += (bad.empty() ? "" : ", ") + S(k);
        if (!bad.empty()) fail(id + " uses " + bad + ": apply it with Rayman Control Panel instead");
    }
    std::vector<S> requires_() const
    {
        std::vector<S> out; S p = J(dir, "requires.txt");
        if (exists(p)) for (auto &l : splitlines(read_text(p))) { S s = strip(l); if (!s.empty()) out.push_back(s); }
        return out;
    }
    void split(const S &rel, S &loc, S &inner) const
    {
        S r = strip(repl(rel, '\\', '/'), "/"), rl = lower(r);
        for (auto &a : archives) { S an = norm(a); if (starts(rl, an + "/")) { loc = repl(a, '/', '\\'); inner = r.substr(an.size() + 1); return; } }
        loc.clear(); inner = r;
    }
    void changes(ODict<Add> &adds, ODict<Rem> &removes, Texts &texts) const
    {
        S root = J(J(dir, "files"), "added_files");
        if (isdir(root)) {
            std::vector<S> fs; walk(root, fs);
            for (auto &rel : fs) { S loc, inner; split(rel, loc, inner); adds.set(fkey(loc, inner), Add{ loc, inner, J(root, rel) }); }
        }
        S rf = J(J(dir, "files"), "removed_files.txt");
        if (exists(rf)) for (auto &line : splitlines(read_text(rf))) { S s = strip(line); if (s.empty()) continue; S loc, inner; split(s, loc, inner); removes.set(fkey(loc, inner), Rem{ loc, inner }); }
        S lf = J(dir, "ubiart-loc");
        if (isdir(lf)) texts = read_loc_texts(lf);
    }
};

static S now_iso()
{
    SYSTEMTIME lt; GetLocalTime(&lt);
    TIME_ZONE_INFORMATION tz; DWORD r = GetTimeZoneInformation(&tz);
    long bias = tz.Bias + (r == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : r == TIME_ZONE_ID_STANDARD ? tz.StandardBias : 0);
    long off = -bias; char b[64]; char sg = off < 0 ? '-' : '+'; if (off < 0) off = -off;
    if (lt.wMilliseconds) snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d:%02d.%06d%c%02ld:%02ld", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond, lt.wMilliseconds * 1000, sg, off / 60, off % 60);
    else snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d:%02d%c%02ld:%02ld", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond, sg, off / 60, off % 60);
    return b;
}
static uint64_t tree_size(const S &folder) { std::vector<S> fs; walk(folder, fs); uint64_t t = 0; for (auto &f : fs) t += fsize(J(folder, f)); return t; }
static long long newest_mtime(const S &folder) { std::vector<S> fs; walk(folder, fs); long long m = 0; for (auto &f : fs) m = (std::max)(m, mtime(J(folder, f))); return m; }
static S dumps(const JVal &v, int indent, bool ascii) { S o; json_dump(o, v, indent, ascii); return o; }

/* ---------------------------------------------------------------- library */
struct Old { S kind, loc, inner; };
struct Plan { std::vector<S> enabled; ODict<Add> adds; ODict<Rem> removes; Texts texts; ODict<Old> old; std::vector<S> locs; };
static const char *KINDS[3] = { "added_files", "replaced_files", "removed_files" };

struct Library {
    S game, root, mods_dir, hist_dir, journal;
    explicit Library(const S &g) : game(g), root(J(g, LIB)), mods_dir(J(J(g, LIB), "mods")), hist_dir(J(J(g, LIB), "file_history")),
                                   journal(J(J(g, LIB), "rlpack_commit.json")) {}
    bool exists_() const { return exists(J(root, "mods.json")); }
    void create()
    {
        mkdirs(mods_dir); set_hidden(root);
        S lj = J(root, "library.json");
        if (!exists(lj)) { JVal v = jobj(); jset(v, "format", jnum(0)); write_text(lj, dumps(v, 2, true)); }
        if (!exists(J(root, "mods.json"))) write_text(J(root, "mods.json"), manifest_text(jobj()));
    }
    void check_format() const
    {
        S lj = J(root, "library.json");
        if (exists(lj)) { JVal v = read_jsonc(lj); const JVal *f = v.get("format"); if (f && f->t == JVal::NUM && f->n > 0) fail("the mod library was made by a newer Rayman Control Panel: use that to change mods"); }
    }
    JVal manifest() const
    {
        S p = J(root, "mods.json");
        if (!exists(p)) return jobj();
        JVal v = read_jsonc(p); const JVal *m = v.get("mods");
        return m && m->t == JVal::OBJ ? *m : jobj();
    }
    static S manifest_text(const JVal &mods) { JVal v = jobj(); jset(v, "mods", mods); return dumps(v, 2, false); }
    std::map<S, std::vector<S>> history() const
    {
        std::map<S, std::vector<S>> h; for (auto *k : KINDS) h[k];
        S p = J(root, "file_history.json");
        if (exists(p)) { JVal v = read_jsonc(p); for (auto *k : KINDS) if (const JVal *a = v.get(k)) for (auto &x : a->a) if (x.t == JVal::STR) h[k].push_back(x.s); }
        return h;
    }
    /* ---- commit / recover */
    struct Journal { std::vector<std::pair<S, S>> replace; std::vector<S> del, remove_mods; };
    bool recover()
    {
        if (!exists(journal)) return false;
        JVal j = read_jsonc(journal); Journal jr;
        if (const JVal *r = j.get("replace")) for (auto &p : r->a) if (p.a.size() == 2) jr.replace.emplace_back(p.a[0].s, p.a[1].s);
        if (const JVal *d = j.get("delete")) for (auto &p : d->a) jr.del.push_back(p.s);
        if (const JVal *d = j.get("remove_mods")) for (auto &p : d->a) jr.remove_mods.push_back(p.s);
        say("finishing an earlier apply that was cut off");
        commit(jr);
        return true;
    }
    void commit(const Journal &j)
    {
        for (auto &r : j.replace) if (exists(r.first)) replace_file(r.first, r.second);
        for (auto &p : j.del) if (exists(p)) remove_file(p);
        S nw = hist_dir + ".rlnew", od = hist_dir + ".rlold";
        if (isdir(nw)) { if (isdir(hist_dir)) move_tree(hist_dir, od); move_tree(nw, hist_dir); }
        if (isdir(od)) rmtree(od);
        for (const char *name : { "file_history.json", "mods.json" })
            if (exists(J(root, S(name) + ".rlnew"))) replace_file(J(root, S(name) + ".rlnew"), J(root, name));
        for (auto &d : j.remove_mods) if (isdir(d)) rmtree(d);
        remove_file(journal);
    }
    void clean_stale()
    {
        for (S p : { hist_dir + ".rlnew", hist_dir + ".rlold" }) if (isdir(p)) rmtree(p);
        for (const char *name : { "file_history.json", "mods.json" }) { S p = J(root, S(name) + ".rlnew"); if (exists(p)) remove_file(p); }
    }
    /* ---- the target state */
    void target(const JVal &manifest, Plan &p)
    {
        std::vector<S> enabled;
        for (auto &kv : manifest.o) if (truthy(kv.second.get("enabled"), true)) enabled.push_back(kv.first);
        std::map<S, std::unique_ptr<Mod>> loaded;
        for (auto &mid : enabled) loaded[mid].reset(new Mod(J(mods_dir, mid)));
        size_t rounds = enabled.size();
        for (size_t r = 0; r < rounds; r++) {            /* a mod whose required mods are off is left out (and so on) */
            std::vector<S> keep;
            for (auto &mid : enabled) { bool ok = true; for (auto &q : loaded[mid]->requires_()) if (std::find(enabled.begin(), enabled.end(), q) == enabled.end()) ok = false; if (ok) keep.push_back(mid); }
            enabled.swap(keep);
        }
        for (auto it = enabled.rbegin(); it != enabled.rend(); ++it) {   /* lowest priority first: a higher mod replaces its files */
            ODict<Add> a; ODict<Rem> r; Texts t;
            loaded[*it]->changes(a, r, t);
            r.each([&](const S &k, const Rem &v) { p.adds.pop(k); p.removes.set(k, v); });
            a.each([&](const S &k, const Add &v) { p.removes.pop(k); p.adds.set(k, v); });
            for (auto &l : t) for (auto &kv : l.second) p.texts[l.first][kv.first] = kv.second;
        }
        if (!p.texts.empty()) { S k = fkey("", LOC8); if (p.adds.has(k) || p.removes.has(k)) fail("a mod replaces localisation.loc8 and another adds texts to it"); }
        p.enabled = enabled;
    }
    void plan(const JVal &manifest, Plan &p)
    {
        target(manifest, p);
        auto h = history();
        for (auto *kind : KINDS) for (auto &k : h[kind]) { S loc, inner; parse_hist_key(k, loc, inner); p.old.set(fkey(loc, inner), Old{ kind, loc, inner }); }
        std::set<S> locs;
        p.old.each([&](const S &, const Old &v) { if (!v.loc.empty()) locs.insert(v.loc); });
        p.adds.each([&](const S &, const Add &v) { if (!v.loc.empty()) locs.insert(v.loc); });
        p.removes.each([&](const S &, const Rem &v) { if (!v.loc.empty()) locs.insert(v.loc); });
        p.locs.assign(locs.begin(), locs.end());
        std::stable_sort(p.locs.begin(), p.locs.end(), [](const S &a, const S &b) { return lower(a) < lower(b); });
    }
    void apply(const JVal &manifest, const S *new_manifest_text, const std::vector<S> &remove_mods, bool force)
    {
        check_format(); clean_stale();
        Plan p; plan(manifest, p);
        if (!g_steps) g_steps = (int)p.locs.size() + 2;
        { S on; for (auto &m : p.enabled) on += (on.empty() ? "" : ", ") + m; say("mods on: " + std::to_string(p.enabled.size()) + " (" + (on.empty() ? "none" : on) + ")"); }
        S stage = hist_dir + ".rlnew"; mkdirs(stage);
        std::map<S, std::vector<S>> nh; for (auto *k : KINDS) nh[k];
        Journal jr; for (auto &m : remove_mods) jr.remove_mods.push_back(J(mods_dir, m));
        auto keep_original_src = [&](const S &loc, const S &inner, const S &src) { link_or_copy(src, hist_file(stage, loc, inner)); };
        auto keep_original_data = [&](const S &loc, const S &inner, const S &data) { S d = hist_file(stage, loc, inner); mkdirs(dirname(d)); write_all(d, data); };
        auto old_hist_path = [&](const S &k) { const Old *o = p.old.get(k); return hist_file(hist_dir, o->loc, o->inner); };
        std::unique_ptr<Fat> fat; bool fat_changed = false; S fat_path = J(game, "secure_fat.gf");

        /* ---- archives */
        for (auto &loc : p.locs) {
            S path = J(game, loc), nl = norm(loc);
            if (!exists(path)) fail(loc + " not found in the game folder");
            step("checking " + loc);
            Ipk ipk = read_ipk(path);
            ODict<Old> my_old; ODict<Add> my_adds; ODict<Rem> my_rem;
            p.old.each([&](const S &k, const Old &v) { if (fk_loc(k) == nl) my_old.set(k, v); });
            p.adds.each([&](const S &k, const Add &v) { if (fk_loc(k) == nl) my_adds.set(k, v); });
            p.removes.each([&](const S &k, const Rem &v) { if (fk_loc(k) == nl) my_rem.set(k, v); });
            std::vector<S> new_files;
            bool same;
            {
                File fh(path, false);
                /* the original archive: history put back */
                std::vector<Ent> orig; std::map<S, size_t> omap;     /* index into orig */
                for (auto &e0 : ipk.ents) {
                    S k = nl + '\x01' + lower(e0.dir + e0.name);
                    const Old *o = my_old.get(k); S kind = o ? o->kind : S();
                    if (kind == "added_files") continue;
                    Ent e = e0;
                    if (kind == "replaced_files") { e.src = old_hist_path(k); e.has_src = true; }
                    omap[k] = orig.size(); orig.push_back(e);
                }
                my_old.each([&](const S &k, const Old &v) {
                    if (v.kind == "removed_files" && !omap.count(k)) {
                        S pth = "/" + repl(v.inner, '\\', '/'); size_t sl = pth.rfind('/');
                        Ent e; e.ts = NEW_TS; e.dir = strip(pth.substr(0, sl), "/");
                        { S d = pth.substr(0, sl); size_t a = d.find_first_not_of('/'); e.dir = (a == S::npos ? S() : d.substr(a)) + "/"; }
                        e.name = pth.substr(sl + 1); e.crc = path_crc(repl(v.inner, '\\', '/')); e.flag = 2; e.src = old_hist_path(k); e.has_src = true;
                        omap[k] = orig.size(); orig.push_back(e);
                    }
                });
                /* unchanged since the last apply? (same keys, every mod file already in place) */
                same = !force;
                if (same) {
                    std::set<S> a, b; my_old.each([&](const S &k, const Old &) { a.insert(k); });
                    my_adds.each([&](const S &k, const Add &) { b.insert(k); }); my_rem.each([&](const S &k, const Rem &) { b.insert(k); });
                    same = a == b;
                }
                if (same) my_adds.each([&](const S &k, const Add &) {
                    const Old *o = my_old.get(k);
                    S want = (omap.count(k) && o->kind != "added_files") ? "replaced_files" : "added_files";
                    if (o->kind != want) same = false;
                });
                if (same) my_rem.each([&](const S &k, const Rem &) { if (my_old.get(k)->kind != "removed_files") same = false; });
                if (same) {
                    std::map<S, const Ent *> curmap; for (auto &e : ipk.ents) curmap[nl + '\x01' + lower(e.dir + e.name)] = &e;
                    my_adds.each([&](const S &k, const Add &v) {
                        if (!same) return;
                        auto it = curmap.find(k);
                        if (it == curmap.end() || it->second->csize || it->second->size != fsize(v.src)) same = false;
                    });
                    if (same) my_adds.each([&](const S &k, const Add &v) {
                        if (!same) return;
                        if (entry_bytes(fh, ipk.base, *curmap[k]) != read_all(v.src)) same = false;
                    });
                }
                if (same) {
                    say(loc + ": unchanged (" + std::to_string(my_adds.size()) + " mod files)");
                    my_old.each([&](const S &k, const Old &v) {
                        nh[v.kind].push_back(hist_key(loc, v.inner));
                        if (v.kind != "added_files") keep_original_src(loc, v.inner, old_hist_path(k));
                    });
                    continue;   /* as in Python: secure_fat.gf is left alone too */
                }
                /* the new archive */
                std::vector<Ent> ents = orig; std::set<S> dropped;
                for (auto &k : my_adds.sorted_keys()) {
                    const Add &v = *my_adds.get(k);
                    auto it = omap.find(k);
                    if (it != omap.end()) {
                        Ent &e = ents[it->second];
                        if (e.has_src) keep_original_src(loc, v.inner, e.src); else keep_original_data(loc, v.inner, entry_bytes(fh, ipk.base, e));
                        e.src = v.src; e.has_src = true; nh["replaced_files"].push_back(hist_key(loc, v.inner));
                    } else {
                        S pth = "/" + v.inner; size_t sl = pth.rfind('/');
                        Ent e; e.ts = NEW_TS;
                        { S d = pth.substr(0, sl); size_t a = d.find_first_not_of('/'); e.dir = (a == S::npos ? S() : d.substr(a)) + "/"; }
                        e.name = pth.substr(sl + 1); e.crc = path_crc(v.inner); e.flag = 2; e.src = v.src; e.has_src = true;
                        omap[k] = ents.size(); ents.push_back(e); new_files.push_back(v.inner);
                        nh["added_files"].push_back(hist_key(loc, v.inner));
                    }
                }
                std::set<size_t> drop;
                my_rem.each([&](const S &k, const Rem &v) {
                    auto it = omap.find(k);
                    if (it != omap.end() && !my_adds.has(k)) {
                        Ent &e = ents[it->second];
                        if (e.has_src) keep_original_src(loc, v.inner, e.src); else keep_original_data(loc, v.inner, entry_bytes(fh, ipk.base, e));
                        drop.insert(it->second); nh["removed_files"].push_back(hist_key(loc, v.inner));
                    }
                });
                std::vector<Ent> kept; for (size_t i = 0; i < ents.size(); i++) if (!drop.count(i)) kept.push_back(ents[i]);
                uint64_t need = 64ULL << 20; for (auto &e : kept) need += e.has_src ? fsize(e.src) : (e.csize ? e.csize : e.size);
                if (free_bytes(game) < need) fail("not enough free space on the game drive: " + loc + " needs " + std::to_string(need >> 20) + " MB more");
                say(loc + ": writing (" + std::to_string(my_adds.size()) + " mod files, " + std::to_string(new_files.size()) + " new)");
                S tmp = path + ".rlnew";
                write_ipk(ipk, path, kept, tmp);
                jr.replace.emplace_back(tmp, path);
            }
            /* secure_fat.gf: paths that only the mods add */
            if (!fat) fat.reset(new Fat(fat_path));
            unsigned char bid = fat->bundle_id(loc);
            my_old.each([&](const S &, const Old &v) { if (v.kind == "added_files") { fat->remove(lower(repl(v.inner, '\\', '/')), bid); fat_changed = true; } });
            for (auto &inner : new_files) { fat->add(lower(inner), bid); fat_changed = true; }
        }
        if (fat_changed) { fat->save(fat_path + ".rlnew"); jr.replace.emplace_back(fat_path + ".rlnew", fat_path); }

        /* ---- loose files (localisation texts included) */
        step("loose files and texts");
        std::set<S> loose;
        p.old.each([&](const S &k, const Old &v) { if (v.loc.empty()) loose.insert(k); });
        p.adds.each([&](const S &k, const Add &v) { if (v.loc.empty()) loose.insert(k); });
        p.removes.each([&](const S &k, const Rem &) { if (fk_loc(k).empty()) loose.insert(k); });
        S lk = fkey("", LOC8);
        if (!p.texts.empty()) loose.insert(lk);
        for (auto &k : loose) {
            S inner;
            if (const Old *o = p.old.get(k)) inner = o->inner; else if (const Add *a = p.adds.get(k)) inner = a->inner;
            else if (const Rem *r = p.removes.get(k)) inner = r->inner; else inner = LOC8;
            S dst = J(game, repl(inner, '/', '\\'));
            const Old *o = p.old.get(k); S kind = o ? o->kind : S(); S orig_src; bool ex;
            if (kind == "replaced_files" || kind == "removed_files") { orig_src = old_hist_path(k); ex = true; }
            else if (kind == "added_files") ex = false;
            else { ex = exists(dst); if (ex) orig_src = dst; }
            if (const Add *a = p.adds.get(k)) {
                if (ex) { keep_original_src("", inner, orig_src); nh["replaced_files"].push_back(hist_key("", inner)); }
                else nh["added_files"].push_back(hist_key("", inner));
                copy_file(a->src, dst + ".rlnew"); jr.replace.emplace_back(dst + ".rlnew", dst);
            } else if (p.removes.has(k) && ex) {
                keep_original_src("", inner, orig_src); nh["removed_files"].push_back(hist_key("", inner));
                jr.del.push_back(dst);
            } else if (k == lk && !p.texts.empty()) {
                if (!ex) fail("localisation.loc8 not found");
                S base = read_all(orig_src);
                keep_original_data("", inner, base); nh["replaced_files"].push_back(hist_key("", inner));
                write_all(dst + ".rlnew", loc8_patch(base, p.texts)); jr.replace.emplace_back(dst + ".rlnew", dst);
            } else if (kind == "replaced_files" || kind == "removed_files") {
                copy_file(orig_src, dst + ".rlnew"); jr.replace.emplace_back(dst + ".rlnew", dst);
            } else if (kind == "added_files" && exists(dst)) jr.del.push_back(dst);
        }

        JVal hv = jobj();
        for (auto *k : KINDS) { JVal a = jarr(); for (auto &s : nh[k]) a.a.push_back(jstr(s)); jset(hv, k, a); }
        step("saving the changes");
        write_text(J(root, "file_history.json.rlnew"), dumps(hv, 2, true));
        if (new_manifest_text) write_text(J(root, "mods.json.rlnew"), *new_manifest_text);
        JVal jv = jobj(), ra = jarr(), da = jarr(), ma = jarr();
        for (auto &r : jr.replace) { JVal pr = jarr(); pr.a.push_back(jstr(r.first)); pr.a.push_back(jstr(r.second)); ra.a.push_back(pr); }
        for (auto &d : jr.del) da.a.push_back(jstr(d));
        for (auto &d : jr.remove_mods) ma.a.push_back(jstr(d));
        jset(jv, "replace", ra); jset(jv, "delete", da); jset(jv, "remove_mods", ma);
        write_text(journal, dumps(jv, -1, true));
        commit(jr);
        steps_finished("applied: " + std::to_string(nh["replaced_files"].size()) + " replaced, " + std::to_string(nh["added_files"].size()) + " added, " +
            std::to_string(nh["removed_files"].size()) + " removed");
    }
    bool check()
    {
        if (exists(journal)) return false;
        Plan p; plan(manifest(), p);
        std::map<S, S> want, have;
        p.adds.each([&](const S &k, const Add &) { const Old *o = p.old.get(k); want[k] = (o && o->kind == "replaced_files") ? "replaced_files" : "added_files"; });
        p.removes.each([&](const S &k, const Rem &) { want[k] = "removed_files"; });
        if (!p.texts.empty()) want[fkey("", LOC8)] = "replaced_files";
        p.old.each([&](const S &k, const Old &v) { have[k] = v.kind; });
        if (have != want) return false;
        for (auto &loc : p.locs) {
            S path = J(game, loc), nl = norm(loc);
            if (!exists(path)) return false;
            Ipk ipk = read_ipk(path);
            std::map<S, const Ent *> curmap; for (auto &e : ipk.ents) curmap[nl + '\x01' + lower(e.dir + e.name)] = &e;
            bool ok = true;
            p.adds.each([&](const S &k, const Add &v) {
                if (!ok || fk_loc(k) != nl) return;
                auto it = curmap.find(k);
                if (it == curmap.end() || it->second->csize || it->second->size != fsize(v.src)) ok = false;
            });
            p.removes.each([&](const S &k, const Rem &) { if (fk_loc(k) == nl && curmap.count(k)) ok = false; });
            if (!ok) return false;
        }
        bool ok = true;
        p.adds.each([&](const S &, const Add &v) {
            if (!ok || !v.loc.empty()) return;
            S d = J(game, repl(v.inner, '/', '\\'));
            if (!exists(d) || fsize(d) != fsize(v.src)) ok = false;
        });
        if (!ok) return false;
        if (!p.texts.empty()) {
            S o = hist_file(hist_dir, "", LOC8), d = J(game, LOC8);
            if (!exists(o) || !exists(d)) return false;
            if (loc8_patch(read_all(o), p.texts) != read_all(d)) return false;
        }
        return true;
    }
};

static std::pair<std::vector<std::pair<S, uint64_t>>, S> tree_listing(const S &folder)
{
    std::vector<S> fs; walk(folder, fs);
    std::vector<std::pair<S, uint64_t>> out;
    S texts;    /* the contents of the small files too (pack.txt, requires.txt, texts...): a version label keeps its size */
    for (auto &f : fs) {
        uint64_t n = fsize(J(folder, f)); out.emplace_back(lower(f), n);
    }
    std::sort(out.begin(), out.end());
    for (auto &e : out) if (e.second <= 65536) texts += e.first + "\n" + sha_mem(read_all(J(folder, e.first))) + "\n";
    return { out, sha_mem(read_all(J(folder, "metadata.jsonc")) + texts) };
}

/* install the pack's mods (pack folder = one folder per mod + pack.json); move = the pack folder may be taken apart */
static void cmd_install(Library &lib, const S &pack, bool move)
{
    JVal pj = read_jsonc(J(pack, "pack.json"));
    std::vector<S> order; std::set<S> off_default;
    if (const JVal *m = pj.get("mods")) for (auto &x : m->a) order.push_back(x.s);
    if (const JVal *m = pj.get("off_by_default")) for (auto &x : m->a) off_default.insert(x.s);
    lib.create(); lib.check_format();
    JVal mods = lib.manifest();
    for (auto &mid : order) { Mod m(J(pack, mid)); if (m.id != mid) fail(J(pack, mid) + ": id " + m.id + " does not match its folder"); }
    std::vector<S> remove;
    for (auto &kv : mods.o) if (starts(kv.first, PACK_PREFIX) && std::find(order.begin(), order.end(), kv.first) == order.end()) remove.push_back(kv.first);
    for (auto &mid : remove) { say("removing " + mid + " (no longer part of the pack)"); jdel(mods, mid); }
    for (auto *mid : OLD_PACK_IDS) {
        for (auto &kv : mods.o) if (kv.first == mid && truthy(kv.second.get("enabled"), false)) {
            jset(kv.second, "enabled", jbool(false)); say(S("turned off ") + mid + ": the same mods are now installed one by one");
        }
    }
    step("adding the mods to the mod library");
    std::vector<std::pair<S, S>> staged;
    auto has = [&](const S &k) { for (auto &kv : mods.o) if (kv.first == k) return true; return false; };
    for (auto &mid : order) {
        S src = J(pack, mid), dst = J(lib.mods_dir, mid);
        Mod m(src); S ver = m.meta.str("version");
        const JVal *vv = m.meta.get("version");
        if (isdir(dst) && has(mid) && tree_listing(dst) == tree_listing(src)) continue;
        say("adding " + mid + " " + ver);
        S tmp = dst + ".rlnew";
        if (isdir(tmp)) rmtree(tmp);
        uint64_t size = tree_size(src);
        if (move) move_tree(src, tmp); else copy_tree(src, tmp);
        staged.emplace_back(tmp, dst);
        JVal info = jobj(); jset(info, "source", JVal()); jset(info, "version", vv ? *vv : JVal()); jset(info, "size", jnum((double)size));
        jset(info, "date", jstr(now_iso())); jset(info, "data", JVal());
        if (has(mid)) { for (auto &kv : mods.o) if (kv.first == mid) jset(kv.second, "install_info", info); }
        else { JVal e = jobj(); jset(e, "id", jstr(mid)); jset(e, "install_info", info); jset(e, "enabled", jbool(!off_default.count(mid))); jset(mods, mid, e); }
    }
    /* new mods go below the ones already in the library (those keep priority), in the pack's own order */
    std::vector<S> ours, keys, others, before, new_order;
    for (auto &kv : mods.o) keys.push_back(kv.first);
    for (auto &m : order) if (has(m)) ours.push_back(m);
    auto in = [](const std::vector<S> &v, const S &k) { return std::find(v.begin(), v.end(), k) != v.end(); };
    int first = -1; for (size_t i = 0; i < keys.size(); i++) if (in(ours, keys[i])) { first = (int)i; break; }
    for (auto &k : keys) if (!in(ours, k)) others.push_back(k);
    if (first < 0) { new_order = others; new_order.insert(new_order.end(), ours.begin(), ours.end()); }
    else {
        for (int i = 0; i < first; i++) if (!in(ours, keys[i])) before.push_back(keys[i]);
        new_order = before; new_order.insert(new_order.end(), ours.begin(), ours.end());
        for (auto &k : others) if (!in(before, k)) new_order.push_back(k);
    }
    JVal sorted = jobj(); for (auto &k : new_order) for (auto &kv : mods.o) if (kv.first == k) { sorted.o.push_back(kv); break; }
    mods = sorted;
    for (auto &st : staged) {
        S old = st.second + ".rlold";
        if (isdir(st.second)) move_tree(st.second, old);
        move_tree(st.first, st.second);
        if (isdir(old)) rmtree(old);
    }
    /* newest file time of each pack mod as installed: the Mods tab shows a mod changed later as "(modified)" */
    JVal stamps = jobj(), mv = jobj();
    for (auto &mid : order) jset(mv, mid, jnum((double)newest_mtime(J(lib.mods_dir, mid))));
    jset(stamps, "mods", mv);
    write_text(J(lib.root, "rlpack.json"), dumps(stamps, 2, true));
    S text = Library::manifest_text(mods);
    lib.apply(mods, &text, remove, false);
}

/* ---------------------------------------------------------------- stock files (tools/stock.py) */
struct Stock {
    struct Src { bool file; S path; S arch; Ent e; uint64_t base; };
    std::map<S, Src> ents; std::map<S, std::unique_ptr<File>> handles;
    explicit Stock(const S &game)
    {
        S lib = J(game, LIB), hp = J(lib, "file_history.json");
        std::map<S, S> orig; std::set<S> added;
        if (exists(hp)) {
            JVal h = read_jsonc(hp);
            for (const char *kind : { "replaced_files", "removed_files", "added_files" }) if (const JVal *a = h.get(kind)) for (auto &x : a->a) {
                S loc, inner; parse_hist_key(x.s, loc, inner); if (loc.empty()) continue;
                S key = norm(loc) + '\x01' + norm(inner);
                if (!strcmp(kind, "added_files")) added.insert(key); else orig[key] = hist_file(J(lib, "file_history"), loc, inner);
            }
        }
        for (const char *arch : { "Bundle_PC.ipk", "persistentLoading_PC.ipk" }) {
            S pth = J(game, arch); Ipk ipk = read_ipk(pth); handles[arch].reset(new File(pth, false)); S la = lower(arch);
            for (auto &e : ipk.ents) {
                S k = lower(e.dir + e.name), key = la + '\x01' + k;
                if (added.count(key)) continue;
                auto o = orig.find(key);
                if (o != orig.end()) ents[k] = Src{ true, o->second, S(), Ent(), 0 }; else ents[k] = Src{ false, S(), arch, e, ipk.base };
            }
            for (auto &o : orig) if (fk_loc(o.first) == la) { S k = o.first.substr(o.first.find('\x01') + 1); if (!ents.count(k)) ents[k] = Src{ true, o.second, S(), Ent(), 0 }; }
        }
    }
    bool has(const S &k) const { return ents.count(k) != 0; }
    S read(const S &k) { auto &s = ents.at(k); if (s.file) return read_all(s.path); return entry_bytes(*handles[s.arch], s.base, s.e); }
};

/* ---------------------------------------------------------------- downloads */
static void http_download(const S &url, const S &dst, uint64_t expect_size, const S &expect_sha, const S &label)
{
    URL_COMPONENTSW uc = { sizeof uc }; wchar_t host[256], path[2048]; std::wstring w = wide(url);
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) fail("bad download address " + url);
    S part = dst + ".part";
    for (int attempt = 1; ; attempt++) {
        S err; HINTERNET ses = NULL, con = NULL, req = NULL;
        ses = WinHttpOpen(L"rl-modpack-rebuild", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
        if (ses) { WinHttpSetTimeouts(ses, 15000, 15000, 30000, 120000); con = WinHttpConnect(ses, host, uc.nPort, 0); }
        if (con) req = WinHttpOpenRequest(con, L"GET", path, NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
        if (!req || !WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(req, NULL)) err = "no connection (error " + std::to_string(GetLastError()) + ")";
        else {
            DWORD st = 0, sl = sizeof st;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &st, &sl, NULL);
            if (st != 200) err = "HTTP " + std::to_string(st);
            else {
                Sha sh; uint64_t total = 0, shown = 0; std::vector<char> buf(1 << 16); DWORD got = 0;
                try {
                    File f(part, true);
                    while (WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &got) && got) {
                        f.write(buf.data(), got); sh.add(buf.data(), got); total += got;
                        if (total > expect_size) break;
                        if (total - shown >= (4u << 20) || total == expect_size) {
                            shown = total; char m[200];
                            snprintf(m, sizeof m, "%s: %llu of %llu MB", label.c_str(), (unsigned long long)(total >> 20), (unsigned long long)(expect_size >> 20));
                            say(m);
                        }
                    }
                } catch (Fail &f) { err = f.msg; }
                if (err.empty()) { S h = sh.hex(); if (total != expect_size || h != expect_sha) err = "the file does not match its SHA-256 (" + std::to_string(total) + " bytes)"; }
            }
        }
        if (req) WinHttpCloseHandle(req); if (con) WinHttpCloseHandle(con); if (ses) WinHttpCloseHandle(ses);
        if (err.empty()) { replace_file(part, dst); return; }
        if (exists(part)) remove_file(part);
        if (attempt >= 3) fail(label + ": " + err + " after 3 attempts");
        say(label + ": " + err + ", trying again");
        Sleep(2000);
    }
}

/* ---------------------------------------------------------------- rebuild the pack from its downloads */
static void apply_patch(const S &src, const char *rec, size_t n, S &out)
{
    auto u32 = [&](size_t o) { if (o + 4 > n) fail("damaged patch"); return (uint32_t)(unsigned char)rec[o] | (uint32_t)(unsigned char)rec[o + 1] << 8 | (uint32_t)(unsigned char)rec[o + 2] << 16 | (uint32_t)(unsigned char)rec[o + 3] << 24; };
    if (!n) fail("empty patch");
    size_t o = 1; char k = rec[0];
    if (k == 0) { out.assign(rec + 1, n - 1); return; }
    if (k == 1) {
        out = src;
        while (o < n) { uint32_t off = u32(o), ln = u32(o + 4); o += 8; if (o + ln > n || (uint64_t)off + ln > out.size()) fail("damaged patch"); memcpy(&out[off], rec + o, ln); o += ln; }
        return;
    }
    if (k == 2) {
        out.clear();
        while (o < n) {
            char op = rec[o++];
            if (op == 0) { uint32_t a = u32(o), ln = u32(o + 4); o += 8; if ((uint64_t)a + ln > src.size()) fail("damaged patch"); out.append(src, a, ln); }
            else { uint32_t ln = u32(o); o += 4; if (o + ln > n) fail("damaged patch"); out.append(rec + o, ln); o += ln; }
        }
        return;
    }
    fail("unknown patch kind");
}
static std::vector<S> split_tab(const S &l) { std::vector<S> f; size_t a = 0; for (;;) { size_t b = l.find('\t', a); f.push_back(l.substr(a, b == S::npos ? S::npos : b - a)); if (b == S::npos) break; a = b + 1; } return f; }

struct FEnt { S path; uint64_t size; S sha, kind, layer, src; long long poff = -1, plen = -1; };
struct Arc { S layer, mod, file, name; uint64_t size; S sha; };

struct Rebuild {
    S out, blob; std::vector<FEnt> files; std::vector<Arc> arcs;
    std::map<S, std::vector<size_t>> by_src;   /* layer '\x01' path -> files from it */
    size_t done = 0;
    /* the member being extracted */
    std::vector<size_t> cur; S cur_data; bool cur_buffer = false; std::vector<std::unique_ptr<File>> cur_out; std::vector<std::unique_ptr<Sha>> cur_sha;

    void write_checked(const FEnt &e, const S &data)
    {
        if (data.size() != e.size || sha_mem(data) != e.sha) fail(e.path + " does not match its SHA-256 after rebuilding");
        S p = J(out, repl(e.path, '/', '\\')); mkdirs(dirname(p)); write_all(p, data); done++;
    }
    void make(const FEnt &e, const S &src)
    {
        if (e.poff < 0) { write_checked(e, src); return; }
        S data; apply_patch(src, blob.data() + e.poff, (size_t)e.plen, data); write_checked(e, data);
    }
    void finish_member()
    {
        if (cur.empty()) return;
        if (cur_buffer) for (size_t i : cur) make(files[i], cur_data);
        else for (size_t k = 0; k < cur.size(); k++) {
            const FEnt &e = files[cur[k]]; cur_out[k].reset();
            if (cur_sha[k]->hex() != e.sha) fail(e.path + " does not match its SHA-256");
            done++;
        }
        cur.clear(); cur_data.clear(); cur_out.clear(); cur_sha.clear();
    }
    static int cb(void *ctx, const char *name, uint64_t size, const uint8_t *data, size_t n)
    {
        Rebuild *r = (Rebuild *)ctx;
        try {
            if (name) {
                r->finish_member();
                auto it = r->by_src.find(r->cur_layer + '\x01' + S(name));
                if (it == r->by_src.end()) return 0;
                r->cur = it->second; r->cur_buffer = false;
                for (size_t i : r->cur) if (r->files[i].poff >= 0 || r->files[i].size != size) r->cur_buffer = true;
                if (!r->cur_buffer) for (size_t i : r->cur) {
                    S p = J(r->out, repl(r->files[i].path, '/', '\\')); mkdirs(dirname(p));
                    r->cur_out.emplace_back(new File(p, true)); r->cur_sha.emplace_back(new Sha());
                }
                return 0;
            }
            if (r->cur.empty()) return 0;
            if (r->cur_buffer) r->cur_data.append((const char *)data, n);
            else for (size_t k = 0; k < r->cur.size(); k++) { r->cur_out[k]->write(data, n); r->cur_sha[k]->add(data, n); }
            return 0;
        } catch (Fail &f) { r->err = f.msg; return -100; }
    }
    S cur_layer, err;
};

static void rebuild(const S &game, const S &pack_dir, const S &cache, const S &out)
{
    Rebuild r; r.out = out;
    S zblob; uint64_t blob_size = 0; S blob_sha;
    for (auto &line : splitlines(read_text(J(pack_dir, "pack_manifest.tsv")))) {
        if (line.empty()) continue;
        auto f = split_tab(line);
        if (f[0] == "A" && f.size() == 7) r.arcs.push_back(Arc{ f[1], f[2], f[3], f[4], strtoull(f[5].c_str(), NULL, 10), f[6] });
        else if (f[0] == "P" && f.size() == 4) { blob_size = strtoull(f[1].c_str(), NULL, 10); blob_sha = f[2]; }
        else if (f[0] == "F" && f.size() == 9) {
            FEnt e{ f[1], strtoull(f[2].c_str(), NULL, 10), f[3], f[4], f[5], f[6] };
            if (f[7] != "-") { e.poff = atoll(f[7].c_str()); e.plen = atoll(f[8].c_str()); }
            r.files.push_back(e);
        } else fail("pack_manifest.tsv: unexpected line");
        for (auto &x : f) if (x.find("..") != S::npos && (x.find("../") != S::npos || x.find("..\\") != S::npos)) fail("pack_manifest.tsv: unsafe path");
    }
    zblob = read_all(J(pack_dir, "pack_patches.bin"));
    r.blob.resize((size_t)blob_size);
    if (up_inflate((const uint8_t *)zblob.data(), zblob.size(), (uint8_t *)&r.blob[0], r.blob.size(), 1) || sha_mem(r.blob) != blob_sha) fail("pack_patches.bin is damaged");
    for (auto &e : r.files) if (e.poff >= 0 && (uint64_t)(e.poff + e.plen) > r.blob.size()) fail("pack_manifest.tsv: patch outside the blob");
    {   /* steps: stock files, each download, adding the mods, each archive written, loose files, saving */
        std::set<S> locs;
        for (auto &e : r.files) { S l = lower(e.path); size_t a = l.find("/files/added_files/"); if (a == S::npos) continue;
            size_t b = l.find('/', a + 19); if (b != S::npos && ends(l.substr(0, b), ".ipk")) locs.insert(l.substr(a + 19, b - a - 19)); }
        g_steps = 1 + (int)r.arcs.size() + 1 + (int)(locs.empty() ? 2 : locs.size()) + 2; g_done = 0; g_started = 0;
    }
    step("rebuilding the files that come from the game itself");
    if (exists(out)) rmtree(out);
    mkdirs(out);
    /* files from the stock game and whole files */
    {
        std::unique_ptr<Stock> st;
        for (size_t i = 0; i < r.files.size(); i++) {
            FEnt &e = r.files[i];
            if (e.kind == "-") { S none; r.make(e, none); }
            else if (e.kind == "s") { if (!st) st.reset(new Stock(game)); if (!st->has(e.src)) fail("stock file missing: " + e.src); r.make(e, st->read(e.src)); }
            else if (e.kind == "l") r.by_src[e.layer + '\x01' + e.src].push_back(i);
            else fail("pack_manifest.tsv: unknown source kind");
        }
    }
    say("files from the game itself: " + std::to_string(r.done));
    /* the downloads */
    mkdirs(cache);
    int ai = 0;
    for (auto &a : r.arcs) {
        ai++;
        S path = J(cache, a.name);
        { char m[300]; snprintf(m, sizeof m, "mod %d of %d: %s", ai, (int)r.arcs.size(), a.name.c_str()); step(m); }
        if (!(exists(path) && fsize(path) == a.size && sha_file(path) == a.sha)) {
            char lbl[300]; snprintf(lbl, sizeof lbl, "downloading %s", a.name.c_str());
            http_download("https://gamebanana.com/dl/" + a.file, path, a.size, a.sha, lbl);
        } else say("cached " + a.name);
        say("extracting " + a.name);
        FILE *fp = _wfopen(W(path).c_str(), L"rb");
        if (!fp) fail("cannot open " + path);
        r.cur_layer = a.layer;
        int e = ends(lower(a.name), ".zip") ? up_zip_extract(fp, Rebuild::cb, &r) : up_7z_extract(fp, Rebuild::cb, &r);
        fclose(fp);
        if (e == -100) fail(r.err);
        if (e) fail(a.name + ": cannot extract (error " + std::to_string(e) + ")");
        r.finish_member();
    }
    if (r.done != r.files.size()) fail("the pack is incomplete: " + std::to_string(r.done) + " of " + std::to_string(r.files.size()) + " files");
    say("pack rebuilt: " + std::to_string(r.done) + " files, all SHA-256 checked");
}

static int run(void (*sayf)(const char *), char *err, int errn, std::function<int()> fn)
{
    g_say = sayf; g_steps = g_done = g_started = 0;
    try { int rc = fn(); g_say = NULL; return rc; }
    catch (Fail &f) { if (err && errn) snprintf(err, (size_t)errn, "%s", f.msg.c_str()); say("ERROR: " + f.msg); }
    catch (std::exception &x) { if (err && errn) snprintf(err, (size_t)errn, "%s", x.what()); say(S("ERROR: ") + x.what()); }
    g_say = NULL;
    return 1;
}
static void check_game(const S &game)
{
    if (!exists(J(game, "Rayman Legends.exe")) && !GetEnvironmentVariableA("RLPACK_ANY_GAME", NULL, 0)) fail(game + " is not a Rayman Legends folder");
}

}   /* namespace rcp */

extern "C" int rl_pack_install(const wchar_t *game, const wchar_t *pack_dir, const wchar_t *cache_dir, void (*say)(const char *), char *err, int errn)
{
    using namespace rcp;
    S g = utf8(game), pd = utf8(pack_dir), cd = utf8(cache_dir);
    return run(say, err, errn, [&]() {
        check_game(g);
        Library lib(g); lib.recover();
        mkdirs(lib.root); set_hidden(lib.root);
        S work = J(lib.root, "rlpack_build");          /* on the game drive: the mods are moved into place, not copied */
        rebuild(g, pd, cd, work);
        cmd_install(lib, work, true);
        rmtree(work);
        return 0;
    });
}

extern "C" int rl_lib_run(const wchar_t *game, const char *cmd, const wchar_t *pending, void (*say)(const char *), char *err, int errn)
{
    using namespace rcp;
    S g = utf8(game), c = cmd, pf = pending ? utf8(pending) : S();
    return run(say, err, errn, [&]() -> int {
        check_game(g);
        Library lib(g);
        lib.recover();
        if (c == "recover") return 0;
        if (!lib.exists_()) {
            if (c == "check") { rcp::say("no mod library"); return 3; }
            if (c == "apply" && !pf.empty() && exists(pf)) remove_file(pf);
            rcp::say("no mod library: nothing to do"); return 0;
        }
        if (c == "check") { bool ok = lib.check(); rcp::say(ok ? "game files match the mod library" : "game files differ from the mod library"); return ok ? 0 : 3; }
        if (c == "apply") {
            JVal mods = lib.manifest(); S text; bool have_text = false;
            if (!pf.empty() && exists(pf)) {
                std::map<S, bool> want;
                for (auto &line : splitlines(read_text(pf))) {
                    size_t eq = line.rfind('='); if (eq == S::npos) continue;
                    S v = strip(line.substr(eq + 1)); want[strip(line.substr(0, eq))] = !(v == "0" || v == "off" || v == "false");
                }
                for (auto &kv : mods.o) {
                    if (want.count("*")) jset(kv.second, "enabled", jbool(want["*"]));
                    if (want.count(kv.first)) jset(kv.second, "enabled", jbool(want[kv.first]));
                }
                text = Library::manifest_text(mods); have_text = true;
            }
            lib.apply(mods, have_text ? &text : NULL, {}, false);
            if (!pf.empty() && exists(pf)) remove_file(pf);
            return 0;
        }
        if (c == "uninstall" || c == "uninstall-all") {
            JVal mods = lib.manifest(); std::vector<S> gone;
            for (auto &kv : mods.o) if (c == "uninstall-all" || starts(kv.first, PACK_PREFIX)) gone.push_back(kv.first);
            for (auto &m : gone) jdel(mods, m);
            S text = Library::manifest_text(mods);
            lib.apply(mods, &text, gone, false);
            rcp::say("removed " + std::to_string(gone.size()) + " mods");
            return 0;
        }
        fail("unknown command " + c);
    });
}

/* unzip (the Python package): every member under dest; 0 = done */
struct UnzipCtx { std::string dest; std::unique_ptr<rcp::File> f; bool bad = false; };
static int unzip_cb(void *c, const char *name, uint64_t, const uint8_t *data, size_t n)
{
    UnzipCtx *u = (UnzipCtx *)c;
    try {
        if (name) {
            std::string nm = name;
            if (nm.find("..") != std::string::npos || nm.empty() || nm[0] == '/' || nm.find(':') != std::string::npos) { u->bad = true; return -50; }
            std::string p = rcp::J(u->dest, rcp::repl(nm, '/', '\\'));
            u->f.reset(); rcp::mkdirs(rcp::dirname(p)); u->f.reset(new rcp::File(p, true));
            return 0;
        }
        if (u->f) u->f->write(data, n);
        return 0;
    } catch (rcp::Fail &) { return -51; }
}
extern "C" int rl_unzip(const wchar_t *zip, const wchar_t *dest)
{
    UnzipCtx u; u.dest = rcp::utf8(dest);
    try { rcp::mkdirs(u.dest); } catch (rcp::Fail &) { return -52; }
    FILE *fp = _wfopen(zip, L"rb"); if (!fp) return -53;
    int e = up_zip_extract(fp, unzip_cb, &u);
    u.f.reset(); fclose(fp);
    return e;
}
