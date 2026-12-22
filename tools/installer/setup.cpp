// AotR Access installer: one exe for players and testers. It holds no mod files: it downloads
// the newest release from GitHub (<repo>/releases, asset AotRAccess-<version>.zip), and updates
// itself to the installer published with that release when it is older. Running it again updates
// the mod, removes it, or collects the logs into one zip for a bug report.
//
// The release zip (make_release.ps1) mirrors the game's rotwk folder:
//   winmm.dll                    Ultimate ASI Loader, loads scripts\*.asi
//   scripts\AotRAccess.asi       the mod's loader
//   scripts\AotRAccess\          the mod's core, speech library, data files, licences, and
//     proven.txt                 "<SHA-256 of rotwk\game.dat> <AotR version>" of proven builds
//     setup.txt                  version=, sha256=, size= of the AotRAccess-Setup.exe beside it
//
// Steps: finds the game (AotR's registry keys, the installer's folder, or a folder by hand);
// shows a menu (install / update, collect logs, remove); waits while the game runs; downloads
// and unpacks the release (tar.exe); updates itself first when the release names a newer
// installer; asks when the engine is a build the mod does not know; replaces a foreign winmm.dll
// only with consent (kept as winmm.dll.before-access); copies the files and reads them back (an
// antivirus may take the loader away); writes scripts\AotRAccess\install.txt so that an update
// drops files the new release no longer has and removal deletes exactly what was put there.
//
// The shared parts (dialogs, files, HTTPS, self-update, the smaller crash dumps) come from
// BG3Access tools\installer\setup.cpp, the asi layout from DragonAgeAccess core\installer.
//
// Only standard Windows dialogs (message boxes and task dialogs with named buttons), which
// screen readers read at once.
//
// Command line (tests): /auto answers every question with its default and shows no window;
// /uninstall removes; /collect collects the logs, /collectto:<folder> into that folder;
// /game:<folder> uses that game folder; /appdata:<folder> replaces %APPDATA%\Age of the Ring;
// /source:<zip or folder> installs a local release instead of GitHub; /repo:<owner/name> reads
// releases of another repository; /check only finds, downloads and unpacks the newest release;
// /find only logs the game folders found; /en speaks English; /noselfupdate never updates the
// installer itself; /setupsource:<exe> takes that exe as the newer installer (it must match the
// release's setup.txt); /updated:<version>, /from:<url> are what a self-updated installer is
// started with.
// Log: %TEMP%\AotRAccess-setup.log (and rotwk\scripts\AotRAccess.setup.log).
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <exdisp.h>
#include <shlguid.h>
#include <shldisp.h>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>
#include <cstring>
#include <cstdint>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' " \
                        "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")

static const wchar_t kSetupVersion[] = L"1.0";
static const wchar_t kDefaultRepo[] = L"blindadventurer/AgeOfTheRingAccess";
static const wchar_t kMod[] = L"AotRAccess";
static const wchar_t kGamePage[] = L"https://ageofthering.net/download";
static const wchar_t kBackupSuffix[] = L".before-access";
// Ultimate ASI Loader 9.7.4 x86 (vendor\ual-9.7.4), what every release so far carries: tells our
// loader from a foreign one when the mod was unpacked by hand and has no install.txt.
static const char kKnownLoaderSha256[] = "d5a059aa467a7a7127c8f6169f79fa63ff0f55986ee9eb2fd9a281bebf2aa2e6";
// rotwk\game.dat of RotWK 2.01: every AotR engine so far keeps this PE time stamp (NOTEBOOK.md,
// Game), and the addresses the mod uses were re-checked on each. Another stamp is another engine.
static const DWORD kEngineStamp = 0x460DA09E;

static bool g_ru = true, g_auto = false, g_uninstall = false;
static volatile bool g_cancel = false;  // Cancel pressed in a busy dialog: downloads stop at the next read
static std::wstring g_gameArg, g_appDataArg, g_source, g_collectArg, g_repo = kDefaultRepo;
static bool g_collect = false, g_noSelfUpdate = false, g_handedOver = false;
static bool g_said = false;  // the last word was said already (the log bundle's own dialog)
static std::wstring g_updatedFrom, g_setupSourceArg, g_fromArg;
static std::vector<std::wstring> g_log;

static void Log(const std::wstring& s) { g_log.push_back(s); }
static std::wstring T(const wchar_t* ru, const wchar_t* en) { return g_ru ? ru : en; }
static std::wstring Caption() { return T(L"Установка AotR Access", L"AotR Access setup"); }

static int Ask(const std::wstring& text, UINT type, int autoAnswer) {
    Log(L"ask: " + text);
    int r = autoAnswer;
    if (!g_auto) r = MessageBoxW(nullptr, text.c_str(), Caption().c_str(), type | MB_SETFOREGROUND | MB_TOPMOST);
    Log(L"answer: " + std::to_wstring(r) + (g_auto ? L" (auto)" : L""));
    return r;
}

static void Tell(const std::wstring& text, UINT icon = MB_ICONINFORMATION) {
    Log(L"tell: " + text);
    if (!g_auto) MessageBoxW(nullptr, text.c_str(), Caption().c_str(), MB_OK | icon | MB_SETFOREGROUND | MB_TOPMOST);
}

static HRESULT CALLBACK ForegroundCb(HWND h, UINT msg, WPARAM, LPARAM, LONG_PTR) {
    if (msg == TDN_CREATED) SetForegroundWindow(h);
    return S_OK;
}

// A task dialog with named command buttons ("Обновить до 0.8.0", "Удалить мод") and
// Cancel. Returns the chosen id, or IDCANCEL.
struct Choice { int id; std::wstring text; };
static int Choose(const std::wstring& title, const std::wstring& text, const std::vector<Choice>& choices, int autoAnswer) {
    std::wstring s = L"choose: " + title + L" | " + text + L" |";
    for (const Choice& c : choices) s += L" [" + std::to_wstring(c.id) + L"] " + c.text;
    Log(s);
    if (g_auto) { Log(L"answer: " + std::to_wstring(autoAnswer) + L" (auto)"); return autoAnswer; }
    std::vector<TASKDIALOG_BUTTON> buttons;
    for (const Choice& c : choices) buttons.push_back({c.id, c.text.c_str()});
    std::wstring caption = Caption();
    TASKDIALOGCONFIG cfg = {sizeof cfg};
    cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    cfg.pszWindowTitle = caption.c_str();
    cfg.pszMainInstruction = title.c_str();
    cfg.pszContent = text.empty() ? nullptr : text.c_str();
    cfg.cButtons = (UINT)buttons.size();
    cfg.pButtons = buttons.data();
    cfg.nDefaultButton = choices.empty() ? IDCANCEL : choices[0].id;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pfCallback = ForegroundCb;
    int r = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&cfg, &r, nullptr, nullptr))) r = IDCANCEL;
    Log(L"answer: " + std::to_wstring(r));
    return r;
}

// Runs work on a thread while a task dialog with a moving progress bar says what is going
// on (a download takes some seconds of silence otherwise).
struct BusyWork {
    bool (*fn)(void*) = nullptr;
    void* arg = nullptr;
    bool ok = false, done = false, cancelled = false;
};
static DWORD WINAPI BusyThread(LPVOID p) {
    auto* w = (BusyWork*)p;
    w->ok = w->fn(w->arg);
    return 0;
}
struct BusyCtx { BusyWork* work; HANDLE thread; };
static HRESULT CALLBACK BusyCb(HWND h, UINT msg, WPARAM wp, LPARAM, LONG_PTR ref) {
    auto* c = (BusyCtx*)ref;
    if (msg == TDN_CREATED) {
        SetForegroundWindow(h);
        SendMessageW(h, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
    } else if (msg == TDN_TIMER) {
        if (WaitForSingleObject(c->thread, 0) == WAIT_OBJECT_0) {
            c->work->done = true;
            SendMessageW(h, TDM_CLICK_BUTTON, IDCANCEL, 0);
        }
    } else if (msg == TDN_BUTTON_CLICKED && (int)wp == IDCANCEL && !c->work->done) {
        c->work->cancelled = true;
        g_cancel = true;  // the download stops at its next read instead of running on unseen
    }
    return S_OK;
}
static bool RunBusy(const std::wstring& text, bool (*fn)(void*), void* arg) {
    BusyWork w;
    w.fn = fn;
    w.arg = arg;
    g_cancel = false;
    if (g_auto) return fn(arg);
    HANDLE th = CreateThread(nullptr, 0, BusyThread, &w, 0, nullptr);
    if (!th) return fn(arg);
    BusyCtx ctx{&w, th};
    std::wstring caption = Caption();
    TASKDIALOGCONFIG cfg = {sizeof cfg};
    cfg.dwFlags = TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION;
    cfg.pszWindowTitle = caption.c_str();
    cfg.pszMainInstruction = text.c_str();
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pfCallback = BusyCb;
    cfg.lpCallbackData = (LONG_PTR)&ctx;
    TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
    // A cancelled download ends at its next read (g_cancel), or at the receive timeout when the
    // connection has stalled: never silently for as long as the whole download would take.
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    if (w.cancelled) { Log(L"busy: cancelled by the player"); return false; }
    return w.ok;
}

// ---------------------------------------------------------------- files

static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring Parent(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? L"" : p.substr(0, i);
}

static std::wstring FileName(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

static std::wstring Lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

static std::wstring ErrText(DWORD e) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, e, 0, (LPWSTR)&buf, 0, nullptr);
    std::wstring s = buf ? buf : L"";
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    return s + L" (" + std::to_wstring(e) + L")";
}

static bool ReadAll(const std::wstring& p, std::string& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart < 0x40000000;
    if (ok) {
        out.resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, &out[0], (DWORD)out.size(), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    return ok;
}

// Writes through a temporary file next to the target, then replaces the target.
static bool WriteAll(const std::wstring& p, const void* data, size_t n, std::wstring& err) {
    std::wstring tmp = p + L".setup-tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = ErrText(GetLastError()); return false; }
    DWORD put = 0;
    bool ok = n == 0 || (WriteFile(h, data, (DWORD)n, &put, nullptr) && put == n);
    DWORD e = GetLastError();
    CloseHandle(h);
    if (ok) {
        SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);  // a read-only target cannot be replaced
        ok = MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        e = GetLastError();
    }
    if (!ok) { DeleteFileW(tmp.c_str()); err = ErrText(e); }
    return ok;
}

static bool WriteText(const std::wstring& p, const std::string& s, std::wstring& err) { return WriteAll(p, s.data(), s.size(), err); }

static void MakeDirs(const std::wstring& dir) { SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr); }

// Copies a file to a backup name unless that backup already exists (the first backup is
// the original and must not be overwritten by a later run).
static bool Backup(const std::wstring& p, const std::wstring& backup) {
    if (FileExists(backup)) { Log(L"backup kept: " + backup); return true; }
    bool ok = CopyFileW(p.c_str(), backup.c_str(), TRUE) != 0;
    Log((ok ? L"backup made: " : L"backup FAILED: ") + backup);
    return ok;
}

// A folder path this installer may list or delete: absolute ("X:\...") and not a drive
// root. An empty path would mean the current drive's root.
static bool SafeDir(const std::wstring& dir) {
    bool ok = dir.size() > 3 && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/');
    if (!ok) Log(L"refused unsafe folder path \"" + dir + L"\"");
    return ok;
}

