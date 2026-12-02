// mod_trim.cpp - Mod Trimmer (GitHub #106): delete, for good, the files of a mod that its chosen
// options never use, to save storage. Launcher only (Android's libff7launcher.so; the Apple app calls
// ff7_mod_trim, mod_trim.h, compiled into the app itself); the game never runs it.
//
// A mod.xml lists its folders (ModFolder / Conditional), each active or not by its ActiveWhen. The
// game reads a mod's files from its active folders only (src/mods/mods.cpp, as 7th Heaven), so a
// file that lies only under folders that are inactive for the chosen options is never read. Those
// are the files removed. Kept, whatever the options:
//   - everything outside the declared folders (mod.xml, previews, hext/ at the root, readme...),
//     and a mod with no declared folders is not trimmed at all (its root is the mod);
//   - folders whose ActiveWhen can change without the player touching the options: FFNx.toml
//     values (ffnx_*), the game language, options the launcher sets to match the frame rate
//     (FFNxConfig ff7_fps_limiter) and options other installed mods' <Compatibility> Settings set;
//   - the pictures mod.xml names (PreviewFile), wherever they are.
// An .iro is rewritten to a new file next to it (entries copied as stored, never recompressed),
// read back and checked against what was copied, and only then put in place of the old one.
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "iro.hpp"
#include "modinfo.hpp"
#include "mod_trim.h"

