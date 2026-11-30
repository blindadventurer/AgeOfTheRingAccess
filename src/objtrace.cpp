// Live objective tracer: see objtrace.h.
//
// Runtime layouts (Ghidra project AgeOfTheRingAccess, 2026-11-25):
// - Script: +0x30 first OrCondition, +0x34 actions, +0x38 false actions, +0x29 one-shot byte,
//   +0x40 active byte (side scripts evaluated by 0x6099DC: 0x60930F(script, 0, 0)).
// - OrCondition: +4 next, +8 first Condition. Condition: +4 type, +0x3C next, +0x4C byte: 0 means
//   the evaluator skips it (counts as met).
// - ScriptEngine::evaluateCondition 0x6092A9: thiscall, ecx TheScriptEngine [0xDE3BAC], one
//   Condition*, ret 4; FLAG/COUNTER/TIMER and the rest through TheScriptConditions vt+0x38. Its
//   answer is what the engine uses, inversion included. "<This Player>" conditions read the engine's
//   current player (+0x1A230), left as the last side evaluation set it: a HYPOTHESIS risk for them.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "objtrace.h"
#include "gamethread.h"
#include "hints.h"
#include "log.h"
#include "memory.h"
#include "scanner.h"
#include "strings.h"

namespace {

constexpr uintptr_t kTheScriptEngine = 0xDE3BAC;
constexpr uintptr_t kEvaluateCondition = 0x6092A9;
constexpr uint32_t kScriptOr = 0x30, kScriptActive = 0x40, kScriptOneShot = 0x29, kOrNext = 0x04, kOrFirst = 0x08, kCondNext = 0x3C,
                   kCondOn = 0x4C;

struct Cond {
    int clause = 0, index = 0;
    bool neg = false;
    std::string kind, name;  // name upper case for flag/timer/counter/seconds
    int cmp = 2;
    double value = 0;
    std::wstring words;
};
struct Map {
    std::map<std::string, std::vector<std::string>> objectives;  // tag (upper) -> completing scripts
    std::map<std::string, std::vector<Cond>> scripts;            // script (upper) -> conditions
    std::map<std::string, std::vector<std::string>> setters;     // "FLAG NAME", "SCRIPT NAME" -> scripts (upper)
    std::map<std::string, std::pair<float, float>> areas;        // area (upper) -> a point inside it
    std::map<std::string, float> reach;                          // area (upper) -> its farthest corner from that point
    std::map<std::string, std::vector<std::string>> gates;       // shut area (upper) -> scripts that lift it
    std::set<std::string> once;  // active from the map's start and one-shot: off means it has fired
};
std::map<std::string, Map> g_maps;

std::string Up(std::string s) {
    for (char& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (size_t b; (b = s.find(sep, a)) != std::string::npos; a = b + 1) out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}
bool Ptr(uint32_t v) { return v >= 0x10000 && v < 0x7FFF0000; }

int EvalGuarded(uint32_t engine, uint32_t cond) {
    __try {
        using Eval = unsigned char(__thiscall*)(void*, void*);
        return reinterpret_cast<Eval>(kEvaluateCondition)(reinterpret_cast<void*>((uintptr_t)engine),
                                                          reinterpret_cast<void*>((uintptr_t)cond)) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -3;
    }
}

// Results [clause][index]: 1 met, 0 not, -1 skipped by the game (counts as met), -3 crash caught.
using Results = std::vector<std::vector<int>>;

Results EvaluateScript(uint32_t engine, uint32_t script) {
    Results r;
    uint32_t oc = U32(script + kScriptOr);
    for (int guard = 0; Ptr(oc) && guard < 64; ++guard, oc = U32(oc + kOrNext)) {
        std::vector<int> clause;
        uint32_t c = U32(oc + kOrFirst);
        for (int g2 = 0; Ptr(c) && g2 < 64; ++g2, c = U32(c + kCondNext)) {
            uint8_t on = 0;
            SafeRead(c + kCondOn, &on, 1);
            clause.push_back(on ? EvalGuarded(engine, c) : -1);
        }
        r.push_back(clause);
    }
    return r;
}

// The map whose objective list holds the open objectives.
const Map* CurrentMap(std::string* folder) {
    std::vector<std::string> tags = ScannerObjectiveTags();
    const Map* best = nullptr;
    size_t bestHits = 0;
    for (const auto& kv : g_maps) {
        size_t hits = 0;
        for (const std::string& t : tags) hits += kv.second.objectives.count(Up(t));
        if (hits > bestHits) best = &kv.second, bestHits = hits, *folder = kv.first;
    }
    return best;
}

// Scripts of the running map seen active by an evaluation, by name: a one-shot script (+0x29) seen on and
// off now has fired, even when it starts off and the story enables it (most cinematics' End scripts).
// Cleared when the map changes or a new game starts (ObjTraceForget).
std::set<std::string> g_seenOn;
std::string g_seenFolder;

struct Tracer {
    const Map* map = nullptr;
    // script (upper) -> its live answers (g_eval's, read in place: it was copied for every question, several per scan)
    const std::map<std::string, Results>* results = nullptr;
    const std::map<std::string, std::pair<bool, bool>>* state = nullptr;  // script -> active, one-shot
    std::set<std::string> visited;
    std::vector<std::wstring> lines;
    std::vector<std::wstring> log;
    struct Place {
        float x, y;
        std::wstring words;
        bool enter = false;  // "entered the area": counts only on the frame the unit crosses in
        bool alone = false;  // the area is all its clause still waits for
        float reach = 0;     // how far the area reaches from (x, y); 0 unknown
    };
    int bestFalse = 0;  // unmet conditions of the clause being explained
    std::vector<Place> places;  // unmet "area" conditions with nothing else missing, in the order met
    bool actionable = true;     // the area condition being explained is all its clause still needs

    // Empty words: a condition with nothing the player can do now (timers, flags, a team showing up: objscripts.txt
    // keeps no words for them since 2026-11-30, the no-spoiler rule); its setters are still followed.
    void Add(const std::wstring& w) {
        if (w.empty()) return;
        if (std::find(lines.begin(), lines.end(), w) == lines.end()) lines.push_back(w);
    }

    static bool CmpHolds(int cmp, double a, double b) {
        switch (cmp) {
        case 0: return a < b;
        case 1: return a <= b;
        case 2: return a == b;
        case 3: return a >= b;
        case 4: return a > b;
        default: return a != b;
        }
    }

    // "area" (inside) and "enter" (entered this frame, objscripts.txt since 2026-11-27 night) are both walks.
    static bool IsArea(const Cond& c) { return c.kind == "area" || c.kind == "enter"; }

    // A false condition: say it, or follow the scripts that would make it true.
    void Explain(const Cond& c, int depth) {
        if (c.kind == "flag" || c.kind == "timer" || c.kind == "counter" || c.kind == "seconds") {
            int value = 0;
            bool countdown = false;
            bool have = HintsReadCounter(c.name, value, countdown);
            if (c.kind == "timer" && have && countdown && value > 0) {
                Add(L"подождать " + std::to_wstring((value + 4) / 5) + L" с");
                return;
            }
            // A counter is not spoken: its script name and the number it waits for told what was coming
            // ("Counter - Death Counter East Attackers: сейчас 0, нужно не меньше 3"); its setters tell the act.
            // The keys are upper case (Up on load): the lower-case kind here never matched, so every
            // chain stopped at its first flag until 2026-11-27 ("Игра ждёт: FLAG: Bonus Objective 02").
            std::string key = Up((c.kind == "seconds" ? std::string("counter") : c.kind) + " " + c.name);
            auto it = map->setters.find(key);
            if (it == map->setters.end() || depth >= 15) {
                if (c.kind != "counter") Add(c.words);
                return;
            }
            // Setters: the active ones first; one is enough to tell the way.
            std::vector<std::string> order = it->second;
            std::stable_sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) {
                uint32_t sa = ScannerScriptNamed(a), sb = ScannerScriptNamed(b);
                uint8_t oa = 0, ob = 0;
                if (sa) SafeRead(sa + kScriptActive, &oa, 1);
                if (sb) SafeRead(sb + kScriptActive, &ob, 1);
                return oa > ob;
            });
            size_t before = lines.size();
            for (const std::string& s : order) {
                Script(s, depth + 1);
                if (lines.size() > before) break;
            }
            return;
        }
        if (c.kind == "skip") return;
        if (IsArea(c) && !c.neg && actionable) {
            auto a = map->areas.find(c.name);
            if (a != map->areas.end()) {
                Place p{a->second.first, a->second.second, c.words};
                p.enter = c.kind == "enter";
                p.alone = bestFalse == 1;
                auto r = map->reach.find(c.name);
                p.reach = r == map->reach.end() ? 0.f : r->second;
                places.push_back(p);
            }
        }
        if (!c.words.empty()) Add((c.neg ? L"не: " : L"") + c.words);
    }