static void DeleteTree(const std::wstring& dir) {
    if (!SafeDir(dir)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            std::wstring p = dir + L"\\" + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTree(p);
            else { SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(p.c_str()); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

// Removes the folders under dir (and dir) that hold no files.
static void RemoveEmptyDirs(const std::wstring& dir) {
    if (!SafeDir(dir)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n != L"." && n != L".." && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) RemoveEmptyDirs(dir + L"\\" + n);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

// Relative paths of every file under dir ("Mods\\AotRAccess.pak").
static void ListFiles(const std::wstring& dir, const std::wstring& rel, std::vector<std::wstring>& out) {
    if (!SafeDir(dir)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + (rel.empty() ? L"" : L"\\" + rel) + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        std::wstring r = rel.empty() ? n : rel + L"\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ListFiles(dir, r, out);
        else out.push_back(r);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static std::wstring Widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::string Sha256(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    unsigned char hash[32] = {};
    std::string hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptHash(alg, nullptr, 0, (PUCHAR)data.data(), (ULONG)data.size(), hash, 32) == 0) {
            static const char* d = "0123456789abcdef";
            for (unsigned char b : hash) { hex += d[b >> 4]; hex += d[b & 15]; }
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return hex;
}

static std::string FileSha256(const std::wstring& p) {
    std::string data;
    return ReadAll(p, data) ? Sha256(data) : "";
}

static std::wstring Env(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH * 2);
    return n && n < MAX_PATH * 2 ? buf : L"";
}

// The text's lines without their line ends.
static std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
        pos = end + 1;
    }
    return out;
}

static bool StartsWith(const std::string& s, const char* prefix) { return s.compare(0, strlen(prefix), prefix) == 0; }

// ---------------------------------------------------------------- versions

static std::vector<int> VersionParts(const std::wstring& v) {
    std::vector<int> parts;
    int cur = -1;
    for (wchar_t c : v) {
        if (c >= L'0' && c <= L'9') cur = (cur < 0 ? 0 : cur * 10) + (c - L'0');
        else if (cur >= 0) { parts.push_back(cur); cur = -1; }
    }
    if (cur >= 0) parts.push_back(cur);
    return parts;
}

// <0 when a is older than b, 0 equal, >0 newer.
static int CompareVersions(const std::wstring& a, const std::wstring& b) {
    std::vector<int> x = VersionParts(a), y = VersionParts(b);
    for (size_t i = 0; i < x.size() || i < y.size(); ++i) {
        int p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q) return p < q ? -1 : 1;
    }
    return 0;
}

// ---------------------------------------------------------------- download

// GET over HTTPS. With location != nullptr redirects are not followed: a 3xx answer
// returns its Location header there (and true). A body shorter than its Content-Length (a
// connection that dropped) is a failure, not a download: tar would only say "exit 1" about it.
// status gets the HTTP status (0 when no answer came).
static bool HttpGet(const std::wstring& url, std::string& body, std::wstring& err, std::wstring* location = nullptr,
                    DWORD* statusOut = nullptr) {
    body.clear();
    err.clear();
    if (statusOut) *statusOut = 0;
    wchar_t host[256] = L"", path[2048] = L"", extra[2048] = L"";
    URL_COMPONENTS u = {sizeof u};
    u.lpszHostName = host; u.dwHostNameLength = 256;
    u.lpszUrlPath = path; u.dwUrlPathLength = 2048;
    u.lpszExtraInfo = extra; u.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u)) { err = L"bad URL " + url; return false; }
    HINTERNET s = WinHttpOpen(L"AotRAccess-Setup", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"AotRAccess-Setup", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { err = L"WinHttpOpen " + ErrText(GetLastError()); return false; }
    // A stalled connection gives up after 30 s instead of WinHTTP's unlimited name lookup.
    WinHttpSetTimeouts(s, 15000, 15000, 30000, 30000);
    bool ok = false;
    HINTERNET c = WinHttpConnect(s, host, u.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", (std::wstring(path) + extra).c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (r && location) {
        DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
    }
    if (r) {
        const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
        if (WinHttpSendRequest(r, headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD status = 0, len = sizeof status;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            if (statusOut) *statusOut = status;
            DWORD expected = 0;
            len = sizeof expected;
            bool sized = WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                             WINHTTP_HEADER_NAME_BY_INDEX, &expected, &len, WINHTTP_NO_HEADER_INDEX) != 0;
            DWORD readErr = 0;
            for (;;) {
                if (g_cancel) { readErr = ERROR_CANCELLED; break; }
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(r, &avail)) { readErr = GetLastError(); break; }
                if (avail == 0) break;
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(r, &chunk[0], avail, &got)) { readErr = GetLastError(); break; }
                if (got == 0) break;
                body.append(chunk.data(), got);
            }
            ok = status == 200;
            if (ok && readErr == ERROR_CANCELLED) {
                ok = false;
                err = T(L"отменено", L"cancelled");
            } else if (ok && (readErr != 0 || (sized && body.size() != expected))) {
                ok = false;
                err = T(L"загрузка оборвалась: получено ", L"the download broke off: got ") + std::to_wstring(body.size()) +
                      T(L" байт из ", L" of ") + (sized ? std::to_wstring(expected) : L"?") + T(L"", L" bytes") +
                      (readErr ? L", " + ErrText(readErr) : L"");
            }
            if (location && status >= 300 && status < 400) {
                wchar_t loc[2048] = L"";
                DWORD size = sizeof loc;
                if (WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc, &size,
                                        WINHTTP_NO_HEADER_INDEX))
                    *location = loc;
                ok = !location->empty();
            }
            if (!ok && err.empty()) {
                err = L"HTTP " + std::to_wstring(status);
                if ((status == 403 || status == 429) && url.find(L"api.github.com") != std::wstring::npos)
                    err += T(L" (GitHub разрешает 60 запросов в час с одного адреса; попробуйте через час)",
                             L" (GitHub allows 60 lookups an hour from one address; try again in an hour)");
            }
        } else {
            err = ErrText(GetLastError());
        }
    } else {
        err = ErrText(GetLastError());
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    Log(L"http " + url + L" -> " + (ok ? std::to_wstring(body.size()) + L" bytes" : L"FAILED " + err));
    return ok;
}

// A release ready to install: dir holds bin\, appdata\, meta.lsx and proven.txt.
struct Package { std::wstring dir, version, source, tag; };

// Runs a command line without a window and waits for it; false when it could not start,
// ran past the timeout (then it is ended) or exited with a code other than 0. With outPath
// its output and errors go to that file.
static bool RunHidden(std::wstring cmd, const std::wstring& cwd, DWORD timeoutMs, const wchar_t* name, std::wstring& err,
                      const std::wstring& outPath = L"") {
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    HANDLE out = INVALID_HANDLE_VALUE;
    if (!outPath.empty()) {
        SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
        out = CreateFileW(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out != INVALID_HANDLE_VALUE) {
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = si.hStdError = out;
        }
    }
    PROCESS_INFORMATION pi = {};
    BOOL started = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, out != INVALID_HANDLE_VALUE, CREATE_NO_WINDOW, nullptr,
                                  cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    DWORD startErr = GetLastError();
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (!started) {
        err = std::wstring(name) + L" " + ErrText(startErr);
        return false;
    }
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Log(std::wstring(name) + L" exit " + std::to_wstring(code));
    if (code != 0) { err = std::wstring(name) + L" exit " + std::to_wstring(code); return false; }
    return true;
}

static bool Unzip(const std::wstring& zip, const std::wstring& dir, std::wstring& err) {
    DeleteTree(dir);
    MakeDirs(dir);
    std::wstring cmd = L"\"" + Env(L"SystemRoot") + L"\\System32\\tar.exe\" -x -f \"" + zip + L"\" -C \"" + dir + L"\"";
    return RunHidden(cmd, L"", 180000, L"tar.exe", err);
}

static std::wstring WorkDir() {
    std::wstring d = Env(L"TEMP") + L"\\AotRAccess-setup";
    MakeDirs(d);
    return d;
}

static bool CheckPackage(const Package& p, std::wstring& err) {
    for (const wchar_t* f : {L"winmm.dll", L"scripts\\AotRAccess.asi", L"scripts\\AotRAccess\\AotRAccessCore.dll",
                             L"scripts\\AotRAccess\\prism.dll"}) {
        if (!FileExists(p.dir + L"\\" + f)) {
            err = T(L"в архиве нет файла ", L"the archive has no ") + f;
            return false;
        }
    }
    return true;
}

// The version in an asset name "AotRAccess-<version>.zip" (any case), or false for another file.
static bool ZipVersion(const std::wstring& name, std::wstring& version) {
    std::wstring file = Lower(name), prefix = Lower(kMod) + L"-";
    if (file.compare(0, prefix.size(), prefix) != 0 || file.size() < prefix.size() + 5) return false;
    if (file.compare(file.size() - 4, 4, L".zip") != 0) return false;
    std::wstring v = name.substr(prefix.size(), name.size() - prefix.size() - 4);
    if (VersionParts(v).empty() || Lower(v).find(L"setup") != std::wstring::npos) return false;
    version = v;
    return true;
}

static std::string LowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// GET with up to three tries, two and four seconds apart: a dropped connection or a GitHub
// hiccup costs a retry, not the install. An answer that will not change (404, 403) is final.
static bool HttpGetRetry(const std::wstring& url, std::string& body, std::wstring& err) {
    for (int attempt = 1;; ++attempt) {
        DWORD status = 0;
        if (HttpGet(url, body, err, nullptr, &status)) return true;
        if (g_cancel || attempt == 3 || (status >= 400 && status < 500)) return false;
        Log(L"retry " + std::to_wstring(attempt) + L" after: " + err);
        Sleep(2000 * attempt);
    }
}

// The release's zip under its tag, from the release's asset list on github.com; when that page
// cannot be read, the name is made from the tag (v0.2.0 -> AotRAccess-0.2.0.zip).
static bool ZipOfTag(const std::wstring& tag, std::wstring& url, std::wstring& version) {
    std::string assets;
    std::wstring err;
    if (HttpGetRetry(L"https://github.com/" + g_repo + L"/releases/expanded_assets/" + tag, assets, err)) {
        std::string low = LowerAscii(assets);
        std::string link = LowerAscii("/" + Narrow(g_repo) + "/releases/download/" + Narrow(tag) + "/");
        for (size_t pos = 0; (pos = low.find(link, pos)) != std::string::npos;) {
            size_t start = pos, a = pos + link.size(), b = assets.find('"', a);
            pos = a;
            if (b == std::string::npos) break;
            if (!ZipVersion(Widen(assets.substr(a, b - a)), version)) continue;
            url = L"https://github.com" + Widen(assets.substr(start, b - start));
            Log(L"latest (release page): " + tag + L" " + url);
            return true;
        }
        Log(L"release " + tag + L" lists no " + kMod + L"-<version>.zip");
        return false;
    }
    std::wstring v = (!tag.empty() && (tag[0] == L'v' || tag[0] == L'V')) ? tag.substr(1) : tag;
    if (VersionParts(v).empty()) return false;
    url = L"https://github.com/" + g_repo + L"/releases/download/" + tag + L"/" + kMod + L"-" + v + L".zip";
    version = v;
    Log(L"latest (name from the tag): " + version + L" " + url);
    return true;
}

// The newest release with a mod zip. From github.com's pages, which have no rate limit (the REST
// API allows 60 requests an hour per address): the releases feed lists every release, newest
// first, test versions (prereleases) among them, which .../releases/latest would never name; and
// this mod's releases so far are test versions. The REST releases list only when the feed fails.
static bool FindLatest(std::wstring& url, std::wstring& version, std::wstring& tag, std::wstring& err) {
    std::string feed;
    if (HttpGetRetry(L"https://github.com/" + g_repo + L"/releases.atom", feed, err)) {
        const std::string mark = "/releases/tag/";
        size_t pos = 0;
        for (int tries = 0; tries < 5 && !g_cancel; ++tries) {
            pos = feed.find("<link rel=\"alternate\"", pos);  // one per release; the notes' own links are escaped
            if (pos == std::string::npos) break;
            size_t end = feed.find('>', pos), a = feed.find(mark, pos);
            pos = end == std::string::npos ? feed.size() : end;
            if (a == std::string::npos || a > pos) { --tries; continue; }
            a += mark.size();
            tag = Widen(feed.substr(a, feed.find('"', a) - a));
            if (ZipOfTag(tag, url, version)) return true;
        }
    }
    if (g_cancel) return false;
    std::string json;
    if (!HttpGetRetry(L"https://api.github.com/repos/" + g_repo + L"/releases?per_page=30", json, err)) return false;
    const std::string key = "\"browser_download_url\"";
    for (size_t pos = 0; (pos = json.find(key, pos)) != std::string::npos;) {
        size_t a = json.find('"', json.find(':', pos + key.size()) + 1);
        size_t b = a == std::string::npos ? a : json.find('"', a + 1);
        if (b == std::string::npos) break;
        std::wstring u = Widen(json.substr(a + 1, b - a - 1));
        pos = b + 1;
        if (!ZipVersion(FileName(u), version)) continue;
        url = u;
        size_t d = u.find(L"/releases/download/");
        tag = d == std::wstring::npos ? L"" : u.substr(d + 19, u.find(L'/', d + 19) - d - 19);
        Log(L"latest (API): " + version + L" " + url);
        return true;
    }
    err = T(L"в разделе Releases нет архива AotRAccess-<версия>.zip", L"Releases have no archive AotRAccess-<version>.zip");
    return false;
}

struct FetchJob { Package pkg; std::wstring url, err; };

static bool FindWork(void* p) {
    auto* job = (FetchJob*)p;
    return FindLatest(job->url, job->pkg.version, job->pkg.tag, job->err);
}

