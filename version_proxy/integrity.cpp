/* Integrity check for going online, included by overlay.cpp after update.cpp.
   Signature self-check: a released version.dll carries the ECDSA P-256 signature (r|s) of the SHA-256 of the whole
      file with those 64 bytes zeroed, made with the release key (tools/sign_dll.py), in a slot inside the DLL
      (k_sig_slot: a 16-byte marker, then the 64 bytes). Nothing is appended after the end of the file (data there
      looks like a packer to antivirus programs). Checked once against the update key (update_key.h). The publishing
      build stays offline if it fails; the own build only logs it. */

/* the marker occurs once in the file: here (the search below uses this array, not a second copy of the text) */
extern "C" volatile const unsigned char k_sig_slot[80] = {
    'R', 'L', 'O', 'S', 'I', 'G', '-', 'S', 'L', 'O', 'T', '-', 'v', '0', '0', '2' };

static int self_signed_check()
{
    HMODULE me = NULL; wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)(void *)&self_signed_check, &me) || !GetModuleFileNameW(me, path, MAX_PATH)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz; std::string data; DWORD got = 0;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 80 && sz.QuadPart < (64 << 20)) {
        data.resize((size_t)sz.QuadPart);
        if (!ReadFile(f, &data[0], (DWORD)data.size(), &got, NULL) || got != data.size()) data.clear();
    }
    CloseHandle(f);
    char marker[16]; for (int i = 0; i < 16; i++) marker[i] = (char)k_sig_slot[i];
    size_t at = data.find(std::string(marker, 16));
    if (at == std::string::npos || at + 80 > data.size() || data.find(std::string(marker, 16), at + 1) != std::string::npos) return 0;
    std::string sig = data.substr(at + 16, 64);
    if (sig == std::string(64, '\0')) return 0;      /* not signed */
    memset(&data[at + 16], 0, 64);
    return upd_signed(data, sig) ? 1 : 0;
}

static int rl_self_signed()                   /* 1 = this file carries a valid release signature */
{
    static int state = -1;
    if (state < 0) {
        state = self_signed_check();
        olog(state ? "integrity: version.dll signature valid" : "integrity: version.dll is unsigned or was changed");
    }
    return state;
}
