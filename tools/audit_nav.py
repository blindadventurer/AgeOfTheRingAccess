"""Navigation audit of every campaign mission: can the guide's steps be walked to?

Usage: python -I audit_nav.py <aotr folder> <report.txt> [map filter]

Per map: the walk grid of passmap.Grid (cliffs, painted cells, blocking objects such as doors and
gates), flooded from the player's start with no script area shut (the most open the map gets).
Per objective of the map (data\\guides.ini first, then guides-auto.ini, as the mod loads them):
  unreach  a place no walk from the start reaches even with every scripted way open, and no
           "lead =" before it: behind a door, inside a building, on another level. The Great
           Hall of Lighting the Beacons was such a place (2026-11-27); the route walks into the wall.
  lead     the same, but a lead goes first (a door its script opens, a scene that walks in).
  none     the objective has no place, no object and no hand guide: "цели" can only name it.
  heroes   the place waits for several heroes at once (the route says so).
Places within 5 m of a free cell count as reachable (a statue's footprint answers no by itself).
Read-only.
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_gates as MG  # noqa: E402
import mapfile  # noqa: E402
import passmap  # noqa: E402
import triggers as T  # noqa: E402
from missions_audit import read_str  # noqa: E402

# AUDIT_DATA=<folder>: another copy of the data (goal 4 of 2026-12-03 compares with commit 2edfe0a).
DATA = os.environ.get('AUDIT_DATA') or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'data')


def read_guides():
    """tag -> {'places': [(kind, words, x, y, scripts)], 'objects': n, 'hand': bool}. Hand guides win."""
    out = {}
    for fn, hand in (('guides.ini', True), ('guides-auto.ini', False), ('stealth.ini', True)):
        path = os.path.join(DATA, fn)
        if not os.path.exists(path):
            continue
        tag, skip = None, False
        for line in open(path, encoding='utf-8-sig'):
            line = line.strip()
            if not line or line.startswith(';'):
                continue
            if line.startswith('[') and line.endswith(']'):
                tag = line[1:-1].strip().upper()
                skip = not hand and tag in out and out[tag]['hand']
                if not skip:
                    out.setdefault(tag, {'places': [], 'objects': 0, 'hand': hand, 'path': False})
                continue
            if not tag or skip:
                continue
            mm = re.match(r'(place|visit|step|lead)\s*=\s*([^|]*)\|\s*(-?[\d.]+)\s+(-?[\d.]+)\s*(?:\|(.*))?$', line)
            if mm:
                out[tag]['places'].append((mm.group(1), mm.group(2).strip(), float(mm.group(3)), float(mm.group(4)),
                                           (mm.group(5) or '').strip()))
            elif re.match(r'(object|attack|hide)\s*=', line):
                out[tag]['objects'] += 1
            elif re.match(r'path\s*=', line):
                out[tag]['path'] = True
    return out


def main():
    aotr, report = sys.argv[1], sys.argv[2]
    flt = sys.argv[3].lower() if len(sys.argv) > 3 else ''
    MG.AOTR[0] = aotr
    lotr = read_str(os.path.join(aotr, 'data', 'lotr.str'))
    names = MG.G.Names(aotr, lotr)
    guides = read_guides()
    rep = open(report, 'w', encoding='utf-8')
    total = {'maps': 0, 'objectives': 0, 'places': 0, 'unreach': 0, 'lead': 0, 'none': 0, 'heroes': 0}
    for folder in T.campaign_maps(aotr):
        if flt and flt not in folder.lower():
            continue
        mpath = os.path.join(aotr, 'maps', folder, folder + '.map')
        try:
            mp = MG.Map(aotr, folder, lotr, names)
            raw, pos, nm = mp.raw
            grid = passmap.Grid(mpath, aotr, raw, pos, nm)
        except Exception as e:  # noqa: BLE001
            rep.write(f'\n=== {folder}: unreadable ({e})\n')
            continue
        m = mp.m
        first = next((guides[t.upper()]['places'] for t in m.tags if guides.get(t.upper(), {}).get('places')), [])
        mp.first_places = [(p[2], p[3]) for p in first if p[0] != 'lead']
        mp.first_place = mp.first_places[0] if mp.first_places else None
        sp = MG.start_points(mp)
        start = [c for c in (grid.free_near(*p) for p in sp) if c >= 0]
        seen = grid.flood(start) if start else bytearray(grid.w * grid.h)
        if sum(seen) < grid.w * grid.h // 50 and mp.first_places:
            start += [c for c in (grid.free_near(*p) for p in mp.first_places) if c >= 0]
            seen = grid.flood(start)
        total['maps'] += 1
        lines = []
        for t in m.tags:
            g = guides.get(t.upper())
            total['objectives'] += 1
            text = m.text(t) if hasattr(m, 'text') else t
            if not g or (not g['places'] and not g['objects'] and not g['path']):
                total['none'] += 1
                lines.append(f'  none     {t}: {text}')
                continue
            lead_before = False
            for kind, words, x, y, scripts in g['places']:
                if kind == 'lead':
                    lead_before = True
                    continue
                total['places'] += 1
                c = grid.free_near(x, y, None, 6)
                ok = c >= 0 and seen[c]
                if ' вместе)' in words:
                    total['heroes'] += 1
                if not ok:
                    key = 'lead' if lead_before else 'unreach'
                    total[key] += 1
                    lines.append(f'  {key:8s} {t}: {words} ({x:.0f}, {y:.0f}) | {scripts}')
                lead_before = False
        rep.write(f'\n=== {folder}: {len(m.tags)} objectives, {sum(seen)} cells reached from {len(start)} start cells\n')
        for ln in lines:
            rep.write(ln + '\n')
        rep.flush()
        print(folder, flush=True)
    rep.write(f'\n{total}\n')
    rep.close()
    print(total)


if __name__ == '__main__':
    main()
