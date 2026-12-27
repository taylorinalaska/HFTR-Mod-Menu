// hfctl - command-line client/launcher for the Homefront: The Revolution native bridge.
#include <windows.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include "../common/protocol.h"

namespace {

const wchar_t* kExeName = L"Homefront2_Release.exe";
const wchar_t* kDefaultGameDir = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Homefront_The_Revolution";
const wchar_t* kSteamAppId = L"223100";

std::wstring GameDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"HF_GAME_DIR", buf, MAX_PATH);
    return n && n < MAX_PATH ? buf : kDefaultGameDir;
}
std::wstring SelfDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf);
    return p.substr(0, p.find_last_of(L'\\'));
}
std::wstring UserCfgPath() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &p))) out = std::wstring(p) + L"\\homefront2\\game.cfg";
    CoTaskMemFree(p);
    return out;
}
std::wstring UserDir() { std::wstring c = UserCfgPath(); return c.substr(0, c.find_last_of(L'\\')); }
std::wstring SnapshotDir() { return SelfDir() + L"\\session-backup"; }
std::wstring CfgBackupPath() { return UserCfgPath() + L".hfctl-orig"; }
std::wstring StatePath() { return SelfDir() + L"\\hfctl.state"; }
bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// ---- process helpers ------------------------------------------------------------------------
std::vector<DWORD> FindGamePids() {
    std::vector<DWORD> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof pe};
    if (Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, kExeName) == 0) out.push_back(pe.th32ProcessID);
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return out;
}
bool Alive(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}
DWORD LaunchedPid() {  // pid recorded by `hfctl launch`, 0 if none
    std::ifstream f(StatePath());
    DWORD pid = 0;
    f >> pid;
    return pid;
}
DWORD TargetPid() {
    DWORD pid = LaunchedPid();
    if (pid && Alive(pid)) return pid;
    auto pids = FindGamePids();
    return pids.empty() ? 0 : pids[0];
}

