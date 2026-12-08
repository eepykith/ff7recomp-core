// mods.cpp - the mod overlay: see mods.h. Mirrors 7th Heaven's AppWrapper (Wrap.cs
// AddIROFilesToMappedFiles / AddFolderFilesToMappedFiles, VFile.cs MapFile) and AppCore's
// Profile.GetRuntime, MS-PL.
#include "mods.h"
#include <sys/stat.h>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>
#include "iro.hpp"
#include "modinfo.hpp"
#include "runtimevar.hpp"
#include "pugixml.hpp"
#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

namespace ff7mods {
namespace {

std::string lower(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
// Override keys: lower case, '/' separators, no leading slash.
std::string norm_key(std::string s) {
    for (char &c : s) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    return s;
}
bool is_dir(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFDIR); }
bool is_file(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFREG); }
int64_t mtime_of(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (int64_t)st.st_mtime : -1; }
std::string join(const std::string &a, const std::string &b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return a.back() == '/' ? a + b : a + "/" + b;
}
void mkdirs(const std::string &path) {
    for (size_t i = 1; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') {
            std::string d = path.substr(0, i);
#if defined(_WIN32)
            _mkdir(d.c_str());
#else
            mkdir(d.c_str(), 0775);
#endif
        }
    }
}
// The folders of unpacked mods as listed on disk, each read once while the mods load and their
// hext files are applied (under g.lock; dropped after). On an SD card every stat or opendir is a
// round trip of several ms: looking for each hext file name in each of a mod's folders on disk
// was thousands of them, 48 s of a start with Enhanced Stock UI and Finishing Touch (issue #76).
struct DirEnt { std::string name; bool dir; };
std::unordered_map<std::string, std::vector<DirEnt>> g_dirs;
std::vector<DirEnt> read_dir(const std::string &dir) {
    std::vector<DirEnt> out;
#if defined(_WIN32)
    _finddata_t fd;
    intptr_t h = _findfirst((dir + "/*").c_str(), &fd);
    if (h != -1) {
        do {
            if (!std::strcmp(fd.name, ".") || !std::strcmp(fd.name, "..")) continue;
            out.push_back({ fd.name, (fd.attrib & _A_SUBDIR) != 0 });
        } while (_findnext(h, &fd) == 0);
        _findclose(h);
    }
#else
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
            // the directory says which names are folders: no stat per file (slow on an SD card)
            const bool sub = e->d_type == DT_DIR || (e->d_type != DT_REG && is_dir(dir + "/" + e->d_name));
            out.push_back({ e->d_name, sub });
        }
        closedir(d);
    }
#endif
    return out;
}
const std::vector<DirEnt> &dir_entries(const std::string &dir) {
    auto it = g_dirs.find(dir);
    if (it != g_dirs.end()) return it->second;
    return g_dirs.emplace(dir, read_dir(dir)).first->second;
}
// Puts the listings of these folders and all below them into g_dirs, several folders at a time:
// one after the other they were 8.4 of the 11 s before the first frame with Enhanced Stock UI and
// Idle Animations unpacked on an SD card (issue #76). Only reads ahead; what is found and its
// order are as without it.
void read_dirs_ahead(std::vector<std::string> queue) {
    std::mutex m;
    std::condition_variable cv;
    std::set<std::string> seen(queue.begin(), queue.end());
    queue.assign(seen.begin(), seen.end());
    size_t busy = 0;
    auto work = [&] {
        std::unique_lock<std::mutex> lk(m);
        for (;;) {
            cv.wait(lk, [&] { return !queue.empty() || busy == 0; });
            if (queue.empty()) return;                   // and nobody is listing: done
            const std::string dir = std::move(queue.back());
            queue.pop_back();
            auto known = g_dirs.find(dir);
            const bool have = known != g_dirs.end();
            std::vector<DirEnt> out;
            if (have) out = known->second;
            else {
                busy++;
                lk.unlock();
                out = read_dir(dir);
                lk.lock();
                busy--;
            }
            for (const DirEnt &e : out) {
                std::string sub = e.dir ? dir + "/" + e.name : std::string();
                if (e.dir && seen.insert(sub).second) queue.push_back(std::move(sub));
            }
            if (!have) g_dirs.emplace(dir, std::move(out));
            cv.notify_all();
        }
    };
    if (queue.empty()) return;
    std::vector<std::thread> pool;
    for (int i = 0; i < 7; i++) pool.emplace_back(work);
    work();
    for (std::thread &t : pool) t.join();
}
// Every file under dir (recursive), relative, '/' separators, real case.
void list_files(const std::string &dir, const std::string &rel, std::vector<std::string> &out) {
    for (const DirEnt &e : dir_entries(dir)) {       // a reference into an unordered_map stays valid as it grows
        std::string r = rel.empty() ? e.name : rel + "/" + e.name;
        if (e.dir) list_files(dir + "/" + e.name, r, out); else out.push_back(r);
    }
}
// The names in a folder (not recursive), as on disk.
void list_names(const std::string &dir, std::vector<std::string> &out) {
#if defined(_WIN32)
    _finddata_t fd;
    intptr_t h = _findfirst((dir + "/*").c_str(), &fd);
    if (h == -1) return;
    do if (std::strcmp(fd.name, ".") && std::strcmp(fd.name, "..")) out.push_back(fd.name);
    while (_findnext(h, &fd) == 0);
    _findclose(h);
#else
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) out.push_back(e->d_name);
        closedir(d);
    }
#endif
}
// Case-insensitive directory lookup for folder mods (Android filesystems are case-sensitive,
// mod.xml folder names are not).
std::string resolve_ci(const std::string &base, const std::string &rel) {
    std::string cur = base;
    size_t i = 0;
    std::string r = rel;
    for (char &c : r) if (c == '\\') c = '/';
    while (i < r.size()) {
        size_t j = r.find('/', i);
        std::string part = r.substr(i, j == std::string::npos ? std::string::npos : j - i);
        i = j == std::string::npos ? r.size() : j + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") { cur = join(cur, part); continue; }
        const DirEnt *hit = nullptr;
        const std::string lp = lower(part);
        for (const DirEnt &e : dir_entries(cur)) {
            if (e.name == part) { hit = &e; break; }
            if (!hit && lower(e.name) == lp) hit = &e;
        }
        if (!hit) return std::string();
        cur = join(cur, hit->name);
    }
    return cur;
}

struct Mod {
    std::string path, name;                 // .iro file or folder
    std::unique_ptr<IroArchive> iro;
    int64_t mtime = 0;
    std::string cache_dir;                  // its folder in the cache: lower-case file name
    ModInfo info;
    // Where its hext/ files are looked for, in 7th Heaven's order (RuntimeMod.GetOverrides):
    // active Conditionals, active ModFolders, then the mod root (always, unlike files).
    std::vector<std::string> hext_folders;
};

struct Override {
    int mod;                                // index in g.mods
    std::string file;                       // archive entry name, or host path for folder mods
    const ConditionalFolder *cond;          // its Conditional folder (run-time conditions), or null
};

struct State {
    std::mutex lock;
    std::vector<std::unique_ptr<Mod>> mods;
    std::unordered_map<std::string, std::vector<Override>> map;   // key -> overrides, priority order
    std::string cache, language = "en";
    RuntimeVars vars;                       // 7thHeaven.var + the mods' <Variable> aliases
    // mods the profile listed against their <OrderConstraints>: `who` was moved below / above `other`
    struct OrderMove { const Mod *who, *other; bool below; };
    std::vector<OrderMove> order_moves;
    // options set by other mods' <Compatibility><Setting>s: mod, option name, the value's name
    struct SettingChange { const Mod *mod; std::string option, value; };
    std::vector<SettingChange> setting_changes;
} g;

void add_override(const std::string &key, int mod, const std::string &file, const ConditionalFolder *cond) {
    g.map[norm_key(key)].push_back({ mod, file, cond });
}

// ConditionalFolder.IsActive(path): the condition for this file, else the folder-wide one
// (ApplyTo=""), else none (active).
bool cond_active(const ConditionalFolder *cf, const std::string &key) {
    if (!cf || cf->conditions.empty()) return true;
    auto it = cf->conditions.find(key);
    if (it == cf->conditions.end()) it = cf->conditions.find("");
    return it == cf->conditions.end() || g.vars.eval(it->second.get());
}

// Files of one folder of a mod ("" = the mod root) into the map, keyed relative to it.
void add_folder(int mi, const std::string &folder, const ConditionalFolder *cond = nullptr) {
    Mod &m = *g.mods[mi];
    std::string fkey = norm_key(folder);
    if (m.iro) {
        for (const IroArchive::Entry &e : m.iro->entries()) {
            std::string k = norm_key(e.name);
            if (fkey.empty()) add_override(k, mi, e.name, cond);
            else if (k.size() > fkey.size() && k.compare(0, fkey.size(), fkey) == 0 && k[fkey.size()] == '/')
                add_override(k.substr(fkey.size() + 1), mi, e.name, cond);
        }
    } else {
        std::string dir = fkey.empty() ? m.path : resolve_ci(m.path, folder);
        if (dir.empty()) return;
        std::vector<std::string> files;
        list_files(dir, "", files);
        for (const std::string &f : files) add_override(f, mi, join(dir, f), cond);
    }
}

