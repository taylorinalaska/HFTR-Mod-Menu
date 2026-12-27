# Engine ABI notes — Homefront2_Release.exe 1.0.0.1 (PE timestamp 0x58E252DC)

All addresses are RVAs (`exe+X`). Image base 0x140000000 on disk, ASLR at runtime.
Monolithic exe (CryEngine statically linked), MSVC 2010 runtime, **no RTTI**, not packed (.text entropy 6.5).
Extra section `PSFD00` (0x2143 bytes of code) — purpose unknown.
Engine build (from `buildinfo.txt` in the VFS): `HF2_Tech_PC_(781467)_04_04_all`, 2017-02-13, branch `//depot/dev/hf2/hf2_tech`.
Every offset below is mirrored in `src/bridge/engine.h`; objects are validated by vtable address before use.

## Confirmed (static analysis + exercised live through hfbridge)

### Global environment `gEnv` — exe+24790C0
| Offset | Object | vtable |
|---|---|---|
| +0x60 | pCryPak (CCryPak) | exe+2151E40 |
| +0xA8 | game object (same as `g_pGame`, exe+262EAF8) | exe+20FCFD0 |
| +0xB8 | pEntitySystem (CEntitySystem) | exe+1FBC4C0 |
| +0xC0 | pConsole (CXConsole) | exe+2169F80 |
| +0xD8 | pSystem (CSystem) | exe+216E650 |
| +0xF8 | pLog (slot 1 `LogV(type, fmt, va)`, slot 3 `Log(fmt, ...)`) | exe+2151540 |
| +0x128 | pRenderer | exe+21F0BA0 |
| +0x98 (exe+2479158) | timer-like object, slot 5 returns `int64*` time (used by LimitFramerate) | — |
| +0x285 | bEditor-like byte tested by the cheat gate | — |

### Console (CXConsole, 69 slots)
No virtual `Init` (called directly, exe+D5F760). Overloads are in reverse declaration order (MSVC).
`2..8` Register* (int-by-ref is slot 7) · `12` AddOutputPrintSink · `13` RemoveOutputPrintSink · `14` ShowConsole ·
`22` GetCVar(name) · `25` PrintLine (→AddLine exe+D7D0F0) · `34` ExecuteString(cmd, uint32 flags: 1=silent 2=defer 4=fromConsole) ·
`36` IsOpened · `37` GetNumVars · `38` GetSortedVars(out, n, prefix) · `39` AutoComplete.
Members: command map head +0xB8 / size +0xC0, cvar map head +0xD8 / size +0xE0, print sinks vector +0x130, pSystem +0x2A0.
`IOutputPrintSink::Print` is vtable slot 1. `IConsoleCmdArgs`: `1` GetArgCount · `2` GetArg(i).

Command map node (MSVC2010 `_Tree`): left/parent/right +0/+8/+0x10, key `char*` +0x18, CConsoleCommand at +0x20
{vtbl, name +0x28, Lua script +0x30, help +0x38, flags +0x40, native handler +0x48}, isnil +0x51.
CVar map node: key `char*` +0x18, `ICVar*` +0x20, isnil +0x29.

ICVar: `2` GetIVal · `3` GetI64Val · `4` GetFVal · `5` GetString · `7` Set(int) · `8` Set(float) · `9` Set(char*) ·
`10` ForceSet · `11` ClearFlags · `12` GetFlags · `13` SetFlags · `14` GetType (1 int, 2 float, 3 string) · `15` GetName ·
`16` GetHelp · `18` SetOnChangeCallback. Fields: name +8, help +0x10, flags +0x18, callback +0x20, console +0x28.

### Dev mode / cheat gate
`CXConsole::ExecuteCommand` (exe+D8F3B0) drops commands whose flags match 0x3000002 (VF_CHEAT…) unless
`CSystem::IsDevMode()` (vtable +0x330, exe+DA3F50) = `byte[pSystem+0x5CA] && !byte[pSystem+0x5C8]`.
Writing 1 to `pSystem+0x5CA` (`hfctl devmode on`) enables them: verified with `pl_health` (actor list) and
`i_giveallitems` (items appear on the HUD). `con_restricted` (exe+2E8BDA4) only filters typed console input.

