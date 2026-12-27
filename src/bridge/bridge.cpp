// hfbridge.dll - native bridge injected into Homefront2_Release.exe.
// Core: pipe server, command registry, main-thread dispatch (window subclass, no code patching),
// console/cvar/memory commands. Entities, overlay and plugins live in their own files.
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>
#include "../common/protocol.h"
#include "bridge.h"
#include "console.h"
#include "engine.h"

namespace hfb {

HMODULE g_self = nullptr;
uintptr_t g_base = 0;
bool g_buildOk = false;
HWND g_hwnd = nullptr;

static WNDPROC g_origProc = nullptr;
static bool g_unicodeWnd = false;
static UINT g_msg = 0;
static std::atomic<bool> g_detachRequested(false);
static std::atomic<int> g_clients(0);
static std::mutex g_pipeMutex;
static std::vector<HANDLE> g_pipes;
static const WPARAM kMagicSync = 0x48464252;   // 'HFBR'
static const WPARAM kMagicAsync = 0x48464241;  // 'HFBA'

void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring p(path);
    p = p.substr(0, p.find_last_of(L'\\') + 1) + L"hfbridge.log";
    FILE* f = _wfopen(p.c_str(), L"a");
    if (f) { fprintf(f, "[%lu] %s\n", GetCurrentProcessId(), buf); fclose(f); }
}

std::string Fmt(const char* fmt, ...) {
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

std::string Ok(const std::string& body) { return body.empty() ? "ok" : "ok\n" + body; }
std::string Err(const char* code, const std::string& msg) { return std::string("err ") + code + " " + msg; }

// ---- SEH guard: an engine fault becomes an error reply instead of a game crash ----------------
static bool Guarded(void (*fn)(void*), void* ctx, DWORD* code) {
    __try { fn(ctx); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { *code = GetExceptionCode(); return false; }
}
bool GuardedCall(const std::function<void()>& f, DWORD* code) {
    return Guarded([](void* c) { (*(const std::function<void()>*)c)(); }, (void*)&f, code);
}

// ---- main-thread dispatch -------------------------------------------------------------------
struct Job {
    std::function<void()> fn;
    std::atomic<int> state{0};  // 0 pending, 1 claimed by main thread, 2 cancelled by sender
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool faulted = false;
    DWORD faultCode = 0;
    ~Job() { CloseHandle(done); }
};

// ---- window size lock (keeps the test window small regardless of render resolution) ----------
static const UINT_PTR kLockTimer = 0x48464C4B;  // 'HFLK'
static int g_lockW = 0, g_lockH = 0;
static bool g_applyingLock = false;

static void ApplyWindowLock(HWND h) {
    if (g_lockW <= 0 || IsIconic(h)) return;
    RECT c{}, r{}, work{};
    GetClientRect(h, &c);
    GetWindowRect(h, &r);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int ow = (r.right - r.left) + (g_lockW - c.right), oh = (r.bottom - r.top) + (g_lockH - c.bottom);
    int x = work.right - ow, y = work.top;
    if (c.right == g_lockW && c.bottom == g_lockH && r.left == x && r.top == y) return;
    g_applyingLock = true;
    SetWindowPos(h, nullptr, x, y, ow, oh, SWP_NOZORDER | SWP_NOACTIVATE);
    g_applyingLock = false;
}

static LRESULT CALLBACK BridgeWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_msg && w == kMagicSync) {
        Job* job = (Job*)l;
        int expect = 0;
        if (job->state.compare_exchange_strong(expect, 1)) {
            job->faulted = !GuardedCall(job->fn, &job->faultCode);
            SetEvent(job->done);
        } else {
            delete job;  // sender gave up before we got here; it handed ownership to us
        }
        return 1;
    }
    if (m == g_msg && w == kMagicAsync) {
        auto fn = (std::function<void()>*)l;
        DWORD code = 0;
        if (!GuardedCall(*fn, &code)) Log("async main-thread job faulted: 0x%08lX", code);
        delete fn;
        return 1;
    }
    if (m == WM_TIMER && w == kLockTimer) {
        KillTimer(h, kLockTimer);
        ApplyWindowLock(h);
        return 0;
    }
    LRESULT r = g_unicodeWnd ? CallWindowProcW(g_origProc, h, m, w, l) : CallWindowProcA(g_origProc, h, m, w, l);
    // The renderer resizes the window to the render resolution on every device reset; when a
    // size lock is set, put it back shortly afterwards (deferred so we never fight mid-resize).
    if (m == WM_WINDOWPOSCHANGED && g_lockW > 0 && !g_applyingLock) SetTimer(h, kLockTimer, 150, nullptr);
    return r;
}

bool OnMainThread() { return g_hwnd && GetCurrentThreadId() == GetWindowThreadProcessId(g_hwnd, nullptr); }

