"""Compare the mod's keys between two copies of src/ (goal 4 of ЦЕЛИ.txt, 2026-12-03).

Usage: python -I audit_keys.py <old src folder> <new src folder> <report.txt>

Every virtual-key code (VK_..., '0'-'9', 'A'-'Z' in a key read, 0x.. in a key read) named in a key read
(GetAsyncKeyState, Pressed, Edge, Held, KeyDown...) or in a VK_ constant, per file and function. Reports keys
gone or new per file, and any key on Insert, CapsLock or the numpad (the player's rule: never). Exit 1 when such
a forbidden key is read in the new copy.
"""
import os
import re
import sys

FORBIDDEN = re.compile(r'^VK_(?:INSERT|CAPITAL|NUMPAD\d|ADD|SUBTRACT|MULTIPLY|DIVIDE|DECIMAL|SEPARATOR|NUMLOCK)$')
READ = re.compile(r"\b(?:GetAsyncKeyState|ModKeyState|Pressed|Edge|Held|KeyDown|KeyPressed|Down|Tap)\(\s*('.'|0x[0-9A-Fa-f]+|VK_\w+)")
VK = re.compile(r'\bVK_[A-Z0-9_]+\b')
FUNC = re.compile(r'^(?:[\w:<>,*&\s]+?)\b(\w+)\s*\([^;]*\)\s*(?:const\s*)?\{\s*$')


def keys(folder):
    out = {}  # file -> {key: set(functions)}
    for fn in sorted(os.listdir(folder)):
        if not fn.endswith(('.cpp', '.h')):
            continue
        func = ''
        for line in open(os.path.join(folder, fn), encoding='utf-8', errors='replace'):
            m = FUNC.match(line)
            if m:
                func = m.group(1)
            code = line.split('//')[0]
            found = set(VK.findall(code)) | {k for k in READ.findall(code)}
            for k in found:
                out.setdefault(fn, {}).setdefault(k, set()).add(func)
    return out


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    old, new = keys(sys.argv[1]), keys(sys.argv[2])
    lines, bad = [], []
    for fn in sorted(set(old) | set(new)):
        o, n = old.get(fn, {}), new.get(fn, {})
        gone = sorted(set(o) - set(n))
        added = sorted(set(n) - set(o))
        if gone or added or fn not in old or fn not in new:
            lines.append(f'{fn}: gone {gone or "-"}; new {added or "-"}' + ('' if fn in old else ' (new file)') + ('' if fn in new else ' (file gone)'))
            for k in gone:
                lines.append(f'  gone {k} (was in {", ".join(sorted(o[k]))})')
            for k in added:
                lines.append(f'  new {k} (in {", ".join(sorted(n[k]))})')
        for k, fs in n.items():
            if FORBIDDEN.match(k):
                bad.append(f'{fn}: {k} in {", ".join(sorted(fs))}')
    head = [f'Keys of {sys.argv[1]} vs {sys.argv[2]}', f'forbidden keys read now (Insert, CapsLock, numpad): {len(bad)}'] + ['  ' + b for b in bad] + ['']
    open(sys.argv[3], 'w', encoding='utf-8').write('\n'.join(head + lines) + '\n')
    print('\n'.join(head[:2]), f'; files with changes: {sum(1 for l in lines if not l.startswith("  "))}')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