static bool FetchWork(void* p) {
    auto* job = (FetchJob*)p;
    std::string data;
    if (!HttpGetRetry(job->url, data, job->err)) return false;
    std::wstring zip = WorkDir() + L"\\" + FileName(job->url);
    if (!WriteText(zip, data, job->err)) return false;
    job->pkg.dir = WorkDir() + L"\\" + kMod + L"-" + job->pkg.version;
    job->pkg.source = job->url;
    if (!Unzip(zip, job->pkg.dir, job->err)) return false;
    return CheckPackage(job->pkg, job->err);
}

// Which release there is: the one of /source, or the newest on GitHub. Nothing is downloaded yet,
// so the menu comes up at once and the logs can be collected without the internet.
static bool FindPackage(FetchJob& job) {
    if (!g_source.empty()) {
        std::wstring name = FileName(g_source), low = Lower(name), prefix = Lower(kMod) + L"-";
        job.pkg.source = g_fromArg.empty() ? g_source : g_fromArg;
        job.pkg.version = low.compare(0, prefix.size(), prefix) == 0 ? name.substr(prefix.size()) : L"local";
        std::wstring& v = job.pkg.version;
        if (v.size() > 4 && Lower(v).compare(v.size() - 4, 4, L".zip") == 0) v.resize(v.size() - 4);
        Log(L"package from " + g_source + L" version " + v);
        return true;
    }
    bool ok = RunBusy(T(L"Проверяю последнюю версию мода...", L"Checking for the newest mod..."), FindWork, &job);
    if (!ok && job.err.empty()) job.err = T(L"отменено", L"cancelled");
    return ok;
}

static bool GetPackage(FetchJob& job) {
    if (!g_source.empty()) {
        if (DirExists(g_source)) job.pkg.dir = g_source;
        else {
            job.pkg.dir = WorkDir() + L"\\local-" + kMod;
            if (!Unzip(g_source, job.pkg.dir, job.err)) return false;
        }
        return CheckPackage(job.pkg, job.err);
    }
    bool ok = RunBusy(T(L"Скачиваю мод...", L"Downloading the mod..."), FetchWork, &job);
    if (!ok && job.err.empty()) job.err = T(L"отменено", L"cancelled");
    return ok;
}

// ---------------------------------------------------------------- the game

// TimeDateStamp of a PE file and the file size.
struct ExeStamp { bool ok = false; DWORD ts = 0; unsigned long long size = 0; };

static ExeStamp ReadStamp(const std::wstring& path) {
    ExeStamp s;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    unsigned char buf[4096];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf, &got, nullptr);
    LARGE_INTEGER size;
    bool sized = GetFileSizeEx(h, &size) != 0;
    CloseHandle(h);
    if (!sized || got < 0x40 || buf[0] != 'M' || buf[1] != 'Z') return s;
    DWORD off = *(DWORD*)(buf + 0x3C);
    if (off > got - 12 || memcmp(buf + off, "PE\0\0", 4) != 0) return s;
    s.ok = true;
    s.ts = *(DWORD*)(buf + off + 8);
    s.size = (unsigned long long)size.QuadPart;
    return s;
}

static std::wstring Hex(DWORD v) {
    wchar_t s[16];
    swprintf_s(s, L"%08x", v);
    return s;
}

static std::wstring RegString(HKEY root, const std::wstring& key, const wchar_t* value, REGSAM view) {
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ | view, &k) != ERROR_SUCCESS) return L"";
    wchar_t buf[1024];
    DWORD size = sizeof buf - sizeof(wchar_t), type = 0;
    std::wstring s;
    if (RegQueryValueExW(k, value, nullptr, &type, (BYTE*)buf, &size) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        buf[size / sizeof(wchar_t)] = 0;
        s = buf;
    }
    RegCloseKey(k);
    return s;
}

static const wchar_t kAotrKey[] = L"SOFTWARE\\AotR";  // 32-bit view (the launcher and its setup write it)
static const wchar_t kRotwkKey[] = L"SOFTWARE\\AotR\\Standalone\\The Lord of the Rings, The Rise of the Witch-king";

static std::wstring AotrReg(const wchar_t* value, const wchar_t* key = kAotrKey) {
    return RegString(HKEY_LOCAL_MACHINE, key, value, KEY_WOW64_32KEY);
}

// The rotwk folder (the engine, where the mod goes) of the game folder, of rotwk itself or of a
// folder beside it. Age of the Ring's own files must be there too: aotr beside rotwk or inside it.
static bool GameRoot(std::wstring dir, std::wstring& rotwk) {
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/' || dir.back() == L'"')) dir.pop_back();
    if (!dir.empty() && dir[0] == L'"') dir.erase(0, 1);
    if (dir.empty()) return false;
    for (const std::wstring& d : {dir + L"\\rotwk", dir, Parent(dir) + L"\\rotwk"}) {
        if (FileExists(d + L"\\game.dat") && FileExists(d + L"\\lotrbfme2ep1.exe") &&
            (DirExists(Parent(d) + L"\\aotr") || DirExists(d + L"\\aotr"))) {
            rotwk = d;
            return true;
        }
    }
    return false;
}

static void AddCandidate(std::vector<std::wstring>& list, const std::wstring& dir, const wchar_t* source) {
    std::wstring root;
    if (!GameRoot(dir, root)) return;
    wchar_t full[MAX_PATH * 2];
    if (GetFullPathNameW(root.c_str(), MAX_PATH * 2, full, nullptr)) root = full;
    for (const std::wstring& r : list)
        if (Lower(r) == Lower(root)) return;
    Log(std::wstring(L"found the game (") + source + L"): " + root);
    list.push_back(root);
}

static std::vector<std::wstring> FindGame() {
    std::vector<std::wstring> list;
    if (!g_gameArg.empty()) { AddCandidate(list, g_gameArg, L"command line"); return list; }
    AddCandidate(list, AotrReg(L"StandalonePath"), L"registry StandalonePath");
    AddCandidate(list, AotrReg(L"InstallPath", kRotwkKey), L"registry rotwk");
    AddCandidate(list, AotrReg(L"InstallPath"), L"registry aotr");
    AddCandidate(list, RegString(HKEY_LOCAL_MACHINE,
                                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Age of the Ring Standalone_is1",
                                 L"InstallLocation", KEY_WOW64_32KEY), L"uninstall entry");
    // The installer's own folder and the folders above it.
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    std::wstring d = Parent(self);
    for (int i = 0; i < 3 && !d.empty(); ++i, d = Parent(d)) AddCandidate(list, d, L"installer folder");
    return list;
}

static bool PickFolder(std::wstring& out, std::wstring title = L"", const std::wstring& start = L"") {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opt = 0;
    dlg->GetOptions(&opt);
    dlg->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!start.empty()) {  // opens there, that folder already chosen
        IShellItem* at = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at)))) {
            dlg->SetFolder(at);
            at->Release();
        }
    }
    if (title.empty()) title = T(L"Выберите папку игры Age of the Ring", L"Choose the Age of the Ring game folder");
    dlg->SetTitle(title.c_str());
    bool ok = false;
    if (dlg->Show(nullptr) == S_OK) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); ok = true; }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

static bool ProcessRunning(const wchar_t* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {sizeof pe};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsicmp(pe.szExeFile, name) == 0;
    CloseHandle(snap);
    return found;
}

// The game keeps game.dat, lotrbfme2ep1.exe and the mod's DLLs open while it runs.
static std::wstring GameRunning() {
    for (const wchar_t* n : {L"game.dat", L"lotrbfme2ep1.exe"})
        if (ProcessRunning(n)) return n;
    return L"";
}

// Starts a program as the signed-in user without administrator rights: the installer runs
// elevated, and Steam must not. Asks Explorer's desktop to start it.
static bool ShellRunUnelevated(const std::wstring& file, const std::wstring& args) {
    bool ok = false;
    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) return false;
    VARIANT loc, empty;
    VariantInit(&loc);
    VariantInit(&empty);
    loc.vt = VT_I4;
    loc.lVal = CSIDL_DESKTOP;
    long hwnd = 0;
    IDispatch* desk = nullptr;
    IServiceProvider* sp = nullptr;
    IShellBrowser* browser = nullptr;
    IShellView* view = nullptr;
    IDispatch* bg = nullptr;
    IShellFolderViewDual* folder = nullptr;
    IDispatch* appDisp = nullptr;
    IShellDispatch2* shell = nullptr;
    if (windows->FindWindowSW(&loc, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &desk) == S_OK && desk &&
        SUCCEEDED(desk->QueryInterface(IID_PPV_ARGS(&sp))) &&
        SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) &&
        SUCCEEDED(browser->QueryActiveShellView(&view)) &&
        SUCCEEDED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bg))) &&
        SUCCEEDED(bg->QueryInterface(IID_PPV_ARGS(&folder))) && SUCCEEDED(folder->get_Application(&appDisp)) &&
        SUCCEEDED(appDisp->QueryInterface(IID_PPV_ARGS(&shell)))) {
        BSTR f = SysAllocString(file.c_str());
        VARIANT a;
        VariantInit(&a);
        a.vt = VT_BSTR;
        a.bstrVal = SysAllocString(args.c_str());
        ok = SUCCEEDED(shell->ShellExecute(f, a, empty, empty, empty));
        VariantClear(&a);
        SysFreeString(f);
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{shell, appDisp, folder, bg, view, browser, sp, desk, windows})
        if (u) u->Release();
    Log(L"started unelevated: \"" + file + L"\" " + args + (ok ? L"" : L" FAILED"));
    return ok;
}

// ---------------------------------------------------------------- install / remove

struct Paths { std::wstring rotwk, scripts, modDir, engine, loader, record, appData; };

static Paths MakePaths(const std::wstring& rotwk) {
    Paths p;
    p.rotwk = rotwk;
    p.scripts = rotwk + L"\\scripts";
    p.modDir = p.scripts + L"\\" + kMod;
    p.engine = rotwk + L"\\game.dat";
    p.loader = rotwk + L"\\winmm.dll";
    p.record = p.modDir + L"\\install.txt";
    // The registry names the player's folder even when the installer runs as another account
    // (a standard user who typed an administrator's password).
    p.appData = !g_appDataArg.empty() ? g_appDataArg : AotrReg(L"AppDataPath");
    if (p.appData.empty()) p.appData = Env(L"APPDATA") + L"\\Age of the Ring";
    return p;
}

// scripts\AotRAccess\install.txt: what this installer put there. file= paths under rotwk.
struct Record {
    bool ok = false;
    std::wstring version;
    std::string loaderSha;
    std::vector<std::wstring> files;
};

// A recorded path is used for deleting: only a plain path under rotwk is taken.
static bool PlainRelative(const std::wstring& f) {
    return !f.empty() && f.find(L':') == std::wstring::npos && f.find(L"..") == std::wstring::npos && f[0] != L'\\' && f[0] != L'/';
}

static Record ReadRecord(const Paths& p) {
    Record r;
    std::string data;
    if (!ReadAll(p.record, data)) return r;
    r.ok = true;
    for (const std::string& line : Lines(data)) {
        if (StartsWith(line, "version=")) r.version = Widen(line.substr(8));
        else if (StartsWith(line, "winmm=")) r.loaderSha = line.substr(6);
        else if (StartsWith(line, "file=") && PlainRelative(Widen(line.substr(5)))) r.files.push_back(Widen(line.substr(5)));
    }
    return r;
}

static bool OurLoader(const Paths& p, const Record& rec, const std::string& sha) {
    return sha == kKnownLoaderSha256 || (rec.ok && !rec.loaderSha.empty() && sha == rec.loaderSha);
}

// The AotR version of a proven engine from the release's proven.txt, or "".
static std::wstring ProvenVersion(const std::wstring& listPath, const std::string& sha, std::wstring* newest = nullptr) {
    std::string text;
    std::wstring found;
    if (sha.empty() || !ReadAll(listPath, text)) return L"";
    for (const std::string& line : Lines(text)) {
        if (line.size() < 66 || line[0] == '#' || line[64] != ' ') continue;
        if (newest) *newest = Widen(line.substr(65));  // the last line is the newest
        if (line.compare(0, 64, sha) == 0) found = Widen(line.substr(65));
    }
    return found;
}

