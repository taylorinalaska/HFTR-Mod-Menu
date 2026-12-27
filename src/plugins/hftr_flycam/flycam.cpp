// HFTR Mod Menu module: fly mode (F4) and hide-all-UI screenshot mode (F3).
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

static std::atomic<bool> g_fly(false);
static std::atomic<bool> g_cam(false);  // free camera (F5)

// ---- fly mode (noclip) ---------------------------------------------------------------------
// The player entity is moved along the camera direction from a ~60 Hz tick on the main thread:
// W/S along the view, A/D sideways, Space up, Ctrl down, Shift fast. Setting the position directly
// ignores collision. The engine's own p_fly_mode is switched on with it so gravity does not pull the
// player down between ticks. Key state comes from the engine input listener (input.cpp).
static std::atomic<bool> g_flyTickPending(false), g_flyThread(false);
static std::atomic<unsigned> g_flyKeys(0);
enum { kFwd = 1, kBack = 2, kLeft = 4, kRight = 8, kUp = 16, kDown = 32, kFast = 64 };
static DWORD g_flyLast = 0;

static const char kFlyLua[] =
    "function __hf_fly(f, r, u, step) "
    "local a = g_localActor if not a then return end "
    "local p = __hf_flypos or a:GetWorldPos() "
    "local d = System.GetViewCameraDir() "
    "local n = math.sqrt(d.x*d.x + d.y*d.y) if n < 0.001 then n = 1 end "
    "local rx, ry = d.y/n, -d.x/n "
    "p = {x = p.x + (d.x*f + rx*r)*step, y = p.y + (d.y*f + ry*r)*step, z = p.z + (d.z*f + u)*step} "
    "__hf_flypos = p a:SetWorldPos(p) a:SetVelocity({x=0,y=0,z=0}) end "
    "return 1";

static void FlyTick() {
    g_flyTickPending = false;
    if (!g_fly) return;
    DWORD now = GetTickCount();
    float dt = (now - g_flyLast) / 1000.0f;
    g_flyLast = now;
    if (dt > 0.1f) dt = 0.1f;
    unsigned k = menu::Visible() ? 0 : g_flyKeys.load();
    int f = !!(k & kFwd) - !!(k & kBack), r = !!(k & kRight) - !!(k & kLeft), u = !!(k & kUp) - !!(k & kDown);
    std::string out;
    LuaRunOnMainThread(Fmt("__hf_fly(%d,%d,%d,%g) return 1", f, r, u, ((k & kFast) ? 40.0f : 10.0f) * dt), out);
}

static DWORD WINAPI FlyThread(void*) {
    while (g_flyThread) {
        Sleep(16);
        bool expect = false;
        if (g_fly && g_flyTickPending.compare_exchange_strong(expect, true)) PostToMain(FlyTick);
    }
    return 0;
}

// Main thread. Distance to the first solid surface straight below the player, or -1.
static float GroundBelow() {
    std::string out;
    LuaRunOnMainThread("local a=g_localActor if not a then return -1 end local p=a:GetWorldPos() p.z=p.z+0.5 "
                       "local h=Physics.RayWorldIntersection(p,{x=0,y=0,z=-500},1,ent_all,a.id) "
                       "return (h and h[1] and h[1].dist) or -1", out);
    return (float)atof(out.c_str());
}

// Main thread. Returns "" or why fly mode was left on.
static std::string SetFly(bool on) {
    if (on == g_fly) return "";
    if (on && g_cam) return "turn the free camera off first";
    std::string out;
    if (!on) {
        // Seen 2026-10-11: switching off inside a floor dropped the player 115 m through the world.
        float d = GroundBelow();
        if (d < 0 || d > 40) return "still flying: nothing solid within 40 m below you - fly down to the ground first";
    }
    if (on) {
        BlockPlayerDamage(kDamageBlock_Fly, true);
        LuaRunOnMainThread(kFlyLua, out);
        LuaRunOnMainThread("__hf_flypos = nil return 1", out);
        g_flyLast = GetTickCount();
        bool expect = false;
        if (g_flyThread.compare_exchange_strong(expect, true))
            if (!StartModuleThread(FlyThread, nullptr)) g_flyThread = false;
    } else {
        BlockPlayerDamage(kDamageBlock_Fly, false);
        BlockPlayerDamageFor(15000);  // landing after noclip must not hurt
    }
    ExecCheatOnMainThread(on ? "p_fly_mode 1" : "p_fly_mode 0");
    g_fly = on;
    return "";
}

