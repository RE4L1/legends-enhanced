"""Sign a built version.dll for the signature self-check (version_proxy/integrity.cpp).

    python -I tools/sign_dll.py <version.dll>

Writes the ECDSA P-256 signature (r|s) of the SHA-256 of the DLL (with these 64 bytes zeroed) into the slot inside
the DLL that follows the marker b"RLOSIG-SLOT-v002" (integrity.cpp k_sig_slot); the file size stays the same. Made
with the release key (%LOCALAPPDATA%\\RLOnline-release\\release_key.bin, tools/release_sign.exe). A trailer from the
older format (72 bytes ending in b"RLOSIG01") is removed.
"""
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
KEY = os.path.join(os.environ['LOCALAPPDATA'], 'RLOnline-release', 'release_key.bin')
SIGN = os.path.join(HERE, 'release_sign.exe')
OLD_MAGIC = b'RLOSIG01'
MARKER = b'RLOSIG-SLOT-v002'


def sign(dll):
    data = bytearray(open(dll, 'rb').read())
    if data.endswith(OLD_MAGIC):
        del data[-72:]
    at = data.find(MARKER)
    if at < 0 or data.find(MARKER, at + 1) >= 0:
        sys.exit('signature slot not found exactly once (old build?)')
    data[at + 16:at + 80] = bytes(64)
    d = tempfile.mkdtemp(prefix='rl_sign_')
    try:
        body, sig = os.path.join(d, 'body'), os.path.join(d, 'sig')
        open(body, 'wb').write(bytes(data))
        if subprocess.run([SIGN, 'sign', KEY, body, sig]).returncode:
            sys.exit('signing failed (release key missing or from another Windows user?)')
        s = open(sig, 'rb').read()
        r = subprocess.run([SIGN, 'verify', os.path.join(os.path.dirname(HERE), 'version_proxy', 'update_key.h'), body, sig],
                           capture_output=True, text=True)
        if len(s) != 64 or r.stdout.strip() != '1':
            sys.exit('signature check failed')
    finally:
        for n in os.listdir(d):
            os.remove(os.path.join(d, n))
        os.rmdir(d)
    data[at + 16:at + 80] = s
    open(dll, 'wb').write(bytes(data))
    print(f'signed {dll}')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sign(sys.argv[1])
