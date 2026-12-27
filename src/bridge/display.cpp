// Quick display switches for the Graphics menu page: resolution presets and windowed / fullscreen.
// The renderer applies r_Width / r_Height over the following frames and writes the resulting client
// size back, which discards a second change made too early - so the two cvars are set about two
// seconds apart (same rule hfctl follows). The resolution entry only stores the choice while the
// player scrolls through it; it is applied when the cursor leaves the entry (or on Enter).
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include "bridge.h"
#include "menu.h"

namespace hfb {

static const int kModes[][2] = {{640, 360}, {854, 480}, {960, 540}, {1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}};
static const int kModeCount = sizeof kModes / sizeof *kModes;
static int g_pending = -1;              // main thread: chosen but not yet applied
static std::atomic<bool> g_applying(false);

// Main thread.
static int CVarIntMain(const char* name) {
    std::string v;
    return CVarGetOnMainThread(name, v) ? atoi(v.c_str()) : 0;
}
static int CurrentMode() {
    int w = CVarIntMain("r_Width"), h = CVarIntMain("r_Height");
    for (int i = 0; i < kModeCount; i++) if (kModes[i][0] == w && kModes[i][1] == h) return i;
    return -1;
}

static DWORD WINAPI ApplyThread(void* arg) {
    int i = (int)(intptr_t)arg;
    RunOnMain([i] { ReleaseWindowLock(); CVarSetOnMainThread("r_Height", std::to_string(kModes[i][1])); });
    Sleep(2000);
    RunOnMain([i] { CVarSetOnMainThread("r_Width", std::to_string(kModes[i][0])); });
    Sleep(1500);
    g_applying = false;
    return 0;
}

// Main thread. Returns "" or why nothing happened.
static std::string ApplyMode(int i) {
    if (i < 0 || i >= kModeCount) return "unknown resolution";
    if (i == CurrentMode()) return "";
    bool expect = false;
    if (!g_applying.compare_exchange_strong(expect, true)) return "still applying the previous change";
    if (!StartModuleThread(ApplyThread, (void*)(intptr_t)i)) g_applying = false;
    return "";
}

void RegisterDisplayMenu() {
    menu::AddCustomDeferred("Graphics", "Resolution (applies when you move on)", [] {
        int cur = CurrentMode();
        if (g_pending >= 0 && g_pending != cur) return Fmt("%dx%d *", kModes[g_pending][0], kModes[g_pending][1]);
        return Fmt("%dx%d", CVarIntMain("r_Width"), CVarIntMain("r_Height"));
    }, [](int dir) {
        int base = g_pending >= 0 ? g_pending : CurrentMode();
        if (dir == 0) {  // Enter: apply now
            if (g_pending >= 0) { std::string e = ApplyMode(g_pending); if (!e.empty()) menu::Toast(e); g_pending = -1; }
            return;
        }
        if (base < 0) base = dir > 0 ? -1 : kModeCount;  // custom size: step onto the nearest end
        int next = base + dir;
        g_pending = next < 0 ? 0 : next >= kModeCount ? kModeCount - 1 : next;
    }, [] {
        if (g_pending < 0) return;
        std::string e = ApplyMode(g_pending);
        if (!e.empty()) menu::Toast(e);
        g_pending = -1;
    });
    menu::AddCustom("Graphics", "Display mode", [] { return std::string(CVarIntMain("r_Fullscreen") ? "fullscreen" : "windowed"); },
                    [](int) {
                        ReleaseWindowLock();
                        CVarSetOnMainThread("r_Fullscreen", CVarIntMain("r_Fullscreen") ? "0" : "1");
                    });
}

void RegisterDisplayCommands() {
    RegisterCommand("display", "display [<W>x<H>|windowed|fullscreen]   show or switch resolution preset / display mode",
        [](const std::vector<std::string>& a, const std::string&) -> std::string {
            std::string out, err, e;
            if (a.size() == 2 && (a[1] == "windowed" || a[1] == "fullscreen")) {
                e = RunOnMain([&] { ReleaseWindowLock(); CVarSetOnMainThread("r_Fullscreen", a[1] == "fullscreen" ? "1" : "0"); });
            } else if (a.size() == 2) {
                int w = atoi(a[1].c_str()), h = a[1].find('x') == std::string::npos ? 0 : atoi(a[1].c_str() + a[1].find('x') + 1), m = -1;
                for (int i = 0; i < kModeCount; i++) if (kModes[i][0] == w && kModes[i][1] == h) m = i;
                if (m < 0) return Err("usage", "presets: 640x360 854x480 960x540 1280x720 1366x768 1600x900 1920x1080");
                e = RunOnMain([&] { err = ApplyMode(m); });
            } else if (a.size() != 1) return Err("usage", "display [<W>x<H>|windowed|fullscreen]");
            if (!e.empty()) return e;
            if (!err.empty()) return Err("busy", err);
            e = RunOnMain([&] { out = Fmt("size=%dx%d\nfullscreen=%d", CVarIntMain("r_Width"), CVarIntMain("r_Height"), CVarIntMain("r_Fullscreen")); });
            return e.empty() ? Ok(out) : e;
        });
}

}  // namespace hfb
