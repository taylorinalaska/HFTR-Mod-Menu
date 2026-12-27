// Code-patch framework: verified, reversible modifications of the game's machine code.
//  - every patch states the bytes it expects to find; a mismatch refuses the patch
//  - other threads are suspended while bytes change and must not be executing inside the range
//  - all patches are reverted on detach (and per owner when a plugin unloads)
// Detours are reached through 14-byte absolute relay stubs allocated within rel32 range of the image.
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <functional>
#include <mutex>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

struct PatchRec { uintptr_t addr; std::vector<unsigned char> orig, repl; std::string name; int owner; };
static std::vector<PatchRec> g_patches;
static std::mutex g_patchMx;
static unsigned char* g_relayPage = nullptr;
static size_t g_relayUsed = 0;

// Suspends every other thread of the process; returns false (and resumes) if one of them is
// currently executing inside [lo, hi).
static bool SuspendOthers(std::vector<HANDLE>& held, uintptr_t lo, uintptr_t hi) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{sizeof te};
    bool clear = true;
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) == (DWORD)-1) { CloseHandle(t); continue; }
        held.push_back(t);
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(t, &ctx) && ctx.Rip >= lo && ctx.Rip < hi) clear = false;
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    return clear;
}
static void ResumeAll(std::vector<HANDLE>& held) {
    for (HANDLE t : held) { ResumeThread(t); CloseHandle(t); }
    held.clear();
}

static bool WriteCode(uintptr_t addr, const unsigned char* bytes, size_t n) {
    for (int attempt = 0; attempt < 50; attempt++) {
        std::vector<HANDLE> held;
        bool clear = SuspendOthers(held, addr, addr + n);
        bool ok = false;
        if (clear) {
            DWORD old = 0;
            if (VirtualProtect((void*)addr, n, PAGE_EXECUTE_READWRITE, &old)) {
                memcpy((void*)addr, bytes, n);
                VirtualProtect((void*)addr, n, old, &old);
                FlushInstructionCache(GetCurrentProcess(), (void*)addr, n);
                ok = true;
            }
        }
        ResumeAll(held);
        if (ok) return true;
        Sleep(2);  // a thread was inside the range (or protect failed): let it move on and retry
    }
    return false;
}

// Applies a byte patch at exe+rva. Returns "" or an error message.
std::string PatchApply(const std::string& name, uintptr_t rva, const unsigned char* expected, const unsigned char* replacement, size_t n, int owner) {
    if (!g_buildOk) return "unsupported executable build";
    uintptr_t addr = g_base + rva;
    std::lock_guard<std::mutex> lock(g_patchMx);
    for (auto& p : g_patches)
        if (addr < p.addr + p.orig.size() && p.addr < addr + n) return "overlaps existing patch '" + p.name + "'";
    if (memcmp((void*)addr, expected, n) != 0) return Fmt("bytes at exe+%llX do not match the expected original", (unsigned long long)rva);
    PatchRec rec{addr, std::vector<unsigned char>(expected, expected + n), std::vector<unsigned char>(replacement, replacement + n), name, owner};
    if (!WriteCode(addr, replacement, n)) return "could not write code (thread busy in range or page protection)";
    g_patches.push_back(rec);
    Log("patch applied: %s at exe+%llX (%zu bytes)", name.c_str(), (unsigned long long)rva, n);
    return "";
}

static void RevertWhere(const std::function<bool(const PatchRec&)>& pred) {
    std::lock_guard<std::mutex> lock(g_patchMx);
    for (size_t i = g_patches.size(); i-- > 0;) {
        if (!pred(g_patches[i])) continue;
        PatchRec& p = g_patches[i];
        if (memcmp((void*)p.addr, p.repl.data(), p.repl.size()) == 0) WriteCode(p.addr, p.orig.data(), p.orig.size());
        Log("patch reverted: %s", p.name.c_str());
        g_patches.erase(g_patches.begin() + i);
    }
}
void PatchRevert(const std::string& name) { RevertWhere([&](const PatchRec& p) { return p.name == name; }); }
void PatchRevertOwner(int owner) { RevertWhere([&](const PatchRec& p) { return p.owner == owner; }); }
bool PatchActive(const std::string& name) {
    std::lock_guard<std::mutex> lock(g_patchMx);
    for (auto& p : g_patches) if (p.name == name) return true;
    return false;
}

