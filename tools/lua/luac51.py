"""Lua 5.1 bytecode reader for Homefront's compiled scripts (little-endian, 4-byte int, 8-byte size_t,
4-byte Instruction, lua_Number = 4-byte float).

  luac51.py list <file.lua>            luac -l style listing with constants resolved
  luac51.py summary <file.lua>         globals defined/used, API calls (Table.Func), string constants
  luac51.py index <dir> <out.tsv>      one summary row per script under <dir>
  luac51.py apiuse <dir> <out.tsv>     which scripts call which Table.Func (cross-reference with kb/lua_binds_runtime.tsv)
"""
import collections, os, struct, sys

OPS = ["MOVE", "LOADK", "LOADBOOL", "LOADNIL", "GETUPVAL", "GETGLOBAL", "GETTABLE", "SETGLOBAL", "SETUPVAL", "SETTABLE",
       "NEWTABLE", "SELF", "ADD", "SUB", "MUL", "DIV", "MOD", "POW", "UNM", "NOT", "LEN", "CONCAT", "JMP", "EQ", "LT", "LE",
       "TEST", "TESTSET", "CALL", "TAILCALL", "RETURN", "FORLOOP", "FORPREP", "TFORLOOP", "SETLIST", "CLOSE", "CLOSURE", "VARARG"]
ABx = {"LOADK", "GETGLOBAL", "SETGLOBAL", "CLOSURE"}
AsBx = {"JMP", "FORLOOP", "FORPREP"}


class Proto:
    pass


class Reader:
    def __init__(self, data):
        self.d, self.p = data, 0
        if data[:4] != b"\x1bLua" or data[4] != 0x51:
            raise ValueError("not a Lua 5.1 chunk")
        self.endian, self.isz, self.ssz, self.insz, self.nsz, self.integral = data[6], data[7], data[8], data[9], data[10], data[11]
        if (self.endian, self.isz, self.insz) != (1, 4, 4):
            raise ValueError("unexpected chunk header %r" % data[:12])
        self.p = 12

    def u8(self):
        v = self.d[self.p]; self.p += 1; return v

    def i32(self):
        v = struct.unpack_from("<i", self.d, self.p)[0]; self.p += 4; return v

    def size_t(self):
        v = struct.unpack_from("<Q" if self.ssz == 8 else "<I", self.d, self.p)[0]; self.p += self.ssz; return v

    def string(self):
        n = self.size_t()
        if n == 0:
            return None
        s = self.d[self.p:self.p + n - 1]; self.p += n
        return s.decode("latin1")

    def number(self):
        if self.nsz == 4:
            v = struct.unpack_from("<i" if self.integral else "<f", self.d, self.p)[0]
        else:
            v = struct.unpack_from("<q" if self.integral else "<d", self.d, self.p)[0]
        self.p += self.nsz
        return v

    def function(self, parent_source=None):
        f = Proto()
        f.source = self.string() or parent_source
        f.line, f.lastline = self.i32(), self.i32()
        f.nups, f.nparams, f.vararg, f.maxstack = self.u8(), self.u8(), self.u8(), self.u8()
        n = self.i32()
        f.code = list(struct.unpack_from("<%dI" % n, self.d, self.p)); self.p += 4 * n
        f.k = []
        for _ in range(self.i32()):
            t = self.u8()
            if t == 0: f.k.append(None)
            elif t == 1: f.k.append(bool(self.u8()))
            elif t == 3: f.k.append(self.number())
            elif t == 4: f.k.append(self.string())
            else: raise ValueError("unknown constant type %d at %#x" % (t, self.p))
        f.protos = [self.function(f.source) for _ in range(self.i32())]
        n = self.i32(); f.lineinfo = list(struct.unpack_from("<%di" % n, self.d, self.p)); self.p += 4 * n
        f.locvars = []
        for _ in range(self.i32()):
            f.locvars.append((self.string(), self.i32(), self.i32()))
        f.upvalues = [self.string() for _ in range(self.i32())]
        return f


def load(path):
    r = Reader(open(path, "rb").read())
    f = r.function()
    if r.p != len(r.d):
        raise ValueError("trailing bytes: parsed %d of %d" % (r.p, len(r.d)))
    return f


def decode(ins):
    op = ins & 0x3F
    a = (ins >> 6) & 0xFF
    c = (ins >> 14) & 0x1FF
    b = (ins >> 23) & 0x1FF
    bx = (ins >> 14) & 0x3FFFF
    return OPS[op] if op < len(OPS) else "OP%d" % op, a, b, c, bx, bx - 131071


def kstr(v):
    if isinstance(v, str):
        return '"%s"' % v.replace("\n", "\\n")[:80]
    if isinstance(v, float):
        return "%g" % v
    return {None: "nil", True: "true", False: "false"}.get(v, str(v))


def rk(f, x):
    return kstr(f.k[x - 256]) if x >= 256 else "R%d" % x


