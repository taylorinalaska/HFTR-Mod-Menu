// Engine input integration (CBaseInput, gEnv+0x38, vtable exe+21A4380).
//  - registers a *console* event listener: those are dispatched first by SendEventToListeners
//    (exe+F9C000), so the mod menu sees keys before the game and can swallow them while it is open
//  - keeps a ring of recent events for reverse engineering (`input log`)
//  - injects key events through IInput::PostInputEvent, which works without window focus
#include <windows.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include "bridge.h"
#include "engine.h"
#include "menu.h"
#include "console.h"

namespace hfb {

// SInputEvent as laid out in this build (fields read by PostInputEvent / the dispatcher).
struct InputEvent {
    int deviceId;          // +0x00  0 keyboard, 1 mouse, 2 gamepad ... (EDeviceId)
    int state;             // +0x04  1 pressed, 2 released, 4 down, 8 changed, 0x10 UI
    void* reserved08;      // +0x08
    const char* keyName;   // +0x10
    int keyId;             // +0x18
    int field1C;           // +0x1C
    int field20;           // +0x20
    float value;           // +0x24
    void* pSymbol;         // +0x28
    unsigned char deviceIndex;  // +0x30
    unsigned char pad[7];
};

struct LoggedEvent { unsigned char raw[0x38]; char name[24]; DWORD tick; bool swallowed; };
static LoggedEvent g_log[64];
static std::atomic<unsigned> g_logCount(0);
static std::atomic<bool> g_listenerActive(false);
static void* g_input = nullptr;

static void* InputSystem() {
    if (!g_buildOk) return nullptr;
    void* in = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pInput);
    if (!in || *(uintptr_t*)in != g_base + eng::kRva_CBaseInput_vtbl) return nullptr;
    return in;
}

struct MenuListener {
    virtual ~MenuListener() {}
    virtual bool OnInputEvent(const InputEvent& ev) {
        bool swallow = false;
        const char* name = ev.keyName;
        char safe[24] = "";
        if (name) SafeRead((uintptr_t)name, safe, sizeof safe - 1);
        if (ev.deviceId == 0) {  // keyboard
            bool pressed = ev.state == 1;
            if (console::OnKey(safe, pressed, ev.state == 2)) swallow = true;
            else if (DispatchKeyHandlers(safe, pressed, ev.state == 2)) swallow = true;
            else if (pressed && (!strcmp(safe, "f2") || !strcmp(safe, "insert"))) {
                menu::Input(menu::kToggle);
                swallow = true;
            } else if (menu::Visible()) {
                if (pressed) {
                    if (!strcmp(safe, "up")) menu::Input(menu::kUp);
                    else if (!strcmp(safe, "down")) menu::Input(menu::kDown);
                    else if (!strcmp(safe, "left")) menu::Input(menu::kLeft);
                    else if (!strcmp(safe, "right")) menu::Input(menu::kRight);
                    else if (!strcmp(safe, "enter") || !strcmp(safe, "np_enter")) menu::Input(menu::kEnter);
                    else if (!strcmp(safe, "backspace") || !strcmp(safe, "escape")) menu::Input(menu::kBack);
                }
                // While the menu is open the game gets no key presses; releases still pass so that
                // keys held when the menu opened do not stay stuck.
                swallow = ev.state != 2;
            }
        }
        else if (ev.deviceId == 1 && safe[0] == 'm' && DispatchAxisHandlers(safe, ev.value)) swallow = true;  // mouse axes
        unsigned i = g_logCount.fetch_add(1) % 64;
        memcpy(g_log[i].raw, &ev, sizeof g_log[i].raw);
        memcpy(g_log[i].name, safe, sizeof safe);
        g_log[i].tick = GetTickCount();
        g_log[i].swallowed = swallow;
        return swallow;
    }
    virtual bool OnInputEventUI(const void*) { return false; }
    virtual int GetPriority() const { return 0; }
};
static MenuListener g_listener;

bool InputListenerActive() { return g_listenerActive; }

// Main thread. Posts one synthetic key event. Returns "" or an error message.
static std::string PostKey(void* in, const std::string& key, int state) {
    void* sym = eng::VCall<void*>(in, eng::kInput_GetSymbolByName, key.c_str());
    if (!sym) return "the input devices know no key named '" + key + "'";
    InputEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.keyId = *(int*)sym;
    const char* name = *(const char**)((char*)sym + eng::kSym_Name);
    ev.keyName = name;
    ev.deviceId = *(int*)((char*)sym + eng::kSym_DeviceId);
    ev.state = state;
    ev.value = state == 1 ? 1.0f : 0.0f;
    ev.pSymbol = sym;
    // mirror what a device does before posting (SInputSymbol::PressEvent): keep the symbol's own state in step
    *(int*)((char*)sym + eng::kSym_State) = state;
    *(float*)((char*)sym + eng::kSym_Value) = ev.value;
    eng::VCall<void>(in, eng::kInput_PostInputEvent, &ev, true);
    return "";
}

