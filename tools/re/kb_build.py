"""Build the reverse-engineering knowledge base (kb/*.tsv) from the executable plus live dumps.

Sources, in decreasing order of trust:
  manual     kb/manual.tsv            hand-verified entries (kept under version control, never overwritten)
  cmd        docs/data/commands_ingame.tsv   console command -> native handler (read from the live command map)
  cvar       docs/data/cvars_ingame.tsv      cvar -> backing global (read from live ICVar objects), when present
  lua-rt     kb/lua_binds_runtime.tsv Lua name -> native read from live closures (tools/lua/dump_api.lua)
  lua        kb/lua_binds.tsv         Lua name -> native recovered statically (tools/re/scriptbinds.py)
  str        Class::Method strings referenced by exactly one function (log/assert text) -> function name
  vtable     runs of code pointers in .rdata that code takes the address of -> vtable + slot count

Outputs: kb/symbols.tsv (rva, kind, name, subsystem, status, source, note), kb/vtables.tsv, kb/func_strings.tsv
"""
import collections, os, re, struct, sys
import numpy as np
sys.path.insert(0, __file__.replace("\\", "/").rsplit("/", 1)[0])
import hfre

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KB = os.path.join(ROOT, "kb")


class XrefIndex:
    """All rip-relative operand targets in .text, queryable by target rva."""

    def __init__(self, im):
        im.build_xref_index()
        tg, src = [], []
        for extra in (0, 1, 4):
            tg.append(im.text_rva + im.x_pos + 5 + extra + im.x_disp)
            src.append(im.text_rva + im.x_pos)
        tg, src = np.concatenate(tg), np.concatenate(src)
        lo, hi = im.sec(".rdata")[1], im.sec(".pdata")[1]
        keep = (tg >= lo) & (tg < hi)
        tg, src = tg[keep], src[keep]
        order = np.argsort(tg, kind="stable")
        self.tg, self.src = tg[order], src[order]

    def refs(self, target):
        a, b = np.searchsorted(self.tg, target, "left"), np.searchsorted(self.tg, target, "right")
        return sorted(set(int(x) for x in self.src[a:b]))


def subsystem_of(name):
    n = name.lower()
    table = [("ai", ("ai", "mnm", "navigation", "pathfind", "behavior", "perception", "cover", "tacticalpoint")),
             ("render", ("render", "d3d", "shader", "texture", "postprocess", "shadow", "dxgi")),
             ("entity", ("entity", "areamanager", "proximitytrigger")),
             ("script", ("script", "lua")),
             ("anim", ("anim", "skeleton", "character", "mannequin", "facial", "attachment")),
             ("physics", ("phys", "rigid", "ragdoll", "living")),
             ("audio", ("sound", "audio", "fmod", "music", "dialog")),
             ("stream", ("stream", "pak", "zip", "asyncio", "cache")),
             ("net", ("net", "lobby", "session", "matchmak", "channel", "rmi")),
             ("ui", ("hud", "flash", "ui", "frontend", "menu")),
             ("weapon", ("weapon", "item", "ammo", "fire", "projectile", "inventory", "melee")),
             ("actor", ("player", "actor", "movement", "health", "stance")),
             ("game", ("game", "mission", "objective", "save", "checkpoint", "hf2", "scavenge", "resistance")),
             ("system", ("system", "console", "log", "timer", "job", "thread", "memory", "profile"))]
    for sub, keys in table:
        if any(k in n for k in keys):
            return sub
    return ""