bool load_modinfo(Mod &m, std::string &err) {
    std::string xml;
    if (m.iro) {
        std::vector<uint8_t> data;
        if (!m.iro->read("mod.xml", data)) return true;        // no mod.xml: whole archive applies
        xml.assign(data.begin(), data.end());
    } else {
        std::string p = resolve_ci(m.path, "mod.xml");
        if (p.empty()) return true;
        std::FILE *f = std::fopen(p.c_str(), "rb");
        if (!f) return true;
        char buf[65536];
        size_t r;
        while ((r = std::fread(buf, 1, sizeof buf, f)) > 0) xml.append(buf, r);
        std::fclose(f);
    }
    if (xml.size() >= 3 && (uint8_t)xml[0] == 0xEF && (uint8_t)xml[1] == 0xBB && (uint8_t)xml[2] == 0xBF) xml.erase(0, 3);
    return parse_mod_xml(xml, m.info, err);
}

// A mod's cache folder: its lower-case file name, so it stays the same whatever the mod's place
// in the profile. It used to start with that place ("3_name"), and every mod switched on, off or
// moved above a mod gave it a new folder, its files extracted again (issue #51).
std::string cache_name(const std::string &file) {
    std::string n = lower(file);
    for (char &c : n) if (c == '/' || c == '\\' || c == ':') c = '_';
    return n.empty() || n == "." || n == ".." ? std::string("_") : n;
}

#if defined(_WIN32)
void remove_tree(const std::string &p) {
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return;
    if (st.st_mode & S_IFDIR) {
        std::vector<std::string> kids;
        _finddata_t fd;
        intptr_t h = _findfirst((p + "/*").c_str(), &fd);
        if (h != -1) {
            do if (std::strcmp(fd.name, ".") && std::strcmp(fd.name, "..")) kids.push_back(fd.name);
            while (_findnext(h, &fd) == 0);
            _findclose(h);
        }
        for (const std::string &k : kids) remove_tree(p + "/" + k);
        _rmdir(p.c_str());
    } else {
        std::remove(p.c_str());
    }
}
#else
void remove_tree(const std::string &p) {
    struct stat st;
    if (lstat(p.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        if (DIR *d = opendir(p.c_str())) {
            std::vector<std::string> kids;
            while (dirent *e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) kids.push_back(e->d_name);
            closedir(d);
            for (const std::string &k : kids) remove_tree(p + "/" + k);
        }
        rmdir(p.c_str());
    } else {
        unlink(p.c_str());
    }
}
#endif

// Removes the cache folders no mod in the profile (switched on or off) uses: mods deleted from
// the device, and the old "<place>_<name>" folders. On a background thread: they can be
// gigabytes, and no mod of this run reads them.
// FF7_MODS_PRUNE_SYNC=1 removes them before returning (the PC tests).
void prune_cache(const std::string &cache, const std::set<std::string> &keep) {
    if (cache.empty() || !is_dir(cache)) return;
    std::vector<std::string> names, gone;
    list_names(cache, names);
    for (const std::string &n : names)
        if (!keep.count(lower(n))) gone.push_back(join(cache, n));
    if (gone.empty()) return;
    std::fprintf(stderr, "[mods] removing %zu unused cache folder(s) from %s\n", gone.size(), cache.c_str());
    if (const char *e = std::getenv("FF7_MODS_PRUNE_SYNC"); e && *e == '1') {
        for (const std::string &p : gone) remove_tree(p);
        return;
    }
    std::thread([gone] { for (const std::string &p : gone) remove_tree(p); }).detach();
}

// The mod cache's size limit (issue #75): <files>/modcache.txt "limit_mb=N", written by the
// launcher (Settings > Mod cache > Size limit; 0 or no file = no limit). Over the limit, the
// files used longest ago are deleted until it is 90% full; a file used in the last minute is
// never deleted, nor the one used last (the game may be about to open it; a file it has open
// stays readable anyway).
// Files used this run count from that use, the others from when they were unpacked.
struct CacheEntry { uint64_t size; int64_t use_s; uint64_t seq; };
struct CacheLimit {
    std::mutex lock;                        // taken inside g.lock (materialize), never the other way
    uint64_t limit = 0, total = 0, seq = 0;
    unsigned gen = 0;
    bool evicting = false;
    std::unordered_map<std::string, CacheEntry> files;
} cl;

bool cache_sync() { const char *e = std::getenv("FF7_MODS_PRUNE_SYNC"); return e && *e == '1'; }
int64_t cache_guard_s() { const char *e = std::getenv("FF7_MODCACHE_GUARD_S"); return e && *e ? std::atoll(e) : 60; }

void scan_cache_tree(const std::string &dir, std::vector<std::pair<std::string, CacheEntry>> &out) {
    std::vector<std::string> names;
    list_names(dir, names);
    for (const std::string &n : names) {
        std::string p = join(dir, n);
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (st.st_mode & S_IFDIR) scan_cache_tree(p, out);
        else if ((st.st_mode & S_IFREG) && !(n.size() > 5 && n.compare(n.size() - 5, 5, ".part") == 0))
            out.push_back({ p, { (uint64_t)st.st_size, (int64_t)st.st_mtime, 0 } });
    }
}

// Deletes the files used longest ago until the cache is 90% of its limit. cl.evicting is set.
void evict_cache() {
    std::vector<std::pair<std::string, CacheEntry>> v;
    int64_t guard = (int64_t)std::time(nullptr) - cache_guard_s();
    {
        std::lock_guard<std::mutex> lk(cl.lock);
        for (const auto &f : cl.files) if (f.second.use_s <= guard) v.push_back(f);
    }
    std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) {
        return a.second.use_s != b.second.use_s ? a.second.use_s < b.second.use_s : a.second.seq < b.second.seq;
    });
    size_t removed = 0;
    uint64_t freed = 0;
    for (const auto &c : v) {
        // one file at a time under the lock: materialize checks a file and records its use under
        // it too, so a file it has just handed out is never deleted under it
        std::lock_guard<std::mutex> lk(cl.lock);
        if (cl.limit == 0 || cl.total <= cl.limit / 10 * 9) break;
        auto it = cl.files.find(c.first);
        if (it == cl.files.end() || it->second.use_s > guard || it->second.seq == cl.seq) continue;   // never the newest
        std::remove(c.first.c_str());
        cl.total -= std::min(cl.total, it->second.size);
        freed += it->second.size;
        cl.files.erase(it);
        removed++;
    }
    std::lock_guard<std::mutex> lk(cl.lock);
    if (removed)
        std::fprintf(stderr, "[mods] mod cache over its %llu MB limit: %zu file(s) used longest ago deleted (%llu KB), %llu MB left\n",
                     (unsigned long long)(cl.limit >> 20), removed, (unsigned long long)(freed >> 10),
                     (unsigned long long)(cl.total >> 20));
    cl.evicting = false;
}

// With cl.lock held: starts an eviction if the cache is over its limit and none is running.
void check_cache_limit_locked(std::unique_lock<std::mutex> &lk) {
    if (!cl.limit || cl.total <= cl.limit || cl.evicting) return;
    cl.evicting = true;
    if (cache_sync()) { lk.unlock(); evict_cache(); lk.lock(); return; }
    std::thread(evict_cache).detach();
}

// With cl.lock held: records a use of a cache file, counting it if it is new to the index.
void note_cache_use_locked(const std::string &path, uint64_t size) {
    auto it = cl.files.find(path);
    if (it != cl.files.end()) cl.total -= std::min(cl.total, it->second.size);
    cl.files[path] = { size, (int64_t)std::time(nullptr), ++cl.seq };
    cl.total += size;
}

// At ff7_mods_load: reads the limit and counts the cache folders of the profile's mods.
void start_cache_limit(const std::string &files_dir, const std::string &cache, const std::set<std::string> &keep) {
    uint64_t limit = 0;
    // the game's <files>/modcache only: not the launcher's own small cache (Sfx.java's modfiles)
    bool game_cache = cache.size() >= 9 && cache.compare(cache.size() - 9, 9, "/modcache") == 0;
    if (std::FILE *f = game_cache ? std::fopen(join(files_dir, "modcache.txt").c_str(), "rb") : nullptr) {
        char line[128];
        while (std::fgets(line, sizeof line, f))
            if (!std::strncmp(line, "limit_mb=", 9)) limit = (uint64_t)std::strtoull(line + 9, nullptr, 10) << 20;
        std::fclose(f);
    }
    if (const char *e = std::getenv("FF7_MODCACHE_LIMIT_BYTES"); e && *e) limit = std::strtoull(e, nullptr, 10);   // tests
    unsigned gen;
    {
        std::lock_guard<std::mutex> lk(cl.lock);
        cl.files.clear();
        cl.total = 0;
        cl.limit = limit;
        gen = ++cl.gen;
    }
    if (!limit || cache.empty()) return;
    std::fprintf(stderr, "[mods] mod cache limit %llu MB\n", (unsigned long long)(limit >> 20));
    auto scan = [gen, cache, keep] {
        std::vector<std::pair<std::string, CacheEntry>> found;
        for (const std::string &k : keep) scan_cache_tree(join(cache, k), found);
        std::unique_lock<std::mutex> lk(cl.lock);
        if (gen != cl.gen) return;
        for (auto &f : found)
            if (cl.files.emplace(f.first, f.second).second) cl.total += f.second.size;
        std::fprintf(stderr, "[mods] mod cache: %zu file(s), %llu MB\n", cl.files.size(), (unsigned long long)(cl.total >> 20));
        check_cache_limit_locked(lk);
    };
    if (cache_sync()) scan(); else std::thread(scan).detach();
}

