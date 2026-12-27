// HFTR Mod Menu module: spawner (vehicles, drones, soldiers and civilians in front of the player).
// Spawning vehicles, drones and AI characters in front of the player.
// System.SpawnEntity{class=, archetype=, position=, name=} (native exe+14D1AD0). In this build an
// archetype alone returns nil: the class has to be passed as well. Some vehicle archetypes respawn
// themselves after removal (Motorbike.Default), so the list uses the *_No_Respawn variant.
// Lua may only run on the main thread: the pipe command wraps every call in RunOnMain. Archetypes are the designers'
// configured prototypes from libs/entityarchetypes/*.xml (faction, equipment pack, behaviour tree).
// Everything we spawn is named hf_spawn_<n> so `spawn clear` can remove it again.
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

struct SpawnDef { const char *page, *label, *cls, *archetype; float dist; };
static const SpawnDef kSpawns[] = {
    {"Spawn vehicle", "Motorbike", "Bike", "hf2_vehicles.Motorbike.Default_No_Respawn", 5},
    {"Spawn vehicle", "Pickup truck", "pickup_truck", "hf2_vehicles.RedZone.Pickup_Truck", 8},
    {"Spawn vehicle", "Pickup truck with HMG", "pickup_truck", "hf2_vehicles.RedZone.Pickup_Truck6_SamHMG", 8},
    {"Spawn vehicle", "KPA truck (open)", "Truck_KPA", "hf2_vehicles.Truck.Truck_Open", 10},
    {"Spawn vehicle", "KPA truck (armoured)", "Truck_KPA", "hf2_vehicles.Truck.Truck_Armoured", 10},
    {"Spawn vehicle", "KPA armoured car", "ArmouredCar_HF2", "hf2_vehicles.Armoured_Car.Default_Open_Standard", 10},
    {"Spawn vehicle", "KPA tank", "tank_HF2", "hf2_vehicles.Tank.Tank_Default", 12},
    {"Spawn vehicle", "Transport helicopter", "TransportHelicopter_HF2", "", 15},
    {"Spawn vehicle", "Assault helicopter", "AssaultHelicopter_HF2", "hf2_vehicles.Helicopter_Assault.Helicopter_Assault_Default", 15},
    {"Spawn drone", "Goliath (KPA)", "drone_goliath", "hf2_drones.Goliath.Default", 12},
    {"Spawn drone", "Goliath (Resistance)", "drone_goliath", "hf2_drones.Goliath.Default_Resistance", 12},
    {"Spawn drone", "Wolverine", "drone_wolverine", "hf2_drones.Wolverine.Default", 8},
    {"Spawn drone", "Seeker", "Seeker", "hf2_drones.Seeker.Default", 8},
    {"Spawn drone", "Camera drone", "drone_camera", "hf2_drones.Camera.drone_camera", 8},
    {"Spawn drone", "Airship", "drone_airship", "hf2_drones.Airship.Default", 15},
    {"Spawn drone", "Security turret", "drone_turret", "hf2_drones.Turret.Security Turret", 8},
    {"Spawn KPA", "Soldier (assault rifle)", "HumanGrunt", "hf2_kpa.Soldier.AssaultRifle", 6},
    {"Spawn KPA", "Shock trooper (shotgun)", "HumanGrunt", "hf2_kpa.Shocktrooper.Shotgun", 6},
    {"Spawn KPA", "Sniper", "HumanGrunt", "hf2_kpa.Sniper.SniperRifle", 6},
    {"Spawn KPA", "Heavy", "HumanGrunt", "hf2_kpa.Heavy.HeavyWeapon", 6},
    {"Spawn KPA", "Captain", "HumanGrunt", "hf2_kpa.Captain.AdvancedAR", 6},
    {"Spawn KPA", "Rocket trooper", "HumanGrunt", "hf2_kpa.Rocket_Trooper.RPG", 6},
    {"Spawn KPA", "Elite (assault rifle)", "HumanGrunt", "hf2_kpa.Elite.AssaultRifle", 6},
    {"Spawn KPA", "Elite (shotgun)", "HumanGrunt", "hf2_kpa.Elite.Shotgun", 6},
    {"Spawn KPA", "Chemical trooper", "HumanGrunt", "hf2_kpa.Chemical.AssaultRifle", 6},
    {"Spawn Resistance", "Fighter, M4 (male)", "HumanGrunt", "hf2_resistance.Combat.M4_Male", 4},
    {"Spawn Resistance", "Fighter, M4 (female)", "HumanGrunt", "hf2_resistance.Combat.M4_Female", 4},
    {"Spawn Resistance", "Fighter, shotgun", "HumanGrunt", "hf2_resistance.Combat.M500_Male", 4},
    {"Spawn Resistance", "Fighter, sniper", "HumanGrunt", "hf2_resistance.Combat.R700_Male", 4},
    {"Spawn Resistance", "Fighter, RPG", "HumanGrunt", "hf2_resistance.Combat.RPG_Male", 4},
    {"Spawn Resistance", "Fighter, pistol", "HumanGrunt", "hf2_resistance.Combat.M9_Male", 4},
    {"Spawn other", "Bandit (shotgun)", "HumanGrunt", "hf2_bandits.Bandits_combat.Bandit_shotgun", 6},
    {"Spawn other", "Bandit (hunting rifle)", "HumanGrunt", "hf2_bandits.Bandits_combat.Bandit_huntingrifle", 6},
    {"Spawn other", "Bandit (pistol)", "HumanGrunt", "hf2_bandits.Bandits_combat.Bandit_pistol", 6},
    {"Spawn other", "Civilian (male)", "Civilian", "hf2_civilians.Civilian_Non_Combat.Civilian_Male", 4},
    {"Spawn other", "Civilian (female)", "Civilian", "hf2_civilians.Civilian_Non_Combat.Civilian_Female", 4},
};

