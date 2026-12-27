// Mod menu model: pages, items, navigation and value caching. No rendering here (see overlay.cpp).
#include <windows.h>
#include <atomic>
#include <cmath>
#include <mutex>
#include "bridge.h"
#include "engine.h"
#include "menu.h"

namespace hfb {
namespace menu {

struct Item {
    std::string label;
    std::string target;                       // submenu page name, empty otherwise
    std::function<std::string()> getValue;    // main thread
    std::function<void(int)> activate;        // main thread
    std::function<void()> onLeave;            // main thread, optional (see AddCustomDeferred)
    std::string cached;                       // last value text
    int owner = 0;
};
struct Page { std::string name; std::vector<Item> items; std::function<void(std::vector<DynItem>&)> gen; int genOwner = 0; };
struct Level { int page; int cursor; };

static std::recursive_mutex g_mx;
static std::vector<Page> g_pages;
static std::vector<Level> g_stack;
static std::atomic<bool> g_visible(false);
static std::atomic<bool> g_refreshPending(false);
static std::string g_toast;
static DWORD g_toastUntil = 0;
static int g_frame = 0;
static const int kRows = 13;

static int FindPage(const std::string& name) {
    for (size_t i = 0; i < g_pages.size(); i++) if (g_pages[i].name == name) return (int)i;
    return -1;
}
static int EnsurePage(const std::string& name, int owner) {
    int i = FindPage(name);
    if (i >= 0) return i;
    g_pages.push_back(Page{name, {}});
    i = (int)g_pages.size() - 1;
    if (name != "Main") {
        bool linked = false;
        for (auto& p : g_pages) for (auto& it : p.items) if (it.target == name) linked = true;
        if (!linked) {
            int m = EnsurePage("Main", 0);
            Item link; link.label = name; link.target = name; link.owner = owner;
            g_pages[m].items.push_back(link);
        }
    }
    return i;
}
static void AddItem(const std::string& page, Item it) {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    if (!it.owner) it.owner = LoadingOwner();  // registered from a module's HfPluginInit
    int p = EnsurePage(page, it.owner);
    if (!it.target.empty()) {
        EnsurePage(it.target, it.owner);
        for (auto& ex : g_pages[p].items) if (ex.target == it.target) { ex.label = it.label; return; }  // already auto-linked
    }
    g_pages[p].items.push_back(std::move(it));
}

void Toast(const std::string& text) {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    g_toast = text;
    for (char& c : g_toast) if ((unsigned char)c < 0x20) c = ' ';
    // strip CryEngine colour codes ($0..$9, $o)
    std::string clean;
    for (size_t i = 0; i < g_toast.size(); i++) {
        if (g_toast[i] == '$' && i + 1 < g_toast.size() && (isdigit((unsigned char)g_toast[i + 1]) || g_toast[i + 1] == 'o' || g_toast[i + 1] == 'O')) { i++; continue; }
        clean += g_toast[i];
    }
    g_toast = clean.substr(0, 60);
    g_toastUntil = GetTickCount() + 4000;
}

void AddSubmenu(const std::string& page, const std::string& label, const std::string& targetPage, int owner) {
    Item it; it.label = label; it.target = targetPage; it.owner = owner;
    AddItem(page, it);
}

void AddCommand(const std::string& page, const std::string& label, const std::string& consoleLine, int owner) {
    Item it; it.label = label; it.owner = owner;
    it.activate = [consoleLine](int) {
        std::string out = ExecCheatOnMainThread(consoleLine);  // many entries are cheat-flagged; work without Dev mode
        size_t nl = out.find_last_of('\n');
        std::string last = nl == std::string::npos ? out : out.substr(nl + 1);
        Toast(last.empty() ? "ran: " + consoleLine : last);
    };
    AddItem(page, it);
}

void AddCVarCycle(const std::string& page, const std::string& label, const std::string& cvar,
                  const std::vector<std::string>& values, int owner) {
    Item it; it.label = label; it.owner = owner;
    it.getValue = [cvar] { std::string v; return CVarGetOnMainThread(cvar, v) ? v : std::string("n/a"); };
    it.activate = [cvar, values](int dir) {
        std::string cur;
        if (!CVarGetOnMainThread(cvar, cur) || values.empty()) { Toast("cvar not available: " + cvar); return; }
        int idx = -1;
        for (size_t i = 0; i < values.size(); i++)
            if (values[i] == cur || (fabs(atof(values[i].c_str()) - atof(cur.c_str())) < 1e-6 && (isdigit((unsigned char)cur[0]) || cur[0] == '-'))) { idx = (int)i; break; }
        int n = (int)values.size();
        int next = idx < 0 ? 0 : ((idx + (dir < 0 ? -1 : 1)) % n + n) % n;
        CVarSetCheatOnMainThread(cvar, values[next]);
        std::string now;
        CVarGetOnMainThread(cvar, now);
        Toast(cvar + " = " + now);
    };
    AddItem(page, it);
}

void AddCVarStep(const std::string& page, const std::string& label, const std::string& cvar,
                 float step, float lo, float hi, int owner) {
    Item it; it.label = label; it.owner = owner;
    it.getValue = [cvar] { std::string v; return CVarGetOnMainThread(cvar, v) ? v : std::string("n/a"); };
    it.activate = [cvar, step, lo, hi](int dir) {
        std::string cur;
        if (!CVarGetOnMainThread(cvar, cur)) { Toast("cvar not available: " + cvar); return; }
        float v = (float)atof(cur.c_str()) + (dir < 0 ? -step : step);
        v = v < lo ? lo : v > hi ? hi : v;
        CVarSetCheatOnMainThread(cvar, Fmt("%g", v));
        std::string now;
        CVarGetOnMainThread(cvar, now);
        Toast(cvar + " = " + now);
    };
    AddItem(page, it);
}

void AddCustom(const std::string& page, const std::string& label, std::function<std::string()> getValue,
               std::function<void(int)> activate, int owner) {
    Item it; it.label = label; it.owner = owner; it.getValue = std::move(getValue); it.activate = std::move(activate);
    AddItem(page, it);
}

void AddCustomDeferred(const std::string& page, const std::string& label, std::function<std::string()> getValue,
                       std::function<void(int)> activate, std::function<void()> onLeave, int owner) {
    Item it; it.label = label; it.owner = owner; it.getValue = std::move(getValue); it.activate = std::move(activate);
    it.onLeave = std::move(onLeave);
    AddItem(page, it);
}

void SetDynamicPage(const std::string& page, std::function<void(std::vector<DynItem>&)> gen, int owner) {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    if (!owner) owner = LoadingOwner();
    int p = EnsurePage(page, owner);
    g_pages[p].gen = std::move(gen);
    g_pages[p].genOwner = owner;
}

void RemoveOwner(int owner) {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    for (auto& p : g_pages) if (p.gen && p.genOwner == owner && owner != 0) { p.gen = nullptr; p.items.clear(); }
    for (auto& p : g_pages)
        for (size_t i = p.items.size(); i-- > 0;)
            if (p.items[i].owner == owner) p.items.erase(p.items.begin() + i);
    g_stack.clear();  // page contents changed; restart at Main
}

static Level& Top() {
    if (g_stack.empty()) g_stack.push_back(Level{EnsurePage("Main", 0), 0});
    Level& l = g_stack.back();
    int n = (int)g_pages[l.page].items.size();
    if (l.cursor >= n) l.cursor = n ? n - 1 : 0;
    return l;
}

// Main thread: refresh cached values of the visible page.
static void RefreshValues() {
    std::vector<std::pair<int, std::function<std::string()>>> getters;
    int page;
    std::function<void(std::vector<DynItem>&)> gen;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        gen = g_pages[Top().page].gen;
    }
    if (gen) {  // dynamic page: rebuild its rows outside the lock, then swap them in
        std::vector<DynItem> dyn;
        gen(dyn);
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        Page& pg = g_pages[Top().page];
        if (pg.gen) {
            pg.items.clear();
            for (auto& d : dyn) {
                Item it; it.label = d.label; it.cached = d.value; it.activate = d.activate; it.owner = pg.genOwner;
                pg.items.push_back(std::move(it));
            }
        }
        g_refreshPending = false;
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        page = Top().page;
        auto& items = g_pages[page].items;
        for (size_t i = 0; i < items.size(); i++) if (items[i].getValue) getters.push_back({(int)i, items[i].getValue});
    }
    std::vector<std::pair<int, std::string>> vals;
    for (auto& g : getters) vals.push_back({g.first, g.second()});
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    if (page < (int)g_pages.size())
        for (auto& v : vals) if (v.first < (int)g_pages[page].items.size()) g_pages[page].items[v.first].cached = v.second;
    g_refreshPending = false;
}
static void ScheduleRefresh() {
    bool expect = false;
    if (g_refreshPending.compare_exchange_strong(expect, true)) PostToMain(RefreshValues);
}

// The item under the cursor is being left (cursor move, page change, menu closed).
static void LeaveCurrent() {
    std::function<void()> leave;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        if (g_stack.empty()) return;
        Level& l = g_stack.back();
        auto& items = g_pages[l.page].items;
        if (l.cursor >= 0 && l.cursor < (int)items.size()) leave = items[l.cursor].onLeave;
    }
    if (leave) PostToMain([leave] { leave(); RefreshValues(); });
}

