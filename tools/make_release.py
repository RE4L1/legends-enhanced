"""Make the files of an auto-update release (version_proxy/update.cpp).

    python -I tools/make_release.py <version> own|publish [out folder]

1. sets RL_VERSION in version_proxy/rl_version.h and builds the DLL (build.bat / build.bat publish)
2. writes <out>/version.dll, rlonline-update.json and rlonline-update.sig (signed with the release key)
Upload those three files as the assets of a new GitHub release of the update repository (update.cpp: RL_UPDATE_REPO).
The release key is %LOCALAPPDATA%\\RLOnline-release\\release_key.bin, readable only by this Windows user. Back it up
somewhere safe and private: without it no further update can be signed.
"""
import hashlib, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
VP = os.path.join(SRC, 'version_proxy')
KEY = os.path.join(os.environ['LOCALAPPDATA'], 'RLOnline-release', 'release_key.bin')
SIGN = os.path.join(HERE, 'release_sign.exe')


def main():
    if len(sys.argv) < 3 or not re.match(r'^\d+\.\d+\.\d+$', sys.argv[1]) or sys.argv[2] not in ('own', 'publish'):
        sys.exit(__doc__)
    ver, build = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(SRC, 'release', f'{build}-{ver}')
    os.makedirs(out, exist_ok=True)
    h = os.path.join(VP, 'rl_version.h')
    text = open(h, encoding='utf-8').read()
    open(h, 'w', encoding='utf-8').write(re.sub(r'#define RL_VERSION "[^"]*"', f'#define RL_VERSION "{ver}"', text))
    bat = os.path.join(VP, 'build.bat')
    r = subprocess.run(['cmd', '/c', bat] + (['publish'] if build == 'publish' else []), capture_output=True, text=True)
    if r.returncode or ' error ' in r.stdout:
        sys.exit(r.stdout[-3000:])
    dll = os.path.join(SRC, 'publish', 'version.dll') if build == 'publish' else os.path.join(VP, 'version.dll')
    sys.path.insert(0, HERE)
    import sign_dll
    sign_dll.sign(dll)                                   # trailer for the signature self-check (integrity.cpp)
    data = open(dll, 'rb').read()
    if f'RLOnline-update/{ver}'.encode('utf-16-le') not in data:
        sys.exit('the built DLL does not carry the new version')
    open(os.path.join(out, 'version.dll'), 'wb').write(data)
    man = json.dumps({'version': ver, 'build': build, 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()}, indent=1).encode()
    mp, sp = os.path.join(out, 'rlonline-update.json'), os.path.join(out, 'rlonline-update.sig')
    open(mp, 'wb').write(man)
    r = subprocess.run([SIGN, 'sign', KEY, mp, sp])
    if r.returncode:
        sys.exit('signing failed (release key missing or from another Windows user?)')
    r = subprocess.run([SIGN, 'verify', os.path.join(VP, 'update_key.h'), mp, sp], capture_output=True, text=True)
    if r.stdout.strip() != '1':
        sys.exit('signature check failed: update_key.h does not belong to this release key')
    print(f'{build} {ver}: {out}\n  upload version.dll, rlonline-update.json and rlonline-update.sig to a new GitHub release')


if __name__ == '__main__':
    main()
