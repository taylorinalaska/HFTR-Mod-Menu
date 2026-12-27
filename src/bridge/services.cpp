// Shared services the feature modules build on: player damage blocking, cheat-enabled console
// execution, keyboard handlers and the screenshot-mode flag.
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "bridge.h"
#include "engine.h"

namespace hfb {

// ---- player damage blocking -----------------------------------------------------------------
// The g_godMode cvar exists but no code reads it (its only references are the initialiser at
// exe+6F3AE1). We hook IActor::SetHealth (CPlayer vtable exe+20937D0, slot 29, exe+70E560) and refuse
// any decrease for the local player while a block is active.
static std::atomic<unsigned> g_blockBits(0), g_blocked(0);
static std::atomic<DWORD> g_blockUntil(0);
typedef void (*SetHealthFn)(void*, float);
static SetHealthFn g_origSetHealth = nullptr;
static const uintptr_t kRva_SetHealthSlot = eng::kRva_CPlayer_vtbl + eng::kActor_SetHealth * 8;

static float CurrentHealth(void* actor) {
    uint32_t masked = *(uint32_t*)((char*)actor + eng::kActor_HealthMasked), key = *(uint32_t*)((char*)actor + eng::kActor_HealthKey);
    uint32_t bits = key ? (masked ^ key) : 0;
    float h;
    memcpy(&h, &bits, 4);
    return h;
}

static void HkSetHealth(void* self, float health) {
    if ((g_blockBits || GetTickCount() < g_blockUntil) && self == ClientActor() && health < CurrentHealth(self)) { g_blocked++; return; }
    g_origSetHealth(self, health);
}

static std::string InstallHealthHook() {
    if (PatchActive("god.sethealth")) return "";
    uintptr_t orig = g_base + 0x70E560, repl = (uintptr_t)HkSetHealth;
    g_origSetHealth = (SetHealthFn)orig;
    return PatchApply("god.sethealth", kRva_SetHealthSlot, (const unsigned char*)&orig, (const unsigned char*)&repl, 8, 0);
}

std::string BlockPlayerDamage(unsigned bit, bool on) {
    if (on) { std::string e = InstallHealthHook(); if (!e.empty()) return e; g_blockBits |= bit; }
    else g_blockBits &= ~bit;
    return "";
}
void BlockPlayerDamageFor(DWORD ms) { if (InstallHealthHook().empty()) g_blockUntil = GetTickCount() + ms; }
unsigned BlockedPlayerHits() { return g_blocked; }
void RestorePlayerHealth() {
    void* a = ClientActor();
    if (a && InstallHealthHook().empty()) g_origSetHealth(a, *(float*)((char*)a + eng::kActor_MaxHealth));
}

// ---- cheat-enabled console execution --------------------------------------------------------
std::string ExecCheatOnMainThread(const std::string& cmd) {
    void* sys = g_buildOk ? *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pSystem) : nullptr;
    if (!sys || *(uintptr_t*)sys != g_base + eng::kRva_CSystem_vtbl) return "";
    unsigned char* dev = (unsigned char*)sys + eng::kSys_bInDevMode, was = *dev;
    *dev = 1;
    std::string out = ExecOnMainThread(cmd);
    *dev = was;
    return out;
}

bool CVarSetCheatOnMainThread(const std::string& name, const std::string& value) {
    void* sys = g_buildOk ? *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pSystem) : nullptr;
    unsigned char* dev = sys && *(uintptr_t*)sys == g_base + eng::kRva_CSystem_vtbl ? (unsigned char*)sys + eng::kSys_bInDevMode : nullptr;
    unsigned char was = dev ? *dev : 0;
    if (dev) *dev = 1;
    bool ok = CVarSetOnMainThread(name, value);
    if (dev) *dev = was;
    return ok;
}

// ---- AI ignores player ------------------------------------------------------------------------
// Confirmed 2026-10-18: with ai_IgnorePlayer 1 (dev mode on) two spawned KPA soldiers still hit the
// player 35 times in 20 s, and AI.UpdateGlobalPerceptionScale(0, 0) did not help either. Moving the
// player from faction "Players" to "Civilians" (scripts/ai/factions.xml: neutral to KPA, Resistance
// and Gang) through AI.ChangeParameter(id, AIPARAM_FACTION, name) stopped already-hostile soldiers at
// once. A level or save load recreates the player in "Players", so a watcher re-applies it.
static std::atomic<bool> g_aiIgnore(false), g_aiWatcher(false), g_aiCheckPending(false);

static void ApplyAiFaction() {
    g_aiCheckPending = false;
    std::string r;
    LuaRunOnMainThread(std::string("if not g_localActor then return 0 end local want='") + (g_aiIgnore ? "Civilians" : "Players") +
                       "' if AI.GetFactionOf(g_localActor.id) ~= want then AI.ChangeParameter(g_localActor.id, AIPARAM_FACTION, want) end return 1", r);
}

