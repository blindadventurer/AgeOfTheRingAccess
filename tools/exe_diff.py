"""What a game update changed in game.dat, and whether it touches an address the mod uses.

Usage: python -I exe_diff.py <old game.dat> <new game.dat>   (needs pefile; copies: research\\game)

Prints every changed run of bytes in the sections both files share, the sections added, then "NEAR" for each
code address in src\\ (0x401000-0xBCFFFF) with a change between 0x10 before it and 0x400 after it. No NEAR
line but known ones: hooks, called functions and version gate stand as before.
"""
import glob
import os
import re
import sys

import pefile

BASE = 0x400000


def main():
    old, new = (open(p, 'rb').read() for p in sys.argv[1:3])
    po, pn = (pefile.PE(data=b, fast_load=True) for b in (old, new))
    names = [[s.Name.strip(b'\0 ').decode('latin-1') for s in p.sections] for p in (po, pn)]
    print('timestamps', hex(po.FILE_HEADER.TimeDateStamp), hex(pn.FILE_HEADER.TimeDateStamp))
    print('sections added', [n for n in names[1] if n not in names[0]])
    runs = []
    for so, sn in zip(po.sections, pn.sections):
        if so.VirtualAddress != sn.VirtualAddress:
            print('section moved', so.Name, sn.Name)
            continue
        a, b = (p[s.PointerToRawData:s.PointerToRawData + s.SizeOfRawData] for p, s in ((old, so), (new, sn)))
        for i in range(min(len(a), len(b))):
            if a[i] == b[i]:
                continue
            v = BASE + so.VirtualAddress + i
            if runs and v - runs[-1][1] <= 8:
                runs[-1][1] = v
            else:
                runs.append([v, v])
    print(len(runs), 'changed runs:', ' '.join(hex(a) for a, _ in runs))
    root = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'src')
    used = {}
    for f in glob.glob(os.path.join(root, '**', '*.*'), recursive=True):
        for k, line in enumerate(open(f, encoding='utf-8', errors='replace'), 1):
            for m in re.findall(r'0x([0-9A-Fa-f]{6,8})\b', line):
                if 0x401000 <= int(m, 16) < 0xBD0000:
                    used.setdefault(int(m, 16), '%s:%d' % (os.path.basename(f), k))
    print(len(used), 'code addresses in src')
    for v, where in sorted(used.items()):
        hit = [hex(a) for a, b in runs if a < v + 0x400 and b >= v - 0x10]
        if hit:
            print('NEAR', hex(v), where, hit)


main()