std::string RunOnMain(std::function<void()> fn, DWORD timeoutMs) {
    if (!g_hwnd || !IsWindow(g_hwnd)) return Err("no_window", "game window not found");
    if (OnMainThread()) {
        DWORD code = 0;
        return GuardedCall(fn, &code) ? "" : Err("engine_fault", Fmt("exception 0x%08lX inside engine call", code));
    }
    Job* job = new Job;
    job->fn = std::move(fn);
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(g_hwnd, g_msg, kMagicSync, (LPARAM)job, SMTO_NORMAL, timeoutMs, &res)) {
        int expect = 0;
        if (job->state.compare_exchange_strong(expect, 2))
            return Err("timeout", "main thread did not service the request (loading or blocked?)");
        WaitForSingleObject(job->done, 120000);  // already running: must not free it underneath
    }
    std::string r;
    if (job->faulted) r = Err("engine_fault", Fmt("exception 0x%08lX inside engine call", job->faultCode));
    delete job;
    return r;
}

void PostToMain(std::function<void()> fn) {
    if (!g_hwnd) return;
    auto p = new std::function<void()>(std::move(fn));
    if (!PostMessageW(g_hwnd, g_msg, kMagicAsync, (LPARAM)p)) delete p;
}

// ---- small utilities ------------------------------------------------------------------------
bool SafeRead(uintptr_t addr, void* out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (void*)addr, out, n, &got) && got == n;
}
std::string StrPreview(uintptr_t p, size_t maxLen) {
    std::string s;
    for (size_t i = 0; i < maxLen; i++) {
        char c;
        if (!SafeRead(p + i, &c, 1)) return i ? s : "";
        if (!c) return s;
        if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) return "";
        s += c;
    }
    return s;
}
std::vector<std::string> Split(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        size_t j = i;
        while (j < s.size() && !isspace((unsigned char)s[j])) j++;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}
std::string Rest(const std::string& s, int skipWords) {
    size_t i = 0;
    for (int w = 0; w < skipWords; w++) {
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        while (i < s.size() && !isspace((unsigned char)s[i])) i++;
    }
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    return s.substr(i);
}
static bool ParseAddr(const std::string& t, uintptr_t& out) {
    const char* p = t.c_str();
    uintptr_t add = 0;
    if (_strnicmp(p, "exe+", 4) == 0) { add = g_base; p += 4; }
    char* end = nullptr;
    unsigned long long v = _strtoui64(p, &end, 16);
    if (end == p || *end) return false;
    out = add + (uintptr_t)v;
    return true;
}

// ---- command registry -----------------------------------------------------------------------
struct Command { std::string help; CommandFn fn; };
static std::map<std::string, Command> g_commands;
static std::vector<std::string> g_commandOrder;
static std::mutex g_cmdMutex;

void RegisterCommand(const std::string& verb, const std::string& help, CommandFn fn) {
    std::lock_guard<std::mutex> lock(g_cmdMutex);
    if (!g_commands.count(verb)) g_commandOrder.push_back(verb);
    g_commands[verb] = Command{help, std::move(fn)};
    if (LoadingOwner()) NoteOwnedCommand(verb);
}
void UnregisterCommand(const std::string& verb) {
    std::lock_guard<std::mutex> lock(g_cmdMutex);
    g_commands.erase(verb);
    for (size_t i = 0; i < g_commandOrder.size(); i++)
        if (g_commandOrder[i] == verb) { g_commandOrder.erase(g_commandOrder.begin() + i); break; }
}
bool HasCommand(const std::string& verb) {
    std::lock_guard<std::mutex> lock(g_cmdMutex);
    return g_commands.count(verb) != 0;
}
std::string HelpText() {
    std::lock_guard<std::mutex> lock(g_cmdMutex);
    std::string out;
    for (auto& v : g_commandOrder) out += g_commands[v].help + "\n";
    if (!out.empty()) out.pop_back();
    return out;
}
std::string Dispatch(const std::string& line) {
    std::vector<std::string> a = Split(line);
    if (a.empty()) return Err("empty", "empty request");
    CommandFn fn;
    {
        std::lock_guard<std::mutex> lock(g_cmdMutex);
        auto it = g_commands.find(a[0]);
        if (it == g_commands.end()) return Err("unsupported", "unknown bridge command '" + a[0] + "' (try: help)");
        fn = it->second.fn;
    }
    return fn(a, line);
}

// ---- engine access --------------------------------------------------------------------------
void* Console() {
    void* con = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pConsole);
    if (!con || *(uintptr_t*)con != g_base + eng::kRva_CXConsole_vtbl) return nullptr;
    return con;
}
std::string NeedConsole(void*& con) {
    if (!g_buildOk) return Err("unsupported_build", "executable does not match the build this bridge was verified against");
    con = Console();
    if (!con) return Err("no_console", "gEnv->pConsole is not initialised or has an unexpected vtable");
    return "";
}

struct PrintSink {
    std::string text;
    virtual ~PrintSink() {}
    virtual void Print(const char* s) { if (s) { text += s; text += '\n'; } }
};