    void Script(const std::string& name, int depth) {
        if (!visited.insert(name).second || lines.size() >= 5) return;
        auto sc = map->scripts.find(name);
        if (!results) return;
        auto rs = results->find(name);
        if (sc == map->scripts.end() || rs == results->end()) return;
        // A script still off waits for the scripts that enable or call it: their conditions are the way.
        uint32_t live = ScannerScriptNamed(name);
        uint8_t active = 1;
        if (live) SafeRead(live + kScriptActive, &active, 1);
        bool oneShot = false;
        if (state) {
            auto st = state->find(name);
            if (st != state->end()) oneShot = st->second.second;
        }
        // Fired already (on at the start, one-shot, off now; or one-shot, seen on in this game, off now):
        // the story went past it, its conditions are no way forward. The Beacons' Great Hall scenes led
        // "Explore the Seventh Level" back to Gandalf in the hall (2026-11-27).
        // "Seen on" also by the scanner's background read of the active bytes (audit 3, 2026-11-27): the
        // evaluation runs only on a key press, and a script enabled and fired between two presses was
        // traced into again.
        if (!active && (map->once.count(name) || (oneShot && (g_seenOn.count(name) || ScannerScriptSeenOn(name))))) {
            log.push_back(Widen(name.c_str()) + L" fired");
            return;
        }
        auto en = map->setters.find("SCRIPT " + name);
        if (!active && en != map->setters.end() && depth < 14) {
            log.push_back(Widen(name.c_str()) + L" off, its enablers");
            size_t before = lines.size();
            for (const std::string& e : en->second) {
                Script(e, depth + 1);
                if (lines.size() > before) break;
            }
            return;
        }
        const Results& r = rs->second;
        // The clause with the fewest unmet conditions is the nearest way.
        int best = -1, bestFalse = 1000;
        for (size_t i = 0; i < r.size(); ++i) {
            int f = 0;
            for (int v : r[i]) f += v == 0;
            if (f < bestFalse) best = (int)i, bestFalse = f;
        }
        log.push_back(Widen(name.c_str()) + L" clause " + std::to_wstring(best) + L" unmet " + std::to_wstring(bestFalse));
        if (best < 0 || bestFalse == 0) return;
        // The other unmet conditions first: an area is the step only when nothing else of its clause
        // is missing. Lighting the Beacons' "Bergil - Found 03" waits for Pippin in the hideout AND the
        // flag "Find Bergil 3", which meeting Bergil sets: the hideout is not the step yet.
        // "Others" count only when their chain found a place to go first: a guard flag the player does
        // not drive ("Minas Tirith - Speech - Stop" while a line plays) leaves the area the step.
        size_t placesBefore = places.size();
        for (const Cond& c : sc->second) {
            if (c.clause != best || c.index >= (int)r[best].size() || r[best][c.index] != 0) continue;
            if (IsArea(c) && !c.neg) continue;
            Explain(c, depth);
        }
        bool others = places.size() > placesBefore;
        for (const Cond& c : sc->second) {
            if (c.clause != best || c.index >= (int)r[best].size() || r[best][c.index] != 0) continue;
            if (!IsArea(c) || c.neg) continue;
            actionable = !others;
            int keep = this->bestFalse;
            this->bestFalse = bestFalse;
            Explain(c, depth);
            this->bestFalse = keep;
            actionable = true;
        }
    }
};

}  // namespace

