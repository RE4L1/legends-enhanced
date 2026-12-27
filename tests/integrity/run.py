"""Build integrity_test.exe; unsigned -> 0, signed -> 1, one byte changed -> 0; challenge answer matches integrity.py."""
import hashlib, hmac, os, re, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(SRC, 'tools'))
import sign_dll
fails = []
def check(what, ok):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok: fails.append(what)
r = subprocess.run(['cmd', '/c', os.path.join(HERE, 'build.bat')], capture_output=True, text=True)
exe = os.path.join(HERE, 'integrity_test.exe')
if r.returncode or not os.path.exists(exe):
    sys.exit(r.stdout[-2000:])
d = tempfile.mkdtemp(prefix='rl_integ_')
try:
    t = os.path.join(d, 'it.exe')
    run = lambda: subprocess.run([t], capture_output=True, text=True).stdout
    shutil.copy(exe, t)
    out = run()
    check('unsigned file: self-check fails', 'signed 0' in out)
    secret = bytes.fromhex(open(os.path.join(SRC, 'client_secret.txt')).read().strip())
    want = hmac.new(secret, b'rlo1|00112233445566778899aabbccddeeff|RLK-TESTKEYTESTKEYTESTKEYTE', hashlib.sha256).hexdigest()
    check('challenge answer matches the server', f'"proof": "{want}"' in out)
    sign_dll.sign(t)
    check('signed file: self-check passes', 'signed 1' in run())
    sign_dll.sign(t)
    check('signing again replaces the signature, size unchanged', 'signed 1' in run() and os.path.getsize(t) == os.path.getsize(exe))
    data = bytearray(open(t, 'rb').read()); data[0x50] ^= 1; open(t, 'wb').write(data)   # DOS stub text: still runs
    check('one byte changed: self-check fails', 'signed 0' in run())
finally:
    shutil.rmtree(d, ignore_errors=True)
print('all passed' if not fails else f'{len(fails)} FAILED')
sys.exit(1 if fails else 0)