### Entities
CEntitySystem: `11` GetClassRegistry · `12` SpawnEntity(params, autoInit) · `13` InitEntity · `15` GetEntity(id) ·
`16` FindEntityByName(name). Entity pointer array begin/end at +0xD0/+0xD8 (≈524k slots, index = id & 0xFFFFFF).
CEntity (vtable exe+1FBA8C0; all live slots had this vtable): pos Vec3 +0x10 · rot Quat +0x1C · world Matrix34 +0x38 ·
id +0x7C · guid +0x80 · flags +0x88 · extended flags +0x8C · IEntityClass* +0x90 (name `char*` at class+0x10) · name `char*` +0x208.
Slots: `1` GetId (through out pointer — EntityId is a struct here) · `3` GetClass · `8` GetFlags · `22` GetName ·
`31` SetWorldTM(Matrix34&, why) · `33` GetWorldTM · `37` SetPos(Vec3&, why, bool, bool) · `38` GetPos · `39/40` Set/GetRotation.
Game/framework: `g_pGame` slot 16 = GetIGameFramework · framework slot 24 = actor system (its slot 3 = GetActor(id)) ·
framework slot 83 = GetClientActor (CPlayer vtable exe+20937D0; entity id +0x20, IEntity* +0x38) ·
framework slot 28 → slot 8 → slot 5 = id of the entity the view is attached to (a `CameraSource` in cutscenes).
Verified: `player` returns entity "Dude" (class Player); `player setpos` moved the player 5 m and the camera followed.

### File system (CCryPak, 99 slots)
`1` AdjustFileName · `33/34` FOpen overloads (34 = name, mode, flags) · `35` FOpenRaw · `36` FReadRaw(data, len, elems, FILE*) ·
`37` FReadRawAll · `38` FGetCachedFileData · `43` FGetSize(name, bool) · `44` FGetSize(FILE*) · `51` FSeek · `52` FTell ·
`53` FClose · `56` FGetErrno · `61` FindFirst(pattern, _finddata_t*, flags, bool) · `62` FindNext · `63` FindClose.
`_finddata_t` is the MSVC x64 `_finddata64i32_t` (name at +36). Reads are transparently decrypted/decompressed and are safe
off the main thread. A full walk of the mounted VFS at the main hub: 62,871 files, 7.2 GB, 0.5 s.
Lua scripts ship as Lua 5.1 bytecode (`\x1bLuaQ`). `*.pakidx` files sit beside the big archives in the VFS root.

### Rendering / windowing
IRenderer slot 51 (exe+1260DE0) `GetCamera()` → CCamera*, Matrix34 at offset 0, translation at floats 3/7/11.
D3D11 with a blt-model swap chain; `Present` is called with sync interval 0 when `r_VSync 0`.
Window class `CryENGINE`. Render size is clamped to ≥512x300 and to the desktop work area; `+cvar value` command-line args are
rejected. Changing r_Width and r_Height back-to-back loses one of them (change one, wait ~2 s, then the other). Every device
reset (resolution, `r_Supersampling`, …) resizes the window to the render size, and the engine re-applies its own display
settings a few seconds into startup — hence the bridge's `winlock`. The window can be smaller than the render size (DXGI scales).

### Frame limiters (two of them, both busy-wait)
Deadline in both: `last + trunc(1000 / (sys_MaxFPS + 0.5)) ms`, so the cap is quantised to whole milliseconds
(30 → 32 ms = 31.25 fps, 60 → 16 ms = 62.5 fps; measured 31.25). Time comes from the object at gEnv+0x98, slot 5
(`CTimeValue GetAsyncTime()`, 10 µs units).
- **Main thread**, inside `CSystem::Update` (exe+D8BB90, loop at exe+D8C035): used when `sys_MaxFPS > 0` and VSync is off
  (or in the editor). Polls with `Sleep(0)` (import thunk exe+1D30). `last` at exe+2E8E698.
- **Render thread**, `CRenderer::LimitFramerate` (exe+12671D0, loop at exe+1267350, called from exe+12A5369): used when both
  `sys_MaxFPS` and `r_VSync` are non-zero. Polls with a 1000-iteration counter spin. `last` at exe+3106D98.
`hfctl patch limiter on` redirects each loop iteration to a sleeping wait (measured: about a third of the CPU time at the same frame rate).

