// Development server: see devserver.h. Only a dev build (AOTR_DEV) listens; release builds keep the
// registry and DevNoteSpoken (cheap) but open no socket.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <vector>
#include "coreapi.h"
#include "devserver.h"
#include "log.h"
#include "scanner.h"
#include "speech.h"

#pragma comment(lib, "ws2_32.lib")

namespace {

constexpr u_short kPort = 27071;

struct Command {
    std::wstring help;
    DevHandler handler;
    bool onWorker = true;
};
// A command for the mod's worker thread (DevPump): the scanner, the tracer and their caches belong to
// that thread, and "steps" or "dump" run from the server's own thread raced the worker's scans (audit
// 2026-11-27: the script table, caches and the tracer's results were rebuilt by both at once).
struct Job {
    DevHandler handler;
    std::wstring args, out;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Job() {
        if (done) CloseHandle(done);
    }
};
std::mutex g_jobLock;
std::deque<std::shared_ptr<Job>> g_jobs;
std::mutex g_lock;
std::map<std::string, Command> g_commands;
std::deque<std::pair<DWORD, std::wstring>> g_spoken;  // tick, text
HANDLE g_thread = nullptr;
volatile LONG g_stop = 0;
SOCKET g_listen = INVALID_SOCKET;

// Keys a "key" command holds now (virtual-key codes).
std::mutex g_keyLock;
std::vector<int> g_heldKeys;
volatile LONG g_fakeFocus = 0;

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}

int KeyCode(const std::wstring& n) {
    static const std::map<std::wstring, int> names = {
        {L"ctrl", VK_CONTROL}, {L"control", VK_CONTROL}, {L"shift", VK_SHIFT}, {L"alt", VK_MENU},
        {L"pagedown", VK_NEXT}, {L"pgdn", VK_NEXT}, {L"pageup", VK_PRIOR}, {L"pgup", VK_PRIOR},
        {L"home", VK_HOME}, {L"end", VK_END}, {L"enter", VK_RETURN}, {L"return", VK_RETURN},
        {L"backspace", VK_BACK}, {L"esc", VK_ESCAPE}, {L"escape", VK_ESCAPE}, {L"tab", VK_TAB},
        {L"space", VK_SPACE}, {L"up", VK_UP}, {L"down", VK_DOWN}, {L"left", VK_LEFT}, {L"right", VK_RIGHT},
        {L"delete", VK_DELETE}, {L"del", VK_DELETE},
        {L"comma", VK_OEM_COMMA}, {L"period", VK_OEM_PERIOD}, {L"minus", VK_OEM_MINUS}, {L"equals", VK_OEM_PLUS},
        {L"lbracket", VK_OEM_4}, {L"rbracket", VK_OEM_6}, {L"semicolon", VK_OEM_1}, {L"quote", VK_OEM_7},
        {L"slash", VK_OEM_2}, {L"backslash", VK_OEM_5}, {L"backtick", VK_OEM_3}};
    auto it = names.find(n);
    if (it != names.end()) return it->second;
    if (n.size() == 1 && iswalnum(n[0])) return towupper(n[0]);
    if (n.size() >= 2 && n[0] == L'f') {
        int f = _wtoi(n.c_str() + 1);
        if (f >= 1 && f <= 12) return VK_F1 + f - 1;
    }
    return 0;
}

std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == sep) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::wstring SpokenSince(DWORD since) {
    std::lock_guard<std::mutex> l(g_lock);
    std::wstring out;
    for (const auto& s : g_spoken)
        if ((LONG)(s.first - since) >= 0) out += s.second + L"\n";
    return out.empty() ? L"(nothing spoken)\n" : out;
}

// key ctrl+pagedown home ...: each combination held 100 ms, then 250 ms apart; the answer is what
// the mod said from the first press until 1.5 s after the last.
std::wstring KeyCommand(const std::wstring& args) {
    std::vector<std::vector<int>> combos;
    for (const std::wstring& combo : Split(Lower(args), L' ')) {
        std::vector<int> keys;
        for (const std::wstring& k : Split(combo, L'+')) {
            int vk = KeyCode(k);
            if (!vk) return L"unknown key: " + k + L"\n";
            keys.push_back(vk);
        }
        combos.push_back(keys);
    }
    if (combos.empty() || combos.size() > 20) return L"usage: key ctrl+pagedown [home ...], at most 20\n";
    DWORD start = GetTickCount();
    InterlockedExchange(&g_fakeFocus, 1);
    for (const auto& keys : combos) {
        {
            std::lock_guard<std::mutex> l(g_keyLock);
            g_heldKeys = keys;
        }
        Sleep(100);
        {
            std::lock_guard<std::mutex> l(g_keyLock);
            g_heldKeys.clear();
        }
        Sleep(250);
    }
    Sleep(1500);
    InterlockedExchange(&g_fakeFocus, 0);
    return SpokenSince(start);
}

