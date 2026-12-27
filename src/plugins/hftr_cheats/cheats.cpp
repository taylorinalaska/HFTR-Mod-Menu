// HFTR Mod Menu module: Extended Cheats (the basic console-backed switches stay in the host's Cheats page) (god mode, vetted weapon giving, money / tech points, strike points).
//  - God mode uses the host's SetHealth hook (services.cpp).
//  - `i_giveallitems` also hands out mounted turrets (HMG, KPA_HMG) and debug/AI items that lock or
//    glitch the player, so the menu offers a vetted list instead (ItemSystem.GiveItem).
//    Swap-slot ids (enum WeaponSwapSlotId): Sidearm, Main1, Main2; Main2 is a progression unlock.
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

static std::atomic<bool> g_god(false);

static std::string SetGod(bool on) {
    std::string e = BlockPlayerDamage(kDamageBlock_God, on);
    if (!e.empty()) return e;
    g_god = on;
    if (on) RunOnMain([] { RestorePlayerHealth(); });  // start from full health
    return "";
}

static std::string CmdGod(const std::vector<std::string>& a, const std::string&) {
    if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
        std::string e = SetGod(a[1] == "on");
        if (!e.empty()) return Err("patch", e);
    } else if (a.size() != 1) return Err("usage", "god [on|off]");
    return Ok(Fmt("god=%d\nblocked_hits=%u", (int)g_god.load(), BlockedPlayerHits()));
}

// Hand-held weapons from scripts/entities/items/hf2/weapons/humans with giveable=1, excluding mounted,
// debug, AI-only and tool items. Third column: what the weapon needs before it can be selected.
//  "main"/"sidearm" = its swapSlotType: the player only wields weapons that sit in a swap slot
//  (Sidearm, Main1, Main2), so the item is swapped in with the game's own `i_swapWeapon`;
//  anything else = an ammo name to fill (a thrown weapon with no ammo refuses selection).
static const char* kGuns[][3] = {
    {"Pistol (M9)", "M9", "sidearm"}, {"Assault rifle (M4)", "M4", "main"}, {"Shotgun (M500)", "M500", "main"},
    {"Sniper rifle (R700)", "R700", "main"}, {"Rocket launcher (RPG)", "RPG", "main"}, {"Resistance SMG", "ResistanceSMG", "sidearm"},
    {"KPA pistol", "KPA_Pistol", ""}, {"KPA assault rifle", "KPA_AssaultRifle", ""}, {"KPA advanced assault rifle", "KPA_AdvancedAssaultRifle", ""},
    {"KPA heavy assault rifle", "KPA_HeavyAssaultRifle", ""}, {"KPA shotgun", "KPA_Shotgun", ""}, {"KPA sniper rifle", "KPA_SniperRifle", ""},
    {"Survivor pistol", "SurvivorPistol", "sidearm"}, {"Survivor shotgun", "SurvivorShotgun", "main"},
    {"Survivor hunting rifle", "SurvivorHuntingRifle", "main"},
    {"Molotovs", "molotov", "molotovgrenade"}, {"Pipe bombs", "PipeBombs", "pipebomb"},
};
static std::atomic<int> g_mainSlot(1);  // which main slot "Give weapon" fills

static void Give(const char* cls, const char* need) {
    std::string r, c(cls);
    LuaRunOnMainThread("ItemSystem.GiveItem('" + c + "') return 1", r);
    if (!strcmp(need, "sidearm")) ExecCheatOnMainThread("i_swapWeapon " + c + " Sidearm");
    else if (!strcmp(need, "main")) {
        if (g_mainSlot == 2) ExecCheatOnMainThread("i_enableSwapSlot Main2");
        ExecCheatOnMainThread("i_swapWeapon " + c + (g_mainSlot == 2 ? " Main2" : " Main1"));
    } else if (*need) LuaRunOnMainThread(std::string("local i=g_localActor.inventory local n=i:GetAmmoCapacity('") + need +
                                         "') i:SetAmmoCount('" + need + "', n>0 and n or 4) return 1", r);
    LuaRunOnMainThread("local it=g_localActor.inventory:GetItemByClass('" + c + "') if it then g_localActor.actor:SelectItem(it, true) end return 1", r);
}

static void ModuleInit() {
    RegisterCommand("god", "god [on|off]              real god mode for the local player (blocks every health decrease)", CmdGod);
    RegisterCommand("give", "give <class> [main1|main2] give a vetted weapon, put it in its swap slot and select it",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() < 2) return Err("usage", "give <class> [main1|main2]");
            if (a.size() > 2) g_mainSlot = a[2] == "main2" ? 2 : 1;
            for (auto& g : kGuns)
                if (!_stricmp(g[1], a[1].c_str())) {
                    std::string e = RunOnMain([&] { Give(g[1], g[2]); });  // Lua must run on the main thread
                    return e.empty() ? Ok(g[1]) : e;
                }
            return Err("unknown", "not in the vetted weapon list");
        });
    menu::AddCustom("Cheats", "God mode", [] { return std::string(g_god ? "on" : "off"); }, [](int) {
        std::string e = SetGod(!g_god);
        menu::Toast(e.empty() ? (g_god ? "god mode on" : "god mode off") : e);
    });
    // Game.GiveReward(name) pays out an entry of scripts/emergent/gamerewards.xml.
    static const char* kRewards[][3] = {
        {"Give $413", "KPADollars_Sunderland", "+$413"},
        {"Give 100 tech points (+$10, rations, batteries)", "Test", "+100 KPA tech points"},
    };
    for (auto& r : kRewards) {
        const char *reward = r[1], *msg = r[2];
        menu::AddCustom("Cheats", r[0], nullptr, [reward, msg](int) {
            std::string out;
            LuaRunOnMainThread(std::string("Game.GiveReward('") + reward + "') return 1", out);
            menu::Toast(msg);
        });
    }
    // Claims it, moves the player there, and the game autosaves: this is permanent story progress.
    menu::AddCustom("Cheats", "Capture nearest strike point (autosaves!)", nullptr, [](int) {
        std::string o = ExecCheatOnMainThread("g_claimLocationCmd_claimNearestUnclaimed");
        menu::Toast(o.empty() ? "strike point captured" : o);
    });
    menu::AddCustom("Give weapon", "Main weapons go to", [] { return std::string(g_mainSlot == 2 ? "slot 2 (unlocks it)" : "slot 1"); },
                    [](int) { g_mainSlot = g_mainSlot == 2 ? 1 : 2; });
    for (auto& g : kGuns) {
        const char *cls = g[1], *need = g[2];
        menu::AddCustom("Give weapon", g[0], nullptr, [cls, need](int) { Give(cls, need); menu::Toast(std::string("gave ") + cls); });
    }
}

static void ModuleShutdown() {
    g_god = false;
    BlockPlayerDamage(kDamageBlock_God, false);
}

}  // namespace hfb

extern "C" __declspec(dllexport) int HfPluginInit(const void*) { hfb::ModuleInit(); return 0; }
extern "C" __declspec(dllexport) void HfPluginShutdown() { hfb::ModuleShutdown(); }