static std::string CmdInput(const std::vector<std::string>& a, const std::string&) {
    const char* usage = "input status | input log [n] | input key <name> [tap|press|release] | input symbol <name>";
    void* in = InputSystem();
    if (!in) return Err("no_input", "gEnv->pInput is unavailable or has an unexpected vtable");
    if (a.size() == 2 && a[1] == "status") {
        size_t devices = (*(uintptr_t*)((char*)in + 0xA8) - *(uintptr_t*)((char*)in + 0xA0)) / 8;
        return Ok(Fmt("input=0x%llX\nlistener=%d\nexclusive=0x%llX\nposting_enabled=%d\ndevices=%zu\nevents_seen=%u", (unsigned long long)(uintptr_t)in,
                      (int)g_listenerActive.load(), *(unsigned long long*)((char*)in + 0x60), (int)*((unsigned char*)in + 0x68), devices, g_logCount.load()));
    }
    if (a.size() >= 2 && a[1] == "log") {
        unsigned n = a.size() > 2 ? strtoul(a[2].c_str(), nullptr, 0) : 12, count = g_logCount;
        if (n > 64) n = 64;
        if (n > count) n = count;
        std::string out;
        for (unsigned k = count - n; k < count; k++) {
            const LoggedEvent& e = g_log[k % 64];
            const InputEvent* ev = (const InputEvent*)e.raw;
            out += Fmt("%-10s dev=%d state=%d keyId=%d value=%g sym=0x%llX swallowed=%d raw=", e.name, ev->deviceId, ev->state, ev->keyId, ev->value,
                       (unsigned long long)(uintptr_t)ev->pSymbol, (int)e.swallowed);
            for (int i = 0; i < 0x38; i++) out += Fmt("%02X", e.raw[i]);
            out += '\n';
        }
        if (!out.empty()) out.pop_back();
        return Ok(out);
    }
    if (a.size() == 3 && a[1] == "symbol") {
        void* sym = nullptr;
        std::string e = RunOnMain([&] { sym = eng::VCall<void*>(in, eng::kInput_GetSymbolByName, a[2].c_str()); });
        if (!e.empty()) return e;
        if (!sym) return Err("not_found", "no key named " + a[2]);
        std::string out = Fmt("symbol=0x%llX\nraw=", (unsigned long long)(uintptr_t)sym);
        unsigned char raw[0x48];
        if (SafeRead((uintptr_t)sym, raw, sizeof raw)) for (unsigned char b : raw) out += Fmt("%02X", b);
        return Ok(out);
    }
    if ((a.size() == 3 || a.size() == 4) && a[1] == "key") {
        std::string mode = a.size() == 4 ? a[3] : "tap", err;
        if (mode != "tap" && mode != "press" && mode != "release") return Err("usage", usage);
        std::string e = RunOnMain([&] { if (mode != "release") err = PostKey(in, a[2], 1); });
        if (!e.empty()) return e;
        if (!err.empty()) return Err("input", err);
        if (mode == "tap") Sleep(80);  // let at least one frame observe the key as held
        if (mode != "press") e = RunOnMain([&] { err = PostKey(in, a[2], 2); });
        if (!e.empty()) return e;
        return err.empty() ? Ok("posted " + a[2] + " " + mode) : Err("input", err);
    }
    return Err("usage", usage);
}

void RegisterInputCommands() {
    g_input = InputSystem();
    if (g_input) {
        std::string e = RunOnMain([] { eng::VCall<void>(g_input, eng::kInput_AddConsoleEventListener, (void*)&g_listener); });
        g_listenerActive = e.empty();
        Log("input listener %s", e.empty() ? "registered" : e.c_str());
    }
    RegisterCommand("input",
        "input status | log [n]    engine input system state / recent raw events (for RE)\n"
        "input key <name> [tap|press|release]   inject a key through IInput::PostInputEvent (no window focus needed)\n"
        "input symbol <name>       raw SInputSymbol of a key name (enter, escape, space, w, f2, ...)", CmdInput);
}

void InputShutdown() {
    if (!g_listenerActive) return;
    g_listenerActive = false;
    RunOnMain([] { if (void* in = InputSystem()) eng::VCall<void>(in, eng::kInput_RemoveConsoleEventListener, (void*)&g_listener); });
}

}  // namespace hfb
