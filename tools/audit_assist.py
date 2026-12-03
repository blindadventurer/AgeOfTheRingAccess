"""Dry run of the mission assistant (F1, src/scanner.cpp "The mission assistant") on every objective of
every campaign mission, as tools/audit_trace.py repeats src/objtrace.cpp.

Usage: python -I tools/audit_assist.py <aotr folder> [report.txt] [map filter]
       (default report research/assist-audit.txt; read-only apart from the report)

For each objective, at the moment it appears (every script fresh, as audit_trace.py assumes), the step
question the assistant builds from the "сейчас" step (src/scanner.cpp AddCurrentSteps, simplified):
  1. the tracer's place (objscripts.txt, audit_trace.Walk) when a walk reaches it: a guide place within
     10 m of it keeps the guide's words; the tracer's own place only when the guide has none;
  2. else the earliest guide place (place, visit, step: guides.ini wins over guides-auto.ini) a walk
     reaches; 3. else the tracer's place; 4. else the nearest guide object placed on the map;
  5. else, with guide places all cut off: "Пока недоступно" (a question with no place, the opening
     first); 6. else no place: the objective's text, and the answers "что ждёт игра" (the tracer's words,
     the guide's say) and, since 2026-11-30, "Сражаться" (smart attack).
A walk reaches = passmap.Grid flooded from the player's start with every scripted way open (as
tools/audit_nav.py). Per objective, the marks:
  ok        a question with a place a walk reaches, words clean
  action    no place, but an action to answer with: the guide's say or the tracer's words
  fight     no place and no words: the objective's text asks for a fight, a hold or a hero's level, or has
            no text at all (the reason is printed); the assistant answers "Сражаться" (smart attack)
  unused    an objective with no text in the game's strings ("?", "Placeholder"): the game never shows it
  noscript  no place, no words, and no script of the map marks it complete (no MARK_MISSION_OBJECTIVE_COMPLETED
            for its tag): the data cannot tell where or what; the question names the objective's text
  auto      its completing script has no condition (CONDITION_TRUE): it counts once enabled (the intro's end)
  nothing   no place, no words, no reason found: the assistant has nothing to offer
  raw       a raw name in the question (script, area or template names: "AT, ...", "Trigger", "_")
  unreach   the step's place lies where no walk from the start goes (passmap; a door or a level the grid
            does not know is a frequent false alarm)
  spoiler   tools/audit_spoilers.py finds a spoiler in the question
  shut      the step's place is cut off at the start by a shut way (data/gates.txt "@" lines): the route
            says "сначала ..." when the way's opening is known
  twice     the same place as another objective's step: the assistant asks once (src/scanner.cpp MissionAdvise
            merges them since 2026-11-30)
  flag      a capture flag lies within 30 m of the step: the question offers the capture first
Since 2026-12-03 (goal 2 of ЦЕЛИ.txt: Pelargir's Objective04 was "ok" here while in the game the assistant led
nowhere) the step is chosen again from where the army stands when the objective appears, as src/scanner.cpp
AddCurrentSteps does with the game's path check: the places of the last main objective from its last step made
on water on (a step whose words say "лодк" or "корабл": the boat or ship carried the army there), else all its
steps; the start for the first. The walk knows water (passmap.Grid water=True: StandingWaterAreas and
RiverAreas); a step made on water is reached over the water the army's shore touches. The rules of the code are
read from the scanner.cpp given (AUDIT_SRC, default src/scanner.cpp): the boat rule exists only where
AddCurrentSteps has it. Three marks more:
  deadend   the step the assistant names cannot be reached from where the army stands, on foot or, for a step
            made on water, by boat
  gatefirst the step is a shut way's opening place ("сначала ...") though the objective's first place can be
            reached from where the army stands (on foot or by boat)
  dropped   the objective's first place was left out as "no path" (the game's walk check), though the army
            reaches it by boat or ship; the assistant named something else or nothing
  moved     no walk reaches the step, but a script of the map teleports the player's heroes where a walk does
            (story_moves; not counted as a fault, the script is named)
"""
import math
import os
import re
import sys
from collections import deque

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import audit_spoilers as AS  # noqa: E402
import audit_trace as AT  # noqa: E402
import make_gates as MG  # noqa: E402
import passmap  # noqa: E402
import triggers as T  # noqa: E402
from missions_audit import read_str  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# AUDIT_DATA=<folder> runs it on other copies of guides.ini, guides-auto.ini, stealth.ini, gates.txt and
# objscripts.txt (the "before" of a change).
DATA = os.environ.get('AUDIT_DATA') or os.path.join(ROOT, 'data')
# AUDIT_SRC=<scanner.cpp> takes the step rules from another version of the code (research/wt-259a116).
SRC = os.environ.get('AUDIT_SRC') or os.path.join(ROOT, 'src', 'scanner.cpp')
# A step made on water: the guide's words name the boat or the ship that carries the army there.
WATER_WORDS = re.compile(r'лодк|корабл', re.I)

