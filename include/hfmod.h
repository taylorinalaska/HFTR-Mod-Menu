/* hfmod.h - native plugin API for the Homefront: The Revolution bridge (C ABI, version 1).
 *
 * A plugin is a 64-bit DLL placed in the `plugins` folder next to hfbridge.dll. It exports
 *
 *     int  HfPluginInit(const HfApi* api);   // required; return 0 to stay loaded
 *     void HfPluginShutdown(void);           // optional
 *
 * Both are called on the game's main thread, as are all callbacks the plugin registers.
 * Engine-facing functions (cvar_*, exec) must only be called from the main thread, i.e. from
 * HfPluginInit or from a registered callback. Strings are UTF-8/ASCII and copied by the host.
 *
 * Versioning: `api_version` changes only on incompatible changes. New functions are appended, so
 * check `struct_size` before using a member added after the version you were written against.
 */
#ifndef HFMOD_H
#define HFMOD_H
#include <stddef.h>
#include <stdint.h>

#define HFMOD_API_VERSION 1

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*HfMenuActionFn)(void* user);
/* Bridge command handler. `args` is the text after the verb. Write the reply into out (cap bytes,
 * NUL-terminated). Return 0 for success; non-zero makes the reply an error. */
typedef int (*HfCommandFn)(const char* args, char* out, int cap, void* user);

typedef struct HfApi {
    uint32_t api_version;   /* HFMOD_API_VERSION */
    uint32_t struct_size;   /* sizeof(HfApi) of the host */

    void (*log)(const char* message);                       /* any thread; goes to hfbridge.log */
    uintptr_t (*image_base)(void);                          /* Homefront2_Release.exe base */
    int (*build_supported)(void);                           /* 1 if the exe is the verified build */

    /* Console access (main thread). cvar_get returns 1 if the cvar exists. */
    int (*cvar_get)(const char* name, char* value, int cap);
    int (*cvar_set)(const char* name, const char* value);
    int (*exec)(const char* console_line, char* output, int cap);   /* returns 1 if executed */

    /* Mod menu (F2). Pages are created on first use and linked from the main page. */
    void (*menu_add_command)(const char* page, const char* label, const char* console_line);
    void (*menu_add_cvar_cycle)(const char* page, const char* label, const char* cvar, const char* const* values, int count);
    void (*menu_add_cvar_step)(const char* page, const char* label, const char* cvar, float step, float lo, float hi);
    void (*menu_add_action)(const char* page, const char* label, HfMenuActionFn fn, void* user);
    void (*menu_toast)(const char* text);

    /* Adds a verb reachable through hfctl (`hfctl <verb> ...`). Returns 0 if the verb is taken. */
    int (*register_command)(const char* verb, const char* help, HfCommandFn fn, void* user);

    /* ---- appended after the first release of v1: check struct_size before use ---- */

    /* Runs Lua in the game's VM (main thread). Results or the error text are written to out,
     * one per line. Returns 1 on success, 0 on a Lua error. */
    int (*lua_exec)(const char* code, char* out, int cap);

    /* Reversible code patches. rva is relative to image_base(). The bytes currently at the address
     * must equal `expected` or the patch is refused. Patches are reverted when the plugin unloads.
     * Return 1 on success; on failure 0 and, if err is non-null, a message. */
    int (*patch_bytes)(const char* name, uintptr_t rva, const uint8_t* expected, const uint8_t* replacement, size_t n, char* err, int errcap);
    /* Re-targets the 5-byte `call rel32` at rva (which must call expected_target_rva) to fn. */
    int (*patch_redirect_call)(const char* name, uintptr_t rva, uintptr_t expected_target_rva, void* fn, char* err, int errcap);
    void (*patch_revert)(const char* name);
} HfApi;

#ifdef __cplusplus
}
#endif
#endif
