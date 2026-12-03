// AotRAccess core: accessibility mod for Age of the Ring (BFME2 RotWK, SAGE, 32-bit).
// The loader (loader/loader.cpp, rotwk\scripts\AotRAccess.asi) loads this DLL
// (scripts\AotRAccess\AotRAccessCore.dll, run from a copy) and calls CoreStart; for a hot reload
// it cuts the hooks off, calls CoreStop and frees it. CoreStart only starts the worker thread.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <cstdio>
#include "accel.h"
#include "commands.h"
#include "game.h"
#include "gamethread.h"
#include "hints.h"
#include "objtrace.h"
#include "combat.h"
#include <shellapi.h>
#include "log.h"
#include "menu.h"
#include "nocatch.h"
#include "objects_db.h"
#include "coreapi.h"
#include "devserver.h"
#include "scanner.h"
#include "screens.h"
#include "screentext.h"
#include "speech.h"
#include "tactics.h"
#include "training.h"
#include "waves.h"
#include "wotr.h"
#include "wotrsetup.h"
#include "spells.h"
#include "strings.h"

#pragma comment(lib, "version.lib")
#pragma comment(lib, "shell32.lib")

static std::wstring g_modDir;  // rotwk\scripts\AotRAccess (prism.dll lives here)

static std::wstring ModulePath(HMODULE m) {
    wchar_t p[MAX_PATH] = L"";
    GetModuleFileNameW(m, p, MAX_PATH);
    return p;
}

static std::wstring FileVersion(const std::wstring& path) {
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return L"none";
    std::string buf(size, '\0');
    if (!GetFileVersionInfoW(path.c_str(), 0, size, &buf[0])) return L"none";
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(&buf[0], L"\\", (void**)&fi, &len) || !fi) return L"none";
    wchar_t v[64];
    swprintf_s(v, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
               HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
    return v;
}

// The folder after "-mod" on the command line (the AotR folder), else the game folder.
static std::wstring ModFolderFromCommandLine(const std::wstring& fallback) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring result = fallback;
    for (int i = 0; argv && i + 1 < argc; ++i)
        if (_wcsicmp(argv[i], L"-mod") == 0) result = argv[i + 1];
    if (argv) LocalFree(argv);
    while (!result.empty() && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
    return result;
}

static const LoaderApi* g_api = nullptr;
static volatile LONG g_stop = 0;
static HANDLE g_worker = nullptr;

const LoaderApi* CoreApi() { return g_api; }
CoreCallbacks* CoreHooks() { return g_api ? g_api->callbacks : nullptr; }
bool CoreStopping() { return g_stop != 0; }

static DWORD WINAPI Worker(LPVOID) {
    std::wstring exe = ModulePath(nullptr);
    LogLine(L"AotRAccess core loaded | generation " + std::to_wstring(g_api->generation) + L" | build=" +
            std::wstring(_CRT_WIDE(__DATE__) L" " _CRT_WIDE(__TIME__)) + L" | exe=" + exe + L" (" + FileVersion(exe) + L")");
    HWND wnd = g_api->window;
    Speak(g_api->generation == 1 ? L"AotR Access загружен." : L"Мод обновлён.", true);

    if (!game::VersionGate()) {
        LogLine(L"version gate: unknown game.dat build, menu reading stays off");
        Speak(L"Неизвестная версия игры, чтение меню выключено.", false);
        return 0;
    }
    LogLine(L"version gate: game.dat 2.01 code matches");
    ScreensInit(g_modDir);
    std::wstring gameFolder = exe.substr(0, exe.find_last_of(L'\\'));
    std::wstring modFolder = ModFolderFromCommandLine(gameFolder);
    StringsLoad(modFolder, gameFolder);
    ObjectsDbLoad(modFolder);
    SpellsLoad(modFolder);
    MenuInit(wnd);
    ScannerInit(wnd, g_modDir);
    AccelInit(g_modDir);
    WotrDataInit(g_modDir);
    WavesInit(g_modDir);
    HintsInit(g_modDir);
    ObjTraceInit(g_modDir);
    NoCatchInit(g_modDir);
    WotrInit(modFolder);
    WotrSetupInit(modFolder);
    GameThreadInit(wnd);
    // The hooks themselves are the loader's; these hand it the core's handlers, on the game thread
    // so a handler starts between two calls of the hooked function.
    RunOnGameThread(HintsInstallHook);
    RunOnGameThread(NoCatchInstallHook);
    RunOnGameThread(CombatInstallHook);
    DevServerStart();

    // Mod loop: screen and menu watchers every 100 ms, keys checked every 20 ms.
    bool dumpHeld = false;
    for (int tick = 0; !g_stop; ++tick) {
        Sleep(20);
        if (tick % 5 == 0) { ScreensTick(); MenuTick(); ScannerTick(); TacticsTick(); }
        DevPump();  // dev server commands, on this thread with the scanner's state
        if (tick % 25 == 0) ScreenTextTick();
        bool focused = false;
        if (HWND fg = GetForegroundWindow()) {
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            focused = pid == GetCurrentProcessId();
        }
        focused = focused || DevFakeFocus();  // a dev server "key" command
        WotrKeys(focused);
        ScreenTextKeys(focused);
        if (!WotrActive()) MenuKeys(focused);
        TrainingKeys(focused);
        CommandsKeys(focused);
        ScannerKeys(focused);
        ScannerClickKeys(focused);
        TacticsKeys(focused);
        CameraKeys(focused);
        ScannerTestKeys(focused);
        HintsKeys(focused);
        bool dumpKey = focused && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                       (GetAsyncKeyState(VK_F12) & 0x8000);
        if (dumpKey && !dumpHeld) ScreensDump();
        dumpHeld = dumpKey;
    }
    DevServerStop();
    LogLine(L"core: worker stopped");
    return 0;
}

extern "C" __declspec(dllexport) bool __cdecl CoreStart(const LoaderApi* api) {
    if (!api || api->version != kLoaderApiVersion) {
        if (api && api->logPath) {
            LogInit(api->logPath);
            LogLine(L"core: loader API version " + std::to_wstring(api->version) + L", this core needs " +
                    std::to_wstring(kLoaderApiVersion) + L": restart the game");
        }
        return false;
    }
    g_api = api;
    LogInit(api->logPath);
    g_modDir = api->modDir;
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    return g_worker != nullptr;
}

// The loader has cut every hook off already. The worker ends its loop (or its start) and returns.
extern "C" __declspec(dllexport) void __cdecl CoreStop() {
    InterlockedExchange(&g_stop, 1);
    if (g_worker) {
        if (WaitForSingleObject(g_worker, 60000) == WAIT_TIMEOUT) LogLine(L"core: worker did not stop in 60 s");
        CloseHandle(g_worker);
        g_worker = nullptr;
    }
}
