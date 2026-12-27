// Loose-file content mods through the engine's own mechanism: ICryPak::AddMod("Mods/<name>").
// CryPak then resolves every file request against <game>\Mods\<name>\ first, so a file placed
// there replaces the packed original (verified: a re-encoded m9.xml changed live weapon damage after
// `i_reload`). A mod folder mirrors the game folder: Mods\<name>\scripts\entities\items\... ; paths
// requested with an explicit "gamehf2/" prefix resolve to Mods\<name>\gamehf2\... instead.
// Every sub-folder of <game>\Mods not starting with '_' is registered when the bridge attaches.
#include <windows.h>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {

static void* Pak() {
    if (!g_buildOk) return nullptr;
    void* pak = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pCryPak);
    return (pak && *(uintptr_t*)pak == g_base + eng::kRva_CCryPak_vtbl) ? pak : nullptr;
}

static std::string GameRoot() {  // ...\Homefront_The_Revolution
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string p(exe);
    p = p.substr(0, p.find_last_of('\\'));   // Bin64
    return p.substr(0, p.find_last_of('\\'));
}

static std::vector<std::string> FoldersOnDisk() {
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((GameRoot() + "\\Mods\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return out;
}

static std::vector<std::string> Registered(void* pak) {
    std::vector<std::string> out;
    for (int i = 0; i < 64; i++) {
        const char* m = eng::VCall<const char*>(pak, eng::kPak_GetMod, i);
        if (!m) break;
        out.push_back(m);
    }
    return out;
}
static bool IsRegistered(void* pak, const std::string& name) {
    for (auto& m : Registered(pak)) if (_stricmp(m.c_str(), ("mods/" + name).c_str()) == 0) return true;
    return false;
}
static void SetMod(void* pak, const std::string& name, bool on) {
    std::string path = "Mods/" + name;
    if (on && !IsRegistered(pak, name)) eng::VCall<void>(pak, eng::kPak_AddMod, path.c_str());
    if (!on && IsRegistered(pak, name)) eng::VCall<void>(pak, eng::kPak_RemoveMod, path.c_str());
}

static std::string CmdMod(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "mod list | mod add <name> | mod remove <name> | mod reload";
    void* pak = Pak();
    if (!pak) return Err("no_crypak", "gEnv->pCryPak is unavailable or has an unexpected vtable");
    if (a.size() == 2 && a[1] == "list") {
        std::string out = "root=" + GameRoot() + "\\Mods";
        for (auto& m : Registered(pak)) out += "\nregistered\t" + m;
        for (auto& f : FoldersOnDisk()) out += Fmt("\nfolder\t%s\t%s", f.c_str(), IsRegistered(pak, f) ? "active" : (f[0] == '_' ? "disabled (leading _)" : "inactive"));
        return Ok(out);
    }
    if (a.size() == 3 && (a[1] == "add" || a[1] == "remove")) {
        bool on = a[1] == "add";
        if (a[2].find_first_of("/\\.") != std::string::npos) return Err("usage", "mod names are plain folder names under <game>\\Mods");
        if (on && GetFileAttributesA((GameRoot() + "\\Mods\\" + a[2]).c_str()) == INVALID_FILE_ATTRIBUTES) return Err("not_found", "no folder Mods\\" + a[2]);
        SetMod(pak, a[2], on);
        return Ok(Fmt("%s=%s", a[2].c_str(), IsRegistered(pak, a[2]) ? "active" : "inactive"));
    }
    if (a.size() == 2 && a[1] == "reload") {
        std::string out;
        std::string e = RunOnMain([&] { out = ExecOnMainThread("i_reload"); }, 60000);
        return e.empty() ? Ok("item definitions reloaded (i_reload)") : e;
    }
    return Err("usage", usage);
}

static void ModsPage(std::vector<menu::DynItem>& rows) {
    void* pak = Pak();
    if (!pak) { rows.push_back({"File system unavailable", "", nullptr}); return; }
    for (auto& f : FoldersOnDisk()) {
        std::string name = f;
        rows.push_back({name, IsRegistered(pak, name) ? "on" : "off", [name](int) {
            if (void* p = Pak()) { SetMod(p, name, !IsRegistered(p, name)); menu::Toast(name + (IsRegistered(p, name) ? " enabled" : " disabled")); }
        }});
    }
    if (rows.empty()) rows.push_back({"No folders in <game>\\Mods", "", nullptr});
    rows.push_back({"Reload item/weapon definitions", "", [](int) { ExecOnMainThread("i_reload"); menu::Toast("items reloaded"); }});
}

// Called from the bridge thread as soon as the DLL is loaded. Data the engine reads once during boot
// (the front-end navigation XML, for one) only sees a mod that is registered before that, so this does
// not wait for the main-thread dispatcher: it polls until CryPak exists and adds the folders directly.
// (AddMod only accepts folders under <game>\Mods: "Bin64/hfmod/data" was silently ignored, so the mod
// menu's own data - the TimeSplitters 2 main-menu button - is installed as Mods\hfmodmenu.)
void ModsRegisterEarly() {
    void* pak = nullptr;
    for (int i = 0; i < 3000 && !(pak = Pak()); i++) Sleep(10);
    if (!pak) return;
    DWORD code = 0;
    int n = 0;
    std::function<void()> f = [&] { for (auto& d : FoldersOnDisk()) if (d[0] != '_') { SetMod(pak, d, true); n++; } };
    bool ok = GuardedCall(f, &code);
    Log("mods (early): %d folder(s) registered, ok=%d", n, (int)ok);
}

void RegisterModCommands() {
    if (void* pak = Pak()) {
        int n = 0;
        for (auto& f : FoldersOnDisk())
            if (f[0] != '_') { SetMod(pak, f, true); n++; }
        Log("mods: %d folder(s) registered with CryPak", n);
    }
    RegisterCommand("mod",
        "mod list                  mod folders in <game>\\Mods and what CryPak has registered\n"
        "mod add|remove <name>     (de)register Mods\\<name> as a loose-file override root (ICryPak::AddMod)\n"
        "mod reload                re-read item/weapon definitions (i_reload)", CmdMod);
    menu::SetDynamicPage("Mods", ModsPage);
}

}  // namespace hfb