def listing(f, out, depth=0, name="main"):
    pad = "  " * depth
    out.append("%sfunction %s <%s:%d-%d> params=%d%s upvalues=%d stack=%d" % (pad, name, f.source or "?", f.line, f.lastline, f.nparams, "+..." if f.vararg else "", f.nups, f.maxstack))
    for pc, ins in enumerate(f.code):
        op, a, b, c, bx, sbx = decode(ins)
        if op in ABx:
            arg = "R%d %s" % (a, kstr(f.k[bx]) if op != "CLOSURE" else "proto%d" % bx)
        elif op in AsBx:
            arg = "R%d -> %d" % (a, pc + 1 + sbx) if op != "JMP" else "-> %d" % (pc + 1 + sbx)
        elif op in ("GETTABLE", "SELF"):
            arg = "R%d R%d %s" % (a, b, rk(f, c))
        elif op in ("SETTABLE", "ADD", "SUB", "MUL", "DIV", "MOD", "POW", "EQ", "LT", "LE"):
            arg = "%s %s %s" % ("R%d" % a if op not in ("EQ", "LT", "LE") else a, rk(f, b), rk(f, c))
        elif op in ("GETUPVAL", "SETUPVAL"):
            arg = "R%d U%d%s" % (a, b, " (%s)" % f.upvalues[b] if b < len(f.upvalues) and f.upvalues[b] else "")
        else:
            arg = "R%d %d %d" % (a, b, c)
        out.append("%s  %4d  %-9s %s" % (pad, pc, op, arg))
    for i, p in enumerate(f.protos):
        listing(p, out, depth + 1, "%s.proto%d" % (name, i))


def walk(f):
    yield f
    for p in f.protos:
        yield from walk(p)


def summarize(root):
    """Returns (functions, globals_set, globals_get, api_calls, strings). api_calls are Table.Field
    pairs formed by GETGLOBAL Table followed by GETTABLE/SELF with a constant key on that register."""
    gset, gget, api, strings, nfun = set(), set(), collections.Counter(), set(), 0
    for f in walk(root):
        nfun += 1
        reg = {}
        for ins in f.code:
            op, a, b, c, bx, sbx = decode(ins)
            if op == "GETGLOBAL":
                gget.add(f.k[bx]); reg[a] = f.k[bx]
            elif op == "SETGLOBAL":
                gset.add(f.k[bx]); reg.pop(a, None)
            elif op in ("GETTABLE", "SELF"):
                if b in reg and c >= 256 and isinstance(f.k[c - 256], str):
                    api[reg[b] + "." + f.k[c - 256]] += 1
                reg.pop(a, None)
                if op == "SELF":
                    reg.pop(a + 1, None)
            elif op == "MOVE":
                if b in reg: reg[a] = reg[b]
                else: reg.pop(a, None)
            elif op in ("CALL", "TAILCALL"):
                for r in [r for r in reg if r >= a]:
                    reg.pop(r)
            elif op not in ("JMP", "EQ", "LT", "LE", "TEST", "RETURN", "SETTABLE", "SETUPVAL", "SETLIST", "CLOSE"):
                reg.pop(a, None)
        for k in f.k:
            if isinstance(k, str):
                strings.add(k)
    return nfun, gset, gget, api, strings


def scripts(root):
    for d, _, files in os.walk(root):
        for fn in sorted(files):
            if fn.lower().endswith(".lua"):
                yield os.path.join(d, fn)


def main(a):
    if len(a) < 2:
        print(__doc__); return
    if a[0] == "list":
        out = []
        listing(load(a[1]), out)
        print("\n".join(out))
    elif a[0] == "summary":
        n, gset, gget, api, strings = summarize(load(a[1]))
        print("functions: %d" % n)
        print("globals defined: " + " ".join(sorted(gset)))
        print("globals used: " + " ".join(sorted(gget - gset)))
        print("api calls: " + " ".join("%s(%d)" % kv for kv in sorted(api.items())))
        print("strings: " + " | ".join(sorted(s for s in strings if len(s) > 3)[:200]))
    elif a[0] in ("index", "apiuse"):
        root, rows, use, bad = a[1], [], collections.defaultdict(list), 0
        for p in scripts(root):
            rel = os.path.relpath(p, root).replace("\\", "/")
            try:
                n, gset, gget, api, strings = summarize(load(p))
            except Exception as e:
                bad += 1
                rows.append((rel, 0, "PARSE ERROR " + str(e), "", ""))
                continue
            rows.append((rel, n, " ".join(sorted(gset)), " ".join(sorted(gget - gset))[:400], " ".join(sorted(api))[:1500]))
            for k, c in api.items():
                use[k].append(rel)
        with open(a[2], "w", newline="\n", encoding="utf-8") as f:
            if a[0] == "index":
                f.write("script\tfunctions\tglobals_defined\tglobals_used\ttable_fields_used\n")
                for r in rows:
                    f.write("%s\t%d\t%s\t%s\t%s\n" % r)
            else:
                f.write("table_field\tscript_count\tscripts\n")
                for k in sorted(use, key=lambda k: (-len(use[k]), k)):
                    f.write("%s\t%d\t%s\n" % (k, len(use[k]), " ".join(use[k][:12])))
        print("scripts=%d parse_errors=%d distinct table.field uses=%d" % (len(rows), bad, len(use)))


if __name__ == "__main__":
    main(sys.argv[1:])