struct WndInfo { DWORD pid; HWND hwnd; };
BOOL CALLBACK EnumProc(HWND h, LPARAM lp) {
    WndInfo* wi = (WndInfo*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != wi->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    char cls[64] = "";
    GetClassNameA(h, cls, sizeof cls);
    if (!strcmp(cls, "ConsoleWindowClass") || !strcmp(cls, "IME")) return TRUE;
    wi->hwnd = h;
    return FALSE;
}
HWND GameWindow(DWORD pid) {
    WndInfo wi{pid, nullptr};
    EnumWindows(EnumProc, (LPARAM)&wi);
    return wi.hwnd;
}

int PrintWindow(DWORD pid) {
    HWND h = GameWindow(pid);
    if (!h) { fprintf(stderr, "error: no visible top-level window for pid %lu\n", pid); return 1; }
    RECT c{}, w{};
    GetClientRect(h, &c);
    GetWindowRect(h, &w);
    char cls[128] = "", title[256] = "";
    GetClassNameA(h, cls, sizeof cls);
    GetWindowTextA(h, title, sizeof title);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
    bool covers = w.left <= mi.rcMonitor.left && w.top <= mi.rcMonitor.top && w.right >= mi.rcMonitor.right && w.bottom >= mi.rcMonitor.bottom;
    printf("pid=%lu\nhwnd=0x%llX\nclass=%s\ntitle=%s\nclient=%ldx%ld\nwindow_rect=%ld,%ld,%ld,%ld\nstyle=0x%08llX\ncaption=%d\ncovers_monitor=%d\n",
           pid, (unsigned long long)(uintptr_t)h, cls, title, c.right, c.bottom, w.left, w.top, w.right, w.bottom,
           (unsigned long long)style, (int)((style & WS_CAPTION) == WS_CAPTION), (int)covers);
    return 0;
}

// ---- bridge connection ----------------------------------------------------------------------
HANDLE Connect(DWORD pid, DWORD waitMs = 0) {
    std::wstring name = HF_PIPE_PREFIX + std::to_wstring(pid);
    DWORD start = GetTickCount();
    for (;;) {
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        if (GetLastError() == ERROR_PIPE_BUSY) { WaitNamedPipeW(name.c_str(), 2000); continue; }
        if (GetTickCount() - start >= waitMs) return INVALID_HANDLE_VALUE;
        Sleep(100);
    }
}

// Sends one request. Returns 0 ok, 2 bridge-reported error, 3 transport failure.
int Request(HANDLE pipe, const std::string& line, std::string* bodyOut = nullptr, bool print = true);
int Request(HANDLE pipe, const std::string& line, std::string* bodyOut, bool print) {
    std::string resp;
    if (!hf::WriteFrame(pipe, line) || !hf::ReadFrame(pipe, resp)) {
        if (print) fprintf(stderr, "error: bridge connection lost\n");
        return 3;
    }
    size_t nl = resp.find('\n');
    std::string head = resp.substr(0, nl), body = nl == std::string::npos ? "" : resp.substr(nl + 1);
    if (head.compare(0, 3, "err") == 0) {
        if (print) fprintf(stderr, "error: %s\n", head.size() > 4 ? head.c_str() + 4 : "unknown");
        if (bodyOut) *bodyOut = head;
        return 2;
    }
    if (bodyOut) *bodyOut = body;
    if (print && !body.empty()) printf("%s\n", body.c_str());
    return 0;
}

bool Inject(DWORD pid, const std::wstring& dll, std::string& why) {
    HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
    if (!proc) { why = "OpenProcess failed " + std::to_string(GetLastError()); return false; }
    SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = mem && WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr);
    if (ok) {
        HANDLE th = CreateRemoteThread(proc, nullptr, 0, (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"), mem, 0, nullptr);
        if (th) {
            WaitForSingleObject(th, 15000);
            DWORD code = 0;
            GetExitCodeThread(th, &code);
            ok = code != 0;
            if (!ok) why = "LoadLibraryW returned NULL in target";
            CloseHandle(th);
        } else { ok = false; why = "CreateRemoteThread failed " + std::to_string(GetLastError()); }
    } else if (why.empty()) why = "remote allocation/write failed " + std::to_string(GetLastError());
    if (mem) VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    CloseHandle(proc);
    return ok;
}

HANDLE Attach(DWORD pid, std::string& why) {
    HANDLE pipe = Connect(pid);
    if (pipe != INVALID_HANDLE_VALUE) return pipe;
    std::wstring dll = SelfDir() + L"\\hfbridge.dll";
    if (!Exists(dll)) { why = "hfbridge.dll not found next to hfctl.exe"; return INVALID_HANDLE_VALUE; }
    if (!Inject(pid, dll, why)) return INVALID_HANDLE_VALUE;
    pipe = Connect(pid, 20000);
    if (pipe == INVALID_HANDLE_VALUE) why = "bridge loaded but its pipe never appeared";
    return pipe;
}

// ---- game.cfg handling (temporary windowed override, original restored on close) ------------
void RestoreCfg() {
    if (!Exists(CfgBackupPath())) return;
    if (CopyFileW(CfgBackupPath().c_str(), UserCfgPath().c_str(), FALSE)) {
        DeleteFileW(CfgBackupPath().c_str());
        printf("restored original game.cfg\n");
    } else fprintf(stderr, "warning: could not restore game.cfg (%lu); original kept at game.cfg.hfctl-orig\n", GetLastError());
}

bool WriteWindowedCfg(int w, int h) {
    std::wstring cfg = UserCfgPath();
    if (!Exists(cfg)) return true;  // nothing to preserve; command line handles sizing
    if (!Exists(CfgBackupPath()) && !CopyFileW(cfg.c_str(), CfgBackupPath().c_str(), TRUE)) return false;
    std::ifstream in(CfgBackupPath());
    std::ostringstream out;
    std::string line;
    auto key = [](const std::string& l) {
        std::string k = l.substr(0, l.find('='));
        while (!k.empty() && isspace((unsigned char)k.back())) k.pop_back();
        for (char& c : k) c = (char)tolower((unsigned char)c);
        return k;
    };
    while (std::getline(in, line)) {
        std::string k = key(line);
        if (k == "r_fullscreen" || k == "r_fullscreenwindow" || k == "r_width" || k == "r_height") continue;
        out << line << "\n";
    }
    out << "r_fullscreen = 0\nr_fullscreenWindow = 0\nr_Width = " << w << "\nr_Height = " << h << "\n";
    std::ofstream o(cfg, std::ios::trunc);
    o << out.str();
    return o.good();
}

// ---- save/profile snapshot: test sessions must not alter the user's progress -----------------
int Run(const std::wstring& cmdline) {
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}
bool Mirror(const std::wstring& from, const std::wstring& to) {  // robocopy exit codes < 8 are success
    int rc = Run(L"robocopy \"" + from + L"\" \"" + to + L"\" /MIR /R:2 /W:1 /NFL /NDL /NJH /NJS /NP");
    return rc >= 0 && rc < 8;
}
const wchar_t* kSnapDirs[] = {L"SaveGames", L"Profiles"};
bool SnapshotActive() { return Exists(SnapshotDir() + L"\\ACTIVE"); }
bool TakeSnapshot() {
    if (SnapshotActive()) return true;  // an earlier session never restored; keep the older (true original) copy
    for (auto d : kSnapDirs)
        if (Exists(UserDir() + L"\\" + d) && !Mirror(UserDir() + L"\\" + d, SnapshotDir() + L"\\" + d)) return false;
    std::ofstream f(SnapshotDir() + L"\\ACTIVE");
    f << "snapshot of saves/profiles taken by hfctl launch; restored by hfctl close\n";
    return f.good();
}
void RestoreSnapshot() {
    if (!SnapshotActive()) return;
    bool ok = true;
    for (auto d : kSnapDirs)
        if (Exists(SnapshotDir() + L"\\" + d)) ok = Mirror(SnapshotDir() + L"\\" + d, UserDir() + L"\\" + d) && ok;
    if (ok) { DeleteFileW((SnapshotDir() + L"\\ACTIVE").c_str()); printf("restored saves and profiles from pre-launch snapshot\n"); }
    else fprintf(stderr, "warning: restoring saves failed; snapshot kept at %ls\n", SnapshotDir().c_str());
}

// ---- window sizing ---------------------------------------------------------------------------
// The engine refuses render sizes below 512x300, so small windows are produced by keeping a
// valid render resolution and shrinking the window; DXGI scales the back buffer into it.
bool FitWindow(DWORD pid, int w, int h) {
    HWND wnd = GameWindow(pid);
    if (!wnd) return false;
    RECT c{};
    for (int i = 0; i < 6; i++) {
        RECT r{};
        GetClientRect(wnd, &c);
        GetWindowRect(wnd, &r);
        if (c.right == w && c.bottom == h) break;
        SetWindowPos(wnd, nullptr, 0, 0, (r.right - r.left) + (w - c.right), (r.bottom - r.top) + (h - c.bottom), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(150);
    }
    RECT r{}, work{};
    GetWindowRect(wnd, &r);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    SetWindowPos(wnd, nullptr, work.right - (r.right - r.left), work.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    GetClientRect(wnd, &c);
    return c.right == w && c.bottom == h;
}

int CVarInt(HANDLE pipe, const char* name) {
    std::string body;
    if (Request(pipe, std::string("cvar get ") + name, &body, false) != 0) return -1;
    size_t p = body.find("value=");
    return p == std::string::npos ? -1 : atoi(body.c_str() + p + 6);
}
bool SetRenderSize(HANDLE pipe, int w, int h) {
    for (int attempt = 0; attempt < 5; attempt++) {
        if (CVarInt(pipe, "r_Width") == w && CVarInt(pipe, "r_Height") == h) return true;
        // One dimension per step: the renderer applies a change over the next frames and writes
        // the resulting client size back, which discards a second change made too early.
        if (CVarInt(pipe, "r_Height") != h) { Request(pipe, "cvar set r_Height " + std::to_string(h), nullptr, false); Sleep(2000); }
        if (CVarInt(pipe, "r_Width") != w) { Request(pipe, "cvar set r_Width " + std::to_string(w), nullptr, false); Sleep(2000); }
    }
    return CVarInt(pipe, "r_Width") == w && CVarInt(pipe, "r_Height") == h;
}

// ---- commands -------------------------------------------------------------------------------
// SteamAPI_Init in the game needs HKCU\Software\Valve\Steam\ActiveProcess to name a running client with
// a signed-in user. Steam can be running with both values 0 (seen 2026-10-11 after it had been offline).
static bool SteamReady() {
    DWORD pid = 0, user = 0, n = sizeof(DWORD);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, nullptr, &pid, &n);
    n = sizeof(DWORD);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD, nullptr, &user, &n);
    return pid != 0 && user != 0;
}

int CmdLaunch(int argc, wchar_t** argv) {
    int w = 854, h = 480;
    bool inject = true, keep = false, installed = false;
    std::wstring extra;
    for (int i = 0; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--size" && i + 1 < argc) { if (swscanf(argv[++i], L"%dx%d", &w, &h) != 2) { fprintf(stderr, "error: --size expects WxH\n"); return 1; } }
        else if (a == L"--no-inject") inject = false;
        else if (a == L"--keep-changes") keep = true;
        else if (a == L"--installed") { inject = false; installed = true; }  // test the installed auto-loader
        else extra += L" " + a;
    }
    if (!FindGamePids().empty()) { fprintf(stderr, "error: %ls is already running; use `hfctl attach` or close it first\n", kExeName); return 1; }
    if (!SteamReady()) {
        fprintf(stderr, "error: Steam is not ready (no logged-in client registered); the game would stop with "
                        "\"Failed to initialize Steam API\". Restart Steam and try again.\n");
        return 1;
    }
    RestoreCfg();  // leftovers from an interrupted session
    RestoreSnapshot();
    if (!keep && !TakeSnapshot()) { fprintf(stderr, "error: could not snapshot saves/profiles; not launching\n"); return 1; }
    int rw = w, rh = h;  // render resolution the engine will accept
    if (w < 512 || h < 300) { rw = 640; rh = 640 * h / w; if (rh < 300) rh = 360; }
    if (!WriteWindowedCfg(rw, rh)) { fprintf(stderr, "error: could not prepare temporary game.cfg\n"); return 1; }

    std::wstring bin = GameDir() + L"\\Bin64", exe = bin + L"\\" + kExeName;
    wchar_t cmd[2048];
    swprintf(cmd, 2048, L"\"%ls\"%ls", exe.c_str(), extra.c_str());  // "+cvar value" args are rejected by this build
    SetEnvironmentVariableW(L"SteamAppId", kSteamAppId);
    if (!installed) SetEnvironmentVariableW(L"HF_NO_AUTOLOAD", L"1");  // dev session: inject the build under test instead
    SetEnvironmentVariableW(L"SteamGameId", kSteamAppId);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd, nullptr, nullptr, FALSE, 0, nullptr, bin.c_str(), &si, &pi)) {
        fprintf(stderr, "error: CreateProcess failed %lu\n", GetLastError());
        RestoreCfg();
        return 1;
    }
    CloseHandle(pi.hThread);
    DWORD pid = pi.dwProcessId;
    printf("launched pid %lu, waiting for window...\n", pid);

    // Never wait open-ended here: on 2026-10-11 a launcher stuck in this loop adopted a game the user
    // started from Steam minutes later, rewrote its config and injected a second bridge into it.
    HWND wnd = nullptr;
    bool adoptedOnce = false;
    ULONGLONG deadline = GetTickCount64() + 180000;
    while (!wnd && GetTickCount64() < deadline) {
        if (WaitForSingleObject(pi.hProcess, 100) != WAIT_TIMEOUT) {
            // Steam may relaunch the game itself right away; adopt that one replacement, nothing later.
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            DWORD adopted = 0;
            for (int j = 0; j < 150 && !adopted && !adoptedOnce; j++) { auto p = FindGamePids(); if (!p.empty()) adopted = p[0]; else Sleep(100); }
            if (!adopted) {
                fprintf(stderr, "error: game exited early (code %lu)%s\n", code,
                        adoptedOnce ? "" : " and was not relaunched; if it showed \"Failed to initialize Steam API\", restart Steam");
                CloseHandle(pi.hProcess);
                RestoreCfg();
                if (!keep) RestoreSnapshot();
                return 1;
            }
            adoptedOnce = true;
            printf("original process exited (code %lu); adopted relaunched pid %lu\n", code, adopted);
            CloseHandle(pi.hProcess);
            pi.hProcess = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, adopted);
            pid = adopted;
        }
        wnd = GameWindow(pid);
    }
    CloseHandle(pi.hProcess);
    { std::ofstream f(StatePath(), std::ios::trunc); f << pid << "\n"; }
    if (!wnd) {
        fprintf(stderr, "error: no game window after 180 s; stopping pid %lu and restoring config and saves\n", pid);
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) { TerminateProcess(h, 1); CloseHandle(h); }
        Sleep(1500);
        RestoreCfg();
        if (!keep) RestoreSnapshot();
        return 1;
    }
    Sleep(1500);
    int rc = 0;
    if (inject) {
        std::string why;
        HANDLE pipe = Attach(pid, why);
        if (pipe == INVALID_HANDLE_VALUE) { fprintf(stderr, "error: attach failed: %s\n", why.c_str()); PrintWindow(pid); return 1; }
        printf("bridge attached\n");
        if (!SetRenderSize(pipe, rw, rh)) fprintf(stderr, "warning: engine did not accept render size %dx%d\n", rw, rh);
        // The engine re-applies its own display settings a few seconds into startup (observed: it
        // jumped back to 1280x600 borderless). Hold the requested size until it stays put for 8 s.
        for (int stable = 0, tries = 0; stable < 8 && tries < 40; tries++) {
            RECT c{};
            GetClientRect(GameWindow(pid), &c);
            if (CVarInt(pipe, "r_Width") == rw && CVarInt(pipe, "r_Height") == rh && c.right == w && c.bottom == h) { stable++; Sleep(1000); continue; }
            stable = 0;
            SetRenderSize(pipe, rw, rh);
            FitWindow(pid, w, h);
        }
        Request(pipe, "winlock lock " + std::to_string(w) + "x" + std::to_string(h), nullptr, false);
        printf("render_size=%dx%d\n", CVarInt(pipe, "r_Width"), CVarInt(pipe, "r_Height"));
        CloseHandle(pipe);
    }
    bool fit = FitWindow(pid, w, h);
    PrintWindow(pid);
    if (!fit) { fprintf(stderr, "warning: client area does not match requested %dx%d\n", w, h); rc = 4; }
    return rc;
}

