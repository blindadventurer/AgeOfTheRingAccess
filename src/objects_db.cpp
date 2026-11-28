// Reads object templates from the mod's INI files. Only the first top-level
// DisplayName, KindOf and EditorSorting of each "Object", "ChildObject" or
// "ObjectReskin" block are kept (module blocks come later in a template and have
// their own KindOf filters). ChildObject/ObjectReskin inherit what they lack.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>
#include "log.h"
#include "objects_db.h"
#include "strings.h"

namespace {

struct Raw {
    std::string parent, displayKey, kindOf, sorting, buildCost;
    // TerrainResourceBehavior with MaxIncome above 0 (a keep's "dead spot" module has 0): Radius
    // (module data +8), HighPriority (+0x14), MaxIncome (+0xC); parse table at 0xC5FD58 (Ghidra 2026-11-25).
    std::string resRadius, resIncome;
    bool resHigh = false, haveRes = false;
    // Combat data: the first PRIMARY weapon, the first armor of an ArmorSet, a horde's first soldier.
    std::string weapon, armor, payload;
    std::string rankUnit;          // the first RankInfo UnitType: the soldier that really fights
    bool weaponDefault = false;    // weapon came from a WeaponSet with Conditions = None
};
std::map<std::string, std::string> g_weaponDamage;             // weapon (upper) -> first DamageType (upper)
std::map<std::string, std::map<std::string, int>> g_armorTable;  // armor (upper) -> damage type -> percent

std::map<std::string, Raw> g_raw;            // upper-case name -> raw fields
std::map<std::string, ObjectInfo> g_objects;  // upper-case name -> resolved
std::map<std::string, std::vector<std::string>> g_spawnsOf;  // object -> its SpawnTemplateName units (upper case)
std::set<std::string> g_contained;            // upper-case names a horde or garrison spawns inside itself
std::map<std::string, std::string> g_defines;  // "#define GOBLIN_MINE_BUILDCOST 300" (gamedata.ini and others)
// upper-case command button -> AI type -> how many AISpecialPowerUpdate modules say so
std::map<std::string, std::map<std::string, int>> g_aiPower;

std::string Upper(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

void ParseFile(const std::wstring& path, int& objects) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return;
    std::string line, current;
    bool haveDisplay = false, haveKind = false, haveSort = false, haveCost = false;
    // "Behavior = AISpecialPowerUpdate X" then CommandButtonName and SpecialPowerAIType, in any order.
    bool aiModule = false;
    std::string aiButton, aiType;
    bool resModule = false;
    std::string resRadius, resIncome;
    bool resHigh = false;
    // WeaponSet blocks: the set with Conditions = None is the default one (GondorArcher: its first set
    // is CLOSE_RANGE with GondorArcherBowMelee, the default set holds GondorArcherEliteBow).
    bool inWeaponSet = false;
    std::string setConditions;
    auto aiFlush = [&] {
        if (aiModule && !aiButton.empty() && !aiType.empty()) ++g_aiPower[aiButton][aiType];
        aiModule = false;
        aiButton.clear();
        aiType.clear();
    };
    while (std::getline(f, line)) {
        // Both comment marks: commandset.ini has "//Main Menu" lines inside its blocks.
        size_t c = (std::min)(line.find(';'), line.find("//"));
        if (c != std::string::npos) line = line.substr(0, c);
        std::string t = Trim(line);
        if (t.empty()) continue;
        std::istringstream in(t);
        std::string word;
        in >> word;
        std::string uw = Upper(word);
        if (uw == "#DEFINE") {
            // The whole line: gamedata.ini's HOBBIT_KINDOF is a list of words.
            std::string name, value;
            in >> name;
            std::getline(in, value);
            if (!name.empty()) g_defines[Upper(name)] = Trim(value);
            continue;
        }
        if (uw == "OBJECT" || uw == "CHILDOBJECT" || uw == "OBJECTRESKIN") {
            std::string name, parent;
            in >> name >> parent;
            if (name.empty()) continue;
            current = Upper(name);
            Raw& r = g_raw[current];
            r = Raw();
            if (uw != "OBJECT") r.parent = Upper(parent);
            haveDisplay = haveKind = haveSort = haveCost = false;
            ++objects;
            continue;
        }
        if (current.empty()) continue;
        // Soldiers of a horde: "InitialPayload = MordorFighter 20", "RankInfo = ... UnitType:MordorFighter ..."
        if (uw == "INITIALPAYLOAD") {
            std::string eqSign, name;
            in >> eqSign >> name;
            if (eqSign == "=" && !name.empty()) g_contained.insert(Upper(name));
            if (eqSign == "=" && !name.empty() && !current.empty() && g_raw[current].payload.empty()) g_raw[current].payload = Upper(name);
        } else if (uw == "WEAPONSET") {
            inWeaponSet = true;
            setConditions.clear();
        } else if (uw == "RANKINFO") {
            for (size_t at = t.find("UnitType:"); at != std::string::npos; at = t.find("UnitType:", at + 9)) {
                std::istringstream u(t.substr(at + 9));
                std::string name;
                u >> name;
                if (!name.empty()) g_contained.insert(Upper(name));
                if (!name.empty() && !current.empty() && g_raw[current].rankUnit.empty()) g_raw[current].rankUnit = Upper(name);
            }
        }
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Upper(Trim(t.substr(0, eq))), val = Trim(t.substr(eq + 1));
        // SpawnBehavior: "SpawnTemplateName = MirkwoodWarrior_Patrol ;comment" (several names possible).
        if (key == "SPAWNTEMPLATENAME") {
            std::istringstream names(val.substr(0, val.find(';')));
            for (std::string n; names >> n;) g_spawnsOf[current].push_back(Upper(n));
        }
        if (key == "BEHAVIOR") {
            aiFlush();
            aiModule = Upper(val).compare(0, 20, "AISPECIALPOWERUPDATE") == 0;
            resModule = Upper(val).compare(0, 23, "TERRAINRESOURCEBEHAVIOR") == 0;
            resRadius.clear();
            resIncome.clear();
            resHigh = false;
            continue;
        }
        if (resModule && (key == "RADIUS" || key == "MAXINCOME" || key == "HIGHPRIORITY")) {
            std::string v = val.substr(0, val.find_first_of(" \t"));
            if (key == "RADIUS") resRadius = v;
            else if (key == "MAXINCOME") resIncome = v;
            else resHigh = Upper(v) == "YES";
            if (!resRadius.empty() && !resIncome.empty() && !current.empty()) {
                Raw& rr = g_raw[current];
                double income = atof(resIncome.c_str());
                if (income == 0 && !isdigit((unsigned char)resIncome[0])) income = ObjectsDbNumber(resIncome);
                if (income > 0 && !rr.haveRes) {
                    rr.resRadius = resRadius;
                    rr.resIncome = resIncome;
                    rr.resHigh = resHigh;
                    rr.haveRes = true;
                }
            }
            continue;
        }
        if (aiModule && (key == "COMMANDBUTTONNAME" || key == "SPECIALPOWERAITYPE")) {
            // "AI_SPELLBOOK_ARMY_BREAKER;;,;;": the first word, stray marks cut off.
            std::string v = Upper(val.substr(0, val.find_first_of(" \t;,")));
            (key == "COMMANDBUTTONNAME" ? aiButton : aiType) = v;
            if (!aiButton.empty() && !aiType.empty()) aiFlush();
            continue;
        }
        Raw& r = g_raw[current];
        if (key == "CONDITIONS" && inWeaponSet) setConditions = Upper(val.substr(0, val.find_first_of(" \t")));
        if (key == "WEAPON" && !r.weaponDefault) {
            // "PRIMARY RohanRohirrimSpear": the slot, then the weapon. The default set's wins.
            std::istringstream w(val);
            std::string slot, name;
            w >> slot >> name;
            bool def = setConditions.empty() || setConditions == "NONE";
            if (Upper(slot) == "PRIMARY" && !name.empty() && Upper(name) != "NONE" && (def || r.weapon.empty())) {
                r.weapon = Upper(name);
                r.weaponDefault = def;
            }
        }
        if (key == "ARMOR" && r.armor.empty()) r.armor = Upper(val.substr(0, val.find_first_of(" \t")));
        if (key == "DISPLAYNAME" && !haveDisplay) { r.displayKey = val; haveDisplay = true; }
        else if (key == "KINDOF" && !haveKind) { r.kindOf = " " + Upper(val) + " "; haveKind = true; }
        else if (key == "EDITORSORTING" && !haveSort) { r.sorting = Upper(val); haveSort = true; }
        else if (key == "BUILDCOST" && !haveCost) { r.buildCost = val; haveCost = true; }
    }
}

// "#define" lines of the INI files outside the object folder (gamedata.ini holds the costs).
void ReadDefines(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string word, name, value;
        in >> word >> name;
        std::getline(in, value);
        value = Trim(value.substr(0, (std::min)(value.find(';'), value.find("//"))));
        if (Upper(word) == "#DEFINE" && !name.empty() && !value.empty()) g_defines[Upper(name)] = value;
    }
}

