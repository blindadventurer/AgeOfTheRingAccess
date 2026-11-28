#pragma once
// The bridge between the thin loader (AotRAccess.asi, stays in the game for the whole session) and
// the core (AotRAccessCore.dll, swapped while the game runs: hot reload).
//
// The loader owns everything that must outlive a core: the patches of game code (their stubs call
// the core through CoreCallbacks, or pass through while a pointer is null), the game window's
// subclass (kRunJobsMessage runs the core's game-thread jobs), the speech thread with Prism, and
// the save fix. The core fills CoreCallbacks in CoreStart and the loader clears them, on the game
// thread, before it stops and frees the core. A change of this file needs a loader rebuild and a
// game restart: bump kLoaderApiVersion so an old loader refuses a new core.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

constexpr int kLoaderApiVersion = 1;
constexpr UINT kRunJobsMessage = WM_APP + 0x4A41;    // "JA": the core's game-thread jobs
constexpr UINT kLoaderJobMessage = WM_APP + 0x4A42;  // the loader's own game-thread job

struct CoreCallbacks {
    // ScriptActions::executeAction (0x7CAFA5): ecx and the ScriptAction*.
    void(__cdecl* scriptAction)(uintptr_t scriptActions, uintptr_t action);
    // The script evaluator 0x60930F (nocatch): 0 run as usual, 1 answer false, 2 answer true.
    int(__cdecl* evaluate)(uintptr_t script, uintptr_t team);
    // ActiveBody::attemptDamage 0x8C3FA3: the body interface (ecx) and the DamageInfo*.
    void(__cdecl* damage)(uintptr_t body, uintptr_t info);
    // The window procedure got kRunJobsMessage.
    void(__cdecl* runJobs)();
    volatile LONG evaluateAny;  // the evaluator stub calls evaluate only while this is non-zero
};

struct LoaderApi {
    int version;                 // kLoaderApiVersion of the loader
    HWND window;                 // the game window (visible)
    const wchar_t* modDir;       // rotwk\scripts\AotRAccess
    const wchar_t* logPath;      // rotwk\scripts\AotRAccess.log
    int generation;              // 1 for the core loaded at game start, +1 per reload
    bool hookScriptAction, hookEvaluate, hookDamage, hookSaveFix;  // patched and working
    void(__cdecl* speak)(const wchar_t* text, bool interrupt);
    void(__cdecl* requestReload)();  // the loader reloads the core soon (from its own thread)
    CoreCallbacks* callbacks;
};

// Exports of the core.
typedef bool(__cdecl* CoreStartFn)(const LoaderApi* api);  // starts the core's threads
typedef void(__cdecl* CoreStopFn)();                       // stops them and waits
