"""Recover data-structure layouts from the engine's XML parameter readers.

Game data classes load themselves with long runs of
    lea r8, [structReg + offset]      ; destination member
    lea rdx, "param_name"             ; XML attribute / <param name=...>
    lea rcx, [reader]
    call ReadTyped                    ; one callee per value type
Scanning for that shape yields (reader function, member offset, name, typed-read callee) for every
parameter the game parses: fire modes, recoil, spread, zoom, ammo, melee, vehicles, AI, ...

  paramstructs.py scan [out.tsv]      whole executable -> kb/param_structs.tsv
  paramstructs.py fn <rva>            one function, printed
"""
import bisect, collections, os, re, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfre

NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_.]{1,47}$")


def chunk_of(im, rva):
    i = bisect.bisect_right(im.fstarts, rva) - 1
    if i >= 0 and im.chunks[i][0] <= rva < im.chunks[i][1]:
        return im.chunks[i][0], im.chunks[i][1]
    return None


def analyse_chunk(im, start, end):
    """Returns [(site_rva, base_reg, offset, name, callee_rva)] found in one code chunk."""
    out = []
    dest = None          # (reg, offset, insn index) of the last lea r8,[reg+off]
    name = None          # (string, insn index)
    for n, ins in enumerate(im.md.disasm(im.read(start, end - start), im.base + start)):
        ops = ins.op_str
        if ins.mnemonic == "lea":
            m = re.fullmatch(r"r8, \[(r\w+)(?: \+ (0x[0-9a-f]+|\d+))?\]", ops)
            if m and m.group(1) != "rip":
                dest = (m.group(1), int(m.group(2), 0) if m.group(2) else 0, n)
                continue
            m = re.fullmatch(r"rdx, \[rip ([+-]) (0x[0-9a-f]+)\]", ops)
            if m:
                tgt = ins.address + ins.size + int(m.group(2), 16) * (1 if m.group(1) == "+" else -1) - im.base
                s = im.cstr(tgt, 64)
                name = (s, n) if NAME.match(s) else None
                continue
        elif ins.mnemonic == "mov" and ops.startswith("r8,"):
            dest = None  # r8 loaded with something that is not a member address
        elif ins.mnemonic == "call":
            if dest and name and n - dest[2] <= 6 and n - name[1] <= 4 and ops.startswith("0x"):
                out.append((ins.address - im.base, dest[0], dest[1], name[0], int(ops, 16) - im.base))
            dest = name = None
    return out


def scan(im):
    # candidate chunks: those containing several `lea rdx,[rip+disp]` (48 8D 15) into .rdata
    t = np.frombuffer(im.text, dtype=np.uint8)
    hits = np.nonzero((t[:-7] == 0x48) & (t[1:-6] == 0x8D) & (t[2:-5] == 0x15))[0]
    per_chunk = collections.Counter()
    for h in hits:
        c = chunk_of(im, int(im.text_rva + h))
        if c:
            per_chunk[c] += 1
    rows = []
    for (start, end), cnt in per_chunk.items():
        if cnt < 3:
            continue
        found = analyse_chunk(im, start, end)
        if len(found) >= 3:
            root = im.func_of(start)
            rows.extend((root[0] if root else start,) + f for f in found)
    return rows


def type_guesses(rows):
    """Per typed-read callee: smallest positive gap to the next member read by any callee in the same
    reader -> upper bound on the value size; a rough but useful type hint."""
    by_fn = collections.defaultdict(list)
    for fn, site, reg, off, name, callee in rows:
        by_fn[(fn, reg)].append((off, callee))
    gaps = collections.defaultdict(list)
    for members in by_fn.values():
        offs = sorted(set(o for o, _ in members))
        for off, callee in members:
            i = bisect.bisect_right(offs, off)
            if i < len(offs):
                gaps[callee].append(offs[i] - off)
    guess = {}
    for callee, g in gaps.items():
        c = collections.Counter(g)
        size = min(g)
        common = c.most_common(1)[0][0]
        guess[callee] = (size, common, len(g))
    return guess


def main(a):
    im = hfre.Image()
    kb = im.load_kb()
    if a and a[0] == "fn":
        fn = int(a[1], 16)
        f = im.func_of(fn) or (fn, fn + 0x4000)
        for site, reg, off, name, callee in analyse_chunk(im, f[0], f[1]):
            print("%x  [%s+%#05x]  %-36s read=%x" % (site, reg, off, name, callee))
        return
    rows = scan(im)
    guess = type_guesses(rows)
    out = a[1] if len(a) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kb", "param_structs.tsv")
    with open(out, "w", newline="\n", encoding="utf-8") as f:
        f.write("reader_rva\treader_name\tbase_reg\toffset\tparam\tread_fn\tsize_hint\n")
        for fn, site, reg, off, name, callee in sorted(rows, key=lambda r: (r[0], r[2], r[3])):
            g = guess.get(callee)
            f.write("%x\t%s\t%s\t0x%x\t%s\t%x\t%s\n" % (fn, kb.get(fn, ""), reg, off, name, callee, ("<=%d (usually %d)" % g[:2]) if g else ""))
    readers = collections.Counter(r[0] for r in rows)
    print("params=%d readers=%d typed-read functions=%d" % (len(rows), len(readers), len(set(r[5] for r in rows))))
    for callee, (size, common, n) in sorted(guess.items(), key=lambda kv: -kv[1][2])[:12]:
        print("  read fn %x: used %d times, min gap %d, usual gap %d" % (callee, n, size, common))
    for fn, n in readers.most_common(15):
        names = [r[4] for r in rows if r[0] == fn][:5]
        print("  reader %x %-34s %3d params: %s" % (fn, kb.get(fn, "")[:34], n, ", ".join(names)))


if __name__ == "__main__":
    main(sys.argv[1:])