// Returns the address of a `jmp [rip+0]; dq target` stub located within +-2 GB of the image.
static unsigned char* Relay(void* target) {
    if (!g_relayPage) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        for (uintptr_t a = (g_base & ~(uintptr_t)0xFFFF) - 0x10000; a > g_base - 0x70000000ull && !g_relayPage; a -= 0x10000)
            g_relayPage = (unsigned char*)VirtualAlloc((void*)a, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!g_relayPage) return nullptr;
    }
    if (g_relayUsed + 16 > 0x1000) return nullptr;
    unsigned char* s = g_relayPage + g_relayUsed;
    g_relayUsed += 16;
    const unsigned char jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(s, jmp, 6);
    memcpy(s + 6, &target, 8);
    return s;
}

// Rewrites the E8 call at exe+rva (which must currently call exe+expectedTarget) to call fn.
std::string PatchRedirectCall(const std::string& name, uintptr_t rva, uintptr_t expectedTarget, void* fn, int owner) {
    unsigned char exp[5] = {0xE8}, rep[5] = {0xE8};
    int32_t oldRel = (int32_t)((int64_t)expectedTarget - (int64_t)(rva + 5));
    memcpy(exp + 1, &oldRel, 4);
    unsigned char* stub = Relay(fn);
    if (!stub) return "no relay memory near the image";
    int64_t rel = (int64_t)(uintptr_t)stub - (int64_t)(g_base + rva + 5);
    if (rel > INT32_MAX || rel < INT32_MIN) return "relay out of rel32 range";
    int32_t r32 = (int32_t)rel;
    memcpy(rep + 1, &r32, 4);
    return PatchApply(name, rva, exp, rep, 5, owner);
}

// Replaces len bytes at exe+rva (which must equal expected) with `call fn` followed by NOPs.
std::string PatchReplaceWithCall(const std::string& name, uintptr_t rva, const unsigned char* expected, size_t len, void* fn, int owner) {
    if (len < 5 || len > 64) return "range must be 5..64 bytes";
    unsigned char rep[64];
    memset(rep, 0x90, sizeof rep);
    unsigned char* stub = Relay(fn);
    if (!stub) return "no relay memory near the image";
    int64_t rel = (int64_t)(uintptr_t)stub - (int64_t)(g_base + rva + 5);
    if (rel > INT32_MAX || rel < INT32_MIN) return "relay out of rel32 range";
    int32_t r32 = (int32_t)rel;
    rep[0] = 0xE8;
    memcpy(rep + 1, &r32, 4);
    return PatchApply(name, rva, expected, rep, len, owner);
}

// ---- built-in patch: sleeping frame limiter ---------------------------------------------------------
// Both engine limiters wait for `last + trunc(1000 / (sys_MaxFPS + 0.5)) ms` by polling the timer:
//   main thread   CSystem::Update exe+D8C035: loop { Sleep(0) }               (used when r_VSync == 0)
//   render thread CRenderer::LimitFramerate exe+1267350: loop { 1000x inc }   (used when r_VSync != 0)
// Each iteration is replaced by a call that sleeps for most of the remaining time; the engine's own
// loop condition still decides when the frame may start, so pacing is unchanged.
static const uintptr_t kRva_TimerObj = 0x2479158;          // gEnv+0x98; slot 5: CTimeValue* GetAsyncTime(CTimeValue* out), 10 us units
static const uintptr_t kRva_MaxFpsValue = 0x24D52F0;       // int backing sys_MaxFPS
static const uintptr_t kRva_LimiterLastMain = 0x2E8E698;   // int64 time of the previous frame (CSystem::Update)
static const uintptr_t kRva_LimiterLastRender = 0x3106D98; // int64 time of the previous frame (LimitFramerate)
static std::atomic<unsigned> g_limiterSleeps(0);

