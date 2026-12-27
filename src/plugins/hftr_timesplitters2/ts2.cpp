// HFTR Mod Menu module: TimeSplitters 2 - start the embedded port from anywhere, including a button
// in Homefront's own main menu, with its hidden modes unlocked.
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

// ---- TimeSplitters 2 ------------------------------------------------------------------------
// The game ships a TimeSplitters 2 port ("Radical": data under ts2/, shaders radical.*, cvar
// s_RadicalVolume) played on arcade machines - entity class "Radical"
// (scripts/entities/playerinteractive/radical.lua). Using a machine plays the sit-down animation
// and the script then calls Arcade.StartRadical(machineId). Escape on the title screen, or Quit in
// its menu, returns to Homefront.
// To start it anywhere we spawn a machine in front of the player and "use" it through the entity's
// own OnUsed, which runs the start from the engine's update loop. Calling Arcade.StartRadical /
// StopRadical directly from our window-message context hangs the main thread (seen twice
// 2026-10-11), so never do that.
// The port draws at the size of the supersampled frame: with r_Supersampling 2 only its top-left quarter
// is visible (and changing the cvar while it runs shrinks it to a quarter instead), so supersampling
// is set to 1 first and the start is delayed until the renderer has reset.
static std::atomic<bool> g_ts2Pending(false);
static std::atomic<bool> g_ts2Stop(false);  // set on module shutdown: worker threads must finish
static std::string StartTimeSplitters();

static DWORD WINAPI Ts2DelayedStart(void*) {
    for (int i = 0; i < 40 && !g_ts2Stop; i++) Sleep(100);
    if (g_ts2Stop) { g_ts2Pending = false; return 0; }
    RunOnMain([] { std::string why = StartTimeSplitters(); if (!why.empty()) menu::Toast(why); });
    g_ts2Pending = false;
    return 0;
}

// Main thread. Returns "" on success (or when the start has been scheduled).
static std::string PlayTimeSplitters() {
    std::string ss, r;
    LuaRunOnMainThread("if Arcade.RadicalActive() then return 'TimeSplitters 2 is already running' end return 'ok'", r);
    if (r != "ok") return r.empty() ? "script error" : r;
    if (CVarGetOnMainThread("r_Supersampling", ss) && atoi(ss.c_str()) != 1) {
        bool expect = false;
        if (!g_ts2Pending.compare_exchange_strong(expect, true)) return "already starting";
        CVarSetOnMainThread("r_Supersampling", "1");
        menu::Toast("supersampling set to 1 for TimeSplitters 2 - starting...");
        if (!StartModuleThread(Ts2DelayedStart, nullptr)) g_ts2Pending = false;
        return "";
    }
    return StartTimeSplitters();
}

// The port's hidden unlocks. A table at exe+2507890 (0x38-byte records: up to 20 u16 pad masks, count
// at +0x28, callback at +0x30) holds eight button codes; six of them call exe+1109DB0(index), which
// toggles byte exe+2F2C360[index] and plays a sound: 0 = full story (the published "story" code),
// 1 = arcade (the published "arcade" code), 2..4 = three more ten-button codes, 5 = a four-button
// code that also toggles dword exe+2F489F4. We set bytes 0..4 before the game starts; toggling them
// from inside its menus queued "New Feature Unlocked" notices that could not be dismissed.
static const uintptr_t kRva_Ts2Unlocks = 0x2F2C360;
static bool g_ts2UnlockAll = true;

static void ApplyTs2Unlocks() {
    if (!g_buildOk || !g_ts2UnlockAll) return;
    memset((void*)(g_base + kRva_Ts2Unlocks), 1, 5);
}

// Front end (Homefront's main menu, no player): there is nobody to "use" a machine, so the machine is
// spawned at the origin and started from a script timer, which runs inside the engine update. The
// Flash UI is switched off (sys_flash 0) while the port runs, otherwise Homefront's menu is drawn
// over it; a watcher thread switches it back on when the port ends. Confirmed 2026-10-11: start,
// play, Escape on the port's main menu, and the Homefront menu is usable again.
static std::atomic<bool> g_ts2Watching(false);

static DWORD WINAPI Ts2FrontEndWatcher(void*) {
    auto active = [] {
        std::string r;
        RunOnMain([&] { LuaRunOnMainThread("return Arcade.RadicalActive() and 1 or 0", r); });
        return r == "1";
    };
    auto wait1s = [] { for (int i = 0; i < 10 && !g_ts2Stop; i++) Sleep(100); };
    bool started = false;
    for (int i = 0; i < 60 && !started && !g_ts2Stop; i++) { wait1s(); started = !g_ts2Stop && active(); }
    while (started && !g_ts2Stop && active()) wait1s();
    RunOnMain([] {
        std::string r;
        CVarSetOnMainThread("sys_flash", "1");
        LuaRunOnMainThread("local e=System.GetEntityByName('hf_spawn_ts2') if e then System.RemoveEntity(e.id) end return 1", r);
    });
    g_ts2Watching = false;
    return 0;
}

