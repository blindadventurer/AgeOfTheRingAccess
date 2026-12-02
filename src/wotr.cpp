#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <map>
#include <sstream>
#include <set>
#include <string>
#include <vector>

#include "game.h"
#include "devserver.h"
#include "gamethread.h"
#include "log.h"
#include "memory.h"
#include "menu.h"
#include "objects_db.h"
#include "scanner.h"
#include "screens.h"
#include "screentext.h"
#include "speech.h"
#include "strings.h"
#include "wotr.h"

namespace {

// Everything comes from the running game (dump 2026-11-04 22:27, Worldbuilder.exe, disassembly):
// TheLivingWorldLogic [0xDE4950]: +0x1C armies (vector), +0x8C players (vector), +0x98 local
// player, +0xB0 region manager, +0xF4 turn phase, +0xFC turn (both go into MSG_LW_DONE_PHASE).
// Region manager +8 = the scenario's region campaign: its name AsciiString at +0, a hash map of
// regions at +0x38 (buckets vector +0x3C..+0x40, count +0x48, node {next, key, region}).
// Region: vtable 0x00C4D43C, +0x14 id, +0x18 battle map, +0x38 display name key, +0x3C
// description key, +0x60..+0x64 connections (0x18 bytes each, neighbour id at +4), +0x80/+0x84
// centre, +0x14C index, +0x15C owner = the player's +0x14, -1 for nobody.
// Player: +0x14 id, +0x1C name, +0x24 template ("PlayerMordor"), +0x34 team (-1 none).
// Allies PROVEN 2026-11-28 by Ghidra's decompile of game.dat: FUN_006e1940 (this player, other
// player) = same id, or both teams +0x34 not -1 and equal; FUN_006e1ec4 (player id) looks the other
// player up with FUN_006b5de0 (logic +0x8C vector by +0x14) and calls it. Region::SetOwner 0x7F30A3
// and the move check 0x60F00C use it.
// Army: the object starts at vtable 0x00C22EA4; a second vtable 0x00C22E9C at +4 is what a heap
// scan finds, offsets below count from there: +0x14 hero object name (empty for a garrison),
// +0x1C army id, +0x30/+0x34 position, +0x38/+0x3C goal, +0x64 army name, +0x68 hero and units
// (lines), +0x88 region.
// Region +0x190..+0x194: build plots. A plot starts 4 bytes before vtable 0x00C7A7A8: +0x18 plot
// id (Worldbuilder GetBuildPlotByIndex), +0x20 the building on it (0 empty, dump 22:27 plot 12).
// TheLivingWorldBuildingTemplateStore [0xDE4AE4]: hash map id -> template at +0x10 (buckets
// +0x14..+0x18, node {next, id, template inline}). Template: +0 name, +4 id, +0x20 name key,
// +0x24 description key, +0x28 turns, +0x2C cost (parse table 0xC1A6F8).
constexpr uintptr_t kTheLivingWorldLogic = 0xDE4950, kBuildingStore = 0xDE4AE4;
constexpr uint32_t kRegionVtable = 0x00C4D43C, kArmyVtable = 0x00C22EA4, kArmyVtable2 = 0x00C22E9C, kPlotVtable = 0x00C7A7A8;

struct Player {
    uint32_t p = 0;
    int id = -1, team = -1;
    std::wstring name;  // what the player is called in speech
    std::string tmpl;   // "PlayerMordor"
    std::vector<uint32_t> armies;
};
struct Plot {
    int id = 0;
    uint32_t building = 0;
};
struct Building {
    uint32_t t = 0;
    int id = 0, cost = 0, turns = 0;
    std::string name;
    std::wstring display, about;
};
// What a building can train: LivingWorldBuildingNuggetSpawnArmy. Building +0x40 = the nugget
// (0x8E4A3A, none when building +0x20 is -1), its vt+0x1C = canQueueUnit. Its template is 4 bytes
// before it (Worldbuilder canQueueUnit; checked in game.dat by the shape of the data). Template
// fields PROVEN 2026-11-25 by the game's INI parse table 0xC79FDC: ArmyToSpawn +8 (+8..+0xC entries,
// 0x58 bytes each), QueueSize +0x14; the queue
// is a vector of ints at nugget +0x14. Entry (table 0xC78380): +0x10 title key, +0x14 help key,
// +0x2C PlayerArmy, +0x48 BuildTime, +0x4C the id the queue message takes (given at load, 0x905A9F).
struct Spawn {
    int id = 0, turns = 0, cost = -1;
    bool can = false;
    std::string army;
    std::wstring name, about;
};
struct Region {
    uint32_t r = 0;
    std::string id;
    std::wstring name, map, about;
    std::vector<std::string> links;
    std::vector<Plot> plots;
    int index = 0, owner = -1;
    float x = 0, y = 0;
};
struct Army {
    uint32_t a = 0;  // the +4 pointer
    int id = 0, owner = -1;
    bool hero = false;
    std::wstring kind, leader, units;  // first line of the summary, the other lines
    uint32_t region = 0;
    float x = 0, y = 0;
    float gx = 0, gy = 0;  // goal of the march (+0x38/+0x3C), the position when it stands
    int members = -1;      // battalions and hero in its member list ([+0x74] +0x40), -1 unread
};
struct Entry {
    bool army = false;
    int index = 0;  // into g_armies or g_regions
};

const wchar_t* const kViews[] = {L"мои армии", L"мои регионы", L"граница", L"чужие регионы", L"ничьи регионы", L"все регионы",
                                 L"чужие армии рядом", L"движения чужих армий", L"битвы"};
constexpr int kNearView = 6, kMovesView = 7, kBattleView = 8;
constexpr int kViewCount = sizeof kViews / sizeof *kViews;

std::vector<Player> g_players;
std::vector<Region> g_regions;
std::vector<Army> g_armies;
std::vector<Entry> g_entries;
std::vector<Building> g_buildings;  // every building of the game
std::map<std::string, std::set<std::string>> g_availableTo;  // building -> player templates
// Hire price of a living-world army (campaigns\common\livingworldbuildableunits.inc: each
// LivingWorldPlayerArmy's ArmyEntry ThingTemplate x Quantity, priced by the template's BuildCost).
// PROVEN 2026-11-28: hiring RohanRohirrimArmy (RohanRohirrimHorde, BuildCost 625) took the treasury
// from 1000 to 375.
std::map<std::string, int> g_armyCost;
// Naval content of each region's battle map (data\naval.txt from tools\make_naval.py), by the
// lower-case map name ("map wor pelargir").
struct Naval { int ports = 0, flags = 0, ships = 0; std::wstring what; };
std::map<std::wstring, Naval> g_naval;
std::wstring NavalWords(const Region& r);
int g_local = -1, g_view = 0, g_pos = 0;
uint32_t g_cur = 0;  // the army or region the list stands on
std::wstring g_scenario;
bool g_onMap = false, g_buttons = false, g_dialog = false, g_said = false;
int g_mapShell = 0, g_gone = 0;
int g_phase = -1, g_turn = -1;
// Turn phases +0xF4 (log 2026-11-05): 0 orders, 1 armies walk, 2 battles (Fight battle in X on the
// checklist, nothing goes on until each is fought), 3.. retreats, income.
constexpr int kPhaseOrders = 0, kPhaseBattles = 2;
std::vector<std::wstring> g_battles;  // region names
// Battles left for in real time this turn: the game keeps them in its pending list after the fight until the
// phase ends, and the assistant asked "Битва в Edoras. Как сражаться?" again on the return (log 2026-12-02
// 02:14:49). Keyed by the turn they were fought in.
std::set<std::wstring> g_fought;
int g_foughtTurn = -1;
// Sending an army: the army and the regions it can go to.
uint32_t g_moving = 0;
std::vector<int> g_goals;
int g_goal = 0;
// A choice over the list: heroes for an attack, plots of a region, buildings for a plot.
enum Choice { kNoChoice, kAttackers, kPlots, kBuildings, kBattle, kUnits } g_choice = kNoChoice;
std::vector<Spawn> g_spawns;
uint32_t g_spawnBuilding = 0, g_spawnNugget = 0;
int g_queueMax = 0;
std::vector<int> g_rows;  // armies, plots or buildings
int g_row = 0, g_plot = 0;
uint32_t g_choiceRegion = 0;
DWORD g_endAsked = 0;
std::set<std::string> g_otherPaths;
bool g_keyDown[256] = {};

bool Pressed(int vk) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool edge = down && !g_keyDown[vk];
    g_keyDown[vk] = down;
    return edge;
}

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}

bool Ptr(uint32_t v) { return v >= 0x10000 && v < 0x7FFF0000; }

// UnicodeString data: {u16 refcount, u16 ?, u16 length, u16 alloc, UTF-16 chars}.
std::wstring Unicode(uint32_t data) {
    uint16_t len = 0;
    if (!Ptr(data) || !SafeRead(data + 4, &len, 2) || !len || len > 200) return {};
    wchar_t buf[201];
    if (!SafeRead(data + 8, buf, len * 2)) return {};
    return std::wstring(buf, len);
}

std::wstring Lookup(uint32_t keyData) {
    std::string key = game::ReadAsciiString(keyData);
    if (key.empty()) return {};
    std::wstring t = LookupStr(key);
    for (size_t p; (p = t.find(L"\\n")) != std::wstring::npos;) t.replace(p, 2, L" ");
    return t;
}

void ReadBuildings() {
    uint32_t store = U32(kBuildingStore);
    if (!Ptr(store) || !g_buildings.empty()) return;
    uint32_t b = U32(store + 0x14), e = U32(store + 0x18);
    for (uint32_t q = b; Ptr(b) && q < e; q += 4)
        for (uint32_t n = U32(q), guard = 0; Ptr(n) && guard < 200; n = U32(n), ++guard) {
            Building x;
            x.t = n + 8;
            x.id = (int)U32(n + 4);
            if ((int)U32(x.t + 4) != x.id) continue;
            x.name = game::ReadAsciiString(U32(x.t));
            x.display = Lookup(U32(x.t + 0x20));
            x.about = Lookup(U32(x.t + 0x24));
            x.turns = (int)U32(x.t + 0x28);
            x.cost = (int)U32(x.t + 0x2C);
            g_buildings.push_back(x);
        }
    LogLine(L"wotr: " + std::to_wstring(g_buildings.size()) + L" building templates, store says " + std::to_wstring(U32(store + 0x20)));
}

// The building on a plot: its template is one of its first pointers (which one is logged).
std::wstring BuildingOn(uint32_t b) {
    for (uint32_t off = 0; off < 0x80; off += 4) {
        uint32_t v = U32(b + off);
        for (const Building& x : g_buildings)
            if (v == x.t) {
                static std::set<uint32_t> logged;
                if (logged.insert(off).second) LogLine(L"wotr: building template at +" + std::to_wstring(off));
                return x.display.empty() ? Widen(x.name.c_str()) : x.display;
            }
    }
    return L"постройка";
}

// Armies a player holds: a vector somewhere in the player block whose entries are armies.
// Which field it is gets logged; Worldbuilder's AddArmy suggests +0x78 (not proven).
void ReadPlayerArmies(Player& pl) {
    for (uint32_t off = 0x20; off < 0x300; off += 4) {
        uint32_t b = U32(pl.p + off), e = U32(pl.p + off + 4);
        if (!Ptr(b) || e <= b || (e - b) % 4 || e - b > 4000) continue;
        uint32_t first = U32(b), vt = Ptr(first) ? U32(first) : 0;
        if (vt != kArmyVtable && vt != kArmyVtable2) continue;
        for (uint32_t q = b; q < e; q += 4) {
            uint32_t a = U32(q);
            pl.armies.push_back(U32(a) == kArmyVtable ? a + 4 : a);
        }
        static std::set<uint32_t> logged;
        if (logged.insert(off).second) LogLine(L"wotr: player armies at +" + std::to_wstring(off));
        return;
    }
}

uint32_t g_plotsAt = 0x190;

bool ReadPlots(Region& x, uint32_t off) {
    uint32_t b = U32(x.r + off), e = U32(x.r + off + 4);
    x.plots.clear();
    if (!Ptr(b) || e <= b || (e - b) % 4 || e - b > 256) return false;
    for (uint32_t q = b; q < e; q += 4) {
        uint32_t p = U32(q);
        if (Ptr(p) && U32(p) == kPlotVtable) p -= 4;
        if (!Ptr(p) || U32(p + 4) != kPlotVtable) continue;
        x.plots.push_back({(int)U32(p + 0x18), U32(p + 0x20)});
    }
    return !x.plots.empty();
}

std::vector<uint32_t> CampaignRegions(uint32_t camp) {
    std::vector<uint32_t> out;
    uint32_t b = U32(camp + 0x3C), e = U32(camp + 0x40);
    if (!Ptr(b) || e < b || e - b > 0x10000) return out;
    for (uint32_t q = b; q < e; q += 4)
        for (uint32_t n = U32(q), guard = 0; Ptr(n) && guard < 200; n = U32(n), ++guard) {
            uint32_t r = U32(n + 8);
            if (Ptr(r) && U32(r) == kRegionVtable) out.push_back(r);
        }
    return out;
}

// Reads the whole state: a few thousand small reads, done when a key is pressed.
bool Refresh() {
    uint32_t logic = U32(kTheLivingWorldLogic);
    if (!Ptr(logic)) return false;
    uint32_t mgr = U32(logic + 0xB0), camp = Ptr(mgr) ? U32(mgr + 8) : 0;
    if (!Ptr(camp)) return false;
    g_scenario = Widen(game::ReadAsciiString(U32(camp)).c_str());

    g_players.clear();
    g_local = -1;
    uint32_t localPlayer = U32(logic + 0x98);
    for (uint32_t q = U32(logic + 0x8C), e = U32(logic + 0x90); q < e && g_players.size() < 16; q += 4) {
        Player pl;
        pl.p = U32(q);
        if (!Ptr(pl.p)) continue;
        pl.id = (int)U32(pl.p + 0x14);
        pl.team = (int)U32(pl.p + 0x34);
        std::string tmpl = game::ReadAsciiString(U32(pl.p + 0x24));
        pl.tmpl = tmpl;
        if (tmpl.rfind("Player", 0) == 0) tmpl = tmpl.substr(6);
        pl.name = Widen(tmpl.c_str());
        ReadPlayerArmies(pl);
        if (pl.p == localPlayer) g_local = pl.id;
        g_players.push_back(pl);
    }

    g_regions.clear();
    for (uint32_t r : CampaignRegions(camp)) {
        Region x;
        x.r = r;
        x.id = game::ReadAsciiString(U32(r + 0x14));
        x.name = Lookup(U32(r + 0x38));
        if (x.name.empty()) x.name = Widen(x.id.c_str());
        x.map = Widen(game::ReadAsciiString(U32(r + 0x18)).c_str());
        x.about = Lookup(U32(r + 0x3C));
        x.index = (int)U32(r + 0x14C);
        x.owner = (int)U32(r + 0x15C);
        SafeRead(r + 0x80, &x.x, 4);
        SafeRead(r + 0x84, &x.y, 4);
        uint32_t b = U32(r + 0x60), e = U32(r + 0x64);
        for (uint32_t c = b; Ptr(b) && c < e && x.links.size() < 40; c += 0x18)
            x.links.push_back(game::ReadAsciiString(U32(c + 4)));
        ReadPlots(x, g_plotsAt);
        g_regions.push_back(x);
    }
    // +0x190 in Worldbuilder; no plots anywhere there: the fields around it are searched once.
    bool anyPlots = false;
    for (const Region& x : g_regions) anyPlots |= !x.plots.empty();
    static bool searched = false;
    if (!anyPlots && !searched) {
        searched = true;
        for (uint32_t off = 0x100; off < 0x260 && !anyPlots; off += 4)
            for (Region& x : g_regions) anyPlots |= ReadPlots(x, off), g_plotsAt = anyPlots ? off : g_plotsAt;
        LogLine(anyPlots ? L"wotr: region plots at +" + std::to_wstring(g_plotsAt) : std::wstring(L"wotr: region plots not found"));
    }
    std::sort(g_regions.begin(), g_regions.end(), [](const Region& a, const Region& b) { return a.name < b.name; });

    g_armies.clear();
    for (uint32_t q = U32(logic + 0x1C), e = U32(logic + 0x20); q < e && g_armies.size() < 2000; q += 4) {
        uint32_t p = U32(q), vt = Ptr(p) ? U32(p) : 0;
        if (vt != kArmyVtable && vt != kArmyVtable2) continue;
        Army a;
        a.a = vt == kArmyVtable ? p + 4 : p;
        a.id = (int)U32(a.a + 0x1C);
        a.hero = !game::ReadAsciiString(U32(a.a + 0x14)).empty();
        a.kind = Unicode(U32(a.a + 0x64));
        a.leader = Unicode(U32(a.a + 0x68));
        // "Faramir\nRanger Battalions", "4 Orc Warrior Hordes\n2 Mordor Hordes": hero, then units.
        for (wchar_t& c : a.leader)
            if (c == L'\r') c = L'\n';
        size_t cut = a.leader.find(L'\n');
        if (cut != std::wstring::npos) {
            std::wstring rest = a.leader.substr(cut + 1);
            a.leader.resize(cut);
            for (size_t p; (p = rest.find(L'\n')) != std::wstring::npos;) rest.replace(p, 1, L", ");
            while (rest.size() >= 2 && rest.compare(rest.size() - 2, 2, L", ") == 0) rest.resize(rest.size() - 2);
            a.units = rest;
        }
        a.region = U32(a.a + 0x88);
        // The member list (see Members): its count is current at once, the summary text only when
        // the HUD redraws it (log 2026-11-28 19:50: members 1 -> 4, summary still "Éomer").
        if (uint32_t list = U32(a.a + 0x74); Ptr(list) && U32(list) == 0x00C4FB10) {
            uint32_t mb = U32(list + 0x40), me = U32(list + 0x44);
            if (Ptr(mb) && me >= mb && me - mb <= 8 * 64 && (me - mb) % 8 == 0) a.members = (int)((me - mb) / 8);
        }
        SafeRead(a.a + 0x30, &a.x, 4);
        SafeRead(a.a + 0x34, &a.y, 4);
        SafeRead(a.a + 0x38, &a.gx, 4);
        SafeRead(a.a + 0x3C, &a.gy, 4);
        for (const Player& pl : g_players)
            if (std::find(pl.armies.begin(), pl.armies.end(), a.a) != pl.armies.end()) a.owner = pl.id;
        if (a.owner < 0)
            for (const Region& r : g_regions)
                if (r.r == a.region) a.owner = r.owner;
        g_armies.push_back(a);
    }
    ReadBuildings();
    return !g_regions.empty();
}