static std::wstring Install(const Paths& p, const Package& pkg, bool& ok) {
    ok = false;
    std::wstring cancelled = T(L"Установка отменена, ничего не изменено.", L"Cancelled, nothing changed.");
    ExeStamp engine = ReadStamp(p.engine);
    std::string engineSha = FileSha256(p.engine);
    std::wstring gameVersion = AotrReg(L"Version"), newest;
    std::wstring proven = ProvenVersion(pkg.dir + L"\\scripts\\AotRAccess\\proven.txt", engineSha, &newest);
    Log(L"game.dat ts=" + Hex(engine.ts) + L" size=" + std::to_wstring(engine.size) + L" sha256=" + Widen(engineSha) +
        L" | AotR " + gameVersion + L" | proven: " + (proven.empty() ? L"no" : proven));
    if (!engine.ok || engine.ts != kEngineStamp) {
        int r = Ask(T(L"Файл игры rotwk\\game.dat отличается от того, для которого сделан мод. Скорее всего, мод не заработает: меню останутся немыми.\n\nВсё равно установить?",
                      L"The game file rotwk\\game.dat is not the engine the mod is made for. Most likely the mod will not work and the menus stay silent.\n\nInstall anyway?"),
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2, IDYES);
        if (r != IDYES) return cancelled;
    }

    std::vector<std::wstring> files;
    ListFiles(pkg.dir, L"", files);

    // A foreign winmm.dll (another mod's loader) is replaced only with consent.
    std::string loaderSha = FileSha256(pkg.dir + L"\\winmm.dll");
    Record old = ReadRecord(p);
    if (FileExists(p.loader)) {
        std::string have = FileSha256(p.loader);
        if (have != loaderSha && !OurLoader(p, old, have)) {
            int r = Ask(T(L"В папке игры rotwk уже есть другой файл winmm.dll, возможно, от другой модификации. Без своего winmm.dll мод не загрузится.\n\nЗаменить? Старый файл сохранится как winmm.dll.before-access и вернётся при удалении мода.",
                          L"The game's rotwk folder already has another winmm.dll, maybe from another mod. This mod cannot load without its own winmm.dll.\n\nReplace it? The old file is kept as winmm.dll.before-access and comes back when the mod is removed."),
                        MB_YESNO | MB_ICONWARNING, IDYES);
            if (r != IDYES) return cancelled;
            if (!Backup(p.loader, p.loader + kBackupSuffix))
                return T(L"Не удалось сохранить копию winmm.dll, установка отменена.", L"Could not back up winmm.dll, cancelled.");
        }
    }

    // The record first: an install that breaks off halfway can still be removed whole.
    std::string record = "version=" + Narrow(pkg.version) + "\r\nsetup=" + Narrow(kSetupVersion) + "\r\nsource=" +
                         Narrow(pkg.source) + "\r\nwinmm=" + loaderSha + "\r\n";
    for (const std::wstring& f : files) record += "file=" + Narrow(f) + "\r\n";
    std::wstring err, failed;
    MakeDirs(p.modDir);
    if (!WriteText(p.record, record, err)) {
        Log(L"record FAILED: " + err);
        return T(L"Не удалось записать файлы в папку игры:\n", L"Could not write into the game folder:\n") + p.modDir + L"\n" + err;
    }
    for (const std::wstring& f : files) {
        std::wstring dest = p.rotwk + L"\\" + f;
        std::string data;
        err.clear();
        MakeDirs(Parent(dest));
        if (!ReadAll(pkg.dir + L"\\" + f, data)) err = ErrText(GetLastError());
        else WriteAll(dest, data.data(), data.size(), err);
        Log((err.empty() ? L"copied " : L"FAILED " + err + L": ") + dest);
        if (!err.empty()) failed += L"\n" + dest + L": " + err;
    }
    if (!failed.empty()) return T(L"Не удалось скопировать файлы мода:", L"Could not copy the mod files:") + failed;
    // Files of the version before that this one no longer has.
    for (const std::wstring& f : old.files) {
        bool still = false;
        for (const std::wstring& n : files) still = still || Lower(n) == Lower(f);
        std::wstring dest = p.rotwk + L"\\" + f;
        if (!still && FileExists(dest)) Log((DeleteFileW(dest.c_str()) ? L"deleted old " : L"delete FAILED ") + dest);
    }

    // Read every file back after a moment: an antivirus may quietly remove or block the loader
    // right after it is written.
    Sleep(g_auto ? 0 : 1500);
    std::wstring missing;
    for (const std::wstring& f : files) {
        std::string want = FileSha256(pkg.dir + L"\\" + f);
        if (want.empty() || FileSha256(p.rotwk + L"\\" + f) != want) missing += L"\n" + p.rotwk + L"\\" + f;
    }
    if (!missing.empty()) {
        Log(L"verify FAILED:" + missing);
        return T(L"Файлы мода пропали или изменились сразу после установки. Скорее всего, их удалил или заблокировал антивирус: загрузчик модов winmm.dll часто ошибочно считают угрозой. Добавьте папку игры в исключения антивируса (в Защитнике Windows: Защита от вирусов и угроз, Исключения) и запустите установщик ещё раз. Пропали:",
                 L"Mod files vanished or changed right after installing. An antivirus most likely removed or blocked them: the mod loader winmm.dll is often taken for a threat by mistake. Add the game folder to the antivirus exclusions (Windows Security: Virus & threat protection, Exclusions) and run the installer again. Missing:") +
               missing;
    }
    ok = true;
    std::wstring report = T(L"Мод AotR Access ", L"AotR Access ") + pkg.version + T(L" установлен в папку ", L" is installed in ") + p.rotwk + L".";
    if (proven.empty() && !newest.empty())
        report += T(L"\n\nУ вас версия игры ", L"\n\nYour game version ") + (gameVersion.empty() ? L"?" : gameVersion) +
                  T(L", с ней мод ещё не проверялся (проверен на ", L" has not been tested with the mod yet (tested on ") + newest +
                  T(L"). Обычно он работает; подсказки в отдельных миссиях могут не совпасть с заданиями.",
                    L"). It usually works; hints in single missions may not match the objectives.");
    report += T(L"\n\nЗапускайте игру как обычно, через лаунчер Age of the Ring. При запуске вы услышите «AotR Access загружен». Экранный диктор должен быть включён.",
                L"\n\nStart the game as usual, through the Age of the Ring launcher. At the start you hear \"AotR Access загружен\". Your screen reader must be running. The mod's own words are in Russian only for now; the game's texts are read in English.");
    report += T(L"\n\nЕсли после обновления игры мод замолчит, запустите этот установщик ещё раз.",
                L"\n\nIf the mod falls silent after a game update, run this installer again.");
    return report;
}

static std::wstring Uninstall(const Paths& p) {
    Record rec = ReadRecord(p);
    std::vector<std::wstring> files = rec.files;
    if (!rec.ok) {  // unpacked by hand from the release zip
        files = {L"winmm.dll", L"scripts\\AotRAccess.asi"};
        Log(L"no install.txt: removing the known files");
    }
    std::wstring left;
    auto remove = [&](const std::wstring& f) {
        if (!FileExists(f)) return;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        bool ok = DeleteFileW(f.c_str()) != 0;
        Log((ok ? L"deleted " : L"delete FAILED ") + f);
        if (!ok) left += L"\n" + f;
    };
    for (const std::wstring& f : files) {
        std::wstring dest = p.rotwk + L"\\" + f;
        if (Lower(dest) == Lower(p.loader) && FileExists(dest) && !OurLoader(p, rec, FileSha256(dest))) {
            Log(L"kept foreign " + dest);
            continue;
        }
        remove(dest);
    }
    std::wstring backup = p.loader + kBackupSuffix;
    if (!FileExists(p.loader) && FileExists(backup))
        Log((MoveFileW(backup.c_str(), p.loader.c_str()) ? L"restored " : L"restore FAILED ") + p.loader);
    DeleteTree(p.modDir);  // the mod's own folder: data, state, the running core's copies
    if (DirExists(p.modDir)) left += L"\n" + p.modDir;
    for (const wchar_t* f : {L"AotRAccess.log", L"AotRAccess.setup.log"}) remove(p.scripts + L"\\" + f);
    RemoveDirectoryW(p.scripts.c_str());  // only when nothing else is left there
    if (!left.empty()) return T(L"Мод удалён не полностью, остались:", L"The mod is not fully removed, these are left:") + left;
    return T(L"Мод AotR Access удалён. Сама игра, её настройки и сохранения не тронуты.",
             L"AotR Access is removed. The game itself, its settings and saves are untouched.");
}

// ---------------------------------------------------------------- log bundle

// One zip in Downloads with everything a bug report needs; the installer never sends it anywhere.
// It works with the mod installed or not, with the game running or not, and without the internet:
//   mod log          rotwk\scripts\AotRAccess.log, its newest part (kLogTail)
//   the mod's state  small files in scripts\AotRAccess that no release put there
//   game             Tacitus.log and Tacitus.ini (the engine's helper), Options.ini
//   launcher         app.log (updates, file checks, start command), its settings
//   crash dumps      the engine's own (rotwk\DUMP_*.dmp) and Windows' (%LOCALAPPDATA%\CrashDumps),
//                    the newest three of each, made smaller (StripDump)
//   windows-errors   what Windows noted about crashes and hangs of game.dat
//   system-info.txt  Windows, screen readers, game and mod versions, the mod's files on disk, the
//                    last starts of the game, and what was found, taken and left out
// Left alone: saves (large; their names and dates are listed), and the serial numbers in AotR's
// registry keys. In every text file the Windows user and computer names are masked, for these zips
// end up in public bug reports. A crash dump is binary and is not masked; the last dialog says so.

static uint32_t U32(const std::string& s, size_t at) { uint32_t v; memcpy(&v, s.data() + at, 4); return v; }
static void PutU32(std::string& s, size_t at, uint32_t v) { memcpy(&s[at], &v, 4); }
static void AddU32(std::string& s, uint32_t v) { s.append((const char*)&v, 4); }

struct LogFile { std::wstring path, name; ULONGLONG created = 0, written = 0, size = 0; };