// Main thread. Returns "" on success.
static std::string StartTimeSplitters() {
    std::string r;
    ApplyTs2Unlocks();
    LuaRunOnMainThread(
        "if Arcade.RadicalActive() then return 'TimeSplitters 2 is already running' end "
        "local old=System.GetEntityByName('hf_spawn_ts2') if old then System.RemoveEntity(old.id) end "
        "local a=g_localActor "
        "local pos={x=0,y=0,z=0} "
        "if a then local p=a:GetWorldPos() local d=a:GetDirectionVector(1) pos={x=p.x+d.x*1.5,y=p.y+d.y*1.5,z=p.z} end "
        "local e=System.SpawnEntity{class='Radical',position=pos,name='hf_spawn_ts2'} "
        "if not e then return 'the game refused to create an arcade machine' end "
        "if a then e:OnUsed(a, 0) return 'ok' end "
        "Script.SetTimer(200, function() Arcade.StartRadical(e.id) e:GotoState('InUse') e:Activate(1) "
        "e:SetUpdatePolicy(ENTITY_UPDATE_ALWAYS) CryAction.ForceGameObjectUpdate(e.id, true) end) "
        "return 'frontend'", r);
    if (r == "frontend") {
        bool expect = false;
        if (g_ts2Watching.compare_exchange_strong(expect, true)) {
            CVarSetOnMainThread("sys_flash", "0");
            if (!StartModuleThread(Ts2FrontEndWatcher, nullptr)) { g_ts2Watching = false; CVarSetOnMainThread("sys_flash", "1"); }
        }
        return "";
    }
    return r == "ok" ? "" : r.empty() ? "script error" : r;
}

// Engine console command `hf_ts2`, so game data can start the port: the front-end navigation file
// (libs/ui/config/navigation_singleplayer.xml) supports <Button action="cmd" param="...">, and the
// module's data mod (Mods\\hftr_timesplitters2) adds such a button to Homefront's main menu.
// IConsole::AddCommand(name, void(*)(IConsoleCmdArgs*), flags, help) is vtable slot 32 (31 is the script-string variant), RemoveCommand 33.
static void ConCmd_hf_ts2(void*) {
    PostToMain([] { std::string why = PlayTimeSplitters(); if (!why.empty()) menu::Toast(why); });
}
static bool g_conCmdAdded = false;
static void ModuleShutdown() {
    g_ts2Stop = true;
    if (!g_conCmdAdded) return;
    RunOnMain([] { if (void* con = Console()) eng::VCall<void>(con, 33, "hf_ts2"); });
    g_conCmdAdded = false;
}

static void ModuleInit() {
    RunOnMain([] {
        if (void* con = g_buildOk ? Console() : nullptr) {
            eng::VCall<void>(con, 32, "hf_ts2", (void*)ConCmd_hf_ts2, 0, "Start TimeSplitters 2 (HF mod menu)");
            g_conCmdAdded = true;
        }
    });
    RegisterCommand("ts2", "ts2 [unlocked|locked|flags]   start TimeSplitters 2 (spawns an arcade machine and uses it), by default with everything unlocked",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 2 && (a[1] == "locked" || a[1] == "unlocked")) g_ts2UnlockAll = a[1] == "unlocked";
            if (a.size() == 2 && a[1] == "flags") {
                std::string o;
                for (int i = 0; i < 6; i++) o += Fmt("%d", (int)*(unsigned char*)(g_base + kRva_Ts2Unlocks + i));
                return Ok("unlock_flags=" + o);
            }
            std::string why;
            std::string e = RunOnMain([&] { why = PlayTimeSplitters(); });
            if (!e.empty()) return e;
            return why.empty() ? Ok("starting") : Err("ts2", why);
        });
    menu::AddCustom("Main", "TimeSplitters 2: unlock everything", [] { return std::string(g_ts2UnlockAll ? "on" : "off"); },
                    [](int) { g_ts2UnlockAll = !g_ts2UnlockAll; });
    menu::AddCustom("Main", "Play TimeSplitters 2", nullptr, [](int) {
        std::string why = PlayTimeSplitters();
        if (why.empty()) menu::SetVisible(false); else menu::Toast(why);
    });
}

}  // namespace hfb

extern "C" __declspec(dllexport) int HfPluginInit(const void*) { hfb::ModuleInit(); return 0; }
extern "C" __declspec(dllexport) void HfPluginShutdown() { hfb::ModuleShutdown(); }
