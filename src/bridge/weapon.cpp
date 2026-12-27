// Runtime weapon tuning. Path (all recovered from the executable and checked against the weapon XML):
//   inventory:GetCurrentItemId() -> IItemSystem::GetItem -> IItem::GetIWeapon -> IWeapon::GetFireMode
//   CFireMode { vtbl, CWeapon* +0x08, SFireModeParams* +0x10 }
//   SFireModeParams = array of pointers to parameter blocks: [0] fire, [6] recoil
// Parameter blocks are shared by every weapon instance using that fire mode definition, so an edit
// applies to all of them for the rest of the session. Originals are restored on `weapon reset` / detach.
#include <windows.h>
#include <cstring>
#include <map>
#include <mutex>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

enum PType { kInt, kFloat, kShort, kBool };
struct ParamDef { const char* name; int block; uintptr_t off; PType type; };
// Offsets from the XML readers SFireParams (exe+920188) and SRecoilParams (exe+8F1DC0); see kb/param_structs.tsv.
static const ParamDef kParams[] = {
    {"damage", 0, 0x34, kInt}, {"ai_damage", 0, 0x50, kInt},
    {"damage_drop_per_meter", 0, 0x38, kFloat}, {"damage_drop_min_distance", 0, 0x3C, kFloat}, {"damage_drop_min_damage", 0, 0x40, kFloat},
    {"point_blank_amount", 0, 0x44, kFloat}, {"point_blank_distance", 0, 0x48, kFloat}, {"point_blank_falloff_distance", 0, 0x4C, kFloat},
    {"ai_damage_drop_per_meter", 0, 0x54, kFloat}, {"spin_up_time", 0, 0x60, kFloat}, {"spin_down_time", 0, 0x64, kFloat},
    {"lowAmmoWarningFraction", 0, 0x24, kFloat}, {"stabilization", 0, 0x2C, kFloat},
    {"rate", 0, 0x98, kShort}, {"clip_size", 0, 0x9C, kShort}, {"max_clips", 0, 0x9E, kShort}, {"barrel_count", 0, 0xA0, kShort},
    {"ai_infiniteAmmo", 0, 0xA4, kBool}, {"knocks_target", 0, 0xA5, kBool}, {"is_silenced", 0, 0xA7, kBool}, {"autoReload", 0, 0xAA, kBool},
    {"recoil.max_recoil", 6, 0x00, kFloat}, {"recoil.attack", 6, 0x04, kFloat}, {"recoil.first_attack", 6, 0x08, kFloat},
    {"recoil.decay", 6, 0x10, kFloat}, {"recoil.end_decay", 6, 0x14, kFloat}, {"recoil.recoil_time", 6, 0x18, kFloat},
    {"recoil.maxx", 6, 0x1C, kFloat}, {"recoil.maxy", 6, 0x20, kFloat}, {"recoil.randomness", 6, 0x24, kFloat},
    {"recoil.min_attack", 6, 0x70, kFloat}, {"recoil.max_attack", 6, 0x74, kFloat},
};

struct WeaponRef {
    uint32_t itemId = 0;
    void* item = nullptr;
    void* iweapon = nullptr;
    void* fireMode = nullptr;
    void** blocks = nullptr;  // SFireModeParams
    int fireModeIndex = -1;
    std::string cls;
};

static std::map<uintptr_t, uint32_t> g_originals;  // address -> original 4 bytes (first write wins)
static std::mutex g_origMx;

