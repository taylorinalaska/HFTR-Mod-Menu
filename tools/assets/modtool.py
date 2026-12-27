"""Author loose-file content mods for Homefront: The Revolution.

  modtool.py add <mod> <vfs path>     copy a game data file into mods-src/<mod>/ as editable text XML
  modtool.py build <mod>              encode mods-src/<mod>/ into <game>/Mods/<mod>/ (XML -> CryXmlB)
  modtool.py remove <mod>             delete <game>/Mods/<mod>/
  modtool.py list                     mod sources and what is installed

Sources come from the decoded data tree (build/extract/xml, made by `hfctl pak extractlist` +
`cryxml.py tree`). The bridge registers every folder in <game>/Mods when it attaches (`hfctl mod list`);
item and weapon files can be re-read in a running game with `hfctl mod reload`.
Files are written both as Mods/<mod>/<path> and Mods/<mod>/gamehf2/<path>, because the engine asks for
some files with the game-folder prefix and for others without.
"""
import os, shutil, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cryxml

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
GAME = os.environ.get("HF_GAME_DIR", r"C:\Program Files (x86)\Steam\steamapps\common\Homefront_The_Revolution")
SRC = os.path.join(ROOT, "mods-src")
XML_TREE = os.path.join(ROOT, "build", "extract", "xml")
RAW_TREE = os.path.join(ROOT, "build", "extract", "vfs")


def norm(p):
    return p.replace("\\", "/").lower().lstrip("/")


def main(a):
    if not a or a[0] not in ("add", "build", "remove", "list"):
        print(__doc__); return 1
    if a[0] == "list":
        for d in sorted(os.listdir(SRC)) if os.path.isdir(SRC) else []:
            n = sum(len(f) for _, _, f in os.walk(os.path.join(SRC, d)))
            print("%-28s %3d file(s)  %s" % (d, n, "installed" if os.path.isdir(os.path.join(GAME, "Mods", d)) else "not installed"))
        return 0
    mod = a[1]
    if a[0] == "add":
        rel = norm(a[2])
        src = os.path.join(XML_TREE, rel)
        if not os.path.exists(src):
            print("not in the decoded tree: %s (extract and decode it first)" % rel); return 1
        dst = os.path.join(SRC, mod, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.exists(dst):
            print("already present, not overwriting: " + dst); return 1
        shutil.copyfile(src, dst)
        print("editable copy: " + dst)
    elif a[0] == "build":
        src_root = os.path.join(SRC, mod)
        if not os.path.isdir(src_root):
            print("no such mod source: " + src_root); return 1
        out_root = os.path.join(GAME, "Mods", mod)
        n = 0
        for d, _, files in os.walk(src_root):
            for fn in files:
                p = os.path.join(d, fn)
                rel = norm(os.path.relpath(p, src_root))
                data = open(p, "rb").read()
                # encode to binary XML only when the shipped file is binary XML
                orig = os.path.join(RAW_TREE, rel)
                was_binary = os.path.exists(orig) and cryxml.is_binary(open(orig, "rb").read(8))
                if was_binary and not cryxml.is_binary(data):
                    data = cryxml.to_binary(cryxml.from_text(data.decode("utf-8")))
                for base in (out_root, os.path.join(out_root, "gamehf2")):
                    dst = os.path.join(base, rel)
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    open(dst, "wb").write(data)
                n += 1
                print("  %s (%s, %d bytes)" % (rel, "CryXmlB" if was_binary else "raw", len(data)))
        print("built %d file(s) into %s" % (n, out_root))
    elif a[0] == "remove":
        out_root = os.path.join(GAME, "Mods", mod)
        if os.path.isdir(out_root):
            shutil.rmtree(out_root)
            print("removed " + out_root)
        mods = os.path.join(GAME, "Mods")
        if os.path.isdir(mods) and not os.listdir(mods):
            os.rmdir(mods)
            print("removed empty " + mods)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