static int g_serial = 0;

// Main thread. Returns "" on success, otherwise why not.
static bool g_armed = true;  // give spawned characters their archetype's weapons

static std::string Spawn(const char* cls, const char* archetype, float dist) {
    std::string r;
    std::string code = Fmt(
        "if not g_localActor then return 'not in a level' end "
        "local p=g_localActor:GetWorldPos() local d=g_localActor:GetDirectionVector(1) "
        "local e=System.SpawnEntity{class='%s',%s%s%sposition={x=p.x+d.x*%g,y=p.y+d.y*%g,z=p.z+0.5},"
        "orientation={x=-d.x,y=-d.y,z=0},name='hf_spawn_%d'} "
        "if not e then return 'the game refused to create it' end "
        // Characters spawned this way come without the equipment pack their archetype names
        // (Properties.equip_EquipmentPack): hand it over, then draw the primary weapon once the items exist.
        "local pk=%s and e.Properties and e.Properties.equip_EquipmentPack "
        // The base-game bandit archetypes name packs that only exist with a dlc1_ prefix.
        "if pk and pk~='' and ItemSystem.GetPackNumItems(pk)==0 and ItemSystem.GetPackNumItems('dlc1_'..pk)>0 then pk='dlc1_'..pk end "
        "if pk and pk~='' and e.inventory then ItemSystem.GiveItemPack(e.id, pk, false) local id=e.id "
        "Script.SetTimer(500, function() local x=System.GetEntity(id) local w=ItemSystem.GetPackPrimaryItem(pk) "
        "if x and w then local it=x.inventory:GetItemByClass(w) if it then x.actor:SelectItem(it, true) end end end) end "
        "return 'ok'",
        cls, *archetype ? "archetype='" : "", archetype, *archetype ? "'," : "", dist, dist, ++g_serial, g_armed ? "true" : "false");
    if (!LuaRunOnMainThread(code, r)) return r.empty() ? "script error" : r;
    return r == "ok" ? "" : r;
}

// Main thread.
static std::string Clear() {
    std::string r;
    LuaRunOnMainThread("local n=0 for _,e in ipairs(System.GetEntities()) do local m=e:GetName() "
                       "if string.sub(m,1,9)=='hf_spawn_' and not string.find(m,'_',10,true) then System.RemoveEntity(e.id) n=n+1 end end return n", r);
    return r;
}

static std::string CmdSpawn(const std::vector<std::string>& a, const std::string& line) {
    if (a.size() < 2) return Err("usage", "spawn list | spawn clear | spawn <n> | spawn <class> [archetype]");
    if (a[1] == "list") {
        std::string s;
        for (size_t i = 0; i < sizeof kSpawns / sizeof *kSpawns; i++)
            s += Fmt("%d\t%s\t%s\t%s\n", (int)i, kSpawns[i].label, kSpawns[i].cls, kSpawns[i].archetype);
        s.pop_back();
        return Ok(s);
    }
    std::string e, r;
    if (a[1] == "clear") {
        e = RunOnMain([&] { r = Clear(); });
        return e.empty() ? Ok("removed=" + r) : e;
    }
    char* end;
    long n = strtol(a[1].c_str(), &end, 10);
    if (!*end) {
        if (n < 0 || n >= (long)(sizeof kSpawns / sizeof *kSpawns)) return Err("range", "see spawn list");
        r = RunOnMain([&] { e = Spawn(kSpawns[n].cls, kSpawns[n].archetype, kSpawns[n].dist); });
    } else {
        std::string arch = a.size() > 2 ? Rest(line, 2) : "";
        r = RunOnMain([&] { e = Spawn(a[1].c_str(), arch.c_str(), 8); });
    }
    if (!r.empty()) return r;
    return e.empty() ? Ok(Fmt("name=hf_spawn_%d", g_serial)) : Err("spawn", e);
}

static void ModuleInit() {
    RegisterCommand("spawn", "spawn list|clear|<n>|<class> [archetype]   create a vehicle, drone or character in front of the player", CmdSpawn);
    static const char* kPages[][2] = {{"Vehicles", "Spawn vehicle"}, {"Drones", "Spawn drone"}, {"KPA soldiers", "Spawn KPA"},
                                      {"Resistance fighters", "Spawn Resistance"}, {"Bandits and civilians", "Spawn other"}};
    for (auto& p : kPages) menu::AddSubmenu("Spawn", p[0], p[1]);
    menu::AddCustom("Spawn", "Characters spawn", [] { return std::string(g_armed ? "armed" : "unarmed"); }, [](int) { g_armed = !g_armed; });
    menu::AddCustom("Spawn", "Remove everything spawned", nullptr, [](int) { menu::Toast("removed " + Clear()); });
    for (auto& d : kSpawns) {
        const SpawnDef* def = &d;
        menu::AddCustom(d.page, d.label, nullptr, [def](int) {
            std::string e = Spawn(def->cls, def->archetype, def->dist);
            menu::Toast(e.empty() ? std::string("spawned ") + def->label : e);
        });
    }
}

static void ModuleShutdown() {}

}  // namespace hfb

extern "C" __declspec(dllexport) int HfPluginInit(const void*) { hfb::ModuleInit(); return 0; }
extern "C" __declspec(dllexport) void HfPluginShutdown() { hfb::ModuleShutdown(); }