// Quiet mode (player's wish 2026-11-28: no speech while Claude presses keys in their game): the
// lines are still kept for "said" and "key", only the screen reader hears nothing. It ends by itself
// 90 s after the last command, so a forgotten "quiet on" never leaves the player without speech.
volatile LONG g_quietOn = 0;
volatile DWORD g_lastCommand = 0;

std::wstring Dispatch(const std::wstring& line) {
    g_lastCommand = GetTickCount();
    size_t sp = line.find(L' ');
    std::string name = Utf8(Lower(line.substr(0, sp)));
    std::wstring args = sp == std::wstring::npos ? L"" : line.substr(sp + 1);
    DevHandler h;
    bool onWorker = true;
    {
        std::lock_guard<std::mutex> l(g_lock);
        auto it = g_commands.find(name);
        if (it == g_commands.end()) return L"unknown command, try help\n";
        h = it->second.handler;
        onWorker = it->second.onWorker;
    }
    if (!onWorker) return h(args);
    auto job = std::make_shared<Job>();
    job->handler = h;
    job->args = args;
    {
        std::lock_guard<std::mutex> l(g_jobLock);
        g_jobs.push_back(job);
    }
    // The worker pumps every 20 ms; a reload ends it (g_stop), then the answer says so.
    for (DWORD start = GetTickCount(); GetTickCount() - start < 30000;) {
        if (WaitForSingleObject(job->done, 100) == WAIT_OBJECT_0) return job->out;
        if (g_stop) return L"the core is stopping\n";
    }
    return L"no answer from the mod's worker in 30 s\n";
}

void Serve(SOCKET c) {
    std::string in;
    char buf[1024];
    DWORD start = GetTickCount();
    while (in.find('\n') == std::string::npos && GetTickCount() - start < 3000) {
        int n = recv(c, buf, sizeof buf, 0);
        if (n <= 0) break;
        in.append(buf, n);
    }
    while (!in.empty() && (in.back() == '\n' || in.back() == '\r')) in.pop_back();
    std::wstring answer;
    if (!in.empty()) {
        LogLine(L"dev: " + Widen(in.c_str()));
        answer = Dispatch(Widen(in.c_str()));
    }
    std::string out = Utf8(answer);
    for (size_t off = 0; off < out.size();) {
        int n = send(c, out.data() + off, (int)(std::min<size_t>)(out.size() - off, 65536), 0);
        if (n <= 0) break;
        off += n;
    }
    shutdown(c, SD_SEND);
    closesocket(c);
}

DWORD WINAPI ServerThread(LPVOID) {
    while (!g_stop) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(g_listen, &set);
        timeval tv = {0, 200000};
        if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET c = accept(g_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        u_long blocking = 0;
        ioctlsocket(c, FIONBIO, &blocking);
        DWORD timeout = 3000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
        Serve(c);
    }
    return 0;
}

void RegisterBuiltins() {
    DevRegister("quiet", L"on|off: speech during key commands kept for said/key but not sent to the screen reader (ends 90 s after the last command)",
                [](const std::wstring& a) {
                    InterlockedExchange(&g_quietOn, a == L"on" ? 1 : 0);
                    return std::wstring(a == L"on" ? L"quiet on" : L"quiet off") + L"\n";
                });
    DevRegister("help", L"this list", [](const std::wstring&) {
        std::lock_guard<std::mutex> l(g_lock);
        std::wstring out;
        for (const auto& kv : g_commands) out += Widen(kv.first.c_str()) + L": " + kv.second.help + L"\n";
        return out;
    });
    DevRegister("ping", L"core build and generation", [](const std::wstring&) {
        return L"AotRAccess core, generation " + std::to_wstring(CoreApi() ? CoreApi()->generation : 0) + L", build " +
               std::wstring(_CRT_WIDE(__DATE__) L" " _CRT_WIDE(__TIME__)) + L"\n";
    });
    DevRegister("said", L"[n] the last n spoken lines (default 15)", [](const std::wstring& a) {
        size_t n = a.empty() ? 15 : (size_t)_wtoi(a.c_str());
        std::lock_guard<std::mutex> l(g_lock);
        std::wstring out;
        size_t from = g_spoken.size() > n ? g_spoken.size() - n : 0;
        for (size_t i = from; i < g_spoken.size(); ++i) out += g_spoken[i].second + L"\n";
        return out;
    });
    DevRegister("say", L"<text> speaks it", [](const std::wstring& a) {
        Speak(a, true);
        return std::wstring(L"ok\n");
    });
    // "key" waits for the worker to read the keys it holds: it must not run on the worker itself.
    DevRegister("key", L"<combo> [...] presses mod keys (ctrl+pagedown, shift+end, f5, comma, rbracket) and returns what was said",
                KeyCommand, false);
    DevRegister("dump", L"the scanner's current scan, every entry", [](const std::wstring&) {
        wchar_t dir[MAX_PATH], path[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        GetTempFileNameW(dir, L"aotr", 0, path);
        FILE* f = nullptr;
        // Byte mode: ScannerDump writes with fprintf (UTF-8 text). A "ccs=UTF-8" stream takes only wide
        // writes, and the CRT's invalid-parameter handler ended the game (0xC0000409 in the core,
        // 2026-11-28 23:04:43, the first dump through the dev server).
        if (_wfopen_s(&f, path, L"wb") || !f) return std::wstring(L"cannot open a temp file\n");
        ScannerDump(f);
        fclose(f);
        std::wstring out;
        if (!_wfopen_s(&f, path, L"rb") && f) {
            std::string bytes;
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) bytes.append(buf, n);
            fclose(f);
            int len = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
            out.resize(len > 0 ? len : 0);
            if (len > 0) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), &out[0], len);
        }
        DeleteFileW(path);
        return out.empty() ? std::wstring(L"(empty)\n") : out;
    });
    DevRegister("reload", L"reloads the core from AotRAccessCore.dll", [](const std::wstring&) {
        if (CoreApi() && CoreApi()->requestReload) CoreApi()->requestReload();
        return std::wstring(L"reload asked\n");
    });
}

}  // namespace

