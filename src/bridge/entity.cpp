// Entity system access: enumerate / inspect / move entities and the client (player) actor.
#include <algorithm>
#include <cmath>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

static void* EntitySystem() {
    if (!g_buildOk) return nullptr;
    void* es = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pEntitySystem);
    if (!es || *(uintptr_t*)es != g_base + eng::kRva_EntitySystem_vtbl) return nullptr;
    return es;
}

static bool IsEntity(void* e) { return e && *(uintptr_t*)e == g_base + eng::kRva_CEntity_vtbl; }
static uint32_t EntId(void* e) { return *(uint32_t*)((char*)e + eng::kEnt_Id); }
static const char* EntName(void* e) { const char* s = *(const char**)((char*)e + eng::kEnt_Name); return s ? s : ""; }
static const char* EntClass(void* e) {
    void* c = *(void**)((char*)e + eng::kEnt_Class);
    const char* s = c ? *(const char**)((char*)c + 0x10) : nullptr;
    return s ? s : "";
}
static const float* EntTM(void* e) { return (const float*)((char*)e + eng::kEnt_WorldTM); }

static bool ContainsNoCase(const char* hay, const std::string& needle) {
    if (needle.empty()) return true;
    size_t n = needle.size();
    for (; *hay; hay++)
        if (_strnicmp(hay, needle.c_str(), n) == 0) return true;
    return false;
}

// Main thread. Visits every live entity; returns the number of slots whose object is not a CEntity.
template <typename F>
static int ForEachEntity(void* es, F visit) {
    void** begin = *(void***)((char*)es + eng::kES_ArrayBegin);
    void** end = *(void***)((char*)es + eng::kES_ArrayEnd);
    int foreign = 0;
    if (!begin || end < begin || (end - begin) > 4000000) return -1;
    for (void** p = begin; p < end; p++) {
        if (!*p) continue;
        if (IsEntity(*p)) visit(*p); else foreign++;
    }
    return foreign;
}

// Main thread. Accepts a decimal/0x id or an exact entity name.
static void* ResolveEntity(void* es, const std::string& ref) {
    char* end = nullptr;
    unsigned long id = strtoul(ref.c_str(), &end, 0);
    void* e = nullptr;
    if (end && *end == 0 && end != ref.c_str()) e = eng::VCall<void*>(es, eng::kES_GetEntity, (uint32_t)id);
    else e = eng::VCall<void*>(es, eng::kES_FindEntityByName, ref.c_str());
    return IsEntity(e) ? e : nullptr;
}

// Main thread. IGameFramework::GetClientActor() as used by the engine's `kill` command (exe+8861E0):
// g_pGame -> slot 16 (framework) -> slot 83 (client IActor*).
void* ClientActor() {
    void* game = g_buildOk ? *(void**)(g_base + eng::kRva_gGame) : nullptr;
    if (!game || *(uintptr_t*)game != g_base + eng::kRva_CGame_vtbl) return nullptr;
    void* fw = eng::VCall<void*>(game, eng::kGame_GetFramework);
    return fw ? eng::VCall<void*>(fw, eng::kFw_GetClientActor) : nullptr;
}
void* ClientActorEntity() {
    void* actor = ClientActor();
    void* e = actor ? *(void**)((char*)actor + eng::kActor_Entity) : nullptr;
    return IsEntity(e) ? e : nullptr;
}
// Main thread. Entity the current view is attached to; chain used by `goto` (exe+88E410):
// framework slot 28 -> slot 8 -> slot 5 (EntityId* out) -> GetEntity. A camera during cutscenes.
void* EntityByName(const char* name) {
    void* es = EntitySystem();
    void* found = nullptr;
    if (es) ForEachEntity(es, [&](void* e) { if (!found && !strcmp(EntName(e), name)) found = e; });
    return found;
}

