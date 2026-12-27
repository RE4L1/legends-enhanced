// Runs update_check (version_proxy/update.cpp) against a stand-in for GitHub (update_test.py).
// update_test.exe <dll path>  -> prints the message
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string>
#include <mutex>
#pragma comment(lib, "winhttp.lib")
#include "../../version_proxy/update.cpp"
static void lg(const char *s) { fprintf(stderr, "%s\n", s); }
int main(int argc, char **argv)
{
    wchar_t p[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, p, MAX_PATH);
    if (argc > 2) { wchar_t ini[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, ini, MAX_PATH); update_start(ini, p, lg); Sleep(3000); printf("[%s]\n", g_update_msg.c_str()); return 0; }
    printf("[%s]\n", update_check(p, lg).c_str());
    return 0;
}
