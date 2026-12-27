// Sample plugin for the hfmod API: adds a "Sample plugin" menu page and an `sample` bridge verb.
#include <cstdio>
#include <cstring>
#include "hfmod.h"

static const HfApi* g_api = nullptr;
static int g_presses = 0;

static void OnPressed(void*) {
    char msg[64];
    snprintf(msg, sizeof msg, "sample action pressed %d time(s)", ++g_presses);
    g_api->menu_toast(msg);
    g_api->log(msg);
}

// `hfctl sample <cvar>` -> echoes the cvar's value; `hfctl sample` -> plugin facts.
static int OnCommand(const char* args, char* out, int cap, void*) {
    if (args && strncmp(args, "lua ", 4) == 0) {  // `hfctl sample lua <code>`: run Lua through the plugin API
        return g_api->lua_exec(args + 4, out, cap) ? 0 : 1;
    }
    if (args && *args) {
        char value[256];
        if (!g_api->cvar_get(args, value, sizeof value)) { snprintf(out, cap, "no such cvar: %s", args); return 1; }
        snprintf(out, cap, "%s=%s", args, value);
        return 0;
    }
    snprintf(out, cap, "sample plugin\napi_version=%u\nimage_base=0x%llX\npresses=%d", g_api->api_version,
             (unsigned long long)g_api->image_base(), g_presses);
    return 0;
}

extern "C" __declspec(dllexport) int HfPluginInit(const HfApi* api) {
    if (api->api_version != HFMOD_API_VERSION || api->struct_size < sizeof(HfApi)) return 1;
    g_api = api;
    static const char* const fov[] = {"55", "65", "75", "90"};
    api->menu_add_action("Sample plugin", "Press me", OnPressed, nullptr);
    api->menu_add_cvar_cycle("Sample plugin", "FOV preset", "cl_fov", fov, 4);
    api->menu_add_command("Sample plugin", "Print engine version", "version");
    api->register_command("sample", "sample [cvar]             sample plugin: facts, or echo a cvar", OnCommand, nullptr);
    api->log("sample plugin initialised");
    return 0;
}

extern "C" __declspec(dllexport) void HfPluginShutdown(void) {
    if (g_api) g_api->log("sample plugin shut down");
}
