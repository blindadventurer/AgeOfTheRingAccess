// Culvert guard: see culvert.h.
//
// From the map (map good helms deep, scripts read 2026-11-22, scratch hdmines.py over mapfile.scripts):
// "Uruk Mines - Mine Spawn 01-04" create IsengardExplosiveMine (the carrier) at Waypoint - Uruk Mine
// Spawn 01 (1540, 1759); it follows Waypath - Uruk Mine 01 to (1467, 2635) and deploys
// IsengardDeployedExplosiveMine, made Indestructible. Then "Uruk Mines - Berserker Spawn" creates team
// "Berserker" (one IsengardBeserker, not a horde, level 5) at the same spawn, and "PS Berserker" sets
// the next one 10-25 s after each death. The torchbearer runs the same path, the mine loses its flag
// as he arrives, he attacks it, it blows the Culvert (HelmsDeepCulvert, 1461 2678): Lose Condition
// clause 11. All this stops at "Flag - Deeping Wall Destroyed Cine Started". map.ini: the torchbearer
// has 1250 health, DodgePercent 80, speed 35; the carrier 6000 health, PIERCE 25 %, speed 35.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "culvert.h"
#include "gamethread.h"
#include "log.h"
#include "menu.h"
#include "scanner.h"
#include "speech.h"

