"""Line diff of two audit reports (audit_nav.py or audit_assist.py), only the maps named, grouped per map
(goal 4 of ЦЕЛИ.txt, 2026-12-03: the played missions on commit 2edfe0a against now).

Usage: python -I regress_diff.py <old report> <new report> <map part> [<map part> ...]
Prints, per map, the lines only in the old report ("-") and only in the new one ("+"), matched by the
objective tag when both have it (so a changed line shows as a pair).
"""
import re
import sys


def sections(path):
    out, cur = {}, None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        m = re.match(r'=== (map [^:]+):', line)
        if m:
            cur = m.group(1)
            out[cur] = []
        elif cur and line.strip():
            out[cur].append(line.rstrip())
    return out


def tag(line):
    m = re.search(r'SCRIPT:\w+', line)
    return m.group(0) if m else line


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    old, new = sections(sys.argv[1]), sections(sys.argv[2])
    parts = [p.lower() for p in sys.argv[3:]]
    for mp in sorted(set(old) | set(new)):
        if not any(p in mp.lower() for p in parts):
            continue
        o, n = old.get(mp, []), new.get(mp, [])
        so, sn = set(o), set(n)
        gone = [l for l in o if l not in sn]
        came = [l for l in n if l not in so]
        print(f'=== {mp}: {len(gone)} lines only before, {len(came)} only now')
        by = {}
        for l in gone:
            by.setdefault(tag(l), [[], []])[0].append(l)
        for l in came:
            by.setdefault(tag(l), [[], []])[1].append(l)
        for t, (a, b) in by.items():
            for l in a:
                print('  - ' + l.strip())
            for l in b:
                print('  + ' + l.strip())
    return 0


if __name__ == '__main__':
    sys.exit(main())