static ULONGLONG Ticks(const FILETIME& f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static std::wstring UtcText(ULONGLONG t) {
    if (!t) return L"?";
    FILETIME f{(DWORD)t, (DWORD)(t >> 32)};
    SYSTEMTIME st;
    FileTimeToSystemTime(&f, &st);
    wchar_t b[40];
    swprintf_s(b, L"%04d-%02d-%02d %02d:%02d:%02d UTC", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

static std::wstring SizeText(ULONGLONG n) {
    wchar_t b[40];
    if (n >= 1024 * 1024) swprintf_s(b, L"%.1f MB", n / 1048576.0);
    else swprintf_s(b, L"%llu KB", (n + 1023) / 1024);
    return b;
}

// Files in dir matching pattern (no folders), newest written first.
static std::vector<LogFile> FilesIn(const std::wstring& dir, const wchar_t* pattern) {
    std::vector<LogFile> out;
    if (dir.empty() || !DirExists(dir)) return out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        LogFile f;
        f.name = fd.cFileName;
        f.path = dir + L"\\" + f.name;
        f.created = Ticks(fd.ftCreationTime);
        f.written = Ticks(fd.ftLastWriteTime);
        f.size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        out.push_back(f);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const LogFile& a, const LogFile& b) { return a.written > b.written; });
    return out;
}

struct Bundle {
    std::wstring staging, failed;
    std::vector<std::wstring> info;  // system-info.txt
    int files = 0, dumps = 0;
};

static void Info(Bundle& b, const std::wstring& s) { b.info.push_back(s); }

static std::string AnsiOf(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

// The names masked in the bundle's texts: the profile folders' names (this account's, its 8.3
// form, and the one the game's data lies under), each in UTF-8 and in the Windows code page.
static std::vector<std::string> g_userNames;
static std::string g_computer;

static void MaskInit(const Paths& p) {
    std::vector<std::wstring> names;
    std::wstring profile = Env(L"USERPROFILE");
    names.push_back(FileName(profile));
    wchar_t shortPath[MAX_PATH] = L"";
    if (GetShortPathNameW(profile.c_str(), shortPath, MAX_PATH)) names.push_back(FileName(shortPath));
    size_t u = Lower(p.appData).find(L"\\users\\");
    if (u != std::wstring::npos) names.push_back(p.appData.substr(u + 7, p.appData.find(L'\\', u + 7) - u - 7));
    g_userNames.clear();
    for (const std::wstring& n : names)
        for (const std::wstring& form : {n, Lower(n)})
            for (const std::string& s : {LowerAscii(Narrow(form)), LowerAscii(AnsiOf(form))})
                if (!s.empty() && std::find(g_userNames.begin(), g_userNames.end(), s) == g_userNames.end()) g_userNames.push_back(s);
    g_computer = LowerAscii(Narrow(Env(L"COMPUTERNAME")));
}

static std::string Mask(const std::string& text) {
    std::string low = LowerAscii(text), out;
    out.reserve(text.size());
    auto sep = [](char c) { return c == '\\' || c == '/'; };
    auto word = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || (c & 0x80); };
    size_t i = 0;
    while (i < text.size()) {
        // A folder or account named like the user after a slash: C:\Users\<name>\, C:\\Users\\<name>,
        // C:/Users/<name>, and <computer>\<name> in Windows' error log.
        if (i && sep(low[i - 1])) {
            size_t len = 0;
            for (const std::string& n : g_userNames)
                if (n.size() > len && low.compare(i, n.size(), n) == 0 && (i + n.size() >= low.size() || !word(low[i + n.size()])))
                    len = n.size();
            if (len) {
                out += "%USERNAME%";
                i += len;
                continue;
            }
        }
        if (low[i] == 's' && low.compare(i, 9, "s-1-5-21-") == 0) {  // the account's identifier
            out += "S-1-5-21-%SID%";
            for (i += 9; i < low.size() && ((low[i] >= '0' && low[i] <= '9') || low[i] == '-');) ++i;
            continue;
        }
        if (g_computer.size() > 3 && low[i] == g_computer[0] && low.compare(i, g_computer.size(), g_computer) == 0 &&
            (i == 0 || !word(low[i - 1])) && (i + g_computer.size() >= low.size() || !word(low[i + g_computer.size()]))) {
            out += "%COMPUTERNAME%";
            i += g_computer.size();
            continue;
        }
        out += text[i++];
    }
    return out;
}

// The last `most` bytes of a file, from a line's start; whole when it is not larger. The game
// may hold the file open for writing.
static bool ReadTail(const std::wstring& p, ULONGLONG most, std::string& out, bool& cut) {
    cut = false;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(h, &size) != 0;
    if (ok) {
        ULONGLONG n = (ULONGLONG)size.QuadPart;
        if (n > most) {
            LARGE_INTEGER to;
            to.QuadPart = (LONGLONG)(n - most);
            ok = SetFilePointerEx(h, to, nullptr, FILE_BEGIN) != 0;
            n = most;
            cut = true;
        }
        out.resize((size_t)n);
        DWORD got = 0;
        ok = ok && (out.empty() || ReadFile(h, &out[0], (DWORD)out.size(), &got, nullptr));
        out.resize(got);
        size_t line = cut ? out.find('\n') : std::string::npos;
        if (line != std::string::npos) out.erase(0, line + 1);
    }
    CloseHandle(h);
    return ok;
}

// A text file into the bundle under name, masked; at most its last `most` bytes.
static bool TakeText(Bundle& b, const std::wstring& from, const std::wstring& name, ULONGLONG most, std::string* text = nullptr) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &fa)) { Info(b, name + L": none (" + from + L")"); return false; }
    ULONGLONG size = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    std::string data;
    std::wstring err;
    bool cut = false, ok = ReadTail(from, most, data, cut);
    if (!ok) err = ErrText(GetLastError());
    else ok = WriteText(b.staging + L"\\" + name, Mask(data), err);
    Log((ok ? L"bundled " : L"bundle FAILED ") + from + (err.empty() ? L"" : L": " + err));
    if (!ok) { b.failed += L"\n  " + from + L": " + err; return false; }
    ++b.files;
    Info(b, name + L": " + from + L", " + SizeText(size) + L", written " + UtcText(Ticks(fa.ftLastWriteTime)) +
                (cut ? L", only its last " + SizeText(most) : L""));
    if (text) *text = std::move(data);
    return true;
}

static bool Take(Bundle& b, const std::wstring& from, const std::wstring& name) {
    bool ok = CopyFileW(from.c_str(), (b.staging + L"\\" + name).c_str(), FALSE) != 0;
    Log((ok ? L"bundled " : L"bundle FAILED ") + from);
    if (ok) ++b.files;
    else b.failed += L"\n  " + from;
    return ok;
}

static const ULONGLONG kSecond = 10000000ULL;           // in FILETIME ticks
static const ULONGLONG kLogTail = 24ULL * 1024 * 1024;  // about 3.5 MB zipped: a few long evenings of play
static const size_t kDumpsPerKind = 3;

// A crash dump made smaller for sending. The game's own dump (26 MB) holds the data sections of
// every DLL loaded, graphics drivers among them, which no triage reads. Kept: everything outside
// a module (heap, stacks, thread blocks), the memory of the engine, of its helper Tacitus
// (dinput8.dll) and of our own DLLs, the thread list, contexts, exception, module list and every
// other stream.
//
// It relies on the layout Windows' dbghelp writes without full memory: the memory blobs form the
// tail of the file, everything else lies before the first blob. So the front is copied as it is,
// the kept blobs follow, the shortened memory list goes last, and only the memory list's directory
// entry and each thread's stack position change. A full-memory dump (Memory64List) or anything
// unexpected leaves the dump whole: the caller then sends it as it is. From BG3Access, ported
// there from the KOTOR accessibility installer's MinidumpStripper.
static bool KeepModule(const std::wstring& name) {
    for (const wchar_t* k : {L"game.dat", L"lotrbfme2ep1.exe", L"dinput8.dll", L"winmm.dll", L"aotraccess.asi", L"aotraccesscore.dll", L"prism.dll"})
        if (name == k) return true;
    return name.compare(0, 5, L"core-") == 0;  // the running core's copy, scripts\AotRAccess\live\core-<n>-<ticks>.dll
}

static bool StripDump(const std::string& in, std::string& out, std::wstring& why) {
    auto fits = [&](size_t at, size_t n) { return at <= in.size() && n <= in.size() - at; };
    auto u64 = [&](size_t at) { uint64_t v; memcpy(&v, in.data() + at, 8); return v; };
    if (!fits(0, 16) || U32(in, 0) != 0x504D444D) { why = L"not a minidump"; return false; }
    uint32_t streams = U32(in, 8), dir = U32(in, 12);
    if (!fits(dir, (size_t)streams * 12)) { why = L"stream directory out of range"; return false; }
    size_t memEntry = 0, memAt = 0, threadAt = 0, moduleAt = 0;
    for (uint32_t i = 0; i < streams; ++i) {
        size_t e = dir + (size_t)i * 12;
        uint32_t type = U32(in, e), rva = U32(in, e + 8);
        if (type == 9) { why = L"a full-memory dump (Memory64List)"; return false; }
        if (type == 5) memEntry = e, memAt = rva;
        else if (type == 3) threadAt = rva;
        else if (type == 4) moduleAt = rva;
    }
    if (!memEntry || !moduleAt || !fits(memAt, 4) || !fits(moduleAt, 4) || (threadAt && !fits(threadAt, 4))) {
        why = L"no memory or module list";
        return false;
    }

    struct Module { uint64_t from, to; bool keep; };
    std::vector<Module> modules;
    uint32_t moduleCount = U32(in, moduleAt);
    if (!fits(moduleAt + 4, (size_t)moduleCount * 108)) { why = L"module list out of range"; return false; }
    for (uint32_t m = 0; m < moduleCount; ++m) {
        size_t r = moduleAt + 4 + (size_t)m * 108;
        uint32_t nameAt = U32(in, r + 20);
        std::wstring name;
        if (fits(nameAt, 4) && fits(nameAt + 4, U32(in, nameAt)))
            name = Lower(FileName(std::wstring((const wchar_t*)(in.data() + nameAt + 4), U32(in, nameAt) / 2)));
        modules.push_back({u64(r), u64(r) + U32(in, r + 8), KeepModule(name)});
    }
    auto kept = [&](uint64_t address) {
        for (const Module& m : modules)
            if (address >= m.from && address < m.to) return m.keep;
        return true;  // heap, stack, thread block
    };

    struct Range { uint64_t start; uint32_t size, rva; };
    std::vector<Range> ranges;
    uint32_t rangeCount = U32(in, memAt);
    if (!fits(memAt + 4, (size_t)rangeCount * 16)) { why = L"memory list out of range"; return false; }
    uint32_t front = 0xFFFFFFFF;
    for (uint32_t r = 0; r < rangeCount; ++r) {
        size_t d = memAt + 4 + (size_t)r * 16;
        Range x{u64(d), U32(in, d + 8), U32(in, d + 12)};
        if (x.rva && !fits(x.rva, x.size)) { why = L"memory range out of range"; return false; }
        if (x.rva) front = (std::min)(front, x.rva);
        ranges.push_back(x);
    }
    uint32_t threads = threadAt ? U32(in, threadAt) : 0;
    if (threads && !fits(threadAt + 4, (size_t)threads * 48)) { why = L"thread list out of range"; return false; }
    for (uint32_t t = 0; t < threads; ++t) {
        uint32_t rva = U32(in, threadAt + 4 + (size_t)t * 48 + 36);
        if (rva) front = (std::min)(front, rva);  // a thread without a stack has none
    }
    if (front == 0xFFFFFFFF || front > in.size()) { why = L"no memory in the dump"; return false; }
    // The layout this relies on: every stream before the first memory blob.
    for (uint32_t i = 0; i < streams; ++i) {
        size_t e = dir + (size_t)i * 12;
        if (U32(in, e) != 5 && U32(in, e + 8) && (uint64_t)U32(in, e + 8) + U32(in, e + 4) > front) {
            why = L"a stream lies among the memory blobs";
            return false;
        }
    }

    out.assign(in, 0, front);
    std::vector<std::pair<uint32_t, uint32_t>> moved;  // old rva -> new rva
    auto place = [&](uint32_t rva, uint32_t size) -> uint32_t {
        for (const auto& m : moved) if (m.first == rva) return m.second;
        uint32_t now = (uint32_t)out.size();
        out.append(in, rva, size);
        moved.push_back({rva, now});
        return now;
    };
    std::string list(4, '\0');
    uint32_t keptCount = 0;
    for (const Range& x : ranges) {
        if (!x.rva || !x.size || !kept(x.start)) continue;
        uint32_t rva = place(x.rva, x.size);
        list.append((const char*)&x.start, 8);
        AddU32(list, x.size);
        AddU32(list, rva);
        ++keptCount;
    }
    for (uint32_t t = 0; t < threads; ++t) {
        size_t r = threadAt + 4 + (size_t)t * 48;
        uint32_t size = U32(in, r + 32), rva = U32(in, r + 36);
        if (rva && fits(rva, size)) PutU32(out, r + 36, place(rva, size));
    }
    PutU32(list, 0, keptCount);
    if ((uint64_t)out.size() + list.size() > 0xFFFFFFFFULL) { why = L"too large"; return false; }
    PutU32(out, memEntry + 4, (uint32_t)list.size());
    PutU32(out, memEntry + 8, (uint32_t)out.size());
    out += list;
    return true;
}

// When the crashed process started, as FILETIME ticks, from the dump's MiscInfo stream (15:
// ProcessCreateTime, a time_t, valid with MINIDUMP_MISC1_PROCESS_TIMES); 0 when it does not say.
static ULONGLONG DumpProcessStart(const std::string& in) {
    if (in.size() < 16 || U32(in, 0) != 0x504D444D) return 0;
    uint32_t streams = U32(in, 8), dir = U32(in, 12);
    for (uint32_t i = 0; i < streams; ++i) {
        size_t e = dir + (size_t)i * 12;
        if (e + 12 > in.size()) return 0;
        if (U32(in, e) != 15) continue;
        uint32_t size = U32(in, e + 4), rva = U32(in, e + 8);
        if (size < 24 || (size_t)rva + 24 > in.size() || !(U32(in, rva + 4) & 2)) return 0;
        return (ULONGLONG)U32(in, rva + 12) * kSecond + 116444736000000000ULL;  // 1970 in FILETIME
    }
    return 0;
}

// A dump into the bundle, made smaller where it can be (StripDump); otherwise as it is.
// started: when the crashed process started, or 0.
static bool TakeDump(Bundle& b, const LogFile& f, const std::wstring& name, std::wstring& note, ULONGLONG& started) {
    std::string in, out;
    std::wstring why, err;
    started = 0;
    if (!ReadAll(f.path, in)) why = L"not read: " + ErrText(GetLastError());
    else started = DumpProcessStart(in);
    if (!why.empty() || !StripDump(in, out, why)) {}
    else if (out.size() >= in.size()) return Take(b, f.path, name);  // nothing of a driver in it
    else if (WriteText(b.staging + L"\\" + name, out, err)) {
        note = L", made smaller from " + SizeText(in.size()) + L" to " + SizeText(out.size());
        Log(L"bundled " + f.path + note);
        ++b.files;
        return true;
    }
    if (!err.empty()) why = err;
    note = L", whole (" + why + L")";
    Log(L"dump not made smaller: " + f.path + L": " + why);
    return Take(b, f.path, name);
}

