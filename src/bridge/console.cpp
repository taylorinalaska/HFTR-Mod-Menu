// In-game console. The engine's own console still exists and draws (`ConsoleShow`), but this release
// build stubs out its input handlers (CXConsole's IInputEventListener vtable exe+2169F58 points both
// OnInputEvent and OnInputEventUI at `xor al,al; ret`), so nothing can be typed into it. This is our
// own: the overlay draws it, key events come from the engine input listener (input.cpp), and lines
// are executed through IConsole::ExecuteString with dev mode forced on, so cheat-flagged commands
// and cvars work. Tilde toggles it.
#include <windows.h>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include "bridge.h"
#include "engine.h"
#include "console.h"
#include "menu.h"

namespace hfb {
namespace console {

static std::mutex g_mx;
static std::atomic<bool> g_visible(false);
static std::string g_input;
static std::deque<std::string> g_lines;      // scrollback, newest last
static std::vector<std::string> g_history;
static int g_histPos = -1;                   // -1 = editing a new line
static int g_scroll = 0;                     // lines scrolled back from the newest
static bool g_shift = false;
static const size_t kMaxLines = 400;

bool Visible() { return g_visible; }
void SetVisible(bool v) { g_visible = v; }

static void AddLine(const std::string& s) {  // g_mx held
    std::string clean;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '$' && i + 1 < s.size()) { i++; continue; }  // CryEngine colour codes ($0..$9, $o)
        clean += (unsigned char)s[i] < 0x20 ? ' ' : s[i];
    }
    g_lines.push_back(clean);
    while (g_lines.size() > kMaxLines) g_lines.pop_front();
}

void Print(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_mx);
    size_t a = 0;
    while (a <= text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        if (b > a || b < text.size()) AddLine(text.substr(a, b - a));
        a = b + 1;
    }
    g_scroll = 0;
}

// Main thread: run a line with dev mode forced on for its duration.
static void Execute(const std::string& line) {
    if (line[0] == '#') {  // script mode: the rest of the line is Lua, run in the game's VM
        std::string out;
        DWORD code = 0;
        bool ran = false;
        std::function<void()> f = [&] { ran = LuaRunOnMainThread(line.substr(1), out); };
        if (!GuardedCall(f, &code)) out = Fmt("engine fault 0x%08lX while running that script", code);
        else if (!ran) out = "script error: " + out;
        Print(out.empty() ? "(no value)" : out);
        return;
    }
    void* sys = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pSystem);
    unsigned char* dev = sys && *(uintptr_t*)sys == g_base + eng::kRva_CSystem_vtbl ? (unsigned char*)sys + eng::kSys_bInDevMode : nullptr;
    unsigned char was = dev ? *dev : 0;
    if (dev) *dev = 1;
    std::string out;
    DWORD code = 0;
    std::function<void()> f = [&] { out = ExecOnMainThread(line); };
    bool ok = GuardedCall(f, &code);
    if (dev) *dev = was;
    Print(ok ? out : Fmt("engine fault 0x%08lX while running that line", code));
}

// Main thread: complete the word being typed against cvar and command names.
static void Complete(const std::string& prefix) {
    if (prefix.empty() || prefix.find(' ') != std::string::npos) return;
    std::vector<std::string> names = ConsoleNames(prefix);
    if (names.empty()) return;
    std::string common = names[0];
    for (auto& n : names) {
        size_t k = 0;
        while (k < common.size() && k < n.size() && tolower((unsigned char)common[k]) == tolower((unsigned char)n[k])) k++;
        common.resize(k);
    }
    if (names.size() > 1) {
        std::string row;
        size_t shown = 0;
        for (auto& n : names) {
            if (shown++ == 60) { row += Fmt("... (%zu more)", names.size() - 60); break; }
            if (row.size() + n.size() > 110) { Print(row); row.clear(); }
            row += n + "  ";
        }
        if (!row.empty()) Print(row);
    }
    std::lock_guard<std::mutex> lock(g_mx);
    if (g_input == prefix) g_input = names.size() == 1 ? names[0] + " " : common.size() > prefix.size() ? common : prefix;
}

// US-layout character for an engine key name; 0 when the key types nothing.
static char KeyChar(const char* n, bool shift) {
    if (!n[1]) {
        char c = n[0];
        if (c >= 'a' && c <= 'z') return shift ? (char)(c - 32) : c;
        if (c >= '0' && c <= '9') return shift ? ")!@#$%^&*("[c - '0'] : c;
    }
    static const struct { const char* name; char lo, hi; } map[] = {
        {"space", ' ', ' '}, {"minus", '-', '_'}, {"equals", '=', '+'}, {"period", '.', '>'}, {"comma", ',', '<'},
        {"slash", '/', '?'}, {"backslash", '\\', '|'}, {"semicolon", ';', ':'}, {"apostrophe", '\'', '"'},
        {"lbracket", '[', '{'}, {"rbracket", ']', '}'}, {"underline", '_', '_'}, {"colon", ':', ':'},
        {"np_0", '0', '0'}, {"np_1", '1', '1'}, {"np_2", '2', '2'}, {"np_3", '3', '3'}, {"np_4", '4', '4'}, {"np_5", '5', '5'},
        {"np_6", '6', '6'}, {"np_7", '7', '7'}, {"np_8", '8', '8'}, {"np_9", '9', '9'}, {"np_period", '.', '.'},
        {"np_subtract", '-', '-'}, {"np_add", '+', '+'}, {"np_multiply", '*', '*'}, {"np_divide", '/', '/'},
    };
    for (auto& m : map) if (!strcmp(n, m.name)) return shift ? m.hi : m.lo;
    return 0;
}