void SetVisible(bool v) {
    if (!v && g_visible) LeaveCurrent();
    g_visible = v;
    if (v) ScheduleRefresh();
}
bool Visible() { return g_visible; }

void Input(Key k) {
    if (k == kToggle) { SetVisible(!g_visible); return; }
    if (!g_visible) return;
    std::function<void(int)> act;
    int dir = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mx);
        Level& l = Top();
        auto& items = g_pages[l.page].items;
        int n = (int)items.size();
        if (k == kUp && n) { LeaveCurrent(); l.cursor = (l.cursor + n - 1) % n; }
        else if (k == kDown && n) { LeaveCurrent(); l.cursor = (l.cursor + 1) % n; }
        else if (k == kBack || (k == kLeft && n && !items[l.cursor].activate)) {
            LeaveCurrent();
            if (g_stack.size() > 1) g_stack.pop_back(); else g_visible = false;
        } else if (n && (k == kEnter || k == kRight || k == kLeft)) {
            Item& it = items[l.cursor];
            if (!it.target.empty()) { if (k != kLeft) g_stack.push_back(Level{EnsurePage(it.target, 0), 0}); }
            else if (it.activate) { act = it.activate; dir = k == kLeft ? -1 : k == kRight ? 1 : 0; }
        }
    }
    if (act) PostToMain([act, dir] { act(dir); RefreshValues(); });
    else ScheduleRefresh();
}