static std::wstring ExeVersion(const std::wstring& path);  // self-update section

struct CollectJob { Paths p; std::wstring zip, err; Bundle b; };

// Where Windows puts what a program without administrator rights "writes" under Program Files.
static std::wstring VirtualStore(const std::wstring& path) {
    return path.size() > 3 ? Env(L"LOCALAPPDATA") + L"\\VirtualStore" + path.substr(2) : L"";
}

static std::wstring RegText(HKEY root, const wchar_t* key, const wchar_t* value) {
    return RegString(root, key, value, KEY_WOW64_64KEY);
}

static void InfoFile(Bundle& b, const std::wstring& path, const std::wstring& shown) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) { Info(b, L"  " + shown + L": MISSING"); return; }
    ULONGLONG size = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    std::wstring v = ExeVersion(path);
    Info(b, L"  " + shown + L": " + std::to_wstring(size) + L" bytes, written " + UtcText(Ticks(fa.ftLastWriteTime)) + L", sha256 " +
                Widen(FileSha256(path).substr(0, 16)) + (v.empty() ? L"" : L", version " + v));
}

// The last starts of the mod, its last line and the errors it logged, from its log.
static void InfoSessions(Bundle& b, const std::string& log) {
    std::vector<std::string> starts;
    std::string last;
    size_t failures = 0;
    for (const std::string& l : Lines(log)) {
        if (l.empty()) continue;
        last = l;
        if (l.find("AotRAccess loader loaded") != std::string::npos) starts.push_back(l);
        if (l.find("exception") != std::string::npos || l.find("crash") != std::string::npos) ++failures;
    }
    Info(b, L"");
    Info(b, L"Starts of the game in the mod's log: " + std::to_wstring(starts.size()) + L", the last ones:");
    for (size_t i = starts.size() > 10 ? starts.size() - 10 : 0; i < starts.size(); ++i) Info(b, L"  " + Widen(starts[i].substr(0, 200)));
    Info(b, L"Last line: " + Widen(last.substr(0, 300)));
    Info(b, L"Lines naming an exception or crash: " + std::to_wstring(failures));
}

static bool CollectWork(void* arg) {
    auto* job = (CollectJob*)arg;
    const Paths& p = job->p;
    Bundle& b = job->b;
    MaskInit(p);
    b.staging = WorkDir() + L"\\logs";
    DeleteTree(b.staging);
    MakeDirs(b.staging);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    TIME_ZONE_INFORMATION tz = {};
    DWORD season = GetTimeZoneInformation(&tz);
    long offset = -(tz.Bias + (season == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : season == TIME_ZONE_ID_STANDARD ? tz.StandardBias : 0));

    Info(b, L"AotR Access log bundle");
    Info(b, L"Captured: " + UtcText(Ticks(now)) + L"; the logs use local time, UTC" + (offset < 0 ? L"" : L"+") + std::to_wstring(offset) + L" minutes");
    Info(b, std::wstring(L"Installer: ") + kSetupVersion);
    const wchar_t* nt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    wchar_t lang[LOCALE_NAME_MAX_LENGTH] = L"";
    LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), lang, LOCALE_NAME_MAX_LENGTH, 0);
    Info(b, L"Windows: " + RegText(HKEY_LOCAL_MACHINE, nt, L"ProductName") + L" " + RegText(HKEY_LOCAL_MACHINE, nt, L"DisplayVersion") +
                L", build " + RegText(HKEY_LOCAL_MACHINE, nt, L"CurrentBuild") + L", language " + lang);
    std::wstring readers;
    for (const wchar_t* r : {L"nvda.exe", L"jfw.exe", L"Narrator.exe", L"ZDSRMain.exe", L"SuperNova.exe"})
        if (ProcessRunning(r)) readers += std::wstring(readers.empty() ? L"" : L", ") + r;
    Info(b, L"Screen readers running: " + (readers.empty() ? L"none known" : readers));
    std::wstring running = GameRunning();
    Info(b, L"Game running now: " + (running.empty() ? L"no" : running));
    Info(b, L"");
    Info(b, L"Game folder: " + p.rotwk);
    Info(b, L"Game data: " + p.appData);
    std::wstring version = AotrReg(L"Version");
    Info(b, L"Age of the Ring version (registry): " + (version.empty() ? L"none" : version));
    ExeStamp engine = ReadStamp(p.engine);
    std::string engineSha = FileSha256(p.engine);
    std::wstring proven = ProvenVersion(p.modDir + L"\\proven.txt", engineSha);
    Info(b, L"game.dat: " + (engine.ok ? L"stamp " + Hex(engine.ts) + (engine.ts == kEngineStamp ? L" (the known engine)" : L" (UNKNOWN engine)") : L"not read") +
                L", " + std::to_wstring(engine.size) + L" bytes, sha256 " + Widen(engineSha) + (!proven.empty() ? L", proven as " + proven
                                       : FileExists(p.modDir + L"\\proven.txt") ? L", not in the mod's proven list" : L", the mod here has no proven list"));

    // The mod's files: what install.txt promises and what is there.
    Record rec = ReadRecord(p);
    std::string recText;
    ReadAll(p.record, recText);
    Info(b, L"");
    Info(b, rec.ok ? L"Mod installed by the installer, version " + rec.version : std::wstring(L"install.txt: none (not installed, or unpacked by hand)"));
    for (const std::string& l : Lines(recText)) if (StartsWith(l, "setup=") || StartsWith(l, "source=")) Info(b, L"  " + Widen(l));
    std::vector<std::wstring> files = rec.files;
    if (files.empty()) files = {L"winmm.dll", L"scripts\\AotRAccess.asi", L"scripts\\AotRAccess\\AotRAccessCore.dll", L"scripts\\AotRAccess\\prism.dll"};
    for (const std::wstring& f : files) InfoFile(b, p.rotwk + L"\\" + f, f);
    Info(b, L"Other DLLs in rotwk:");
    for (const wchar_t* pattern : {L"*.dll", L"*.asi"})
        for (const LogFile& f : FilesIn(p.rotwk, pattern))
            if (Lower(f.name) != L"winmm.dll") InfoFile(b, f.path, f.name);

    Info(b, L"");
    Info(b, L"In the bundle:");
    std::string modLog;
    TakeText(b, p.scripts + L"\\AotRAccess.log", L"AotRAccess.log", kLogTail, &modLog);
    std::wstring shadow = VirtualStore(p.scripts + L"\\AotRAccess.log");
    if (FileExists(shadow)) TakeText(b, shadow, L"AotRAccess-virtualstore.log", kLogTail, modLog.empty() ? &modLog : nullptr);
    if (FileExists(p.scripts + L"\\AotRAccess.setup.log")) TakeText(b, p.scripts + L"\\AotRAccess.setup.log", L"setup-installed.log", 1 << 20);
    std::wstring previous = Env(L"TEMP") + L"\\AotRAccess-setup.log";
    if (FileExists(previous)) TakeText(b, previous, L"setup-previous-run.log", 1 << 20);
    TakeText(b, p.rotwk + L"\\Tacitus.log", L"game-Tacitus.log", 4 << 20);
    TakeText(b, p.rotwk + L"\\Tacitus.ini", L"game-Tacitus.ini", 1 << 20);
    TakeText(b, p.appData + L"\\Options.ini", L"game-Options.ini", 1 << 20);
    TakeText(b, p.appData + L"\\Launcher Files\\app.log", L"launcher-app.log", 4 << 20);
    for (const wchar_t* f : {L"aotr_settings.ini", L"engine_state.json", L"campaign.ini"})
        TakeText(b, p.appData + L"\\Launcher Files\\config\\" + f, std::wstring(L"launcher-") + f, 1 << 20);
    // The mod's own state (training switches, records): not what the release put there.
    int state = 0;
    for (const LogFile& f : FilesIn(p.modDir, L"*.txt")) {
        std::wstring low = Lower(f.name);
        bool shipped = low == L"install.txt";
        for (const std::wstring& r : rec.files) shipped = shipped || Lower(FileName(r)) == low;
        if (!rec.ok)  // unpacked by hand: the data files by name
            for (const wchar_t* d : {L"maptext.txt", L"roads.txt", L"gates.txt", L"objscripts.txt", L"naval.txt", L"protect.txt", L"regions.txt"})
                shipped = shipped || low == d;
        if (!shipped && f.size <= (1 << 20) && low.compare(0, 5, L"dump-") != 0 && ++state <= 10) TakeText(b, f.path, L"mod-" + f.name, 1 << 20);
    }
    if (!modLog.empty()) InfoSessions(b, modLog);

    // Crash dumps: every one found is listed, the newest of each kind is taken.
    struct DumpKind { const wchar_t* what; std::vector<LogFile> files; };
    std::vector<DumpKind> kinds = {{L"the game's own", FilesIn(p.rotwk, L"DUMP_*.dmp")}, {L"Windows'", {}}};
    for (const wchar_t* exe : {L"game.dat", L"lotrbfme2ep1.exe"})
        for (const LogFile& f : FilesIn(Env(L"LOCALAPPDATA") + L"\\CrashDumps", (std::wstring(exe) + L".*.dmp").c_str())) kinds[1].files.push_back(f);
    std::sort(kinds[1].files.begin(), kinds[1].files.end(), [](const LogFile& x, const LogFile& y) { return x.written > y.written; });
    Info(b, L"");
    Info(b, L"Crash dumps, newest first (the newest " + std::to_wstring(kDumpsPerKind) + L" of each kind are in the bundle):");
    for (const DumpKind& k : kinds) {
        Info(b, std::wstring(L"  ") + k.what + L": " + std::to_wstring(k.files.size()));
        for (size_t i = 0; i < k.files.size(); ++i) {
            const LogFile& f = k.files[i];
            std::wstring note, name = L"dump-" + f.name;
            ULONGLONG started = 0;
            bool take = i < kDumpsPerKind && !g_cancel && TakeDump(b, f, name, note, started);
            if (take) ++b.dumps;
            Info(b, L"    " + UtcText(f.written) + L"  " + SizeText(f.size) + L"  " + f.name +
                        (take ? L"  [in the bundle" + note + L"]" : L"") + (started ? L", the game started " + UtcText(started) : L""));
        }
    }

    // What Windows noted: 1000 a crash, 1001 its report, 1002 a hang.
    if (!g_cancel) {
        std::wstring raw = WorkDir() + L"\\events.txt", err;
        std::wstring cmd = L"\"" + Env(L"SystemRoot") + L"\\System32\\wevtutil.exe\" qe Application \"/q:*[System[(EventID=1000 or EventID=1001 or EventID=1002)] "
                           L"and EventData[(Data='game.dat') or (Data='lotrbfme2ep1.exe')]]\" /c:20 /rd:true /f:text /uni:true";
        bool ok = RunHidden(cmd, L"", 60000, L"wevtutil", err, raw);
        std::string data;
        std::wstring text;
        if (ok && ReadAll(raw, data)) {
            text.assign((const wchar_t*)data.data(), data.size() / 2);
            if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
        }
        DeleteFileW(raw.c_str());
        Info(b, L"");
        if (!ok) Info(b, L"Windows' error log: not read (" + err + L")");
        else if (text.empty()) Info(b, L"Windows' error log: nothing about the game");
        else if (WriteText(b.staging + L"\\windows-errors.txt", Mask(Narrow(text)), err)) {
            ++b.files;
            Info(b, L"windows-errors.txt: the newest crashes and hangs of the game Windows noted (20 at most)");
        }
    }

    // Saves: listed, not taken.
    std::vector<LogFile> saves = FilesIn(p.appData + L"\\Save", L"*");
    Info(b, L"");
    Info(b, L"Saves in " + p.appData + L"\\Save: " + std::to_wstring(saves.size()) + L", not in the bundle; the newest:");
    for (size_t i = 0; i < saves.size() && i < 10; ++i) Info(b, L"  " + UtcText(saves[i].written) + L"  " + SizeText(saves[i].size) + L"  " + saves[i].name);
    if (!b.failed.empty()) Info(b, L"\r\nCould not be read:" + b.failed);

    std::string text;
    for (const std::wstring& l : b.info) text += Narrow(l) + "\r\n";
    bool wrote = WriteText(b.staging + L"\\system-info.txt", "\xEF\xBB\xBF" + Mask(text), job->err);
    text.clear();
    for (const std::wstring& l : g_log) text += Narrow(l) + "\r\n";
    wrote = WriteText(b.staging + L"\\setup-this-run.log", Mask(text), job->err) && wrote;
    b.files += 2;
    if (g_cancel || !wrote) {
        if (g_cancel) job->err = T(L"отменено", L"cancelled");
        DeleteTree(b.staging);
        return false;
    }

    // Windows' own tar.exe writes the zip (-a: the format from the name).
    std::vector<std::wstring> names;
    ListFiles(b.staging, L"", names);
    std::wstring cmd = L"\"" + Env(L"SystemRoot") + L"\\System32\\tar.exe\" -a -c -f \"" + job->zip + L"\" -C \"" + b.staging + L"\"";
    for (const std::wstring& n : names) cmd += L" \"" + n + L"\"";
    DeleteFileW(job->zip.c_str());
    bool ok = RunHidden(cmd, L"", 600000, L"tar.exe", job->err) && FileExists(job->zip);
    DeleteTree(b.staging);
    return ok;
}