// Main thread.
static bool CurrentWeapon(WeaponRef& w, std::string& why) {
    std::string r;
    if (!LuaRunOnMainThread("(function() local a=g_localActor if not a then return 'none' end local it=a.inventory:GetCurrentItem() "
                            "if not it then return 'none' end return tostring(a.inventory:GetCurrentItemId())..' '..tostring(it.class) end)()", r) || r == "none") {
        why = "no player or no current item";
        return false;
    }
    size_t colon = r.find(": ");
    if (colon == std::string::npos) { why = "unexpected item id: " + r; return false; }
    w.itemId = (uint32_t)_strtoui64(r.c_str() + colon + 2, nullptr, 16);
    size_t sp = r.find(' ', colon + 2);
    w.cls = sp == std::string::npos ? "" : r.substr(sp + 1);
    void* game = *(void**)(g_base + eng::kRva_gGame);
    if (!game || *(uintptr_t*)game != g_base + eng::kRva_CGame_vtbl) { why = "game object unavailable"; return false; }
    void* fw = eng::VCall<void*>(game, eng::kGame_GetFramework);
    void* is = fw ? eng::VCall<void*>(fw, eng::kFw_GetItemSystem) : nullptr;
    w.item = is ? eng::VCall<void*>(is, eng::kItemSys_GetItem, w.itemId) : nullptr;
    w.iweapon = w.item ? eng::VCall<void*>(w.item, eng::kItem_GetIWeapon) : nullptr;
    if (!w.iweapon) { why = "current item '" + w.cls + "' is not a weapon"; return false; }
    w.fireModeIndex = eng::VCall<int>(w.iweapon, eng::kWeapon_GetCurrentFireMode);
    w.fireMode = eng::VCall<void*>(w.iweapon, eng::kWeapon_GetFireMode, w.fireModeIndex);
    if (!w.fireMode) { why = "weapon has no active fire mode"; return false; }
    w.blocks = *(void***)((char*)w.fireMode + eng::kFireMode_Params);
    if (!w.blocks || !w.blocks[0]) { why = "fire mode has no parameter block"; return false; }
    return true;
}

static void* ParamAddr(const WeaponRef& w, const ParamDef& p) {
    void* block = w.blocks[p.block];
    return block ? (char*)block + p.off : nullptr;
}
static double ReadParam(void* a, PType t) {
    switch (t) {
        case kInt: return *(int*)a;
        case kFloat: return *(float*)a;
        case kShort: return *(short*)a;
        default: return *(unsigned char*)a;
    }
}
static void WriteParam(void* a, PType t, double v) {
    uint32_t orig = 0;
    memcpy(&orig, a, t == kShort ? 2 : t == kBool ? 1 : 4);
    { std::lock_guard<std::mutex> lock(g_origMx); g_originals.emplace(((uintptr_t)a << 2) | (uintptr_t)t, orig); }
    switch (t) {
        case kInt: *(int*)a = (int)v; break;
        case kFloat: *(float*)a = (float)v; break;
        case kShort: *(short*)a = (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); break;
        default: *(unsigned char*)a = v != 0; break;
    }
}
static const ParamDef* FindParam(const std::string& name) {
    for (auto& p : kParams) if (_stricmp(p.name, name.c_str()) == 0) return &p;
    return nullptr;
}

// Main thread. Restores every value this module changed.
static int RestoreAll() {
    std::lock_guard<std::mutex> lock(g_origMx);
    int n = 0;
    for (auto& kv : g_originals) {
        void* a = (void*)(kv.first >> 2);
        PType t = (PType)(kv.first & 3);
        size_t size = t == kShort ? 2 : t == kBool ? 1 : 4;
        unsigned char probe[4];
        if (SafeRead((uintptr_t)a, probe, size)) { memcpy(a, &kv.second, size); n++; }
    }
    g_originals.clear();
    return n;
}