// Normal play session with the mod menu: the player's own display settings and saves are used
// untouched (no temporary config, no snapshot/restore), the bridge is injected once the window exists.
int CmdPlay() {
    if (!FindGamePids().empty()) { fprintf(stderr, "error: %ls is already running; use `hfctl attach`\n", kExeName); return 1; }
    std::wstring bin = GameDir() + L"\\Bin64", exe = bin + L"\\" + kExeName;
    std::wstring cmd = L"\"" + exe + L"\"";
    SetEnvironmentVariableW(L"SteamAppId", kSteamAppId);
    SetEnvironmentVariableW(L"SteamGameId", kSteamAppId);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, bin.c_str(), &si, &pi)) {
        fprintf(stderr, "error: CreateProcess failed %lu\n", GetLastError());
        return 1;
    }
    CloseHandle(pi.hThread);
    printf("launched pid %lu with your normal settings, waiting for window...\n", pi.dwProcessId);
    HWND wnd = nullptr;
    for (int i = 0; i < 1800 && !wnd && WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT; i++) wnd = GameWindow(pi.dwProcessId);
    CloseHandle(pi.hProcess);
    if (!wnd) { fprintf(stderr, "error: the game window never appeared\n"); return 1; }
    Sleep(3000);
    std::string why;
    HANDLE pipe = Attach(pi.dwProcessId, why);
    if (pipe == INVALID_HANDLE_VALUE) { fprintf(stderr, "error: attach failed: %s\n", why.c_str()); return 1; }
    CloseHandle(pipe);
    printf("bridge attached - press F2 in game for the mod menu\n");
    return 0;
}

