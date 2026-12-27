"""Make the signed release files that version.dll downloads at its startup prompt (server_boot.c, components.c).

    python -I tools/make_component.py server <version> [out folder]
        Lumline's local server -> lumline-server.pak / .json / .sig        (release of RE4L1/lumline, tag server-v<version>)
    python -I tools/make_component.py pack <version> <patch folder> [out folder]
        Legendary Upgrade      -> legendary-upgrade.pak / .json / .sig     (release of RE4L1/legendary-upgrade, tag pack-v<version>)
        <patch folder> = the output of modpack_rebuild/tools/emit_patches.py (pack_manifest.tsv, pack_patches.bin)

<name>.pak is an RLPK bundle: b'RLPK', 32-byte ASCII id, u32 count, count x {u16 name length, name, u8 flags (1 = program
file, replaced; 0 = starting data, kept if present), u32 size, data}, little-endian. <name>.json:
    {"component": "lumline-server" | "legendary-upgrade", "version": "1.2.3", "file": "<name>.pak", "size": n, "sha256": "..."}
<name>.sig is the 64-byte ECDSA P-256 signature (r|s) of the SHA-256 of the json, by the release key (the same key and
check as the DLL's own auto update, update.cpp). version.dll installs nothing that does not carry a valid signature,
names another component or is older than what it has. Upload the three files as the release's assets.
"""
import hashlib, json, os, re, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
# Lumline's server: online_emu in the work folder, <hub>/lumline in a checkout of the repos
SERVER = SRC if os.path.exists(os.path.join(SRC, 'logger.py')) else os.path.join(SRC, 'lumline')
PROGRAM = ['logger.py', 'relay.py', 'accounts.py', 'prudp.py', 'folder_icon.py', 'auth.py',
           'cloud.py', 'integrity.py', 'TERMS.txt']      # replaced on update; client_secret.txt: written by version.dll
START_DATA = []                # only written when missing; the game's answers come from Lumline (no rdv.py, no rival data)
README = """Lumline - local server (Legends Enhanced)
========================================

version.dll (in the game folder) downloaded this folder from Lumline's signed
releases (github.com/RE4L1/lumline) and starts the server with the game; the
server stops by itself when the game exits.

  (profiles, friends and all game settings: press F1 in the game, or LB + D-pad down + R3 on a controller)
  capture.log      server log
  python\\         Python, if version.dll downloaded it (python.org embeddable package)
  pack\\           Legendary Upgrade's patch set, if you installed the mod pack
  boot.ini         your answers to the start-up questions; delete a line to be asked again
  components.ini   the installed versions of the server and the mod pack
  profiles\\       your profiles, scores and ghosts (kept when Lumline updates)

Program files here are replaced when a newer signed release is out.
Your profiles, scores, accounts and settings are never overwritten.
Needs Python 3.8 or newer (python.org). The path used is in python.txt.
To turn the automatic start off, put this in enhanced.ini next to version.dll:
  [server]
  autostart=0
"""

KEY = os.path.join(os.environ.get('LOCALAPPDATA', ''), 'RLOnline-release', 'release_key.bin')
SIGN = os.path.join(HERE, 'release_sign.exe')


def rlpk(entries):
    """entries: (name with '\\' separators, flags, bytes); flags 1 = program file (replaced), 0 = starting data"""
    body = b''.join(struct.pack('<H', len(n.encode('ascii'))) + n.encode('ascii') + struct.pack('<BI', fl, len(d)) + d
                    for n, fl, d in entries)
    pid = hashlib.sha256(body).hexdigest()[:32].encode('ascii')
    return b'RLPK' + pid + struct.pack('<I', len(entries)) + body


def server_entries():
    # client_secret.txt is not shipped: version.dll writes it from its own copy (client_secret.h)
    out = [(n, 1, open(os.path.join(SERVER, n), 'rb').read()) for n in PROGRAM]
    out += [(n, 0, open(os.path.join(SERVER, n), 'rb').read()) for n in START_DATA]
    out.append(('core.txt', 1, b'relay\r\n'))       # logger.py: run relay.py (an old rdv.py left there is ignored)
    out.append(('README.txt', 1, README.replace('\n', '\r\n').encode('ascii')))
    return out


def pack_entries(folder):
    man = json.load(open(os.path.join(folder, 'pack_manifest.json'), encoding='utf-8'))
    if man.get('format') != 1: sys.exit('pack_manifest.json: format 1 expected')
    return [('pack\\' + n, 1, open(os.path.join(folder, n), 'rb').read()) for n in ('pack_manifest.tsv', 'pack_patches.bin')]


def main():
    a = sys.argv[1:]
    if len(a) < 2 or a[0] not in ('server', 'pack') or not re.match(r'^\d+\.\d+\.\d+$', a[1]) or (a[0] == 'pack' and len(a) < 3):
        sys.exit(__doc__)
    kind, ver = a[0], a[1]
    if kind == 'server':
        comp, data, out = 'lumline-server', rlpk(server_entries()), a[2] if len(a) > 2 else None
    else:
        comp, data, out = 'legendary-upgrade', rlpk(pack_entries(a[2])), a[3] if len(a) > 3 else None
    out = out or os.path.join(SRC, 'release', f'{comp}-{ver}')
    os.makedirs(out, exist_ok=True)
    pak = os.path.join(out, comp + '.pak')
    open(pak, 'wb').write(data)
    meta = json.dumps({'component': comp, 'version': ver, 'file': comp + '.pak', 'size': len(data),
                       'sha256': hashlib.sha256(data).hexdigest()}, indent=1).encode() + b'\n'
    jp = os.path.join(out, comp + '.json'); open(jp, 'wb').write(meta)
    if not os.path.exists(SIGN): sys.exit('tools/release_sign.exe missing: run tools/build_release_sign.bat')
    if not os.path.exists(KEY): sys.exit(f'release key not found ({KEY})')
    r = subprocess.run([SIGN, 'sign', KEY, jp, os.path.join(out, comp + '.sig')], capture_output=True, text=True)
    if r.returncode: sys.exit('signing failed: ' + r.stdout + r.stderr)
    print(f'{comp} {ver}: {len(data)} bytes -> {out}')


if __name__ == '__main__':
    main()
