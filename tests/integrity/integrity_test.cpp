// Signature self-check + challenge answer (version_proxy/integrity.cpp), built as an exe that checks its own file.
// tests/integrity/run.py signs this exe, then changes one byte, and compares the challenge answer with Python's.
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string>
#pragma comment(lib, "bcrypt.lib")
static void olog(const char *s) { printf("log: %s\n", s); }
static std::string g_nonce = "00112233445566778899aabbccddeeff";
static std::string api(const wchar_t *, const wchar_t *, const std::string &, int *st) { *st = 200; return "{\"nonce\": \"" + g_nonce + "\"}"; }
static std::string jstr(const std::string &j, const char *k)
{
    std::string kk = std::string("\"") + k + "\": \"";
    size_t p = j.find(kk); if (p == std::string::npos) return "";
    p += kk.size(); return j.substr(p, j.find('"', p) - p);
}
static const unsigned char k_update_pub_dummy = 0;
#define RL_UPDATE_KEY "update_key.h"
#include "../../version_proxy/update_key.h"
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
#include "../../version_proxy/integrity.cpp"
int main()
{
    printf("signed %d\n", rl_self_signed());
    printf("proof %s\n", proof_fields("RLK-TESTKEYTESTKEYTESTKEYTE").c_str());
    return 0;
}