void ObjTraceInit(const std::wstring& modDir) {
    std::ifstream in(modDir + L"\\objscripts.txt", std::ios::binary);
    std::string line, folder, script;
    int conds = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            folder = line.substr(1, line.find(']') - 1);
            continue;
        }
        Map& m = g_maps[folder];
        if (line.rfind("O ", 0) == 0) {
            size_t eq = line.find(" = ");
            if (eq == std::string::npos) continue;
            for (const std::string& s : Split(line.substr(eq + 3), '|')) m.objectives[Up(line.substr(2, eq - 2))].push_back(Up(s));
        } else if (line.rfind("S ", 0) == 0) {
            script = Up(line.substr(2));
            bool once = script.size() > 7 && script.compare(script.size() - 7, 7, " | ONCE") == 0;
            if (once) {
                script.resize(script.size() - 7), m.once.insert(script);
                // Guides trim names that end in a space ("PS Cirith - Straggler "): both forms are kept.
                size_t keep = script.find_last_not_of(' ');
                if (keep != std::string::npos) m.once.insert(script.substr(0, keep + 1));
            }
            m.scripts[script];
        } else if (line.rfind("C ", 0) == 0) {
            // C clause index not kind name|cmp|value|words
            std::vector<std::string> head = Split(line.substr(2), ' ');
            if (head.size() < 5) continue;
            Cond c;
            c.clause = atoi(head[0].c_str());
            c.index = atoi(head[1].c_str());
            c.neg = head[2] == "1";
            c.kind = head[3];
            size_t start = 2 + head[0].size() + head[1].size() + head[2].size() + head[3].size() + 4;
            std::vector<std::string> f = Split(line.substr(start), '|');
            if (f.size() < 4) continue;
            c.name = Up(f[0]);
            c.cmp = f[1].empty() ? 2 : atoi(f[1].c_str());
            c.value = f[2].empty() ? 1 : atof(f[2].c_str());
            c.words = Widen(f[3].c_str());
            m.scripts[script].push_back(c);
            ++conds;
        } else if (line.rfind("A ", 0) == 0) {
            size_t eq = line.find(" = ");
            float x = 0, y = 0, r = 0;
            int n = eq == std::string::npos ? 0 : sscanf_s(line.c_str() + eq + 3, "%f %f %f", &x, &y, &r);
            if (n >= 2) m.areas[Up(line.substr(2, eq - 2))] = {x, y};
            if (n == 3) m.reach[Up(line.substr(2, eq - 2))] = r;
        } else if (line.rfind("W ", 0) == 0) {
            size_t eq = line.find(" = ");
            if (eq == std::string::npos) continue;
            for (const std::string& s : Split(line.substr(eq + 3), '|')) m.setters[Up(line.substr(2, eq - 2))].push_back(Up(s));
        } else if (line.rfind("G ", 0) == 0) {
            size_t eq = line.find(" = ");
            if (eq == std::string::npos) continue;
            for (const std::string& s : Split(line.substr(eq + 3), '|')) m.gates[Up(line.substr(2, eq - 2))].push_back(Up(s));
        }
    }
    LogLine(L"objtrace: " + std::to_wstring(g_maps.size()) + L" maps, " + std::to_wstring(conds) + L" conditions");
}

