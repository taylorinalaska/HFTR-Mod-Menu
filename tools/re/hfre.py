"""Shared static-analysis helpers for Homefront2_Release.exe (string xrefs, disassembly, .pdata lookup)."""
import bisect, os, re, struct, sys
import pefile, capstone

EXE = os.path.join(os.environ.get(
    "HF_GAME_DIR", r"C:\Program Files (x86)\Steam\steamapps\common\Homefront_The_Revolution"), "Bin64", "Homefront2_Release.exe")


class Image:
    def __init__(self, path=EXE):
        self.data = open(path, "rb").read()
        self.pe = pefile.PE(data=self.data, fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.secs = [(s.Name.rstrip(b"\0").decode(), s.VirtualAddress, s.Misc_VirtualSize, s.PointerToRawData, s.SizeOfRawData) for s in self.pe.sections]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = False
        t = self.sec(".text")
        self.text_rva, self.text = t[1], self.data[t[3]:t[3] + t[4]]
        p = self.sec(".pdata")
        raw = self.data[p[3]:p[3] + p[2]]
        ents = [struct.unpack_from("<III", raw, i) for i in range(0, len(raw) - 11, 12)]
        self.chunks = sorted(e for e in ents if e[0])
        self.fstarts = [f[0] for f in self.chunks]
        self.funcs = self.chunks

    def chunk_root(self, ent):
        """Follow UNW_FLAG_CHAININFO links to the primary RUNTIME_FUNCTION of a chunk."""
        for _ in range(8):
            ui = self.read(ent[2], 4)
            if len(ui) < 4 or not (ui[0] >> 3) & 4:
                return ent
            n = ui[2] + (ui[2] & 1)
            ent = struct.unpack("<III", self.read(ent[2] + 4 + n * 2, 12))
        return ent

    def sec(self, name):
        return next(s for s in self.secs if s[0] == name)

    def rva2off(self, rva):
        for n, va, vsz, raw, rsz in self.secs:
            if va <= rva < va + max(vsz, rsz):
                o = rva - va
                return raw + o if o < rsz else None
        return None

    def off2rva(self, off):
        for n, va, vsz, raw, rsz in self.secs:
            if raw <= off < raw + rsz:
                return va + off - raw
        return None

    def read(self, rva, n):
        o = self.rva2off(rva)
        return self.data[o:o + n] if o is not None else b""

    def q(self, rva):
        b = self.read(rva, 8)
        return struct.unpack("<Q", b)[0] if len(b) == 8 else 0

    def cstr(self, rva, maxlen=200):
        b = self.read(rva, maxlen)
        e = b.find(b"\0")
        return b[:e if e >= 0 else maxlen].decode("latin1")

    def find_str(self, s, exact=True):
        """RVAs of occurrences of the C string s (NUL-terminated; exact => preceded by NUL too)."""
        if isinstance(s, str):
            s = s.encode()
        out, i = [], 0
        pat = s + b"\0"
        while True:
            i = self.data.find(pat, i)
            if i < 0:
                break
            if not exact or i == 0 or self.data[i - 1] == 0:
                r = self.off2rva(i)
                if r is not None:
                    out.append(r)
            i += 1
        return out

    def build_xref_index(self):
        """Index every rip-relative disp32 target in .text: target_rva -> [insn-ish rva]. Heuristic byte scan."""
        if hasattr(self, "xidx"):
            return self.xidx
        import numpy as np
        t = np.frombuffer(self.text, dtype=np.uint8)
        n = len(t) - 8
        # modrm with mod=00 rm=101 => rip-relative; assume disp32 follows modrm directly
        modrm = t[1:n + 1]
        mask = (modrm & 0xC7) == 0x05
        pos = np.nonzero(mask)[0] + 1  # index of modrm
        disp = (t[pos + 1].astype(np.int64) | (t[pos + 2].astype(np.int64) << 8) | (t[pos + 3].astype(np.int64) << 16) | (t[pos + 4].astype(np.int64) << 24))
        disp = np.where(disp >= 2**31, disp - 2**32, disp)
        self.x_pos = pos
        self.x_disp = disp
        self.xidx = True
        return True

    def xrefs(self, target_rva, imm_extra=(0, 1, 4)):
        """Find code locations referencing target_rva rip-relatively (trailing imm of 0/1/4 bytes)."""
        import numpy as np
        self.build_xref_index()
        out = set()
        for extra in imm_extra:
            # next insn rva = text_rva + pos + 5 + extra
            tgt = self.text_rva + self.x_pos + 5 + extra + self.x_disp
            hits = self.x_pos[tgt == target_rva]
            for h in hits:
                out.add(int(self.text_rva + h))
        return sorted(out)

    def func_of(self, rva):
        i = bisect.bisect_right(self.fstarts, rva) - 1
        if i >= 0 and self.funcs[i][0] <= rva < self.funcs[i][1]:
            r = self.chunk_root(self.funcs[i])
            return r[0], r[1]
        return None

    def dis(self, rva, n=40, maxbytes=None):
        code = self.read(rva, maxbytes or n * 15)
        out = []
        for ins in self.md.disasm(code, self.base + rva):
            out.append(ins)
            if len(out) >= n:
                break
        return out

    def load_kb(self):
        """rva -> name from kb/symbols.tsv (built by kb_build.py); used to annotate disassembly."""
        if not hasattr(self, "kb"):
            self.kb = {}
            import os
            path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kb", "symbols.tsv")
            if os.path.exists(path):
                for line in open(path, encoding="utf-8"):
                    p = line.split("	")
                    if len(p) > 2 and p[0] != "rva":
                        self.kb[int(p[0], 16)] = p[2]
        return self.kb

    def fmt(self, ins):
        s = "%x: %-8s %s" % (ins.address - self.base, ins.mnemonic, ins.op_str)
        kb = self.load_kb()
        if ins.mnemonic in ("call", "jmp") and ins.op_str.startswith("0x"):
            name = kb.get(int(ins.op_str, 16) - self.base)
            if name:
                s += "   ; " + name
        m = re.search(r"rip ([+-]) (0x[0-9a-f]+)", ins.op_str)
        if m:
            t = ins.address + ins.size + (int(m.group(2), 16) if m.group(1) == "+" else -int(m.group(2), 16)) - self.base
            s += "   ; -> %x" % t
            if t in kb:
                s += " " + kb[t]
            c = self.cstr(t, 60)
            if len(c) >= 3 and all(32 <= ord(ch) < 127 for ch in c):
                s += ' "%s"' % c
        return s

    def print_func(self, rva, maxins=400):
        f = self.func_of(rva)
        start, end = f if f else (rva, rva + maxins * 4)
        for ins in self.dis(start, maxins, end - start):
            print(self.fmt(ins))


if __name__ == "__main__" and len(sys.argv) > 1 and sys.argv[1] in ("str","fn","dis","xref","grep","ptr","calls","vt"):
    im = Image()
    cmd = sys.argv[1]
    if cmd == "str":
        for s in sys.argv[2:]:
            for r in im.find_str(s, exact=False):
                x = im.xrefs(r)
                print("%s @%x xrefs: %s" % (s, r, ["%x(fn %x)" % (a, (im.func_of(a) or (0,))[0]) for a in x[:20]]))
    elif cmd == "fn":
        im.print_func(int(sys.argv[2], 16), int(sys.argv[3]) if len(sys.argv) > 3 else 400)
    elif cmd == "dis":
        for ins in im.dis(int(sys.argv[2], 16), int(sys.argv[3]) if len(sys.argv) > 3 else 40):
            print(im.fmt(ins))
    elif cmd == "xref":
        r = int(sys.argv[2], 16)
        print(["%x(fn %x)" % (a, (im.func_of(a) or (0,))[0]) for a in im.xrefs(r)])
    elif cmd == "grep":
        pat = re.compile(sys.argv[2].encode(), re.I)
        for m in re.finditer(rb"[\x20-\x7e]{4,200}", im.data):
            if pat.search(m.group()):
                print("%x %s" % (im.off2rva(m.start()) or 0, m.group().decode()))


def find_ptr(im, rva):
    """RVAs in the file image holding an absolute pointer (imagebase+rva)."""
    pat = struct.pack("<Q", im.base + rva)
    out, i = [], 0
    while True:
        i = im.data.find(pat, i)
        if i < 0:
            return out
        r = im.off2rva(i)
        if r is not None:
            out.append(r)
        i += 8


def calls_to(im, rva):
    """E8 rel32 call/E9 jmp sites targeting rva."""
    import numpy as np
    t = np.frombuffer(im.text, dtype=np.uint8)
    pos = np.nonzero((t[:-5] == 0xE8) | (t[:-5] == 0xE9))[0]
    d = (t[pos + 1].astype(np.int64) | (t[pos + 2].astype(np.int64) << 8) | (t[pos + 3].astype(np.int64) << 16) | (t[pos + 4].astype(np.int64) << 24))
    d = np.where(d >= 2**31, d - 2**32, d)
    return [int(im.text_rva + p) for p in pos[(im.text_rva + pos + 5 + d) == rva]]


def vtable(im, rva, n=120):
    """Dump consecutive .text pointers starting at rva."""
    t = im.sec(".text")
    for i in range(n):
        p = im.q(rva + i * 8) - im.base
        if not (t[1] <= p < t[1] + t[2]):
            break
        f = im.func_of(p)
        print("[%3d] +%#05x  %x  size=%s" % (i, i * 8, p, (f[1] - f[0]) if f else "?"))


if __name__ == "__main__" and len(sys.argv) > 1 and sys.argv[1] in ("str","fn","dis","xref","grep","ptr","calls","vt"):
    im = Image()
    cmd = sys.argv[1]
    if cmd == "ptr":
        print(["%x" % r for r in find_ptr(im, int(sys.argv[2], 16))])
    elif cmd == "calls":
        print(["%x(fn %x)" % (a, (im.func_of(a) or (0,))[0]) for a in calls_to(im, int(sys.argv[2], 16))][:60])
    elif cmd == "vt":
        vtable(im, int(sys.argv[2], 16), int(sys.argv[3]) if len(sys.argv) > 3 else 120)