static void LimiterWait(uintptr_t lastRva) {
    void* timer = *(void**)(g_base + kRva_TimerObj);
    int fps = *(int*)(g_base + kRva_MaxFpsValue);
    if (!timer || fps <= 0) return;
    long long tmp = 0;
    long long now = *eng::VCall<long long*>(timer, 5, &tmp);
    long long target = *(long long*)(g_base + lastRva) + (long long)(1000.0f / ((float)fps + 0.5f)) * 100;
    double remainingMs = (double)(target - now) / 100.0;
    if (remainingMs > 2.0) { Sleep((DWORD)(remainingMs - 1.0)); g_limiterSleeps++; }
    else if (remainingMs > 0.3) SwitchToThread();
    else YieldProcessor();
}
static void LimiterWaitMain() { LimiterWait(kRva_LimiterLastMain); }
static void LimiterWaitRender() { LimiterWait(kRva_LimiterLastRender); }

static bool g_timerPeriod = false;
static std::string LimiterEnable(bool on) {
    if (on == PatchActive("limiter.main")) return "";
    if (!on) {
        PatchRevert("limiter.main");
        PatchRevert("limiter.render");
        Sleep(60);  // let a wait already in progress return before anything else changes
        if (g_timerPeriod) { timeEndPeriod(1); g_timerPeriod = false; }
        return "";
    }
    if (!g_timerPeriod) { timeBeginPeriod(1); g_timerPeriod = true; }  // 1 ms Sleep granularity
    std::string e = PatchRedirectCall("limiter.main", 0xD8C037, 0x1D30, (void*)LimiterWaitMain, 0);
    if (!e.empty()) return e;
    static const unsigned char spin[] = {0x89, 0x7C, 0x24, 0x48, 0x66, 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x8B, 0x44, 0x24, 0x48, 0xFF, 0x44, 0x24, 0x48, 0x3D, 0xE8, 0x03, 0x00, 0x00, 0x7C, 0xF1};
    e = PatchReplaceWithCall("limiter.render", 0x1267350, spin, sizeof spin, (void*)LimiterWaitRender, 0);
    if (!e.empty()) { PatchRevert("limiter.main"); return e; }
    return "";
}

static std::string CmdPatch(const std::vector<std::string>& a, const std::string&) {
    if (a.size() == 2 && a[1] == "list") {
        std::lock_guard<std::mutex> lock(g_patchMx);
        std::string out = Fmt("limiter_sleeps=%u", g_limiterSleeps.load());
        for (auto& p : g_patches) out += Fmt("\n%s\texe+%llX\t%zu bytes\towner %d", p.name.c_str(), (unsigned long long)(p.addr - g_base), p.orig.size(), p.owner);
        return Ok(out);
    }
    if (a.size() == 3 && a[1] == "limiter" && (a[2] == "on" || a[2] == "off")) {
        std::string e = LimiterEnable(a[2] == "on");
        return e.empty() ? Ok(Fmt("limiter=%s", PatchActive("limiter.main") ? "sleeping" : "original")) : Err("patch", e);
    }
    return Err("usage", "patch list | patch limiter on|off");
}

void RegisterPatchCommands() {
    RegisterCommand("patch",
        "patch list                active code patches\n"
        "patch limiter on|off      replace the engine's busy-wait sys_MaxFPS limiters with sleeping waits", CmdPatch);
    menu::AddCustom("Graphics", "Sleeping FPS limiter (saves CPU)", [] { return std::string(PatchActive("limiter.main") ? "on" : "off"); },
                    [](int) { std::string e = LimiterEnable(!PatchActive("limiter.main")); if (!e.empty()) menu::Toast(e); });
}

void PatchShutdown() {
    RevertWhere([](const PatchRec&) { return true; });
    Sleep(60);
    if (g_timerPeriod) { timeEndPeriod(1); g_timerPeriod = false; }
}

}  // namespace hfb
