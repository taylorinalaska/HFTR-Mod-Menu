"""Search the reverse-engineering knowledge base.

  kb.py find <regex>        symbols whose name or note matches (case-insensitive)
  kb.py at <rva-hex>        the symbol at, or the nearest one before, an address
  kb.py lua <regex>         Lua script API: table.function, signature, native rva
  kb.py stats               counts by source / status / subsystem
"""
import collections, csv, os, re, sys

KB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kb")


def rows(name):
    with open(os.path.join(KB, name), encoding="utf-8") as f:
        return list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))


def show(r):
    print("%8s  %-6s %-10s %-9s %-44s %s" % (r["rva"], r["kind"], r["status"], r["subsystem"] or "-", r["name"], (r["note"] or "")[:110]))


def main(a):
    if len(a) < 1 or a[0] not in ("find", "at", "lua", "stats"):
        print(__doc__)
        return
    if a[0] == "lua":
        pat = re.compile(a[1] if len(a) > 1 else ".", re.I)
        for r in rows("lua_binds_runtime.tsv"):
            if pat.search(r["table"] + "." + r["function"]) or pat.search(r["signature"]):
                print("%8s  %-8s %s" % (r["native_rva"], r["form"], r["signature"]))
        return
    sym = rows("symbols.tsv")
    if a[0] == "find":
        pat = re.compile(a[1], re.I)
        for r in sym:
            if pat.search(r["name"]) or pat.search(r["note"] or ""):
                show(r)
    elif a[0] == "at":
        target = int(a[1], 16)
        best = None
        for r in sym:
            v = int(r["rva"], 16)
            if v <= target and (best is None or v > int(best["rva"], 16)):
                best = r
        if best:
            show(best)
            print("offset +0x%x" % (target - int(best["rva"], 16)))
    else:
        for col in ("source", "status", "kind", "subsystem"):
            c = collections.Counter(r[col] or "-" for r in sym)
            print(col + ": " + ", ".join("%s %d" % kv for kv in c.most_common()))


if __name__ == "__main__":
    main(sys.argv[1:])
