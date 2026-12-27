// Lua access: runs code inside the game's own Lua 5.1 VM (statically linked, lua_Number = float)
// through CScriptSystem's lua_State and the recovered C API. See kb/manual.tsv for the addresses.
#include <cstdio>
#include <cstring>
#include <windows.h>
#include "bridge.h"
#include "engine.h"

namespace hfb {

namespace lua {
typedef void State;
template <typename F> static F Fn(uintptr_t rva) { return (F)(g_base + rva); }
static int gettop(State* L) { return Fn<int (*)(State*)>(eng::kLua_gettop)(L); }
static void settop(State* L, int i) { Fn<void (*)(State*, int)>(eng::kLua_settop)(L, i); }
static void pushvalue(State* L, int i) { Fn<void (*)(State*, int)>(eng::kLua_pushvalue)(L, i); }
static int type(State* L, int i) { return Fn<int (*)(State*, int)>(eng::kLua_type)(L, i); }
static const char* tolstring(State* L, int i, size_t* n) { return Fn<const char* (*)(State*, int, size_t*)>(eng::kLua_tolstring)(L, i, n); }
static void getfield(State* L, int i, const char* k) { Fn<void (*)(State*, int, const char*)>(eng::kLua_getfield)(L, i, k); }
static int pcall(State* L, int na, int nr, int ef) { return Fn<int (*)(State*, int, int, int)>(eng::kLua_pcall)(L, na, nr, ef); }
static int loadbuffer(State* L, const char* b, size_t n, const char* name) { return Fn<int (*)(State*, const char*, size_t, const char*)>(eng::kLuaL_loadbuffer)(L, b, n, name); }
static void* touserdata(State* L, int i) { return Fn<void* (*)(State*, int)>(eng::kLua_touserdata)(L, i); }
static size_t objlen(State* L, int i) { return Fn<size_t (*)(State*, int)>(eng::kLua_objlen)(L, i); }
static const char* getupvalue(State* L, int f, int n) { return Fn<const char* (*)(State*, int, int)>(eng::kLua_getupvalue)(L, f, n); }
static void pushstring(State* L, const char* s) { Fn<void (*)(State*, const char*)>(eng::kLua_pushstring)(L, s); }
static void pushnil(State* L) { Fn<void (*)(State*)>(eng::kLua_pushnil)(L); }
static void pushcclosure(State* L, int (*f)(State*), int n) { Fn<void (*)(State*, int (*)(State*), int)>(eng::kLua_pushcclosure)(L, f, n); }
static void setfield(State* L, int i, const char* k) { Fn<void (*)(State*, int, const char*)>(eng::kLua_setfield)(L, i, k); }
const int GLOBALSINDEX = -10002;
const int MULTRET = -1;
}  // namespace lua

static void* LuaState() {
    if (!g_buildOk) return nullptr;
    void* ss = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pScriptSystem);
    if (!ss || *(uintptr_t*)ss != g_base + eng::kRva_CScriptSystem_vtbl) return nullptr;
    return *(void**)((char*)ss + eng::kSS_LuaState);
}

// Converts the value at idx with the VM's own tostring(); leaves the stack unchanged.
static std::string ToText(void* L, int idx) {
    int top = lua::gettop(L);
    if (idx < 0) idx = top + idx + 1;
    std::string out;
    lua::getfield(L, lua::GLOBALSINDEX, "tostring");
    lua::pushvalue(L, idx);
    if (lua::pcall(L, 1, 1, 0) == 0) {
        size_t n = 0;
        const char* s = lua::tolstring(L, -1, &n);
        if (s) out.assign(s, n);
    } else {
        out = "<tostring failed>";
    }
    lua::settop(L, top);
    return out;
}

static void InstallHelpers(void* L);