// The cached host copy of an archive entry (extracted if missing or older than the archive).
std::string materialize(const Mod &m, int mi, const std::string &entry) {
    std::string rel = entry;
    for (char &c : rel) if (c == '\\') c = '/';
    (void)mi;
    std::string out = join(join(g.cache, m.cache_dir), rel);
    struct stat st;
    {
        // under cl.lock, so the size limit's eviction cannot delete it between this check and its use
        std::unique_lock<std::mutex> lk(cl.lock);
        if (stat(out.c_str(), &st) == 0 && (int64_t)st.st_mtime >= m.mtime) {
            if (cl.limit) note_cache_use_locked(out, (uint64_t)st.st_size);
            return out;
        }
    }
    std::vector<uint8_t> data;
    if (!m.iro->read(entry, data)) {
        std::fprintf(stderr, "[mods] %s: cannot read %s\n", m.name.c_str(), entry.c_str());
        return std::string();
    }
    size_t slash = out.rfind('/');
    if (slash != std::string::npos) mkdirs(out.substr(0, slash));
    std::string tmp = out + ".part";
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f) { std::fprintf(stderr, "[mods] cannot write %s\n", tmp.c_str()); return std::string(); }
    bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fclose(f) == 0 && ok;
    if (!ok) { std::remove(tmp.c_str()); return std::string(); }
    if (std::rename(tmp.c_str(), out.c_str()) != 0) {      // Windows will not rename over a file
        std::remove(out.c_str());
        if (std::rename(tmp.c_str(), out.c_str()) != 0) { std::remove(tmp.c_str()); return std::string(); }
    }
    {
        std::unique_lock<std::mutex> lk(cl.lock);
        if (cl.limit) { note_cache_use_locked(out, data.size()); check_cache_limit_locked(lk); }
    }
    return out;
}

// A mod's hext files, found once: where each is, and its key (lower case, '/' separators).
struct HextFile { std::string key, path; };

std::vector<HextFile> hext_all(const Mod &m) {           // an archive's: the entries in any hext folder
    std::vector<HextFile> out;
    if (!m.iro) return out;
    for (const IroArchive::Entry &e : m.iro->entries()) {
        std::string k = norm_key(e.name);
        if (k.find("hext/") != std::string::npos) out.push_back({ k, e.name });
    }
    return out;
}

// Those of one folder of the mod: key relative to <folder>/hext, path the archive entry or host path.
std::vector<HextFile> hext_files(const Mod &m, const std::string &folder, const std::vector<HextFile> &all) {
    std::vector<HextFile> out;
    const std::string rel = folder.empty() ? std::string("hext") : folder + "/hext";
    if (m.iro) {
        const std::string prefix = norm_key(rel) + "/";
        for (const HextFile &f : all)
            if (f.key.size() > prefix.size() && f.key.compare(0, prefix.size(), prefix) == 0)
                out.push_back({ f.key.substr(prefix.size()), f.path });
    } else {
        const std::string dir = resolve_ci(m.path, rel);
        std::vector<std::string> names;
        if (!dir.empty()) list_files(dir, "", names);
        for (const std::string &n : names) out.push_back({ norm_key(n), join(dir, n) });
    }
    return out;
}

bool read_hext(const Mod &m, const HextFile &h, std::string &text) {
    if (m.iro) {
        std::vector<uint8_t> data;
        if (!m.iro->read(h.path, data)) return false;
        text.assign(data.begin(), data.end());
        return true;
    }
    std::FILE *f = std::fopen(h.path.c_str(), "rb");
    if (!f) return false;
    char buf[65536];
    size_t r;
    text.clear();
    while ((r = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, r);
    std::fclose(f);
    return true;
}

}  // namespace
}  // namespace ff7mods

using namespace ff7mods;

// AppWrapper Wrap.cs: mods lowest priority first; each mod's hext file names from its root,
// active Conditionals and active ModFolders; each name applied from every one of those
// folders that has it (Conditionals, ModFolders, root).
extern "C" void ff7_mods_hext(ff7_mods_hext_cb cb, void *ctx) {
    std::lock_guard<std::mutex> lk(g.lock);
    for (size_t i = g.mods.size(); i-- > 0;) {
        const Mod &m = *g.mods[i];
        std::vector<std::string> names, order;
        order.push_back("");
        for (const std::string &f : m.hext_folders) if (!f.empty()) order.push_back(f);
        const std::vector<HextFile> all = hext_all(m);
        std::map<std::string, std::vector<HextFile>> files;   // folder -> its hext files
        std::set<std::string> seen;
        for (const std::string &f : order) {
            auto it = files.find(f);
            if (it == files.end()) it = files.emplace(f, hext_files(m, f, all)).first;
            for (const HextFile &h : it->second) if (seen.insert(h.key).second) names.push_back(h.key);
        }
        for (const std::string &n : names)
            for (const std::string &f : m.hext_folders) {
                const std::vector<HextFile> &in = files[f];
                auto h = std::find_if(in.begin(), in.end(), [&](const HextFile &x) { return x.key == n; });
                std::string text;
                if (h == in.end() || !read_hext(m, *h, text)) continue;
                std::string label = (f.empty() ? std::string("hext/") : f + "/hext/") + n;
                cb(m.name.c_str(), label.c_str(), text.data(), (unsigned)text.size(), ctx);
            }
    }
    g_dirs.clear();
}

// ---- Animations with their own in-between frames (GitHub #63, #70) ----
// The game adds in-between frames to every field and battle animation itself at 60 and 120 FPS
// (ffnx_smooth_animation, tools/ffnx_edit_android.py): original frame k becomes frame k * m.
// "60 FPS" animation mods (60/30 FPS Gameplay, 60 FPS Animations for ChaOS, ...) ship the same
// animations with those frames already in: (n - 1) * m + 1 frames for n. On top of the game's
// own, every motion played at half speed (a quarter in battles) and the scripts' frame numbers
// pointed at the wrong poses: a scene replayed a fall and then waited for an animation end that
// never came (#70). A mod animation that is the file below it (the next mod's, else the game's
// own) with m in-between frames is left out, so the game's frames are added once, at any frame
// rate. Found by the files' frame counts, not by mod names.

// Reads `n` bytes at `off` of one file (false past its end).
using ByteReader = std::function<bool(uint64_t off, void *buf, size_t n)>;

// Frame counts of an animation file: a field animation (char/*.a: version 1, frames, bones) has
// one; a battle animation pack (battle/??da, magic/*.a0?: count, then per animation bones,
// frames, block size, block) one per animation. Empty if it is not one.
std::vector<uint32_t> anim_frame_counts(const ByteReader &rd, uint64_t size, bool field) {
    std::vector<uint32_t> out;
    if (field) {
        uint32_t h[3];
        if (size < 36 || !rd(0, h, sizeof h) || h[0] != 1 || h[2] > 256 || h[1] == 0 || h[1] > 100000) return out;
        out.push_back(h[1]);
        return out;
    }
    uint32_t cnt;
    if (size < 4 || !rd(0, &cnt, 4) || cnt == 0 || cnt > 1024) return out;
    uint64_t p = 4;
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t h[3];
        if (p + 12 > size || !rd(p, h, sizeof h) || h[0] > 256 || h[1] > 100000) return {};
        out.push_back(h[1]);
        p += 12 + (uint64_t)h[2];
    }
    if (p > size) return {};
    return out;
}

// m (2, 4 or 8) if `mod` is `below` with m in-between frames per original frame (each animation
// (n - 1) * m + 1 or n * m frames long, for most of them), else 0.
int interpolated_by(const std::vector<uint32_t> &mod, const std::vector<uint32_t> &below) {
    if (mod.empty() || mod.size() != below.size()) return 0;
    int votes[9] = {}, counted = 0;
    for (size_t i = 0; i < mod.size(); i++) {
        const int64_t a = mod[i], b = below[i];
        if (b < 2) continue;                       // one-frame poses say nothing
        counted++;
        int best = 0;
        int64_t best_err = 1 << 30;
        for (int m : { 2, 4, 8 }) {
            int64_t err = std::min(std::llabs(a - ((b - 1) * m + 1)), std::llabs(a - b * m));
            if (err < best_err) { best_err = err; best = m; }
        }
        if (best_err <= (b < 3 ? 0 : 1)) votes[best]++;
    }
    if (!counted) return 0;
    for (int m : { 2, 4, 8 }) if (votes[m] * 4 >= counted * 3) return m;
    return 0;
}

// One of the game's LGP archives (name table only; entries read in place).
struct Lgp {
    std::FILE *f = nullptr;
    std::unordered_map<std::string, uint32_t> at;   // lower-case name -> entry header offset
    ~Lgp() { if (f) std::fclose(f); }
    bool open(const std::string &path) {
        f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        uint8_t hdr[16];
        if (std::fread(hdr, 1, 16, f) != 16) return false;
        uint32_t n;
        std::memcpy(&n, hdr + 12, 4);
        if (n == 0 || n > 200000) return false;
        std::vector<uint8_t> tab((size_t)n * 27);
        if (std::fread(tab.data(), 1, tab.size(), f) != tab.size()) return false;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = tab.data() + (size_t)i * 27;
            std::string name((const char *)e, strnlen((const char *)e, 20));
            uint32_t off;
            std::memcpy(&off, e + 20, 4);
            at.emplace(lower(name), off);
        }
        return true;
    }
    // A reader over entry `name` and its size, or false.
    bool entry(const std::string &name, ByteReader &rd, uint64_t &size) {
        auto it = at.find(name);
        if (!f || it == at.end()) return false;
        uint32_t len;
        if (std::fseek(f, (long)it->second + 20, SEEK_SET) != 0 || std::fread(&len, 1, 4, f) != 4) return false;
        const uint64_t base = (uint64_t)it->second + 24;
        std::FILE *fp = f;
        size = len;
        rd = [fp, base, len](uint64_t off, void *buf, size_t n) {
            return off + n <= len && std::fseek(fp, (long)(base + off), SEEK_SET) == 0 && std::fread(buf, 1, n, fp) == n;
        };
        return true;
    }
};

