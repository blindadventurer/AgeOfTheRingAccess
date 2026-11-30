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
"""
import math
import os
import re
import sys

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

# What a sighted player never reads: names of the map scripts' areas, waypoints and templates.
RAW = re.compile(r"\b(?:AT|Area|Trigger|Waypoint|Waypath|Cinematic|Cine|Objective|Objetive|Setup|Spawn|Counter|Flag|"
                 r"Timer|Impass\w*|Decal|Reveal|Check|Marker|Script|Player_\d|PlyrCreeps|PlyrCivilian)\b|"
                 r"[A-Za-z]+_[A-Za-z0-9]+|\b[a-z]+[A-Z][a-z]+[A-Z]\w*|\b[A-Z][a-z]+[A-Z][a-z]+[A-Z]\w*")


def read_guides():
    """tag -> {'hand', 'say', 'places': [(kind, words, x, y)], 'objects': [(template, words)]}."""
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
                    out.setdefault(tag, {'hand': hand, 'say': '', 'places': [], 'objects': []})
                continue
            if not tag or skip:
                continue
            g = out[tag]
            mm = re.match(r'(place|visit|step|lead)\s*=\s*([^|]*)\|\s*(-?[\d.]+)\s+(-?[\d.]+)', line)
            if mm:
                g['places'].append((mm.group(1), mm.group(2).strip(), float(mm.group(3)), float(mm.group(4))))
                continue
            mm = re.match(r'(object|attack|hide)\s*=\s*([^|]*)\|?\s*(.*)$', line)
            if mm:
                g['objects'].append((mm.group(2).strip(), mm.group(3).strip()))
                continue
            mm = re.match(r'say\s*=\s*(.*)$', line)
            if mm and not g['say']:
                g['say'] = mm.group(1).strip()
    return out


def read_cut():
    """map folder -> [(x, y)] guide places cut off at the start by a shut way (gates.txt "@" lines)."""
    out, cur = {}, None
    for line in open(os.path.join(DATA, 'gates.txt'), encoding='utf-8'):
        line = line.strip()
        if line.startswith('[') and line.endswith(']'):
            cur = out.setdefault(line[1:-1], [])
        elif line.startswith('@') and cur is not None:
            x, y = line[1:].split('|')[0].split()[:2]
            cur.append((float(x), float(y)))
    return out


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
    marks = ['ok', 'action', 'fight', 'unused', 'noscript', 'auto', 'nothing', 'raw', 'unreach', 'spoiler', 'shut', 'twice', 'flag']
    total = {k: 0 for k in ['maps', 'objectives'] + marks}
    rep = open(report, 'w', encoding='utf-8')
    rep.write(__doc__.split('\n\n')[0] + '\n\n')
    body = []
    for folder in T.campaign_maps(aotr):
        if flt and flt not in folder.lower():
            continue
        mpath = os.path.join(aotr, 'maps', folder, folder + '.map')
        try:
            mp = MG.Map(aotr, folder, lotr, names)
            raw, pos, nm = mp.raw
            grid = passmap.Grid(mpath, aotr, raw, pos, nm)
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
        for tag in m.tags:
            up = tag.upper()
            total['objectives'] += 1
            text = m.text(tag) if hasattr(m, 'text') else tag
            g = guides.get(up, {'hand': False, 'say': '', 'places': [], 'objects': []})
            w = Words(trace)
            for s in trace['obj'].get(up, []):
                w.script(s, 0)
            t = w.places[0] if w.places else None  # (words, x, y)
            places = [p for p in g['places'] if p[0] != 'lead']
            step, src = None, ''
            if t and walks(t[1], t[2]):
                near = next((p for p in places if math.hypot(p[2] - t[1], p[3] - t[2]) < 100), None)
                if near:
                    step, src = (near[1], near[2], near[3]), 'guide+trace'
                elif not places:
                    step, src = t, 'trace'
            if not step:
                p = next((p for p in places if walks(p[2], p[3])), None)
                if p:
                    step, src = (p[1], p[2], p[3]), 'guide'
            if not step and t and places:
                step, src = t, 'trace'
            if not step:
                # The mod names an object by its own display name (INI DisplayName through the strings), the
                # guide's words when it gives some.
                objs = [(words or names.obj(tmpl), xy) for tmpl, words in g['objects'] for xy in mp.by_tmpl.get(tmpl.upper(), [])]
                if objs:
                    words, (ox, oy) = min(objs, key=lambda o: math.hypot(o[1][0] - sx, o[1][1] - sy))
                    step, src = (words, ox, oy), 'object'
            got = []
            if step:
                q = f'{text}. Сейчас: {step[0]}'
                got.append('ok')
                if not walks(step[1], step[2]):
                    got.append('unreach')
                if any(math.hypot(cx - step[1], cy - step[2]) < 20 for cx, cy in cuts):
                    got.append('shut')
                if any(math.hypot(fx - step[1], fy - step[2]) < 300 for fx, fy in flags):
                    got.append('flag')
                key = (step[0], round(step[1]), round(step[2]))
                if key in steps:
                    got.append('twice')
                steps[key] = tag
            elif places:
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
            bad = [k for k in got if k not in ('ok', 'action', 'flag', 'twice', 'fight', 'unused', 'noscript', 'auto')]
            where = f' ({step[1]:.0f}, {step[2]:.0f})' if step else ''
            lines.append(f"  {' '.join(got):24s} {tag}: {q}{where} [{src}]" +
                         (f" | ждёт: {'; '.join(w.lines)}" if not step and w.lines else '') + ('  <--' if bad else ''))
        body.append(f'\n=== {folder}: {len(m.tags)} objectives: ' + ', '.join(f'{k} {v}' for k, v in counts.items() if v))
        body += lines
        print(folder, flush=True)
    rep.write('Totals: ' + ', '.join(f'{k} {v}' for k, v in total.items()) + '\n')
    rep.write('\n'.join(body) + '\n')
    rep.close()
    print(total)


if __name__ == '__main__':
    main()