std::string ExecOnMainThread(const std::string& cmd) {
    void* con = g_buildOk ? Console() : nullptr;
    if (!con) return "";
    PrintSink sink;
    eng::VCall<void>(con, eng::kCon_AddOutputPrintSink, (void*)&sink);
    DWORD code = 0;
    std::function<void()> f = [&] { eng::VCall<void>(con, eng::kCon_ExecuteString, cmd.c_str(), (uint32_t)0); };
    bool ok = GuardedCall(f, &code);
    eng::VCall<void>(con, eng::kCon_RemoveOutputPrintSink, (void*)&sink);
    if (!ok) RaiseException(code, 0, 0, nullptr);
    if (!sink.text.empty()) sink.text.pop_back();
    return sink.text;
}
bool CVarGetOnMainThread(const std::string& name, std::string& value) {
    void* con = g_buildOk ? Console() : nullptr;
    void* v = con ? eng::VCall<void*>(con, eng::kCon_GetCVar, name.c_str()) : nullptr;
    if (!v) return false;
    const char* s = eng::VCall<const char*>(v, eng::kVar_GetString);
    value = s ? s : "";
    return true;
}
bool CVarSetOnMainThread(const std::string& name, const std::string& value) {
    void* con = g_buildOk ? Console() : nullptr;
    void* v = con ? eng::VCall<void*>(con, eng::kCon_GetCVar, name.c_str()) : nullptr;
    if (!v) return false;
    eng::VCall<void>(v, eng::kVar_SetString, value.c_str());
    return true;
}

static const char* TypeName(int t) { return t == 1 ? "int" : t == 2 ? "float" : t == 3 ? "string" : "unknown"; }

static std::string DescribeVar(void* v) {
    using namespace eng;
    int type = VCall<int>(v, kVar_GetType);
    const char* name = VCall<const char*>(v, kVar_GetName);
    const char* val = VCall<const char*>(v, kVar_GetString);
    const char* help = VCall<const char*>(v, kVar_GetHelp);
    int flags = VCall<int>(v, kVar_GetFlags);
    return Fmt("name=%s\ntype=%s\nvalue=%s\nflags=0x%08X\nhelp=%s", name ? name : "", TypeName(type),
               val ? val : "", flags, help ? help : "");
}

// In-order walk of an MSVC2010 std::map (_Tree) with the given isnil offset.
template <typename F>
static void WalkTree(void* head, uintptr_t isNilOff, size_t limit, F visit) {
    auto L = [](void* n) { return *(void**)n; };
    auto P = [](void* n) { return *(void**)((char*)n + 8); };
    auto R = [](void* n) { return *(void**)((char*)n + 0x10); };
    auto nil = [&](void* n) { return *((char*)n + isNilOff) != 0; };
    void* n = L(head);
    while (n != head && !nil(n) && limit--) {
        visit(n);
        if (!nil(R(n))) {
            n = R(n);
            while (!nil(L(n))) n = L(n);
        } else {
            void* p = P(n);
            while (!nil(p) && n == R(p)) { n = p; p = P(p); }
            n = p;
        }
    }
}

// ---- built-in command handlers --------------------------------------------------------------
static std::string CmdStatus() {
    std::string s = Fmt("bridge=%s\nproto=%d\npid=%lu\nimage_base=0x%llX\nbuild_supported=%d\n", HF_BRIDGE_VERSION,
                        HF_PROTO_VERSION, GetCurrentProcessId(), (unsigned long long)g_base, (int)g_buildOk);
    if (g_hwnd && IsWindow(g_hwnd)) {
        RECT rc{}; GetClientRect(g_hwnd, &rc);
        char cls[128] = ""; GetClassNameA(g_hwnd, cls, sizeof cls);
        s += Fmt("hwnd=0x%llX\nwindow_class=%s\nclient=%ldx%ld\nstyle=0x%08lX\nwindow_thread=%lu\n",
                 (unsigned long long)(uintptr_t)g_hwnd, cls, rc.right, rc.bottom,
                 (unsigned long)GetWindowLongPtrW(g_hwnd, GWL_STYLE), GetWindowThreadProcessId(g_hwnd, nullptr));
    } else {
        s += "hwnd=0\n";
    }
    if (g_buildOk) {
        void* con = Console();
        s += Fmt("console=0x%llX\n", (unsigned long long)(uintptr_t)con);
        if (con)
            s += Fmt("cvars=%llu\ncommands=%llu\n", *(unsigned long long*)((char*)con + eng::kCon_VarMapSize),
                     *(unsigned long long*)((char*)con + eng::kCon_CommandMapSize));
    }
    if (!s.empty() && s.back() == '\n') s.pop_back();
    return Ok(s);
}

