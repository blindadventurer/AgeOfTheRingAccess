"""The player's way through the mission assistant, picking the question by its words (goal 5 of ЦЕЛИ.txt):
F1 until it is on, PageDown to the question whose line holds <words>, End (answers), PageDown <answer-1>
times, End. Then <watch> rounds of <every> seconds: the first selected unit's place and health, and at the
end what was said since.

    python -I tools/assist_pick.py "Free all captives" [answer=1] [watch=6] [every=8]
    python -I tools/assist_pick.py "Выделить всё войско"
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402


def ask(cmd, timeout=40.0):
    try:
        return dev.ask(cmd, timeout)
    except OSError as e:
        return f'(no dev server: {e})\n'


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    words = sys.argv[1]
    answer = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    watch = int(sys.argv[3]) if len(sys.argv) > 3 else 6
    every = float(sys.argv[4]) if len(sys.argv) > 4 else 8
    a = ask('assist')
    qs = re.findall(r'^Q(\d+) [^\n]*\n  ([^\n]*)', a, re.M)
    pick = next((int(n) for n, text in qs if words.lower() in text.lower()), None)
    if pick is None:
        print('no question with these words; the questions now:')
        for n, text in qs:
            print(f'  Q{n}: {text[:160]}')
        return 1
    r = ask('key f1')
    if 'выключен' in r:
        r = ask('key f1')
    print(r.strip())
    # F1 opens at the question the player stood on last ("3 из 7"), not at the first (15:17: the walk went to
    # the looters instead of the captives).
    m = re.search(r'(\d+) из (\d+)\s*$', r.strip())
    cur, total = (int(m.group(1)), int(m.group(2))) if m else (1, len(qs))
    for _ in range((pick - cur) % max(total, 1)):
        print(ask('key pagedown').strip())
    print(ask('key end').strip())
    for _ in range(answer - 1):
        print(ask('key pagedown').strip())
    print(ask('key end').strip())
    for _ in range(watch):
        time.sleep(every)
        sel = ask('sel').splitlines()
        m = re.search(r' ([0-9A-F]{8}) ', sel[0]) if sel else None
        print(ask(f'pos {m.group(1)}').splitlines()[0] if m else 'nothing selected')
    print('--- said:')
    print(ask('said 10').strip())
    return 0


if __name__ == '__main__':
    sys.exit(main())
