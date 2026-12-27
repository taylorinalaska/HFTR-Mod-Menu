// Sampling CPU profiler. A sampler thread suspends the busiest game threads in turn at ~1 kHz,
// records the instruction pointer plus a few return-address candidates from the top of the stack,
// and resumes them. Nothing is allocated and no lock is taken while a thread is suspended.
// `prof report <file>` writes raw samples; tools/re/prof_report.py resolves them to functions.
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include "bridge.h"

namespace hfb {

DWORD RenderThreadId();  // overlay.cpp: the thread that calls Present

struct Sample { unsigned short thread; unsigned short ncallers; uintptr_t rip; uintptr_t callers[4]; };
struct ThreadInfo { DWORD tid; HANDLE h; uintptr_t start; unsigned long long cpu0, cpu1; unsigned samples; };

static const size_t kMaxSamples = 1500000;
static Sample* g_samples = nullptr;
static std::atomic<size_t> g_nsamples(0);
static std::vector<ThreadInfo> g_threads;
static std::atomic<bool> g_running(false), g_stopReq(false);
static HANDLE g_samplerThread = nullptr;
static double g_seconds = 0, g_elapsed = 0;
static uintptr_t g_textLo = 0, g_textHi = 0;

static unsigned long long ThreadCpu(HANDLE h) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0;
    return (((unsigned long long)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((unsigned long long)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

static uintptr_t ThreadStart(HANDLE h) {
    typedef LONG(NTAPI* NtQIT)(HANDLE, int, PVOID, ULONG, PULONG);
    static NtQIT fn = (NtQIT)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    uintptr_t start = 0;
    if (fn) fn(h, 9 /*ThreadQuerySetWin32StartAddress*/, &start, sizeof start, nullptr);
    return start;
}

// Copies return-address candidates (values pointing into the game's .text) from the stack top.
static int ScanStack(uintptr_t rsp, uintptr_t* out, int max) {
    int n = 0;
    __try {
        const uintptr_t* p = (const uintptr_t*)rsp;
        for (int i = 0; i < 96 && n < max; i++)
            if (p[i] >= g_textLo && p[i] < g_textHi) out[n++] = p[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

static DWORD WINAPI Sampler(LPVOID) {
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    timeBeginPeriod(1);
    for (auto& th : g_threads) th.cpu0 = ThreadCpu(th.h);
    CONTEXT ctx;
    while (!g_stopReq) {
        for (size_t i = 0; i < g_threads.size() && !g_stopReq; i++) {
            size_t n = g_nsamples;
            if (n >= kMaxSamples) { g_stopReq = true; break; }
            ThreadInfo& th = g_threads[i];
            if (SuspendThread(th.h) == (DWORD)-1) continue;
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(th.h, &ctx)) {
                Sample& s = g_samples[n];
                s.thread = (unsigned short)i;
                s.rip = ctx.Rip;
                s.ncallers = (unsigned short)ScanStack(ctx.Rsp, s.callers, 4);
                g_nsamples = n + 1;
                th.samples++;
            }
            ResumeThread(th.h);
        }
        Sleep(1);
        QueryPerformanceCounter(&t);
        g_elapsed = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
        if (g_elapsed >= g_seconds) break;
    }
    for (auto& th : g_threads) th.cpu1 = ThreadCpu(th.h);
    timeEndPeriod(1);
    g_running = false;
    return 0;
}

static void CloseThreads() {
    for (auto& th : g_threads) CloseHandle(th.h);
    g_threads.clear();
}

static std::string Start(double seconds, int topN) {
    if (g_running) return Err("busy", "a profile is already being recorded");
    if (g_samplerThread) { WaitForSingleObject(g_samplerThread, 2000); CloseHandle(g_samplerThread); g_samplerThread = nullptr; }
    if (!g_samples) g_samples = (Sample*)VirtualAlloc(nullptr, kMaxSamples * sizeof(Sample), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_samples) return Err("memory", "cannot allocate the sample buffer");
    auto nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    g_textLo = g_base + sec->VirtualAddress;
    g_textHi = g_textLo + sec->Misc.VirtualSize;
    CloseThreads();
    g_nsamples = 0;
    // Pick the threads that actually use CPU: measure every thread for 400 ms, keep the top N.
    std::vector<ThreadInfo> all;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{sizeof te};
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!h) continue;
        all.push_back(ThreadInfo{te.th32ThreadID, h, ThreadStart(h), ThreadCpu(h), 0, 0});
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    Sleep(400);
    for (auto& th : all) th.cpu1 = ThreadCpu(th.h) - th.cpu0;
    std::sort(all.begin(), all.end(), [](const ThreadInfo& a, const ThreadInfo& b) { return a.cpu1 > b.cpu1; });
    for (size_t i = 0; i < all.size(); i++) {
        // never suspend threads that live in this module (the pipe clients would deadlock the profiler)
        bool ours = all[i].start >= (uintptr_t)g_self && all[i].start < (uintptr_t)g_self + 0x400000;
        if ((int)g_threads.size() < topN && !ours && (all[i].cpu1 > 0 || g_threads.size() < 4)) g_threads.push_back(all[i]);
        else CloseHandle(all[i].h);
    }
    for (auto& th : g_threads) th.samples = 0;
    g_seconds = seconds;
    g_elapsed = 0;
    g_stopReq = false;
    g_running = true;
    g_samplerThread = CreateThread(nullptr, 0, Sampler, nullptr, 0, nullptr);
    if (g_samplerThread) SetThreadPriority(g_samplerThread, THREAD_PRIORITY_TIME_CRITICAL);
    return Ok(Fmt("recording=%d threads for %.1f s (of %zu in the process)", (int)g_threads.size(), seconds, all.size()));
}

static std::string Report(const std::string& path) {
    if (g_running) return Err("busy", "still recording");
    size_t n = g_nsamples;
    if (!n) return Err("no_data", "no samples recorded (prof start first)");
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return Err("io", "cannot create " + path);
    fprintf(f, "#profile\tseconds=%.3f\tsamples=%zu\timage_base=%llX\n", g_elapsed, n, (unsigned long long)g_base);
    HMODULE mods[512];
    DWORD need = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) {
        for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; i++) {
            MODULEINFO mi{};
            char name[MAX_PATH] = "";
            GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi);
            GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, sizeof name);
            fprintf(f, "#module\t%llX\t%lX\t%s\n", (unsigned long long)(uintptr_t)mi.lpBaseOfDll, mi.SizeOfImage, name);
        }
    }
    DWORD mainTid = GetWindowThreadProcessId(g_hwnd, nullptr), renderTid = RenderThreadId();
    for (size_t i = 0; i < g_threads.size(); i++) {
        const ThreadInfo& th = g_threads[i];
        const char* role = th.tid == mainTid ? "main" : th.tid == renderTid ? "render" : "";
        fprintf(f, "#thread\t%zu\t%lu\t%llX\t%.3f\t%u\t%s\n", i, th.tid, (unsigned long long)th.start, (double)(th.cpu1 - th.cpu0) / 1e7, th.samples, role);
    }
    for (size_t i = 0; i < n; i++) {
        const Sample& s = g_samples[i];
        fprintf(f, "%u\t%llX", s.thread, (unsigned long long)s.rip);
        for (int c = 0; c < s.ncallers; c++) fprintf(f, "\t%llX", (unsigned long long)s.callers[c]);
        fputc('\n', f);
    }
    fclose(f);
    return Ok(Fmt("samples=%zu\nseconds=%.2f\nthreads=%zu\nwritten=%s", n, g_elapsed, g_threads.size(), path.c_str()));
}

static std::string CmdProf(const std::vector<std::string>& a, const std::string& line) {
    const char* usage = "prof start [seconds=10] [threads=14] | prof stop | prof status | prof report <file>";
    if (a.size() >= 2 && a[1] == "start") {
        double seconds = a.size() > 2 ? atof(a[2].c_str()) : 10.0;
        int topN = a.size() > 3 ? atoi(a[3].c_str()) : 14;
        if (seconds <= 0 || seconds > 600 || topN < 1 || topN > 64) return Err("usage", usage);
        return Start(seconds, topN);
    }
    if (a.size() == 2 && a[1] == "stop") { g_stopReq = true; return Ok("stopping"); }
    if (a.size() == 2 && a[1] == "status") return Ok(Fmt("recording=%d\nsamples=%zu\nelapsed=%.2f\nthreads=%zu", (int)g_running.load(), g_nsamples.load(), g_elapsed, g_threads.size()));
    if (a.size() >= 3 && a[1] == "report") return Report(Rest(line, 2));
    return Err("usage", usage);
}

void RegisterProfCommands() {
    RegisterCommand("prof",
        "prof start [s] [threads]  sample the busiest threads' instruction pointers for s seconds (default 10)\n"
        "prof status | stop        progress / end early\n"
        "prof report <file>        write raw samples; resolve with tools/re/prof_report.py", CmdProf);
}

void ProfShutdown() {
    g_stopReq = true;
    if (g_samplerThread) { WaitForSingleObject(g_samplerThread, 3000); CloseHandle(g_samplerThread); g_samplerThread = nullptr; }
    CloseThreads();
    if (g_samples) { VirtualFree(g_samples, 0, MEM_RELEASE); g_samples = nullptr; }
}

}  // namespace hfb