### Script system and Lua
`gEnv+0x20` = CScriptSystem (vtable exe+222A300, 65 slots): `3/4` Set/GetEnvironment · `5` ExecuteFile · `6` ExecuteBuffer ·
`13..16` BeginCall overloads. `lua_State*` at +0x10. Lua 5.1 is statically linked with `lua_Number = float`, 16-byte TValues;
the C API sits in `lapi.c` source order from exe+148FCD0 (`lua_gettop`) to exe+1491020 (`lua_getupvalue`), `luaL_loadbuffer`
at exe+1491D40 — addresses in `kb/manual.tsv`, anchored by ExecuteBuffer's calls and confirmed by running code through them.
The standard `io`, `os`, `debug`, `package`, `string`, `table`, `math`, `coroutine` libraries are present.

Script binds: `CScriptTable::AddFunction` (IScriptTable slot 23, vtable +0xB8) wraps each native in a C closure whose
upvalue 1 is a userdata block: member form {invoker thunk +0, int dataSize +8, this +12, member function +20},
functor form {per-function thunk +0, shared helper +8}, handler form {handler +0}, each followed by the signature string
`Table.Func(params)`. Reading those blocks live gives exact natives: **786 functions in 35 tables**
(`kb/lua_binds_runtime.tsv`); the static scanner (`tools/re/scriptbinds.py`) independently recovers 345 of them and agrees
on all 338 it has in common. Dambuster-specific tables include Emergent (74), MissionSystem, HUD, GameAudio,
ClaimLocations, JobBoardMgr, SectorMgr, ExplorationDrivers, PersistentMapIcons, Journal, Arcade.
Verified: `System.SpawnEntity{class="TagPoint",…}` created an entity the native entity walk then listed (the Lua handle
userdata equals the EntityId), and `System.RemoveEntity` removed it.

### Console inventory (in level, see `docs/data`)
4258 cvars, 245 commands; 72 commands are VF_CHEAT; 10 point at a `ret` stub (exe+FBA440, e.g. `es_dump_entities`).

### Actors, items, weapons
Method: many Lua binds are thin wrappers (resolve the C++ object, make one virtual call), so the bind name labels the
vtable slot (`tools/re/bind_vslots.py`; results in `kb/iactor_slots.tsv`, `kb/citem_slots.tsv`, `kb/cweapon_slots.tsv`).
- **IActor / CPlayer** (vtable exe+20937D0, 48 slots named): `29` SetHealth(float) · `30` GetHealth · `32/33` Set/GetMaxHealth ·
  `71` IsPlayer · `72` IsClient · `104` RagDollize · `133` Revive · `171/172` Set/GetAngles · `178` Kill — CryEngine's IActor order.
  Fields: isClient +0x29C, isPlayer +0x29D, maxHealth float +0x2A8.
  **Health is stored masked**: `GetHealth` (exe+1A4890) returns the float whose bits are `[+0x2A0] ^ [+0x2A4]` (0 if the key
  is 0). Verified live against `actor:GetHealth()`, and `SetHealth` through slot 29 changed it 100 → 75 → 50 → 100.
- **Items / weapons**: framework slot 25 = item system, its slot 19 = `GetItem(EntityId)`; `IItem` slot 79 = `GetIWeapon()`.
  Weapon objects have primary vtable exe+2103CF0 with the `IWeapon` sub-object at **+0x3C0** (vtable exe+21039C0) — predicted
  from the bind helper (exe+8EA9C0) and confirmed on live objects. `IWeapon` `31` GetFireMode(i) · `33` GetCurrentFireMode;
  `IFireMode` `8` GetAmmoCount · `9` GetClipSize · `47` GetDamage. CItem: owner id +0x290, `29` GetOwnerId, `65` Use, `70` Reset.
  Lua: `item.weapon:SetAmmoCount(ammoTypeOrNil, count)` — verified (HMG 150 → 999).
- `hfctl ent info <id|name>` prints the actor / item / IWeapon object and vtable of any entity, for per-class layout work.

### Scripts shipped with the game
322 Lua files in the VFS, all Lua 5.1 bytecode with debug info stripped; `tools/lua/luac51.py` parses every one
(listing, per-script summary). `kb/lua_scripts.tsv` indexes them; `kb/lua_api_usage.tsv` maps each `Table.field` to the
scripts using it. Shipped scripts call 316 of the 512 global-table natives. Largest groups: entities/others (37),
entities/emergence (35), entities/multiplayer (34), entities/ai (33), entities/vehicles (32).

