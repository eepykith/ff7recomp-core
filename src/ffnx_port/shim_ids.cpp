// shim_ids.cpp - the same guest VA in every run for each native function FFNx hands the game
// (src/ffnx_bridge/guest_abi.h: host_pool / host_pool_this).
//
// win32hle numbers its shims in the order they are registered. FFNx makes these as the game
// runs (a battle's callbacks on the first battle, ...), and the game keeps their VAs in its
// memory. A save state brings that memory back in another run, where the same numbers mean
// other functions or none: in FF8 a battle state loaded after a fresh start had no battle windows and
// every turn chose Attack, or the game stopped at a call to a VA that was not there.
//
// So each one also gets a VA worked out from what it is: its pool's signature and the
// function's own symbol name (both the same in every build), in win32hle's fixed range
// (patches/pcrecomp/0028). A function without a symbol of its own (a static one) is named by
// its place in this library, which holds within one build. Collisions take the next free
// place. A save state lists the VAs it uses with what they are, and a load puts any this run has
// not made yet (or made at another place) where the state has them.
#include <dlfcn.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
extern "C" {
#include "recomp_types.h"
#include "win32hle.h"
}
#include "ff7_savestate.h"

namespace guest {
uint32_t stable_shim_va(const char *kind, void *fn, recomp_func_t thunk, uint32_t want);
bool stable_shim_pool(const char *kind, uint32_t (*reg)(void *fn, uint32_t want));
}

