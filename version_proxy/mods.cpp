/* Mods tab: the mods in the game's Rayman Control Panel mod library (<game>\.rcp_mods), the same list Rayman Control
   Panel's Mod Loader shows (the Merged Pack installs its mods there; mods added with Rayman Control Panel show too).
   Each mod can be turned off (its files go back to the originals kept in .rcp_mods\file_history) or on again; "Turn
   all off" gives the original game files. The game keeps its archives open while it runs, so changes are saved to
   <server folder>\mods_pending.txt ('<mod id>=0|1' lines) and applied at the next start, before the game opens them
   (server_boot.c apply_pending_mods -> rcplib.cpp, the C++ port of tools\rcp_library.py).
   A mod with a requires.txt (the Merged Pack's compatibility mod) follows the mods it needs: it is applied only
   while all of them are on. Included by overlay.cpp after settings.cpp (uses restart_thread, server_file, say). */

#include "jsonv.h"   /* JVal, JParse */

static bool json_file(const std::wstring &path, JVal &out)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; std::string d;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart < (16 << 20)) {
        d.resize((size_t)sz.QuadPart); DWORD got = 0;
        if (!ReadFile(f, &d[0], (DWORD)d.size(), &got, NULL)) got = 0;
        d.resize(got);
    }
    CloseHandle(f);
    size_t st = d.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    JParse jp{ d.data() + st, d.data() + d.size() };
    out = jp.value();
    return !jp.bad && out.t == JVal::OBJ;
}
static std::wstring wide(const std::string &s)
{
    std::wstring w(s.size() + 1, L'\0');
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], (int)w.size());
    w.resize(n > 0 ? n - 1 : 0);
    return w;
}

/* ---- the library */
struct ModRow {
    std::string id, name, version, author, desc, website;
    bool on = true;            /* in mods.json */
    bool want = true;          /* what the tab asks for (pending) */
    std::vector<std::string> needs;
    std::string pack;          /* pack.txt: the pack this mod came with (listed under that heading) */
    struct Part { std::string name, version, author; };
    std::vector<Part> parts;   /* a single merged mod (Merged Pack up to 1.8.0): the mods inside it */
    bool modified = false;     /* its files changed since it was installed (it then leaves its Modpack heading) */
    std::string group;         /* heading it is listed under ("" = the other mods) */
    bool unreadable = false;
};