// keepSaves: the player made progress on purpose during this session (e.g. a new save); keep
// SaveGames/Profiles as they are now and only put the display settings back.
void FinishSession(bool keepSaves) {
    RestoreCfg();
    if (!keepSaves) { RestoreSnapshot(); return; }
    if (SnapshotActive()) {
        DeleteFileW((SnapshotDir() + L"\\ACTIVE").c_str());
        printf("kept current saves and profiles (pre-launch copy remains in %ls until the next launch)\n", SnapshotDir().c_str());
    }
}

// ---- install / uninstall the auto-loading mod menu into the retail game -------------------------
// Files: Bin64\dinput8.dll (loader proxy), Bin64\hfmod\ (hfbridge.dll, plugins\, log) and Mods\hftr_*\ (module data).
bool IsOurLoader(const std::wstring& dll) {
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    bool ours = m && GetProcAddress(m, "HfModMenuLoader");
    if (m) FreeLibrary(m);
    return ours;
}
int CmdInstall(bool install) {
    std::wstring bin = GameDir() + L"\\Bin64", proxy = bin + L"\\dinput8.dll", dir = bin + L"\\hfmod";
    if (!FindGamePids().empty()) { fprintf(stderr, "error: close the game first\n"); return 1; }
    if (Exists(proxy) && !IsOurLoader(proxy)) {
        fprintf(stderr, "error: Bin64\\dinput8.dll belongs to something else (another mod?); not touching it\n");
        return 1;
    }
    if (!install) {
        DeleteFileW(proxy.c_str());
        Run(L"cmd /c rmdir /s /q \"" + dir + L"\"");
        Run(L"cmd /c for /d %d in (\"" + GameDir() + L"\\Mods\\hftr_*\") do rmdir /s /q \"%d\"");
        RemoveDirectoryW((GameDir() + L"\\Mods").c_str());  // only succeeds when it is empty
        bool gone = !Exists(proxy) && !Exists(dir);
        printf(gone ? "mod menu uninstalled; the game folder is back to stock\n" : "warning: some files could not be removed\n");
        return gone ? 0 : 1;
    }
    std::wstring src = SelfDir();
    if (!Exists(src + L"\\loader\\dinput8.dll") || !Exists(src + L"\\hfbridge.dll")) { fprintf(stderr, "error: build first (build.ps1)\n"); return 1; }
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW((dir + L"\\plugins").c_str(), nullptr);
    bool ok = CopyFileW((src + L"\\hfbridge.dll").c_str(), (dir + L"\\hfbridge.dll").c_str(), FALSE) &&
              CopyFileW((src + L"\\loader\\dinput8.dll").c_str(), proxy.c_str(), FALSE);
    if (!ok) { fprintf(stderr, "error: copy failed (%lu)\n", GetLastError()); return 1; }
    // feature modules (build\plugins\hftr_*.dll) and their data mods (build\moddata\<name> -> <game>\Mods\<name>)
    Run(L"cmd /c del /q \"" + dir + L"\\plugins\\hftr_*.dll\" 2>nul");
    Run(L"cmd /c copy /y \"" + src + L"\\plugins\\hftr_*.dll\" \"" + dir + L"\\plugins\\\" >nul");
    Run(L"cmd /c for /d %d in (\"" + GameDir() + L"\\Mods\\hftr_*\") do rmdir /s /q \"%d\"");
    if (Exists(src + L"\\moddata")) Run(L"cmd /c xcopy /e /i /q /y \"" + src + L"\\moddata\" \"" + GameDir() + L"\\Mods\" >nul");
    printf("mod menu installed into %ls\nstart the game normally (Steam) and press F2\n", bin.c_str());
    return 0;
}

