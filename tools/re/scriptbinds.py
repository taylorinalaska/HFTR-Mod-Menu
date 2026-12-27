"""Recover Lua script-bind registrations (CScriptableBase SCRIPT_REG_FUNC sites) from the executable.

Each registration builds an IScriptTable::SUserFunctionDesc on the stack and calls
IScriptTable::AddFunction (vtable +0xB8):
    desc+0x00 sFunctionName, desc+0x08 sFunctionParams, ... and a functor buffer holding
    {this, member-function pointer}.
Output (TSV): registrar_fn  table_guess  lua_name  params  native_rva
"""
import re, struct, sys
import numpy as np
sys.path.insert(0, __file__.replace("\\", "/").rsplit("/", 1)[0])
import hfre

REG64 = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"}


def scan(im):
    t = np.frombuffer(im.text, dtype=np.uint8)
    pat = np.array([0xFF, 0x90, 0xB8, 0x00, 0x00, 0x00], dtype=np.uint8)
    # call qword ptr [reg + 0xb8]  ->  FF 90..97 B8 00 00 00 (optionally REX.B prefixed)
    hits = np.nonzero((t[:-6] == 0xFF) & ((t[1:-5] & 0xF8) == 0x90) & (t[1:-5] != 0x94) & (t[2:-4] == 0xB8) & (t[3:-3] == 0) & (t[4:-2] == 0) & (t[5:-1] == 0))[0]
    by_fn = {}
    for h in hits:
        rva = int(im.text_rva + h)
        f = im.func_of(rva)
        if f:
            by_fn.setdefault(f[0], []).append(rva)
    tsec = im.sec(".text")
    out = []
    for fn, sites in sorted(by_fn.items()):
        if len(sites) < 2:
            continue
        end = max(sites) + 6
        regs, mem, order, seq, last_rdx_slot, stack_regs, buf_slot = {}, {}, {}, 0, None, {}, None
        table = ""
        rows = []
        for ins in im.md.disasm(im.read(fn, end - fn), im.base + fn):
            ops = ins.op_str
            m = re.match(r"(\w+), \[rip ([+-]) (0x[0-9a-f]+)\]$", ops) if ins.mnemonic == "lea" else None
            if m:
                tgt = ins.address + ins.size + int(m.group(3), 16) * (1 if m.group(2) == "+" else -1) - im.base
                regs[m.group(1)] = tgt
                continue
            m = re.match(r"(\w+), \[(rbp|rsp) ([+-]) (0x[0-9a-f]+|\d+)\]$", ops) if ins.mnemonic == "lea" else None
            if m:
                slot = (m.group(2), int(m.group(4), 0) * (1 if m.group(3) == "+" else -1))
                if m.group(1) == "rdx":
                    last_rdx_slot = slot
                stack_regs[m.group(1)] = slot
                regs.pop(m.group(1), None)
                continue
            m = re.match(r"qword ptr \[(rbp|rsp) ([+-]) (0x[0-9a-f]+|\d+)\], (\w+)$", ops) if ins.mnemonic == "mov" else None
            if m:
                key = (m.group(1), int(m.group(3), 0) * (1 if m.group(2) == "+" else -1))
                if m.group(4) in regs:
                    mem[key] = regs[m.group(4)]
                    seq += 1
                    order[key] = seq
                else:
                    mem.pop(key, None)
                    if m.group(4) in stack_regs:
                        buf_slot = stack_regs[m.group(4)]  # desc.pDataBuffer = &{this, member fn}
                continue
            if ins.mnemonic == "call" and re.fullmatch(r"qword ptr \[r\w+ \+ 0xb8\]", ops) and last_rdx_slot:
                base, k = last_rdx_slot
                name_rva, par_rva = mem.get((base, k)), mem.get((base, k + 8))
                name = im.cstr(name_rva, 80) if name_rva else ""
                params = im.cstr(par_rva, 120) if par_rva else ""
                funcs = sorted((order[kk], v) for kk, v in mem.items() if tsec[1] <= v < tsec[1] + tsec[2])
                native = [v for _, v in funcs]
                # desc+0x18 = plain handler (CFunctionHandler form); otherwise desc.pDataBuffer -> {this, member fn}
                direct = mem.get((base, k + 0x18))
                if not (direct and tsec[1] <= direct < tsec[1] + tsec[2]):
                    direct = mem.get((buf_slot[0], buf_slot[1] + 8)) if buf_slot else None
                if direct and tsec[1] <= direct < tsec[1] + tsec[2]:
                    native = [direct]
                # the functor slot is rewritten for every registration; pick the code pointer stored last
                if re.fullmatch(r"[A-Za-z_]\w*", name or ""):
                    rows.append((name, params, native))
                continue
            if ins.mnemonic == "call":
                # a string passed in rdx to a direct call before the first registration is usually the
                # table's global name (CScriptableBase::Init / SetGlobalName)
                if not rows and not table and "rdx" in regs and ops.startswith("0x"):
                    s = im.cstr(regs["rdx"], 40)
                    if re.fullmatch(r"[A-Za-z_]\w{1,30}", s):
                        table = s
                for r in ("rax", "rcx", "rdx", "r8", "r9", "r10", "r11"):
                    regs.pop(r, None)
                    stack_regs.pop(r, None)
                continue
            # any other write to a tracked register invalidates it
            m = re.match(r"(\w+),", ops)
            if m and ins.mnemonic not in ("cmp", "test"):
                regs.pop(m.group(1), None)
                stack_regs.pop(m.group(1), None)
        # Each desc also carries the class's shared static invoker thunk; the per-function member
        # pointer is the code pointer that is NOT common to (almost) every row of this registrar.
        counts = {}
        for _, _, cands in rows:
            for v in set(cands):
                counts[v] = counts.get(v, 0) + 1
        shared = {v for v, c in counts.items() if len(rows) > 2 and c > len(rows) * 0.6}
        for name, params, cands in rows:
            own = [v for v in cands if v not in shared]
            out.append((fn, table, name, params, own[-1] if own else 0, ",".join("%x" % v for v in sorted(shared))))
    return out


if __name__ == "__main__":
    im = hfre.Image()
    rows = scan(im)
    path = sys.argv[1] if len(sys.argv) > 1 else None
    lines = ["registrar_rva\ttable_guess\tlua_name\tparams\tnative_rva\tinvoker_rva"]
    lines += ["%x\t%s\t%s\t%s\t%x\t%s" % r for r in rows]
    if path:
        open(path, "w", newline="\n").write("\n".join(lines) + "\n")
    regs = {}
    for r in rows:
        regs.setdefault((r[0], r[1]), 0)
        regs[(r[0], r[1])] += 1
    print("registrations=%d registrars=%d with_native=%d" % (len(rows), len(regs), sum(1 for r in rows if r[4])))
    for (fn, table), n in sorted(regs.items(), key=lambda x: -x[1])[:60]:
        print("  %x %-28s %d" % (fn, table or "?", n))
