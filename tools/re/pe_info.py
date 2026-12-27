"""Print PE layout facts for the Homefront executable: sections, imports, RTTI presence."""
import sys, hashlib, pefile

path = sys.argv[1]
data = open(path, "rb").read()
print("sha256", hashlib.sha256(data).hexdigest().upper())
pe = pefile.PE(data=data, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
print("imagebase %#x entry %#x timestamp %#x" % (pe.OPTIONAL_HEADER.ImageBase, pe.OPTIONAL_HEADER.AddressOfEntryPoint, pe.FILE_HEADER.TimeDateStamp))
print("dllchar %#x (ASLR=%s)" % (pe.OPTIONAL_HEADER.DllCharacteristics, bool(pe.OPTIONAL_HEADER.DllCharacteristics & 0x40)))
for s in pe.sections:
    print("%-8s va=%#010x vsz=%#010x raw=%#010x rsz=%#010x ch=%#x ent=%.2f" % (
        s.Name.rstrip(b"\0").decode(), s.VirtualAddress, s.Misc_VirtualSize, s.PointerToRawData, s.SizeOfRawData, s.Characteristics, s.get_entropy()))
for imp in pe.DIRECTORY_ENTRY_IMPORT:
    print("import", imp.dll.decode(), len(imp.imports))
for needle in (b".?AVCXConsole@@", b".?AVCSystem@@", b".?AVCEntitySystem@@", b".?AVCScriptSystem@@", b".?AVCCryAction@@", b".?AVCXConsoleVariable"):
    print(needle.decode(), data.count(needle), hex(data.find(needle)))