void WalkDefines(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        std::wstring p = dir + L"\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (_wcsicmp(n.c_str(), L"object") != 0) WalkDefines(p);
        } else if (n.size() > 4 && (_wcsicmp(n.c_str() + n.size() - 4, L".ini") == 0 ||
                                    _wcsicmp(n.c_str() + n.size() - 4, L".inc") == 0)) {
            ReadDefines(p);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// "600", or a #define name resolved through up to 4 levels; -1 when unknown.
int CostValue(const std::string& v) {
    std::string cur = v;
    for (int i = 0; i < 5 && !cur.empty(); ++i) {
        if (isdigit((unsigned char)cur[0])) return atoi(cur.c_str());
        auto it = g_defines.find(Upper(cur));
        if (it == g_defines.end()) return -1;
        cur = it->second.substr(0, it->second.find_first_of(" 	"));
    }
    return -1;
}

// Command buttons that build an object ("Object = MirkwoodVineyard"): the tooltip
// (DescriptLabel) says what it is for, the TextLabel's "&R" is its hotkey. The first
// button naming an object wins.
struct Button {
    std::string descriptKey, textKey;
};
std::map<std::string, Button> g_buttons;  // upper-case object name -> button

void ParseButtons(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    std::string line, object;
    Button cur;
    auto flush = [&] {
        if (!object.empty() && !cur.descriptKey.empty() && !g_buttons.count(object)) g_buttons[object] = cur;
        object.clear();
        cur = Button();
    };
    while (std::getline(f, line)) {
        // Both comment marks: commandset.ini has "//Main Menu" lines inside its blocks.
        size_t c = (std::min)(line.find(';'), line.find("//"));
        if (c != std::string::npos) line = line.substr(0, c);
        std::string t = Trim(line);
        if (t.empty()) continue;
        if (Upper(t.substr(0, 13)) == "COMMANDBUTTON") { flush(); continue; }
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Upper(Trim(t.substr(0, eq))), val = Trim(t.substr(eq + 1));
        if (key == "OBJECT") object = Upper(val.substr(0, val.find_first_of(" \t")));
        else if (key == "DESCRIPTLABEL") cur.descriptKey = val;
        else if (key == "TEXTLABEL") cur.textKey = val;
    }
    flush();
}

void WalkButtons(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        std::wstring p = dir + L"\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (_wcsicmp(n.c_str(), L"object") != 0) WalkButtons(p);
        } else if (_wcsicmp(n.c_str(), L"commandbutton.ini") == 0 ||
                   (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".inc") == 0 &&
                    n.find(L"button") != std::wstring::npos)) {
            ParseButtons(p);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// lotr.str keeps "\n" as two characters; speak them as a pause.
std::wstring Spoken(std::wstring s) {
    for (size_t p; (p = s.find(L"\\n")) != std::wstring::npos;) s.replace(p, 2, L". ");
    return s;
}

void Walk(const std::wstring& dir, int& files, int& objects) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        std::wstring p = dir + L"\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            Walk(p, files, objects);
        } else if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".ini") == 0) {
            ++files;
            ParseFile(p, objects);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Words of a KindOf line into a set. A name from a #define stands for its list (HOBBIT_KINDOF,
// ARNOR_RANGER_KINDOF); "+X" and "-X" change the set.
void AddKinds(const std::string& list, std::set<std::string>& kinds, int depth = 0) {
    std::istringstream in(list);
    for (std::string w; in >> w;) {
        char sign = w[0] == '+' || w[0] == '-' ? w[0] : 0;
        if (sign) w.erase(0, 1);
        auto macro = g_defines.find(Upper(w));
        if (macro != g_defines.end() && depth < 4) AddKinds(macro->second, kinds, depth + 1);
        else if (sign == '-') kinds.erase(Upper(w));
        else kinds.insert(Upper(w));
    }
}

// Fills missing fields from the parent chain (ChildObject, ObjectReskin). "KindOf = +SUMMONED"
// on a child changes its parent's list instead of replacing it: 858 templates, among them every
// _AI, _WOTR and _SUMMONED horde, lost SELECTABLE that way (census 2026-11-05).
Raw Resolve(const std::string& name, int depth = 0) {
    auto it = g_raw.find(name);
    if (it == g_raw.end()) return {};
    Raw r = it->second;
    bool relative = r.kindOf.size() > 1 && (r.kindOf[1] == '+' || r.kindOf[1] == '-');
    std::string parentKinds;
    if (!r.parent.empty() && depth < 8 &&
        (relative || r.displayKey.empty() || r.kindOf.empty() || r.sorting.empty() || r.buildCost.empty() || !r.haveRes || r.weapon.empty() || r.armor.empty())) {
        Raw p = Resolve(r.parent, depth + 1);
        if (r.buildCost.empty()) r.buildCost = p.buildCost;
        if (r.displayKey.empty()) r.displayKey = p.displayKey;
        if (r.kindOf.empty()) r.kindOf = p.kindOf;
        if (r.sorting.empty()) r.sorting = p.sorting;
        if (!r.haveRes && p.haveRes) r.resRadius = p.resRadius, r.resIncome = p.resIncome, r.resHigh = p.resHigh, r.haveRes = true;
        if (r.weapon.empty()) r.weapon = p.weapon;
        if (r.armor.empty()) r.armor = p.armor;
        if (r.payload.empty()) r.payload = p.payload;
        if (r.rankUnit.empty()) r.rankUnit = p.rankUnit;
        parentKinds = p.kindOf;
    }
    std::set<std::string> kinds;
    if (relative) AddKinds(parentKinds, kinds);
    AddKinds(r.kindOf, kinds);
    if (!kinds.empty()) {
        r.kindOf = " ";
        for (const std::string& k : kinds) r.kindOf += k + " ";
    }
    return r;
}

// weapon.ini: "Weapon NAME" blocks, the first DamageType of each (its first DamageNugget).
// armor.ini: "Armor NAME" blocks of "Armor = TYPE N%" lines (AotR 10.0.2: DwarvenPikemenArmor takes
// CAVALRY 30%, SLASH 130%; RohirrimArmor SPECIALIST 160%).
void ReadCombatTables(const std::wstring& iniDir) {
    std::ifstream w(iniDir + L"\\weapon.ini", std::ios::binary);
    std::string line, current;
    // Missiles carry their damage in a warhead weapon: MordorArcherBow -> WarheadTemplateName =
    // MordorArcherBowWarhead (DamageType = PIERCE).
    std::map<std::string, std::string> warhead;
    while (std::getline(w, line)) {
        size_t c = (std::min)(line.find(';'), line.find("//"));
        if (c != std::string::npos) line = line.substr(0, c);
        std::istringstream in(line);
        std::string a, eq, b;
        in >> a;
        if (Upper(a) == "WEAPON") { in >> b; current = Upper(b); continue; }
        if (Upper(a) == "WARHEADTEMPLATENAME" && !current.empty() && !warhead.count(current)) {
            in >> eq >> b;
            if (eq == "=" && !b.empty()) warhead[current] = Upper(b);
        }
        if (Upper(a) == "DAMAGETYPE" && !current.empty() && !g_weaponDamage.count(current)) {
            in >> eq >> b;
            if (eq == "=" && !b.empty()) g_weaponDamage[current] = Upper(b);
        }
    }
    for (const auto& kv : warhead) {
        if (g_weaponDamage.count(kv.first)) continue;
        auto it = g_weaponDamage.find(kv.second);
        if (it != g_weaponDamage.end()) g_weaponDamage[kv.first] = it->second;
    }
    std::ifstream ar(iniDir + L"\\armor.ini", std::ios::binary);
    current.clear();
    while (std::getline(ar, line)) {
        size_t c = (std::min)(line.find(';'), line.find("//"));
        if (c != std::string::npos) line = line.substr(0, c);
        std::istringstream in(line);
        std::string a, eq, type, pct;
        in >> a;
        std::string ua = Upper(a);
        if (ua == "ARMOR") {
            in >> eq;
            if (eq != "=") { current = Upper(eq); continue; }
            in >> type >> pct;
            if (!current.empty() && !type.empty() && !pct.empty()) g_armorTable[current][Upper(type)] = atoi(pct.c_str());
        } else if (ua == "END") {
            current.clear();
        }
    }
    LogLine(L"objects: " + std::to_wstring(g_weaponDamage.size()) + L" weapons with a damage type, " +
            std::to_wstring(g_armorTable.size()) + L" armors");
}

}  // namespace

