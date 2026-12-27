// Native plugin loader: implements include/hfmod.h on top of the bridge and mod menu.
#include <windows.h>
#include <mutex>
#include "../../include/hfmod.h"
#include "bridge.h"
#include "menu.h"

namespace hfb {

struct Plugin {
    int id;
    std::wstring path;
    std::string name;
    HMODULE mod;
    std::vector<std::string> verbs;
};
static std::vector<Plugin> g_plugins;
static std::mutex g_plugMx;
static int g_nextId = 1;
static int g_loadingId = 0;  // owner id while a plugin's HfPluginInit runs (main thread)
// Patches made outside HfPluginInit cannot be attributed to a plugin; they get this owner and are
// reverted when any plugin unloads or the bridge detaches.
static const int kAnyPluginOwner = 1000000;
#define g_callerId (g_loadingId ? g_loadingId : kAnyPluginOwner)

static std::vector<std::string> g_pendingVerbs;  // commands registered directly (C++ modules) during init
int LoadingOwner() { return g_loadingId; }
void NoteOwnedCommand(const std::string& verb) { if (g_loadingId) g_pendingVerbs.push_back(verb); }

static void CopyOut(const std::string& s, char* out, int cap) {
    if (!out || cap <= 0) return;
    size_t n = s.size() < (size_t)cap - 1 ? s.size() : (size_t)cap - 1;
    memcpy(out, s.data(), n);
    out[n] = 0;
}

static void ApiLog(const char* m) { Log("[plugin] %s", m ? m : ""); }
static uintptr_t ApiBase() { return g_base; }
static int ApiBuildOk() { return g_buildOk ? 1 : 0; }
static int ApiCVarGet(const char* name, char* value, int cap) {
    std::string v;
    if (!name || !OnMainThread() || !CVarGetOnMainThread(name, v)) return 0;
    CopyOut(v, value, cap);
    return 1;
}
static int ApiCVarSet(const char* name, const char* value) {
    return name && value && OnMainThread() && CVarSetOnMainThread(name, value) ? 1 : 0;
}
static int ApiExec(const char* line, char* output, int cap) {
    if (!line || !OnMainThread() || !Console()) return 0;
    CopyOut(ExecOnMainThread(line), output, cap);
    return 1;
}
static void ApiMenuCommand(const char* page, const char* label, const char* line) {
    if (page && label && line) menu::AddCommand(page, label, line, g_loadingId);
}
static void ApiMenuCycle(const char* page, const char* label, const char* cvar, const char* const* values, int count) {
    if (!page || !label || !cvar || !values || count <= 0) return;
    std::vector<std::string> v;
    for (int i = 0; i < count; i++) v.push_back(values[i] ? values[i] : "");
    menu::AddCVarCycle(page, label, cvar, v, g_loadingId);
}
static void ApiMenuStep(const char* page, const char* label, const char* cvar, float step, float lo, float hi) {
    if (page && label && cvar) menu::AddCVarStep(page, label, cvar, step, lo, hi, g_loadingId);
}
static void ApiMenuAction(const char* page, const char* label, HfMenuActionFn fn, void* user) {
    if (page && label && fn) menu::AddCustom(page, label, nullptr, [fn, user](int) { fn(user); }, g_loadingId);
}
static void ApiToast(const char* text) { if (text) menu::Toast(text); }
static int ApiRegisterCommand(const char* verb, const char* help, HfCommandFn fn, void* user) {
    if (!verb || !*verb || !fn || !g_loadingId) return 0;
    std::string v = verb;
    if (HasCommand(v)) return 0;
    RegisterCommand(v, help && *help ? help : v, [fn, user](const std::vector<std::string>&, const std::string& line) {
        std::string reply;
        int rc = 0;
        std::string e = RunOnMain([&] {
            std::vector<char> buf(64 * 1024);
            rc = fn(Rest(line, 1).c_str(), buf.data(), (int)buf.size(), user);
            buf.back() = 0;
            reply = buf.data();
        });
        if (!e.empty()) return e;
        return rc == 0 ? Ok(reply) : Err("plugin", reply.empty() ? Fmt("plugin command failed (%d)", rc) : reply);
    });
    std::lock_guard<std::mutex> lock(g_plugMx);
    for (auto& p : g_plugins) if (p.id == g_loadingId) p.verbs.push_back(v);
    return 1;
}

static int ApiLuaExec(const char* code, char* out, int cap) {
    std::string r;
    if (!code || !OnMainThread()) { CopyOut("lua_exec must be called on the main thread", out, cap); return 0; }
    bool ok = LuaRunOnMainThread(code, r);
    CopyOut(r, out, cap);
    return ok ? 1 : 0;
}
static int ApiPatchBytes(const char* name, uintptr_t rva, const uint8_t* expected, const uint8_t* replacement, size_t n, char* err, int errcap) {
    if (!name || !expected || !replacement || !n) return 0;
    std::string e = PatchApply(name, rva, expected, replacement, n, g_callerId);
    CopyOut(e, err, errcap);
    return e.empty() ? 1 : 0;
}
static int ApiPatchRedirect(const char* name, uintptr_t rva, uintptr_t expectedTarget, void* fn, char* err, int errcap) {
    if (!name || !fn) return 0;
    std::string e = PatchRedirectCall(name, rva, expectedTarget, fn, g_callerId);
    CopyOut(e, err, errcap);
    return e.empty() ? 1 : 0;
}
static void ApiPatchRevert(const char* name) { if (name) PatchRevert(name); }

static const HfApi g_api = {
    HFMOD_API_VERSION, (uint32_t)sizeof(HfApi), ApiLog, ApiBase, ApiBuildOk, ApiCVarGet, ApiCVarSet, ApiExec,
    ApiMenuCommand, ApiMenuCycle, ApiMenuStep, ApiMenuAction, ApiToast, ApiRegisterCommand,
    ApiLuaExec, ApiPatchBytes, ApiPatchRedirect, ApiPatchRevert};

static std::wstring PluginDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring p(path);
    return p.substr(0, p.find_last_of(L'\\') + 1) + L"plugins";
}
static std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

