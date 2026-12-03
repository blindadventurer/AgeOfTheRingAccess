"""Keep the player's campaign saves exactly as they were while Claude plays the game alone.

    python -I tools/saves_guard.py backup   copy the Save folder to research/saves-backup-2026-12-03 with SHA-256
    python -I tools/saves_guard.py check    compare the Save folder with the backup (exit 1 on any difference)
    python -I tools/saves_guard.py restore  put the folder back: changed and missing files copied back,
                                            files the backup does not have (Claude's saves, new autosaves) deleted

Why (player's permission 2026-12-03, ЦЕЛИ.txt): Claude loads the player's saves, makes its own
("Claude ..."), and the game writes "Auto Save for Campaign ..." when a mission starts; the
launcher may also rewrite autosaves (NOTEBOOK "Campaign saves"). The player must find the folder
as it was. The folder is %APPDATA%\\Age of the Ring\\Save (the launcher's UserDataLeafName,
app.log), not the vanilla "My The Lord of the Rings ... Files".
"""
import hashlib
import json
import os
import shutil
import sys

SAVE = os.path.join(os.environ["APPDATA"], "Age of the Ring", "Save")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BACKUP = os.path.join(ROOT, "research", "saves-backup-2026-12-03")
LIST = os.path.join(BACKUP, "sha256.json")


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def scan(folder):
    out = {}
    for name in sorted(os.listdir(folder)):
        p = os.path.join(folder, name)
        if os.path.isfile(p):
            out[name] = sha(p)
    return out


def backup():
    if os.path.exists(LIST):
        print(f"backup exists already: {BACKUP} (not overwritten)")
        return 0
    os.makedirs(BACKUP, exist_ok=True)
    sums = scan(SAVE)
    for name in sums:
        shutil.copy2(os.path.join(SAVE, name), os.path.join(BACKUP, name))
    for name, h in sums.items():
        if sha(os.path.join(BACKUP, name)) != h:
            print(f"copy differs: {name}")
            return 1
    with open(LIST, "w", encoding="utf-8") as f:
        json.dump(sums, f, ensure_ascii=False, indent=1)
    print(f"backup: {len(sums)} files -> {BACKUP}")
    return 0


def diff():
    with open(LIST, encoding="utf-8") as f:
        want = json.load(f)
    have = scan(SAVE)
    changed = [n for n in want if n in have and have[n] != want[n]]
    missing = [n for n in want if n not in have]
    extra = [n for n in have if n not in want]
    return want, changed, missing, extra


def check():
    want, changed, missing, extra = diff()
    for tag, names in (("changed", changed), ("missing", missing), ("extra", extra)):
        for n in names:
            print(f"{tag}: {n}")
    if changed or missing or extra:
        print(f"check FAILED: {len(changed)} changed, {len(missing)} missing, {len(extra)} extra")
        return 1
    print(f"check ok: {len(want)} files as in the backup")
    return 0


def restore():
    want, changed, missing, extra = diff()
    for n in changed + missing:
        shutil.copy2(os.path.join(BACKUP, n), os.path.join(SAVE, n))
        print(f"restored: {n}")
    for n in extra:
        os.remove(os.path.join(SAVE, n))
        print(f"removed: {n}")
    return check()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    fn = {"backup": backup, "check": check, "restore": restore}.get(cmd)
    if not fn:
        print(__doc__)
        sys.exit(2)
    sys.exit(fn())