static std::string CmdCVar(const std::vector<std::string>& a, const std::string& line) {
    using namespace eng;
    void* con = nullptr;
    std::string e = NeedConsole(con);
    if (!e.empty()) return e;
    const char* usage = "cvar get <name> | cvar set <name> <value> | cvar list [prefix] | cvar dump [prefix]";
    if (a.size() < 2) return Err("usage", usage);
    std::string out, err;
    if (a[1] == "get" && a.size() == 3) {
        e = RunOnMain([&] {
            void* v = VCall<void*>(con, kCon_GetCVar, a[2].c_str());
            if (!v) err = Err("not_found", "no such cvar: " + a[2]); else out = DescribeVar(v);
        });
    } else if (a[1] == "set" && a.size() >= 4) {
        std::string value = Rest(line, 3);
        e = RunOnMain([&] {
            void* v = VCall<void*>(con, kCon_GetCVar, a[2].c_str());
            if (!v) { err = Err("not_found", "no such cvar: " + a[2]); return; }
            std::string before = VCall<const char*>(v, kVar_GetString);
            VCall<void>(v, kVar_SetString, value.c_str());
            std::string after = VCall<const char*>(v, kVar_GetString);
            out = Fmt("name=%s\nbefore=%s\nafter=%s", a[2].c_str(), before.c_str(), after.c_str());
        });
    } else if ((a[1] == "list" || a[1] == "dump") && a.size() <= 3) {
        bool dump = a[1] == "dump";
        std::string prefix = a.size() == 3 ? a[2] : "";
        e = RunOnMain([&] {
            int n = VCall<int>(con, kCon_GetNumVars);
            if (n < 0 || n > 200000) { err = Err("engine_state", Fmt("implausible cvar count %d", n)); return; }
            std::vector<const char*> names(n + 1);
            size_t got = VCall<size_t>(con, kCon_GetSortedVars, names.data(), (size_t)n, prefix.empty() ? (const char*)nullptr : prefix.c_str());
            for (size_t i = 0; i < got && i < (size_t)n; i++) {
                if (!dump) { out += names[i]; out += '\n'; continue; }
                void* v = VCall<void*>(con, kCon_GetCVar, names[i]);
                if (!v) continue;
                const char* val = VCall<const char*>(v, kVar_GetString);
                // Extra columns for the knowledge base: the ICVar implementation (vtable) and, for
                // by-reference cvars, the global the engine reads directly (pointer stored at +0x30).
                auto nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
                uintptr_t vt = *(uintptr_t*)v, data = *(uintptr_t*)((char*)v + 0x30), end = g_base + nt->OptionalHeader.SizeOfImage;
                std::string dataCol = (data >= g_base && data < end) ? Fmt("exe+%llX", (unsigned long long)(data - g_base)) : "-";
                out += Fmt("%s\t%s\t0x%08X\t%s\texe+%llX\t%s\n", names[i], TypeName(VCall<int>(v, kVar_GetType)), VCall<int>(v, kVar_GetFlags),
                           val ? val : "", (unsigned long long)(vt - g_base), dataCol.c_str());
            }
            if (!out.empty()) out.pop_back();
        });
    } else {
        return Err("usage", usage);
    }
    if (!e.empty()) return e;
    return err.empty() ? Ok(out) : err;
}

// Reverse-engineering primitive: call engine code on the main thread (SEH-guarded).
//   call v  <obj> <slot> [args...]   virtual call, integer/pointer return
//   call vf <obj> <slot> [args...]   virtual call, float return
//   call fn <addr|exe+rva> [args...] direct call, integer/pointer return
// Arguments are hex integers (or exe+rva) or s:text strings; floating-point arguments are not supported.
static std::string CmdCall(const std::vector<std::string>& a) {
    const char* usage = "call v|vf <obj> <slot> [args<=4] | call fn <addr|exe+rva> [args<=4]   (args: hex, exe+rva, s:text)";
    if (a.size() < 3 || (a[1] != "v" && a[1] != "vf" && a[1] != "fn")) return Err("usage", usage);
    bool virt = a[1] != "fn", flt = a[1] == "vf";
    uintptr_t target = 0;
    if (!ParseAddr(a[2], target)) return Err("usage", usage);
    size_t argAt = 3;
    unsigned long slot = 0;
    if (virt) {
        if (a.size() < 4) return Err("usage", usage);
        slot = strtoul(a[3].c_str(), nullptr, 0);
        argAt = 4;
        uintptr_t vt = 0, fn = 0;
        if (!SafeRead(target, &vt, 8) || !SafeRead(vt + slot * 8, &fn, 8)) return Err("unreadable", "object or vtable slot is not readable");
    }
    if (a.size() - argAt > 4) return Err("usage", "at most 4 arguments");
    uintptr_t iargs[4] = {0, 0, 0, 0};
    std::vector<std::string> keep(4);
    for (size_t i = argAt; i < a.size(); i++) {
        size_t k = i - argAt;
        if (a[i].compare(0, 2, "s:") == 0) { keep[k] = a[i].substr(2); iargs[k] = (uintptr_t)keep[k].c_str(); }
        else if (!ParseAddr(a[i], iargs[k])) return Err("usage", "bad argument: " + a[i]);
    }
    uintptr_t rax = 0;
    float fret = 0;
    std::string e = RunOnMain([&] {
        void* self = (void*)target;
        void* fn = virt ? (*(void***)self)[slot] : (void*)target;
        if (virt) {
            if (flt) fret = ((float (*)(void*, ...))fn)(self, iargs[0], iargs[1], iargs[2]);
            else rax = ((uintptr_t (*)(void*, ...))fn)(self, iargs[0], iargs[1], iargs[2]);
        } else {
            rax = ((uintptr_t (*)(uintptr_t, ...))fn)(iargs[0], iargs[1], iargs[2], iargs[3]);
        }
    });
    if (!e.empty()) return e;
    if (flt) return Ok(Fmt("float=%g", fret));
    auto nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    std::string out = Fmt("rax=0x%llX", (unsigned long long)rax);
    out += Fmt("\nlow32=%u (%d)", (unsigned)rax, (int)rax);
    if (rax >= g_base && rax < g_base + nt->OptionalHeader.SizeOfImage) out += Fmt("\nimage=exe+%llX", (unsigned long long)(rax - g_base));
    uintptr_t vt = 0;
    if (rax > 0x10000 && SafeRead(rax, &vt, 8) && vt >= g_base && vt < g_base + nt->OptionalHeader.SizeOfImage) out += Fmt("\nvtbl=exe+%llX", (unsigned long long)(vt - g_base));
    std::string sp = StrPreview(rax);
    if (sp.size() >= 2) out += "\nstring=" + sp;
    return Ok(out);
}

