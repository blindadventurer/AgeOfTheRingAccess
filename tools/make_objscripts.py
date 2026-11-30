"""Data for the live objective tracer (src\\objtrace.cpp): which map scripts complete each objective,
the conditions of those scripts and of the scripts that set the flags, timers and counters they wait
for, each condition in words. The mod asks the game which of them are false right now.

Usage: python -I make_objscripts.py <aotr folder> <out file>

Out (UTF-8):
  [map folder]
  O <objective tag> = <script>|<script>          scripts that run MARK_MISSION_OBJECTIVE_COMPLETED
  S <script>                                     a script whose conditions follow
  C <clause> <index> <not> <kind> <name>|<cmp>|<value>|<words>
       kind: flag, timer, counter, seconds (COUNTER_SECONDS), skip (CONDITION_TRUE), area (a unit, team or
       player in a trigger area: name is the area), text
       An "area" is a walk the player can make: the subject is the player's own (units, a team or a hero
       of the player's side) and it asks for units in the area, not for none or fewer than N. The
       enemy's, a bystander's or a "none" count ("Barrow - Effect 01 - Off": Player_2 has fewer than 1
       there) stays "text", so the tracer never sends a hero there (audit 2026-11-27: 250 such
       conditions of the map scripts read as walks before).
  W <kind> <NAME> = <script>|<script>            scripts that turn the flag, timer or counter on, or (kind
                                                 script) that enable or call the script NAME
  A <AREA> = <x> <y>                             a point inside each area an "area" condition names
  G <AREA> = <script>|<script>                   scripts that lift a shut way (HUMAN_IMPASSABLE_AREA off):
                                                 the tracer asks them whether the way can open now
Clause and index follow the file order, which is the order of the runtime lists (OrCondition +4 next,
Condition +0x3C next; the mod checks the counts).
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mapfile  # noqa: E402
import triggers  # noqa: E402
from make_guides import spoken  # noqa: E402
from spoilers import clean_words, unspoil  # noqa: E402
from objective_places import inside  # noqa: E402

AREA_CONDS = {'NAMED_INSIDE_AREA', 'NAMED_ENTERED_AREA', 'TEAM_INSIDE_AREA_PARTIALLY', 'TEAM_INSIDE_AREA_ENTIRELY',
              'TEAM_ENTERED_AREA_PARTIALLY', 'TEAM_ENTERED_AREA_ENTIRELY', 'SKIRMISH_PLAYER_HAS_UNITS_IN_AREA',
              'PLAYER_HAS_UNIT_TYPE_IN_TRIGGER_AREA', 'PLAYER_HAS_COMPARISON_UNIT_TYPE_IN_TRIGGER_AREA',
              'PLAYER_HAS_COMPARISON_UNIT_KIND_IN_TRIGGER_AREA'}
POLYS = {}  # the current map's areas, set in main()


def area_point(pts):
    """A point inside the polygon: its centroid, else the inside grid point nearest to it."""
    cx = sum(p[0] for p in pts) / len(pts)
    cy = sum(p[1] for p in pts) / len(pts)
    if inside(cx, cy, pts):
        return cx, cy
    xs, ys = [p[0] for p in pts], [p[1] for p in pts]
    best = None
    for gx in range(int(min(xs)), int(max(xs)) + 1, 10):
        for gy in range(int(min(ys)), int(max(ys)) + 1, 10):
            if inside(gx, gy, pts):
                d = (gx - cx) ** 2 + (gy - cy) ** 2
                if best is None or d < best[0]:
                    best = (d, gx, gy)
    return (best[1], best[2]) if best else (cx, cy)
from missions_audit import read_str  # noqa: E402

CMP = {0: 'меньше', 1: 'не больше', 2: 'ровно', 3: 'не меньше', 4: 'больше', 5: 'не'}


ME = ['Player_1']  # the player's side of the current map (triggers.Mission.me), set in main()


def who(p):
    p = triggers.bare(p)
    # The War of the Ring missions script Player_2 as the player (triggers.Mission.human).
    if p in (ME[0], '<Local Player>', '<This Player>', "<Local Player's Allies incl Self>"):
        return 'вы'
    if p.lower().startswith(('plyrcreeps', 'plyrevil', 'plyrmordor', 'plyrisengard', 'plyrgoblin')) or \
            (triggers.ENEMY.match(p) and not p.startswith(ME[0])):
        return 'враги'
    if p.lower().startswith('plyrcivilian'):
        return 'мирные'
    return p


def walkable(m, name, args):
    """True when an area condition asks the player's own units (a hero, team or side of the player) to
    be there: a walk the player can make. False for the enemy's or a bystander's units and for a count
    that wants none or fewer ("Barrow - Effect 01 - Off": Player_2 has fewer than 1 in the barrow)."""
    # A pick-up there, whoever the scripts test it on: "PlyrCivilian has fewer than 1 AthelasCrate in Area -
    # Forest - Athelas 01" is the athelas taken, a walk there (triggers.Mission.pickup).
    if m.pickup(args):
        return True
    st = strs(args)
    subj = st[0] if st else ''
    cmp = next((a[1] for a in args if a[0] == 6), None)
    num = next((a[1] for a in args if a[0] == 0), None)
    if cmp is not None and (cmp in (0, 1) or (cmp == 2 and not num)):
        return False
    if name.startswith('NAMED'):
        # A pick-up carried there counts too (Dark Eye's palantir shards to the ring's return area).
        return m.side_of(subj) == 'player'
    if name.startswith('TEAM'):
        if subj.startswith('<This Team'):
            return True
        team = subj if '/' in subj else m.team_owner.get(subj, subj)
        return team.startswith(m.me)
    return who(subj) == 'вы'


def strs(args):
    return [a[3] for a in args if a[3]]


def ints(args):
    return [a[1] for a in args if a[0] in (0, 6, 8) or (a[0] not in (1,) and not a[3])]


def words(name, args):
    s = strs(args)
    cmp = next((a[1] for a in args if a[0] == 6), None)
    num = next((a[1] for a in args if a[0] == 0), None)
    real = next((a[2] for a in args if a[0] == 1), None)
    c = CMP.get(cmp, '')
    g = lambda i: triggers.bare(s[i]) if len(s) > i else '?'  # noqa: E731
    if name == 'NAMED_DESTROYED':
        return f'уничтожить: {g(0)}'
    if name == 'NAMED_NOT_DESTROYED':
        return f'{g(0)} должен уцелеть'
    if name in ('NAMED_INSIDE_AREA', 'NAMED_ENTERED_AREA'):
        return f'{g(0)} в зоне {g(1)}'
    if name == 'NAMED_OUTSIDE_AREA':
        return f'{g(0)} вне зоны {g(1)}'
    if name in ('NAMED_EXITED_AREA',):
        return f'{g(0)} выйти из зоны {g(1)}'
    if name == 'SKIRMISH_PLAYER_HAS_UNITS_IN_AREA':
        return f'войска ({who(g(0))}) в зоне {g(1)}'
    if name == 'SKIRMISH_PLAYER_IS_OUTSIDE_AREA':
        return f'войска ({who(g(0))}) вне зоны {g(1)}'
    if name.startswith('PLAYER_HAS_COMPARISON_UNIT_TYPE_IN_TRIGGER_AREA') or name == 'PLAYER_HAS_UNIT_TYPE_IN_TRIGGER_AREA':
        return f'в зоне {g(2)}: {g(1)} ({who(g(0))}) {c} {num}'
    if name == 'PLAYER_HAS_COMPARISON_UNIT_KIND_IN_TRIGGER_AREA':
        return f'в зоне {g(-1) if s else "?"}: войска ({who(g(0))}) {c} {num}'
    if name == 'PLAYER_HAS_OBJECT_COMPARISON':
        return f'{g(1)} ({who(g(0))}) {c} {num}'
    if name in ('TEAM_DESTROYED',):
        return f'разбить отряд: {g(0)}'
    if name == 'TEAM_HAS_UNITS':
        return f'отряд {g(0)} на поле'
    if name in ('TEAM_INSIDE_AREA_PARTIALLY', 'TEAM_INSIDE_AREA_ENTIRELY'):
        return f'отряд {g(0)} в зоне {g(1)}'
    if name in ('TEAM_OUTSIDE_AREA_ENTIRELY',):
        return f'отряд {g(0)} вне зоны {g(1)}'
    if name == 'UNIT_HEALTH':
        return f'здоровье {g(0)} {c} {num}%'
    if name == 'DISTANCE_BETWEEN_OBJ':
        return f'{g(0)} и {g(1)}: расстояние {c} {round((real or 0) / 10)} м'
    if name == 'DISTANCE_BETWEEN_TEAM':
        return f'отряды {g(0)} и {g(1)}: расстояние {c} {round((real or 0) / 10)} м'
    if name == 'NAMED_OWNED_BY_PLAYER':
        return f'{g(0)} у игрока {who(g(1))}'
    if name == 'HAS_FINISHED_AUDIO':
        return 'дождаться конца реплики'
    if name == 'PLAYER_ACQUIRED_SCIENCE':
        return f'{who(g(0))}: получить {g(1)}'
    if name == 'PLAYER_TRIGGERED_SPECIAL_POWER':
        return f'{who(g(0))}: применить {g(1)}'
    if name in ('NAMED_ATTACKED_BY_PLAYER', 'TEAM_ATTACKED_BY_PLAYER'):
        return f'{g(0)} атакован ({who(g(1))})'
    if name in ('NAMED_DISCOVERED', 'TEAM_DISCOVERED'):
        return f'{g(0)} замечен ({who(g(1))})'
    if name == 'TYPE_SIGHTED':
        return f'{g(0)} видит {g(1)}'
    if name == 'UNIT_HAS_OBJECT_STATUS':
        return f'{g(0)}: состояние {g(1)}'
    if name == 'PLAYER_HAS_NUM_UNITS_WITH_UPGRADE':
        return f'{who(g(0))}: {num} с улучшением {g(1)}'
    if name == 'BUILDING_ENTERED_BY_PLAYER':
        return f'войти в {g(1) if len(s) > 1 else g(0)}'
    return name + (': ' + ', '.join(triggers.bare(x) for x in s) if s else '')


# Conditions that say nothing the player can do now, only what the scripts wait for behind the scenes
# (timers, flags, counters, a team showing up, a unit seen): spoken by "Игра ждёт" as raw script names
# ("TIMER_EXPIRED: Erebor - Wave - Move Attackers 1"), they told what was coming. No words for them: the
# tracer still follows their setters to the player's own act (no-spoiler rule, 2026-11-30).
QUIET = {'TIMER_EXPIRED', 'FLAG', 'COUNTER', 'COUNTER_SECONDS', 'TEAM_HAS_UNITS', 'TYPE_SIGHTED',
         'UNIT_HAS_OBJECT_STATUS', 'NAMED_DISCOVERED', 'TEAM_DISCOVERED', 'NAMED_ATTACKED_BY_PLAYER',
         'TEAM_ATTACKED_BY_PLAYER', 'CONDITION_TRUE', 'TEAM_INSIDE_AREA_PARTIALLY', 'TEAM_INSIDE_AREA_ENTIRELY',
         'TEAM_OUTSIDE_AREA_ENTIRELY', 'DISTANCE_BETWEEN_TEAM'}


def say_now(name, args, w):
    """The words "Игра ждёт" may speak for a condition: what the player does now, with no script names,
    names of those not met yet, coming events or enemy counts; "" for a condition with nothing to do."""
    if w.startswith('дойти до места'):  # a walk of the player's own units (kind area or enter), whatever its condition
        return clean_words(w, '', 'место')
    if name in QUIET or w.startswith(name):  # the raw fallback of words(): a condition with no wording
        return ''
    if '(враги)' in w or '(мирные)' in w:  # a count of the enemy's or bystanders' units in an area
        return ''
    if w.startswith('в зоне '):  # a count of templates in an area ("в зоне Area - Reveal Whole Map: Enemy - Forces
        return ''                # List (вы) не меньше 3"): no walk, the area and the list are script names
    if name in ('PLAYER_HAS_OBJECT_COMPARISON', 'NAMED_OWNED_BY_PLAYER', 'PLAYER_HAS_NUM_UNITS_WITH_UPGRADE'):
        return ''  # "EvilMenCorsairShip (вы) не меньше 3", "Beacon Flag у игрока вы": template and unit names; the
        #            objective's own text says what to build or take
    # "разбить отряд: BeachTowerDefense" -> "Beach Tower Defense"
    w = re.sub(r'(?<=[a-z])(?=[A-Z])|(?<=\d)(?=[A-Z])', ' ', w).replace('_', ' ')
    if name == 'UNIT_HEALTH':
        cmp = next((a[1] for a in args if a[0] == 6), None)
        s = strs(args)
        target = unspoil(triggers.bare(s[0])) if s else ''
        return (f'ранить: {target}' if target else 'ранить цель') if cmp in (0, 1) else ''
    if name == 'PLAYER_TRIGGERED_SPECIAL_POWER':
        return 'применить способность' if w.startswith('вы:') else ''
    if name == 'PLAYER_ACQUIRED_SCIENCE':
        return ''
    if name == 'DISTANCE_BETWEEN_OBJ':  # "Aragorn и Sauron: расстояние не больше 10 м"
        s = strs(args)
        a, b = (unspoil(triggers.bare(x)) for x in (s + ['', ''])[:2])
        return w if a and b and a == triggers.bare(s[0]) and b == triggers.bare(s[1]) else \
            (f'{a or b}: подойти к цели' if (a or b) else '')
    if w.startswith('дойти до места') or re.match(r'^[^:«]{1,40}:', w):
        return clean_words(w, '', 'место')
    out = unspoil(w)
    return out if re.search('[А-Яа-яЁё]', out) and not re.match(r'^\s*(в зоне|и |вне зоны|должен)', out) else ''


def kind_of(name, args, m=None):
    s = strs(args)
    first = triggers.bare(s[0]) if s else ''
    if name == 'CONDITION_TRUE':
        return 'skip', '', '', ''
    if name == 'FLAG':
        want = next((a[1] for a in args if a[0] == 8), 1)
        return 'flag', first, '', str(want)
    if name in ('TIMER_EXPIRED',):
        return 'timer', first, '', ''
    if name == 'COUNTER':
        cmp = next((a[1] for a in args if a[0] == 6), 2)
        num = next((a[1] for a in args if a[0] == 0), 0)
        return 'counter', first, str(cmp), str(num)
    if name in AREA_CONDS and (m is None or walkable(m, name, args)):
        area = next((x for x in s if x in POLYS), '')
        if area:
            # "enter": true only on the frame the unit crosses into the area (NAMED_/TEAM_ENTERED_AREA); a unit
            # already standing there must step out and in again. Lighting the Beacons, 2026-11-27 19:05-19:10:
            # Pippin stood in Bergil's third hideout and "Bergil - Found 03" never fired; out and back in, it did.
            return ('enter' if 'ENTERED' in name else 'area'), area, '', ''
    if name == 'COUNTER_SECONDS':
        cmp = next((a[1] for a in args if a[0] == 6), 2)
        real = next((a[2] for a in args if a[0] == 1), 0.0)
        return 'seconds', first, str(cmp), f'{real:g}'
    return 'text', '', '', ''


def clean(t):
    return t.replace('|', '/').replace('\n', ' ')


def main():
    aotr, out_path = sys.argv[1], sys.argv[2]
    lotr = read_str(os.path.join(aotr, 'data', 'lotr.str'))
    out = open(out_path, 'w', encoding='utf-8', newline='\n')
    out.write('; generated by tools\\make_objscripts.py: objective scripts, their conditions in words, setters\n')
    total = {'maps': 0, 'objectives': 0, 'with scripts': 0, 'scripts': 0}
    for folder in triggers.campaign_maps(aotr):
        try:
            m = triggers.Mission(aotr, folder, lotr)
        except Exception as e:  # noqa: BLE001
            print(folder, 'unreadable', e)
            continue
        total['maps'] += 1
        POLYS.clear()
        POLYS.update(m.polys)
        ME[0] = m.me
        by_name = {s['name']: s for s in m.scripts}
        # Scripts that lift a shut way (make_gates.py's openers): the mod asks them, through the tracer,
        # whether a way can open now. Lighting the Beacons' Sixth Level Gate opens for Pippin at Beregond
        # only once Rath Dinen and the armour are done (2026-11-27): a walk there before is wasted.
        openers = {}
        for s in m.scripts:
            if triggers.SKIP.search(s['name'] + ' ' + s['group']):
                continue
            for a in s['actions']:
                area = next((x[3] for x in a[2] if x[3]), '')
                if a[0] == 'HUMAN_IMPASSABLE_AREA' and area in m.polys and \
                        any(x[0] == 8 for x in a[2]) and all(not x[1] for x in a[2] if x[0] == 8):
                    if s['name'] not in openers.setdefault(area, []):
                        openers[area].append(s['name'])
        setters = {}
        for s in m.scripts:
            if triggers.SKIP.search(s['name']):
                continue
            for a in s['actions']:
                for k, n in triggers.sets(a):
                    setters.setdefault((k, n.upper()), []).append(s['name'])
        out.write(f'\n[{folder}]\n')
        need = []
        for i, tag in enumerate(m.tags):
            done = [s['name'] for s in m.done.get(i, [])]
            total['objectives'] += 1
            if done:
                total['with scripts'] += 1
                out.write(f'O {tag} = {"|".join(clean(d) for d in done)}\n')
                need += done
        for lst in openers.values():
            need += lst
        # The closure: completing scripts and the setters of what they wait for, 4 steps deep.
        seen, frontier, want = set(), list(need), set()
        # 14 steps deep (4 and 8 cut the Beacons' chains short); a script that something enables or calls
        # is followed to those as well: the tracer asks them when the script is still off.
        for depth in range(15):
            nxt = []
            for name in frontier:
                if name in seen or name not in by_name:
                    continue
                seen.add(name)
                bare = triggers.bare(name).upper()
                if setters.get(('script', bare)):
                    want.add(('script', bare))
                    if depth < 14:
                        nxt += setters[('script', bare)][:10]
                for c in by_name[name]['conditions']:
                    k, n, _, _ = kind_of(c[0], c[2], m)
                    if k in ('flag', 'timer', 'counter', 'seconds') and n:
                        kk = 'counter' if k == 'seconds' else k
                        want.add((kk, n.upper()))
                        if depth < 14:
                            nxt += setters.get((kk, n.upper()), [])[:10]
            frontier = nxt
        areas = set()
        for name in sorted(seen):
            s = by_name[name]
            # "| once": active from the start and one-shot, so off means it has fired (objtrace stops there)
            out.write(f'S {clean(name)}' + (' | once' if s.get('active') and s.get('once') else '') + '\n')
            total['scripts'] += 1
            idx = {}
            for c, neg, cl in zip(s['conditions'], s['not'], s['clause']):
                j = idx.get(cl, 0)
                idx[cl] = j + 1
                k, n, cmp, val = kind_of(c[0], c[2], m)
                w = words(c[0], c[2])
                if k in ('area', 'enter'):
                    areas.add(n)
                    st = [a[3] for a in c[2] if a[3]]
                    unit = triggers.bare(st[0]) if st and st[0] != n else ''
                    w_ = who(unit) if unit else ''
                    w = 'дойти до места «' + spoken(n) + '»' + (f' ({"войска" if w_ == "вы" else w_})' if w_ else '')
                w = say_now(c[0], c[2], w)
                out.write(f'C {cl} {j} {int(neg)} {k} {clean(n)}|{cmp}|{val}|{clean(w)}\n')
        for k, n in sorted(want):
            lst = [x for x in setters.get((k, n), []) if x in seen]
            if lst:
                out.write(f'W {k} {n} = {"|".join(clean(x) for x in lst)}\n')
        for a in sorted(areas):
            x, y = area_point(m.polys[a])
            # The third number: how far the area reaches from that point (its farthest corner), so the mod can
            # pick a point just outside it to step out to (an "enter" condition).
            reach = max(((p[0] - x) ** 2 + (p[1] - y) ** 2) ** 0.5 for p in m.polys[a])
            out.write(f'A {clean(a).upper()} = {x:.0f} {y:.0f} {reach:.0f}\n')
        for a in sorted(openers):
            lst = [x for x in openers[a] if x in seen]
            if lst:
                total['openers'] = total.get('openers', 0) + 1
                out.write(f'G {clean(a).upper()} = {"|".join(clean(x) for x in lst)}\n')
    out.close()
    print(total)


if __name__ == '__main__':
    main()