def main():
    im = hfre.Image()
    xi = XrefIndex(im)
    tsec = im.sec(".text")
    in_text = lambda r: tsec[1] <= r < tsec[1] + tsec[2]
    symbols = {}  # rva -> row ; first writer wins (sources are added most-trusted first)

    def add(rva, kind, name, status, source, note="", sub=None):
        if rva and rva not in symbols:
            symbols[rva] = (rva, kind, name, sub if sub is not None else subsystem_of(name), status, source, note)

    # --- manual ---------------------------------------------------------------------------------
    manual = os.path.join(KB, "manual.tsv")
    if os.path.exists(manual):
        for line in open(manual, encoding="utf-8"):
            p = line.rstrip("\n").split("\t")
            if len(p) >= 4 and re.fullmatch(r"[0-9a-fA-F]+", p[0]):
                add(int(p[0], 16), p[1], p[2], p[3], "manual", p[5] if len(p) > 5 else "", p[4] if len(p) > 4 else None)

    # --- console commands (live) ----------------------------------------------------------------
    cmds = os.path.join(ROOT, "docs", "data", "commands_ingame.tsv")
    stub_count = collections.Counter()
    rows = []
    if os.path.exists(cmds):
        for line in open(cmds, encoding="utf-8", errors="replace"):
            p = line.rstrip("\r\n").lstrip("﻿").split("\t")
            if len(p) >= 3 and p[2].startswith("exe+"):
                rows.append((int(p[2][4:], 16), p[0], p[3] if len(p) > 3 else ""))
                stub_count[int(p[2][4:], 16)] += 1
        for rva, name, help_ in rows:
            if stub_count[rva] == 1:
                add(rva, "func", "ConCmd_" + re.sub(r"\W", "_", name), "confirmed", "cmd", "void(IConsoleCmdArgs*) | " + help_[:90])

    # --- cvar backing globals (live) ------------------------------------------------------------
    cvars = os.path.join(ROOT, "docs", "data", "cvars_ingame.tsv")
    ncv = 0
    if os.path.exists(cvars):
        for line in open(cvars, encoding="utf-8", errors="replace"):
            p = line.rstrip("\r\n").split("\t")
            # only by-reference ICVar classes keep a pointer to an engine global at +0x30
            if len(p) >= 6 and p[5].startswith("exe+") and p[4] in ("exe+21677C0", "exe+2167880", "exe+21676F0"):
                add(int(p[5][4:], 16), "data", "cvar_" + re.sub(r"\W", "_", p[0]), "confirmed", "cvar", "%s cvar %s backing variable" % (p[1], p[0]))
                ncv += 1

    # --- Lua binds read from live closures (exact) --------------------------------------------------
    rt = os.path.join(KB, "lua_binds_runtime.tsv")
    nrt = 0
    if os.path.exists(rt):
        lines = [l.rstrip("\n").split("\t") for l in open(rt, encoding="utf-8")][1:]
        dup = collections.Counter(l[3] for l in lines)
        for t, fn, sig, native, invoker, form in lines:
            if dup[native] == 1:
                add(int(native, 16), "func", "Lua_%s_%s" % (t, fn), "confirmed", "lua-rt", "int(IFunctionHandler*, ...) | %s [%s form]" % (sig, form), "script")
                nrt += 1

    # --- Lua binds --------------------------------------------------------------------------------
    lua = os.path.join(KB, "lua_binds.tsv")
    nlua = 0
    if os.path.exists(lua):
        dup = collections.Counter(l.split("\t")[4] for l in open(lua) if "\t" in l)
        for line in open(lua):
            p = line.rstrip("\n").split("\t")
            if len(p) >= 5 and p[0] != "registrar_rva" and p[4] != "0" and dup[p[4]] == 1:
                add(int(p[4], 16), "func", "Lua_%s_%s" % (p[1] or "unk", p[2]), "static", "lua", "int(IFunctionHandler*%s) | script bind %s.%s" % (", " + p[3] if p[3] else "", p[1], p[2]), "script")
                nlua += 1
        for fn, table in sorted({(l.split("\t")[0], l.split("\t")[1]) for l in open(lua) if "\t" in l and not l.startswith("registrar")}):
            add(int(fn, 16), "func", "CScriptBind_%s_ctor" % (table or "unk"), "static", "lua", "registers the %s script table" % table, "script")

    # --- Class::Method strings ----------------------------------------------------------------------
    pat = re.compile(rb"(?<![\w:])((?:C|S|I)?[A-Z][A-Za-z0-9_]{2,40}(?:<[\w:, ]{1,30}>)?::~?[A-Za-z_][A-Za-z0-9_]{1,50})")
    rd = im.sec(".rdata")
    blob = im.data[rd[3]:rd[3] + rd[4]]
    by_func = collections.defaultdict(list)
    fs_rows = []
    for m in re.finditer(rb"[\x20-\x7e]{6,400}\x00", blob):
        mm = pat.search(m.group())
        if not mm:
            continue
        srva = rd[1] + m.start()
        name = mm.group(1).decode()
        fns = {}
        for x in xi.refs(srva):
            f = im.func_of(x)
            if f:
                fns[f[0]] = x
        if len(fns) == 1:
            fn = next(iter(fns))
            by_func[fn].append(name)
            fs_rows.append((fn, name, srva, m.group()[:-1].decode("latin1")[:100]))
    nstr = 0
    for fn, names in by_func.items():
        # a function may log several qualified names; the most frequent one (ties: first seen) is its own
        best = collections.Counter(names).most_common(1)[0][0]
        conflict = len(set(names)) > 1
        add(fn, "func", best, "hypothesis" if conflict else "static", "str", ("also mentions: " + ", ".join(sorted(set(names) - {best}))[:80]) if conflict else "named by the only function referencing this string")
        nstr += 1
    with open(os.path.join(KB, "func_strings.tsv"), "w", newline="\n", encoding="utf-8") as f:
        f.write("func_rva\tqualified_name\tstring_rva\tstring\n")
        for r in sorted(fs_rows):
            f.write("%x\t%s\t%x\t%s\n" % r)

    # --- vtables --------------------------------------------------------------------------------------
    q = np.frombuffer(blob[:len(blob) // 8 * 8], dtype="<u8").astype(np.int64) - im.base
    is_code = (q >= tsec[1]) & (q < tsec[1] + tsec[2])
    vts = []
    i, n = 0, len(q)
    while i < n:
        if not is_code[i]:
            i += 1
            continue
        j = i
        while j < n and is_code[j]:
            j += 1
        # split the run at every address that code references (each is the start of a vtable)
        starts = [k for k in range(i, j) if xi.refs(rd[1] + k * 8)]
        for a, b in zip(starts, starts[1:] + [j]):
            if b - a >= 2 or True:
                vts.append((rd[1] + a * 8, b - a))
        i = j
    nv = 0
    with open(os.path.join(KB, "vtables.tsv"), "w", newline="\n", encoding="utf-8") as f:
        f.write("vtable_rva\tslots\tclass_guess\tevidence\n")
        for rva, slots in vts:
            classes = collections.Counter()
            for k in range(slots):
                tgt = im.q(rva + k * 8) - im.base
                s = symbols.get(tgt)
                if s and s[5] == "str" and "::" in s[2]:
                    classes[s[2].split("::")[0]] += 1
            guess, ev = "", ""
            if classes:
                guess, cnt = classes.most_common(1)[0]
                ev = "%d/%d slots named %s::*" % (cnt, slots, guess)
            man = symbols.get(rva)
            if man and man[5] == "manual":
                guess, ev = man[2], "manual"
            f.write("%x\t%d\t%s\t%s\n" % (rva, slots, guess, ev))
            if guess and not man and classes.most_common(1)[0][1] >= 2:
                add(rva, "vtable", guess + "_vtbl", "hypothesis", "vtable", ev)
                nv += 1

    with open(os.path.join(KB, "symbols.tsv"), "w", newline="\n", encoding="utf-8") as f:
        f.write("rva\tkind\tname\tsubsystem\tstatus\tsource\tnote\n")
        for rva in sorted(symbols):
            r = symbols[rva]
            f.write("%x\t%s\t%s\t%s\t%s\t%s\t%s\n" % r)
    src = collections.Counter(r[5] for r in symbols.values())
    print("symbols=%d %s" % (len(symbols), dict(src)))
    print("vtables=%d (named %d) functions_in_pdata=%d lua=%d cvar_globals=%d" % (len(vts), nv, len(im.chunks), nlua, ncv))
    sub = collections.Counter(r[3] or "(none)" for r in symbols.values())
    print("by subsystem:", dict(sub.most_common()))


if __name__ == "__main__":
    main()