bool OnKey(const char* name, bool pressed, bool released) {
    if (!strcmp(name, "lshift") || !strcmp(name, "rshift")) { if (pressed) g_shift = true; else if (released) g_shift = false; }
    if (!strcmp(name, "tilde")) {
        if (pressed) g_visible = !g_visible;
        return true;
    }
    if (!g_visible) return false;
    if (!pressed) return !released;  // held/changed events are swallowed; releases pass so keys do not stick
    std::string run, complete;
    {
        std::lock_guard<std::mutex> lock(g_mx);
        if (!strcmp(name, "escape")) g_visible = false;
        else if (!strcmp(name, "enter") || !strcmp(name, "np_enter")) {
            if (!g_input.empty()) {
                run = g_input;
                if (g_history.empty() || g_history.back() != run) g_history.push_back(run);
                AddLine("> " + run);
                g_input.clear();
                g_histPos = -1;
                g_scroll = 0;
            }
        } else if (!strcmp(name, "backspace")) { if (!g_input.empty()) g_input.pop_back(); }
        else if (!strcmp(name, "tab")) complete = g_input;
        else if (!strcmp(name, "up")) {
            if (!g_history.empty()) { g_histPos = g_histPos < 0 ? (int)g_history.size() - 1 : g_histPos > 0 ? g_histPos - 1 : 0; g_input = g_history[g_histPos]; }
        } else if (!strcmp(name, "down")) {
            if (g_histPos >= 0) { g_histPos++; if (g_histPos >= (int)g_history.size()) { g_histPos = -1; g_input.clear(); } else g_input = g_history[g_histPos]; }
        } else if (!strcmp(name, "pgup")) g_scroll += 5;
        else if (!strcmp(name, "pgdn")) g_scroll = g_scroll > 5 ? g_scroll - 5 : 0;
        else if (char c = KeyChar(name, g_shift)) { if (g_input.size() < 240) g_input += c; }
        if (g_scroll > (int)g_lines.size()) g_scroll = (int)g_lines.size();
    }
    if (!run.empty()) PostToMain([run] { Execute(run); });
    if (!complete.empty()) PostToMain([complete] { Complete(complete); });
    return true;
}

void GetSnapshot(Snapshot& out, int rows) {
    std::lock_guard<std::mutex> lock(g_mx);
    out.visible = g_visible;
    out.lines.clear();
    if (!out.visible) return;
    out.input = g_input;
    int end = (int)g_lines.size() - g_scroll, begin = end - rows;
    if (begin < 0) begin = 0;
    for (int i = begin; i < end; i++) out.lines.push_back(g_lines[i]);
    out.scrolled = g_scroll > 0;
}

void Register() {
    Print("HF console: Tab completes, Up/Down history, PgUp/PgDn scroll, Esc closes.");
    Print("Cheat commands and cvars are enabled here. Try: i_giveammo, t_Scale 0.5");
    Print("A line starting with # runs as game script (Lua), e.g.  #g_localActor:GetWorldPos().z");
    menu::AddCustom("Main", "Console (~)", nullptr, [](int) { menu::SetVisible(false); g_visible = true; });
    RegisterCommand("console", "console [show|hide|type <text>|run <line>|state]   the in-game console (~ in game)",
        [](const std::vector<std::string>& a, const std::string& line) -> std::string {
            if (a.size() == 2 && a[1] == "show") g_visible = true;
            else if (a.size() == 2 && a[1] == "hide") g_visible = false;
            else if (a.size() >= 3 && a[1] == "run") {
                std::string l = Rest(line, 2);
                { std::lock_guard<std::mutex> lock(g_mx); AddLine("> " + l); }
                std::string e = RunOnMain([&] { Execute(l); });
                if (!e.empty()) return e;
            } else if (a.size() >= 3 && a[1] == "type") {
                std::lock_guard<std::mutex> lock(g_mx);
                g_input = Rest(line, 2);
            } else if (!(a.size() == 1 || (a.size() == 2 && a[1] == "state"))) return Err("usage", "console [show|hide|type <text>|run <line>|state]");
            std::lock_guard<std::mutex> lock(g_mx);
            std::string s = Fmt("visible=%d\ninput=%s\nlines=%zu", (int)g_visible.load(), g_input.c_str(), g_lines.size());
            for (size_t i = g_lines.size() > 12 ? g_lines.size() - 12 : 0; i < g_lines.size(); i++) s += "\n| " + g_lines[i];
            return Ok(s);
        });
}

}  // namespace console
}  // namespace hfb
