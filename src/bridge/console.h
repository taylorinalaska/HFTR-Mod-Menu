// In-game console (console.cpp): state, key handling and a render snapshot for the overlay.
#pragma once
#include "hfb_api.h"
#include <string>
#include <vector>

namespace hfb {
namespace console {

HFB_API bool Visible();
HFB_API void SetVisible(bool v);
HFB_API void Print(const std::string& text);                          // any thread; may contain newlines
HFB_API bool OnKey(const char* name, bool pressed, bool released);     // input listener; true = swallow the key
struct Snapshot { bool visible, scrolled; std::string input; std::vector<std::string> lines; };
HFB_API void GetSnapshot(Snapshot& out, int rows);                     // render thread
HFB_API void Register();

}  // namespace console

// bridge.cpp, main thread: cvar and console command names starting with prefix (case-insensitive), sorted.
HFB_API std::vector<std::string> ConsoleNames(const std::string& prefix);

}  // namespace hfb
