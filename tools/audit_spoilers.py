"""Spoiler audit of everything the mod says about missions (player's rule 2026-11-29, ~/.claude/CLAUDE.md).

Usage: python -I tools/audit_spoilers.py [report.txt]     (default research/spoilers-report.txt)

Rule: hints, objective texts, scanner names and walk messages say only where to go and what to do NOW,
as a sighted player would see it. Never what an action will cause, who or what will appear, a scene or
fight to come, enemy counts, or names of characters and bosses the player has not met yet.

Read (UTF-8): data/guides.ini, data/guides-auto.ini, data/stealth.ini (say/place/step/visit/name/mark
words), data/gates.txt (the words "Пока недоступно" speaks), data/objscripts.txt (the tracer's words:
"Игра ждёт", the steps it walks to), and every Russian string literal of src/*.cpp.
Not read, as not spoilers: the game's own texts (data/maptext.txt: a sighted player reads them),
src/waves.cpp (the player's own siege trial: its waves are its point), src/wotr.cpp (the strategic map:
no story), the log lines (LogLine) and comments.

Each finding: file:line, category, the words that matched, the text. A finding is accepted when
data/spoilers-ok.txt has a line "<file> | <words of the text> | <reason>" whose words occur in the
text (the file part may be "*"). Exit code 1 when anything is left.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Category -> pattern (Russian, case-insensitive). Word stems keep it short; the report shows the match.
PATTERNS = [
    ("будущее", r"(?<![а-яё])(?:появ(?:ится|ятся|ляется|ляются)|придёт|придет|придут|прибуд\w*|приплыв\w*|"
                r"прилетит|прилетят|подойд(?:ёт|ет|ут)|нападут|нападёт|нападет|выйд(?:ет|ут)|выходят|"
                r"начн(?:ётся|ется|утся)|откро(?:ется|ются)|закро(?:ется|ются)|погаснет|погаснут|"
                r"стан(?:ет|ут) (?:ваш|ваши|вашим|вашей)|вызыва\w*|вызов(?:ет|ут)|сдастся|сдадутся|убежит|сбежит|"
                r"бежит|ударит|выпуска\w*|даст|дадут|ждёт следующ\w*|окажется|превратит\w*|предаст)(?![а-яё])"),
    ("после действия", r"(?<![а-яё])(?:после (?:сцен\w*|разговор\w*|ролик\w*|этого|того|смерти|гибели|"
                       r"победы|шестого|третьего|второго|первого)|следом|последним|последней|в конце|"
                       r"за каждой|за ним\w*|за ней)(?![а-яё])"),
    ("сцена или бой", r"(?<![а-яё])(?:сцен(?!ари)\w*|ролик\w*|заставк\w*|поединок\w*|поединк\w*|бой с\b|битв\w* с\b|"
                      r"засад\w*|подкреплени\w*|босс\w*|волн\w*)(?![а-яё])"),
    ("число врагов", r"(?<![а-яё])(?:\d+|два|две|три|четыре|пять|шесть|семь|восемь|оба|обоих|обе|обеих|всех)\s+"
                     r"(?:отряд\w*|враг\w*|корабл\w*|лорд\w*|призрак\w*|орк\w*|волн\w*|групп\w*|стражник\w*|"
                     r"тролл\w*|всадник\w*|защитник\w*)(?![а-яё])"),
]

# Characters and bosses a mission brings in on the way: English name -> the forms the texts use. A mention
# is a finding unless the game's own text of that objective names them (data/maptext.txt, the objective's
# tag; "; " comment of a generated section) or data/spoilers-ok.txt accepts it.
NAMES = {
    "Balrog": ["Балрог", "Balrog"], "Shelob": ["Шелоб", "Shelob"], "Witch-king": ["Король-чародей", "Короля-чародея", "Witch-king"],
    "King of the Dead": ["Король мёртвых", "Короля мёртвых", "Королю мёртвых", "Королём мёртвых", "King of the Dead"],
    "Sharku": ["Шарку", "Sharku"], "Kassimir": ["Кассимир", "Kassimir"], "Buradapan": ["Бурадапан", "Buradapan"],
    "Amdir": ["Амдир", "Amdir"], "Urshak": ["Уршак", "Urshak"], "Seer": ["провидец", "провидца", "Seer"],
    "Witch": ["Костяная ведьма", "Костяной ведьмы", "Bone Witch"], "Polemarch": ["Полемарх", "Polemarch"],
    "Wight": ["лорд-призрак", "лорда-призрака", "Wight Lord"], "Hasharin": ["хашарин", "Hasharin"],
    "Angbor": ["Ангбор", "Angbor"], "Karna": ["Карны", "Karna"], "Saruman": ["Саруман", "Saruman"],
    "Sauron": ["Саурон", "Sauron"], "Nazg": ["назгул", "Nazgul", "Nazgûl"], "Assassin": ["ассасин", "Assassin"],
}
NAME_RE = [(eng, re.compile("|".join(re.escape(f) for f in forms), re.I)) for eng, forms in NAMES.items()]

# English event words left in area names the generators speak ("Cinematic - Balrog - Start").
EVENT_RE = re.compile(r"\b(?:Cinematic|Cine|CINE|Ambush\w*|Reinforce\w*|Spawn\w*|Boss\w*|Waves?|Duel|Arriv\w*|Appear\w*|Betray\w*)\b")

COMPILED = [(c, re.compile(p, re.I)) for c, p in PATTERNS]

DATA_KEYS = {"say", "place", "step", "visit", "name", "mark", "attack", "object", "winch", "hide", "lead", "after"}


def ok_list():
    out = []
    path = os.path.join(ROOT, "data", "spoilers-ok.txt")
    if not os.path.exists(path):
        return out
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith(";"):
            continue
        parts = [p.strip() for p in line.split("|")]
        if len(parts) >= 3 and parts[1]:
            out.append((parts[0], parts[1], parts[2]))
    return out


def find(text, shown=""):
    """shown: the game's own text of the objective the words belong to (a name it says is no spoiler)."""
    hits = []
    for cat, rx in COMPILED:
        for m in rx.finditer(text):
            hits.append((cat, m.group(0)))
    for eng, rx in NAME_RE:
        if eng.lower() in shown.lower():
            continue
        for m in rx.finditer(text):
            hits.append(("имя", m.group(0)))
    for m in EVENT_RE.finditer(text):
        hits.append(("событие", m.group(0)))
    return hits