static std::string CmdWeapon(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "weapon | weapon set <param> <value> | weapon reset";
    if (!g_buildOk) return Err("unsupported_build", "executable does not match the build this bridge was verified against");
    std::string out, err;
    if (a.size() == 2 && a[1] == "reset") {
        int n = 0;
        std::string e = RunOnMain([&] { n = RestoreAll(); });
        return e.empty() ? Ok(Fmt("restored=%d", n)) : e;
    }
    const ParamDef* def = nullptr;
    double value = 0;
    if (a.size() == 4 && a[1] == "set") {
        def = FindParam(a[2]);
        if (!def) return Err("not_found", "unknown weapon parameter: " + a[2]);
        char* end = nullptr;
        value = strtod(a[3].c_str(), &end);
        if (end == a[3].c_str() || *end) return Err("usage", usage);
    } else if (a.size() != 1) {
        return Err("usage", usage);
    }
    std::string e = RunOnMain([&] {
        WeaponRef w;
        std::string why;
        if (!CurrentWeapon(w, why)) { err = Err("no_weapon", why); return; }
        if (def) {
            void* addr = ParamAddr(w, *def);
            if (!addr) { err = Err("no_block", "this fire mode has no such parameter block"); return; }
            double before = ReadParam(addr, def->type);
            WriteParam(addr, def->type, value);
            out = Fmt("class=%s\nparam=%s\nbefore=%g\nafter=%g\neffective_damage=%d", w.cls.c_str(), def->name, before, ReadParam(addr, def->type),
                      eng::VCall<int>(w.fireMode, eng::kFireMode_GetDamage));
            return;
        }
        out = Fmt("class=%s\nitem_id=%u\nfiremode_index=%d\nfiremode=0x%llX vtbl=exe+%llX\nparams=0x%llX\nammo=%d\nclip=%d\neffective_damage=%d",
                  w.cls.c_str(), w.itemId, w.fireModeIndex, (unsigned long long)(uintptr_t)w.fireMode,
                  (unsigned long long)(*(uintptr_t*)w.fireMode - g_base), (unsigned long long)(uintptr_t)w.blocks,
                  eng::VCall<int>(w.fireMode, eng::kFireMode_GetAmmoCount), eng::VCall<int>(w.fireMode, eng::kFireMode_GetClipSize),
                  eng::VCall<int>(w.fireMode, eng::kFireMode_GetDamage));
        for (auto& p : kParams)
            if (void* addr = ParamAddr(w, p)) out += Fmt("\n%s=%g", p.name, ReadParam(addr, p.type));
    });
    if (!e.empty()) return e;
    return err.empty() ? Ok(out) : err;
}

// ---- mod menu page ---------------------------------------------------------------------------------
static void TuneRow(std::vector<menu::DynItem>& rows, const WeaponRef& w, const char* label, const char* param, double step, double lo, double hi) {
    const ParamDef* def = FindParam(param);
    void* addr = def ? ParamAddr(w, *def) : nullptr;
    if (!addr) return;
    rows.push_back({label, Fmt("%g", ReadParam(addr, def->type)), [def, step, lo, hi](int dir) {
        WeaponRef cur;
        std::string why;
        if (!CurrentWeapon(cur, why)) { menu::Toast(why); return; }
        void* a = ParamAddr(cur, *def);
        if (!a) return;
        double v = ReadParam(a, def->type) + (dir < 0 ? -step : step);
        v = v < lo ? lo : v > hi ? hi : v;
        WriteParam(a, def->type, v);
        menu::Toast(Fmt("%s %s = %g", cur.cls.c_str(), def->name, ReadParam(a, def->type)));
    }});
}

static void WeaponPage(std::vector<menu::DynItem>& rows) {
    WeaponRef w;
    std::string why;
    if (!CurrentWeapon(w, why)) { rows.push_back({why, "", nullptr}); return; }
    rows.push_back({Fmt("%s  (fire mode %d)", w.cls.c_str(), w.fireModeIndex), Fmt("dmg %d", eng::VCall<int>(w.fireMode, eng::kFireMode_GetDamage)), nullptr});
    TuneRow(rows, w, "Damage", "damage", 10, 1, 5000);
    TuneRow(rows, w, "Rate of fire (rpm)", "rate", 60, 30, 6000);
    TuneRow(rows, w, "Clip size", "clip_size", 5, 1, 999);
    TuneRow(rows, w, "Damage drop per metre", "damage_drop_per_meter", 0.5, 0, 50);
    TuneRow(rows, w, "Recoil max up", "recoil.maxy", 1, 0, 60);
    TuneRow(rows, w, "Recoil max side", "recoil.maxx", 1, 0, 60);
    TuneRow(rows, w, "Recoil randomness", "recoil.randomness", 0.1, 0, 3);
    TuneRow(rows, w, "Recoil decay", "recoil.decay", 1, 0, 60);
    rows.push_back({"Restore all original values", "", [](int) { menu::Toast(Fmt("restored %d values", RestoreAll())); }});
}

void RegisterWeaponCommands() {
    RegisterCommand("weapon",
        "weapon                    current weapon: class, fire mode, every known fire/recoil parameter\n"
        "weapon set <param> <v>    edit a shared fire-mode parameter (damage, rate, clip_size, recoil.maxy, ...)\n"
        "weapon reset              restore every value changed this session", CmdWeapon);
    menu::SetDynamicPage("Weapon tuning", WeaponPage);
}

void WeaponShutdown() {
    RunOnMain([] { RestoreAll(); });
}

}  // namespace hfb