// The frame counts read before, kept in <files>/modanims.bin: the mods' thousands of animations
// were otherwise read again at every launch, a seek each, which takes long with the mods on an SD
// card (issue #76). Each file they come from (an archive, a game LGP, a folder mod's file) is known
// by its path, size and time; a changed file's counts are read anew.
// Only what was really read is kept, never the result of a read error.
struct AnimCache {
    static constexpr uint32_t kMagic = 0x31414637u;      // "7FA1": bump on a change of what is kept
    using Counts = std::unordered_map<std::string, std::vector<uint32_t>>;
    std::string path;
    std::unordered_map<std::string, Counts> files;       // file signature -> entry -> counts
    std::unordered_map<std::string, std::string> sigs;   // host path -> signature, this load
    std::set<std::string> used;
    size_t reads = 0;

    const std::string &sig(const std::string &p) {
        auto it = sigs.find(p);
        if (it != sigs.end()) return it->second;
        std::string v;
        struct stat st;
        if (stat(p.c_str(), &st) == 0) {
            unsigned long long size = (unsigned long long)st.st_size;
#if defined(_WIN32)
            struct _stati64 s64;                          // stat's size is 32-bit on Windows
            if (_stati64(p.c_str(), &s64) == 0) size = (unsigned long long)s64.st_size;
#endif
            v = p + "|" + std::to_string(size) + "|" + std::to_string((long long)st.st_mtime);
            used.insert(v);
        }
        return sigs.emplace(p, v).first->second;
    }
    const std::vector<uint32_t> *find(const std::string &s, const std::string &entry) const {
        auto f = files.find(s);
        if (f == files.end()) return nullptr;
        auto e = f->second.find(entry);
        return e == f->second.end() ? nullptr : &e->second;
    }
    void put(const std::string &s, const std::string &entry, const std::vector<uint32_t> &v) {
        reads++;
        if (!s.empty()) files[s][entry] = v;
    }
    void load(const std::string &p) {
        path = p;
        std::vector<uint8_t> d;
        std::FILE *f = std::fopen(p.c_str(), "rb");
        if (!f) return;
        std::vector<uint8_t> buf(65536);
        size_t n;
        while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) d.insert(d.end(), buf.data(), buf.data() + n);
        std::fclose(f);
        // the last 4 bytes: a checksum, so a damaged file is made anew instead of believed
        if (d.size() < 12) return;
        uint32_t sum;
        std::memcpy(&sum, d.data() + d.size() - 4, 4);
        d.resize(d.size() - 4);
        if (checksum(d) != sum) return;
        size_t at = 0;
        bool ok = true;
        auto u32 = [&]() -> uint32_t {
            uint32_t v = 0;
            if (d.size() - at < 4) { ok = false; return 0; }
            std::memcpy(&v, d.data() + at, 4);
            at += 4;
            return v;
        };
        auto str = [&]() -> std::string {
            const uint32_t len = u32();
            if (!ok || d.size() - at < len) { ok = false; return std::string(); }
            std::string v((const char *)d.data() + at, len);
            at += len;
            return v;
        };
        if (u32() != kMagic) return;
        const uint32_t nf = u32();
        for (uint32_t i = 0; ok && i < nf; i++) {
            const std::string s = str();
            const uint32_t ne = u32();
            for (uint32_t k = 0; ok && k < ne; k++) {
                const std::string e = str();
                const uint32_t nc = u32();
                if (!ok || (d.size() - at) / 4 < nc) { ok = false; break; }
                std::vector<uint32_t> v(nc);
                if (nc) std::memcpy(v.data(), d.data() + at, (size_t)nc * 4);
                at += (size_t)nc * 4;
                files[s][e] = std::move(v);
            }
        }
        if (!ok) files.clear();
    }
    void save() {
        if (!reads) return;                               // nothing new
        // mods that are off for now keep theirs while the file is the same
        for (auto it = files.begin(); it != files.end();) {
            const std::string s = it->first;
            size_t b = s.rfind('|');
            b = b == std::string::npos || b == 0 ? std::string::npos : s.rfind('|', b - 1);
            const bool keep = used.count(s) || (b != std::string::npos && sig(s.substr(0, b)) == s);
            it = keep ? std::next(it) : files.erase(it);
        }
        std::vector<uint8_t> d;
        auto u32 = [&](uint32_t v) {
            uint8_t w[4];
            std::memcpy(w, &v, 4);
            d.insert(d.end(), w, w + 4);
        };
        auto str = [&](const std::string &v) { u32((uint32_t)v.size()); d.insert(d.end(), v.begin(), v.end()); };
        u32(kMagic);
        u32((uint32_t)files.size());
        for (const auto &f : files) {
            str(f.first);
            u32((uint32_t)f.second.size());
            for (const auto &e : f.second) {
                str(e.first);
                u32((uint32_t)e.second.size());
                for (uint32_t c : e.second) u32(c);
            }
        }
        u32(checksum(d));
        // the launcher and the game may both be loading: each writes its own file, then renames
#if defined(_WIN32)
        const std::string tmp = path + ".part";
#else
        const std::string tmp = path + "." + std::to_string((long)getpid()) + ".part";
#endif
        std::FILE *f = std::fopen(tmp.c_str(), "wb");
        if (!f) return;
        bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
        ok = std::fclose(f) == 0 && ok;
#if defined(_WIN32)
        if (ok) std::remove(path.c_str());
#endif
        if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) std::remove(tmp.c_str());
    }
    static uint32_t checksum(const std::vector<uint8_t> &d) {
        uint32_t h = 2166136261u;
        for (uint8_t c : d) h = (h ^ c) * 16777619u;
        return h;
    }
};

// Frame counts through a reader; `ok` false when a read inside the file failed.
std::vector<uint32_t> checked_counts(const ByteReader &rd, uint64_t size, bool field, bool &ok) {
    ok = true;
    return anim_frame_counts([&](uint64_t off, void *buf, size_t n) {
        if (rd(off, buf, n)) return true;
        ok = false;
        return false;
    }, size, field);
}

// Frame counts of one override (an archive entry read in place, or a folder mod's file).
std::vector<uint32_t> override_frames(const Override &o, bool field, AnimCache &ac) {
    const Mod &m = *g.mods[o.mod];
    const std::string sig = ac.sig(m.iro ? m.path : o.file), key = m.iro ? o.file : std::string();
    if (const std::vector<uint32_t> *c = ac.find(sig, key)) return *c;
    std::vector<uint32_t> r;
    bool ok = true;
    if (m.iro) {
        const IroArchive::Entry *e = m.iro->find(o.file);
        if (!e) return {};
        if ((e->flags & 0xFu) == 0) {
            const IroArchive *iro = m.iro.get();
            r = checked_counts([iro, e](uint64_t off, void *buf, size_t n) { return iro->read_stored(*e, off, buf, n); },
                               e->length, field, ok);
        } else {
            std::vector<uint8_t> d;                      // compressed: unpacked whole
            if (!m.iro->read(o.file, d)) return {};
            r = checked_counts([&d](uint64_t off, void *buf, size_t n) {
                if (off + n > d.size()) return false;
                std::memcpy(buf, d.data() + off, n);
                return true;
            }, d.size(), field, ok);
        }
    } else {
        std::FILE *f = std::fopen(o.file.c_str(), "rb");
        if (!f) return {};
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        if (size > 0)
            r = checked_counts([f](uint64_t off, void *buf, size_t n) {
                return std::fseek(f, (long)off, SEEK_SET) == 0 && std::fread(buf, 1, n, f) == n;
            }, (uint64_t)size, field, ok);
        std::fclose(f);
    }
    if (ok) ac.put(sig, key, r);
    return r;
}

// Leave out every mod animation that is the file below it with in-between frames (see above).
// `game`: the game folder (data/field/char.lgp, data/battle/battle.lgp, data/battle/magic.lgp).
// ---- Field scripts made from an older release of the game (GitHub #115) ----
// A mod's field script (flevel.lgp/<field>.chunk.1) replaces the whole script section. Enhanced
// Stock UI restyles the dialog boxes of every field that way, from the scripts of the older PC
// release; the 2026 Steam release added scripts to some fields (lastmap, before Bizarro Sephiroth:
// ~20 of them -- Cloud's, the party's, HEN's and MESS's -- which hide background parts), and with
// the old copy those fields showed grey tiles. New Threat ships the same old copy. A mod script
// that has the game's entities, lacks scripts the game has, and adds none of its own is such a
// copy: it is left out for that field, and the game's own script is used. A mod that adds scripts
// (a gameplay change) is never left out.

// The first `want` bytes of one override (read in place, or unpacked whole).
bool read_head(const Override &o, size_t want, std::vector<uint8_t> &out) {
    const Mod &m = *g.mods[o.mod];
    out.clear();
    if (m.iro) {
        const IroArchive::Entry *e = m.iro->find(o.file);
        if (!e) return false;
        if ((e->flags & 0xFu) == 0) {
            const size_t n = std::min<size_t>(want, e->length);
            out.resize(n);
            return m.iro->read_stored(*e, 0, out.data(), n);
        }
        if (!m.iro->read(o.file, out)) return false;
        if (out.size() > want) out.resize(want);
        return true;
    }
    std::FILE *f = std::fopen(o.file.c_str(), "rb");
    if (!f) return false;
    out.resize(want);
    const size_t n = std::fread(out.data(), 1, want, f);
    std::fclose(f);
    out.resize(n);
    return n > 0;
}

