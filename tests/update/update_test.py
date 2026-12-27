"""Auto update against a stand-in for GitHub, with a throwaway release key.   python -I tests/update/update_test.py"""
import hashlib, http.server as hs, json, os, shutil, subprocess, sys, tempfile, threading

HERE = os.path.dirname(os.path.abspath(__file__))
SIGN = os.path.join(HERE, '..', '..', 'tools', 'release_sign.exe')
FAILS = []
FILES = {}
BASE = 'http://127.0.0.1:8098'


def check(name, ok, detail=''):
    print(('ok    ' if ok else 'FAIL  ') + name + (f'  ({detail})' if detail and not ok else ''))
    if not ok:
        FAILS.append(name)


class H(hs.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        b = FILES.get(self.path)
        self.send_response(200 if b is not None else 404); self.send_header('Content-Length', str(len(b or b''))); self.end_headers()
        self.wfile.write(b or b'')


def release(box, key, ver, build='own', dll=b'MZ new dll ' * 100, tamper=None, other_key=None):
    man = json.dumps({'version': ver, 'build': build, 'size': len(dll), 'sha256': hashlib.sha256(dll).hexdigest()}).encode()
    mp, sp = os.path.join(box, 'm.json'), os.path.join(box, 'm.sig')
    open(mp, 'wb').write(man)
    subprocess.run([SIGN, 'sign', other_key or key, mp, sp], check=True)
    sig = open(sp, 'rb').read()
    if tamper == 'manifest':
        man = man.replace(b'"own"', b'"own" ')
    if tamper == 'dll':
        dll = dll[:-1] + b'X'
    FILES.clear()
    # the shared repo: a newer mod pack launcher release and a DLL pre-release come before the DLL release
    rels = [{'tag_name': 'launcher-v9.9.9', 'prerelease': False, 'assets': [
                {'name': 'rlpack-launcher-9.9.9.zip', 'browser_download_url': f'{BASE}/dl/launcher/rlpack-launcher-9.9.9.zip'}]},
            {'tag_name': 'v9.0.0-test', 'prerelease': True, 'assets': [
                {'name': n, 'browser_download_url': f'{BASE}/dl/pre/{n}'} for n in ('rlonline-update.json', 'rlonline-update.sig', 'version.dll')]},
            {'tag_name': 'v' + ver, 'prerelease': False, 'assets': [
                {'name': n, 'browser_download_url': f'{BASE}/dl/{n}'} for n in ('rlonline-update.json', 'rlonline-update.sig', 'version.dll')]}]
    FILES['/releases'] = json.dumps(rels).encode()
    FILES['/dl/pre/rlonline-update.json'] = FILES['/dl/pre/rlonline-update.sig'] = FILES['/dl/pre/version.dll'] = b'pre-release: must not be read'
    FILES['/dl/rlonline-update.json'], FILES['/dl/rlonline-update.sig'], FILES['/dl/version.dll'] = man, sig, dll


def run(exe, dll, *extra):
    r = subprocess.run([exe, dll, *extra], capture_output=True, text=True, env=dict(os.environ, RLONLINE_TEST_UPDATE_BASE=BASE), timeout=60)
    return r.stdout.strip(), r.stderr


def main():
    box = tempfile.mkdtemp(prefix='rl_upd_')
    srv = hs.HTTPServer(('127.0.0.1', 8098), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        key, other = os.path.join(box, 'k.bin'), os.path.join(box, 'k2.bin')
        subprocess.run([SIGN, 'genkey', key, os.path.join(HERE, 'test_key.h')], check=True, capture_output=True)
        subprocess.run([SIGN, 'genkey', other, os.path.join(box, 'other.h')], check=True, capture_output=True)
        r = subprocess.run(['cmd', '/c', os.path.join(HERE, 'build.bat')], capture_output=True, text=True)
        exe = os.path.join(HERE, 'rlo_check.exe')
        check('test program builds', r.returncode == 0 and os.path.exists(exe), r.stdout[-800:])
        dll = os.path.join(box, 'game', 'version.dll'); os.makedirs(os.path.dirname(dll))
        fresh = lambda: open(dll, 'wb').write(b'MZ old dll')
        old = lambda: open(dll, 'rb').read() == b'MZ old dll'
        fresh(); FILES.clear()
        check('no release: nothing happens, no message', run(exe, dll)[0] == '[]' and old())
        for name, kw in (('older version', dict(ver='0.9.0')), ('same version', dict(ver='1.0.0')),
                         ('publishing build release ignored by the own build', dict(ver='2.0.0', build='publish')),
                         ('changed manifest (signature broken)', dict(ver='2.0.0', tamper='manifest')),
                         ('signed with another key', dict(ver='2.0.0', other_key=other))):
            release(box, key, **kw)
            out, err = run(exe, dll)
            check(f'not installed: {name}', out == '[]' and old() and not os.path.exists(dll + '.new'), (out, err))
        release(box, key, '2.0.0', tamper='dll')
        out, _ = run(exe, dll)
        check('not installed: DLL changed on the way', 'damaged' in out and old() and not os.path.exists(dll + '.new'), out)
        release(box, key, '2.0.0')
        out, _ = run(exe, dll)
        check('signed newer release installed for the next start', 'Updated to version 2.0.0' in out
              and open(dll, 'rb').read() == b'MZ new dll ' * 100 and open(dll + '.old', 'rb').read() == b'MZ old dll', out)
        ini = os.path.join(box, 'game', 'enhanced.ini')
        FILES.clear()
        out, _ = run(exe, dll, ini)
        check('next start: old copy removed; on by default, nothing newer', not os.path.exists(dll + '.old') and out == '[]', out)
        fresh(); release(box, key, '3.0.0')
        out, _ = run(exe, dll, ini)
        check('on by default (no ini): newer release installed at start', 'Updated to version 3.0.0' in out, out)
        open(ini, 'w').write('[update]\nauto=0\n')
        fresh()
        out, err = run(exe, dll, ini)
        check('Update automatically off: nothing checked or installed', out == '[]' and old() and 'off' in err, (out, err))
    finally:
        srv.shutdown()
        shutil.rmtree(box, ignore_errors=True)
    print(f'{len(FAILS)} failed' if FAILS else 'all passed')
    sys.exit(1 if FAILS else 0)


if __name__ == '__main__':
    main()