// ---- free camera (F5) ---------------------------------------------------------------------------
// A camera that leaves the player behind: an invisible entity is spawned at the current view, the
// renderer's view is linked to it (LinkViewToEntity) and the player switches to third person, which is
// the only mode in which the game draws the player's body. WASD / Space / Ctrl / Shift move it, the
// mouse turns it; the player stands still meanwhile (movement keys and mouse are swallowed).
static std::atomic<bool> g_camTickPending(false), g_camThread(false);
static std::atomic<float> g_camDYaw(0), g_camDPitch(0);
static DWORD g_camLast = 0;

static const char kCamLua[] =
    "function __hf_cam(f, r, u, step, dyaw, dpitch) "
    "local e = System.GetEntityByName('hf_freecam') if not e then return end "
    "__hf_camyaw = (__hf_camyaw or 0) - dyaw "
    "__hf_campitch = math.max(-1.5, math.min(1.5, (__hf_campitch or 0) - dpitch)) "
    "local y, pt = __hf_camyaw, __hf_campitch "
    "local fx, fy, fz = -math.sin(y)*math.cos(pt), math.cos(y)*math.cos(pt), math.sin(pt) "
    "local rx, ry = math.cos(y), math.sin(y) "
    "local p = e:GetWorldPos() "
    "e:SetWorldPos({x = p.x + (fx*f + rx*r)*step, y = p.y + (fy*f + ry*r)*step, z = p.z + (fz*f + u)*step}) "
    "e:SetWorldAngles({x = pt, y = 0, z = y}) end "
    "return 1";

static void CamTick() {
    g_camTickPending = false;
    if (!g_cam) return;
    DWORD now = GetTickCount();
    float dt = (now - g_camLast) / 1000.0f;
    g_camLast = now;
    if (dt > 0.1f) dt = 0.1f;
    unsigned k = menu::Visible() ? 0 : g_flyKeys.load();
    int f = !!(k & kFwd) - !!(k & kBack), r = !!(k & kRight) - !!(k & kLeft), u = !!(k & kUp) - !!(k & kDown);
    float dyaw = g_camDYaw.exchange(0), dpitch = g_camDPitch.exchange(0);
    std::string out;
    LuaRunOnMainThread(Fmt("__hf_cam(%d,%d,%d,%g,%g,%g) return 1", f, r, u, ((k & kFast) ? 20.0f : 5.0f) * dt, dyaw, dpitch), out);
}

static DWORD WINAPI CamThread(void*) {
    while (g_camThread) {
        Sleep(16);
        bool expect = false;
        if (g_cam && g_camTickPending.compare_exchange_strong(expect, true)) PostToMain(CamTick);
    }
    return 0;
}

// Main thread. Returns "" or why not.
static std::string SetFreeCam(bool on) {
    if (on == g_cam) return "";
    std::string out;
    if (on) {
        if (g_fly) return "turn fly mode off first";
        LuaRunOnMainThread(kCamLua, out);
        LuaRunOnMainThread(
            "if not g_localActor then return 'not in a level' end "
            "local old = System.GetEntityByName('hf_freecam') if old then System.RemoveEntity(old.id) end "
            "local p = System.GetViewCameraPos() local d = System.GetViewCameraDir() "
            "__hf_camyaw = math.atan2(-d.x, d.y) __hf_campitch = math.asin(math.max(-1, math.min(1, d.z))) "
            "local e = System.SpawnEntity{class='BasicEntity', position={x=p.x, y=p.y, z=p.z}, name='hf_freecam'} "
            "if not e then return 'could not create the camera' end "
            "e:SetWorldAngles({x=__hf_campitch, y=0, z=__hf_camyaw}) return 'ok'", out);
        if (out != "ok") return out.empty() ? "script error" : out;
        void* e = EntityByName("hf_freecam");
        if (!e || !LinkViewToEntity(e)) return "could not take over the camera";
        SetPlayerThirdPerson(true);
        g_camLast = GetTickCount();
        g_cam = true;
        bool expect = false;
        if (g_camThread.compare_exchange_strong(expect, true) && !StartModuleThread(CamThread, nullptr)) g_camThread = false;
    } else {
        g_cam = false;
        LinkViewToEntity(nullptr);
        SetPlayerThirdPerson(false);
        LuaRunOnMainThread("local e = System.GetEntityByName('hf_freecam') if e then System.RemoveEntity(e.id) end return 1", out);
    }
    return "";
}

static bool CamAxis(const char* name, float v) {
    if (!g_cam || menu::Visible()) return false;
    const float sens = 0.0035f;
    if (!strcmp(name, "maxis_x")) { g_camDYaw = g_camDYaw + v * sens; return true; }
    if (!strcmp(name, "maxis_y")) { g_camDPitch = g_camDPitch + v * sens; return true; }
    return false;
}

