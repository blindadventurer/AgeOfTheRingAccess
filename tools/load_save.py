"""Load a campaign save by its name, with no player: through the mod's dev server ("menu", "click",
"gamekey"), the same menu items and clicks the player's Enter uses.

    python -I tools/load_save.py "Saved Game 27"
    python -I tools/load_save.py "Auto Save for Campaign Pelargir"

From the main menu: SOLO PLAY, LOAD GAME. From a battle: Escape (a real key sent from inside the game),
then the pause menu's Load. Then the row whose label holds the name, LOAD, any confirmation (YES / OK /
ACCEPT), and a wait until the battle's scan names the map. Exit 0 when loaded, 1 otherwise; every step
is printed.
"""
import re
import sys
import time
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402


def ask(cmd, timeout=40.0):
    try:
        return dev.ask(cmd, timeout)
    except OSError as e:
        return f'(no dev server: {e})'


def items():
    out = ask('menu').splitlines()
    screen = out[0] if out else ''
    rows = []
    for ln in out[1:]:
        m = re.match(r'(\d+) [ *] (.*)', ln)
        if m:
            rows.append((int(m.group(1)), m.group(2)))
    return screen, rows


def find(rows, pred):
    for i, label in rows:
        if pred(label):
            return i, label
    return None, None


def click_where(pred, what, wait=3.0, tries=6):
    for _ in range(tries):
        screen, rows = items()
        i, label = find(rows, pred)
        if i is not None:
            print(f'{screen}: click {i} {label!r}: {ask(f"click {i}").strip()}')
            time.sleep(wait)
            return True
        time.sleep(1.5)
    screen, rows = items()
    print(f'not found: {what} on {screen}: {[l for _, l in rows][:20]}')
    return False


def in_battle():
    # "running 1": the game's frames move (scanner.cpp GameAdvancing); on the loading screen they do not.
    a = ask('assist').split('\n', 1)[0]
    return a.startswith('selected') and 'running 1' in a


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    name = sys.argv[1]
    ask('quiet on')
    screen, rows = items()
    print(f'screen now: {screen} ({len(rows)} items)')
    if not rows or 'SaveLoad' not in screen:
        labels = [l for _, l in rows]
        if any(l.upper() == 'SOLO PLAY' for l in labels):
            click_where(lambda l: l.upper() == 'SOLO PLAY', 'SOLO PLAY')
            click_where(lambda l: l.upper() == 'LOAD GAME', 'LOAD GAME')
        else:
            print('escape:', ask('gamekey esc').strip())
            time.sleep(2.5)
            if not click_where(lambda l: l.upper() in ('LOAD', 'LOAD GAME'), 'Load in the pause menu'):
                return 1
    # The save list: the row holding the name ("Campaign Pelargir, Saved Game 27, 1:34, 02.12.2026").
    if not click_where(lambda l: re.search(r'(^|, )' + re.escape(name) + r'(,|$)', l) is not None, name, wait=1.5):
        return 1
    if not click_where(lambda l: l.upper() == 'LOAD', 'LOAD'):
        return 1
    # A confirmation (losing the battle in progress) when there is one.
    screen, rows = items()
    i, label = find(rows, lambda l: l.upper() in ('YES', 'OK', 'ACCEPT', 'ДА'))
    if i is not None:
        print(f'confirm: {label}: {ask(f"click {i}").strip()}')
    # Wait for the battle: "assist" answers with the selection line once the scan runs.
    t0 = time.time()
    time.sleep(8)
    while time.time() - t0 < 240:
        m = ask('map').strip()
        steps = ask('steps')
        if m and 'no dev server' not in m and 'none' not in steps[:6] and in_battle():
            time.sleep(3)
            print(f'loaded: {m} after {time.time() - t0:.0f} s')
            return 0
        time.sleep(4)
    print('not loaded in 240 s')
    return 1


if __name__ == '__main__':
    sys.exit(main())
