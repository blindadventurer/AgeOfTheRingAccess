"""Dry run of the live tracer (src/objtrace.cpp) on every campaign objective, at the mission's start.

Usage: python -I audit_trace.py <objscripts.txt> <report.txt>

At the start every flag, timer, counter and area condition is false and "skip" (CONDITION_TRUE) true;
a script marked "| once" has not fired yet; a script with enablers and no "once" mark is taken as off,
so the walk goes on to its enablers, as the mod does. The walk is the mod's: from each completing
script, the clause with the fewest conditions, the other conditions first, then an area becomes the
step only when nothing else of its clause found a place first. Per objective the first step is
compared with the first place of the guide (data\\guides.ini, then guides-auto.ini) the mod lists:
  same    within 10 m
  differ  both exist and lie apart: one of them is not the first thing to do (look at both)
  trace   only the tracer has a place (the guide has none)
  guide   only the guide has a place (fights, timers, buildings: the tracer names no area)
  none    neither
Read-only.
"""
import math
import os
import re
import sys

# AUDIT_DATA=<folder>: another copy of the data (goal 4 of 2026-12-03 compares with commit 2edfe0a).
DATA = os.environ.get('AUDIT_DATA') or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'data')


def load(path):
    maps, cur, script = {}, None, None
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if not line or line.startswith(';'):
            continue
        if line.startswith('['):
            cur = maps.setdefault(line[1:line.index(']')], {'obj': {}, 'scripts': {}, 'once': set(), 'setters': {}, 'areas': {}})
            continue
        if line.startswith('O '):
            tag, rest = line[2:].split(' = ', 1)
            cur['obj'][tag.upper()] = [s.upper() for s in rest.split('|')]
        elif line.startswith('S '):
            script = line[2:].upper()
            if script.endswith(' | ONCE'):
                script = script[:-7]
                cur['once'].add(script)
            cur['scripts'][script] = []
        elif line.startswith('C '):
            head = line[2:].split(' ', 4)
            fields = head[4].split('|')
            cur['scripts'][script].append({'clause': int(head[0]), 'neg': head[2] == '1', 'kind': head[3],
                                           'name': fields[0].upper(), 'words': fields[3] if len(fields) > 3 else ''})
        elif line.startswith('W '):
            key, rest = line[2:].split(' = ', 1)
            cur['setters'][key.upper()] = [s.upper() for s in rest.split('|')]
        elif line.startswith('A '):
            key, rest = line[2:].split(' = ', 1)
            x, y = rest.split()[:2]  # a third number is the area's reach (make_objscripts.py)
            cur['areas'][key.upper()] = (float(x), float(y))
    return maps


def first_guide_places():
    out = {}
    for fn in ('guides.ini', 'guides-auto.ini'):
        tag, hand = None, fn == 'guides.ini'
        for line in open(os.path.join(DATA, fn), encoding='utf-8-sig'):
            line = line.strip()
            if line.startswith('[') and line.endswith(']'):
                tag = line[1:-1].upper()
                if not hand and tag in out:
                    tag = None
                continue
            mm = re.match(r'(place|visit|step)\s*=\s*([^|]*)\|\s*(-?[\d.]+)\s+(-?[\d.]+)', line)
            if tag and mm and tag not in out:
                out[tag] = (mm.group(2).strip(), float(mm.group(3)), float(mm.group(4)))
    return out


class Walk:
    def __init__(self, m):
        self.m, self.visited, self.places = m, set(), []

    def explain(self, c, depth, actionable):
        if c['kind'] in ('flag', 'timer', 'counter', 'seconds'):
            key = ('COUNTER' if c['kind'] == 'seconds' else c['kind'].upper()) + ' ' + c['name']
            for s in self.m['setters'].get(key, []) if depth < 15 else []:
                before = len(self.places)
                self.script(s, depth + 1)
                if len(self.places) > before:
                    break
            return
        if c['kind'] in ('area', 'enter') and not c['neg'] and actionable and c['name'] in self.m['areas']:
            self.places.append((c['words'],) + self.m['areas'][c['name']])

    def script(self, name, depth):
        if name in self.visited or name not in self.m['scripts'] or len(self.places) >= 3:
            return
        self.visited.add(name)
        en = self.m['setters'].get('SCRIPT ' + name)
        if en and name not in self.m['once'] and depth < 14:
            for e in en:
                before = len(self.places)
                self.script(e, depth + 1)
                if len(self.places) > before:
                    return
        conds = self.m['scripts'][name]
        clauses = sorted({c['clause'] for c in conds})
        if not clauses:
            return
        unmet = lambda cl: [c for c in conds if c['clause'] == cl and c['kind'] != 'skip']  # noqa: E731
        best = min(clauses, key=lambda cl: len(unmet(cl)))
        before = len(self.places)
        for c in unmet(best):
            if not (c['kind'] in ('area', 'enter') and not c['neg']):
                self.explain(c, depth, True)
        others = len(self.places) > before
        for c in unmet(best):
            if c['kind'] in ('area', 'enter') and not c['neg']:
                self.explain(c, depth, not others)


def main():
    maps = load(sys.argv[1])
    guides = first_guide_places()
    out = open(sys.argv[2], 'w', encoding='utf-8')
    total = {}
    for folder, m in maps.items():
        lines = []
        for tag, done in m['obj'].items():
            w = Walk(m)
            for s in done:
                w.script(s, 0)
            t = w.places[0] if w.places else None
            g = guides.get(tag)
            if t and g:
                kind = 'same' if math.hypot(t[1] - g[1], t[2] - g[2]) <= 100 else 'differ'
            else:
                kind = 'trace' if t else 'guide' if g else 'none'
            total[kind] = total.get(kind, 0) + 1
            if kind != 'same':
                lines.append(f'  {kind:6s} {tag}: trace {t[0] + " (%.0f, %.0f)" % t[1:] if t else "-"} | guide '
                             f'{g[0] + " (%.0f, %.0f)" % g[1:] if g else "-"}')
        out.write(f'\n=== {folder}: {len(m["obj"])} objectives\n' + ''.join(ln + '\n' for ln in lines))
    out.write(f'\n{total}\n')
    out.close()
    print(total)


if __name__ == '__main__':
    main()