// FF7's LZS, stopping after `want` bytes of output.
std::vector<uint8_t> lzs_head(const uint8_t *src, size_t n, size_t want) {
    std::vector<uint8_t> out;
    uint8_t win[4096] = {};
    unsigned r = 0xFEE;
    size_t i = 0;
    while (i < n && out.size() < want) {
        const uint8_t flags = src[i++];
        for (int b = 0; b < 8 && i < n && out.size() < want; b++) {
            if (flags & (1 << b)) {
                const uint8_t c = src[i++];
                out.push_back(c); win[r] = c; r = (r + 1) & 0xFFF;
            } else {
                if (i + 1 >= n) { i = n; break; }
                const unsigned lo = src[i], hi = src[i + 1];
                i += 2;
                const unsigned off = lo | ((hi & 0xF0) << 4), len = (hi & 0xF) + 3;
                for (unsigned k = 0; k < len; k++) {
                    const uint8_t c = win[(off + k) & 0xFFF];
                    out.push_back(c); win[r] = c; r = (r + 1) & 0xFFF;
                }
            }
        }
    }
    return out;
}

// A script section's entities and, per entity, the length of each of its 32 scripts (0 = not
// there: a slot that repeats the previous offset). false if s is too short for its tables.
struct ScriptShape { std::vector<std::string> names; std::vector<std::array<uint32_t, 32>> len; };
bool script_shape(const uint8_t *s, size_t n, ScriptShape &sh) {
    if (n < 32) return false;
    const unsigned ne = s[2];
    uint16_t str_off, nakao;
    std::memcpy(&str_off, s + 4, 2);
    std::memcpy(&nakao, s + 6, 2);
    const size_t tab = 32 + 8 * (size_t)ne + 4 * (size_t)nakao;
    if (ne == 0 || tab + 64 * (size_t)ne > n) return false;
    std::vector<uint16_t> all;
    std::vector<std::array<uint16_t, 32>> offs(ne);
    for (unsigned e = 0; e < ne; e++) {
        sh.names.emplace_back((const char *)s + 32 + 8 * e, strnlen((const char *)s + 32 + 8 * e, 8));
        std::memcpy(offs[e].data(), s + tab + 64 * e, 64);
        for (uint16_t o : offs[e]) all.push_back(o);
    }
    all.push_back(str_off);
    std::sort(all.begin(), all.end());
    for (unsigned e = 0; e < ne; e++) {
        std::array<uint32_t, 32> l{};
        for (int k = 0; k < 32; k++) {
            if (k > 0 && offs[e][k] == offs[e][k - 1]) continue;
            auto nx = std::upper_bound(all.begin(), all.end(), offs[e][k]);
            l[k] = nx == all.end() ? 0 : (uint32_t)(*nx - offs[e][k]);
        }
        sh.len.push_back(l);
    }
    return true;
}

void drop_outdated_field_scripts(const std::string &game) {
    Lgp flevel;
    bool tried = false, have = false;
    std::map<int, int> dropped, older;                // mod -> fields
    for (auto &kv : g.map) {
        std::string k = kv.first;
        if (k.compare(0, 7, "direct/") == 0) k = k.substr(7);
        if (k.compare(0, 11, "flevel.lgp/") != 0 || k.size() < 20 || k.compare(k.size() - 8, 8, ".chunk.1") != 0) continue;
        const std::string field = k.substr(11, k.size() - 19);
        if (field.find('/') != std::string::npos) continue;
        if (!tried) { tried = true; have = flevel.open(join(game, "data/field/flevel.lgp")); }
        if (!have) return;
        // the game's own script section: its LZS-packed field file, unpacked up to the tables
        ByteReader rd;
        uint64_t size = 0;
        if (!flevel.entry(field, rd, size) || size < 8) continue;
        std::vector<uint8_t> packed((size_t)std::min<uint64_t>(size - 4, 48 * 1024));
        if (!rd(4, packed.data(), packed.size())) continue;
        std::vector<uint8_t> own = lzs_head(packed.data(), packed.size(), 32 * 1024);
        if (own.size() < 46) continue;
        uint32_t s0;
        std::memcpy(&s0, own.data() + 6, 4);
        if ((size_t)s0 + 4 >= own.size()) continue;
        ScriptShape mine;
        if (!script_shape(own.data() + s0 + 4, own.size() - s0 - 4, mine)) continue;
        std::vector<Override> &chain = kv.second;
        for (size_t i = chain.size(); i-- > 0;) {
            std::vector<uint8_t> head;
            ScriptShape theirs;
            if (!read_head(chain[i], 32 * 1024, head) || !script_shape(head.data(), head.size(), theirs)) continue;
            if (theirs.names != mine.names) continue;  // other entities: not a copy of the game's script
            int missing = 0, extra = 0;
            for (size_t e = 0; e < mine.names.size(); e++)
                for (int s = 0; s < 32; s++) {
                    const bool a = mine.len[e][s] > 1, b = theirs.len[e][s] > 1;   // 1 byte: an empty script (RET)
                    missing += a && !b;
                    extra += b && !a;
                }
            if (missing == 0 || extra != 0) continue;
            // Many fields gained small scripts in the 2026 release (a 7-byte one per party member,
            // short waits) with no visible change from the old copy; only fields known to break with
            // it are taken from the game (364 of ESUI's 704 scripts are such copies: all kept but these).
            static const char *const k_broken[] = { "lastmap" };   // #115: grey tiles before Bizarro Sephiroth
            bool broken = false;
            for (const char *b2 : k_broken) broken |= field == b2;
            if (!broken) { older[chain[i].mod]++; continue; }
            dropped[chain[i].mod]++;
            std::fprintf(stderr, "[mods] %s: field script %s lacks %d script(s) of this release's: the game's own used\n",
                         g.mods[chain[i].mod]->name.c_str(), field.c_str(), missing);
            chain.erase(chain.begin() + (long)i);
        }
    }
    for (auto it = g.map.begin(); it != g.map.end();) it = it->second.empty() ? g.map.erase(it) : std::next(it);
    for (const auto &d : dropped)
        std::fprintf(stderr, "[mods] %s: %d field script(s) made from an older release of the game left out\n",
                     g.mods[d.first]->name.c_str(), d.second);
    for (const auto &d : older)
        std::fprintf(stderr, "[mods] %s: %d field script(s) made from an older release of the game (kept)\n",
                     g.mods[d.first]->name.c_str(), d.second);
}

void drop_interpolated_animations(const std::string &game, const std::string &cache_file) {
    AnimCache ac;
    ac.load(cache_file);
    // the game's archives, opened only for counts not known yet
    struct GameLgp { std::string path; Lgp lgp; bool tried = false, have = false; };
    GameLgp chr, btl, mag;
    chr.path = join(game, "data/field/char.lgp");
    btl.path = join(game, "data/battle/battle.lgp");
    mag.path = join(game, "data/battle/magic.lgp");
    struct Anim { std::string key, name; GameLgp *lgp; bool field; };
    std::vector<Anim> anims;
    std::map<int, std::pair<int, int>> dropped;          // mod -> (files, m)
    for (const auto &kv : g.map) {
        std::string k = kv.first;
        if (k.compare(0, 7, "direct/") == 0) k = k.substr(7);
        size_t slash = k.find('/');
        if (slash == std::string::npos || k.find('/', slash + 1) != std::string::npos) continue;
        const std::string dir = k.substr(0, slash), name = k.substr(slash + 1);
        GameLgp *lgp = nullptr;
        bool field = false;
        if (dir == "char" && name.size() > 2 && name.compare(name.size() - 2, 2, ".a") == 0) { lgp = &chr; field = true; }
        else if (dir == "battle" && name.size() == 4 && name.compare(2, 2, "da") == 0) lgp = &btl;
        else if (dir == "magic" && name.size() > 4 && name.compare(name.size() - 4, 3, ".a0") == 0) lgp = &mag;
        else continue;
        anims.push_back({ kv.first, name, lgp, field });
    }
    // What is not known yet is read in the archives' own order, not the map's: an SD card reads a
    // run of small pieces far faster than the same ones scattered over gigabytes.
    {
        struct Entry { int mod; uint64_t off; const Override *o; bool field; };
        std::vector<Entry> in_order;
        for (const Anim &a : anims)
            for (const Override &o : g.map[a.key]) {
                const Mod &m = *g.mods[o.mod];
                const IroArchive::Entry *e = m.iro ? m.iro->find(o.file) : nullptr;
                if (e) in_order.push_back({ o.mod, e->offset, &o, a.field });
            }
        std::sort(in_order.begin(), in_order.end(), [](const Entry &a, const Entry &b) { return a.mod != b.mod ? a.mod < b.mod : a.off < b.off; });
        for (const Entry &u : in_order) override_frames(*u.o, u.field, ac);
    }
    for (const Anim &a : anims) {
        const std::string &name = a.name;
        const bool field = a.field;
        GameLgp *lgp = a.lgp;
        std::vector<Override> &chain = g.map[a.key];
        std::vector<uint32_t> base;
        bool base_read = false;
        // bottom up, so a file is compared with what is really below it once the others are out
        for (size_t i = chain.size(); i-- > 0;) {
            std::vector<uint32_t> mine = override_frames(chain[i], field, ac);
            if (mine.empty()) continue;
            int m = 0;
            if (i + 1 < chain.size()) m = interpolated_by(mine, override_frames(chain[i + 1], field, ac));
            if (!m) {
                if (!base_read) {
                    const std::string sig = ac.sig(lgp->path);
                    if (const std::vector<uint32_t> *c = ac.find(sig, name)) base = *c;
                    else {
                        if (!lgp->tried) { lgp->tried = true; lgp->have = lgp->lgp.open(lgp->path); }
                        ByteReader rd;
                        uint64_t size = 0;
                        bool ok = lgp->have;
                        if (ok && lgp->lgp.at.count(name)) {
                            if (lgp->lgp.entry(name, rd, size)) base = checked_counts(rd, size, field, ok);
                            else ok = false;
                        }
                        if (ok) ac.put(sig, name, base);
                    }
                    base_read = true;
                }
                m = interpolated_by(mine, base);
            }
            if (!m) continue;
            auto &d = dropped[chain[i].mod];
            d.first++;
            d.second = std::max(d.second, m);
            chain.erase(chain.begin() + (long)i);
        }
    }
    ac.save();
    if (!anims.empty())
        std::fprintf(stderr, "[mods] %zu mod animation(s), %zu frame count(s) read from the files\n", anims.size(), ac.reads);
    for (auto it = g.map.begin(); it != g.map.end();) it = it->second.empty() ? g.map.erase(it) : std::next(it);
    for (const auto &d : dropped)
        std::fprintf(stderr, "[mods] %s: %d animation(s) with their own in-between frames (x%d) left out; the game adds them itself at every frame rate\n",
                     g.mods[d.first]->name.c_str(), d.second.first, d.second.second);
}