# What a sighted player never reads: names of the map scripts' areas, waypoints and templates.
RAW = re.compile(r"\b(?:AT|Area|Trigger|Waypoint|Waypath|Cinematic|Cine|Objective|Objetive|Setup|Spawn|Counter|Flag|"
                 r"Timer|Impass\w*|Decal|Reveal|Check|Marker|Script|Player_\d|PlyrCreeps|PlyrCivilian)\b|"
                 r"[A-Za-z]+_[A-Za-z0-9]+|\b[a-z]+[A-Z][a-z]+[A-Z]\w*|\b[A-Z][a-z]+[A-Z][a-z]+[A-Z]\w*")


def read_guides():
    """tag -> {'hand', 'say', 'places': [(kind, words, x, y)], 'objects': [(template, words)],
    'kinds': [object, attack or hide per object], 'leads': [(words, x, y, for x, for y)]} (scanner.cpp: a lead
    is for the next place of its section)."""
    out = {}
    for fn, hand in (('guides.ini', True), ('guides-auto.ini', False), ('stealth.ini', True)):
        tag, skip = None, False
        for line in open(os.path.join(DATA, fn), encoding='utf-8-sig'):
            line = line.strip()
            if not line or line.startswith(';'):
                continue
            if line.startswith('[') and line.endswith(']'):
                tag = line[1:-1].strip().upper()
                skip = not hand and tag in out and out[tag]['hand']
                if not skip:
                    out.setdefault(tag, {'hand': hand, 'say': '', 'places': [], 'objects': [], 'kinds': [], 'leads': [], 'open': []})
                continue
            if not tag or skip:
                continue
            g = out[tag]
            mm = re.match(r'(place|visit|step|lead)\s*=\s*([^|]*)\|\s*(-?[\d.]+)\s+(-?[\d.]+)', line)
            if mm:
                pl = (mm.group(1), mm.group(2).strip(), float(mm.group(3)), float(mm.group(4)))
                if pl[0] == 'lead':
                    g['open'].append(pl)
                else:
                    g['leads'] += [(w, x, y, pl[2], pl[3]) for _, w, x, y in g['open']]
                    g['open'] = []
                g['places'].append(pl)
                continue
            mm = re.match(r'(object|attack|hide)\s*=\s*([^|]*)\|?\s*(.*)$', line)
            if mm:
                g['objects'].append((mm.group(2).strip(), mm.group(3).strip()))
                g['kinds'].append(mm.group(1))
                continue
            mm = re.match(r'say\s*=\s*(.*)$', line)
            if mm and not g['say']:
                g['say'] = mm.group(1).strip()
    return out


def read_cut():
    """map folder -> [(x, y)] guide places cut off at the start by a shut way (gates.txt "@" lines)."""
    return {k: [(x, y) for x, y, _ in v] for k, v in read_gates()[1].items()}


def read_gates():
    """(map folder -> {area: {'box', 'words', 'go': [(x, y)]}}, map folder -> [(x, y, [areas needed])]) from
    gates.txt (scanner.cpp reads the same lines: area | box | words | go points | poly)."""
    gates, cuts, cur = {}, {}, None
    for line in open(os.path.join(DATA, 'gates.txt'), encoding='utf-8'):
        line = line.strip()
        if line.startswith('[') and line.endswith(']'):
            cur = line[1:-1]
            gates.setdefault(cur, {})
            cuts.setdefault(cur, [])
        elif line.startswith('@') and cur is not None:
            parts = line[1:].split('|')
            x, y = parts[0].split()[:2]
            need = [a.strip() for a in parts[1].strip()[4:].split(';') if a.strip()] if len(parts) > 1 else []
            cuts[cur].append((float(x), float(y), need))
        elif cur is not None and '|' in line:
            parts = [p.strip() for p in line.split('|')]
            if len(parts) < 4 or not parts[3].startswith('go'):
                continue
            try:
                box = tuple(float(v) for v in parts[1].split()[:4])
            except ValueError:
                continue
            go = []
            for pt in parts[3][2:].split(';'):
                xy = pt.split()
                if len(xy) >= 2:
                    go.append((float(xy[0]), float(xy[1])))
            gates[cur][parts[0]] = {'box': box, 'words': parts[2], 'go': go}
    return gates, cuts