namespace {
// Every listed script of the map, evaluated in one game-thread job, kept 3 s: "сейчас" asks it for
// each open objective on every scan.
struct Evaluated {
    std::string folder;
    const Map* map = nullptr;
    std::map<std::string, Results> results;
    std::map<std::string, std::pair<bool, bool>> state;  // script -> active byte +0x40, one-shot byte +0x29
    int scripts = 0, mismatched = 0;
    DWORD at = 0;
};
Evaluated g_eval;

bool Evaluate() {
    std::string folder;
    const Map* map = CurrentMap(&folder);
    if (!map) return false;
    if (g_eval.map == map && GetTickCount() - g_eval.at < 3000) return true;
    std::vector<std::pair<std::string, uint32_t>> todo;
    for (const auto& kv : map->scripts)
        if (uint32_t sc = ScannerScriptNamed(kv.first)) todo.push_back({kv.first, sc});
    auto out = std::make_shared<std::map<std::string, Results>>();
    auto state = std::make_shared<std::map<std::string, std::pair<bool, bool>>>();
    auto jobMs = std::make_shared<double>(0);
    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceCounter(&q0);
    RunOnGameThreadAndWait([todo, out, state, jobMs] {
        LARGE_INTEGER j0;
        QueryPerformanceCounter(&j0);
        struct Done {
            LARGE_INTEGER& a;
            double& ms;
            ~Done() {
                LARGE_INTEGER b, f;
                QueryPerformanceCounter(&b);
                QueryPerformanceFrequency(&f);
                ms = (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
            }
        } done{j0, *jobMs};
        uint32_t engine = U32(kTheScriptEngine);
        if (!Ptr(engine)) return;
        for (const auto& t : todo) {
            (*out)[t.first] = EvaluateScript(engine, t.second);
            uint8_t on = 0, once = 0;
            SafeRead(t.second + kScriptActive, &on, 1);
            SafeRead(t.second + kScriptOneShot, &once, 1);
            (*state)[t.first] = {on != 0, once != 0};
        }
    });
    g_eval = Evaluated();
    g_eval.folder = folder;
    g_eval.map = map;
    g_eval.results = *out;
    g_eval.state = *state;
    if (g_seenFolder != folder) g_seenOn.clear(), g_seenFolder = folder;
    for (const auto& kv : g_eval.state)
        if (kv.second.first) g_seenOn.insert(kv.first);
    g_eval.scripts = (int)todo.size();
    // Check the counts against the data: a game update may change a map.
    std::vector<std::string> drop;
    for (const auto& kv : g_eval.results) {
        size_t n = 0;
        for (const auto& c : kv.second) n += c.size();
        if (n != map->scripts.at(kv.first).size()) drop.push_back(kv.first);
    }
    for (const std::string& d : drop) ++g_eval.mismatched, g_eval.results.erase(d);
    g_eval.at = GetTickCount();
    // How much of a game frame the evaluation takes, and the wait for it (once a minute).
    QueryPerformanceCounter(&q1);
    QueryPerformanceFrequency(&qf);
    static DWORD logged = 0;
    if (!logged || GetTickCount() - logged > 60000) {
        logged = GetTickCount();
        wchar_t b[160];
        swprintf_s(b, L"objtrace: %d scripts evaluated in %.1f ms on the game thread, %.1f ms with the wait", g_eval.scripts,
                   *jobMs, (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart);
        LogLine(b);
    }
    return true;
}

bool Trace(const std::string& objectiveTag, Tracer& tr, bool logIt) {
    if (!Evaluate()) return false;
    auto o = g_eval.map->objectives.find(Up(objectiveTag));
    if (o == g_eval.map->objectives.end()) return false;
    tr.map = g_eval.map;
    tr.results = &g_eval.results;
    tr.state = &g_eval.state;
    for (const std::string& sc : o->second) tr.Script(sc, 0);
    if (logIt) {
        std::wstring log = L"objtrace: " + Widen(objectiveTag.c_str()) + L" in " + Widen(g_eval.folder.c_str()) + L", " +
                           std::to_wstring(g_eval.scripts) + L" scripts read, " + std::to_wstring(g_eval.mismatched) + L" mismatched;";
        for (const std::wstring& l : tr.log) log += L" [" + l + L"]";
        LogLine(log);
    }
    return true;
}
}  // namespace

std::wstring ObjTraceExplain(const std::string& objectiveTag) {
    Tracer tr;
    if (!Trace(objectiveTag, tr, true) || tr.lines.empty()) return L"";
    std::wstring t = L"Игра ждёт: ";
    for (size_t i = 0; i < tr.lines.size(); ++i) t += (i ? L"; " : L"") + tr.lines[i];
    return t + L".";
}

bool ObjTraceStep(const std::string& objectiveTag, float& x, float& y, std::wstring& words) {
    ObjTraceStepInfo st;
    if (!ObjTraceStepFull(objectiveTag, st)) return false;
    x = st.x, y = st.y, words = st.words;
    return true;
}

bool ObjTraceStepFull(const std::string& objectiveTag, ObjTraceStepInfo& out) {
    Tracer tr;
    if (!Trace(objectiveTag, tr, false) || tr.places.empty()) return false;
    const Tracer::Place& p = tr.places[0];
    out.x = p.x, out.y = p.y, out.words = p.words, out.enter = p.enter, out.alone = p.alone, out.reach = p.reach;
    return true;
}

int ObjTraceGateStep(const std::string& area, float& x, float& y, std::wstring& words) {
    if (!Evaluate()) return -1;
    auto g = g_eval.map->gates.find(Up(area));
    if (g == g_eval.map->gates.end()) return -1;
    Tracer tr;
    tr.map = g_eval.map;
    tr.results = &g_eval.results;
    tr.state = &g_eval.state;
    for (const std::string& sc : g->second) tr.Script(sc, 0);
    if (tr.places.empty()) return 0;
    x = tr.places[0].x, y = tr.places[0].y;
    words = tr.places[0].words;
    return 1;
}

namespace {
const Map* g_onceMap = nullptr;  // the map ObjTraceIsOnce asks, looked up again every 2 s and on a new game
DWORD g_onceAt = 0;
}  // namespace

bool ObjTraceIsOnce(const std::string& upperName) {
    if (!g_onceAt || GetTickCount() - g_onceAt > 2000) {
        std::string folder;
        g_onceMap = CurrentMap(&folder);
        g_onceAt = GetTickCount();
    }
    return g_onceMap && g_onceMap->once.count(upperName) != 0;
}

void ObjTraceForget() {
    g_onceAt = 0;  // another map's once set answered for up to 2 s after a load (audit 4)
    g_seenOn.clear();
    g_eval = Evaluated();
}
