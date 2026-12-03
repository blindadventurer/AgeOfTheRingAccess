"""Per objective, the marks of tools/audit_assist.py on two runs (goal 4 of ЦЕЛИ.txt, 2026-12-03).

Usage: python -I regress_marks.py <old assist report> <new assist report> <map part> [...]
For every objective of the maps named: the marks before and now and what the step question says, with a
verdict: "better" (a bad mark gone, none new), "WORSE" (a bad mark new), "mixed", "same marks" (words or
place may differ: both lines shown when the step text changed).
"""
import re
import sys

BAD = {'unreach', 'shut', 'twice', 'flag', 'deadend', 'gatefirst', 'dropped', 'raw', 'spoiler', 'noscript', 'nothing'}


def read(path):
    out, cur = {}, None
    for line in open(path, encoding='utf-8'):
        m = re.match(r'=== (map [^:]+):', line)
        if m:
            cur = m.group(1)
            continue
        m = re.match(r'  ((?:\w+ )+)\s*(SCRIPT:\w+): (.*)$', line.rstrip('\n'))
        if cur and m:
            out[(cur, m.group(2))] = (set(m.group(1).split()), m.group(3))
    return out


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    old, new = read(sys.argv[1]), read(sys.argv[2])
    parts = [p.lower() for p in sys.argv[3:]]
    counts = {}
    for key in sorted(set(old) | set(new)):
        if not any(p in key[0] for p in parts):
            continue
        om, ot = old.get(key, (set(), '(absent)'))
        nm, nt = new.get(key, (set(), '(absent)'))
        gone, came = (om & BAD) - nm, (nm & BAD) - om
        v = 'WORSE' if came and not gone else 'mixed' if came else 'better' if gone else 'same marks'
        counts[v] = counts.get(v, 0) + 1
        ot_s = re.sub(r'\s*\|.*$', '', ot)
        nt_s = re.sub(r'\s*\|.*$', '', nt)
        if v == 'same marks' and ot_s == nt_s:
            continue
        print(f'{v:10s} {key[0]} {key[1]}: before [{" ".join(sorted(om))}] now [{" ".join(sorted(nm))}]')
        if ot_s != nt_s:
            print(f'           before: {ot_s[:220]}')
            print(f'           now:    {nt_s[:220]}')
    print('totals:', counts)
    return 0


if __name__ == '__main__':
    sys.exit(main())
