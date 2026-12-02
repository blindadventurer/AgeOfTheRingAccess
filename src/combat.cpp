// Combat events: see combat.h.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>
#include <mutex>
#include "combat.h"
#include "coreapi.h"
#include "log.h"
#include "memory.h"
#include "speech.h"

namespace {

// "mov eax, 0xBA4220; call 0xA3CEF0" (EH prolog), the same shape as executeAction's head in hints.cpp:
// the first 5 bytes are position independent, the stub runs them again before jumping back.
constexpr uintptr_t kAttemptDamage = 0x8C3FA3;
const uint8_t kExpected[10] = {0xB8, 0x20, 0x42, 0xBA, 0x00, 0xE8, 0x43, 0x8F, 0x17, 0x00};
constexpr uint32_t kBodyObject = 8, kInfoSource = 8, kInfoType = 0x10, kObjId = 0x74, kObjDead = 0x458;
constexpr int kWatchMax = 32, kRing = 256;

volatile uint32_t g_watch[kWatchMax];
volatile LONG g_watchCount = 0;
struct Hit {
    uint32_t victim, source, type;
};
Hit g_ring[kRing];
volatile LONG g_head = 0;  // written by the game thread only
LONG g_tail = 0;           // read by the mod thread only
bool g_hooked = false;

void __cdecl OnDamage(uintptr_t bodyArg, uintptr_t info) {
    __try {
        uint32_t body = (uint32_t)bodyArg;
        if (!body || !info) return;
        uint32_t obj = *reinterpret_cast<uint32_t*>(body - kBodyObject);
        LONG n = g_watchCount;
        for (LONG i = 0; i < n && i < kWatchMax; ++i) {
            if (g_watch[i] != obj) continue;
            LONG h = g_head;
            g_ring[h % kRing] = {obj, *reinterpret_cast<uint32_t*>(info + kInfoSource), *reinterpret_cast<uint32_t*>(info + kInfoType)};
            InterlockedExchange(&g_head, h + 1);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::mutex g_lock;
std::vector<std::pair<uint32_t, std::wstring>> g_heroes;  // watched, with names
std::map<uint32_t, std::wstring> g_names;                  // object id -> name
struct Fight {
    DWORD lastHit = 0, lastSaid = 0;
};
std::map<uint32_t, Fight> g_fights;  // hero object -> its fight
std::map<uint32_t, std::wstring> g_alive;  // hero object -> name, as last watched

uint32_t U32(uintptr_t a) {
    uint32_t v = 0;
    SafeReadU32(a, v);
    return v;
}

}  // namespace

void CombatInstallHook() {
    if (g_hooked) return;
    if (!CoreApi() || !CoreApi()->hookDamage) {
        LogLine(L"combat: the loader has no attemptDamage hook");
        return;
    }
    CoreHooks()->damage = OnDamage;  // the loader's stub calls it (body interface, DamageInfo*)
    g_hooked = true;
    LogLine(L"combat: damage handler given to the loader");
}

void CombatWatch(const std::vector<std::pair<uint32_t, std::wstring>>& heroes, std::map<uint32_t, std::wstring>&& names) {
    std::lock_guard<std::mutex> l(g_lock);
    // Deaths: a hero watched last time and not now, whose object carries the dead bit.
    for (const auto& kv : g_alive) {
        bool still = false;
        for (const auto& h : heroes) still |= h.first == kv.first;
        if (still) continue;
        uint8_t dead = 0;
        if (SafeRead(kv.first + kObjDead, &dead, 1) && (dead & 1)) {
            LogLine(L"combat: died " + kv.second);
            Speak(L"Погиб: " + kv.second, false);
        }
    }
    g_alive.clear();
    for (const auto& h : heroes) g_alive[h.first] = h.second;
    g_heroes = heroes;
    g_names = std::move(names);
    LONG n = 0;
    for (const auto& h : heroes) {
        if (n >= kWatchMax) break;
        g_watch[n++] = h.first;
    }
    InterlockedExchange(&g_watchCount, n);
}

void CombatForget() {
    std::lock_guard<std::mutex> l(g_lock);
    g_alive.clear();
    g_heroes.clear();
    g_names.clear();
    g_fights.clear();
    InterlockedExchange(&g_watchCount, 0);
}

void CombatTick() {
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (!g_hooked || now - last < 300) return;
    last = now;
    LONG head = g_head;
    if (head - g_tail > kRing) g_tail = head - kRing;
    std::lock_guard<std::mutex> l(g_lock);
    for (; g_tail < head; ++g_tail) {
        Hit h = g_ring[g_tail % kRing];
        Fight& f = g_fights[h.victim];
        bool fresh = now - f.lastHit > 15000;
        f.lastHit = now;
        if (!fresh || now - f.lastSaid < 15000) continue;
        f.lastSaid = now;
        std::wstring hero, attacker;
        for (const auto& x : g_heroes) if (x.first == h.victim) hero = x.second;
        // Only sources the scan lists as other sides: a healer, an ally's splash or a script's damage
        // (source 0) is not an attack worth a word.
        auto it = g_names.find(h.source);
        attacker = it != g_names.end() ? it->second : std::wstring();
        if (hero.empty() || attacker.empty()) {
            f.lastSaid = 0;
            continue;
        }
        std::wstring t = hero + L": атакует " + attacker;
        wchar_t b[80];
        swprintf_s(b, L" (source id %u, damage type %u)", h.source, h.type);
        LogLine(L"combat: " + t + b);
        Speak(t, false);
    }
}