namespace {

struct Known { std::string kind, fkey; };

// function-local statics: pools register themselves while the library's constructors run
std::map<uint32_t, Known> &known() { static std::map<uint32_t, Known> m; return m; }
std::map<std::string, uint32_t (*)(void *, uint32_t)> &pools() { static std::map<std::string, uint32_t (*)(void *, uint32_t)> m; return m; }

const char *build_tag() { return __DATE__ " " __TIME__; }

void self_anchor() {}
const Dl_info &self() {
    static Dl_info me = [] { Dl_info i{}; dladdr(reinterpret_cast<void *>(&self_anchor), &i); return i; }();
    return me;
}

// The library's own symbol table (.symtab: the link keeps it, but exports none of FFNx's names,
// --exclude-libs ALL): function names by offset and back, for names that hold across builds.
// A name more than one function has (a static function in two files) is left out.
struct Symbols {
    std::map<uint64_t, std::string> by_off;
    std::map<std::string, uint64_t> by_name;
    bool loaded = false;
};
Symbols &symbols() {
    static Symbols s;
    if (s.loaded) return s;
    s.loaded = true;
    const char *path = self().dli_fname;
    FILE *f = path ? fopen(path, "rb") : nullptr;
    if (!f) return s;
    auto rd = [&](uint64_t off, void *dst, size_t n) { return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, n, f) == n; };
    struct Shdr { uint32_t name, type; uint64_t flags, addr, offset, size; uint32_t link, info; uint64_t align, entsize; };
    struct Sym { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
    uint8_t eh[64];
    if (rd(0, eh, sizeof eh) && !std::memcmp(eh, "\x7f" "ELF", 4) && eh[4] == 2) {
        uint64_t shoff; uint16_t shentsize, shnum;
        std::memcpy(&shoff, eh + 0x28, 8); std::memcpy(&shentsize, eh + 0x3A, 2); std::memcpy(&shnum, eh + 0x3C, 2);
        std::vector<Shdr> sh(shnum);
        bool ok = shentsize == sizeof(Shdr);
        for (uint16_t i = 0; ok && i < shnum; i++) ok = rd(shoff + (uint64_t)i * shentsize, &sh[i], sizeof(Shdr));
        for (uint16_t i = 0; ok && i < shnum; i++) {
            if (sh[i].type != 2 /* SHT_SYMTAB */ || sh[i].link >= shnum) continue;
            const Shdr &st = sh[sh[i].link];
            std::vector<char> str(st.size + 1, 0);
            std::vector<Sym> syms(sh[i].size / sizeof(Sym));
            if (!rd(st.offset, str.data(), st.size) || !rd(sh[i].offset, syms.data(), syms.size() * sizeof(Sym))) break;
            std::map<std::string, int> seen;
            for (const Sym &y : syms)
                if ((y.info & 0xF) == 2 /* STT_FUNC */ && y.value && y.name < st.size) seen[str.data() + y.name]++;
            for (const Sym &y : syms) {
                if ((y.info & 0xF) != 2 || !y.value || y.name >= st.size) continue;
                const char *n = str.data() + y.name;
                if (!*n || seen[n] != 1 || !std::strncmp(n, "sub_", 4)) continue;   // the game's own (lifted) functions are not handed out
                s.by_off[y.value] = n;
                s.by_name[n] = y.value;
            }
            break;
        }
    }
    // Mach-O (iOS, macOS): LC_SYMTAB's nlist_64 entries in __TEXT,__text, local ones included
    // (the kit strips debug info, not the symbol table). Values are addresses in the file's
    // layout; the library loads with __TEXT's start at dli_fbase, so an offset from that.
    uint32_t mh[8];
    if (rd(0, mh, sizeof mh) && mh[0] == 0xFEEDFACFu) {
        const uint32_t ncmds = mh[4];
        uint64_t at = 32, text_vm = 0;
        uint32_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0, text_sect = 0, sect_no = 0;
        bool ok = true;
        for (uint32_t i = 0; ok && i < ncmds; i++) {
            uint32_t lc[2];
            if (!(ok = rd(at, lc, sizeof lc)) || lc[1] < 8) break;
            if (lc[0] == 0x19 /* LC_SEGMENT_64 */) {
                char seg[16]; uint64_t vm; uint32_t nsects;
                ok = rd(at + 8, seg, 16) && rd(at + 24, &vm, 8) && rd(at + 64, &nsects, 4);
                if (ok && !std::strncmp(seg, "__TEXT", 16)) text_vm = vm;
                for (uint32_t k = 0; ok && k < nsects; k++) {
                    char sect[16], sseg[16];
                    ok = rd(at + 72 + 80ull * k, sect, 16) && rd(at + 72 + 80ull * k + 16, sseg, 16);
                    sect_no++;
                    if (ok && !std::strncmp(sect, "__text", 16) && !std::strncmp(sseg, "__TEXT", 16)) text_sect = sect_no;
                }
            } else if (lc[0] == 0x2 /* LC_SYMTAB */) {
                uint32_t st[4];
                if ((ok = rd(at + 8, st, sizeof st))) { symoff = st[0]; nsyms = st[1]; stroff = st[2]; strsize = st[3]; }
            }
            at += lc[1];
        }
        if (ok && nsyms && strsize && text_sect) {
            struct Nlist { uint32_t strx; uint8_t type, sect; uint16_t desc; uint64_t value; };
            std::vector<char> str(strsize + 1, 0);
            std::vector<Nlist> syms(nsyms);
            if (rd(stroff, str.data(), strsize) && rd(symoff, syms.data(), syms.size() * sizeof(Nlist))) {
                auto usable = [&](const Nlist &y) {
                    return !(y.type & 0xE0) /* no debug entries */ && (y.type & 0x0E) == 0x0E /* N_SECT */
                        && y.sect == text_sect && y.strx && y.strx < strsize && y.value >= text_vm;
                };
                // C names carry a leading underscore in Mach-O: dropped, as ELF has them
                auto name_of = [&](const Nlist &y) { const char *n = str.data() + y.strx; return *n == '_' ? n + 1 : n; };
                std::map<std::string, int> seen;
                for (const Nlist &y : syms) if (usable(y)) seen[name_of(y)]++;
                for (const Nlist &y : syms) {
                    if (!usable(y)) continue;
                    const char *n = name_of(y);
                    if (!*n || seen[n] != 1 || !std::strncmp(n, "sub_", 4) || !std::strncmp(n, "ltmp", 4)) continue;
                    s.by_off[y.value - text_vm] = n;
                    s.by_name[n] = y.value - text_vm;
                }
            }
        }
    }
    fclose(f);
    std::fprintf(stderr, "[shims] %zu function names from %s\n", s.by_off.size(), path);
    return s;
}

std::string fkey_of(void *fn) {
    Dl_info i{};
    char b[96];
    if (dladdr(fn, &i) && i.dli_fbase == self().dli_fbase) {
        const uint64_t off = (uintptr_t)fn - (uintptr_t)i.dli_fbase;
        auto n = symbols().by_off.find(off);
        if (n != symbols().by_off.end()) return "sym:" + n->second;
        std::snprintf(b, sizeof b, "off:%llx@%s", (unsigned long long)off, build_tag());
        return b;
    }
    std::snprintf(b, sizeof b, "abs:%p", fn);   // not in this library: this run only
    return b;
}

void *fn_of(const std::string &fkey) {
    if (fkey.compare(0, 4, "sym:") == 0) {
        auto n = symbols().by_name.find(fkey.substr(4));
        return n == symbols().by_name.end() ? nullptr : reinterpret_cast<void *>((uintptr_t)self().dli_fbase + n->second);
    }
    if (fkey.compare(0, 4, "off:") == 0) {
        const size_t at = fkey.find('@');
        if (at == std::string::npos || fkey.compare(at + 1, std::string::npos, build_tag()) != 0) return nullptr;
        return reinterpret_cast<void *>((uintptr_t)self().dli_fbase + std::strtoull(fkey.c_str() + 4, nullptr, 16));
    }
    return nullptr;
}

uint32_t home_of(const std::string &key) {
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (unsigned char c : key) { h ^= c; h *= 1099511628211ull; }
    const uint32_t slots = (WIN32HLE_FIXED_HI - WIN32HLE_FIXED_LO) / 4;
    return WIN32HLE_FIXED_LO + 4 * (uint32_t)(h % slots);
}

}  // namespace