// Downloads, or the desktop when Windows names no Downloads folder; /collectto:<folder> in tests.
static std::wstring BundleFolder() {
    if (!g_collectArg.empty()) return g_collectArg;
    for (const KNOWNFOLDERID* id : {&FOLDERID_Downloads, &FOLDERID_Desktop}) {
        PWSTR path = nullptr;
        std::wstring dir;
        if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &path)) && path) dir = path;
        CoTaskMemFree(path);
        if (!dir.empty() && DirExists(dir)) return dir;
    }
    return WorkDir();
}

// Puts the file itself on the clipboard, as Ctrl+C in Explorer does: a tester pastes it into a
// chat or a letter with Ctrl+V.
static bool CopyFileToClipboard(const std::wstring& path) {
    size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!mem) return false;
    auto* d = (DROPFILES*)GlobalLock(mem);
    d->pFiles = sizeof(DROPFILES);
    d->fWide = TRUE;
    memcpy((char*)d + sizeof(DROPFILES), path.c_str(), path.size() * sizeof(wchar_t));
    GlobalUnlock(mem);
    bool ok = false;
    // Setting data needs an owner window (EmptyClipboard under OpenClipboard(nullptr) leaves none).
    HWND owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    for (int i = 0; i < 10; ++i) {  // another program may hold the clipboard for a moment
        if (!OpenClipboard(owner)) { Sleep(50); continue; }
        EmptyClipboard();
        ok = SetClipboardData(CF_HDROP, mem) != nullptr;
        CloseClipboard();
        break;
    }
    if (owner) DestroyWindow(owner);  // the data stays: Windows owns it now
    if (!ok) GlobalFree(mem);
    Log(ok ? L"the bundle is on the clipboard" : L"clipboard FAILED");
    return ok;
}

static std::wstring Collect(const Paths& p) {
    CollectJob job;
    job.p = p;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[64];
    swprintf_s(name, L"AotRAccess-logs-%04d%02d%02d-%02d%02d%02d.zip", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring dir = BundleFolder();
    MakeDirs(dir);
    job.zip = dir + L"\\" + name;
    Log(L"collect: game " + p.rotwk + L" -> " + job.zip);
    if (!RunBusy(T(L"Собираю журналы...", L"Collecting the logs..."), CollectWork, &job)) {
        Log(L"collect FAILED: " + job.err);
        return T(L"Не удалось собрать журналы: ", L"Could not collect the logs: ") + (job.err.empty() ? T(L"отменено", L"cancelled") : job.err);
    }
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    GetFileAttributesExW(job.zip.c_str(), GetFileExInfoStandard, &fa);
    std::wstring size = SizeText(((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
    Log(L"collect: " + std::to_wstring(job.b.files) + L" files, " + std::to_wstring(job.b.dumps) + L" dumps, " + size);
    bool copied = !g_auto && CopyFileToClipboard(job.zip);
    std::wstring text = job.zip + L"\n" + size + T(L", файлов: ", L", files: ") + std::to_wstring(job.b.files) +
                        T(L", из них дампов вылета: ", L", crash dumps among them: ") + std::to_wstring(job.b.dumps) + L".\n\n" +
                        (copied ? T(L"Файл уже скопирован: откройте чат или письмо и нажмите Ctrl+V. ", L"The file is copied already: open a chat or a letter and press Ctrl+V. ") : L"") +
                        T(L"Напишите рядом, что вы делали и что пошло не так. Установщик сам ничего никуда не отправляет.",
                          L"Write beside it what you were doing and what went wrong. The installer itself sends nothing anywhere.") +
                        T(L"\n\nИмя пользователя Windows в текстовых файлах скрыто. ", L"\n\nYour Windows user name is masked in the text files. ") +
                        (job.b.dumps ? T(L"В дампах вылета оно может встретиться.", L"The crash dumps may still hold it.") : L"");
    enum { kDone = 401, kShow = 402, kIssues = 403 };
    int r = Choose(T(L"Журналы собраны в один файл.", L"The logs are collected in one file."), text,
                   {{kDone, T(L"Готово", L"Done")},
                    {kShow, T(L"Показать файл в папке", L"Show the file in its folder")},
                    {kIssues, T(L"Открыть страницу сообщений об ошибках на GitHub\nНужен аккаунт GitHub; файл приложите к сообщению", L"Open the bug report page on GitHub\nNeeds a GitHub account; attach the file to the report")}},
                   kDone);
    if (r == kShow) ShellRunUnelevated(L"explorer.exe", L"/select,\"" + job.zip + L"\"");
    if (r == kIssues) ShellRunUnelevated(L"https://github.com/" + g_repo + L"/issues/new", L"");
    g_said = true;
    return L"";
}

// ---------------------------------------------------------------- self-update

// The mod is always the newest, for it is downloaded; what the installer does with it is only as
// new as the exe the player happens to have. So the release zip carries
// scripts\AotRAccess\setup.txt (make_release.ps1: version=, sha256=, size= of the
// AotRAccess-Setup.exe published beside it). When that version is newer, the exe of the same
// release is downloaded, and runs only when its SHA-256, size and version resource are right. The
// running exe is renamed to <name>.old, the new one takes its name and is started with this run's
// arguments, the package already downloaded (/source, /from) and /updated:<our version>. It never
// blocks: offline, no setup.txt, a bad hash, a "no" all go on with the exe that runs.

#pragma comment(lib, "version.lib")

static const wchar_t kAsideSuffix[] = L".old";

// The version in an exe's version resource ("1.4.0.0"), or "".
static std::wstring ExeVersion(const std::wstring& path) {
    DWORD handle = 0, n = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!n) return L"";
    std::vector<BYTE> buf(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, buf.data()) || !VerQueryValueW(buf.data(), L"\\", (void**)&fi, &len) || !fi)
        return L"";
    return std::to_wstring(HIWORD(fi->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(fi->dwFileVersionMS)) + L"." +
           std::to_wstring(HIWORD(fi->dwFileVersionLS)) + L"." + std::to_wstring(LOWORD(fi->dwFileVersionLS));
}

static std::wstring RunningExe() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return n && n < MAX_PATH * 2 ? std::wstring(buf, n) : L"";
}

// Housekeeping on every run: the .old exe a swap left beside us (waiting up to five seconds
// for the old run to exit when we were just started by it), and downloaded installers.
static void SelfUpdateCleanUp() {
    std::wstring aside = RunningExe() + kAsideSuffix;
    for (int i = 0; FileExists(aside); ++i) {
        if (DeleteFileW(aside.c_str())) { Log(L"self-update: removed " + aside); break; }
        if (g_updatedFrom.empty() || i >= 20) { Log(L"self-update: " + aside + L" still in use, left for the next run"); break; }
        Sleep(250);
    }
    for (const LogFile& f : FilesIn(WorkDir(), L"AotRAccess-Setup-*.exe"))
        if (Lower(f.path) != Lower(RunningExe())) DeleteFileW(f.path.c_str());
}

struct SetupInfo { std::wstring version; std::string sha; unsigned long long size = 0; };

static SetupInfo ReadSetupInfo(const Package& pkg) {
    SetupInfo s;
    std::string text;
    if (!ReadAll(pkg.dir + L"\\scripts\\AotRAccess\\setup.txt", text)) return s;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text = text.substr(3);  // a byte-order mark
    for (std::string line : Lines(text)) {
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (StartsWith(line, "version=")) s.version = Widen(line.substr(8));
        else if (StartsWith(line, "sha256=")) s.sha = LowerAscii(line.substr(7));
        else if (StartsWith(line, "size=")) s.size = _strtoui64(line.c_str() + 5, nullptr, 10);
    }
    return s;
}

struct SetupFetch { std::wstring url, path, err; };

static bool SetupFetchWork(void* arg) {
    auto* job = (SetupFetch*)arg;
    std::string data;
    if (!HttpGetRetry(job->url, data, job->err)) return false;
    return WriteText(job->path, data, job->err);
}

// Starts exe with this run's arguments (not /updated, /source, /from) and the ones given.
static bool StartWith(const std::wstring& exe, const std::wstring& extra) {
    std::wstring cmd = L"\"" + exe + L"\"";
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i], low = Lower(a);
        if (low.compare(0, 9, L"/updated:") == 0 || low.compare(0, 8, L"/source:") == 0 || low.compare(0, 6, L"/from:") == 0) continue;
        cmd += L" \"" + a + L"\"";
    }
    LocalFree(argv);
    cmd += L" " + extra;
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi = {};
    bool ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi) != 0;
    Log(L"self-update: started " + cmd + (ok ? L"" : L" FAILED " + ErrText(GetLastError())));
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    return ok;
}

