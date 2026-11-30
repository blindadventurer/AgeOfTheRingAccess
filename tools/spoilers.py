"""What counts as a spoiler in the mod's words, shared by tools/audit_spoilers.py (finds them) and the
generators (make_guides.py, make_gates.py, make_objscripts.py strip them from the names they speak).

Player's rule 2026-11-29 (~/.claude/CLAUDE.md "No spoilers"): say only where to go and what to do now;
never what an action will cause, who or what will appear, a scene or fight to come, enemy counts, or
names of characters and bosses the player has not met yet.
"""
import re

# Characters and bosses a mission brings in on the way: English name -> the forms the texts use. A name is
# allowed where the game's own text of the objective names it (the English key found in that text).
NAMES = {
    "Balrog": ["Балрог", "Balrog"], "Shelob": ["Шелоб", "Shelob"],
    "Witch-king": ["Король-чародей", "Короля-чародея", "Witch-king", "Witch King", "Witchking"],
    "King of the Dead": ["Король мёртвых", "Короля мёртвых", "Королю мёртвых", "Королём мёртвых", "King of the Dead"],
    "Sharku": ["Шарку", "Sharku"], "Cassimir": ["Кассимир", "Cassimir", "Kassimir"], "Buradapan": ["Бурадапан", "Buradapan"],
    "Amdir": ["Амдир", "Amdir"], "Urshak": ["Уршак", "Urshak"], "Seer": ["провидец", "провидца", "Seer"],
    "Witch": ["Костяная ведьма", "Костяной ведьмы", "Костяную ведьму", "Bone Witch"],
    "Polemarch": ["Полемарх", "Polemarch"], "Wight": ["лорд-призрак", "лорда-призрака", "лорды-призраки", "Wight Lord"],
    "Hasharin": ["хашарин", "Hasharin"], "Angbor": ["Ангбор", "Angbor"], "Karna": ["Карны", "Карна", "Karna"],
    "Saruman": ["Саруман", "Saruman"], "Sauron": ["Саурон", "Sauron"], "Nazg": ["назгул", "Nazgul", "Nazgûl"],
    "Assassin": ["ассасин", "Assassin"],
}
NAME_RES = [(eng, re.compile("|".join(re.escape(f) for f in forms), re.I)) for eng, forms in NAMES.items()]

# English words of the map scripts' area and team names that tell what is coming ("Cinematic - Balrog -
# Start", "DG Attack 1 Wave A", "Village Reinforcements 2"), with the index that may follow them.
EVENT_WORDS = r"(?:Cinematic|Cine|CINE|Ambush\w*|Reinforce\w*|Spawn\w*|Boss\w*|Waves?|Duel|Arriv\w*|Appear\w*|Betray\w*|" \
              r"Attack(?:ers?|s)?|Counterattack\w*|Assault|Initial|Phase)"
EVENT_RE = re.compile(r"\b" + EVENT_WORDS + r"\b")
_EVENT_WITH_INDEX = re.compile(r"\b" + EVENT_WORDS + r"\b(?:\s+(?:\d+[A-Za-z]?|[A-Z]\b))?", re.I)


def allowed_names(shown):
    """English keys of NAMES the game's own text names."""
    low = (shown or "").lower()
    return {eng for eng in NAMES if eng.lower() in low}


def unspoil(words, shown=""):
    """A generated name with the spoiling names and event words taken out: "Balrog, Approach Bridge" ->
    "Approach Bridge", "DG Attack 1 Wave A, Swords" -> "DG, Swords". Empty when nothing is left."""
    ok = allowed_names(shown)
    out = words
    for eng, rx in NAME_RES:
        if eng not in ok:
            out = rx.sub("", out)
    out = _EVENT_WITH_INDEX.sub("", out)
    out = re.sub(r"\b(?:team\s*)?Player_?\d*\b", "", out)  # "(для teamPlayer_2)": the player's own team
    out = re.sub(r"\s+(?:of|of the|the)\s*(?=$|[,)»])", "", out)  # "Mouth of Sauron" -> "Mouth of" -> "Mouth"
    # Tidy what the cuts left: "DG  , Swords", ", Frodo", "Frodo - ", "'s Sanctum".
    out = re.sub(r"\s+", " ", out)
    out = re.sub(r"\s+([,)])", r"\1", out)
    out = re.sub(r"(^|[(«:])\s*[,\-]+\s*", r"\1", out)
    out = re.sub(r"\s*[,\-]+\s*($|[)»])", r"\1", out)
    out = re.sub(r",(\s*,)+", ",", out)
    out = re.sub(r"(^|\s)'s\b", r"\1", out)
    out = re.sub(r"\(\s*\)", "", out)
    out = re.sub(r"^(?:The|A)$|^(?:The|A)\s+(?=\()", "", out.strip(" ,-"))  # "The Bone Witch" -> ""
    out = re.sub(r"^[\d\s,]*[A-Z]?\d*$", "", out.strip())  # "Nazgul 01" -> "01" -> ""
    return out.strip(" ,-")


# What a verb says when its object's name was all spoiler ("уничтожить: Amdir" -> "уничтожить цель").
_BARE_VERBS = {"разбить отряд": "разбить отряд врагов", "разбить отряды": "разбить отряды врагов",
               "разбить": "разбить врагов", "уничтожить": "уничтожить цель", "победить в бою": "победить в бою",
               "захватить": "захватить цель", "подойти к": "подойти к цели", "разрушить": "разрушить цель"}


def clean_words(words, shown="", empty="место задания"):
    """A generated phrase ("verb: name", "name (для героя)", "дойти до места «name»") with spoilers taken
    out of its names; the verb alone when nothing of the name is left, `empty` for an emptied name."""
    m = re.match(r"^([^:«]{1,40}):\s*(.*)$", words)
    if m and not m.group(1).startswith("дойти"):
        rest = unspoil(m.group(2), shown)
        verb = m.group(1).strip()
        # A team named for its part ("Thrain Attackers", "Witchking, Attackers", "Haradrim, Wave 01"): what is
        # left would name the side it attacks ("разбить отряд: Thrain"), so the team stays nameless.
        if verb.startswith("разбить") and rest != m.group(2).strip():
            return _BARE_VERBS.get(verb, verb)
        return f"{verb}: {rest}" if rest else _BARE_VERBS.get(verb, verb)
    m = re.match(r"^(.*?)«(.*?)»(.*)$", words)
    if m:
        inner = unspoil(m.group(2), shown)
        tail = m.group(3)
        if re.match(r"^\s*\(.*\)\s*$", tail):  # "(Witch King)", "(герой Bilbo)": who walks there
            who = unspoil(tail.strip()[1:-1], shown)
            tail = f" ({who})" if who and who not in ("герой", "для") else ""
        return f"{m.group(1)}«{inner}»{tail}" if inner else f"{m.group(1).rstrip()} задания{tail}"
    m = re.match(r"^(.*?)(\s*\((?:для|вместе|все|герой)[^)]*\))$", words)
    if m:
        name = unspoil(m.group(1), shown)
        who = re.sub(r"\(для\s*\)", "", " (" + unspoil(m.group(2).strip()[1:-1], shown) + ")")  # "(для Wave 01 Orcs)"
        return (name or empty) + (who if who.strip() not in ("", "()", "(для)") else "")
    return unspoil(words, shown) or empty
