"""vtdump.py <vtable_rva_hex> <first> <last> [ninsn] - print the first instructions of each vtable slot."""
import sys
sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
argv = sys.argv[:]
sys.argv = ["x", "none"]
import hfre
im = hfre.Image()
vt, a, b = int(argv[1], 16), int(argv[2]), int(argv[3])
n = int(argv[4]) if len(argv) > 4 else 6
for i in range(a, b + 1):
    p = im.q(vt + i * 8) - im.base
    f = im.func_of(p)
    print("--- slot %d (+%#x) %x size=%s" % (i, i * 8, p, (f[1] - f[0]) if f else "?"))
    for ins in im.dis(p, n):
        print("    " + im.fmt(ins)[:110])
        if ins.mnemonic in ("ret", "jmp", "int3"):
            break
