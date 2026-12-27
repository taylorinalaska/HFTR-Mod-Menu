# Reverse-engineering knowledge base

Everything here is keyed by RVA into `Homefront2_Release.exe` 1.0.0.1 (PE timestamp 0x58E252DC). TSV, grep-friendly.

| File | Content | How it is produced |
|---|---|---|
| `manual.tsv` | Hand-verified functions, vtables, globals with signatures and slot maps | edited by hand; never overwritten |
| `symbols.tsv` | Merged symbol table (rva, kind, name, subsystem, status, source, note) | `py tools/re/kb_build.py` |
| `lua_binds_runtime.tsv` | Lua `Table.Func(params)` → native rva, read from live closures | `hfctl lua @file tools\lua\dump_api.lua` → `tools/re/lua_runtime_to_kb.py` |
| `lua_binds.tsv` | The same recovered statically from registration code | `py tools/re/scriptbinds.py kb/lua_binds.tsv` |
| `func_strings.tsv` | `Class::Method` strings and the single function that references each | `kb_build.py` |
| `iactor_slots.tsv`, `citem_slots.tsv`, `cweapon_slots.tsv` | Interface vtable slots named from Lua binds | `py tools/re/bind_vslots.py <table> <vtable>` |
| `lua_scripts.tsv`, `lua_api_usage.tsv` | Index of the 322 shipped Lua scripts and which script uses which API | `py tools/lua/luac51.py index|apiuse build/extract/lua <out>` |
| `vtables.tsv` | Every code-referenced run of code pointers in .rdata (8,117), slot count, class guess | `kb_build.py` |

Status values: **confirmed** = exercised or read from the running game; **static** = derived from disassembly;
**hypothesis** = heuristic (conflicting name strings, vtable class guesses).

Sources in `symbols.tsv`, most trusted first: `manual`, `cmd` (live console command map → handler),
`cvar` (live by-reference ICVar → backing global), `lua-rt`, `lua`, `str` (function named by a log/assert string only it
references), `vtable`.

## Tools
```
py tools/re/kb.py find <regex>      # search names and notes
py tools/re/kb.py at <rva>          # nearest symbol at/before an address
py tools/re/kb.py lua <regex>       # Lua API search with native addresses
py tools/re/kb.py stats
py tools/re/hfre.py fn|dis <rva>    # disassembly, annotated with KB names and strings
py tools/re/hfre.py str <text>      # string -> referencing functions;  xref / calls / ptr <rva>
py tools/re/vtstrings.py <vtbl>     # per-slot size, call count and referenced strings
py tools/re/vtdump.py <vtbl> a b    # first instructions of slots a..b
```
Refreshing live data (game running, in a level): `hfctl cvar dump > docs\data\cvars_ingame.tsv`,
`hfctl cmd list > docs\data\commands_ingame.tsv`, the Lua dump above, then `kb_build.py`.

## Known gaps
- `str` names include some type names that are not functions' own names (e.g. serialisation labels); treat as leads.
- Only 64 of 8,117 vtables have a class guess; most classes log nothing with their name.
- Vehicle and AI instance binds are not dumped yet (actor, inventory, item, weapon are: `tools/lua/dump_instance.lua`).
- No Lua decompiler: `luac51.py` gives listings and summaries only.
