// KPA headquarters manager (CHeadquartersManager, vtable exe+2048900, instance pointer at exe+260C690).
// It turns disturbances into "investigations" and dispatches investigators / reinforcements.
//   +0x60   int   number of open investigations
//   +0xC2C  int   manager enabled
//   +0xC30  byte  recomputed every Update (exe+4E0C94): 0 while a player is inside a safe area, and
//                 AlertHQToPlayer returns early while it is 0
//   AlertHQToPlayer(this, EntityId player, const char* reason)   exe+519D08
//   DeleteAllInvestigations(this, bool)                          exe+51005C (Update passes false)
// Config: scripts/emergent/headquartersmanager.xml.
#include <windows.h>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {


static const uintptr_t kRva_pHeadquartersMgr = 0x260C690, kRva_HeadquartersMgr_vtbl = 0x2048900;
static const uintptr_t kRva_HQ_AlertToPlayer = 0x519D08, kRva_HQ_DeleteAllInvestigations = 0x51005C;

// Main thread.
static char* Headquarters() {
    if (!g_buildOk) return nullptr;
    char* hq = *(char**)(g_base + kRva_pHeadquartersMgr);
    uintptr_t vt = 0;
    if (!hq || !SafeRead((uintptr_t)hq, &vt, sizeof vt) || vt != g_base + kRva_HeadquartersMgr_vtbl) return nullptr;
    return hq;
}

// Main thread. Each returns the text to show.
static std::string HqStatus() {
    char* hq = Headquarters();
    if (!hq) return "not in a level";
    return Fmt("enabled=%d\nactive=%d\ninvestigations=%d", *(int*)(hq + 0xC2C), (int)*(unsigned char*)(hq + 0xC30), *(int*)(hq + 0x60));
}

static std::string HqAlert() {
    char* hq = Headquarters();
    void* actor = ClientActor();
    if (!hq || !actor) return "not in a level";
    if (!*(unsigned char*)(hq + 0xC30)) return "no effect here: you are inside a safe area";
    void* ent = ClientActorEntity();
    uint32_t id = ent ? *(uint32_t*)((char*)ent + eng::kEnt_Id) : 0;
    if (!id) return "no player entity";
    DWORD code = 0;
    std::function<void()> f = [&] { ((void (*)(void*, uint32_t, const char*))(g_base + kRva_HQ_AlertToPlayer))(hq, id, "mod menu"); };
    if (!GuardedCall(f, &code)) return Fmt("engine fault 0x%08lX", code);
    return Fmt("KPA alerted (%d investigation%s open)", *(int*)(hq + 0x60), *(int*)(hq + 0x60) == 1 ? "" : "s");
}

static std::string HqClear() {
    char* hq = Headquarters();
    if (!hq) return "not in a level";
    int n = *(int*)(hq + 0x60);
    DWORD code = 0;
    std::function<void()> f = [&] { ((void (*)(void*, bool))(g_base + kRva_HQ_DeleteAllInvestigations))(hq, false); };
    if (!GuardedCall(f, &code)) return Fmt("engine fault 0x%08lX", code);
    return Fmt("%d investigation%s called off", n, n == 1 ? "" : "s");
}

void RegisterWorldCommands() {
    RegisterCommand("hq", "hq [alert|clear]          KPA headquarters: status, alert it to the player, call off all investigations",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            if (a.size() > 2 || (a.size() == 2 && a[1] != "alert" && a[1] != "clear")) return Err("usage", "hq [alert|clear]");
            std::string out;
            std::string e = RunOnMain([&] { out = a.size() == 1 ? HqStatus() : a[1] == "alert" ? HqAlert() : HqClear(); });
            return e.empty() ? Ok(out) : e;
        });
    menu::AddCustom("World", "KPA investigations", [] {
        char* hq = Headquarters();
        return hq ? Fmt("%d%s", *(int*)(hq + 0x60), *(unsigned char*)(hq + 0xC30) ? "" : " (safe area)") : std::string("-");
    }, [](int) {});
    menu::AddCustom("World", "Alert the KPA to my position", nullptr, [](int) { menu::Toast(HqAlert()); });
    menu::AddCustom("World", "Call off KPA investigations", nullptr, [](int) { menu::Toast(HqClear()); });
}

}  // namespace hfb
