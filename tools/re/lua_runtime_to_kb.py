"""Convert raw `tools/lua/dump_api.lua` output (one or more files) into kb/lua_binds_runtime.tsv.

Closure userdata layouts written by CScriptTable::AddFunction (observed live):
  member form   +0 invoker thunk, +8 int dataSize(16), +12 this, +20 member function   -> native = +20
  functor form  +0 per-function static thunk, +8 shared per-signature helper             -> native = +0
  handler form  +0 int(IFunctionHandler*) handler                                        -> native = +0
followed by the signature string "Table.Func(params)".
"""
import os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def parse(info):
    m = re.match(r"(\d+)\|(.*?)\|(.*)$", info)
    if not m:
        return None
    ptrs = dict((int(o), int(r, 16)) for o, r in re.findall(r"\+(\d+):exe\+([0-9A-F]+)", m.group(2)))
    sig = m.group(3)
    if 20 in ptrs and 0 in ptrs:
        return ptrs[20], ptrs[0], "member", sig
    if 8 in ptrs and 0 in ptrs:
        return ptrs[0], ptrs[8], "functor", sig
    if 0 in ptrs:
        return ptrs[0], 0, "handler", sig
    return None


def main(paths):
    rows, libs = {}, 0
    for p in paths:
        for line in open(p, encoding="utf-8", errors="replace"):
            f = line.rstrip("\r\n").split("\t")
            if len(f) < 3 or f[2] != "C":
                continue
            r = parse(f[3]) if len(f) > 3 and f[3] else None
            if not r:
                libs += 1
                continue
            native, invoker, form, sig = r
            # the signature string carries the bind's real table name (instance tables are listed as @index:...)
            table = sig.split(".")[0] if "." in sig.split("(")[0] else ""
            if not table:  # instance binds register as ".Func()"; use the label from the dump script
                table = f[0].replace("@index:", "")
            rows[(table, f[1])] = (table, f[1], sig, native, invoker, form)
    out = os.path.join(ROOT, "kb", "lua_binds_runtime.tsv")
    with open(out, "w", newline="\n", encoding="utf-8") as fh:
        fh.write("table\tfunction\tsignature\tnative_rva\tinvoker_rva\tform\n")
        for k in sorted(rows):
            t = rows[k]
            fh.write("%s\t%s\t%s\t%x\t%x\t%s\n" % t)
    tables = {}
    for t in rows.values():
        tables[t[0]] = tables.get(t[0], 0) + 1
    print("native binds=%d tables=%d (plain Lua library C functions skipped: %d)" % (len(rows), len(tables), libs))
    print(", ".join("%s %d" % kv for kv in sorted(tables.items(), key=lambda x: -x[1])))


if __name__ == "__main__":
    main(sys.argv[1:])