/* total size and newest file time (Unix seconds) of a mod folder */
static void folder_stats(const std::wstring &dir, unsigned long long &bytes, long long &newest)
{
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { folder_stats(dir + L"\\" + fd.cFileName, bytes, newest); continue; }
        bytes += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        long long t = (long long)((((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime) / 10000000ULL) - 11644473600LL;
        if (t > newest) newest = t;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* "Merged pack built from: A v1.0.0 by X; B (locally patched) v1.2.1 by Y. Priority ..." -> its parts */
static std::vector<ModRow::Part> merged_parts(const std::string &desc)
{
    std::vector<ModRow::Part> out;
    const char *tag = "Merged pack built from: ";
    size_t a = desc.find(tag); if (a == std::string::npos) return out;
    a += strlen(tag);
    size_t end = desc.find(". ", a); std::string list = desc.substr(a, end == std::string::npos ? std::string::npos : end - a);
    size_t p = 0;
    while (p < list.size()) {
        size_t q = list.find("; ", p); std::string it = list.substr(p, q == std::string::npos ? std::string::npos : q - p);
        p = q == std::string::npos ? list.size() : q + 2;
        ModRow::Part pt;
        size_t by = it.rfind(" by "); if (by != std::string::npos) { pt.author = it.substr(by + 4); it.resize(by); }
        size_t v = it.rfind(" v"); if (v != std::string::npos && v + 2 < it.size() && isdigit((unsigned char)it[v + 2])) { pt.version = it.substr(v + 2); it.resize(v); }
        /* parts changed from their original release (patched or converted when the pack was made) */
        bool mod = false;
        for (const char *m : { " (locally patched)", ", converted locally", " (converted locally)" }) {
            size_t f = it.find(m); if (f != std::string::npos) { it.erase(f, strlen(m)); mod = true; }
        }
        if (mod) it += " (modified)";
        pt.name = it; out.push_back(pt);
    }
    return out;
}
static std::vector<ModRow> g_mods;
static bool g_mods_loaded, g_mods_lib;       /* read once per opening of the tab; a library exists */
static std::string g_mods_error;
static bool g_mods_restarting;

static std::wstring game_dir()
{
    wchar_t p[MAX_PATH]; GetModuleFileNameW(NULL, p, MAX_PATH);
    wchar_t *sl = wcsrchr(p, L'\\'); if (sl) *sl = 0;
    return p;
}
static std::wstring pending_path() { return server_file(L"mods_pending.txt"); }

static void mods_load()
{
    g_mods.clear(); g_mods_error.clear(); g_mods_loaded = true;
    std::wstring lib = game_dir() + L"\\.rcp_mods";
    JVal man;
    g_mods_lib = GetFileAttributesW((lib + L"\\mods.json").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!g_mods_lib) return;
    if (!json_file(lib + L"\\mods.json", man) || !man.get("mods") || man.get("mods")->t != JVal::OBJ) {
        g_mods_error = "The mod list (.rcp_mods\\mods.json) could not be read."; return;
    }
    JVal stamps; json_file(lib + L"\\rlpack.json", stamps);
    for (auto &kv : man.get("mods")->o) {
        ModRow r; r.id = kv.first;
        const JVal *en = kv.second.get("enabled"); r.on = !en || en->t != JVal::BOOL || en->b; r.want = r.on;
        JVal meta;
        std::wstring dir = lib + L"\\mods\\" + wide(r.id);
        if (json_file(dir + L"\\metadata.jsonc", meta)) {
            r.name = meta.str("name"); r.version = meta.str("version"); r.author = meta.str("author");
            r.desc = meta.str("description"); r.website = meta.str("website");
            for (char &c : r.desc) if (c == '\r') c = '\n';
        } else r.unreadable = true;
        if (r.name.empty()) r.name = r.id;
        r.parts = merged_parts(r.desc);
        if (FILE *pf = _wfopen((dir + L"\\pack.txt").c_str(), L"r")) {
            char line[200] = ""; if (fgets(line, sizeof line, pf)) { r.pack = line; while (!r.pack.empty() && (r.pack.back() == '\n' || r.pack.back() == '\r')) r.pack.pop_back(); }
            fclose(pf);
        }
        FILE *f = _wfopen((dir + L"\\requires.txt").c_str(), L"r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof line, f)) {
                std::string l = line; while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
                if (!l.empty()) r.needs.push_back(l);
            }
            fclose(f);
        }
        /* changed since installed: size differs from what Rayman Control Panel / the pack installer recorded
           (install_info.size), or a file is newer than the pack installer saw (rlpack.json) */
        unsigned long long bytes = 0; long long newest = 0;
        folder_stats(dir, bytes, newest);
        const JVal *ii = kv.second.get("install_info"), *sz = ii ? ii->get("size") : nullptr;
        if (sz && sz->t == JVal::NUM && sz->n > 0 && (unsigned long long)sz->n != bytes) r.modified = true;
        if (stamps.get("mods")) { const JVal *t = stamps.get("mods")->get(r.id.c_str());
            if (t && t->t == JVal::NUM && newest > (long long)t->n) r.modified = true; }
        /* " (modified)" in a name: the mod differs from its original release (the pack's builder writes it) */
        static const std::string MOD = " (modified)";
        bool has_mark = r.name.size() >= MOD.size() && r.name.compare(r.name.size() - MOD.size(), MOD.size(), MOD) == 0;
        if (r.modified) { if (!has_mark) r.name += MOD; }
        else if (!r.pack.empty()) r.group = "Modpack - " + r.pack;
        else if (!r.parts.empty()) {      /* the earlier one-mod Merged Pack: "Rayman Legends Merged Pack (DE ...)" */
            std::string n = r.name; size_t br = n.find(" ("); if (br != std::string::npos) n.resize(br);
            r.group = "Modpack - " + n + (r.version.empty() ? "" : " " + r.version);
        }
        g_mods.push_back(r);
    }
    /* changes made earlier and not applied yet */
    FILE *f = _wfopen(pending_path().c_str(), L"r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            std::string l = line; while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            size_t eq = l.rfind('='); if (eq == std::string::npos) continue;
            std::string id = l.substr(0, eq); bool v = l.substr(eq + 1) != "0";
            for (auto &r : g_mods) if (id == "*" || r.id == id) r.want = v;
        }
        fclose(f);
    }
}
static bool mods_dirty() { for (auto &r : g_mods) if (r.want != r.on) return true; return false; }
static bool mod_wanted(const std::string &id) { for (auto &r : g_mods) if (r.id == id) return r.want; return false; }
static bool mod_effective(const ModRow &r, bool want)   /* applied at all (a mod that needs others follows them) */
{
    if (!(want ? r.want : r.on)) return false;
    for (auto &n : r.needs) {
        bool found = false;
        for (auto &o : g_mods) if (o.id == n) { found = true; if (!(want ? o.want : o.on)) return false; }
        if (!found) return false;
    }
    return true;
}
static void mods_save_pending()
{
    std::wstring pf = pending_path();
    if (!mods_dirty()) { DeleteFileW(pf.c_str()); return; }
    FILE *f = _wfopen(pf.c_str(), L"w");
    if (!f) { say("Could not save the mod changes."); return; }
    for (auto &r : g_mods) fprintf(f, "%s=%d\n", r.id.c_str(), r.want ? 1 : 0);
    fclose(f);
    olog("mods: changes saved for the next start");
}

/* profile_button.c: is a mod whose id ends with `suffix` applied (enabled in the library)? Reads mods.json on its own,
   so the overlay's mod list is left alone (this runs on the game thread). */
extern "C" int rl_mod_applied(const char *suffix)
{
    JVal man;
    if (!json_file(game_dir() + L"\\.rcp_mods\\mods.json", man) || !man.get("mods") || man.get("mods")->t != JVal::OBJ) return 0;
    size_t n = strlen(suffix);
    for (auto &kv : man.get("mods")->o) {
        const JVal *en = kv.second.get("enabled");
        bool on = !en || en->t != JVal::BOOL || en->b;
        const std::string &id = kv.first;
        if (on && id.size() >= n && id.compare(id.size() - n, n, suffix) == 0) return 1;
    }
    return 0;
}

/* The Options tab's Button prompts switch = the prompt mods: 0 Xbox 360 (all off, the game's own prompts),
   1 PlayStation 3 (DualShock 3 HUD), 2 PlayStation 4 (DualShock 4 HUD), 3 Switch Pro Controller HUD, 4 Switch Handheld HUD.
   All point the Xbox prompt files elsewhere, so at most one is on. Each kind is found by its pack id or its own id.
   A change is saved like one made here and applied at the next start. */
#define PROMPT_KINDS 4
static const char *const PROMPT_MOD_IDS[PROMPT_KINDS][2] = {
    { "RLMergedPack.DualShock3HUD", "RaymanLegends.Gamefiles.DualShock3" },
    { "RLMergedPack.PS4Prompts", "RaymanLegends.Gamefiles.DualShock4" },
    { "RLMergedPack.SwitchPro", "RaymanLegends.Gamefiles.SwitchPro" },
    { "RLMergedPack.SwitchHandheld", "RaymanLegends.Gamefiles.SwitchHandheld" } };
static int prompt_kind(const std::string &id)   /* 1..PROMPT_KINDS, 0 = not a prompt mod */
{
    for (int k = 0; k < PROMPT_KINDS; k++) if (id == PROMPT_MOD_IDS[k][0] || id == PROMPT_MOD_IDS[k][1]) return k + 1;
    return 0;
}
static int prompt_mod_state(int *avail)  /* what the next start applies; *avail: bit k = kind k installed */
{
    mods_load();
    int st = 0, av = 0;
    for (auto &r : g_mods) if (int k = prompt_kind(r.id)) { av |= 1 << k; if (r.want) st = k; }
    if (avail) *avail = av;
    return st;
}
static bool prompt_mod_pending()
{
    for (auto &r : g_mods) if (prompt_kind(r.id) && r.want != r.on) return true;
    return false;
}
static void prompt_mod_set(int choice)
{
    bool changed = false;
    for (auto &r : g_mods) if (int k = prompt_kind(r.id))
        if (r.want != (choice == k)) { r.want = choice == k; changed = true; }
    if (!changed) return;
    mods_save_pending();
    static const char *const msg[PROMPT_KINDS + 1] = { "prompts: Xbox 360 (prompt mods off) at the next start",
                                         "prompts: PlayStation 3 (DualShock 3 HUD) at the next start",
                                         "prompts: PlayStation 4 (DualShock 4 HUD) at the next start",
                                         "prompts: Switch Pro Controller at the next start",
                                         "prompts: Switch handheld at the next start" };
    olog(msg[choice >= 0 && choice <= PROMPT_KINDS ? choice : 0]);
}

/* kinds of mod: the Mods tab puts a heading over mods of one kind that sit next to each other in a modpack */
static const char *mod_category(const std::string &id)
{
    static const char *const map[][2] = {
        { "RLMergedPack.DualShock3HUD", "Button prompts" }, { "RLMergedPack.PS4Prompts", "Button prompts" },
        { "RLMergedPack.SwitchPro", "Button prompts" }, { "RLMergedPack.SwitchHandheld", "Button prompts" },
        { "RLMergedPack.FixesImprovements", "Fixes & Improvements" }, { "RLMergedPack.FixedAssets", "Fixes & Improvements" },
        { "RLMergedPack.SwitchMusicStele", "Console assets" }, { "RLMergedPack.TitleScreen", "Console assets" },
        { "RLMergedPack.PS4Assets", "Console assets" },
        { "RLMergedPack.ExclusiveCharacters", "Characters" }, { "RLMergedPack.Compatibility", "Characters" } };
    for (auto &m : map) if (id == m[0]) return m[1];
    return "";
}

static int g_mods_sort = -1;    /* Sort by: 0 Default, 1 Mod Priority, 2 A-Z (-1 = not read yet) */
static void draw_mods_tab()
{
    if (!g_mods_loaded) mods_load();
    if (!g_mods_lib) {
        ImGui::TextWrapped("No mods installed.");
        ImGui::TextDisabled("Mods installed with the Merged Pack or Rayman Control Panel's Mod Loader show here.");
        if (ImGui::Button("Refresh")) mods_load();
        return;
    }
    if (!g_mods_error.empty()) { ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", g_mods_error.c_str()); if (ImGui::Button("Refresh")) mods_load(); return; }

    /* Sort by (top right): Default = modpacks in boxes with kind headings; Mod Priority = one list in priority order;
       A-Z = one list by name. Remembered in enhanced.ini [overlay] mods_sort. */
    static const char *const sorts[] = { "Default", "Mod Priority", "A-Z" };
    if (g_mods_sort < 0) {
        g_mods_sort = GetPrivateProfileIntW(L"overlay", L"mods_sort", 0, g_ini_settings);
        if (g_mods_sort < 0 || g_mods_sort > 2) g_mods_sort = 0;
    }
    {
        /* the note on the left, Sort by on the right; when they would touch, the note goes on the next line */
        const char *note = g_mods_sort == 2 ? "Sorted by name. Mod Priority shows which mod wins when two change the same file."
                                            : "Higher in the list wins when two mods change the same file.";
        const ImGuiStyle &st = ImGui::GetStyle();
        float bw = ImGui::CalcTextSize(sorts[g_mods_sort]).x + st.FramePadding.x * 2;
        float lw = ImGui::CalcTextSize("Sort by:").x + st.ItemSpacing.x;
        float x0 = ImGui::GetCursorPosX(), avail = ImGui::GetContentRegionAvail().x;
        bool fits = ImGui::CalcTextSize(note).x + st.ItemSpacing.x * 2 + lw + bw <= avail;
        if (fits) { ImGui::AlignTextToFramePadding(); ImGui::TextDisabled("%s", note); ImGui::SameLine(x0 + avail - bw - lw); }
        else ImGui::SetCursorPosX(x0 + avail - bw - lw);
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted("Sort by:"); ImGui::SameLine();
        if (ImGui::Button(sorts[g_mods_sort])) ImGui::OpenPopup("##sortby");
        if (ImGui::BeginPopup("##sortby")) {
            for (int k = 0; k < 3; k++)
                if (ImGui::Selectable(sorts[k], g_mods_sort == k)) { g_mods_sort = k; ini_put_int(L"overlay", L"mods_sort", k); }
            ImGui::EndPopup();
        }
        if (!fits) {
            ImGui::PushTextWrapPos(x0 + avail);
            ImGui::TextDisabled("%s", note);
            ImGui::PopTextWrapPos();
        }
    }
    bool changed = false;
    /* headings: each modpack whose mods are as installed, in the order it first appears, then the other mods
       (mods of a pack that were changed since show among them, marked "(modified)") */
    std::vector<std::string> groups; bool loose = false;
    for (auto &r : g_mods) {
        if (r.group.empty()) loose = true;
        else if (std::find(groups.begin(), groups.end(), r.group) == groups.end()) groups.push_back(r.group);
    }
    if (loose) groups.push_back("");
    if (g_mods_sort) groups.assign(1, std::string("\x01"));    /* one list, no headings */
    size_t rows = g_mods.size(); for (auto &r : g_mods) rows += r.parts.size() / 2;
    ImGui::BeginChild("##modlist", ImVec2(0, rows > 8 ? 330.0f : 0.0f),
                      rows > 8 ? ImGuiChildFlags_Borders : ImGuiChildFlags_AutoResizeY);
    for (auto &grp : groups) {
    std::vector<size_t> idx;                                    /* this heading's mods, in priority order */
    for (size_t i = 0; i < g_mods.size(); i++) if (g_mods_sort || g_mods[i].group == grp) idx.push_back(i);
    if (g_mods_sort == 2)
        std::stable_sort(idx.begin(), idx.end(), [](size_t a, size_t b) { return _stricmp(g_mods[a].name.c_str(), g_mods[b].name.c_str()) < 0; });
    if (idx.empty()) continue;
    /* a modpack that is one merged mod (1.7.0): its heading is its only line, with the checkbox on it */
    const bool merged = !g_mods_sort && !grp.empty() && !g_mods[idx[0]].parts.empty();
    const bool boxed = !g_mods_sort && !grp.empty() && !merged;                 /* a modpack: its mods in a box of their own */
    if (boxed) {
        ImGui::PushID(grp.c_str());
        ImGui::BeginChild("##pack", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", grp.c_str());
    } else if (!merged && !g_mods_sort) ImGui::SeparatorText(!grp.empty() ? grp.c_str() : groups.size() > 1 ? "Other mods" : "Installed mods");
    for (size_t k = 0; k < idx.size(); k++) {
        size_t i = idx[k];
        ModRow &r = g_mods[i];
        bool as_heading = merged;
        if (boxed) {    /* a heading over mods of one kind that sit next to each other; a line where such a run ends */
            auto cat = [&](size_t q) { return std::string(mod_category(g_mods[idx[q]].id)); };
            auto in_run = [&](size_t q) {
                std::string c = cat(q);
                return !c.empty() && ((q > 0 && cat(q - 1) == c) || (q + 1 < idx.size() && cat(q + 1) == c));
            };
            bool run = in_run(k), cont = run && k > 0 && cat(k - 1) == cat(k);
            if (run && !cont) ImGui::SeparatorText(cat(k).c_str());
            else if (!run && k > 0 && in_run(k - 1)) ImGui::Separator();
        }
        ImGui::PushID((int)i);
        bool follows = !r.needs.empty();
        bool v = follows ? mod_effective(r, true) : r.want;
        ImGui::BeginDisabled(follows || g_mods_restarting);
        if (ImGui::Checkbox("##on", &v) && !follows) {
            r.want = v; changed = true;
            /* the prompt mods point the same Xbox files elsewhere: turning one on turns the others off */
            if (v && prompt_kind(r.id))
                for (auto &o : g_mods) if (&o != &r && prompt_kind(o.id)) o.want = false;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        bool pending = r.want != r.on && !follows;
        if (pending) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.75f, 0.3f, 1));
        if (as_heading) ImGui::SeparatorText(grp.c_str());
        else ImGui::TextUnformatted(r.name.c_str());
        if (pending) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered() && !r.desc.empty()) {
            ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
            ImGui::TextUnformatted(r.desc.c_str()); ImGui::PopTextWrapPos(); ImGui::EndTooltip();
        }
        std::string sub;
        if (!r.version.empty()) sub += "v" + r.version;
        if (!r.author.empty()) sub += (sub.empty() ? "" : "  -  ") + r.author;
        if (follows) sub += (sub.empty() ? "" : "  -  ") + std::string("on while the mods it joins are on");
        if (r.unreadable) sub += "  (its files are missing)";
        float ind = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
        if (!r.parts.empty()) {     /* one merged mod: show what is inside it instead of its author list */
            ImGui::Indent(ind);
            if (!as_heading) ImGui::TextDisabled("v%s - one merged mod: these are turned on and off together", r.version.c_str());
            for (auto &pt : r.parts) {
                ImGui::BulletText("%s", pt.name.c_str());
                if (!pt.version.empty() || !pt.author.empty()) {
                    ImGui::SameLine(); ImGui::TextDisabled("v%s - %s", pt.version.c_str(), pt.author.c_str());
                }
            }
            ImGui::Unindent(ind);
        } else if (!sub.empty()) { ImGui::Indent(ind); ImGui::TextDisabled("%s", sub.c_str()); ImGui::Unindent(ind); }
        ImGui::PopID();
    }
    if (boxed) { ImGui::EndChild(); ImGui::PopID(); ImGui::Spacing(); }
    }
    ImGui::EndChild();
    ImGui::TextDisabled("Hover a name for its description. Also listed in Rayman Control Panel > Mod Loader.");

    ImGui::BeginDisabled(g_mods_restarting);
    if (ImGui::Button("Turn all off (original files)")) { for (auto &r : g_mods) r.want = false; changed = true; }
    ImGui::EndDisabled();
    /* tests: RLONLINE_TEST_MODS="<id>=0|1" makes that change once; RLONLINE_TEST_MODS_RESTART=1 then restarts */
    static bool test_done; bool test_restart = false;
    if (!test_done && getenv("RLONLINE_TEST_MODS")) {
        std::string t = getenv("RLONLINE_TEST_MODS"); size_t eq = t.rfind('=');
        test_done = true;
        if (eq != std::string::npos)
            for (auto &r : g_mods) if (r.id == t.substr(0, eq) && r.want != (t.substr(eq + 1) != "0")) { r.want = !r.want; changed = true; }
        test_restart = changed && getenv("RLONLINE_TEST_MODS_RESTART");
        olog(changed ? "mods: test change made" : "mods: test change already in place");
    }
    if (changed) mods_save_pending();

    ImGui::Separator();
    bool dirty = mods_dirty();
    if (dirty) {
        int off = 0, on = 0;
        for (auto &r : g_mods) if (r.needs.empty() && r.want != r.on) (r.want ? on : off)++;
        ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "%d to turn off, %d to turn on: applied when the game restarts.", off, on);
        ImGui::TextDisabled("Turned-off mods get their original files back. It takes about a minute.");
    } else ImGui::TextDisabled("No changes.");
    ImGui::BeginDisabled(!dirty || g_mods_restarting);
    if (ImGui::Button(g_mods_restarting ? "Restarting..." : "Restart to apply", ImVec2(140, 0)) || test_restart) {
        g_mods_restarting = true; olog("mods: restart to apply");
        say("Restarting the game to apply the mod changes...");
        HANDLE t = CreateThread(NULL, 0, restart_thread, NULL, 0, NULL); if (t) CloseHandle(t);
    }
    ImGui::SameLine();
    if (ImGui::Button("Undo changes", ImVec2(110, 0))) { for (auto &r : g_mods) r.want = r.on; mods_save_pending(); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) mods_load();
}