static std::string CmdMem(const std::vector<std::string>& a) {
    uintptr_t addr = 0;
    // RE aid: mem writef <addr> <float> [count] - write a float (to count consecutive slots), SEH-guarded.
    if (a.size() >= 4 && a[1] == "writef" && ParseAddr(a[2], addr)) {
        float v = (float)atof(a[3].c_str());
        int cnt = a.size() > 4 ? atoi(a[4].c_str()) : 1;
        if (cnt < 1 || cnt > 64) return Err("usage", "count must be 1..64");
        DWORD code = 0;
        std::function<void()> f = [&] { for (int i = 0; i < cnt; i++) ((volatile float*)addr)[i] = v; };
        return GuardedCall(f, &code) ? Ok(Fmt("wrote %g x%d", v, cnt)) : Err("fault", Fmt("exception 0x%08lX", code));
    }
    if (a.size() < 3 || (a[1] != "read" && a[1] != "ptrs") || !ParseAddr(a[2], addr))
        return Err("usage", "mem read <hexaddr|exe+rva> [bytes<=4096] | mem ptrs <hexaddr|exe+rva> [count<=256]");
    size_t n = a.size() > 3 ? strtoul(a[3].c_str(), nullptr, 0) : (a[1] == "read" ? 64 : 8);
    std::string out;
    if (a[1] == "read") {
        if (n == 0 || n > 4096) return Err("usage", "byte count must be 1..4096");
        std::vector<unsigned char> buf(n);
        if (!SafeRead(addr, buf.data(), n)) return Err("unreadable", Fmt("cannot read %zu bytes at 0x%llX", n, (unsigned long long)addr));
        for (size_t i = 0; i < n; i += 16) {
            out += Fmt("%016llX ", (unsigned long long)(addr + i));
            for (size_t j = i; j < i + 16 && j < n; j++) out += Fmt(" %02X", buf[j]);
            out += '\n';
        }
    } else {
        if (n == 0 || n > 256) return Err("usage", "count must be 1..256");
        auto nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
        uintptr_t imgEnd = g_base + nt->OptionalHeader.SizeOfImage;
        for (size_t i = 0; i < n; i++) {
            uintptr_t v = 0;
            if (!SafeRead(addr + i * 8, &v, 8)) return Err("unreadable", Fmt("cannot read at 0x%llX", (unsigned long long)(addr + i * 8)));
            out += Fmt("+0x%03zX  %016llX", i * 8, (unsigned long long)v);
            if (v >= g_base && v < imgEnd) out += Fmt("  exe+%llX", (unsigned long long)(v - g_base));
            std::string sp = StrPreview(v);
            if (sp.size() >= 2) out += "  \"" + sp + "\"";
            else { uintptr_t vt = 0; if (v > 0x10000 && SafeRead(v, &vt, 8) && vt >= g_base && vt < imgEnd) out += Fmt("  -> vtbl exe+%llX", (unsigned long long)(vt - g_base)); }
            out += '\n';
        }
    }
    if (!out.empty()) out.pop_back();
    return Ok(out);
}

static std::string CmdCommands(const std::vector<std::string>& a) {
    void* con = nullptr;
    std::string e = NeedConsole(con);
    if (!e.empty()) return e;
    if (a.size() < 2 || (a[1] != "list" && a[1] != "node")) return Err("usage", "cmd list [prefix] | cmd node <name>");
    std::string prefix = a.size() >= 3 ? a[2] : "", out;
    if (a[1] == "node") {
        e = RunOnMain([&] {
            void* head = *(void**)((char*)con + eng::kCon_CommandMapHead);
            WalkTree(head, eng::kCmdNode_IsNil, 100000, [&](void* n) {
                const char* key = *(const char**)((char*)n + eng::kCmdNode_Key);
                if (key && _stricmp(key, prefix.c_str()) == 0) out = Fmt("%llX", (unsigned long long)(uintptr_t)n);
            });
        });
        if (!e.empty()) return e;
        return out.empty() ? Err("not_found", "no such command: " + prefix) : Ok(out);
    }
    e = RunOnMain([&] {
        void* head = *(void**)((char*)con + eng::kCon_CommandMapHead);
        WalkTree(head, eng::kCmdNode_IsNil, 100000, [&](void* n) {
            const char* key = *(const char**)((char*)n + eng::kCmdNode_Key);
            if (!key || _strnicmp(key, prefix.c_str(), prefix.size()) != 0) return;
            const char* help = *(const char**)((char*)n + eng::kCmdNode_Help);
            std::string h = help ? help : "";
            for (char& c : h) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            uintptr_t fn = *(uintptr_t*)((char*)n + eng::kCmdNode_Func);
            std::string where = fn ? Fmt("exe+%llX", (unsigned long long)(fn - g_base)) : "script";
            if (!fn) {
                const char* sc = *(const char**)((char*)n + eng::kCmdNode_Script);
                if (sc && *sc) h += std::string(h.empty() ? "" : " ") + "[lua: " + sc + "]";
            }
            out += Fmt("%s\t0x%08X\t%s\t%s\n", key, *(int*)((char*)n + eng::kCmdNode_Flags), where.c_str(), h.c_str());
        });
        if (!out.empty()) out.pop_back();
    });
    return e.empty() ? Ok(out) : e;
}