static DWORD WINAPI AiWatcher(void*) {
    for (int tick = 0; g_aiWatcher; tick++) {
        Sleep(100);
        if (tick % 20) continue;
        bool expect = false;
        if (g_aiIgnore && g_aiCheckPending.compare_exchange_strong(expect, true)) PostToMain(ApplyAiFaction);
    }
    return 0;
}

void SetAiIgnoresPlayer(bool on) {
    bool was = g_aiIgnore;
    g_aiIgnore = on;
    if (on || was) ApplyAiFaction();
    bool expect = false;
    if (on && g_aiWatcher.compare_exchange_strong(expect, true))
        if (!StartModuleThread(AiWatcher, nullptr)) g_aiWatcher = false;
}
bool AiIgnoresPlayer() { return g_aiIgnore; }

// ---- worker threads ---------------------------------------------------------------------------
// Counted so that unloading a module or detaching the bridge can wait for them to finish (each one
// watches a stop flag its owner clears on shutdown). Pinning the DLL instead (tried 2026-10-18) left
// a half-unloaded bridge in the game that a re-attach could not talk to.
struct ThreadStart { LPTHREAD_START_ROUTINE fn; void* arg; HMODULE mod; };
static std::vector<HMODULE> g_workers;  // owning module of every running worker (one entry each)
static std::mutex g_workerMx;
static DWORD WINAPI ThreadTrampoline(void* p) {
    ThreadStart s = *(ThreadStart*)p;
    delete (ThreadStart*)p;
    s.fn(s.arg);
    std::lock_guard<std::mutex> lock(g_workerMx);
    for (size_t i = 0; i < g_workers.size(); i++) if (g_workers[i] == s.mod) { g_workers.erase(g_workers.begin() + i); break; }
    return 0;
}
bool StartModuleThread(LPTHREAD_START_ROUTINE fn, void* arg) {
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)fn, &mod);
    { std::lock_guard<std::mutex> lock(g_workerMx); g_workers.push_back(mod); }
    HANDLE t = CreateThread(nullptr, 0, ThreadTrampoline, new ThreadStart{fn, arg, mod}, 0, nullptr);
    if (t) { CloseHandle(t); return true; }
    std::lock_guard<std::mutex> lock(g_workerMx);
    for (size_t i = 0; i < g_workers.size(); i++) if (g_workers[i] == mod) { g_workers.erase(g_workers.begin() + i); break; }
    return false;
}
static int CountWorkers(HMODULE mod) {
    std::lock_guard<std::mutex> lock(g_workerMx);
    int n = 0;
    for (HMODULE m : g_workers) if (!mod || m == mod) n++;
    return n;
}
bool WaitWorkerThreads(HMODULE mod, DWORD ms) {
    for (DWORD waited = 0; CountWorkers(mod) > 0 && waited < ms; waited += 20) Sleep(20);
    return CountWorkers(mod) == 0;
}

// ---- walk / sprint speed ------------------------------------------------------------------------
// Stock speeds measured on flat ground: walk ~3.5 m/s, sprint ~7.4 m/s. Dividing the current speed by
// the factor in force gives the stock-equivalent speed; above 5.2 m/s the player is sprinting.
static std::atomic<float> g_walkF(1.0f), g_sprintF(1.0f);
static std::atomic<bool> g_speedWatcher(false), g_speedPending(false);
static float g_appliedF = 1.0f;

static void ApplySpeed() {  // main thread
    g_speedPending = false;
    char* a = (char*)ClientActor();
    if (!a) return;
    float* slot = (float*)(a + eng::kActor_SpeedMult);
    float cur = *slot;
    if (cur <= 0.01f || cur > 50.0f) return;  // not the layout we measured: leave it alone
    std::string v;
    LuaRunOnMainThread("return g_localActor and g_localActor:GetSpeed() or 0", v);
    float stockEq = (float)atof(v.c_str()) / cur;
    float want = stockEq > 5.2f ? g_sprintF.load() : g_walkF.load();
    if (want != cur) *slot = want;
    g_appliedF = want;
}

static DWORD WINAPI SpeedWatcher(void*) {
    while (g_speedWatcher) {
        Sleep(100);
        bool expect = false;
        if (g_speedPending.compare_exchange_strong(expect, true)) PostToMain(ApplySpeed);
    }
    return 0;
}