### Data files and mods
- **Binary XML.** Game data (weapons, items, AI, materials, animation tables; 3,498 files in the hub VFS) is CryXmlB in a
  Dambuster variant: 7x u32 nodes, pre-order numbering, per-node sorted CRC32(lower-case key) lookup tables, and a typed
  constant pool of pre-parsed numbers. `tools/assets/cryxml.py` documents the layout, decodes everything, and its writer
  reproduces all six structural tables byte-for-byte for 3,456 shipped files (the rest share sub-trees). It writes no
  constant pool; the engine then parses values from their strings (verified in game).
- **Loose-file mods.** `ICryPak::AddMod("Mods/<name>")` (slot 15, exe+CC2F00; `RemoveMod` 16, `GetMod` 17) makes CryPak
  resolve file requests against `<game>/Mods/<name>/` before the paks. Unprefixed requests map to the mod root, requests
  with the `gamehf2/` prefix to `Mods/<name>/gamehf2/`. Absolute paths outside the game root are not resolved.
  Verified: an edited, re-encoded `m9.xml` changed the live M9 (damage 45 -> 90, clip 32 -> 64) after `i_reload`, and removing
  the mod restored 45/32. The stock `-MOD` switch is dead in this build (`IsMODValid`, exe+DA4030, only accepts the game folder).
- **Struct layouts from XML readers.** `tools/re/paramstructs.py` pairs each `lea r8,[struct+off]` / `lea rdx,"name"` / typed
  read call: 2,428 parameters in 276 reader functions (`kb/param_structs.tsv`). `SFireParams` (exe+920188) and
  `SRecoilParams` (exe+8F1DC0) were checked field by field against live memory and `m9.xml`.
- **Weapons at runtime.** `CFireMode` {vtable, CWeapon* +0x08, SFireModeParams* +0x10}; the params object is a table of block
  pointers ([0] fire, [6] recoil) shared by all weapons using that fire mode. `hfctl weapon set` edits them; the engine's
  own `GetDamage`/`GetClipSize` reflect the change immediately.

### Input
`gEnv+0x38` = CBaseInput (vtable exe+21A4380, CryEngine 3.8 slot order). `PostInputEvent` (slot 10, exe+F9F5E0) dispatches via
exe+F9C000: console listeners, exclusive listener, regular listeners; the first listener returning true stops the event.
The bridge registers a console listener (mod-menu keys; swallows presses while the menu is open) and injects keys with
`GetSymbolByName` (slot 25) + `PostInputEvent(force)`. Verified without window focus: `w` moved the player and `escape`
opened and closed the pause menu.

### Watchdog (important for tooling)
A watchdog thread (exe+CD8700) deliberately crashes the process (`int3`, "Watchdog timer fired after %is!") when the main
loop has not ticked for `sys_watchdogThreadNumMinutes` (3). Issuing `loadLastSave` — or `Game.QuickLoad()`, which queues
the same command — from the main menu wedges the game (Present stops, the 136 s call returns without loading) and the
watchdog then kills it. Enter levels through the real menu (`tools/enter_level.sh`).

## Observed, not yet explained
- `goto` / `playerGoto` / `g_viewPosition` run with dev mode on but their `ILog::Log` (eMessage) output never reaches the
  console sink or Game.log even with `log_Verbosity 3`.
- `PrintWindow` captures of the game window are intermittently all black.
- FransBouma camera/timestop signatures: byte-matched on disk only (handoff), never exercised.

## Unverified leads
- `ConsoleShow` (exe+D5BAA0) may expose the original drop-down console.
- Native handlers worth reversing next: `spawnActor` exe+899118, `i_giveitem` exe+19E4D88, `FreeCam` exe+885F90,
  `map` exe+1AE86BC, `save`/`load` exe+1AD6484/1AEBFCC.
- `cdr.pak` (28 MB, game root) and the `*.pakidx` files probably hold the archive directories; offline PAK decryption is not done.

