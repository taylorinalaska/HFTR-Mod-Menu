// Virtual file system access through the engine's own ICryPak: list, inspect and extract files
// from the (encrypted) PAK archives exactly as the game reads them. CryPak is internally
// synchronised (the streaming threads use it), so these run on the pipe thread, not the main thread.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "bridge.h"
#include "engine.h"

namespace hfb {

static void* CryPak() {
    if (!g_buildOk) return nullptr;
    void* pak = *(void**)(g_base + eng::kRva_gEnv + eng::kEnv_pCryPak);
    if (!pak || *(uintptr_t*)pak != g_base + eng::kRva_CCryPak_vtbl) return nullptr;
    return pak;
}

// MSVC2010 x64 _finddata_t (== _finddata64i32_t) as filled by ICryPak::FindFirst/FindNext.
#pragma pack(push, 8)
struct FindData {
    unsigned attrib;
    long long time_create, time_access, time_write;
    unsigned long size;
    char name[260];
    char slack[512];  // guard: tolerate a larger engine-side struct
};
#pragma pack(pop)

struct Entry { std::string name; unsigned long size; bool dir; };

static bool ListDir(void* pak, const std::string& pattern, std::vector<Entry>& out) {
    FindData fd;
    memset(&fd, 0, sizeof fd);
    intptr_t h = eng::VCall<intptr_t>(pak, eng::kPak_FindFirst, pattern.c_str(), &fd, 0u, false);
    if (h == -1 || h == 0) return false;
    do {
        fd.name[259] = 0;
        if (strcmp(fd.name, ".") != 0 && strcmp(fd.name, "..") != 0 && fd.name[0])
            out.push_back(Entry{fd.name, fd.size, (fd.attrib & 0x10) != 0});
        memset(&fd, 0, sizeof fd);
    } while (eng::VCall<int>(pak, eng::kPak_FindNext, h, &fd) >= 0);
    eng::VCall<int>(pak, eng::kPak_FindClose, h);
    return true;
}

static void Walk(void* pak, const std::string& dir, int depth, FILE* f, size_t& files, size_t& bytes, size_t& dirs) {
    std::vector<Entry> es;
    std::string prefix = dir.empty() ? "" : dir + "/";  // "" = virtual root
    ListDir(pak, prefix + "*", es);
    for (auto& e : es) {
        std::string path = prefix + e.name;
        if (e.dir) { dirs++; if (depth > 0) Walk(pak, path, depth - 1, f, files, bytes, dirs); }
        else { files++; bytes += e.size; fprintf(f, "%lu\t%s\n", e.size, path.c_str()); }
    }
}

// Reads a whole file through CryPak. Returns false if it cannot be opened.
static bool ReadFile(void* pak, const std::string& path, std::vector<unsigned char>& data, size_t maxBytes) {
    void* fh = eng::VCall<void*>(pak, eng::kPak_FOpen, path.c_str(), "rb", 0u);
    if (!fh) return false;
    size_t size = eng::VCall<size_t>(pak, eng::kPak_FGetSizeHandle, fh);
    if (size > maxBytes) size = maxBytes;
    data.resize(size);
    size_t got = size ? eng::VCall<size_t>(pak, eng::kPak_FReadRaw, data.data(), (size_t)1, size, fh) : 0;
    eng::VCall<int>(pak, eng::kPak_FClose, fh);
    if (got < size) data.resize(got);
    return true;
}

static std::string StripSlash(std::string s) {
    for (char& c : s) if (c == '\\') c = '/';
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

static std::string CmdPak(const std::vector<std::string>& a, const std::string& line) {
    const char* usage = "pak ls <dir|pattern> | pak index <dir|.> <outfile> | pak size <file> | pak head <file> [bytes] | pak extract <file> <outfile> | pak extractlist <listfile> <outdir>";
    void* pak = CryPak();
    if (!pak) return Err("no_crypak", "gEnv->pCryPak is unavailable or has an unexpected vtable");
    if (a.size() < 3) return Err("usage", usage);
    std::string out;
    if (a[1] == "ls" && a.size() == 3) {
        std::string pat = StripSlash(a[2]);
        if (pat.find('*') == std::string::npos && pat.find('?') == std::string::npos) pat += "/*";
        std::vector<Entry> es;
        if (!ListDir(pak, pat, es)) return Err("not_found", "nothing matches " + pat);
        for (auto& e : es) out += e.dir ? Fmt("<dir>\t%s\n", e.name.c_str()) : Fmt("%lu\t%s\n", e.size, e.name.c_str());
        out += Fmt("# %zu entries", es.size());
        return Ok(out);
    }
    if (a[1] == "index" && a.size() >= 4) {
        std::string dest = Rest(line, 3), root = StripSlash(a[2]);
        if (root == ".") root.clear();  // "." = virtual root
        FILE* f = fopen(dest.c_str(), "wb");
        if (!f) return Err("io", "cannot create " + dest);
        size_t files = 0, bytes = 0, dirs = 0;
        Walk(pak, root, 64, f, files, bytes, dirs);
        fclose(f);
        return Ok(Fmt("files=%zu\ndirs=%zu\nbytes=%zu\nwritten=%s", files, dirs, bytes, dest.c_str()));
    }
    if (a[1] == "extractlist" && a.size() >= 4) {
        // pak extractlist <listfile> <outdir>: listfile has one VFS path per line (a leading "size<TAB>"
        // column, as written by `pak index`, is ignored). Recreates the directory structure under outdir.
        std::string outdir = StripSlash(Rest(line, 3));
        FILE* lf = fopen(a[2].c_str(), "rb");
        if (!lf) return Err("io", "cannot open list " + a[2]);
        size_t ok = 0, failed = 0, bytes = 0;
        char buf[1024];
        std::vector<unsigned char> data;
        while (fgets(buf, sizeof buf, lf)) {
            std::string p = buf;
            while (!p.empty() && (p.back() == '\n' || p.back() == '\r' || p.back() == ' ')) p.pop_back();
            size_t tab = p.find('\t');
            if (tab != std::string::npos) p = p.substr(tab + 1);
            if (p.empty()) continue;
            if (!ReadFile(pak, p, data, (size_t)1 << 31)) { failed++; continue; }
            std::string dest = outdir + "/" + StripSlash(p);
            for (size_t i = outdir.size() + 1; i < dest.size(); i++)
                if (dest[i] == '/') { dest[i] = 0; CreateDirectoryA(dest.c_str(), nullptr); dest[i] = '/'; }
            FILE* f = fopen(dest.c_str(), "wb");
            if (!f) { failed++; continue; }
            if (!data.empty()) fwrite(data.data(), 1, data.size(), f);
            fclose(f);
            ok++;
            bytes += data.size();
        }
        fclose(lf);
        return Ok(Fmt("extracted=%zu\nfailed=%zu\nbytes=%zu\noutdir=%s", ok, failed, bytes, outdir.c_str()));
    }
    if (a[1] == "size" && a.size() == 3) {
        void* fh = eng::VCall<void*>(pak, eng::kPak_FOpen, a[2].c_str(), "rb", 0u);
        if (!fh) return Err("not_found", "cannot open " + a[2]);
        size_t size = eng::VCall<size_t>(pak, eng::kPak_FGetSizeHandle, fh);
        eng::VCall<int>(pak, eng::kPak_FClose, fh);
        return Ok(Fmt("size=%zu", size));
    }
    if (a[1] == "head" && (a.size() == 3 || a.size() == 4)) {
        size_t n = a.size() == 4 ? strtoul(a[3].c_str(), nullptr, 0) : 256;
        if (n == 0 || n > 65536) return Err("usage", "byte count must be 1..65536");
        std::vector<unsigned char> data;
        if (!ReadFile(pak, a[2], data, n)) return Err("not_found", "cannot open " + a[2]);
        bool text = true;
        for (unsigned char c : data) if (c == 0 || (c < 0x20 && c != '\n' && c != '\r' && c != '\t')) { text = false; break; }
        if (text) return Ok(std::string(data.begin(), data.end()));
        for (size_t i = 0; i < data.size(); i += 16) {
            out += Fmt("%06zX ", i);
            for (size_t j = i; j < i + 16; j++) out += j < data.size() ? Fmt(" %02X", data[j]) : "   ";
            out += "  ";
            for (size_t j = i; j < i + 16 && j < data.size(); j++) out += (data[j] >= 0x20 && data[j] < 0x7f) ? (char)data[j] : '.';
            out += '\n';
        }
        if (!out.empty()) out.pop_back();
        return Ok(out);
    }
    if (a[1] == "extract" && a.size() >= 4) {
        std::string dest = Rest(line, 3);
        std::vector<unsigned char> data;
        if (!ReadFile(pak, a[2], data, (size_t)1 << 31)) return Err("not_found", "cannot open " + a[2]);
        FILE* f = fopen(dest.c_str(), "wb");
        if (!f) return Err("io", "cannot create " + dest);
        size_t put = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), f);
        fclose(f);
        if (put != data.size()) return Err("io", "short write to " + dest);
        return Ok(Fmt("bytes=%zu\nwritten=%s", data.size(), dest.c_str()));
    }
    return Err("usage", usage);
}

void RegisterPakCommands() {
    RegisterCommand("pak",
        "pak ls <dir|pattern>      list a virtual directory through ICryPak (size<TAB>name)\n"
        "pak index <dir|.> <outfile>   recursive listing written to a file\n"
        "pak size|head <file> [n]  size / first bytes (text or hex) of a packed or loose file\n"
        "pak extract <file> <out>  decrypt+decompress one file via the engine and save it\n"
        "pak extractlist <list> <outdir>   bulk extract every VFS path listed in a file, keeping directories", CmdPak);
}

}  // namespace hfb
