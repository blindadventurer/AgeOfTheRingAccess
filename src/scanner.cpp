// Battle scanner. Read only (camera and clicks go through the game's own functions).
// Layouts proven by the dumps and tests of 2026-11-01 (NOTEBOOK.md "Scanner research"):
//   TheGameLogic [0xDE412C]: object list head +0xAC; Object: vtable 0x00C123D8,
//   template +0x04 (name AsciiString at template+0x64, side at +0x6C), position
//   +0x14/+0x24/+0x34, id +0x74, next +0x8C, Drawable +0x84 (object back at drawable+0xFC).
//   ThePlayerList [0xDE4928]: local player +0x10 (vtable 0x00C141BC).
//   Player: display name UnicodeString +0x38, faction +0x58, Money at +0x90 (vtable
//   0x00BF7BD8) with the amount at +0x94.
//   Owner: obj+0x31C -> +0x30 -> +0x08 = Player (team -> prototype -> player).
//   TheInGameUI [0xDE4830]: selected drawables std::list, head node pointer at +0x20
//   (nodes {next, prev, Drawable*}), selected count at +0x568, build placement +0x53C.
//   TheRadar [0xDE4AB8]: radar events from +0x2C, 0x50 bytes each (type +0, active
//   byte +4, create frame +8, die frame +0xC, world x/y/z floats +0x34/+0x38/+0x3C);
//   type 3 = under attack, unused slots hold type 11 or 0 (dumps of 2026-11-01 04:08-04:13).
//   TheMissionObjectiveTracker [0xDE8C94]: +0x10 -> list whose +4 points to 8-byte
//   entries {AsciiString tag "SCRIPT:LAObjective00", byte +4 ?, byte +5 shown, byte +6
//   completed} (Council of Elrond log 2026-11-01 04:29: "Answer Gollum's riddles" went
//   0 -> 0x100 when the riddles began; finished stories read 0x010100).
//   Targets: objects named in labels.ini (riddle answer pictures, the mod's quest
//   markers AotRDialogueDots / AotRQuestMarker) are listed even when not selectable.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <tuple>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "game.h"
#include "gamethread.h"
#include "hints.h"
#include "objtrace.h"
#include "combat.h"
#include "log.h"
#include "memory.h"
#include "menu.h"
#include "nocatch.h"
#include "objects_db.h"
#include "commands.h"
#include "roads.h"
#include "scanner.h"
#include "devserver.h"
#include "speech.h"
#include "wotr.h"
#include "strings.h"
#include "tactics.h"

bool EvilSide(const std::string& side);

namespace {

constexpr uintptr_t kTheGameLogic = 0xDE412C, kThePlayerList = 0xDE4928, kTheInGameUI = 0xDE4830;
constexpr uintptr_t kTheRadar = 0xDE4AB8, kTheObjectiveTracker = 0xDE8C94;
constexpr uint32_t kObjectVtable = 0x00C123D8, kPlayerVtable = 0x00C141BC, kMoneyVtable = 0x00BF7BD8;
constexpr uint32_t kListHead = 0xAC, kObjNext = 0x8C, kObjTemplate = 0x04, kObjId = 0x74, kObjTeam = 0x31C;
constexpr uint32_t kObjX = 0x14, kObjY = 0x24, kObjZ = 0x34, kDrawableObject = 0xFC;
constexpr uint32_t kTemplateName = 0x64, kTemplateSide = 0x6C;
constexpr uint32_t kPlayerName = 0x38, kPlayerId = 0x4C, kPlayerFaction = 0x58, kPlayerMoneyVt = 0x90, kPlayerMoney = 0x94;
constexpr uint32_t kUiSelection = 0x20, kUiSelectedCount = 0x568;
constexpr uint32_t kRadarEvents = 0x2C, kRadarEventSize = 0x50;
constexpr int kRadarEventCount = 64;
// World units per metre: Tauriel's GeometryHeight is 19.2 (tauriel.ini), a person
// about 1.9 m tall; Tauriel next to a builder read 2 m in the test of 2026-11-01.
constexpr float kUnitsPerMetre = 10.f;
// A reference that moves this far (or changes) re-sorts the list nearest first.
constexpr float kResortDistance = 300.f;

enum Category { kMine, kTargets, kOthers, kAllies, kNeutral, kEvents, kObjectives, kCategories };
const wchar_t* kCategoryNames[kCategories] = {L"мои", L"цели", L"чужие", L"союзники", L"нейтральные", L"события", L"задания"};
enum Kind { kAll, kHeroes, kUnits, kBuildings, kKinds };
const wchar_t* kKindNames[kKinds] = {L"все", L"герои", L"войска", L"постройки"};
bool HasKinds(int cat) { return cat == kMine || cat == kOthers || cat == kAllies || cat == kNeutral; }
// End pages these inside "постройки" and "войска" (the player's wish 2026-11-27), from the
// template's KindOf: 0 is "все".
enum BuildingSub { kBSAll, kBSEconomy, kBSProduction, kBSDefence, kBSOther, kBSCount };
const wchar_t* kBuildingSubNames[kBSCount] = {L"все", L"добыча", L"войска", L"оборона", L"прочие"};
enum UnitSub { kUSAll, kUSInfantry, kUSPikes, kUSArchers, kUSCavalry, kUSSiege, kUSMonsters, kUSCount };
const wchar_t* kUnitSubNames[kUSCount] = {L"все", L"пехота", L"копейщики", L"лучники", L"конница", L"осадные", L"чудовища"};
int SubCount(int kind) { return kind == kBuildings ? kBSCount : kind == kUnits ? kUSCount : 1; }
const wchar_t* SubName(int kind, int sub) {
    return kind == kBuildings ? kBuildingSubNames[sub] : kind == kUnits ? kUnitSubNames[sub] : L"все";
}

// Ids: objects use their game id; events and objectives get ids in their own ranges.
constexpr uint32_t kEventId = 0x80000000u, kObjectiveId = 0xC0000000u;

struct Entry {
    uint32_t id = 0, addr = 0, owner = 0;  // addr 0: not an object (event, objective)
    std::string tmpl, side;
    std::wstring name;
    const char* nameSource = "";
    int category = 0, kind = kUnits, soldiers = 0;
    int sub = 0;         // BuildingSub or UnitSub of its kind
    bool decor = false;  // a building that does nothing (no SCORE, no command set, no weapon): left out of other sides' lists
    bool flag = false;   // a CaptureFlag (KindOf CAPTUREFLAG): standing units by it capture the building linked to it
    bool linked = false; // KindOf LINKED_TO_FLAG (ShipWright, Inn, Outpost, Signal Fire...): taken by its flag, an attack only breaks it
    float x = 0, y = 0, z = 0;
    bool keep = false, foundation = false, placed = true;  // placed: has a map position
    bool autoWalk = false;  // labels.ini "| auto"
    bool pickup = false;    // taken by walking over it: gets a plain move order, not a right click
    bool hidden = false;    // under the shroud on a story map: in no list, AutoWalk still sees it
    bool autoPlace = false; // a place from guides-auto.ini: the scripts' chain may reach another story
    bool attack = false;    // guide's "attack =": Ctrl with the right click (a cocoon of the player's own)
    bool hide = false;      // guide's "hide =": Ctrl+End sends the selected units into it
    bool ping = false;     // event of type 0: a mission's script marked this point on the radar
    bool blocked = false;  // a target a way the mission keeps shut cuts off (gates.txt): no route goes there
    bool gateStep = false; // "сначала: ...": the place to go so that such a way opens (gates.txt "go")
    bool live = false;     // "сейчас": the step is the place the game's tracer waits for now (objtrace)
    uint32_t order = 0;  // events: creation frame (newest first); objectives: list index
    std::string group;   // targets: the open objective it serves (upper-case tag), else empty
    std::string objective;  // "сейчас" (#C) entries: the objective's tag (group is "#C" there)
    const char* shelf = "";  // targets: the subcategory for things of no objective
};

// A stealth mission's threat near the player's unit.
struct Threat {
    float x = 0, y = 0;
    std::wstring name;
};

struct Scan {
    std::vector<Entry> entries;
    uint32_t local = 0;
    int walked = 0, notInIni = 0, notSelectable = 0, soldiers = 0, civilians = 0, badOwner = 0, foundations = 0;
    int dead = 0, outside = 0;   // dying objects; objects beyond the active map border
    int rubble = 0;              // destroyed gates and walls kept as rubble (listed, "разрушено")
    bool shroudRead = false, shroudOn = false;
    int shroudW = 0, shroudH = 0, shroudPlayer = -1, ownClear = 0, ownAll = 0, shrouded = 0;
    float maxX = 0, maxY = 0;    // active border in world units (0: none known)
    std::vector<Threat> threats; // while an objective with "danger =" is open
    float danger = 0;            // its detection radius in world units
    bool idsUnique = true;
    double ms = 0;
};

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}

bool Ptr(uint32_t v) { return v >= 0x10000 && v < 0x7FFF0000; }

bool IsObject(uint32_t p) { return Ptr(p) && U32(p) == kObjectVtable; }

std::vector<uint32_t> Selection();

// Every object of the game. GameLogic keeps a two-way list: head +0xAC, tail +0xB0, object next +0x8C,
// previous +0x90 (Object::removeFromList 0x68BC64, called by the destroy loop 0x62A2C9 with gl+0xAC, gl+0xB0;
// Ghidra 2026-12-02). War of the Ring, second battle at Edoras (log 2026-12-02 02:19): the walk from the head
// went through 14 dead objects and stopped, every list but the selected Peasants stayed empty for three
// minutes, while the game ran the battle with the Citadel and the whole army. So when the walk from the head
// stops on something that is not an object, or finds few, the list is walked back from the tail and both ways
// from every selected object as well; the log says where the head walk stopped.
std::vector<uint32_t> GameObjects() {
    constexpr uint32_t kListTail = 0xB0, kObjPrev = 0x90;
    std::vector<uint32_t> out;
    uint32_t gl = U32(kTheGameLogic);
    if (!Ptr(gl)) return out;
    uint32_t p = U32(gl + kListHead);
    for (; IsObject(p) && out.size() < 20000; p = U32(p + kObjNext)) out.push_back(p);
    bool broken = p != 0 && out.size() < 20000;
    if (!broken && out.size() >= 200) return out;
    std::set<uint32_t> seen(out.begin(), out.end());
    size_t head = out.size();
    auto walk = [&](uint32_t q, uint32_t link) {
        for (int n = 0; IsObject(q) && n < 20000 && out.size() < 30000; ++n, q = U32(q + link))
            if (seen.insert(q).second) out.push_back(q);
    };
    walk(U32(gl + kListTail), kObjPrev);
    size_t tail = out.size() - head;
    for (uint32_t s : Selection()) {
        walk(s, kObjNext);
        walk(s, kObjPrev);
    }
    size_t sel = out.size() - head - tail;
    // One log line per change of the picture, not per scan.
    static std::wstring last;
    wchar_t b[260];
    swprintf_s(b, L"scanner: object list from the head %zu (stopped at %08X, first dword %08X), more from the tail %zu, "
                  L"from the selection %zu",
               head, p, Ptr(p) ? U32(p) : 0, tail, sel);
    std::wstring key = std::to_wstring(head) + L"/" + std::to_wstring(tail) + L"/" + std::to_wstring(sel > 0);
    if (key != last && (broken || tail || sel)) {
        last = key;
        LogLine(b);
    }
    return out;
}

float F32(uintptr_t a) {
    float v = 0;
    SafeRead(a, &v, 4);
    return std::isfinite(v) ? v : 0.f;
}

// UnicodeString data: {u16 refcount, u16 ?, u16 length, u16 alloc, UTF-16 chars}.
std::wstring ReadUnicodeString(uint32_t data) {
    if (!Ptr(data)) return {};
    uint16_t len = 0;
    if (!SafeRead(data + 4, &len, 2) || len == 0 || len > 64) return {};
    wchar_t buf[65];
    if (!SafeRead(data + 8, buf, len * 2)) return {};
    return std::wstring(buf, len);
}

// "WildHillTroll_Slaved" -> "Wild Hill Troll Slaved"
std::wstring CleanName(const std::string& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '_') { if (!out.empty() && out.back() != L' ') out += L' '; continue; }
        if (i > 0 && !out.empty() && isupper((unsigned char)c) && islower((unsigned char)s[i - 1]) && out.back() != L' ') out += L' ';
        out += (wchar_t)(unsigned char)c;
    }
    return out;
}

uint32_t OwnerOf(uint32_t obj) {
    uint32_t team = U32(obj + kObjTeam);
    if (!Ptr(team)) return 0;
    uint32_t proto = U32(team + 0x30);
    if (!Ptr(proto)) return 0;
    uint32_t player = U32(proto + 8);
    return Ptr(player) && U32(player) == kPlayerVtable ? player : 0;
}

void ReadPosition(uint32_t obj, float& x, float& y, float& z) {
    x = F32(obj + kObjX);
    y = F32(obj + kObjY);
    z = F32(obj + kObjZ);
}

uint32_t LocalPlayer() {
    uint32_t list = U32(kThePlayerList);
    uint32_t p = Ptr(list) ? U32(list + 0x10) : 0;
    return Ptr(p) && U32(p) == kPlayerVtable ? p : 0;
}

// Templates never move or change during a game: their names are read once.
struct TemplateInfo {
    std::string name, side;
    const ObjectInfo* info = nullptr;
};
std::map<uint32_t, TemplateInfo> g_templates;

const TemplateInfo& TemplateOf(uint32_t tmpl) {
    auto it = g_templates.find(tmpl);
    if (it != g_templates.end()) return it->second;
    TemplateInfo t;
    t.name = game::ReadAsciiString(U32(tmpl + kTemplateName));
    t.side = game::ReadAsciiString(U32(tmpl + kTemplateSide));
    t.info = ObjectsDbFind(t.name);
    return g_templates[tmpl] = t;
}

// labels.ini (next to prism.dll): "Template = words" or "Template = words | auto".
// "auto": as soon as such an object appears, the mod walks the player's hero onto it
// (the riddles in the dark give a few seconds to stand on the right picture).
struct Label {
    std::wstring words;
    bool autoWalk = false;
};
std::map<std::string, Label> g_labels;

std::string UpperA(std::string v) {
    for (auto& c : v) c = (char)toupper((unsigned char)c);
    return v;
}

void LoadLabels(const std::wstring& modDir) {
    std::ifstream f(modDir + L"\\labels.ini", std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (line.empty() || line[0] == ';' || eq == std::string::npos) continue;
        auto trim = [](std::string v) {
            size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
            return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
        };
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (key.size() > 3 && (unsigned char)key[0] == 0xEF) key = key.substr(3);  // UTF-8 BOM
        Label l;
        size_t bar = val.find('|');
        if (bar != std::string::npos) {
            l.autoWalk = trim(val.substr(bar + 1)) == "auto";
            val = trim(val.substr(0, bar));
        }
        l.words = Widen(val.c_str());
        if (!key.empty() && !val.empty()) g_labels[UpperA(key)] = l;
    }
    LogLine(L"scanner: " + std::to_wstring(g_labels.size()) + L" labels from labels.ini");
}

// guides.ini: help for objectives. [<tag>], "say = words", "place = words | x y",
// "path = <waypoint path label of the map>" (Ctrl+Shift+End walks it exactly).
struct GuidePlace {
    std::wstring words;
    float x = 0, y = 0;
    std::vector<std::string> scripts;  // upper-case: listed while one of them can still fire
    bool hand = false;  // guides.ini, stealth.ini: a person chose it, no filter by the shroud
    bool visit = false;  // "visit = words | x y": leaves the list once an own unit stood there
    bool step = false;   // "step = words | x y": a visit listed only when the steps before it are done
    // "step = words | x y | gone Template x y": done when no object of Template stands within 10 m of that
    // point (a wall of fire deleted, a crate picked up), not by a visit: a save loaded midway skips it.
    std::string goneTmpl;
    float goneX = 0, goneY = 0;
    // "once <script>": the script is active from the map's start (the .map's isActive flag), one-shot,
    // and nothing disables it, so off means fired even when the mod never saw it on: a save loaded
    // after it fired (Trollshaws' footprint clues, 2026-11-19).
    std::set<std::string> once;
    // "turn <script>": like "once" (active from the map's start, one-shot, off means done, read the same
    // after a save is loaded), but not a story chain: a later step that is done says nothing of this one.
    // Osgiliath's winches 04, 03, 01 (map flags read 2026-11-20 22:1x): turned in any order, each "Sewer
    // Gate 0N - Open" off once turned; turning back ("Close") or a failed run re-enables it. As plain
    // scripts they read live after a load (never seen on), so "цели" went back to winch 4 (test 21:55).
    std::set<std::string> turned;
    // "place = words | x y | while Template": listed only while an object of Template stands within 10 m
    // of the place (Grey Company's travel circles wait off the map until a script brings them in, and
    // are deleted once their region is done).
    std::string whileTmpl;
    // "lead = words | x y | script": where to go first when the game's path check says the next place
    // cannot be walked to (tools\make_guides.py carry_leads: a door its script opens, a scene that
    // walks the heroes in). Not listed; the route and Ctrl+End use it only on a "no path".
    float forX = 0, forY = 0;  // the place it leads to (the next "place" line)
    bool forSet = false;
};
// "mark = x y | words": a game's light at that point belongs to a later stage. It leaves the top of
// "цели" for the story shelf under these words (Lothlorien: Galadriel's light shines from the first
// minute, and the walk to it ends at a wall, 2026-11-07 01:23).
struct GuideMark {
    float x = 0, y = 0;
    std::wstring words;
};
struct GuideObject {
    std::string tmpl;  // upper-case template: every object of it serves the objective
    std::wstring words;
    bool attack = false;  // "attack = Template | words": the player's own object, freed by a force attack
    bool hide = false;    // "hide = Template | words": a hiding place, Ctrl+End sends the game's enter order
    // "attack = Template | words | x y; x y; ...": the objects stand at these points and must go in this
    // order (walls open one passage each). Only the first one still standing is listed, as "words N из M".
    std::vector<std::pair<float, float>> order;
};
// "name = Template | x y | words": the object of the guide's template standing within 10 m of that point
// is called so (one bush of fifteen is the one the story waits for).
struct GuideName {
    std::string tmpl;
    float x = 0, y = 0;
    std::wstring words;
    // "skip = Template | x y": that one is left out of the lists (Rath Dinen's "Weed 10", which no script counts,
    // was the nearest moss and so the "сейчас" step, 2026-11-27 19:18).
    bool skip = false;
};
struct Guide {
    std::wstring say;
    std::vector<GuideName> names;
    std::vector<GuidePlace> places;
    std::vector<GuidePlace> leads;  // "lead =": see GuidePlace::forX
    std::string after;     // [HINT:...] guides: also active once this objective is done
    std::string path;      // hand-written (guides.ini): walked at once
    std::string autoPath;  // found by tools\make_guides.py: walked when move orders stall
    float autoX = 0, autoY = 0;  // the place it was found for ("autopath = label | x y")
    bool autoPlaced = false;
    std::vector<GuideObject> objects;  // "object = Template | words": characters, pick-ups
    std::vector<GuideMark> marks;      // lights of a later stage
    float danger = 0;                  // "danger = metres": enemies notice within this distance
    std::set<std::string> threats;     // "threat = Template": enemies the sides do not show
};
std::map<std::string, Guide> g_guides;  // upper-case objective tag -> guide
// "winch = x y | script" (any section): the winch standing there is turned only while the script
// is active. Osgiliath's sewer winches 2026-11-20: "Sewer Gate 0N - Open" waits for the winch's
// Upgrade_MiniHordeLvl3 (granted by the Lua OsgiliathDoorOpen), then "Sewer Gate - Disable" hands
// the winch back to Player_1 after 6 s, open: a press then would close the gate.
// Optional trap parts (Osgiliath's winch 02, map scripts read 2026-11-20 21:3x): turning it shuts grate
// 03A, so whoever stands in "Area - Sewer - Trapped" (the east canal north of 03A) is shut in; the map
// only plays lines ("Frodo: I'm trapped here!", test 21:03). Its "Sewer Gate 02 - Close" (the winch
// turned back, Upgrade_MiniHordeLvl2) opens 03A again and re-enables "Sewer Gate 02 - Open".
//   "| trap <script>"  the script active while the winch is open (Close)
//   "| stand x y"      where a unit must stand for the winch to be ours ("Area - Sewer Lever 02")
//   "| out x y"        where the shut-in units walk once 03A is open (south of 03A, north of 02A)
//   "| poly x y; ..."  the trap's outline ("Area - Sewer - Trapped")
struct WinchRule {
    float x = 0, y = 0;
    std::string script;      // upper case
    std::string trapScript;  // upper case, empty: no trap
    float standX = 0, standY = 0, outX = 0, outY = 0;
    std::vector<std::pair<float, float>> poly;
};
std::vector<std::pair<float, float>> ParsePoints(const std::string& v);
std::vector<WinchRule> g_winches;
std::set<std::string> g_visited;         // "visit" places an own unit has stood at, by "x,y"
std::set<uint32_t> g_pingsSeen;          // radar pings of type 0 already looked at
std::map<uint32_t, DWORD> g_pingTick;    // ping -> when it was first seen, not the ones of a loaded game

// guides.ini is written by hand; guides-auto.ini is generated from the maps' scripts
// (tools\make_guides.py) and only adds objectives guides.ini does not cover.
void LoadGuides(const std::wstring& path, bool onlyNew) {
    std::ifstream f(path, std::ios::binary);
    std::string line;
    Guide* cur = nullptr;
    std::set<std::string> before;
    for (const auto& g : g_guides) before.insert(g.first);
    Guide skipped;
    auto trim = [](std::string v) {
        size_t a = v.find_first_not_of(" \t\r"), b = v.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
    };
    int places = 0;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.size() >= 3 && (unsigned char)line[0] == 0xEF) line = trim(line.substr(3));  // UTF-8 BOM
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[' && line.back() == ']') {
            std::string tag = UpperA(trim(line.substr(1, line.size() - 2)));
            cur = onlyNew && before.count(tag) ? &skipped : &g_guides[tag];
            continue;
        }
        size_t eq = line.find('=');
        if (!cur || eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (key == "say") {
            cur->say = Widen(val.c_str());
        } else if (key == "path") {
            cur->path = val;
        } else if (key == "autopath") {
            size_t bar = val.find('|');
            cur->autoPath = trim(val.substr(0, bar));
            cur->autoPlaced = bar != std::string::npos &&
                              sscanf_s(val.c_str() + bar + 1, "%f %f", &cur->autoX, &cur->autoY) == 2;
        } else if (key == "after") {
            cur->after = UpperA(val);
        } else if (key == "mark") {
            size_t bar = val.find('|');
            GuideMark gm;
            if (bar == std::string::npos || sscanf_s(val.c_str(), "%f %f", &gm.x, &gm.y) != 2) continue;
            gm.words = Widen(trim(val.substr(bar + 1)).c_str());
            cur->marks.push_back(gm);
        } else if (key == "place" || key == "visit" || key == "step" || key == "lead") {
            size_t bar = val.find('|');
            if (bar == std::string::npos) continue;
            GuidePlace gp;
            gp.hand = !onlyNew;
            gp.visit = key == "visit" || key == "step";
            gp.step = key == "step";
            gp.words = Widen(trim(val.substr(0, bar)).c_str());
            size_t bar2 = val.find('|', bar + 1);
            char goneT[128] = "";
            if (gp.step && bar2 != std::string::npos &&
                sscanf_s(val.c_str() + bar2 + 1, " gone %127s %f %f", goneT, (unsigned)sizeof goneT, &gp.goneX, &gp.goneY) == 3) {
                gp.goneTmpl = UpperA(goneT);
                bar2 = std::string::npos;
            }
            if (bar2 != std::string::npos) {
                std::stringstream names(val.substr(bar2 + 1));
                for (std::string n; std::getline(names, n, ';');) {
                    n = trim(n);
                    if (n.compare(0, 6, "while ") == 0) gp.whileTmpl = UpperA(trim(n.substr(6)));
                    else if (n.compare(0, 5, "once ") == 0) {
                        gp.scripts.push_back(UpperA(trim(n.substr(5))));
                        gp.once.insert(gp.scripts.back());
                    } else if (n.compare(0, 5, "turn ") == 0) {
                        gp.scripts.push_back(UpperA(trim(n.substr(5))));
                        gp.turned.insert(gp.scripts.back());
                    } else if (!n.empty()) gp.scripts.push_back(UpperA(n));
                }
            }
            // A step with a script is done when the script fires, not when a unit stands there: the
            // Barrows lever stands 9 m from its tomb, so the fight at the tomb would have passed it.
            if (gp.step && !gp.scripts.empty()) gp.visit = false;
            if (sscanf_s(val.c_str() + bar + 1, "%f %f", &gp.x, &gp.y) != 2) continue;
            if (key == "lead") {
                cur->leads.push_back(gp);
                continue;
            }
            for (GuidePlace& l : cur->leads)
                if (!l.forSet) l.forX = gp.x, l.forY = gp.y, l.forSet = true;
            cur->places.push_back(gp);
            ++places;
        } else if (key == "object" || key == "attack" || key == "hide") {
            size_t bar = val.find('|');
            GuideObject go;
            go.attack = key == "attack";
            go.hide = key == "hide";
            go.tmpl = UpperA(trim(val.substr(0, bar)));
            size_t bar2 = bar == std::string::npos ? bar : val.find('|', bar + 1);
            if (bar != std::string::npos)
                go.words = Widen(trim(val.substr(bar + 1, bar2 == std::string::npos ? bar2 : bar2 - bar - 1)).c_str());
            if (bar2 != std::string::npos) {
                std::stringstream points(val.substr(bar2 + 1));
                for (std::string pt; std::getline(points, pt, ';');) {
                    float x = 0, y = 0;
                    if (sscanf_s(pt.c_str(), "%f %f", &x, &y) == 2) go.order.push_back({x, y});
                }
            }
            cur->objects.push_back(go);
        } else if (key == "name" || key == "skip") {
            size_t bar = val.find('|'), bar2 = bar == std::string::npos ? bar : val.find('|', bar + 1);
            GuideName gn;
            gn.skip = key == "skip";
            if (bar == std::string::npos || (!gn.skip && bar2 == std::string::npos) ||
                sscanf_s(val.c_str() + bar + 1, "%f %f", &gn.x, &gn.y) != 2)
                continue;
            gn.tmpl = UpperA(trim(val.substr(0, bar)));
            if (!gn.skip) gn.words = Widen(trim(val.substr(bar2 + 1)).c_str());
            cur->names.push_back(gn);
        } else if (key == "winch") {
            size_t bar = val.find('|');
            WinchRule wr;
            if (bar == std::string::npos || sscanf_s(val.c_str(), "%f %f", &wr.x, &wr.y) != 2) continue;
            std::vector<std::string> parts;
            std::stringstream ps(val.substr(bar + 1));
            for (std::string part; std::getline(ps, part, '|');) parts.push_back(trim(part));
            if (parts.empty()) continue;
            wr.script = UpperA(parts[0]);
            for (size_t i = 1; i < parts.size(); ++i) {
                const std::string& p = parts[i];
                if (p.compare(0, 5, "trap ") == 0) wr.trapScript = UpperA(trim(p.substr(5)));
                else if (p.compare(0, 6, "stand ") == 0) sscanf_s(p.c_str() + 6, "%f %f", &wr.standX, &wr.standY);
                else if (p.compare(0, 4, "out ") == 0) sscanf_s(p.c_str() + 4, "%f %f", &wr.outX, &wr.outY);
                else if (p.compare(0, 5, "poly ") == 0) wr.poly = ParsePoints(p.substr(5));
            }
            g_winches.push_back(wr);
        } else if (key == "danger") {
            cur->danger = (float)atof(val.c_str());
        } else if (key == "threat") {
            cur->threats.insert(UpperA(val));
        }
    }
    LogLine(L"scanner: " + path + L": " + std::to_wstring(places) + L" places; " + std::to_wstring(g_guides.size()) +
            L" objective guides in all");
}

// Mission objectives from the tracker (the map.ini list, in its order).
struct Objective {
    int index = 0;
    std::string tag;
    uint32_t state = 0;
    bool shown = false, done = false;
};

std::vector<Objective> ReadObjectives() {
    std::vector<Objective> out;
    uint32_t tracker = U32(kTheObjectiveTracker);
    uint32_t list = Ptr(tracker) ? U32(tracker + 0x10) : 0;
    uint32_t begin = Ptr(list) ? U32(list + 4) : 0, end = Ptr(list) ? U32(list + 8) : 0;
    int count = Ptr(begin) && end > begin && end - begin <= 64 * 8 ? (int)((end - begin) / 8) : 0;
    for (int i = 0; i < count; ++i) {
        Objective o;
        o.index = i;
        o.tag = game::ReadAsciiString(U32(begin + i * 8));
        o.state = U32(begin + i * 8 + 4);
        o.shown = ((o.state >> 8) & 0xFF) != 0;
        o.done = ((o.state >> 16) & 0xFF) != 0;
        if (!o.tag.empty()) out.push_back(o);
    }
    return out;
}

std::wstring ObjectiveText(const std::string& tag) {
    std::wstring t = LookupStr(tag);
    return t.empty() ? Widen(tag.c_str()) : t;
}

// The game's own script table: a one-shot script clears its active byte when it fires, so a
// trigger that has done its work drops out of the lists by itself. Disassembly: TheSidesList
// [0xDE77A0] +0x3C side count, side i = list + 0x40 + i * 0x60 (0x602F20), its ScriptList at
// side + 8 (0x604986). Scripts: findScript 0x7B72EC, table object at list +0x2C, entries begin
// list +0x38, end +0x3C, stride 0x14; entry +8 AsciiString key, +0x10 value, Script = value + 4,
// active byte Script +0x40 (ENABLE_SCRIPT 0x604ADD). The side table is PROVEN by nocatch's log
// (538 scripts, the map's count, 2026-11-07); until 2026-11-08 this read the GROUP table (list
// +0x18/+0x1C, active +0xC) and saw 47 names, so nearly every place counted as live.
// A script inactive at the start is often enabled later by the story (429 of 1214 place scripts
// in the maps, scratch placeflags.py), so a place goes only once its script was seen active and
// then inactive in this battle: it fired.
constexpr uintptr_t kTheSidesList = 0xDE77A0;
std::map<std::string, uint32_t> g_scriptTable;  // upper-case name -> Script
std::set<uint32_t> g_scriptSeenOn;              // Scripts seen active in this battle
bool g_scriptTableRead = false;
uint32_t g_scriptStamp = 0;

uint32_t ScriptTablesStamp() {
    uint32_t sides = U32(kTheSidesList), stamp = 0;
    int count = Ptr(sides) ? (int)U32(sides + 0x3C) : 0;
    for (int i = 0; i < count && i < 32; ++i) stamp = stamp * 31 + U32(sides + 0x40 + i * 0x60 + 8 + 0x38);
    return stamp;
}

void ReadScriptTable() {
    g_scriptTableRead = true;
    g_scriptTable.clear();
    g_scriptSeenOn.clear();
    g_scriptStamp = ScriptTablesStamp();
    uint32_t sides = U32(kTheSidesList);
    int count = Ptr(sides) ? (int)U32(sides + 0x3C) : 0;
    int active = 0, entries = 0, noValue = 0, unread = 0, noName = 0, twice = 0;
    std::wstring sample;
    for (int i = 0; i < count && i < 32; ++i) {
        uint32_t list = sides + 0x40 + i * 0x60 + 8;
        uint32_t begin = U32(list + 0x38), end = U32(list + 0x3C);
        if (!Ptr(begin) || end <= begin || (end - begin) / 0x14 > 20000) continue;
        for (uint32_t e = begin; e < end; e += 0x14) {
            ++entries;
            uint32_t value = U32(e + 0x10);
            uint8_t on = 0;
            if (!Ptr(value)) { ++noValue; continue; }
            if (!SafeRead(value + 4 + 0x40, &on, 1)) { ++unread; continue; }
            std::string name = game::ReadAsciiString(U32(e + 8));
            if (name.empty()) {
                // Diagnosis (2026-11-14): nocatch counts ~1000 entries where this kept ~100 names.
                if (++noName <= 3) {
                    wchar_t s[90];
                    swprintf_s(s, L" [%08X: %08X %08X %08X %08X %08X]", e, U32(e), U32(e + 4), U32(e + 8), U32(e + 12),
                               U32(e + 16));
                    sample += s;
                }
                continue;
            }
            twice += g_scriptTable.count(UpperA(name)) ? 1 : 0;
            g_scriptTable[UpperA(name)] = value + 4;
            // Some map scripts end in a space ("PS Cirith - Straggler ", "Scouts - Reached Anborn "); the
            // guides trim their names, so 22 places of Cirith Ungol, the Fords, Ithilien and the Scouring
            // never left the lists (audit 2026-11-27 night). The trimmed name finds it too; the tracer
            // keeps the exact one (objscripts.txt holds the space).
            size_t keep = name.find_last_not_of(' ');
            if (keep != std::string::npos && keep + 1 < name.size()) {
                std::string trimmed = UpperA(name.substr(0, keep + 1));
                if (!g_scriptTable.count(trimmed)) g_scriptTable[trimmed] = value + 4;
            }
            if (on) ++active, g_scriptSeenOn.insert(value + 4);
        }
    }
    wchar_t b[220];
    swprintf_s(b, L"scripts: %d sides, %zu scripts, %d active; %d entries: %d no value, %d unread, %d no name, %d names twice",
               count, g_scriptTable.size(), active, entries, noValue, unread, noName, twice);
    LogLine(b + sample);
}

// Every script of the table seen active, read in the background (ScannerTick, 5 times a second; memory
// reads only, no game-thread job). Audit 3, 2026-11-27: "seen on" was filled only when a place or a lead
// was looked at, and the tracer's only on a key press, so a script the story enabled and fired between
// two presses (a door's, a cinematic's end) never read as fired: its lead stayed "live" and the tracer
// walked back into its conditions.
void SweepScriptsSeenOn() {
    if (!g_scriptTableRead || ScriptTablesStamp() != g_scriptStamp) ReadScriptTable();
    for (const auto& kv : g_scriptTable) {
        uint8_t on = 0;
        if (SafeRead(kv.second + 0x40, &on, 1) && on) g_scriptSeenOn.insert(kv.second);
    }
}

// False only when every known script of the place was seen active in this battle and is off now.
bool AnyScriptLive(const std::vector<std::string>& names) {
    if (names.empty()) return true;
    if (!g_scriptTableRead || ScriptTablesStamp() != g_scriptStamp) ReadScriptTable();
    bool known = false;
    for (const std::string& n : names) {
        auto it = g_scriptTable.find(n);
        if (it == g_scriptTable.end()) continue;
        known = true;
        uint8_t on = 0;
        if (!SafeRead(it->second + 0x40, &on, 1)) return true;
        if (on) { g_scriptSeenOn.insert(it->second); return true; }
        // Not enabled yet, or fired before we looked; a script active from the map's start and one-shot
        // (objscripts.txt "| once") that is off has fired. Audit 3, 2026-11-27: "Speech, Fountain Guard1" came
        // back into "сейчас" after a hot reload, though Pippin had heard it at 17:32.
        if (!g_scriptSeenOn.count(it->second) && !ObjTraceIsOnce(n)) return true;
    }
    if (known) {
        static std::set<std::string> said;
        if (said.insert(names[0]).second) LogLine(L"scripts: place done, its script fired: " + Widen(names[0].c_str()));
    }
    return !known;
}

// A "once" script of a guide place that is off now: it fired, before or after a save was loaded.
bool OnceScriptFired(const std::set<std::string>& once) {
    if (once.empty()) return false;
    if (!g_scriptTableRead || ScriptTablesStamp() != g_scriptStamp) ReadScriptTable();
    for (const std::string& n : once) {
        auto it = g_scriptTable.find(n);
        uint8_t on = 1;
        if (it == g_scriptTable.end() || !SafeRead(it->second + 0x40, &on, 1)) continue;
        if (!on) {
            static std::set<std::string> said;
            if (said.insert(n).second) LogLine(L"scripts: place done, once-script off: " + Widen(n.c_str()));
            return true;
        }
    }
    return false;
}

// Markers that stand over someone: the scanner adds the nearest named thing.
bool IsMarker(const std::string& tmpl) {
    std::string u = UpperA(tmpl);
    return u == "AOTRDIALOGUEDOTS" || u == "AOTRQUESTMARKER" || u == "AOTRQUESTHANDIN" || u.rfind("INGAMEMARKER", 0) == 0;
}

// Soldiers of a horde: the object field that points to the horde holding it
// (Zero Hour's Object::m_containedBy). Its offset is found in game, once per battle:
// the field of the units' memory that most often points to a HORDE object. The INI
// test (InitialPayload names) missed MordorFighter1/MordorFighter2 in the Last
// Alliance mission (1771 "others", 2026-11-01 04:06), so this one comes first.
int g_containOffset = -1;
DWORD g_containTried = 0;

void CalibrateContainment(const std::vector<std::pair<uint32_t, const TemplateInfo*>>& all,
                          const std::set<uint32_t>& hordes) {
    if (hordes.empty() || GetTickCount() - g_containTried < 10000) return;
    g_containTried = GetTickCount();
    std::map<int, int> hits;
    int candidates = 0;
    static uint32_t buf[0x500 / 4];
    for (const auto& o : all) {
        const ObjectInfo* info = o.second->info;
        if (!info || !info->Has("SELECTABLE") || info->Has("HORDE") || info->Has("HERO") || info->Has("STRUCTURE"))
            continue;
        if (++candidates > 1500) break;
        if (!SafeRead(o.first + 0x40, buf, 0x4C0)) continue;
        for (int i = 0; i < 0x4C0 / 4; ++i)
            if (hordes.count(buf[i])) hits[0x40 + i * 4]++;
    }
    int best = -1, bestHits = 0, second = 0;
    for (const auto& h : hits) {
        if (h.second > bestHits) { second = bestHits; bestHits = h.second; best = h.first; }
        else if (h.second > second) second = h.second;
    }
    wchar_t b[200];
    swprintf_s(b, L"scanner: horde membership field: %d candidates, %zu hordes, best obj+0x%X with %d hits, next %d",
               candidates, hordes.size(), best, bestHits, second);
    LogLine(b);
    if (best >= 0 && bestHits >= 5 && bestHits >= 2 * second) g_containOffset = best;
}

// The active map border. Campaign maps hold several stories; scripts switch the playable
// area with MAP_SWITCH_BORDER (handler 0x7BCE69 -> TerrainLogic::setActiveBoundary 0x680E15,
// disassembly 2026-11-01): TheTerrainLogic [0xDE4690] +0x30/+0x34 vector of {int x, int y}
// sizes in cells (8 bytes each), +0x3C the active index. The area is (0, 0)-(x * 10, y * 10):
// Council of Elrond's borders match the map file (border 2 = 199 x 162 for Bilbo's cave,
// border 3 = 543 x 203 for Gladden Fields, Rivendell lies beyond both).
constexpr uintptr_t kTheTerrainLogic = 0xDE4690;
constexpr uint32_t kBoundsBegin = 0x30, kBoundsEnd = 0x34, kBoundsActive = 0x3C;

bool ActiveBorder(float& maxX, float& maxY) {
    uint32_t tl = U32(kTheTerrainLogic);
    if (!Ptr(tl)) return false;
    uint32_t b = U32(tl + kBoundsBegin), e = U32(tl + kBoundsEnd);
    int32_t i = (int32_t)U32(tl + kBoundsActive);
    if (!Ptr(b) || e < b || (e - b) / 8 > 64 || i < 0 || (uint32_t)i >= (e - b) / 8) return false;
    int32_t xy[2] = {};
    if (!SafeRead(b + 8 * i, xy, sizeof xy) || xy[0] <= 0 || xy[1] <= 0) return false;
    maxX = xy[0] * 10.f;
    maxY = xy[1] * 10.f;
    return true;
}

// Object::isEffectivelyDead: bit 0 of the byte at obj+0x458 (ScriptConditions'
// NAMED_DYING check 0x7E4A31, disassembly 2026-11-01). Dying units stay in the object list
// until their death animation ends.
constexpr uint32_t kObjPrivateStatus = 0x458;

bool Dead(uint32_t obj) {
    uint8_t b = 0;
    return SafeRead(obj + kObjPrivateStatus, &b, 1) && (b & 1);
}

// The map's black cover. The active border is a rectangle from the map's corner, so it holds other
// stories' parts of the map (Gladden Fields' border also holds Gollum's cave). What separates
// episodes is the shroud: scripts call MAP_SHROUD_ALL on 52 of 62 campaign maps at a story's start.
// TheShroudManager [0xDE4358] (ctor 0xB4DA80), its implementation at +0x10; Worldbuilder's
// ShroudManagerImpl::GetShroudStatusForPlayer, the same offsets in game.dat 0xB4E390, 0xB4E420:
// +4, +8 map origin, +0x20 cells per unit, +0x24, +0x28 cells across and down, +0x2C cells of 0xA8
// bytes. ShroudManagerCell::GetShroudStatusForPlayer 0xB4E2E0: word at cell + 4 + player * 8:
// 0xFFFF never seen or shrouded again, 0 fogged, else clear.
constexpr uintptr_t kTheShroudManager = 0xDE4358;
constexpr float kThisStoryReach = 1000.f;  // 100 m
struct ShroudMap {
    float ox = 0, oy = 0, inv = 0;
    int32_t w = 0, h = 0;
    uint32_t cells = 0;
    int player = -1;
};

bool ReadShroud(uint32_t local, ShroudMap& m) {
    uint32_t mgr = U32(kTheShroudManager), list = U32(kThePlayerList);
    if (!Ptr(mgr) || !Ptr(list) || !local) return false;
    for (int i = 0; i < 20; ++i)
        if (U32(list + 0x18 + i * 4) == local) m.player = i;
    if (m.player < 0) return false;
    for (uint32_t impl : {U32(mgr + 0x10), mgr}) {
        if (!Ptr(impl)) continue;
        float size = F32(impl + 0x1C);
        m.inv = F32(impl + 0x20);
        m.w = (int32_t)U32(impl + 0x24);
        m.h = (int32_t)U32(impl + 0x28);
        m.cells = U32(impl + 0x2C);
        if (size <= 0 || std::fabs(size * m.inv - 1.f) > 0.01f || m.w <= 0 || m.h <= 0 || m.w > 5000 || m.h > 5000 || !Ptr(m.cells))
            continue;
        m.ox = F32(impl + 4);
        m.oy = F32(impl + 8);
        return true;
    }
    return false;
}

// 0 clear, 1 fogged, 2 shrouded, -1 off the table.
int ShroudAt(const ShroudMap& m, float x, float y) {
    int cx = (int)std::floor((x - m.ox) * m.inv), cy = (int)std::floor((y - m.oy) * m.inv);
    if (cx < 0 || cy < 0 || cx >= m.w || cy >= m.h) return -1;
    uint16_t w = 0;
    if (!SafeRead(m.cells + (uint32_t)(cy * m.w + cx) * 0xA8 + 4 + m.player * 8, &w, 2)) return -1;
    return w == 0xFFFF ? 2 : w == 0 ? 1 : 0;
}

// Log line for checking the two filters: every boundary with the active index, and the
// byte obj+0x458 counted over SELECTABLE objects (the first live test, 2026-11-01 08:14,
// read the border as 6000 x 6000 and counted 1675 of 2672 objects as dying).
void LogFilterDiagnostics();
void MarkShutWays(Scan& s, const std::vector<Objective>& objectives);

void AddCurrentSteps(Scan& s, const std::vector<Objective>& objectives);
bool HasLeadNear(float x, float y);
int PlaceReachable(const Scan& s, float x, float y);
uint32_t PathUnit(const Scan& s);
void PrefetchReachable(const Scan& s, const std::vector<std::pair<float, float>>& points);
const GuidePlace* LeadFor(uint32_t unit, float x, float y, float z);
std::vector<uint32_t> Selection();

// steps: also mark the shut ways and build "сейчас" (MarkShutWays, AddCurrentSteps). Only the lists the
// player browses need them; they ask the game's path check and the tracer (game-thread jobs). Audit
// 2026-11-27 night: every background scan (health once a second, markers and pick-ups twice, the
// culvert guard, tactics) built them, so the scan took 50-70 ms instead of 22 in Lighting the Beacons
// and the idle game logged a path check every second.
Scan RunScan(bool steps = false) {
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    Scan s;
    if (!ActiveBorder(s.maxX, s.maxY)) s.maxX = s.maxY = 0;
    auto outside = [&s](float x, float y) {
        return s.maxX > 0 && (x < -50.f || y < -50.f || x > s.maxX + 50.f || y > s.maxY + 50.f);
    };
    s.local = LocalPlayer();
    std::vector<Objective> objectives = ReadObjectives();
    // Objects the open objectives name, and the threats of a stealth objective.
    std::map<std::string, std::pair<std::string, const GuideObject*>> wanted;
    std::set<std::string> forced;
    std::set<std::string> threatTemplates;
    for (const Objective& o : objectives) {
        if (!o.shown || o.done) continue;
        auto g = g_guides.find(UpperA(o.tag));
        if (g == g_guides.end()) continue;
        for (const GuideObject& go : g->second.objects) {
            wanted.insert({go.tmpl, {g->first, &go}});
            if (go.attack) forced.insert(go.tmpl);
        }
        s.danger = (std::max)(s.danger, g->second.danger * kUnitsPerMetre);
        threatTemplates.insert(g->second.threats.begin(), g->second.threats.end());
    }
    uint32_t localEvil = EvilSide(game::ReadAsciiString(s.local ? U32(s.local + kPlayerFaction) : 0));
    // Mission scripts keep friendly towns on a side of their own: Rivendell's towers belong to
    // PlyrCivilian (map sp good rivendell), enemies to PlyrCreeps. Skirmish sides are Player_N.
    std::map<uint32_t, bool> scriptedSide;
    auto scripted = [&scriptedSide](uint32_t owner) {
        auto it = scriptedSide.find(owner);
        if (it != scriptedSide.end()) return it->second;
        std::string name = owner ? game::ReadAsciiString(U32(owner + kPlayerId)) : std::string();
        bool yes = name.rfind("Plyr", 0) == 0 && name != "PlyrCreeps";
        scriptedSide[owner] = yes;
        return yes;
    };
    std::vector<std::pair<uint32_t, const TemplateInfo*>> all;
    std::set<uint32_t> hordes;
    for (uint32_t p : GameObjects()) {
        ++s.walked;
        uint32_t tmpl = U32(p + kObjTemplate);
        if (!Ptr(tmpl)) continue;
        const TemplateInfo& ti = TemplateOf(tmpl);
        all.push_back({p, &ti});
        if (ti.info && ti.info->Has("HORDE")) hordes.insert(p);
    }
    if (g_containOffset < 0) CalibrateContainment(all, hordes);
    std::map<uint32_t, int> squad;  // horde -> soldiers inside
    std::set<uint32_t> ids;
    for (const auto& o : all) {
        uint32_t p = o.first;
        const TemplateInfo& ti = *o.second;
        const ObjectInfo* info = ti.info;
        // Labelled objects are checked first: the dead bit is set on 1001 of 1348 objects in
        // the Shire, scenery and (HYPOTHESIS) the quest markers, which have no real body.
        auto label = g_labels.find(UpperA(ti.name));
        std::string upper = UpperA(ti.name);
        auto want = wanted.find(upper);
        // A gate lever: DwarfWaystone is INERT scenery in the base INI (TDHdwarfprops.ini), but the
        // map.ini of Grey Company, Paths of the Dead and Dale makes it SELECTABLE with
        // CastleGateCommandSet; a script hands it to Player_1 by the lever (NAMED_TRANSFER_OWNERSHIP_PLAYER).
        // The scanner reads the base INI only, so it dropped the lever as unselectable (log 2026-11-19
        // 01:11:53: Ю at the lever selected Elladan). Kept while the local player owns it.
        bool lever = upper == "DWARFWAYSTONE" && s.local && OwnerOf(p) == s.local;
        if (s.danger > 0 && !Dead(p)) {
            bool enemy = threatTemplates.count(upper) != 0;
            if (!enemy && info && info->Has("SELECTABLE") && !info->Has("STRUCTURE") && OwnerOf(p) != s.local)
                enemy = (uint32_t)EvilSide(ti.side) != localEvil;
            if (enemy) {
                Threat t;
                float z;
                ReadPosition(p, t.x, t.y, z);
                t.name = info && !info->displayName.empty() ? info->displayName : Widen(ti.name.c_str());
                s.threats.push_back(t);
            }
        }
        // Pick-ups wait in a store off the map until a script brings them (Party's notes, Shelob's
        // torches, Durin's axe): they are not there yet.
        bool crate = info && info->Has("CRATE");
        bool stored = false;
        // map.ini crates are not in the object list: the guide's words say what they are.
        if (crate || (want != wanted.end() && want->second.second->words.rfind(L"предмет", 0) == 0)) {
            float x, y, z;
            ReadPosition(p, x, y, z);
            stored = outside(x, y);
        }
        // Fires are invisible helper objects, maybe with the dead bit of scenery (HYPOTHESIS, none
        // was read yet); a fire put out leaves the object list.
        if (want != wanted.end() && !stored && (!Dead(p) || upper.find("PARTICLESYSPROXY") != std::string::npos)) {
            // A second entry: the unit stays in its own category too.
            Entry e;
            e.addr = p;
            e.tmpl = ti.name;
            e.side = ti.side;
            e.id = U32(p + kObjId) | 0x40000000u;
            e.owner = OwnerOf(p);
            e.name = !want->second.second->words.empty() ? want->second.second->words
                     : info && !info->displayName.empty() ? info->displayName : Widen(ti.name.c_str());
            if (crate && want->second.second->words.empty()) e.name = L"предмет: " + e.name;
            e.pickup = crate || e.name.rfind(L"предмет", 0) == 0;  // map.ini crates are not in the object list
            e.attack = forced.count(upper) != 0;
            e.hide = want->second.second->hide;
            e.nameSource = "guides.ini";
            e.category = kTargets;
            e.kind = kAll;
            e.group = want->second.first;
            ReadPosition(p, e.x, e.y, e.z);
            s.entries.push_back(e);
        }
        // A destroyed gate or wall keeps its object as rubble (KeepObjectDie "IWantRubble",
        // SelfRepairFromRubbleLoop: RBHelmsDeepGateDoorBig and 36 other gates of the mod's INI),
        // dead bit set, and can be rebuilt: it stays in the lists (player 2026-11-15: a destroyed
        // gate left the scanner and could not be repaired).
        bool rubble = Dead(p) && info && info->Has("STRUCTURE") && info->Has("SELECTABLE");
        if (label == g_labels.end() && Dead(p) && !rubble && !lever) { ++s.dead; continue; }
        {
            float x, y, z;
            ReadPosition(p, x, y, z);
            if (outside(x, y)) { ++s.outside; continue; }
        }
        if (label != g_labels.end()) {
            Entry e;
            e.addr = p;
            e.tmpl = ti.name;
            e.side = ti.side;
            e.id = U32(p + kObjId);
            e.owner = OwnerOf(p);
            e.name = label->second.words;
            e.autoWalk = label->second.autoWalk;
            e.nameSource = "labels.ini";
            e.category = kTargets;
            e.kind = kAll;
            e.shelf = upper == "AOTRDIALOGUEDOTS" ? "#T" : upper.rfind("INGAMEMARKER", 0) == 0 ? "#G" : "#M";
            ReadPosition(p, e.x, e.y, e.z);
            s.entries.push_back(e);
            continue;
        }
        if (!info) { ++s.notInIni; continue; }
        // Pick-ups (crate.ini: athelas, treasures, palantir shards, Balin's axe, brandy...):
        // side Civilian and often found only by eye.
        if (info->Has("CRATE")) {
            if (want != wanted.end()) continue;  // already listed under its objective
            Entry e;
            e.pickup = true;
            e.addr = p;
            e.tmpl = ti.name;
            e.side = ti.side;
            e.id = U32(p + kObjId);
            e.name = L"предмет: " + (info->displayName.empty() ? CleanName(ti.name) : info->displayName);
            e.nameSource = "crate";
            e.shelf = "#I";
            e.category = kTargets;
            e.kind = kAll;
            ReadPosition(p, e.x, e.y, e.z);
            s.entries.push_back(e);
            continue;
        }
        if (!info->Has("SELECTABLE") && !lever) { ++s.notSelectable; continue; }
        bool hero = info->Has("HERO");
        uint32_t holder = g_containOffset >= 0 ? U32(p + g_containOffset) : 0;
        if (!hero && holder && hordes.count(holder)) { ++s.soldiers; ++squad[holder]; continue; }
        if (info->contained && !hero) { ++s.soldiers; continue; }
        // The player's own objects stay: Farmer Maggot's cart has no side of its own.
        if (ti.side == "Civilian" && !(s.local && OwnerOf(p) == s.local)) { ++s.civilians; continue; }
        Entry e;
        e.addr = p;
        e.tmpl = ti.name;
        e.side = ti.side;
        e.id = U32(p + kObjId);
        if (!ids.insert(e.id).second) s.idsUnique = false;
        e.owner = OwnerOf(p);
        if (!e.owner) ++s.badOwner;
        if (!info->displayName.empty()) { e.name = info->displayName; e.nameSource = "ini"; }
        else { e.name = CleanName(e.tmpl); e.nameSource = "template"; }
        if (rubble) { e.name += L", разрушено"; ++s.rubble; }
        if (lever) { e.name = L"рычаг ворот"; e.nameSource = "lever"; }
        // Osgiliath's sewers, Pelargir, Cirith Ungol: the winch's own name is "Winch".
        if (upper == "AOTROSGILIATHSECRETDOOR" && s.local && e.owner == s.local) { e.name = L"лебёдка шлюза"; e.nameSource = "winch"; }
        e.kind = info->Has("STRUCTURE") || lever ? kBuildings : hero ? kHeroes : kUnits;
        if (e.kind == kBuildings) {
            e.sub = info->Has("FS_CASH_PRODUCER") || info->Has("ECONOMY_STRUCTURE") || info->resourceRadius > 0 ? kBSEconomy
                    : info->Has("FS_FACTORY") || info->Has("COMMANDCENTER") || info->Has("DOZER_FACTORY")    ? kBSProduction
                    : info->Has("FS_BASE_DEFENSE") || info->Has("DEFENSIVE_WALL") || info->Has("WALL_HUB") ||
                              info->Has("CAN_ATTACK") || upper.find("GATE") != std::string::npos || upper.find("WALL") != std::string::npos
                        ? kBSDefence
                        : kBSOther;
            // Gundabad, 2026-11-27: "чужие" held 315 entries, mostly scaffolding, fences and tents of
            // the map's decoration (KindOf STRUCTURE SELECTABLE, no SCORE, no command set).
            // A capture flag (CaptureFlag, GoodCampaignCaptureFlag: IMMOBILE CAPTURABLE STRUCTURE SELECTABLE
            // UNATTACKABLE CAPTUREFLAG, object\neutral\captureflag.ini) and the buildings it hands over
            // (KindOf LINKED_TO_FLAG, e.g. ShipWright) looked like decoration here and the flag was never
            // listed (player 2026-11-28: docks could only be destroyed, not taken).
            e.flag = info->Has("CAPTUREFLAG");
            e.linked = info->Has("LINKED_TO_FLAG");
            if (e.flag) { e.name = L"флаг захвата"; e.nameSource = "flag"; }
            e.decor = !e.flag && !e.linked && !lever && !rubble && !info->Has("SCORE") && !info->Has("CAN_ATTACK") && !info->Has("GARRISON") &&
                      !info->Has("CASTLE_KEEP") && upper.find("GATE") == std::string::npos && ScannerCommandSetName(p).empty();
        } else if (e.kind == kUnits) {
            e.sub = info->Has("SIEGEENGINE") || info->Has("MACHINE") ? kUSSiege
                    : info->Has("MONSTER")                            ? kUSMonsters
                    : info->Has("CAVALRY")                            ? kUSCavalry
                    : info->Has("ARCHER")                             ? kUSArchers
                    : info->Has("PIKE")                               ? kUSPikes
                                                                      : kUSInfantry;
        }
        if (s.local && e.owner == s.local) e.category = kMine;
        else if (e.side == "Neutral") e.category = kNeutral;
        else if (scripted(e.owner) && (uint32_t)EvilSide(e.side) == localEvil) e.category = kAllies;
        else e.category = kOthers;
        ReadPosition(p, e.x, e.y, e.z);
        e.keep = info->Has("CASTLE_KEEP");
        e.foundation = info->Has("BASE_FOUNDATION");
        s.entries.push_back(e);
    }
    for (Entry& e : s.entries) {
        auto it = squad.find(e.addr);
        if (it != squad.end()) e.soldiers = it->second;
    }
    // Each flag says what it takes (the nearest linked building within 250 units), each such building
    // that it is taken by its flag.
    for (Entry& f : s.entries) {
        if (!f.flag) continue;
        const Entry* best = nullptr;
        float bd = 250.f * 250.f;  // Umbar: a Shipwright stood 157 from its flag (2026-11-28 23:23)
        for (const Entry& b : s.entries) {
            if (!b.linked) continue;
            float d = (b.x - f.x) * (b.x - f.x) + (b.y - f.y) * (b.y - f.y);
            if (d < bd) bd = d, best = &b;
        }
        if (best) f.name = L"флаг захвата: " + best->name;
    }
    for (Entry& e : s.entries)
        if (e.linked && !(s.local && e.owner == s.local)) e.name += L", захват флагом";
    // The game's own word on who is an ally (Player_GetRelationshipToTeam): a skirmish's computer ally
    // is a player of its own, not a story side, and its Gondor heroes stood in "чужие" (Durthang,
    // 2026-11-27). Asked once per team, the answers kept 3 s.
    {
        static std::map<uint32_t, int> rel;
        static DWORD relAt = 0;
        static uint32_t relLocal = 0;
        if (GetTickCount() - relAt > 3000 || relLocal != s.local) rel.clear(), relAt = GetTickCount(), relLocal = s.local;
        std::vector<uint32_t> ask;
        for (const Entry& e : s.entries) {
            if (e.category != kOthers || !e.addr) continue;
            uint32_t team = U32(e.addr + kObjTeam);
            if (Ptr(team) && !rel.count(team) && std::find(ask.begin(), ask.end(), team) == ask.end()) ask.push_back(team);
        }
        if (!ask.empty() && s.local) {
            std::vector<int> r = RelationsToTeams(s.local, ask);
            for (size_t i = 0; i < ask.size(); ++i) rel[ask[i]] = i < r.size() ? r[i] : -1;
        }
        for (Entry& e : s.entries)
            if (e.category == kOthers && e.addr) {
                auto it = rel.find(U32(e.addr + kObjTeam));
                if (it != rel.end() && it->second == 2) e.category = kAllies;
            }
    }
    // A building stands on its foundation: a citadel on its fortress foundation (both "Fortress",
    // ids 502 and 484 at 861, 3202, 2026-11-01), an expansion on a fortress pad (Prison of the
    // Damned Expansion and Fortress Expansion Plot both at (597, 3382), log 2026-11-05 00:38:21),
    // a Farm on a Rohan Build Plot. Every pad and plot carries KindOf BASE_FOUNDATION
    // (AngmarFortressExpansionPadCorner, RohanBuildingFoundation, EconomyPlotFlag). The plot is
    // left out while a building of any owner stands within 3 m, and comes back once it is gone.
    std::vector<Entry> kept;
    for (const Entry& e : s.entries) {
        bool covered = false;
        if (e.foundation)
            for (const Entry& k : s.entries)
                covered |= &k != &e && !k.foundation && (k.keep || k.kind == kBuildings) &&
                           std::hypot(k.x - e.x, k.y - e.y) < 30.f;
        if (covered) ++s.foundations;
        else kept.push_back(e);
    }
    s.entries.swap(kept);

    // A marker names the nearest character or object with a display name (civilians
    // and unselectable ones too: "Dots - Lindir" stands over a townsman).
    bool markers = false;
    for (const Entry& e : s.entries) markers |= e.category == kTargets && IsMarker(e.tmpl);
    if (markers) {
        struct Named { float x, y; std::wstring name; };
        std::vector<Named> named;
        for (const auto& o : all) {
            const ObjectInfo* info = o.second->info;
            // A name of one character: the waypoint marker's "." (log "метка игры: .").
            if (!info || info->displayName.size() < 2 || IsMarker(o.second->name) || info->Has("INERT")) continue;
            float x, y, z;
            ReadPosition(o.first, x, y, z);
            named.push_back({x, y, info->displayName});
        }
        for (Entry& e : s.entries) {
            if (e.category != kTargets || !IsMarker(e.tmpl)) continue;
            float best = 80.f;  // 8 m
            const Named* who = nullptr;
            for (const Named& n : named) {
                float d = std::hypot(n.x - e.x, n.y - e.y);
                if (d < best) best = d, who = &n;
            }
            if (who) e.name += L": " + who->name;
        }
    }

    // Radar events: what Space jumps to (attacks on the player's units and buildings).
    uint32_t radar = U32(kTheRadar);
    for (int i = 0; Ptr(radar) && i < kRadarEventCount; ++i) {
        uint32_t ev = radar + kRadarEvents + i * kRadarEventSize;
        uint32_t type = U32(ev), created = U32(ev + 8);
        if (type == 11 || created == 0) continue;
        Entry e;
        // Several pings of one script share a frame (Lothlorien's five goblin caves). The slot sits in bits
        // 18-23: at bits 24-29 the slots 32-63 gave ids 0xA0..0xBF, the ranges of guide places (0xA0),
        // hints (0xA1), opening places (0xA2) and their "сейчас" copies (0xA8..0xAA) (audit 3, 2026-11-27).
        e.id = kEventId | ((uint32_t)i << 18) | (created & 0x3FFFF);
        e.category = kEvents;
        e.order = created;
        // Event types, PROVEN 2026-11-25 by every call of createEvent 0x6D98FA in game.dat (Ghidra):
        // 0 a script's ping (OBJECT_/TEAM_CREATE_RADAR_EVENT, 484 of 511 in the campaign maps) and War
        // of the Ring "LW:ReinforcementsArrived" (0x782214); 1 construction complete (0x88D993,
        // DOZER:ConstructionComplete); 2 upgrade complete (0x8A1B9F, UPGRADE:UpgradeComplete); 3 under
        // attack (0x6D9BF3); 4 infiltration (0x6D9A71, RADAR:Infiltration); 6 a player's beacon
        // (BeaconClientUpdate 0x8CDCE9); 8 and 9 stealth discovered / neutralized (0x81ACD7,
        // MESSAGE:StealthDiscovered / StealthNeutralized; which is which follows Zero Hour). 5 and 7:
        // no caller in game.dat but the scripts' own type argument.
        static const wchar_t* const kEventWords[] = {L"точка на карте", L"постройка готова", L"улучшение готово", L"нападение",
                                                     L"проникновение", L"событие 5", L"маяк игрока", L"событие 7",
                                                     L"найден скрытый враг", L"раскрыт ваш скрытый отряд"};
        e.ping = type == 0;
        e.name = type <= 9 ? kEventWords[type] : L"событие " + std::to_wstring(type);
        e.nameSource = "radar";
        e.x = F32(ev + 0x34);
        e.y = F32(ev + 0x38);
        e.z = F32(ev + 0x3C);
        if ((U32(ev + 4) & 0xFF) != 0) e.name += L", сейчас";
        if (outside(e.x, e.y)) continue;
        s.entries.push_back(e);
    }

    // Shown open objectives, and the guide places of each (guides.ini). Completed ones are
    // left out (the player, 2026-11-01: finished objectives cluttered the list).
    constexpr uint32_t kGuideId = 0xA0000000u;
    // "visit": gone for good once an own unit stood there; the scripts cannot tell (those in groups
    // read as live), and the found group of hidden elves kept the first line of the objective.
    auto present = [&all](const std::string& tmpl, float x, float y) {
        for (const auto& o : all) {
            if (UpperA(o.second->name) != tmpl) continue;
            float ox, oy, oz;
            ReadPosition(o.first, ox, oy, oz);
            if (std::hypot(ox - x, oy - y) < 100.f) return true;
        }
        return false;
    };
    auto visited = [&s, &present](const GuidePlace& gp) {
        if (!gp.whileTmpl.empty() && !present(gp.whileTmpl, gp.x, gp.y)) return true;
        if (!gp.goneTmpl.empty()) return !present(gp.goneTmpl, gp.goneX, gp.goneY);
        if (!gp.visit) return false;
        std::string key = std::to_string((int)gp.x) + "," + std::to_string((int)gp.y);
        if (g_visited.count(key)) return true;
        for (const Entry& m : s.entries)
            if (m.addr && m.category == kMine && std::hypot(m.x - gp.x, m.y - gp.y) < 100.f) {
                g_visited.insert(key);
                return true;
            }
        return false;
    };
    // A build plot place goes once an own building stands on it: Fangorn's "Village 01 Plot 02"
    // stayed in "цели" and in a route with a Farm at 0 m (log 2026-11-08 03:49:35, Farm at
    // (979, 842), place at (977, 844)); its script "... Plot 01 Built" can have fired before a
    // saved game was loaded, so the scripts cannot tell.
    auto plotBuilt = [&s](const GuidePlace& gp) {
        if (gp.words.find(L"Plot") == std::wstring::npos) return false;
        for (const Entry& m : s.entries) {
            if (!m.addr || m.category != kMine || m.kind != kBuildings) continue;
            std::string t = UpperA(m.tmpl);
            if (t.find("PLOT") != std::string::npos || t.find("FOUNDATION") != std::string::npos) continue;
            if (std::hypot(m.x - gp.x, m.y - gp.y) < 10 * kUnitsPerMetre) return true;
        }
        return false;
    };
    for (const Objective& o : objectives) {
        if (!o.shown || o.done) continue;
        Entry e;
        e.id = kObjectiveId | o.index;
        e.category = kObjectives;
        e.order = o.index;
        e.tmpl = o.tag;
        e.placed = false;
        e.name = ObjectiveText(o.tag);
        if (o.done) e.name += L" Выполнено.";
        e.nameSource = "lotr.str";
        e.owner = o.state;  // kept for the log
        s.entries.push_back(e);
        auto g = g_guides.find(UpperA(o.tag));
        if (o.done || g == g_guides.end()) continue;
        bool stepListed = false;  // steps go one at a time, in the order of guides.ini
        // A step whose "once" script fired means every step before it is done too: scripts that fired
        // before a save was loaded read as live (never seen on). Only "once" steps, a strict story
        // chain: the barrow's levers and stones can be done out of order, and a visit is not proof
        // (the walk to the sword passes the first lord's place).
        size_t lastHard = 0;
        bool anyHard = false;
        for (size_t k = 0; k < g->second.places.size(); ++k)
            if (g->second.places[k].step && OnceScriptFired(g->second.places[k].once)) lastHard = k, anyHard = true;
        for (size_t k = 0; k < g->second.places.size(); ++k) {
            // A later step is not looked at: the walk to the sword passes the first lord's place.
            if (g->second.places[k].step && stepListed) continue;
            if (g->second.places[k].step && anyHard && k <= lastHard) continue;
            if (OnceScriptFired(g->second.places[k].once)) continue;
            if (OnceScriptFired(g->second.places[k].turned)) continue;
            if (!AnyScriptLive(g->second.places[k].scripts) || visited(g->second.places[k]) || plotBuilt(g->second.places[k])) continue;
            if (g->second.places[k].step) stepListed = true;
            // Gladden's Objective04: the chain of scripts starts at Elrond's chair in Rivendell.
            if (outside(g->second.places[k].x, g->second.places[k].y)) continue;
            Entry pe;
            pe.autoPlace = !g->second.places[k].hand;
            pe.id = kGuideId | (o.index << 8) | (uint32_t)k;
            pe.category = kTargets;
            pe.kind = kAll;
            pe.group = g->first;
            pe.name = g->second.places[k].words;
            pe.nameSource = "guides.ini";
            pe.tmpl = o.tag;
            pe.x = g->second.places[k].x;
            pe.y = g->second.places[k].y;
            s.entries.push_back(pe);
        }
    }
    // Guides tied to a hint the game showed ([HINT:SCRIPT:RivendellHint002]) or to a finished
    // objective ("after ="): places to go when no objective is open (Council of Elrond, leave
    // the Hall of Fire once the three stories are done, 2026-11-01).
    constexpr uint32_t kHintGuideId = 0xA1000000u;
    uint32_t hintNo = 0;
    std::set<std::pair<int, int>> hintPlaces;  // two hints may name the same place
    for (const auto& kv : g_guides) {
        bool pre = kv.first.compare(0, 4, "PRE:") == 0;
        if (!pre && kv.first.compare(0, 5, "HINT:") != 0) continue;
        ++hintNo;
        bool active = pre || HintSeen(kv.first.substr(5));
        for (const Objective& o : objectives)
            if (!active && o.done && !kv.second.after.empty() && UpperA(o.tag) == kv.second.after) active = true;
        // [PRE:<tag>]: what leads to an objective not shown yet. The story goes on in the map's
        // order of objectives: the earliest one waiting comes first (NextStep).
        uint32_t storyOrder = 0;
        if (pre) {
            // g_guides holds every mission: 211 places of Helm's Deep, Minas Tirith and the rest
            // stood on Council's list (log 2026-11-06 00:47:31).
            bool thisMission = false;
            for (const Objective& o : objectives)
                if (UpperA(o.tag) == kv.first.substr(4)) {
                    thisMission = true;
                    storyOrder = o.index;
                    if (o.shown || o.done) active = false;
                }
            active = active && thisMission;
            // A [PRE] with "after =": not before that objective is done. A place behind a wall the
            // mission opens later only sends the player into the wall (Meeting Trigger, 01:24:48).
            if (!kv.second.after.empty()) {
                bool reached = false;
                for (const Objective& o : objectives) reached |= o.done && UpperA(o.tag) == kv.second.after;
                active = active && reached;
            }
        }
        if (!active) continue;
        for (size_t k = 0; k < kv.second.places.size(); ++k) {
            // "once" counts here as in the objectives' sections (no [PRE] or [HINT] uses it yet, audit 3).
            if (OnceScriptFired(kv.second.places[k].once) || OnceScriptFired(kv.second.places[k].turned)) continue;
            if (!AnyScriptLive(kv.second.places[k].scripts) || visited(kv.second.places[k]) || plotBuilt(kv.second.places[k])) continue;
            if (pre && outside(kv.second.places[k].x, kv.second.places[k].y)) continue;  // another story of the map
            if (!hintPlaces.insert({(int)kv.second.places[k].x, (int)kv.second.places[k].y}).second) continue;
            Entry pe;
            pe.id = kHintGuideId | (hintNo << 8) | (uint32_t)k;
            pe.category = kTargets;
            pe.kind = kAll;
            pe.name = kv.second.places[k].words;
            pe.nameSource = "guides.ini";
            pe.tmpl = kv.first;
            pe.order = storyOrder;
            pe.shelf = "#S";
            pe.x = kv.second.places[k].x;
            pe.y = kv.second.places[k].y;
            s.entries.push_back(pe);
        }
    }
    // A light of a later stage (guide "mark"): named, and off the top of the list.
    for (const Objective& o : objectives) {
        auto g = g_guides.find(UpperA(o.tag));
        if (g == g_guides.end()) continue;
        for (const GuideMark& m : g->second.marks)
            for (Entry& e : s.entries)
                if (e.category == kTargets && e.group.empty() && IsMarker(e.tmpl) && std::hypot(e.x - m.x, e.y - m.y) < 30.f) {
                    e.name = m.words;
                    e.shelf = "#S";
                    e.order = 99;
                }
    }

    // Story maps: what lies under the shroud belongs to another episode or was never reached.
    // Skirmish keeps everything, as nothing there is scenery of another story. What an objective
    // names and the markers stay: the mission itself points at them. The own units check the table:
    // they stand in the clear, or the filter does not trust it.
    ShroudMap shroud;
    s.shroudRead = !objectives.empty() && ReadShroud(s.local, shroud);
    if (s.shroudRead) {
        s.shroudW = shroud.w, s.shroudH = shroud.h, s.shroudPlayer = shroud.player;
        for (const Entry& e : s.entries)
            if (e.addr && e.category == kMine) {
                ++s.ownAll;
                s.ownClear += ShroudAt(shroud, e.x, e.y) == 0;
            }
        s.shroudOn = s.ownAll > 0 && s.ownClear * 2 >= s.ownAll;
    }
    if (s.shroudOn) {
        // Another story lies far off; what stands near the own units belongs to this one, seen
        // or not. The filter hid the Ring 18 m from Bilbo, and without it the cave stays shut.
        std::vector<std::pair<float, float>> own;
        for (const Entry& e : s.entries)
            if (e.addr && e.category == kMine) own.push_back({e.x, e.y});
        auto nearOwn = [&own](const Entry& e) {
            for (const auto& o : own)
                if (std::hypot(o.first - e.x, o.second - e.y) < kThisStoryReach) return true;
            return false;
        };
        for (Entry& e : s.entries)
            if (((e.addr && e.category != kMine && e.group.empty() && !IsMarker(e.tmpl)) || (e.category == kEvents && !e.ping)) &&
                ShroudAt(shroud, e.x, e.y) == 2 && !nearOwn(e)) {
                e.hidden = true;  // an event: a fight of the last story, reported in this one
                ++s.shrouded;
            }
        // Places. The story's next place is usually uncovered by the scripts in advance, so a place
        // under the shroud yields to an uncovered one of the same objective, never leaves it empty:
        // Elrond's chair during Osgiliath, whose border holds Rivendell too.
        auto place = [](const Entry& e) { return e.category == kTargets && !e.addr && strcmp(e.nameSource, "guides.ini") == 0; };
        auto story = [](const Entry& e) { return e.tmpl.rfind("PRE:", 0) == 0; };
        std::set<std::string> uncovered;
        for (const Entry& e : s.entries)
            if (place(e) && ShroudAt(shroud, e.x, e.y) != 2) uncovered.insert(story(e) ? "#S" : e.group);
        for (Entry& e : s.entries) {
            if (!place(e) || !(story(e) ? uncovered.count("#S") : e.autoPlace && uncovered.count(e.group))) continue;
            if (ShroudAt(shroud, e.x, e.y) == 2) e.hidden = true, ++s.shrouded;
        }
    }
    // Objects to be taken in a set order: the first point that still has one is the next step, the
    // others leave the lists but stay in the scan (WatchPickups counts them). Dead Marshes: the
    // nearest barrow stood behind a wall still closed (log 2026-11-08 01:20-01:31).
    for (const auto& w : wanted) {
        const GuideObject& go = *w.second.second;
        if (go.order.empty()) continue;
        std::vector<Entry*> mine;
        for (Entry& e : s.entries)
            if (e.category == kTargets && e.addr && e.group == w.second.first && UpperA(e.tmpl) == go.tmpl) mine.push_back(&e);
        Entry* next = nullptr;
        size_t step = 0;
        for (; step < go.order.size() && !next; ++step)
            for (Entry* e : mine)
                if (std::hypot(e->x - go.order[step].first, e->y - go.order[step].second) < 100.f) { next = e; break; }
        if (!next) continue;  // none stands where the guide says: all are listed
        for (Entry* e : mine) {
            if (e != next) { e->hidden = true; continue; }
            e->hidden = false;
            e->name += L" " + std::to_wstring(step) + L" из " + std::to_wstring(go.order.size());
        }
    }
    for (const Objective& o : objectives) {
        if (!o.shown || o.done) continue;
        auto g = g_guides.find(UpperA(o.tag));
        if (g == g_guides.end()) continue;
        for (const GuideName& gn : g->second.names)
            for (Entry& e : s.entries)
                if (e.category == kTargets && e.addr && e.group == g->first && UpperA(e.tmpl) == gn.tmpl &&
                    std::hypot(e.x - gn.x, e.y - gn.y) < 100.f) {
                    if (gn.skip) e.hidden = true;
                    else e.name = gn.words;
                }
    }
    if (steps) {
        MarkShutWays(s, objectives);
        AddCurrentSteps(s, objectives);
    }

    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    s.ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart;
    return s;
}

void LogFilterDiagnostics() {
    std::wstring line = L"scanner: borders";
    uint32_t tl = U32(kTheTerrainLogic);
    if (Ptr(tl)) {
        uint32_t b = U32(tl + kBoundsBegin), e = U32(tl + kBoundsEnd);
        wchar_t w[80];
        swprintf_s(w, L" logic %08X vec %08X..%08X active %d:", tl, b, e, (int32_t)U32(tl + kBoundsActive));
        line += w;
        for (uint32_t a = b; Ptr(b) && a < e && a < b + 8 * 16; a += 8) {
            swprintf_s(w, L" (%d,%d)", (int32_t)U32(a), (int32_t)U32(a + 4));
            line += w;
        }
        // The fields around, in case the vector or the index sit elsewhere in this build.
        line += L" | +0x20..+0x4C:";
        for (uint32_t off = 0x20; off < 0x50; off += 4) {
            swprintf_s(w, L" %X", U32(tl + off));
            line += w;
        }
    }
    LogLine(line);
    // How the byte obj+0x458 is spread over selectable objects (alive units should read 0).
    std::map<int, int> values;
    std::wstring samples;
    for (uint32_t p : GameObjects()) {
        const TemplateInfo& ti = TemplateOf(U32(p + kObjTemplate));
        if (!ti.info || !ti.info->Has("SELECTABLE")) continue;
        uint8_t v = 0;
        SafeRead(p + kObjPrivateStatus, &v, 1);
        ++values[v];
        if ((v & 1) && samples.size() < 400) samples += L" " + Widen(ti.name.c_str());
    }
    std::wstring hist = L"scanner: byte obj+0x458 over selectable objects:";
    for (const auto& kv : values) hist += L" " + std::to_wstring(kv.first) + L"x" + std::to_wstring(kv.second);
    LogLine(hist + L"; with bit 0:" + samples);
}

// Selected objects, in the game's selection order.
std::vector<uint32_t> Selection() {
    std::vector<uint32_t> out;
    uint32_t ui = U32(kTheInGameUI);
    if (!Ptr(ui)) return out;
    uint32_t head = U32(ui + kUiSelection);
    if (!Ptr(head)) return out;
    uint32_t node = U32(head);
    for (int steps = 0; Ptr(node) && node != head && steps < 500; ++steps, node = U32(node)) {
        uint32_t d = U32(node + 8);
        uint32_t obj = Ptr(d) ? U32(d + kDrawableObject) : 0;
        if (IsObject(obj)) out.push_back(obj);
    }
    return out;
}

// The player (2026-11-19) remembers the Witch-king and another hero selected "strangely" in a
// Mordor skirmish on Minas Tirith, with no skills in command mode; the log of 2026-11-17 02:34-02:39
// has the mod reading no selection at all after the Witch-king was revived. When the game's own
// count (TheInGameUI+0x568) differs from the objects read, every node is logged once per change.
void SelectionMismatchLog(const std::vector<uint32_t>& sel) {
    static uint32_t lastCount = 0;
    static size_t lastRead = 0;
    uint32_t ui = U32(kTheInGameUI);
    if (!Ptr(ui)) return;
    uint32_t count = U32(ui + kUiSelectedCount);
    if (count == lastCount && sel.size() == lastRead) return;
    lastCount = count;
    lastRead = sel.size();
    if (count == sel.size()) return;
    wchar_t b[200];
    swprintf_s(b, L"selection mismatch: game count %u, objects read %zu", count, sel.size());
    LogLine(b);
    uint32_t head = U32(ui + kUiSelection);
    uint32_t node = Ptr(head) ? U32(head) : 0;
    for (int steps = 0; Ptr(node) && node != head && steps < 20; ++steps, node = U32(node)) {
        uint32_t d = U32(node + 8), obj = Ptr(d) ? U32(d + kDrawableObject) : 0;
        swprintf_s(b, L"  node %08X drawable %08X (vt %08X) object %08X (vt %08X) ", node, d, Ptr(d) ? U32(d) : 0, obj,
                   Ptr(obj) ? U32(obj) : 0);
        std::string t = Ptr(obj) ? game::ReadAsciiString(U32(U32(obj + kObjTemplate) + kTemplateName)) : std::string();
        LogLine(b + Widen(t.c_str()));
    }
}

std::wstring NameOf(uint32_t obj) {
    std::string t =game::ReadAsciiString(U32(U32(obj + kObjTemplate) + kTemplateName));
    const ObjectInfo* info = ObjectsDbFind(t);
    return info && !info->displayName.empty() ? info->displayName : CleanName(t);
}

// Health (game.dat 2.01, Ghidra project AgeOfTheRingAccess 2026-11-25): the unit tooltip
// (UnitTooltip_Build 0x8EBC61, TOOLTIP:MaxHealth) calls vt+0x1C of the body interface at object
// +0x25C. ActiveBody's interface vtable 0xC720F0 (set by its constructor 0x8C3841) holds vt+0x10
// getHealth 0x5F2D41 "fld [ecx+8]; ret" and vt+0x1C getMaxHealth 0x6AA274 "fld [ecx+0x10]; ret".
// The mod reads the two floats only when the body's vtable slots point at code with exactly those
// bytes (D9 41 08 C3, D9 41 10 C3); any other body says nothing. No game code is called.
constexpr uint32_t kObjBodyIf = 0x25C, kBodyHealth = 0x08, kBodyMaxHealth = 0x10;

bool ReadHealth(uint32_t obj, float& cur, float& max) {
    uint32_t body = Ptr(obj) ? U32(obj + kObjBodyIf) : 0;
    uint32_t vt = Ptr(body) ? U32(body) : 0;
    if (!Ptr(vt)) return false;
    uint32_t get = U32(vt + 0x10), getMax = U32(vt + 0x1C);
    if (!Ptr(get) || !Ptr(getMax) || U32(get) != 0xC30841D9u || U32(getMax) != 0xC31041D9u) return false;
    cur = F32(body + kBodyHealth);
    max = F32(body + kBodyMaxHealth);
    return max > 0.f && max < 1e7f && cur >= 0.f && cur <= max * 4.f;
}

// Percent of full health, 1-100 while alive (a sliver counts as 1), -1 when unknown.
int HealthPercent(uint32_t obj) {
    float cur = 0, max = 0;
    if (!ReadHealth(obj, cur, max)) return -1;
    if (cur <= 0.f) return 0;
    int p = (int)std::ceil(cur * 100.f / max);
    return p < 1 ? 1 : p > 100 ? 100 : p;
}

bool IsHordeObject(uint32_t obj) {
    if (!Ptr(obj)) return false;
    const ObjectInfo* info = TemplateOf(U32(obj + kObjTemplate)).info;
    return info && info->Has("HORDE");
}

// End: the health of what is selected. Hordes are left out, as the game's own tooltip does:
// UnitTooltip_Build skips TOOLTIP:MaxHealth when template byte +0x115 has bit 0x20, which is
// KindOf HORDE (PROVEN 2026-11-25: the pathfinder's debug line "horde" at 0x6F1613 follows the same
// test). Each soldier has a body of its own.
std::wstring SelectionHealthWords(const std::vector<uint32_t>& sel) {
    std::vector<std::wstring> parts;
    int shown = 0;
    for (uint32_t o : sel) {
        if (IsHordeObject(o)) continue;
        int p = HealthPercent(o);
        if (p < 0) continue;
        if (++shown > 4) break;
        parts.push_back((sel.size() == 1 ? L"" : NameOf(o) + L" ") + std::to_wstring(p) + L"%");
    }
    if (parts.empty()) return L"";
    std::wstring t = L"Здоровье";
    for (size_t i = 0; i < parts.size(); ++i) t += (i ? L", " : L" ") + parts[i];
    return t + L".";
}

// Heroes of the player and of allied sides: a warning when health falls below a half and below a
// quarter (The Lord of the Rings mission is lost when Sauron dies before Celebrimbor; Dol Guldur's
// waves start over when the Witch-king or Khamul dies). Level 0 above 50 %, 1 below, 2 below 25 %;
// it drops back only above 60 % and 35 %, so a hero hovering at a line is not repeated. The first
// sight of a hero sets its level silently (a loaded game is not a warning).
std::map<uint32_t, int> g_healthLevel;

void HealthWatch(const Scan& s) {
    // combat.cpp: the heroes to watch for hits and deaths, and the other sides' names by id.
    std::vector<std::pair<uint32_t, std::wstring>> heroes;
    std::map<uint32_t, std::wstring> others;
    for (const Entry& e : s.entries) {
        if (!e.addr) continue;
        if (e.kind == kHeroes && (e.category == kMine || e.category == kAllies)) heroes.push_back({e.addr, e.name});
        else if (e.category == kOthers) others[e.id] = e.name;
    }
    CombatWatch(heroes, std::move(others));
    std::set<uint32_t> seen;
    for (const Entry& e : s.entries) {
        if (!e.addr || e.kind != kHeroes || (e.category != kMine && e.category != kAllies)) continue;
        int p = HealthPercent(e.addr);
        if (p <= 0) continue;
        seen.insert(e.id);
        int level = p < 25 ? 2 : p < 50 ? 1 : 0;
        auto it = g_healthLevel.find(e.id);
        if (it == g_healthLevel.end()) { g_healthLevel[e.id] = level; continue; }
        int& old = it->second;
        if (level > old) {
            std::wstring t = e.name + L": здоровье " + std::to_wstring(p) + L"%" + (level == 2 ? L", опасно!" : L".");
            Speak(t, false);
            LogLine(L"health: " + Widen(e.tmpl.c_str()) + L" " + std::to_wstring(p) + L"% -> " + t);
            old = level;
        } else if (level < old && p > (old == 2 ? 35 : 60)) {
            old = level;
        }
    }
    for (auto it = g_healthLevel.begin(); it != g_healthLevel.end();)
        it = seen.count(it->first) ? std::next(it) : g_healthLevel.erase(it);
}

std::wstring Metres(float units) {
    int n = (int)std::lround(units / kUnitsPerMetre);
    int d = n % 10, h = n % 100;
    const wchar_t* w = (d == 1 && h != 11) ? L"метр" : (d >= 2 && d <= 4 && (h < 12 || h > 14)) ? L"метра" : L"метров";
    return std::to_wstring(n) + L" " + w;
}

// Map direction: +x east, +y north. PROVEN 2026-11-25 from map good isengard: its hint "Gandalf has
// arrived to the South" goes with Waypoint - Gandalf Spawn (2890, -111), south-east of Orthanc
// (1075, 1224), and the Isen dam (223, 2083) lies north-west of Orthanc, as in the book.
std::wstring Direction(float dx, float dy) {
    static const wchar_t* names[8] = {L"восток", L"северо-восток", L"север", L"северо-запад",
                                      L"запад", L"юго-запад", L"юг", L"юго-восток"};
    double a = std::atan2(dy, dx) * 180.0 / 3.14159265358979;
    int sector = (int)std::floor((a + 22.5 + 360.0) / 45.0) % 8;
    return names[sector];
}

// Scanner state
int g_category = kMine;
int g_kind[kCategories] = {};               // subcategory remembered per category
std::map<int, std::vector<uint32_t>> g_order;  // (category, kind) -> ids in paging order
int g_index = -1;                            // into the current order; -1 = before the first
uint32_t g_refId = 0, g_refAddr = 0;
float g_refX = 0, g_refY = 0, g_sortX = 0, g_sortY = 0;
bool g_haveRef = false;
std::wstring g_refName;
std::vector<uint32_t> g_lastSelection;
bool g_keyDown[256] = {};
bool g_wasInBattle = false;
uint32_t g_lastFrame = 0;
HWND g_wnd = nullptr;
std::map<uint32_t, uint32_t> g_objectiveSecond;  // objective index -> second dword last logged

// Building placement: TheInGameUI+0x53C holds the ThingTemplate picked with a build
// hotkey and 0 otherwise (Zero Hour's InGameUI::m_pendingPlaceType). Proven by the test
// of 2026-11-01 03:08: it went 0 -> MirkwoodVineyard, -> MirkwoodTrainingGrounds, -> 0
// with each hotkey and cancel; no other field of the first 0x2000 bytes held a template.
constexpr uint32_t kUiPendingPlace = 0x53C;
uint32_t g_pendingPlace = 0;
uint32_t g_templateVtable = 0;

// Subcategories of "цели": one per open objective with something to go to, then the shelves
// for what serves no objective, then everything. Picked by key, as the list changes in play.
std::string g_targetKey;  // upper-case tag or a shelf
std::wstring g_targetName;

const wchar_t* ShelfName(const std::string& k) {
    return k == "#C" ? L"сейчас" : k == "#G" ? L"метки игры" : k == "#M" ? L"метки" : k == "#I" ? L"предметы" : k == "#T" ? L"разговоры"
           : k == "#S" ? L"куда идти сейчас" : L"все";  // only while no objective step is open
}

bool AnyCurrentStep(const Scan& s) {
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group == "#C" && e.placed) return true;
    return false;
}

// The unit whose walk the game's path check is asked for: the first selected unit with an AI (obj
// +0x260), else, with nothing selected, the player's first hero with one, else any own unit with one.
// Audit 2026-11-27: with nothing selected every place read as reachable, so "сейчас" named another
// step than it did a moment later with the hero selected.
uint32_t PathUnit(const Scan& s) {
    // A selected building never walks: the winch rescue selects Osgiliath's winch for a moment, and a step
    // read then said "Пока недоступно: путь закрыт" (Saved Game 21 after a fresh start, 2026-12-03 13:48:21:
    // "path: near 1 places from <winch> -> (4424,348)0"). Buildings and levers are left out.
    std::set<uint32_t> fixed;
    for (const Entry& e : s.entries)
        if (e.addr && e.kind == kBuildings) fixed.insert(e.addr);
    for (uint32_t o : Selection())
        if (!fixed.count(o) && Ptr(U32(o + 0x260))) return o;
    uint32_t any = 0;
    for (const Entry& e : s.entries) {
        if (!e.addr || e.category != kMine || e.kind == kBuildings || !Ptr(U32(e.addr + 0x260))) continue;
        if (e.kind == kHeroes) return e.addr;
        if (!any) any = e.addr;
    }
    return any;
}

// An "entered the area" step the game has not counted: the tracer's step for the objective is an "enter"
// condition (NAMED_/TEAM_ENTERED_AREA, true only on the frame the unit crosses in), it is all its clause waits
// for now, and the unit stands in the area (within its reach of the area's point). Lighting the Beacons,
// 2026-11-27 19:05-19:10: Pippin stood in Bergil's third hideout and "Bergil - Found 03" never fired (he had
// walked in while a line played, "Minas Tirith - Speech - Stop" set); moved out and back in, it fired at once.
// The selected unit a place names: "Torch 02 (для Aragorn)", "(для Gandalf и Pippin вместе)" -> the first one,
// matched by name start ("Halbarad" is "Halbarad Dúnadan"). 0 when the place names none or none is selected.
// Paths of the Dead, 2026-11-27 19:26-19:30: the walk followed the first selected, the Grey Company squad, which
// stood 0.2-0.7 m outside Brazier 3's and Torch 02's areas; only Aragorn entering lights them, so they stayed dark.
uint32_t HeroFor(const std::wstring& name, const std::vector<uint32_t>& sel) {
    size_t a = name.find(L"(для ");
    size_t b = a == std::wstring::npos ? a : name.find(L')', a);
    if (b == std::wstring::npos) return 0;
    std::wstring list = name.substr(a + 5, b - a - 5);
    size_t cut = (std::min)({list.find(L", "), list.find(L" и "), list.find(L" вместе")});
    std::wstring first = list.substr(0, cut);
    if (first.empty() || first == L"всех героев") return 0;
    for (uint32_t o : sel) {
        std::wstring n = NameOf(o);
        if (n == first || n.rfind(first + L" ", 0) == 0) return o;
    }
    return 0;
}

bool ReentryNeeded(const std::string& tag, uint32_t unit, ObjTraceStepInfo& st) {
    if (tag.empty() || !unit || !ObjTraceStepFull(tag, st) || !st.enter || !st.alone) return false;
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    float reach = st.reach > 0 ? st.reach : 100.f;
    return std::hypot(ux - st.x, uy - st.y) <= reach + 30.f;
}

// The game's path check near a guide place (PathNear: the point or the ground 5 m around it) for
// PathUnit, kept 10 s per unit and place. 1 or -1 (could not ask) count as reachable; a failed ask is
// not kept (it was, for 10 s: nothing selected at the first look hid every later answer).
std::map<std::tuple<uint32_t, int, int>, std::pair<DWORD, int>> g_reachCache;

int PlaceReachable(const Scan& s, float x, float y) {
    uint32_t unit = PathUnit(s);
    if (!unit) return -1;
    auto key = std::make_tuple(unit, (int)x, (int)y);
    auto it = g_reachCache.find(key);
    if (it != g_reachCache.end() && GetTickCount() - it->second.first < 10000) return it->second.second;
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    int p = PathNear(unit, x, y, uz);
    if (p >= 0) {
        if (g_reachCache.size() > 2000) g_reachCache.clear();
        g_reachCache[key] = {GetTickCount(), p};
    }
    return p;
}

// Asks the places not in the cache in one game-thread job (PathNearMany), so the PlaceReachable calls
// that follow cost nothing.
void PrefetchReachable(const Scan& s, const std::vector<std::pair<float, float>>& points) {
    uint32_t unit = PathUnit(s);
    if (!unit) return;
    std::vector<std::pair<float, float>> ask;
    std::set<std::pair<int, int>> seen;
    for (const auto& pt : points) {
        auto key = std::make_tuple(unit, (int)pt.first, (int)pt.second);
        auto it = g_reachCache.find(key);
        if (it != g_reachCache.end() && GetTickCount() - it->second.first < 10000) continue;
        if (seen.insert({(int)pt.first, (int)pt.second}).second) ask.push_back(pt);
    }
    if (ask.empty()) return;
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    std::vector<int> r = PathNearMany(unit, ask, uz);
    if (g_reachCache.size() > 2000) g_reachCache.clear();
    for (size_t i = 0; i < ask.size() && i < r.size(); ++i)
        if (r[i] >= 0) g_reachCache[std::make_tuple(unit, (int)ask[i].first, (int)ask[i].second)] = {GetTickCount(), r[i]};
}

// What the full lists of "цели" leave out (the player, 2026-11-27: nothing that cannot be done now):
// a target cut off by a shut way (its opening place stays), the later story while an objective is
// open, and a guide place the game's path check says no walk reaches when no lead opens a way to it.
bool InactiveTarget(const Scan& s, const Entry& e) {
    if (e.category != kTargets || e.group == "#C" || g_targetKey == "#C") return false;
    if (e.blocked) return true;
    if (!strcmp(e.shelf, "#S") && AnyCurrentStep(s)) return true;
    if (!e.addr && !e.gateStep && !strcmp(e.nameSource, "guides.ini") && !HasLeadNear(e.x, e.y) && PlaceReachable(s, e.x, e.y) == 0) {
        static std::map<std::wstring, DWORD> said;  // every list rebuild asked: once a minute per place
        auto it = said.find(e.name);
        if (it == said.end() || GetTickCount() - it->second > 60000) {
            said[e.name] = GetTickCount();
            LogLine(L"scanner: left out, no path: " + e.name);
        }
        return true;
    }
    return false;
}

// For a place no walk reaches now (defined beside the gates): the shut way whose opening the unit can
// walk to and the game waits for now (1: gx, gy, words), or what the story needs before that way can
// open (2: later = the tracer's words), else 0. Kept 5 s per place.
int OpeningFor(uint32_t unit, float tx, float ty, float& gx, float& gy, std::wstring& words, std::wstring& later);

std::vector<std::string> TargetGroups(const Scan& s) {
    std::vector<std::string> out;
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group == "#C") { out.push_back("#C"); break; }
    // The game's own light is where the mission wants the player now.
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group.empty() && !strcmp(e.shelf, "#G")) { out.push_back("#G"); break; }
    for (const Objective& o : ReadObjectives()) {
        std::string tag = UpperA(o.tag);
        for (const Entry& e : s.entries)
            if (e.category == kTargets && e.group == tag && !e.blocked && !e.hidden) { out.push_back(tag); break; }
    }
    bool current = AnyCurrentStep(s);
    for (const char* shelf : {"#S", "#M", "#I", "#T"}) {
        if (current && !strcmp(shelf, "#S")) continue;  // the later story waits while an objective is open
        for (const Entry& e : s.entries)
            if (e.category == kTargets && e.group.empty() && !e.hidden && !e.blocked && !strcmp(e.shelf, shelf)) { out.push_back(shelf); break; }
    }
    if (out.empty()) out.push_back("#A");  // nothing else: the everything-list says "ничего нет"
    return out;
}

void PickTargetGroup(const std::vector<std::string>& groups, const std::string& key) {
    g_targetKey = key;
    g_targetName = ShelfName(key);
    if (key[0] != '#')
        for (const Objective& o : ReadObjectives())
            if (UpperA(o.tag) == key) g_targetName = ObjectiveText(o.tag);
    (void)groups;
}

int g_sub[kCategories][kKinds] = {};  // End's subcategory per category and kind

int CurrentSub() {
    if (!HasKinds(g_category)) return 0;
    int kind = g_kind[g_category];
    return g_sub[g_category][kind] < SubCount(kind) ? g_sub[g_category][kind] : 0;
}

int OrderKey() {
    if (g_category == kTargets) return (int)(std::hash<std::string>()(g_targetKey) | 0x40000000u);
    return (g_category * kKinds + (HasKinds(g_category) ? g_kind[g_category] : kAll)) * 16 + CurrentSub();
}
std::vector<uint32_t>& CurrentOrder() { return g_order[OrderKey()]; }

std::wstring PlaceName() {
    std::wstring t = kCategoryNames[g_category];
    if (HasKinds(g_category)) t += std::wstring(L", ") + kKindNames[g_kind[g_category]];
    if (CurrentSub()) t += std::wstring(L", ") + SubName(g_kind[g_category], CurrentSub());
    if (g_category == kTargets) t += L", " + g_targetName;
    return t;
}

bool Pressed(int vk) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool edge = down && !g_keyDown[vk];
    g_keyDown[vk] = down;
    return edge;
}

// An empty list. The reference object is never in its own list, so the selected Gandalf alone
// on the field reads "мои: ничего нет" (log 2026-11-05 13:26:20).
std::wstring NothingWords();

// Reference point: the first selected object, else the local player's command
// centre (citadel), else the last reference.
void UpdateReference(const Scan& s) {
    std::vector<uint32_t> sel = Selection();
    uint32_t obj = sel.empty() ? 0 : sel[0];
    if (!obj) {
        for (const Entry& e : s.entries) {
            if (!e.addr) continue;
            const ObjectInfo* info = ObjectsDbFind(e.tmpl);
            if (e.owner == s.local && info && info->Has("COMMANDCENTER")) { obj = e.addr; break; }
        }
    }
    // No selection and no citadel (a story mission): an own hero, else any own unit, not the map's corner
    // (the assistant said "432 метра" from (0, 0) after a load, live run 2026-12-03 11:24).
    if (!obj && !g_haveRef)
        for (int pass = 0; pass < 2 && !obj; ++pass)
            for (const Entry& e : s.entries)
                if (e.addr && e.category == kMine && e.kind != kBuildings && (pass || e.kind == kHeroes)) { obj = e.addr; break; }
    if (!obj) return;
    g_refAddr = obj;
    g_refId = U32(obj + kObjId);
    float z;
    ReadPosition(obj, g_refX, g_refY, z);
    g_refName = NameOf(obj);
    g_haveRef = true;
}

float Dist(const Entry& e) { return std::hypot(e.x - g_refX, e.y - g_refY); }

// "цели" opens on "сейчас" (#C): one entry per open objective, the step to do now, and the
// game's own marker when it shows one (the player's wish 2026-11-27: "цели" and "задания" said
// almost the same, and both were full of places of other stages). The step: the place that opens a
// shut way first, else the earliest guide place of the story not yet done, else the nearest object
// of the objective, else a place cut off by a shut way. An objective with none of them is listed by
// its text alone; Shift+Home says what the game waits for. The full lists stay one Shift+PageDown away.
constexpr uint32_t kCurrentStepId = 0x08000000u;
void AddCurrentSteps(Scan& s, const std::vector<Objective>& objectives) {
    std::vector<Entry> add;
    // A light over a place of a finished objective and of no open one is no step now: Lighting the Beacons'
    // arena light stays over the Master-at-Arms after the training ("you may return at anytime"), and
    // "сейчас" named it first; the player walked there (log 2026-11-27 18:29-18:32). It stays in "метки игры".
    auto nearGuidePlace = [&objectives](const Entry& m, bool done) {
        for (const Objective& o : objectives) {
            if (done ? !o.done : (!o.shown || o.done)) continue;
            auto g = g_guides.find(UpperA(o.tag));
            if (g == g_guides.end()) continue;
            for (const GuidePlace& p : g->second.places)
                if (std::hypot(p.x - m.x, p.y - m.y) < 150.f) return true;
        }
        return false;
    };
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group.empty() && !strcmp(e.shelf, "#G") && !e.hidden) {
            if (nearGuidePlace(e, true) && !nearGuidePlace(e, false)) continue;
            Entry c = e;
            c.group = "#C";
            c.id = e.id ^ kCurrentStepId;
            c.order = 0;
            // labels.ini already calls it "метка игры": "Метка игры: метка игры: Soldier of Minas Tirith" (18:25).
            bool named = e.name.compare(0, 10, L"метка игры") == 0 || e.name.compare(0, 10, L"Метка игры") == 0;
            c.name = named ? L"Метка игры" + e.name.substr(10) : L"Метка игры: " + e.name;
            add.push_back(c);
            break;
        }
    std::vector<const Objective*> open;
    for (const Objective& o : objectives)
        if (o.shown && !o.done) open.push_back(&o);
    // Main objectives first, bonus ones after.
    std::stable_sort(open.begin(), open.end(), [](const Objective* a, const Objective* b) {
        bool ab = UpperA(a->tag).find("BONUS") != std::string::npos, bb = UpperA(b->tag).find("BONUS") != std::string::npos;
        return !ab && bb;
    });
    {
        std::set<std::string> tags;
        for (const Objective* o : open) tags.insert(UpperA(o->tag));
        std::vector<std::pair<float, float>> pts;
        for (const Entry& e : s.entries)
            if (e.category == kTargets && !e.hidden && !e.addr && !e.blocked && !e.gateStep && tags.count(e.group) &&
                !strcmp(e.nameSource, "guides.ini"))
                pts.push_back({e.x, e.y});
        for (const Objective* o : open) {
            float tx = 0, ty = 0;
            std::wstring tw;
            if (ObjTraceStep(o->tag, tx, ty, tw)) pts.push_back({tx, ty});
        }
        PrefetchReachable(s, pts);
    }
    for (const Objective* o : open) {
        std::string tag = UpperA(o->tag);
        const Entry* gate = nullptr, *place = nullptr, *object = nullptr, *cut = nullptr;
        std::vector<const Entry*> places;
        uint32_t cutFirst = 0x100;  // the story index of the earliest guide place behind a shut way
        for (const Entry& e : s.entries) {
            if (e.category != kTargets || e.group != tag || e.hidden) continue;
            if (e.gateStep) { if (!gate) gate = &e; continue; }
            if (e.blocked) {
                if (!cut) cut = &e;
                if (!e.addr && !strcmp(e.nameSource, "guides.ini")) cutFirst = (std::min)(cutFirst, e.id & 0xFFu);
                continue;
            }
            if (!e.addr && !strcmp(e.nameSource, "guides.ini")) places.push_back(&e);
            else if (e.addr && (!object || Dist(e) < Dist(*object))) object = &e;
        }
        // The earliest place of the story that can be walked to (or opened by a lead); the
        // earliest of all when the game says none can.
        std::sort(places.begin(), places.end(), [](const Entry* a, const Entry* b) { return (a->id & 0xFF) < (b->id & 0xFF); });
        // First of all, what the game itself waits for (objtrace: the first unmet "hero in the area"
        // of the chain behind the completing scripts, evaluated by the game's own evaluator). A guide
        // place within 10 m of it keeps its name; else the area's point is the step.
        float tx = 0, ty = 0;
        std::wstring tw;
        Entry live;
        uint32_t unit = PathUnit(s);
        bool traced = ObjTraceStep(o->tag, tx, ty, tw);
        bool haveLive = traced && (HasLeadNear(tx, ty) || PlaceReachable(s, tx, ty) != 0);
        bool fromLive = false;  // the step is the place the game's tracer waits for now
        auto liveEntry = [&]() {
            live.id = kObjectiveId | kCurrentStepId | 0x100u | (uint32_t)o->index;
            live.category = kTargets;
            live.kind = kAll;
            live.x = tx, live.y = ty;
            live.tmpl = o->tag;
            live.nameSource = "objtrace";
            live.name = tw;
            return &live;
        };
        // A step made by boat (its words say "лодк"): no walk reaches it from an island, so the walk check left it
        // out, the shut bridge's lever came first and the assistant led nowhere (Pelargir after the lighthouse,
        // Aragorn on Barad Ciryn, log 2026-12-02 01:36-01:39: "место высадки в городе" "left out, no path").
        // The earliest such step of the objective is the step; the assistant offers to board the boat first.
        if (!places.empty() && places[0]->name.find(L"лодк") != std::wstring::npos) {
            place = places[0];
            gate = nullptr;
        }
        // A shut way before a later place of the story does not go before an earlier place in reach: Eaves of
        // Fangorn's Objective02 named "сначала: дойти до места Captors Camp Outside" while its first place, at
        // the start, could be walked to (tools\audit_assist.py "gatefirst", 2026-12-03). The earliest place
        // in reach is the step then; the opening comes when the story gets there.
        if (gate && cutFirst < 0x100)
            for (const Entry* p : places)
                if ((p->id & 0xFFu) < cutFirst && (HasLeadNear(p->x, p->y) || PlaceReachable(s, p->x, p->y) != 0)) {
                    gate = nullptr;
                    break;
                }
        if (!place && haveLive) {
            for (const Entry* p : places)
                if (std::hypot(p->x - tx, p->y - ty) < 100.f) { place = p; fromLive = true; break; }
            // A live step that is none of the guide's places stands in only when the guide has no
            // place at all: before an objective shows, its chain can lead into an earlier story
            // (tools\audit_trace.py, 82 of 474 objectives at the missions' start, 2026-11-27).
            if (!place && places.empty()) place = liveEntry(), fromLive = true;
        }
        if (!place)
            for (const Entry* p : places)
                if (HasLeadNear(p->x, p->y) || PlaceReachable(s, p->x, p->y) != 0) { place = p; break; }
        // None of the guide's places can be walked to now, but the game's own tracer names one that can
        // (inside the active border): that one, rather than "Пока недоступно" (audit 2026-11-27).
        if (!place && !places.empty() && haveLive && !gate && !object && (s.maxX <= 0 || (tx < s.maxX && ty < s.maxY)))
            place = liveEntry(), fromLive = true;
        // Still none: a shut way between, whose opening the game waits for now and the unit can walk to,
        // goes first ("сначала ..., потом ..."); one the story opens only later says what comes before.
        float gx = 0, gy = 0;
        std::wstring openWords, laterWords;
        int opening = 0;
        if (!place && !places.empty() && !gate && !object && unit)
            opening = OpeningFor(unit, places[0]->x, places[0]->y, gx, gy, openWords, laterWords);
        if (opening == 1) place = places[0];
        bool closedNow = !place && !gate && !object && (!places.empty() || cut);  // nothing of it in reach now
        const Entry* step = gate ? gate : place ? place : object;
        Entry c;
        std::wstring stepName = step ? step->name : L"";
        if (step) {
            c = *step;
            c.id = step->id ^ kCurrentStepId;
            c.live = fromLive;
            if (opening == 1) {
                c.x = gx, c.y = gy;
                stepName = L"сначала " + openWords + L", потом " + step->name;
            }
            // A place behind a door its lead's script still has to open: the lead is the step now,
            // when the game's path check (asked at most every 5 s per place) says no walk gets there.
            if (opening != 1 && !step->addr && HasLeadNear(step->x, step->y)) {
                // Kept per unit too: another hero selected may stand on the other side of the door (audit 4).
                static std::map<std::tuple<uint32_t, int, int>, std::pair<DWORD, const GuidePlace*>> cache;
                auto key = std::make_tuple(unit, (int)step->x, (int)step->y);
                if (cache.size() > 500) cache.clear();
                auto it = cache.find(key);
                if (it == cache.end() || GetTickCount() - it->second.first > 5000) {
                    const GuidePlace* lead = nullptr;
                    float ux = 0, uy = 0, uz = 0;
                    if (unit) ReadPosition(unit, ux, uy, uz);
                    if (unit && PathNear(unit, step->x, step->y, uz) == 0) lead = LeadFor(unit, step->x, step->y, uz);
                    it = cache.insert_or_assign(key, std::make_pair(GetTickCount(), lead)).first;
                }
                if (const GuidePlace* l = it->second.second) {
                    c.x = l->x, c.y = l->y;
                    stepName = L"сначала " + l->words + L", потом " + step->name;
                }
            }
        } else {
            c.id = kObjectiveId | kCurrentStepId | (uint32_t)o->index;
            c.category = kTargets;
            c.kind = kAll;
            c.placed = false;
            c.tmpl = o->tag;
            c.nameSource = "lotr.str";
        }
        c.group = "#C";
        c.objective = o->tag;
        c.order = 1 + (uint32_t)add.size();
        std::wstring text = ObjectiveText(o->tag);
        while (!text.empty() && (text.back() == L'.' || text.back() == L' ')) text.pop_back();
        if (closedNow) {
            // Lighting the Beacons, Rath Dinen while its approach is shut: listed, last, with no walk.
            c = Entry();
            c.id = kObjectiveId | kCurrentStepId | (uint32_t)o->index;
            c.category = kTargets;
            c.kind = kAll;
            c.placed = false;
            c.tmpl = o->tag;
            c.nameSource = "lotr.str";
            c.group = "#C";
            c.objective = o->tag;
            c.order = 1000 + (uint32_t)add.size();
            // What the way waits for, by the game's tracer of its opening scripts (Bergil behind the Sixth
            // Level Gate: Rath Dinen and the armour first); a cut-off target says its own shut way.
            c.name = text + L". Пока недоступно: " +
                     (!laterWords.empty()          ? L"путь закрыт, сначала " + laterWords
                      : places.empty() && cut      ? cut->name
                                                   : std::wstring(L"путь закрыт, сначала другие задания"));
            c.blocked = true;  // RouteStart and Ctrl+End say so instead of walking into the wall
            add.push_back(c);
            continue;
        }
        c.name = step ? text + L". Сейчас: " + stepName : text + L". Места на карте нет, Shift+Home: что ждёт игра";
        {
            ObjTraceStepInfo st;
            uint32_t hero = HeroFor(stepName, Selection());
            if (ReentryNeeded(o->tag, hero ? hero : unit, st))
                c.name += L". Игра не засчитала вход в зону: Ctrl+Shift+End выведет героя из неё и введёт снова";
        }
        add.push_back(c);
    }
    s.entries.insert(s.entries.end(), add.begin(), add.end());
}

// Where to go when the list in hand has no place: between objectives ("задания" is empty after
// Survive the orc ambush, Gladden Fields 2026-11-05 23:46) or under an objective with none of its
// own ("Speak to heroes"). A point the mission marked on the radar in the last five minutes, then
// the game's light, then a place of an open objective, then the story.
const Entry* NextStep(const Scan& s) {
    const Entry* ping = nullptr;
    for (const Entry& e : s.entries) {
        auto t = g_pingTick.find(e.id);
        if (e.ping && !e.hidden && t != g_pingTick.end() && GetTickCount() - t->second < 300000 && (!ping || e.order > ping->order)) ping = &e;
    }
    if (ping) return ping;
    const Entry* best = nullptr;
    int bestRank = 3;
    for (const Entry& e : s.entries) {
        if (e.category != kTargets || e.hidden || e.blocked) continue;
        int rank = !strcmp(e.shelf, "#G") ? 0 : !e.group.empty() ? 1 : !strcmp(e.shelf, "#S") ? 2 : 3;
        if (rank > bestRank || rank == 3) continue;
        bool better = !best || rank < bestRank || (rank == 2 && e.order < best->order) ||
                      ((rank < 2 || e.order == best->order) && Dist(e) < Dist(*best));
        if (better) best = &e, bestRank = rank;
    }
    return best;
}

const Entry* FindId(const Scan& s, uint32_t id) {
    for (const Entry& e : s.entries)
        if (e.id == id) return &e;
    return nullptr;
}

bool InCurrent(const Entry& e) {
    if (e.hidden || e.category != g_category || (e.addr && e.id == g_refId)) return false;
    if (g_category == kTargets)
        return g_targetKey == "#A" || e.group == g_targetKey || (e.group.empty() && g_targetKey == e.shelf);
    if (e.decor && g_category != kMine) return false;
    int kind = HasKinds(g_category) ? g_kind[g_category] : kAll;
    int sub = CurrentSub();
    return (kind == kAll || e.kind == kind) && (!sub || e.sub == sub);
}

// Rebuilds the current list. Objects: nearest first when fresh; otherwise the order
// the player is paging through is kept, gone objects drop out and new ones go at the
// end, nearest first. Events: always newest first. Objectives: in the map's order.
void Reorder(const Scan& s, bool fresh) {
    if (g_category == kTargets) {
        std::vector<std::string> groups = TargetGroups(s);
        if (std::find(groups.begin(), groups.end(), g_targetKey) == groups.end()) {
            PickTargetGroup(groups, groups[0]);
            fresh = true;
        }
    }
    std::vector<const Entry*> in;
    if (g_category == kTargets && g_targetKey != "#C") {
        std::vector<std::pair<float, float>> pts;
        for (const Entry& e : s.entries)
            if (InCurrent(e) && !e.addr && !e.blocked && !e.gateStep && !strcmp(e.nameSource, "guides.ini")) pts.push_back({e.x, e.y});
        PrefetchReachable(s, pts);
    }
    for (const Entry& e : s.entries)
        if (InCurrent(e) && !InactiveTarget(s, e)) in.push_back(&e);
    if (g_category == kEvents) {
        std::stable_sort(in.begin(), in.end(), [](const Entry* a, const Entry* b) { return a->order > b->order; });
        fresh = true;
    } else if (g_category == kObjectives || (g_category == kTargets && g_targetKey == "#C")) {
        // "сейчас": the game's marker, the main objectives, then the bonus ones (AddCurrentSteps).
        std::stable_sort(in.begin(), in.end(), [](const Entry* a, const Entry* b) { return a->order < b->order; });
        fresh = true;
    } else {
        // Targets: the ~50 chatty hobbits of the Shire come after what the objectives need.
        auto chatter = [](const Entry* e) { return e->category == kTargets && UpperA(e->tmpl) == "AOTRDIALOGUEDOTS"; };
        std::stable_sort(in.begin(), in.end(), [&](const Entry* a, const Entry* b) {
            bool ca = chatter(a), cb = chatter(b);
            return ca != cb ? cb : Dist(*a) < Dist(*b);
        });
    }
    std::vector<uint32_t>& order = CurrentOrder();
    uint32_t current = g_index >= 0 && g_index < (int)order.size() ? order[g_index] : 0;
    std::vector<uint32_t> next;
    std::set<uint32_t> present;
    for (const Entry* e : in) present.insert(e->id);
    if (!fresh)
        for (uint32_t id : order)
            if (present.count(id)) next.push_back(id);
    std::set<uint32_t> kept(next.begin(), next.end());
    for (const Entry* e : in)
        if (!kept.count(e->id)) next.push_back(e->id);
    order = next;
    g_index = -1;
    if (current)
        for (size_t i = 0; i < order.size(); ++i)
            if (order[i] == current) g_index = (int)i;
}

// Scans, updates the reference and the current list. Returns the scan.
Scan Refresh(bool forceFresh, bool& resorted) {
    // Shut ways and "сейчас" mark and add targets only: in "мои" or "чужие" a key asked the tracer and
    // 17-22 path checks for nothing (60-150 ms, log 2026-11-27 18:26:41-18:26:58; audit 3).
    Scan s = RunScan(g_category == kTargets);
    uint32_t oldRef = g_refId;
    bool hadRef = g_haveRef;
    UpdateReference(s);
    resorted = forceFresh || !hadRef || g_refId != oldRef ||
               std::hypot(g_refX - g_sortX, g_refY - g_sortY) > kResortDistance;
    if (resorted) { g_sortX = g_refX; g_sortY = g_refY; }
    Reorder(s, resorted);
    if (resorted && g_category != kEvents && g_category != kObjectives) g_index = -1;
    return s;
}

std::wstring Describe(const Entry& e) {
    if (!e.placed) return e.name;
    float x = e.x, y = e.y, z = e.z;
    if (e.addr) ReadPosition(e.addr, x, y, z);  // live position (the scan is a few ms old)
    float dx = x - g_refX, dy = y - g_refY;
    std::wstring t = e.name;
    if (e.soldiers > 0) t += L", в отряде " + std::to_wstring(e.soldiers);
    // Damaged heroes, units and buildings say their health (whole ones stay short).
    if (e.addr && e.soldiers == 0 && !IsHordeObject(e.addr)) {
        int p = HealthPercent(e.addr);
        if (p > 0 && p < 100) t += L", здоровье " + std::to_wstring(p) + L"%";
    }
    if ((e.category == kOthers || e.category == kAllies) && !e.side.empty()) t += L", " + Widen(e.side.c_str());
    t += L", " + Metres(std::hypot(dx, dy));
    if (std::hypot(dx, dy) >= kUnitsPerMetre) t += L", " + Direction(dx, dy);
    return t;
}

void LogObjectives(const Scan& s) {
    for (const Entry& e : s.entries) {
        if (e.category != kObjectives) continue;
        auto it = g_objectiveSecond.find(e.order);
        if (it != g_objectiveSecond.end() && it->second == e.owner) continue;
        g_objectiveSecond[e.order] = e.owner;
        wchar_t b[160];
        swprintf_s(b, L"objectives: [%u] %S second dword %08X", e.order, e.tmpl.c_str(), e.owner);
        LogLine(b);
    }
}

std::wstring NothingWords() {
    if (g_category == kMine && g_kind[kMine] == kAll && g_haveRef && !g_refName.empty())
        return PlaceName() + L": кроме " + g_refName + L" ничего нет";
    return PlaceName() + L": ничего нет";
}

void SpeakCurrent(const Scan& s, const std::wstring& prefix) {
    const std::vector<uint32_t>& order = CurrentOrder();
    if (order.empty()) {
        std::wstring next;
        if (g_category == kObjectives)
            if (const Entry* e = NextStep(s)) next = L" Дальше: " + Describe(*e) + L". Ctrl+Shift+End идти туда.";
        Speak(prefix + NothingWords() + next, true);
        LogLine(L"scanner: empty " + PlaceName());
        return;
    }
    if (g_index < 0 || g_index >= (int)order.size()) g_index = 0;
    const Entry* e = FindId(s, order[g_index]);
    if (!e) {
        Speak(prefix + L"объект исчез", true);
        return;
    }
    std::wstring text = prefix + Describe(*e) + L", " + std::to_wstring(g_index + 1) + L" из " +
                        std::to_wstring(order.size());
    Speak(text, true);
    wchar_t b[200];
    swprintf_s(b, L"scanner: id %08X %S at (%.0f, %.0f) ref id %u (%.0f, %.0f) scan %.1f ms -> ", e->id,
               e->tmpl.c_str(), e->x, e->y, g_refId, g_refX, g_refY, s.ms);
    LogLine(b + text);
    if (g_category == kObjectives) LogObjectives(s);
}

std::wstring ReferencePrefix(uint32_t oldRef) {
    if (!g_haveRef) return L"Нет точки отсчёта. ";
    return g_refId != oldRef ? L"От " + g_refName + L". " : L"";
}

// "Feredir 4, Builder": names in selection order, each with its count when more than one.
std::wstring SelectionWords(const std::vector<uint32_t>& sel) {
    std::vector<std::pair<std::wstring, int>> groups;
    for (uint32_t o : sel) {
        std::wstring n = NameOf(o);
        auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == n; });
        if (it == groups.end()) groups.push_back({n, 1});
        else ++it->second;
    }
    std::wstring t;
    for (size_t i = 0; i < groups.size() && i < 6; ++i) {
        if (i) t += L", ";
        t += groups[i].first;
        if (groups[i].second > 1) t += L" " + std::to_wstring(groups[i].second);
    }
    if (groups.size() > 6) t += L" и другие";
    return t;
}

std::wstring MoneyWords() {
    uint32_t local = LocalPlayer();
    std::wstring t = local && U32(local + kPlayerMoneyVt) == kMoneyVtable ? L"Деньги " + std::to_wstring(U32(local + kPlayerMoney))
                                                                           : std::wstring(L"Деньги не найдены");
    int used = 0, total = 0;
    if (local && CommandPoints(local, used, total) && total > 0)
        t += L". Командные очки: занято " + std::to_wstring(used) + L" из " + std::to_wstring(total) + L", свободно " +
             std::to_wstring((std::max)(0, total - used));
    return t;
}

// End: what is selected; with nothing selected, the money (player's choice 2026-11-01).
// Shift+End: the money always.
// Other sides' and neutral units within 30 m of a unit: mission scripts test it as
// UNIT_THREAT_LEVEL ... 300 (Gladden Fields: Isildur shows himself only to Elendur within
// 120 units with threat 0 inside 300 units; map scripts read 2026-11-01).
std::wstring NearbyEnemies(uint32_t unit) {
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    Scan s = RunScan();
    int n = 0;
    const Entry* nearest = nullptr;
    float best = 1e30f;
    for (const Entry& e : s.entries) {
        if ((e.category != kOthers && e.category != kNeutral) || e.kind == kBuildings || !e.addr) continue;
        float d = std::hypot(e.x - ux, e.y - uy);
        if (d > 300.f) continue;
        ++n;
        if (d < best) best = d, nearest = &e;
    }
    if (!n) return L"Чужих в 30 метрах нет.";
    return L"Чужих в 30 метрах: " + std::to_wstring(n) + L", ближайший " + nearest->name + L", " +
           std::to_wstring((int)std::lround(best / kUnitsPerMetre)) + L" м.";
}

void Status(bool moneyOnly) {
    std::vector<uint32_t> sel = Selection();
    if (!moneyOnly && sel.empty()) { Speak(L"Ничего не выделено", true); return; }
    std::wstring t = moneyOnly ? MoneyWords() : L"Выделено: " + SelectionWords(sel);
    if (!moneyOnly && !sel.empty()) {
        std::wstring health = SelectionHealthWords(sel);
        // One selected: what the game's own unit tooltip adds (UnitTooltip_Build 0x8EBC61): full
        // health in points, rank (TOOLTIP:Rank, Object_GetRankLevel) and battles fought (object +0x488).
        if (sel.size() == 1) {
            float cur = 0, max = 0;
            if (!IsHordeObject(sel[0]) && ReadHealth(sel[0], cur, max))
                health += L" " + std::to_wstring((int)std::ceil(cur)) + L" из " + std::to_wstring((int)std::lround(max)) + L".";
            const ObjectInfo* si = TemplateOf(U32(sel[0] + kObjTemplate)).info;
            int rank = si && si->Has("STRUCTURE") ? 0 : ObjectRank(sel[0]);  // a fortress said "Ранг 1"
            if (rank > 0) health += L" Ранг " + std::to_wstring(rank) + L".";
            int battles = (int)U32(sel[0] + 0x488);
            if (battles > 0 && battles < 100000) health += L" Битв: " + std::to_wstring(battles) + L".";
        }
        t += L". " + (health.empty() ? L"" : health + L" ") + NearbyEnemies(sel[0]);
    }
    // Х: the mission's running countdowns after the money.
    if (moneyOnly) {
        std::wstring timers = HintsTimersWords();
        if (!timers.empty()) t += L". " + timers;
    }
    Speak(t, true);
    uint32_t local = LocalPlayer();
    wchar_t b[160];
    swprintf_s(b, L"scanner: status local %08X +6C %u +70 %u -> ", local, local ? U32(local + 0x6C) : 0,
               local ? U32(local + 0x70) : 0);
    LogLine(b + t);
}

uint32_t PendingPlace() {
    uint32_t ui = U32(kTheInGameUI);
    if (!Ptr(ui)) return 0;
    if (!g_templateVtable) {
        // A live object's template: the dead ones left of the last battle may hold freed memory.
        uint32_t first = 0;
        for (uint32_t p : GameObjects())
            if (!Dead(p)) { first = p; break; }
        if (!first) return 0;
        g_templateVtable = U32(U32(first + kObjTemplate));
    }
    uint32_t v = U32(ui + kUiPendingPlace);
    return Ptr(v) && g_templateVtable && U32(v) == g_templateVtable ? v : 0;
}

std::wstring BuildingWords(const TemplateInfo& t, bool withDescription) {
    std::wstring w = t.info && !t.info->displayName.empty() ? t.info->displayName : CleanName(t.name);
    if (t.info && t.info->buildCost > 0) w += L", цена " + std::to_wstring(t.info->buildCost);
    if (withDescription) w += L". " + (t.info && !t.info->description.empty() ? t.info->description : L"нет описания");
    return w;
}

bool CameraTo(float x, float y, float z);
void ClickWindowCentre(bool right);
bool CursorToWindowCentre(POINT& pt);

// Resource buildings (TerrainResourceBehavior): the game's own claim share at the camera's centre,
// where Enter puts the building (the click lands at the window centre).
std::wstring ResourceHereWords(const TemplateInfo& t) {
    if (!t.info || t.info->resourceRadius <= 0) return L"";
    float cx = 0, cy = 0;
    CameraPosition(cx, cy);
    std::vector<float> f = ClaimableFractions({{cx, cy}}, t.info->resourceRadius, t.info->resourceHigh);
    if (f.empty() || f[0] < 0) return L"";
    return L". Доход на этом месте " + std::to_wstring((int)std::floor(f[0] * 100.f + 0.5f)) +
           L"%. Shift+End: найти место выгоднее";
}

// Shift+End while placing a resource building: the points within 40 m of the camera's centre, every
// 5 m, asked of the game's TerrainResourceManager; the camera goes to the best one (the nearest of
// equal ones), where Enter places the building. Whether the ground there takes a building is the
// game's to say at the click ("Не поставлено" then; press again for the next best).
std::vector<std::pair<float, float>> g_siteQueue;  // the remaining good sites, best first
uint32_t g_siteTemplate = 0;
std::pair<float, float> g_siteLast{0.f, 0.f};  // where the camera was sent last

void BestResourceSite(const TemplateInfo& t) {
    float cx = 0, cy = 0;
    CameraPosition(cx, cy);
    uint32_t key = PendingPlace();
    bool moved = std::hypot(cx - g_siteLast.first, cy - g_siteLast.second) > 100.f;  // the player went elsewhere
    if (key != g_siteTemplate || g_siteQueue.empty() || moved) {
        g_siteTemplate = key;
        g_siteQueue.clear();
        std::vector<std::pair<float, float>> pts;
        for (int dx = -8; dx <= 8; ++dx)
            for (int dy = -8; dy <= 8; ++dy)
                if (dx * dx + dy * dy <= 64) pts.push_back({cx + dx * 50.f, cy + dy * 50.f});
        std::vector<float> f = ClaimableFractions(pts, t.info->resourceRadius, t.info->resourceHigh);
        if (f.empty()) { Speak(L"Игра не ответила, сколько земли свободно", true); return; }
        std::vector<size_t> idx(pts.size());
        for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
        std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
            if (std::fabs(f[a] - f[b]) > 0.02f) return f[a] > f[b];
            return std::hypot(pts[a].first - cx, pts[a].second - cy) < std::hypot(pts[b].first - cx, pts[b].second - cy);
        });
        // Keep the best few that stand apart, so "the next one" is really another place.
        for (size_t i : idx) {
            bool apart = true;
            for (const auto& q : g_siteQueue) apart &= std::hypot(q.first - pts[i].first, q.second - pts[i].second) >= 150.f;
            if (apart) g_siteQueue.push_back(pts[i]);
            if (g_siteQueue.size() >= 5) break;
        }
        wchar_t b[120];
        swprintf_s(b, L"placement: best sites around (%.0f, %.0f): %zu kept, top %.2f", cx, cy, g_siteQueue.size(), f[idx[0]]);
        LogLine(b);
    }
    if (g_siteQueue.empty()) return;
    auto p = g_siteQueue.front();
    g_siteQueue.erase(g_siteQueue.begin());
    std::vector<float> f = ClaimableFractions({p}, t.info->resourceRadius, t.info->resourceHigh);
    int pct = f.empty() ? -1 : (int)std::floor(f[0] * 100.f + 0.5f);
    float dx = p.first - cx, dy = p.second - cy;
    if (!CameraTo(p.first, p.second, 0)) { Speak(L"Камера не дошла до места", true); return; }
    POINT pt;
    CursorToWindowCentre(pt);
    g_siteLast = p;
    std::wstring w = L"Место: доход " + std::to_wstring(pct) + L"%, " + Metres(std::hypot(dx, dy)) +
                     (std::hypot(dx, dy) >= kUnitsPerMetre ? L", " + Direction(dx, dy) : L"") +
                     L". Enter поставить, Shift+End следующее место";
    Speak(w, true);
    LogLine(L"placement: site -> " + w);
}

// The game's reason a building cannot stand at a point (gamethread.h BuildLegality).
std::wstring LegalWords(int code) {
    switch (code) {
        case 0: return L"можно строить";
        case 2: return L"строителю не пройти туда";
        case 3: return L"слишком близко к ресурсам";
        case 4: return L"место не разведано";
        case 5: return L"земля неровная";
        case 6: return L"запретная местность";
        case 8: return L"мешают другие объекты";
        case 9: return L"слишком далеко от нужного здания";
        default: return L"игра не разрешает строить здесь";
    }
}

// Enter while a building waits for placement (2026-11-27: on Gundabad and Durthang 13 clicks in a row
// said "Не поставлено" and nothing told where it could stand). The game is asked first, the way its
// own placement asks: when the camera's centre takes no building, the nearest point within 40 m that
// does (rings 4 m apart) gets the camera and the click. False: not handled, the plain click goes on.
bool PlaceAtLegal() {
    uint32_t t = PendingPlace();
    if (!t) return false;
    float cx = 0, cy = 0;
    CameraPosition(cx, cy);
    std::vector<uint32_t> sel = Selection();
    uint32_t builder = sel.empty() ? 0 : sel[0];
    std::vector<int> here = BuildLegality(t, builder, 0.f, {{cx, cy}});
    if (here.empty() || here[0] == 0) return false;
    std::vector<std::pair<float, float>> pts;
    for (float r = 40.f; r <= 400.f; r += 40.f) {
        int n = (std::max)(8, (int)(6.2832f * r / 40.f));
        for (int k = 0; k < n; ++k) pts.push_back({cx + r * std::cos(6.2832f * k / n), cy + r * std::sin(6.2832f * k / n)});
    }
    std::vector<int> codes = BuildLegality(t, builder, 0.f, pts);
    size_t best = pts.size();
    for (size_t i = 0; i < codes.size(); ++i)
        if (codes[i] == 0) { best = i; break; }  // rings go outward: the first is the nearest
    wchar_t b[160];
    swprintf_s(b, L"placement: centre (%.0f, %.0f) code %d, %zu points asked, nearest legal %s", cx, cy, here[0], pts.size(),
               best < pts.size() ? (std::to_wstring((int)pts[best].first) + L" " + std::to_wstring((int)pts[best].second)).c_str() : L"none");
    LogLine(b);
    if (codes.empty()) return false;
    if (best == pts.size()) {
        Speak(L"Здесь строить нельзя: " + LegalWords(here[0]) + L". В 40 метрах вокруг места тоже нет. Сдвиньте камеру или выберите другое здание.", true);
        return true;
    }
    float x = pts[best].first, y = pts[best].second, dx = x - cx, dy = y - cy;
    if (!CameraTo(x, y, 0)) { Speak(L"Камера не дошла до места", true); return true; }
    POINT pt;
    CursorToWindowCentre(pt);
    Sleep(120);
    ClickWindowCentre(false);
    Sleep(350);
    if (PendingPlace())
        Speak(L"Не поставлено и рядом. Нажмите ещё раз или сдвиньте камеру.", true);
    else
        Speak(L"Поставлено рядом: " + Metres(std::hypot(dx, dy)) + L", " + Direction(dx, dy) + L". В центре " + LegalWords(here[0]) + L".", true);
    return true;
}

// End while placing: whether the camera's centre takes the building, by the game's own check.
std::wstring LegalHereWords(uint32_t t) {
    float cx = 0, cy = 0;
    CameraPosition(cx, cy);
    std::vector<uint32_t> sel = Selection();
    std::vector<int> here = BuildLegality(t, sel.empty() ? 0 : sel[0], 0.f, {{cx, cy}});
    if (here.empty()) return L"";
    return here[0] == 0 ? L". Здесь можно строить" : L". Здесь нельзя: " + LegalWords(here[0]) + L", Enter найдёт место рядом";
}

void WatchPlacement() {
    uint32_t cur = PendingPlace();
    if (cur == g_pendingPlace) return;
    uint32_t old = g_pendingPlace;
    g_pendingPlace = cur;
    LogLine(L"placement: " + Widen(old ? TemplateOf(old).name.c_str() : "0") + L" -> " +
            Widen(cur ? TemplateOf(cur).name.c_str() : "0"));
    if (!cur) return;
    std::wstring t = L"Постройка: " + BuildingWords(TemplateOf(cur), false);
    Speak(t, true);
    LogLine(L"placement: spoken -> " + t);
}

// The entry the player is on, re-read from a fresh scan (no re-sorting).
const Entry* CurrentEntry(const Scan& s) {
    const std::vector<uint32_t>& order = CurrentOrder();
    if (order.empty()) return nullptr;
    int i = g_index < 0 || g_index >= (int)order.size() ? 0 : g_index;
    return FindId(s, order[i]);
}

// Shift+Home: what the current entry is for (the tooltip of the button that builds it).
void DescribeCurrent() {
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    if (!e) { Speak(L"Нет объекта", true); return; }
    std::wstring t;
    if (e->category == kEvents) t = e->name + L". Место, к которому игра переводит камеру пробелом.";
    else if (e->category == kObjectives) {
        t = e->name;
        auto g = g_guides.find(UpperA(e->tmpl));
        if (g != g_guides.end() && !g->second.say.empty()) t += L". " + g->second.say;
        std::wstring live = ObjTraceExplain(e->tmpl);  // the game's own answer, objtrace.cpp
        if (!live.empty()) t += L". " + live;
    }
    else if (e->category == kTargets && e->group == "#C" && !e->objective.empty()) {
        t = e->name;
        auto g = g_guides.find(UpperA(e->objective));
        if (g != g_guides.end() && !g->second.say.empty()) t += L". " + g->second.say;
        std::wstring live = ObjTraceExplain(e->objective);
        if (!live.empty()) t += L". " + live;
    }
    else if (e->category == kTargets && !e->group.empty()) {
        std::wstring live = ObjTraceExplain(e->group);
        t = e->name + (live.empty() ? L". Место для задания." : L". " + live);
    }
    else {
        const ObjectInfo* info = ObjectsDbFind(e->tmpl);
        t = e->name + L". " + (info && !info->description.empty() ? info->description : L"нет описания");
    }
    Speak(t, true);
    LogLine(L"scanner: describe id " + std::to_wstring(e->id) + L" -> " + t);
}

// The camera looks at the centre of the game window: the cursor goes there, on the target.
bool CursorToWindowCentre(POINT& pt) {
    RECT rc;
    if (!g_wnd || !GetClientRect(g_wnd, &rc)) return false;
    pt = {(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
    ClientToScreen(g_wnd, &pt);
    SetCursorPos(pt.x, pt.y);
    return true;
}

void ClickWindowCentre(bool right) {
    POINT pt;
    if (!CursorToWindowCentre(pt)) return;
    Sleep(40);
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    SendInput(1, &in[0], sizeof(INPUT));
    Sleep(60);
    SendInput(1, &in[1], sizeof(INPUT));
    wchar_t b[80];
    swprintf_s(b, L"order: %s click at screen (%ld, %ld)", right ? L"right" : L"left", pt.x, pt.y);
    LogLine(b);
}

void RightClickWindowCentre() { ClickWindowCentre(true); }

// Camera onto a point, waiting until the game thread has moved it. False when it did not.
bool CameraTo(float x, float y, float z) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CameraLookAt(x, y, z, done);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    float cx, cy;
    CameraPosition(cx, cy);
    return ran && std::hypot(cx - x, cy - y) < 50.f;
}

// Move order for the selected units straight through the game's message stream, waiting
// until the game thread has sent it. False when it was refused or did not run.
bool DirectMove(float x, float y, float z) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    MoveSelectedTo(x, y, z, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    return ran && ok;
}

// Auto-walk onto "| auto" targets. The objects already on the map when the battle
// starts are the mission's store of pictures (Council of Elrond keeps all nine riddle
// pictures at about (80, 615); its scripts create copies on the answer waypoints, test
// of 2026-11-01 05:04), so only objects created later count. A target waits until one
// of the player's units is within 60 m; then the order is given (camera to the target,
// right click), repeated every 1.5 s while the picture exists, until the unit stands on it.
constexpr float kAutoReach = 600.f;
bool g_autoBaseline = false;
std::set<uint32_t> g_autoPre, g_autoDone, g_autoWaiting;
uint32_t g_autoTarget = 0, g_autoUnit = 0;
int g_autoTries = 0;
DWORD g_autoLast = 0;

// The unit to send: the selected one when it is near the target, else the player's
// nearest hero (then any unit) within 60 m, selected with a left click.
// The selected unit nearest to the target, if within 60 m.
uint32_t SelectedNear(float tx, float ty) {
    uint32_t best = 0;
    float bestD = kAutoReach;
    for (uint32_t o : Selection()) {
        float x, y, z;
        ReadPosition(o, x, y, z);
        float d = std::hypot(x - tx, y - ty);
        if (d < bestD) bestD = d, best = o;
    }
    return best;
}

// Q selects every unit the player controls (the player, 2026-11-01; in the riddles
// only Bilbo). Sent by scan code so the keyboard layout does not matter.
DWORD g_ownQAt = 0;  // the mod's own Q: the army is not added to it (SelectAllTick)
void PressSelectAll() {
    g_ownQAt = GetTickCount();
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wScan = in[1].ki.wScan = 0x10;  // Q
    in[0].ki.dwFlags = KEYEVENTF_SCANCODE;
    in[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    SendInput(1, &in[0], sizeof(INPUT));
    Sleep(50);
    SendInput(1, &in[1], sizeof(INPUT));
    LogLine(L"auto: pressed Q (select all)");
}

uint32_t AutoWalker(const Scan& s, float tx, float ty) {
    if (uint32_t u = SelectedNear(tx, ty)) return u;
    PressSelectAll();
    Sleep(200);
    if (uint32_t u = SelectedNear(tx, ty)) return u;
    uint32_t best = 0;
    float bestD = kAutoReach;
    bool bestHero = false;
    for (const Entry& e : s.entries) {
        if (!e.addr || e.category != kMine || e.kind == kBuildings) continue;
        float d = std::hypot(e.x - tx, e.y - ty);
        bool hero = e.kind == kHeroes;
        if (d < kAutoReach && ((hero && !bestHero) || (hero == bestHero && d < bestD))) best = e.addr, bestD = d, bestHero = hero;
    }
    if (!best) return 0;
    float x, y, z;
    ReadPosition(best, x, y, z);
    if (!CameraTo(x, y, z)) return 0;
    Sleep(100);
    ClickWindowCentre(false);
    Sleep(150);
    return SelectedNear(tx, ty);
}

// The selected unit counts whoever owns it: in the riddles Bilbo belongs to the team
// "PlyrCivilian/Bilbo", not to the player (test 2026-11-01 05:12: the target waited
// although Bilbo was selected 4 m away).
bool OwnUnitNear(const Scan& s, float tx, float ty) {
    for (uint32_t o : Selection()) {
        float x, y, z;
        ReadPosition(o, x, y, z);
        if (std::hypot(x - tx, y - ty) < kAutoReach) return true;
    }
    for (const Entry& e : s.entries)
        if (e.addr && e.category == kMine && e.kind != kBuildings && std::hypot(e.x - tx, e.y - ty) < kAutoReach)
            return true;
    return false;
}

void AutoWalk(const Scan& s) {
    if (!g_autoBaseline) {
        g_autoBaseline = true;
        for (const Entry& e : s.entries)
            if (e.autoWalk) g_autoPre.insert(e.id);
        LogLine(L"auto: " + std::to_wstring(g_autoPre.size()) + L" auto targets already on the map, left alone");
        return;
    }
    const Entry* target = nullptr;
    for (const Entry& e : s.entries) {
        if (!e.autoWalk || g_autoPre.count(e.id) || g_autoDone.count(e.id)) continue;
        if (e.id == g_autoTarget) { target = &e; break; }
        if (!target) target = &e;
    }
    if (!target) { g_autoTarget = 0; return; }
    float tx, ty, tz;
    ReadPosition(target->addr, tx, ty, tz);
    if (target->id != g_autoTarget) {
        if (!OwnUnitNear(s, tx, ty)) {
            if (g_autoWaiting.insert(target->id).second) {
                std::vector<uint32_t> sel = Selection();
                float sx = 0, sy = 0, sz = 0;
                if (!sel.empty()) ReadPosition(sel[0], sx, sy, sz);
                wchar_t b[220];
                swprintf_s(b, L"auto: id %u at (%.0f, %.0f) waits for a unit within 60 m; selected %zu, first %s at "
                              L"(%.0f, %.0f) owner %08X, local %08X",
                           target->id, tx, ty, sel.size(), sel.empty() ? L"-" : NameOf(sel[0]).c_str(), sx, sy,
                           sel.empty() ? 0 : OwnerOf(sel[0]), LocalPlayer());
                LogLine(b);
            }
            return;
        }
        g_autoTarget = target->id;
        g_autoTries = 0;
        g_autoUnit = 0;
        g_autoLast = 0;
        Speak(L"Ответ: " + target->name + L". Веду героя.", true);
    }
    if (g_autoUnit && IsObject(g_autoUnit)) {
        float ux, uy, uz;
        ReadPosition(g_autoUnit, ux, uy, uz);
        if (std::hypot(ux - tx, uy - ty) < 12.f) {
            LogLine(L"auto: unit on target id " + std::to_wstring(target->id));
            g_autoDone.insert(target->id);
            g_autoTarget = 0;
            return;
        }
    }
    // Scenes can block orders for a while (Gollum talks between riddles): the order is
    // repeated every 1.5 s for as long as the picture is there, 40 times at most.
    if (g_autoTries >= 40) {
        LogLine(L"auto: gave up on id " + std::to_wstring(target->id) + L" after 40 orders");
        g_autoDone.insert(target->id);
        g_autoTarget = 0;
        Speak(L"Не удалось довести героя до ответа", true);
        return;
    }
    if (GetTickCount() - g_autoLast < 1500) return;
    g_autoLast = GetTickCount();
    uint32_t unit = AutoWalker(s, tx, ty);
    if (!unit) { LogLine(L"auto: no unit could be selected near the target"); return; }
    g_autoUnit = unit;
    if (!CameraTo(tx, ty, tz)) { LogLine(L"auto: camera did not reach the target"); return; }
    ++g_autoTries;
    Sleep(100);
    if (!DirectMove(tx, ty, tz)) ClickWindowCentre(true);
    wchar_t b[160];
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    swprintf_s(b, L"auto: order %d, %s at (%.0f, %.0f) to id %u at (%.0f, %.0f)", g_autoTries, NameOf(unit).c_str(), ux,
               uy, target->id, tx, ty);
    LogLine(b);
}

// The guide place of an objective nearest to the selected unit (else to the camera).
const Entry* NearestGuidePlace(const Scan& s, const std::string& tag) {
    float rx = 0, ry = 0, rz = 0;
    std::vector<uint32_t> sel = Selection();
    if (!sel.empty()) ReadPosition(sel[0], rx, ry, rz);
    else CameraPosition(rx, ry);
    const Entry* best = nullptr;
    float bestD = 1e30f;
    for (const Entry& o : s.entries) {
        // Objectives with pick-ups only: "find 5 bushels" sends the unit to the nearest bushel.
        bool place = (strcmp(o.nameSource, "guides.ini") == 0 && o.tmpl == tag) || (o.gateStep && o.group == UpperA(tag));
        if (o.hidden || o.blocked || (!place && !((o.pickup || o.attack) && o.group == UpperA(tag)))) continue;
        float d = std::hypot(o.x - rx, o.y - ry);
        if (d < bestD) bestD = d, best = &o;
    }
    return best;
}

// The place of an entry for Ctrl+Home, Ctrl+End and Alt+End: an objective (or a "сейчас" line with no
// place) goes to its nearest guide place; a "сейчас" line the way to which is shut says why, as
// Ctrl+Shift+End does (until the audit of 2026-11-27 night both said "У задания нет места на карте").
// Null after saying why there is none.
const Entry* PlaceOfEntry(const Scan& s, const Entry* e) {
    if (e->placed) return e;
    if (e->group == "#C" && e->blocked) { Speak(e->name, true); return nullptr; }
    if (e->category == kObjectives || e->group == "#C") {
        const Entry* p = NearestGuidePlace(s, e->tmpl);
        // NextStep may name another objective's place: only for the old objectives list, not for a "сейчас"
        // line, whose Ctrl+End then went to a place of another objective (audit 4).
        if (!p && e->category == kObjectives) p = NextStep(s);
        if (p && p->placed) return p;
    }
    Speak(e->group == "#C" ? L"У задания нет места на карте. Shift+Home: что ждёт игра" : L"У задания нет места на карте", true);
    return nullptr;
}

// Ctrl+Home: camera and cursor to the current entry. Ctrl+End: also a right click on
// it (the game's own order for the selected units: move, attack, enter, capture).
// North pads hide behind the fortress from the tilted camera: a click there selects the
// fortress (log 2026-11-04 23:03:10, 23:05:58). So the game's own selection is called.
void SelectCurrent() {
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    // A place (guide point) has no object: the object standing on it is selected, nearest within
    // 10 m, buildings first (Fangorn's plot places said "Это не объект", log 2026-11-08 03:5x).
    if (e && !e->addr) {
        const Entry* best = nullptr;
        float bestD = 1e30f;
        bool bestBuilding = false;
        for (const Entry& o : s.entries) {
            if (!o.addr || o.hidden) continue;
            float d = std::hypot(o.x - e->x, o.y - e->y);
            if (d >= 10 * kUnitsPerMetre) continue;
            bool building = o.kind == kBuildings;
            if (!best || (building && !bestBuilding) || (building == bestBuilding && d < bestD)) best = &o, bestD = d, bestBuilding = building;
        }
        if (best) {
            LogLine(L"scanner: select at a place -> " + best->name);
            e = best;
        }
    }
    if (!e || !e->addr) { Speak(L"Это не объект", true); return; }
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SelectObjectDirect(e->addr, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    if (!ran || !ok) Speak(L"Не выделяется: " + e->name, true);
}

// Alt+End: the selected units go to the current entry fighting whatever they meet on the way
// (the game's attack-move, MSG_DO_ATTACKMOVETO), no camera, no click.
void AttackMoveCurrent() {
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    if (!e && g_category == kObjectives) e = NextStep(s);
    if (!e) { Speak(L"Нет объекта", true); return; }
    if (!(e = PlaceOfEntry(s, e))) return;
    std::vector<uint32_t> sel = Selection();
    if (sel.empty()) { Speak(L"Ничего не выделено", true); return; }
    float x = e->x, y = e->y, z = e->z;
    if (e->addr) ReadPosition(e->addr, x, y, z);
    bool sent = false;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    AttackMoveSelectedTo(x, y, z, done, &sent);
    if (done) { WaitForSingleObject(done, 1000); CloseHandle(done); }
    if (!sent) { Speak(L"Приказ не прошёл", true); return; }
    float ux, uy, uz;
    ReadPosition(sel[0], ux, uy, uz);
    Speak(L"С боем к: " + e->name + L", " + Metres(std::hypot(x - ux, y - uy)), true);
}

bool NoPathStep(uint32_t unit, float x, float y, float z, float& gx, float& gy, std::wstring& words);

void CameraOrOrder(bool order) {
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    if (!e && g_category == kObjectives) e = NextStep(s);
    if (!e) { Speak(L"Нет объекта", true); return; }
    if (!(e = PlaceOfEntry(s, e))) return;
    if (order && Selection().empty()) { Speak(L"Ничего не выделено", true); return; }
    float x = e->x, y = e->y, z = e->z;
    if (e->addr) ReadPosition(e->addr, x, y, z);
    // Orders to an object go by its id, no camera and no click: nothing to miss, nothing to wait
    // for in a fight. A target the game does not take for an enemy keeps the right click below.
    // A hiding place: the game's enter order, as a right click on it gives. A move there stalled 3 m
    // short and many right clicks were needed (Dead Marshes, log 2026-11-08 01:15-01:18).
    if (order && e->hide) {
        bool sent = EnterObject(e->addr);
        Speak(sent ? L"Прячутся в: " + e->name : L"Приказ не прошёл", true);
        return;
    }
    if (order && e->attack) {
        bool sent = false;
        HANDLE sentDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ForceAttackObject(e->addr, x, y, z, sentDone, &sent);
        if (sentDone) { WaitForSingleObject(sentDone, 1000); CloseHandle(sentDone); }
        Speak(sent ? L"Освободить: " + e->name : L"Приказ не прошёл", true);
        return;
    }
    // A building taken by its flag: the order goes to the flag (a right click there captures it); an
    // attack on the building only breaks it.
    if (order && e->linked && !(s.local && e->owner == s.local)) {
        const Entry* best = nullptr;
        float bd = 250.f * 250.f;  // Umbar: a Shipwright stood 157 from its flag (2026-11-28 23:23)
        for (const Entry& f : s.entries) {
            if (!f.flag) continue;
            float d = (f.x - e->x) * (f.x - e->x) + (f.y - e->y) * (f.y - e->y);
            if (d < bd) bd = d, best = &f;
        }
        if (best) {
            LogLine(L"scanner: capture " + e->name + L" by its flag " + std::to_wstring(best->id));
            e = best;
            if (e->addr) ReadPosition(e->addr, x, y, z);
            else x = e->x, y = e->y, z = e->z;
            Speak(L"Захват флагом", false);
        } else {
            Speak(L"Флага у этой постройки не видно. Атака её только разрушит.", true);
            return;
        }
    }
    if (order && e->flag && !(s.local && e->owner == s.local)) {
        // The selection's own "Capture Building" (Command_CaptureBuilding, NEED_TARGET_NEUTRAL_OBJECT)
        // on the flag, without the mouse: the right click missed whenever the game had lost focus
        // (it minimizes itself; Anfalas 2026-11-29 00:00, click at (-31920, -31986)). The command
        // mode's aim on a flag was taken by the game the same way (0x412, Umbar 2026-11-28 23:30).
        if (uint32_t button = CommandsButtonPointer("Command_CaptureBuilding"); button && e->addr) {
            int r = IssuePowerAtObject(button, e->addr, x, y, z);
            if (r >= 0x410 && r <= 0x412) {
                Speak(L"Захват: " + e->name, true);
                return;
            }
        }
        // No such button on the selection, or the game refused it: the right click on the flag.
    } else if (order && e->addr && !e->pickup && !IsMarker(e->tmpl) && AttackObject(e->addr, Selection())) {
        Speak(L"Атаковать: " + e->name, true);
        return;
    }
    // The game's own path check (gamethread.cpp PathExists) for a place or a unit, from the first
    // selected unit with an AI; buildings stand on obstacle cells, which always answer no.
    std::wstring pathWords;
    if (order && e->kind != kBuildings) {
        for (uint32_t o : Selection()) {
            if (!Ptr(U32(o + 0x260))) continue;
            // A place (no object) is asked with the ground 5 m around it too: a guide point on a statue
            // or a fountain answers no by itself (PathNear; Rath Dinen's monuments, 2026-11-27).
            int p = e->addr ? PathExists(o, x, y, z) : PathNear(o, x, y, z);
            if (p == 0) pathWords = L"Игра говорит: пути туда нет. ";
            wchar_t pb[160];
            swprintf_s(pb, L"path: order to %s, game says %d, the mod's gates say %s", e->name.c_str(), p,
                       e->blocked ? L"shut" : L"open");
            LogLine(pb);
            // No path, and a shut way whose opening place can be reached: go there instead.
            float gx = 0, gy = 0;
            std::wstring words;
            if (p == 0 && NoPathStep(o, x, y, z, gx, gy, words) && DirectMove(gx, gy, z)) {
                Speak(L"Пути туда пока нет, проход закрыт. Сначала: " + words + L". Иду туда.", true);
                return;
            }
            break;
        }
    }
    float before[2], after[2];
    CameraPosition(before[0], before[1]);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CameraLookAt(x, y, z, done);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    CameraPosition(after[0], after[1]);
    bool there = std::hypot(after[0] - x, after[1] - y) < 50.f;
    wchar_t b[200];
    swprintf_s(b, L"scanner: %s to id %08X (%.0f, %.0f): job %s, camera (%.0f, %.0f) -> (%.0f, %.0f)%s",
               order ? L"order" : L"camera", e->id, x, y, ran ? L"ran" : L"did not run within 1 s", before[0],
               before[1], after[0], after[1], there ? L", on target" : L", NOT on target");
    LogLine(b);
    if (!ran) { Speak(L"Камера не отвечает", true); return; }
    if (!there) Speak(L"Камера не дошла до цели. ", true);
    Sleep(100);  // a few frames, so the game picks under the cursor with the new camera
    if (!order) {
        POINT pt;
        CursorToWindowCentre(pt);
        Speak(L"Камера и курсор: " + e->name, there);
        return;
    }
    // A place (guide point, objective, radar event) gets a plain move order: a right click
    // at the window centre can land on a cliff drawn over the point (Council of Elrond, Bilbo
    // stopped by the cave cliffs 22 m from the end area, 2026-11-01 06:20 and 06:35). An
    // object keeps the right click, which means attack, enter or capture.
    if ((!e->addr || e->pickup || IsMarker(e->tmpl)) && DirectMove(x, y, z)) {
        Speak(pathWords + L"Идти: " + e->name, true);
        return;
    }
    RightClickWindowCentre();
    Speak(pathWords + L"Приказ: " + e->name, true);
}

// Route walk (Ctrl+Shift+End): the selected units go through the guide places of the
// current entry's objective, from the place nearest to them up to the current one, one
// move order per place. A leg ends when the unit is within 3 m, or when it has not moved
// for 4 s (then the mod says so and goes on to the next place). Ctrl+Shift+End again stops.
// Roads (roads.cpp): a leg longer than 80 m follows the map's roads when they are not much
// longer than the straight line; a straight leg that stalls is tried once more along the
// roads; a road leg that stalls gives up the roads and goes straight for its place. Road
// points are walked silently (reached within 8 m, or once the unit has passed them).
struct RoutePoint {
    float x, y;
    std::wstring name;   // for a road point: the place it leads to
    bool road = false;
    bool roadsTried = false;
    std::string waitGate;  // an opening place: once there, wait until this shut area opens (upper case)
    std::vector<std::string> waitScripts;  // a guide lead: once there, wait until none of them is active
    bool opened = false;  // a stall here already asked for a lead or an opening place
    int retries = 0;      // stalls here where the game said the way is open: the order given again (audit 4)
};
constexpr float kRoadLeg = 800.f, kRoadReach = 80.f;
int g_threatBand = 0;  // 0 clear, 1 near, 2 close, 3 at the detection radius
std::vector<RoutePoint> g_route;
std::string g_routeTag;  // objective of the route: its map path is the fallback
size_t g_routeLeg = 0;
uint32_t g_routeUnit = 0;
float g_routeLastX = 0, g_routeLastY = 0;
DWORD g_routeMoved = 0, g_routeLegStart = 0, g_routeCheck = 0, g_routeLegLimit = 90000;
int g_routeStalls = 0;
DWORD g_routePaused = 0, g_routeTalkHold = 0;  // since when; 0 = not paused / not holding
DWORD g_routeDanger = 0;                       // since when the unit stands for a patrol
bool g_routePauseSaid = false;
DWORD g_routeGateWait = 0;  // since when the route waits at an opening place for its way to open
// The nearest the unit came to this leg's point, and whether a detour was told. Lighting the Beacons,
// 2026-11-27 18:30-18:32: the game walked Pippin from the barracks round by the east (100 m off the fountain
// guard, 87 m away at the start), the mod said nothing, and the player stopped the walk twice.
float g_routeBest = 0;
bool g_routeDetourSaid = false;
// The walker is a hero the place names, among several selected: besides the group's order it is sent to the very
// point (MoveObjectTo), since the group's formation left it outside small trigger areas (Paths of the Dead's
// torches and braziers, 6-9 m across, 2026-11-27 19:27-19:30).
bool g_routeHeroMove = false;

void RouteStop(const std::wstring& why);

// The mission assistant's "with a fight on the way" (player 2026-11-29: troops sent somewhere must
// never be caught off guard): the route's legs are attack-moves (MSG_DO_ATTACKMOVETO), not moves.
bool g_routeFight = false;
bool FightMove(float x, float y, float z) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    AttackMoveSelectedTo(x, y, z, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    return ran && ok;
}

void RouteLeg() {
    const RoutePoint& p = g_route[g_routeLeg];
    float ux, uy, uz;
    ReadPosition(g_routeUnit, ux, uy, uz);
    g_routeBest = std::hypot(p.x - ux, p.y - uy);
    g_routeDetourSaid = false;
    g_routeLastX = ux, g_routeLastY = uy;
    g_routeMoved = g_routeLegStart = GetTickCount();
    // 60 ms a unit: Frodo needed 200 s for 372 m with a detour and heard "Застрял" while walking
    // (log 2026-11-06 00:47:44). A unit that stands is caught by the 4 s check.
    g_routeLegLimit = 90000 + (DWORD)(60.f * std::hypot(p.x - ux, p.y - uy));
    bool ok = g_routeFight ? FightMove(p.x, p.y, 0) : DirectMove(p.x, p.y, 0);
    if (ok && g_routeHeroMove && !p.road && !g_routeFight) MoveObjectTo(g_routeUnit, p.x, p.y, 0);
    wchar_t b[200];
    swprintf_s(b, L"route: leg %zu of %zu, %s at (%.0f, %.0f) to (%.0f, %.0f) %s", g_routeLeg + 1, g_route.size(),
               NameOf(g_routeUnit).c_str(), ux, uy, p.x, p.y, ok ? (g_routeFight ? L"ordered with a fight" : L"ordered") : L"order REFUSED");
    LogLine(b + std::wstring(p.road ? L" road to " : L" ") + p.name);
    if (!ok) {
        Speak(L"Приказ не прошёл, маршрут остановлен", true);
        RouteStop(L"the move order was refused");
    }
}

std::vector<std::string> ObjectiveTags() {
    std::vector<std::string> tags;
    for (const Objective& o : ReadObjectives()) tags.push_back(o.tag);
    return tags;
}

// Road points from (ax, ay) to the place `to`, named after it; false when there are none.
bool RoadsBetween(float ax, float ay, const RoutePoint& to, bool allowDirect, std::vector<RoutePoint>& out) {
    out.clear();
    float maxX = 0, maxY = 0;
    if (!ActiveBorder(maxX, maxY)) maxX = maxY = 0;
    std::vector<RoadPoint> pts;
    if (!RoadsPlan(ObjectiveTags(), ax, ay, to.x, to.y, maxX, maxY, allowDirect, pts)) return false;
    for (const RoadPoint& r : pts) out.push_back({r.x, r.y, to.name, true});
    return !out.empty();
}

// The places with road points put in front of every leg longer than 80 m.
std::vector<RoutePoint> WithRoads(const std::vector<RoutePoint>& places, float ux, float uy, size_t& roadPoints) {
    std::vector<RoutePoint> out;
    float px = ux, py = uy;
    for (const RoutePoint& p : places) {
        std::vector<RoutePoint> r;
        if (std::hypot(p.x - px, p.y - py) > kRoadLeg && RoadsBetween(px, py, p, true, r)) {
            out.insert(out.end(), r.begin(), r.end());
            roadPoints += r.size();
        }
        out.push_back(p);
        out.back().roadsTried = !r.empty();
        px = p.x, py = p.y;
    }
    return out;
}

// Every given unit follows the map path exactly (gamethread.cpp FollowWaypointPath).
int WalkMapPath(const std::vector<uint32_t>& units, const std::string& label) {
    int started = 0;
    for (uint32_t o : units) {
        float x, y, z;
        ReadPosition(o, x, y, z);
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool ok = false;
        FollowWaypointPath(o, x, y, z, label, done, &ok);
        if (done) { WaitForSingleObject(done, 1000); CloseHandle(done); }
        started += ok;
    }
    return started;
}

// A map path walks a unit straight along its waypoints, whatever stands between. It belongs to the
// stretch of map its objective is about: from 200 m off it took Frodo out of Rivendell for good.
constexpr float kMapPathReach = 2000.f;

bool NearGuide(const Guide& g, float x, float y) {
    for (const GuidePlace& p : g.places)
        if (std::hypot(p.x - x, p.y - y) < kMapPathReach) return true;
    return false;
}

void CameraOrOrder(bool order);

// What a mission keeps shut (data\gates.txt, tools\make_gates.py). Script action 507
// HUMAN_IMPASSABLE_AREA, case 0x7CF317 -> 0x7C4040: marks the pathfinder's cells and records the
// area's state in a std::map at ScriptEngine +0x191D0 (0x6093D8): head [+0], root [head + 4], node
// +8 left, +0xC right, +0x10 AsciiString name, +0x14 byte: 1 shut.
constexpr uint32_t kShutAreas = 0x191D0;
struct Gate {
    std::string area;  // upper-case
    float x1, y1, x2, y2;
    std::wstring words;
    std::vector<std::pair<float, float>> go;    // where to go so that it opens, in story order
    std::vector<std::pair<float, float>> poly;  // the area's own outline (the box is only its bounds)
};
// "@ x y | need A; B | any C; D" (tools\make_gates.py floods the map's walkable cells from the start):
// the guide place at x y is cut off while A or B is shut, or while C and D both are.
struct GateCut {
    float x = 0, y = 0;
    std::vector<std::string> need, any;  // upper-case areas
};
std::map<std::string, std::vector<Gate>> g_gates;        // map folder -> gates
std::map<std::string, std::vector<GateCut>> g_gateCuts;  // map folder -> places they cut off
std::set<std::string> g_gateVisited;  // "map#AREA#i": an own unit stood at go point i of that gate
std::string g_stallGate, g_stallTag;  // the shut area the last route stalled at, and that route's objective

std::vector<std::pair<float, float>> ParsePoints(const std::string& v) {
    std::vector<std::pair<float, float>> out;
    std::stringstream ss(v);
    for (std::string pt; std::getline(ss, pt, ';');) {
        float x, y;
        if (sscanf_s(pt.c_str(), "%f %f", &x, &y) == 2) out.push_back({x, y});
    }
    return out;
}

std::vector<std::string> ParseAreas(const std::string& v) {
    std::vector<std::string> out;
    std::stringstream ss(v);
    for (std::string a; std::getline(ss, a, ';');) {
        size_t b = a.find_first_not_of(' '), e = a.find_last_not_of(' ');
        if (b != std::string::npos) out.push_back(UpperA(a.substr(b, e - b + 1)));
    }
    return out;
}

void LoadGates(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    std::string line, map;
    int n = 0, cuts = 0;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[' && line.back() == ']') { map = line.substr(1, line.size() - 2); continue; }
        if (map.empty()) continue;
        std::vector<std::string> part;
        for (size_t from = 0;;) {
            size_t bar = line.find(" | ", from);
            part.push_back(line.substr(from, bar == std::string::npos ? bar : bar - from));
            if (bar == std::string::npos) break;
            from = bar + 3;
        }
        if (line[0] == '@') {
            GateCut c;
            if (sscanf_s(line.c_str() + 1, "%f %f", &c.x, &c.y) != 2) continue;
            for (size_t i = 1; i < part.size(); ++i) {
                if (part[i].compare(0, 4, "need") == 0) c.need = ParseAreas(part[i].substr(4));
                else if (part[i].compare(0, 3, "any") == 0) c.any = ParseAreas(part[i].substr(3));
            }
            g_gateCuts[map].push_back(c);
            ++cuts;
            continue;
        }
        if (part.size() < 3) continue;
        Gate g;
        g.area = UpperA(part[0]);
        if (sscanf_s(part[1].c_str(), "%f %f %f %f", &g.x1, &g.y1, &g.x2, &g.y2) != 4) continue;
        g.words = Widen(part[2].c_str());
        for (size_t i = 3; i < part.size(); ++i) {
            if (part[i].compare(0, 2, "go") == 0) g.go = ParsePoints(part[i].substr(2));
            else if (part[i].compare(0, 4, "poly") == 0) g.poly = ParsePoints(part[i].substr(4));
        }
        g_gates[map].push_back(g);
        ++n;
    }
    LogLine(L"gates: " + std::to_wstring(n) + L" on " + std::to_wstring(g_gates.size()) + L" maps, " +
            std::to_wstring(cuts) + L" places they cut off");
}

std::set<std::string> ShutAreas() {
    std::set<std::string> out;
    uint32_t engine = U32(0xDE3BAC);
    uint32_t head = Ptr(engine) ? U32(engine + kShutAreas) : 0;
    uint32_t root = Ptr(head) ? U32(head + 4) : 0;
    std::vector<uint32_t> todo;
    if (Ptr(root)) todo.push_back(root);
    for (int guard = 0; !todo.empty() && guard < 5000; ++guard) {
        uint32_t node = todo.back();
        todo.pop_back();
        uint32_t l = U32(node + 8), r = U32(node + 0xC);
        if (Ptr(l)) todo.push_back(l);
        if (Ptr(r)) todo.push_back(r);
        uint8_t shut = 0;
        if (SafeRead(node + 0x14, &shut, 1) && shut) out.insert(UpperA(game::ReadAsciiString(U32(node + 0x10))));
    }
    return out;
}

// Does the segment cross the box? Liang-Barsky clipping.
bool SegmentHitsBox(float ax, float ay, float bx, float by, const Gate& g) {
    float t0 = 0, t1 = 1, dx = bx - ax, dy = by - ay;
    const float p[4] = {-dx, dx, -dy, dy};
    const float q[4] = {ax - g.x1, g.x2 - ax, ay - g.y1, g.y2 - ay};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0) return false;
            continue;
        }
        float r = q[i] / p[i];
        if (p[i] < 0) t0 = (std::max)(t0, r);
        else t1 = (std::min)(t1, r);
        if (t0 > t1) return false;
    }
    return true;
}

bool InGate(const Gate& g, float x, float y) {
    if (x < g.x1 || x > g.x2 || y < g.y1 || y > g.y2) return false;
    if (g.poly.size() < 3) return true;
    bool in = false;  // even-odd rule, as tools\objective_places.py inside()
    for (size_t i = 0, j = g.poly.size() - 1; i < g.poly.size(); j = i++) {
        float x1 = g.poly[i].first, y1 = g.poly[i].second, x2 = g.poly[j].first, y2 = g.poly[j].second;
        if ((y1 > y) != (y2 > y) && x < (x2 - x1) * (y - y1) / (y2 - y1) + x1) in = !in;
    }
    return in;
}

// The script engine's table is read once a second at most: every scan asks it.
const std::set<std::string>& ShutAreasNow() {
    static DWORD at = 0;
    static std::set<std::string> shut;
    if (!at || GetTickCount() - at > 1000) {
        shut = ShutAreas();
        at = GetTickCount();
    }
    return shut;
}

// Shut gates that cut the point off: the flood's record for a guide place (walls across a valley
// too), else a shut area the point lies inside (objects of an objective, the opening places).
std::vector<const Gate*> Blockers(const std::vector<Gate>& gates, const std::vector<GateCut>* cuts,
                                  const std::set<std::string>& shut, float x, float y) {
    auto find = [&gates](const std::string& a) -> const Gate* {
        for (const Gate& g : gates)
            if (g.area == a) return &g;
        return nullptr;
    };
    std::vector<const Gate*> out;
    if (cuts)
        for (const GateCut& c : *cuts) {
            if (std::hypot(c.x - x, c.y - y) > 15.f) continue;
            for (const std::string& a : c.need)
                if (shut.count(a))
                    if (const Gate* g = find(a)) out.push_back(g);
            bool all = !c.any.empty();
            for (const std::string& a : c.any) all = all && shut.count(a);
            if (all)
                for (const std::string& a : c.any)
                    if (const Gate* g = find(a)) out.push_back(g);
            break;
        }
    if (out.empty())
        for (const Gate& g : gates)
            if (shut.count(g.area) && InGate(g, x, y)) out.push_back(&g);
    return out;
}

// Can a walk to the way's opening place open it now? The game's own evaluator answers through the
// tracer of the scripts that lift it (objtrace ObjTraceGateStep, objscripts.txt "G" lines): when the
// first place they wait for lies 40 m or more from every opening place of gates.txt, the story needs
// that first (later: the tracer's words), and a walk to the opening place would only wait there.
// Lighting the Beacons, 2026-11-27: "Minas Tirith - Sixth Level Gate - Passable" waits for Pippin at
// Beregond AND the flags of Rath Dinen and the armour, so Bergil's hideouts are not open yet. Without
// data, or when the openers wait for no walk (fights, timers), the old answer stands: true.
bool GateOpensNow(const Gate& g, std::wstring* later) {
    float x = 0, y = 0;
    std::wstring w;
    if (ObjTraceGateStep(g.area, x, y, w) != 1) return true;
    if (InGate(g, x, y)) return true;
    for (const auto& pt : g.go)
        if (std::hypot(pt.first - x, pt.second - y) < 400.f) return true;
    if (g.go.empty()) return true;
    if (later) *later = w;
    return false;
}

// Westfold, 2026-11-14: the captain stood in the keep, shut until six attacker teams fell, and the
// route walked into the town wall. Each target a shut way cuts off is marked, and the place that
// opens the way ("сначала: ...") goes into "цели" beside it, so the story is walked in its order.
// Opening places an own unit stands at (within 15 m) are remembered as walked. Called by MarkShutWays and
// once a second from ScannerTick: a route that reached one and walked on was missed between the
// player's own looks at the lists.
void MarkGateVisits(const Scan& s, const std::vector<std::string>& tags) {
    if (tags.empty()) return;
    std::string map = RoadsMapName(tags);
    auto it = g_gates.find(map);
    if (it == g_gates.end()) return;
    const std::set<std::string>& shut = ShutAreasNow();
    for (const Gate& g : it->second) {
        if (!shut.count(g.area)) continue;
        for (size_t i = 0; i < g.go.size(); ++i)
            for (const Entry& e : s.entries)
                if (e.addr && e.category == kMine && std::hypot(e.x - g.go[i].first, e.y - g.go[i].second) < 150.f) {
                    g_gateVisited.insert(map + "#" + g.area + "#" + std::to_string(i));
                    break;
                }
    }
}

void MarkShutWays(Scan& s, const std::vector<Objective>& objectives) {
    if (objectives.empty()) return;
    std::vector<std::string> tags;
    for (const Objective& o : objectives) tags.push_back(o.tag);
    std::string map = RoadsMapName(tags);
    auto it = g_gates.find(map);
    if (it == g_gates.end()) return;
    const std::set<std::string>& shut = ShutAreasNow();
    if (shut.empty()) return;
    auto ct = g_gateCuts.find(map);
    const std::vector<GateCut>* cuts = ct == g_gateCuts.end() ? nullptr : &ct->second;
    std::vector<std::pair<float, float>> own;
    for (const Entry& e : s.entries)
        if (e.addr && e.category == kMine) own.push_back({e.x, e.y});
    // 15 m: an own unit already there (a game loaded beyond the wall) is proof enough.
    auto ownNear = [&own](float x, float y) {
        for (const auto& o : own)
            if (std::hypot(o.first - x, o.second - y) < 150.f) return true;
        return false;
    };
    auto key = [&map](const Gate& g, size_t i) { return map + "#" + g.area + "#" + std::to_string(i); };
    MarkGateVisits(s, tags);
    // The go point of a gate still to be walked to; when it is cut off by another shut gate, that
    // gate's point instead (Westfold: the keep's waves start inside the shut town centre).
    std::function<bool(const Gate*, int, const Gate*&, size_t&)> step = [&](const Gate* g, int depth, const Gate*& og, size_t& oi) {
        // The first point not walked to yet, and never one inside the shut area itself (a wave can
        // spawn in there and walk out); all walked: the last one, where the fight goes on.
        size_t i = g->go.size();
        for (size_t k = 0; k < g->go.size(); ++k) {
            if (InGate(*g, g->go[k].first, g->go[k].second)) continue;
            i = k;
            if (!g_gateVisited.count(key(*g, k))) break;
        }
        if (i == g->go.size()) return false;
        // The game's tracer of the way's opening scripts says the story needs something else first:
        // no walk to this opening place now (Lighting the Beacons' Sixth Level Gate, 2026-11-27).
        if (!GateOpensNow(*g, nullptr)) return false;
        if (depth < 4)
            for (const Gate* b : Blockers(it->second, cuts, shut, g->go[i].first, g->go[i].second))
                if (b != g && step(b, depth + 1, og, oi)) return true;
        og = g, oi = i;
        return true;
    };
    struct Step {
        const Gate* gate;
        size_t point;
        const Entry* from;
    };
    std::vector<Step> steps;
    int marked = 0;
    for (Entry& e : s.entries) {
        if (e.category != kTargets || e.hidden || !e.placed || ownNear(e.x, e.y)) continue;
        std::vector<const Gate*> b = Blockers(it->second, cuts, shut, e.x, e.y);
        if (b.empty()) continue;
        e.blocked = true;
        ++marked;
        const Gate* og = nullptr;
        size_t oi = 0;
        for (const Gate* g : b)
            if (step(g, 0, og, oi)) break;
        if (og) {
            e.name += L", путь пока закрыт";
            bool dup = false;
            for (const Step& st : steps) dup |= st.gate == og && st.from->group == e.group && st.from->tmpl == e.tmpl;
            if (!dup) steps.push_back({og, oi, &e});
        } else {
            std::wstring later;
            GateOpensNow(*b[0], &later);
            const std::wstring& w = later.empty() ? b[0]->words : later;
            e.name += w.empty() ? L", путь пока закрыт" : L", путь пока закрыт. Сначала: " + w;
        }
    }
    // A route that stalled at a shut way the flood did not foresee: its opening place too.
    if (!g_stallGate.empty() && shut.count(g_stallGate)) {
        for (const Entry& e : s.entries) {
            if (e.category != kTargets || e.group != UpperA(g_stallTag) || e.blocked) continue;
            for (const Gate& g : it->second) {
                const Gate* og = nullptr;
                size_t oi = 0;
                if (g.area == g_stallGate && step(&g, 0, og, oi)) steps.push_back({og, oi, &e});
            }
            break;
        }
    }
    std::vector<Entry> add;
    for (const Step& st : steps) {
        float x = st.gate->go[st.point].first, y = st.gate->go[st.point].second;
        // A hand guide walks this stretch already ("путь 1-5" of Westfold's Objective02).
        bool covered = false;
        for (const Entry& h : s.entries)
            covered |= h.category == kTargets && !h.blocked && !h.addr && !h.autoPlace && h.group == st.from->group &&
                       h.tmpl == st.from->tmpl && strcmp(h.nameSource, "guides.ini") == 0 && std::hypot(h.x - x, h.y - y) < 600.f;
        if (covered) continue;
        Entry e;
        e.id = 0xA2000000u | ((uint32_t)add.size() << 8) | (uint32_t)st.point;
        e.category = kTargets;
        e.kind = kAll;
        e.group = st.from->group;
        e.shelf = st.from->shelf;
        e.tmpl = st.from->tmpl;
        e.order = st.from->order;
        e.nameSource = "gates.txt";
        e.gateStep = true;
        e.x = x, e.y = y;
        e.name = st.gate->words.empty() ? L"сначала: сюда, дальше путь пока закрыт" : L"сначала: " + st.gate->words;
        add.push_back(e);
    }
    s.entries.insert(s.entries.end(), add.begin(), add.end());
    static std::string lastLog;
    std::string sig = map + " " + std::to_string(shut.size()) + " " + std::to_string(marked) + " " + std::to_string(add.size());
    if (sig != lastLog) {
        lastLog = sig;
        wchar_t b[200];
        swprintf_s(b, L"gates: %zu areas shut, %d targets cut off, %zu opening places listed", shut.size(), marked, add.size());
        std::wstring line = b;
        for (const Entry& e : add) line += L"; " + e.name + L" at (" + std::to_wstring((int)e.x) + L", " + std::to_wstring((int)e.y) + L")";
        LogLine(line);
    }
}

// The opening place listed for a target cut off by a shut way, nearest the unit.
const Entry* GateStepFor(const Scan& s, const Entry& target, float ux, float uy) {
    const Entry* best = nullptr;
    // A "сейчас" copy stands for its objective; the copies themselves are not looked at.
    std::string group = target.group == "#C" ? UpperA(target.objective) : target.group;
    for (const Entry& e : s.entries) {
        if (!e.gateStep || e.hidden || e.group == "#C") continue;
        bool mine = (!group.empty() && e.group == group) || e.tmpl == target.tmpl ||
                    (target.category == kObjectives && e.group == UpperA(target.tmpl));
        if (mine && (!best || std::hypot(e.x - ux, e.y - uy) < std::hypot(best->x - ux, best->y - uy))) best = &e;
    }
    return best;
}

// The shut area on the way from the unit to the target, or the one the unit stands at. Empty when
// none: the walk failed for another reason.
std::wstring GateHint(float ux, float uy, float tx, float ty) {
    std::vector<std::string> tags;
    for (const Objective& o : ReadObjectives()) tags.push_back(o.tag);
    auto it = g_gates.find(RoadsMapName(tags));
    if (it == g_gates.end()) return L"";
    std::set<std::string> shut = ShutAreas();
    const Gate* best = nullptr;
    float bestD = 1e30f;
    for (const Gate& g : it->second) {
        if (!shut.count(g.area)) continue;
        float cx = (std::max)(g.x1, (std::min)(ux, g.x2)), cy = (std::max)(g.y1, (std::min)(uy, g.y2));
        float d = std::hypot(cx - ux, cy - uy);
        // Near the unit, or across the line to the target within the next 100 m.
        if (d > 300.f && !(d < 1000.f && SegmentHitsBox(ux, uy, tx, ty, g))) continue;
        if (d < bestD) bestD = d, best = &g;
    }
    wchar_t b[160];
    swprintf_s(b, L"gates: %zu areas shut, at (%.0f, %.0f) nearest %S", shut.size(), ux, uy, best ? best->area.c_str() : "none");
    LogLine(b);
    if (!best) return L"";
    // The next scans list the place that opens it under the route's objective (MarkShutWays).
    g_stallGate = best->area;
    g_stallTag = g_routeTag;
    std::wstring there = best->go.empty() ? L"" : L" Место для этого добавлено в цели.";
    return best->words.empty() ? L"Проход пока закрыт." + there
                               : L"Проход закрыт. Похоже, сначала нужно: " + best->words + L"." + there;
}

// The game says there is no path from the unit to (tx, ty): which shut way is in between? The mod's
// flood (gates.txt "@" lines) knows only the ways shut when the mission starts; the story shuts
// many later. Lighting the Beacons, 2026-11-25 23:06: the Great Hall's way is shut by the intro
// (HUMAN_IMPASSABLE_AREA) and opens only after Gandalf and Pippin stand in its approach; the mod
// said "open", the game said no path, and Gandalf stalled at the wall. So the game decides: among
// the shut ways of this map whose opening place the unit can walk to (PathExists), the one nearest
// the target. False when none: then nothing the mod knows opens it. A way whose opening scripts the
// game's tracer says need something else first is passed over (GateOpensNow); later gets the words of
// what comes first for the nearest such way.
bool GateForNoPath(uint32_t unit, float tx, float ty, float tz, const Gate*& gate, float& gx, float& gy,
                   std::wstring* later = nullptr) {
    gate = nullptr;
    std::string map = RoadsMapName(ObjectiveTags());
    auto it = g_gates.find(map);
    if (it == g_gates.end()) return false;
    std::set<std::string> shut = ShutAreas();
    float best = 1e30f, bestLater = 1e30f;
    for (const Gate& g : it->second) {
        if (!shut.count(g.area)) continue;
        float bx = (std::max)(g.x1, (std::min)(tx, g.x2)), by = (std::max)(g.y1, (std::min)(ty, g.y2));
        float d = std::hypot(bx - tx, by - ty);
        std::wstring first;
        if (!GateOpensNow(g, &first)) {
            if (later && d < bestLater) bestLater = d, *later = first;
            // Asked every 5 s per objective while "сейчас" lists it: logged once a minute per way.
            static std::map<std::string, DWORD> said;
            auto st = said.find(g.area);
            if (st == said.end() || GetTickCount() - st->second > 60000) {
                said[g.area] = GetTickCount();
                LogLine(L"path: shut " + Widen(g.area.c_str()) + L" opens only later, first: " + first);
            }
            continue;
        }
        // The opening place MarkShutWays lists: the first one outside the area not walked to yet, the last
        // when all were (audit 2026-11-27 night: this took the first one always, so a stall after it sent
        // the hero back there to wait 3 minutes).
        size_t pick = g.go.size();
        for (size_t k = 0; k < g.go.size(); ++k) {
            if (InGate(g, g.go[k].first, g.go[k].second)) continue;
            pick = k;
            if (!g_gateVisited.count(map + "#" + g.area + "#" + std::to_string(k))) break;
        }
        if (pick == g.go.size()) continue;
        const auto& pt = g.go[pick];
        int p = PathNear(unit, pt.first, pt.second, tz);
        wchar_t b[200];
        swprintf_s(b, L"path: shut %S, opening place %zu (%.0f, %.0f): game says %d, %.0f from the target", g.area.c_str(), pick,
                   pt.first, pt.second, p, d);
        LogLine(b);
        if (p == 1 && d < best) best = d, gate = &g, gx = pt.first, gy = pt.second;
    }
    return gate != nullptr;
}

std::wstring GateStepWords(const Gate& g) {
    return g.words.empty() ? std::wstring(L"дойти до закрытого прохода") : g.words;
}

// Whether any open objective's guide has a lead to a place near (x, y) whose script still waits:
// no game call, so a route asks the path check only where a lead could help. Only objectives shown and
// not done: a finished one's door script that never fired held its lead (audit 2026-11-27).
// The guides whose leads count now: the open objectives', and the [PRE:] story sections of the ones not
// shown yet, whose places "куда идти сейчас" (shelf #S) lists (26 leads of those sections were never used, audit
// 2026-11-27 night: Pelargir's water gate and bridge levers before Objective05_RotK).
std::vector<const Guide*> LeadGuides() {
    std::vector<const Guide*> out;
    for (const Objective& o : ReadObjectives()) {
        if (o.done) continue;
        auto g = g_guides.find(UpperA(o.shown ? o.tag : "PRE:" + o.tag));
        if (g != g_guides.end()) out.push_back(&g->second);
    }
    return out;
}

bool HasLeadNear(float x, float y) {
    for (const Guide* g : LeadGuides())
        for (const GuidePlace& l : g->leads)
            if (l.forSet && std::hypot(l.forX - x, l.forY - y) <= 150.f && AnyScriptLive(l.scripts)) return true;
    return false;
}

// A guide's lead to the place at (x, y), its script still waiting (a fired door script: the door is
// open) and walkable for the unit by the game's check.
const GuidePlace* LeadFor(uint32_t unit, float x, float y, float z) {
    for (const Guide* gd : LeadGuides()) {
        for (const GuidePlace& l : gd->leads) {
            if (!l.forSet || std::hypot(l.forX - x, l.forY - y) > 150.f || !AnyScriptLive(l.scripts)) continue;
            int p = PathNear(unit, l.x, l.y, z);
            wchar_t b[200];
            swprintf_s(b, L"path: lead %s (%.0f, %.0f): game says %d", l.words.c_str(), l.x, l.y, p);
            LogLine(b);
            if (p == 1) return &l;
        }
    }
    return nullptr;
}

int OpeningFor(uint32_t unit, float tx, float ty, float& gx, float& gy, std::wstring& words, std::wstring& later) {
    struct Kept {
        DWORD at = 0;
        int r = 0;
        float x = 0, y = 0;
        std::wstring words, later;
    };
    static std::map<std::tuple<uint32_t, int, int>, Kept> cache;
    auto key = std::make_tuple(unit, (int)tx, (int)ty);
    auto it = cache.find(key);
    if (it == cache.end() || GetTickCount() - it->second.at > 5000) {
        Kept k;
        k.at = GetTickCount();
        float ux, uy, uz;
        ReadPosition(unit, ux, uy, uz);
        const Gate* g = nullptr;
        if (GateForNoPath(unit, tx, ty, uz, g, k.x, k.y, &k.later)) k.r = 1, k.words = GateStepWords(*g);
        else if (!k.later.empty()) k.r = 2;
        if (cache.size() > 500) cache.clear();
        it = cache.insert_or_assign(key, k).first;
    }
    gx = it->second.x, gy = it->second.y;
    words = it->second.words;
    later = it->second.later;
    return it->second.r;
}

bool NoPathStep(uint32_t unit, float x, float y, float z, float& gx, float& gy, std::wstring& words) {
    if (const GuidePlace* l = LeadFor(unit, x, y, z)) {
        gx = l->x, gy = l->y;
        words = l->words;
        return true;
    }
    const Gate* g = nullptr;
    if (!GateForNoPath(unit, x, y, z, g, gx, gy)) return false;
    words = GateStepWords(*g);
    return true;
}

// Re-entry of an "entered the area" step the game did not count (ReentryNeeded): the objective the route
// serves, and a check 3 s after it arrives, repeated every 2 s for 30 s while a line plays.
std::string g_routeObjective;
DWORD g_reentryAt = 0, g_reentryUntil = 0;
std::string g_reentryTag;
uint32_t g_reentryUnit = 0;
std::map<std::string, int> g_reentryTries;  // "TAG#x,y" -> re-entries made (2 at most)

void RouteStop(const std::wstring& why) {
    g_routeFight = false;
    g_routeGateWait = 0;
    g_route.clear();
    g_routePaused = g_routeTalkHold = g_routeDanger = 0;
    g_reentryAt = 0;  // the player stopped it, or a new game: no walk of the mod's own afterwards
    LogLine(L"route: stopped, " + why);
}

// Out of the area to a point the unit can walk to just beyond its reach (the side it stands on first), then
// back to the area's point. False when none is needed, none can be walked to, or two were made already.
bool StartReentry(const std::string& tag, uint32_t unit) {
    ObjTraceStepInfo st;
    if (!ReentryNeeded(tag, unit, st)) return false;
    std::string key = UpperA(tag) + "#" + std::to_string((int)st.x) + "," + std::to_string((int)st.y);
    if (g_reentryTries[key] >= 2) {
        LogLine(L"route: re-entry given up after 2 tries: " + st.words);
        return false;
    }
    float ux, uy, uz;
    ReadPosition(unit, ux, uy, uz);
    float out = (st.reach > 0 ? st.reach : 100.f) + 100.f;
    float base = std::atan2(uy - st.y, ux - st.x);
    std::vector<std::pair<float, float>> cand;
    for (int k = 0; k < 8; ++k) {
        float a = base + ((k % 2) ? 1.f : -1.f) * (float)((k + 1) / 2) * 0.7854f;
        cand.push_back({st.x + out * std::cos(a), st.y + out * std::sin(a)});
    }
    std::vector<int> r = PathNearMany(unit, cand, uz);
    size_t pick = cand.size();
    for (size_t i = 0; i < cand.size() && i < r.size(); ++i)
        if (r[i] == 1) { pick = i; break; }
    if (pick == cand.size()) {
        LogLine(L"route: re-entry, no point outside the area can be walked to: " + st.words);
        return false;
    }
    ++g_reentryTries[key];
    g_route = {RoutePoint{cand[pick].first, cand[pick].second, L"шаг из зоны"}, RoutePoint{st.x, st.y, st.words}};
    g_routeHeroMove = true;  // this very unit has to cross the area's edge
    g_routeTag.clear();
    g_routeObjective = tag;
    g_routeLeg = 0;
    g_routeUnit = unit;
    g_routeStalls = 0;
    g_routeGateWait = 0;
    g_routePaused = g_routeTalkHold = g_routeDanger = 0;
    wchar_t b[160];
    swprintf_s(b, L"route: re-entry %d, out to (%.0f, %.0f), in to (%.0f, %.0f): ", g_reentryTries[key], cand[pick].first,
               cand[pick].second, st.x, st.y);
    LogLine(b + st.words);
    Speak(L"Игра не засчитала вход в зону. Выхожу из неё и вхожу снова.", true);
    RouteLeg();
    return true;
}

// From ScannerTick: after a route reached its place, whether the game counted the entry.
void ReentryTick() {
    if (!g_reentryAt || !g_route.empty()) return;
    DWORD now = GetTickCount();
    if ((int)(now - g_reentryAt) < 0) return;
    if ((int)(now - g_reentryUntil) > 0 || !IsObject(g_reentryUnit)) { g_reentryAt = 0; return; }
    g_reentryAt = now + 2000;
    std::vector<uint32_t> sel = Selection();
    if (std::find(sel.begin(), sel.end(), g_reentryUnit) == sel.end()) return;  // a scene holds the selection
    ObjTraceStepInfo st;
    if (!ObjTraceStepFull(g_reentryTag, st) || !st.enter) { g_reentryAt = 0; return; }  // counted: the step moved on
    float ux, uy, uz;
    ReadPosition(g_reentryUnit, ux, uy, uz);
    if (std::hypot(ux - st.x, uy - st.y) > (st.reach > 0 ? st.reach : 100.f) + 30.f) { g_reentryAt = 0; return; }
    if (!st.alone) return;  // a line plays ("Speech - Stop"): asked again in 2 s
    g_reentryAt = 0;
    StartReentry(g_reentryTag, g_reentryUnit);
}

void RouteStart() {
    g_routeFight = false;  // only the mission assistant turns it on, after the start
    // Said after the route's own words (they interrupt speech), when the game knows no path.
    struct NoPathWord {
        bool on = false;
        ~NoPathWord() { if (on) Speak(L"Игра говорит: пути туда сейчас нет.", false); }
    } noPath;
    if (!g_route.empty()) { RouteStop(L"by the player"); Speak(L"Маршрут остановлен", true); return; }
    // A wait of an earlier route left over (a game loaded while it stood at a door) would end this
    // route's first wait at once.
    g_routeGateWait = 0;
    g_routePaused = g_routeTalkHold = g_routeDanger = 0;
    GetAsyncKeyState('S');  // an S pressed before this walk does not end it
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    if (!e && g_category == kObjectives) e = NextStep(s);
    if (!e) { Speak(L"Нет места для маршрута", true); return; }
    // An objective (category "задания") walks all its guide places; a guide place walks the
    // places of its objective up to itself.
    if (e->group == "#C" && e->blocked && !e->placed) { Speak(e->name, true); return; }
    // A "сейчас" entry with no place is its objective: its places are walked the same way.
    bool objective = !e->placed && (e->category == kObjectives || e->group == "#C");
    if (e->attack || e->hide) { CameraOrOrder(true); return; }  // it stands still: the order walks there
    bool guidePlace = strcmp(e->nameSource, "guides.ini") == 0 && !e->addr;  // not an objective's object
    if (!e->placed && !objective) { Speak(L"Нет места для маршрута", true); return; }
    std::vector<uint32_t> sel = Selection();
    if (sel.empty()) { Speak(L"Ничего не выделено", true); return; }
    // The walker: the hero the place names when it is selected (the game tests that one), else the first selected.
    uint32_t walker = HeroFor(e->name, sel);
    g_routeHeroMove = walker && sel.size() > 1;
    if (!walker) walker = sel[0];
    float ux, uy, uz;
    ReadPosition(walker, ux, uy, uz);
    // An objective's object the game lets the selection attack (an enemy's: the Barrows' spell stones, Rath
    // Dinen's moss) is attacked, as Ctrl+End does: the walk to the moss stopped beside it and nothing happened
    // (2026-11-27 19:1x; the moss is NOT_AUTOACQUIRABLE). The game's own check decides (AbleToAttack); a
    // friendly one is walked to as before.
    if (e->addr && !e->pickup && e->category == kTargets && !e->group.empty() && !IsMarker(e->tmpl) &&
        !strcmp(e->nameSource, "guides.ini") && e->owner != s.local && AttackObject(e->addr, sel)) {
        Speak(L"Атаковать: " + e->name, true);
        return;
    }
    // The objective this walk serves: a hero standing in an "entered" area the game did not count walks out
    // and in again instead (Bergil's third hideout, 2026-11-27 19:10), and the check after arrival asks it.
    g_routeObjective = e->group == "#C" ? e->objective
                       : !e->group.empty() && e->group[0] != '#' ? e->group
                       : guidePlace || objective ? e->tmpl
                                                 : std::string();
    if (StartReentry(g_routeObjective, walker)) return;
    // The game's own path check (gamethread.cpp PathExists) beside the mod's gates.txt answer, for a
    // unit or object as the target (places are asked one by one below); a "no" is told.
    uint32_t pathUnit = PathUnit(s);
    const Gate* noPathGate = nullptr;
    float gateX = 0, gateY = 0;
    std::wstring laterWords;
    const GuidePlace* objectLead = nullptr;  // a character behind a door: the door's lead goes first
    if (e->placed && e->addr && e->kind != kBuildings && pathUnit) {
        int p = PathExists(pathUnit, e->x, e->y, e->z);
        wchar_t pb[200];
        swprintf_s(pb, L"path: route to %s, game says %d, the mod's gates say %s", e->name.c_str(), p, e->blocked ? L"shut" : L"open");
        LogLine(pb);
        // Until the audit of 2026-11-27 night this only logged "the lead goes first" and walked straight
        // at the character; the stall 4 s later found the lead.
        if (p == 0 && (objectLead = LeadFor(pathUnit, e->x, e->y, uz)) != nullptr)
            LogLine(L"route: no path, the guide's lead goes first");
        else if (p == 0 && !e->blocked && GateForNoPath(pathUnit, e->x, e->y, e->z, noPathGate, gateX, gateY, &laterWords))
            LogLine(L"route: no path, opening place first: " + GateStepWords(*noPathGate));
        else if (p == 0)
            noPath.on = true;
    }
    std::string tag = (objective || guidePlace) ? e->tmpl : std::string();
    auto g = tag.empty() ? g_guides.end() : g_guides.find(UpperA(tag));
    // A hand-written map path is walked at once, the way the mission's scripts move their
    // own units: ordinary move orders could not get Bilbo out of Gollum's cave (2026-11-01
    // 06:52-06:54, "Застрял"); the dwarves' path did (07:19, objective completed 28 s later).
    if (g != g_guides.end() && !g->second.path.empty() && NearGuide(g->second, ux, uy)) {
        int started = WalkMapPath(sel, g->second.path);
        Speak(started ? L"Иду по дорожке карты к: " + e->name : L"Дорожка карты не найдена", true);
        return;
    }
    std::vector<const Entry*> places;
    if (objective || guidePlace) {
        uint32_t last = objective ? 0xFF : (e->id & 0xFF);
        // "сейчас" on the place the game's tracer waits for now: that place alone, not the guide's
        // earlier places (the story may have passed them, as the tracer read).
        uint32_t first = e->group == "#C" && e->live ? (e->id & 0xFF) : 0;
        for (const Entry& o : s.entries)
            if (!o.hidden && o.group != "#C" && strcmp(o.nameSource, "guides.ini") == 0 && o.tmpl == tag && (o.id & 0xFF) <= last &&
                (o.id & 0xFF) >= first)
                places.push_back(&o);
        std::sort(places.begin(), places.end(), [](const Entry* a, const Entry* b) { return (a->id & 0xFF) < (b->id & 0xFF); });
        // Start at the place nearest to the unit: the ones before it are behind.
        size_t from = 0;
        float best = 1e30f;
        for (size_t i = 0; i < places.size(); ++i) {
            float d = std::hypot(places[i]->x - ux, places[i]->y - uy);
            if (d < best) best = d, from = i;
        }
        if (!places.empty()) places.erase(places.begin(), places.begin() + from);
    } else {
        places.push_back(e);
    }
    // What can be taken comes first: a pick-up can be what opens the way (the Ring in Gollum's cave).
    if (objective) {
        const Entry* best = nullptr;
        for (const Entry& o : s.entries)
            if ((o.pickup || o.attack) && !o.hidden && !o.blocked && o.group == UpperA(tag) &&
                (!best || std::hypot(o.x - ux, o.y - uy) < std::hypot(best->x - ux, best->y - uy)))
                best = &o;
        if (best && best->attack) { CameraOrOrder(true); return; }
        if (best) places.assign(1, best);
    }
    if (places.empty() && objective) {
        const Entry* p = NearestGuidePlace(s, tag);
        if (!p) p = NextStep(s);
        if (p) places.push_back(p);
    }
    // A target a shut way cuts off is no place to walk to yet (MarkShutWays): the place that opens the
    // way comes first. Westfold: Aragorn walked into the town wall toward the captain, 2026-11-14 23:31.
    size_t cutOff = 0;
    std::wstring cutName;
    for (size_t i = 0; i < places.size();) {
        if (!places[i]->blocked) { ++i; continue; }
        if (cutName.empty()) cutName = places[i]->name;
        places.erase(places.begin() + i);
        ++cutOff;
    }
    std::wstring closed;
    if (cutOff) {
        const Entry* step = GateStepFor(s, *e, ux, uy);
        if (step) places.insert(places.begin(), step);
        closed = step ? L"Путь к цели пока закрыт. " : L"";
        LogLine(L"route: " + std::to_wstring(cutOff) + L" places cut off by a shut way" + (step ? L", first " + step->name : L""));
        if (places.empty()) {
            Speak(cutName + L". Обойти пока нельзя: выполните сначала другие цели задания.", true);
            return;
        }
    }
    if (places.empty()) {
        Speak(L"У задания нет мест на карте", true);
        return;
    }
    std::vector<RoutePoint> route;
    int skipped = 0;
    for (size_t i = 0; i < places.size(); ++i) {
        const Entry* p = places[i];
        bool lastPlace = i + 1 == places.size();
        float x = p->x, y = p->y, z;
        if (p->addr) ReadPosition(p->addr, x, y, z);
        // A place the game says no walk reaches (PathNear: the point or the ground 5 m around it): its
        // guide lead first (the door's trigger), and the route waits there until the lead's script has
        // fired (the door opened). For the last place, else a shut way whose opening the game waits for
        // now, and the route waits there until it opens. An earlier place with neither is left out: the
        // walk stalled 4 s at each before (audit 2026-11-27), and "сейчас" had passed it over already.
        if (pathUnit && !p->addr && !p->gateStep && PlaceReachable(s, x, y) == 0) {
            const GuidePlace* l = HasLeadNear(x, y) ? LeadFor(pathUnit, x, y, uz) : nullptr;
            const Gate* gt = nullptr;
            float gx = 0, gy = 0;
            if (l) {
                RoutePoint lp{l->x, l->y, L"сначала: " + l->words};
                lp.waitScripts = l->scripts;
                route.push_back(lp);
                closed = L"Прямого пути нет, сначала открываем проход. ";
            } else if (!lastPlace) {
                LogLine(L"route: left out, no path: " + p->name);
                ++skipped;
                continue;
            } else if (GateForNoPath(pathUnit, x, y, uz, gt, gx, gy, &laterWords)) {
                RoutePoint gp{gx, gy, L"сначала: " + GateStepWords(*gt)};
                gp.waitGate = gt->area;
                route.push_back(gp);
                closed = L"Прямого пути к цели нет, проход закрыт. ";
                LogLine(L"route: no path, opening place first: " + GateStepWords(*gt));
            } else {
                noPath.on = true;
            }
        }
        // A "сейчас" entry is named "<objective>. Сейчас: <step>": the walk names the step only (it said "Иду к:
        // Open the Main Gate to the city. Сейчас: сначала: ...", log 2026-12-02 01:35:58).
        std::wstring pointName = p->name;
        if (size_t at = pointName.find(L". Сейчас: "); at != std::wstring::npos) pointName = pointName.substr(at + 10);
        route.push_back({x, y, pointName});
    }
    if (noPath.on && !laterWords.empty()) {
        // The way opens only after another part of the story: no walk into the wall.
        noPath.on = false;
        Speak(e->name + L". Пока не дойти: путь закрыт, сначала " + laterWords + L".", true);
        LogLine(L"route: not started, the way opens later; first: " + laterWords);
        return;
    }
    if (skipped) LogLine(L"route: " + std::to_wstring(skipped) + L" earlier places left out, no path now");
    if (noPathGate) {
        RoutePoint first{gateX, gateY, L"сначала: " + GateStepWords(*noPathGate)};
        first.waitGate = noPathGate->area;
        route.insert(route.begin(), first);
        closed = L"Прямого пути к цели нет, проход закрыт. ";
        noPath.on = false;
    }
    if (objectLead && !e->blocked) {
        RoutePoint lp{objectLead->x, objectLead->y, L"сначала: " + objectLead->words};
        lp.waitScripts = objectLead->scripts;
        route.insert(route.begin(), lp);
        closed = L"Прямого пути нет, сначала открываем проход. ";
    }
    size_t roadPoints = 0;
    g_route = WithRoads(route, ux, uy, roadPoints);
    g_routeTag = tag;
    g_routeLeg = 0;
    g_routeUnit = walker;
    g_routeStalls = 0;
    // "Gladden, Defence Area (для Elendur)": the script tests that hero, another unit does nothing there.
    // "(для Gandalf и Pippin вместе)": the script waits for all of them in the area; each one not
    // selected is named, since the route walks only the selection.
    std::wstring warn;
    // The first point that names its heroes: an opening place put first ("сначала: ...") names none, and the
    // heroes of the place behind it went unchecked (audit 3).
    const std::wstring* forName = &route[0].name;
    for (const RoutePoint& rp : route)
        if (rp.name.find(L"(для ") != std::wstring::npos) { forName = &rp.name; break; }
    size_t who = forName->find(L"(для ");
    size_t whoEnd = who == std::wstring::npos ? who : forName->find(L')', who);
    if (who != std::wstring::npos && whoEnd != std::wstring::npos) {
        std::wstring list = forName->substr(who + 5, whoEnd - who - 5);
        bool together = false;
        if (list.size() > 7 && list.compare(list.size() - 7, 7, L" вместе") == 0) list.resize(list.size() - 7), together = true;
        std::vector<std::wstring> heroes;
        for (size_t from = 0;;) {
            size_t a = list.find(L", ", from), b = list.find(L" и ", from);
            size_t cut = (std::min)(a, b);
            heroes.push_back(list.substr(from, cut == std::wstring::npos ? cut : cut - from));
            if (cut == std::wstring::npos) break;
            from = cut + (cut == a ? 2 : 3);
        }
        std::wstring selNames;
        for (uint32_t o : sel) selNames += NameOf(o) + L"|";
        std::wstring missing;
        for (const std::wstring& h : heroes)
            if (!h.empty() && h != L"всех героев" && selNames.find(h) == std::wstring::npos) missing += (missing.empty() ? L"" : L", ") + h;
        if (!missing.empty() && together)
            warn = L" Нужны вместе, выделите и их: " + missing + L".";
        else if (!missing.empty() && heroes.size() == 1)
            warn = L" Точка для другого героя: " + missing + L".";
    }
    Speak(closed + L"Маршрут, точек: " + std::to_wstring(route.size()) + (roadPoints ? L". По дорогам карты" : L"") +
              L". Иду к: " + g_route[0].name + L"." + warn, true);
    RouteLeg();
}

// About every 100 ms from ScannerTick; checks twice a second.
void RouteTick() {
    // The player's own Stop ends the walk: Frodo stopped under the cloaks to hide from the
    // Nazgul, and the stall check sent him on (Shadow of the Past, 2026-11-04 21:47:47).
    bool stopKey = (GetAsyncKeyState('S') & 0x8001) != 0;
    if (!g_route.empty() && stopKey && GetForegroundWindow() == g_wnd && !MenuOverlay()) {
        RouteStop(L"the player pressed Stop");
        Speak(L"Маршрут отменён", true);
        return;
    }
    if (g_route.empty() || GetTickCount() - g_routeCheck < 500) return;
    DWORD sinceCheck = GetTickCount() - g_routeCheck;
    g_routeCheck = GetTickCount();
    // The game stands still under a pause menu: that is no stall (Shadow of the Past, 21:52).
    if (MenuOverlay()) {
        g_routeMoved += sinceCheck;
        g_routeLegStart += sinceCheck;
        return;
    }
    if (!IsObject(g_routeUnit)) { RouteStop(L"the unit is gone"); Speak(L"Маршрут остановлен: отряда нет", true); return; }
    std::vector<uint32_t> sel = Selection();
    if (std::find(sel.begin(), sel.end(), g_routeUnit) == sel.end()) {
        // Scripted scenes clear the selection (5 walks lost in the Shire, 2026-11-02): an empty
        // selection pauses the walk, another unit selected ends it.
        if (!sel.empty()) {
            g_routePaused = 0;
            RouteStop(L"the unit is no longer selected");
            Speak(L"Маршрут остановлен: выделение изменилось", true);
            return;
        }
        DWORD at = GetTickCount();
        if (!g_routePaused) {
            g_routePaused = at, g_routePauseSaid = false;
            LogLine(L"route: paused, nothing selected");
        }
        if (!g_routePauseSaid && at - g_routePaused > 3000) {
            g_routePauseSaid = true;
            Speak(L"Маршрут на паузе: выделите героя, и он пойдёт дальше", false);
        }
        if (at - g_routePaused > 300000) {
            g_routePaused = 0;
            RouteStop(L"pause timed out");
        }
        return;
    }
    if (g_routeDanger) {
        if (GetTickCount() - g_routeDanger < 60000 && g_threatBand >= 2) return;
        g_routeDanger = 0;
        LogLine(L"route: patrol gone, walking on");
        Speak(L"Иду дальше", false);
        RouteLeg();
        return;
    }
    if (g_routePaused) {
        g_routePaused = 0;
        LogLine(L"route: resumed");
        if (g_routePauseSaid) Speak(L"Продолжаю маршрут к: " + g_route[g_routeLeg].name, false);
        RouteLeg();
        return;
    }
    float ux, uy, uz;
    ReadPosition(g_routeUnit, ux, uy, uz);
    const RoutePoint& p = g_route[g_routeLeg];
    float d = std::hypot(p.x - ux, p.y - uy);
    DWORD now = GetTickCount();
    if (std::hypot(ux - g_routeLastX, uy - g_routeLastY) > 10.f) {
        g_routeLastX = ux, g_routeLastY = uy;
        g_routeMoved = now;
    }
    bool reached = d < (p.road ? kRoadReach : 30.f);
    // The game's path goes round (a wall between): said once per leg when the unit is 10 m farther from the
    // point than it has been, so a walk away from the place is not taken for a wrong one.
    // Walks to a lead or an opening place too (audit 4: the walk from Rath Dinen to Beregond went round, 18:55).
    if (!p.road && !g_routeGateWait) {
        if (d < g_routeBest) g_routeBest = d;
        else if (!g_routeDetourSaid && d > g_routeBest + 100.f) {
            g_routeDetourSaid = true;
            LogLine(L"route: detour, " + std::to_wstring((int)d) + L" units from " + p.name + L", nearest was " +
                    std::to_wstring((int)g_routeBest));
            Speak(L"Игра ведёт в обход. До точки " + Metres(d) + L", " + Direction(p.x - ux, p.y - uy), false);
        }
    }
    // A unit that stops within 8 m of a place is there: the place is a point inside a trigger area, and
    // the scene the area starts, or a statue on the point, stops it short. Lighting the Beacons,
    // 2026-11-27 17:32: Pippin stood 6.6 m from "Speech, Fountain Guard1", the speech played, and the
    // route said "Застрял ... возможно, проход закрыт".
    if (!reached && !p.road && d < 80.f && now - g_routeMoved > 4000) {
        reached = true;
        LogLine(L"route: stopped within 8 m of " + p.name + L", counts as reached");
    }
    // A road point the unit has already passed (it is nearer the next point than the road
    // point itself) counts as reached: no walking back to it.
    if (p.road && !reached && g_routeLeg + 1 < g_route.size()) {
        const RoutePoint& q = g_route[g_routeLeg + 1];
        reached = std::hypot(q.x - ux, q.y - uy) < std::hypot(q.x - p.x, q.y - p.y);
    }
    // While the route waits at a lead or an opening place, the game's path check to the next place
    // says when the way is open (every 2 s): the script may not read as fired (never seen on after a
    // load), or the scene may lift the way by another script (audit 2026-11-27).
    auto nextOpen = [&]() {
        static DWORD asked = 0;
        if (now - asked < 2000) return false;
        asked = now;
        size_t k = g_routeLeg + 1;
        while (k < g_route.size() && g_route[k].road) ++k;
        if (k >= g_route.size()) return false;
        // PathNear: a place on a statue answers no by itself, and the wait went on its full 90 s / 3 min.
        bool open = PathNear(g_routeUnit, g_route[k].x, g_route[k].y, uz) == 1;
        if (open) LogLine(L"route: the game says the way to " + g_route[k].name + L" is open now");
        return open;
    };
    // A guide lead: stand there until its script has fired (Lighting the Beacons: both heroes in the
    // approach, then "Throne Room - Trigger Door" opens the door), 90 s at most.
    if (!p.waitScripts.empty() && (reached || g_routeGateWait)) {
        if (!g_routeGateWait) {
            g_routeGateWait = now;
            LogLine(L"route: at a lead, waiting for its script");
        }
        bool fired = !AnyScriptLive(p.waitScripts) || nextOpen();
        if (!fired && now - g_routeGateWait < 90000) {
            g_routeMoved = g_routeLegStart = now;
            return;
        }
        g_routeGateWait = 0;
        if (!fired) {
            std::wstring name = p.name;  // RouteStop clears g_route, which p refers into (audit 3)
            RouteStop(L"the lead's script did not fire in 90 s");
            Speak(L"Проход не открылся. Проверьте, все ли нужные герои стоят здесь: " + name, true);
            return;
        }
        LogLine(L"route: the lead's script fired");
        if (++g_routeLeg >= g_route.size()) {
            RouteStop(L"finished at a lead");
            Speak(L"Проход открыт.", true);
            return;
        }
        Speak(L"Проход открыт. Дальше: " + g_route[g_routeLeg].name, true);
        RouteLeg();
        return;
    }
    // An opening place: stand there until the way opens (its scene plays, the script lifts the shut
    // area), then walk on. Three minutes at most.
    if (!p.waitGate.empty() && (reached || g_routeGateWait)) {
        bool open = !ShutAreas().count(p.waitGate) || nextOpen();
        if (!g_routeGateWait) {
            g_routeGateWait = now;
            LogLine(L"route: at the opening place of " + Widen(p.waitGate.c_str()) + L", waiting for it to open");
            // Not when it is open already: "Жду" was queued and cut at once by "Проход открылся" (18:59:38).
            if (!open) Speak(L"На месте. Проход пока закрыт, жду.", false);
        }
        if (!open && now - g_routeGateWait < 180000) {
            g_routeMoved = g_routeLegStart = now;
            return;
        }
        g_routeGateWait = 0;
        if (!open) {
            RouteStop(L"the way did not open in 3 minutes");
            Speak(L"Проход не открылся за 3 минуты. Посмотрите цели: возможно, нужно ещё что-то сделать здесь.", true);
            return;
        }
        LogLine(L"route: " + Widen(p.waitGate.c_str()) + L" opened");
        if (++g_routeLeg >= g_route.size()) {
            RouteStop(L"finished at an opening place");
            Speak(L"Проход открылся.", true);
            return;
        }
        Speak(L"Проход открылся. Дальше: " + g_route[g_routeLeg].name, true);
        RouteLeg();
        return;
    }
    bool stalled = !reached && now - g_routeMoved > 4000;
    if (!reached && !stalled && now - g_routeLegStart < g_routeLegLimit) return;
    wchar_t b[200];
    swprintf_s(b, L"route: leg %zu%s %s, unit at (%.0f, %.0f), %.0f units from (%.0f, %.0f)", g_routeLeg + 1,
               p.road ? L" (road)" : L"", reached ? L"reached" : stalled ? L"STALLED" : L"timed out", ux, uy, d, p.x, p.y);
    LogLine(b);
    if (p.road) {
        if (!reached) {
            // Off the roads, straight for the place they led to.
            size_t next = g_routeLeg;
            while (next < g_route.size() && g_route[next].road) ++next;
            g_route.erase(g_route.begin() + g_routeLeg, g_route.begin() + next);
            Speak(L"Дорога не прошла. Иду прямо к: " + g_route[g_routeLeg].name, true);
        } else {
            ++g_routeLeg;
        }
        RouteLeg();
        return;
    }
    // A stall where the game says no walk gets there: what opens the way, asked now (a lead of the guide,
    // else a shut way whose opening the game waits for now), goes in before this leg once.
    // PathNear, as RouteStart asks: the exact point of a place on a statue said no and sent the walk to a
    // wrong opening place (audit 2026-11-27 night).
    int pathNow = reached ? 1 : PathNear(g_routeUnit, p.x, p.y, uz);
    if (!reached && !p.opened && p.waitScripts.empty() && p.waitGate.empty() && pathNow == 0) {
        g_route[g_routeLeg].opened = true;
        RoutePoint first{0, 0, L""};
        bool found = false;
        if (const GuidePlace* l = LeadFor(g_routeUnit, p.x, p.y, uz)) {
            first = RoutePoint{l->x, l->y, L"сначала: " + l->words};
            first.waitScripts = l->scripts;
            found = true;
        } else {
            const Gate* gt = nullptr;
            float gx = 0, gy = 0;
            std::wstring later;
            if (GateForNoPath(g_routeUnit, p.x, p.y, uz, gt, gx, gy, &later)) {
                first = RoutePoint{gx, gy, L"сначала: " + GateStepWords(*gt)};
                first.waitGate = gt->area;
                found = true;
            } else if (!later.empty()) {
                std::wstring name = p.name;  // RouteStop clears g_route, which p refers into (audit 3)
                RouteStop(L"stalled, the way opens later");
                Speak(L"Застрял: путь к " + name + L" закрыт. Сначала " + later + L".", true);
                return;
            }
        }
        if (found) {
            std::wstring name = p.name;
            g_route.insert(g_route.begin() + g_routeLeg, first);
            LogLine(L"route: stalled with no path, " + first.name + L" first");
            Speak(L"Прохода к " + name + L" нет. Иду " + first.name, true);
            RouteLeg();
            return;
        }
    }
    // A stall where the game says the way is open: a scene, a speech or a crowd held the unit. The order is
    // given again, twice at most per point. Lighting the Beacons, 2026-11-27: Pippin stood 32 m from HoS
    // Monument 01 while the House of the Stewards' entrance scene played (18:53:27) and the route ended;
    // he stood 292 m short of Beregond's opening place (18:56:24) and the route went on to Bergil behind
    // the shut Sixth Level Gate. Both times the next press walked there (audit 4).
    if (!reached && pathNow != 0 && g_route[g_routeLeg].retries < 2) {
        int n = ++g_route[g_routeLeg].retries;
        wchar_t rb[160];
        swprintf_s(rb, L"route: stalled with a path (game says %d), order %d again", pathNow, n);
        LogLine(rb);
        if (n == 2) Speak(L"Стою. Пробую ещё раз: " + p.name, false);
        RouteLeg();
        return;
    }
    // A lead or an opening place not reached: the places after it lie behind the shut way, and walking on
    // only meets the wall (18:56:24). The route stops there.
    if (!reached && (!p.waitScripts.empty() || !p.waitGate.empty())) {
        std::wstring name = p.name;  // RouteStop clears g_route, which p refers into
        RouteStop(L"the lead or opening place was not reached");
        Speak(L"Не дошёл: " + name + L", " + Metres(d) + L". Маршрут остановлен, дальше путь закрыт.", true);
        return;
    }
    if (!reached && !p.roadsTried) {
        g_route[g_routeLeg].roadsTried = true;
        std::vector<RoutePoint> r;
        if (RoadsBetween(ux, uy, g_route[g_routeLeg], false, r)) {
            std::wstring name = g_route[g_routeLeg].name;
            g_route.insert(g_route.begin() + g_routeLeg, r.begin(), r.end());
            Speak(L"Напрямую не прошёл. Иду по дорогам карты к: " + name, true);
            RouteLeg();
            return;
        }
    }
    // A talk in the Shire goes on only while Frodo stands by (the later lines test his area
    // too): the route waits for its end before the next place. Wilmer, 2026-11-02 21:47.
    if (reached && g_routeLeg + 1 < g_route.size()) {
        DWORD talk = HintsLastTalk();
        if (!g_routeTalkHold && now - HintsLastShireTalk() < 3000) {
            g_routeTalkHold = now;
            LogLine(L"route: waiting for the talk to end");
            Speak(L"Жду конца разговора", false);
        }
        if (g_routeTalkHold) {
            if (now - talk < 14000 && now - g_routeTalkHold < 120000) return;
            g_routeTalkHold = 0;
        }
    }
    std::wstring say = reached ? L"" : L"Застрял у точки " + p.name + L", " + std::to_wstring((int)std::lround(d / kUnitsPerMetre)) + L" м. ";
    if (++g_routeLeg >= g_route.size()) {
        // p refers into g_route: its point is copied before the clear (it was read after it, audit 3).
        const float px = p.x, py = p.y;
        g_route.clear();
        LogLine(L"route: finished");
        // Did the game count the entry? Asked 3 s on (ReentryTick), while the unit stays in the area.
        if (reached && !g_routeObjective.empty()) {
            g_reentryTag = g_routeObjective;
            g_reentryUnit = g_routeUnit;
            g_reentryAt = now + 3000;
            g_reentryUntil = now + 30000;
        }
        // No map path here any more: it walks a unit through walls the mission keeps shut. Twice it
        // broke a story (Bilbo out of the cave 01:13:16, past the cocoons 01:51:44). A stall that
        // ends a route is usually such a wall.
        // A shut way is guessed only when the game's path check says no walk gets there.
        int path = pathNow;  // asked above for this very point
        std::wstring hint = reached || path == 1 ? L"" : GateHint(ux, uy, px, py);
        if (hint.empty())
            hint = path == 1 ? L"Цель не достигнута, хотя путь туда есть: возможно, мешают другие отряды или идёт сцена."
                             : L"Цель не достигнута. Возможно, проход закрыт: нужно сперва сделать что-то другое.";
        Speak(say + (reached ? L"Маршрут пройден" : hint), true);
        return;
    }
    Speak(say + L"Дальше: " + g_route[g_routeLeg].name, true);
    RouteLeg();
}

// Stealth: detection in these missions is plain distance (scripts "G ... Spotted":
// DISTANCE_BETWEEN_TEAM <patrol> <hero> < radius; Amon Hen 7 m, Pelargir 15 m), so the player
// gets the nearest threat in bands around the radius, and a route stops before the patrol
// gets there.
float g_threatLast = 0;
DWORD g_threatSaid = 0;

const Threat* NearestThreat(const Scan& s, float ux, float uy, float& best) {
    const Threat* who = nullptr;
    best = 1e9f;
    for (const Threat& t : s.threats) {
        float d = std::hypot(t.x - ux, t.y - uy);
        if (d < best) best = d, who = &t;
    }
    return who;
}

void StealthTick() {
    if (NoCatchOn()) { g_threatBand = 0; return; }  // nobody notices: no warnings, no route stops
    bool wanted = false;
    for (const Objective& o : ReadObjectives()) {
        auto g = g_guides.find(UpperA(o.tag));
        wanted |= o.shown && !o.done && g != g_guides.end() && g->second.danger > 0;
    }
    if (!wanted) { g_threatBand = 0; return; }
    std::vector<uint32_t> sel = Selection();
    if (sel.empty()) return;
    Scan s = RunScan();
    float ux, uy, uz;
    ReadPosition(sel[0], ux, uy, uz);
    float d = 0;
    const Threat* t = NearestThreat(s, ux, uy, d);
    // Riders cover 10 m in a second or two: the first word comes 20 m before the radius.
    int band = !t || d > s.danger + 200.f ? 0 : d > s.danger + 100.f ? 1 : d > s.danger + 30.f ? 2 : 3;
    DWORD now = GetTickCount();
    bool closing = d < g_threatLast - 5.f;
    if (band != g_threatBand || (band >= 2 && now - g_threatSaid > 4000)) {
        std::wstring w;
        if (t && band) {
            w = (band == 3 ? L"Опасно! " : L"") + t->name + L", " + std::to_wstring((int)std::lround(d / kUnitsPerMetre)) +
                L" м, " + Direction(t->x - ux, t->y - uy);
        } else if (g_threatBand) {
            w = L"Рядом чисто";
        }
        if (!w.empty()) {
            Speak(w, band == 3);
            g_threatSaid = now;
        }
        LogLine(L"stealth: band " + std::to_wstring(band) + L" " + w);
    }
    g_threatBand = band;
    g_threatLast = d;
    if (!g_route.empty() && !g_routeDanger && band >= 2 && closing && std::find(sel.begin(), sel.end(), g_routeUnit) != sel.end()) {
        g_routeDanger = now;
        DirectMove(ux, uy, uz);
        LogLine(L"route: stopped for a patrol");
        Speak(L"Стою, патруль рядом", false);
    }
}

// Ctrl+Shift+Home: the three nearest threats and the detection radius.
void ThreatReport() {
    if (NoCatchOn()) { Speak(L"Включена вечная скрытность, патрули вас не заметят", true); return; }
    Scan s = RunScan();
    std::vector<uint32_t> sel = Selection();
    if (s.danger <= 0 || sel.empty()) { Speak(L"Сейчас не нужно прятаться", true); return; }
    float ux, uy, uz;
    ReadPosition(sel[0], ux, uy, uz);
    std::sort(s.threats.begin(), s.threats.end(), [&](const Threat& a, const Threat& b) {
        return std::hypot(a.x - ux, a.y - uy) < std::hypot(b.x - ux, b.y - uy);
    });
    std::wstring w = L"Замечают с " + std::to_wstring((int)std::lround(s.danger / kUnitsPerMetre)) + L" м.";
    for (size_t i = 0; i < s.threats.size() && i < 3; ++i) {
        const Threat& t = s.threats[i];
        w += L" " + t.name + L", " + std::to_wstring((int)std::lround(std::hypot(t.x - ux, t.y - uy) / kUnitsPerMetre)) +
             L" м, " + Direction(t.x - ux, t.y - uy) + L".";
    }
    if (s.threats.empty()) w += L" Врагов не видно.";
    Speak(w, true);
}

// New and completed objectives are spoken (queued, so dialogue lines are not cut),
// with the guide's words for a new one. The first read of a battle is the baseline.
std::map<int, std::pair<bool, bool>> g_objState;
bool g_objBaseline = false;
std::set<std::string> g_objSaid;  // upper-case tags announced this battle
std::set<uint32_t> g_markersSeen;  // ids of the game's lights on the map
bool g_markerBaseline = false;

// The game shows its light silently: said as it appears. Those of the first look at a battle are
// no news (a loaded game).
void WatchMarkers(const Scan& s) {
    // The filter can flip when the last unit in the clear dies or a scene moves the heroes: seen in the log.
    static bool lastOn = false;
    if (s.shroudOn != lastOn) {
        lastOn = s.shroudOn;
        wchar_t b[120];
        swprintf_s(b, L"shroud: filter %s, own units %d of %d in the clear, hidden %d", s.shroudOn ? L"on" : L"off", s.ownClear, s.ownAll, s.shrouded);
        LogLine(b);
    }
    std::vector<const Entry*> fresh;
    std::set<uint32_t> now;
    for (const Entry& e : s.entries) {
        if (e.category != kTargets || strcmp(e.shelf, "#G")) continue;
        now.insert(e.id);
        if (!g_markersSeen.count(e.id)) fresh.push_back(&e);
    }
    bool first = !g_markerBaseline;
    g_markerBaseline = true;
    g_markersSeen = now;
    // The mission's own ping: a flash on the radar, gone in seconds for the eye too.
    std::vector<const Entry*> pings;
    for (const Entry& e : s.entries) {
        if (!e.ping || g_pingsSeen.count(e.id)) continue;
        g_pingsSeen.insert(e.id);
        pings.push_back(&e);
        if (!first) g_pingTick[e.id] = GetTickCount();
    }
    // Not said again (still in the events): a ping within 30 m of one said in the last 2 minutes
    // (Fangorn re-creates its ping at one point every ~15 s with a new id, 41 times in 20 min), and
    // a ping within 15 m of the selected unit (Ithilien pings each ranger team as the player's
    // units reach it: "4 метра, запад" told nothing).
    struct SaidPing { float x, y; DWORD tick; };
    static std::vector<SaidPing> said;
    DWORD tickNow = GetTickCount();
    said.erase(std::remove_if(said.begin(), said.end(), [&](const SaidPing& p) { return tickNow - p.tick > 120000; }), said.end());
    if (!first && !pings.empty()) {
        std::vector<uint32_t> selNow = Selection();
        float sx = 0, sy = 0, sz = 0;
        bool haveSel = !selNow.empty();
        if (haveSel) ReadPosition(selNow[0], sx, sy, sz);
        std::vector<const Entry*> keep;
        for (const Entry* p : pings) {
            bool repeat = std::any_of(said.begin(), said.end(), [&](const SaidPing& q) {
                return std::hypot(p->x - q.x, p->y - q.y) < 30 * kUnitsPerMetre;
            });
            bool atUnit = haveSel && std::hypot(p->x - sx, p->y - sy) < 15 * kUnitsPerMetre;
            if (repeat || atUnit) {
                wchar_t b[120];
                swprintf_s(b, L"pings: at (%.0f, %.0f) not said, %s", p->x, p->y, repeat ? L"repeat of a ping said" : L"at the selected unit");
                LogLine(b);
                continue;
            }
            keep.push_back(p);
            said.push_back({p->x, p->y, tickNow});
        }
        pings.swap(keep);
    }
    if (!first && !pings.empty()) {
        std::wstring t = L"Игра отметила на карте точек: " + std::to_wstring(pings.size()) + L". Они в событиях.";
        if (pings.size() == 1) {
            t = L"Игра отметила точку на карте";
            std::vector<uint32_t> sel = Selection();
            if (!sel.empty()) {
                float x, y, z;
                ReadPosition(sel[0], x, y, z);
                float dx = pings[0]->x - x, dy = pings[0]->y - y;
                t += L", " + Metres(std::hypot(dx, dy));
                if (std::hypot(dx, dy) >= kUnitsPerMetre) t += L", " + Direction(dx, dy);
            }
            t += L". Она в событиях.";
        }
        Speak(t, false);
        wchar_t b[120];
        swprintf_s(b, L"pings: %zu new, first at (%.0f, %.0f)", pings.size(), pings[0]->x, pings[0]->y);
        LogLine(b);
    }
    if (first || fresh.empty()) return;
    std::wstring t = L"Новых меток игры: " + std::to_wstring(fresh.size()) + L".";
    if (fresh.size() == 1) {
        // From the unit in hand: the scanner's reference moves only when the player browses.
        t = L"Новая " + fresh[0]->name;
        std::vector<uint32_t> sel = Selection();
        if (!sel.empty()) {
            float x, y, z;
            ReadPosition(sel[0], x, y, z);
            float dx = fresh[0]->x - x, dy = fresh[0]->y - y;
            t += L", " + Metres(std::hypot(dx, dy));
            if (std::hypot(dx, dy) >= kUnitsPerMetre) t += L", " + Direction(dx, dy);
        }
        t += L". Ctrl+Shift+End в целях, чтобы идти туда.";
    }
    Speak(t, false);
    LogLine(L"markers: " + t);
}

std::map<std::string, int> g_pickupsLeft;           // template -> left on the map, open objectives
std::map<std::string, std::wstring> g_pickupNames;  // template -> what the list calls it
std::set<std::string> g_pickupAttack;               // templates freed by a force attack

// A pick-up gives no word of its own: the game shows a sparkle and a counter on screen. Said for
// the pick-ups of open objectives, as the object leaves the list. Called twice a second.
void WatchPickups(const std::vector<Objective>& obj) {
    std::set<std::string> open;
    for (const Objective& o : obj) {
        if (!o.shown || o.done) continue;
        auto g = g_guides.find(UpperA(o.tag));
        if (g == g_guides.end()) continue;
        for (const GuideObject& go : g->second.objects) {
            const ObjectInfo* info = ObjectsDbFind(go.tmpl);
            if ((info && info->Has("CRATE")) || go.attack || go.words.rfind(L"предмет", 0) == 0) open.insert(go.tmpl);
        }
    }
    if (open.empty()) { g_pickupsLeft.clear(); return; }
    std::map<std::string, int> now;
    Scan s = RunScan();
    int freeLeft = 0;  // cocoons are one template each: "Осталось" counts them all
    // Names of this pass go in after the words: an ordered set lists the next one by now, and "Готово"
    // said its number ("Готово: могильник 2 из 5" for the first, log 2026-11-08 02:13:49).
    std::map<std::string, std::wstring> names;
    for (const Entry& e : s.entries) {
        // "сейчас" copies are left out: a copy counted its pick-up twice, and when the step moved on to
        // another place the count fell and said "Подобрано" for nothing (audit 2026-11-27).
        if ((!e.pickup && !e.attack) || e.group.empty() || e.group == "#C") continue;
        std::string t = UpperA(e.tmpl);
        ++now[t];
        if (!e.hidden || !names.count(t)) names[t] = e.name;  // the listed one of an ordered set
        freeLeft += e.attack;
        if (e.attack) g_pickupAttack.insert(t);
    }
    for (const auto& old : g_pickupsLeft) {
        int left = now.count(old.first) ? now[old.first] : 0;
        if (!open.count(old.first) || left >= old.second) continue;
        std::wstring name = g_pickupNames.count(old.first) ? g_pickupNames[old.first] : names[old.first];
        if (name.rfind(L"предмет: ", 0) == 0) name.erase(0, 9);
        bool freed = g_pickupAttack.count(old.first) != 0;
        std::wstring t = (freed ? L"Готово: " : L"Подобрано: ") + name + L".";
        if (freed ? freeLeft > 0 : left > 0) t += L" Осталось: " + std::to_wstring(freed ? freeLeft : left) + L".";
        Speak(t, false);
        LogLine(L"pickups: " + Widen(old.first.c_str()) + L" " + std::to_wstring(old.second) + L" -> " +
                std::to_wstring(left) + L": " + t);
    }
    g_pickupsLeft = now;
    for (auto& n : names) g_pickupNames[n.first] = n.second;
}

// The game's frame counter moved in the last 1.5 s (ScannerTick): the battle runs. On the loading screen of a
// save the mod already counts a battle, the frame stays 0, and the objective list read then had every
// objective shown: all 15 of Pelargir were spoken as "Новое задание" with their guides, the later ones
// included (live run 2026-12-03 11:27:45, Saved Game 27 loaded from a battle).
DWORD g_frameMovedAt = 0;
uint32_t g_frameSeen = 0;
bool GameAdvancing() { return g_frameMovedAt && GetTickCount() - g_frameMovedAt < 1500; }

void WatchObjectives() {
    if (!GameAdvancing()) return;  // loading (or paused): the list is not the game's yet; no baseline either
    std::vector<Objective> obj = ReadObjectives();
    bool first = !g_objBaseline;
    g_objBaseline = true;
    // The first objective of a mission is shown during the intro, before the first read here:
    // the game's own "new objective" box says it was (Party, Shadow of the Past, Last Alliance).
    std::set<std::string> boxes;
    for (const std::string& tag : HintsTakeObjectiveBoxes()) boxes.insert(UpperA(tag));
    for (const Objective& o : obj) {
        auto old = g_objState.find(o.index);
        bool wasShown = old != g_objState.end() && old->second.first;
        bool wasDone = old != g_objState.end() && old->second.second;
        g_objState[o.index] = {o.shown, o.done};
        bool boxed = boxes.count(UpperA(o.tag)) != 0;
        if (first && !boxed) continue;
        std::wstring t;
        if (o.shown && !o.done && (!wasShown || first) && g_objSaid.insert(UpperA(o.tag)).second) {
            t = L"Новое задание: " + ObjectiveText(o.tag);
            // "Новое задание: Find Gandalf Мест в целях: 1." ran on (18:58:58): the text has no full stop.
            while (!t.empty() && t.back() == L' ') t.pop_back();
            if (!t.empty() && t.back() != L'.' && t.back() != L'!' && t.back() != L'?') t += L'.';
            g_targetKey.clear();  // "цели" opens on what is new, not on the shelf of the last story
            auto g = g_guides.find(UpperA(o.tag));
            if (g != g_guides.end() && !g->second.say.empty()) t += L" " + g->second.say;
            if (g != g_guides.end() && !(g->second.places.empty() && g->second.objects.empty())) {
                Scan s = RunScan(true);
                int places = 0, items = 0;
                const Entry* first = nullptr;
                for (const Entry& e : s.entries) {
                    if (e.hidden || e.category != kTargets || e.group != g->first) continue;
                    places += !e.addr;
                    items += e.pickup || e.attack;
                    if (e.gateStep && !first) first = &e;
                }
                if (places) t += L" Мест в целях: " + std::to_wstring(places) + L".";
                if (items) t += L" Предметов в целях: " + std::to_wstring(items) + L".";
                // The way is shut at the start: say what opens it before the player walks into a wall.
                if (first) t += L" Путь к цели пока закрыт, " + first->name + L".";
            }
        } else if (o.done && !wasDone) {
            t = L"Задание выполнено: " + ObjectiveText(o.tag);
        }
        if (t.empty()) continue;
        Speak(t, false);
        LogLine(L"objectives: [" + std::to_wstring(o.index) + L"] " + Widen(o.tag.c_str()) + L" -> " + t);
    }
    WatchPickups(obj);
}

}  // namespace

namespace {
std::wstring MissionReport();
std::wstring MissionAnswerDev(int qi, int ai);
}  // namespace

// Development server commands of the scanner and the navigator (devserver.h).
void RegisterDevCommands() {
    DevRegister("sel", L"selected units: name, template, position", [](const std::wstring&) {
        std::wstring out;
        for (uint32_t o : Selection()) {
            float x, y, z;
            ReadPosition(o, x, y, z);
            wchar_t b[160];
            swprintf_s(b, L" %08X (%.0f, %.0f, %.0f)\n", o, x, y, z);
            out += NameOf(o) + L" [" + Widen(ScannerTemplateName(o).c_str()) + L"]" + b;
        }
        return out.empty() ? std::wstring(L"nothing selected\n") : out;
    });
    DevRegister("path", L"x y [z]: the game's path check from the first selected unit", [](const std::wstring& a) {
        float x = 0, y = 0, z = 0;
        if (swscanf_s(a.c_str(), L"%f %f %f", &x, &y, &z) < 2) return std::wstring(L"usage: path x y [z]\n");
        std::vector<uint32_t> sel = Selection();
        if (sel.empty()) return std::wstring(L"nothing selected\n");
        return L"game says " + std::to_wstring(PathExists(sel[0], x, y, z)) + L"\n";
    });
    DevRegister("near", L"x y [z]: PathNear (point, 5 m ring, wider rings on an obstacle) and the cell type", [](const std::wstring& a) {
        float x = 0, y = 0, z = 0;
        if (swscanf_s(a.c_str(), L"%f %f %f", &x, &y, &z) < 2) return std::wstring(L"usage: near x y [z]\n");
        std::vector<uint32_t> sel = Selection();
        if (sel.empty()) return std::wstring(L"nothing selected\n");
        return L"near " + std::to_wstring(PathNear(sel[0], x, y, z)) + L", cell type " + std::to_wstring(PathCellType(sel[0], x, y, z)) + L"\n";
    });
    DevRegister("pathfrom", L"fx fy x y[; fx fy x y ...]: the game's quick path check between points, for the first selected unit's locomotor", [](const std::wstring& a) {
        std::vector<uint32_t> sel = Selection();
        if (sel.empty()) return std::wstring(L"nothing selected\n");
        std::vector<std::array<float, 4>> pairs;
        std::wstringstream ss(a);
        for (std::wstring part; std::getline(ss, part, L';');) {
            std::array<float, 4> p{};
            if (swscanf_s(part.c_str(), L"%f %f %f %f", &p[0], &p[1], &p[2], &p[3]) == 4) pairs.push_back(p);
        }
        if (pairs.empty()) return std::wstring(L"usage: pathfrom fx fy x y[; ...]\n");
        float x, y, z;
        ReadPosition(sel[0], x, y, z);
        std::vector<int> r = PathFromMany(sel[0], pairs, z);
        std::wstring out;
        for (size_t i = 0; i < pairs.size(); ++i) out += std::to_wstring(i < r.size() ? r[i] : -9) + L"\n";
        return out;
    });
    DevRegister("shut", L"areas the mission keeps shut now (HUMAN_IMPASSABLE_AREA)", [](const std::wstring&) {
        std::wstring out;
        for (const std::string& a : ShutAreas()) out += Widen(a.c_str()) + L"\n";
        return out.empty() ? std::wstring(L"none\n") : out;
    });
    DevRegister("script", L"<name>: a side script's state (active byte +0x40, one-shot +0x29)", [](const std::wstring& a) {
        uint32_t sc = ScannerScriptNamed(UpperA(Utf8(a)));
        if (!sc) return std::wstring(L"no such script\n");
        uint8_t active = 0, once = 0;
        SafeRead(sc + 0x40, &active, 1);
        SafeRead(sc + 0x29, &once, 1);
        return L"active " + std::to_wstring(active) + L", one-shot " + std::to_wstring(once) + L"\n";
    });
    DevRegister("move", L"x y [z]: the selected units walk there (a plain move order)", [](const std::wstring& a) {
        float x = 0, y = 0, z = 0;
        if (swscanf_s(a.c_str(), L"%f %f %f", &x, &y, &z) < 2) return std::wstring(L"usage: move x y [z]\n");
        return std::wstring(DirectMove(x, y, z) ? L"ordered\n" : L"refused\n");
    });
    DevRegister("steps", L"the \"сейчас\" list of \"цели\": one step per open objective", [](const std::wstring&) {
        Scan s = RunScan(true);
        std::wstring out;
        for (const Entry& e : s.entries)
            if (e.category == kTargets && e.group == "#C") {
                wchar_t b[80];
                swprintf_s(b, L" | (%.0f, %.0f) %S%s\n", e.x, e.y, e.nameSource, e.placed ? L"" : L" no place");
                out += e.name + b;
            }
        return out.empty() ? std::wstring(L"none\n") : out;
    });
    DevRegister("trace", L"[tag] what the game waits for (all open objectives without a tag)", [](const std::wstring& a) {
        std::wstring out;
        for (const Objective& o : ReadObjectives()) {
            if (!a.empty() ? UpperA(o.tag) != UpperA(Utf8(a)) : (!o.shown || o.done)) continue;
            float x = 0, y = 0;
            std::wstring w;
            bool st = ObjTraceStep(o.tag, x, y, w);
            wchar_t b[60];
            swprintf_s(b, L" (%.0f, %.0f)", x, y);
            out += Widen(o.tag.c_str()) + L": " + ObjTraceExplain(o.tag) + (st ? L" | step: " + w + b : L" | no step") + L"\n";
        }
        return out.empty() ? std::wstring(L"none\n") : out;
    });
    DevRegister("assist", L"the mission assistant's questions and answers now, the \"сейчас\" steps and the game's path check (nothing pressed)",
                [](const std::wstring&) { return MissionReport(); });
    DevRegister("answer", L"q a: the mission assistant's answer a to question q (1-based), as End, End", [](const std::wstring& a) {
        int q = 0, n = 0;
        if (swscanf_s(a.c_str(), L"%d %d", &q, &n) != 2) return std::wstring(L"usage: answer q a\n");
        return MissionAnswerDev(q, n);
    });
    DevRegister("select", L"<hex object> [...]: selects these objects (SelectObjectsDirect), as the mod's own selections do", [](const std::wstring& a) {
        std::vector<uint32_t> objs;
        std::wstringstream ss(a);
        for (std::wstring w; ss >> w;) objs.push_back((uint32_t)wcstoul(w.c_str(), nullptr, 16));
        if (objs.empty()) return std::wstring(L"usage: select <hex object> [...]\n");
        SelectObjectsDirect(objs);
        return std::wstring(L"selected ") + std::to_wstring(Selection().size()) + L"\n";
    });
    DevRegister("enter", L"<hex object>: the selected units enter it (MSG_ENTER, as Ctrl+End on a boat)", [](const std::wstring& a) {
        uint32_t o = (uint32_t)wcstoul(a.c_str(), nullptr, 16);
        return std::wstring(o && EnterObject(o) ? L"sent\n" : L"not sent\n");
    });
    DevRegister("pos", L"<hex object> [...]: name, position, health %", [](const std::wstring& a) {
        std::wstring out;
        std::wstringstream ss(a);
        for (std::wstring w; ss >> w;) {
            uint32_t o = (uint32_t)wcstoul(w.c_str(), nullptr, 16);
            float x = 0, y = 0, z = 0;
            ReadPosition(o, x, y, z);
            wchar_t b[120];
            swprintf_s(b, L" %08X (%.0f, %.0f, %.0f) health %d\n", o, x, y, z, HealthPercent(o));
            out += NameOf(o) + b;
        }
        return out;
    });
    DevRegister("map", L"the running map's folder name", [](const std::wstring&) {
        return Widen(RoadsMapName(ObjectiveTags()).c_str()) + L"\n";
    });
}

void ScannerInit(HWND gameWindow, const std::wstring& modDir) {
    g_wnd = gameWindow;
    LoadLabels(modDir);
    LoadGuides(modDir + L"\\guides.ini", false);
    LoadGuides(modDir + L"\\guides-auto.ini", true);
    LoadGuides(modDir + L"\\stealth.ini", false);
    RoadsLoad(modDir + L"\\roads.txt");
    LoadGates(modDir + L"\\gates.txt");
    RegisterDevCommands();
}

// The game the lists belong to: the script tables' stamp and the map. Audit 3, 2026-11-27: a new game was
// told only by the frame counter going back, so a save of another mission (or of this one) made at a later
// frame kept the old game's state: objectives by index ("Задание выполнено" for every one done in the save,
// no "Новое задание" where the old game had one shown at that index), visited places, opening places walked.
// A load allocates the sides' script lists anew; a pause menu or a cinematic does not (the log of 18:25-18:30
// shows no re-read of the script table over five HUD returns).
uint32_t g_gameStamp = 0;
std::string g_gameMap;
bool g_gameSeen = false;

void ScannerTick() {
    bool battle = MenuInBattle();
    if (battle != g_wasInBattle) {
        g_wasInBattle = battle;
        // A new game (the frame counter went back, or another script table or map) empties everything; a pause
        // menu that hides the battle HUD for a moment keeps the lists.
        uint32_t gl = U32(kTheGameLogic);
        uint32_t frame = Ptr(gl) ? U32(gl + 0x40) : 0;
        uint32_t stamp = battle ? ScriptTablesStamp() : 0;
        std::string map = battle ? RoadsMapName(ObjectiveTags()) : std::string();
        // The map only when both are known: the objective list can still be empty when the HUD first shows.
        bool otherGame = battle && g_gameSeen &&
                         ((stamp && g_gameStamp && stamp != g_gameStamp) || (!map.empty() && !g_gameMap.empty() && map != g_gameMap));
        if (battle && (frame < g_lastFrame || otherGame)) {
            wchar_t nb[200];
            swprintf_s(nb, L"scanner: new game (frame %u, last %u; script tables %08X, last %08X; map %S, last %S)", frame,
                       g_lastFrame, stamp, g_gameStamp, map.c_str(), g_gameMap.c_str());
            LogLine(nb);
            g_reachCache.clear();
            g_reentryTries.clear();
            g_order.clear();
            g_index = -1;
            g_category = kMine;
            for (int& k : g_kind) k = kAll;
            g_haveRef = false;
            g_refId = 0;
            g_lastSelection.clear();
            g_objectiveSecond.clear();
            g_containOffset = -1;
            g_containTried = 0;
            g_autoPre.clear();
            g_autoDone.clear();
            g_autoWaiting.clear();
            g_autoBaseline = false;
            g_objState.clear();
            g_objBaseline = false;
            g_objSaid.clear();
            g_autoTarget = 0;
            RouteStop(L"a new game");
            // Opening places walked to and the last stall belong to the old game too: a restart of the
            // mission skipped its first opening places (audit 2026-11-27).
            g_gateVisited.clear();
            g_stallGate.clear();
            g_stallTag.clear();
            ObjTraceForget();
            g_pingsSeen.clear();
            g_pingTick.clear();
            g_visited.clear();
            g_scriptTableRead = false;
            g_targetKey.clear();
            HintsForget();
            CombatForget();
        }
        if (battle) {
            g_gameSeen = true;
            if (stamp) g_gameStamp = stamp;
            if (!map.empty()) g_gameMap = map;
        }
        g_lastFrame = frame;
        g_healthLevel.clear();  // a loaded game or the end of a pause: levels are taken afresh, silently
        g_pickupsLeft.clear();  // a loaded game has its own: counted afresh
        g_markerBaseline = false;
        g_templates.clear();  // a map can define its own templates: names are read again
        g_pendingPlace = 0;
        g_templateVtable = 0;
        if (battle) {
            Scan s = RunScan();
            uint32_t local = s.local;
            int events = 0, objectives = 0;
            for (const Entry& e : s.entries) events += e.category == kEvents, objectives += e.category == kObjectives;
            wchar_t b[600];
            swprintf_s(b, L"scanner: battle; local player %08X \"%s\" faction %S; walked %d, kept %zu, not in ini %d, "
                          L"not selectable %d, soldiers %d (field obj+0x%X), civilians %d, no owner %d, ids unique %d, "
                          L"radar events %d, objectives %d, dead %d, rubble %d, beyond border (%.0f x %.0f) %d, %.2f ms",
                       local, local ? ReadUnicodeString(U32(local + kPlayerName)).c_str() : L"",
                       local ? game::ReadAsciiString(U32(local + kPlayerFaction)).c_str() : "", s.walked,
                       s.entries.size(), s.notInIni, s.notSelectable, s.soldiers, g_containOffset, s.civilians,
                       s.badOwner, (int)s.idsUnique, events, objectives, s.dead, s.rubble, s.maxX, s.maxY, s.outside, s.ms);
            LogLine(b);
            swprintf_s(b, L"shroud: read %d, table %d x %d, player slot %d, own units %d of %d in the clear, filter %s, hidden %d",
                       (int)s.shroudRead, s.shroudW, s.shroudH, s.shroudPlayer, s.ownClear, s.ownAll, s.shroudOn ? L"on" : L"off", s.shrouded);
            LogLine(b);
            LogFilterDiagnostics();
            LogObjectives(s);
        }
    }
    if (!battle) return;
    if (uint32_t gl = U32(kTheGameLogic)) g_lastFrame = U32(gl + 0x40);
    // A step of a few frames is the game running; the jump from 0 to the save's frame (5016 at 11:28) is the load.
    if (g_frameSeen && g_lastFrame > g_frameSeen && g_lastFrame - g_frameSeen < 90) g_frameMovedAt = GetTickCount();
    g_frameSeen = g_lastFrame;
    WatchPlacement();
    static int tick = 0;
    if (tick % 2 == 1) SweepScriptsSeenOn();  // 5 times a second: scripts that fire between two looks count as fired
    RouteTick();
    ReentryTick();
    if (tick % 5 == 0) WatchObjectives();
    if (tick % 2 == 0) StealthTick();
    if (++tick % 5 == 0 && !g_labels.empty()) {
        bool any = false;
        for (const auto& l : g_labels) any |= l.second.autoWalk;
        Scan s = RunScan();
        WatchMarkers(s);
        if (any) AutoWalk(s);
    }
    // No background build of "сейчас" (tried 2026-11-27 night, every 2 s while in "цели"): the worker
    // waited for game frames then (the tracer's 208 scripts take 3 ms of a frame, the wait for that
    // frame 45 ms) and a dev key press of 100 ms was lost. A key in "цели" costs 140 ms cold, 70 warm.
    if (tick % 10 == 3) {  // about once a second
        Scan hs = RunScan();
        HealthWatch(hs);
        MarkGateVisits(hs, ObjectiveTags());
    }
    // Selection changes are spoken: the player selects with the game's own keys.
    std::vector<uint32_t> sel = Selection();
    SelectionMismatchLog(sel);
    if (sel == g_lastSelection) return;
    g_lastSelection = sel;
    std::wstring t = sel.empty() ? L"Выделение снято" : L"Выделено: " + SelectionWords(sel);
    Speak(t, true);
    LogLine(L"scanner: selection " + std::to_wstring(sel.size()) + L" -> " + t);
}

// Special power timers (game.dat 2.01, Ghidra project AgeOfTheRingAccess 2026-11-25):
// - object +0x24C: the behavior modules, a null-ended array (walked so by 0x897E01).
// - a module's behavior interface at +0xC; its vtable slot +0x20 is the special-power getter, the
//   stub 0x863BF3 (returns module +0x10) in every SpecialPowerModule (constructor 0x8973EE).
// - the power interface at module +0x10: +8 the frame it is ready on, +0xC > 0 while paused
//   (getReadyFrame 0x89724B, isReady 0x896C72, percent 0x896CF2), +0x18 a byte that disables it.
//   module +4 is its module data, whose +8 is the SpecialPowerTemplate.
// - SpecialPowerTemplate (ctor 0x7B1F5B, lookup by name 0x7B1D07): +4 override (0x688D3C follows
//   it), +0x10 name, +0x14 id, +0x20 ReloadTime in frames, byte +0x59 a player-wide timer, then the
//   ready frame is in the owning player's list at +0x724 (std::list: next, prev, id, frame; 0x6AD26F).
// - logic frame TheGameLogic +0x40; 5 logic frames a second (0xD9F608 = 5, ms x 0.005 at 0x73A429).
// Reads only. Seconds left (0 when ready), -1 paused, -2 no such power on this object.
int ScannerPowerReadyIn(uint32_t obj, const std::string& power) {
    if (!Ptr(obj) || power.empty()) return -2;
    uint32_t mods = U32(obj + 0x24C);
    uint32_t gl = U32(kTheGameLogic);
    if (!Ptr(mods) || !Ptr(gl)) return -2;
    uint32_t now = U32(gl + 0x40);
    for (int i = 0; i < 128; ++i) {
        uint32_t m = U32(mods + i * 4);
        if (!Ptr(m)) break;
        uint32_t vt = U32(m + 0xC);
        if (!Ptr(vt) || U32(vt + 0x20) != 0x863BF3u) continue;
        uint32_t data = U32(m + 4), tmpl = Ptr(data) ? U32(data + 8) : 0;
        if (!Ptr(tmpl) || _stricmp(game::ReadAsciiString(U32(tmpl + 0x10)).c_str(), power.c_str()) != 0) continue;
        uint32_t rt = tmpl;
        for (int k = 0; k < 8 && Ptr(U32(rt + 4)); ++k) rt = U32(rt + 4);
        uint32_t pw = m + 0x10;
        uint8_t disabled = 0, shared = 0;
        SafeRead(pw + 0x18, &disabled, 1);
        SafeRead(rt + 0x59, &shared, 1);
        uint32_t ready = U32(pw + 8);
        if (shared) {
            uint32_t player = OwnerOf(obj), head = Ptr(player) ? U32(player + 0x724) : 0;
            ready = now;
            uint32_t id = U32(rt + 0x14);
            for (uint32_t n = Ptr(head) ? U32(head) : 0, k = 0; Ptr(n) && n != head && k < 512; n = U32(n), ++k)
                if (U32(n + 8) == id) { ready = U32(n + 12); break; }
        } else if ((int)U32(pw + 0xC) > 0) {
            return -1;
        }
        wchar_t b[200];
        swprintf_s(b, L"powers: %S on %08X: ready frame %u, now %u, shared %d, disabled %d, reload %u frames", power.c_str(),
                   obj, ready, now, shared, disabled, U32(rt + 0x20));
        LogLine(b);
        if (disabled) return -1;
        if (ready <= now) return 0;
        return (int)((ready - now + 4) / 5);
    }
    return -2;
}

std::string ScannerLocalFaction() {
    uint32_t local = LocalPlayer();
    return local ? game::ReadAsciiString(U32(local + kPlayerFaction)) : std::string();
}

// Test aids for the long campaign test (2026-11-01): the player tests for days while fixes
// wait, so a stuck mission must not stop the test, and each problem spot must be findable in
// the log. Ctrl+Shift+F11: a numbered mark with the mission's state. Ctrl+Shift+F10 twice
// within 3 s: the mission ends as won (HintsRequestVictory), the campaign goes on.
void ScannerTestKeys(bool gameFocused) {
    static bool down10 = false, down11 = false;
    static DWORD armed = 0;
    static int marks = 0;
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool k10 = gameFocused && ctrl && shift && (GetAsyncKeyState(VK_F10) & 0x8000);
    bool k11 = gameFocused && ctrl && shift && (GetAsyncKeyState(VK_F11) & 0x8000);
    bool p10 = k10 && !down10, p11 = k11 && !down11;
    down10 = k10, down11 = k11;
    if (p11) {
        ++marks;
        std::vector<std::wstring> lines;
        wchar_t b[200];
        uint32_t gl = U32(kTheGameLogic);
        swprintf_s(b, L"MARK %d by the player: battle %d, frame %u, mission tags:", marks, (int)MenuInBattle(),
                   Ptr(gl) ? U32(gl + 0x40) : 0);
        std::wstring head = b;
        for (const Objective& o : ReadObjectives()) {
            lines.push_back(L"  objective [" + std::to_wstring(o.index) + L"] " + Widen(o.tag.c_str()) +
                            (o.shown ? L" shown" : L"") + (o.done ? L" done" : L"") + L": " + ObjectiveText(o.tag));
        }
        for (uint32_t o : Selection()) {
            float x, y, z;
            ReadPosition(o, x, y, z);
            swprintf_s(b, L"  selected %s (%S) at (%.0f, %.0f, %.0f)", NameOf(o).c_str(),
                       TemplateOf(U32(o + kObjTemplate)).name.c_str(), x, y, z);
            lines.push_back(b);
        }
        float cx = 0, cy = 0;
        CameraPosition(cx, cy);
        swprintf_s(b, L"  camera (%.0f, %.0f), money %d", cx, cy, LocalPlayer() ? (int)U32(LocalPlayer() + kPlayerMoney) : -1);
        lines.push_back(b);
        for (const std::wstring& h : HintsRecent(8)) lines.push_back(L"  recent: " + h);
        lines.insert(lines.begin(), head + L" " + std::to_wstring(lines.size()) + L" lines");
        LogLines(lines);
        Speak(L"Метка " + std::to_wstring(marks) + L" записана", true);
    }
    if (p10) {
        if (!MenuInBattle()) { Speak(L"Пропуск миссии работает только в бою", true); return; }
        if (armed && GetTickCount() - armed < 3000) {
            armed = 0;
            HintsRequestVictory();
            Speak(L"Пропускаю миссию", true);
        } else {
            armed = GetTickCount();
            Speak(L"Пропустить миссию? Нажмите ещё раз в течение 3 секунд", true);
        }
    }
}

std::vector<uint32_t> ScannerSelection() { return Selection(); }
void ScannerSelectionHeard() { g_lastSelection = Selection(); }

std::vector<std::string> ScannerObjectiveTags() { return ObjectiveTags(); }

std::wstring ScannerNameOf(uint32_t obj) { return NameOf(obj); }

uint32_t ScannerScriptNamed(const std::string& upperName) {
    if (!g_scriptTableRead || ScriptTablesStamp() != g_scriptStamp) ReadScriptTable();
    auto it = g_scriptTable.find(upperName);
    return it == g_scriptTable.end() ? 0 : it->second;
}

bool ScannerScriptSeenOn(const std::string& upperName) {
    uint32_t sc = ScannerScriptNamed(upperName);
    return sc && g_scriptSeenOn.count(sc) != 0;
}

std::string ScannerTemplateName(uint32_t obj) {
    uint32_t t = IsObject(obj) ? U32(obj + kObjTemplate) : 0;
    return Ptr(t) ? TemplateOf(t).name : std::string();
}

// Template +0x70: the command set name (dumps of 2026-11-01 01:00-01:09).
std::string ScannerCommandSetName(uint32_t obj) {
    uint32_t t = IsObject(obj) ? U32(obj + kObjTemplate) : 0;
    return Ptr(t) ? game::ReadAsciiString(U32(t + 0x70)) : std::string();
}

uint32_t ScannerOwnObjectNamed(const char* part) {
    uint32_t local = LocalPlayer(), gl = U32(kTheGameLogic);
    std::string want = UpperA(part);
    int steps = 0;
    for (uint32_t p : GameObjects()) {
        uint32_t t = U32(p + kObjTemplate);
        if (!Ptr(t) || OwnerOf(p) != local) continue;
        if (UpperA(TemplateOf(t).name).find(want) != std::string::npos) return p;
    }
    return 0;
}

std::vector<uint32_t> ScannerOwnObjectsNamed(const char* part) {
    std::vector<uint32_t> out;
    uint32_t local = LocalPlayer(), gl = U32(kTheGameLogic);
    std::string want = UpperA(part);
    int steps = 0;
    for (uint32_t p : GameObjects()) {
        uint32_t t = U32(p + kObjTemplate);
        if (!Ptr(t) || OwnerOf(p) != local) continue;
        if (UpperA(TemplateOf(t).name).find(want) != std::string::npos) out.push_back(p);
    }
    return out;
}

// 1 / 0 for an active / inactive script of the table, -1 when it is not there.
static int ScriptOn(const std::string& upperName) {
    if (upperName.empty()) return -1;
    if (!g_scriptTableRead || ScriptTablesStamp() != g_scriptStamp) ReadScriptTable();
    auto it = g_scriptTable.find(upperName);
    uint8_t on = 0;
    if (it == g_scriptTable.end() || !SafeRead(it->second + 0x40, &on, 1)) return -1;
    return on ? 1 : 0;
}

static bool InPoly(const std::vector<std::pair<float, float>>& poly, float x, float y) {
    if (poly.size() < 3) return false;
    bool in = false;  // even-odd rule, as InGate
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        float x1 = poly[i].first, y1 = poly[i].second, x2 = poly[j].first, y2 = poly[j].second;
        if ((y1 > y) != (y2 > y) && x < (x2 - x1) * (y - y1) / (y2 - y1) + x1) in = !in;
    }
    return in;
}

// Own living units (no winch) inside the rule's trap outline.
static std::vector<uint32_t> TrappedUnits(const WinchRule& w) {
    std::vector<uint32_t> out;
    if (w.poly.size() < 3) return out;
    ScannerForEachOwnObject([&](uint32_t p) {
        if (ScannerObjectDead(p)) return;
        if (UpperA(ScannerTemplateName(p)).find("AOTROSGILIATHSECRETDOOR") != std::string::npos) return;
        float x, y, z;
        if (ScannerPosition(p, x, y, z) && InPoly(w.poly, x, y)) out.push_back(p);
    });
    return out;
}

// Rescue state of a trap winch: set when the mod turned it back to free someone, cleared when the
// winch is turned open again with nobody inside.
static bool g_winchRescue = false;

static const WinchRule* WinchRuleNear(float x, float y) {
    const WinchRule* best = nullptr;
    float bd = 30 * kUnitsPerMetre;
    for (const WinchRule& w : g_winches) {
        float d = std::hypot(w.x - x, w.y - y);
        if (d < bd) bd = d, best = &w;
    }
    return best;
}

int ScannerWinchMayTurn(float x, float y) {
    const WinchRule* best = WinchRuleNear(x, y);
    if (!best) return -1;
    int on = ScriptOn(best->script);
    if (on < 0) return -1;
    if (best->trapScript.empty()) return on;
    // A trap winch. Never shut anyone in: while a unit stands in the trap, the winch is turned only to
    // let it out (its Close script active: the winch is open and the unit is shut in).
    std::vector<uint32_t> in = TrappedUnits(*best);
    if (in.empty()) {
        if (on == 1 && g_winchRescue) LogLine(L"winch rescue: nobody shut in any more, turning the winch open again");
        return on;
    }
    if (ScriptOn(best->trapScript) == 1) {
        if (!g_winchRescue) LogLine(L"winch rescue: " + std::to_wstring(in.size()) + L" shut in, turning the winch back");
        g_winchRescue = true;
        return 1;
    }
    return 0;  // the open script waits, but a unit stands in the trap: hold
}

// Every 250 ms from AutoLeverTick: the trap winch's rescue walks. Shut in (the Close script active):
// the nearest free unit walks to the winch so that it becomes ours (AutoLeverTick then turns it back).
// Rescue under way and the open script active again: the shut-in units walk out through the open grate.
// Before the winch was ever turned, a unit in the trap only holds the winch, with one warning.
void ScannerWinchRescueTick() {
    static DWORD lastOrder = 0;
    static std::set<std::string> said;
    DWORD now = GetTickCount();
    for (const WinchRule& w : g_winches) {
        if (w.trapScript.empty() || w.poly.size() < 3) continue;
        int open = ScriptOn(w.script), close = ScriptOn(w.trapScript);
        if (open < 0 || close < 0) continue;
        std::vector<uint32_t> in = TrappedUnits(w);
        if (in.empty()) {
            said.erase("hold"); said.erase("fetch"); said.erase("out");
            if (close == 1 && g_winchRescue) {  // turned open again with nobody inside: done
                g_winchRescue = false;
                LogLine(L"winch rescue: done, everyone out and the winch open");
                Speak(L"Все вышли из канала, решётки открыты. Ведите всех к выходу", false);
            }
            continue;
        }
        std::wstring names;
        for (uint32_t p : in) names += (names.empty() ? L"" : L", ") + ScannerNameOf(p);
        if (close == 1) {
            // Shut in. Is someone at the winch? Else send the nearest free unit there.
            bool atWinch = false;
            uint32_t nearest = 0;
            float nd = 1e9f;
            ScannerForEachOwnObject([&](uint32_t p) {
                if (ScannerObjectDead(p)) return;
                if (UpperA(ScannerTemplateName(p)).find("AOTROSGILIATHSECRETDOOR") != std::string::npos) return;
                if (std::find(in.begin(), in.end(), p) != in.end()) return;
                float x, y, z;
                if (!ScannerPosition(p, x, y, z)) return;
                float d = std::hypot(x - w.standX, y - w.standY);
                if (d < 6 * kUnitsPerMetre) atWinch = true;
                if (d < nd) nd = d, nearest = p;
            });
            if (!said.count("fetch")) {
                said.insert("fetch");
                LogLine(L"winch rescue: shut in: " + names + (atWinch ? L"; a unit is at the winch" : L"; fetching one"));
                Speak(names + L" заперт в канале. " +
                          (nearest && !atWinch ? ScannerNameOf(nearest) + L" идёт к главной лебёдке, " : std::wstring()) +
                          L"мод повернёт её обратно и выведет запертых",
                      false);
            }
            if (!atWinch && nearest && w.standX != 0 && now - lastOrder > 5000) {
                lastOrder = now;
                MoveObjectTo(nearest, w.standX, w.standY, 0);
            }
        } else if (open == 1 && g_winchRescue) {
            // The winch is turned back: the grate is open, walk them out.
            if (!said.count("out")) {
                said.insert("out");
                LogLine(L"winch rescue: grate open, walking out: " + names);
                Speak(L"Решётка открыта, вывожу из канала: " + names, false);
            }
            if (w.outX != 0 && now - lastOrder > 4000) {
                lastOrder = now;
                for (uint32_t p : in) MoveObjectTo(p, w.outX, w.outY, 0);
            }
        } else if (open == 1 && !said.count("hold")) {
            // Only once the winch is ours (a unit stands by it): a hero walking the canal is no news.
            bool ours = false;
            for (uint32_t o : ScannerOwnObjectsNamed("AOTROsgiliathSecretDoor")) {
                float x, y, z;
                if (ScannerPosition(o, x, y, z) && std::hypot(x - w.x, y - w.y) < 5 * kUnitsPerMetre) ours = true;
            }
            if (!ours) continue;
            said.insert("hold");
            LogLine(L"winch rescue: holding the winch, in the trap: " + names);
            Speak(L"Главную лебёдку пока не поворачиваю: " + names +
                      L" в восточном канале, решётка запрёт. Сначала выведите из канала",
                  false);
        }
    }
}

bool ScannerPosition(uint32_t obj, float& x, float& y, float& z) {
    if (!IsObject(obj)) return false;
    ReadPosition(obj, x, y, z);
    return true;
}

// Evil sides: playertemplate.ini "Evil = Yes" (Mordor, Isengard, Wild, Guldur, Angmar) and
// the campaign sides of the same camps found in the object INI (Harad, Morgul, Rhun, Rhudaur).
bool EvilSide(const std::string& side) {
    static const char* kEvil[] = {"MORDOR", "ISENGARD", "WILD", "GULDUR", "ANGMAR", "HARAD", "MORGUL", "RHUN", "RHUDAUR"};
    std::string s = UpperA(side);
    for (const char* e : kEvil)
        if (s == e) return true;
    return false;
}

std::vector<ScanTarget> ScannerTargets(int kinds, uint32_t from) {
    std::vector<ScanTarget> out;
    float fx = 0, fy = 0, fz = 0;
    if (!ScannerPosition(from, fx, fy, fz)) CameraPosition(fx, fy);
    bool localEvil = EvilSide(ScannerLocalFaction());
    Scan s = RunScan();
    for (const Entry& e : s.entries) {
        if (!e.addr || e.addr == from) continue;
        int kind = 0;
        if (e.category == kMine || e.category == kAllies) kind = kTargetAlly;
        else if (e.category == kNeutral) kind = e.kind == kBuildings ? kTargetNeutral : kTargetNeutral | kTargetEnemy;  // wild creeps fight
        else if (e.category == kOthers) kind = EvilSide(e.side) != localEvil ? kTargetEnemy : kTargetAlly;
        if (!(kind & kinds)) continue;
        ScanTarget t;
        t.addr = e.addr;
        t.x = e.x, t.y = e.y, t.z = e.z;
        t.name = e.name + (e.soldiers ? L", в отряде " + std::to_wstring(e.soldiers) : L"");
        t.metres = std::hypot(e.x - fx, e.y - fy) / kUnitsPerMetre;
        t.direction = Direction(e.x - fx, e.y - fy);
        t.building = e.kind == kBuildings;
        t.hidden = e.hidden;
        t.mine = e.category == kMine;
        out.push_back(t);
    }
    std::sort(out.begin(), out.end(), [](const ScanTarget& a, const ScanTarget& b) { return a.metres < b.metres; });
    return out;
}

uint32_t ScannerLocalPlayer() { return LocalPlayer(); }
uintptr_t ScannerPlayerList() { return kThePlayerList; }

void ScannerForEachOwnObject(const std::function<void(uint32_t)>& fn) {
    uint32_t local = LocalPlayer(), gl = U32(kTheGameLogic);
    if (!local || !Ptr(gl)) return;
    int n = 0;
    for (uint32_t p : GameObjects())
        if (OwnerOf(p) == local) fn(p);
}

void ScannerForEachObject(const std::function<void(uint32_t)>& fn) {
    uint32_t gl = U32(kTheGameLogic);
    if (!Ptr(gl)) return;
    int n = 0;
    for (uint32_t p : GameObjects()) fn(p);
}

// What the player can read in "чужие", buildings left out: a mission's base can be its story.
std::vector<uint32_t> ScannerVisibleEnemies() {
    Scan s = RunScan();
    std::vector<uint32_t> out;
    std::set<uint32_t> hordes;
    for (const Entry& e : s.entries) {
        if (e.category != kOthers || !e.addr || e.hidden || e.kind == kBuildings) continue;
        out.push_back(e.addr);
        if (e.soldiers > 0) hordes.insert(e.addr);
    }
    if (g_containOffset >= 0 && !hordes.empty())
        ScannerForEachObject([&](uint32_t p) {
            if (hordes.count(U32(p + g_containOffset))) out.push_back(p);
        });
    return out;
}

// The accelerator's candidates (accel.cpp, dev commands only): every object of "чужие", allies and neutral with a place, under the
// shroud too, with the soldiers of their hordes (each with its horde's team), and the game's relationship of
// the local player to its team (Player_GetRelationshipToTeam 0x6ADBEB: 0 enemies, 1 neutral, 2 allies).
std::vector<ScannerFoe> ScannerFoes() {
    Scan s = RunScan();
    std::vector<ScannerFoe> out;
    std::map<uint32_t, size_t> hordes;
    for (const Entry& e : s.entries) {
        if ((e.category != kOthers && e.category != kAllies && e.category != kNeutral) || !e.addr) continue;
        ScannerFoe f;
        f.addr = e.addr, f.x = e.x, f.y = e.y, f.hidden = e.hidden, f.building = e.kind == kBuildings, f.other = e.category == kOthers;
        f.tmpl = UpperA(ScannerTemplateName(e.addr)), f.name = e.name;
        f.team = U32(e.addr + kObjTeam);
        if (e.soldiers > 0) hordes[e.addr] = out.size();
        out.push_back(f);
    }
    if (g_containOffset >= 0 && !hordes.empty()) {
        std::vector<ScannerFoe> soldiers;
        ScannerForEachObject([&](uint32_t p) {
            auto it = hordes.find(U32(p + g_containOffset));
            if (it == hordes.end()) return;
            ScannerFoe f = out[it->second];
            f.addr = p, f.horde = it->first;
            ReadPosition(p, f.x, f.y, f.z);
            soldiers.push_back(f);
        });
        out.insert(out.end(), soldiers.begin(), soldiers.end());
    }
    std::vector<uint32_t> teams;
    for (const ScannerFoe& f : out)
        if (Ptr(f.team) && std::find(teams.begin(), teams.end(), f.team) == teams.end()) teams.push_back(f.team);
    std::vector<int> rel = s.local && !teams.empty() ? RelationsToTeams(s.local, teams) : std::vector<int>();
    for (ScannerFoe& f : out)
        for (size_t i = 0; i < teams.size() && i < rel.size(); ++i)
            if (teams[i] == f.team) f.relation = rel[i];
    return out;
}

// The object the scanner's cursor stands on now (no re-sort, nothing spoken).
uint32_t ScannerCurrentObject() {
    Scan s = RunScan();
    const Entry* e = CurrentEntry(s);
    return e ? e->addr : 0;
}

int ScannerHordeOf(uint32_t obj) {
    if (g_containOffset < 0) return -1;
    uint32_t h = U32(obj + g_containOffset);
    return Ptr(h) && IsObject(h) ? 1 : 0;
}

std::vector<TacticalUnit> ScannerTactical() {
    Scan s = RunScan();
    std::vector<TacticalUnit> out;
    ShroudMap shroud;
    bool shroudRead = ReadShroud(s.local, shroud);
    bool localEvil = EvilSide(ScannerLocalFaction());
    for (const Entry& e : s.entries) {
        if (!e.addr || e.hidden) continue;
        TacticalUnit u;
        u.addr = e.addr;
        u.x = e.x, u.y = e.y;
        u.tmpl = e.tmpl;
        u.name = e.name;
        u.building = e.kind == kBuildings;
        if (e.category == kMine) {
            out.push_back(u);
            continue;
        }
        bool foe = (e.category == kOthers && EvilSide(e.side) != localEvil) || e.category == kNeutral;
        if (!foe || u.building) continue;
        u.enemy = true;
        u.seen = !shroudRead || ShroudAt(shroud, e.x, e.y) == 0;
        out.push_back(u);
    }
    return out;
}

std::wstring ScannerDirection(float dx, float dy) { return Direction(dx, dy); }
std::wstring ScannerMetres(float units) { return Metres(units); }
bool ScannerObjectDead(uint32_t obj) { return Dead(obj); }

std::string ScannerPlayerId(uint32_t player) { return player ? game::ReadAsciiString(U32(player + kPlayerId)) : std::string(); }

uint32_t ScannerTeamOfSide(const char* side) {
    uint32_t team = 0;
    ScannerForEachObject([&](uint32_t obj) {
        if (!team && ScannerPlayerId(OwnerOf(obj)) == side) team = U32(obj + kObjTeam);
    });
    return team;
}

std::vector<ScanTarget> ScannerFires(uint32_t from) {
    std::vector<ScanTarget> out;
    float fx = 0, fy = 0, fz = 0;
    bool here = ScannerPosition(from, fx, fy, fz);
    if (!here) CameraPosition(fx, fy);
    Scan s = RunScan();
    auto add = [&](const Entry& e) {
        ScanTarget t;
        t.addr = e.addr;
        t.x = e.x, t.y = e.y, t.z = e.z;
        t.name = e.name;
        t.metres = std::hypot(e.x - fx, e.y - fy) / kUnitsPerMetre;
        t.direction = Direction(e.x - fx, e.y - fy);
        out.push_back(t);
    };
    // Story fires are invisible proxy objects (CINE_ParticleSysProxy 1-3, ParticleSysProxy 1-3) that
    // the extinguisher's DamageNugget kills: weapon.ini PorterFireExtinguisher, radius 100
    // (gamedata.ini PORTER_FIRE_EXTINGUISHER_DECREASEBURNRATE_RADIUS), also for Maggot's cart, whose
    // module names that weapon. A guide's "потушить" place stands for a field of them: it is aimed
    // where most of its live fires fall within 90 (a margin under 100), at their own height (a place
    // has z 0, under the ground). Grey Company's field 3 needs two shots (11 fires over 229 units).
    struct Fire { float x, y, z; bool used; };
    std::vector<Fire> fires;
    ScannerForEachObject([&](uint32_t p) {
        if (UpperA(ScannerTemplateName(p)).find("PARTICLESYSPROXY") == std::string::npos) return;
        Fire f{0, 0, 0, false};
        if (ScannerPosition(p, f.x, f.y, f.z)) fires.push_back(f);
    });
    constexpr float kFieldReach = 170.f, kShotRadius = 90.f;
    int fieldsLeft = 0, fieldsDone = 0;
    for (const Entry& e : s.entries) {
        if (e.category != kTargets) continue;
        bool field = e.name.rfind(L"потушить", 0) == 0;
        if (!field && e.name.rfind(L"огонь", 0) != 0) continue;
        if (!field || e.addr || fires.empty()) {
            add(e);
            continue;
        }
        std::vector<size_t> inField;
        for (size_t i = 0; i < fires.size(); ++i)
            if (std::hypot(fires[i].x - e.x, fires[i].y - e.y) <= kFieldReach) inField.push_back(i);
        if (inField.empty()) { ++fieldsDone; continue; }  // its fires are out
        ++fieldsLeft;
        float bx = 0, by = 0;
        std::vector<size_t> best;
        auto tryAt = [&](float cx, float cy) {
            std::vector<size_t> k;
            for (size_t i : inField)
                if (std::hypot(fires[i].x - cx, fires[i].y - cy) <= kShotRadius) k.push_back(i);
            if (k.size() > best.size()) best = k, bx = cx, by = cy;
        };
        for (size_t a = 0; a < inField.size(); ++a) {
            tryAt(fires[inField[a]].x, fires[inField[a]].y);
            for (size_t b = a + 1; b < inField.size(); ++b)
                tryAt((fires[inField[a]].x + fires[inField[b]].x) / 2, (fires[inField[a]].y + fires[inField[b]].y) / 2);
        }
        float bz = 0;
        for (size_t i : best) bz += fires[i].z;
        bz /= (float)best.size();
        Entry aimed = e;
        aimed.x = bx, aimed.y = by, aimed.z = bz;
        aimed.name = e.name + L", огней " + std::to_wstring(inField.size());
        if (best.size() < inField.size()) aimed.name += L", за одну струю " + std::to_wstring(best.size());
        add(aimed);
    }
    if (!fires.empty() || fieldsDone || fieldsLeft) {
        wchar_t b[140];
        swprintf_s(b, L"commands: fires: %zu proxies alive, fields burning %d, out %d", fires.size(), fieldsLeft, fieldsDone);
        LogLine(b);
    }
    // No proxy read: a place keeps its point, at the builder's height rather than under the ground.
    for (ScanTarget& t : out)
        if (!t.addr && t.z == 0 && here) t.z = fz;
    bool objective = !out.empty() || fieldsDone > 0;
    if (!objective)
        for (const Entry& e : s.entries)
            if ((e.category == kMine || e.category == kAllies) && e.kind == kBuildings) add(e);
    std::sort(out.begin(), out.end(), [](const ScanTarget& a, const ScanTarget& b) { return a.metres < b.metres; });
    // Only an objective's fires are known; otherwise it may burn right by the builder.
    if (here && !objective) {
        ScanTarget t;
        t.x = fx, t.y = fy, t.z = fz;
        t.name = L"рядом со строителем";
        t.direction = L"здесь";
        out.insert(out.begin(), t);
    }
    return out;
}

bool ScannerCurrentPlace(float& x, float& y, float& z, std::wstring& name) {
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    if (!e || !e->placed) return false;
    x = e->x, y = e->y, z = e->z, name = e->name;
    if (e->addr) ReadPosition(e->addr, x, y, z);
    return true;
}

bool ScannerClickAt(float x, float y, float z, bool right) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CameraLookAt(x, y, z, done);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    if (!ran) return false;
    Sleep(100);  // a few frames, so the game picks under the cursor with the new camera
    ClickWindowCentre(right);
    return true;
}

void ScannerClickKeys(bool gameFocused) {
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool left = Pressed(VK_RETURN), right = Pressed(VK_BACK);
    if (!MenuInBattle() || MenuOverlay()) return;
    if (!gameFocused || ctrl || (!left && !right)) return;
    // Backspace is the player's own order to the selected units: a walk under way ends, else its
    // stall check reads the new order as a stall and sends the unit on (7 "STALLED" legs in
    // Ithilien, log 2026-11-09 00:10-00:46, each 7-25 s after a Backspace right click).
    if (right && !g_route.empty()) {
        RouteStop(L"the player's right click (Backspace)");
        Speak(L"Маршрут отменён, ваш приказ", true);
    }
    if (!right && PlaceAtLegal()) return;  // the game said the centre takes no building
    POINT pt;
    CursorToWindowCentre(pt);  // a building waiting for placement follows the cursor
    Sleep(120);
    ClickWindowCentre(right);
    // The game keeps the building on the cursor when it takes no site: nothing else tells so
    // (log 2026-11-05 12:46:46, 12:48:13: two clicks at one spot failed, the third stood).
    if (!right && PendingPlace()) {
        Sleep(350);
        if (PendingPlace()) Speak(L"Не поставлено. Нажмите ещё раз или выберите другое место.", true);
    }
}

void CameraKeys(bool gameFocused) {
    bool closer = Pressed(VK_OEM_PLUS), farther = Pressed(VK_OEM_MINUS);
    if (!closer && !farther) return;
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!gameFocused || ctrl || MenuOverlay() || (!MenuInBattle() && !WotrActive())) return;
    auto h = std::make_shared<CameraHeight>();
    CameraToHeightLimit(closer, h);
    if (!h->ran) { Speak(L"Камера не отвечает", true); return; }
    float target = closer ? h->lowest : h->highest;
    if (std::fabs(h->after - target) > 0.5f) Speak(L"Камера сейчас занята", true);
    else if (std::fabs(h->before - target) <= 0.5f) Speak(closer ? L"Камера уже близко" : L"Камера уже далеко", true);
    else Speak(closer ? L"Камера близко" : L"Камера далеко", true);
}

// Ctrl+Shift+F7, twice within 5 s: the selected units stand by the current object of the list. The
// way out of a story the mission cannot leave (Bilbo shut in Mirkwood's arena, 2026-11-06). All of the
// selection goes, in a ring round the point: only the first went, and the hobbits stayed behind the
// walls of the Dead Marshes (player, 2026-11-08 01:31-01:32).
void RescueUnit() {
    static DWORD armed = 0;
    bool resorted = false;
    Scan s = Refresh(false, resorted);
    const Entry* e = CurrentEntry(s);
    std::vector<uint32_t> sel = Selection();
    if (sel.empty()) { Speak(L"Выделите героя", true); return; }
    if (!e || !e->addr) { Speak(L"Выберите в сканере объект: к нему перенесётся герой", true); return; }
    std::wstring who = sel.size() == 1 ? NameOf(sel[0]) : L"выделенных: " + std::to_wstring(sel.size());
    DWORD now = GetTickCount();
    if (!armed || now - armed > 5000) {
        armed = now;
        Speak(L"Перенести " + who + L" к: " + e->name + L". Нажмите ещё раз, чтобы подтвердить.", true);
        return;
    }
    armed = 0;
    float cx, cy, cz;
    ReadPosition(e->addr, cx, cy, cz);
    int moved = 0;
    for (size_t i = 0; i < sel.size() && i < 40; ++i) {
        // beside it, not inside it; each unit a place of its own
        double a = 6.2831853 * (double)i / (double)sel.size();
        float x = cx + 35.f * (float)std::cos(a), y = cy + 35.f * (float)std::sin(a), z = cz;
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        TeleportObject(sel[i], x, y, z, done);
        if (done) { WaitForSingleObject(done, 1000); CloseHandle(done); }
        float ax, ay, az;
        ReadPosition(sel[i], ax, ay, az);
        wchar_t b[160];
        swprintf_s(b, L"rescue: id %u to (%.0f, %.0f, %.0f), now at (%.0f, %.0f, %.0f)", U32(sel[i] + kObjId), x, y, z, ax, ay, az);
        LogLine(b);
        moved += std::hypot(ax - x, ay - y) < 50.f;
    }
    if (moved == (int)sel.size()) Speak(sel.size() == 1 ? L"Перенесён" : L"Перенесены все: " + std::to_wstring(moved), true);
    else if (moved) Speak(L"Перенесены " + std::to_wstring(moved) + L" из " + std::to_wstring(sel.size()), true);
    else Speak(L"Не получилось", true);
}

// Q is the game's SELECT_ALL ("Selects all military units", lotr.str GUI:SelectAllDescription;
// rotwk\lang\English.big commandmap.ini KEY_Q). Zero Hour's InGameUI::selectAllUnitsByType picks the
// units on the screen first and searches the whole map only when the screen holds none; its filter
// (kindOfUnitSelection) skips DOZER, HARVESTER, IGNORES_SELECT_ALL, contained, dead and not locally
// controlled objects (EA source, CommandXlat.cpp MSG_META_SELECT_ALL, read 2026-11-19). A blind
// player has no screen to aim: in Grey Company (log 2026-11-19 20:45-20:47) Q gave the seven heroes
// and left the Grey Company horde 3 m away out (HYPOTHESIS: a horde's own drawable is not met by the
// screen region test). After Q the mod adds every other unit of the player across the map with
// the game's own exclusions, keeping what the game picked (Bilbo, owned by PlyrCivilian).
DWORD g_selectAllAt = 0;
bool g_qDown = false;

void AddRestOfArmy() {
    std::vector<uint32_t> sel = Selection();
    Scan s = RunScan();
    std::vector<uint32_t> add;
    for (const Entry& e : s.entries) {
        if (!e.addr || e.category != kMine || e.kind == kBuildings || e.pickup) continue;
        if (std::find(sel.begin(), sel.end(), e.addr) != sel.end()) continue;
        const ObjectInfo* info = ObjectsDbFind(e.tmpl);
        if (!info || info->Has("STRUCTURE") || info->Has("DOZER") || info->Has("HARVESTER") ||
            info->Has("IGNORES_SELECT_ALL") || info->buildingSpawn)
            continue;
        if (g_containOffset >= 0 && U32(e.addr + g_containOffset)) continue;  // in a building, a ship, a horde
        add.push_back(e.addr);
    }
    std::wstring names;
    for (size_t i = 0; i < add.size() && i < 8; ++i) names += (i ? L", " : L"") + Widen(ScannerTemplateName(add[i]).c_str());
    LogLine(L"select all: game picked " + std::to_wstring(sel.size()) + L", mod adds " + std::to_wstring(add.size()) +
            (add.empty() ? L"" : L": " + names));
    if (add.empty()) return;
    std::vector<uint32_t> all = sel;
    all.insert(all.end(), add.begin(), add.end());
    SelectObjectsDirect(all);
}

void SelectAllTick(bool gameFocused) {
    bool down = gameFocused && MenuInBattle() && !WotrActive() && (GetAsyncKeyState('Q') & 0x8000) != 0;
    bool mods = (GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_SHIFT) & 0x8000) ||
                (GetAsyncKeyState(VK_MENU) & 0x8000);
    if (down && !g_qDown && !mods && GetTickCount() - g_ownQAt > 1000) g_selectAllAt = GetTickCount();
    g_qDown = down;
    // The game answers Q on its own thread: its selection is read after it.
    if (!g_selectAllAt || GetTickCount() - g_selectAllAt < 250) return;
    g_selectAllAt = 0;
    if (MenuInBattle()) AddRestOfArmy();
}

uint32_t oldRefForSub() { return g_refId; }

// End (Shift+End back): the next subcategory of the kind in view, "постройки": добыча, войска,
// оборона, прочие; "войска": пехота, копейщики, лучники, конница, осадные, чудовища.
void PageSub(int step, uint32_t oldRef) {
    if (!HasKinds(g_category) || SubCount(g_kind[g_category]) < 2) {
        // "цели" has lists, not kinds: the old words sent the player to "постройки или войска" there three
        // times (log 2026-11-27 18:23:46-18:26:37).
        Speak(std::wstring(PlaceName()) + (g_category == kTargets ? L": подразделов нет. Shift+PageDown: другие списки целей"
                                                                  : L": подразделов нет. Shift+PageDown: постройки или войска"),
              true);
        return;
    }
    int kind = g_kind[g_category], n = SubCount(kind);
    bool resorted = false;
    Scan s;
    // Empty subcategories are passed over; "все" always stops.
    for (int tries = 0; tries < n; ++tries) {
        g_sub[g_category][kind] = (CurrentSub() + step + n) % n;
        s = Refresh(true, resorted);
        if (!CurrentOrder().empty() || CurrentSub() == 0) break;
    }
    g_index = 0;
    std::wstring prefix = ReferencePrefix(oldRef);
    prefix += PlaceName() + L", " + std::to_wstring(CurrentOrder().size()) + L". ";
    if (CurrentOrder().empty()) {
        Speak(prefix + L"ничего нет", true);
        return;
    }
    SpeakCurrent(s, prefix);
}

namespace {
// ---- The mission assistant (помощник миссии), 2026-11-29 ----
// F1 in battle (player's choice; the game's F1 only jumps to a saved camera view) turns it on and
// off. Like the War of the Ring assistant it asks questions with answers and carries them out with
// the scanner's own actions: one question per open objective's step ("сейчас": the place the game
// waits for now, from the tracer and the guides), enemies close to the selected units, capture
// flags and pick-ups close by. PageDown / PageUp questions or answers, End answer / choose, Home
// repeat, Shift+Home what the game waits for (or the step's details). The scanner keys rest while
// it is on.

enum MQKind { kMQStep, kMQEnemies, kMQFlag, kMQPickup, kMQSelect, kMQWounded, kMQBase, kMQPower };
enum MOKind { kMOWalk, kMOWalkFight, kMOOrder, kMOOrderFight, kMOCamera, kMOExplain, kMOSmart, kMOAttack, kMOCapture, kMOMove, kMOSelectAll,
              kMOCast, kMORetreat, kMOSelectOne, kMOBoard, kMOSail, kMOSkip };
struct MOption {
    MOKind kind = kMOSkip;
    std::wstring words;
    int arg = 0;  // kMOCast: which of the question's powers; kMOBoard, kMOSail: the boat
    uint32_t hero = 0;  // kMOBoard: the hero who boards
};
struct MQuestion {
    MQKind kind = kMQStep;
    std::wstring text;
    uint32_t id = 0, addr = 0;
    std::string objective;
    float x = 0, y = 0, z = 0;
    bool placed = false;
    bool boat = false;      // a step made by boat (its words say "лодк"): boarding comes first
    uint32_t flag = 0;      // a step whose place is a capture flag (within 30 m): its flag
    float fx = 0, fy = 0, fz = 0;
    // A wounded hero (goal 5, 2026-11-30): a safe spot by the player's own units, and a ready heal.
    bool safe = false;
    float sx = 0, sy = 0;
    uint32_t caster = 0;                                     // kMQWounded: the hero whose heal is ready
    std::vector<std::pair<std::string, std::wstring>> powers;  // ready abilities: button, label
};

// Ready special powers per hero, kept 2 s: each timer read writes a log line and MissionAdvise runs on
// every key of the assistant. Cleared when one is cast.
std::map<uint32_t, std::pair<DWORD, std::vector<CommandsReadyPower>>> g_powerCache;
const std::vector<CommandsReadyPower>& ReadyPowersOf(uint32_t hero) {
    auto it = g_powerCache.find(hero);
    if (it == g_powerCache.end() || GetTickCount() - it->second.first > 2000) {
        if (g_powerCache.size() > 64) g_powerCache.clear();
        it = g_powerCache.insert_or_assign(hero, std::make_pair(GetTickCount(), CommandsReadyPowers(hero))).first;
    }
    return it->second.second;
}
std::map<uint32_t, int> g_buildingHealth;  // own buildings' health at the last advice (a drop: under attack)

bool g_mission = false, g_mInOptions = false;
std::vector<MQuestion> g_mq;
std::vector<MOption> g_mo;
int g_mqPos = 0, g_moPos = 0;

std::wstring WhereWords(float x, float y) {
    return ScannerMetres(std::hypot(x - g_refX, y - g_refY)) + L", " + ScannerDirection(x - g_refX, y - g_refY);
}

void MissionAdvise() {
    g_mq.clear();
    Scan s = RunScan(true);
    UpdateReference(s);
    std::vector<uint32_t> sel = Selection();
    bool selected = !sel.empty();
    if (!selected) {
        MQuestion q;
        q.kind = kMQSelect;
        q.text = L"Ничего не выделено. Выделить всё войско?";
        g_mq.push_back(q);
    }
    // The enemies seen now, by position (wounded heroes, buildings under attack, abilities).
    std::vector<std::pair<float, float>> foes;
    for (uint32_t o : ScannerVisibleEnemies()) {
        float x = 0, y = 0, z = 0;
        ReadPosition(o, x, y, z);
        if (x != 0 || y != 0) foes.push_back({x, y});
    }
    auto foesNear = [&foes](float x, float y, float r) {
        int n = 0;
        for (const auto& f : foes) n += std::hypot(f.first - x, f.second - y) <= r;
        return n;
    };
    // Own heroes below 40 % (goal 5, 2026-11-30): pull back to the own units with no enemy by them, or a
    // ready heal of a hero within 80 m (command mode's quick cast gives it the nearest fitting ally).
    // Asked below 60 %: in Pelargir's siege every hero's death loses the mission ("Lose Condition (OVERRIDE
    // ME)": Aragorn, Gimli, Legolas, Halbarad, Haldir, Elladan, Elrohir, Angbor), and Elrohir went from 48 %
    // to dead within a minute of the city fight with no question (live 2026-12-03 15:17-15:18).
    for (const Entry& e : s.entries) {
        if (!e.addr || e.kind != kHeroes || e.category != kMine) continue;
        int p = HealthPercent(e.addr);
        if (p <= 0 || p >= 60) continue;
        MQuestion q;
        q.kind = kMQWounded;
        q.addr = e.addr;
        q.x = e.x, q.y = e.y, q.z = e.z;
        q.placed = true;
        float best = 0;
        for (const Entry& f : s.entries) {
            if (!f.addr || f.addr == e.addr || f.category != kMine || f.kind == kBuildings) continue;
            float d = std::hypot(f.x - e.x, f.y - e.y);
            if (d < 150.f || foesNear(f.x, f.y, 250.f)) continue;
            if (!q.safe || d < best) q.safe = true, best = d, q.sx = f.x, q.sy = f.y;
        }
        // No own unit stands clear of enemies (a whole city at war: Angbor at 11 % had only "Выделить только
        // его" and "Камера", live 2026-12-03 15:17): the own unit 15 m or more away with the fewest enemies
        // around it, if fewer than around the hero.
        if (!q.safe) {
            int here = foesNear(e.x, e.y, 250.f), fewest = here;
            for (const Entry& f : s.entries) {
                if (!f.addr || f.addr == e.addr || f.category != kMine || f.kind == kBuildings) continue;
                float d = std::hypot(f.x - e.x, f.y - e.y);
                if (d < 150.f || d > 2000.f) continue;
                int n = foesNear(f.x, f.y, 250.f);
                if (n < fewest || (q.safe && n == fewest && d < best)) q.safe = true, fewest = n, best = d, q.sx = f.x, q.sy = f.y;
            }
        }
        for (const Entry& h : s.entries) {
            if (q.caster || !h.addr || h.kind != kHeroes || h.category != kMine || std::hypot(h.x - e.x, h.y - e.y) > 800.f) continue;
            for (const CommandsReadyPower& pw : ReadyPowersOf(h.addr))
                if (pw.heals) { q.caster = h.addr, q.powers.push_back({pw.button, pw.label + L" (" + h.name + L")"}); break; }
        }
        q.text = e.name + L": здоровье " + std::to_wstring(p) + L"%" + (foesNear(e.x, e.y, 300.f) ? L", враги рядом" : L"") +
                 (q.caster ? L", готово лечение" : L"") + L". Что делать?";
        g_mq.push_back(q);
    }
    // Own buildings under attack: enemies within 30 m and the health lower than at the last advice or
    // below 95 %. Two questions at most.
    {
        int asked = 0;
        std::map<uint32_t, int> now;
        for (const Entry& e : s.entries) {
            if (!e.addr || e.kind != kBuildings || e.category != kMine) continue;
            int p = HealthPercent(e.addr);
            if (p <= 0) continue;
            now[e.id] = p;
            auto was = g_buildingHealth.find(e.id);
            bool dropped = was != g_buildingHealth.end() && p < was->second;
            int n = foesNear(e.x, e.y, 300.f);
            if (!n || (p >= 95 && !dropped) || asked >= 2) continue;
            MQuestion q;
            q.kind = kMQBase;
            q.addr = e.addr;
            q.x = e.x, q.y = e.y, q.z = e.z;
            q.placed = true;
            q.text = L"Постройка под ударом: " + e.name + L", здоровье " + std::to_wstring(p) + L"%, врагов рядом " + std::to_wstring(n) +
                     L", " + WhereWords(e.x, e.y) + L". Что делать?";
            g_mq.push_back(q);
            ++asked;
        }
        g_buildingHealth.swap(now);
    }
    // The steps of the open objectives, in the "сейчас" order (main ones first).
    std::vector<const Entry*> steps;
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group == "#C") steps.push_back(&e);
    // The open objectives' steps before the game's bare markers: after the Pelargir landing the marker of the
    // firepot cache ("путь пока закрыт") came before the bridge lever of the open objective (live run
    // 2026-12-03 11:33).
    std::stable_sort(steps.begin(), steps.end(), [](const Entry* a, const Entry* b) {
        if (a->objective.empty() != b->objective.empty()) return !a->objective.empty();
        return a->order < b->order;
    });
    for (const Entry* e : steps) {
        // The game's own marker (no objective) on the place of an objective's step gives way to the step: it
        // came first and the step was dropped as the same place, so Pelargir's boat landing became "Метка игры"
        // with no boarding answer and the walk ended at the shut bridge (live run 2026-12-03 11:20, Saved Game 27).
        if (e->objective.empty() && e->placed) {
            bool stepThere = false;
            for (const Entry* f : steps)
                if (f != e && !f->objective.empty() && f->placed && std::hypot(f->x - e->x, f->y - e->y) < 100.f) stepThere = true;
            if (stepThere) continue;
        }
        // Two open objectives with one step (Pelargir's "Destroy the Haradrim forces" and "Reclaim all guard
        // towers" both start at tower 2, tools\audit_assist.py 2026-11-30): one question, the first.
        bool twice = false;
        for (const MQuestion& p : g_mq)
            if (p.kind == kMQStep && e->placed && p.placed && std::hypot(p.x - e->x, p.y - e->y) < 10.f) twice = true;
        if (twice) continue;
        MQuestion q;
        q.kind = kMQStep;
        q.id = e->id;
        q.addr = e->addr;
        q.objective = e->objective;
        q.x = e->x, q.y = e->y, q.z = e->z;
        q.placed = e->placed;
        q.boat = e->placed && e->name.find(L"лодк") != std::wstring::npos;
        q.text = e->name + (e->placed ? L", " + WhereWords(e->x, e->y) : std::wstring(L", места на карте нет"));
        if (e->placed)
            for (const Entry& f : s.entries)
                if (f.flag && !(s.local && f.owner == s.local) && std::hypot(f.x - e->x, f.y - e->y) < 300.f) {
                    q.flag = f.addr, q.fx = f.x, q.fy = f.y, q.fz = f.z;
                    q.text += L". Там " + f.name;
                    break;
                }
        q.text += L". Что делать?";
        g_mq.push_back(q);
    }
    // Enemies close to the selected units (the reference point): within 50 m.
    if (selected) {
        int n = 0;
        float best = 0, bx = 0, by = 0;
        std::wstring name;
        for (uint32_t o : ScannerVisibleEnemies()) {
            float x = 0, y = 0, z = 0;
            ReadPosition(o, x, y, z);
            float d = std::hypot(x - g_refX, y - g_refY);
            if (d > 500.f || (x == 0 && y == 0)) continue;
            ++n;
            if (!name.size() || d < best) best = d, bx = x, by = y, name = NameOf(o);
        }
        if (n) {
            MQuestion q;
            q.kind = kMQEnemies;
            q.x = bx, q.y = by;
            q.text = L"Враги рядом: " + std::to_wstring(n) + L". Ближайший: " + name + L", " + WhereWords(bx, by) + L". Что делать?";
            g_mq.push_back(q);
        }
    }
    // Ready abilities of the selected own heroes with enemies within 50 m (goal 5): one question a hero,
    // its ready abilities that are not heals or buffs as the answers. Three heroes at most.
    {
        int asked = 0;
        for (const Entry& e : s.entries) {
            if (asked >= 3) break;
            if (!e.addr || e.kind != kHeroes || e.category != kMine) continue;
            if (std::find(sel.begin(), sel.end(), e.addr) == sel.end() || !foesNear(e.x, e.y, 500.f)) continue;
            MQuestion q;
            q.kind = kMQPower;
            q.addr = e.addr;
            q.x = e.x, q.y = e.y, q.z = e.z;
            std::wstring names;
            for (const CommandsReadyPower& pw : ReadyPowersOf(e.addr)) {
                if (pw.helps || q.powers.size() >= 4) continue;
                q.powers.push_back({pw.button, pw.label});
                names += (names.empty() ? L"" : L", ") + pw.label;
            }
            if (q.powers.empty()) continue;
            q.text = L"У героя " + e.name + L" готово: " + names + L". Враги рядом. Применить?";
            g_mq.push_back(q);
            ++asked;
        }
    }
    // Capture flags and pick-ups close by (100 and 80 m).
    for (const Entry& e : s.entries) {
        bool mine = s.local && e.owner == s.local;
        if (e.flag && !mine && Dist(e) < 1000.f) {
            MQuestion q;
            q.kind = kMQFlag;
            q.id = e.id, q.addr = e.addr, q.x = e.x, q.y = e.y, q.z = e.z;
            q.text = L"Рядом " + e.name + L", " + WhereWords(e.x, e.y) + L". Захватить?";
            g_mq.push_back(q);
        }
    }
    // Pick-ups on the whole map (treasure chests, athelas, shards): the count and the nearest one
    // (player 2026-11-29: so that no chest is missed). Hidden ones (under the shroud) are left out.
    {
        const Entry* best = nullptr;
        int n = 0;
        for (const Entry& e : s.entries)
            if (e.pickup && !e.hidden && e.placed) {
                ++n;
                if (!best || Dist(e) < Dist(*best)) best = &e;
            }
        if (best) {
            MQuestion q;
            q.kind = kMQPickup;
            q.id = best->id, q.addr = best->addr, q.x = best->x, q.y = best->y, q.z = best->z, q.placed = true;
            std::wstring item = best->name;
            if (item.rfind(L"предмет: ", 0) == 0) item = item.substr(9);  // the scanner's own prefix
            q.text = (n > 1 ? L"Предметов на карте: " + std::to_wstring(n) + L". Ближайший: " : std::wstring(L"Предмет на карте: ")) + item +
                     L", " + WhereWords(best->x, best->y) + L". Подобрать?";
            g_mq.push_back(q);
        }
    }
    if (g_mqPos >= (int)g_mq.size()) g_mqPos = 0;
    LogLine(L"mission: " + std::to_wstring(g_mq.size()) + L" questions");
}

// The scanner onto a "сейчас" step, so that its own walk and order work on it.
// The step a question named. Its id changes while the objective stays: a guide place becomes the tracer's
// point (or back) as the game's path checks come in, and the answer said "Шаг уже сменился" for the very
// step just heard (Pelargir, log 2026-12-02 01:20:41 and 01:28:41). So the same objective's step, else a
// "сейчас" entry within 30 m of the question's point, counts too.
bool FocusStep(uint32_t id, const std::string& objective = std::string(), float x = 0, float y = 0, bool placed = false) {
    bool resorted = false;
    // "цели" first: Refresh builds the "сейчас" steps only for that category. With "мои" open (the player
    // browsed his army before F1) the scan had no step and every walk answer said "Шаг уже сменился"
    // (Pelargir, live 2026-12-03 14:47:06, and goal 3's alley step).
    g_category = kTargets;
    Scan s = Refresh(false, resorted);
    PickTargetGroup(TargetGroups(s), "#C");
    Reorder(s, true);
    std::vector<uint32_t>& order = CurrentOrder();
    for (size_t i = 0; i < order.size(); ++i)
        if (order[i] == id) { g_index = (int)i; return true; }
    int byObjective = -1, byPlace = -1;
    for (size_t i = 0; i < order.size(); ++i)
        for (const Entry& e : s.entries) {
            if (e.id != order[i] || e.group != "#C" || e.blocked) continue;
            if (byObjective < 0 && !objective.empty() && e.objective == objective && e.placed) byObjective = (int)i;
            if (byPlace < 0 && placed && e.placed && std::hypot(e.x - x, e.y - y) < 300.f) byPlace = (int)i;
        }
    int pick = byObjective >= 0 ? byObjective : byPlace;
    if (pick < 0) return false;
    LogLine(L"mission: step id changed, taken by " + std::wstring(byObjective >= 0 ? L"its objective" : L"its place"));
    g_index = pick;
    return true;
}

// The answers to a question, into g_mo (MissionOpen speaks them; the dev server's "assist" lists them).
void MissionOptions(const MQuestion& q) {
    g_mo.clear();
    auto add = [](MOKind k, const std::wstring& w) { MOption o; o.kind = k; o.words = w; g_mo.push_back(o); };
    switch (q.kind) {
        case kMQSelect: add(kMOSelectAll, L"Выделить всё войско"); break;
        case kMQStep:
            if (q.flag) add(kMOCapture, L"Захватить флаг. Советую");
            // A boat step (the guide's words say "лодк", its "hide" object is the boat). Live run 2026-12-03
            // 11:22-11:24, Pelargir Objective04 from Saved Game 27: a hero inside the boat stands exactly at the
            // boat's position and leaves the selection; the boat sailed to the landing with a plain move order
            // and the map's script put Aragorn ashore by itself. So: the hero is not aboard -> board him (the
            // hero alone selected first: with the boat in the selection the old answer was not offered at all,
            // and the walk took Aragorn toward the shut bridge, 2026-12-02); aboard -> sail the boat there.
            if (q.boat) {
                Scan bs = RunScan();
                const Entry* boat = nullptr;
                for (const Entry& e : bs.entries)
                    if (e.hide && e.addr && (!boat || Dist(e) < Dist(*boat))) boat = &e;
                const Entry* aboard = nullptr;
                const Entry* hero = nullptr;
                std::vector<uint32_t> sel = Selection();
                for (const Entry& e : bs.entries) {
                    if (!boat || !e.addr || e.addr == boat->addr || e.category != kMine || e.kind != kHeroes) continue;
                    if (std::hypot(e.x - boat->x, e.y - boat->y) < 10.f) { aboard = &e; continue; }
                    // A selected hero first, then the one nearest the boat.
                    auto rank = [&](const Entry* h) {
                        bool s = std::find(sel.begin(), sel.end(), h->addr) != sel.end();
                        return (s ? 0.f : 1e9f) + std::hypot(h->x - boat->x, h->y - boat->y);
                    };
                    if (!hero || rank(&e) < rank(hero)) hero = &e;
                }
                if (boat && aboard) {
                    add(kMOSail, L"Плыть на лодке туда, " + aboard->name + L" на борту. Советую");
                    g_mo.back().arg = (int)boat->addr;
                } else if (boat && hero) {
                    add(kMOBoard, L"Посадить " + hero->name + L" в лодку, " + WhereWords(boat->x, boat->y) + L". Советую");
                    g_mo.back().arg = (int)boat->addr;
                    g_mo.back().hero = hero->addr;
                }
            }
            if (q.placed) {
                bool advised = q.flag || (!g_mo.empty() && g_mo.back().words.find(L"Советую") != std::wstring::npos);
                // A stealth objective (its guide has a detection radius, stealth.ini "danger"): a fight on the way
                // is a detection, and kills bring the Hasharin (Pelargir's stealth part, live 2026-12-03 14:47:
                // the advised answer was "с боем по пути"). There the quiet walk is advised; the route stops
                // before a patrol (StealthTick, "Стою, патруль рядом"). Also with the eternal stealth on: the guards
                // do not see Aragorn then, but a fight on the way still kills them, and 5 kills bring the Hasharin.
                auto g = g_guides.find(UpperA(q.objective));
                bool stealth = g != g_guides.end() && g->second.danger > 0;
                if (stealth && !advised) {
                    add(kMOWalk, L"По маршруту, не отвлекаясь на врагов. Советую: здесь нужно не попадаться на глаза");
                    add(kMOWalkFight, L"Вести туда по маршруту, с боем по пути");
                    add(kMOOrderFight, L"Прямо туда, с боем по пути");
                    add(kMOCamera, L"Только камера туда");
                    add(kMOExplain, L"Что ждёт игра");
                    break;
                }
                add(kMOWalkFight, advised ? std::wstring(L"Вести туда по маршруту, с боем по пути") : L"Вести туда по маршруту, с боем по пути. Советую");
                add(kMOOrderFight, L"Прямо туда, с боем по пути");
                add(kMOWalk, L"По маршруту, не отвлекаясь на врагов");
                add(kMOCamera, L"Только камера туда");
            } else {
                // No place on the map: a fight, a hold, a hero's level (tools\audit_assist.py "fight"). The act the
                // assistant can carry out is the fight with the enemies near the selected units.
                add(kMOSmart, L"Сражаться: умная атака по врагам рядом");
            }
            add(kMOExplain, L"Что ждёт игра");
            break;
        case kMQEnemies:
            add(kMOSmart, L"Умная атака: каждый бьёт того, кого бьёт лучше. Советую");
            add(kMOAttack, L"Атаковать ближайшего");
            add(kMOCamera, L"Камера к ним");
            break;
        case kMQFlag: add(kMOCapture, L"Захватить флаг. Советую"); add(kMOCamera, L"Только камера туда"); break;
        case kMQWounded:
            if (q.caster) add(kMOCast, L"Лечение: " + q.powers[0].second + L". Советую");
            if (q.safe) add(kMORetreat, L"Отвести к своим, " + WhereWords(q.sx, q.sy) + (q.caster ? L"" : L". Советую"));
            add(kMOSelectOne, L"Выделить только его");
            add(kMOCamera, L"Камера к нему");
            break;
        case kMQBase:
            add(kMOOrderFight, L"Послать выделенных туда, с боем по пути. Советую");
            add(kMOCamera, L"Камера туда");
            break;
        case kMQPower:
            for (size_t i = 0; i < q.powers.size(); ++i) {
                add(kMOCast, L"Применить " + q.powers[i].second + L" по ближайшей цели" + (i == 0 ? L". Советую" : L""));
                g_mo.back().arg = (int)i;
            }
            break;
        case kMQPickup:
            add(kMOMove, L"Подобрать: идти прямо, с боем по пути. Советую");
            add(kMOWalkFight, L"Подобрать: по маршруту, с боем по пути");
            add(kMOCamera, L"Только камера туда");
            break;
    }
    add(kMOSkip, L"Пропустить");
}

void MissionOpen() {
    g_mo.clear();
    g_moPos = 0;
    if (g_mq.empty()) return;
    MissionOptions(g_mq[g_mqPos]);
    g_mInOptions = true;
    Speak(L"Варианты: " + std::to_wstring(g_mo.size()) + L". " + g_mo[0].words + L", 1 из " + std::to_wstring(g_mo.size()) +
              L". PageDown: другие, End: выбрать, Home: назад.",
          true);
}

void MissionAnswer() {
    MOption o = g_mo[g_moPos];
    MQuestion q = g_mq[g_mqPos];
    g_mInOptions = false;
    LogLine(L"mission: answer " + o.words);
    switch (o.kind) {
        case kMOSelectAll:
            AddRestOfArmy();  // every unit of yours that is not a building, as Q then the mod's addition
            Sleep(400);
            break;
        case kMOWalk:
        case kMOWalkFight:
            if (q.kind == kMQPickup) {
                // A pick-up is no "сейчас" step: a straight fight-move there (the route needs the step).
                Speak(FightMove(q.x, q.y, q.z) ? std::wstring(L"Идут к предмету с боем") : L"Приказ не прошёл", true);
                return;
            }
            if (FocusStep(q.id, q.objective, q.x, q.y, q.placed)) {
                RouteStart();
                g_routeFight = o.kind == kMOWalkFight;  // the first leg went as a move: the next ones fight
                if (g_routeFight && !g_route.empty() && g_routeLeg < g_route.size()) {
                    const RoutePoint& p = g_route[g_routeLeg];
                    FightMove(p.x, p.y, 0);
                    LogLine(L"mission: route with a fight on the way");
                }
            } else Speak(L"Шаг уже сменился", true);
            return;  // the walk speaks for itself
        case kMOOrderFight:
            Speak(FightMove(q.x, q.y, q.z) ? std::wstring(L"Идут туда с боем по пути") : L"Приказ не прошёл", true);
            return;
        case kMOOrder:
            if (FocusStep(q.id, q.objective, q.x, q.y, q.placed)) CameraOrOrder(true);
            else Speak(L"Шаг уже сменился", true);
            return;
        case kMOCamera:
            ScannerCameraToFree(q.x, q.y);
            Speak(L"Камера там", true);
            return;
        case kMOBoard:
            if (o.hero) SelectObjectsDirect({o.hero});  // MSG_ENTER goes to the selection: the hero alone
            Speak(EnterObject((uint32_t)o.arg) ? std::wstring(L"Садится в лодку. Когда сядет, снова F1: помощник поведёт лодку.")
                                               : L"Приказ не прошёл",
                  true);
            return;
        case kMOSail: {
            SelectObjectsDirect({(uint32_t)o.arg});
            Sleep(200);
            bool sent = DirectMove(q.x, q.y, q.z);
            LogLine(L"mission: boat sails to the step");
            Speak(sent ? std::wstring(L"Лодка плывёт к месту. У берега высадите героя: режим команд, Evacuate, если игра не высадит его сама.")
                       : L"Приказ не прошёл",
                  true);
            return;
        }
        case kMOExplain: {
            std::wstring t = q.objective.empty() ? std::wstring() : ObjTraceExplain(q.objective);
            if (t.empty() && FocusStep(q.id)) { DescribeCurrent(); return; }
            Speak(t.empty() ? std::wstring(L"Подробностей нет") : t, true);
            return;
        }
        case kMOSmart: TacticsSmartAttack(); return;
        case kMOAttack: TacticsAttackNearest(); return;
        case kMOCapture: {
            uint32_t target = q.kind == kMQStep ? q.flag : q.addr;
            float tx = q.kind == kMQStep ? q.fx : q.x, ty = q.kind == kMQStep ? q.fy : q.y, tz = q.kind == kMQStep ? q.fz : q.z;
            uint32_t button = CommandsButtonPointer("Command_CaptureBuilding");
            int r = button && target ? IssuePowerAtObject(button, target, tx, ty, tz) : 0;
            Speak(r >= 0x410 && r <= 0x412 ? std::wstring(L"Захват идёт") : L"У выделенных нет команды захвата", true);
            break;
        }
        case kMOMove:
            // Pick-ups are taken by walking over them: a fight-move gets there and stops on the spot.
            Speak(FightMove(q.x, q.y, q.z) ? std::wstring(L"Идут подобрать, с боем по пути") : L"Приказ не прошёл", true);
            break;
        case kMOCast: {
            g_powerCache.clear();
            uint32_t hero = q.kind == kMQWounded ? q.caster : q.addr;
            if (o.arg < 0 || o.arg >= (int)q.powers.size() || !CommandsCastReady(hero, q.powers[o.arg].first))
                Speak(L"Умение не применено: героя не удалось выделить или у него нет этой кнопки", true);
            break;  // command mode's quick cast speaks the target
        }
        case kMORetreat:
            // The hero's own move, no selection change (the cart and the route walks use it the same way).
            MoveObjectTo(q.addr, q.sx, q.sy, 0);
            Speak(L"Отходит к своим", true);
            break;
        case kMOSelectOne:
            SelectObjectsDirect({q.addr});
            Speak(L"Выделен " + NameOf(q.addr), true);
            break;
        case kMOSkip: Speak(L"Пропущено", true); break;
    }
    // The next question after the answered one.
    MissionAdvise();
    if (!g_mq.empty()) {
        g_mqPos = (std::min)(g_mqPos + (o.kind == kMOSkip ? 1 : 0), (int)g_mq.size() - 1);
        Speak(L"Дальше: " + g_mq[g_mqPos].text + L" " + std::to_wstring(g_mqPos + 1) + L" из " + std::to_wstring(g_mq.size()), false);
    }
}

void MissionSay(bool interrupt) {
    if (g_mq.empty()) { Speak(L"Советов нет: открытых заданий с местом и врагов рядом нет", interrupt); return; }
    Speak(g_mq[g_mqPos].text + L" " + std::to_wstring(g_mqPos + 1) + L" из " + std::to_wstring(g_mq.size()), interrupt);
}

bool g_mKeyDown[256] = {};
bool MPressed(int vk) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool edge = down && !g_mKeyDown[vk];
    g_mKeyDown[vk] = down;
    return edge;
}

// The assistant's keys; true when they were its own (the scanner keys then rest).
bool MissionKeys(bool gameFocused) {
    bool f1 = MPressed(VK_F1);
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!gameFocused || !MenuInBattle() || MenuOverlay() || CommandsActive()) {
        if (g_mission && !MenuInBattle()) { g_mission = false; LogLine(L"mission: off (battle over)"); }
        return false;
    }
    if (f1 && !ctrl && !shift && !g_mission && !GameAdvancing()) {
        Speak(L"Игра ещё загружается или стоит на паузе. Помощник ответит, когда она пойдёт.", true);
        return true;
    }
    if (f1 && !ctrl && !shift) {
        g_mission = !g_mission;
        g_mInOptions = false;
        LogLine(g_mission ? L"mission: on" : L"mission: off");
        if (!g_mission) { Speak(L"Помощник миссии выключен", true); return true; }
        g_mqPos = 0;
        MissionAdvise();
        Speak(L"Помощник миссии. Советов " + std::to_wstring(g_mq.size()) + L". PageDown: следующий, End: ответить, Shift+Home: что ждёт игра, F1: выключить.", true);
        MissionSay(false);
        return true;
    }
    if (!g_mission) return false;
    bool next = MPressed(VK_NEXT), prev = MPressed(VK_PRIOR), home = MPressed(VK_HOME), end = MPressed(VK_END);
    if (ctrl) return false;  // Ctrl+ keys stay the scanner's (Ctrl+End orders)
    if (!next && !prev && !home && !end) return true;
    int step = next ? 1 : -1;
    if (g_mInOptions) {
        int n = (int)g_mo.size();
        if (next || prev) { g_moPos = (g_moPos + step + n) % n; Speak(g_mo[g_moPos].words + L", " + std::to_wstring(g_moPos + 1) + L" из " + std::to_wstring(n), true); }
        else if (home && !shift) { g_mInOptions = false; Speak(L"Назад к советам", true); MissionSay(false); }
        else if (end) MissionAnswer();
        return true;
    }
    MissionAdvise();
    int n = (int)g_mq.size();
    if (!n) { MissionSay(true); return true; }
    if (next || prev) { g_mqPos = (g_mqPos + step + n) % n; MissionSay(true); }
    else if (home && shift) {
        const MQuestion& q = g_mq[g_mqPos];
        std::wstring t = q.objective.empty() ? std::wstring() : ObjTraceExplain(q.objective);
        Speak(t.empty() ? std::wstring(L"Пояснений нет") : t, true);
    } else if (home) MissionSay(true);
    else if (end) MissionOpen();
    return true;
}

// The dev server's "assist" (goal 1 of ЦЕЛИ.txt, 2026-12-03): what the assistant would ask now, as text,
// with no key pressed and nothing spoken: every question with its answers, every "сейчас" step (shut,
// placed, where its words come from) and the game's own path check from the first selected unit to each
// placed step (PathExists: 1 a path, 0 none). The player's place in the questions is kept.
std::wstring MissionReport() {
    auto mq = g_mq;
    auto mo = g_mo;
    int qp = g_mqPos, op = g_moPos;
    bool inOpt = g_mInOptions;
    MissionAdvise();
    std::vector<uint32_t> sel = Selection();
    std::wstring out;
    wchar_t b[200];
    swprintf_s(b, L"selected %u, reference (%.0f, %.0f), running %d\n", (unsigned)sel.size(), g_refX, g_refY, (int)GameAdvancing());
    out += b;
    for (size_t i = 0; i < g_mq.size(); ++i) {
        const MQuestion& q = g_mq[i];
        swprintf_s(b, L"Q%u kind %d (%.0f, %.0f)%s%s%s", (unsigned)(i + 1), (int)q.kind, q.x, q.y, q.placed ? L"" : L" no place",
                   q.boat ? L" boat" : L"", q.flag ? L" flag" : L"");
        out += b;
        if (!q.objective.empty()) out += L" [" + Widen(q.objective.c_str()) + L"]";
        if (q.kind == kMQStep && q.placed && !sel.empty()) {
            out += L" path " + std::to_wstring(PathExists(sel[0], q.x, q.y, q.z));
            // "near": the check the assistant itself uses (PathNear: the nearest free cell around the place).
            // The exact point can lie on an obstacle cell (Grey Company "Annuminas, Tower, Inner" 1490, 683:
            // path 0, near 1, live 2026-12-03 13:39), so only "near 0" means no walk gets there.
            float ux, uy, uz;
            ReadPosition(sel[0], ux, uy, uz);
            out += L" near " + std::to_wstring(PathNear(sel[0], q.x, q.y, uz));
        }
        out += L"\n  " + q.text + L"\n";
        MissionOptions(q);
        for (size_t k = 0; k < g_mo.size(); ++k) out += L"  A" + std::to_wstring(k + 1) + L": " + g_mo[k].words + L"\n";
    }
    Scan s = RunScan(true);
    for (const Entry& e : s.entries)
        if (e.category == kTargets && e.group == "#C") {
            swprintf_s(b, L"step (%.0f, %.0f) %S%s%s%s [", e.x, e.y, e.nameSource, e.placed ? L"" : L" no place", e.blocked ? L" shut" : L"",
                       e.live ? L" live" : L"");
            out += b + Widen(e.objective.c_str()) + L"] " + e.name + L"\n";
        }
    g_mq = mq, g_mo = mo, g_mqPos = qp, g_moPos = op, g_mInOptions = inOpt;
    return out.empty() ? std::wstring(L"no questions\n") : out;
}

// The dev server's "answer q a": the assistant's answer a (1-based) to question q, as End, End would
// choose it; what it speaks is in "said".
std::wstring MissionAnswerDev(int qi, int ai) {
    MissionAdvise();
    if (qi < 1 || qi > (int)g_mq.size()) return L"no question " + std::to_wstring(qi) + L" of " + std::to_wstring(g_mq.size()) + L"\n";
    g_mqPos = qi - 1;
    MissionOptions(g_mq[g_mqPos]);
    if (ai < 1 || ai > (int)g_mo.size()) return L"no answer " + std::to_wstring(ai) + L" of " + std::to_wstring(g_mo.size()) + L"\n";
    g_moPos = ai - 1;
    std::wstring words = g_mo[g_moPos].words;
    MissionAnswer();
    return L"answered: " + words + L"\n";
}

}  // namespace

void ScannerKeys(bool gameFocused) {
    SelectAllTick(gameFocused);
    if (MissionKeys(gameFocused)) return;
    static const int keys[] = {VK_NEXT, VK_PRIOR, VK_HOME, VK_END, VK_OEM_PERIOD, VK_F7, VK_OEM_4, VK_OEM_6};
    if (!gameFocused || !MenuInBattle() || CommandsActive()) {
        for (int vk : keys) g_keyDown[vk] = false;
        return;
    }
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (Pressed(VK_F7) && ctrl && shift) { RescueUnit(); return; }
    if (Pressed(VK_OEM_PERIOD)) { SelectCurrent(); return; }
    // Х (VK_OEM_4): money, command points, running countdowns. Ъ (VK_OEM_6): what is selected.
    // Ctrl+Ъ stays the dialogue reading switch (hints.cpp). Both were the message history's, which the
    // player never used (2026-11-27).
    bool moneyKey = Pressed(VK_OEM_4), selKey = Pressed(VK_OEM_6);
    if (moneyKey && !ctrl) { Status(true); return; }
    if (selKey && !ctrl) { Status(false); return; }
    bool next = Pressed(VK_NEXT), prev = Pressed(VK_PRIOR), home = Pressed(VK_HOME), end = Pressed(VK_END);
    bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (end && alt && !ctrl && !shift) { AttackMoveCurrent(); return; }
    if (end && ctrl && shift) { RouteStart(); return; }
    if (home && ctrl && shift) { ThreatReport(); return; }
    if ((home || end) && ctrl) { CameraOrOrder(end); return; }
    if (home && shift) { DescribeCurrent(); return; }
    if (end) {
        // While a building waits for placement, End says what it is for.
        if (uint32_t t = PendingPlace(); t && shift && TemplateOf(t).info && TemplateOf(t).info->resourceRadius > 0) {
            BestResourceSite(TemplateOf(t));
        } else if (t && !shift) {
            std::wstring w = L"Постройка: " + BuildingWords(TemplateOf(t), true) + LegalHereWords(t) + ResourceHereWords(TemplateOf(t));
            Speak(w, true);
            LogLine(L"placement: describe -> " + w);
        } else if (!t) {
            PageSub(shift ? -1 : 1, oldRefForSub());
        }
        return;
    }
    if (!next && !prev && !home) return;
    uint32_t oldRef = g_refId;
    bool resorted = false;
    if ((ctrl || shift) && (next || prev)) {
        int step = next ? 1 : -1;
        if (ctrl) {
            // "события" left the list: nothing in it was of use (the player, 2026-11-27).
            do g_category = (g_category + step + kCategories) % kCategories;
            while (g_category == kEvents || g_category == kObjectives);
        } else if (g_category == kTargets) {
            Scan s0 = RunScan(true);
            std::vector<std::string> groups = TargetGroups(s0);
            int at = (int)(std::find(groups.begin(), groups.end(), g_targetKey) - groups.begin());
            int n = (int)groups.size();
            PickTargetGroup(groups, groups[((at == n ? 0 : at) + step + n) % n]);
        } else if (HasKinds(g_category)) {
            g_kind[g_category] = (g_kind[g_category] + step + kKinds) % kKinds;
        } else {
            Speak(std::wstring(kCategoryNames[g_category]) + L": без подкатегорий", true);
            return;
        }
        Scan s = Refresh(true, resorted);
        g_index = 0;
        std::wstring prefix = ReferencePrefix(oldRef);
        if (!CurrentOrder().empty()) prefix += PlaceName() + L", " + std::to_wstring(CurrentOrder().size()) + L". ";
        SpeakCurrent(s, prefix);
        return;
    }
    Scan s = Refresh(false, resorted);
    int n = (int)CurrentOrder().size();
    if (n > 0) {
        if (next) g_index = (g_index + 1) % n;
        else if (prev) g_index = g_index <= 0 ? n - 1 : g_index - 1;
        else if (g_index < 0) g_index = 0;
    }
    SpeakCurrent(s, ReferencePrefix(oldRef));
}

void ScannerDump(FILE* f) {
    Scan s = RunScan(true);
    // The dump measures from the current reference without changing the scanner's own.
    uint32_t savedId = g_refId, savedAddr = g_refAddr;
    float rx = g_refX, ry = g_refY;
    bool saved = g_haveRef;
    std::wstring savedName = g_refName;
    UpdateReference(s);
    fprintf(f, "\n\nSCANNER: walked %d, kept %zu, not in ini %d, not selectable %d, soldiers %d (field obj+0x%X), "
               "civilians %d, no owner %d, ids unique %d, dead %d, beyond border (%.0f x %.0f) %d, %.2f ms\n",
            s.walked, s.entries.size(), s.notInIni, s.notSelectable, s.soldiers, g_containOffset, s.civilians,
            s.badOwner, (int)s.idsUnique, s.dead, s.maxX, s.maxY, s.outside, s.ms);
    uint32_t local = s.local;
    fprintf(f, "local player %08X faction %s money %u (vt %08X)\n", local,
            local ? game::ReadAsciiString(U32(local + kPlayerFaction)).c_str() : "", local ? U32(local + kPlayerMoney) : 0,
            local ? U32(local + kPlayerMoneyVt) : 0);
    std::vector<uint32_t> sel = Selection();
    uint32_t ui = U32(kTheInGameUI);
    fprintf(f, "selection: %zu objects, ui+568 = %u:", sel.size(), Ptr(ui) ? U32(ui + kUiSelectedCount) : 0);
    for (uint32_t o : sel) fprintf(f, " %s#%u", Utf8(NameOf(o)).c_str(), U32(o + kObjId));
    uint32_t pending = PendingPlace();
    fprintf(f, "\npending placement (ui+53C): %s", pending ? TemplateOf(pending).name.c_str() : "none");
    float cx, cy;
    CameraPosition(cx, cy);
    fprintf(f, "\ncamera look-at point (view+0C/+10): (%.0f, %.0f)", cx, cy);
    fprintf(f, "\nreference id %u at (%.0f, %.0f)\n", g_refId, g_refX, g_refY);
    uint32_t tracker = U32(kTheObjectiveTracker);
    uint32_t list = Ptr(tracker) ? U32(tracker + 0x10) : 0;
    fprintf(f, "objective list %08X:", list);
    for (int i = 0; Ptr(list) && i < 8; ++i) fprintf(f, " %08X", U32(list + i * 4));
    fprintf(f, "\n");
    for (int cat = 0; cat < kCategories; ++cat) {
        std::vector<const Entry*> in;
        for (const Entry& e : s.entries)
            if (e.category == cat) in.push_back(&e);
        std::sort(in.begin(), in.end(), [](const Entry* a, const Entry* b) { return Dist(*a) < Dist(*b); });
        fprintf(f, "\n[%s] %zu\n", Utf8(kCategoryNames[cat]).c_str(), in.size());
        for (const Entry* e : in)
            fprintf(f, "  id %08X %s \"%s\" (%s) kind %d soldiers %d side %s owner/second %08X order %u at (%.0f, %.0f, "
                       "%.0f) %.0f units\n",
                    e->id, e->tmpl.c_str(), Utf8(e->name).c_str(), e->nameSource, e->kind, e->soldiers,
                    e->side.c_str(), e->owner, e->order, e->x, e->y, e->z, Dist(*e));
    }
    g_refId = savedId, g_refAddr = savedAddr, g_refX = rx, g_refY = ry, g_haveRef = saved, g_refName = savedName;
}

bool ScannerCameraTo(float x, float y) { return CameraTo(x, y, 0); }
bool ScannerCameraToFree(float x, float y) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CameraLookAt(x, y, 0, done, true);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    float cx, cy;
    CameraPosition(cx, cy);
    return ran && std::hypot(cx - x, cy - y) < 50.f;
}
void ScannerClickCentre(bool right) { ClickWindowCentre(right); }