def code_rules(path):
    """The step rules of a version of src/scanner.cpp that the dry run repeats: the words that make the
    objective's first place the step whatever the walk check says (the boat rule of 2026-12-02)."""
    try:
        src = open(path, encoding='utf-8').read()
    except OSError:
        return {'boat': [], 'cutfirst': False}
    src = src.replace('\r\n', '\n')
    m = re.search(r'void AddCurrentSteps\(Scan& s, [^)]*\) \{', src)  # the definition, not the declaration
    i = m.start() if m else -1
    j = src.find('\n}\n', i) if i >= 0 else -1
    body = src[i:j if j > 0 else len(src)] if i >= 0 else ''
    # 2026-12-03: a shut way's opening no longer goes before an earlier place of the story in reach.
    return {'boat': re.findall(r'places\[0\]->name\.find\(L"([^"]+)"\)', body), 'cutfirst': 'cutFirst' in body}


def story_moves(m):
    """[(script, x, y)]: where the map's own scripts teleport the player's heroes or teams (UNIT_ / TEAM_ /
    NAMED_..._TELEPORT... to a waypoint on the map), the fail restarts and debug setups left out. A step no walk
    reaches from where the army stood is reached when the story carries the army there (Pelargir: the boat and
    Haven cinematics move the heroes, map scripts read 2026-12-03)."""
    own = set(m.given) | {u for u, v in m.named.items() if str(v[1]).startswith(m.me)}
    out = []
    for s in m.scripts:
        name = s.get('name', '')
        # A restart after a loss, a debug or test setup is not the story ("Barrows - Fail - Teleport - Intro",
        # "Test - Barracks" teleport the heroes too).
        if re.search(r'\b(?:fail|debug|test|lose|defeat|cheat)\b', name, re.I):
            continue
        for a in s.get('actions', []):
            if 'TELEPORT' not in a[0]:
                continue
            args = a[1]
            if not args or not (args[0] in own or str(args[0]).startswith(m.me)):
                continue
            for w in args[1:]:
                p = m.wps.get(w)
                if p and p[0] >= 0 and p[1] >= 0:
                    out.append((name, p[0], p[1]))
    return out


