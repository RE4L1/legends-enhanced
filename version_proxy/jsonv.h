/* jsonv.h - a small JSON reader (mods.json, metadata.jsonc: comments and trailing commas allowed) and a writer in
   the layout of Python's json.dump(indent=2) (rcplib.cpp writes the files tools/rcp_library.py writes). */
#pragma once
#include <string>
#include <vector>
#include <utility>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>

struct JVal {
    enum T { NUL, BOOL, NUM, STR, ARR, OBJ } t = NUL;
    bool b = false; double n = 0; std::string s;
    std::vector<JVal> a; std::vector<std::pair<std::string, JVal>> o;
    const JVal *get(const char *k) const { for (auto &p : o) if (p.first == k) return &p.second; return nullptr; }
    std::string str(const char *k) const { const JVal *v = get(k); return v && v->t == STR ? v->s : std::string(); }
};
struct JParse {
    const char *p, *e; bool bad = false;
    void ws() {
        for (;;) {
            while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
            if (p + 1 < e && p[0] == '/' && p[1] == '/') { while (p < e && *p != '\n') p++; continue; }
            if (p + 1 < e && p[0] == '/' && p[1] == '*') { p += 2; while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) p++; p = p + 2 <= e ? p + 2 : e; continue; }
            return;
        }
    }
    static void utf8(std::string &o, unsigned c) {
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
        else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | (c >> 12 & 63)); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
    }
    std::string string() {
        std::string o; p++;
        while (p < e && *p != '"') {
            if (*p == '\\' && p + 1 < e) {
                char c = *++p; p++;
                switch (c) {
                case 'n': o += '\n'; break; case 'r': o += '\r'; break; case 't': o += '\t'; break;
                case 'b': o += '\b'; break; case 'f': o += '\f'; break;
                case 'u': {
                    unsigned v = 0;
                    for (int i = 0; i < 4 && p < e; i++, p++) v = v * 16 + (isdigit((unsigned char)*p) ? *p - '0' : (tolower(*p) - 'a' + 10));
                    if (v >= 0xD800 && v < 0xDC00 && p + 6 <= e && p[0] == '\\' && p[1] == 'u') {
                        unsigned w = 0; p += 2;
                        for (int i = 0; i < 4; i++, p++) w = w * 16 + (isdigit((unsigned char)*p) ? *p - '0' : (tolower(*p) - 'a' + 10));
                        v = 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00);
                    }
                    utf8(o, v); break;
                }
                default: o += c;
                }
            } else o += *p++;
        }
        if (p < e) p++; else bad = true;
        return o;
    }
    JVal value(int depth = 0) {
        JVal v; ws();
        if (p >= e || depth > 64) { bad = true; return v; }
        if (*p == '{') {
            v.t = JVal::OBJ; p++;
            for (;;) {
                ws(); if (p < e && *p == '}') { p++; break; }
                if (p >= e || *p != '"') { bad = true; break; }
                std::string k = string(); ws();
                if (p >= e || *p != ':') { bad = true; break; }
                p++; v.o.emplace_back(k, value(depth + 1)); ws();
                if (p < e && *p == ',') p++;
            }
        } else if (*p == '[') {
            v.t = JVal::ARR; p++;
            for (;;) {
                ws(); if (p < e && *p == ']') { p++; break; }
                if (p >= e) { bad = true; break; }
                v.a.push_back(value(depth + 1)); ws();
                if (p < e && *p == ',') p++;
            }
        } else if (*p == '"') { v.t = JVal::STR; v.s = string(); }
        else if (!strncmp(p, "true", e - p < 4 ? e - p : 4)) { v.t = JVal::BOOL; v.b = true; p += 4; }
        else if (!strncmp(p, "false", e - p < 5 ? e - p : 5)) { v.t = JVal::BOOL; p += 5; }
        else if (!strncmp(p, "null", e - p < 4 ? e - p : 4)) { p += 4; }
        else { v.t = JVal::NUM; char *end; v.n = strtod(p, &end); if (end == p) { bad = true; p++; } else p = end; }
        return v;
    }
};
/* Python json.dumps: indent < 0 = one line (", " and ": "), else that many spaces per level; ascii = ensure_ascii */
static void json_esc(std::string &o, const std::string &s, bool ascii)
{
    o += '"';
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': o += "\\\""; continue; case '\\': o += "\\\\"; continue; case '\n': o += "\\n"; continue;
        case '\r': o += "\\r"; continue; case '\t': o += "\\t"; continue; case '\b': o += "\\b"; continue; case '\f': o += "\\f"; continue;
        }
        if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; continue; }
        if (c < 0x80 || !ascii) { o += (char)c; continue; }
        unsigned cp = 0; int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        cp = c & (0x3F >> n);
        for (int k = 0; k < n && i + 1 < s.size(); k++) cp = cp << 6 | ((unsigned char)s[++i] & 0x3F);
        char b[16];
        if (cp >= 0x10000) { cp -= 0x10000; snprintf(b, sizeof b, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF)); }
        else snprintf(b, sizeof b, "\\u%04x", cp);
        o += b;
    }
    o += '"';
}
static void json_dump(std::string &o, const JVal &v, int indent, bool ascii, int lvl = 0)
{
    char b[40];
    std::string nl = indent < 0 ? "" : "\n" + std::string((size_t)(lvl + 1) * indent, ' ');
    std::string end = indent < 0 ? "" : "\n" + std::string((size_t)lvl * indent, ' ');
    const char *sep = indent < 0 ? ", " : ",";
    switch (v.t) {
    case JVal::NUL: o += "null"; break;
    case JVal::BOOL: o += v.b ? "true" : "false"; break;
    case JVal::NUM:
        if (v.n == (double)(long long)v.n && v.n > -9e15 && v.n < 9e15) snprintf(b, sizeof b, "%lld", (long long)v.n);
        else snprintf(b, sizeof b, "%.17g", v.n);
        o += b; break;
    case JVal::STR: json_esc(o, v.s, ascii); break;
    case JVal::ARR:
        if (v.a.empty()) { o += "[]"; break; }
        o += '[';
        for (size_t i = 0; i < v.a.size(); i++) { if (i) o += sep; o += nl; json_dump(o, v.a[i], indent, ascii, lvl + 1); }
        o += end; o += ']'; break;
    case JVal::OBJ:
        if (v.o.empty()) { o += "{}"; break; }
        o += '{';
        for (size_t i = 0; i < v.o.size(); i++) {
            if (i) o += sep;
            o += nl; json_esc(o, v.o[i].first, ascii); o += ": "; json_dump(o, v.o[i].second, indent, ascii, lvl + 1);
        }
        o += end; o += '}'; break;
    }
}
static JVal jstr(const std::string &s) { JVal v; v.t = JVal::STR; v.s = s; return v; }
static JVal jnum(double n) { JVal v; v.t = JVal::NUM; v.n = n; return v; }
static JVal jbool(bool b) { JVal v; v.t = JVal::BOOL; v.b = b; return v; }
static JVal jobj() { JVal v; v.t = JVal::OBJ; return v; }
static JVal jarr() { JVal v; v.t = JVal::ARR; return v; }
static JVal *jset(JVal &o, const std::string &k, const JVal &v)   /* dict[k] = v: keeps the key's place if it exists */
{
    for (auto &p : o.o) if (p.first == k) { p.second = v; return &p.second; }
    o.o.emplace_back(k, v); return &o.o.back().second;
}
static void jdel(JVal &o, const std::string &k)
{
    for (size_t i = 0; i < o.o.size(); i++) if (o.o[i].first == k) { o.o.erase(o.o.begin() + i); return; }
}
