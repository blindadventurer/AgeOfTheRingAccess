"""Naval content of every War of the Ring battle map -> data/naval.txt.

For each aotr\\maps\\map wor <x> folder: the docks a side can capture (KindOf PORT: ShipWright and
the like, taken by their CaptureFlag), the capture flags, ships and boats placed on the map (KindOf
SHIP, BOAT), and buildable docks of the factions (template names with Dock / Shipyard / Harbour).
The mod (wotr.cpp) names a region's battle map by its MapName ("MAP WOR Anfalas") and says the
line when a region is read in detail and on attack choices.

    python tools/make_naval.py

Line format (UTF-8): <map folder name lower case>|<ports>|<flags>|<ships>|<words>
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(__file__))
import mapfile  # noqa: E402

GAME = r'F:\games\AgeoftheRing\aotr'
OUT = os.path.join(os.path.dirname(__file__), '..', 'data', 'naval.txt')


def kinds():
    """Template -> set of KindOf words, from every object INI (first definition wins)."""
    out = {}
    root = os.path.join(GAME, 'data', 'ini')
    for base, _, files in os.walk(root):
        for f in files:
            if not f.lower().endswith(('.ini', '.inc')):
                continue
            try:
                text = open(os.path.join(base, f), encoding='latin-1').read()
            except OSError:
                continue
            cur = None
            for line in text.splitlines():
                line = line.split(';')[0].split('//')[0]
                m = re.match(r'\s*(?:Object|ObjectReskin)\s+(\S+)', line)
                if m:
                    cur = m.group(1)
                    continue
                m = re.match(r'\s*KindOf\s*=(.*)', line)
                if cur and m and cur not in out:
                    out[cur] = set(m.group(1).split())
    return out


def main():
    k = kinds()
    lines = []
    maps = os.path.join(GAME, 'maps')
    for folder in sorted(os.listdir(maps)):
        if not folder.lower().startswith('map wor '):
            continue
        path = os.path.join(maps, folder, folder + '.map')
        if not os.path.exists(path):
            continue
        try:
            raw, pos, names = mapfile.load(path)
            objs = list(mapfile.objects(raw, pos, names))
        except Exception as e:  # a map the parser cannot read is skipped, said in the output
            print('skip', folder, e)
            continue
        ports = flags = ships = 0
        what = {}
        for tmpl, _props, _xyz in objs:
            kk = k.get(tmpl, set())
            low = tmpl.lower()
            if 'PORT' in kk:
                ports += 1
                what[tmpl] = what.get(tmpl, 0) + 1
            elif 'CAPTUREFLAG' in kk:
                flags += 1
            elif ('SHIP' in kk or 'BOAT' in kk) and 'fx' not in low and 'fishing' not in low:  # RainFX, ElvenFishingShip: scenery
                ships += 1
                what[tmpl] = what.get(tmpl, 0) + 1
            elif re.search(r'dock|shipyard|harbou?r', low) and 'STRUCTURE' in kk:
                ports += 1
                what[tmpl] = what.get(tmpl, 0) + 1
        if ports or ships:
            words = ', '.join(f'{n} {t}' if n > 1 else t for t, n in sorted(what.items()))
            lines.append(f'{folder.lower()}|{ports}|{flags}|{ships}|{words}')
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# make_naval.py: map|ports|capture flags|ships and boats|templates\n')
        f.write('\n'.join(lines) + '\n')
    print(len(lines), 'maps with docks or ships ->', os.path.normpath(OUT))


if __name__ == '__main__':
    main()
