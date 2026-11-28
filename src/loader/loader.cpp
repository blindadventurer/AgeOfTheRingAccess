// AotRAccess loader: the thin part of the mod that stays in the game (rotwk\scripts\AotRAccess.asi,
// loaded by Ultimate ASI Loader). It owns what must not be swapped (see loader_api.h): the game-code
// patches, the window subclass, speech and the save fix. The mod itself is the core,
// scripts\AotRAccess\AotRAccessCore.dll: the loader copies it to scripts\AotRAccess\live\ under a
// fresh name, loads the copy and calls CoreStart. When a new AotRAccessCore.dll appears (deploy.ps1
// while the game runs) or the core asks for it (dev server "reload"), the loader cuts the core off
// on the game thread, calls CoreStop, frees it and loads the new one: no game restart.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "../loader_api.h"
#include "../log.h"
#include "../memory.h"
#include "../speech.h"
#include "savefix.h"

#pragma comment(lib, "version.lib")
#pragma comment(lib, "shell32.lib")

namespace {

std::wstring g_modDir, g_logPath;
HWND g_wnd = nullptr;
WNDPROC g_original = nullptr;
bool g_unicode = true;
CoreCallbacks g_cb = {};
LoaderApi g_api = {};
volatile LONG g_reloadRequested = 0;

// ---- game-code patches ----------------------------------------------------------------------

// ScriptActions::executeAction 0x7CAFA5 starts with mov eax, 0xB977B3 (its EH state), then a call.
constexpr uintptr_t kExecuteAction = 0x7CAFA5;
const uint8_t kExecuteActionBytes[10] = {0xB8, 0xB3, 0x77, 0xB9, 0x00, 0xE8, 0x41, 0x1F, 0x27, 0x00};
uintptr_t g_executeActionResume = kExecuteAction + 5;
// The script evaluator 0x60930F (Script*, Team*), mov eax, 0xB80F76 first.
constexpr uintptr_t kEvaluate = 0x60930F;
const uint8_t kEvaluateBytes[5] = {0xB8, 0x76, 0x0F, 0xB8, 0x00};
uintptr_t g_evaluateResume = kEvaluate + 5;
// ActiveBody::attemptDamage 0x8C3FA3 (thiscall on the body interface, DamageInfo*), mov eax, 0xBA4220.
constexpr uintptr_t kAttemptDamage = 0x8C3FA3;
const uint8_t kAttemptDamageBytes[10] = {0xB8, 0x20, 0x42, 0xBA, 0x00, 0xE8, 0x43, 0x8F, 0x17, 0x00};
uintptr_t g_attemptDamageResume = kAttemptDamage + 5;

// Entry: [esp] return address, [esp+4] ScriptAction*, ecx ScriptActions.
__declspec(naked) void ExecuteActionStub() {
    __asm {
        pushad
        pushfd
        mov edx, g_cb.scriptAction
        test edx, edx
        je skip
        mov eax, [esp + 40]
        push eax
        push ecx
        call edx
        add esp, 8
    skip:
        popfd
        popad
        mov eax, 0x00B977B3
        jmp dword ptr [g_executeActionResume]
    }
}

// Entry: [esp] return address, [esp+4] Script*, [esp+8] Team*, ecx ScriptEngine.
__declspec(naked) void EvaluateStub() {
    __asm {
        cmp dword ptr [g_cb.evaluateAny], 0
        je run
        pushad
        mov edx, g_cb.evaluate
        test edx, edx
        je none
        mov eax, [esp + 40]
        push eax
        mov eax, [esp + 40]
        push eax
        call edx
        add esp, 8
        mov [esp + 28], eax
        popad
        test eax, eax
        je run
        cmp eax, 2
        je yes
        xor eax, eax
        ret 0xC
    yes:
        mov eax, 1
        ret 0xC
    none:
        popad
    run:
        mov eax, 0x00B80F76
        jmp dword ptr [g_evaluateResume]
    }
}

// Entry: [esp] return address, [esp+4] DamageInfo*, ecx the body interface.
__declspec(naked) void AttemptDamageStub() {
    __asm {
        pushad
        pushfd
        mov edx, g_cb.damage
        test edx, edx
        je skip
        mov eax, [esp + 40]
        push eax
        push ecx
        call edx
        add esp, 8
    skip:
        popfd
        popad
        mov eax, 0x00BA4220
        jmp dword ptr [g_attemptDamageResume]
    }
}

bool PatchJump(const wchar_t* name, uintptr_t site, const uint8_t* expected, size_t n, void* stub) {
    uint8_t code[16] = {};
    if (!SafeRead(site, code, n) || memcmp(code, expected, n) != 0) {
        LogLine(std::wstring(L"loader: ") + name + L" bytes differ, no hook");
        return false;
    }
    DWORD old = 0;
    auto at = reinterpret_cast<uint8_t*>(site);
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) {
        LogLine(std::wstring(L"loader: ") + name + L" VirtualProtect failed, no hook");
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)stub - (site + 5));
    at[0] = 0xE9;
    memcpy(at + 1, &rel, 4);
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    wchar_t b[120];
    swprintf_s(b, L"loader: %s hook installed at %08IX", name, site);
    LogLine(b);
    return true;
}

