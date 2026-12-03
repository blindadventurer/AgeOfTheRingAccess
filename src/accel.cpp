// The accelerator of Claude's live runs (goal 3 of ЦЕЛИ.txt, 2026-12-03): dev-server commands only, no
// player keys. It shortens a live pass of a mission without changing what the mission's scripts see: the
// kills are the game's own Object::kill (as the script action NAMED_KILL), the teleport the game's own
// Object::teleport (as UNIT_TELEPORT_TO_WAYPOINT), the speed the game's own frame limit setter.
//   kill visible | near <metres> | selected-target | obj <hex>   [dry]
//   immortal on|off
//   teleport <hex object> | <x> <y> [z]
//   speed <multiplier> | speed      (the frame limit times the multiplier; no argument: logic frames per second)
// Which objects a kill takes: only those the game itself calls enemies of the local player (relationship 0,
// Player_GetRelationshipToTeam 0x6ADBEB), not buildings (a mission's base can be its story) unless named by
// "obj", and none of data\protect.txt for the running map (tools\make_protect.py: what the scripts want alive
// or lose the mission on).
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "devserver.h"
#include "gamethread.h"
#include "log.h"
#include "memory.h"
#include "roads.h"
#include "scanner.h"
#include "training.h"

namespace {

// TheGameEngine [0xDE4324] (Win32GameEngine, vtable 0xBD84E0, made at 0x6443B0); vt+0x48 = 0x66F0FD
// setFramesPerSecondLimit: "mov [ecx+0xC], arg" (Ghidra 2026-12-03). The game calls it with
// TheGlobalData->FramesPerSecondLimit (+0x28) when the script engine resets (0x609685) and with the host's
// value at a network game's start (0x779A3D, message 0x1E). The frame limiter (0x63A196) sleeps until
// 1000 / ([engine+0xC] * scalar 0xD9F498) ms have passed, when the limit is on (0xDE4320, from
// TheGlobalData +0x26 UseFPSLimit in a single player game). TheGameLogic [0xDE412C] +0x40 = the logic frame.
constexpr uintptr_t kTheGameEngine = 0xDE4324, kSetFpsLimit = 0x66F0FD, kTheGameLogic = 0xDE412C;
constexpr uint32_t kEngineFpsLimit = 0xC, kLogicFrame = 0x40;
constexpr uintptr_t kTheGlobalData = 0xDE4364;
constexpr uint32_t kGlobalFpsLimit = 0x28;

std::map<std::string, std::map<std::string, std::wstring>> g_protect;  // map folder -> TEMPLATE -> why
std::wstring g_modDir;
int g_baseFps = 0;

std::string Upper(std::string s) {
    for (char& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::wstring W(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::string N(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

void LoadProtect() {
    g_protect.clear();
    std::ifstream f(g_modDir + L"\\protect.txt", std::ios::binary);
    std::string line, map;
    while (std::getline(f, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') { map = Upper(line.substr(1, line.size() - 2)); continue; }
        size_t a = line.find('|');
        if (a == std::string::npos || map.empty()) continue;
        g_protect[map][Upper(Trim(line.substr(0, a)))] = W(Trim(line.substr(a + 1)));
    }
}

std::string MapNow() { return Upper(RoadsMapName(ScannerObjectiveTags())); }

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}

bool Reference(float& x, float& y, float& z) {
    std::vector<uint32_t> sel = ScannerSelection();
    return !sel.empty() && ScannerPosition(sel[0], x, y, z);
}

std::wstring Hex(uint32_t v) {
    wchar_t b[16];
    swprintf_s(b, L"%08X", v);
    return b;
}

// kill <how> [dry]
std::wstring Kill(const std::wstring& args) {
    std::wstringstream ss(args);
    std::wstring how, a1, part;
    ss >> how;
    bool dry = false, force = false;
    for (std::wstring w; ss >> w;) {
        if (w == L"dry") dry = true;
        else if (w == L"force") force = true;
        else part += (part.empty() ? L"" : L" ") + w;
    }
    a1 = part;
    std::wstring want;  // "name": a part of the name or template, any case
    for (wchar_t c : part) want += (wchar_t)towlower(c);
    std::vector<ScannerFoe> foes = ScannerFoes();
    std::map<std::string, std::wstring> none;
    auto pm = g_protect.find(MapNow());
    const std::map<std::string, std::wstring>& prot = pm == g_protect.end() ? none : pm->second;
    float rx = 0, ry = 0, rz = 0, range = 0;
    uint32_t only = 0;
    if (how == L"near") {
        range = (float)_wtof(a1.c_str()) * 10.f;
        if (range <= 0) return L"usage: kill near <metres> [dry]\n";
        if (!Reference(rx, ry, rz)) return L"nothing selected: the distance is from the first selected unit\n";
    } else if (how == L"selected-target") {
        only = ScannerCurrentObject();
        if (!only) return L"the scanner's cursor is on no object\n";
    } else if (how == L"obj") {
        only = (uint32_t)wcstoul(a1.c_str(), nullptr, 16);
        if (!only) return L"usage: kill obj <hex> [dry]\n";
    } else if (how == L"name") {
        if (want.empty()) return L"usage: kill name <part of the name or template> [force] [dry]\n";
    } else if (how != L"visible") {
        return L"usage: kill visible | near <metres> | selected-target | obj <hex> | name <part>   [force] [dry]\n";
    }
    auto named = [&want](const ScannerFoe& f) {
        std::wstring n = f.name + L" " + W(f.tmpl);
        for (wchar_t& c : n) c = (wchar_t)towlower(c);
        return n.find(want) != std::wstring::npos;
    };
    std::vector<uint32_t> take;
    std::wstring out;
    int notEnemy = 0, building = 0, hidden = 0, tooFar = 0, kept = 0;
    std::set<uint32_t> keptHordes;
    for (const ScannerFoe& f : foes) {
        if (only && f.addr != only && f.horde != only) continue;
        if (how == L"name" && !named(f)) continue;
        // force: an object the game does not call an enemy (allied or neutral side), named by Claude: an
        // objective's "уничтожить: X" whose target is no enemy unit (Pelargir's firepot cache, side Fellowship on a
        // story player). Never the player's own, never a protected one.
        bool picked = only || how == L"name";
        if ((f.relation != 0 || !f.other) && !(force && picked)) { ++notEnemy; continue; }
        if (f.building && !picked) { ++building; continue; }
        auto p = prot.find(f.tmpl);
        if (p != prot.end()) {
            if (!f.horde) out += L"kept " + Hex(f.addr) + L" " + f.name + L" [" + W(f.tmpl) + L"]: " + p->second + L"\n";
            ++kept;
            continue;
        }
        if (how == L"visible" && f.hidden) { ++hidden; continue; }
        if (range > 0 && std::hypot(f.x - rx, f.y - ry) > range) { ++tooFar; continue; }
        take.push_back(f.addr);
        if (!f.horde) out += (dry ? L"would kill " : L"kill ") + Hex(f.addr) + L" " + f.name + L" [" + W(f.tmpl) + L"]\n";
    }
    if (only && take.empty() && out.empty()) out += L"not taken: the object is not an enemy of the game's own word (or no such object)\n";
    int done = dry || take.empty() ? 0 : TrainingKillObjects(take);
    wchar_t b[260];
    swprintf_s(b, L"%s %zu objects (soldiers included), killed %d; left out: not enemies %d, buildings %d, under the shroud %d, too far %d, protected %d\n",
               dry ? L"dry run:" : L"taken", take.size(), done, notEnemy, building, hidden, tooFar, kept);
    out += b;
    if (!dry) LogLine(L"accel: kill " + args + L": " + b);
    return out;
}

std::wstring Immortal(const std::wstring& a) {
    if (a != L"on" && a != L"off") return std::wstring(L"usage: immortal on|off (now ") + (TrainingImmortal() ? L"on" : L"off") + L")\n";
    TrainingSetImmortal(a == L"on");
    LogLine(L"accel: immortal " + a);
    return L"immortal " + a + L"\n";
}

// teleport <hex object> | <x> <y> [z]: the selected units, each a place of its own around the point (as RescueUnit).
std::wstring Teleport(const std::wstring& a) {
    std::vector<uint32_t> sel = ScannerSelection();
    if (sel.empty()) return L"nothing selected\n";
    float x = 0, y = 0, z = 0, z0 = 0, sx, sy;
    int n = swscanf_s(a.c_str(), L"%f %f %f", &x, &y, &z);
    std::wstring what;
    if (n >= 2 && a.find(L' ') != std::wstring::npos) {
        if (n < 3) {
            if (!ScannerPosition(sel[0], sx, sy, z0)) return L"cannot read the selected unit's position\n";
            z = z0;
        }
        what = L"the point";
    } else {
        uint32_t o = (uint32_t)wcstoul(a.c_str(), nullptr, 16);
        if (!o || !ScannerPosition(o, x, y, z)) return L"usage: teleport <hex object> | <x> <y> [z]\n";
        what = ScannerNameOf(o);
    }
    std::wstring out;
    int moved = 0;
    for (size_t i = 0; i < sel.size() && i < 40; ++i) {
        double ang = 6.2831853 * (double)i / (double)sel.size();
        float r = sel.size() == 1 && what == L"the point" ? 0.f : 35.f;
        float tx = x + r * (float)std::cos(ang), ty = y + r * (float)std::sin(ang);
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        TeleportObject(sel[i], tx, ty, z, done);
        if (done) { WaitForSingleObject(done, 1000); CloseHandle(done); }
        float ax = 0, ay = 0, az = 0;
        ScannerPosition(sel[i], ax, ay, az);
        wchar_t b[160];
        swprintf_s(b, L"%08X to (%.0f, %.0f, %.0f), now (%.0f, %.0f, %.0f)\n", sel[i], tx, ty, z, ax, ay, az);
        out += b;
        moved += std::hypot(ax - tx, ay - ty) < 50.f;
    }
    LogLine(L"accel: teleport " + std::to_wstring(moved) + L" of " + std::to_wstring(sel.size()) + L" to " + what);
    return out + L"moved " + std::to_wstring(moved) + L" of " + std::to_wstring(sel.size()) + L"\n";
}

bool CallSetFps(uint32_t engine, int fps) {
    __try {
        reinterpret_cast<void(__thiscall*)(void*, int)>(kSetFpsLimit)(reinterpret_cast<void*>((uintptr_t)engine), fps);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Logic frames per second over 2 s (TheGameLogic +0x40).
double LogicRate() {
    uint32_t gl = U32(kTheGameLogic);
    if (!gl) return -1;
    uint32_t f0 = U32(gl + kLogicFrame);
    DWORD t0 = GetTickCount();
    Sleep(2000);
    uint32_t f1 = U32(gl + kLogicFrame);
    return (double)(f1 - f0) * 1000.0 / (double)(GetTickCount() - t0);
}

std::wstring Speed(const std::wstring& a) {
    uint32_t engine = U32(kTheGameEngine);
    if (!engine) return L"no game engine\n";
    // The setter must be the one read in Ghidra (8B 44 24 04 89 41 0C C2 04 00: mov eax,[esp+4]; mov [ecx+0xC],eax; ret 4).
    static const unsigned char kHead[] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x0C, 0xC2, 0x04, 0x00};
    int now = (int)U32(engine + kEngineFpsLimit);
    // The base is the game's own: TheGlobalData [0xDE4364] +0x28 FramesPerSecondLimit (its INI parse entry at
    // 0xBFF630 names that offset; the script engine's reset 0x609685 hands it to the setter). After a hot reload
    // the engine's value can still be a multiple set before (2026-12-03: "speed 2" gave 60 -> 120).
    int gd = (int)U32(U32(kTheGlobalData) + kGlobalFpsLimit);
    g_baseFps = gd >= 5 && gd <= 240 ? gd : (g_baseFps ? g_baseFps : now);
    wchar_t b[200];
    if (a.empty()) {
        swprintf_s(b, L"frame limit %d (base %d), logic frames per second %.1f\n", now, g_baseFps, LogicRate());
        return b;
    }
    double mult = _wtof(a.c_str());
    if (mult < 0.25 || mult > 8) return L"usage: speed <multiplier 0.25..8> | speed\n";
    if (memcmp(reinterpret_cast<const void*>(kSetFpsLimit), kHead, sizeof kHead) != 0)
        return L"the game's frame limit setter is not the one proven: not called\n";
    int fps = (std::max)(5, (int)std::lround(g_baseFps * mult));
    auto ok = std::make_shared<bool>(false);
    RunOnGameThreadAndWait([engine, fps, ok] { *ok = CallSetFps(engine, fps); });
    swprintf_s(b, L"frame limit %d -> %d (%s), logic frames per second now %.1f\n", now, (int)U32(engine + kEngineFpsLimit),
               *ok ? L"set" : L"FAILED", LogicRate());
    LogLine(std::wstring(L"accel: speed ") + b);
    return b;
}

}  // namespace

void AccelInit(const std::wstring& modDir) {
    g_modDir = modDir;
    LoadProtect();
    DevRegister("kill", L"visible | near <metres> | selected-target | obj <hex> | name <part> [force] [dry]: Object::kill on enemies of the game's own word (force: a named non-enemy), never protect.txt",
                [](const std::wstring& a) { return Kill(a); });
    DevRegister("immortal", L"on|off: own units immortal (the training menu's flag)", [](const std::wstring& a) { return Immortal(a); });
    DevRegister("teleport", L"<hex object> | <x> <y> [z]: the selected units there (Object::teleport)", [](const std::wstring& a) { return Teleport(a); });
    DevRegister("speed", L"[multiplier]: the game's frame limit times it; no argument: the logic frame rate now",
                [](const std::wstring& a) { return Speed(a); });
}
