/* playerkey.c outside the game. LOCALAPPDATA must point at a throwaway folder (login_test.py does that).
   Prints the keys: they belong to the throwaway folder only. */
#include <windows.h>
#include <stdio.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")
static void flog(const char *s) { fprintf(stderr, "%s\n", s); }
static int g_offline = 1;
/* test: RLONLINE_TEST_BUILD (default "aio") and RLONLINE_TEST_STEAM_ID (default none) */
const char *rl_build_name(void) { static char b[16]; if (!GetEnvironmentVariableA("RLONLINE_TEST_BUILD", b, sizeof b)) strcpy_s(b, sizeof b, "aio"); return b; }
unsigned long long rl_steam_account(void) { char s[32]; return GetEnvironmentVariableA("RLONLINE_TEST_STEAM_ID", s, sizeof s) ? _strtoui64(s, NULL, 10) : 0; }
void rl_save_name(char *out, size_t outsz)    /* test: the save name from RLONLINE_TEST_SAVE_NAME (default 3DM) */
{ if (!GetEnvironmentVariableA("RLONLINE_TEST_SAVE_NAME", out, (DWORD)outsz)) strcpy_s(out, outsz, "3DM"); if (!strcmp(out, "-")) out[0] = 0; }
#include "../../version_proxy/playerkey.c"
int main(int argc, char **argv)
{
    char k[32]; int r = rl_player_key(k, sizeof k);
    (void)argc; (void)argv;
    printf("%d %s\n", r, k);
    return 0;
}