void* ViewEntity() {
    void* es = EntitySystem();
    void* game = g_buildOk ? *(void**)(g_base + eng::kRva_gGame) : nullptr;
    if (!es || !game || *(uintptr_t*)game != g_base + eng::kRva_CGame_vtbl) return nullptr;
    void* fw = eng::VCall<void*>(game, eng::kGame_GetFramework);
    void* a = fw ? eng::VCall<void*>(fw, 28) : nullptr;
    void* b = a ? eng::VCall<void*>(a, 8) : nullptr;
    if (!b) return nullptr;
    uint32_t idBuf = 0;
    uint32_t* id = eng::VCall<uint32_t*>(b, 5, &idBuf);
    void* e = id ? eng::VCall<void*>(es, eng::kES_GetEntity, *id) : nullptr;
    return IsEntity(e) ? e : nullptr;
}

static std::string Describe(void* e) {
    const float* m = EntTM(e);
    const float* q = (const float*)((char*)e + eng::kEnt_Rot);
    float fx = m[1], fy = m[5];
    return Fmt("id=%u\nname=%s\nclass=%s\npos=%.3f %.3f %.3f\nyaw_deg=%.2f\nrot_quat=%.4f %.4f %.4f %.4f\nflags=0x%08X\naddress=0x%llX",
               EntId(e), EntName(e), EntClass(e), m[3], m[7], m[11], atan2f(-fx, fy) * 57.29578f, q[0], q[1], q[2], q[3],
               *(uint32_t*)((char*)e + eng::kEnt_Flags), (unsigned long long)(uintptr_t)e);
}

// Main thread. Moves an entity by rewriting the translation of its world matrix (as `goto` does).
static void Teleport(void* e, float x, float y, float z) {
    float m[12];
    memcpy(m, EntTM(e), sizeof m);
    m[3] = x; m[7] = y; m[11] = z;
    eng::VCall<void>(e, eng::kEnt_SetWorldTM, (const float*)m, 0);
}

static bool ParseVec(const std::vector<std::string>& a, size_t at, float v[3]) {
    if (a.size() != at + 3) return false;
    for (int i = 0; i < 3; i++) {
        char* end = nullptr;
        v[i] = strtof(a[at + i].c_str(), &end);
        if (end == a[at + i].c_str() || *end) return false;
    }
    return true;
}

static std::string DescribeExtensions(uint32_t id);

static std::string CmdEnt(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "ent count | ent list [substr] [max] | ent classes | ent info <id|name> | ent setpos <id|name> <x> <y> <z>";
    void* es = EntitySystem();
    if (!es) return Err("no_entity_system", "gEnv->pEntitySystem is unavailable or has an unexpected vtable");
    if (a.size() < 2) return Err("usage", usage);
    std::string out, err, e;
    if (a[1] == "count" && a.size() == 2) {
        e = RunOnMain([&] {
            int n = 0;
            int foreign = ForEachEntity(es, [&](void*) { n++; });
            out = Fmt("entities=%d\nnon_centity_slots=%d", n, foreign);
        });
    } else if (a[1] == "list" && a.size() <= 4) {
        std::string filter = a.size() >= 3 ? a[2] : "";
        if (filter == "*") filter.clear();
        size_t maxN = a.size() == 4 ? strtoul(a[3].c_str(), nullptr, 0) : 200;
        e = RunOnMain([&] {
            size_t shown = 0, matched = 0;
            ForEachEntity(es, [&](void* ent) {
                if (!ContainsNoCase(EntName(ent), filter) && !ContainsNoCase(EntClass(ent), filter)) return;
                matched++;
                if (shown >= maxN) return;
                const float* m = EntTM(ent);
                out += Fmt("%u\t%s\t%s\t%.2f %.2f %.2f\n", EntId(ent), EntClass(ent), EntName(ent), m[3], m[7], m[11]);
                shown++;
            });
            out += Fmt("# %zu shown of %zu matching", shown, matched);
        });
    } else if (a[1] == "classes" && a.size() == 2) {
        e = RunOnMain([&] {
            std::vector<std::pair<std::string, int>> counts;
            ForEachEntity(es, [&](void* ent) {
                std::string c = EntClass(ent);
                for (auto& p : counts) if (p.first == c) { p.second++; return; }
                counts.push_back({c, 1});
            });
            for (auto& p : counts) out += Fmt("%d\t%s\n", p.second, p.first.c_str());
            if (!out.empty()) out.pop_back();
        });
    } else if (a[1] == "info" && a.size() == 3) {
        e = RunOnMain([&] {
            void* ent = ResolveEntity(es, a[2]);
            if (!ent) err = Err("not_found", "no such entity: " + a[2]); else out = Describe(ent) + DescribeExtensions(EntId(ent));
        });
    } else if (a[1] == "setpos") {
        float v[3];
        if (!ParseVec(a, 3, v)) return Err("usage", usage);
        e = RunOnMain([&] {
            void* ent = ResolveEntity(es, a[2]);
            if (!ent) { err = Err("not_found", "no such entity: " + a[2]); return; }
            Teleport(ent, v[0], v[1], v[2]);
            out = Describe(ent);
        });
    } else {
        return Err("usage", usage);
    }
    if (!e.empty()) return e;
    return err.empty() ? Ok(out) : err;
}

