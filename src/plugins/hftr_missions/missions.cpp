// Mission system (CMissionSystem, instance pointer at exe+261CD10, vtable exe+20851A0).
//   FindObjective(this, const char* "mission.objective")  exe+68C2C8  (CRC32 of the path -> hash map)
//   CMissionObjective: +0x10 const char* full path, +0x6C int status (eMOS_*: 0 Inactive,
//   1 WaitingForMissionStart, 2 Active, 3 Completed, 4 Failed, 5 Uninitialising)
// Objective paths are "<mission file name>.<objective name>" from libs/missionsystem/missions/*.xml;
// the list is generated into objectives_gen.h together with the English HUD text, the mission title and
// the first <Location> of each objective. Completing goes through the game's own script call
// MissionSystem.CompleteObjective(playerId, path), which activates the next objective.
#include <windows.h>
#include <cstring>
#include "bridge.h"
#include "engine.h"
#include "menu.h"
#include "objectives_gen.h"

namespace hfb {

static const uintptr_t kRva_pMissionSystem = 0x261CD10, kRva_MissionSystem_vtbl = 0x20851A0;
static const uintptr_t kRva_Mission_FindObjective = 0x68C2C8;
static const char* kStatus[] = {"inactive", "waiting", "active", "completed", "failed", "uninitialising"};

// Main thread.
static void* MissionSystem() {
    if (!g_buildOk) return nullptr;
    void* ms = *(void**)(g_base + kRva_pMissionSystem);
    uintptr_t vt = 0;
    if (!ms || !SafeRead((uintptr_t)ms, &vt, sizeof vt) || vt != g_base + kRva_MissionSystem_vtbl) return nullptr;
    return ms;
}

// Main thread. -1 when the objective does not exist in this level.
static int ObjectiveStatus(void* ms, const char* path) {
    char* obj = nullptr;
    DWORD code = 0;
    std::function<void()> f = [&] { obj = ((char* (*)(void*, const char*))(g_base + kRva_Mission_FindObjective))(ms, path); };
    if (!GuardedCall(f, &code) || !obj) return -1;
    int st = -1;
    return SafeRead((uintptr_t)obj + 0x6C, &st, sizeof st) && st >= 0 && st <= 5 ? st : -1;
}

// Main thread.
static std::vector<const ObjectiveDef*> ActiveObjectives() {
    std::vector<const ObjectiveDef*> v;
    if (void* ms = MissionSystem())
        for (const ObjectiveDef& o : kObjectives)
            if (ObjectiveStatus(ms, o.path) == 2) v.push_back(&o);
    return v;
}

static const ObjectiveDef* FindDef(const std::string& path) {
    for (const ObjectiveDef& o : kObjectives) if (path == o.path) return &o;
    return nullptr;
}

// Short label for menus and toasts: the HUD text when the game has one, else the internal name.
static std::string Title(const ObjectiveDef& o) {
    return *o.text ? o.text : std::string(strchr(o.path, '.') + 1);
}

// Main thread. Moves the player to the objective's first map location (from the mission file).
static std::string GoTo(const ObjectiveDef& o) {
    if (!o.hasPos) return "the game has no fixed location for this objective";
    std::string out;
    LuaRunOnMainThread(Fmt("if not g_localActor then return 0 end __hf_flypos = nil "
                           "g_localActor:SetWorldPos({x=%g,y=%g,z=%g}) return 1", o.x, o.y, o.z + 0.5f), out);
    return out == "1" ? "moved to: " + Title(o) : "not in a level";
}

// Main thread. Returns the text to show.
static std::string Complete(const std::string& path) {
    void* ms = MissionSystem();
    if (!ms) return "not in a level";
    if (ObjectiveStatus(ms, path.c_str()) != 2) return "that objective is not active";
    std::string out;
    LuaRunOnMainThread("MissionSystem.CompleteObjective(g_localActor.id, '" + path + "') return 1", out);
    const ObjectiveDef* d = FindDef(path);
    return "completed: " + (d ? Title(*d) : path);
}

// Main thread. Status of a story mission, from its objectives: completed when every existing objective
// is, active when one is active, otherwise not started.
static const char* StoryState(void* ms, const StoryMissionDef& m) {
    size_t n = strlen(m.mission);
    bool any = false, allDone = true;
    for (const ObjectiveDef& o : kObjectives) {
        if (strncmp(o.path, m.mission, n) || o.path[n] != '.') continue;
        int st = ObjectiveStatus(ms, o.path);
        if (st < 0) continue;
        any = true;
        if (st == 2) return "active";
        if (st != 3) allDone = false;
    }
    return !any ? "-" : allDone ? "done" : "";
}

// Main thread. The game's own skip (script MissionSystem.DoSkipTo -> CMissionSystem::SkipToObjective,
// exe+683FE0): everything before the objective is completed, with its rewards, and it becomes active.
// It only accepts an objective that has not started yet. The player is not moved.
static std::string SkipTo(const std::string& path) {
    void* ms = MissionSystem();
    if (!ms) return "not in a level";
    int st = ObjectiveStatus(ms, path.c_str());
    if (st < 0) return "that mission does not exist in this level";
    if (st != 0) return std::string("cannot skip there: it is already ") + kStatus[st];
    std::string out;
    LuaRunOnMainThread("MissionSystem.DoSkipTo('" + path + "') return 1", out);
    return ObjectiveStatus(ms, path.c_str()) == 2 ? "skipped ahead" : "the game did not accept the skip";
}

static std::string CmdMission(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "mission [list|story] | mission status|complete|goto|skipto <mission.objective>";
    std::string out, e;
    if (a.size() == 1 || (a.size() == 2 && a[1] == "list")) {
        e = RunOnMain([&] {
            if (!MissionSystem()) { out = "not in a level"; return; }
            for (const ObjectiveDef* o : ActiveObjectives())
                out += Fmt("%s\t%s\t%s\t%s\n", o->path, o->mission, o->text, o->hasPos ? Fmt("%.1f %.1f %.1f", o->x, o->y, o->z).c_str() : "-");
            if (out.empty()) out = "(no active objectives)"; else out.pop_back();
        });
    } else if (a.size() == 3 && a[1] == "goto") {
        const ObjectiveDef* d = FindDef(a[2]);
        if (!d) return Err("unknown", "no such objective");
        e = RunOnMain([&] { out = GoTo(*d); });
    } else if (a.size() == 2 && a[1] == "story") {
        e = RunOnMain([&] {
            void* ms = MissionSystem();
            if (!ms) { out = "not in a level"; return; }
            for (const StoryMissionDef& m : kStoryMissions) out += Fmt("%s\t%s\t%s\n", m.firstObjective, m.title, StoryState(ms, m));
            out.pop_back();
        });
    } else if (a.size() == 3 && a[1] == "skipto") {
        for (char c : a[2]) if (c == '\'' || c == '\\') return Err("usage", usage);
        e = RunOnMain([&] { out = SkipTo(a[2]); });
    } else if (a.size() == 3 && a[1] == "status") {
        e = RunOnMain([&] {
            void* ms = MissionSystem();
            int st = ms ? ObjectiveStatus(ms, a[2].c_str()) : -1;
            out = st < 0 ? "unknown objective (or not in a level)" : kStatus[st];
        });
    } else if (a.size() == 3 && a[1] == "complete") {
        for (char c : a[2]) if (c == '\'' || c == '\\') return Err("usage", usage);
        e = RunOnMain([&] { out = Complete(a[2]); });
    } else return Err("usage", usage);
    return e.empty() ? Ok(out) : e;
}

void RegisterMissionCommands() {
    RegisterCommand("mission", "mission [list|story]|status|complete|goto|skipto <path>   active objectives / story missions; complete, travel to or skip ahead to one", CmdMission);
    // One row per active objective; Enter completes it. This is real story progress and is saved.
    // Story missions in order; Enter skips ahead to a mission that has not started. Permanent progress.
    menu::SetDynamicPage("Skip to story mission", [](std::vector<menu::DynItem>& rows) {
        void* ms = MissionSystem();
        if (!ms) { rows.push_back({"(not in a level)", "", [](int) {}}); return; }
        int i = 0;
        for (const StoryMissionDef& m : kStoryMissions) {
            std::string path = m.firstObjective;
            rows.push_back({Fmt("%d. %s", ++i, *m.title ? m.title : m.mission), StoryState(ms, m), [path](int) { menu::Toast(SkipTo(path)); }});
        }
    });
    menu::SetDynamicPage("Missions", [](std::vector<menu::DynItem>& rows) {
        for (const ObjectiveDef* o : ActiveObjectives()) {
            std::string path = o->path, title = Title(*o);
            if (*o->mission) rows.push_back({std::string("- ") + o->mission + " -", "", [](int) {}});
            if (o->hasPos) rows.push_back({"Go to: " + title, "", [o](int) { menu::Toast(GoTo(*o)); }});
            rows.push_back({"Complete: " + title, "", [path](int) { menu::Toast(Complete(path)); }});
        }
        if (rows.empty()) rows.push_back({"(no active objectives)", "", [](int) {}});
    });
}

}  // namespace hfb