void InstallHooks() {  // on the game thread: no patched function can be mid-run
    g_api.hookScriptAction = PatchJump(L"executeAction", kExecuteAction, kExecuteActionBytes,
                                       sizeof kExecuteActionBytes, (void*)&ExecuteActionStub);
    g_api.hookEvaluate = PatchJump(L"evaluator", kEvaluate, kEvaluateBytes, sizeof kEvaluateBytes, (void*)&EvaluateStub);
    g_api.hookDamage = PatchJump(L"attemptDamage", kAttemptDamage, kAttemptDamageBytes, sizeof kAttemptDamageBytes,
                                 (void*)&AttemptDamageStub);
    g_api.hookSaveFix = SaveFixInstallHook();
}

void ClearCallbacks() {  // on the game thread: no stub is inside the core afterwards
    InterlockedExchange(&g_cb.evaluateAny, 0);
    g_cb.scriptAction = nullptr;
    g_cb.evaluate = nullptr;
    g_cb.damage = nullptr;
    g_cb.runJobs = nullptr;
}

// ---- the game thread --------------------------------------------------------------------------

void (*volatile g_loaderJob)() = nullptr;
HANDLE g_loaderJobDone = nullptr;

bool RunGuarded(void (*job)()) {
    __try {
        job();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

LRESULT CALLBACK WindowHook(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kRunJobsMessage) {
        if (auto run = g_cb.runJobs) run();
        return 0;
    }
    if (msg == kLoaderJobMessage) {
        if (auto job = g_loaderJob) {
            g_loaderJob = nullptr;
            if (!RunGuarded(job)) LogLine(L"loader: a game-thread job faulted");
            SetEvent(g_loaderJobDone);
        }
        return 0;
    }
    return g_unicode ? CallWindowProcW(g_original, h, msg, wp, lp) : CallWindowProcA(g_original, h, msg, wp, lp);
}

// Runs job on the game thread and waits for it, without a limit: freeing the core before the game
// thread has passed the cut would leave a stub calling freed code. Logs every 10 s of waiting.
void RunOnGameThreadBlocking(void (*job)()) {
    ResetEvent(g_loaderJobDone);
    g_loaderJob = job;
    PostMessageW(g_wnd, kLoaderJobMessage, 0, 0);
    for (int waited = 0; WaitForSingleObject(g_loaderJobDone, 10000) == WAIT_TIMEOUT;) {
        waited += 10;
        LogLine(L"loader: still waiting for the game thread, " + std::to_wstring(waited) + L" s");
        PostMessageW(g_wnd, kLoaderJobMessage, 0, 0);
    }
}

// ---- speech and the core ----------------------------------------------------------------------

void __cdecl ApiSpeak(const wchar_t* text, bool interrupt) {
    if (text) Speak(text, interrupt);
}
void __cdecl ApiRequestReload() { InterlockedExchange(&g_reloadRequested, 1); }

std::wstring CorePath() { return g_modDir + L"\\AotRAccessCore.dll"; }
std::wstring LiveDir() { return g_modDir + L"\\live"; }

HMODULE g_core = nullptr;
CoreStopFn g_coreStop = nullptr;
std::wstring g_coreCopy;
FILETIME g_coreTime = {};

bool FileTimeOf(const std::wstring& path, FILETIME& t, DWORD64* size = nullptr) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    t = a.ftLastWriteTime;
    if (size) *size = ((DWORD64)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    return true;
}

void DeleteOldCopies() {
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((LiveDir() + L"\\*.dll").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring p = LiveDir() + L"\\" + fd.cFileName;
        if (_wcsicmp(p.c_str(), g_coreCopy.c_str()) != 0) DeleteFileW(p.c_str());  // a loaded one refuses
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

bool LoadCore() {
    FILETIME t;
    if (!FileTimeOf(CorePath(), t)) {
        LogLine(L"loader: no " + CorePath() + L", the mod stays off");
        return false;
    }
    CreateDirectoryW(LiveDir().c_str(), nullptr);
    wchar_t name[64];
    swprintf_s(name, L"\\core-%d-%lu.dll", g_api.generation + 1, GetTickCount());
    std::wstring copy = LiveDir() + name;
    if (!CopyFileW(CorePath().c_str(), copy.c_str(), FALSE)) {
        LogLine(L"loader: cannot copy the core (error " + std::to_wstring(GetLastError()) + L")");
        return false;
    }
    HMODULE m = LoadLibraryW(copy.c_str());
    if (!m) {
        LogLine(L"loader: cannot load " + copy + L" (error " + std::to_wstring(GetLastError()) + L")");
        DeleteFileW(copy.c_str());
        return false;
    }
    auto start = reinterpret_cast<CoreStartFn>(GetProcAddress(m, "CoreStart"));
    auto stop = reinterpret_cast<CoreStopFn>(GetProcAddress(m, "CoreStop"));
    if (!start || !stop) {
        LogLine(L"loader: the core lacks CoreStart or CoreStop");
        FreeLibrary(m);
        DeleteFileW(copy.c_str());
        return false;
    }
    ++g_api.generation;
    g_core = m;
    g_coreStop = stop;
    g_coreCopy = copy;
    g_coreTime = t;
    LogLine(L"loader: core generation " + std::to_wstring(g_api.generation) + L" loaded from " + copy);
    if (!start(&g_api)) {
        LogLine(L"loader: CoreStart refused (API version?)");
        return false;
    }
    DeleteOldCopies();
    return true;
}

void UnloadCore() {
    if (!g_core) return;
    RunOnGameThreadBlocking(ClearCallbacks);
    if (g_coreStop) g_coreStop();
    FreeLibrary(g_core);
    g_core = nullptr;
    g_coreStop = nullptr;
    DeleteFileW(g_coreCopy.c_str());
    g_coreCopy.clear();
    LogLine(L"loader: core stopped and freed");
}

// True when the core file has a new write time and has held it (and its size) for a second, so
// a copy still being written is not loaded.
bool NewCoreReady() {
    FILETIME t;
    DWORD64 size = 0;
    if (!FileTimeOf(CorePath(), t, &size) || CompareFileTime(&t, &g_coreTime) == 0) return false;
    Sleep(1000);
    FILETIME t2;
    DWORD64 size2 = 0;
    if (!FileTimeOf(CorePath(), t2, &size2) || CompareFileTime(&t, &t2) != 0 || size != size2) return false;
    HANDLE f = CreateFileW(CorePath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;  // still open for writing
    CloseHandle(f);
    return true;
}

// ---- start ------------------------------------------------------------------------------------

std::wstring ModulePath(HMODULE m) {
    wchar_t p[MAX_PATH] = L"";
    GetModuleFileNameW(m, p, MAX_PATH);
    return p;
}

std::wstring FileVersion(const std::wstring& path) {
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return L"none";
    std::string buf(size, '\0');
    if (!GetFileVersionInfoW(path.c_str(), 0, size, &buf[0])) return L"none";
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(&buf[0], L"\\", (void**)&fi, &len) || !fi) return L"none";
    wchar_t v[64];
    swprintf_s(v, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS),
               LOWORD(fi->dwFileVersionLS));
    return v;
}

std::wstring LoadedModuleInfo(const wchar_t* name) {
    HMODULE m = GetModuleHandleW(name);
    if (!m) return std::wstring(name) + L"=not loaded";
    std::wstring p = ModulePath(m);
    return std::wstring(name) + L"=" + p + L" (" + FileVersion(p) + L")";
}

BOOL CALLBACK FindVisibleWindow(HWND h, LPARAM found) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h)) {
        *(HWND*)found = h;
        return FALSE;
    }
    return TRUE;
}