static bool ActorHealth(void* actor, float& health, float& maxHealth);

static std::string CmdPlayer(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "player | player setpos <x> <y> <z>";
    if (!EntitySystem()) return Err("no_entity_system", "gEnv->pEntitySystem is unavailable or has an unexpected vtable");
    float v[3] = {0, 0, 0};
    bool set = a.size() >= 2 && a[1] == "setpos";
    if ((set && !ParseVec(a, 2, v)) || (!set && a.size() != 1)) return Err("usage", usage);
    std::string out, err;
    std::string e = RunOnMain([&] {
        void* actor = ClientActor();
        void* ent = ClientActorEntity();
        if (!ent) { err = Err("no_player", Fmt("no client actor entity (not in a level?) actor=0x%llX", (unsigned long long)(uintptr_t)actor)); return; }
        if (set) Teleport(ent, v[0], v[1], v[2]);
        float hp = 0, maxHp = 0;
        ActorHealth(actor, hp, maxHp);
        out = Fmt("health=%.1f\nmax_health=%.1f\n", hp, maxHp) + Describe(ent) + Fmt("\nactor=0x%llX", (unsigned long long)(uintptr_t)actor);
        if (void* view = ViewEntity()) out += Fmt("\nview_entity=%u %s", EntId(view), EntName(view));
    });
    if (!e.empty()) return e;
    return err.empty() ? Ok(out) : err;
}

// Main thread. Game-object extensions attached to an entity, for class/vtable discovery.
static std::string DescribeExtensions(uint32_t id) {
    void* game = g_buildOk ? *(void**)(g_base + eng::kRva_gGame) : nullptr;
    if (!game || *(uintptr_t*)game != g_base + eng::kRva_CGame_vtbl) return "";
    void* fw = eng::VCall<void*>(game, eng::kGame_GetFramework);
    if (!fw) return "";
    std::string out;
    auto vt = [](void* o) { return (unsigned long long)(*(uintptr_t*)o - g_base); };
    void* as = eng::VCall<void*>(fw, eng::kFw_GetActorSystem);
    void* actor = as ? eng::VCall<void*>(as, eng::kActorSys_GetActor, id) : nullptr;
    if (actor) {
        float hp = 0, mh = 0;
        out += Fmt("%cactor=0x%llX vtbl=exe+%llX", 10, (unsigned long long)(uintptr_t)actor, vt(actor));
        if (*(uintptr_t*)actor == g_base + 0x20937D0 && ActorHealth(actor, hp, mh)) out += Fmt(" health=%.1f/%.1f", hp, mh);
    }
    void* is = eng::VCall<void*>(fw, eng::kFw_GetItemSystem);
    void* item = is ? eng::VCall<void*>(is, eng::kItemSys_GetItem, id) : nullptr;
    if (item) {
        out += Fmt("%citem=0x%llX vtbl=exe+%llX", 10, (unsigned long long)(uintptr_t)item, vt(item));
        void* weapon = eng::VCall<void*>(item, eng::kItem_GetIWeapon);
        if (weapon) out += Fmt("%ciweapon=0x%llX vtbl=exe+%llX", 10, (unsigned long long)(uintptr_t)weapon, vt(weapon));
    }
    return out;
}

// ---- actor state (main thread) ------------------------------------------------------------------
static bool ActorHealth(void* actor, float& health, float& maxHealth) {
    if (!actor) return false;
    uint32_t masked = *(uint32_t*)((char*)actor + eng::kActor_HealthMasked), key = *(uint32_t*)((char*)actor + eng::kActor_HealthKey);
    uint32_t bits = key ? (masked ^ key) : 0;  // same decode as IActor::GetHealth (exe+1A4890)
    memcpy(&health, &bits, 4);
    maxHealth = *(float*)((char*)actor + eng::kActor_MaxHealth);
    return true;
}

