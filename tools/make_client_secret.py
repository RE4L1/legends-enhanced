"""Make the shared client secret once (the challenge check, integrity.py / version_proxy/integrity.cpp).

    python -I tools/make_client_secret.py

Writes client_secret.txt (server, packed into server.pak) and version_proxy/client_secret.h (DLL, stored as two halves
XORed so it isn't one plain byte string). Refuses to overwrite: a new secret means every released DLL stops logging in.
This is not a real secret: it ships inside every DLL and server.pak. It only stops programs written from scratch.
"""
import os, secrets, sys
SRC = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TXT, H = os.path.join(SRC, 'client_secret.txt'), os.path.join(SRC, 'version_proxy', 'client_secret.h')
if os.path.exists(TXT) or os.path.exists(H):
    sys.exit('client secret exists, not overwritten')
s, a = secrets.token_bytes(32), secrets.token_bytes(32)
b = bytes(x ^ y for x, y in zip(s, a))
arr = lambda v: ', '.join(f'0x{x:02x}' for x in v)
open(TXT, 'w').write(s.hex() + '\n')
open(H, 'w').write('/* made by tools/make_client_secret.py: secret = k_cs_a XOR k_cs_b (integrity.cpp) */\n'
                   f'static const unsigned char k_cs_a[32] = {{ {arr(a)} }};\n'
                   f'static const unsigned char k_cs_b[32] = {{ {arr(b)} }};\n')
print('made client_secret.txt and version_proxy/client_secret.h')
