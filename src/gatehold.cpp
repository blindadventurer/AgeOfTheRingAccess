// Gate hold: see gatehold.h.
//
// Script flags (game.dat 2.01, disassembly 2026-11-22): the FLAG condition (type 2, 0x6092F6 ->
// 0x608F49) gets the flag with 0x6082CF, which finds or inserts it in an STLport map at
// TheScriptEngine +0x191AC (0x6072F0: [map] header, root [header + 4], node +8 left, +0xC right,
// null-ended). The key is a pair of AsciiStrings at node +0x10 and +0x14 (built by 0x42C1CC,
// compared by 0x606604: first, then second), the value a byte at node +0x18 (0x608362). The mod
// only reads the map (no insert), matching the flag by the name after its last '/'.
// The gate: RBHelmsDeepGateDoorBigNew "Main Gate" (2523, 2585), the map's only one. Indestructible
// as UNIT_AFFECT_OBJECT_PANEL_FLAGS sets it (0x7C56FD): body at object +0x25C, vt+0x88 takes a bool.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>
#include "gatehold.h"
#include "game.h"
#include "gamethread.h"
#include "log.h"
#include "memory.h"
#include "menu.h"
#include "nocatch.h"
#include "scanner.h"
#include "speech.h"

namespace {

constexpr uintptr_t kTheScriptEngine = 0xDE3BAC;
constexpr uint32_t kFlagMap = 0x191AC, kNodeLeft = 0x08, kNodeRight = 0x0C, kNodeScope = 0x10, kNodeName = 0x14,
                   kNodeValue = 0x18;
constexpr uint32_t kObjBody = 0x25C, kBodySetIndestructible = 0x88;
const char* const kHoldFlag = "FLAG - GATE HOLD";
const char* const kStartedFlag = "FLAG - GATE ATTACK STARTED";
const char* const kGateTemplate = "RBHELMSDEEPGATEDOORBIGNEW";

bool g_held = false;     // the mod made the gate Indestructible and has not given it back
int g_phase = 0;         // what the hold covers: 1 before the gate attack, 2 the 240 s hold
bool g_offCleared = false;  // switch off: the gate given back once in this battle (a save may hold it)
uint32_t g_gate = 0;
DWORD g_last = 0, g_lastApply = 0;
int g_loggedHold = -2, g_loggedStarted = -2;

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}
bool Ptr(uint32_t v) { return v >= 0x10000 && v < 0x7FFF0000; }