bool ObjectsDbCombat(const std::string& templateName, std::string& damageType, const std::map<std::string, int>*& armor) {
    const ObjectInfo* o = ObjectsDbFind(templateName);
    // A horde fights with its soldiers' weapons and armor: its own are a range finder and an
    // auto-resolve armor (RohanRohirrimHorde: NormalMeleeHordeRangefinder, AOTR_AutoResolve_...).
    if (o && !o->payload.empty()) {
        std::string soldier = o->payload;
        o = ObjectsDbFind(soldier);
        // MordorFighter is a bare stub; the fighting soldier is MordorFighter1 (mordorfighter.ini).
        if (!o || o->weapon.empty() || o->armor.empty()) {
            const ObjectInfo* one = ObjectsDbFind(soldier + "1");
            if (one) o = one;
        }
    }
    if (!o) return false;
    auto w = g_weaponDamage.find(o->weapon);
    auto a = g_armorTable.find(o->armor);
    damageType = w != g_weaponDamage.end() ? w->second : std::string();
    armor = a != g_armorTable.end() ? &a->second : nullptr;
    return !damageType.empty() || armor;
}

void ObjectsDbLoad(const std::wstring& modFolder) {
    ReadCombatTables(modFolder + L"\\data\\ini");
    int files = 0, objects = 0;
    WalkDefines(modFolder + L"\\data\\ini");
    Walk(modFolder + L"\\data\\ini\\object", files, objects);
    // Pick-ups (athelas, treasures, palantir shards...) are defined outside the object folder.
    ParseFile(modFolder + L"\\data\\ini\\crate.ini", objects);
    WalkButtons(modFolder + L"\\data\\ini");
    // Units a building spawns by itself (patrols of a barracks, a boneyard's dead, a garrison's
    // axe-elves): Q left them out on Gundabad, 2026-11-27, they belong to their building.
    std::set<std::string> buildingSpawns;
    for (const auto& kv : g_spawnsOf)
        if (Resolve(kv.first).kindOf.find(" STRUCTURE ") != std::string::npos)
            for (const std::string& n : kv.second) buildingSpawns.insert(n);
    int named = 0, costs = 0, described = 0;
    for (const auto& kv : g_raw) {
        Raw r = Resolve(kv.first);
        ObjectInfo info;
        if (!r.displayKey.empty()) info.displayName = LookupStr(r.displayKey);
        // "Building Rubble \\n Will rebuild the structure over time": the name is the first line.
        size_t line = info.displayName.find(L"\\n");
        if (line != std::wstring::npos) {
            info.displayName.resize(line);
            while (!info.displayName.empty() && info.displayName.back() == L' ') info.displayName.pop_back();
        }
        named += !info.displayName.empty();
        info.kindOf = r.kindOf;
        info.editorSorting = r.sorting;
        info.contained = g_contained.count(kv.first) > 0;
        info.buildingSpawn = buildingSpawns.count(kv.first) > 0;
        info.buildCost = r.buildCost.empty() ? -1 : CostValue(r.buildCost);
        info.weapon = r.weapon;
        info.armor = r.armor;
        info.payload = r.rankUnit.empty() ? r.payload : r.rankUnit;
        if (r.haveRes) {
            int radius = ObjectsDbNumber(r.resRadius);
            info.resourceRadius = radius > 0 ? (float)radius : (float)atof(r.resRadius.c_str());
            info.resourceHigh = r.resHigh;
        }
        costs += info.buildCost >= 0;
        auto b = g_buttons.find(kv.first);
        if (b == g_buttons.end() && !r.parent.empty()) b = g_buttons.find(r.parent);
        if (b != g_buttons.end()) {
            info.description = Spoken(LookupStr(b->second.descriptKey));
            std::wstring label = LookupStr(b->second.textKey);
            size_t amp = label.find(L'&');
            if (amp != std::wstring::npos && amp + 1 < label.size()) info.hotkey = towupper(label[amp + 1]);
        }
        // Objects no button builds (lairs, plots): lotr.str often has "<DisplayName key>Description"
        // ("OBJECT:HillTrollLairDescription" = "Allows training of Hill Trolls").
        if (info.description.empty() && !r.displayKey.empty())
            info.description = Spoken(LookupStr(r.displayKey + "Description"));
        described += !info.description.empty();
        g_objects[kv.first] = info;
    }
    LogLine(L"objects: " + std::to_wstring(objects) + L" templates from " + std::to_wstring(files) + L" INI files, " +
            std::to_wstring(named) + L" with a display name, " + std::to_wstring(g_contained.size()) +
            L" spawned inside hordes or garrisons, " + std::to_wstring(costs) + L" with a cost, " +
            std::to_wstring(described) + L" with a button tooltip (" + std::to_wstring(g_buttons.size()) + L" buttons), " +
            std::to_wstring(g_defines.size()) + L" #defines, " + std::to_wstring(g_aiPower.size()) +
            L" buttons with an AI power type");
}

int ObjectsDbNumber(const std::string& value) { return CostValue(value); }

std::string ObjectsDbAiPowerType(const std::string& commandButton) {
    auto it = g_aiPower.find(Upper(commandButton));
    if (it == g_aiPower.end()) return {};
    std::string best;
    int most = 0;
    for (const auto& kv : it->second)
        if (kv.second > most) { most = kv.second; best = kv.first; }
    return best;
}

const ObjectInfo* ObjectsDbFind(const std::string& templateName) {
    auto it = g_objects.find(Upper(templateName));
    return it == g_objects.end() ? nullptr : &it->second;
}