void Tick() {
    if (g_visible && (++g_frame % 30) == 0) ScheduleRefresh();
}

void GetSnapshot(Snapshot& out) {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    out.visible = g_visible;
    out.lines.clear();
    out.toast = GetTickCount() < g_toastUntil ? g_toast : "";
    if (!out.visible) return;
    Level& l = Top();
    auto& items = g_pages[l.page].items;
    out.title = g_pages[l.page].name;
    out.cursor = l.cursor;
    out.total = (int)items.size();
    int first = l.cursor - kRows / 2;
    if (first > out.total - kRows) first = out.total - kRows;
    if (first < 0) first = 0;
    for (int i = first; i < out.total && i < first + kRows; i++)
        out.lines.push_back(Line{items[i].label, items[i].cached, i == l.cursor, !items[i].target.empty()});
}

std::string StateText() {
    std::lock_guard<std::recursive_mutex> lock(g_mx);
    Level& l = Top();
    std::string s = Fmt("visible=%d\npage=%s\ndepth=%d\ncursor=%d\n", (int)g_visible.load(), g_pages[l.page].name.c_str(), (int)g_stack.size(), l.cursor);
    auto& items = g_pages[l.page].items;
    for (size_t i = 0; i < items.size(); i++)
        s += Fmt("%c %s%s%s%s\n", (int)i == l.cursor ? '>' : ' ', items[i].label.c_str(), items[i].target.empty() ? "" : " >",
                 items[i].cached.empty() ? "" : " = ", items[i].cached.c_str());
    if (GetTickCount() < g_toastUntil) s += "toast=" + g_toast + "\n";
    s.pop_back();
    return s;
}

// ---- built-in content: only cvars/commands confirmed present in this build (docs/data) -------
static bool DevMode(int set) {  // set: -1 query, 0/1 write. Main thread.
    void* sys = g_buildOk ? *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pSystem) : nullptr;
    if (!sys || *(uintptr_t*)sys != g_base + eng::kRva_CSystem_vtbl) return false;
    unsigned char* f = (unsigned char*)sys + eng::kSys_bInDevMode;
    if (set >= 0) *f = (unsigned char)set;
    return *f != 0;
}

