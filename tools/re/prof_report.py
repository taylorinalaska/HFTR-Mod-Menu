"""Resolve a raw `hfctl prof report` file into per-thread hot-function tables.

  prof_report.py <raw.tsv> [top=14] [out.md]

Samples in the game image are attributed to functions (.pdata, chained chunks merged) and named from
the knowledge base; unnamed functions get up to two strings they reference as a hint. Samples in
ntdll/win32u/KernelBase are reported as waiting. For each hot function the most frequent caller is
estimated from the first stack value that follows a call instruction.
"""
import bisect, collections, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfre

WAIT_MODULES = ("ntdll.dll", "win32u.dll", "kernelbase.dll", "kernel32.dll")


def is_return_address(im, rva):
    """True if the bytes before rva decode as a call that ends exactly at rva."""
    b = im.read(rva - 7, 7)
    if len(b) < 7:
        return False
    if b[2] == 0xE8:                       # call rel32
        return True
    if b[5] == 0xFF and (b[6] >> 3) & 7 == 2 and (b[6] >> 6) == 3:   # call reg
        return True
    if b[4] == 0xFF and (b[5] >> 3) & 7 == 2 and (b[5] >> 6) == 1:   # call [reg+disp8]
        return True
    if b[1] == 0xFF and (b[2] >> 3) & 7 == 2 and (b[2] >> 6) in (0, 2):  # call [rip+disp32] / [reg+disp32]
        return True
    if b[0] == 0xFF and (b[1] >> 3) & 7 == 2:                          # call [reg+disp32] with SIB / REX forms
        return True
    return False


def hint(im, fn):
    f = im.func_of(fn)
    if not f:
        return ""
    out = []
    for ins in im.dis(f[0], 400, f[1] - f[0]):
        m = re.search(r"rip ([+-]) (0x[0-9a-f]+)", ins.op_str)
        if m and ins.mnemonic == "lea":
            t = ins.address + ins.size + int(m.group(2), 16) * (1 if m.group(1) == "+" else -1) - im.base
            s = im.cstr(t, 48)
            if len(s) >= 5 and all(32 <= ord(c) < 127 for c in s) and s not in out:
                out.append(s)
                if len(out) == 2:
                    break
    return (" ~ " + " | ".join(out)) if out else ""


def main(a):
    path = a[0]
    top = int(a[1]) if len(a) > 1 else 14
    im = hfre.Image()
    kb = im.load_kb()
    modules, threads, samples = [], {}, collections.defaultdict(list)
    base = seconds = 0
    for line in open(path, encoding="utf-8", errors="replace"):
        p = line.rstrip("\n").split("\t")
        if p[0] == "#profile":
            seconds = float(p[1].split("=")[1]); base = int(p[3].split("=")[1], 16)
        elif p[0] == "#module":
            modules.append((int(p[1], 16), int(p[2], 16), p[3]))
        elif p[0] == "#thread":
            threads[int(p[1])] = dict(tid=int(p[2]), start=int(p[3], 16), cpu=float(p[4]), n=int(p[5]), role=p[6] if len(p) > 6 else "")
        elif p[0] and p[0][0] != "#":
            samples[int(p[0])].append([int(x, 16) for x in p[1:]])
    modules.sort()
    mstarts = [m[0] for m in modules]
    exe_size = im.pe.OPTIONAL_HEADER.SizeOfImage

    def module_of(addr):
        i = bisect.bisect_right(mstarts, addr) - 1
        if i >= 0 and addr < modules[i][0] + modules[i][1]:
            return modules[i][2]
        return "?"

    def fname(rva):
        f = im.func_of(rva)
        start = f[0] if f else rva
        return start, kb.get(start, "sub_%X" % start)

    lines = ["# CPU profile: %s" % os.path.basename(path), "",
             "%.1f s, %d samples, %d threads sampled. `cpu` = thread CPU time / wall time." % (seconds, sum(len(v) for v in samples.values()), len(threads)), ""]
    order = sorted(threads, key=lambda t: -threads[t]["cpu"])
    for t in order:
        th = threads[t]
        ss = samples.get(t, [])
        if not ss:
            continue
        start_mod = module_of(th["start"])
        start_name = fname(th["start"] - base)[1] if base <= th["start"] < base + exe_size else start_mod
        funcs, mods, callers = collections.Counter(), collections.Counter(), collections.defaultdict(collections.Counter)
        under = collections.Counter()
        waiting = 0
        for s in ss:
            rip = s[0]
            if base <= rip < base + exe_size:
                fn, _ = fname(rip - base)
                funcs[fn] += 1
                for c in s[1:]:
                    if is_return_address(im, c - base):
                        callers[fn][fname(c - base)[0]] += 1
                        break
            else:
                m = module_of(rip)
                mods[m] += 1
                waiting += m.lower() in WAIT_MODULES
                # which engine function is this thread inside while it sits in another module?
                for c in s[1:]:
                    if is_return_address(im, c - base):
                        under[(m, fname(c - base)[0])] += 1
                        break
        n = len(ss)
        lines.append("## thread %d %s- start %s - cpu %.0f%% (%.2f s), %d samples, %.0f%% waiting in the OS" % (
            th["tid"], ("[" + th["role"] + "] ") if th["role"] else "", start_name, 100 * th["cpu"] / max(seconds, 1e-9), th["cpu"], n, 100.0 * waiting / n))
        lines.append("")
        lines.append("| % samples | function | most frequent caller |")
        lines.append("|---|---|---|")
        rows = [(c, "exe", fn) for fn, c in funcs.items()] + [(c, "mod", m) for m, c in mods.items()]
        for c, kind, key in sorted(rows, key=lambda r: -r[0])[:top]:
            if kind == "mod":
                lines.append("| %.1f | *%s* | |" % (100.0 * c / n, key))
                continue
            name = kb.get(key, "sub_%X" % key)
            label = "`%s` exe+%X%s" % (name, key, "" if key in kb else hint(im, key))
            cal = callers[key].most_common(1)
            caller = ""
            if cal:
                caller = "`%s` (%d%%)" % (kb.get(cal[0][0], "sub_%X" % cal[0][0]), 100 * cal[0][1] // c)
            lines.append("| %.1f | %s | %s |" % (100.0 * c / n, label[:150], caller))
        lines.append("")
        if under:
            lines.append("Time outside the game image, by the engine function it was called from:")
            lines.append("")
            for (m, fn), c in under.most_common(6):
                name = kb.get(fn, "sub_%X" % fn)
                lines.append("- %.1f%% in *%s* under `%s` exe+%X%s" % (100.0 * c / n, m, name, fn, "" if fn in kb else hint(im, fn)[:90]))
            lines.append("")
    text = "\n".join(lines)
    if len(a) > 2:
        open(a[2], "w", encoding="utf-8", newline="\n").write(text + "\n")
    print(text)


if __name__ == "__main__":
    main(sys.argv[1:])