namespace {

constexpr float kGuardReach = 600.f;   // own units within 60 m of the culvert guard it
constexpr float kWatchReach = 1150.f;  // carriers and torchbearers within 115 m (the spawn is 92 m off)
constexpr float kNearWarn = 300.f;     // "в 30 метрах"

bool g_off = false;
DWORD g_last = 0, g_noneSaid = 0, g_summarySaid = 0, g_carrierGone = 0;
bool g_active = false;
int g_mines = 0;
int g_killed = 0, g_carriersKilled = 0;

struct Seen {
    bool carrier = false, warned = false;
    float d = 0;
};
std::map<uint32_t, Seen> g_seen;               // live carriers and torchbearers
std::map<uint32_t, std::pair<uint32_t, DWORD>> g_orders;  // guard -> target, when ordered

std::string Upper(std::string s) {
    for (char& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

float Dist(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

void Reset() {
    if (g_active) LogLine(L"culvert: guard idle (no culvert)");
    g_active = false;
    g_mines = 0;
    g_seen.clear();
    g_orders.clear();
    g_killed = g_carriersKilled = 0;
    g_carrierGone = 0;
}

}  // namespace

bool CulvertGuardOn() { return !g_off; }

void CulvertGuardToggle() {
    g_off = !g_off;
    g_orders.clear();
    LogLine(g_off ? L"culvert: guard off" : L"culvert: guard on");
    Speak(g_off ? L"Страж водостока выключен. О факельщиках мод будет только говорить."
                : L"Страж водостока включён. Войска у водостока сами бьют носильщиков мин и факельщиков.",
          true);
}

void CulvertGuardTick() {
    DWORD now = GetTickCount();
    if (now - g_last < 400) return;
    g_last = now;
    if (!MenuInBattle()) { Reset(); return; }

    // One walk over the objects: the culvert, the mine, carriers, torchbearers.
    uint32_t culvert = 0;
    float cx = 0, cy = 0, mx = 0, my = 0;
    bool mine = false;
    int mines = 0;
    struct Foe { uint32_t obj; float x, y, d; bool carrier; };
    std::vector<Foe> foes;
    std::set<uint32_t> own;
    ScannerForEachOwnObject([&](uint32_t p) { own.insert(p); });
    int hordeField = 1;
    ScannerForEachObject([&](uint32_t p) {
        if (ScannerObjectDead(p)) return;
        std::string t = ScannerTemplateName(p);
        if (t.empty()) return;
        t = Upper(t);
        float x, y, z;
        if (t == "HELMSDEEPCULVERT") {
            if (ScannerPosition(p, x, y, z)) { culvert = p; cx = x; cy = y; }
        } else if (t == "ISENGARDDEPLOYEDEXPLOSIVEMINE") {
            if (!own.count(p) && ScannerPosition(p, x, y, z)) { mine = true; mx = x; my = y; ++mines; }
        } else if (t == "ISENGARDEXPLOSIVEMINE" || t == "ISENGARDBESERKER") {
            if (own.count(p) || !ScannerPosition(p, x, y, z)) return;
            bool carrier = t == "ISENGARDEXPLOSIVEMINE";
            if (!carrier) {
                int h = ScannerHordeOf(p);
                if (h < 0) hordeField = -1;
                if (h == 1) return;  // a soldier of a ladder wave, not a torchbearer
            }
            foes.push_back({p, x, y, 0, carrier});
        }
    });
    if (!culvert) { if (g_active) Reset(); return; }
    if (!g_active) {
        g_active = true;
        LogLine(L"culvert: guard watching the culvert at (" + std::to_wstring((int)cx) + L", " + std::to_wstring((int)cy) + L")");
    }
    float tx = mine ? mx : cx, ty = mine ? my : cy;  // what they run at
    for (Foe& f : foes) f.d = Dist(f.x, f.y, tx, ty);
    foes.erase(std::remove_if(foes.begin(), foes.end(), [](const Foe& f) { return f.d > kWatchReach; }), foes.end());

    // Gone since the last pass: dead (or deployed, for a carrier).
    std::set<uint32_t> live;
    for (const Foe& f : foes) live.insert(f.obj);
    for (auto it = g_seen.begin(); it != g_seen.end();) {
        if (live.count(it->first)) { ++it; continue; }
        if (it->second.carrier) {
            g_carrierGone = now;  // deployed or killed: the mine may show a pass later
        } else {
            ++g_killed;
            Speak(L"Факельщик убит, всего " + std::to_wstring(g_killed) + L".", false);
            wchar_t b[100];
            swprintf_s(b, L"culvert: torchbearer %08X gone at %.0f from the mine, killed %d", it->first, it->second.d, g_killed);
            LogLine(b);
        }
        it = g_seen.erase(it);
    }
    // A carrier that leaves the list deployed its mine if one more mine stands within 2.5 s.
    if (g_carrierGone && mines > g_mines) {
        g_carrierGone = 0;
        Speak(L"Мина поставлена в водостоке. Сейчас побегут факельщики.", false);
        LogLine(L"culvert: carrier gone, the mine is deployed (" + std::to_wstring(mines) + L" standing)");
    } else if (g_carrierGone && now - g_carrierGone > 2500) {
        g_carrierGone = 0;
        ++g_carriersKilled;
        Speak(L"Носильщик мины убит.", true);
        LogLine(L"culvert: carrier killed");
    }
    if (!g_carrierGone) g_mines = mines;  // also when loaded with the mine standing

    // New ones and the near warning.
    for (const Foe& f : foes) {
        auto it = g_seen.find(f.obj);
        if (it == g_seen.end()) {
            Seen s;
            s.carrier = f.carrier;
            s.d = f.d;
            g_seen[f.obj] = s;
            Speak((f.carrier ? L"Урук несёт мину к водостоку, " : L"Факельщик, ") + ScannerMetres(f.d) + L" до мины.", false);
            wchar_t b[140];
            swprintf_s(b, L"culvert: new %s %08X at (%.0f, %.0f), %.0f from the mine%s", f.carrier ? L"carrier" : L"torchbearer", f.obj,
                       f.x, f.y, f.d, hordeField < 0 ? L" (horde field unknown)" : L"");
            LogLine(b);
            continue;
        }
        it->second.d = f.d;
        if (!it->second.warned && f.d <= kNearWarn) {
            it->second.warned = true;
            Speak(std::wstring(f.carrier ? L"Носильщик мины" : L"Факельщик") + L" в " + ScannerMetres(f.d) + L"!", true);
        }
    }
    if (foes.empty() || g_off) return;

    // Target: the torchbearer nearest the mine, else the nearest carrier.
    std::sort(foes.begin(), foes.end(), [](const Foe& a, const Foe& b) {
        if (a.carrier != b.carrier) return !a.carrier;
        return a.d < b.d;
    });
    const Foe& target = foes.front();
    std::vector<uint32_t> guards;
    for (uint32_t p : own) {
        float x, y, z;
        if (ScannerObjectDead(p) || ScannerHordeOf(p) == 1 || !ScannerPosition(p, x, y, z)) continue;
        if (Dist(x, y, cx, cy) <= kGuardReach) guards.push_back(p);
    }
    if (guards.empty()) {
        if (now - g_noneSaid > 20000) {
            g_noneSaid = now;
            Speak(L"У водостока нет ваших войск. Поставьте стрелков и героев на стену у водостока.", false);
            LogLine(L"culvert: no own unit within 60 m of the culvert");
        }
        return;
    }
    std::vector<bool> order(guards.size());
    for (size_t i = 0; i < guards.size(); ++i) {
        auto o = g_orders.find(guards[i]);
        order[i] = o == g_orders.end() || o->second.first != target.obj || now - o->second.second > 6000;
    }
    std::vector<int> r = AttackWith(guards, target.obj, order);
    int ordered = 0, inReach = 0, later = 0, cannot = 0;
    for (size_t i = 0; i < r.size(); ++i) {
        if (r[i] == 4) { ++ordered; ++inReach; g_orders[guards[i]] = {target.obj, now}; }
        else if (r[i] == 3) ++inReach;
        else if (r[i] == 2) ++later;
        else ++cannot;
    }
    if (ordered) {
        wchar_t b[200];
        swprintf_s(b, L"culvert: %s %08X at %.0f from the mine: %d guards, %d in reach, %d ordered, %d after moving, %d cannot",
                   target.carrier ? L"carrier" : L"torchbearer", target.obj, target.d, (int)guards.size(), inReach, ordered, later, cannot);
        LogLine(b);
    }
    if (!inReach && target.d <= 500.f && now - g_noneSaid > 20000) {
        g_noneSaid = now;
        Speak(std::wstring(target.carrier ? L"Носильщика" : L"Факельщика") +
                  L" никто не достаёт. Нужны лучники и Леголас на стене прямо над водостоком.", false);
        wchar_t b[160];
        swprintf_s(b, L"culvert: nobody in reach of %08X at %.0f: %d guards, %d after moving, %d cannot", target.obj, target.d,
                   (int)guards.size(), later, cannot);
        LogLine(b);
    } else if (inReach && now - g_summarySaid > 120000) {
        g_summarySaid = now;
        Speak(L"Страж: бьют " + std::to_wstring(inReach) + L" из " + std::to_wstring(guards.size()) + L" отрядов у водостока.", false);
    }
}