void DevRegister(const std::string& name, const std::wstring& help, DevHandler handler, bool onWorker) {
    std::lock_guard<std::mutex> l(g_lock);
    g_commands[name] = {help, std::move(handler), onWorker};
}

void DevPump() {
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard<std::mutex> l(g_jobLock);
            if (g_jobs.empty()) return;
            job = g_jobs.front();
            g_jobs.pop_front();
        }
        job->out = job->handler(job->args);
        SetEvent(job->done);
    }
}

void DevNoteSpoken(const std::wstring& text) {
    std::lock_guard<std::mutex> l(g_lock);
    g_spoken.emplace_back(GetTickCount(), text);
    while (g_spoken.size() > 300) g_spoken.pop_front();
}

bool DevFakeFocus() { return g_fakeFocus != 0; }

// Only while a "key" command presses keys (and 2 s after, for the lines it causes): the player's own
// keys between Claude's commands are always spoken (player 2026-11-28 23:18: "the mod fell off"
// when the 90 s window silenced their own presses too).
bool DevQuiet() {
    static DWORD lastFake = 0;
    if (g_fakeFocus) lastFake = GetTickCount();
    return g_quietOn && GetTickCount() - g_lastCommand < 90000 && GetTickCount() - lastFake < 2000;
}

SHORT ModKeyState(int vk) {
    SHORT real = (GetAsyncKeyState)(vk);
    // While a "key" command drives a game that is not in front, the player's own typing elsewhere is
    // not for the mod: their "ю" (VK_OEM_PERIOD) selected objects during a test (2026-11-27 15:37).
    if (g_fakeFocus) {
        DWORD pid = 0;
        if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
        if (pid != GetCurrentProcessId()) real = 0;
    }
    std::lock_guard<std::mutex> l(g_keyLock);
    for (int k : g_heldKeys) {
        bool match = k == vk || (k == VK_CONTROL && (vk == VK_LCONTROL || vk == VK_RCONTROL)) ||
                     (k == VK_SHIFT && (vk == VK_LSHIFT || vk == VK_RSHIFT)) ||
                     (k == VK_MENU && (vk == VK_LMENU || vk == VK_RMENU));
        if (match) return (SHORT)(real | 0x8000);
    }
    return real;
}

void DevServerStart() {
#ifdef AOTR_DEV
    RegisterBuiltins();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        LogLine(L"dev: WSAStartup failed");
        return;
    }
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(kPort);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    BOOL excl = TRUE;
    setsockopt(g_listen, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&excl, sizeof excl);
    if (g_listen == INVALID_SOCKET || bind(g_listen, (sockaddr*)&a, sizeof a) != 0 || listen(g_listen, 4) != 0) {
        LogLine(L"dev: cannot listen on 127.0.0.1:27071 (error " + std::to_wstring(WSAGetLastError()) + L")");
        if (g_listen != INVALID_SOCKET) closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        return;
    }
    g_stop = 0;
    g_thread = CreateThread(nullptr, 0, ServerThread, nullptr, 0, nullptr);
    LogLine(L"dev: server on 127.0.0.1:27071");
#endif
}

void DevServerStop() {
    InterlockedExchange(&g_stop, 1);
    if (g_thread) {
        WaitForSingleObject(g_thread, 30000);  // a "key" command ends within 10 s
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        WSACleanup();
    }
}
