"""Derive interface vtable slot names from Lua bind natives.

Many binds are thin wrappers: resolve the C++ object from the script table (a per-class helper),
then make one virtual call. For those, the Lua name labels the vtable slot.
Usage: bind_vslots.py <table> <object_vtable_rva_hex> [helper_rva_hex]
Prints: lua_name  slot  +offset  target_rva  first instructions of the target
"""
import collections, csv, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfre

def main():
    table, vt = sys.argv[1], int(sys.argv[2], 16)
    im = hfre.Image()
    kb = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kb", "lua_binds_runtime.tsv")
    rows = [r for r in csv.DictReader(open(kb, encoding="utf-8"), delimiter="\t", quoting=csv.QUOTE_NONE) if r["table"] == table]
    # the object-resolving helper is the direct call target shared by most natives of the table
    first_calls = collections.Counter()
    dis = {}
    for r in rows:
        ins = im.dis(int(r["native_rva"], 16), 60)
        dis[r["function"]] = ins
        for i in ins[:12]:
            if i.mnemonic == "call" and i.op_str.startswith("0x"):
                first_calls[int(i.op_str, 16) - im.base] += 1
                break
    helper = int(sys.argv[3], 16) if len(sys.argv) > 3 else first_calls.most_common(1)[0][0]
    print("# table=%s natives=%d helper=exe+%X (used first by %d)" % (table, len(rows), helper, first_calls[helper]))
    out = []
    for name, ins in sorted(dis.items()):
        # Track which registers hold the resolved object (helper's return value) and its vtable,
        # so calls through the IFunctionHandler (argument fetching, EndFunction) are not mistaken.
        slot, obj, vtr, seen_helper = None, set(), set(), False
        snaps = {}
        for i in ins:
            ops = i.op_str
            if i.address in snaps:  # control flow joins here from an earlier conditional jump
                obj, vtr = snaps.pop(i.address)
            if seen_helper and i.mnemonic.startswith("j") and i.mnemonic != "jmp" and ops.startswith("0x"):
                snaps.setdefault(int(ops, 16), (set(obj), set(vtr)))
                continue
            if i.mnemonic == "call" and ops.startswith("0x"):
                if int(ops, 16) - im.base == helper and not seen_helper:
                    seen_helper, obj, vtr = True, {"rax"}, set()
                else:
                    for r in ("rax", "rcx", "rdx", "r8", "r9", "r10", "r11"):
                        obj.discard(r); vtr.discard(r)
                continue
            if not seen_helper:
                continue
            m = re.fullmatch(r"qword ptr \[(r\w+)(?: \+ (0x[0-9a-f]+|\d+))?\]", ops) if i.mnemonic in ("call", "jmp") else None
            if m:
                if m.group(1) in vtr:
                    slot = int(m.group(2), 0) // 8 if m.group(2) else 0
                    break
                if i.mnemonic == "jmp":
                    continue  # early-out through the handler; the fall-through path continues below
                for r in ("rax", "rcx", "rdx", "r8", "r9", "r10", "r11"):
                    obj.discard(r); vtr.discard(r)
                continue
            m = re.fullmatch(r"(r\w+), (r\w+)", ops) if i.mnemonic == "mov" else None
            if m:
                dst, src = m.groups()
                (obj.add if src in obj else obj.discard)(dst)
                (vtr.add if src in vtr else vtr.discard)(dst)
                continue
            m = re.fullmatch(r"(r\w+), qword ptr \[(r\w+)\]", ops) if i.mnemonic == "mov" else None
            if m:
                dst, src = m.groups()
                is_vt = src in obj
                obj.discard(dst); vtr.discard(dst)
                if is_vt:
                    vtr.add(dst)
                continue
            m = re.match(r"(r\w+|e\w+),", ops)
            if m and i.mnemonic not in ("cmp", "test"):
                reg = m.group(1)
                reg = {"eax": "rax", "ecx": "rcx", "edx": "rdx", "ebx": "rbx", "esi": "rsi", "edi": "rdi"}.get(reg, reg)
                obj.discard(reg); vtr.discard(reg)
            if i.mnemonic == "ret":
                break
        if slot is None:
            continue
        tgt, head = 0, ""
        if vt:  # vtable rva 0 = only report slot numbers
            tgt = im.q(vt + slot * 8) - im.base
            head = "; ".join("%s %s" % (x.mnemonic, x.op_str) for x in im.dis(tgt, 3))[:80]
        out.append((slot, name, tgt, head))
    for slot, name, tgt, head in sorted(out):
        print("%s\t%d\t+0x%X\t%x\t%s" % (name, slot, slot * 8, tgt, head))

if __name__ == "__main__":
    main()