def map_texts():
    out = {}
    path = os.path.join(ROOT, "data", "maptext.txt")
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            k, _, v = line.rstrip("\n").partition("\t")
            out[k.upper()] = v
    return out


def spoken_data(rel):
    """(line number, text) of the words a data file gives the mod to speak."""
    path = os.path.join(ROOT, rel)
    texts = map_texts()
    shown = ""
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        s = line.rstrip("\n")
        if s.startswith("[") and s.rstrip().endswith("]"):
            # A section: the game's own text of its objective ([PRE:] sections lead to one not shown yet).
            tag = s.strip()[1:-1]
            for pre in ("PRE:", "HINT:"):
                tag = tag[len(pre):] if tag.upper().startswith(pre) else tag
            shown = "" if s.upper().startswith("[PRE:") else texts.get(tag.upper(), "")
            continue
        if s.startswith("; ") and rel.endswith("guides-auto.ini") and not s.startswith("; ====="):
            shown += " " + s[2:]  # the generated sections quote the objective's text
            continue
        if not s or s.lstrip().startswith(";") or s.startswith("["):
            continue
        if rel.endswith("gates.txt"):
            if s.startswith("@"):
                continue
            parts = s.split("|")
            if len(parts) >= 3:
                yield n, parts[2].strip(), ""
            continue
        if rel.endswith("objscripts.txt"):
            # "C ... |||words": the tracer's words; "O tag = ..." and "S name" are script names.
            if s.startswith("C ") and "|||" in s:
                yield n, s.split("|||", 1)[1], ""
            continue
        m = re.match(r"\s*([a-z#]+)\s*=\s*(.*)", s)
        if not m or m.group(1) not in DATA_KEYS:
            continue
        words = m.group(2).split("|")[0] if m.group(1) != "say" else m.group(2)
        yield n, words.strip(), shown


def code_literals(rel):
    path = os.path.join(ROOT, rel)
    lit = re.compile(r'L"((?:[^"\\]|\\.)*)"')
    for n, line in enumerate(open(path, encoding="utf-8", errors="replace"), 1):
        s = line.strip()
        if s.startswith("//") or "LogLine" in s or "swprintf_s(b, L\"" in s and "log" in s.lower():
            continue
        code = line.split("//", 1)[0] if '"' not in line.split("//", 1)[0][-1:] else line
        texts = [t for t in lit.findall(code) if re.search("[А-Яа-яЁё]", t)]
        if texts:
            yield n, " ".join(texts), ""


def main():
    report = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "research", "spoilers-report.txt")
    oks = ok_list()
    used = set()
    sources = []
    for rel in ["data/guides.ini", "data/guides-auto.ini", "data/stealth.ini", "data/gates.txt", "data/objscripts.txt"]:
        if os.path.exists(os.path.join(ROOT, rel)):
            sources.append((rel, spoken_data(rel)))
    skip = {"waves.cpp", "wotr.cpp", "objects_research.cpp"}
    for f in sorted(os.listdir(os.path.join(ROOT, "src"))):
        if f.endswith(".cpp") and f not in skip:
            sources.append(("src/" + f, code_literals("src/" + f)))

    left, accepted, per_file = [], 0, {}
    for rel, gen in sources:
        for n, text, shown in gen:
            hits = find(text, shown)
            if not hits:
                continue
            ok = next((i for i, (f, w, _) in enumerate(oks) if (f == "*" or f == rel) and w in text), None)
            if ok is not None:
                accepted += 1
                used.add(ok)
                continue
            per_file[rel] = per_file.get(rel, 0) + 1
            cats = sorted({c for c, _ in hits})
            words = ", ".join(sorted({w for _, w in hits}))
            left.append(f"{rel}:{n} | {'; '.join(cats)} | {words} | {text[:300]}")

    os.makedirs(os.path.dirname(report), exist_ok=True)
    with open(report, "w", encoding="utf-8") as out:
        out.write("Spoiler audit (tools/audit_spoilers.py). Each line: file:line | category | words | text.\n")
        out.write(f"Left: {len(left)}; accepted by data/spoilers-ok.txt: {accepted}.\n")
        for rel in sorted(per_file):
            out.write(f"  {rel}: {per_file[rel]}\n")
        unused = [oks[i] for i in range(len(oks)) if i not in used]
        if unused:
            out.write(f"Unused lines of data/spoilers-ok.txt: {len(unused)}\n")
            for f, w, _ in unused:
                out.write(f"  {f} | {w}\n")
        out.write("\n")
        out.write("\n".join(left) + "\n")
    print(f"spoilers: left {len(left)}, accepted {accepted}; " +
          ", ".join(f"{k} {v}" for k, v in sorted(per_file.items())) + f" -> {report}")
    return 1 if left else 0


if __name__ == "__main__":
    sys.exit(main())
