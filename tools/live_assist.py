"""Live run of the mission assistant (F1) through the mod's dev server, written to research/live/.

    python -I tools/live_assist.py                 snapshot: "assist" + "steps" + "trace" + "sel" + "said"
    python -I tools/live_assist.py answer Q A      the assistant's answer A to question Q, then what was said
    python -I tools/live_assist.py keys            the player's way: F1, PageDown through the questions, F1 off
    python -I tools/live_assist.py watch N [S]     N snapshots S seconds apart (default 10 s): what changes

Every run appends to research/live/<map>-<date>.txt (map from the dev server's "map"), with the time, so
one file tells what the assistant asked, what was chosen and what happened, objective by objective.
Why (goal 1 of ЦЕЛИ.txt, 2026-12-03): the dry run (tools/audit_assist.py) marked Pelargir Objective04 ok
while in the game the assistant led nowhere; the live game is the ground truth.
"""
import datetime
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIVE = os.path.join(ROOT, 'research', 'live')


def ask(cmd, timeout=40.0):
    try:
        return dev.ask(cmd, timeout)
    except OSError as e:
        return f'(no dev server: {e})\n'


def out_file():
    m = ask('map').strip() or 'nomap'
    m = m.replace(' ', '-').replace('/', '-').replace('\\', '-')
    os.makedirs(LIVE, exist_ok=True)
    return os.path.join(LIVE, f'{m}-{datetime.date.today().isoformat()}.txt')


def write(text):
    path = out_file()
    stamp = datetime.datetime.now().strftime('%H:%M:%S')
    with open(path, 'a', encoding='utf-8') as f:
        f.write(f'===== {stamp}\n{text}\n')
    return path


def snapshot(title='snapshot'):
    parts = [f'--- {title}']
    for cmd in ('assist', 'trace', 'sel'):
        parts.append(f'> {cmd}\n{ask(cmd)}')
    return '\n'.join(parts)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    args = sys.argv[1:]
    if not args:
        text = snapshot()
    elif args[0] == 'answer' and len(args) == 3:
        before = ask('assist')
        res = ask(f'answer {args[1]} {args[2]}')
        time.sleep(3)
        text = f'--- answer {args[1]} {args[2]}\n> assist before\n{before}> answer\n{res}> said\n{ask("said 6")}'
    elif args[0] == 'keys':
        lines = [ask('key f1')]
        rep = ask('assist')
        n = sum(1 for ln in rep.splitlines() if ln.startswith('Q'))
        for _ in range(max(0, n - 1)):
            lines.append(ask('key pagedown'))
        lines.append(ask('key f1'))
        text = '--- keys F1, PageDown x{}, F1\n{}'.format(max(0, n - 1), ''.join(lines))
    elif args[0] == 'watch':
        n = int(args[1]) if len(args) > 1 else 3
        s = float(args[2]) if len(args) > 2 else 10.0
        chunks = []
        for i in range(n):
            chunks.append(snapshot(f'watch {i + 1}/{n}'))
            if i + 1 < n:
                time.sleep(s)
        text = '\n'.join(chunks)
    else:
        print(__doc__)
        return 2
    path = write(text)
    print(text)
    print(f'(written to {path})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