std::vector<std::string> ConsoleNames(const std::string& prefix) {
    std::vector<std::string> names;
    void* con = g_buildOk ? Console() : nullptr;
    if (!con) return names;
    int n = eng::VCall<int>(con, eng::kCon_GetNumVars);
    if (n > 0 && n < 200000) {
        std::vector<const char*> vars(n + 1);
        size_t got = eng::VCall<size_t>(con, eng::kCon_GetSortedVars, vars.data(), (size_t)n, prefix.c_str());
        for (size_t i = 0; i < got && i < (size_t)n; i++) if (vars[i]) names.push_back(vars[i]);
    }
    void* head = *(void**)((char*)con + eng::kCon_CommandMapHead);
    WalkTree(head, eng::kCmdNode_IsNil, 100000, [&](void* node) {
        const char* key = *(const char**)((char*)node + eng::kCmdNode_Key);
        if (key && _strnicmp(key, prefix.c_str(), prefix.size()) == 0) names.push_back(key);
    });
    std::sort(names.begin(), names.end(), [](const std::string& x, const std::string& y) { return _stricmp(x.c_str(), y.c_str()) < 0; });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

static std::string CmdExec(const std::string& line) {
    void* con = nullptr;
    std::string e = NeedConsole(con);
    if (!e.empty()) return e;
    std::string cmd = Rest(line, 1), out;
    if (cmd.empty()) return Err("usage", "exec <console command line>");
    e = RunOnMain([&] { out = ExecOnMainThread(cmd); });
    return e.empty() ? Ok(out) : e;
}

// devmode [on|off]: reads or writes CSystem::m_bInDevMode. With it on, the console executes
// VF_CHEAT commands (goto, FreeCam, i_giveallitems, ...) exactly as a development build would.
static std::string CmdDevMode(const std::vector<std::string>& a) {
    if (!g_buildOk) return Err("unsupported_build", "executable does not match the build this bridge was verified against");
    void* sys = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pSystem);
    if (!sys || *(uintptr_t*)sys != g_base + eng::kRva_CSystem_vtbl) return Err("no_system", "gEnv->pSystem has an unexpected vtable");
    unsigned char* flag = (unsigned char*)sys + eng::kSys_bInDevMode;
    unsigned char veto = *((unsigned char*)sys + eng::kSys_DevModeVeto);
    if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
        unsigned char v = a[1] == "on";
        std::string e = RunOnMain([&] { *flag = v; });
        if (!e.empty()) return e;
    } else if (a.size() != 1) {
        return Err("usage", "devmode [on|off]");
    }
    return Ok(Fmt("devmode_flag=%d\nveto=%d\neffective=%d", (int)*flag, (int)veto, (int)(*flag && !veto)));
}

// view: current camera world transform as reported by IRenderer::GetCamera().
static std::string CmdView() {
    if (!g_buildOk) return Err("unsupported_build", "executable does not match the build this bridge was verified against");
    void* rend = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pRenderer);
    if (!rend || *(uintptr_t*)rend != g_base + eng::kRva_Renderer_vtbl) return Err("no_renderer", "gEnv->pRenderer has an unexpected vtable");
    float m[12] = {0};
    bool got = false;
    std::string e = RunOnMain([&] {
        const float* cam = eng::VCall<const float*>(rend, eng::kRend_GetCamera);
        if (cam) { memcpy(m, cam, sizeof m); got = true; }
    });
    if (!e.empty()) return e;
    if (!got) return Err("engine_state", "GetCamera returned null");
    // CryEngine convention: column 1 is the forward (Y) axis, Z is up.
    float fx = m[1], fy = m[5], fz = m[9];
    float yaw = atan2f(-fx, fy) * 57.29578f, pitch = asinf(fz < -1 ? -1 : fz > 1 ? 1 : fz) * 57.29578f;
    return Ok(Fmt("pos=%.3f %.3f %.3f\nforward=%.4f %.4f %.4f\nyaw_deg=%.2f\npitch_deg=%.2f", m[3], m[7], m[11], fx, fy, fz, yaw, pitch));
}