void BuildDefault() {
    const std::vector<std::string> onoff = {"0", "1"};
    AddCustom("Main", "Dev mode (enables cheats)", [] { return std::string(DevMode(-1) ? "on" : "off"); },
              [](int) { Toast(DevMode(DevMode(-1) ? 0 : 1) ? "dev mode on" : "dev mode off"); });

    AddCustom("Cheats", "AI ignores player", [] { return std::string(AiIgnoresPlayer() ? "on" : "off"); },
              [](int) { SetAiIgnoresPlayer(!AiIgnoresPlayer()); Toast(AiIgnoresPlayer() ? "enemies ignore you" : "enemies see you again"); });
    // The pl_movement.*WithoutNanosuit cvars are Crysis 2 leftovers this game never reads.
    AddCustom("Cheats", "Walk speed", [] { return Fmt("x%.2f", PlayerWalkFactor()); }, [](int dir) {
        float f = PlayerWalkFactor() + (dir < 0 ? -0.25f : 0.25f);
        if (f < 0.25f) f = 0.25f; if (f > 5.0f) f = 5.0f;
        SetPlayerSpeedFactors(f, PlayerSprintFactor());
    });
    AddCustom("Cheats", "Sprint speed", [] { return Fmt("x%.2f", PlayerSprintFactor()); }, [](int dir) {
        float f = PlayerSprintFactor() + (dir < 0 ? -0.25f : 0.25f);
        if (f < 0.25f) f = 0.25f; if (f > 5.0f) f = 5.0f;
        SetPlayerSpeedFactors(PlayerWalkFactor(), f);
    });
    AddCommand("Cheats", "Revive player", "revive");
    AddCommand("Cheats", "Kill player", "kill");

    AddCVarStep("World", "Time of day (hours)", "e_TimeOfDay", 1.0f, 0.0f, 24.0f);
    AddCVarStep("World", "Time of day speed", "e_TimeOfDaySpeed", 0.5f, 0.0f, 50.0f);
    AddCVarStep("World", "Game time scale", "t_Scale", 0.25f, 0.25f, 4.0f);
    AddCVarCycle("World", "AI system update", "ai_SystemUpdate", onoff);
    AddCVarStep("World", "Field of view", "cl_fov", 5.0f, 40.0f, 120.0f);

    AddCVarCycle("Debug", "Display info", "r_DisplayInfo", {"0", "1", "2", "3"});
    AddCVarCycle("Debug", "Hide HUD", "hud_hide", onoff);
    AddCVarCycle("Debug", "Render stats", "r_Stats", {"0", "1", "3", "6", "15"});
    AddCVarCycle("Debug", "Frame profiler", "profile", {"0", "1", "2", "3"});
    AddCVarCycle("Debug", "Wireframe", "r_wireframe", {"0", "1", "2"});
    AddCVarCycle("Debug", "AI debug draw", "ai_DebugDraw", {"-1", "0", "1"});
    AddCVarCycle("Debug", "3D engine debug draw", "e_DebugDraw", {"0", "1", "2", "3", "4", "5"});
    AddCVarCycle("Debug", "Streaming debug", "sys_streaming_debug", {"0", "1", "2", "3"});
    AddCVarCycle("Debug", "Log verbosity", "log_Verbosity", {"0", "1", "2", "3", "4"});

    RegisterDisplayMenu();
    AddCVarCycle("Graphics", "Supersampling", "r_Supersampling", {"1", "2"});
    AddCVarCycle("Graphics", "VSync", "r_VSync", onoff);
    AddCVarCycle("Graphics", "Max FPS", "sys_MaxFPS", {"0", "30", "60", "90", "120"});
    AddCVarCycle("Graphics", "Motion blur", "r_MotionBlur", {"0", "1", "2"});
    AddCVarCycle("Graphics", "Depth of field", "r_DepthOfField", {"0", "1", "2"});
    AddCVarCycle("Graphics", "SSAO", "r_SSAO", onoff);
    AddCVarCycle("Graphics", "Shadows", "e_Shadows", {"0", "1", "2"});
    AddCVarCycle("Graphics", "Post-processing", "r_PostProcessEffects", onoff);
    AddCVarCycle("Graphics", "Fog", "e_Fog", onoff);
    AddCVarCycle("Graphics", "Particles", "e_Particles", onoff);
    AddCVarCycle("Graphics", "Vegetation", "e_Vegetation", onoff);
    AddCVarStep("Graphics", "View distance ratio", "e_ViewDistRatio", 5.0f, 5.0f, 200.0f);
    AddCVarStep("Graphics", "LOD ratio", "e_LodRatio", 1.0f, 1.0f, 40.0f);
}

}  // namespace menu
}  // namespace hfb
