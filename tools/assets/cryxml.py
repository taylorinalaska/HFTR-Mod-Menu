"""CryXmlB (CryEngine binary XML) <-> text XML, including the Homefront: The Revolution variant.

  cryxml.py decode <in> [out.xml]        binary -> text (plain XML files are passed through)
  cryxml.py encode <in.xml> <out>        text -> Homefront CryXmlB
  cryxml.py tree <indir> <outdir>        decode every binary XML under indir into outdir (same layout)
  cryxml.py selftest <indir>             re-encode every file and compare table-by-table with the original
  cryxml.py info <in>                    header and table facts

Stock CryEngine layout: "CryXmlB\\0", u32 fileLen, (pos,count) for nodes / attributes / child indices,
(pos,size) of the string blob; 28-byte nodes {u32 tag, u32 content, u16 nAttr, u16 nChild, i32 parent,
u32 firstAttr, u32 firstChild, u32 reserved}.

Homefront (Dambuster) variant, recognised by the node table starting at 0x44:
  header   fileLen | 0x80000000 (| 0x40000000 when the node graph is a strict tree), the nine stock
           fields, then u32 0x80000003, offsets of four extra tables, u32 size of the last one
  node     7 x u32: tag, content, nAttr, nChild, parent, firstAttr, firstChild      (counts widened)
  order    nodes, child indices, attributes, strings, then (each 4-aligned):
  A        u32 per attribute: CRC32 of the lower-cased key, sorted ascending within each node
  B        u16 per attribute: for each sorted slot, the attribute's index within its node
  C        u32 per attribute: pre-parsed value descriptor, 0 = none (engine parses the string).
           top nibble = type (2 int8, 4 int16, 6 int32, 8 float, 10 uint32; +1 = 3-component vector),
           bits 24-27 = flags, low 24 bits = byte offset into D
  D        constant pool referenced by C
The writer emits C = 0 for every attribute and an empty D (shipped files do the same for values such
as "-1e+006"), so every value is taken from its string.
"""
import os, re, struct, sys, zlib
from xml.sax.saxutils import escape, quoteattr, unescape

_ENT = {"&quot;": '"', "&apos;": "'", "&#10;": chr(10), "&#13;": chr(13), "&#9;": chr(9)}

MAGIC = b"CryXmlB\x00"
TYPE_FMT = {2: ("b", 1), 4: ("h", 2), 6: ("i", 4), 8: ("f", 4), 10: ("I", 4)}


class Node:
    __slots__ = ("tag", "content", "attrs", "children")

    def __init__(self, tag, content="", attrs=None, children=None):
        self.tag, self.content, self.attrs, self.children = tag, content, attrs or [], children or []


class Doc:
    """Parsed binary file: root node plus the raw tables (kept for inspection and tests)."""
    pass


def is_binary(data):
    return data[:8] == MAGIC


def parse_binary(data):
    doc = Doc()
    flen, npos, ncount, apos, acount, cpos, ccount, spos, ssize = struct.unpack_from("<9I", data, 8)
    doc.hf = npos == 0x44
    doc.lenflags = flen >> 28
    blob = data[spos:spos + ssize]

    def s(off):
        end = blob.find(b"\0", off)
        return blob[off:end].decode("utf-8", "replace")

    if doc.hf:
        raw = [struct.unpack_from("<IIIIiII", data, npos + i * 28) for i in range(ncount)]
        doc.flags, e1, e2, e3, e4, doc.poolsize = struct.unpack_from("<6I", data, 44)
        doc.A = data[e1:e1 + acount * 4]
        doc.B = data[e2:e2 + acount * 2]
        doc.C = struct.unpack_from("<%dI" % acount, data, e3) if acount else ()
        doc.D = data[e4:e4 + doc.poolsize]
    else:
        raw = [struct.unpack_from("<IIHHiII", data, npos + i * 28) for i in range(ncount)]
    doc.raw_nodes, doc.strict_tree = raw, ccount == ncount - 1
    doc.tables = (data[npos:npos + ncount * 28], data[cpos:cpos + ccount * 4], data[apos:apos + acount * 8], blob)
    attrs = [struct.unpack_from("<II", data, apos + i * 8) for i in range(acount)]
    children = struct.unpack_from("<%dI" % ccount, data, cpos) if ccount else ()
    nodes = [Node(s(r[0]), s(r[1]), [(s(attrs[r[5] + k][0]), s(attrs[r[5] + k][1])) for k in range(r[2])]) for r in raw]
    for n, r in zip(nodes, raw):
        n.children = [nodes[children[r[6] + k]] for k in range(r[3])]
    doc.root = nodes[0] if nodes else None
    return doc


def pool_value(doc, c):
    """Decodes one C descriptor against the constant pool (None when there is no pre-parsed value)."""
    if not c:
        return None
    t, off = c >> 28, c & 0xFFFFFF
    fmt, size = TYPE_FMT.get(t & ~1, (None, 0))
    if not fmt:
        return None
    n = 3 if t & 1 else 1
    return struct.unpack_from("<%d%s" % (n, fmt), doc.D, off)


