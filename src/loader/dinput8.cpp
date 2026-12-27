// dinput8.dll proxy for Homefront: The Revolution. The game imports exactly one function from
// dinput8.dll (DirectInput8Create); Windows loads this copy from Bin64 first. On the game's first
// call we load the mod menu (hfmod\hfbridge.dll next to this file) and forward to the real DLL.
// Set the environment variable HF_NO_AUTOLOAD=1 to skip loading the menu (used by development launches).
#include <windows.h>
#include <string>

static HMODULE g_self = nullptr, g_real = nullptr;
static bool g_tried = false;

static void LoadMenu() {
    if (g_tried) return;
    g_tried = true;
    wchar_t skip[8];
    if (GetEnvironmentVariableW(L"HF_NO_AUTOLOAD", skip, 8)) return;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring p(path);
    p = p.substr(0, p.find_last_of(L'\\') + 1) + L"hfmod\\hfbridge.dll";
    LoadLibraryW(p.c_str());  // failure is silent: the game must still start without the menu
}

extern "C" HRESULT WINAPI ProxyDirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, LPVOID* out, LPUNKNOWN outer) {
    if (!g_real) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        g_real = LoadLibraryW((std::wstring(sys) + L"\\dinput8.dll").c_str());
    }
    LoadMenu();
    typedef HRESULT(WINAPI* Fn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    Fn fn = g_real ? (Fn)GetProcAddress(g_real, "DirectInput8Create") : nullptr;
    return fn ? fn(inst, version, iid, out, outer) : E_FAIL;
}
#pragma comment(linker, "/EXPORT:DirectInput8Create=ProxyDirectInput8Create")

// Marker so installers can tell this proxy from another mod's dinput8.dll.
extern "C" __declspec(dllexport) int HfModMenuLoader() { return 1; }

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_self = mod; DisableThreadLibraryCalls(mod); }
    return TRUE;
}
