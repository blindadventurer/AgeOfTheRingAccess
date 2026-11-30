#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "commands.h"
#include "gamethread.h"
#include "log.h"
#include "menu.h"
#include "objects_db.h"
#include "scanner.h"
#include "speech.h"
#include "tactics.h"
#include "wotr.h"

namespace {

constexpr float kAlert = 700.f;      // 70 m from an own object: an enemy is coming
constexpr float kLeave = 1050.f;     // 105 m: it went away and may be told of again
constexpr float kGroup = 400.f;      // 40 m: one group in a report
constexpr float kSummary = 1500.f;   // 150 m: the summary and the target roles
constexpr DWORD kReportGap = 6000;   // a new report at most every 6 s

enum Role { kHero, kSiege, kMonster, kHorseArcher, kCavalry, kPike, kArcher, kInfantry, kOther, kRoles };
// Genitive plural after "N отрядов" for the troops; the plain words for the summary's headings.
const wchar_t* kOf[kRoles] = {L"героев", L"осадных машин", L"монстров", L"конных лучников", L"конницы", L"копейщиков",
                              L"лучников", L"пехоты", L"прочих"};
const wchar_t* kHeading[kRoles] = {L"герои", L"осадные машины", L"монстры", L"конные лучники", L"конница", L"копейщики",
                                   L"лучники", L"пехота", L"прочие"};

bool g_auto = true;
DWORD g_lastReport = 0;
std::set<uint32_t> g_told;  // enemies already reported and still near
int g_role = -1;            // chosen target role, -1: any
uint32_t g_armedTarget = 0; // cavalry on pikes: the target of the first press
DWORD g_armedAt = 0;
bool g_keyDown[256] = {};

bool Pressed(int vk) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool edge = down && !g_keyDown[vk];
    g_keyDown[vk] = down;
    return edge;
}

// -1: no fighting unit (a sheep, a sign), else its role.
int RoleOf(const std::string& tmpl) {
    const ObjectInfo* info = ObjectsDbFind(tmpl);
    if (!info) return kOther;
    if (info->Has("HERO")) return kHero;
    if (info->Has("SIEGEENGINE")) return kSiege;
    if (info->Has("MONSTER") || info->Has("BIG_MONSTER") || info->Has("TROLL") || info->Has("HORDE_MONSTER")) return kMonster;
    if (info->Has("CAVALRY")) return info->Has("ARCHER") ? kHorseArcher : kCavalry;
    if (info->Has("PIKE")) return kPike;
    if (info->Has("ARCHER")) return kArcher;
    if (info->Has("INFANTRY")) return kInfantry;
    return info->Has("CAN_ATTACK") ? kOther : -1;
}

bool Named(int role) { return role == kHero || role == kSiege || role == kMonster; }

std::wstring Troops(int n) {
    int d = n % 10, h = n % 100;
    const wchar_t* w = (d == 1 && h != 11) ? L"отряд" : (d >= 2 && d <= 4 && (h < 12 || h > 14)) ? L"отряда" : L"отрядов";
    return std::to_wstring(n) + L" " + w;
}