// ---- mod menu: player page and entity inspector ---------------------------------------------------
static float g_savedPos[3];
static bool g_havePos = false;

static void PlayerPage(std::vector<menu::DynItem>& rows) {
    void* actor = ClientActor();
    void* ent = ClientActorEntity();
    if (!actor || !ent) { rows.push_back({"No player (not in a level)", "", nullptr}); return; }
    float hp = 0, maxHp = 0;
    ActorHealth(actor, hp, maxHp);
    const float* m = EntTM(ent);
    rows.push_back({"Health  (left/right: -/+25)", Fmt("%.0f/%.0f", hp, maxHp), [](int dir) {
        void* a = ClientActor();
        float h = 0, mh = 0;
        if (!a || !ActorHealth(a, h, mh)) return;
        float v = dir == 0 ? mh : h + (dir < 0 ? -25.0f : 25.0f);
        if (v < 1) v = 1;
        if (v > mh) v = mh;
        eng::VCall<void>(a, eng::kActor_SetHealth, v);
        menu::Toast(Fmt("health set to %.0f", v));
    }});
    // Weapon state comes through the script interface (inventory -> item.weapon -> IFireMode).
    std::string weapon;
    if (LuaRunOnMainThread("(function() local it=g_localActor and g_localActor.inventory:GetCurrentItem() if not it then return 'none' end "
                           "if not it.weapon then return it.class end local w=it.weapon "
                           "return string.format('%s %d/%d dmg %d', it.class, w:GetAmmoCount() or 0, w:GetClipSize() or 0, w:GetDamage() or 0) end)()", weapon)) {
        rows.push_back({"Weapon " + weapon, "", nullptr});
        rows.push_back({"Set weapon ammo to 999", "", [](int) {
            std::string r;
            bool ok = LuaRunOnMainThread("(function() local it=g_localActor.inventory:GetCurrentItem() if it and it.weapon then it.weapon:SetAmmoCount(nil, 999) "
                                         "return it.weapon:GetAmmoCount() end return 'no weapon' end)()", r);
            menu::Toast(ok ? "ammo: " + r : "failed: " + r);
        }});
    }
    rows.push_back({Fmt("Pos %.1f %.1f %.1f", m[3], m[7], m[11]), "", nullptr});
    rows.push_back({"Teleport 5 m forward", "", [](int) {
        void* e = ClientActorEntity();
        if (!e) return;
        const float* t = EntTM(e);
        Teleport(e, t[3] + t[1] * 5.0f, t[7] + t[5] * 5.0f, t[11] + 0.2f);  // column 1 = forward
    }});
    rows.push_back({"Teleport 3 m up", "", [](int) {
        if (void* e = ClientActorEntity()) { const float* t = EntTM(e); Teleport(e, t[3], t[7], t[11] + 3.0f); }
    }});
    rows.push_back({"Remember this position", g_havePos ? "saved" : "", [](int) {
        if (void* e = ClientActorEntity()) { const float* t = EntTM(e); g_savedPos[0] = t[3]; g_savedPos[1] = t[7]; g_savedPos[2] = t[11]; g_havePos = true; menu::Toast("position saved"); }
    }});
    rows.push_back({"Return to remembered position", "", [](int) {
        void* e = ClientActorEntity();
        if (e && g_havePos) Teleport(e, g_savedPos[0], g_savedPos[1], g_savedPos[2]);
    }});
}