static void UnloadPlugin(Plugin p) {  // by value: already removed from the list
    RunOnMain([&] {
        if (auto shut = (void (*)())GetProcAddress(p.mod, "HfPluginShutdown")) shut();
    });
    for (auto& v : p.verbs) UnregisterCommand(v);
    menu::RemoveOwner(p.id);
    RemoveKeyHandlers(p.id);  // also removes the module's mouse axis handlers
    PatchRevertOwner(p.id);
    PatchRevertOwner(kAnyPluginOwner);
    RunOnMain([] {});  // flush main-thread jobs that may still reference plugin code
    if (!WaitWorkerThreads(p.mod, 5000)) Log("warning: %s left worker threads running", p.name.c_str());
    FreeLibrary(p.mod);
    Log("plugin unloaded: %s", p.name.c_str());
}

static std::string LoadPlugin(const std::wstring& path) {
    std::string name = Narrow(path.substr(path.find_last_of(L'\\') + 1));
    {
        std::lock_guard<std::mutex> lock(g_plugMx);
        for (auto& p : g_plugins) if (_wcsicmp(p.path.c_str(), path.c_str()) == 0) return Err("already_loaded", name);
    }
    HMODULE mod = LoadLibraryW(path.c_str());
    if (!mod) return Err("load_failed", Fmt("%s: LoadLibrary error %lu", name.c_str(), GetLastError()));
    auto init = (int (*)(const HfApi*))GetProcAddress(mod, "HfPluginInit");
    if (!init) { FreeLibrary(mod); return Err("not_a_plugin", name + " does not export HfPluginInit"); }
    Plugin p{g_nextId++, path, name, mod, {}};
    { std::lock_guard<std::mutex> lock(g_plugMx); g_plugins.push_back(p); }
    int rc = -1;
    std::string e = RunOnMain([&] { g_loadingId = p.id; rc = init(&g_api); g_loadingId = 0; });
    {   // the list holds its own copy of p: record the directly registered verbs there
        std::lock_guard<std::mutex> lock(g_plugMx);
        for (auto& q : g_plugins) if (q.id == p.id) for (auto& v : g_pendingVerbs) q.verbs.push_back(v);
        g_pendingVerbs.clear();
    }
    if (!e.empty() || rc != 0) {
        Plugin dead;
        {
            std::lock_guard<std::mutex> lock(g_plugMx);
            for (size_t i = 0; i < g_plugins.size(); i++) if (g_plugins[i].id == p.id) { dead = g_plugins[i]; g_plugins.erase(g_plugins.begin() + i); break; }
        }
        for (auto& v : dead.verbs) UnregisterCommand(v);
        menu::RemoveOwner(p.id);
        FreeLibrary(mod);
        return !e.empty() ? e : Err("init_failed", Fmt("%s: HfPluginInit returned %d", name.c_str(), rc));
    }
    Log("plugin loaded: %s (id %d)", name.c_str(), p.id);
    return Ok(Fmt("loaded %s", name.c_str()));
}

