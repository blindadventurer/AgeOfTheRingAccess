"""Live regression over the player's saves (goal 4 of ЦЕЛИ.txt, 2026-12-03): Claude alone, through the mod's
dev server. For each save: load it (tools/load_save.py), then read
  - the mod log since the load: "scanner: object list from the head ..." (the object list is read), and any
    line with "exception", "FAILED" or "crash";
  - "dump": how many scan entries;
  - "steps": the "сейчас" steps, each checked by tools/audit_spoilers.find against the objective's own text;
  - "assist": the questions, and for each step question the game's path check from the first selected unit
    ("path 1" = the game says a walk gets there, "path 0" = no; with nothing selected the assistant's first
    answer "Выделить всё войско" is taken first, as the player's End, End);
and appends it all to research/live/regress-<date>.txt, one block per save, with a verdict line.

    python -I tools/live_regress.py "Saved Game 21" "Auto Save for Campaign Osgiliath" ...
"""
import datetime
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402
import audit_spoilers as AS  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOG = r'F:\games\AgeoftheRing\rotwk\scripts\AotRAccess.log'
OUT = os.path.join(ROOT, 'research', 'live', f'regress-{datetime.date.today().isoformat()}.txt')


def ask(cmd, timeout=40.0):
    try:
        return dev.ask(cmd, timeout)
    except OSError as e:
        return f'(no dev server: {e})\n'


def log_size():
    try:
        return os.path.getsize(LOG)
    except OSError:
        return 0


def log_since(pos):
    try:
        with open(LOG, 'rb') as f:
            f.seek(pos)
            return f.read().decode('utf-8', errors='replace')
    except OSError:
        return ''


def load(name):
    return subprocess.run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'load_save.py'), name],
                          capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=600)


def restart_game():
    ps = os.path.join(ROOT, 'tools', 'launch_game.ps1')
    out = []
    for action in ('stop', 'start'):
        r = subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ps, action],
                           capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=900)
        last = r.stdout.strip().splitlines()[-1:] or ['']
        out.append(f'{action} exit {r.returncode}: {last[0][:120]}')
    return '; '.join(out)


def one(name):
    lines = [f'=== {name} ({datetime.datetime.now():%H:%M:%S})']
    pos = log_size()
    t0 = time.time()
    r = load(name)
    if r.returncode != 0:
        # A mission opening whose cinematic takes no Escape (Shadow of the Past's autosave, 2026-12-03 13:10:
        # six minutes with no HUD, Escape, Space and Enter did nothing) leaves no pause menu: the game is
        # restarted through its launcher (the only way it starts properly) and the save is loaded from the
        # main menu.
        lines += ['  load: ' + l for l in r.stdout.strip().splitlines()[-2:]]
        lines.append('  restart: ' + restart_game())
        pos = log_size()
        r = load(name)
    lines += ['  load: ' + l for l in r.stdout.strip().splitlines()[-2:]]
    if r.returncode != 0:
        lines.append('VERDICT: not loaded')
        return lines, False
    time.sleep(8)
    m = ask('map').strip()
    lines.append(f'  map: {m}; loaded in {time.time() - t0:.0f} s')
    dump = ask('dump', 60)
    entries = sum(1 for l in dump.splitlines() if l.strip().startswith('id '))
    lines.append(f'  scan entries: {entries}')
    log = log_since(pos)
    # scanner.cpp logs "object list from the head ..." only when the walk from the head broke and the tail or
    # the selection had to fill in: no line = the whole list read from the head.
    broken = [l for l in log.splitlines() if 'object list from the head' in l]
    lines.append('  log: ' + (broken[-1].strip()[:200] if broken else 'object list read whole from the head (no "object list" line)'))
    errs = [l.strip()[:200] for l in log.splitlines() if re.search(r'exception|FAILED|crash', l, re.I)]
    lines += ['  log error: ' + e for e in errs[:10]]
    a = ask('assist')
    if 'Выделить всё войско' in a.split('\nQ2', 1)[0]:
        ask('answer 1 1')
        time.sleep(2)
        a = ask('assist')
    steps = ask('steps')
    spoil = []
    texts = AS.objective_texts()  # tag -> (the map's objective texts up to it, the ones before)
    for l in steps.splitlines():
        lines.append('  step: ' + l.strip())
        # A step says its objective's text first: the texts shown up to that objective are no spoiler.
        words = l.split(' | ')[0]
        shown = next((v[0] for t, v in texts.items() if t.split(':', 1)[-1] and v[0] and v[0].split('  ')[-1].strip()[:30] in words), '')
        hits = AS.find(words, shown or words.split('. Сейчас:')[0])
        if hits:
            spoil.append(f'{l.strip()[:120]}: {hits}')
    # Shift+Home ("что ждёт игра"): ObjTraceExplain of each open objective, as the dev "trace" gives it.
    # Only the objectives the assistant asks about now (the dev "trace" lists every objective the game marks
    # shown, hidden hub objectives of Grey Company included, 2026-12-03 13:45).
    open_tags = {t.upper() for t in re.findall(r'\[(SCRIPT:\w+)\]', a)}
    for l in ask('trace', 60).splitlines():
        if ':' not in l or l.strip() == 'none':
            continue
        tag, words = l.split(': ', 1) if ': ' in l else (l, '')
        if tag.strip().upper() not in open_tags:
            continue
        lines.append('  trace: ' + l.strip()[:220])
        own = next((v[0] for t, v in texts.items() if t.split(':', 1)[-1].upper() == tag.strip().split(':', 1)[-1].upper()), '')
        hits = AS.find(words, own or '')
        if hits:
            spoil.append(f'trace {tag.strip()}: {hits}')
    qs = re.findall(r'^Q\d+ kind (\d+) \(([-\d]+), ([-\d]+)\)([^\n]*)', a, re.M)
    paths = []
    for kind, x, y, rest in qs:
        if kind == '0':
            # "near" is the assistant's own check (the nearest free cell around the place); "path" the exact
            # point, which can sit on an obstacle cell (a tower's inside). The verdict reads "near".
            pm = re.search(r'near (-?\d)', rest) or re.search(r'path (-?\d)', rest)
            paths.append((x, y, pm.group(1) if pm else '?', rest.strip()[:100]))
            lines.append(f'  step question ({x}, {y}) near {pm.group(1) if pm else "?"}: {rest.strip()[:100]}')
    lines += ['  SPOILER? ' + s for s in spoil]
    ok = entries > 0 and not errs and not spoil and all(p[2] != '0' for p in paths[:1])
    why = []
    if entries == 0:
        why.append('empty scan')
    if broken:
        why.append('the object list walk broke (filled from the tail)')
    if errs:
        why.append('errors in the log')
    if spoil:
        why.append('spoiler words')
    if paths and paths[0][2] == '0':
        why.append('the first step: the game says no path')
    if not paths:
        why.append('no step question with a place (see steps)')
    lines.append('VERDICT: ' + ('ok' if ok else 'look: ' + ', '.join(why)))
    return lines, ok


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    bad = 0
    for name in sys.argv[1:]:
        lines, ok = one(name)
        bad += not ok
        with open(OUT, 'a', encoding='utf-8') as f:
            f.write('\n'.join(lines) + '\n\n')
        print('\n'.join(lines))
        ask('quiet on')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
