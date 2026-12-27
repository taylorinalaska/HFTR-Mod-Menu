# HFTR Mod Menu

An in-game mod menu, console and native modding framework for **Homefront: The Revolution** (2016, Steam),
plus the reverse-engineering notes it was built from. It also launches the TimeSplitters 2 port hidden in the game.

Everything is in this one repository: the main mod, its five modules, the developer tools and the notes. Use any of it
as a base for your own mod.

![Mod menu](docs/images/main-menu.png)

| Console (`~`) | World page |
|---|---|
| ![Console](docs/images/console.png) | ![World page](docs/images/world-page.png) |

![View from fly mode with the UI hidden](docs/images/fly-mode.png)

## Download and install

Ready-made zips are on the [Releases page](../../releases/latest). Extract them into the game folder
(`...\steamapps\common\Homefront_The_Revolution`, not `Bin64`), start the game normally and press **F2**.

| Download | Adds |
|---|---|
| `HFTR-ModMenu.zip` | The main mod, needed by all the others: menu, console, display and graphics switches, basic cheats, weapon tuning, loose-file mod loader |
| `HFTR-Module-TimeSplitters2.zip` | TimeSplitters 2 from the game's main menu or the mod menu, with Story, Arcade and Challenge unlocked |
| `HFTR-Module-FlyCam.zip` | Fly mode (F4), free camera that leaves your character behind (F5), hide all UI (F3) |
| `HFTR-Module-ExtendedCheats.zip` | God mode, weapons, money and tech points, strike points |
| `HFTR-Module-Spawner.zip` | Vehicles, drones, soldiers and civilians |
| `HFTR-Module-Missions.zip` | Go to or complete objectives, skip to any story mission, KPA alert |

- Works only with `Homefront2_Release.exe` 1.0.0.1 from Steam (SHA-256 `C81FC8D6D61195A8F99D303926BCF32F6CA6638D8FA2DEAC9FC2D10C9AE4133C`).
  On any other build the engine features stay off.
- Needs the Microsoft Visual C++ 2015-2022 x64 runtime.
- Skipping missions, completing objectives and capturing strike points are permanent once the game saves. Back up your saves.
- To uninstall, delete `Bin64\dinput8.dll`, `Bin64\hfmod` and `Mods\hftr_timesplitters2`.

## Build

Needs Windows and Visual Studio with the C++ x64 tools.

```
powershell -ExecutionPolicy Bypass -File build.ps1
```

This produces `build\hfctl.exe`, `build\hfbridge.dll`, `build\loader\dinput8.dll` and `build\plugins\*.dll`.
The scripts in `tools/re` also need Python 3 with `pefile` and `capstone`.
If the game is not in the default Steam folder, set `HF_GAME_DIR` to its folder first; the tools all read it.

`hfctl install` copies the result into the game and `hfctl uninstall` removes it. `tools\package.ps1` builds the release
zips. The main-menu button for TimeSplitters 2 needs one extra step, because it edits a game file that is not included
here: see [mods-src/hftr_timesplitters2](mods-src/hftr_timesplitters2/README.md).

## Make your own module

A module is a DLL in `Bin64\hfmod\plugins`. Every folder under `src/plugins` is built into one automatically. There are two ways in:

- **C API** ([include/hfmod.h](include/hfmod.h)): stable and versioned. Logging, cvars, console, Lua, menu entries and reversible
  code patches. Start from [src/plugins/sample](src/plugins/sample).
- **Host C++ API** (`src/bridge/bridge.h`, `menu.h`): what the `hftr_*` modules use. It does more, but a module must be built
  with the same compiler and against the same host version.

## How it works

`dinput8.dll` is a small proxy that loads `hfbridge.dll` when the game starts. The bridge draws the menu by hooking
`IDXGISwapChain::Present`, calls engine functions on the game's main thread, and checks the executable before touching
anything. During development, `hfctl` injects the bridge into a running game instead and talks to it over a named pipe.

| Path | Contents |
|---|---|
| `src/bridge` | The main mod. `engine.h` holds the verified engine offsets |
| `src/plugins` | The five modules and a sample plugin |
| `src/loader`, `src/hfctl` | The proxy loader and the developer command-line tool |
| `kb` | Knowledge base: about 4,000 named functions, vtables and script bindings, keyed by address. See [kb/README.md](kb/README.md) |
| `docs/ENGINE_ABI.md` | Recovered engine facts, marked confirmed or unverified |
| `docs/data` | Console variables and commands dumped from the running game |
| `tools` | Static analysis, CryXmlB and Lua bytecode readers, test and packaging scripts |

## hfctl

`hfctl launch` starts the game in a small window, injects the bridge and snapshots your saves and settings;
`hfctl close` quits and restores them. `hfctl help` lists every command while the game is running. The useful ones:

| Area | Commands |
|---|---|
| Console and script | `exec <line>`, `cvar get/set/list/dump`, `cmd list`, `lua <code>`, `lua @file <path>` |
| World | `player`, `player setpos x y z`, `ent list/info/setpos`, `view` |
| Module features | `god`, `give`, `spawn`, `fly`, `freecam`, `cleanscreen`, `mission`, `hq`, `ts2` |
| Files | `pak ls/head/extract/index/extractlist`, `mod list/add/remove/reload` |
| Reverse engineering | `mem read/ptrs`, `call v/vf/fn`, `patch list`, `prof start/report`, `input log` |
| Modules | `plugin list/load/unload`, `detach` |

`tools/test_smoke.ps1` runs a set of live checks against a running game.

## Content mods

The main mod loads any folder in `<game>\Mods\<name>` in front of the game's own data. To make one:

1. Dump the data once, with the game running: `hfctl pak index . list.txt`, then
   `hfctl pak extractlist list.txt build/extract/vfs`, then
   `py tools/assets/cryxml.py tree build/extract/vfs build/extract/xml`.
2. `py tools/assets/modtool.py add <mod> <file>` creates an editable XML copy in `mods-src/<mod>`.
3. `py tools/assets/modtool.py build <mod>` encodes it into `<game>\Mods\<mod>`.

Extracted game files are for your own use. Please don't commit them or share them.

## Known limitations

- Tested on one PC with the Steam version, single-player only.
- Walk speed and Sprint speed are lightly tested.
- After TimeSplitters 2 has run, resolution changes don't stick until the game is restarted.
- The console assumes a US keyboard layout.

## Legal

Released under the [MIT License](LICENSE), which covers this project's own code and notes. This is an unofficial fan
project, not affiliated with or endorsed by the game's developers or publishers. Homefront: The Revolution,
TimeSplitters and their content belong to their respective owners. You need your own copy of the game.
The code was written with the help of Claude (Anthropic).
