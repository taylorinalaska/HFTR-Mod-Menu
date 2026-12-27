"""vtstrings.py <vtable_rva_hex> [maxslots] - per slot: target, size, argument-register usage hints, referenced strings."""
import sys, re
sys.path.insert(0, __file__.replace("\\", "/").rsplit("/", 1)[0])
argv = sys.argv[:]
sys.argv = ["x", "none"]
import hfre
im = hfre.Image()
vt = int(argv[1], 16)
n = int(argv[2]) if len(argv) > 2 else 200
t = im.sec(".text")
for i in range(n):
    p = im.q(vt + i * 8) - im.base
    if not (t[1] <= p < t[1] + t[2]):
        break
    f = im.func_of(p)
    size = (f[1] - f[0]) if f else 0
    strs, calls = [], 0
    for ins in im.dis(p, 400 if f else 12, size or 64):
        m = re.search(r"rip ([+-]) (0x[0-9a-f]+)", ins.op_str)
        if m and ins.mnemonic == "lea":
            tg = ins.address + ins.size + int(m.group(2), 16) * (1 if m.group(1) == "+" else -1) - im.base
            c = im.cstr(tg, 48)
            if len(c) >= 3 and all(32 <= ord(ch) < 127 for ch in c) and c not in strs:
                strs.append(c)
        if ins.mnemonic == "call":
            calls += 1
        if not f and ins.mnemonic in ("ret", "jmp"):
            break
    first = im.dis(p, 2)
    head = "; ".join("%s %s" % (x.mnemonic, x.op_str) for x in first)[:50] if not f or size < 24 else ""
    print("[%3d] %7x sz=%-5s calls=%-2d %s %s" % (i, p, size or "?", calls, head, " | ".join(strs[:4])[:110]))
