/* Release key for the auto update (version_proxy/update.cpp). Windows CNG, ECDSA P-256.
 *   release_sign genkey <key file> <public header>   make a new key (refuses to overwrite); the key file is encrypted for
 *                                                     this Windows user (DPAPI), the header holds the public key for the DLL
 *   release_sign sign <key file> <file> <sig file>    64-byte signature (r|s) of the SHA-256 of <file>
 *   release_sign verify <public header> <file> <sig>  prints 1 if valid (tests)
 * Keep the key file safe: without it no update can be signed, and a new key needs a manually installed DLL. */
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

static int readall(const char *p, BYTE **d, DWORD *n)
{
    FILE *f; long sz;
    if (fopen_s(&f, p, "rb") || !f) return 0;
    fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
    *d = (BYTE *)malloc(sz + 1); *n = (DWORD)fread(*d, 1, sz, f); fclose(f);
    return 1;
}
static int writeall(const char *p, const BYTE *d, DWORD n, int exclusive)
{
    FILE *f;
    if (fopen_s(&f, p, exclusive ? "wbx" : "wb") || !f) return 0;
    fwrite(d, 1, n, f); fclose(f); return 1;
}
static int sha(const BYTE *d, DWORD n, BYTE h[32]) { return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)d, n, h, 32) == 0; }

int main(int argc, char **argv)
{
    BCRYPT_KEY_HANDLE k = NULL; BYTE blob[512], *d = NULL, h[32], sig[64]; DWORD n = 0, got = 0;
    if (argc == 4 && !strcmp(argv[1], "genkey")) {
        DATA_BLOB in, out; char hdr[2048]; int o, i; FILE *t;
        if (fopen_s(&t, argv[2], "rb") == 0 && t) { fclose(t); fprintf(stderr, "key file exists, not overwritten\n"); return 2; }
        if (BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &k, 256, 0) || BCryptFinalizeKeyPair(k, 0)) return 3;
        if (BCryptExportKey(k, NULL, BCRYPT_ECCPRIVATE_BLOB, blob, sizeof blob, &got, 0)) return 3;
        in.cbData = got; in.pbData = blob;
        if (!CryptProtectData(&in, L"RLOnline release key", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return 3;
        if (!writeall(argv[2], out.pbData, out.cbData, 1)) return 4;
        SecureZeroMemory(blob, sizeof blob);
        if (BCryptExportKey(k, NULL, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof blob, &got, 0) || got != sizeof(BCRYPT_ECCKEY_BLOB) + 64) return 3;
        o = sprintf_s(hdr, sizeof hdr, "/* public release key for the auto update (tools/release_sign.c) */\r\nstatic const unsigned char k_update_pub[64] = {");
        for (i = 0; i < 64; i++) o += sprintf_s(hdr + o, sizeof hdr - o, "%s0x%02x", i ? (i % 16 ? ", " : ",\r\n    ") : "\r\n    ", blob[sizeof(BCRYPT_ECCKEY_BLOB) + i]);
        o += sprintf_s(hdr + o, sizeof hdr - o, "\r\n};\r\n");
        if (!writeall(argv[3], (BYTE *)hdr, o, 0)) return 4;
        printf("new key made\n"); return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "sign")) {
        DATA_BLOB in, out; BYTE *kd; DWORD kn;
        if (!readall(argv[2], &kd, &kn) || !readall(argv[3], &d, &n) || !sha(d, n, h)) return 4;
        in.cbData = kn; in.pbData = kd;
        if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) { fprintf(stderr, "key file not readable\n"); return 5; }
        if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL, BCRYPT_ECCPRIVATE_BLOB, &k, out.pbData, out.cbData, 0)) return 5;
        SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
        if (BCryptSignHash(k, NULL, h, 32, sig, 64, &got, 0) || got != 64) return 5;
        return writeall(argv[4], sig, 64, 0) ? 0 : 4;
    }
    if (argc == 5 && !strcmp(argv[1], "verify")) {
        BYTE *hd, pub[sizeof(BCRYPT_ECCKEY_BLOB) + 64]; DWORD hn, i = 0; BYTE *s; DWORD sn; char *p;
        BCRYPT_ECCKEY_BLOB *b = (BCRYPT_ECCKEY_BLOB *)pub;
        if (!readall(argv[2], &hd, &hn) || !readall(argv[3], &d, &n) || !readall(argv[4], &s, &sn) || !sha(d, n, h)) return 4;
        hd[hn] = 0; b->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC; b->cbKey = 32;
        for (p = strstr((char *)hd, "0x"); p && i < 64; p = strstr(p + 2, "0x")) pub[sizeof *b + i++] = (BYTE)strtoul(p, NULL, 16);
        if (i != 64 || BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL, BCRYPT_ECCPUBLIC_BLOB, &k, pub, sizeof pub, 0)) return 5;
        printf("%d\n", sn == 64 && BCryptVerifySignature(k, NULL, h, 32, s, 64, 0) == 0);
        return 0;
    }
    fprintf(stderr, "usage: release_sign genkey <key> <header> | sign <key> <file> <sig> | verify <header> <file> <sig>\n");
    return 1;
}