const Region* RegionAt(uint32_t r) {
    for (const Region& x : g_regions)
        if (x.r == r) return &x;
    return nullptr;
}

const Region* RegionById(const std::string& id) {
    for (const Region& x : g_regions)
        if (x.id == id) return &x;
    return nullptr;
}

const Player* PlayerById(int id) {
    for (const Player& pl : g_players)
        if (pl.id == id) return &pl;
    return nullptr;
}

// The game's own test (FUN_006e1940): the same player, or the same team when both have one.
bool Allied(int a, int b) {
    if (a < 0 || b < 0) return false;
    if (a == b) return true;
    const Player *x = PlayerById(a), *y = PlayerById(b);
    return x && y && x->team != -1 && y->team != -1 && x->team == y->team;
}
bool Ally(int id) { return id != g_local && Allied(id, g_local); }
bool Enemy(int id) { return id >= 0 && !Allied(id, g_local); }

std::wstring OwnerWord(int id) {
    if (id < 0) return L"ничей";
    if (id == g_local) return L"ваш";
    if (const Player* pl = PlayerById(id)) return pl->name + (Ally(id) ? L", союзник" : L"");
    return L"игрок " + std::to_wstring(id);
}

// Treasury of a player (disassembly 2026-11-15): the add-to-treasury function 0x6E1A40, which
// LivingWorldLogic calls on a player (0x6BC9E2 charges the army upkeep), keeps
// [[player +0x40] +0x20] + [player +0x318] and caps it at [[player +0x40] +0x24]; it returns
// that sum. Player +0x40 is the living-world player template (dump 2026-11-05 13:34: "PlayerMen",
// "FactionMen", "IconMenStrategic"). Same function in Worldbuilder 0xDED5A0, called by
// LivingWorldBuildingNuggetIncreaseTreasury::addTreasuryToPlayer. PROVEN 2026-11-25 (Ghidra): the
// strategic HUD's player panel (WotrHud_UpdatePlayerPanel 0x97E280, local player [TheLivingWorldLogic
// 0xDE4950 +0x98]) shows exactly [[p+0x40]+0x20] + [p+0x318], beside LW_Player_IncomePerTurn 0x6E291D.
// -1 when unreadable.
int Treasury(int playerId) {
    for (const Player& pl : g_players) {
        if (pl.id != playerId) continue;
        uint32_t tmpl = U32(pl.p + 0x40);
        if (!Ptr(tmpl)) return -1;
        int base = (int)U32(tmpl + 0x20), extra = (int)U32(pl.p + 0x318);
        long long sum = (long long)base + extra;
        return sum >= 0 && sum < 10000000 ? (int)sum : -1;
    }
    return -1;
}

std::wstring TreasuryWords() {
    int t = Treasury(g_local);
    if (t < 0) return std::wstring();
    std::wstring w = L"Казна " + std::to_wstring(t) + L". ";
    // The HUD's income beside it (WotrHud_UpdatePlayerPanel 0x97E280 calls LW_Player_IncomePerTurn).
    for (const Player& pl : g_players)
        if (pl.id == g_local) {
            int income = WotrIncomePerTurn(pl.p);
            if (income > 0) w += L"Доход за ход " + std::to_wstring(income) + L". ";
        }
    return w;
}

void LogTreasury(const wchar_t* when) {
    for (const Player& pl : g_players) {
        if (pl.id != g_local) continue;
        uint32_t tmpl = U32(pl.p + 0x40);
        wchar_t b[200];
        swprintf_s(b, L"wotr: treasury %s: template %08X +20=%d +24=%d, player +318=%d -> %d", when, tmpl, Ptr(tmpl) ? (int)U32(tmpl + 0x20) : -1,
                   Ptr(tmpl) ? (int)U32(tmpl + 0x24) : -1, (int)U32(pl.p + 0x318), Treasury(g_local));
        LogLine(b);
    }
}

// Who stands in a region: heroes by name, then whether a garrison holds anything.
std::wstring Standing(const Region& r) {
    std::wstring heroes;
    bool garrison = false;
    for (const Army& a : g_armies) {
        if (a.region != r.r) continue;
        if (a.hero) heroes += (heroes.empty() ? L"" : L", ") + a.leader;
        else garrison |= !a.leader.empty() && a.members != 0;
    }
    std::wstring t;
    if (!heroes.empty()) t = L", герои: " + heroes;
    if (garrison) t += L", гарнизон";
    return t;
}

std::wstring RegionWords(const Region& r) { return r.name + L", " + OwnerWord(r.owner) + Standing(r); }

const Region* GoalRegion(const Army& a);

std::wstring ArmyWords(const Army& a) {
    const Region* r = RegionAt(a.region);
    std::wstring who = a.hero ? a.leader : L"гарнизон: " + a.leader;
    if (a.owner != g_local && a.owner >= 0) who += L" (" + OwnerWord(a.owner) + L")";
    if (!a.units.empty()) who += L", " + a.units;
    else if (a.hero && a.members > 1) who += L", отрядов " + std::to_wstring(a.members - 1);
    std::wstring t = who + (r ? L", в регионе " + r->name + (r->owner == g_local && a.owner != g_local ? L", это ваш регион" : L"") : L"");
    if (a.owner != g_local)
        if (const Region* g = GoalRegion(a)) t += L", идёт в " + g->name + (g->owner == g_local ? L", это ваш регион!" : L" (" + OwnerWord(g->owner) + L")");
    return t;
}

// The region whose centre is nearest a point of the map.
const Region* RegionNear(float x, float y) {
    const Region* best = nullptr;
    float bd = 0;
    for (const Region& r : g_regions) {
        float d = (r.x - x) * (r.x - x) + (r.y - y) * (r.y - y);
        if (!best || d < bd) best = &r, bd = d;
    }
    return best;
}

// Where an army marches: the goal +0x38/+0x3C takes the order's point at once (PROVEN for the
// player's armies 2026-11-04); the region nearest that point when it is not the army's own.
const Region* GoalRegion(const Army& a) {
    if (!std::isfinite(a.gx) || !std::isfinite(a.gy) || (a.gx == 0 && a.gy == 0)) return nullptr;
    float dx = a.gx - a.x, dy = a.gy - a.y;
    if (dx * dx + dy * dy < 25.f * 25.f) return nullptr;
    const Region* g = RegionNear(a.gx, a.gy);
    return g && g->r != a.region ? g : nullptr;
}

bool Foreign(const Army& a) { return a.owner >= 0 && a.owner != g_local && a.hero && !a.leader.empty(); }

// An army in one of your regions or in a region next to one.
bool NearMine(const Army& a) {
    const Region* at = RegionAt(a.region);
    if (!at) return false;
    if (at->owner == g_local) return true;
    for (const std::string& id : at->links)
        if (const Region* n = RegionById(id))
            if (n->owner == g_local) return true;
    return false;
}

uint32_t EntryKey(const Entry& e) { return e.army ? g_armies[e.index].a : g_regions[e.index].r; }

void BuildView() {
    g_entries.clear();
    if (g_view == 0) {
        for (int hero = 1; hero >= 0; --hero)
            for (size_t i = 0; i < g_armies.size(); ++i) {
                const Army& a = g_armies[i];
                if (a.owner == g_local && a.hero == (hero != 0) && !a.leader.empty() && a.members != 0) g_entries.push_back({true, (int)i});
            }
    } else if (g_view == kNearView) {
        // Other players' hero armies standing in your regions or next to them: who may come.
        for (size_t i = 0; i < g_armies.size(); ++i) {
            const Army& a = g_armies[i];
            if (a.owner == g_local || a.owner < 0 || !a.hero || a.leader.empty()) continue;
            if (NearMine(a)) g_entries.push_back({true, (int)i});
        }
    } else if (g_view == kMovesView) {
        // Other players' heroes on the march: those coming into your regions first.
        for (int pass = 0; pass < 3; ++pass)
            for (size_t i = 0; i < g_armies.size(); ++i) {
                const Army& a = g_armies[i];
                const Region* g = Foreign(a) ? GoalRegion(a) : nullptr;
                if (!g) continue;
                int rank = g->owner == g_local ? 0 : NearMine(a) ? 1 : 2;
                if (rank == pass) g_entries.push_back({true, (int)i});
            }
    } else {
        std::set<std::string> border;
        if (g_view == 2)
            for (const Region& r : g_regions)
                if (r.owner == g_local)
                    for (const std::string& id : r.links) border.insert(id);
        for (size_t i = 0; i < g_regions.size(); ++i) {
            const Region& r = g_regions[i];
            bool mine = r.owner == g_local, nobody = r.owner < 0;
            bool in = g_view == 1 ? mine : g_view == 2 ? !mine && border.count(r.id) > 0 : g_view == 3 ? !mine && !nobody
                      : g_view == 4 ? nobody
                      : g_view == kBattleView ? std::find(g_battles.begin(), g_battles.end(), r.name) != g_battles.end() : true;
            if (in) g_entries.push_back({false, (int)i});
        }
    }
    // The refresh rebuilt the vectors: the list stays on the same army or region.
    if (g_pos >= (int)g_entries.size()) g_pos = 0;
    for (size_t i = 0; i < g_entries.size(); ++i)
        if (EntryKey(g_entries[i]) == g_cur) g_pos = (int)i;
}

void SayEntry(bool interrupt = true) {
    if (g_entries.empty()) { Speak(std::wstring(kViews[g_view]) + L": пусто", true); return; }
    const Entry& e = g_entries[g_pos];
    g_cur = EntryKey(e);
    std::wstring t = e.army ? ArmyWords(g_armies[e.index]) : RegionWords(g_regions[e.index]);
    Speak(t + L", " + std::to_wstring(g_pos + 1) + L" из " + std::to_wstring(g_entries.size()), interrupt);
}

const Region* EntryRegion() {
    if (g_entries.empty()) return nullptr;
    const Entry& e = g_entries[g_pos];
    return e.army ? RegionAt(g_armies[e.index].region) : &g_regions[e.index];
}

void SayDetails(const Region& r) {
    std::wstring t = RegionWords(r) + L".";
    if (!r.about.empty()) t += L" " + r.about + L".";
    if (std::wstring n = NavalWords(r); !n.empty())
        t += L" На карте битвы " + n + L". Верфь берут, захватив её флаг; на ней строят корабли.";
    if (!r.plots.empty()) {
        int free = 0;
        std::wstring built;
        for (const Plot& p : r.plots) {
            if (p.building) built += (built.empty() ? L"" : L", ") + BuildingOn(p.building);
            else ++free;
        }
        t += L" Участков " + std::to_wstring(r.plots.size()) + L", свободных " + std::to_wstring(free) + L"." +
             (built.empty() ? L"" : L" Постройки: " + built + L".");
    }
    t += L" Соседи:";
    for (const std::string& id : r.links) {
        const Region* n = RegionById(id);
        t += L" " + (n ? RegionWords(*n) : Widen(id.c_str())) + L";";
    }
    Speak(t, true);
}

// Your hero armies in a region and next to it: who can go there this turn.
std::vector<int> ArmiesNear(const Region& r) {
    std::vector<int> out;
    for (size_t i = 0; i < g_armies.size(); ++i) {
        const Army& a = g_armies[i];
        const Region* at = RegionAt(a.region);
        if (a.owner != g_local || !a.hero || !at || at->r == r.r) continue;
        if (std::find(at->links.begin(), at->links.end(), r.id) != at->links.end()) out.push_back((int)i);
    }
    return out;
}

const Region* ChoiceRegion() { return RegionAt(g_choiceRegion); }

const wchar_t* MethodWords(int method);

std::wstring PlotWords(const Region& r, int row) {
    const Plot& p = r.plots[g_rows[row]];
    return L"участок " + std::to_wstring(row + 1) + L": " + (p.building ? BuildingOn(p.building) : L"пусто");
}

int QueueLength(uint32_t nugget) {
    uint32_t b = U32(nugget + 0x14), e = U32(nugget + 0x18);
    return Ptr(b) && e >= b && e - b < 0x1000 ? (int)((e - b) / 4) : 0;
}

// "Rohirrim Warrior Battalion, цена 625, ходов 1[, не хватает 250]".
std::wstring SpawnWords(const Spawn& s) {
    std::wstring t = s.name;
    if (s.cost >= 0) t += L", цена " + std::to_wstring(s.cost);
    t += L", ходов " + std::to_wstring(s.turns);
    int money = Treasury(g_local);
    if (s.cost > 0 && money >= 0 && money < s.cost) t += L", не хватает " + std::to_wstring(s.cost - money);
    return t;
}

// What a region's battle map holds for ships: "морская карта: верфей 4, флагов захвата 9".
std::wstring NavalWords(const Region& r) {
    std::wstring key = r.map;
    for (wchar_t& c : key) c = (wchar_t)towlower(c);
    auto n = g_naval.find(key);
    if (n == g_naval.end()) return {};
    std::wstring t = L"морская карта: доков и верфей " + std::to_wstring(n->second.ports);
    if (n->second.flags) t += L", флагов захвата " + std::to_wstring(n->second.flags);
    if (n->second.ships) t += L", кораблей " + std::to_wstring(n->second.ships);
    return t;
}