// Nearest entities that are "things" rather than level plumbing; Enter teleports the player next to one.
static void EntitiesPage(std::vector<menu::DynItem>& rows) {
    void* es = EntitySystem();
    void* self = ClientActorEntity();
    if (!es || !self) { rows.push_back({"No player (not in a level)", "", nullptr}); return; }
    static const char* skip[] = {"AreaShape", "Sector", "SectorGateway", "Light", "StreetNode", "TagPoint", "ParticleEffect", "VisAreaBox",
                                 "FlowGraphContainer", "ProximityTrigger", "AreaTrigger", "MapRegionArea", "GeomEntity", "PrefabInstanceObject",
                                 "DynamicEventsArea", "PopulationArea", "KnowledgebaseArea", "AITerritory", "AIWave", "MissionSystemObjective",
                                 "SoundSpot", "SoundEventSpot", "AreaBox", "AreaSphere", "CameraSource", "Comment", "EnvironmentLight", "Fog",
                                 "FogVolume", "AudioAreaAmbience", "AudioTriggerSpot", "AudioAreaEntity", "Activity", "UprisingArea",
                                 "ExplorationDriversArea", "NavigationSeedPoint", "SmartObject", "AIAnchor", "AnimObject", "Decal", "RopeEntity"};
    const float* pm = EntTM(self);
    struct Near { float d; uint32_t id; std::string label; };
    std::vector<Near> list;
    ForEachEntity(es, [&](void* e) {
        if (e == self) return;
        const char* cls = EntClass(e);
        for (auto s : skip) if (strcmp(cls, s) == 0) return;
        const float* m = EntTM(e);
        float dx = m[3] - pm[3], dy = m[7] - pm[7], dz = m[11] - pm[11];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d > 150.0f) return;
        list.push_back({d, EntId(e), std::string(cls) + " " + EntName(e)});
    });
    std::sort(list.begin(), list.end(), [](const Near& a, const Near& b) { return a.d < b.d; });
    if (list.size() > 40) list.resize(40);
    for (auto& n : list) {
        uint32_t id = n.id;
        rows.push_back({n.label, Fmt("%.0fm", n.d), [id](int) {
            void* es2 = EntitySystem();
            void* me = ClientActorEntity();
            void* tgt = es2 ? eng::VCall<void*>(es2, eng::kES_GetEntity, id) : nullptr;
            if (!me || !IsEntity(tgt)) { menu::Toast("entity is gone"); return; }
            const float* t = EntTM(tgt);
            Teleport(me, t[3] + 1.0f, t[7], t[11] + 0.3f);
            menu::Toast(std::string("teleported to ") + EntName(tgt));
        }});
    }
    if (rows.empty()) rows.push_back({"Nothing within 150 m", "", nullptr});
}

void RegisterEntityMenu() {
    menu::SetDynamicPage("Player", PlayerPage);
    menu::SetDynamicPage("Entities nearby", EntitiesPage);
}

void RegisterEntityCommands() {
    RegisterCommand("speed", "speed [<walk> <sprint>]   player speed factors (1 = stock); walk and sprint separately",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 3) SetPlayerSpeedFactors((float)atof(a[1].c_str()), (float)atof(a[2].c_str()));
            else if (a.size() != 1) return Err("usage", "speed [<walk> <sprint>]");
            return Ok(Fmt("walk=%.2f\nsprint=%.2f", PlayerWalkFactor(), PlayerSprintFactor()));
        });
    RegisterCommand("aiignore", "aiignore [on|off]         enemies ignore the player (moves the player into the neutral Civilians faction)",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() == 2 && (a[1] == "on" || a[1] == "off")) {
                bool on = a[1] == "on";
                std::string e = RunOnMain([on] { SetAiIgnoresPlayer(on); });
                if (!e.empty()) return e;
            } else if (a.size() != 1) return Err("usage", "aiignore [on|off]");
            std::string f;
            RunOnMain([&] { LuaRunOnMainThread("return g_localActor and AI.GetFactionOf(g_localActor.id) or '-'", f); });
            return Ok(Fmt("aiignore=%d\nfaction=%s", (int)AiIgnoresPlayer(), f.c_str()));
        });
    RegisterCommand("ent",
        "ent count | classes       live entity totals / per-class counts\n"
        "ent list [substr] [max]   id<TAB>class<TAB>name<TAB>pos, filtered by name or class substring\n"
        "ent info <id|name>        one entity: transform, class, flags, address\n"
        "ent setpos <id|name> x y z   move an entity (IEntity::SetWorldTM)", CmdEnt);
    RegisterCommand("player",
        "player                    the client actor's entity (id, position, yaw)\n"
        "player setpos x y z       teleport the player", CmdPlayer);
}

}  // namespace hfb
