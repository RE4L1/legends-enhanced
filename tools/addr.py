"""Convert code addresses between the two Rayman Legends exes.

    python -I tools/addr.py aio 0x90ab80 0x4d3780     # AIO address -> Steam address
    python -I tools/addr.py steam 0x90b100            # Steam address -> AIO address

Uses addrmap.json (function starts paired by masked-byte hash and order; 94% of functions). An address inside a
mapped function keeps its offset. 'approx' means the function itself wasn't paired and the nearest paired function
before it was used, so check it. .data/.bss/.rdata globals (0xd30000 and up) are the same in both exes for data but
.rdata strings and vtables can shift: only code addresses are converted.
"""
import bisect, json, os, sys

M = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'addrmap.json')))
A2S = {int(a): s for a, s in M['map'].items()}
SIZES = {int(a): n for a, n in M['aio_sizes'].items()}
S2A = {s: a for a, s in A2S.items()}
BASE = 0x400000


def convert(va, src):
    table = A2S if src == 'aio' else S2A
    rva = va - BASE
    keys = sorted(table)
    i = bisect.bisect_right(keys, rva) - 1
    if i < 0:
        return None, 'outside code'
    start = keys[i]
    off = rva - start
    size = SIZES.get(start if src == 'aio' else S2A.get(start, start), None) if src == 'aio' else None
    approx = src == 'aio' and size is not None and off >= size
    return BASE + table[start] + off, ('approx' if approx else 'ok')


if __name__ == '__main__':
    src = sys.argv[1]
    for a in sys.argv[2:]:
        out, how = convert(int(a, 16), src)
        print(f'{src} {a} -> {"steam" if src == "aio" else "aio"} {hex(out) if out else "?"} ({how})')