float Dist(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

struct Foe {
    const TacticalUnit* u;
    int role;
};

// "3 отряда копейщиков, 1 отряд конницы, монстры: Cave Troll 2, герои: Gothmog"
std::wstring Composition(const std::vector<Foe>& foes) {
    std::map<int, int> troops;
    std::map<int, std::map<std::wstring, int>> named;
    for (const Foe& f : foes) {
        if (Named(f.role)) ++named[f.role][f.u->name];
        else ++troops[f.role];
    }
    std::wstring out;
    auto add = [&out](const std::wstring& part) { out += (out.empty() ? L"" : L", ") + part; };
    for (int r : {kHero, kMonster, kSiege}) {
        auto it = named.find(r);
        if (it == named.end()) continue;
        std::wstring names;
        for (const auto& kv : it->second)
            names += (names.empty() ? L"" : L", ") + kv.first + (kv.second > 1 ? L" " + std::to_wstring(kv.second) : L"");
        add(std::wstring(kHeading[r]) + L": " + names);
    }
    for (int r : {kCavalry, kHorseArcher, kPike, kArcher, kInfantry, kOther}) {
        auto it = troops.find(r);
        if (it != troops.end()) add(Troops(it->second) + L" " + kOf[r]);
    }
    return out;
}

struct Picture {
    std::vector<TacticalUnit> all;
    std::vector<const TacticalUnit*> own;
    std::vector<Foe> foes;  // seen, fighting
};

Picture Look() {
    Picture p;
    p.all = ScannerTactical();
    for (const TacticalUnit& u : p.all) {
        if (!u.enemy) { p.own.push_back(&u); continue; }
        if (!u.seen) continue;
        int role = RoleOf(u.tmpl);
        if (role >= 0) p.foes.push_back({&u, role});
    }
    return p;
}

const TacticalUnit* NearestOwn(const Picture& p, float x, float y, float& d) {
    const TacticalUnit* best = nullptr;
    d = 1e9f;
    for (const TacticalUnit* o : p.own) {
        float k = Dist(o->x, o->y, x, y);
        if (k < d) d = k, best = o;
    }
    return best;
}

// Where distances are measured from: the first selected unit, else none (each enemy from the
// own object nearest to it).
bool Reference(float& x, float& y) {
    std::vector<uint32_t> sel = ScannerSelection();
    float z;
    for (uint32_t o : sel)
        if (ScannerPosition(o, x, y, z)) return true;
    return false;
}

std::wstring Where(float fromX, float fromY, float x, float y) {
    return ScannerMetres(Dist(fromX, fromY, x, y)) + L", " + ScannerDirection(x - fromX, y - fromY);
}

void AutoReport() {
    DWORD now = GetTickCount();
    Picture p = Look();
    if (p.own.empty()) return;
    std::vector<std::pair<float, const Foe*>> coming;
    std::set<uint32_t> nearby;
    for (const Foe& f : p.foes) {
        float d;
        NearestOwn(p, f.u->x, f.u->y, d);
        if (d < kLeave) nearby.insert(f.u->addr);
        if (d < kAlert && !g_told.count(f.u->addr)) coming.push_back({d, &f});
    }
    // Forget who went away (or died), so a second approach is told of again.
    for (auto it = g_told.begin(); it != g_told.end();) it = nearby.count(*it) ? std::next(it) : g_told.erase(it);
    if (coming.empty() || now - g_lastReport < kReportGap) return;
    std::sort(coming.begin(), coming.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const Foe* seed = coming[0].second;
    std::vector<Foe> group;
    int others = 0;
    for (const auto& c : coming) {
        if (Dist(c.second->u->x, c.second->u->y, seed->u->x, seed->u->y) < kGroup) group.push_back(*c.second);
        else ++others;
        g_told.insert(c.second->u->addr);
    }
    float d;
    const TacticalUnit* at = NearestOwn(p, seed->u->x, seed->u->y, d);
    std::wstring t = L"Враги у " + at->name + L", " + Where(at->x, at->y, seed->u->x, seed->u->y) + L": " + Composition(group) + L".";
    if (others) t += L" И ещё " + Troops(others) + L" в других местах.";
    g_lastReport = now;
    Speak(t, false);
    LogLine(L"tactics: report (" + std::to_wstring(p.foes.size()) + L" enemies seen of " +
            std::to_wstring(std::count_if(p.all.begin(), p.all.end(), [](const TacticalUnit& u) { return u.enemy; })) +
            L") -> " + t);
}

// Seen enemies within 150 m of the reference (else of any own object), by role.
std::map<int, std::vector<std::pair<float, const Foe*>>> Around(const Picture& p, bool& fromSelection, float& rx, float& ry) {
    fromSelection = Reference(rx, ry);
    std::map<int, std::vector<std::pair<float, const Foe*>>> by;
    for (const Foe& f : p.foes) {
        float d;
        if (fromSelection) d = Dist(rx, ry, f.u->x, f.u->y);
        else NearestOwn(p, f.u->x, f.u->y, d);
        if (d < kSummary) by[f.role].push_back({d, &f});
    }
    for (auto& kv : by)
        std::sort(kv.second.begin(), kv.second.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return by;
}

// How far and where the enemy is, from the reference or from the own object nearest to it.
std::wstring Place(const Picture& p, bool fromSelection, float rx, float ry, const TacticalUnit* u) {
    if (fromSelection) return Where(rx, ry, u->x, u->y);
    float d;
    const TacticalUnit* at = NearestOwn(p, u->x, u->y, d);
    return at ? Where(at->x, at->y, u->x, u->y) + L" от " + at->name : std::wstring();
}

void Summary() {
    Picture p = Look();
    bool fromSel;
    float rx = 0, ry = 0;
    auto by = Around(p, fromSel, rx, ry);
    if (by.empty()) {
        // The nearest seen enemy beyond the summary's reach, if any.
        const Foe* best = nullptr;
        float bd = 1e9f;
        for (const Foe& f : p.foes) {
            float d;
            if (fromSel) d = Dist(rx, ry, f.u->x, f.u->y);
            else NearestOwn(p, f.u->x, f.u->y, d);
            if (d < bd) bd = d, best = &f;
        }
        Speak(best ? L"Рядом врагов нет. Ближайший: " + best->u->name + L", " + Place(p, fromSel, rx, ry, best->u)
                   : L"Врагов не видно", true);
        return;
    }
    int total = 0;
    for (const auto& kv : by) total += (int)kv.second.size();
    std::wstring t = L"Рядом врагов: " + std::to_wstring(total) + (fromSel ? L", от выделенных" : L"") + L". ";
    for (int r = 0; r < kRoles; ++r) {
        auto it = by.find(r);
        if (it == by.end()) continue;
        const TacticalUnit* first = it->second[0].second->u;
        if (Named(r)) {
            std::vector<Foe> list;
            for (const auto& e : it->second) list.push_back(*e.second);
            t += Composition(list) + L"; ближе всех " + first->name + L", " + Place(p, fromSel, rx, ry, first) + L". ";
        } else {
            t += std::wstring(kHeading[r]) + L": " + std::to_wstring(it->second.size()) + L", ближайший " +
                 Place(p, fromSel, rx, ry, first) + L". ";
        }
    }
    Speak(t, true);
    LogLine(L"tactics: summary -> " + t);
}

void NextRole() {
    Picture p = Look();
    bool fromSel;
    float rx = 0, ry = 0;
    auto by = Around(p, fromSel, rx, ry);
    if (by.empty()) { g_role = -1; Speak(L"Целей рядом нет", true); return; }
    // The next role present after the current one; "any" comes after the last.
    int next = -1;
    for (const auto& kv : by)
        if (kv.first > g_role) { next = kv.first; break; }
    g_role = next;
    if (g_role < 0) { Speak(L"Цель: любой ближайший враг", true); return; }
    const auto& list = by[g_role];
    const TacticalUnit* first = list[0].second->u;
    Speak(L"Цель: " + std::wstring(kHeading[g_role]) + L", " + std::to_wstring(list.size()) + L". Ближайший " + first->name +
              L", " + Place(p, fromSel, rx, ry, first), true);
}

void Attack() {
    std::vector<uint32_t> sel = ScannerSelection();
    if (sel.empty()) { Speak(L"Выделите отряды", true); return; }
    Picture p = Look();
    float rx = 0, ry = 0;
    if (!Reference(rx, ry)) { Speak(L"Не знаю, где выделенные", true); return; }
    const Foe* best = nullptr;
    float bd = 1e9f;
    for (const Foe& f : p.foes) {
        if (g_role >= 0 && f.role != g_role) continue;
        float d = Dist(rx, ry, f.u->x, f.u->y);
        if (d < bd) bd = d, best = &f;
    }
    if (!best) {
        Speak(g_role >= 0 ? L"Не вижу врагов: " + std::wstring(kHeading[g_role]) : L"Не вижу врагов", true);
        return;
    }
    // The clearest mistake: horsemen charging into spears.
    bool cavalry = false;
    for (uint32_t o : sel) {
        int r = RoleOf(ScannerTemplateName(o));
        cavalry |= r == kCavalry || r == kHorseArcher;
    }
    DWORD now = GetTickCount();
    if (cavalry && best->role == kPike && !(g_armedTarget == best->u->addr && now - g_armedAt < 4000)) {
        g_armedTarget = best->u->addr;
        g_armedAt = now;
        Speak(L"Осторожно: конница против копейщиков, " + best->u->name + L". Нажмите ещё раз, чтобы атаковать.", true);
        return;
    }
    g_armedTarget = 0;
    std::wstring where = Where(rx, ry, best->u->x, best->u->y);
    bool sent = AttackObject(best->u->addr, sel);
    LogLine(L"tactics: attack " + best->u->name + L" role " + std::to_wstring(best->role) + (sent ? L" sent" : L" refused"));
    Speak(sent ? L"Атака: " + best->u->name + L", " + where : L"Выделенные не могут атаковать " + best->u->name, true);
}

// Smart attack (Alt+,): every selected unit gets its own target, chosen from the game's own numbers
// (objects_db ObjectsDbCombat: the primary weapon's DamageType and the armor table, AotR 10.0.2
// weapon.ini / armor.ini): how much of our damage the foe takes, against how much of its damage we
// take, nearer foes first. Rohirrim (CAVALRY damage) find pikes poor (DwarvenPikemenArmor CAVALRY 30%)
// and dangerous (pike SPECIALIST against RohirrimArmor 160%), archers good. Cavalry whose straight way
// to its target passes within 15 m of a foe that hurts it twice as much as it hurts that foe rides
// round it first: a move 40 m to the side of that foe, then the attack (TacticsTick).
int Mult(const std::string& type, const std::map<std::string, int>* armor) {
    if (type.empty() || !armor) return 100;
    auto it = armor->find(type);
    if (it == armor->end()) it = armor->find("DEFAULT");
    return it == armor->end() ? 100 : it->second;
}

struct Flank {
    uint32_t unit = 0, target = 0;
    float wx = 0, wy = 0;
    DWORD deadline = 0;
    std::wstring name;
};
std::vector<Flank> g_flanks;

float SegmentDistance(float ax, float ay, float bx, float by, float px, float py, float& t) {
    float vx = bx - ax, vy = by - ay, len2 = vx * vx + vy * vy;
    t = len2 > 0 ? ((px - ax) * vx + (py - ay) * vy) / len2 : 0.f;
    t = (std::max)(0.f, (std::min)(1.f, t));
    return std::hypot(ax + vx * t - px, ay + vy * t - py);
}

void SmartAttack() {
    std::vector<uint32_t> sel = ScannerSelection();
    if (sel.empty()) { Speak(L"Выделите отряды", true); return; }
    Picture p = Look();
    float rx = 0, ry = 0;
    if (!Reference(rx, ry)) { Speak(L"Не знаю, где выделенные", true); return; }
    std::vector<const Foe*> foes;
    for (const Foe& f : p.foes)
        if (Dist(rx, ry, f.u->x, f.u->y) <= kSummary) foes.push_back(&f);
    if (foes.empty()) { Speak(L"Не вижу врагов в 150 метрах", true); return; }
    struct FoeData {
        std::string dmg;
        const std::map<std::string, int>* armor = nullptr;
    };
    std::map<const Foe*, FoeData> fd;
    for (const Foe* f : foes) ObjectsDbCombat(f->u->tmpl, fd[f].dmg, fd[f].armor);

    std::vector<std::pair<uint32_t, uint32_t>> now;  // attacker, target: ordered at once
    std::map<std::wstring, std::map<std::wstring, int>> said;  // our unit name -> "target words" -> count
    std::map<const Foe*, int> taken;
    g_flanks.clear();
    // A mixed army (Q): the units with the clearest best foe choose first, so spearmen take the enemy
    // horse before the others crowd on the archers. Margin = best score minus the second best.
    std::vector<std::pair<float, uint32_t>> order;
    for (uint32_t a : sel) {
        std::string at = ScannerTemplateName(a);
        if (RoleOf(at) < 0) continue;
        std::string myDmg;
        const std::map<std::string, int>* myArmor = nullptr;
        ObjectsDbCombat(at, myDmg, myArmor);
        // No weapon in the game's tables: a builder (MirkwoodPorter "()" went for a snow troll,
        // Gundabad 2026-11-27). It stays where it is.
        if (myDmg.empty()) continue;
        float s1 = 0, s2 = 0;
        for (const Foe* f : foes) {
            float s = (float)Mult(myDmg, fd[f].armor) / std::sqrt((std::max)((float)Mult(fd[f].dmg, myArmor), 10.f));
            if (s > s1) s2 = s1, s1 = s;
            else if (s > s2) s2 = s;
        }
        order.push_back({s1 - s2, a});
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    for (const auto& oa : order) {
        uint32_t a = oa.second;
        std::string at = ScannerTemplateName(a);
        int myRole = RoleOf(at);
        std::string myDmg;
        const std::map<std::string, int>* myArmor = nullptr;
        ObjectsDbCombat(at, myDmg, myArmor);
        float ax = 0, ay = 0, az = 0;
        if (!ScannerPosition(a, ax, ay, az)) continue;
        const Foe* best = nullptr;
        float bestScore = -1;
        for (const Foe* f : foes) {
            float off = (float)Mult(myDmg, fd[f].armor), def = (float)Mult(fd[f].dmg, myArmor);
            float d = Dist(ax, ay, f->u->x, f->u->y);
            // Many on one target is fine, a crowd is not: each extra attacker lowers the score a little.
            float score = off / std::sqrt((std::max)(def, 10.f)) / (1.f + d / 600.f) / (1.f + 0.15f * taken[f]);
            if (score > bestScore) bestScore = score, best = f;
        }
        if (!best) continue;
        ++taken[best];
        std::wstring myName = ScannerNameOf(a), words = best->u->name;
        // Cavalry: a dangerous foe near the straight way is ridden round.
        const Foe* danger = nullptr;
        float dangerT = 0;
        if (myRole == kCavalry || myRole == kHorseArcher) {
            for (const Foe* f : foes) {
                if (f == best) continue;
                float off = (float)Mult(myDmg, fd[f].armor), def = (float)Mult(fd[f].dmg, myArmor);
                if (def < 2.f * off) continue;
                float t = 0, sd = SegmentDistance(ax, ay, best->u->x, best->u->y, f->u->x, f->u->y, t);
                if (sd < 150.f && t > 0.05f && t < 0.95f && (!danger || t < dangerT)) danger = f, dangerT = t;
            }
        }
        if (danger) {
            float vx = best->u->x - ax, vy = best->u->y - ay, len = std::hypot(vx, vy);
            float nx = -vy / len, ny = vx / len;
            // The side away from the danger: it lies on one side of the way, we pass on the other.
            float side = ((danger->u->x - ax) * nx + (danger->u->y - ay) * ny) > 0 ? -1.f : 1.f;
            Flank fl;
            fl.unit = a;
            fl.target = best->u->addr;
            fl.wx = danger->u->x + nx * side * 400.f;
            fl.wy = danger->u->y + ny * side * 400.f;
            fl.deadline = GetTickCount() + 15000;
            fl.name = myName;
            MoveObjectTo(a, fl.wx, fl.wy, az);
            g_flanks.push_back(fl);
            words += L", в обход: " + danger->u->name;
        } else {
            now.push_back({a, best->u->addr});
        }
        ++said[myName][words];
        wchar_t b[200];
        swprintf_s(b, L"tactics: smart %S (%S) -> %S (%S) score %.1f%s", at.c_str(), myDmg.c_str(), best->u->tmpl.c_str(),
                   fd[best].dmg.c_str(), bestScore, danger ? L", flank" : L"");
        LogLine(b);
    }
    std::vector<int> r = now.empty() ? std::vector<int>() : AttackPairs(now);
    int refused = 0;
    for (int v : r) refused += v != 4;
    std::wstring t = L"Умная атака.";
    int parts = 0;
    for (const auto& kv : said)
        for (const auto& w : kv.second) {
            if (++parts > 5) break;
            t += L" " + kv.first + (w.second > 1 ? L" " + std::to_wstring(w.second) : L"") + L": " + w.first + L".";
        }
    if (parts > 5) t += L" И другие.";
    if (refused) t += L" Не могут атаковать: " + std::to_wstring(refused) + L".";
    if (said.empty()) t = L"Среди выделенных нет бойцов";
    Speak(t, true);
}

// Flanking riders: the attack once they are within 10 m of the side point, or after 15 s.
void FlankTick() {
    if (g_flanks.empty()) return;
    std::vector<std::pair<uint32_t, uint32_t>> go;
    DWORD now = GetTickCount();
    for (auto it = g_flanks.begin(); it != g_flanks.end();) {
        float x = 0, y = 0, z = 0;
        bool alive = ScannerPosition(it->unit, x, y, z) && !ScannerObjectDead(it->unit) && !ScannerObjectDead(it->target);
        if (!alive) { it = g_flanks.erase(it); continue; }
        if (Dist(x, y, it->wx, it->wy) < 100.f || now > it->deadline) {
            go.push_back({it->unit, it->target});
            LogLine(L"tactics: flank done, " + it->name + L" attacks");
            it = g_flanks.erase(it);
            continue;
        }
        ++it;
    }
    if (!go.empty()) AttackPairs(go);
}

}  // namespace

void TacticsTick() {
    FlankTick();
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (now - last < 1000) return;
    last = now;
    if (!g_auto || !MenuInBattle() || MenuOverlay() || WotrActive()) return;
    AutoReport();
}

void TacticsKeys(bool gameFocused) {
    bool comma = Pressed(VK_OEM_COMMA);
    if (!comma || !gameFocused || !MenuInBattle() || MenuOverlay() || CommandsActive()) return;
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (alt && !ctrl && !shift) {
        SmartAttack();
    } else if (ctrl && shift) {
        g_auto = !g_auto;
        g_told.clear();
        Speak(g_auto ? L"Сводки о врагах включены" : L"Сводки о врагах выключены", true);
        LogLine(g_auto ? L"tactics: auto reports on" : L"tactics: auto reports off");
    } else if (ctrl) {
        NextRole();
    } else if (shift) {
        Attack();
    } else {
        Summary();
    }
}

void TacticsSmartAttack() { SmartAttack(); }
void TacticsAttackNearest() { Attack(); }
