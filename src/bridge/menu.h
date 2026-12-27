// In-game mod menu model. The overlay draws it from the render thread; item callbacks always run
// on the game's main thread. Built-in pages and plugins use the same builders.
#pragma once
#include "hfb_api.h"
#include <functional>
#include <string>
#include <vector>

namespace hfb {
namespace menu {

// owner: 0 = built-in, otherwise a plugin id (used to remove a plugin's items on unload).
// Pages are created on first use and linked from "Main".
HFB_API void AddSubmenu(const std::string& page, const std::string& label, const std::string& targetPage, int owner = 0);
// Console command; its last output line is shown as a toast.
HFB_API void AddCommand(const std::string& page, const std::string& label, const std::string& consoleLine, int owner = 0);
// CVar cycling through fixed values (Enter/Right = next, Left = previous).
HFB_API void AddCVarCycle(const std::string& page, const std::string& label, const std::string& cvar,
                  const std::vector<std::string>& values, int owner = 0);
// Numeric cvar adjusted by step within [lo, hi] with Left/Right.
HFB_API void AddCVarStep(const std::string& page, const std::string& label, const std::string& cvar,
                 float step, float lo, float hi, int owner = 0);
// Generic item: getValue (optional) supplies the right-hand text, activate(dir) gets -1/0/+1.
HFB_API void AddCustom(const std::string& page, const std::string& label, std::function<std::string()> getValue,
               std::function<void(int dir)> activate, int owner = 0);
// Like AddCustom, plus onLeave: called on the main thread when the cursor moves off the item, the page is
// left or the menu closes (for settings that should only be applied once the choice is final).
HFB_API void AddCustomDeferred(const std::string& page, const std::string& label, std::function<std::string()> getValue,
                       std::function<void(int dir)> activate, std::function<void()> onLeave, int owner = 0);
// Page whose items are regenerated on the main thread about twice a second while it is open
// (e.g. a list of nearby entities). gen fills label/value/activate for each row.
struct DynItem { std::string label, value; std::function<void(int dir)> activate; };
HFB_API void SetDynamicPage(const std::string& page, std::function<void(std::vector<DynItem>&)> gen, int owner = 0);
HFB_API void RemoveOwner(int owner);

enum Key { kUp, kDown, kLeft, kRight, kEnter, kBack, kToggle };
HFB_API void Input(Key k);          // any thread
HFB_API void SetVisible(bool v);    // any thread
HFB_API bool Visible();
HFB_API void Toast(const std::string& text);
HFB_API std::string StateText();    // human/machine readable dump of the current page (for automation)

// Render-thread snapshot of what to draw.
struct Line { std::string label, value; bool selected, submenu; };
struct Snapshot { bool visible; std::string title, toast; std::vector<Line> lines; int cursor, total; };
HFB_API void GetSnapshot(Snapshot& out);
HFB_API void Tick();                // render thread, once per frame: schedules value refreshes

HFB_API void BuildDefault();

}  // namespace menu
}  // namespace hfb