// True when a newer installer took over: the caller ends this run without a word.
static bool SelfUpdate(const Package& pkg) {
    if (!g_updatedFrom.empty() || g_noSelfUpdate || g_uninstall || g_collect) return false;
    if (g_auto && g_setupSourceArg.empty()) return false;
    SetupInfo info = ReadSetupInfo(pkg);
    if (info.version.empty()) { Log(L"self-update: the release has no setup.txt"); return false; }
    if (CompareVersions(info.version, kSetupVersion) <= 0) { Log(L"self-update: installer " + std::wstring(kSetupVersion) + L" is current"); return false; }
    if (info.sha.size() != 64) { Log(L"self-update: setup.txt has no usable sha256, not updating"); return false; }
    if (g_setupSourceArg.empty() && pkg.tag.empty()) { Log(L"self-update: no release to download it from"); return false; }
    int r = Ask(T(L"Вышла новая версия установщика: ", L"A newer installer is out: ") + info.version +
                    T(L" (у вас ", L" (this one is ") + kSetupVersion +
                    T(L"). Сначала обновить установщик? Он скачается, заменит этот файл и продолжит сам.",
                      L"). Update the installer first? It downloads, replaces this file and goes on by itself."),
                MB_YESNO | MB_ICONQUESTION, IDYES);
    if (r != IDYES) { Log(L"self-update: declined"); return false; }

    SetupFetch job;
    job.path = WorkDir() + L"\\AotRAccess-Setup-" + info.version + L".exe";
    if (!g_setupSourceArg.empty()) {
        if (!CopyFileW(g_setupSourceArg.c_str(), job.path.c_str(), FALSE)) job.err = ErrText(GetLastError());
    } else {
        job.url = L"https://github.com/" + g_repo + L"/releases/download/" + pkg.tag + L"/AotRAccess-Setup.exe";
        RunBusy(T(L"Скачиваю новую версию установщика...", L"Downloading the new installer..."), SetupFetchWork, &job);
    }
    std::wstring problem;
    std::string have = FileSha256(job.path);
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    unsigned long long size = GetFileAttributesExW(job.path.c_str(), GetFileExInfoStandard, &fa)
                                  ? ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow : 0;
    std::wstring fileVersion = ExeVersion(job.path);
    if (!FileExists(job.path)) problem = job.err.empty() ? T(L"отменено", L"cancelled") : job.err;
    else if (have != info.sha) problem = L"sha256 " + Widen(have) + L", setup.txt says " + Widen(info.sha);
    else if (info.size && size != info.size) problem = L"size " + std::to_wstring(size) + L", setup.txt says " + std::to_wstring(info.size);
    else if (CompareVersions(fileVersion, kSetupVersion) <= 0) problem = L"its version resource says " + fileVersion;
    if (!problem.empty()) {
        Log(L"self-update FAILED: " + problem);
        DeleteFileW(job.path.c_str());
        Tell(T(L"Не удалось обновить установщик (", L"Could not update the installer (") + problem +
             T(L"). Продолжаю с этой версией.", L"). Going on with this version."), MB_ICONWARNING);
        return false;
    }
    Log(L"self-update: " + job.path + L" verified, version " + fileVersion);

    // The new exe into our place; where that cannot be done, the downloaded copy runs.
    std::wstring self = RunningExe(), aside = self + kAsideSuffix, target = job.path;
    DeleteFileW(aside.c_str());
    if (!self.empty() && MoveFileExW(self.c_str(), aside.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (MoveFileExW(job.path.c_str(), self.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            target = self;
            Log(L"self-update: replaced " + self + L", the old one is " + aside + L" until the new one removes it");
        } else {
            Log(L"self-update: could not move the new installer into place: " + ErrText(GetLastError()));
            DeleteFileW(self.c_str());  // a copy across drives that died halfway
            MoveFileExW(aside.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    } else {
        Log(L"self-update: could not move the running installer aside: " + ErrText(GetLastError()));
    }
    std::wstring extra = L"\"/updated:" + std::wstring(kSetupVersion) + L"\"";
    // The release already here goes along: a local one as it was given, a downloaded one as
    // its unpacked folder (named AotRAccess-<version>) with the address it came from.
    if (!g_source.empty()) extra += L" \"/source:" + g_source + L"\"";
    else if (!pkg.dir.empty()) extra += L" \"/source:" + pkg.dir + L"\" \"/from:" + pkg.source + L"\"";
    return StartWith(target, extra);
}

// The line the updated installer adds to its last message.
static std::wstring SelfUpdateNotice() {
    if (g_updatedFrom.empty()) return L"";
    bool staged = Lower(Parent(RunningExe())) == Lower(WorkDir());
    return T(L"Установщик обновился с версии ", L"The installer updated itself from version ") + g_updatedFrom +
           T(L" до ", L" to ") + kSetupVersion + L"." +
           (staged ? T(L" Файл, который вы запускали, заменить не удалось: в следующий раз скачайте AotRAccess-Setup.exe заново.",
                       L" The file you started could not be replaced: next time, download AotRAccess-Setup.exe again.")
                   : L"") +
           L"\n\n";
}

// ---------------------------------------------------------------- the run

static std::wstring AskForGame() {
    enum { kPick = 301, kPage = 302 };
    int r = Choose(T(L"Age of the Ring не найдена автоматически.", L"Age of the Ring was not found automatically."),
                   T(L"Если игра уже установлена, укажите её папку: в ней есть папки aotr и rotwk. Если игры ещё нет, сначала скачайте и установите её: это бесплатно, около 20 ГБ.",
                     L"If the game is installed, choose its folder: it holds the folders aotr and rotwk. If not, download and install it first: it is free, about 20 GB."),
                   {{kPick, T(L"Указать папку игры", L"Choose the game folder")},
                    {kPage, T(L"Открыть страницу загрузки игры", L"Open the game's download page")}}, IDCANCEL);
    if (r == kPage) ShellRunUnelevated(kGamePage, L"");
    if (r != kPick) return L"";
    std::wstring pick, root;
    while (PickFolder(pick)) {
        Log(L"picked: " + pick);
        if (GameRoot(pick, root)) return root;
        if (Ask(T(L"В этой папке нет Age of the Ring:\n", L"This folder holds no Age of the Ring:\n") + pick +
                    T(L"\n\nНужна папка, внутри которой есть папки aotr и rotwk. Выбрать ещё раз?", L"\n\nThe right folder holds the folders aotr and rotwk. Choose again?"),
                MB_RETRYCANCEL | MB_ICONWARNING, IDCANCEL) != IDRETRY) break;
    }
    return L"";
}

// False when the player gave up waiting for the game to close.
static bool WaitGameClosed() {
    for (;;) {
        std::wstring running = GameRunning();
        if (running.empty()) return true;
        Log(L"game running: " + running);
        if (!g_gameArg.empty() && g_auto) return true;  // tests on a copy while the player plays
        if (Ask(T(L"Игра сейчас запущена. Сохранитесь, закройте игру и нажмите «Повторить».", L"The game is running. Save, close it and press Retry."),
                MB_RETRYCANCEL | MB_ICONWARNING, IDCANCEL) != IDRETRY) return false;
    }
}

static std::wstring Run(std::wstring root) {
    if (root.empty()) {
        if (!g_auto) root = AskForGame();
        if (root.empty()) return T(L"Игра не найдена, ничего не изменено.", L"The game was not found, nothing changed.");
    }
    Paths p = MakePaths(root);
    Log(L"game " + p.rotwk + L" | data " + p.appData);
    if (g_collect) return Collect(p);

    Record rec = ReadRecord(p);
    bool installed = rec.ok || FileExists(p.scripts + L"\\AotRAccess.asi");
    std::wstring busy = T(L"Отменено: игра запущена. Ничего не изменено.", L"Cancelled: the game is running. Nothing changed.");
    if (g_uninstall) {
        if (!installed) return T(L"Мод не установлен, удалять нечего.", L"The mod is not installed.");
        return WaitGameClosed() ? Uninstall(p) : busy;
    }

    FetchJob job;
    bool got = FindPackage(job);
    if (!got) Log(L"release not found: " + job.err);
    enum { kInstall = 201, kRemove = 202, kCollect = 203 };
    int choice = kInstall;
    if (g_updatedFrom.empty()) {  // the self-updated installer goes on where the old one was told to install
        std::wstring title, text;
        std::vector<Choice> choices;
        if (!installed) {
            title = T(L"Мод AotR Access ещё не установлен.", L"AotR Access is not installed yet.");
            text = T(L"Игра: ", L"Game: ") + p.rotwk;
            if (got) choices.push_back({kInstall, T(L"Установить мод, версия ", L"Install the mod, version ") + job.pkg.version});
        } else {
            title = T(L"Мод AotR Access установлен", L"AotR Access is installed") + (rec.version.empty() ? L"" : T(L", версия ", L", version ") + rec.version) + L".";
            size_t gone = 0;
            for (const std::wstring& f : rec.files) if (!FileExists(p.rotwk + L"\\" + f)) ++gone;
            if (!rec.ok && !FileExists(p.loader)) gone = 1;
            Log(L"installed " + rec.version + L", files missing: " + std::to_wstring(gone));
            bool newer = rec.version.empty() || CompareVersions(rec.version, job.pkg.version) < 0;
            if (gone) text = T(L"Часть файлов мода пропала, поэтому он может молчать: так бывает после обновления игры или из-за антивируса. Установите его ещё раз. ",
                               L"Some of the mod's files are gone, so it may be silent: a game update or an antivirus can do that. Install it again. ");
            if (got) {
                text += newer ? T(L"Доступна версия ", L"Available: version ") + job.pkg.version + L"." : T(L"У вас последняя версия.", L"You have the newest version.");
                choices.push_back({kInstall, (newer ? T(L"Обновить до версии ", L"Update to version ") : T(L"Переустановить версию ", L"Reinstall version ")) + job.pkg.version});
            }
        }
        if (!got) text += T(L"\nНе удалось проверить обновления: ", L"\nCould not check for updates: ") + job.err +
                          T(L". Проверьте подключение к интернету и запустите установщик ещё раз.", L". Check the internet connection and run the installer again.");
        choices.push_back({kCollect, T(L"Собрать журналы для сообщения об ошибке\nВсё нужное в одном zip-файле в папке «Загрузки». Игру закрывать не обязательно",
                                       L"Collect logs for a bug report\nEverything needed in one zip in Downloads. The game may stay open")});
        if (installed) choices.push_back({kRemove, T(L"Удалить мод", L"Remove the mod")});
        choice = Choose(title, text, choices, got ? kInstall : IDCANCEL);
    }
    if (choice == kCollect) return Collect(p);
    if (choice == kRemove) return WaitGameClosed() ? Uninstall(p) : busy;
    if (choice != kInstall) return T(L"Ничего не изменено.", L"Nothing changed.");

    if (!got) return T(L"Не удалось найти мод: ", L"Could not find the mod: ") + job.err;
    if (!GetPackage(job)) {
        Log(L"package FAILED: " + job.err);
        return T(L"Не удалось скачать мод: ", L"Could not download the mod: ") + job.err +
               T(L"\nПроверьте подключение к интернету и запустите установщик ещё раз.", L"\nCheck the internet connection and run the installer again.");
    }
    if (SelfUpdate(job.pkg)) { g_handedOver = true; return L""; }
    if (!WaitGameClosed()) return busy;
    bool ok = false;
    std::wstring report = Install(p, job.pkg, ok), err;
    if (ok) {
        std::string text;
        for (const std::wstring& l : g_log) text += Narrow(l) + "\r\n";
        WriteText(p.scripts + L"\\AotRAccess.setup.log", text, err);
    }
    return report;
}

static void WriteLog() {
    std::string text;
    for (const std::wstring& l : g_log) text += Narrow(l) + "\r\n";
    std::wstring err, temp = Env(L"TEMP");
    if (!temp.empty()) WriteText(temp + L"\\AotRAccess-setup.log", text, err);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    g_ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
    bool check = false, findOnly = false;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (_wcsicmp(a.c_str(), L"/auto") == 0) g_auto = true;
        else if (_wcsicmp(a.c_str(), L"/uninstall") == 0) g_uninstall = true;
        else if (_wcsicmp(a.c_str(), L"/check") == 0) check = true;
        else if (_wcsicmp(a.c_str(), L"/find") == 0) findOnly = true;
        else if (_wcsicmp(a.c_str(), L"/en") == 0) g_ru = false;
        else if (_wcsicmp(a.c_str(), L"/collect") == 0) g_collect = true;
        else if (_wcsicmp(a.c_str(), L"/noselfupdate") == 0) g_noSelfUpdate = true;
        else if (_wcsnicmp(a.c_str(), L"/collectto:", 11) == 0) g_collect = true, g_collectArg = a.substr(11);
        else if (_wcsnicmp(a.c_str(), L"/game:", 6) == 0) g_gameArg = a.substr(6);
        else if (_wcsnicmp(a.c_str(), L"/appdata:", 9) == 0) g_appDataArg = a.substr(9);
        else if (_wcsnicmp(a.c_str(), L"/source:", 8) == 0) g_source = a.substr(8);
        else if (_wcsnicmp(a.c_str(), L"/repo:", 6) == 0) g_repo = a.substr(6);
        else if (_wcsnicmp(a.c_str(), L"/updated:", 9) == 0) g_updatedFrom = a.substr(9);
        else if (_wcsnicmp(a.c_str(), L"/setupsource:", 13) == 0) g_setupSourceArg = a.substr(13);
        else if (_wcsnicmp(a.c_str(), L"/from:", 6) == 0) g_fromArg = a.substr(6);
    }
    LocalFree(argv);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[64];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    Log(std::wstring(L"AotR Access setup ") + kSetupVersion + L" " + stamp + L" repo " + g_repo + (g_auto ? L" auto" : L"") +
        (g_uninstall ? L" uninstall" : L"") + (g_updatedFrom.empty() ? L"" : L" updated from " + g_updatedFrom));
    SelfUpdateCleanUp();

    if (check) {  // test: find, download and unpack the newest release
        FetchJob job;
        bool ok = FindWork(&job) && FetchWork(&job);
        std::vector<std::wstring> files;
        if (!job.pkg.dir.empty()) ListFiles(job.pkg.dir, L"", files);
        Log(std::wstring(L"check ") + (ok ? L"ok" : L"FAILED " + job.err) + L", " + std::to_wstring(files.size()) + L" files in " + job.pkg.dir);
        WriteLog();
        return ok ? 0 : 1;
    }
    std::vector<std::wstring> found = FindGame();
    if (findOnly) { WriteLog(); CoUninitialize(); return found.empty() ? 1 : 0; }
    std::wstring root = found.empty() ? L"" : found[0], summary;
    if (!g_auto && found.size() > 1) {
        std::vector<Choice> choices;
        for (size_t i = 0; i < found.size(); ++i) choices.push_back({(int)(100 + i), found[i]});
        int r = Choose(T(L"Найдено несколько копий игры. С какой работать?", L"Several copies of the game were found. Which one?"), L"", choices, 100);
        root = r >= 100 && r < 100 + (int)found.size() ? found[r - 100] : L"";
        if (root.empty()) summary = T(L"Ничего не изменено.", L"Nothing changed.");
    }
    if (summary.empty()) summary = Run(root);
    if (!g_handedOver && !g_said)
        Tell(SelfUpdateNotice() + summary +
             T(L"\n\nЗапустите установщик ещё раз в любой момент, чтобы обновить или удалить мод или собрать журналы для сообщения об ошибке.",
               L"\n\nRun this installer again any time to update or remove the mod, or to collect the logs for a bug report."));
    WriteLog();
    CoUninitialize();
    return 0;
}