// ---- screenshot mode: no game HUD, no mod menu, no toasts --------------------------------

// Main thread.
static void SetCleanScreen(bool on) {
    SetCleanScreenFlag(on);
    ExecCheatOnMainThread(on ? "hud_hide 1" : "hud_hide 0");
    if (on) menu::SetVisible(false);
}

// Key handler (AddKeyHandler): every keyboard event; returns true to swallow the key.
static bool FlyKey(const char* name, bool pressed, bool released) {
    static const struct { const char* n; unsigned bit; } map[] = {
        {"w", kFwd}, {"s", kBack}, {"a", kLeft}, {"d", kRight}, {"space", kUp}, {"lctrl", kDown}, {"lshift", kFast}};
    for (auto& m : map)
        if (!strcmp(name, m.n)) {
            if (pressed) g_flyKeys |= m.bit; else if (released) g_flyKeys &= ~m.bit;
            return g_cam && !released;  // free camera: the player must not walk off
        }
    if (pressed && !strcmp(name, "f3")) { PostToMain([] { SetCleanScreen(!CleanScreen()); }); return true; }
    if (pressed && !strcmp(name, "f5")) {
        PostToMain([] {
            std::string e = SetFreeCam(!g_cam);
            menu::Toast(!e.empty() ? e : g_cam ? "free camera on (WASD, Space/Ctrl, Shift, mouse)" : "free camera off");
        });
        return true;
    }
    if (pressed && !strcmp(name, "f4")) {
        PostToMain([] {
            std::string e = SetFly(!g_fly);
            menu::Toast(!e.empty() ? e : g_fly ? "fly mode on (WASD, Space/Ctrl, Shift)" : "fly mode off");
        });
        return true;
    }
    return false;
}

static void ModuleInit() {
    AddKeyHandler(FlyKey);
    AddAxisHandler(CamAxis);
    RegisterCommand("freecam", "freecam [on|off]          free camera that leaves the player behind (F5)",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
                bool on = a[1] == "on";
                std::string why;
                std::string e = RunOnMain([&] { why = SetFreeCam(on); });
                if (!e.empty()) return e;
                if (!why.empty()) return Err("refused", why);
            } else if (a.size() != 1) return Err("usage", "freecam [on|off]");
            return Ok(Fmt("freecam=%d", (int)g_cam.load()));
        });
    menu::AddCustom("Main", "Free camera (F5)", [] { return std::string(g_cam ? "on" : "off"); },
                    [](int) { std::string e = SetFreeCam(!g_cam); if (!e.empty()) menu::Toast(e); });
    RegisterCommand("fly", "fly [on|off]              noclip flying for the player (F4): WASD, Space/Ctrl, Shift = fast",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
                bool on = a[1] == "on";
                std::string why;
                std::string e = RunOnMain([&] { why = SetFly(on); });
                if (!e.empty()) return e;
                if (!why.empty()) return Err("refused", why);
            } else if (a.size() != 1) return Err("usage", "fly [on|off]");
            return Ok(Fmt("fly=%d", (int)g_fly.load()));
        });
    RegisterCommand("cleanscreen", "cleanscreen [on|off]      hide the game HUD, the mod menu and its messages for screenshots (F3)",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
                bool on = a[1] == "on";
                std::string e = RunOnMain([on] { SetCleanScreen(on); });
                if (!e.empty()) return e;
            } else if (a.size() != 1) return Err("usage", "cleanscreen [on|off]");
            return Ok(Fmt("cleanscreen=%d", (int)CleanScreen()));
        });
    menu::AddCustom("Main", "Fly mode (F4)", [] { return std::string(g_fly ? "on" : "off"); }, [](int) { std::string e = SetFly(!g_fly); if (!e.empty()) menu::Toast(e); });
    menu::AddCustom("Main", "Hide all UI for screenshots (F3)", [] { return std::string(CleanScreen() ? "on" : "off"); },
                    [](int) { SetCleanScreen(!CleanScreen()); });
}

static void ModuleShutdown() {
    g_camThread = false;
    if (g_cam) RunOnMain([] { SetFreeCam(false); });
    g_flyThread = false;
    if (g_fly) RunOnMain([] { g_fly = false; BlockPlayerDamage(kDamageBlock_Fly, false); ExecCheatOnMainThread("p_fly_mode 0"); });
    if (CleanScreen()) RunOnMain([] { SetCleanScreen(false); });
}

}  // namespace hfb

extern "C" __declspec(dllexport) int HfPluginInit(const void*) { hfb::ModuleInit(); return 0; }
extern "C" __declspec(dllexport) void HfPluginShutdown() { hfb::ModuleShutdown(); }
