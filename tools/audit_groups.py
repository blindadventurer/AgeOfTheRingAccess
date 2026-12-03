"""The new marks of research/assist-audit.txt (deadend, gatefirst, dropped, moved) by group of missions: the
missions played in the campaign so far (Last Alliance to Paths of the Dead), Pelargir, Minas Tirith Outer,
Cirith Ungol, Minas Tirith Inner, other. Usage: python -I tools/audit_groups.py [report]"""
import os
import re
import sys

PLAYED = ['LAST ALLIANCE', 'LONG EXPECTED PARTY', 'SHADOW OF THE PAST', 'WEATHERTOP', 'ORTHANC', 'COUNCIL OF ELROND',
          'REDHORN', 'MORIA', 'KHAZAD', 'LOTHLORIEN', 'AMON HEN', 'FORDS OF ISEN', 'TAMING OF SMEAGOL', 'EAVES OF FANGORN',
          'DURINS TOWER', 'ITHILIEN', 'WESTFOLD', 'GREY COMPANY', 'OSGILIATH', 'HELMS DEEP', 'ISENGARD', 'LORD OF THE RINGS',
          'LIGHTING THE BEACONS', 'PATHS OF THE DEAD']  # linearcampaignexpansion1.ini order, before Pelargir (25)
NEXT = {'map good pelargir': 'pelargir', 'map good minas outer': 'minas outer', 'map good cirith ungol': 'cirith ungol',
        'map good minas inner': 'minas inner'}


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    report = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, 'research', 'assist-audit.txt')
    played = {'map good ' + p.lower() for p in PLAYED}
    cur, count = None, {}
    for line in open(report, encoding='utf-8'):
        m = re.match(r'=== (.*?): ', line)
        if m:
            cur = m.group(1)
            continue
        marks = line[:27].split()
        hit = [k for k in ('deadend', 'gatefirst', 'dropped', 'moved') if k in marks]
        if not cur or not hit:
            continue
        g = 'played' if cur in played else NEXT.get(cur, 'other')
        for k in hit:
            count[(g, k)] = count.get((g, k), 0) + 1
        print(f'{g:12s} {cur}: {line.strip()[:300]}')
    print('\n' + ', '.join(f'{g} {k} {n}' for (g, k), n in sorted(count.items())))


if __name__ == '__main__':
    main()