// The spawn list of a building, with the game's own answer on each entry.
bool ReadSpawns(uint32_t building) {
    g_spawns.clear();
    g_spawnBuilding = g_spawnNugget = 0;
    uint32_t nugget = U32(building + 0x40);
    if (!Ptr(nugget) || (int)U32(building + 0x20) == -1) return false;
    uint32_t tmpl = U32(nugget - 4), b = Ptr(tmpl) ? U32(tmpl + 8) : 0, e = Ptr(tmpl) ? U32(tmpl + 0xC) : 0;
    wchar_t head[140];
    swprintf_s(head, L"wotr: building %08X nugget %08X template %08X armies %08X..%08X queue size %d", building, nugget, tmpl, b, e,
               Ptr(tmpl) ? (int)U32(tmpl + 0x14) : -1);
    LogLine(head);
    if (!Ptr(b) || e <= b || (e - b) % 0x58 || e - b > 0x58 * 64) return false;
    std::vector<int> ids;
    for (uint32_t q = b; q < e; q += 0x58) {
        Spawn s;
        s.id = (int)U32(q + 0x4C);
        s.turns = (int)U32(q + 0x48);
        s.army = game::ReadAsciiString(U32(q + 0x2C));
        s.name = Lookup(U32(q + 0x10));
        if (s.name.empty()) s.name = Widen(s.army.c_str());
        s.about = Lookup(U32(q + 0x14));
        if (auto c = g_armyCost.find(s.army); c != g_armyCost.end()) s.cost = c->second;
        ids.push_back(s.id);
        g_spawns.push_back(s);
    }
    std::vector<char> can(ids.size(), 0);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    AskCanQueue(nugget, ids.data(), (int)ids.size(), can.data(), done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    if (!ran) {  // the game thread still holds the vectors: they must outlive the job
        static std::vector<std::vector<int>> keepIds;
        static std::vector<std::vector<char>> keepCan;
        keepIds.push_back(std::move(ids));
        keepCan.push_back(std::move(can));
        g_spawns.clear();
        LogLine(L"wotr: canQueueUnit did not answer");
        return false;
    }
    for (size_t i = 0; i < g_spawns.size(); ++i) {
        g_spawns[i].can = ok && can[i];
        LogLine(L"wotr: spawn " + Widen(g_spawns[i].army.c_str()) + L" id " + std::to_wstring(g_spawns[i].id) + (g_spawns[i].can ? L" can" : L" cannot"));
    }
    g_spawnBuilding = building;
    g_spawnNugget = nugget;
    g_queueMax = (int)U32(tmpl + 0x14);
    return true;
}

void SayChoice(bool interrupt) {
    const Region* r = ChoiceRegion();
    std::wstring t;
    if (g_rows.empty() || !r) return;
    if (g_choice == kBattle) t = MethodWords(g_rows[g_row]);
    else if (g_choice == kUnits) {
        const Spawn& s = g_spawns[g_rows[g_row]];
        t = SpawnWords(s) + (s.can ? L"" : L", сейчас нельзя");
    }
    else if (g_choice == kAttackers) t = ArmyWords(g_armies[g_rows[g_row]]);
    else if (g_choice == kPlots) t = PlotWords(*r, g_row);
    else {
        const Building& b = g_buildings[g_rows[g_row]];
        t = (b.display.empty() ? Widen(b.name.c_str()) : b.display) + L", цена " + std::to_wstring(b.cost) + L", ходов " + std::to_wstring(b.turns);
        int money = Treasury(g_local);
        if (money >= 0 && money < b.cost) t += L", не хватает " + std::to_wstring(b.cost - money);
    }
    Speak(t + L", " + std::to_wstring(g_row + 1) + L" из " + std::to_wstring(g_rows.size()), interrupt);
}

void OpenPlots(const Region& r) {
    g_choiceRegion = r.r;
    g_rows.clear();
    for (size_t i = 0; i < r.plots.size(); ++i) g_rows.push_back((int)i);
    if (g_rows.empty()) { Speak(r.name + L": участков нет. Здесь нельзя строить.", true); return; }
    g_choice = kPlots;
    g_row = 0;
    Speak(r.name + L", участков " + std::to_wstring(r.plots.size()) + L". PageDown: участки, End на пустом: выбрать постройку, апостроф: назад.", true);
    SayChoice(false);
}

void OpenBuildings(int plot) {
    std::string me;
    for (const Player& pl : g_players)
        if (pl.id == g_local) me = pl.tmpl;
    g_rows.clear();
    for (size_t i = 0; i < g_buildings.size(); ++i) {
        auto a = g_availableTo.find(g_buildings[i].name);
        if (a != g_availableTo.end() && a->second.count(me)) g_rows.push_back((int)i);
    }
    if (g_rows.empty()) { Speak(L"Список построек не прочитан", true); return; }
    std::sort(g_rows.begin(), g_rows.end(), [](int a, int b) { return g_buildings[a].cost > g_buildings[b].cost; });
    g_plot = plot;
    g_choice = kBuildings;
    g_row = 0;
    Speak(L"Что строить? " + TreasuryWords() + L"PageDown: постройки, Shift+Home: описание, End: строить, апостроф: назад.", true);
    SayChoice(false);
}

// End on a building: what it trains, or just its name.
void OpenUnits(uint32_t building) {
    std::wstring name = BuildingOn(building);
    if (!ReadSpawns(building) || g_spawns.empty()) { Speak(L"Участок занят: " + name, true); return; }
    g_rows.clear();
    for (size_t i = 0; i < g_spawns.size(); ++i) g_rows.push_back((int)i);
    // What can be trained comes first.
    std::stable_sort(g_rows.begin(), g_rows.end(), [](int a, int b) { return g_spawns[a].can > g_spawns[b].can; });
    g_choice = kUnits;
    g_row = 0;
    Speak(name + L", в очереди " + std::to_wstring(QueueLength(g_spawnNugget)) + L" из " + std::to_wstring(g_queueMax) +
              L". PageDown: отряды, Shift+Home: описание, End: нанять, апостроф: назад.",
          true);
    SayChoice(false);
}

void QueueUnit() {
    const Spawn s = g_spawns[g_rows[g_row]];
    if (!s.can) { Speak(s.name + L": сейчас нельзя. Нет денег, очков командования или места в очереди.", true); return; }
    int before = QueueLength(g_spawnNugget);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SendQueueUnit((int)U32(g_spawnBuilding + 0x18), s.id, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    Sleep(500);  // the logic runs the message on its next frame
    int after = QueueLength(g_spawnNugget);
    LogLine(L"wotr: queue " + Widen(s.army.c_str()) + L": " + std::to_wstring(before) + L" -> " + std::to_wstring(after));
    if (ran && ok && after > before)
        Speak(L"Нанят: " + s.name + L". В очереди " + std::to_wstring(after) + L" из " + std::to_wstring(g_queueMax) + L".", true);
    else
        Speak(L"Игра не приняла найм: " + s.name, true);
    uint32_t building = g_spawnBuilding;
    int row = g_row;
    if (ReadSpawns(building) && !g_spawns.empty()) g_row = (std::min)(row, (int)g_rows.size() - 1);
    else g_choice = kNoChoice;
}

// Regions the player built in this turn. The game takes one building per region a turn: the second plot of
// Old Brown Lands was refused twice with 2115 in the treasury (Farm, then Mustering Field, log 2026-12-02
// 01:47:58, 01:48:08) and the same plot took a Farm next turn (02:16:57). Rule read from the log, not the code.
std::set<uint32_t> g_builtIn;
int g_builtTurn = -1;
bool BuiltThisTurn(uint32_t region) {
    if (g_builtTurn != g_turn) { g_builtIn.clear(); g_builtTurn = g_turn; }
    return g_builtIn.count(region) != 0;
}

void Build() {
    const Region* r = ChoiceRegion();
    if (!r || g_plot >= (int)r->plots.size()) return;
    const Building b = g_buildings[g_rows[g_row]];
    int plotId = r->plots[g_plot].id, index = r->index;
    uint32_t rid = r->r;  // r points into g_regions, which Refresh below rebuilds
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SendBuild(index, plotId, b.id, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    Sleep(500);  // the logic runs the message on its next frame
    Refresh();
    bool built = false;
    if (const Region* now = ChoiceRegion())
        for (const Plot& p : now->plots) built |= p.id == plotId && p.building;
    LogLine(L"wotr: build " + Widen(b.name.c_str()) + (built ? L" stands on the plot" : L": nothing on the plot"));
    g_choice = kNoChoice;
    bool again = BuiltThisTurn(rid);
    if (ran && ok && built) g_builtIn.insert(rid);
    Speak(ran && ok && built ? L"Строится: " + b.display
          : again          ? L"Игра не приняла постройку: " + b.display + L". В этом регионе уже строили в этот ход, следующая стройка - на следующем ходу."
                           : L"Игра не приняла постройку: " + b.display + L". Не хватает денег, или здесь это нельзя.",
          true);
}

void AttackWith(const Army& a, const Region& to) {
    g_moving = a.a;
    g_goals = {(int)(&to - g_regions.data())};
    g_goal = 0;
}

bool InBattle(const Region& r) { return std::find(g_battles.begin(), g_battles.end(), r.name) != g_battles.end(); }

// A real dialog takes the menu keys. Every other button of the map stays behind the apostrophe,
// or a click on a region would take the map's keys away (log 2026-11-04 22:27:06).
bool DialogPath(std::string p) {
    for (char& c : p) c = (char)tolower((unsigned char)c);
    // "veterancy", "main.select.": the screen after a battle (treasury charge, RESUME, log 01:47:44).
    for (const char* w : {"popup", "prompt", "award", "messagebox", "dialog", "resolver", "retreat", "dlgframe", "veterancy", "main.select."})
        if (p.find(w) != std::string::npos) return true;
    return false;
}

bool DialogNow() {
    std::vector<HudButton> hud;
    MenuHudButtons(hud);
    for (const HudButton& b : hud)
        if (DialogPath(b.path)) return true;
    return false;
}

// The game's way is a click on the battle marker model (LM_BMarker), a pick of its own that a
// click at the region's centre misses (log 2026-11-05 01:31-01:32, Worldbuilder
// ResolveBattlesBehavior::OnMouseLeftClick: FindClickableObject, marker -> battle id), and then the
// prompt. The prompt's buttons only send MSG_LW_SET_CONFLICT_RESOLUTION_METHOD, so that is sent.
// Manager +0x14..+0x18: pending battles (Worldbuilder 0xB59130), id at +0x30, vtable 0x00C4D534.
uint32_t BattleOf(const Region& r) {
    uint32_t logic = U32(kTheLivingWorldLogic), mgr = Ptr(logic) ? U32(logic + 0xB0) : 0;
    if (!Ptr(mgr)) return 0;
    std::vector<uint32_t> all;
    for (uint32_t q = U32(mgr + 0x14), e = U32(mgr + 0x18); q < e && all.size() < 32; q += 4)
        if (Ptr(U32(q)) && U32(U32(q)) == 0x00C4D534) all.push_back(U32(q));
    for (uint32_t b : all)
        for (uint32_t off = 4; off < 0x100; off += 4)
            if (U32(b + off) == r.r) {
                static std::set<uint32_t> logged;
                if (logged.insert(off).second) LogLine(L"wotr: battle region at +" + std::to_wstring(off));
                return b;
            }
    LogLine(L"wotr: " + std::to_wstring(all.size()) + L" pending battles, none names " + r.name);
    return all.empty() ? 0 : all[0];
}

const wchar_t* MethodWords(int method) { return method == 3 ? L"Бой вручную" : method == 1 ? L"Автобой" : L"Отступить"; }

void OpenBattle(const Region& r) {
    g_choiceRegion = r.r;
    g_rows = {3, 1, 2};
    g_row = 0;
    g_choice = kBattle;
    Speak(L"Битва: " + r.name + Standing(r) + L". PageDown: как сражаться, End: начать, апостроф: назад.", true);
    SayChoice(false);
}

// What auto-resolve answered is unknown: 2026-11-05 12:55:10 method 1 changed nothing in 8 s, on a
// story mission. So the log and the player hear it when the battle stays on the checklist.
std::wstring g_sentBattle;
int g_sentMethod = 0;
DWORD g_sentAt = 0;

// The game's own battle window (StrategicBattlePrompt): the battle phase's left-click handler
// 0x9808EC (ResolveBattlesBehavior::OnMouseLeftClick) picks the battle marker under the cursor
// (0x6C0E8D with kind 1), takes its battle (0x61252F, 0x60E2AB) and pushes the state 0x9803D8 that
// creates the BattleResolver 0x9E0297, whose start state 0x9DF32E opens the window (Ghidra
// 2026-11-28). The marker stands at the battle's point, battle +0x28/+0x2C (East Emnet's battle
// read (-250, 350)): HYPOTHESIS until a click there opens the window. Going through the window
// keeps the game's screen in step: sending the method alone (below) froze the HUD at the turn it
// was sent and a later real-time battle never loaded (2026-11-28 20:59-21:10).
std::vector<std::string> PromptButtons() {
    std::vector<HudButton> hud;
    MenuHudButtons(hud);
    std::vector<std::string> out;
    for (const HudButton& b : hud) {
        std::string p = b.path;
        for (char& c : p) c = (char)tolower((unsigned char)c);
        if (p.find("prompt") != std::string::npos || p.find("resolv") != std::string::npos || p.find("retreat") != std::string::npos ||
            p.find("realtime") != std::string::npos || p.find("auto") != std::string::npos)
            out.push_back(b.path);
    }
    return out;
}

bool OpenPrompt(const Region& r, uint32_t battle) {
    float bx = 0, by = 0;
    SafeRead(battle + 0x28, &bx, 4);
    SafeRead(battle + 0x2C, &by, 4);
    std::vector<std::pair<float, float>> spots;
    if (std::isfinite(bx) && std::isfinite(by) && (bx != 0 || by != 0)) spots.push_back({bx, by});
    spots.push_back({r.x, r.y});
    for (const auto& sp : spots) {
        bool on = ScannerCameraToFree(sp.first, sp.second);
        Sleep(250);
        ScannerClickCentre(false);
        for (int i = 0; i < 15; ++i) {
            Sleep(100);
            std::vector<std::string> b = PromptButtons();
            if (!b.empty()) {
                wchar_t w[120];
                swprintf_s(w, L"wotr: battle window opened by a click at (%.0f, %.0f)%s, buttons:", sp.first, sp.second, on ? L"" : L" (camera not on target)");
                std::wstring list;
                for (const std::string& x : b) list += L" " + Widen(x.c_str());
                LogLine(w + list);
                return true;
            }
        }
        wchar_t w[100];
        swprintf_s(w, L"wotr: no battle window after a click at (%.0f, %.0f)", sp.first, sp.second);
        LogLine(w);
    }
    return false;
}

// The window's button for a method: 1 auto-resolve, 3 real time, 2 retreat.
bool PressPrompt(int method) {
    const char* const auto_[] = {"autoresolve", "auto"};
    const char* const real[] = {"realtime", "real", "tactical", "rts"};
    const char* const back[] = {"retreat"};
    std::vector<const char*> want;
    if (method == 1) want.assign(std::begin(auto_), std::end(auto_));
    else if (method == 3) want.assign(std::begin(real), std::end(real));
    else want.assign(std::begin(back), std::end(back));
    for (const char* w : want)
        for (const std::string& b : PromptButtons()) {
            std::string p = b;
            for (char& c : p) c = (char)tolower((unsigned char)c);
            if (p.find(w) != std::string::npos && MenuClickHud(b, false)) {
                LogLine(L"wotr: pressed battle window button " + Widen(b.c_str()));
                return true;
            }
        }
    return false;
}

void SendBattle(const Region& r, int method) {
    uint32_t battle = BattleOf(r);
    g_choice = kNoChoice;
    if (!battle) { Speak(L"Битва не найдена в памяти игры", true); return; }
    // Real time goes straight to the game: through the window it loaded only after 15-55 s and stray presses
    // (log 2026-12-02 01:51:33 and 02:18:33: RealTime pressed 230 ms after the window showed, the window
    // stayed, the player read it and pressed "Конец хода"), while method 3 sent directly left the map within
    // 2 s (PROVEN 2026-11-28 22:57:39 and 23:21:57 in a clean run). The earlier frozen battle came after core
    // reloads in that game. The window stays the fallback.
    if (method == 3) {
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool ok = false;
        SendBattleMethod(3, (int)U32(battle + 0x30), done, &ok);
        bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
        if (done) CloseHandle(done);
        LogLine(std::wstring(L"wotr: real time sent directly") + (ran && ok ? L"" : L", NOT taken"));
        if (ran && ok) {
            Speak(L"Бой вручную: " + r.name + L". Битва загружается.", true);
            return;
        }
    }
    if (OpenPrompt(r, battle)) {
        Sleep(700);  // the window still slides in when its buttons first show (a press at 230 ms did nothing)
        if (PressPrompt(method)) {
            Speak(std::wstring(MethodWords(method)) + L": " + r.name + L". Дальше окна игры читаются меню.", true);
            return;
        }
        Speak(L"Окно битвы открыто, но кнопка не найдена. Выберите сами: вверх и вниз, Enter.", true);
        return;
    }
    LogLine(L"wotr: battle window did not open, sending the method directly");
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SendBattleMethod(method, (int)U32(battle + 0x30), done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    Speak(ran && ok ? std::wstring(MethodWords(method)) + L": " + r.name : L"Команда не прошла", true);
    // Auto-resolve: the logic binds its AutoBattleResolver (TheLivingWorldLogic +0x178, set by
    // 0x6BE15D) and waits, round by round, for each human player to be ready (0x6B5131), which the
    // game's own auto-resolve dialog tells it with message 0x6BD (battle id, round). Message 0x6BE
    // (battle id) puts the player among those it does not wait for (0x6B9F53). PROVEN 2026-11-28
    // 20:0x (Ghidra: dispatcher 0x6BE6A6 cases 0x6BD, 0x6BE; live: resolver 0C7065A8 bound and
    // waiting, 0x6BE 1 sent, resolver gone within 6 s, Éomer stood in East Emnet).
    if (ran && ok && method == 1) {
        uint32_t logic = U32(kTheLivingWorldLogic);
        for (int i = 0; i < 20 && Ptr(logic) && !U32(logic + 0x178); ++i) Sleep(100);
        HANDLE d2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool ok2 = false;
        SendLwInts(0x6BE, {(int)U32(battle + 0x30)}, d2, &ok2);
        if (d2) { WaitForSingleObject(d2, 1000); CloseHandle(d2); }
        LogLine(L"wotr: auto-resolve, resolver " + std::to_wstring(Ptr(logic) ? U32(logic + 0x178) : 0) + (ok2 ? L", not waiting for us" : L", NOT sent"));
    }
    if (ran && ok && method != 3) {
        g_sentBattle = r.name;
        g_sentMethod = method;
        g_sentAt = GetTickCount();
    }
}

void WatchBattles() {
    static DWORD last = 0;
    if (g_phase != kPhaseBattles) { g_battles.clear(); g_sentAt = 0; return; }
    if (GetTickCount() - last < 1000) return;
    last = GetTickCount();
    // The pending battles from the game's memory: region manager +0x14..+0x18, vtable 0x00C4D534,
    // region at battle +0x24 (log "battle region at +36"). The HUD's checklist line ("Fight battle
    // in X.") stays after an auto-resolve the HUD did not run (2026-11-28 20:45: list empty, line
    // still there), so it is only the fallback when the list cannot be read.
    if (g_regions.empty()) Refresh();
    std::vector<std::wstring> now;
    bool read = false;
    if (uint32_t logic = U32(kTheLivingWorldLogic), mgr = Ptr(logic) ? U32(logic + 0xB0) : 0; Ptr(mgr)) {
        uint32_t b = U32(mgr + 0x14), e = U32(mgr + 0x18);
        if (Ptr(b) && e >= b && e - b < 0x100) {
            read = true;
            for (uint32_t q = b; q < e; q += 4) {
                uint32_t battle = U32(q);
                if (!Ptr(battle) || U32(battle) != 0x00C4D534) continue;
                if (const Region* r = RegionAt(U32(battle + 0x24))) now.push_back(r->name);
            }
        }
    }
    if (!read) {
        const std::wstring head = L"Fight battle in ";  // STRATEGICHUD:ResolveBattleChecklistItem
        for (std::wstring t : ScreenTextNow(head.c_str())) {
            t = t.substr(head.size());
            if (!t.empty() && t.back() == L'.') t.pop_back();
            now.push_back(t);
        }
    }
    if (g_foughtTurn == g_turn && !g_fought.empty()) {
        std::vector<std::wstring> left;
        for (const std::wstring& t : now) {
            if (!g_fought.count(t)) { left.push_back(t); continue; }
            static std::wstring said;
            if (said != t + std::to_wstring(g_turn)) {
                said = t + std::to_wstring(g_turn);
                LogLine(L"wotr: battle in " + t + L" still listed after the fight, left out");
            }
        }
        now.swap(left);
    }
    bool fresh = false;
    for (const std::wstring& t : now)
        if (std::find(g_battles.begin(), g_battles.end(), t) == g_battles.end()) {
            fresh = true;
            LogLine(L"wotr: battle in " + t);
            Speak(L"Битва: " + t + L". End на этом регионе: выбрать, как сражаться.", false);
        }
    g_battles = now;
    // The battle sent to auto-resolve or retreat: its end, or after 20 s that it still waits.
    if (g_sentAt) {
        bool waiting = std::find(now.begin(), now.end(), g_sentBattle) != now.end();
        uint32_t logic = U32(kTheLivingWorldLogic);
        bool resolving = g_sentMethod == 1 && Ptr(logic) && U32(logic + 0x178);
        if ((!waiting || !resolving) && GetTickCount() - g_sentAt > 1500 && (!waiting || g_sentMethod == 1)) {
            LogLine(L"wotr: after method " + std::to_wstring(g_sentMethod) + L", " + g_sentBattle + (waiting ? L" still listed" : L" is gone"));
            Refresh();
            std::wstring mine;
            for (const Region& r : g_regions) {
                if (r.name != g_sentBattle) continue;
                for (const Army& a : g_armies)
                    if (a.region == r.r && a.owner == g_local && a.hero && a.members != 0)
                        mine += (mine.empty() ? L"" : L", ") + a.leader + L", отрядов " + std::to_wstring((std::max)(0, a.members - 1));
            }
            Speak(std::wstring(L"Битва в ") + g_sentBattle + L" решена. " +
                      (mine.empty() ? std::wstring(L"Ваших героев там нет.") : L"Там стоят ваши: " + mine + L".") + L" Регион перейдёт к победителю в конце фазы.",
                  false);
            g_sentAt = 0;
        } else if (GetTickCount() - g_sentAt > 20000) {
            LogLine(L"wotr: 20 s after method " + std::to_wstring(g_sentMethod) + L", " + g_sentBattle + L" still waits");
            Speak(std::wstring(MethodWords(g_sentMethod)) + L" не сработал: битва " + g_sentBattle + L" ещё ждёт.", false);
            g_sentAt = 0;
        }
    }
    if (fresh) {
        g_view = kBattleView;
        g_pos = 0;
        g_cur = 0;
        g_choice = kNoChoice;
        g_moving = 0;
    }
}

std::wstring PhaseWords(int phase);

void SayStatus() {
    int regions = 0, heroes = 0;
    for (const Region& r : g_regions) regions += r.owner == g_local;
    for (const Army& a : g_armies) heroes += a.owner == g_local && a.hero;
    std::wstring side;
    for (const Player& pl : g_players)
        if (pl.id == g_local) side = pl.name;
    std::wstring phase = PhaseWords(g_phase);
    LogTreasury(L"status");
    Speak(L"Ход " + std::to_wstring(g_turn + 1) + L". " + (phase.empty() ? L"" : phase + L". ") + L"Вы играете за " + side + L". " + TreasuryWords() + L"Регионов " +
              std::to_wstring(regions) + L" из " +
              std::to_wstring(g_regions.size()) + L", героев " + std::to_wstring(heroes) + L".",
          true);
    // Where the HUD keeps the money is not known yet: its numbers go to the log.
    std::wstring numbers;
    for (const std::wstring& t : ScreenTextNow(L""))
        if (t.size() < 24 && std::any_of(t.begin(), t.end(), iswdigit)) numbers += L" [" + t + L"]";
    LogLine(L"wotr: hud numbers" + numbers.substr(0, 400));
}

void CameraOn(const Region& r, bool click) {
    float bx = 0, by = 0, cx = 0, cy = 0;
    CameraPosition(bx, by);
    bool on = ScannerCameraToFree(r.x, r.y);
    CameraPosition(cx, cy);
    wchar_t b[160];
    swprintf_s(b, L"wotr: camera (%.0f, %.0f) -> (%.0f, %.0f) for (%.0f, %.0f), %s", bx, by, cx, cy, r.x, r.y, on ? L"on target" : L"NOT on target");
    LogLine(b + (L" " + r.name));
    if (!click) { Speak((on ? L"Камера: " : L"Камера не дошла: ") + r.name, true); return; }
    Sleep(150);
    ScannerClickCentre(false);
    Speak((on ? L"Выбран регион " : L"Камера не дошла, щелчок мимо: ") + r.name, true);
}

void StartMove(const Army& a) {
    const Region* from = RegionAt(a.region);
    if (!from) { Speak(L"Не знаю, где стоит эта армия", true); return; }
    g_goals.clear();
    for (const std::string& id : from->links) {
        const Region* n = RegionById(id);
        if (n) g_goals.push_back((int)(n - g_regions.data()));
    }
    if (g_goals.empty()) { Speak(L"Отсюда идти некуда", true); return; }
    g_moving = a.a;
    g_goal = 0;
    Speak(a.leader + L" в " + from->name + L". Куда идти? PageDown: соседи, End: отправить, апостроф: отмена.", true);
    Speak(RegionWords(g_regions[g_goals[0]]) + L", 1 из " + std::to_wstring(g_goals.size()), false);
}

void SendMove() {
    const Army* a = nullptr;
    for (const Army& x : g_armies)
        if (x.a == g_moving) a = &x;
    const Region& to = g_regions[g_goals[g_goal]];
    g_moving = 0;
    if (!a) { Speak(L"Армии уже нет", true); return; }
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SendArmyMove(a->id, to.index, to.x, to.y, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    Speak(ran && ok ? L"Приказ: " + a->leader + L" идёт в " + to.name : std::wstring(L"Приказ не прошёл"), true);
    Sleep(400);
    float v[6] = {};
    SafeRead(a->a + 0x30, v, sizeof v);
    wchar_t b[160];
    swprintf_s(b, L"wotr: army %d after the order: (%.0f, %.0f) (%.0f, %.0f) (%.0f, %.0f), region %08X", a->id, v[0], v[1], v[2], v[3], v[4], v[5],
               U32(a->a + 0x88));
    LogLine(b);
}

void EndTurnNow();

void EndTurn() {
    if (g_phase == kPhaseBattles && !g_battles.empty()) {
        Speak(L"Сначала битва: " + g_battles[0] + L". End на этом регионе.", true);
        return;
    }
    DWORD now = GetTickCount();
    if (now - g_endAsked > 4000) {
        g_endAsked = now;
        Speak(L"Закончить ход? Ещё раз Ctrl+End.", true);
        return;
    }
    g_endAsked = 0;
    EndTurnNow();
}

// The game's own end-phase call, as its End Turn button handler makes it: no click.
void EndTurnNow() {
    int r = WotrEndPhase();
    if (r == 1) { Speak(g_phase == kPhaseOrders ? L"Ход закончен" : L"Дальше", true); return; }
    if (r == 0) {
        Speak(L"Игра пока не даёт закончить ход: сначала дела из списка задач на экране. Апостроф: кнопки карты.", true);
        return;
    }
    // The code differs or the call failed: the button, as before.
    bool ok = MenuClickHud("endTurnButton", false);
    Speak(ok ? L"Ход закончен кнопкой" : L"Кнопка конца хода не найдена", true);
}

// The HUD's titles are APT:TacticalPhaseTitle, BattlePhaseTitle, RetreatPhaseTitle: 0 Tactical,
// 1 the armies walk, 2 Battle, 4 Retreat. PROVEN 2026-11-29: the HUD's "Retreat Phase" came with
// phase 4 (log 23:44:56), and the end-phase check 0x6B6ACC waits in phase 4 for the retreat list at
// logic +0x10C..+0x110 to empty (Ghidra). 3, 5, 6 need nothing from the player.
std::wstring PhaseWords(int phase) {
    switch (phase) {
        case kPhaseOrders: return L"Фаза приказов";
        case 1: return L"Армии идут";
        case kPhaseBattles: return L"Фаза битв";
        case 4: return L"Фаза отступления";
        default: return {};
    }
}

// What changed since the last orders phase: regions won and lost, new armies of yours, other
// players' heroes at your borders, and the treasury. Said once each time the orders phase begins.
DWORD g_adviseAt = 0;  // the assistant speaks its advice then (0: nothing waits)
std::map<std::string, int> g_lastOwner;
std::set<uint32_t> g_lastMine;
std::map<uint32_t, uint32_t> g_lastRegionOf;  // other players' heroes: army -> region last turn
int g_lastMoney = -1, g_reportedTurn = -1;

void TurnReport() {
    if (!Refresh()) return;
    std::wstring won, lost, fresh, nearby;
    bool first = g_lastOwner.empty();
    for (const Region& r : g_regions) {
        auto was = g_lastOwner.find(r.id);
        if (!first && was != g_lastOwner.end()) {
            if (r.owner == g_local && was->second != g_local) won += (won.empty() ? L"" : L", ") + r.name;
            if (r.owner != g_local && was->second == g_local) lost += (lost.empty() ? L"" : L", ") + r.name + L" (" + OwnerWord(r.owner) + L")";
        }
        g_lastOwner[r.id] = r.owner;
    }
    std::set<uint32_t> mine;
    int nearCount = 0;
    for (const Army& a : g_armies) {
        if (a.owner == g_local && !a.leader.empty()) {
            mine.insert(a.a);
            if (!first && !g_lastMine.count(a.a)) fresh += (fresh.empty() ? L"" : L", ") + a.leader;
        } else if (Enemy(a.owner) && a.hero && !a.leader.empty() && NearMine(a)) {
            if (++nearCount <= 3) {
                const Region* at = RegionAt(a.region);
                nearby += (nearby.empty() ? L"" : L", ") + a.leader + (at ? L" в " + at->name : L"");
            }
        }
    }
    g_lastMine = mine;
    // Other players' heroes that changed region since the last report and now stand by you.
    std::wstring came;
    int cameCount = 0, movedCount = 0;
    std::map<uint32_t, uint32_t> regionOf;
    for (const Army& a : g_armies) {
        if (!Foreign(a)) continue;
        regionOf[a.a] = a.region;
        auto was = g_lastRegionOf.find(a.a);
        if (first || was == g_lastRegionOf.end() || was->second == a.region) continue;
        ++movedCount;
        if (NearMine(a) && ++cameCount <= 4) {
            const Region* at = RegionAt(a.region);
            came += (came.empty() ? L"" : L", ") + a.leader + (at ? L" в " + at->name : L"");
        }
    }
    g_lastRegionOf = regionOf;
    int money = Treasury(g_local);
    LogTreasury(L"turn");
    std::wstring t = L"Ход " + std::to_wstring(g_turn + 1) + L", ваши приказы.";
    if (money >= 0) {
        t += L" Казна " + std::to_wstring(money);
        if (g_lastMoney >= 0 && money != g_lastMoney) t += (money > g_lastMoney ? L", плюс " : L", минус ") + std::to_wstring(std::abs(money - g_lastMoney));
        t += L".";
    }
    g_lastMoney = money;
    if (!won.empty()) t += L" Захвачено: " + won + L".";
    if (!lost.empty()) t += L" Потеряно: " + lost + L".";
    if (!fresh.empty()) t += L" Новые армии: " + fresh + L".";
    if (movedCount) t += L" Чужих героев перешло: " + std::to_wstring(movedCount) + (cameCount ? L", к вашим границам: " + came : L"") + L".";
    if (nearCount) t += L" У ваших границ чужих героев " + std::to_wstring(nearCount) + L": " + nearby + (nearCount > 3 ? L" и другие" : L"") + L". Список: чужие армии рядом.";
    LogLine(L"wotr: report " + t);
    Speak(t, true);
}

// Other players' heroes on the march (phase 1, armies walk): who comes into your regions, who walks
// along your borders, how many elsewhere. Every march goes to the log with its points.
void MarchesReport() {
    if (!Refresh()) return;
    std::wstring tome, border;
    int toMe = 0, atBorder = 0, other = 0, allies = 0;
    for (const Army& a : g_armies) {
        if (!Foreign(a)) continue;
        const Region* g = GoalRegion(a);
        if (!g) continue;
        if (Ally(a.owner)) { ++allies; continue; }
        const Region* from = RegionAt(a.region);
        wchar_t b[200];
        swprintf_s(b, L"wotr: march %d (%.0f, %.0f) -> (%.0f, %.0f) ", a.id, a.x, a.y, a.gx, a.gy);
        LogLine(b + a.leader + L" " + OwnerWord(a.owner) + L": " + (from ? from->name : L"?") + L" -> " + g->name);
        std::wstring w = a.leader + L" (" + OwnerWord(a.owner) + L")" + (from ? L" из " + from->name : L"") + L" в " + g->name;
        if (g->owner == g_local) { ++toMe; tome += (tome.empty() ? L"" : L"; ") + w; }
        else if (NearMine(a)) { if (++atBorder <= 4) border += (border.empty() ? L"" : L"; ") + w; }
        else ++other;
    }
    if (!toMe && !atBorder && !other && !allies) { LogLine(L"wotr: marches: none"); return; }
    std::wstring t = L"Передвижения.";
    if (toMe) t += L" На ваши земли: " + tome + L".";
    if (atBorder) t += L" У ваших границ: " + border + (atBorder > 4 ? L" и ещё " + std::to_wstring(atBorder - 4) : L"") + L".";
    if (other) t += L" Вдали от вас: " + std::to_wstring(other) + L".";
    if (allies) t += L" Союзников в походе: " + std::to_wstring(allies) + L".";
    t += L" Список: движения чужих армий.";
    LogLine(L"wotr: marches " + t);
    Speak(t, false);
}

// The first look at a scenario's map: what the next report compares with, said nowhere.
std::wstring g_baseScenario;
void Baseline() {
    if (g_scenario == g_baseScenario) return;
    g_baseScenario = g_scenario;
    g_lastOwner.clear();
    g_lastMine.clear();
    for (const Region& r : g_regions) g_lastOwner[r.id] = r.owner;
    g_lastRegionOf.clear();
    for (const Army& a : g_armies) {
        if (a.owner == g_local && !a.leader.empty()) g_lastMine.insert(a.a);
        if (Foreign(a)) g_lastRegionOf[a.a] = a.region;
    }
    g_lastMoney = Treasury(g_local);
    uint32_t logic = U32(kTheLivingWorldLogic);
    g_reportedTurn = Ptr(logic) ? (int)U32(logic + 0xFC) : -1;
    LogTreasury(L"first look");
}

void WatchTurn() {
    uint32_t logic = U32(kTheLivingWorldLogic);
    if (!Ptr(logic)) return;
    int phase = (int)U32(logic + 0xF4), turn = (int)U32(logic + 0xFC);
    if (phase == kPhaseOrders && turn != g_reportedTurn && g_phase >= 0 && (phase != g_phase || turn != g_turn)) {
        g_phase = phase;
        g_turn = turn;
        g_reportedTurn = turn;
        LogLine(L"wotr: phase " + std::to_wstring(phase) + L" turn " + std::to_wstring(turn));
        TurnReport();
        g_adviseAt = GetTickCount() + 1500;
        return;
    }
    if (phase == g_phase && turn == g_turn) return;
    bool first = g_phase < 0;
    LogLine(L"wotr: phase " + std::to_wstring(phase) + L" turn " + std::to_wstring(turn));
    bool newTurn = turn != g_turn;
    g_phase = phase;
    g_turn = turn;
    if (first) return;
    // Each line replaces the last: phases 1 to 5 pass in about a second each when nothing happens.
    std::wstring words = PhaseWords(phase);
    if (newTurn) words = L"Ход " + std::to_wstring(turn + 1) + L". " + words;
    if (!words.empty()) Speak(words, true);
    if (phase == 1) MarchesReport();
    if (phase == kPhaseBattles) g_adviseAt = GetTickCount() + 2500;
    if (phase == 4) g_adviseAt = GetTickCount() + 1200;  // retreats, when the game waits for any
}

bool WotrActiveNow() { return g_onMap && !g_buttons && !g_dialog; }

// ---- The assistant (помощник), 2026-11-28 ----
// Comma (the Russian Б key) on the map turns it on and off. While it is on it reads the map like
// the lists do and asks questions with answers to choose: battles first, then threats to your
// regions, each hero's next step, free build plots, idle buildings, the game's own checklist,
// and the end of the turn. Each answer is carried out by the same calls the map keys use.
// Strength is a rough count of units from the army summaries (+0x68 lines), not the game's
// auto-resolve; it is said as "примерно".

enum QuestionKind { kQNotice, kQBattle, kQAward, kQRetreat, kQThreat, kQJoin, kQHero, kQBuild, kQTrain, kQTip, kQEnd };
enum OptionKind { kOptMove, kOptBuild, kOptQueue, kOptBattle, kOptEndTurn, kOptSkip, kOptAsBuild, kOptCancelMove, kOptJoin, kOptAward, kOptCloseNotice, kOptAsTrain };
struct Option {
    OptionKind kind = kOptSkip;
    std::wstring words, about;
    uint32_t army = 0, region = 0;  // keys that survive a refresh: +4 army pointer, region pointer
    int arg = 0, plot = 0;          // building index, method, spawn index, player id or units; plot index
    uint32_t other = 0;             // join: the garrison giving its units
    int score = 0;
};
struct Question {
    QuestionKind kind = kQTip;
    std::wstring text, why;
    uint32_t army = 0, region = 0, building = 0;
    uint32_t other = 0;  // join: the garrison
};

bool g_assist = false, g_inOptions = false;
std::vector<Question> g_questions;
std::vector<Option> g_options;
int g_q = 0, g_opt = 0;

const Army* ArmyByKey(uint32_t a) {
    for (const Army& x : g_armies)
        if (x.a == a) return &x;
    return nullptr;
}

int RegionIndex(const Region& r) { return (int)(&r - g_regions.data()); }

// The members of an army (PROVEN 2026-11-28 by Ghidra and a live read): [army +0x74] is the member
// list (vtable 0x00C4FB10), its +0x40..+0x44 a vector of {member id, member} (0x80F590 / 0x80F672
// read it); a garrison of 3 battalions held ids 1, 2, 3, a hero army one entry, the hero.
std::vector<int> Members(const Army& a) {
    std::vector<int> out;
    uint32_t list = U32(a.a + 0x74);
    if (!Ptr(list) || U32(list) != 0x00C4FB10) return out;
    uint32_t b = U32(list + 0x40), e = U32(list + 0x44);
    if (!Ptr(b) || e < b || e - b > 8 * 64 || (e - b) % 8) return out;
    for (uint32_t q = b; q < e; q += 8) out.push_back((int)U32(q));
    return out;
}

// Sends a strategic message of integers and waits for the game thread to take it.
bool SendInts(int message, const std::vector<int>& args) {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    SendLwInts(message, args, done, &ok);
    bool ran = done && WaitForSingleObject(done, 1000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    Sleep(400);  // the logic runs it on its next frame
    return ran && ok;
}

// "4 Orc Warrior Hordes, 2 Mordor Hordes": 6. A line without a number counts once; a hero once.
int Strength(const Army& a) {
    if (a.members >= 0) return a.members;
    std::wstring lines = a.hero ? a.units : a.leader + (a.units.empty() ? L"" : L", " + a.units);
    int s = a.hero ? 1 : 0;
    size_t i = 0;
    while (i < lines.size()) {
        size_t e = lines.find(L", ", i);
        std::wstring piece = lines.substr(i, e == std::wstring::npos ? std::wstring::npos : e - i);
        i = e == std::wstring::npos ? lines.size() : e + 2;
        if (piece.empty()) continue;
        int n = 0;
        size_t d = 0;
        while (d < piece.size() && iswdigit(piece[d]) && n < 1000) n = n * 10 + (piece[d++] - L'0');
        s += n > 0 ? n : 1;
    }
    return s;
}

// What stands in a region for a side: friends (you and allies) or the others.
int PowerIn(const Region& r, bool friends) {
    int s = 0;
    for (const Army& a : g_armies) {
        if (a.region != r.r || a.leader.empty() || a.members == 0) continue;
        bool ours = a.owner >= 0 && Allied(a.owner, g_local);
        if (ours == friends) s += Strength(a);
    }
    return s;
}

std::wstring Units(int n) { return L"примерно " + std::to_wstring(n); }

// Breadth-first search over the regions' links (the game's own neighbour graph, region +0x60).
// From a region to the nearest one the test accepts, walking only through regions you or your
// allies hold (any other region is a fight or a halt). Returns the path without the start.
template <class Test>
std::vector<int> RouteTo(const Region& from, Test test) {
    std::map<std::string, int> index;
    for (size_t i = 0; i < g_regions.size(); ++i) index[g_regions[i].id] = (int)i;
    std::vector<int> prev(g_regions.size(), -2);
    std::vector<int> queue{RegionIndex(from)};
    prev[queue[0]] = -1;
    for (size_t head = 0; head < queue.size(); ++head) {
        const Region& r = g_regions[queue[head]];
        bool start = head == 0;
        if (!start && test(r)) {
            std::vector<int> path;
            for (int at = queue[head]; at != queue[0]; at = prev[at]) path.insert(path.begin(), at);
            return path;
        }
        if (!start && !(r.owner >= 0 && Allied(r.owner, g_local))) continue;  // no walking through
        for (const std::string& id : r.links) {
            auto n = index.find(id);
            if (n == index.end() || prev[n->second] != -2) continue;
            prev[n->second] = queue[head];
            queue.push_back(n->second);
        }
    }
    return {};
}

// The game's own checklist on the HUD (lotr.str STRATEGICHUD:*ChecklistItem), in Russian where the
// line has no names in it. "Fight battle in" is a battle question of its own.
std::vector<std::wstring> GameTips() {
    static const wchar_t* const kTips[][2] = {
        {L"Conquer new territories", L"Захватывайте новые земли: ведите героев в соседние регионы."},
        {L"Build a barracks", L"Постройте казармы, чтобы нанимать новые отряды."},
        {L"Build a fortress", L"Постройте крепость в незащищённом регионе."},
        {L"Build an armoury", L"Постройте оружейную, чтобы улучшать отряды."},
        {L"Build a farm", L"Постройте ферму: она поднимает предел очков командования на карте."},
        {L"Build infantry", L"Наймите пехоту против копейщиков."},
        {L"Build archer", L"Наймите лучников против пехоты."},
        {L"Build pikeman", L"Наймите копейщиков против конницы."},
        {L"Build cavalry", L"Наймите конницу против лучников."},
        {L"Build Hero units", L"Наймите героев в крепости: они усиливают армию."},
        {L"Disband units", L"Распустите часть отрядов, чтобы освободить очки командования."},
        {L"Demolish existing", L"Снесите старые постройки, чтобы освободить участки."},
        {L"Upgrade units", L"Улучшите отряды, чтобы они лучше били и держали удар."},
    };
    std::vector<std::wstring> out;
    for (const std::wstring& t : ScreenTextNow(L"")) {
        if (t.rfind(L"Fight battle in ", 0) == 0) continue;
        std::wstring said;
        for (const auto& k : kTips)
            if (t.rfind(k[0], 0) == 0) said = k[1];
        if (said.empty() && (t.rfind(L"Battle lost in ", 0) == 0 || t.rfind(L"You and an ally have ", 0) == 0 ||
                             t.rfind(L"Strengthen ", 0) == 0))
            said = t + L" Это делается кнопками карты: апостроф, затем список задач.";
        if (!said.empty() && std::find(out.begin(), out.end(), said) == out.end()) out.push_back(said);
    }
    return out;
}

// What a building can train, read without asking the game: the same checks as ReadSpawns.
int SpawnCount(uint32_t building) {
    uint32_t nugget = U32(building + 0x40);
    if (!Ptr(nugget) || (int)U32(building + 0x20) == -1) return 0;
    uint32_t tmpl = U32(nugget - 4), b = Ptr(tmpl) ? U32(tmpl + 8) : 0, e = Ptr(tmpl) ? U32(tmpl + 0xC) : 0;
    if (!Ptr(b) || e <= b || (e - b) % 0x58 || e - b > 0x58 * 64) return 0;
    return (int)((e - b) / 0x58);
}

std::string MyTemplate() {
    const Player* me = PlayerById(g_local);
    return me ? me->tmpl : std::string();
}

// Buildings you may put up, the ones the game's checklist asks for first, then the dearer ones.
std::vector<int> BuildChoices(const std::vector<std::wstring>& tips) {
    std::string me = MyTemplate();
    std::vector<int> rows;
    for (size_t i = 0; i < g_buildings.size(); ++i) {
        auto a = g_availableTo.find(g_buildings[i].name);
        if (a != g_availableTo.end() && a->second.count(me)) rows.push_back((int)i);
    }
    auto wanted = [&](int i) {
        std::string n = g_buildings[i].name;
        for (char& c : n) c = (char)tolower((unsigned char)c);
        for (const std::wstring& t : tips) {
            if (t.find(L"казармы") != std::wstring::npos && n.find("barrack") != std::string::npos) return 1;
            if (t.find(L"крепость") != std::wstring::npos && n.find("fort") != std::string::npos) return 1;
            if (t.find(L"оружейную") != std::wstring::npos && n.find("armo") != std::string::npos) return 1;
            if (t.find(L"ферму") != std::wstring::npos && n.find("farm") != std::string::npos) return 1;
        }
        return 0;
    };
    std::sort(rows.begin(), rows.end(), [&](int a, int b) {
        if (wanted(a) != wanted(b)) return wanted(a) > wanted(b);
        return g_buildings[a].cost > g_buildings[b].cost;
    });
    return rows;
}

bool Threatened(const Region& r);

// What was answered this turn: kind, army, region, building, other.
std::set<std::wstring> g_decided;
int g_decidedTurn = -1;
std::wstring QuestionKey(const Question& q) {
    wchar_t b[96];
    swprintf_s(b, L"%d %08X %08X %08X %08X", (int)q.kind, q.army, q.region, q.building, q.other);
    return b;
}
bool Decided(const Question& q) {
    if (g_decidedTurn != g_turn) { g_decided.clear(); g_decidedTurn = g_turn; }
    return g_decided.count(QuestionKey(q)) > 0;
}

// Enemy heroes marching into a region or standing next to it: their rough strength.
int FoeNear(const Region& r) {
    int foe = 0;
    for (const Army& a : g_armies) {
        if (!a.hero || a.leader.empty() || !Enemy(a.owner)) continue;
        const Region* g = GoalRegion(a);
        const Region* at = RegionAt(a.region);
        if ((g && g->r == r.r) || (at && std::find(at->links.begin(), at->links.end(), r.id) != at->links.end())) foe += Strength(a);
    }
    return foe;
}

// A notice the map holds the turn for (logic +0x160, checked by 0x6B4019: wait byte +0x25). Its
// title and text are UnicodeStrings at +8 and +0xC (0x900BCF), e.g. "REGION/SUBREGION UNIFIED!",
// "You have claimed all the territories of the subregion of East-mark." (live read 2026-11-28).
uint32_t NoticeNow(std::wstring& title, std::wstring& text) {
    uint32_t logic = U32(kTheLivingWorldLogic), n = Ptr(logic) ? U32(logic + 0x160) : 0;
    uint8_t wait = 0;
    if (!Ptr(n) || !SafeRead(n + 0x25, &wait, 1) || !wait) return 0;
    title = Unicode(U32(n + 8));
    text = Unicode(U32(n + 0xC));
    return n;
}

// Every question for this moment of the turn, most urgent first.
void Advise() {
    g_questions.clear();
    if (!Refresh()) return;
    if (g_phase == kPhaseBattles) {
        for (const std::wstring& name : g_battles)
            for (const Region& r : g_regions)
                if (r.name == name) {
                    Question q;
                    q.kind = kQBattle;
                    q.region = r.r;
                    int ours = PowerIn(r, true), theirs = PowerIn(r, false);
                    q.text = L"Битва в " + r.name + L". Ваших отрядов " + Units(ours) + L", чужих " + Units(theirs) + L"." +
                             (NavalWords(r).empty() ? L"" : L" Это " + NavalWords(r) + L".") + L" Как сражаться?";
                    q.why = L"Пока битва не решена, ход не идёт дальше." + Standing(r);
                    g_questions.push_back(q);
                }
    }
    {
        std::wstring title, text;
        if (uint32_t n = NoticeNow(title, text)) {
            Question q;
            q.kind = kQNotice;
            q.building = n;
            q.text = L"Сообщение игры: " + title + L" " + text;
            q.why = L"Пока сообщение не закрыто, игра не идёт дальше.";
            g_questions.push_back(q);
        }
    }
    // The game's checklist asks for these by name (lotr.str STRATEGICHUD:*ChecklistItem).
    auto regionNamed = [](const std::wstring& name) -> const Region* {
        for (const Region& r : g_regions)
            if (r.name == name) return &r;
        return nullptr;
    };
    for (const std::wstring& t : ScreenTextNow(L"")) {
        for (const wchar_t* head : {L"You and an ally have moved into ", L"You and an ally have won a battle in "}) {
            if (t.rfind(head, 0) != 0) continue;
            std::wstring rest = t.substr(wcslen(head));
            const Region* r = regionNamed(rest.substr(0, rest.find(L". Award ")));
            if (!r) continue;
            Question q;
            q.kind = kQAward;
            q.region = r->r;
            q.text = L"Вы с союзником вместе вошли в " + r->name + L". Кому отдать регион?";
            q.why = L"Регион достаётся одному игроку команды. Пока это не решено, ход не идёт дальше.";
            g_questions.push_back(q);
        }
        if (t.rfind(L"Battle lost in ", 0) == 0) {
            std::wstring rest = t.substr(15);  // "Battle lost in X. Retreat <army> from X."
            const Region* r = regionNamed(rest.substr(0, rest.find(L". Retreat ")));
            if (!r) continue;
            Question q;
            q.kind = kQRetreat;
            q.region = r->r;
            q.text = L"Битва в " + r->name + L" проиграна. Куда отступить?";
            q.why = t;
            g_questions.push_back(q);
        }
    }
    // Armies the game waits a retreat order for (logic +0x10C..+0x110, the local player's by owner
    // +0x54 from the object start, FUN_006B91C6; the HUD makes a "Battle lost in X. Retreat Y" line
    // of each, 0x9813EE). The order is an army move, which the game takes in phase 4.
    if (uint32_t logic = U32(kTheLivingWorldLogic); Ptr(logic)) {
        uint32_t b = U32(logic + 0x10C), e = U32(logic + 0x110);
        for (uint32_t q = b; Ptr(b) && q < e && q - b < 0x100; q += 4) {
            uint32_t obj = U32(q);
            if (!Ptr(obj) || (int)U32(obj + 0x54) != g_local) continue;
            const Army* a = ArmyByKey(obj + 4);
            if (!a) a = ArmyByKey(obj);
            const Region* r = a ? RegionAt(a->region) : nullptr;
            if (!a || !r) continue;
            bool have = false;
            for (const Question& x : g_questions) have |= x.kind == kQRetreat && x.region == r->r;
            if (have) continue;
            Question qq;
            qq.kind = kQRetreat;
            qq.army = a->a;
            qq.region = r->r;
            qq.text = (a->hero ? a->leader : L"Гарнизон") + L" проиграл битву в " + r->name + L". Куда отступить?";
            qq.why = L"Пока армия не отступила, игра не идёт дальше. Отступают в свой или союзный соседний регион.";
            g_questions.push_back(qq);
            LogLine(L"assist: retreat waits for " + a->leader + L" in " + r->name);
        }
    }
    if (g_phase == kPhaseOrders) {
        // Threats: one question per enemy hero army marching into your land or standing next to it,
        // about the weakest of your regions it can reach (where it marches, else the least held).
        for (const Army& e : g_armies) {
            if (!e.hero || e.leader.empty() || !Enemy(e.owner) || e.members == 0) continue;
            const Region* at = RegionAt(e.region);
            if (!at) continue;
            const Region* goal = GoalRegion(e);
            std::vector<const Region*> reach;
            if (goal && goal->owner == g_local) reach.push_back(goal);
            for (const std::string& id : at->links)
                if (const Region* n = RegionById(id))
                    if (n->owner == g_local && n != goal) reach.push_back(n);
            if (reach.empty()) continue;
            int foe = Strength(e);
            auto held = [&](const Region& r) {
                int f = PowerIn(r, true);
                for (const Army& a : g_armies) {
                    const Region* g = a.hero && a.owner >= 0 && Allied(a.owner, g_local) ? GoalRegion(a) : nullptr;
                    if (g && g->r == r.r) f += Strength(a);
                }
                return f;
            };
            const Region* target = reach[0];
            if (!(goal && goal->owner == g_local))
                for (const Region* r : reach)
                    if (held(*r) < held(*target)) target = r;
            if (held(*target) >= foe) continue;  // where it can go is held well enough
            std::wstring around;
            for (const Region* r : reach)
                if (r != goal) around += (around.empty() ? L"" : L", ") + r->name + L" (ваших " + std::to_wstring(held(*r)) + L")";
            Question q;
            q.kind = kQThreat;
            q.region = target->r;
            q.other = e.a;
            q.text = L"Угроза: " + e.leader + L" (" + OwnerWord(e.owner) + L"), отрядов " + Units(foe) + L", в " + at->name + L"." +
                     (goal && goal->owner == g_local ? L" Идёт в " + goal->name + L", ваших там " + std::to_wstring(held(*goal)) + L"." : L"") +
                     (around.empty() ? L"" : L" Рядом с вашими: " + around + L".") + L" Защитить " + target->name + L"?";
            q.why = L"Если враг войдёт, будет битва за регион. Защитить можно героем из соседнего региона или постройкой крепости.";
            g_questions.push_back(q);
        }
        // A hero alone where a garrison of yours stands: its units can join the hero.
        for (const Army& h : g_armies) {
            if (h.owner != g_local || !h.hero || h.leader.empty()) continue;
            for (const Army& g : g_armies) {
                if (g.owner != g_local || g.hero || g.region != h.region || g.leader.empty() || Members(g).empty()) continue;
                const Region* at = RegionAt(h.region);
                Question q;
                q.kind = kQJoin;
                q.army = h.a;
                q.other = g.a;
                q.region = h.region;
                q.text = h.leader + L" в " + (at ? at->name : L"регионе") + (Strength(h) <= 1 ? L" один" : L"") + L", а в гарнизоне: " + g.leader +
                         (g.units.empty() ? L"" : L", " + g.units) + L". Взять отряды к герою?";
                q.why = L"Герой с отрядами сильнее в бою и при захвате. Регион без гарнизона защищён хуже.";
                g_questions.push_back(q);
            }
        }
        // Each of your heroes: where to go.
        for (const Army& a : g_armies) {
            if (a.owner != g_local || !a.hero || a.leader.empty()) continue;
            const Region* at = RegionAt(a.region);
            if (!at) continue;
            Question q;
            q.kind = kQHero;
            q.army = a.a;
            q.region = at->r;
            q.text = a.leader + L" в " + at->name + L", отрядов " + Units(Strength(a));
            if (const Region* g = GoalRegion(a)) q.text += L", уже идёт в " + g->name;
            q.text += L". Куда идти?";
            q.why = L"Армия проходит один регион за ход. В ничейный регион входят без боя, если там нет гарнизона; во вражеский - с битвой.";
            g_questions.push_back(q);
        }
        std::vector<std::wstring> tips = GameTips();
        // Free plots in your regions, threatened ones first.
        int money = Treasury(g_local);
        std::vector<const Region*> build;
        for (const Region& r : g_regions) {
            if (r.owner != g_local || BuiltThisTurn(r.r)) continue;
            for (const Plot& p : r.plots)
                if (!p.building) { build.push_back(&r); break; }
        }
        std::stable_sort(build.begin(), build.end(), [](const Region* a, const Region* b) { return Threatened(*a) > Threatened(*b); });
        int cheapest = -1;
        for (int i : BuildChoices(tips))
            if (cheapest < 0 || g_buildings[i].cost < cheapest) cheapest = g_buildings[i].cost;
        if (!build.empty() && !(money >= 0 && cheapest >= 0 && money < cheapest)) {
            // One question for all of them: the answer picks the region, then the building.
            Question q;
            q.kind = kQBuild;
            q.text = L"Свободные участки в " + std::to_wstring(build.size()) + (build.size() == 1 ? L" регионе: " : L" регионах: ") + build[0]->name +
                     (build.size() > 1 ? L" и другие" : L"") + L". " + TreasuryWords() + L"Строить?";
            q.why = L"Постройки дают доход, отряды, защиту или очки командования. Строится несколько ходов.";
            g_questions.push_back(q);
        }
        // Buildings that train units and have an empty queue: one question, the answer picks one.
        int idle = 0;
        std::wstring first;
        for (const Region& r : g_regions) {
            if (r.owner != g_local) continue;
            for (const Plot& p : r.plots) {
                if (!p.building || !SpawnCount(p.building) || QueueLength(U32(p.building + 0x40)) > 0) continue;
                if (!idle++) first = r.name + L", " + BuildingOn(p.building);
            }
        }
        if (idle) {
            Question q;
            q.kind = kQTrain;
            int m10 = idle % 10, m100 = idle % 100;
            const wchar_t* word = m10 == 1 && m100 != 11 ? L" постройка никого не обучает: "
                                  : m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14) ? L" постройки никого не обучают: "
                                                                                       : L" построек никого не обучают: ";
            q.text = std::to_wstring(idle) + word + first +
                     (idle > 1 ? L" и другие" : L"") + L". Нанять отряд?";
            q.why = L"Нанятый отряд появляется в регионе через несколько ходов и встаёт в гарнизон.";
            g_questions.push_back(q);
        }
        for (const std::wstring& t : tips) {
            Question q;
            q.kind = kQTip;
            q.text = L"Совет игры: " + t;
            g_questions.push_back(q);
        }
    }
    // Questions answered this turn go after the others (the end of the turn stays last).
    // An award answered once is gone for the turn: the checklist line stays a while after the
    // game took the answer, and the award asked again was answered "Союзнику" by the second press (log
    // 2026-12-02 01:46:50-01:46:58: Old Brown Lands given to us, then to the ally).
    g_questions.erase(std::remove_if(g_questions.begin(), g_questions.end(),
                                     [](const Question& q) { return q.kind == kQAward && Decided(q); }),
                      g_questions.end());
    std::stable_partition(g_questions.begin(), g_questions.end(), [](const Question& q) { return !Decided(q); });
    Question end;
    end.kind = kQEnd;
    end.text = g_phase == kPhaseOrders ? L"Закончить ход?" : PhaseWords(g_phase).empty() ? L"Дальше?" : PhaseWords(g_phase) + L". Дальше?";
    end.why = L"Конец хода: армии идут, затем битвы.";
    g_questions.push_back(end);
    if (g_q >= (int)g_questions.size()) g_q = 0;
    LogLine(L"assist: " + std::to_wstring(g_questions.size()) + L" questions, phase " + std::to_wstring(g_phase));
}

bool Threatened(const Region& r) {
    int foe = 0;
    for (const Army& a : g_armies) {
        if (!a.hero || a.leader.empty() || !Enemy(a.owner)) continue;
        const Region* g = GoalRegion(a);
        if (g && g->r == r.r) { foe += Strength(a) + 1; continue; }  // marching in weighs more
        const Region* at = RegionAt(a.region);
        if (at && std::find(at->links.begin(), at->links.end(), r.id) != at->links.end()) foe += Strength(a);
    }
    // Friends already marching in (your or an ally's hero ordered there) hold it too.
    int friends = PowerIn(r, true);
    for (const Army& a : g_armies) {
        const Region* g = a.hero && a.owner >= 0 && Allied(a.owner, g_local) ? GoalRegion(a) : nullptr;
        if (g && g->r == r.r) friends += Strength(a) + 1;
    }
    return foe > 0 && foe > friends;
}

void AddMoveOptions(const Army& a, const Region& at) {
    int mine = Strength(a);
    for (const std::string& id : at.links) {
        const Region* n = RegionById(id);
        if (!n) continue;
        Option o;
        o.kind = kOptMove;
        o.army = a.a;
        o.region = n->r;
        int def = PowerIn(*n, false);
        if (n->owner < 0) {
            o.words = L"Занять ничей регион " + n->name + (def ? L", там гарнизон, отрядов " + Units(def) : L", там пусто");
            o.score = def ? (mine > def ? 70 : 15) : 100;
        } else if (Enemy(n->owner)) {
            o.words = L"Напасть на " + n->name + L" (" + OwnerWord(n->owner) + L"), у них " + Units(def) + L", у вас " + Units(mine);
            o.score = mine >= def * 3 / 2 + 1 ? 80 : mine > def ? 50 : 3;  // a weak attack below staying
        } else {
            bool danger = n->owner == g_local && Threatened(*n);
            o.words = (danger ? L"Защитить " : L"Перейти в ") + n->name + L" (" + OwnerWord(n->owner) + L")" + (danger ? L", ему грозит враг" : L"");
            o.score = danger ? 90 : 5;
        }
        if (std::wstring nv = NavalWords(*n); !nv.empty()) o.words += L", " + nv;
        o.about = RegionWords(*n) + L". " + n->about;
        g_options.push_back(o);
    }
    // Nothing to take next door: the nearest region to take, through your and your allies' land.
    bool target = std::any_of(g_options.begin(), g_options.end(), [](const Option& o) { return o.score >= 50; });
    if (!target) {
        std::vector<int> path = RouteTo(at, [](const Region& r) { return r.owner < 0 || Enemy(r.owner); });
        if (path.size() > 1) {
            const Region& goal = g_regions[path.back()];
            const Region& step = g_regions[path[0]];
            Option o;
            o.kind = kOptMove;
            o.army = a.a;
            o.region = step.r;
            o.words = L"В сторону " + goal.name + L" (" + OwnerWord(goal.owner) + L"): ходов " + std::to_wstring(path.size()) + L", первый шаг " + step.name;
            std::wstring way;
            for (int i : path) way += (way.empty() ? L"" : L", ") + g_regions[i].name;
            o.about = L"Путь: " + way + L".";
            o.score = 60;
            g_options.push_back(o);
        }
    }
    Option stay;
    const Region* going = GoalRegion(a);
    stay.kind = going ? kOptCancelMove : kOptSkip;
    stay.army = a.a;
    stay.words = L"Остаться в " + at.name + (going ? L", отменить поход в " + going->name : L"");
    stay.score = 6;  // above moving about inside your land, below any real target
    g_options.push_back(stay);
    std::stable_sort(g_options.begin(), g_options.end(), [](const Option& x, const Option& y) { return x.score > y.score; });
    if (g_options[0].score >= 50) g_options[0].words += L". Советую";
}

void AddBuildOptions(const Region& r) {
    int plot = -1;
    for (size_t i = 0; i < r.plots.size() && plot < 0; ++i)
        if (!r.plots[i].building) plot = (int)i;
    if (plot < 0) return;
    int money = Treasury(g_local);
    for (int i : BuildChoices(GameTips())) {
        const Building& b = g_buildings[i];
        if (money >= 0 && b.cost > money) continue;
        Option o;
        o.kind = kOptBuild;
        o.region = r.r;
        o.arg = i;
        o.plot = plot;
        o.words = (b.display.empty() ? Widen(b.name.c_str()) : b.display) + L", цена " + std::to_wstring(b.cost) + L", ходов " + std::to_wstring(b.turns);
        o.about = b.about;
        g_options.push_back(o);
    }
}

void OpenQuestion() {
    g_options.clear();
    g_opt = 0;
    if (!Refresh()) { Speak(L"Карта не прочитана", true); return; }
    const Question& q = g_questions[g_q];
    const Region* r = RegionAt(q.region);
    switch (q.kind) {
        case kQBattle: {
            if (!r) break;
            int ours = PowerIn(*r, true), theirs = PowerIn(*r, false);
            bool story = r->map.find(L"SP ") != std::wstring::npos;
            int methods[3] = {3, 1, 2};
            // Auto-resolve goes around the game's own window (no click opens it, 2026-11-28), and
            // after one the game's screen stopped following and a later real-time battle never
            // loaded (20:59). Real time first, auto-resolve never advised until that is understood.
            for (int m : methods) {
                Option o;
                o.kind = kOptBattle;
                o.region = r->r;
                o.arg = m;
                o.words = MethodWords(m);
                if (m == 1) {
                    o.words += L", рискованно";
                    o.about = L"Игра решает исход сама, по силе армий. Осторожно: однажды после автобоя игра не смогла загрузить следующую битву вручную, и партию пришлось бросить.";
                }
                if (m == 3) o.about = L"Загружается карта битвы, сражаетесь сами.";
                if (m == 2) o.about = L"Армия уходит, регион может достаться врагу.";
                g_options.push_back(o);
            }
            g_options[0].words += story ? L". В сюжетной битве советую вручную: автобой там может не сработать" : L". Советую";
            if (ours >= theirs * 3 / 2 + 1) g_options[0].words += L", у вас перевес";
            break;
        }
        case kQThreat: {
            if (!r) break;
            for (const Army& a : g_armies) {
                const Region* at = RegionAt(a.region);
                if (a.owner != g_local || !a.hero || !at || at->r == r->r) continue;
                if (std::find(at->links.begin(), at->links.end(), r->id) == at->links.end()) continue;
                Option o;
                o.kind = kOptMove;
                o.army = a.a;
                o.region = r->r;
                int foe = FoeNear(*r), with = Strength(a) + PowerIn(*r, true);
                o.words = L"Отправить на защиту " + a.leader + L" из " + at->name + L", отрядов " + Units(Strength(a)) +
                          (with < foe ? L". Рискованно: у врага " + Units(foe) : std::wstring(L". Сил хватит"));
                o.score = Strength(a);
                g_options.push_back(o);
            }
            std::stable_sort(g_options.begin(), g_options.end(), [](const Option& x, const Option& y) { return x.score > y.score; });
            bool free = std::any_of(r->plots.begin(), r->plots.end(), [](const Plot& p) { return !p.building; });
            if (free) {
                Option o;
                o.kind = kOptAsBuild;
                o.region = r->r;
                o.words = L"Построить здесь что-нибудь, например крепость";
                g_options.push_back(o);
            }
            Option skip;
            skip.words = L"Ничего не делать";
            g_options.push_back(skip);
            break;
        }
        case kQNotice: {
            Option o;
            o.kind = kOptCloseNotice;
            o.words = L"Понятно, закрыть";
            g_options.push_back(o);
            break;
        }
        case kQAward: {
            if (!r) break;
            for (const Player& pl : g_players) {
                if (!Allied(pl.id, g_local)) continue;
                Option o;
                o.kind = kOptAward;
                o.region = r->r;
                o.arg = pl.id;
                o.words = pl.id == g_local ? std::wstring(L"Себе") : L"Союзнику " + pl.name;
                g_options.push_back(o);
            }
            break;
        }
        case kQRetreat: {
            if (!r) break;
            for (const Army& a : g_armies) {
                if (a.owner != g_local || a.region != r->r || a.leader.empty()) continue;
                if (q.army && a.a != q.army) continue;  // the army the game named
                for (const std::string& id : r->links) {
                    const Region* n = RegionById(id);
                    if (!n || n->owner < 0 || !Allied(n->owner, g_local)) continue;
                    Option o;
                    o.kind = kOptMove;
                    o.army = a.a;
                    o.region = n->r;
                    o.words = a.leader + L" отходит в " + n->name + L" (" + OwnerWord(n->owner) + L")";
                    g_options.push_back(o);
                }
            }
            if (g_options.empty()) { Speak(L"Отступать некуда: рядом нет ваших или союзных регионов.", true); return; }
            break;
        }
        case kQJoin: {
            const Army* g = ArmyByKey(q.other);
            int n = g ? (int)Members(*g).size() : 0;
            if (!n) break;
            Option all;
            all.kind = kOptJoin;
            all.army = q.army;
            all.other = q.other;
            all.arg = n;
            all.words = L"Взять все отряды: " + std::to_wstring(n) + L". Советую";
            g_options.push_back(all);
            if (n > 1) {
                Option half = all;
                half.arg = n / 2;
                half.words = L"Взять половину: " + std::to_wstring(n / 2) + L", остальные держат регион";
                g_options.push_back(half);
            }
            Option no;
            no.words = L"Оставить гарнизон как есть";
            g_options.push_back(no);
            break;
        }
        case kQHero: {
            const Army* a = ArmyByKey(q.army);
            const Region* at = a ? RegionAt(a->region) : nullptr;
            if (a && at) AddMoveOptions(*a, *at);
            break;
        }
        case kQBuild: {
            std::vector<const Region*> build;
            for (const Region& x : g_regions) {
                if (x.owner != g_local) continue;
                int free = 0;
                for (const Plot& p : x.plots) free += !p.building;
                if (!free) continue;
                Option o;
                o.kind = kOptAsBuild;
                o.region = x.r;
                o.words = x.name + L", свободных участков " + std::to_wstring(free) + (Threatened(x) ? L", ему грозит враг" : L"");
                o.score = Threatened(x) ? 1 : 0;
                o.about = RegionWords(x) + L". " + x.about;
                g_options.push_back(o);
            }
            std::stable_sort(g_options.begin(), g_options.end(), [](const Option& x, const Option& y) { return x.score > y.score; });
            if (g_options.empty()) { Speak(L"Свободных участков нет.", true); return; }
            Option no;
            no.words = L"Не строить в этот ход";
            g_options.push_back(no);
            break;
        }
        case kQTrain: {
            if (!q.building) {
                for (const Region& x : g_regions) {
                    if (x.owner != g_local) continue;
                    for (const Plot& p : x.plots) {
                        if (!p.building || !SpawnCount(p.building) || QueueLength(U32(p.building + 0x40)) > 0) continue;
                        Option o;
                        o.kind = kOptAsTrain;
                        o.region = x.r;
                        o.other = p.building;
                        o.words = x.name + L": " + BuildingOn(p.building);
                        g_options.push_back(o);
                    }
                }
                if (g_options.empty()) { Speak(L"Все постройки уже обучают.", true); return; }
                Option no;
                no.words = L"Не нанимать в этот ход";
                g_options.push_back(no);
                break;
            }
            if (!ReadSpawns(q.building)) { Speak(L"Список найма не прочитан.", true); return; }
            for (size_t i = 0; i < g_spawns.size(); ++i) {
                if (!g_spawns[i].can) continue;
                Option o;
                o.kind = kOptQueue;
                o.arg = (int)i;
                o.words = SpawnWords(g_spawns[i]);
                o.about = g_spawns[i].about;
                g_options.push_back(o);
            }
            if (g_options.empty()) { Speak(L"Сейчас нанять нельзя: нет денег, очков командования или места в очереди.", true); return; }
            break;
        }
        case kQTip: {
            Option o;
            o.words = L"Понятно";
            g_options.push_back(o);
            break;
        }
        case kQEnd: {
            Option o;
            o.kind = kOptEndTurn;
            o.words = g_phase == kPhaseOrders ? L"Да, закончить ход" : L"Да, дальше";
            g_options.push_back(o);
            Option no;
            no.words = L"Ещё нет, к первому совету";
            no.arg = 1;
            g_options.push_back(no);
            break;
        }
    }
    if (g_options.empty()) { Speak(L"Вариантов нет.", true); return; }
    if (g_options.size() > 1 || q.kind != kQTip) {
        g_inOptions = true;
        Speak(L"Варианты: " + std::to_wstring(g_options.size()) + L". " + g_options[0].words + L", 1 из " + std::to_wstring(g_options.size()) +
                  L". PageDown: другие, End: выбрать, апостроф: назад.",
              true);
        return;
    }
    // A tip with only "Понятно": straight to the next question.
    g_q = (g_q + 1) % (int)g_questions.size();
    Speak(L"Следующий совет: " + g_questions[g_q].text, true);
}

void SayQuestion(bool interrupt) {
    if (g_questions.empty()) { Speak(L"Советов нет", interrupt); return; }
    Speak(g_questions[g_q].text + L" " + std::to_wstring(g_q + 1) + L" из " + std::to_wstring(g_questions.size()), interrupt);
}

void SayOption() {
    if (g_options.empty()) return;
    Speak(g_options[g_opt].words + L", " + std::to_wstring(g_opt + 1) + L" из " + std::to_wstring(g_options.size()), true);
}

// Carries out the chosen answer with the map's own calls, then asks the next question.
void Answer() {
    Option o = g_options[g_opt];
    g_inOptions = false;
    if (!Refresh()) { Speak(L"Карта не прочитана", true); return; }
    const Region* r = RegionAt(o.region);
    LogLine(L"assist: answer " + o.words);
    switch (o.kind) {
        case kOptMove: {
            if (!r || !ArmyByKey(o.army)) { Speak(L"Армии или региона уже нет", true); return; }
            g_moving = o.army;
            g_goals = {RegionIndex(*r)};
            g_goal = 0;
            SendMove();
            break;
        }
        case kOptBuild:
            if (!r) return;
            g_choiceRegion = r->r;
            g_rows = {o.arg};
            g_row = 0;
            g_plot = o.plot;
            Build();
            break;
        case kOptQueue:
            g_rows.clear();
            for (size_t i = 0; i < g_spawns.size(); ++i) g_rows.push_back((int)i);
            g_row = o.arg;
            QueueUnit();
            g_choice = kNoChoice;
            Speak(TreasuryWords(), false);
            break;
        case kOptBattle:
            if (r) SendBattle(*r, o.arg);
            g_adviseAt = GetTickCount() + 3000;
            return;
        case kOptEndTurn:
            EndTurnNow();
            return;  // the next phase asks again by itself
        case kOptAsBuild:
            g_options.clear();
            g_opt = 0;
            if (r) AddBuildOptions(*r);
            if (g_options.empty()) { Speak(L"Строить нечего: не хватает денег.", true); return; }
            g_inOptions = true;
            Speak(L"Что строить в " + (r ? r->name : std::wstring()) + L"? " + g_options[0].words + L", 1 из " + std::to_wstring(g_options.size()), true);
            return;
        case kOptCancelMove: {
            const Army* a = ArmyByKey(o.army);
            if (!a) { Speak(L"Армии уже нет", true); return; }
            std::wstring who = a->leader;
            bool sent = SendInts(0x6A9, {a->id});
            Refresh();
            const Army* now = ArmyByKey(o.army);
            bool stays = now && !GoalRegion(*now);
            LogLine(L"assist: cancel march of " + who + (stays ? L": stays" : L": still marching"));
            Speak(sent && stays ? who + L" остаётся на месте" : std::wstring(L"Игра не отменила поход"), true);
            break;
        }
        case kOptJoin: {
            const Army *h = ArmyByKey(o.army), *g = ArmyByKey(o.other);
            if (!h || !g) { Speak(L"Армии уже нет", true); return; }
            std::wstring who = h->leader;
            std::vector<int> ids = Members(*g);
            ids.resize((std::min)((size_t)o.arg, ids.size()));
            std::vector<int> args{g->id, (int)ids.size()};
            args.insert(args.end(), ids.begin(), ids.end());
            args.push_back(h->id);
            args.push_back(0);
            size_t before = Members(*h).size();
            bool sent = SendInts(0x6AF, args);
            Refresh();
            const Army* now = ArmyByKey(o.army);
            size_t after = now ? Members(*now).size() : 0;
            LogLine(L"assist: join " + std::to_wstring(ids.size()) + L" units to " + who + L": members " + std::to_wstring(before) + L" -> " +
                    std::to_wstring(after));
            if (sent && now && after > before)
                Speak(L"Отряды присоединились. У " + who + L" теперь отрядов " + std::to_wstring(after - 1) + L", вместе с героем " +
                          std::to_wstring(after) + L".",
                      true);
            else
                Speak(L"Игра не приняла: не хватает очков командования, или так нельзя в эту фазу.", true);
            break;
        }
        case kOptAsTrain: {
            g_options.clear();
            g_opt = 0;
            if (!ReadSpawns(o.other)) { Speak(L"Список найма не прочитан.", true); return; }
            for (size_t i = 0; i < g_spawns.size(); ++i) {
                if (!g_spawns[i].can) continue;
                Option u;
                u.kind = kOptQueue;
                u.arg = (int)i;
                u.words = SpawnWords(g_spawns[i]);
                u.about = g_spawns[i].about;
                g_options.push_back(u);
            }
            if (g_options.empty()) { Speak(L"Сейчас нанять нельзя: нет денег, очков командования или места в очереди.", true); return; }
            g_inOptions = true;
            Speak(L"Кого нанять: " + o.words + L"? " + g_options[0].words + L", 1 из " + std::to_wstring(g_options.size()), true);
            return;
        }
        case kOptCloseNotice: {
            int r2 = WotrCloseMessageBox();
            Sleep(300);
            std::wstring t1, t2;
            bool still = NoticeNow(t1, t2) != 0;
            Speak(r2 == 1 && !still ? std::wstring(L"Закрыто") : L"Сообщение не закрылось, код " + std::to_wstring(r2), true);
            break;
        }
        case kOptAward: {
            if (!r) return;
            bool sent = SendInts(0x6B7, {r->index, o.arg});
            Speak(sent ? r->name + L" отдан: " + o.words : std::wstring(L"Команда не прошла"), true);
            break;
        }
        case kOptSkip:
            if (o.arg == 1) { g_q = 0; SayQuestion(true); return; }
            Speak(L"Пропущено", true);
            break;
    }
    // Ask again and go on past the answered question (a hero stays listed, "уже идёт в ...";
    // a plot or a queue filled drops its question, and the next one takes its place).
    int at = g_q;
    Question done = g_questions[at];
    Decided(done);
    if (!((done.kind == kQBuild || done.kind == kQTrain) && o.kind != kOptSkip)) g_decided.insert(QuestionKey(done));
    Advise();
    if (g_questions.empty()) return;
    // The answered question went to the end: the next one stands where it stood.
    g_q = (std::min)(at, (int)g_questions.size() - 1);
    if (!g_questions.empty()) Speak(L"Дальше: " + g_questions[g_q].text + L" " + std::to_wstring(g_q + 1) + L" из " + std::to_wstring(g_questions.size()), false);
}

void AssistOn(bool on) {
    g_assist = on;
    g_inOptions = false;
    g_choice = kNoChoice;
    g_moving = 0;
    LogLine(on ? L"assist: on" : L"assist: off");
    if (!on) { Speak(L"Помощник выключен. Обычные списки карты.", true); return; }
    g_q = 0;
    Advise();
    Speak(L"Помощник включён. Советов " + std::to_wstring(g_questions.size()) +
              L". PageDown: следующий, End: ответить, Home: повторить, Shift+Home: почему, запятая: выключить.",
          true);
    SayQuestion(false);
}

// After a phase change the assistant speaks its first question by itself.
void AssistTick() {
    static uint32_t lastNotice = 0;
    std::wstring title, text;
    uint32_t n = NoticeNow(title, text);
    if (n && n != lastNotice) {
        LogLine(L"assist: notice " + title + L" | " + text);
        Speak(L"Сообщение игры: " + title + L" " + text + (g_assist ? L" Помощник: первый совет закроет его." : L" Запятая: помощник, он закроет сообщение."), false);
        if (g_assist) { g_q = 0; g_inOptions = false; Advise(); }
    }
    lastNotice = n;
    if (!g_adviseAt || GetTickCount() < g_adviseAt) return;
    g_adviseAt = 0;
    if (!g_assist || !WotrActiveNow()) return;
    g_q = 0;
    g_inOptions = false;
    Advise();
    if (g_questions.size() <= 1 && g_phase != kPhaseOrders) return;  // nothing but "дальше"
    Speak(L"Помощник: советов " + std::to_wstring(g_questions.size()) + L". " + g_questions[0].text, false);
}

// The assistant's keys; true when the key was its own.
bool AssistKeys() {
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (Pressed(VK_OEM_COMMA) && !ctrl) { AssistOn(!g_assist); return true; }
    if (!g_assist || ctrl) return false;
    // Shift+End stays the map's summary.
    if (shift && (GetAsyncKeyState(VK_END) & 0x8000)) return false;
    if (Pressed(VK_OEM_7)) {
        if (g_inOptions) { g_inOptions = false; Speak(L"Назад к советам", true); SayQuestion(false); }
        else AssistOn(false);
        return true;
    }
    bool next = Pressed(VK_NEXT), prev = Pressed(VK_PRIOR), home = Pressed(VK_HOME), end = Pressed(VK_END);
    if (!next && !prev && !home && !end) return true;
    if (g_questions.empty()) Advise();
    if (g_questions.empty()) { Speak(L"Карта не прочитана", true); return true; }
    int step = next ? 1 : -1;
    if (g_inOptions) {
        int n = (int)g_options.size();
        if (next || prev) { g_opt = (g_opt + step + n) % n; SayOption(); }
        else if (home && shift) Speak(g_options[g_opt].about.empty() ? L"Подробностей нет" : g_options[g_opt].about, true);
        else if (home) SayOption();
        else if (end) Answer();
        return true;
    }
    int n = (int)g_questions.size();
    if (next || prev) { g_q = (g_q + step + n) % n; SayQuestion(true); }
    else if (home && shift) Speak(g_questions[g_q].why.empty() ? L"Пояснений нет" : g_questions[g_q].why, true);
    else if (home) { Advise(); SayQuestion(true); }
    else if (end) OpenQuestion();
    return true;
}

void Poll() {
    static DWORD last = 0;
    if (GetTickCount() - last < 300) return;
    last = GetTickCount();
    bool map = false, dialog = false;
    uintptr_t screen = 0;
    std::string name;
    int count = 0;
    TopScreen(screen, name, count);
    if (!MenuInBattle()) {
        std::vector<HudButton> hud;
        MenuHudButtons(hud);
        for (const HudButton& b : hud) {
            if (b.path.find("main.globe") != std::string::npos || b.path.find("main.endTurn") != std::string::npos) map = true;
            else if (DialogPath(b.path)) dialog = true;
            else if (b.path.find(".main.") == std::string::npos && g_onMap && g_otherPaths.insert(b.path).second && g_otherPaths.size() < 300)
                LogLine(L"wotr: other button " + Widen(b.path.c_str()));
        }
    }
    // The list is empty for a moment when a screen closes: that is not leaving the map.
    if (map) g_gone = 0;
    else if (g_onMap && ++g_gone < 4) map = true;
    if (map && !g_onMap) {
        LogLine(L"wotr: strategic map");
        g_mapShell = count;
        g_buttons = false;
        g_moving = 0;
        g_choice = kNoChoice;
        if (!g_said && Refresh()) {
            g_said = true;
            BuildView();
            LogLine(L"wotr: scenario " + g_scenario + L", " + std::to_wstring(g_regions.size()) + L" regions, " +
                    std::to_wstring(g_armies.size()) + L" armies, " + std::to_wstring(g_players.size()) + L" players, local " +
                    std::to_wstring(g_local));
            for (const Player& pl : g_players)
                LogLine(L"wotr: player " + std::to_wstring(pl.id) + L" " + pl.name + L" team " + std::to_wstring(pl.team));
            int regions = 0;
            for (const Region& r : g_regions) regions += r.owner == g_local;
            Baseline();
            Speak(L"Глобальная карта. Ваших регионов " + std::to_wstring(regions) + L". " + TreasuryWords() +
                      L"PageDown: список. Ctrl+PageDown: другой список. End: на герое поход, на своём регионе стройка, на чужом атака. "
                      L"Shift+Home: подробно о регионе. Shift+End: сводка. Ctrl+End: конец хода. Запятая: помощник с советами.",
                  true);
        }
    } else if (!map && g_onMap) {
        LogLine(L"wotr: left the map");
        // A battle phase left for the battle map: its pending battles are being fought now.
        if (g_phase == kPhaseBattles && !g_battles.empty()) {
            if (g_foughtTurn != g_turn) g_fought.clear();
            g_foughtTurn = g_turn;
            for (const std::wstring& b : g_battles) g_fought.insert(b);
        }
        g_said = count > g_mapShell;  // a screen over the map; a battle or the menu starts anew
    }
    if (map && count > g_mapShell) dialog = true;
    if (dialog != g_dialog && map) LogLine(dialog ? L"wotr: dialog, menu keys on" : L"wotr: dialog gone");
    g_onMap = map;
    g_dialog = dialog && map;
    if (g_onMap) { WatchTurn(); WatchBattles(); AssistTick(); }
    MenuSetWorldMap(g_onMap);
    MenuSetQuiet(g_onMap && !g_buttons && !g_dialog);
}

}  // namespace

// Who may build what is read from the mod's INI: AvailableTo = PlayerMen PlayerRohan ...
void WotrInit(const std::wstring& modFolder) {
    std::ifstream f(modFolder + L"\\data\\ini\\livingworldbuildings.ini");
    std::string line, current;
    while (std::getline(f, line)) {
        std::stringstream in(line);
        std::string a, b;
        in >> a;
        if (a == "LivingWorldBuilding") in >> current;
        else if (a == "AvailableTo" && in >> b && b == "=")
            for (std::string who; in >> who && who[0] != ';' && who[0] != '/';) g_availableTo[current].insert(who);
    }
    LogLine(L"wotr: " + std::to_wstring(g_availableTo.size()) + L" buildings with AvailableTo");
    {
        std::ifstream u(modFolder + L"\\data\\ini\\campaigns\\common\\livingworldbuildableunits.inc");
        std::string army, thing;
        int qty = 1;
        // A template listed twice in one army is charged once: RohanArcherArmy holds two entries of
        // RohanArcherNewHordeLWM (500 each), the mod said 1000 and the treasury fell by 500 (890 -> 390, log
        // 2026-12-02 01:49:21). HYPOTHESIS for armies of two different templates (summed, as before).
        std::set<std::string> seen;
        auto flush = [&] {
            if (army.empty() || thing.empty()) return;
            const ObjectInfo* o = ObjectsDbFind(thing);
            if (o && o->buildCost >= 0 && seen.insert(army + "|" + thing).second) g_armyCost[army] += o->buildCost * (qty > 0 ? qty : 1);
            thing.clear();
            qty = 1;
        };
        for (std::string l; std::getline(u, l);) {
            size_t c = l.find(';');
            if (c != std::string::npos) l.resize(c);
            std::stringstream in(l);
            std::string k, eq, v;
            in >> k >> eq >> v;
            if (k == "LivingWorldPlayerArmy") { flush(); army.clear(); }
            else if (k == "Name" && eq == "=") army = v;
            else if (k == "ThingTemplate" && eq == "=") { flush(); thing = v; }
            else if (k == "Quantity" && eq == "=") qty = atoi(v.c_str());
            else if (k == "End") flush();
        }
        flush();
        LogLine(L"wotr: " + std::to_wstring(g_armyCost.size()) + L" hire prices");
    }
    DevRegister("peek", L"<hex address> [words]: dwords of game memory (default 16)", [](const std::wstring& a) {
        std::wstringstream in(a);
        uint32_t at = 0;
        int n = 16;
        in >> std::hex >> at >> std::dec >> n;
        n = (std::max)(1, (std::min)(n, 256));
        std::wstring out;
        for (int i = 0; i < n; ++i) {
            uint32_t v = 0;
            bool ok = SafeReadU32(at + i * 4, v);
            wchar_t b[40];
            swprintf_s(b, L"%s+%02X %08X", i % 4 ? L" " : (i ? L"\n" : L""), i * 4, ok ? v : 0xDEADDEAD);
            out += b;
        }
        return out + L"\n";
    });
    DevRegister("lw", L"<hex message> ints...: sends a strategic message of integers (0x6A5..0x6C0)", [](const std::wstring& a) {
        std::wstringstream in(a);
        int msg = 0;
        in >> std::hex >> msg >> std::dec;
        std::vector<int> args;
        for (int v; in >> v;) args.push_back(v);
        return std::wstring(SendInts(msg, args) ? L"sent" : L"refused") + L"\n";
    });
    DevRegister("members", L"<hex +4 army pointer>: its member ids", [](const std::wstring& a) {
        std::wstringstream in(a);
        uint32_t p = 0;
        in >> std::hex >> p;
        Army x;
        x.a = p;
        std::wstring out;
        for (int id : Members(x)) out += std::to_wstring(id) + L" ";
        return out + L"\n";
    });
    DevRegister("texts", L"[prefix]: the texts on the game's screen now (ScreenTextNow)", [](const std::wstring& a) {
        std::wstring out;
        for (const std::wstring& t : ScreenTextNow(a.c_str())) out += t + L"\n";
        return out.empty() ? std::wstring(L"none") + L"\n" : out;
    });
    DevRegister("regions", L"regions: name, owner, neighbours", [](const std::wstring&) {
        if (!Refresh()) return std::wstring(L"map not read")+L"\n";
        std::wstring out;
        for (const Region& r : g_regions) {
            out += r.name + L" [" + OwnerWord(r.owner) + L"]:";
            for (const std::string& id : r.links)
                if (const Region* n = RegionById(id)) out += L" " + n->name + L" (" + OwnerWord(n->owner) + L");";
            out += L"\n";
        }
        return out;
    });
    DevRegister("armies", L"armies on the strategic map: +4 pointer, id, owner, region, summary", [](const std::wstring& a) {
        if (!Refresh()) return std::wstring(L"map not read\n");
        std::wstring out;
        for (const Army& x : g_armies) {
            if (a != L"all" && x.owner != g_local) continue;
            const Region* r = RegionAt(x.region);
            wchar_t b[80];
            swprintf_s(b, L"%08X id %d owner %d members %d ", x.a, x.id, x.owner, x.members);
            out += b + (r ? r->name : L"?") + L": " + x.leader + L" | " + x.units + L"\n";
        }
        return out;
    });
}

void WotrDataInit(const std::wstring& dataDir) {
    std::ifstream f(dataDir + L"\\naval.txt");
    for (std::string l; std::getline(f, l);) {
        if (l.empty() || l[0] == '#') continue;
        std::vector<std::string> part;
        std::stringstream in(l);
        for (std::string x; std::getline(in, x, '|');) part.push_back(x);
        if (part.size() < 5) continue;
        Naval n;
        n.ports = atoi(part[1].c_str());
        n.flags = atoi(part[2].c_str());
        n.ships = atoi(part[3].c_str());
        n.what = Widen(part[4].c_str());
        g_naval[Widen(part[0].c_str())] = n;
    }
    LogLine(L"wotr: " + std::to_wstring(g_naval.size()) + L" naval battle maps");
}

bool WotrActive() { return g_onMap && !g_buttons && !g_dialog; }

void WotrKeys(bool gameFocused) {
    static const int keys[] = {VK_OEM_7, VK_NEXT, VK_PRIOR, VK_HOME, VK_END, VK_OEM_COMMA};
    Poll();
    if (!gameFocused || !g_onMap) {
        for (int vk : keys) g_keyDown[vk] = false;
        return;
    }
    if (WotrActive() && AssistKeys()) return;
    if (Pressed(VK_OEM_7) && !g_dialog) {
        if (g_moving) { g_moving = 0; Speak(L"Отмена", true); return; }
        if (g_choice == kBuildings || g_choice == kUnits) {
            if (const Region* r = ChoiceRegion()) OpenPlots(*r);
            else g_choice = kNoChoice;
            return;
        }
        if (g_choice != kNoChoice) { g_choice = kNoChoice; Speak(L"Назад к списку", true); return; }
        g_buttons = !g_buttons;
        LogLine(g_buttons ? L"wotr: palantir buttons" : L"wotr: map keys");
        MenuSetQuiet(!g_buttons);
        Speak(g_buttons ? L"Кнопки карты. Вверх и вниз, Enter нажимает." : L"Карта.", true);
        return;
    }
    if (!WotrActive()) return;
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool next = Pressed(VK_NEXT), prev = Pressed(VK_PRIOR), home = Pressed(VK_HOME), end = Pressed(VK_END);
    if (!next && !prev && !home && !end) return;
    if (!Refresh()) { Speak(L"Карта не прочитана", true); return; }
    int step = next ? 1 : -1;
    if (g_moving) {
        int n = (int)g_goals.size();
        if (next || prev) g_goal = (g_goal + step + n) % n;
        const Region& goal = g_regions[g_goals[g_goal]];
        if (next || prev || (home && !shift)) Speak(RegionWords(goal) + L", " + std::to_wstring(g_goal + 1) + L" из " + std::to_wstring(n), true);
        else if (home) SayDetails(goal);
        else if (end) SendMove();
        return;
    }
    if (g_choice != kNoChoice) {
        const Region* r = ChoiceRegion();
        int n = (int)g_rows.size();
        if (!r || !n) { g_choice = kNoChoice; return; }
        if (g_choice == kPlots) {  // the refresh re-read the plots: same regions, same order
            if (g_row >= (int)r->plots.size()) g_row = 0;
        }
        if (next || prev) { g_row = (g_row + step + n) % n; SayChoice(true); }
        else if (home && shift && g_choice == kBuildings) {
            const Building& b = g_buildings[g_rows[g_row]];
            Speak(b.about.empty() ? L"нет описания" : b.about, true);
        } else if (home && shift && g_choice == kUnits) {
            const Spawn& s = g_spawns[g_rows[g_row]];
            Speak(s.about.empty() ? L"нет описания" : s.about, true);
        } else if (home) SayChoice(true);
        else if (end && g_choice == kBattle) SendBattle(*r, g_rows[g_row]);
        else if (end && g_choice == kUnits) QueueUnit();
        else if (end && g_choice == kAttackers) {
            AttackWith(g_armies[g_rows[g_row]], *r);
            g_choice = kNoChoice;
            SendMove();
        } else if (end && g_choice == kPlots) {
            const Plot& p = r->plots[g_rows[g_row]];
            if (p.building) OpenUnits(p.building);
            else OpenBuildings(g_rows[g_row]);
        } else if (end) Build();
        return;
    }
    if (ctrl && shift && end) {
        BuildView();
        if (const Region* r = g_entries.empty() ? nullptr : EntryRegion()) CameraOn(*r, true);
        return;
    }
    if (ctrl && end) { EndTurn(); return; }
    if (shift && end) { SayStatus(); return; }
    if (ctrl && (next || prev)) {
        g_view = (g_view + step + kViewCount) % kViewCount;
        g_pos = 0;
        BuildView();
        // An interrupting line clears what is still queued: the entry must not cut the list's name.
        Speak(std::wstring(kViews[g_view]) + L", " + std::to_wstring(g_entries.size()), true);
        if (!g_entries.empty()) SayEntry(false);
        return;
    }
    BuildView();
    int n = (int)g_entries.size();
    if (!n) { SayEntry(); return; }
    if (next || prev) {
        g_pos = (g_pos + step + n) % n;
        SayEntry();
        return;
    }
    const Region* r = EntryRegion();
    if (home) {
        if (ctrl) { if (r) CameraOn(*r, false); }
        else if (shift) { if (r) SayDetails(*r); }
        else SayEntry();
        return;
    }
    const Entry& e = g_entries[g_pos];
    if (r && g_phase == kPhaseBattles && InBattle(*r)) { OpenBattle(*r); return; }
    if (g_phase != kPhaseOrders && (e.army || (r && r->owner != g_local))) {
        Speak(L"Сейчас приказы не принимаются. Ctrl+End: дальше.", true);
        return;
    }
    // Your hero: where it goes. Another player's army: an attack on the region it stands in.
    if (e.army && g_armies[e.index].hero && g_armies[e.index].owner == g_local) { StartMove(g_armies[e.index]); return; }
    if (!r) return;
    if (r->owner == g_local) { OpenPlots(*r); return; }
    // A foreign region: who can go there.
    g_rows = ArmiesNear(*r);
    if (g_rows.empty()) {
        Speak(L"Рядом с " + r->name + L" нет ваших героев. Сюда идут только из соседнего региона.", true);
        return;
    }
    g_choiceRegion = r->r;
    g_choice = kAttackers;
    g_row = 0;
    Speak(L"Кто идёт на " + r->name + L"? PageDown: герои рядом, End: отправить, апостроф: отмена.", true);
    SayChoice(false);
}
