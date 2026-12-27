/* rtest: the native Legendary Upgrade install (version_proxy/rcplib.cpp) without the game running
     rtest rebuild <game> <pack dir> <cache dir> <out>    rebuild the pack's files only
     rtest install <game> <pack dir> <cache dir>          rebuild + install into the game's mod library
     rtest lib <game> apply|check|recover|uninstall [pending file]
     rtest unzip <zip> <folder>                                         */
#include "../../version_proxy/rcplib.cpp"
#include <stdio.h>
static void say(const char *m) { printf("%s\n", m); fflush(stdout); }
int wmain(int argc, wchar_t **argv)
{
    char err[1024] = ""; int rc = 2; DWORD t = GetTickCount();
    if (argc >= 6 && !wcscmp(argv[1], L"rebuild")) {
        rcp::g_say = say;
        try { rcp::rebuild(rcp::utf8(argv[2]), rcp::utf8(argv[3]), rcp::utf8(argv[4]), rcp::utf8(argv[5])); rc = 0; }
        catch (rcp::Fail &f) { printf("ERROR: %s\n", f.msg.c_str()); rc = 1; }
    } else if (argc >= 5 && !wcscmp(argv[1], L"install")) rc = rl_pack_install(argv[2], argv[3], argv[4], say, err, sizeof err);
    else if (argc >= 4 && !wcscmp(argv[1], L"lib")) {
        char c[32]; WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, c, sizeof c, NULL, NULL);
        rc = rl_lib_run(argv[2], c, argc >= 5 ? argv[4] : NULL, say, err, sizeof err);
    } else if (argc >= 4 && !wcscmp(argv[1], L"unzip")) rc = rl_unzip(argv[2], argv[3]);
    else { printf("usage: see rtest.cpp\n"); return 2; }
    printf("exit %d (%lu s)%s%s\n", rc, (GetTickCount() - t) / 1000, err[0] ? ": " : "", err);
    return rc;
}