extern "C" int ff7_mods_load(const char *profile_path, const char *cache_dir) {
    const auto t_begin = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g.lock);
    g_dirs.clear();
    g.mods.clear();
    g.map.clear();
    g.order_moves.clear();
    g.setting_changes.clear();
    g.vars = RuntimeVars();
    g.cache = cache_dir ? cache_dir : "";
    if (!profile_path || !is_file(profile_path)) return 0;
    pugi::xml_document doc;
    if (!doc.load_file(profile_path)) { std::fprintf(stderr, "[mods] cannot parse %s\n", profile_path); return -1; }
    pugi::xml_node prof = doc.child("Profile");
    if (const char *lang = prof.attribute("Language").value(); lang && *lang) g.language = lower(lang);
    std::string base = profile_path;
    for (char &c : base) if (c == '\\') c = '/';
    base = base.find('/') == std::string::npos ? std::string(".") : base.substr(0, base.rfind('/'));

    // 7th Heaven's variable aliases (Time, FieldID, ...), next to the profile.
    if (std::FILE *vf = std::fopen(join(base, "7thHeaven.var").c_str(), "rb")) {
        std::string text;
        char vb[4096];
        size_t r;
        while ((r = std::fread(vb, 1, sizeof vb, vf)) > 0) text.append(vb, r);
        std::fclose(vf);
        g.vars.load_aliases(text);
    }

    // FFNx's settings for "ffnx_<key> = N" conditions (Profile.cs IsConfigActive reads
    // Sys.FFNxConfig): <files>/game/FFNx.toml, next to the mods folder. Integer values only, as
    // there (int.Parse). Tsunamods' widescreen battle layouts are chosen on ffnx_aspect_ratio = 2.
    OptionValues ffnx;
    auto trim = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r\n\""), b = s.find_last_not_of(" \t\r\n\"");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    if (std::FILE *tf = std::fopen(join(base, "../game/FFNx.toml").c_str(), "rb")) {
        char line[512];
        while (std::fgets(line, sizeof line, tf)) {
            std::string l = line;
            size_t eq = l.find('=');
            if (l.empty() || l[0] == '#' || l[0] == '[' || eq == std::string::npos) continue;
            std::string key = lower(trim(l.substr(0, eq))), val = trim(l.substr(eq + 1));
            size_t hash = val.find('#');
            if (hash != std::string::npos) val = trim(val.substr(0, hash));
            char *end = nullptr;
            long v = std::strtol(val.c_str(), &end, 10);
            if (key.empty() || val.empty() || *end) continue;
            ffnx["ffnx_" + key] = (int)v;
        }
        std::fclose(tf);
    }

    struct Pending { std::unique_ptr<Mod> mod; OptionValues chosen; long long open_ms; };
    auto since_ms = [](std::chrono::steady_clock::time_point t) {
        return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
    };
    std::vector<Pending> pending;
    std::set<std::string> keep;              // cache folders of the profile's mods, on or off
    for (pugi::xml_node mn : prof.children("Mod")) {
        std::string p = mn.attribute("Path").value();
        for (char &c : p) if (c == '\\') c = '/';
        if (p.empty()) continue;
        keep.insert(cache_name(p.substr(p.rfind('/') + 1)));
        // The launcher keeps disabled mods in the profile (their order and options survive).
        if (pugi::xml_attribute en = mn.attribute("Enabled"); en && !en.as_bool(true)) continue;
        if (p[0] != '/' && !(p.size() > 1 && p[1] == ':')) p = join(base, p);
        auto m = std::make_unique<Mod>();
        m->path = p;
        m->name = p.substr(p.rfind('/') + 1);
        m->mtime = mtime_of(p);
        const auto t_open = std::chrono::steady_clock::now();
        if (lower(p).size() > 4 && lower(p).compare(p.size() - 4, 4, ".iro") == 0) {
            m->iro = std::make_unique<IroArchive>();
            if (!m->iro->open(p)) { std::fprintf(stderr, "[mods] %s: %s, skipped\n", m->name.c_str(), m->iro->error().c_str()); continue; }
        } else if (!is_dir(p)) {
            std::fprintf(stderr, "[mods] %s: not found, skipped\n", p.c_str());
            continue;
        }
        std::string err;
        if (!load_modinfo(*m, err)) { std::fprintf(stderr, "[mods] %s: %s, skipped\n", m->name.c_str(), err.c_str()); continue; }
        OptionValues chosen;
        for (pugi::xml_node o : mn.children("Option")) chosen[lower(o.attribute("ID").value())] = o.attribute("Value").as_int();
        pending.push_back({ std::move(m), std::move(chosen), since_ms(t_open) });
    }

    // The mods' <OrderConstraints>, as 7th Heaven's auto-sort applies them (MyModsViewModel
    // AutoSortBasedOnCategory: each mod in turn moved below its After mods, then above its Before
    // mods). 7th Heaven also refuses to start with such an order unless the player insists; here
    // the order is fixed and logged. Finishing Touch declares Before Enhanced Stock UI: below it,
    // ESUI's battle hext overwrote one byte of FT's rewritten call at 0x6DD49F and every battle
    // crashed (issue #12).
    auto find_id = [&](const std::string &id) {
        for (size_t k = 0; k < pending.size(); k++) if (lower(pending[k].mod->info.id) == id) return (int)k;
        return -1;
    };
    std::vector<Mod *> by_turn;
    for (const Pending &pm : pending) by_turn.push_back(pm.mod.get());
    for (Mod *who : by_turn) {
        auto move = [&](const std::string &other, bool after) {
            int o = find_id(other), me = -1;
            for (size_t k = 0; k < pending.size(); k++) if (pending[k].mod.get() == who) me = (int)k;
            if (o < 0 || o == me || (after ? o < me : o > me)) return;
            Pending pm = std::move(pending[me]);
            pending.erase(pending.begin() + me);
            int to = find_id(other);                         // its place after the removal
            pending.insert(pending.begin() + (after ? to + 1 : to), std::move(pm));
            const Mod *o2 = pending[after ? to : to + 1].mod.get();
            g.order_moves.push_back({ who, o2, after });
            std::fprintf(stderr, "[mods] %s moved %s %s (its mod.xml load order)\n", who->name.c_str(),
                         after ? "below" : "above", o2->name.c_str());
        };
        for (const std::string &id : who->info.order_after) move(id, true);
        for (const std::string &id : who->info.order_before) move(id, false);
    }

    // The mods' <Compatibility><Setting>s, as 7th Heaven applies them at launch (GetConstraints
    // with the options as chosen, then Constraint.Verify on each): the other mod's option is set to
    // the Require, or off a Forbid value. Finishing Touch's theme sets a dozen of Enhanced Stock
    // UI's (its battle view, battle boxes, ...); without them both mods drew their own battle
    // layout, names over the HP numbers.
    // 7th Heaven writes each change into the profile, so over launches the values settle (Finishing
    // Touch's theme off sets its own battle view to Theme Off, and from then on its "battle view 11"
    // rules no longer apply). The profile is not written here, so the same is reached in passes:
    // each pass applies, to the options as chosen, the rules that the previous pass's values call for.
    {
        struct Need { std::vector<int> require; std::vector<int> forbid; };
        std::vector<OptionValues> orig, vals;
        for (const Pending &pm : pending) orig.push_back(pm.chosen);
        vals = orig;
        for (int pass = 0; pass < 8; pass++) {
            const bool last = pass == 7;
            std::map<std::pair<int, std::string>, Need> needs;
            for (size_t a = 0; a < pending.size(); a++) {
                const ModInfo &info = pending[a].mod->info;
                const OptionValues mine = info.values(vals[a]);
                for (const ModInfo::CompatSetting &cs : info.compat_settings) {
                    if (!cs.my_id.empty()) {
                        auto it = mine.find(cs.my_id);
                        if (it == mine.end() || it->second != cs.my_value) continue;
                    }
                    int b = find_id(cs.mod_id);
                    if (b < 0) continue;
                    Need &n = needs[{ b, cs.their_id }];
                    if (cs.has_require) n.require.push_back(cs.require);
                    n.forbid.insert(n.forbid.end(), cs.forbid.begin(), cs.forbid.end());
                }
            }
            std::vector<OptionValues> next = orig;
            for (const auto &kv : needs) {
                const int ti = kv.first.first;
                const ModInfo &tinfo = pending[ti].mod->info;
                const ConfigOption *opt = nullptr;
                for (const ConfigOption &o : tinfo.options) if (lower(o.id) == kv.first.second) opt = &o;
                if (!opt) continue;                                  // 7th Heaven: the option no longer exists
                std::vector<std::pair<int, std::string>> allowed = opt->values;
                if (allowed.empty()) allowed = { { 0, "Off" }, { 1, "On" } };
                const Need &n = kv.second;
                auto forbidden = [&](int v) { return std::find(n.forbid.begin(), n.forbid.end(), v) != n.forbid.end(); };
                const int cur = tinfo.values(next[ti])[kv.first.second];
                int want = cur;
                bool clash = false;
                if (!n.require.empty()) {
                    want = n.require[0];
                    for (int r : n.require) clash |= (r != want);
                    clash |= forbidden(want);
                    bool exists = false;
                    for (const auto &v : allowed) exists |= (v.first == want);
                    clash |= !exists;
                } else if (forbidden(cur)) {
                    clash = true;
                    for (const auto &v : allowed) if (!forbidden(v.first)) { want = v.first; clash = false; break; }
                }
                if (clash) {     // 7th Heaven refuses to start; here the option stays as chosen
                    if (last) std::fprintf(stderr, "[mods] %s: option %s: the other mods ask for values that clash, left as chosen\n",
                                           pending[ti].mod->name.c_str(), opt->id.c_str());
                    continue;
                }
                next[ti][kv.first.second] = want;
            }
            if (next == vals) break;
            vals = std::move(next);
        }
        // what changed against the options as chosen
        for (size_t i = 0; i < pending.size(); i++) {
            const ModInfo &info = pending[i].mod->info;
            const OptionValues before = info.values(orig[i]), after = info.values(vals[i]);
            for (const ConfigOption &o : info.options) {
                const std::string id = lower(o.id);
                auto bi = before.find(id), ai = after.find(id);
                if (bi == before.end() || ai == after.end() || bi->second == ai->second) continue;
                std::string vname = std::to_string(ai->second);
                for (const auto &v : o.values) if (v.first == ai->second && !v.second.empty()) vname = v.second;
                g.setting_changes.push_back({ pending[i].mod.get(), o.name.empty() ? o.id : o.name, vname });
                std::fprintf(stderr, "[mods] %s: option %s set to %s (another mod's compatibility settings)\n",
                             pending[i].mod->name.c_str(), o.id.c_str(), vname.c_str());
            }
            pending[i].chosen = vals[i];
        }
    }

    // The frame rate is the launcher's (Settings > Frame rate; it ignores the mods' ff7_fps_limiter,
    // GitHub #63, #70). A mod that picks ff7_fps_limiter with one of its own options (60/30 FPS
    // Gameplay's FPS Mode: 1 original, 2 30 FPS battles, 3 60 FPS) gets that option set to match,
    // so the folders and flags it ties to a frame rate are the ones for the frame rate the game runs
    // at: the same value, else the highest below it (120 FPS takes the 60 FPS choice).
    if (auto lim = ffnx.find("ffnx_ff7_fps_limiter"); lim != ffnx.end()) {
        for (Pending &pm : pending) {
            const ModInfo &info = pm.mod->info;
            std::string opt;
            int pick = 0, pick_lim = -1;
            for (size_t i = 0; i < info.ffnx_config.size() && i < info.ffnx_config_when.size(); i++) {
                if (lower(info.ffnx_config[i].first) != "ff7_fps_limiter" || info.ffnx_config_when[i].size() != 1) continue;
                const auto &w = info.ffnx_config_when[i][0];
                char *e1 = nullptr, *e2 = nullptr;
                const long l = std::strtol(info.ffnx_config[i].second.c_str(), &e1, 10);
                const long v = std::strtol(w.second.c_str(), &e2, 10);
                if (*e1 || *e2 || w.second.empty() || (!opt.empty() && opt != w.first)) continue;
                opt = w.first;
                if (l <= lim->second && l > pick_lim) { pick_lim = (int)l; pick = (int)v; }
            }
            if (pick_lim < 0) continue;
            const OptionValues now = info.values(pm.chosen);
            auto cur = now.find(opt);
            if (cur != now.end() && cur->second == pick) continue;
            pm.chosen[opt] = pick;
            std::fprintf(stderr, "[mods] %s: option %s set to %d to match the frame rate in Settings (ff7_fps_limiter %d)\n",
                         pm.mod->name.c_str(), opt.c_str(), pick, lim->second);
        }
    }

    {   // the folders add_folder will list below
        std::vector<std::string> dirs;
        for (const Pending &pm : pending) {
            const Mod &mod = *pm.mod;
            if (mod.iro) continue;
            OptionValues opts = mod.info.values(pm.chosen);
            for (const auto &kv : ffnx) opts.emplace(kv.first, kv.second);
            auto want = [&](const std::string &folder) {
                std::string dir = norm_key(folder).empty() ? mod.path : resolve_ci(mod.path, folder);
                if (!dir.empty()) dirs.push_back(std::move(dir));
            };
            for (const ConditionalFolder &c : mod.info.conditionals)
                if (is_active(c.active_when.get(), opts, g.language)) want(c.folder);
            for (const ModFolder &f : mod.info.mod_folders)
                if (is_active(f.active_when.get(), opts, g.language)) want(f.folder);
            if (mod.info.conditionals.empty() && mod.info.mod_folders.empty()) want("");
        }
        const auto t_ahead = std::chrono::steady_clock::now();
        const size_t before = g_dirs.size();
        read_dirs_ahead(std::move(dirs));
        if (g_dirs.size() > before)
            std::fprintf(stderr, "[mods] %zu folder(s) of unpacked mods listed in %lld ms\n", g_dirs.size() - before, since_ms(t_ahead));
    }

    for (Pending &pm : pending) {
        OptionValues opts = pm.mod->info.values(pm.chosen);
        for (const auto &kv : ffnx) opts.emplace(kv.first, kv.second);   // a mod's own option wins
        int mi = (int)g.mods.size();
        const auto t_mod = std::chrono::steady_clock::now();
        g.mods.push_back(std::move(pm.mod));
        Mod &mod = *g.mods[mi];
        mod.cache_dir = cache_name(mod.name);
        for (int k = 0; k < mi; k++)                 // two mods of the same name (other folders)
            if (g.mods[k]->cache_dir == mod.cache_dir) { mod.cache_dir += "_" + std::to_string(mi); keep.insert(mod.cache_dir); break; }
        for (const auto &v : mod.info.variables) g.vars.add_alias(v.first, v.second);
        // AppCore Profile.GetRuntime: active Conditionals and ModFolders; the mod root only
        // when it has neither (Wrap.cs). Conditionals come first, as there.
        int folders = 0;
        for (const ConditionalFolder &c : mod.info.conditionals) {
            if (!is_active(c.active_when.get(), opts, g.language)) continue;
            add_folder(mi, c.folder, &c);   // its run-time conditions are checked at each open
            mod.hext_folders.push_back(c.folder);
            folders++;
        }
        for (const ModFolder &f : mod.info.mod_folders) {
            if (!is_active(f.active_when.get(), opts, g.language)) continue;
            add_folder(mi, f.folder);
            mod.hext_folders.push_back(f.folder);
            folders++;
        }
        if (mod.info.conditionals.empty() && mod.info.mod_folders.empty()) add_folder(mi, "");
        mod.hext_folders.push_back("");
        for (const std::string &w : mod.info.windows_code)
            std::fprintf(stderr, "[mods] %s: %s -- Windows code, not supported on Android\n", mod.name.c_str(), w.c_str());
        std::fprintf(stderr, "[mods] %s \"%s\" %s: %d active folder(s) (%lld + %lld ms)\n", mod.name.c_str(), mod.info.name.c_str(),
                     mod.info.version.c_str(), folders, pm.open_ms, since_ms(t_mod));
    }
    // The mod.xml at a mod's root is metadata, never a game file.
    g.map.erase("mod.xml");
    const auto t_listed = std::chrono::steady_clock::now();
    drop_interpolated_animations(join(base, "../game"), join(base, "../modanims.bin"));
    drop_outdated_field_scripts(join(base, "../game"));   // #115
    const auto t_end = std::chrono::steady_clock::now();
    auto ms = [](auto d) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::fprintf(stderr, "[mods] %zu mod(s), %zu game paths replaced (file lists %lld ms, animations %lld ms)\n",
                 g.mods.size(), g.map.size(), ms(t_listed - t_begin), ms(t_end - t_listed));
    prune_cache(g.cache, keep);
    start_cache_limit(join(base, ".."), g.cache, keep);
    return 0;
}

