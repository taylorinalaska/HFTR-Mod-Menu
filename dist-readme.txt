HFTR Mod Menu for Homefront: The Revolution (Steam, version 1.0.0.1)
====================================================================

INSTALL
  Extract this archive into the game folder, e.g.
    ...\steamapps\common\Homefront_The_Revolution
  so that Bin64\dinput8.dll sits next to Homefront2_Release.exe with the Bin64\hfmod folder beside it.
  Start the game normally. Press F2 (or Insert) in game.
  Needs the Microsoft Visual C++ 2015-2022 x64 runtime (most PCs already have it).

UNINSTALL
  Delete Bin64\dinput8.dll and the Bin64\hfmod folder. Nothing else is changed.

CONTROLS
  F2 / Insert   open or close the menu        Arrow keys   move, Left/Right change a value
  Enter         use / next value              Backspace    back
  ~ (tilde)     console: Tab completes, Up/Down history, Esc closes; a line starting with # runs as Lua
  While the menu or console is open the game does not receive keyboard input.

WHAT IT DOES
  The menu itself, an in-game console with cheats enabled, resolution / fullscreen switches, graphics
  and debug toggles, time of day, FOV, basic cheats (AI ignores player, walk and sprint speed,
  revive / kill), player health / ammo / teleports, live weapon
  tuning (damage, fire rate, clip, recoil), a nearby-entity list with teleport, a frame-time display,
  a menu size option, and loose-file content mods: any folder placed in <game>\Mods\<name> is loaded
  in front of the game's own data.

MODULES (separate downloads, extract the same way; each adds its entries to this menu)
  HFTR TimeSplitters 2   TIMESPLITTERS 2 entry in the game's main menu, everything unlocked
  HFTR Fly Cam           fly mode (F4), free camera to view your character (F5), hide-all-UI (F3)
  HFTR Extended Cheats   working god mode, give weapons, money and tech points, strike points
  HFTR Spawner           spawn vehicles, drones, soldiers and civilians
  HFTR Missions          complete / travel to objectives, skip to any story mission, KPA alert

  Modules are DLLs in Bin64\hfmod\plugins. Developers: the same folder loads third-party plugins.

Single-player only. Use at your own risk; keep a backup of your saves.