static std::string LoadAll() {
    std::string out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((PluginDir() + L"\\*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return "no plugins found";
    do {
        std::string r = LoadPlugin(PluginDir() + L"\\" + fd.cFileName);
        out += (r.compare(0, 2, "ok") == 0 ? r.substr(3) : r) + "\n";
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!out.empty()) out.pop_back();
    return out;
}

static std::string CmdPlugin(const std::vector<std::string>& a, const std::string& line) {
    const char* usage = "plugin list | plugin load [file.dll] | plugin unload <name>";
    if (a.size() == 2 && a[1] == "list") {
        std::lock_guard<std::mutex> lock(g_plugMx);
        std::string out = Fmt("api_version=%d\ndirectory=%s", HFMOD_API_VERSION, Narrow(PluginDir()).c_str());
        for (auto& p : g_plugins) {
            out += Fmt("\n%d\t%s", p.id, p.name.c_str());
            for (auto& v : p.verbs) out += "\t" + v;
        }
        return Ok(out);
    }
    if (a.size() == 2 && a[1] == "load") return Ok(LoadAll());
    if (a.size() >= 3 && a[1] == "load") {
        std::string f = Rest(line, 2);
        std::wstring w(f.begin(), f.end());
        if (w.find(L'\\') == std::wstring::npos && w.find(L'/') == std::wstring::npos) w = PluginDir() + L"\\" + w;
        return LoadPlugin(w);
    }
    if (a.size() == 3 && a[1] == "unload") {
        Plugin p{};
        {
            std::lock_guard<std::mutex> lock(g_plugMx);
            for (size_t i = 0; i < g_plugins.size(); i++)
                if (_stricmp(g_plugins[i].name.c_str(), a[2].c_str()) == 0 || _stricmp((a[2] + ".dll").c_str(), g_plugins[i].name.c_str()) == 0) {
                    p = g_plugins[i]; g_plugins.erase(g_plugins.begin() + i); break;
                }
        }
        if (!p.mod) return Err("not_found", "no loaded plugin named " + a[2]);
        std::string name = p.name;
        UnloadPlugin(p);
        return Ok("unloaded " + name);
    }
    return Err("usage", usage);
}

void RegisterPluginCommands() {
    RegisterCommand("plugin",
        "plugin list               loaded native plugins (API v1, see include/hfmod.h)\n"
        "plugin load [file.dll]    load one plugin, or every DLL in the plugins folder\n"
        "plugin unload <name>      shut a plugin down and remove its menu items/commands", CmdPlugin);
    Log("plugins: %s", LoadAll().c_str());
}

void PluginsShutdown() {
    std::vector<Plugin> all;
    { std::lock_guard<std::mutex> lock(g_plugMx); all.swap(g_plugins); }
    for (auto& p : all) UnloadPlugin(p);
}

}  // namespace hfb