std::string Upper(std::string s) {
    for (char& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

// -1: no such flag (another map, or not set yet); 0 or 1: its value.
int ReadFlag(const char* flagName, std::wstring* keys) {
    uint32_t engine = U32(kTheScriptEngine);
    if (!Ptr(engine)) return -1;
    uint32_t header = U32(engine + kFlagMap);
    if (!Ptr(header)) return -1;
    uint32_t root = U32(header + 4);
    std::vector<uint32_t> stack;
    if (Ptr(root) && root != header) stack.push_back(root);
    int found = -1, visited = 0;
    while (!stack.empty() && visited < 20000) {
        uint32_t node = stack.back();
        stack.pop_back();
        ++visited;
        std::string name = Upper(game::ReadAsciiString(U32(node + kNodeName)));
        size_t slash = name.rfind('/');
        if ((slash == std::string::npos ? name : name.substr(slash + 1)) == flagName) {
            uint8_t v = 0;
            SafeRead(node + kNodeValue, &v, 1);
            if (found < 1) found = v ? 1 : 0;
            if (keys) {
                std::string scope = game::ReadAsciiString(U32(node + kNodeScope));
                *keys += L" '" + Widen(scope.c_str()) + L"' '" + Widen(name.c_str()) + L"'=" + std::to_wstring(v);
            }
        }
        uint32_t l = U32(node + kNodeLeft), r = U32(node + kNodeRight);
        if (Ptr(l) && l != header) stack.push_back(l);
        if (Ptr(r) && r != header) stack.push_back(r);
    }
    return found;
}

bool GuardedBody(uint32_t body, uint32_t fn, bool on) {
    __try {
        reinterpret_cast<void(__thiscall*)(void*, int)>((uintptr_t)fn)(reinterpret_cast<void*>((uintptr_t)body), on ? 1 : 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// On the game thread.
void SetIndestructible(uint32_t obj, bool on) {
    uint32_t body = U32(obj + kObjBody), vt = Ptr(body) ? U32(body) : 0;
    uint32_t fn = Ptr(vt) ? U32(vt + kBodySetIndestructible) : 0;
    bool ok = Ptr(fn) && GuardedBody(body, fn, on);
    static int logged = -1;
    if (logged != (on ? 1 : 0) || !ok) {
        logged = on ? 1 : 0;
        wchar_t b[120];
        swprintf_s(b, L"gate hold: gate %08X indestructible %d %s", obj, on ? 1 : 0, ok ? L"set" : L"FAILED");
        LogLine(b);
    }
}

uint32_t FindGate() {
    uint32_t gate = 0;
    ScannerForEachObject([&](uint32_t p) {
        if (gate || ScannerObjectDead(p)) return;
        if (Upper(ScannerTemplateName(p)) == kGateTemplate) gate = p;
    });
    return gate;
}

// clear = false leaves the gate as it is: when the gate attack starts, the map's own cinematic
// ("Cinematic - Gate - Start") has just made it Indestructible until "Cinematic - Gate - Vulnerable".
void Release(const wchar_t* why, bool clear = true) {
    if (!g_held) return;
    g_held = false;
    g_phase = 0;
    uint32_t gate = g_gate;
    if (gate && clear) RunOnGameThread([gate] { SetIndestructible(gate, false); });
    LogLine(std::wstring(L"gate hold: released, ") + why + (clear ? L"" : L", left to the map"));
}

}  // namespace

void GateHoldTick() {
    DWORD now = GetTickCount();
    if (now - g_last < 1000) return;
    g_last = now;
    if (!MenuInBattle()) {
        g_held = false;  // a load or the menu: the game's own state comes back with the save
        g_phase = 0;
        g_offCleared = false;
        g_gate = 0;
        g_loggedHold = g_loggedStarted = -2;
        return;
    }
    int hold = ReadFlag(kHoldFlag, nullptr), started = ReadFlag(kStartedFlag, nullptr);
    if (hold != g_loggedHold || started != g_loggedStarted) {
        std::wstring keys;
        if (hold >= 0) ReadFlag(kHoldFlag, &keys);
        if (started >= 0) ReadFlag(kStartedFlag, &keys);
        LogLine(L"gate hold: flags hold " + std::to_wstring(hold) + L", attack started " + std::to_wstring(started) +
                (keys.empty() ? L"" : L", keys" + keys));
        g_loggedHold = hold;
        g_loggedStarted = started;
    }
    if (hold < 0 && started < 0) return;  // not Helm's Deep
    if (started < 0) started = 0;  // never set nor read yet: the map's lookup would make it 0
    // The gate destroyed loses the mission while "Gate Attack Started" is 0 (the rams on the
    // causeway during the Deeping Wall fight, Lose Condition clause 10) and while "Gate Hold" is 1
    // (clause 14). Between them the map keeps it Indestructible itself; after the hold it may fall.
    int phase = hold == 1 ? 2 : started == 0 ? 1 : 0;
    if (!g_gate || ScannerObjectDead(g_gate)) g_gate = FindGate();
    if (!NoCatchAssistOn()) {
        if (g_held) {
            Release(L"eased trials off");
        } else if (phase && !g_offCleared && g_gate) {
            uint32_t gate = g_gate;  // a save made while the mod held it keeps the flag
            RunOnGameThread([gate] { SetIndestructible(gate, false); });
            LogLine(L"gate hold: switch off, gate given back once");
        }
        g_offCleared = true;
        return;
    }
    g_offCleared = false;
    if (phase == 0) {
        if (g_held) {
            bool wasHold = g_phase == 2;
            Release(wasHold ? L"the hold ended" : L"the gate attack started", wasHold);
            if (wasHold) Speak(L"Ворота выстояли, отсчёт обороны кончился.", false);
        }
        return;
    }
    if (!g_gate) return;
    if (!g_held || phase != g_phase || now - g_lastApply > 5000) {  // again now and then: a script may clear it
        uint32_t gate = g_gate;
        RunOnGameThread([gate] { SetIndestructible(gate, true); });
        g_lastApply = now;
        if (!g_held || phase != g_phase) {
            bool first = !g_held;
            g_held = true;
            g_phase = phase;
            LogLine(phase == 1 ? L"gate hold: on before the gate attack, gate kept standing"
                               : L"gate hold: on for the 240 s hold, gate kept standing");
            if (phase == 2)
                Speak(L"Облегчение: пока идёт отсчёт обороны ворот, ворота не сломают.", false);
            else if (first)
                Speak(L"Облегчение: тараны не сломают главные ворота, пока идёт бой за стену.", false);
        }
    }
}