class Reach:
    """Reach on one map from where the army stands: on foot, and by boat over the water its shore touches.
    The walkable cells are cut once into connected pieces (8 neighbours, as passmap.Grid.flood), the water cells
    too, with the land pieces each water piece touches; a walk then reaches a place when both lie in one piece
    (2026-12-03: one flood per objective took 40 minutes over the campaign)."""

    def __init__(self, grid):
        self.g = grid
        w, h, n = grid.w, grid.h, grid.w * grid.h
        blk, water = grid.blk, grid.water
        land = [0] * n  # piece number + 1, 0 = blocked
        wlab = [0] * n
        steps = (1, -1, w, -w, w + 1, w - 1, -w + 1, -w - 1)

        def label(arr, ok):
            k = 0
            for s in range(n):
                if arr[s] or not ok(s):
                    continue
                k += 1
                arr[s] = k
                q = deque([s])
                while q:
                    c = q.popleft()
                    x = c % w
                    for d in steps:
                        j = c + d
                        if 0 <= j < n and not arr[j] and abs(j % w - x) <= 1 and ok(j):
                            arr[j] = k
                            q.append(j)
            return k

        label(land, lambda i: not blk[i])
        label(wlab, lambda i: water[i])
        self.land, self.wlab = land, wlab
        # Water piece -> land pieces on its shore; land piece -> water pieces it touches.
        self.shore, self.wet = {}, {}
        for c in range(n):
            wl = wlab[c]
            if not wl:
                continue
            x = c % w
            for d in steps:
                j = c + d
                if 0 <= j < n and land[j] and abs(j % w - x) <= 1:
                    self.shore.setdefault(wl, set()).add(land[j])
                    self.wet.setdefault(land[j], set()).add(wl)

    def cells(self, pts):
        return tuple(sorted({c for c in (self.g.free_near(x, y) for x, y in pts) if c >= 0}))

    def walk(self, pts):
        """The land pieces the army stands on."""
        return Pieces(self.land, {self.land[c] for c in self.cells(pts)})

    def sail(self, pts):
        """The pieces reached on foot, and every piece on the shore of the water they touch (or of the water the
        army floats on: its place lies on the water)."""
        mine = {self.land[c] for c in self.cells(pts)}
        waters = set()
        for p in mine:
            waters |= self.wet.get(p, set())
        w = self.g.w
        for x, y in pts:
            c = self.g.cell(x, y)
            if c < 0:
                continue
            for dy in range(-6, 7):
                for dx in range(-6, 7):
                    j = c + dy * w + dx
                    if 0 <= j < len(self.wlab) and self.wlab[j]:
                        waters.add(self.wlab[j])
        out = set(mine)
        for wl in waters:
            out |= self.shore.get(wl, set())
        return Pieces(self.land, out)

    def on(self, seen, x, y, r=0):
        """The free cell nearest the point is reached; r > 0: any reached cell within r cells (an object to
        attack stands in its own footprint, a prison gate inside a wall: the army fights it from beside)."""
        c = self.g.free_near(x, y, None, 6)
        if c >= 0 and seen[c]:
            return True
        c, w = self.g.cell(x, y), self.g.w
        if r <= 0 or c < 0:
            return False
        cx, cy = c % w, c // w
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                gx, gy = cx + dx, cy + dy
                if 0 <= gx < w and 0 <= gy < self.g.h and dx * dx + dy * dy <= r * r and seen[gy * w + gx]:
                    return True
        return False


class Pieces:
    """seen[cell]: the cell lies in one of the pieces."""

    def __init__(self, land, pieces):
        self.land, self.pieces = land, pieces - {0}

    def __getitem__(self, c):
        return self.land[c] in self.pieces


class Words(AT.Walk):
    """audit_trace's walk, also keeping the words "Игра ждёт" would say (objtrace.cpp Explain)."""

    def __init__(self, m):
        super().__init__(m)
        self.lines, self.kinds = [], set()

    def explain(self, c, depth, actionable):
        self.kinds.add(c['kind'])
        if c['kind'] not in ('flag', 'timer', 'counter', 'seconds', 'skip') and c['words'] and len(self.lines) < 5:
            w = ('не: ' if c['neg'] else '') + c['words']
            if w not in self.lines:
                self.lines.append(w)
        super().explain(c, depth, actionable)


def reason(m, tag, kinds, text):
    """Why an objective has no place: what its completing scripts wait for."""
    t = text.lower()
    if t.strip(' .?') in ('', 'placeholder') or t.startswith('missing:'):
        return 'нет текста: игра его не показывает'
    if re.search(r'\blevel|уровн', t):
        return 'уровень героя: сражаться этим героем'
    if re.search(r'\b(?:survive|defend|hold|protect|keep|prevent|stop|repel)', t):
        return 'оборона или выживание: сражаться на месте'
    if re.search(r'\b(?:destroy|defeat|kill|slay|eliminate|rout|break|fight|ambush|crush|win|capture|liberate)', t):
        return 'бой: враги, не стоящие на одном месте'
    if 'timer' in kinds or 'seconds' in kinds:
        return 'по времени: продержаться'
    if 'counter' in kinds:
        return 'счётчик: убитые или собранные'
    return ''