static std::string CmdWindow(const std::vector<std::string>& a) {
    int w = 0, h = 0;
    if (a.size() == 3 && a[1] == "lock" && sscanf(a[2].c_str(), "%dx%d", &w, &h) == 2 && w >= 64 && h >= 64) {
        // The lock is also stored as a window property so it survives a bridge detach / re-inject.
        std::string e = RunOnMain([&] { g_lockW = w; g_lockH = h; SetPropW(g_hwnd, L"HFBridgeLock", (HANDLE)(uintptr_t)((w << 16) | h)); ApplyWindowLock(g_hwnd); });
        if (!e.empty()) return e;
    } else if (a.size() == 2 && a[1] == "unlock") {
        g_lockW = g_lockH = 0;
        RemovePropW(g_hwnd, L"HFBridgeLock");
    } else if (a.size() != 1) {
        return Err("usage", "winlock | winlock lock <W>x<H> | winlock unlock");
    }
    RECT c{};
    GetClientRect(g_hwnd, &c);
    return Ok(Fmt("client=%ldx%ld", c.right, c.bottom) + (g_lockW ? Fmt("%clock=%dx%d", 10, g_lockW, g_lockH) : Fmt("%clock=off", 10)));
}

static void RegisterCoreCommands() {
    typedef const std::vector<std::string>& A;
    typedef const std::string& L;
    RegisterCommand("ping", "ping                      liveness check", [](A, L) { return Ok("pong"); });
    RegisterCommand("help", "help                      this list", [](A, L) { return Ok(HelpText()); });
    RegisterCommand("status", "status                    bridge/build/window/console facts", [](A, L) { return CmdStatus(); });
    RegisterCommand("cvar",
        "cvar get <name>           read one console variable (type, value, flags, help)\n"
        "cvar set <name> <value>   ICVar::Set(string); reports before/after\n"
        "cvar list|dump [prefix]   registered cvar names / name<TAB>type<TAB>flags<TAB>value", CmdCVar);
    RegisterCommand("cmd",
        "cmd list [prefix]         console commands: name<TAB>flags<TAB>handler<TAB>help\n"
        "cmd node <name>           address of a command's map node (for reverse engineering)", [](A a, L) { return CmdCommands(a); });
    RegisterCommand("exec", "exec <line>               IConsole::ExecuteString on the main thread, returns console output", [](A, L l) { return CmdExec(l); });
    RegisterCommand("view", "view                      camera world position / forward vector / yaw / pitch", [](A, L) { return CmdView(); });
    RegisterCommand("devmode", "devmode [on|off]          query/toggle CSystem dev mode (lets VF_CHEAT commands execute)", [](A a, L) { return CmdDevMode(a); });
    RegisterCommand("mem",
        "mem read <addr> [n]       hex dump; addr is hex or exe+RVA (read-only, fault-free)\n"
        "mem ptrs <addr> [n]       qword dump annotated with exe offsets, vtables and strings", [](A a, L) { return CmdMem(a); });
    RegisterCommand("call",
        "call v|vf <obj> <slot> [args]   call a virtual on the main thread (vf = float result); RE aid, SEH-guarded\n"
        "call fn <addr|exe+rva> [args]   direct call; args: hex, exe+rva, s:text", [](A a, L) { return CmdCall(a); });
    RegisterCommand("winlock",
        "winlock lock <W>x<H>      keep the game window's client area at this size (top-right), whatever the render size\n"
        "winlock unlock | winlock  release / show the lock", [](A a, L) { return CmdWindow(a); });
    RegisterCommand("detach", "detach                    remove all hooks and unload the bridge", [](A, L) { g_detachRequested = true; return Ok("detaching"); });
}

// ---- setup / teardown -----------------------------------------------------------------------
static bool CheckBuild() {
    auto dos = (IMAGE_DOS_HEADER*)g_base;
    auto nt = (IMAGE_NT_HEADERS64*)(g_base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp == eng::kPeTimestamp && nt->OptionalHeader.SizeOfImage == eng::kSizeOfImage;
}

static BOOL CALLBACK FindWnd(HWND h, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    char cls[64] = "";
    GetClassNameA(h, cls, sizeof cls);
    if (strcmp(cls, "ConsoleWindowClass") == 0 || strcmp(cls, "IME") == 0) return TRUE;
    *(HWND*)out = h;
    return FALSE;
}

static bool HookWindow() {
    HWND h = nullptr;
    EnumWindows(FindWnd, (LPARAM)&h);
    if (!h) return false;
    g_unicodeWnd = IsWindowUnicode(h) != 0;
    g_hwnd = h;
    g_origProc = (WNDPROC)(g_unicodeWnd ? SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)BridgeWndProc)
                                        : SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)BridgeWndProc));
    if (uintptr_t lock = (uintptr_t)GetPropW(h, L"HFBridgeLock")) { g_lockW = (int)(lock >> 16); g_lockH = (int)(lock & 0xFFFF); }
    Log("hooked window %p unicode=%d orig=%p", h, (int)g_unicodeWnd, g_origProc);
    return g_origProc != nullptr;
}

static void UnhookWindow() {
    if (!g_hwnd || !g_origProc || !IsWindow(g_hwnd)) return;
    // Swap back from the window's own thread so no BridgeWndProc frame is mid-flight afterwards.
    RunOnMain([] {
        LONG_PTR cur = g_unicodeWnd ? GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC) : GetWindowLongPtrA(g_hwnd, GWLP_WNDPROC);
        if ((WNDPROC)cur == BridgeWndProc) {
            if (g_unicodeWnd) SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_origProc);
            else SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_origProc);
        }
    }, 5000);
    Sleep(200);
}