## Weapon swap slots (confirmed live 2026-10-10)
The player can only wield weapons that sit in a swap slot (`enum WeaponSwapSlotId`: `Sidearm`, `Main1`,
`Main2`; `Main2` is a progression unlock, `gamereward_WeaponSwapSlot_Main2` in mission data). A weapon's
slot type is `swapSlotType` (`main` / `sidearm`) in its item XML; items without it (KPA weapons, thrown
weapons) select freely. `ItemSystem.GiveItem` only adds to the inventory, so `actor:SelectItem` on an
unslotted weapon silently does nothing. Cheat-flagged commands (handlers in CHumanPlayerComponent):
`i_swapWeapon <class> <slot>` exe+87D4E0, `i_enableSwapSlot <slot>` exe+87D77C, `i_clearMainSwapSlots`
exe+87D72C. Thrown weapons also refuse selection at 0 ammo (`pipebomb`, `molotovgrenade`).
`g_godMode` is dead in this build; the bridge's `god` hooks CPlayer::SetHealth instead (blocks `kill`
and fall damage, verified).

## Spawning (confirmed live 2026-10-10)
`System.SpawnEntity{class=, archetype=, position=, orientation=, name=}` (native exe+14D1AD0) creates
working vehicles, drones and AI. An archetype without `class` returns nil in this build. Archetypes are
`<library>.<group>.<name>` from `libs/entityarchetypes/*.xml` (hf2_kpa, hf2_resistance, hf2_bandits,
hf2_civilians, hf2_vehicles, hf2_drones; classes HumanGrunt, Civilian, and the vehicle names from
`scripts/entities/vehicles/implementations/xml`). Spawned KPA are live AI: one was engaged and killed by
nearby Resistance NPCs within 15 s. 35 of 36 tested prototypes persist; `hf2_vehicles.Helicopter_Transport.
Helicopter_Transport_Default` removes itself within 3 s (the bare class stays). `Motorbike.Default`
respawns after `System.RemoveEntity`; `Default_No_Respawn` does not. Large vehicles spawned indoors push
the player through walls. Bridge: `spawn list|clear|<n>|<class> [archetype]`, menu page "Spawn".
Lua on any thread but the main one corrupts the VM (garbage results, then a crash a few calls later).

## Fly mode and clean screen (confirmed live 2026-10-11)
Fly: Lua `entity:SetWorldPos` + `SetVelocity(0)` on the player from a 60 Hz main-thread tick, direction
from `System.GetViewCameraDir()`, with `p_fly_mode 1` (cheat cvar) so gravity does not act between ticks.
Hover is stable, movement ignores collision, 55 fps unchanged. `hud_hide 1` removes the whole game HUD.
Steam: the game needs `HKCU\Software\Valve\Steam\ActiveProcess` pid/ActiveUser non-zero, otherwise it
stops with "Failed to initialize Steam API" (hfctl launch checks this).

## Emergent world / KPA headquarters (2026-10-11)
Tuning lives in `scripts/emergent/*.xml` (populationdefs, pacing, reinforcements, uprisingconfig,
headquartersmanager, alarmstatesconfig ...) and the `emd_*`, `g_dynamicPatrol_*`, `g_despawnManager_*`
cvars. Script table `Emergent.*` registers/enables the area entities (PopulationArea, PacingArea,
ReinforcementArea, UprisingArea, DynamicPatrolsArea, PoliceArea).
CHeadquartersManager: vtable exe+2048900, instance pointer exe+260C690 (confirmed live).
`+0x60` int open investigations; `+0xC2C` int enabled; `+0xC30` byte "active", recomputed each Update by
exe+4E0C94 and 0 while the player is in a safe area. `AlertHQToPlayer(this, EntityId, const char* reason)`
exe+519D08 opens an investigation (0 -> 1, confirmed); it returns early when +0xC30 is 0.
`DeleteAllInvestigations(this, bool)` exe+51005C closes them (confirmed). An investigation also expires by
itself within ~40 s. NOT confirmed: that the alert makes units arrive (the one ground test was confounded
by the area streaming in). Changing `emd_softAgentLimit` / `emd_hardAgentLimit` / `emd_spreadSoftAgentLimit`
(2 or 60/128/120) did not change the 13 live HumanGrunts within 20-25 s: untested whether they only act
on new spawns. Bridge: `hq`, `hq alert`, `hq clear`; menu World page.
Turning fly mode off inside geometry drops the player through the world (seen at 625,590).