def main():
    aotr = sys.argv[1]
    report = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'research', 'assist-audit.txt')
    flt = sys.argv[3].lower() if len(sys.argv) > 3 else ''
    MG.AOTR[0] = aotr
    lotr = read_str(os.path.join(aotr, 'data', 'lotr.str'))
    names = MG.G.Names(aotr, lotr)
    guides = read_guides()
    traces = AT.load(os.path.join(DATA, 'objscripts.txt'))
    cut = read_cut()
    oks = AS.ok_list()
    marks = ['ok', 'action', 'fight', 'unused', 'noscript', 'auto', 'nothing', 'raw', 'unreach', 'spoiler', 'shut', 'twice', 'flag',
             'deadend', 'gatefirst', 'dropped', 'moved']
    all_gates, all_cuts = read_gates()
    rules = code_rules(SRC)
    print('code rules from', SRC, rules, flush=True)
    total = {k: 0 for k in ['maps', 'objectives'] + marks}
    rep = open(report, 'w', encoding='utf-8')
    rep.write(__doc__.split('\n\n')[0] + '\n')
    rep.write(f'Code rules from {SRC}: {rules}; data from {DATA}\n\n')
    body = []
    for folder in T.campaign_maps(aotr):
        if flt and flt not in folder.lower():
            continue
        mpath = os.path.join(aotr, 'maps', folder, folder + '.map')
        try:
            mp = MG.Map(aotr, folder, lotr, names)
            raw, pos, nm = mp.raw
            grid = passmap.Grid(mpath, aotr, raw, pos, nm, water=True)
        except Exception as e:  # noqa: BLE001
            body.append(f'\n=== {folder}: unreadable ({e})')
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
        sx, sy = sp[0] if sp else (0, 0)

        def walks(x, y):
            c = grid.free_near(x, y, None, 6)
            return c >= 0 and bool(seen[c])

        flags = [p for k, v in mp.by_tmpl.items() if 'CAPTUREFLAG' in k for p in v]
        # Pick-ups placed on the map: the assistant's own question names the nearest and the count.
        pickups = sum(len(v) for k, v in mp.by_tmpl.items() if k in {x.upper() for x in m.pickups} or 'TREASURECHEST' in k)
        trace = traces.get(folder, {'obj': {}})
        cuts = cut.get(folder, [])
        total['maps'] += 1
        counts = {k: 0 for k in marks}
        lines, steps = [], {}
        reach = Reach(grid)
        moves = story_moves(m)
        gates = all_gates.get(folder, {})
        cutl = all_cuts.get(folder, [])
        army = list(sp) or ([mp.first_place] if mp.first_place else [])
        everywhere = list(army)  # every place the army stood: a bonus objective's time is not known
        done_places = []  # the steps of the objectives before: the ways they open are open
        for tag in m.tags:
            up = tag.upper()
            total['objectives'] += 1
            text = m.text(tag) if hasattr(m, 'text') else tag
            g = guides.get(up, {'hand': False, 'say': '', 'places': [], 'objects': [], 'kinds': [], 'leads': []})
            pre = guides.get('PRE:' + up, {'leads': []})
            w = Words(trace)
            for s in trace['obj'].get(up, []):
                w.script(s, 0)
            t = w.places[0] if w.places else None  # (words, x, y)
            bonus = 'BONUS' in up
            frm = everywhere if bonus else army
            foot = reach.walk(frm)
            water_map = any(WATER_WORDS.search(p[1]) for p in g['places'])
            if frm and not any(foot[c] for c in reach.cells(frm)):
                foot = reach.sail(frm)  # the army stands on the water: aboard its ship

            def can(x, y, words='', r=0):
                """Reached from where the army stands: on foot, or by boat for a step made on water."""
                if reach.on(foot, x, y, r):
                    return True
                return bool(words and WATER_WORDS.search(words) and water_map and reach.on(reach.sail(frm), x, y))

            def lead_near(x, y):
                return any(math.hypot(fx - x, fy - y) <= 150 for _, _, _, fx, fy in g['leads'] + pre['leads'])

            def opened(area):
                """A shut way an earlier objective's step opened: its opening place lies at one of them."""
                return any(math.hypot(gx - px, gy - py) < 600 for gx, gy in gates.get(area, {}).get('go', [])
                           for px, py in done_places)

            # The entries of scanner.cpp: guide places cut off by a way still shut (MarkShutWays: blocked),
            # the way's opening place (gateStep) unless a guide place of the objective lies within 60 m of it.
            allp = [p for p in g['places'] if p[0] != 'lead']
            places, cutp, gate, cut_first = [], None, None, len(allp)
            for k, p in enumerate(allp):
                need = next((n for cx, cy, n in cutl if math.hypot(cx - p[2], cy - p[3]) < 20 and not all(opened(a) for a in n)), None)
                if need is None:
                    places.append(p)
                    continue
                cutp = cutp or p
                cut_first = min(cut_first, k)
                for a in need:
                    ga = gates.get(a)
                    if gate or not ga or opened(a):
                        continue
                    pt = next(((x, y) for x, y in ga['go'] if not (ga['box'][0] <= x <= ga['box'][2] and ga['box'][1] <= y <= ga['box'][3])), None)
                    if pt and not any(math.hypot(q[2] - pt[0], q[3] - pt[1]) < 600 for q in allp):
                        gate = ('сначала: ' + (ga['words'] or 'сюда, дальше путь пока закрыт'), pt[0], pt[1])
            # Objects parked off the map until the story brings them (the Balrog at (2520, -465)) are none of the
            # scan's entries (scanner.cpp RunScan: outside the active border by more than 5 m).
            mx, my = (grid.w - 2 * grid.border) * 10, (grid.h - 2 * grid.border) * 10
            objs = [(words or names.obj(tmpl), xy) for tmpl, words in g['objects'] for xy in mp.by_tmpl.get(tmpl.upper(), [])
                    if -50 <= xy[0] <= mx + 50 and -50 <= xy[1] <= my + 50]
            fx, fy = frm[0] if frm else (sx, sy)
            obj = min(objs, key=lambda o: math.hypot(o[1][0] - fx, o[1][1] - fy)) if objs else None
            # AddCurrentSteps, rule by rule.
            place, src, opening = None, '', None
            if rules['boat'] and places and any(wd in places[0][1] for wd in rules['boat']):
                place, src, gate = places[0], 'guide, boat rule', None
            if rules['cutfirst'] and gate and any(allp.index(p) < cut_first and (lead_near(p[2], p[3]) or reach.on(foot, p[2], p[3]))
                                                  for p in places):
                gate = None
            have_live = bool(t) and (lead_near(t[1], t[2]) or reach.on(foot, t[1], t[2]))
            if not place and have_live:
                place = next((p for p in places if math.hypot(p[2] - t[1], p[3] - t[2]) < 100), None)
                src = 'guide+trace' if place else ''
                if not place and not places:
                    place, src = ('trace', t[0], t[1], t[2]), 'trace'
            if not place:
                place = next((p for p in places if lead_near(p[2], p[3]) or reach.on(foot, p[2], p[3])), None)
                src = 'guide' if place else ''
            if not place and places and have_live and not gate and not obj:
                place, src = ('trace', t[0], t[1], t[2]), 'trace'
            if not place and places and not gate and not obj:
                # OpeningFor: the shut way nearest the first place whose opening place the army walks to.
                best = None
                for a, ga in gates.items():
                    if opened(a) or not ga['go']:
                        continue
                    x1, y1, x2, y2 = ga['box']
                    d = math.hypot(max(x1, min(places[0][2], x2)) - places[0][2], max(y1, min(places[0][3], y2)) - places[0][3])
                    pt = next(((x, y) for x, y in ga['go'] if not (x1 <= x <= x2 and y1 <= y <= y2)), None)
                    if pt and reach.on(foot, *pt) and (not best or d < best[0]):
                        best = (d, ga['words'] or 'дойти до закрытого прохода', pt)
                if best:
                    place, src = places[0], 'opening'
                    opening = ('сначала ' + best[1] + ', потом ' + places[0][1], best[2][0], best[2][1])
            step = None
            if gate:
                step, src = gate, 'gate'
            elif opening:
                step = opening
            elif place:
                step = (place[1], place[2], place[3])
            elif obj:
                step, src = (obj[0], obj[1][0], obj[1][1]), 'object'
            closed = not step and (places or cutp)
            got = []
            if step:
                q = f'{text}. Сейчас: {step[0]}'
                got.append('ok')
                if not walks(step[1], step[2]):
                    got.append('unreach')
                if any(math.hypot(cx - step[1], cy - step[2]) < 20 for cx, cy in cuts):
                    got.append('shut')
                if any(math.hypot(fx_ - step[1], fy_ - step[2]) < 300 for fx_, fy_ in flags):
                    got.append('flag')
                key = (step[0], round(step[1]), round(step[2]))
                if key in steps:
                    got.append('twice')
                steps[key] = tag
                if not can(step[1], step[2], step[0], 10 if src.startswith('object') else 0):
                    mv = next((mv for mv in moves if reach.on(reach.walk([mv[1:]]), step[1], step[2])), None)
                    if mv:
                        got.append('moved')
                        src += f'; the story moves the army: {mv[0]} ({mv[1]:.0f}, {mv[2]:.0f})'
                    else:
                        got.append('deadend')
                if (gate or opening) and places and can(places[0][2], places[0][3], places[0][1]):
                    got.append('gatefirst')
            elif closed:
                q = f'{text}. Пока недоступно: путь закрыт'
                got.append('action')
                src = 'closed'
            else:
                q = f'{text}. Места на карте нет'
                if g['say'] or w.lines:
                    got.append('action')
                    src = 'say' if g['say'] else 'trace words'
                elif pickups and re.search(r'\b(?:treasure|chest|collect|find|gather|pick|shard|item)', text.lower()):
                    got.append('action')
                    src = f'вопрос о предметах: {pickups} на карте'
                else:
                    why = reason(m, tag, w.kinds, text)
                    done = trace['obj'].get(up)
                    if not why and not done:
                        # No script of the map marks it complete (no MARK_MISSION_OBJECTIVE_COMPLETED for the tag,
                        # make_objscripts.py "O" lines): nothing in the data tells where or what.
                        got.append('noscript')
                        src = 'скрипты карты не отмечают его выполненным'
                    elif not why and all(c['kind'] == 'skip' for s in done for c in trace['scripts'].get(s, [])):
                        # Its completing script has no condition (CONDITION_TRUE): it fires once something enables
                        # it (the intro's end): the objective counts by itself.
                        got.append('auto')
                        src = 'засчитывается само: скрипт без условий (CONDITION_TRUE)'
                    else:
                        got.append(('unused' if why.startswith('нет текста') else 'fight') if why else 'nothing')
                        src = why
            # The first place left out by the walk check though the army gets there on water.
            if places and (not place or place is not places[0]) and not reach.on(foot, places[0][2], places[0][3]) \
                    and can(places[0][2], places[0][3], places[0][1]):
                got.append('dropped')
            if RAW.search(step[0] if step else '') or any(RAW.search(x) for x in w.lines if not step):
                got.append('raw')
            # The mod's own words only (the objective's text is the game's), less what spoilers-ok.txt accepts.
            said = [x for x in [step[0] if step else '', g['say'] or ''] + (w.lines if not step else []) if x]
            shown = ' '.join(m.text(x) for x in m.tags[:m.tags.index(tag) + 1])
            if any(AS.find(x, shown) and not any(ok in x for _, ok, _ in oks) for x in said):
                got.append('spoiler')
            for k in got:
                counts[k] += 1
                total[k] += 1
            bad = [k for k in got if k not in ('ok', 'action', 'flag', 'twice', 'fight', 'unused', 'noscript', 'auto', 'moved')]
            where = f' ({step[1]:.0f}, {step[2]:.0f})' if step else ''
            army_at = f' | войско: ({frm[0][0]:.0f}, {frm[0][1]:.0f}){" +" + str(len(frm) - 1) if len(frm) > 1 else ""}' \
                if frm and any(k in got for k in ('deadend', 'gatefirst', 'dropped')) else ''
            lines.append(f"  {' '.join(got):24s} {tag}: {q}{where} [{src}]" +
                         (f" | ждёт: {'; '.join(w.lines)}" if not step and w.lines else '') + army_at + ('  <--' if bad else ''))
            # Where the army stands when the next main objective appears: after a step made on water, this one's
            # places from that step on (the boat carried it there); else where it stood and this one's places too.
            if not bonus:
                stp = [p for p in allp if p[0] == 'step'] or allp
                wi = max((i for i, p in enumerate(stp) if WATER_WORDS.search(p[1])), default=-1)
                if wi >= 0:
                    army = [(p[2], p[3]) for p in stp[wi:]]
                else:
                    army = army + [(p[2], p[3]) for p in stp] + ([(t[1], t[2])] if t and not stp else [])
                everywhere += army
            done_places += [(p[2], p[3]) for p in allp]
        body.append(f'\n=== {folder}: {len(m.tags)} objectives: ' + ', '.join(f'{k} {v}' for k, v in counts.items() if v))
        body += lines
        print(folder, flush=True)
    rep.write('Totals: ' + ', '.join(f'{k} {v}' for k, v in total.items()) + '\n')
    rep.write('\n'.join(body) + '\n')
    rep.close()
    print(total)


if __name__ == '__main__':
    main()