namespace {
using namespace ff7mods;

std::atomic<unsigned long long> g_done{0}, g_total{0};
std::atomic<bool> g_cancel{false};

std::string lower(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
// A path inside a mod as a key: lower case, '/', no leading or trailing '/' or "./".
std::string key_of(std::string s) {
    for (char &c : s) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    while (s.compare(0, 2, "./") == 0) s.erase(0, 2);
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s == "." ? std::string() : s;
}
bool under(const std::string &key, const std::string &folder) {
    return folder.empty() || (key.size() > folder.size() && key.compare(0, folder.size(), folder) == 0 && key[folder.size()] == '/');
}
std::string esc(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c == '\n') o += "\\n";
        else if (c < 0x20) continue;
        else o += (char)c;
    }
    return o;
}
std::string read_file(const std::string &p) {
    std::FILE *f = std::fopen(p.c_str(), "rb");
    if (!f) return std::string();
    std::string s;
    char buf[65536];
    size_t r;
    while ((r = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, r);
    std::fclose(f);
    return s;
}
bool is_dir(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }

// A mod's mod.xml (folder or archive); false if it has none or it can't be read.
bool load_info(const std::string &path, ModInfo &m, std::string &err) {
    std::string xml;
    if (is_dir(path)) {
        xml = read_file(path + "/mod.xml");
        if (xml.empty()) xml = read_file(path + "/Mod.xml");
    } else {
        IroArchive a;
        if (!a.open(path)) { err = a.error(); return false; }
        std::vector<uint8_t> v;
        if (a.read("mod.xml", v)) xml.assign(v.begin(), v.end());
    }
    if (xml.size() >= 3 && (uint8_t)xml[0] == 0xEF && (uint8_t)xml[1] == 0xBB && (uint8_t)xml[2] == 0xBF) xml.erase(0, 3);
    if (xml.empty()) { err = "this mod has no mod.xml, so all of it is used"; return false; }
    return parse_mod_xml(xml, m, err);
}

// The option ids of `self` that can change at game start without the player: set to match the
// frame rate (src/mods/mods.cpp, ff7_fps_limiter) or by another mod's <Compatibility> Setting.
std::set<std::string> volatile_options(const ModInfo &self, const std::string &self_path, const std::string &mods_dir) {
    std::set<std::string> v;
    for (size_t i = 0; i < self.ffnx_config.size() && i < self.ffnx_config_when.size(); i++)
        if (lower(self.ffnx_config[i].first) == "ff7_fps_limiter")
            for (const auto &w : self.ffnx_config_when[i]) v.insert(lower(w.first));
    const std::string id = lower(self.id);
    if (id.empty() || mods_dir.empty()) return v;
    DIR *d = opendir(mods_dir.c_str());
    if (!d) return v;
    while (dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string p = mods_dir + "/" + n;
        if (p == self_path) continue;
        const bool iro = n.size() > 4 && lower(n.substr(n.size() - 4)) == ".iro";
        if (!iro && !is_dir(p)) continue;
        ModInfo o;
        std::string err;
        if (!load_info(p, o, err)) continue;
        for (const auto &cs : o.compat_settings)
            if (cs.mod_id == id) v.insert(cs.their_id);
    }
    closedir(d);
    return v;
}

enum Tri { False, True, Unknown };

struct Eval {
    const OptionValues &opts;
    const std::set<std::string> &vol;
    Tri leaf(const std::string &spec) const {
        static const char *ops[] = { "!=", "<=", ">=", "=", "<", ">" };
        size_t at = std::string::npos;
        for (const char *o : ops) { size_t p = spec.find(o); if (p != std::string::npos && p < at) at = p; }
        std::string id = at == std::string::npos ? std::string() : lower(spec.substr(0, at));
        id.erase(0, id.find_first_not_of(" \t\r\n"));
        if (!id.empty()) id.erase(id.find_last_not_of(" \t\r\n") + 1);
        if (id.compare(0, 5, "ffnx_") == 0 || vol.count(id)) return Unknown;
        return option_spec_active(spec, opts) ? True : False;
    }
    Tri operator()(const ActiveWhen *aw) const {
        if (!aw) return True;
        switch (aw->kind) {
        case ActiveWhen::And: {
            Tri r = True;
            for (auto &c : aw->children) { Tri t = (*this)(c.get()); if (t == False) return False; if (t == Unknown) r = Unknown; }
            return r;
        }
        case ActiveWhen::Or: {
            Tri r = False;
            for (auto &c : aw->children) { Tri t = (*this)(c.get()); if (t == True) return True; if (t == Unknown) r = Unknown; }
            return r;
        }
        case ActiveWhen::Not: {
            if (aw->children.empty()) return False;
            Tri t = (*this)(aw->children[0].get());
            return t == Unknown ? Unknown : (t == True ? False : True);
        }
        case ActiveWhen::GameLanguage: return Unknown;   // Settings can change the language
        case ActiveWhen::Option:
        default: return leaf(aw->text);
        }
    }
};

struct Plan {
    std::string error;
    bool iro = false;
    std::vector<std::string> folders_kept, folders_dropped;   // declared folders (as written)
    std::vector<std::string> keep_folders, drop_folders;       // their keys
    std::set<std::string> previews;                            // keys never removed
    bool trims = false;                                        // the mod declares folders at all
    bool removable(const std::string &key) const {
        if (!trims || previews.count(key) || key == "mod.xml") return false;
        bool in_drop = false;
        for (const std::string &f : keep_folders) if (under(key, f)) return false;
        for (const std::string &f : drop_folders) if (under(key, f)) in_drop = true;
        return in_drop;
    }
};

Plan make_plan(const std::string &path, const OptionValues &chosen, const std::string &mods_dir) {
    Plan p;
    ModInfo m;
    if (!load_info(path, m, p.error)) return p;
    p.iro = !is_dir(path);
    if (m.mod_folders.empty() && m.conditionals.empty()) { p.error = "this mod has no optional folders: all of its files are used"; return p; }
    p.trims = true;
    const OptionValues opts = m.values(chosen);
    const std::set<std::string> vol = volatile_options(m, path, mods_dir);
    Eval ev{ opts, vol };
    auto add = [&](const std::string &folder, const ActiveWhen *aw) {
        const std::string k = key_of(folder);
        // the mod's root as a folder: never dropped (its mod.xml, hext and pictures are there)
        if (!k.empty() && ev(aw) == False) { p.drop_folders.push_back(k); p.folders_dropped.push_back(folder); }
        else { p.keep_folders.push_back(k); p.folders_kept.push_back(folder); }
    };
    for (const ConditionalFolder &c : m.conditionals) add(c.folder, c.active_when.get());
    for (const ModFolder &f : m.mod_folders) add(f.folder, f.active_when.get());
    if (!m.preview_file.empty()) p.previews.insert(key_of(m.preview_file));
    for (const ConfigOption &o : m.options)
        for (const std::string &pf : o.value_previews) if (!pf.empty()) p.previews.insert(key_of(pf));
    return p;
}

// ---------------------------------------------------------------- folder mods
struct DiskFile { std::string rel, key; unsigned long long size; };
void list_tree(const std::string &root, const std::string &rel, std::vector<DiskFile> &out, std::vector<std::string> &dirs) {
    std::string dir = rel.empty() ? root : root + "/" + rel;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string r = rel.empty() ? n : rel + "/" + n;
        struct stat st;
        if (lstat((root + "/" + r).c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { dirs.push_back(r); list_tree(root, r, out, dirs); }
        else if (S_ISREG(st.st_mode)) out.push_back({ r, key_of(r), (unsigned long long)st.st_size });
    }
    closedir(d);
}

// ---------------------------------------------------------------- archives
void utf8_to_utf16le(const std::string &s, std::string &out) {
    out.clear();
    auto put = [&](uint32_t u) { out += (char)(u & 0xFF); out += (char)(u >> 8); };
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp; int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
        i += n;
        if (cp >= 0x10000) { cp -= 0x10000; put(0xD800 + (cp >> 10)); put(0xDC00 + (cp & 0x3FF)); }
        else put(cp);
    }
}

uint64_t fnv(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

bool seek(std::FILE *f, uint64_t off) { return fseeko(f, (off_t)off, SEEK_SET) == 0; }

// Copy `len` bytes at `off` of `in` to `out`, hashing them; false on a short read/write or cancel.
bool copy_range(std::FILE *in, uint64_t off, uint32_t len, std::FILE *out, uint64_t &h) {
    static thread_local std::vector<uint8_t> buf(1 << 20);
    if (!seek(in, off)) return false;
    while (len) {
        if (g_cancel) return false;
        size_t n = std::min<size_t>(len, buf.size());
        if (std::fread(buf.data(), 1, n, in) != n) return false;
        h = fnv(h, buf.data(), n);
        if (out && std::fwrite(buf.data(), 1, n, out) != n) return false;
        len -= (uint32_t)n;
        g_done += n;
    }
    return true;
}

std::string trim_iro(const std::string &path, const Plan &p, bool run, unsigned long long &files_out,
                     unsigned long long &bytes_out, unsigned long long &files_kept, unsigned long long &bytes_kept) {
    IroArchive a;
    if (!a.open(path)) return a.error();
    std::vector<const IroArchive::Entry *> keep;
    for (const auto &e : a.entries()) {
        if (p.removable(key_of(e.name))) { files_out++; bytes_out += e.length; }
        else { keep.push_back(&e); files_kept++; bytes_kept += e.length; }
    }
    if (!run || files_out == 0) return std::string();

    uint32_t hdr[4];
    std::FILE *in = std::fopen(path.c_str(), "rb");
    if (!in) return "cannot open the mod";
    if (std::fread(hdr, 4, 4, in) != 4) { std::fclose(in); return "cannot read the mod"; }
    const uint32_t version = hdr[1] < 0x10001u ? 0x10001u : hdr[1];   // 8-byte offsets
    // the directory: entry size, name size, UTF-16LE name, flags, i64 offset, i32 length
    std::vector<std::string> names(keep.size());
    uint64_t dir_bytes = 4;
    for (size_t i = 0; i < keep.size(); i++) {
        utf8_to_utf16le(keep[i]->name, names[i]);
        if (4 + names[i].size() + 16 > 0xFFFF) { std::fclose(in); return "a file name in the mod is too long"; }
        dir_bytes += 4 + names[i].size() + 16;
    }
    struct statvfs vs;
    const std::string dir = path.substr(0, path.find_last_of('/'));
    if (statvfs(dir.c_str(), &vs) == 0) {
        unsigned long long free_b = (unsigned long long)vs.f_bavail * vs.f_frsize;
        unsigned long long need = bytes_kept + dir_bytes + (64ull << 20);
        if (free_b < need) {
            std::fclose(in);
            char b[200];
            std::snprintf(b, sizeof b, "not enough free space: trimming writes the kept part (%.1f GB) as a new file first, "
                          "and only %.1f GB is free", need / 1e9, free_b / 1e9);
            return b;
        }
    }
    const std::string tmp = path + ".trimming";
    std::FILE *out = std::fopen(tmp.c_str(), "wb");
    if (!out) { std::fclose(in); return "cannot write next to the mod"; }
    g_done = 0;
    g_total = bytes_kept * 2;          // copy, then read back
    std::string err;
    const uint64_t data_at = 16 + dir_bytes;
    uint32_t h2[4] = { hdr[0], version, hdr[2], 16u };
    bool ok = std::fwrite(h2, 4, 4, out) == 4;
    int32_t count = (int32_t)keep.size();
    ok = ok && std::fwrite(&count, 4, 1, out) == 1;
    uint64_t at = data_at;
    for (size_t i = 0; ok && i < keep.size(); i++) {
        uint16_t sz[2] = { (uint16_t)(4 + names[i].size() + 16), (uint16_t)names[i].size() };
        int64_t off = (int64_t)at;
        ok = std::fwrite(sz, 2, 2, out) == 2 && std::fwrite(names[i].data(), 1, names[i].size(), out) == names[i].size() &&
             std::fwrite(&keep[i]->flags, 4, 1, out) == 1 && std::fwrite(&off, 8, 1, out) == 1 &&
             std::fwrite(&keep[i]->length, 4, 1, out) == 1;
        at += keep[i]->length;
    }
    std::vector<uint64_t> hashes(keep.size(), 0xCBF29CE484222325ull);
    for (size_t i = 0; ok && i < keep.size(); i++) ok = copy_range(in, keep[i]->offset, keep[i]->length, out, hashes[i]);
    std::fclose(in);
    if (std::fflush(out) != 0 || fsync(fileno(out)) != 0) ok = false;
    if (std::fclose(out) != 0) ok = false;
    if (!ok) { std::remove(tmp.c_str()); return g_cancel ? "cancelled" : "writing the trimmed mod failed (is the storage full?)"; }

    // read the new archive back: the same entries, and the same bytes in each
    {
        IroArchive b;
        if (!b.open(tmp)) err = "the trimmed mod can't be read back: " + b.error();
        else if (b.entries().size() != keep.size()) err = "the trimmed mod lists the wrong number of files";
        std::FILE *chk = err.empty() ? std::fopen(tmp.c_str(), "rb") : nullptr;
        if (err.empty() && !chk) err = "cannot read the trimmed mod back";
        for (size_t i = 0; err.empty() && i < keep.size(); i++) {
            const auto &e = b.entries()[i];
            if (e.name != keep[i]->name || e.flags != keep[i]->flags || e.length != keep[i]->length) { err = "the trimmed mod's list differs at " + e.name; break; }
            uint64_t h = 0xCBF29CE484222325ull;
            if (!copy_range(chk, e.offset, e.length, nullptr, h)) { err = g_cancel ? "cancelled" : "cannot read " + e.name + " back"; break; }
            if (h != hashes[i]) { err = "the trimmed mod's copy of " + e.name + " differs"; break; }
        }
        if (chk) std::fclose(chk);
    }
    if (!err.empty()) { std::remove(tmp.c_str()); return err; }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) { std::remove(tmp.c_str()); return "cannot replace the mod with the trimmed copy"; }
    return std::string();
}

std::string trim_folder(const std::string &path, const Plan &p, bool run, unsigned long long &files_out,
                        unsigned long long &bytes_out, unsigned long long &files_kept, unsigned long long &bytes_kept) {
    std::vector<DiskFile> files;
    std::vector<std::string> dirs;
    list_tree(path, "", files, dirs);
    std::vector<const DiskFile *> drop;
    for (const DiskFile &f : files) {
        if (p.removable(f.key)) { drop.push_back(&f); files_out++; bytes_out += f.size; }
        else { files_kept++; bytes_kept += f.size; }
    }
    if (!run) return std::string();
    g_done = 0;
    g_total = drop.size();
    size_t failed = 0;
    files_out = bytes_out = 0;                  // from here: what was really removed
    std::string err;
    for (const DiskFile *f : drop) {
        if (g_cancel) { err = "cancelled"; break; }
        if (unlink((path + "/" + f->rel).c_str()) != 0) failed++;
        else { files_out++; bytes_out += f->size; }
        g_done++;
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    for (const std::string &d : dirs) rmdir((path + "/" + d).c_str());     // only the ones now empty go
    if (failed && err.empty()) err = std::to_string(failed) + (failed == 1 ? " file" : " files") + " could not be removed";
    return err;
}

std::string run_trim(const std::string &path, const OptionValues &chosen, const std::string &mods_dir, bool run) {
    g_cancel = false;
    g_done = 0;
    g_total = 0;
    std::string p_clean = path;
    while (p_clean.size() > 1 && p_clean.back() == '/') p_clean.pop_back();
    Plan p = make_plan(p_clean, chosen, mods_dir);
    std::string j = "{";
    if (!p.error.empty()) return "{\"error\":\"" + esc(p.error) + "\",\"files\":0,\"bytes\":0}";
    unsigned long long fo = 0, bo = 0, fk = 0, bk = 0;
    std::string err = p.iro ? trim_iro(p_clean, p, run, fo, bo, fk, bk) : trim_folder(p_clean, p, run, fo, bo, fk, bk);
    if (!err.empty()) j += "\"error\":\"" + esc(err) + "\",";
    j += "\"kind\":\"" + std::string(p.iro ? "iro" : "folder") + "\",\"files\":" + std::to_string(fo) + ",\"bytes\":" + std::to_string(bo) +
         ",\"keptFiles\":" + std::to_string(fk) + ",\"keptBytes\":" + std::to_string(bk) + ",\"dropped\":[";
    for (size_t i = 0; i < p.folders_dropped.size(); i++) j += std::string(i ? "," : "") + "\"" + esc(p.folders_dropped[i]) + "\"";
    j += "],\"kept\":[";
    for (size_t i = 0; i < p.folders_kept.size(); i++) j += std::string(i ? "," : "") + "\"" + esc(p.folders_kept[i]) + "\"";
    j += "]}";
    return j;
}

}  // namespace

/** What trimming would remove (run=0) or remove it (run=1), as JSON: {error?, kind, files,
 *  bytes, keptFiles, keptBytes, dropped:[folder], kept:[folder]}. Slow: on a background thread.
 *  The options: n ids (any case) and their chosen values. Free the result with free(). */
extern "C" char *ff7_mod_trim(const char *path, const char *const *ids, const int *values, int n,
                              const char *mods_dir, int run) {
    OptionValues o;
    for (int i = 0; i < n; i++) if (ids && ids[i]) o[lower(ids[i])] = values[i];
    const std::string json = run_trim(path ? path : "", o, mods_dir ? mods_dir : "", run != 0);
    return strdup(json.c_str());
}

/** The running trim's progress (bytes for an archive, files for a folder). */
extern "C" void ff7_mod_trim_progress(unsigned long long *done, unsigned long long *total) {
    if (done) *done = g_done.load();
    if (total) *total = g_total.load();
}

extern "C" void ff7_mod_trim_cancel(void) { g_cancel = true; }
