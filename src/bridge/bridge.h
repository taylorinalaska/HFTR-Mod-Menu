// Internal interface shared by the bridge's translation units.
#pragma once
#include "hfb_api.h"
#include <windows.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hfb {

extern HFB_API HMODULE g_self;
extern HFB_API uintptr_t g_base;   // game image base
extern HFB_API bool g_buildOk;     // executable matches the build engine.h was verified against
extern HFB_API HWND g_hwnd;        // game window (owned by the engine's main thread)

HFB_API void Log(const char* fmt, ...);
HFB_API std::string Fmt(const char* fmt, ...);

// Protocol replies.
HFB_API std::string Ok(const std::string& body = "");
HFB_API std::string Err(const char* code, const std::string& msg);

// Runs f with an SEH guard; returns false and the exception code if it faulted.
HFB_API bool GuardedCall(const std::function<void()>& f, DWORD* code);

// Runs fn on the game's main thread and waits. Returns "" on success, else an error reply.
HFB_API std::string RunOnMain(std::function<void()> fn, DWORD timeoutMs = 15000);
// Queues fn for the main thread without waiting (safe to call from the render thread).
HFB_API void PostToMain(std::function<void()> fn);
HFB_API bool OnMainThread();

// Fault-free reads of our own address space.
HFB_API bool SafeRead(uintptr_t addr, void* out, size_t n);
HFB_API std::string StrPreview(uintptr_t p, size_t maxLen = 96);

HFB_API std::vector<std::string> Split(const std::string& s);
HFB_API std::string Rest(const std::string& s, int skipWords);

// Engine objects, validated by vtable; null when unavailable.
HFB_API void* Console();
HFB_API std::string NeedConsole(void*& con);  // "" on success, else an error reply

// Command registry: every bridge verb (built-in or plugin) lives here.
typedef std::function<std::string(const std::vector<std::string>& args, const std::string& line)> CommandFn;
HFB_API void RegisterCommand(const std::string& verb, const std::string& help, CommandFn fn);
HFB_API void UnregisterCommand(const std::string& verb);
HFB_API bool HasCommand(const std::string& verb);
HFB_API std::string Dispatch(const std::string& line);  // callable from any thread except the main thread
HFB_API std::string HelpText();

// Console helpers used by the overlay and plugins. Main thread only.
HFB_API std::string ExecOnMainThread(const std::string& cmd);          // returns captured console output
HFB_API bool CVarGetOnMainThread(const std::string& name, std::string& value);
HFB_API bool CVarSetOnMainThread(const std::string& name, const std::string& value);

// Subsystems.
HFB_API void RegisterEntityCommands();
HFB_API void RegisterEntityMenu();
HFB_API void RegisterPakCommands();
HFB_API void RegisterLuaCommands();
HFB_API bool LuaRunOnMainThread(const std::string& code, std::string& out);
HFB_API void RegisterOverlayCommands();
HFB_API void RegisterPluginCommands();
HFB_API void OverlayShutdown();
HFB_API void LuaShutdown();
HFB_API void RegisterPatchCommands();
HFB_API void RegisterDisplayMenu();   // display.cpp: resolution and fullscreen entries on the Graphics page
HFB_API void RegisterDisplayCommands();
HFB_API void ReleaseWindowLock();    // bridge.cpp: drop a `winlock` (the user picked a size themselves)
HFB_API void RegisterModCommands();
HFB_API void ModsRegisterEarly();
HFB_API void RegisterProfCommands();
HFB_API void ProfShutdown();
HFB_API void RegisterInputCommands();
HFB_API void InputShutdown();
HFB_API bool InputListenerActive();
HFB_API void RegisterWeaponCommands();
HFB_API void WeaponShutdown();
HFB_API void PatchShutdown();
// Code patches (patch.cpp). All return "" on success or an error message; owner 0 = built-in.
HFB_API std::string PatchApply(const std::string& name, uintptr_t rva, const unsigned char* expected, const unsigned char* replacement, size_t n, int owner);
HFB_API std::string PatchRedirectCall(const std::string& name, uintptr_t rva, uintptr_t expectedTargetRva, void* fn, int owner);
HFB_API std::string PatchReplaceWithCall(const std::string& name, uintptr_t rva, const unsigned char* expected, size_t len, void* fn, int owner);
HFB_API void PatchRevert(const std::string& name);
HFB_API void PatchRevertOwner(int owner);
HFB_API bool PatchActive(const std::string& name);
HFB_API void PluginsShutdown();