extern "C" unsigned long long ff7_mods_cache_bytes(void) {
    std::lock_guard<std::mutex> lk(cl.lock);
    return cl.total;
}

namespace {
std::string jesc(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c == '\n') o += "\\n";
        else if (c < 0x20) continue;
        else o += (char)c;
    }
    return o;
}
// Files in a mod's active folders that are not game files: its own metadata.
bool is_game_file(const std::string &key) {
    if (key == "mod.xml" || key.compare(0, 5, "hext/") == 0 || key.compare(0, 7, "preview") == 0) return false;
    if (key.find('/') != std::string::npos) return true;
    static const char *const meta[] = { ".png", ".jpg", ".jpeg", ".gif", ".txt", ".md", ".pdf", ".url", ".html", ".htm" };
    for (const char *e : meta) {
        size_t n = std::strlen(e);
        if (key.size() > n && key.compare(key.size() - n, n, e) == 0) return false;
    }
    return true;
}
std::string area_of(const std::string &key) {
    size_t s = key.find('/');
    return s == std::string::npos ? std::string("(root)") : key.substr(0, s);
}
}  // namespace

// The enabled mods of a profile, loaded as the game loads them, and where they collide:
// game files two mods both replace (the first in the profile wins, as in the game), and the
// mods' own <Compatibility> declarations. JSON; the caller frees it.
extern "C" char *ff7_mods_conflicts_json(const char *profile_path) {
    ff7_mods_load(profile_path, "");
    { std::lock_guard<std::mutex> dl(g.lock); g_dirs.clear(); }   // no hext pass follows
    std::lock_guard<std::mutex> lk(g.lock);
    struct Pair { int files = 0; std::map<std::string, int> areas; std::vector<std::string> examples; bool conditional = false; };
    std::map<std::pair<int, int>, Pair> pairs;               // (winner, loser)
    for (const auto &kv : g.map) {
        if (!is_game_file(kv.first) || kv.second.size() < 2) continue;
        const int w = kv.second[0].mod;
        std::vector<int> seen{ w };
        for (size_t i = 1; i < kv.second.size(); i++) {
            const int l = kv.second[i].mod;
            if (std::find(seen.begin(), seen.end(), l) != seen.end()) continue;
            seen.push_back(l);
            Pair &p = pairs[{ w, l }];
            p.files++;
            p.areas[area_of(kv.first)]++;
            if (p.examples.size() < 6) p.examples.push_back(kv.first);
            if (kv.second[0].cond && kv.second[0].cond->has_runtime_conditions) p.conditional = true;
        }
    }
    std::string j = "{\"mods\":[";
    for (size_t i = 0; i < g.mods.size(); i++) {
        const Mod &m = *g.mods[i];
        j += std::string(i ? "," : "") + "{\"file\":\"" + jesc(m.name) + "\",\"id\":\"" + jesc(lower(m.info.id)) +
             "\",\"name\":\"" + jesc(m.info.name.empty() ? m.name : m.info.name) + "\"}";
    }
    j += "],\"overlaps\":[";
    bool first = true;
    for (const auto &kv : pairs) {
        const Pair &p = kv.second;
        std::vector<std::pair<int, std::string>> areas;
        for (const auto &a : p.areas) areas.push_back({ a.second, a.first });
        std::sort(areas.rbegin(), areas.rend());
        j += std::string(first ? "" : ",") + "{\"winner\":" + std::to_string(kv.first.first) + ",\"loser\":" +
             std::to_string(kv.first.second) + ",\"files\":" + std::to_string(p.files) + ",\"conditional\":" +
             (p.conditional ? "true" : "false") + ",\"areas\":[";
        for (size_t i = 0; i < areas.size() && i < 5; i++)
            j += std::string(i ? "," : "") + "{\"area\":\"" + jesc(areas[i].second) + "\",\"files\":" + std::to_string(areas[i].first) + "}";
        j += "],\"examples\":[";
        for (size_t i = 0; i < p.examples.size(); i++) j += std::string(i ? "," : "") + "\"" + jesc(p.examples[i]) + "\"";
        j += "]}";
        first = false;
    }
    // <Compatibility>: Forbid against another enabled mod; Require of a mod not enabled
    j += "],\"forbids\":[";
    first = true;
    for (size_t i = 0; i < g.mods.size(); i++)
        for (const auto &f : g.mods[i]->info.compat_forbids)
            for (size_t k = 0; k < g.mods.size(); k++)
                if (k != i && lower(g.mods[k]->info.id) == f.mod_id) {
                    j += std::string(first ? "" : ",") + "{\"mod\":" + std::to_string(i) + ",\"other\":" + std::to_string(k) +
                         ",\"why\":\"" + jesc(f.description) + "\"}";
                    first = false;
                }
    j += "],\"requires\":[";
    first = true;
    for (size_t i = 0; i < g.mods.size(); i++)
        for (const auto &r : g.mods[i]->info.compat_requires) {
            bool have = false;
            for (const auto &o : g.mods) if (lower(o->info.id) == r.mod_id) have = true;
            if (have) continue;
            j += std::string(first ? "" : ",") + "{\"mod\":" + std::to_string(i) + ",\"id\":\"" + jesc(r.mod_id) +
                 "\",\"why\":\"" + jesc(r.description) + "\"}";
            first = false;
        }
    // <OrderConstraints> the profile's order broke; the game loads them in the mods' order
    j += "],\"reordered\":[";
    first = true;
    for (const auto &mv : g.order_moves) {
        int a = -1, b = -1;
        for (size_t i = 0; i < g.mods.size(); i++) {
            if (g.mods[i].get() == mv.who) a = (int)i;
            if (g.mods[i].get() == mv.other) b = (int)i;
        }
        if (a < 0 || b < 0) continue;
        j += std::string(first ? "" : ",") + "{\"mod\":" + std::to_string(a) + ",\"other\":" + std::to_string(b) +
             ",\"below\":" + (mv.below ? "true" : "false") + "}";
        first = false;
    }
    j += "],\"settings\":[";
    first = true;
    for (const auto &sc : g.setting_changes) {
        int a = -1;
        for (size_t i = 0; i < g.mods.size(); i++) if (g.mods[i].get() == sc.mod) a = (int)i;
        if (a < 0) continue;
        j += std::string(first ? "" : ",") + "{\"mod\":" + std::to_string(a) + ",\"option\":\"" + jesc(sc.option) +
             "\",\"value\":\"" + jesc(sc.value) + "\"}";
        first = false;
    }
    j += "]}";
    char *out = (char *)std::malloc(j.size() + 1);
    if (out) std::memcpy(out, j.c_str(), j.size() + 1);
    return out;
}