def to_text(node, depth=0, out=None):
    top = out is None
    out = [] if top else out
    pad = " " * depth
    attrs = "".join(" %s=%s" % (k, quoteattr(v)) for k, v in node.attrs)
    if not node.children and not node.content:
        out.append("%s<%s%s />" % (pad, node.tag, attrs))
    elif not node.children:
        out.append("%s<%s%s>%s</%s>" % (pad, node.tag, attrs, escape(node.content), node.tag))
    else:
        out.append("%s<%s%s>%s" % (pad, node.tag, attrs, escape(node.content) if node.content.strip() else ""))
        for c in node.children:
            to_text(c, depth + 1, out)
        out.append("%s</%s>" % (pad, node.tag))
    return "\n".join(out) + "\n" if top else None


_TOKEN = re.compile(r"<!--.*?-->|<\?.*?\?>|<!\[CDATA\[(.*?)\]\]>|<(/?)([^\s<>/=]+)((?:\s+[^\s<>/=]+\s*=\s*(?:\"[^\"]*\"|'[^']*'))*)\s*(/?)>|([^<]+)", re.S)
_ATTR = re.compile(r"([^\s<>/=]+)\s*=\s*(?:\"([^\"]*)\"|'([^']*)')", re.S)


def from_text(text):
    """Small XML reader for game data. Unlike ElementTree it keeps attribute order and accepts the
    names the engine uses freely (colons without namespace declarations, leading digits, ...)."""
    root, stack, texts = None, [], {}

    def finish(node):
        # Leaf text is kept exactly (some files rely on trailing spaces) unless it spans lines, which
        # only happens in hand-formatted files. For elements with children only the text before the
        # first child counts, minus the newline + indentation the pretty-printer added.
        pieces = texts.pop(id(node), [])
        if not node.children:
            body = "".join(t for t, _ in pieces)
            node.content = body.strip() if (chr(10) in body or not body.strip()) else body
        else:
            lead = "".join(t for t, before in pieces if before)
            node.content = re.sub(r"\r?\n[ \t]*$", "", lead) if lead.strip() else ""

    for m in _TOKEN.finditer(text):
        cdata, closing, name, attrs, selfclose, chars = m.groups()
        if name is None:
            body = cdata if cdata is not None else (unescape(chars, _ENT) if chars else None)
            if body is not None and stack:
                texts.setdefault(id(stack[-1]), []).append((body, not stack[-1].children))
            continue
        if closing:
            if not stack or stack[-1].tag != name:
                raise ValueError("mismatched </%s>" % name)
            finish(stack.pop())
            continue
        node = Node(name, "", [(k, unescape(a if a is not None else b, _ENT)) for k, a, b in _ATTR.findall(attrs)])
        if stack:
            stack[-1].children.append(node)
        elif root is None:
            root = node
        else:
            raise ValueError("more than one root element")
        if not selfclose:
            stack.append(node)
    if root is None or stack:
        raise ValueError("no root element or unclosed tags")
    return root


def build_tables(root):
    """Node / child / attribute / string / A / B tables in the engine's layout (pre-order nodes,
    strings pooled in order of first use: tag, content, then each attribute key and value)."""
    # Depth-first pre-order numbering; each node's child-index block and attribute block are
    # allocated in that same order.
    order, parents, index, stack = [], [], {}, [(root, -1)]
    while stack:
        n, p = stack.pop()
        index[id(n)] = len(order)
        order.append(n)
        parents.append(p)
        stack.extend((c, index[id(n)]) for c in reversed(n.children))
    strings, blob = {}, bytearray()

    def s(v):
        if v not in strings:
            strings[v] = len(blob)
            blob.extend(v.encode("utf-8") + b"\0")
        return strings[v]

    node_tab, attr_tab, child_tab, A, B = bytearray(), bytearray(), bytearray(), bytearray(), bytearray()
    na = nc = 0
    for i, n in enumerate(order):
        tag, content = s(n.tag), s(n.content)
        pairs = [(s(key), s(val)) for key, val in n.attrs]
        node_tab += struct.pack("<IIIIiII", tag, content, len(n.attrs), len(n.children), parents[i], na, nc)
        for ko, vo in pairs:
            attr_tab += struct.pack("<II", ko, vo)
        hashed = sorted((zlib.crc32(key.lower().encode("utf-8")) & 0xFFFFFFFF, j) for j, (key, _) in enumerate(n.attrs))
        for h, j in hashed:
            A += struct.pack("<I", h)
            B += struct.pack("<H", j)
        for c in n.children:
            child_tab += struct.pack("<I", index[id(c)])
        na += len(n.attrs)
        nc += len(n.children)
    return bytes(node_tab), bytes(child_tab), bytes(attr_tab), bytes(blob), bytes(A), bytes(B), len(order), na, nc