DWORD WINAPI LoaderMain(LPVOID) {
    std::wstring exe = ModulePath(nullptr);
    LogLine(L"AotRAccess loader loaded | bits=" + std::to_wstring(sizeof(void*) * 8) + L" | build=" +
            std::wstring(_CRT_WIDE(__DATE__) L" " _CRT_WIDE(__TIME__)) + L" | pid=" +
            std::to_wstring(GetCurrentProcessId()) + L" | exe=" + exe + L" (" + FileVersion(exe) + L")");
    LogLine(L"cmdline: " + std::wstring(GetCommandLineW()));
    LogLine(L"loader: " + LoadedModuleInfo(L"winmm.dll") + L" | " + LoadedModuleInfo(L"dinput8.dll"));
    SpeechStart(g_modDir);

    for (int i = 0; i < 1200 && !g_wnd; ++i) {  // up to 2 minutes for the first visible window
        EnumWindows(FindVisibleWindow, (LPARAM)&g_wnd);
        if (!g_wnd) Sleep(100);
    }
    if (!g_wnd) {
        LogLine(L"loader: no visible window after 2 minutes, the mod stays off");
        return 0;
    }
    LogLine(L"window visible | " + LoadedModuleInfo(L"d3d9.dll"));
    g_unicode = IsWindowUnicode(g_wnd) != FALSE;
    g_original = reinterpret_cast<WNDPROC>(g_unicode ? SetWindowLongPtrW(g_wnd, GWLP_WNDPROC, (LONG_PTR)WindowHook)
                                                     : SetWindowLongPtrA(g_wnd, GWLP_WNDPROC, (LONG_PTR)WindowHook));
    if (!g_original) {
        LogLine(L"loader: subclassing the window failed, the mod stays off");
        return 0;
    }
    g_loaderJobDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    RunOnGameThreadBlocking(InstallHooks);

    g_api.version = kLoaderApiVersion;
    g_api.window = g_wnd;
    g_api.modDir = g_modDir.c_str();
    g_api.logPath = g_logPath.c_str();
    g_api.speak = ApiSpeak;
    g_api.requestReload = ApiRequestReload;
    g_api.callbacks = &g_cb;
    LoadCore();

    for (;;) {
        Sleep(500);
        bool asked = InterlockedExchange(&g_reloadRequested, 0) != 0;
        if (!asked && !NewCoreReady()) continue;
        LogLine(asked ? L"loader: reload asked by the core" : L"loader: a new core file, reloading");
        UnloadCore();
        if (!LoadCore()) Speak(L"Не удалось загрузить мод, смотрите журнал.", true);
    }
}

}  // namespace

// Ultimate ASI Loader calls this after LoadLibrary, outside the loader lock.
extern "C" __declspec(dllexport) void InitializeASI() {}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        std::wstring self = ModulePath(module);  // ...\scripts\AotRAccess.asi
        std::wstring base = self.substr(0, self.rfind(L'.'));
        g_logPath = base + L".log";
        g_modDir = base;  // ...\scripts\AotRAccess
        LogInit(g_logPath);
        HANDLE t = CreateThread(nullptr, 0, LoaderMain, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