void SetPlayerSpeedFactors(float walk, float sprint) {
    g_walkF = walk;
    g_sprintF = sprint;
    bool stock = walk == 1.0f && sprint == 1.0f;
    if (stock) {
        g_speedWatcher = false;
        RunOnMain([] { if (char* a = (char*)ClientActor()) { float* slot = (float*)(a + eng::kActor_SpeedMult); if (*slot > 0.01f && *slot <= 50.0f) *slot = 1.0f; } });
        return;
    }
    bool expect = false;
    if (g_speedWatcher.compare_exchange_strong(expect, true) && !StartModuleThread(SpeedWatcher, nullptr)) g_speedWatcher = false;
}
float PlayerWalkFactor() { return g_walkF; }
float PlayerSprintFactor() { return g_sprintF; }

// ---- keyboard handlers ----------------------------------------------------------------------
struct KeyHandler { int owner; std::function<bool(const char*, bool, bool)> fn; };
static std::vector<KeyHandler> g_keyHandlers;
struct AxisHandler { int owner; std::function<bool(const char*, float)> fn; };
static std::vector<AxisHandler> g_axisHandlers;  // mouse axes, same lock as the key handlers
static std::mutex g_keyMx;

void AddKeyHandler(std::function<bool(const char*, bool, bool)> fn) {
    std::lock_guard<std::mutex> lock(g_keyMx);
    g_keyHandlers.push_back(KeyHandler{LoadingOwner(), std::move(fn)});
}
void RemoveKeyHandlers(int owner) {
    std::lock_guard<std::mutex> lock(g_keyMx);
    for (size_t i = g_axisHandlers.size(); i-- > 0;)
        if (g_axisHandlers[i].owner == owner) g_axisHandlers.erase(g_axisHandlers.begin() + i);
    for (size_t i = g_keyHandlers.size(); i-- > 0;)
        if (g_keyHandlers[i].owner == owner) g_keyHandlers.erase(g_keyHandlers.begin() + i);
}
bool DispatchKeyHandlers(const char* name, bool pressed, bool released) {
    std::vector<KeyHandler> copy;
    { std::lock_guard<std::mutex> lock(g_keyMx); copy = g_keyHandlers; }
    bool swallow = false;
    for (auto& h : copy) if (h.fn(name, pressed, released)) swallow = true;
    return swallow;
}

// ---- mouse axis handlers -----------------------------------------------------------------------
void AddAxisHandler(std::function<bool(const char*, float)> fn) {
    std::lock_guard<std::mutex> lock(g_keyMx);
    g_axisHandlers.push_back(AxisHandler{LoadingOwner(), std::move(fn)});
}
bool DispatchAxisHandlers(const char* name, float value) {
    std::vector<AxisHandler> copy;
    { std::lock_guard<std::mutex> lock(g_keyMx); copy = g_axisHandlers; }
    bool swallow = false;
    for (auto& h : copy) if (h.fn(name, value)) swallow = true;
    return swallow;
}

// ---- camera / view ------------------------------------------------------------------------------
static void* ActiveView() {
    void* game = g_buildOk ? *(void**)(g_base + eng::kRva_gGame) : nullptr;
    if (!game || *(uintptr_t*)game != g_base + eng::kRva_CGame_vtbl) return nullptr;
    void* fw = eng::VCall<void*>(game, eng::kGame_GetFramework);
    void* vs = fw ? eng::VCall<void*>(fw, 28) : nullptr;
    return vs ? eng::VCall<void*>(vs, 8) : nullptr;
}
bool LinkViewToEntity(void* entity) {
    void* view = ActiveView();
    if (!entity) entity = ClientActorEntity();
    if (!view || !entity) return false;
    eng::VCall<void>(view, 3, entity);
    return true;
}
void SetPlayerThirdPerson(bool on) {
    void* a = ClientActor();
    if (!a) return;
    if ((*((unsigned char*)a + 0x1BD) != 0) != on) eng::VCall<void>(a, 70);  // ToggleThirdPerson
}

// ---- screenshot mode ------------------------------------------------------------------------
static std::atomic<bool> g_cleanScreen(false);
void SetCleanScreenFlag(bool on) { g_cleanScreen = on; }
bool CleanScreen() { return g_cleanScreen; }

void ServicesShutdown() {
    g_aiWatcher = false;
    g_speedWatcher = false;
    if (!WaitWorkerThreads(nullptr, 5000)) Log("warning: worker threads still running at shutdown");
    if (g_walkF != 1.0f || g_sprintF != 1.0f) { g_walkF = 1.0f; g_sprintF = 1.0f; RunOnMain([] { if (char* p = (char*)ClientActor()) { float* f = (float*)(p + eng::kActor_SpeedMult); if (*f > 0.01f && *f <= 50.0f) *f = 1.0f; } }); }
    if (g_aiIgnore) { g_aiIgnore = false; RunOnMain([] { ApplyAiFaction(); }); }
    g_blockBits = 0;
    g_blockUntil = 0;
    g_cleanScreen = false;
    std::lock_guard<std::mutex> lock(g_keyMx);
    g_keyHandlers.clear();
    g_axisHandlers.clear();
}

}  // namespace hfb