namespace guest {

bool stable_shim_pool(const char *kind, uint32_t (*reg)(void *fn, uint32_t want)) {
    pools()[kind] = reg;
    return true;
}

// fn's stable VA (0 when the fixed range is full); with `want`, fn is also put at that VA
uint32_t stable_shim_va(const char *kind, void *fn, recomp_func_t thunk, uint32_t want) {
    const std::string fkey = fkey_of(fn);
    const char *name = strdup(fkey.c_str());
    if (want) {
        if (win32hle_register_at(want, name, thunk) == 0) known()[want] = { kind, fkey };
        else std::fprintf(stderr, "[shims] 0x%08X is taken: %s stays elsewhere\n", want, name);
    }
    const std::string key = std::string(kind) + "|" + fkey;
    uint32_t va = home_of(key);
    for (int tries = 0; tries < 64; tries++, va = va + 4 >= WIN32HLE_FIXED_HI ? WIN32HLE_FIXED_LO : va + 4) {
        const int r = win32hle_register_at(va, name, thunk);
        if (r == 0) { known()[va] = { kind, fkey }; return va; }
        if (r == -2) break;
    }
    std::fprintf(stderr, "[shims] no stable VA for %s\n", name);
    return 0;
}

}  // namespace guest

namespace {

void put_str(std::vector<uint8_t> &v, const std::string &s) {
    const uint32_t n = (uint32_t)s.size();
    v.insert(v.end(), (const uint8_t *)&n, (const uint8_t *)&n + 4);
    v.insert(v.end(), s.begin(), s.end());
}

int ss_save(void *, ff7_ss_writer put, void *buf) {
    std::vector<uint8_t> v;
    const uint32_t n = (uint32_t)known().size();
    v.insert(v.end(), (const uint8_t *)&n, (const uint8_t *)&n + 4);
    for (auto &kv : known()) {
        v.insert(v.end(), (const uint8_t *)&kv.first, (const uint8_t *)&kv.first + 4);
        put_str(v, kv.second.kind);
        put_str(v, kv.second.fkey);
    }
    return put(buf, v.data(), v.size());
}

// at a load: every stable VA the state's memory may hold calls what it called when it was saved
void ss_restore(void *, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data, *end = p + n;
    auto get32 = [&](uint32_t &x) { if (end - p < 4) return false; std::memcpy(&x, p, 4); p += 4; return true; };
    auto get_str = [&](std::string &s) {
        uint32_t len;
        if (!get32(len) || (size_t)(end - p) < len) return false;
        s.assign((const char *)p, len);
        p += len;
        return true;
    };
    uint32_t count;
    if (!get32(count)) return;
    int placed = 0, missing = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t va;
        Known k;
        if (!get32(va) || !get_str(k.kind) || !get_str(k.fkey)) break;
        auto have = known().find(va);
        if (have != known().end() && have->second.kind == k.kind && have->second.fkey == k.fkey) continue;
        auto pool = pools().find(k.kind);
        void *fn = fn_of(k.fkey);
        if (pool == pools().end() || !fn) {
            std::fprintf(stderr, "[shims] the state calls %s at 0x%08X, which this build does not have\n", k.fkey.c_str(), va);
            missing++;
            continue;
        }
        pool->second(fn, va);
        std::fprintf(stderr, "[shims] placed %s at 0x%08X\n", k.fkey.c_str(), va);
        placed++;
    }
    std::fprintf(stderr, "[shims] state: %u functions, %d placed now, %d missing\n", count, placed, missing);
}

// before a load: every function the state's memory may call is one this build has. A state
// from another build that names a function by its place in that build (no symbol of its own),
// or one since renamed or removed, is refused: loaded, the game stopped at the first call to
// it. Functions from outside this library ("abs:") are left as they were (logged at the load).
int ss_can_load(void *, const void *data, size_t n, const char **why) {
    const uint8_t *p = (const uint8_t *)data, *end = p + n;
    auto get32 = [&](uint32_t &x) { if (end - p < 4) return false; std::memcpy(&x, p, 4); p += 4; return true; };
    auto get_str = [&](std::string &s) {
        uint32_t len;
        if (!get32(len) || (size_t)(end - p) < len) return false;
        s.assign((const char *)p, len);
        p += len;
        return true;
    };
    uint32_t count;
    if (!get32(count)) return 1;
    int missing = 0;
    std::string first;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t va;
        Known k;
        if (!get32(va) || !get_str(k.kind) || !get_str(k.fkey)) break;
        auto have = known().find(va);
        if (have != known().end() && have->second.kind == k.kind && have->second.fkey == k.fkey) continue;
        if (k.fkey.compare(0, 4, "abs:") == 0) continue;
        if (pools().count(k.kind) && fn_of(k.fkey)) continue;
        if (!missing++) first = k.fkey;
    }
    if (!missing) return 1;
    std::fprintf(stderr, "[shims] refusing the state: %d function(s) not in this build (first %s)\n", missing, first.c_str());
    *why = "it was made by another version of FF7Recomp; save the state again in this version";
    return 0;
}

const ff7_savestate_hook g_hook = { "ffnx-shims", nullptr, ss_save, nullptr, ss_restore, nullptr, ss_can_load };
struct Register { Register() { ff7_savestate_register(&g_hook); } } g_register;

}  // namespace