static std::wstring PipeName() { return HF_PIPE_PREFIX + std::to_wstring(GetCurrentProcessId()); }

static DWORD WINAPI ClientThread(LPVOID param) {
    HANDLE pipe = (HANDLE)param;
    { std::lock_guard<std::mutex> lock(g_pipeMutex); g_pipes.push_back(pipe); }
    std::string req;
    while (!g_detachRequested && hf::ReadFrame(pipe, req)) {
        std::string resp;
        DWORD code = 0;
        std::function<void()> f = [&] { resp = Dispatch(req); };
        if (!GuardedCall(f, &code)) resp = Err("bridge_fault", Fmt("exception 0x%08lX in bridge handler", code));
        if (!hf::WriteFrame(pipe, resp)) break;
    }
    FlushFileBuffers(pipe);
    {
        std::lock_guard<std::mutex> lock(g_pipeMutex);
        for (size_t i = 0; i < g_pipes.size(); i++) if (g_pipes[i] == pipe) { g_pipes.erase(g_pipes.begin() + i); break; }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    g_clients--;
    if (g_detachRequested) {  // wake the accept loop so it can tear down
        HANDLE h = CreateFileW(PipeName().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    return 0;
}

static DWORD WINAPI ServerThread(LPVOID) {
    g_base = (uintptr_t)GetModuleHandleW(nullptr);
    g_buildOk = CheckBuild();
    g_msg = RegisterWindowMessageW(L"HFBridgeCall");
    Log("bridge %s loaded, base=%p buildOk=%d", HF_BRIDGE_VERSION, (void*)g_base, (int)g_buildOk);
    if (g_buildOk) ModsRegisterEarly();
    for (int i = 0; i < 600 && !HookWindow(); i++) Sleep(100);

    // Loaded by the dinput8 proxy we start during engine boot: wait until the input system exists
    // (it is created after the console, file system and renderer) so every module can register.
    for (int i = 0; i < 1200 && !*(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pInput); i++) Sleep(100);
    Sleep(1500);
    RegisterCoreCommands();
    RegisterEntityCommands();
    RegisterPakCommands();
    RegisterLuaCommands();
    RegisterOverlayCommands();
    RegisterPatchCommands();
    RegisterDisplayCommands();
    console::Register();
    RegisterModCommands();
    RegisterProfCommands();
    RegisterInputCommands();
    RegisterWeaponCommands();
    RegisterPluginCommands();

    // One thread per client so a request stuck in a long engine call cannot block other clients.
    while (!g_detachRequested) {
        HANDLE pipe = CreateNamedPipeW(PipeName().c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { Log("CreateNamedPipe failed %lu", GetLastError()); break; }
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            if (g_detachRequested) { CloseHandle(pipe); break; }
            g_clients++;
            HANDLE t = CreateThread(nullptr, 0, ClientThread, pipe, 0, nullptr);
            if (t) CloseHandle(t); else { g_clients--; CloseHandle(pipe); }
        } else {
            CloseHandle(pipe);
        }
    }
    {   // kick idle clients (e.g. an open REPL) so no thread is left inside this module
        std::lock_guard<std::mutex> lock(g_pipeMutex);
        for (HANDLE h : g_pipes) DisconnectNamedPipe(h);
    }
    for (int i = 0; i < 200 && g_clients > 0; i++) Sleep(50);
    PluginsShutdown();
    ServicesShutdown();
    ProfShutdown();
    InputShutdown();
    WeaponShutdown();
    PatchShutdown();
    LuaShutdown();
    OverlayShutdown();
    UnhookWindow();
    Log("bridge unloading");
    FreeLibraryAndExitThread(g_self, 0);
}

}  // namespace hfb

namespace hfb {
void ReleaseWindowLock() {
    g_lockW = g_lockH = 0;
    if (g_hwnd) RemovePropW(g_hwnd, L"HFBridgeLock");
}
}  // namespace hfb

static HANDLE g_onceMutex = nullptr;

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        // One bridge per process. A second copy (e.g. hfctl injecting into a game whose dinput8 loader
        // already loaded the installed one) would hook Present and the window a second time; on
        // 2026-10-11 that ended in a stack overflow inside the graphics driver. Refuse to load instead:
        // the injector then simply talks to the copy that is already there (same pipe name).
        char once[64];
        wsprintfA(once, "hfbridge-once-%lu", GetCurrentProcessId());
        HANDLE m = CreateMutexA(nullptr, FALSE, once);
        if (m && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(m); return FALSE; }
        g_onceMutex = m;  // released on unload so `hfctl detach` + re-inject keeps working
        hfb::g_self = mod;
        DisableThreadLibraryCalls(mod);
        HANDLE t = CreateThread(nullptr, 0, hfb::ServerThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    if (reason == DLL_PROCESS_DETACH && g_onceMutex) { CloseHandle(g_onceMutex); g_onceMutex = nullptr; }
    return TRUE;
}