## Rewards and strike points (confirmed live 2026-10-11)
`Game.GiveReward(name)` pays an entry of `scripts/emergent/gamerewards.xml` (KPADollars, KPATechPoints,
RationCards, UprisingPoints, ScavengeItem): `KPADollars_Sunderland` = +$413 (HUD 1203 -> 1616), `Test` =
+100 tech points, +$10, +10 ration cards, batteries. Console `g_claimLocationCmd_claimNearestUnclaimed`
(cheat) claims the nearest strike point, teleports the player to it, awards Hearts & Minds and tech
points, and the game autosaves. `Physics.RayWorldIntersection(pos, dir, 1, ent_all, skipId)` returns a
table of hits with `.dist` (used for the fly-off ground check).

## Mission system (confirmed live 2026-10-11)
CMissionSystem: instance pointer exe+261CD10, vtable exe+20851A0. `FindObjective(this, const char* path)`
exe+68C2C8 hashes the path (CRC32) and looks it up (exe+6879E0). Paths are `<mission file>.<objective>`,
lower-case file name from `libs/missionsystem/missions/*.xml` (571 single-player objectives).
CMissionObjective: +0x10 full path, +0x6C status; names at exe+24B2B78: 0 eMOS_Inactive,
1 WaitingForMissionStart, 2 Active, 3 Completed, 4 Failed, 5 Uninitialising.
`MissionSystem.CompleteObjective(playerId, path)` completes an active objective and the next one (or the
next mission's first) becomes active, HUD updates. `CMissionSystem::SkipToObjective(this, obj)` exe+683FE0
(script `MissionSystem.DoSkipTo`) only accepts Inactive objectives - not tested.
Bridge: `mission`, `mission status <path>`, `mission complete <path>`; menu page Missions.

## Display switching and mission text (confirmed live 2026-10-11)
Live resolution change: set `r_Height`, wait ~2 s, set `r_Width` (a second change made earlier is
discarded); the window follows the render size. `r_Fullscreen 0/1` switches live (1920x1080 fullscreen:
style 0x94000000, covers the monitor). A 1920x1080 *window* is clamped by Windows to the work area
(1914x1051 here). Bridge: `display [<W>x<H>|windowed|fullscreen]`, Graphics menu page.
English text lives in `localization/english/singleplayer/text_missions.xml` (CryXmlB spreadsheet, read
through CryPak): `mission_obj_<mission>.<objective>_desc` = HUD objective line, `mission_<mission>_name` =
mission title. Mission files carry `<Location pos=...>` per objective (345 of 571); teleporting there
with `SetWorldPos` put the player at the right spot for the one tested objective.

## Story order and skipping (confirmed live 2026-10-11)
`libs/missionsystem/missionthreads/story_*.xml` with `story="MainGame"` chain through `prerequisite`:
helpwalker -> presence_cin01 -> presence -> evacuation -> cd -> goliath -> shipyard -> district8 -> rescue
-> crackdown -> downtown -> thread_uprising -> endgametour -> endgame (39 missions; DLC1-3 are separate
stories). `MissionSystem.DoSkipTo("<mission>.<first objective>")` on an Inactive objective completes every
earlier mission with its rewards (money 1,2xx -> 11,190 after skipping 16 missions) and activates the
target; "NEW MISSION" banner shows. It refuses objectives that are active or completed, and it does not
move the player. Bridge: `mission story`, `mission skipto <path>`, menu page "Skip to story mission".

## Console (2026-10-11)
The engine console exists and draws (`ConsoleShow` / `ConsoleHide`, exe+D5BAA0 / exe+D5BAC0) but cannot be
typed into: CXConsole's IInputEventListener vtable (exe+2169F58) has OnInputEvent and OnInputEventUI both
pointing at exe+F44D30 (`xor al,al; ret`). The bridge therefore has its own console (console.cpp, tilde):
key names from the engine input listener mapped to characters, `IConsole::ExecuteString` with the dev-mode
byte forced on, output captured through an IOutputPrintSink, completion from GetSortedVars + the command
map. Reachable from it: 4,258 cvars (g_ 655, r_ 647, e_ 500, hud_ 263, pl_ 251, ai_ 215, hf2. 169, sys_ 151
...) and 221 console commands. Script side: 904 natives in 40 tables (Entity 274, System 116, Emergent 74,
actor 73, Sound 65, CryAction 39, Game 37, AI 21 ...), reachable with `hfctl lua` only.

## TimeSplitters 2 ("Radical") (confirmed live 2026-10-11)
The embedded TimeSplitters 2 port: data under `ts2/`, shaders `radical.*`, cvar `s_RadicalVolume`, script
table `Arcade` (StartRadical(entityId) exe+15EDC0, StopRadical exe+160304, RadicalActive exe+160330,
RadicalRendererInitialised exe+1603A0), entity class `Radical`
(scripts/entities/playerinteractive/radical.lua, derived from InteractiveObjectEx). No Radical entity is
loaded near the start of the game, but `System.SpawnEntity{class='Radical'}` works anywhere and
`entity:OnUsed(g_localActor, 0)` runs the normal use path: state InUse, RadicalActive true about 10 s
later, title -> menu (Story / Quit) -> level select (1990 Siberia + one more). Escape on its main menu
returns to Homefront (RadicalActive false, player control back).
- Calling Arcade.StartRadical / StopRadical directly from the bridge's window-message context hangs the
  main thread (twice); a Script.SetTimer callback did not stop it either. Always go through OnUsed.
- It draws at the supersampled frame size: with r_Supersampling 2 only the top-left quarter shows; changing
  the cvar while it runs shrinks it to a quarter. Set r_Supersampling 1 first, wait for the reset.
- After it has run once in a session, r_Width / r_Height changes revert (seen twice), so pick the
  resolution first.
Bridge: `ts2`, menu Main -> Play TimeSplitters 2. Console script mode: a line starting with `#` is Lua.

### TimeSplitters 2 unlock codes (confirmed live 2026-10-11)
Button-code table at exe+2507890: eight 0x38-byte records {u16 mask[20]; u32 count @+0x28; callback
@+0x30}, scanned by exe+1109E80. Pad masks: LT 0x0001, RT 0x0002, Y 0x0010, B 0x0020, A 0x0040, X 0x0080,
Up 0x1000, Right 0x2000, Down 0x4000, Left 0x8000.
| record | len | callback | effect |
| exe+2507890 | 6 | exe+1109E04 | toggles dword exe+2F2C35C, then exe+11111C8(flag) - not tried |
| exe+25078C8 | 10 | unlock(0) | story (the published story code) |
| exe+2507900 | 10 | unlock(1) | arcade (the published arcade code) |
| exe+2507938 / 2507970 / 25079A8 | 10 | unlock(2/3/4) | not individually identified |
| exe+25079E0 | 4 | exe+8761DC | `ret` - does nothing |
| exe+2507A18 | 4 | unlock(5) | also toggles dword exe+2F489F4 - not tried |
unlock(i) = exe+1109DB0: toggles byte exe+2F2C360[i], plays sound 0x1DA/0x1D8 (exe+121AAD0).
Writing 1 to bytes 0..4 before the game starts gives main menu Story / Arcade / Challenge / Quit and more
story levels on the level select (was Story / Quit, two levels). Calling unlock() from inside its menus
queued "New Feature Unlocked" notices that did not dismiss. The flags survive starting the port.
`RadicalUnlocked` (profile attribute; set exe+15ED48, read exe+15ED8C) only records that the arcade was
used once - it is set by the StopRadical handler, not by the codes.

## Front-end menu and module layout (confirmed live 2026-10-11)
Homefront's main menu is data: `libs/ui/config/navigation_singleplayer.xml` (`<Screen name="main">` with
`<Button caption= tooltip= action= param=>`; actions seen: goto, cmd (console line), load_game, pickStory,
switch_game, exit; `DEV="1"` buttons are hidden in release). It is read once during boot, so a mod that
overrides it must be registered before that: the bridge calls ICryPak::AddMod from its own thread as soon
as CryPak exists (ModsRegisterEarly). AddMod only accepts folders under `<game>\Mods`.
IConsole vtable: slot 31 AddCommand(name, script string), 32 AddCommand(name, void(*)(IConsoleCmdArgs*),
flags, help), 33 RemoveCommand(name). Console lines starting with `#` run Lua only in dev mode.
With no player (front end) the TimeSplitters port is started from a Script.SetTimer callback and
`sys_flash 0` hides Homefront's menu while it runs; `sys_flash 1` brings it back.

Code layout: `hfbridge.dll` is the host (menu, overlay, console, services) and exports its C++ API
(`HFB_API`, src/bridge/hfb_api.h); feature modules are `src/plugins/hftr_*` -> `hfmod\plugins\hftr_*.dll`,
built /MD against `build\hfbridge.lib`. Items, commands and key handlers a module registers in
HfPluginInit are owned by it and removed on unload. Release archives: tools/package.ps1.

