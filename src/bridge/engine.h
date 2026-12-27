// Engine ABI facts for Homefront2_Release.exe, recovered by static analysis (see docs/ENGINE_ABI.md).
// Valid ONLY for the build identified below; the bridge refuses engine calls on any other image.
#pragma once
#include <windows.h>
#include <cstdint>

namespace eng {

// --- build identity (PE header) -------------------------------------------------------------
const uint32_t kPeTimestamp = 0x58E252DC;   // BuildTime "Apr  3 2017 10:25:05"
const uint32_t kSizeOfImage = 0x04311000;   // checked at runtime together with the timestamp

// --- RVAs ------------------------------------------------------------------------------------
const uintptr_t kRva_gEnv            = 0x24790C0;  // SSystemGlobalEnvironment (static)
const uintptr_t kRva_CXConsole_vtbl  = 0x2169F80;  // used to validate gEnv->pConsole

const uintptr_t kRva_CSystem_vtbl    = 0x216E650;  // used to validate gEnv->pSystem

// --- SSystemGlobalEnvironment offsets --------------------------------------------------------
const uintptr_t kEnv_pConsole = 0xC0;
const uintptr_t kEnv_pSystem  = 0xD8;

// --- Entity system (CEntitySystem vtable exe+1FBC4C0) -------------------------------------------
const uintptr_t kEnv_pEntitySystem     = 0xB8;
const uintptr_t kRva_EntitySystem_vtbl = 0x1FBC4C0;
const uintptr_t kRva_CEntity_vtbl      = 0x1FBA8C0;
const int kES_GetEntity        = 15;    // IEntity* (EntityId); index = id & 0xFFFFFF into the array below
const int kES_FindEntityByName = 16;    // IEntity* (const char*)
const uintptr_t kES_ArrayBegin = 0xD0;  // CEntity** begin / end (null = free slot)
const uintptr_t kES_ArrayEnd   = 0xD8;
// CEntity members and IEntity slots (getters are trivial accessors of these fields).
const uintptr_t kEnt_Pos     = 0x10;   // Vec3 local position
const uintptr_t kEnt_Rot     = 0x1C;   // Quat (x y z w)
const uintptr_t kEnt_WorldTM = 0x38;   // Matrix34
const uintptr_t kEnt_Id      = 0x7C;   // EntityId (slot 1 returns it through an out pointer)
const uintptr_t kEnt_Flags   = 0x88;
const uintptr_t kEnt_Class   = 0x90;   // IEntityClass*, name char* at +0x10
const uintptr_t kEnt_Name    = 0x208;  // char* (CryString)
const int kEnt_SetWorldTM = 31;        // void (const Matrix34&, int nWhyFlags) -- what `goto` calls
const int kEnt_SetPos     = 37;        // void (const Vec3&, int nWhyFlags, bool, bool)
// Client actor chain used by the `goto` handler (exe+88E410):
//   g_pGame -> slot 16 -> slot 28 -> slot 8 -> slot 5 (EntityId* out) -> IEntitySystem::GetEntity
const int kGame_GetFramework  = 16;    // CGame::GetIGameFramework()
const int kFw_GetActorSystem  = 24;    // IActorSystem*; its slot 3 is GetActor(EntityId)
const int kFw_GetItemSystem   = 25;    // IItemSystem*; its slot 19 is GetItem(EntityId) (weapon bind helper exe+8EA9C0)
const int kItemSys_GetItem    = 19;    // IItem* (EntityId)
const int kActorSys_GetActor  = 3;     // IActor* (EntityId)
const int kWeapon_GetFireMode        = 31;  // IFireMode* (int index)        (IWeapon vtable exe+21039C0)
const int kWeapon_GetCurrentFireMode = 33;  // int ()
const int kFireMode_GetAmmoCount     = 8;   // int ()   (IFireMode; CSingle-family vtable exe+208DFF0)
const int kFireMode_GetClipSize      = 9;   // int ()   reads SFireParams +0x9C
const int kFireMode_GetDamage        = 47;  // int ()   SFireParams +0x34, scaled by a player modifier
const uintptr_t kFireMode_Weapon     = 0x08;  // CWeapon*
const uintptr_t kFireMode_Params     = 0x10;  // SFireModeParams*: pointer table, [0] SFireParams, [6] SRecoilParams
const int kItem_GetIWeapon    = 79;    // IWeapon* (); CWeapon* = IWeapon* - 0x3C0 (IWeapon is a secondary base)
const int kFw_GetClientActor  = 83;    // IActor* of the local player (used by `kill`, exe+8861E0)
const uintptr_t kActor_Entity = 0x38;  // CPlayer (vtable exe+20937D0): IEntity* (checked against CEntity vtable); EntityId at +0x20
// IActor / CPlayer (vtable exe+20937D0). Slot names recovered from the Lua actor binds (tools/re/bind_vslots.py)
// and they follow CryEngine's IActor order. Health is stored XOR-masked: value bits = [+0x2A0] ^ [+0x2A4].
const uintptr_t kRva_CPlayer_vtbl = 0x20937D0;
const int kActor_SetHealth    = 29;
// CActor speed multipliers (SActorParams::speedMultiplier[reason]): 4 floats at +0xAF4..+0xB00, multiplied
// together; each scales walk and sprint alike (measured 2026-10-18). We drive the one at +0xAF8.
const uintptr_t kActor_SpeedMult = 0xAF8;    // void (float)
const int kActor_GetHealth    = 30;    // float ()  exe+1A4890
const int kActor_SetMaxHealth = 32;
const int kActor_GetMaxHealth = 33;    // float ()  plain float at +0x2A8
const int kActor_Revive       = 133;
const int kActor_Kill         = 178;
const uintptr_t kActor_IsClient      = 0x29C;  // bool
const uintptr_t kActor_IsPlayer      = 0x29D;  // bool
const uintptr_t kActor_HealthMasked  = 0x2A0;  // uint32
const uintptr_t kActor_HealthKey     = 0x2A4;  // uint32 (0 = health is 0)
const uintptr_t kActor_MaxHealth     = 0x2A8;  // float
const uintptr_t kRva_gGame      = 0x262EAF8;
const uintptr_t kRva_CGame_vtbl = 0x20FCFD0;

// --- Script system (CScriptSystem vtable exe+222A300) and the statically linked Lua 5.1 C API ----------
// IScriptSystem slots: 3 SetEnvironment, 4 GetEnvironment, 5 ExecuteFile, 6 ExecuteBuffer, 13..16 BeginCall.
// ExecuteBuffer (exe+14CB9E0) = luaL_loadbuffer + lua_pcall on lua_State* at +0x10; the API functions sit
// in lapi.c source order starting at exe+148FCD0 (anchors: gettop, rawgeti, setfenv, pcall, load).
const uintptr_t kEnv_pScriptSystem      = 0x20;
const uintptr_t kRva_CScriptSystem_vtbl = 0x222A300;
const uintptr_t kSS_LuaState            = 0x10;
const uintptr_t kLua_gettop       = 0x148FCD0;
const uintptr_t kLua_settop       = 0x148FCE0;
const uintptr_t kLua_remove       = 0x148FD40;
const uintptr_t kLua_insert       = 0x148FD90;
const uintptr_t kLua_pushvalue    = 0x148FEC0;
const uintptr_t kLua_type         = 0x148FEF0;
const uintptr_t kLua_tolstring    = 0x1490120;
const uintptr_t kLua_objlen       = 0x14901C0;
const uintptr_t kLua_touserdata   = 0x1490270;  // Udata payload = header + 0x28
const uintptr_t kLua_getupvalue   = 0x1491020;  // CClosure: isC +0xA, nupvalues +0xB, upvalues +0x28
const uintptr_t kLua_pushnil      = 0x1490340;
const uintptr_t kLua_pushstring   = 0x1490410;
const uintptr_t kLua_pushcclosure = 0x1490500;
const uintptr_t kLua_getfield     = 0x1490660;
const uintptr_t kLua_rawgeti      = 0x1490710;
const uintptr_t kLua_setfield     = 0x14908D0;
const uintptr_t kLua_setfenv      = 0x1490B10;
const uintptr_t kLua_pcall        = 0x1490C00;
const uintptr_t kLua_load         = 0x1490C90;
const uintptr_t kLua_next         = 0x1490EE0;
const uintptr_t kLuaL_loadbuffer  = 0x1491D40;

// --- Input (CBaseInput, IInput vtable exe+21A4380; order matches CryEngine 3.8) -----------------------
// SendEventToListeners (exe+F9C000): console listeners (list +0x48) -> exclusive listener (+0x60) ->
// regular listeners (list +0x30); a listener returning true stops the event.
// IInputEventListener: slot 1 OnInputEvent(const SInputEvent&), slot 2 OnInputEventUI, slot 3 GetPriority.
// SInputSymbol: keyId +0x00, name char* +0x08, devSpecId +0x10, state +0x14, type +0x18, value +0x1C,
//               deviceId +0x24, deviceIndex +0x28.
const uintptr_t kEnv_pInput          = 0x38;
const uintptr_t kRva_CBaseInput_vtbl = 0x21A4380;
const int kInput_AddConsoleEventListener    = 3;
const int kInput_RemoveConsoleEventListener = 4;
const int kInput_SetExclusiveListener       = 5;
const int kInput_PostInputEvent             = 10;  // void (const SInputEvent&, bool force)
const int kInput_GetSymbolByName            = 25;  // SInputSymbol* (const char* name)
const uintptr_t kSym_Name     = 0x08;
const uintptr_t kSym_State    = 0x14;
const uintptr_t kSym_Value    = 0x1C;
const uintptr_t kSym_DeviceId = 0x24;

// --- CCryPak (ICryPak vtable exe+2151E40) -----------------------------------------------------------
const uintptr_t kEnv_pCryPak      = 0x60;
const uintptr_t kRva_CCryPak_vtbl = 0x2151E40;
enum PakSlot {
    kPak_AdjustFileName = 1,   // const char* (const char* src, char* dst, unsigned flags)
    kPak_AddMod         = 15,  // void (const char* path)  path is relative to the game root, e.g. "Mods/name"
    kPak_RemoveMod      = 16,  // void (const char* path)
    kPak_GetMod         = 17,  // const char* (int index); vector at +0x248; entry 0 is "engine"
    kPak_GetGameFolder  = 25,  // const char* ()  -> "gamehf2"
    kPak_FOpen          = 34,  // FILE* (const char* name, const char* mode, unsigned flags)
    kPak_FReadRaw       = 36,  // size_t (void* data, size_t length, size_t elems, FILE*)
    kPak_FReadRawAll    = 37,  // size_t (void* data, size_t fileSize, FILE*)
    kPak_FGetSizeName   = 43,  // size_t (const char* name, bool)
    kPak_FGetSizeHandle = 44,  // size_t (FILE*)
    kPak_FSeek          = 51,
    kPak_FTell          = 52,
    kPak_FClose         = 53,  // int (FILE*)
    kPak_FindFirst      = 61,  // intptr_t (const char* pattern, _finddata_t*, unsigned flags, bool allowFileSystem)
    kPak_FindNext       = 62,  // int (intptr_t, _finddata_t*)
    kPak_FindClose      = 63,  // int (intptr_t)
};

const uintptr_t kEnv_pRenderer = 0x128;
const uintptr_t kRva_Renderer_vtbl = 0x21F0BA0;  // used to validate gEnv->pRenderer
// IRenderer slot 51 (vtable +0x198, exe+1260DE0): const CCamera& GetCamera(). CCamera begins with
// its Matrix34 (3 rows x 4 floats, translation in column 3). Same call the `goto` command makes.
const int kRend_GetCamera = 51;

// --- CSystem data members --------------------------------------------------------------------
// IsDevMode() (vtable +0x330, exe+DA3F50) == m_bInDevMode && !byte[+0x5C8].
// CXConsole::ExecuteCommand (exe+D8F3B0) silently drops VF_CHEAT commands unless it is true.
const uintptr_t kSys_DevModeVeto = 0x5C8;
const uintptr_t kSys_bInDevMode  = 0x5CA;

// --- CXConsole (IConsole) vtable slots -------------------------------------------------------
enum ConsoleSlot {
    kCon_AddOutputPrintSink    = 12,  // void (IOutputPrintSink*)
    kCon_RemoveOutputPrintSink = 13,  // void (IOutputPrintSink*)
    kCon_GetCVar               = 22,  // ICVar* (const char*)
    kCon_ExecuteString         = 34,  // void (const char*, uint32 flags) bit0=silent bit1=defer bit2=fromConsole
    kCon_GetNumVars            = 37,  // int ()
    kCon_GetSortedVars         = 38,  // size_t (const char** out, size_t n, const char* prefix)
};
// CXConsole data members
const uintptr_t kCon_CommandMapHead = 0xB8;  // std::map<string, CConsoleCommand> _Myhead
const uintptr_t kCon_CommandMapSize = 0xC0;
const uintptr_t kCon_VarMapHead     = 0xD8;  // std::map<const char*, ICVar*> _Myhead
const uintptr_t kCon_VarMapSize     = 0xE0;
// command map node (MSVC2010 _Tree node): left +0, parent +8, right +0x10, value +0x18, isnil +0x51
// value = pair<string key, CConsoleCommand{vtbl +0x20, name +0x28, script +0x30, help +0x38, flags +0x40, func +0x48}>
const uintptr_t kCmdNode_Key    = 0x18;  // const char* (CryString)
const uintptr_t kCmdNode_Script = 0x30;  // const char* (CryString), Lua body for script commands
const uintptr_t kCmdNode_Help   = 0x38;  // const char* (CryString)
const uintptr_t kCmdNode_Flags  = 0x40;
const uintptr_t kCmdNode_Func   = 0x48;  // void (*)(IConsoleCmdArgs*), null for script commands
const uintptr_t kCmdNode_IsNil = 0x51;

// --- ICVar vtable slots ----------------------------------------------------------------------
enum CVarSlot {
    kVar_GetIVal   = 2,
    kVar_GetFVal   = 4,
    kVar_GetString = 5,   // const char* () -- may return a static buffer: main thread only
    kVar_SetInt    = 7,
    kVar_SetFloat  = 8,
    kVar_SetString = 9,   // void (const char*)
    kVar_ForceSet  = 10,  // void (const char*)
    kVar_GetFlags  = 12,
    kVar_GetType   = 14,  // 1=int 2=float 3=string
    kVar_GetName   = 15,
    kVar_GetHelp   = 16,
};

template <typename R, typename... A>
inline R VCall(void* obj, int slot, A... args) {
    typedef R (*Fn)(void*, A...);
    return ((Fn)(*(void***)obj)[slot])(obj, args...);
}

}  // namespace eng