// Main thread. Runs a chunk; results (or the error message) are returned as text, one per line.
bool LuaRunOnMainThread(const std::string& code, std::string& out) {
    void* L = LuaState();
    if (!L) { out = "script system unavailable"; return false; }
    InstallHelpers(L);
    int top = lua::gettop(L);
    // Try the chunk as an expression first so `lua 1+1` and `lua System.GetFrameID()` print values.
    std::string expr = "return " + code;
    if (lua::loadbuffer(L, expr.data(), expr.size(), "=hfctl") != 0) {
        lua::settop(L, top);
        if (lua::loadbuffer(L, code.data(), code.size(), "=hfctl") != 0) {
            out = ToText(L, -1);
            lua::settop(L, top);
            return false;
        }
    }
    bool ok = lua::pcall(L, 0, lua::MULTRET, 0) == 0;
    int n = lua::gettop(L) - top;
    out.clear();
    for (int i = 1; i <= n; i++) {
        if (i > 1) out += '\n';
        out += ToText(L, top + i);
    }
    lua::settop(L, top);
    return ok;
}

// __hf_bindinfo(f): for a native script-bind closure, describes upvalue 1 -- the userdata block
// CScriptTable::AddFunction attaches to it. Returns "size|q0 q1 q2 q3|text" where qN are the first
// qwords (image pointers as exe+RVA) and text is the printable tail (the bind's signature string).
static int BindInfo(void* L) {
    std::string r;
    if (lua::type(L, 1) == 6 && lua::getupvalue(L, 1, 1)) {
        if (lua::type(L, -1) == 7) {
            const unsigned char* p = (const unsigned char*)lua::touserdata(L, -1);
            size_t n = lua::objlen(L, -1);
            auto nt = (IMAGE_NT_HEADERS64*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
            uintptr_t end = g_base + nt->OptionalHeader.SizeOfImage;
            r = Fmt("%zu|", n);
            for (size_t i = 0; i + 8 <= n && i < 40; i += 4) {  // 4-byte stride: the data buffer is packed after an int
                uintptr_t v;
                memcpy(&v, p + i, 8);
                if (v >= g_base && v < end) r += Fmt("+%zu:exe+%llX ", i, (unsigned long long)(v - g_base));
            }
            r += "|";
            size_t tail = n;
            while (tail > 0 && (p[tail - 1] == 0 || (p[tail - 1] >= 0x20 && p[tail - 1] < 0x7f))) tail--;
            for (size_t i = tail; i < n; i++) if (p[i]) r += (char)p[i];
        } else {
            r = "upvalue-not-userdata";
        }
    }
    lua::pushstring(L, r.c_str());
    return 1;
}

static bool g_helpersInstalled = false;
static void InstallHelpers(void* L) {  // main thread
    if (g_helpersInstalled) return;
    lua::pushcclosure(L, BindInfo, 0);
    lua::setfield(L, lua::GLOBALSINDEX, "__hf_bindinfo");
    g_helpersInstalled = true;
}
void LuaShutdown() {  // the VM must not keep pointers into this module after it unloads
    if (!g_helpersInstalled) return;
    RunOnMain([] {
        if (void* L = LuaState()) { lua::pushnil(L); lua::setfield(L, lua::GLOBALSINDEX, "__hf_bindinfo"); }
    });
    g_helpersInstalled = false;
}

static std::string CmdLua(const std::vector<std::string>& a, const std::string& line) {
    if (!LuaState()) return Err("no_script_system", "gEnv->pScriptSystem is unavailable or has an unexpected vtable");
    std::string code = Rest(line, 1);
    if (a.size() >= 3 && a[1] == "@file") {  // lua @file <path>: run a script file from disk
        std::string path = Rest(line, 2);
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) return Err("io", "cannot open " + path);
        code.clear();
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) code.append(buf, n);
        fclose(f);
    }
    if (code.empty()) return Err("usage", "lua <code> | lua @file <path>");
    std::string out;
    bool ok = false;
    std::string e = RunOnMain([&] { ok = LuaRunOnMainThread(code, out); }, 30000);
    if (!e.empty()) return e;
    if (!ok) { for (char& c : out) if (c == '\n') c = ' '; return Err("lua", out); }
    return Ok(out);
}

void RegisterLuaCommands() {
    RegisterCommand("lua",
        "lua <code>                run Lua in the game's VM; expression values / return values are printed\n"
        "lua @file <path>          run a Lua file from disk", CmdLua);
}

}  // namespace hfb