int CmdClose(bool keepSaves) {
    DWORD pid = LaunchedPid();
    if (!pid || !Alive(pid)) {
        printf("no running game launched by hfctl\n");
        DeleteFileW(StatePath().c_str());
        if (FindGamePids().empty()) FinishSession(keepSaves);
        return 0;
    }
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
    const char* how = "quit command";
    HANDLE pipe = Connect(pid);
    bool asked = false;
    if (pipe != INVALID_HANDLE_VALUE) {
        asked = Request(pipe, "exec quit", nullptr, false) != 2;  // a dropped pipe means the game is already exiting
        CloseHandle(pipe);
    }
    if (!asked || WaitForSingleObject(proc, 20000) == WAIT_TIMEOUT) {
        how = "WM_CLOSE";
        if (HWND h = GameWindow(pid)) PostMessageW(h, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(proc, 15000) == WAIT_TIMEOUT) {
            how = "TerminateProcess";
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 10000);
        }
    }
    bool dead = WaitForSingleObject(proc, 0) != WAIT_TIMEOUT;
    CloseHandle(proc);
    printf("game pid %lu %s (via %s)\n", pid, dead ? "terminated" : "STILL RUNNING", how);
    if (dead) { DeleteFileW(StatePath().c_str()); Sleep(500); FinishSession(keepSaves); }
    return dead ? 0 : 1;
}

