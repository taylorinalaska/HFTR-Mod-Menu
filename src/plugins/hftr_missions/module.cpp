// HFTR Mod Menu module: missions (active objectives, travel, completion, story skip) and the KPA
// headquarters controls (alert / call off investigations).
#include <windows.h>
#include "bridge.h"

namespace hfb {
void RegisterMissionCommands();  // missions.cpp
void RegisterWorldCommands();    // world.cpp
}

extern "C" __declspec(dllexport) int HfPluginInit(const void*) {
    hfb::RegisterMissionCommands();
    hfb::RegisterWorldCommands();
    return 0;
}
extern "C" __declspec(dllexport) void HfPluginShutdown() {}