// ---- services for feature modules (services.cpp, entity.cpp, plugins.cpp) ---------------------
// Owner id of the module whose HfPluginInit is running (0 otherwise). Menu items, commands and key
// handlers registered meanwhile are removed again when that module unloads.
HFB_API int LoadingOwner();
HFB_API void NoteOwnedCommand(const std::string& verb);
// The client actor / its entity; null outside a level. Main thread.
HFB_API void* ClientActor();
HFB_API void* ClientActorEntity();
// Player damage blocking through the CPlayer::SetHealth hook. Each feature uses its own bit; while any
// bit is set (or a grace period runs) every health decrease of the local player is dropped.
enum { kDamageBlock_God = 1, kDamageBlock_Fly = 2 };
HFB_API std::string BlockPlayerDamage(unsigned bit, bool on);   // "" or why the hook could not be installed
HFB_API void BlockPlayerDamageFor(DWORD ms);
HFB_API unsigned BlockedPlayerHits();
HFB_API void RestorePlayerHealth();                              // main thread: set health to maximum
// Console line with dev mode forced on for its duration (cheat-flagged commands and cvars). Main thread.
HFB_API std::string ExecCheatOnMainThread(const std::string& cmd);
// Keyboard hook: called for every key event with the engine key name; return true to swallow it.
HFB_API void AddKeyHandler(std::function<bool(const char* name, bool pressed, bool released)> fn);
HFB_API void RemoveKeyHandlers(int owner);
HFB_API bool DispatchKeyHandlers(const char* name, bool pressed, bool released);
// Screenshot mode: while set, the overlay draws nothing (unless the menu is opened).
HFB_API void SetCleanScreenFlag(bool on);
HFB_API bool CleanScreen();
// Like CVarSetOnMainThread, with dev mode forced on so cheat-flagged cvars are accepted.
HFB_API bool CVarSetCheatOnMainThread(const std::string& name, const std::string& value);
// "AI ignores player": the ai_IgnorePlayer cvar does nothing in this build, so the player is moved into
// the Civilians faction (neutral to KPA, Resistance and bandits) and back to Players when switched off.
HFB_API void SetAiIgnoresPlayer(bool on);   // main thread
HFB_API bool AiIgnoresPlayer();
// Worker thread for host or module code. fn must return promptly once its owner's stop flag is
// cleared: module unload and bridge detach wait for all workers (WaitWorkerThreads) before unmapping.
HFB_API bool StartModuleThread(LPTHREAD_START_ROUTINE fn, void* arg);
HFB_API bool WaitWorkerThreads(HMODULE mod, DWORD ms);   // mod = null: every worker
// Walk / sprint speed. The pl_movement.*WithoutNanosuit cvars are not read by this game; speed comes
// from a CActor speed multiplier, which scales walk and sprint alike, so a watcher tells walking from
// sprinting by the player's speed and applies the matching factor. 1.0 = stock.
HFB_API void SetPlayerSpeedFactors(float walk, float sprint);
HFB_API float PlayerWalkFactor();
HFB_API float PlayerSprintFactor();
// Mouse axis hook (names maxis_x / maxis_y / maxis_z, value = delta); return true to swallow.
HFB_API void AddAxisHandler(std::function<bool(const char* name, float value)> fn);
HFB_API bool DispatchAxisHandlers(const char* name, float value);
// Main thread. Renders the game through `entity` (an IEntity*; null = back to the player). Uses the
// framework's view system: framework slot 28 -> active view (slot 8) -> LinkTo(IEntity*) slot 3.
HFB_API bool LinkViewToEntity(void* entity);
// Main thread. CPlayer third-person view (IActor slot 69 IsThirdPerson / 70 ToggleThirdPerson). In
// first person the game does not draw the player's body at all.
HFB_API void SetPlayerThirdPerson(bool on);
HFB_API void* EntityByName(const char* name);   // main thread; IEntity* or null
HFB_API void ServicesShutdown();

}  // namespace hfb
