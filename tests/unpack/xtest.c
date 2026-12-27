/* xtest <archive> <out folder>: extract with unpack.c (for comparison with 7-Zip's output) */
#include "../../version_proxy/unpack.c"
#include <windows.h>
static FILE *g_out; static char g_dir[1024]; static unsigned long long g_n, g_bytes;
static void mkdirs(char *p) { char *s; for (s = p; *s; s++) if (*s == '/') { *s = 0; CreateDirectoryA(p, NULL); *s = '/'; } }
static int cb(void *ctx, const char *name, uint64_t size, const uint8_t *d, size_t n)
{
    (void)ctx; (void)size;
    if (name) {
        char p[2048];
        if (g_out) fclose(g_out);
        snprintf(p, sizeof p, "%s/%s", g_dir, name); mkdirs(p);
        g_out = fopen(p, "wb"); if (!g_out) return -100; g_n++; return 0;
    }
    if (fwrite(d, 1, n, g_out) != n) return -101;
    g_bytes += n; return 0;
}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb"); int e; size_t l = strlen(argv[1]);
    DWORD t = GetTickCount();
    if (!f) return 2;
    strcpy(g_dir, argv[2]); CreateDirectoryA(g_dir, NULL);
    e = (l > 4 && !_stricmp(argv[1] + l - 4, ".zip")) ? up_zip_extract(f, cb, NULL) : up_7z_extract(f, cb, NULL);
    if (g_out) fclose(g_out);
    printf("%s: result %d, %llu files, %llu bytes, %lu ms\n", argv[1], e, g_n, g_bytes, GetTickCount() - t);
    return e != 0;
}