extern "C" unsigned ff7_mods_count(void) {
    std::lock_guard<std::mutex> lk(g.lock);
    return (unsigned)g.map.size();
}

static thread_local unsigned g_redirect_skip = 0;   // ff7_mods_redirect_nth

extern "C" const char *ff7_mods_redirect(const char *rel_in, char *buf, unsigned n) {
    if (!rel_in || !n) return nullptr;
    std::lock_guard<std::mutex> lk(g.lock);
    if (g.map.empty()) return nullptr;
    const std::string rel = norm_key(rel_in);
    // GitHub #96: FFNx's field shadow shaders stay ours. Mods ship them built from FFNx for PC,
    // where the fade that keeps a model's shadow off the floors below it (stacked fields such as
    // Fort Condor's shop) exists only for Direct3D 11: their Vulkan copy has none.
    if (rel.compare(0, 8, "shaders/") == 0 && rel.find("ffnx.field.shadow.") != std::string::npos) return nullptr;
    // The folders 7th Heaven watches, most specific first (GameLauncher MonitorPaths: the
    // data folder and FFNx's texture folder, then Settings.ExtraFolders -- FFNx's direct/
    // (LGP entries: a mod's char/x.hrc is read as direct/char/x.hrc), music/, sfx/, ... --
    // then the game root).
    static const char *const kExtra[] = { "ambient/", "direct/", "lighting/", "mesh/", "music/", "override/",
                                          "save/", "sfx/", "shaders/", "time/", "voice/", "widescreen/" };
    std::vector<std::string> prefixes = { "data/lang-" + g.language + "/", "data/", "mods/textures/" };
    for (const char *e : kExtra) prefixes.push_back(e);
    prefixes.push_back("");
    for (const std::string &p : prefixes) {
        if (rel.compare(0, p.size(), p) != 0) continue;
        auto it = g.map.find(rel.substr(p.size()));
        if (it == g.map.end()) continue;
        // VFile.MapFile: the first override whose folder is active for this file wins.
        // (ff7_mods_redirect_nth: the nth active one, for a caller that needs the one below.)
        const std::string key = rel.substr(p.size());
        const Override *pick = nullptr;
        unsigned skip = g_redirect_skip;
        for (const Override &c : it->second) if (cond_active(c.cond, key)) { if (skip) { skip--; continue; } pick = &c; break; }
        if (!pick) continue;
        const Override &o = *pick;
        const Mod &m = *g.mods[o.mod];
        std::string host = m.iro ? materialize(m, o.mod, o.file) : o.file;
        if (host.empty()) return nullptr;
        std::snprintf(buf, n, "%s", host.c_str());
        return buf;
    }
    return nullptr;
}

// The nth mod's copy of a game file (0 = the one ff7_mods_redirect gives), for FFNx's field chunk
// loader: a model list that is too short for the scripts falls back to the next mod's (#122).
extern "C" const char *ff7_mods_redirect_nth(const char *rel, unsigned nth, char *buf, unsigned n) {
    g_redirect_skip = nth;
    const char *r = ff7_mods_redirect(rel, buf, n);
    g_redirect_skip = 0;
    return r;
}