std::string Narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

int Repl(HANDLE pipe, DWORD pid) {
    printf("hfctl connected to pid %lu. Type `help` for bridge commands, `quit` to leave (game keeps running).\n", pid);
    std::string line;
    for (;;) {
        printf("hf> ");
        fflush(stdout);
        if (!std::getline(std::cin, line)) break;
        if (line.empty()) continue;
        if (line == "quit" || line == "exit") break;
        int rc = Request(pipe, line);
        if (rc == 3) return 3;
        if (line == "detach" && rc == 0) break;
    }
    return 0;
}

void Usage() {
    printf("hfctl - Homefront: The Revolution live control CLI (protocol %d)\n\n"
           "  hfctl launch [--size WxH] [--no-inject] [--keep-changes] [game args]\n"
           "                          start the game in a small window (default 854x480) and attach;\n"
           "                          saves/profiles/game.cfg are snapshotted and restored by `close`\n"
           "  hfctl play              start the game with YOUR settings and saves, plus the F2 mod menu\n"
           "  hfctl install | uninstall   add/remove the auto-loading mod menu in the retail game (Bin64)\n"
           "  hfctl attach            inject the bridge into a running game\n"
           "  hfctl window [fit WxH]  Win32 facts about the game window; `fit` resizes its client area\n"
           "  hfctl close [--keep-saves]   quit the game hfctl launched; restore game.cfg and, unless\n"
           "                          --keep-saves is given, the pre-launch saves/profiles\n"
           "  hfctl                   interactive prompt (attaches if needed)\n"
           "  hfctl <bridge command>  one-shot, e.g. `hfctl cvar get r_Width`, `hfctl help`\n\n"
           "exit codes: 0 ok, 1 local failure, 2 bridge reported an error, 3 connection lost, 4 window size mismatch\n",
           HF_PROTO_VERSION);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    std::wstring verb = argc > 1 ? argv[1] : L"";
    if (verb == L"--help" || verb == L"-h" || verb == L"usage") { Usage(); return 0; }
    if (verb == L"launch") return CmdLaunch(argc - 2, argv + 2);
    if (verb == L"install") return CmdInstall(true);
    if (verb == L"uninstall") return CmdInstall(false);
    if (verb == L"play") return CmdPlay();
    if (verb == L"close") return CmdClose(argc > 2 && std::wstring(argv[2]) == L"--keep-saves");

    DWORD pid = TargetPid();
    if (!pid) { fprintf(stderr, "error: game is not running (use `hfctl launch`)\n"); return 1; }
    if (verb == L"window") {
        int w = 0, h = 0;
        if (argc == 4 && std::wstring(argv[2]) == L"fit" && swscanf(argv[3], L"%dx%d", &w, &h) == 2) FitWindow(pid, w, h);
        return PrintWindow(pid);
    }

    std::string why;
    HANDLE pipe = Attach(pid, why);
    if (pipe == INVALID_HANDLE_VALUE) { fprintf(stderr, "error: attach failed: %s\n", why.c_str()); return 1; }
    int rc = 0;
    if (verb.empty()) rc = Repl(pipe, pid);
    else if (verb == L"attach") rc = Request(pipe, "status");
    else {
        std::string line;
        for (int i = 1; i < argc; i++) { if (i > 1) line += ' '; line += Narrow(argv[i]); }
        rc = Request(pipe, line);
    }
    CloseHandle(pipe);
    return rc;
}