def to_binary(root):
    nodes, children, attrs, blob, A, B, ncount, acount, ccount = build_tables(root)
    pad4 = lambda b: b + b"\0" * (-len(b) % 4)
    npos = 0x44
    cpos = npos + len(nodes)
    apos = cpos + len(children)
    spos = apos + len(attrs)
    strings = pad4(blob)
    e1 = spos + len(strings)
    e2 = e1 + len(A)
    Bp = pad4(B)
    e3 = e2 + len(Bp)
    C = b"\0" * (acount * 4)
    e4 = e3 + len(C)
    total = e4
    head = MAGIC + struct.pack("<15I", total | 0xC0000000, npos, ncount, apos, acount, cpos, ccount, spos, len(blob), 0x80000003, e1, e2, e3, e4, 0)
    return head + nodes + children + attrs + strings + A + Bp + C


def decode_file(path):
    data = open(path, "rb").read()
    if is_binary(data):
        return to_text(parse_binary(data).root)
    return data.decode("utf-8", "replace")


def same(a, b):
    return a.tag == b.tag and a.content == b.content and a.attrs == b.attrs and len(a.children) == len(b.children) and all(same(x, y) for x, y in zip(a.children, b.children))


def binaries(root):
    for d, _, files in os.walk(root):
        for fn in sorted(files):
            p = os.path.join(d, fn)
            with open(p, "rb") as f:
                if f.read(8) == MAGIC:
                    yield p


def main(a):
    if len(a) < 2:
        print(__doc__); return 1
    if a[0] == "decode":
        text = decode_file(a[1])
        if len(a) > 2:
            open(a[2], "w", encoding="utf-8", newline="\n").write(text)
        else:
            sys.stdout.write(text)
    elif a[0] == "encode":
        open(a[2], "wb").write(to_binary(from_text(open(a[1], encoding="utf-8").read())))
    elif a[0] == "info":
        data = open(a[1], "rb").read()
        doc = parse_binary(data)
        typed = sum(1 for c in getattr(doc, "C", ()) if c)
        print("variant=%s nodes=%d strict_tree=%s lenflags=%#x attrs=%d preparsed=%d pool_bytes=%d" % (
            "homefront" if doc.hf else "stock", len(doc.raw_nodes), doc.strict_tree, doc.lenflags, len(doc.tables[2]) // 8, typed, getattr(doc, "poolsize", 0)))
    elif a[0] == "tree":
        n = 0
        for src in binaries(a[1]):
            dst = os.path.join(a[2], os.path.relpath(src, a[1]))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            try:
                text = to_text(parse_binary(open(src, "rb").read()).root)
            except Exception as e:
                print("FAILED %s: %s" % (src, e)); continue
            open(dst, "w", encoding="utf-8", newline="\n").write(text)
            n += 1
        print("decoded=%d" % n)
    elif a[0] == "selftest":
        names = ("nodes", "children", "attributes", "strings", "A(hash)", "B(index)")
        ok = shared = 0
        diff = dict.fromkeys(names, 0)
        text_bad = pool_bad = pool_checked = 0
        for p in binaries(a[1]):
            data = open(p, "rb").read()
            doc = parse_binary(data)
            try:
                if not same(doc.root, from_text(to_text(doc.root))):
                    text_bad += 1
                    if text_bad <= 3:
                        print("text round-trip differs:", p)
            except Exception as e:
                text_bad += 1
                if text_bad <= 3:
                    print("text round-trip error:", p, e)
            # pre-parsed constants must agree with their strings (validates the C/D reading)
            idx = 0
            def walk(n):
                nonlocal idx, pool_bad, pool_checked
                for _, v in n.attrs:
                    pv = pool_value(doc, doc.C[idx]) if doc.hf else None
                    idx += 1
                    if pv is not None and pool_checked < 2000000:
                        pool_checked += 1
                        try:
                            if len(pv) == 1 and v.lower().startswith("0x"):
                                want = [float(int(v, 16))]
                            else:
                                want = [float(x) for x in v.replace(" ", "").split(",")]
                            if len(want) != len(pv) or any(abs(w - g) > 1e-4 * max(1.0, abs(w)) for w, g in zip(want, pv)):
                                pool_bad += 1
                        except ValueError:
                            pool_bad += 1
            if doc.strict_tree:
                st = [doc.root]
                while st:
                    n = st.pop()
                    walk(Node(n.tag, n.content, n.attrs))
                    st.extend(reversed(n.children))
                mine = build_tables(doc.root)
                theirs = doc.tables + (doc.A, doc.B)
                bad = [nm for nm, m, t in zip(names, mine, theirs) if m != t]
                for nm in bad:
                    diff[nm] += 1
                ok += not bad
            else:
                shared += 1
        print("strict-tree files reproduced exactly (all six tables): %d" % ok)
        print("table mismatches: %s" % {k: v for k, v in diff.items() if v})
        print("files with shared sub-trees (decode only): %d" % shared)
        print("text round-trip failures: %d" % text_bad)
        print("pre-parsed constants checked=%d disagreeing with their string=%d" % (pool_checked, pool_bad))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
