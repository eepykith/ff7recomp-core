// areamap.cpp - the live area map on the bottom screen (CompanionView's Map tab in a field).
//
// Nothing about any field is stored in the APK: when a field loads, its own data (the field file
// the game has just read into memory, mods included) is turned into a map here, once per field,
// and published with a revision number. Two feeds go to the bottom screen (same keys as the
// FF8/FF9 ports and PSXRecomp's roommap):
//   1. the geometry, through its own JNI call (ff7_areamap_geometry), fetched only when the
//      revision changes:
//        {"rev":N,"id":"md1stin","name":"Platform","s":[[kind,corner,v...,"label"],...]}
//      kinds (shared with FF8/FF9; PSXRecomp's 0-5 plus 6-9): 0 floor (a polygon: x,z pairs),
//      5 item (x,z,0,0, label = what; second value 0 item, 1 materia, 2 gil), 7 save point
//      (x,z,0,0), 8 exit (a line x1,z1,x2,z2, label = where it leads), 9 wall (x1,z1,x2,z2).
//      10 a hidden find (x,z,0,0: no model, only a line the player presses OK at), 11 something
//      else to look at the same way (a message, nothing to take), 13 a scene of the story that
//      waits there (x,z,0,0: walked over; "off" while it would not play).
//      12 a ladder's end (x,z,0,0; second value 1 it goes up from here, 2 down).
//      (1-3 solids, 4 exit box and 6 chest are other games'.)
//      Then "lv":[...] each shape's level (-1 none) and "levels":[[zlow,zhigh],...]: the walkmesh's
//      pieces, up is +. A level is floor joined by its edges; levels meet by ladders and jumps.
//   2. the live part, in the ~100 ms companion snapshot (ff7_areamap_live):
//        "map":{"rev":N,"id":"md1stin","p":[x,z,deg],"lv":L,"off":[i,...],"open":[i,...],
//               "at":[[i,x,z,lv],...],"a":[[x,z],...]}
//      lv: the level the player stands on.
//      p the player (deg 0 = up on the map, clockwise), a the other characters on view (models
//      shown: +0x62 of their field model). off: shapes (by their place in s) not there now: taken,
//      their line is switched off, or their model is hidden (the scripts that hide one also stop it
//      being talked to). open: taken, with the model still there (an opened chest). at: items whose
//      model is not where the script first puts it, where it is now and its level (md1stin's guards
//      fall elsewhere than they stood).
//      Taken is a savemap bit of its own in FF7: the one set beside the script's STITM / SMTRA /
//      GOLDu (BITON, or OR with one bit), not a hidden model (md1stin's guards stay visible). Several
//      things can share their bits: md1stin has two potions and either body gives both, so both stay
//      until the second is taken.
//      Someone who talks and also gives something (Domino, Priscilla) is a person, one of a, not an
//      item: a character's model that asks something or has more messages than gives.
// Map units are the walkmesh's, turned so that up on the map is "into the screen" for the
// field's camera, the way the player sees the field (x right, z up).
//
// The field file (as flevel.lgp stores it, LZS-decoded): u16 0, u32 9, nine u32 section offsets
// (from the file's start), each section a u32 length and its data:
//   0 scripts and text: u16 ?, u8 entities, u8 models, u16 text offset, u16 AKAO count, u16 scale,
//     12 bytes, 8 creator, 8 name, entity names (8 each), AKAO offsets (u32 each), then each
//     entity's 32 script offsets (u16). Offsets count from the section's data.
//   1 camera: the view matrix's rows (3 x s16, 4096 = 1): right, down, forward.
//   2 models: u16 ?, u16 models, u16 scale, then each model's name (u16 length; objects are named
//     "<field>fieldbg_...", characters "<field>std_...", "sub_..." and so on), u16 ?, 8 file name,
//     4 scale, u16 animations, 30 light, each animation's name (u16 length) and u16 ?.
//   4 walkmesh: u32 triangles, 24 bytes each (3 x s16 x,y,z,pad; z is height), then 6 bytes
//     each: the triangle across each edge (0xFFFF: none, a wall).
//   7 triggers: field_trigger_header (ff7.h), 12 gateways at +0x38 (24 bytes each).
// Script opcodes are walked with their lengths (Makou Reactor's table) to find, per entity:
// MPNAM (0x43, the place name; the last one), STITM / SMTRA / GOLDu (0x58 / 0x5B / 0x39, an item, materia or
// gil handed over), XYZI (0xA5, where its model stands), LINE (0xD0), MAPJUMP (0x60), PC (0xA0,
// a party member: their own items are story events, not pickups). Save points are the entities
// the field names "save...": the game has no other mark for them.
// Destinations are named from their own field files in data/field/flevel.lgp (maplist gives the
// file of a field id), read on the device when first needed.
// FF7_IOS_BASED_MEMORY: guest addresses go through G2H
extern "C" {
#include "recomp_types.h"
}
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include <chrono>
#include "common.h"
#include "globals.h"
#include "log.h"
#include "ff7.h"
#include "ff7_text_utf8.h"
extern "C" {
typedef void (*lzs_put_fn)(void *ctx, const uint8_t *data, size_t n);
size_t lzs_decode(const uint8_t *in, size_t n, lzs_put_fn put, void *ctx);   // src/mods/lzs.c
}

std::string ff7_companion_item_name(unsigned id);       // companion.cpp
std::string ff7_companion_materia_name(unsigned id);

namespace {

// 1.02 US, from the VISI handler (0x618A01): the field models' table (0x88 bytes each:
// field_event_data), whose byte +0x62 is the model's visibility.
constexpr uint32_t k_models_ptr = 0xCC0B60;
// 1.02 US, from the LINE and LINON handlers (0x6111D8, 0x6115AD): the field's lines (0x18 bytes each,
// the switch at +0x0C), how many there are (s16), and each entity's line (a byte per entity).
constexpr uint32_t k_lines = 0xCC1F70, k_line_count = 0xCC088C, k_entity_line = 0xCBF600;
// The field scripts' permanent variables in the savemap: banks 1/2, 3/4, B/C, D/E and F/7, 256 bytes each.
constexpr uint32_t k_vars = 0xBA4;

const uint8_t k_len[256] = {
    1,3,3,3,3,3,3,2,2,15,6,6,1,1,2,2,    2,3,2,3,6,7,8,9,8,9,10,3,6,1,1,1,
    11,2,5,3,3,9,2,2,2,1,2,2,5,7,2,10,   4,4,4,2,2,4,5,8,6,6,6,4,1,1,1,1,
    3,5,6,2,1,5,1,5,7,4,2,2,1,5,1,5,     10,6,4,2,2,3,7,7,5,5,5,7,8,10,8,1,
    10,2,5,6,6,1,9,1,9,2,7,9,1,4,3,6,    4,2,3,4,4,8,4,5,4,5,3,3,3,3,2,3,
    4,5,4,4,4,4,5,4,5,4,5,4,5,4,5,4,     5,4,5,4,5,3,3,3,3,3,4,5,6,7,7,11,
    2,2,3,3,2,11,9,9,6,6,2,4,1,6,3,3,    5,5,4,3,6,6,2,4,5,4,3,5,5,4,1,2,
    11,8,15,12,1,3,3,2,2,2,4,3,3,3,2,2,  13,2,2,16,10,10,4,4,3,1,15,2,4,1,1,11,
    4,4,3,3,3,5,5,5,7,10,10,5,5,8,8,11,  2,5,14,2,2,2,2,4,2,1,3,2,2,8,3,1,
};

int op_len(const uint8_t *p, const uint8_t *end) {
    if (p[0] == 0x0F) {                       // SPECIAL: a sub-opcode
        if (p + 1 >= end) return 1;
        switch (p[1]) {
        case 0xF8: case 0xFD: return 4;
        case 0xF5: case 0xF6: case 0xF7: case 0xFB: case 0xFC: return 3;
        default: return 2;
        }
    }
    if (p[0] == 0x28) return p + 1 < end && p[1] >= 3 ? p[1] : 3;   // KAWAI: its own length
    return k_len[p[0]];
}

int16_t s16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

std::string json_esc(const std::string &s) {
    std::string o;
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; if ((unsigned char)c >= 0x20) o += c; }
    return o;
}

// The field file's sections, bounds-checked. data(i) is the section's data (after its length).
struct Field {
    const uint8_t *d = nullptr;
    size_t n = 0;
    bool ok(int i) const { size_t o = off(i); return o && o + 8 <= n && o + 4 + u32(d + o) <= n + 4; }
    size_t off(int i) const { return n >= 0x2A ? u32(d + 6 + 4 * i) : 0; }
    const uint8_t *data(int i) const { return d + off(i) + 4; }
    size_t len(int i) const { return u32(d + off(i)); }
};

// Section 2: which models are characters. Objects (chests, potions, materia, doors) are the ones
// the field's makers named "fieldbg_"; a model whose name cannot be read counts as an object.
std::vector<bool> characters(const Field &f) {
    std::vector<bool> r;
    if (!f.ok(2) || f.len(2) < 6) return r;
    const uint8_t *d = f.data(2);
    const size_t n = f.len(2);
    const unsigned count = u16(d + 2);
    size_t p = 6;
    for (unsigned i = 0; i < count && p + 2 <= n; i++) {
        const size_t l = u16(d + p);
        if (p + 2 + l + 46 > n) break;
        const std::string name((const char *)d + p + 2, l);
        p += 2 + l + 2 + 8 + 4;
        unsigned anims = u16(d + p);
        p += 2 + 30;
        for (; anims && p + 2 <= n; anims--) p += 2 + u16(d + p) + 2;
        if (anims) break;
        r.push_back(!name.empty() && name.find("fieldbg_") == std::string::npos);
    }
    return r;
}

// Section 0's entities and text.
struct Scripts {
    const uint8_t *s = nullptr; size_t n = 0;
    int ents = 0; uint16_t text = 0; size_t table = 0;
    bool parse(const Field &f) {
        if (!f.ok(0)) return false;
        s = f.data(0); n = f.len(0);
        if (n < 32) return false;
        ents = s[2];
        text = u16(s + 4);
        table = 32 + 8u * ents + 4u * u16(s + 6);
        return table + 64u * ents <= n && text <= n;
    }
    std::string name(int e) const { const char *p = (const char *)s + 32 + 8 * e; return std::string(p, strnlen(p, 8)); }
    uint16_t script(int e, int k) const { return u16(s + table + 64 * e + 2 * k); }
    // the entity's scripts: from its first to the next entity's first (or the text)
    void range(int e, size_t &a, size_t &b) const {
        a = script(e, 0); b = e + 1 < ents ? script(e + 1, 0) : text;
        if (b > n || a > b) b = a;
    }
    // script k of an entity: to its next script's start
    void script_range(int e, int k, size_t &a, size_t &b) const {
        size_t end; range(e, a, end);
        a = script(e, k); b = end;
        if (a >= end) { a = b = 0; return; }
        for (int i = 0; i < 32; i++) if (script(e, i) > a && script(e, i) < b) b = script(e, i);
    }
    std::string dialog(unsigned i) const {
        if (text + 2 > n || i >= u16(s + text)) return "";
        size_t o = text + u16(s + text + 2 + 2 * i);
        if (o >= n) return "";
        return ff7text::to_utf8((const char *)s + o, std::min<size_t>(64, n - o), false);
    }
    // The place name: the last MPNAM in the scripts. A field shared by two story moments names
    // both, the later moment's first (nmkin_3: "No.5 Reactor", then "No.1 Reactor" for Reactor 1,
    // where the player first comes); the names the game has shown win over this (Lgp::seen).
    std::string place() const {
        std::string last;
        for (int e = 0; e < ents; e++) {
            size_t a, b; range(e, a, b);
            for (size_t p = a; p < b;) {
                if (s[p] == 0x43 && p + 1 < b) {
                    std::string t = dialog(s[p + 1]);
                    while (!t.empty() && t.back() == ' ') t.pop_back();
                    if (!t.empty()) last = t;
                }
                p += op_len(s + p, s + b);
            }
        }
        return last;
    }
};

// ---- flevel.lgp: field id -> file name and place name -----------------------------------------
struct Lgp {
    bool tried = false;
    FILE *f = nullptr;
    std::map<std::string, uint32_t> toc;      // lower-case name -> entry offset
    std::vector<std::string> maps;            // maplist: field id -> file name
    std::map<int, std::string> places;

    void open() {
        tried = true;
        static const char *const names[] = { "/data/field/flevel.lgp", "/DATA/FIELD/FLEVEL.LGP", "/data/FIELD/flevel.lgp" };
        for (const char *nm : names) if ((f = fopen((std::string(basedir) + nm).c_str(), "rb"))) break;
        if (!f) { ffnx_info("areamap: no flevel.lgp under %s\n", basedir); return; }
        uint8_t h[16];
        if (fread(h, 1, 16, f) != 16) return;
        const uint32_t cnt = u32(h + 12);
        std::vector<uint8_t> t((size_t)cnt * 27);
        if (cnt > 4096 || fread(t.data(), 1, t.size(), f) != t.size()) return;
        for (uint32_t i = 0; i < cnt; i++) {
            std::string nm((const char *)&t[27 * i], strnlen((const char *)&t[27 * i], 20));
            for (char &c : nm) c = (char)tolower((unsigned char)c);
            toc[nm] = u32(&t[27 * i + 20]);
        }
        std::vector<uint8_t> ml;
        if (entry("maplist", ml) && ml.size() >= 2) {
            const unsigned k = u16(ml.data());
            for (unsigned i = 0; i < k && 2 + 32 * (i + 1) <= ml.size(); i++)
                maps.emplace_back((const char *)&ml[2 + 32 * i], strnlen((const char *)&ml[2 + 32 * i], 32));
        }
        ffnx_info("areamap: flevel.lgp %u files, %zu fields\n", cnt, maps.size());
    }
    bool entry(const std::string &nm, std::vector<uint8_t> &out) {
        auto it = toc.find(nm);
        if (it == toc.end()) return false;
        uint8_t h[24];
        if (fseek(f, (long)it->second, SEEK_SET) || fread(h, 1, 24, f) != 24) return false;
        const uint32_t len = u32(h + 20);
        if (len > (32u << 20)) return false;
        out.resize(len);
        return fread(out.data(), 1, len, f) == len;
    }
    std::string file(int id) { if (!tried) open(); return id >= 0 && id < (int)maps.size() ? maps[id] : ""; }
    // the names the game itself showed (savemap +0xF0C, set by MPNAM) in fields already visited,
    // kept in <game>/areamap-names.txt: a field's first MPNAM can be another story moment's
    // (nmkin_2: "Mako Reactor 5" in Reactor 1)
    std::map<int, std::string> seen;
    bool seen_read = false;
    std::string seen_path() const { return std::string(basedir) + "/areamap-names.txt"; }
    void read_seen() {
        seen_read = true;
        if (FILE *t = fopen(seen_path().c_str(), "r")) {
            char line[160];
            while (fgets(line, sizeof line, t)) {
                int id; char nm[128];
                if (sscanf(line, "%d %127[^\r\n]", &id, nm) == 2) seen[id] = nm;
            }
            fclose(t);
        }
    }
    void learn(int id, const std::string &nm) {
        if (!seen_read) read_seen();
        auto it = seen.find(id);
        if (nm.empty() || (it != seen.end() && it->second == nm)) return;
        seen[id] = nm;
        if (FILE *t = fopen(seen_path().c_str(), "w")) {
            for (auto &e : seen) fprintf(t, "%d %s\n", e.first, e.second.c_str());
            fclose(t);
        }
    }
    std::string place(int id) {
        if (!seen_read) read_seen();
        if (auto s = seen.find(id); s != seen.end()) return s->second;
        auto it = places.find(id);
        if (it != places.end()) return it->second;
        std::string nm = file(id), res;
        // field.tbl's own entries for the world map (wm0..wm63) have no field file to name them
        if (id > 0 && id <= 64 && nm.size() > 2 && nm.compare(0, 2, "wm") == 0 && nm[2] >= '0' && nm[2] <= '9') return places[id] = "World map";
        std::vector<uint8_t> raw;
        std::string lower = nm;
        for (char &c : lower) c = (char)tolower((unsigned char)c);
        if (!lower.empty() && entry(lower, raw) && raw.size() > 4) {
            std::vector<uint8_t> u;
            u.reserve(raw.size() * 3);
            lzs_decode(raw.data() + 4, raw.size() - 4, [](void *c, const uint8_t *p, size_t k) {
                auto *v = (std::vector<uint8_t> *)c; v->insert(v->end(), p, p + k); }, &u);
            Field fl{u.data(), u.size()};
            Scripts sc;
            if (sc.parse(fl)) res = sc.place();
        }
        if (res.empty()) res = nm;
        places[id] = res;
        return res;
    }
};
Lgp g_lgp;

// ---- the map ----------------------------------------------------------------------------------
struct Shape {
    int kind; std::vector<int> v; std::string label; int model = -1; int sub = 0;   // sub: item 0, materia 1, gil 2
    int lv = -1;                              // the level it is on (a piece of the walkmesh), -1 none
    std::vector<int> taken;                   // the savemap bits (byte * 8 + bit from k_vars) set when it is taken
    std::vector<int> lines;                   // the entities whose line it is (kinds 10, 11 and 13)
    std::vector<uint8_t> script;              // kind 13: the scene's script, to ask whether it would play now
    std::vector<int> temps;                   // kind 13: temporary variables known there (address, value, ...)
    bool advances = false;                    // kind 13: it moves the Game Moment on
};

// The place in the savemap's variables of a script's bank and address, or -1 (5 and 6: the
// temporary ones, gone when the field is left).
int var_at(int bank, int addr) {
    int page;
    switch (bank) {
    case 1: case 2: page = 0; break;
    case 3: case 4: page = 1; break;
    case 11: case 12: page = 2; break;
    case 13: case 14: page = 3; break;
    case 15: case 7: page = 4; break;
    default: return -1;
    }
    return page * 256 + addr;
}

// ---- scenes waiting for the player (kind 13) ---------------------------------------------------
// A line the player walks over whose script takes the controls away (UC) is a scene; one that first
// tests the Game Moment (bank 1/2, address 0) is the story's, and plays only at its moment: the
// reactor in nmkin_5 (0x6F <= moment < 0x78). Its tests are followed as the game would: true when
// they lead to something else than the script's end, and the Game Moment was one of them.
// Temporary variables (banks 5 and 6) are not known here, but for the floor tile (s.temps): a
// scene that asks for another one is not marked. at_moment -1: now.
// Every step goes forward, and there are 64 at most: a mod's script cannot hold the frame up.
bool scene_plays(const Shape &s, const uint8_t *vars, int at_moment) {
    const std::vector<uint8_t> &c = s.script;
    bool moment = false;
    size_t p = 0;
    for (int steps = 0; steps < 64 && p < c.size(); steps++) {
        const uint8_t op = c[p];
        if (op == 0x10 || op == 0x11) {                                      // JMPF, JMPFL
            if (p + (op == 0x10 ? 2 : 3) > c.size()) return false;
            p += 1 + (op == 0x10 ? c[p + 1] : c[p + 1] | c[p + 2] << 8);
            continue;
        }
        // not a test: the scene, or nothing (RET, or a jump back: a loop that waits)
        if (op < 0x14 || op > 0x19) return op != 0x00 && op != 0x12 && op != 0x13 && moment;
        const bool word = op >= 0x16, far_jump = op & 1;
        const size_t at = p + (word ? 7 : 5), next = at + (far_jump ? 2 : 1);   // at: the jump, counted from itself
        if (next > c.size()) return false;
        int v[2];
        for (int k = 0; k < 2; k++) {
            const int bank = k ? c[p + 1] & 15 : c[p + 1] >> 4;
            const int raw = word ? c[p + 2 + 2 * k] | c[p + 3 + 2 * k] << 8 : c[p + 2 + k];
            if (!bank) { v[k] = raw; continue; }
            if (bank == 5 || bank == 6) {
                size_t i = 0;
                while (i + 1 < s.temps.size() && s.temps[i] != (raw & 0xFF)) i += 2;
                if (i + 1 >= s.temps.size()) return false;
                v[k] = s.temps[i + 1];
                continue;
            }
            const int a = var_at(bank, raw & 0xFF);
            if (a < 0) return false;
            const bool wide = bank == 2 || bank == 4 || bank == 12 || bank == 14 || bank == 7;
            v[k] = vars[a] | (wide ? vars[a + 1] << 8 : 0);
            if (a == 0) {
                moment = true;
                if (at_moment >= 0) v[k] = wide ? at_moment : at_moment & 0xFF;
            }
        }
        if (op == 0x16 || op == 0x17) { v[0] = (int16_t)v[0]; v[1] = (int16_t)v[1]; }
        bool yes;
        switch (c[at - 1]) {
        case 0: yes = v[0] == v[1]; break;
        case 1: yes = v[0] != v[1]; break;
        case 2: yes = v[0] > v[1]; break;
        case 3: yes = v[0] < v[1]; break;
        case 4: yes = v[0] >= v[1]; break;
        case 5: yes = v[0] <= v[1]; break;
        case 6: yes = (v[0] & v[1]) != 0; break;
        case 7: yes = (v[0] ^ v[1]) != 0; break;
        case 8: yes = (v[0] | v[1]) != 0; break;
        case 9: yes = v[0] >> (v[1] & 31) & 1; break;
        case 10: yes = !(v[0] >> (v[1] & 31) & 1); break;
        default: return false;
        }
        p = yes ? next : at + (far_jump ? c[at] | c[at + 1] << 8 : c[at]);
    }
    return false;
}
// Not a scene that plays to the end of the game (a jump, a door), nor one that plays from its start
// and changes nothing (it turns the player back).
bool scene_waits(const Shape &s, const uint8_t *vars) {
    return scene_plays(s, vars, -1) && !scene_plays(s, vars, 1999) && (s.advances || !scene_plays(s, vars, 0));
}

// ---- what a script hands over, and the bit it sets for that ------------------------------------
bool gives(const uint8_t *p) {                // STITM, SMTRA, GOLDu with constant operands
    return (p[0] == 0x58 && !p[1]) || (p[0] == 0x5B && !p[1] && !p[2]) || (p[0] == 0x39 && !p[1]);
}
int var_bit(const uint8_t *p) {               // BITON / OR of one constant bit in a permanent bank, or -1
    int bit;
    if (p[0] == 0x82 && !(p[1] & 15) && p[3] < 8) bit = p[3];
    else if (p[0] == 0x91 && !(p[1] & 15) && p[3] && !(p[3] & (p[3] - 1))) bit = __builtin_ctz(p[3]);
    else return -1;
    const int at = var_at(p[1] >> 4, p[2]);
    return at < 0 ? -1 : at * 8 + bit;
}
struct Loot {                                 // the gives of one piece of script
    int n = 0, sub = 0;
    bool all = true;                          // every one has a bit
    std::string what;
    std::vector<int> bits;
};
void loot(const uint8_t *s, size_t a, size_t b, Loot &r) {
    std::vector<std::pair<size_t, int>> sets;
    std::vector<size_t> at;
    for (size_t p = a; p < b;) {
        const int L = op_len(s + p, s + b);
        if (p + L > b) break;
        if (gives(s + p)) at.push_back(p);
        else if (L >= 4) if (int v = var_bit(s + p); v >= 0) sets.push_back({p, v});
        p += L;
    }
    for (size_t p : at) {
        if (!r.n++) {
            if (s[p] == 0x58) r.what = ff7_companion_item_name(u16(s + p + 2));
            else if (s[p] == 0x5B) { r.what = ff7_companion_materia_name(s[p + 3]); r.sub = 1; }
            else { char g[32]; snprintf(g, sizeof g, "%u gil", u32(s + p + 2)); r.what = g; r.sub = 2; }
        }
        int best = -1; size_t d = ~(size_t)0;
        for (auto &e : sets) { size_t k = e.first > p ? e.first - p : p - e.first; if (k < d) { d = k; best = e.second; } }
        if (best < 0) r.all = false;
        else if (std::find(r.bits.begin(), r.bits.end(), best) == r.bits.end()) r.bits.push_back(best);
    }
}

struct AreaMap {
    int field_id = -1;
    uint32_t sig = 0;
    std::string id, name;
    float rx = 1, ry = 0;                     // screen right on the floor (unit)
    std::vector<Shape> s;
    // levels: the walkmesh's pieces (triangles joined by their edges), each with its height range.
    // Pieces meet only through a ladder, a jump or a script: Mako Reactor 1's upper ring (nmkin_4)
    // lies beside the save point's floor on a top-down map, one ladder up.
    std::vector<int> tri_lv;                  // each triangle's level
    std::vector<std::array<int, 4>> tri;      // each triangle's centre x, y and height (field units), level
    std::vector<std::pair<int, int>> levels;  // lowest and highest point (z, up is +)
    int level_at(int x, int y, int z) const { // the level under a point (field units)
        int best = -1; long long d = 1LL << 62;
        for (const auto &t : tri) {
            const long long k = (long long)(t[0] - x) * (t[0] - x) + (long long)(t[1] - y) * (t[1] - y) + 16LL * (t[2] - z) * (t[2] - z);
            if (k < d) { d = k; best = t[3]; }
        }
        return best;
    }
    int tx(float x, float y) const { return (int)lroundf(x * rx + y * ry); }
    int tz(float x, float y) const { return (int)lroundf(x * -ry + y * rx); }    // up = right turned 90 left
};

std::mutex g_lock;
AreaMap g_map;                                 // game thread only
std::string g_geo = "{}";                     // under g_lock
std::atomic<unsigned> g_rev{0};
bool g_have = false;
std::chrono::steady_clock::time_point g_built_at;
// facing calibration (FF7_AREAMAP_DIR=offset_degrees,sign in env.txt while testing)
float g_dir_offset = (float)M_PI, g_dir_sign = -1;

// Which field data is loaded: hashes only bytes the map is built from and the game never writes.
// Not the trigger header after its name (+9..+0x37): FFNx's analogue controls keep the walking direction
// there (control_direction, ff7_set_control_direction) and scripts move the background layers, so
// hashing them rebuilt the map, and its fade-in, ten times a second while walking (GitHub #139).
uint32_t signature(const Field &f) {
    uint32_t h = 2166136261u;
    auto mix = [&](const uint8_t *p, size_t k) { for (size_t i = 0; i < k; i++) { h ^= p[i]; h *= 16777619u; } };
    if (f.ok(4)) mix(f.data(4), std::min<size_t>(f.len(4), 256));
    if (f.ok(1)) mix(f.data(1), std::min<size_t>(f.len(1), 18));
    if (f.ok(7) && f.len(7) >= 0x38 + 24 * 12) { mix(f.data(7), 9); mix(f.data(7) + 0x38, 24 * 12); }   // the field's name, the gateways
    return h;
}

void build(const Field &f, int field_id, AreaMap &m) {
    m.s.clear();
    m.field_id = field_id;
    m.id = g_lgp.file(field_id);
    if (m.id.empty()) { char b[16]; snprintf(b, sizeof b, "field%d", field_id); m.id = b; }
    // the camera: up on the map is forward on the screen
    if (f.ok(1) && f.len(1) >= 18) {
        const uint8_t *c = f.data(1);
        float x = s16(c), y = s16(c + 2), l = std::sqrt(x * x + y * y);
        if (l > 200) { m.rx = x / l; m.ry = y / l; }
    }
    // the walkmesh: floor triangles, and walls (edges with nothing across)
    if (f.ok(4)) {
        const uint8_t *w = f.data(4);
        const uint32_t nt = u32(w);
        if (nt < 4096 && 4 + nt * 30u <= f.len(4)) {
            const uint8_t *acc = w + 4 + 24 * nt;
            m.tri_lv.assign(nt, -1);
            int nl = 0;
            for (uint32_t t0 = 0; t0 < nt; t0++) {
                if (m.tri_lv[t0] >= 0) continue;
                std::vector<uint32_t> st{t0};
                m.tri_lv[t0] = nl;
                int lo = 1 << 30, hi = -(1 << 30);
                while (!st.empty()) {
                    const uint32_t t = st.back(); st.pop_back();
                    for (int k = 0; k < 3; k++) {
                        const int z = s16(w + 4 + 24 * t + 8 * k + 4);
                        lo = std::min(lo, z); hi = std::max(hi, z);
                        const uint16_t a = u16(acc + 6 * t + 2 * k);
                        if (a < nt && m.tri_lv[a] < 0) { m.tri_lv[a] = nl; st.push_back(a); }
                    }
                }
                m.levels.push_back({lo, hi});
                nl++;
            }
            for (uint32_t t = 0; t < nt; t++) {
                const uint8_t *v = w + 4 + 24 * t;
                m.tri.push_back({(s16(v) + s16(v + 8) + s16(v + 16)) / 3, (s16(v + 2) + s16(v + 10) + s16(v + 18)) / 3,
                                 (s16(v + 4) + s16(v + 12) + s16(v + 20)) / 3, m.tri_lv[t]});
            }
            for (uint32_t t = 0; t < nt; t++) {
                const uint8_t *v = w + 4 + 24 * t;
                Shape tri{0, {}};
                tri.lv = m.tri_lv[t];
                int X[3], Z[3];
                for (int k = 0; k < 3; k++) {
                    X[k] = m.tx(s16(v + 8 * k), s16(v + 8 * k + 2));
                    Z[k] = m.tz(s16(v + 8 * k), s16(v + 8 * k + 2));
                    tri.v.push_back(X[k]); tri.v.push_back(Z[k]);
                }
                m.s.push_back(tri);
                for (int k = 0; k < 3; k++)
                    if (u16(acc + 6 * t + 2 * k) == 0xFFFF)
                        { Shape wl{9, {X[k], Z[k], X[(k + 1) % 3], Z[(k + 1) % 3]}}; wl.lv = m.tri_lv[t]; m.s.push_back(wl); }
            }
        }
    }
    auto door = [&](int x1, int y1, int x2, int y2, int z, int dest) {
        const int ax = m.tx(x1, y1), az = m.tz(x1, y1), bx = m.tx(x2, y2), bz = m.tz(x2, y2);
        for (const Shape &o : m.s)              // the same exit twice (a gateway and a script's)
            if (o.kind == 8 && o.model == dest && std::abs((o.v[0] + o.v[2]) / 2 - (ax + bx) / 2) < 200 &&
                std::abs((o.v[1] + o.v[3]) / 2 - (az + bz) / 2) < 200) return;
        Shape d{8, {ax, az, bx, bz}};
        d.label = g_lgp.place(dest);
        d.model = dest;
        d.lv = m.level_at((x1 + x2) / 2, (y1 + y2) / 2, z);
        m.s.push_back(d);
    };
    // gateways
    if (f.ok(7) && f.len(7) >= 0x38 + 24 * 12) {
        const uint8_t *g = f.data(7) + 0x38;
        for (int i = 0; i < 12; i++, g += 24) {
            const int dest = u16(g + 18);
            if (dest == 0x7FFF || dest == 0 || dest >= 1200) continue;
            door(s16(g), s16(g + 2), s16(g + 6), s16(g + 8), (s16(g + 4) + s16(g + 10)) / 2, dest);
        }
    }
    // the scripts: place name, exits on lines, items, save points
    Scripts sc;
    if (sc.parse(f)) {
        m.name = sc.place();
        if (!g_lgp.seen_read) g_lgp.read_seen();
        if (auto k = g_lgp.seen.find(field_id); k != g_lgp.seen.end()) m.name = k->second;
        const std::vector<bool> character = characters(f);
        std::vector<std::vector<int>> given;                 // the bits of what people hand over: not finds either
        std::vector<std::array<int, 2>> givers;              // and where they are: a line around one is them
        struct Look { int x, z, n; std::vector<int> lines; };
        std::vector<Look> looks;
        // a line with no model the player presses OK at: what it hands over (itself or through the
        // script it asks another entity for), or a message. Up to 3 things: more is a shop or a game.
        auto line_entity = [&](int e, int px, int py, bool leaves) {
            Loot got;
            bool says = false;
            size_t seen = 0;
            for (int k = 1; k < 32; k++) {
                size_t a, b; sc.script_range(e, k, a, b);
                if (a == seen || a >= b) continue;           // unused scripts share a start
                seen = a;
                const uint8_t *s = sc.s;
                bool key = false, msg = false, story = false;   // story: tests the Game Moment (bank 2, 0)
                std::vector<std::pair<int, int>> asks;
                for (size_t p = a; p < b;) {
                    const int L = op_len(s + p, s + b);
                    if (p + L > b) break;
                    if (s[p] >= 0x30 && s[p] <= 0x32) key = true;                  // IFKEY, IFKEYON, IFKEYOFF
                    else if ((s[p] == 0x16 || s[p] == 0x18) && s[p + 1] == 0x20 && !s[p + 2] && !s[p + 3]) story = true;
                    else if (s[p] == 0x40 || s[p] == 0x48) msg = true;
                    else if (s[p] >= 1 && s[p] <= 3 && s[p + 1] < sc.ents && s[p + 1] != e) asks.push_back({s[p + 1], s[p + 2] & 31});
                    p += L;
                }
                if (k != 1 && !key) continue;                // script 1 is [OK]; the others test the button
                loot(s, a, b, got);
                for (auto &q : asks) {
                    size_t qa, qb; sc.script_range(q.first, q.second, qa, qb);
                    loot(s, qa, qb, got);
                }
                // a line that only checks the story is a scene's trigger (elminn_2: "you're late!"); a
                // message another entity shows is someone across a counter, who has a dot already
                says |= msg && (key || !story);
            }
            const int X = m.tx(px, py), Z = m.tz(px, py);
            if (got.n && got.n <= 3 && got.all) {
                if (std::find(given.begin(), given.end(), got.bits) != given.end()) return;
                for (Shape &o : m.s) {
                    if ((o.kind != 5 && o.kind != 10) || o.taken != got.bits) continue;
                    if (o.kind == 10) {                      // several lines around one thing
                        const int k = (int)o.lines.size();
                        o.v[0] = (o.v[0] * k + X) / (k + 1); o.v[1] = (o.v[1] * k + Z) / (k + 1);
                        o.lines.push_back(e);
                    }
                    return;
                }
                Shape it{10, {X, Z, 0, 0}};
                it.label = got.what; it.sub = got.sub; it.taken = got.bits; it.lines = {e};
                m.s.push_back(it);
            } else if (!got.n && says && !leaves) {
                for (Look &l : looks)
                    if (std::abs(l.x / l.n - X) < 120 && std::abs(l.z / l.n - Z) < 120) { l.x += X; l.z += Z; l.n++; l.lines.push_back(e); return; }
                looks.push_back({X, Z, 1, {e}});
            }
        };
        std::vector<std::array<int, 5>> lines;               // after the models, so a find that has one is not shown twice
        std::vector<std::array<int, 3>> ladders;             // each climb's end: x, y, level
        for (int e = 0; e < sc.ents && e < 64; e++) {
            size_t a, b; sc.range(e, a, b);
            const uint8_t *s = sc.s;
            bool pc = false, have_xyz = false, have_line = false;
            int x = 0, y = 0, z = 0, xt = -1, lx1 = 0, ly1 = 0, lz = 0, lx2 = 0, ly2 = 0, jump = -1, model = -1;
            bool ladder = false, asks = false;
            int says = 0, hands = 0;
            for (size_t p = a; p < b;) {
                const int L = op_len(s + p, s + b);
                if (p + L > b) break;
                hands += gives(s + p);
                switch (s[p]) {
                case 0x40: says++; break;                    // MESSAGE
                case 0x48: asks = true; break;               // ASK
                case 0xC2:                                   // LADER: where the climb ends (x, y, z, triangle)
                    ladder = true;
                    if (u16(s + p + 9) < m.tri_lv.size()) ladders.push_back({s16(s + p + 3), s16(s + p + 5), m.tri_lv[u16(s + p + 9)]});
                    break;
                case 0xA0: pc = true; break;
                case 0xA1: if (model < 0) model = s[p + 1]; break;   // CHAR: the entity's model
                case 0xA5: if (!have_xyz && s[p + 1] == 0 && s[p + 2] == 0) { x = s16(s + p + 3); y = s16(s + p + 5); z = s16(s + p + 7); xt = u16(s + p + 9); have_xyz = true; } break;
                case 0xD0: if (!have_line) { lx1 = s16(s + p + 1); ly1 = s16(s + p + 3); lz = s16(s + p + 5); lx2 = s16(s + p + 7); ly2 = s16(s + p + 9); have_line = true; } break;
                case 0x60: if (jump < 0) jump = u16(s + p + 1); break;
                default: break;
                }
                p += L;
            }
            std::string nm = sc.name(e);
            for (char &c : nm) c = (char)tolower((unsigned char)c);
            const bool save = nm.rfind("save", 0) == 0 || nm.rfind("mk_save", 0) == 0;
            int px, py, lv;
            if (have_xyz) { px = x; py = y; lv = xt >= 0 && xt < (int)m.tri_lv.size() ? m.tri_lv[xt] : m.level_at(x, y, z); }
            else if (have_line) { px = (lx1 + lx2) / 2; py = (ly1 + ly2) / 2; lv = m.level_at(px, py, lz); }
            else continue;
            if (have_line && jump > 0 && jump < 1200 && !save) door(lx1, ly1, lx2, ly2, lz, jump);
            if (save) {
                // one marker per save point: the crystal's model, or the line that switches it on
                bool dup = false;
                for (const Shape &o : m.s)
                    if (o.kind == 7 && std::abs(o.v[0] - m.tx(px, py)) < 150 && std::abs(o.v[1] - m.tz(px, py)) < 150) dup = true;
                if (!dup) { Shape sv{7, {m.tx(px, py), m.tz(px, py), 0, 0}}; sv.label = "Save"; sv.model = model; sv.lv = lv; m.s.push_back(sv); }
            } else if (!pc && have_xyz) {
                Loot got;
                size_t seen = ~(size_t)0;
                for (int k = 0; k < 32; k++) {
                    size_t ka, kb; sc.script_range(e, k, ka, kb);
                    if (ka == seen || ka >= kb) continue;
                    seen = ka;
                    loot(s, ka, kb, got);
                }
                if (!got.n) {
                    // handed over by another entity [OK] asks (the Restore materia of nmkin_5: Cloud's
                    // script); more than 3 things is a shop
                    size_t ka, kb; sc.script_range(e, 1, ka, kb);
                    for (size_t p = ka; p < kb;) {
                        const int L = op_len(s + p, s + kb);
                        if (p + L > kb) break;
                        if (s[p] >= 1 && s[p] <= 3 && s[p + 1] < sc.ents && s[p + 1] != e) {
                            size_t qa, qb; sc.script_range(s[p + 1], s[p + 2] & 31, qa, qb);
                            loot(s, qa, qb, got);
                        }
                        if (got.n > 3) break;
                        p += L;
                    }
                    if (got.n > 3) continue;
                }
                if (!got.n) continue;
                // someone who talks, not a thing (or a body, which only says what was on it)
                if (model >= 0 && model < (int)character.size() && character[model] && (asks || says > hands)) {
                    if (got.all) given.push_back(got.bits);
                    givers.push_back({m.tx(px, py), m.tz(px, py)});
                    continue;
                }
                Shape it{5, {m.tx(px, py), m.tz(px, py), 0, 0}};
                it.label = got.what; it.model = model; it.sub = got.sub; it.lv = lv;
                if (got.all) it.taken = got.bits;
                m.s.push_back(it);
            } else if (!pc && model < 0 && have_line) lines.push_back({e, px, py, jump >= 0 || ladder, lv});
        }
        for (auto &l : lines) { const size_t was = m.s.size(); line_entity(l[0], l[1], l[2], l[3] != 0); for (size_t i = was; i < m.s.size(); i++) m.s[i].lv = l[4]; }
        // does the script from a to b move the Game Moment on, itself or through one it asks for
        // (3 deep; each script is read once, so scripts that ask for each other end)
        auto advances = [&](size_t a, size_t b) {
            std::vector<std::pair<size_t, size_t>> now{{a, b}}, next;
            std::set<size_t> read{a};
            for (int depth = 0; depth <= 3 && !now.empty(); depth++, now.swap(next)) {
                next.clear();
                for (const auto &r : now)
                    for (size_t p = r.first; p < r.second && sc.s[p];) {
                        const uint8_t *o = sc.s + p;
                        const int L = op_len(o, sc.s + r.second);
                        if (p + L > r.second) break;
                        // PLUS!, PLUS2!, SETBYTE, SETWORD, PLUS, PLUS2 (the bank in the high half), INC!, INC2! (the low)
                        const int bank = o[0] == 0x76 || o[0] == 0x77 || o[0] == 0x80 || o[0] == 0x81 || o[0] == 0x85 || o[0] == 0x86 ? o[1] >> 4
                                       : o[0] == 0x7A || o[0] == 0x7B ? o[1] & 15 : 0;
                        if ((bank == 1 || bank == 2) && o[2] == 0) return true;
                        if (o[0] >= 1 && o[0] <= 3 && o[1] < sc.ents) {
                            size_t qa, qb; sc.script_range(o[1], o[2] & 31, qa, qb);
                            if (qa < qb && read.insert(qa).second) next.push_back({qa, qb});
                        }
                        p += L;
                    }
            }
            return false;
        };
        // More than any field has (5): a mod's field cannot fill the memory with scripts.
        constexpr int k_max_scenes = 24, k_max_tiles = 64;
        int scenes = 0, tiles = 0;
        // a scene that starts on a floor tile (the reactor in nmkin_5): a loop asks for the tile
        // someone stands on (GETAI, into a temporary) and compares it with a tile, written there or
        // in a temporary set once (SETBYTE, SETWORD)
        for (int e = 0; e < sc.ents; e++) for (int k = 0; k < 2; k++) {
            size_t a, b; sc.script_range(e, k, a, b);
            if (k && a == sc.script(e, 0)) continue;         // no script 1: the same one again
            for (size_t p = a; p < b && scenes < k_max_scenes && tiles < k_max_tiles; p += op_len(sc.s + p, sc.s + b)) {
                if (sc.s[p] != 0xB9 || p + 4 > b) continue;
                const int bank = sc.s[p + 1] & 15, addr = sc.s[p + 3];
                const size_t q = p + 4;                      // the comparison comes right after
                if (q + 9 > b || (bank != 5 && bank != 6)) continue;
                const uint8_t *o = sc.s + q;
                if (o[0] < 0x14 || o[0] > 0x19) continue;
                const bool word = o[0] >= 0x16;
                if (o[1] >> 4 != bank || o[2] != addr || o[word ? 6 : 4] != 0) continue;
                tiles++;
                int tile = word ? o[4] | o[5] << 8 : o[3];
                Shape d{13, {0, 0, 0, 0}};
                if (const int rb = o[1] & 15) {
                    const int at = tile & 0xFF;
                    int sets = 0;
                    if (rb != 5 && rb != 6) continue;
                    for (int e2 = 0; e2 < sc.ents; e2++) {
                        size_t ea, eb; sc.range(e2, ea, eb);
                        for (size_t w = ea; w + 4 <= eb; w += op_len(sc.s + w, sc.s + eb)) {
                            const uint8_t *z = sc.s + w;
                            if ((z[0] != 0x80 && z[0] != 0x81) || z[1] >> 4 != rb || z[2] != at) continue;
                            sets += z[1] & 15 ? 2 : 1;
                            tile = z[0] == 0x81 && w + 5 <= eb ? z[3] | z[4] << 8 : z[3];
                        }
                    }
                    if (sets != 1) continue;
                    d.temps = {at, tile};
                }
                if (tile < 0 || tile >= (int)m.tri.size() || !advances(q, b)) continue;
                const auto &tr = m.tri[tile];
                d.v[0] = m.tx(tr[0], tr[1]); d.v[1] = m.tz(tr[0], tr[1]);
                d.lv = tr[3];
                d.temps.push_back(addr); d.temps.push_back(tile);
                d.script.assign(sc.s + q, sc.s + b);
                d.advances = true;
                m.s.push_back(d);
                scenes++;
            }
        }
        // the story's scenes (scene_waits): walked over, not pressed at, and not a way out
        for (auto &l : lines) {
            if (l[3]) continue;
            size_t seen = 0;
            for (int k = 2; k <= 6 && scenes < k_max_scenes; k++) {
                size_t a, b; sc.script_range(l[0], k, a, b);
                if (a == seen || a >= b) continue;
                seen = a;
                bool takes = false, button = false, tests = false;
                for (size_t p = a; p < b; p += op_len(sc.s + p, sc.s + b)) {
                    const uint8_t *o = sc.s + p;
                    if (o[0] == 0x33 && p + 1 < b && o[1] == 1) takes = true;
                    else if (o[0] >= 0x30 && o[0] <= 0x32) button = true;
                    else if (o[0] >= 0x14 && o[0] <= 0x19) tests = true;
                }
                if (button || !tests) continue;
                const bool on = advances(a, b);
                if (!takes && !on) continue;
                Shape d{13, {m.tx(l[1], l[2]), m.tz(l[1], l[2]), 0, 0}};
                d.lv = l[4]; d.lines = {l[0]};
                d.script.assign(sc.s + a, sc.s + b);
                d.advances = on;
                m.s.push_back(d);
                scenes++;
                break;
            }
        }
        // ladders: a mark at each end, pointing the way it goes from there (sub 1 up, 2 down)
        for (auto &a : ladders) {
            const int X = m.tx(a[0], a[1]), Z = m.tz(a[0], a[1]);
            bool dup = false;
            for (const Shape &o : m.s) if (o.kind == 12 && o.lv == a[2] && std::abs(o.v[0] - X) < 80 && std::abs(o.v[1] - Z) < 80) dup = true;
            if (dup) continue;
            int other = -1; long long d = 1LL << 62;
            for (auto &b2 : ladders) {
                if (b2[2] == a[2]) continue;
                const long long k = (long long)(b2[0] - a[0]) * (b2[0] - a[0]) + (long long)(b2[1] - a[1]) * (b2[1] - a[1]);
                if (k < d) { d = k; other = b2[2]; }
            }
            Shape l{12, {X, Z, 0, 0}};
            l.lv = a[2];
            if (other >= 0 && a[2] < (int)m.levels.size() && other < (int)m.levels.size())
                l.sub = m.levels[other].first + m.levels[other].second > m.levels[a[2]].first + m.levels[a[2]].second ? 1 : 2;
            m.s.push_back(l);
        }
        for (const Look &l : looks) {
            const int X = l.x / l.n, Z = l.z / l.n;
            bool near = false;                               // a line around something already marked
            for (const Shape &o : m.s)
                if ((o.kind == 5 || o.kind == 7 || o.kind == 10) && std::abs(o.v[0] - X) < 60 && std::abs(o.v[1] - Z) < 60) near = true;
            for (const auto &g : givers) if (std::abs(g[0] - X) < 60 && std::abs(g[1] - Z) < 60) near = true;
            if (near) continue;
            Shape d{11, {X, Z, 0, 0}};
            d.lines = l.lines;
            for (auto &q : lines) if (q[0] == l.lines[0]) d.lv = q[4];
            m.s.push_back(d);
        }
    }
}

std::string geometry_json(const AreaMap &m, unsigned rev) {
    std::string j;
    j.reserve(32768);
    char b[160];
    snprintf(b, sizeof b, "{\"rev\":%u,\"id\":\"%s\",\"name\":\"", rev, json_esc(m.id).c_str());
    j += b; j += json_esc(m.name); j += "\",\"s\":[";
    for (size_t i = 0; i < m.s.size(); i++) {
        const Shape &s = m.s[i];
        snprintf(b, sizeof b, "%s[%d,%d", i ? "," : "", s.kind, s.sub);
        j += b;
        for (int v : s.v) { snprintf(b, sizeof b, ",%d", v); j += b; }
        if (!s.label.empty()) { j += ",\""; j += json_esc(s.label); j += "\""; }
        j += "]";
    }
    // each shape's level (-1: none), and the levels' height ranges (up is +)
    j += "],\"lv\":[";
    for (size_t i = 0; i < m.s.size(); i++) { snprintf(b, sizeof b, "%s%d", i ? "," : "", m.s[i].lv); j += b; }
    j += "],\"levels\":[";
    for (size_t i = 0; i < m.levels.size(); i++) { snprintf(b, sizeof b, "%s[%d,%d]", i ? "," : "", m.levels[i].first, m.levels[i].second); j += b; }
    j += "]}";
    return j;
}

}  // namespace

// Game thread, from the companion snapshot (field mode): a new field's map when the loaded field
// changed. Then the live part for the snapshot (",\"map\":{...}" or "").
extern "C" void ff7_areamap_tick() {
    static bool env_read = false;
    if (!env_read) {
        env_read = true;
        float o, sg;
        if (const char *e = std::getenv("FF7_AREAMAP_DIR"); e && sscanf(e, "%f,%f", &o, &sg) == 2) {
            g_dir_offset = o * (float)M_PI / 180; g_dir_sign = sg;
        }
    }
    byte *ld = ff7_externals.field_level_data_pointer ? (byte *)*ff7_externals.field_level_data_pointer : nullptr;
    if (!ld || !common_externals.current_field_id) return;
    Field f{(const uint8_t *)ld, 0};
    // the buffer's size: the last section's end
    size_t end = 0;
    for (int i = 0; i < 9; i++) { size_t o = u32(f.d + 6 + 4 * i); if (o > end) end = o; }
    if (!end || end > (16u << 20)) return;
    f.n = end + 4 + u32(f.d + end);
    const int fid = *common_externals.current_field_id;
    const uint32_t sig = signature(f);
    if (g_have && fid == g_map.field_id && sig == g_map.sig) {
        // two seconds into a field, the place name the game shows is this field's
        static int learned = -1;
        if (learned != fid && ff7_externals.savemap && std::chrono::steady_clock::now() - g_built_at > std::chrono::seconds(2)) {
            learned = fid;
            std::string loc = ff7text::to_utf8((const char *)ff7_externals.savemap + 0xF0C, 24, false);
            while (!loc.empty() && loc.back() == ' ') loc.pop_back();
            g_lgp.learn(fid, loc);
        }
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    AreaMap m;
    build(f, fid, m);
    m.sig = sig;
    g_map = std::move(m);
    g_have = true;
    g_built_at = std::chrono::steady_clock::now();
    const unsigned rev = g_rev.load() + 1;
    std::string js = geometry_json(g_map, rev);
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_geo.swap(js);
        g_rev = rev;
    }
    int counts[14] = {0};
    for (const Shape &s : g_map.s) if (s.kind >= 0 && s.kind < 14) counts[s.kind]++;
    ffnx_info("areamap: field %d %s \"%s\": %d floor on %zu levels, %d walls, %d exits, %d items, %d hidden finds, %d to look at, %d saves, %d ladder ends, %d story spots (%lld ms)\n", fid,
              g_map.id.c_str(), g_map.name.c_str(), counts[0], g_map.levels.size(), counts[9], counts[8], counts[5], counts[10], counts[11], counts[7], counts[12], counts[13],
              (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    if (std::getenv("FF7_AREAMAP_DUMP")) {
        for (const Shape &s : g_map.s) {
            if (s.kind != 5 && s.kind != 10 && s.kind != 11 && s.kind != 13) continue;
            std::string w;
            for (int b : s.taken) w += " bit " + std::to_string(b / 8) + "." + std::to_string(b % 8);
            for (int l : s.lines) w += " line " + std::to_string(l);
            ffnx_info("areamap: kind %d at %d,%d model %d \"%s\"%s\n", s.kind, s.v[0], s.v[1], s.model, s.label.c_str(), w.c_str());
        }
    }
}

std::string ff7_areamap_live() {
    // why the live part is empty, once per field and reason (the panel then shows no area map)
    auto none = [](const char *why, long v) {
        static std::string last;
        char k[96];
        snprintf(k, sizeof k, "%d %s", g_map.field_id, why);
        if (last != k) { last = k; ffnx_info("areamap: no live part in field %d: %s (%ld)\n", g_map.field_id, why, v); }
        return std::string();
    };
    if (!g_have) return none("no map built", 0);
    if (!ff7_externals.field_player_model_id || !ff7_externals.field_n_models)
        return none("model externals unset", ff7_externals.field_n_models ? 1 : 0);
    // the field models (field_event_data, 0x88 bytes each): position x,y,z (s32, 4096 = 1 unit)
    // at +0x0C, direction at +0x36, visible at +0x62
    const uint32_t models = *(const uint32_t *)G2H(k_models_ptr);
    const uint8_t *raw = models ? (const uint8_t *)G2H(models) : nullptr;
    const int n = *ff7_externals.field_n_models, pm = *ff7_externals.field_player_model_id;
    if (!raw) return none("no model table", (long)models);
    if (n <= 0 || n > 64) return none("model count", n);
    auto visible = [&](int i) { return raw[0x88 * i + 0x62] != 0; };
    auto pos = [&](int i, float &x, float &y) {
        x = (int32_t)u32(raw + 0x88 * i + 0x0C) / 4096.f;
        y = (int32_t)u32(raw + 0x88 * i + 0x10) / 4096.f;
    };
    std::string j;
    char b[128];
    snprintf(b, sizeof b, "\"map\":{\"rev\":%u,\"id\":\"%s\"", g_rev.load(), json_esc(g_map.id).c_str());
    j += b;
    if (pm >= 0 && pm < n) {
        float x, y;
        pos(pm, x, y);
        const int dir = raw[0x88 * pm + 0x36];
        // facing: the model's direction (0..255, a full turn)
        const float a = dir * (float)(2 * M_PI / 256) + g_dir_offset;
        const float fx = std::sin(a) * g_dir_sign, fy = std::cos(a);
        const float mx = fx * g_map.rx + fy * g_map.ry, mz = fx * -g_map.ry + fy * g_map.rx;
        int deg = (int)lroundf(std::atan2(mx, mz) * 180 / (float)M_PI);
        if (deg < 0) deg += 360;
        snprintf(b, sizeof b, ",\"p\":[%d,%d,%d],\"pd\":%d", g_map.tx(x, y), g_map.tz(x, y), deg, dir);
        j += b;
        // the level the player is on: their walkmesh triangle (+0x78)
        const unsigned t = *(const uint16_t *)(raw + 0x88 * pm + 0x78);
        if (t < g_map.tri_lv.size()) { snprintf(b, sizeof b, ",\"lv\":%d", g_map.tri_lv[t]); j += b; }
    }
    // what is not there now: taken, or its line switched off; taken with the model still shown: opened
    if (!ff7_externals.savemap) return none("no savemap", 0);
    const uint8_t *vars = (const uint8_t *)ff7_externals.savemap + k_vars;
    const int nlines = *(const int16_t *)G2H(k_line_count);
    auto line_on = [&](int e) {
        const int l = *(const uint8_t *)G2H((k_entity_line + e));
        return l >= nlines || *(const uint8_t *)G2H((k_lines + 0x18 * l + 0x0C)) != 0;
    };
    std::string off, open, at;
    for (size_t i = 0; i < g_map.s.size(); i++) {
        const Shape &s = g_map.s[i];
        if (s.kind == 13) {                  // a scene that would not play now
            if ((!s.lines.empty() && !line_on(s.lines[0])) || !scene_waits(s, vars)) off += (off.empty() ? "" : ",") + std::to_string(i);
            continue;
        }
        if (s.kind != 5 && s.kind != 10 && s.kind != 11) continue;
        if (s.kind == 5 && s.model >= 0 && s.model < n) {
            if (!visible(s.model)) { off += (off.empty() ? "" : ",") + std::to_string(i); continue; }
            float x, y;
            pos(s.model, x, y);
            const int X = g_map.tx(x, y), Z = g_map.tz(x, y);
            if ((x != 0 || y != 0) && (std::abs(X - s.v[0]) > 8 || std::abs(Z - s.v[1]) > 8)) {
                const unsigned t = *(const uint16_t *)(raw + 0x88 * s.model + 0x78);
                snprintf(b, sizeof b, "%s[%zu,%d,%d,%d]", at.empty() ? "" : ",", i, X, Z, t < g_map.tri_lv.size() ? g_map.tri_lv[t] : s.lv);
                at += b;
            }
        }
        bool gone = !s.taken.empty();
        for (int t : s.taken) if (!(vars[t >> 3] >> (t & 7) & 1)) gone = false;
        if (gone && s.kind == 5 && s.model >= 0 && s.model < n && visible(s.model)) {
            open += (open.empty() ? "" : ",") + std::to_string(i);
            continue;
        }
        if (!gone && !s.lines.empty()) {
            gone = true;
            for (int e : s.lines) if (line_on(e)) gone = false;
        }
        if (gone) off += (off.empty() ? "" : ",") + std::to_string(i);
    }
    j += ",\"off\":[" + off + "],\"open\":[" + open + "],\"at\":[" + at + "]";
    j += ",\"a\":[";
    bool first = true;
    for (int i = 0; i < n; i++) {
        if (i == pm || !visible(i)) continue;
        bool shape = false;
        for (const Shape &s : g_map.s) if ((s.kind == 5 || s.kind == 7) && s.model == i) shape = true;
        if (shape) continue;
        float x, y;
        pos(i, x, y);
        if (x == 0 && y == 0) continue;
        snprintf(b, sizeof b, "%s[%d,%d]", first ? "" : ",", g_map.tx(x, y), g_map.tz(x, y));
        j += b;
        first = false;
    }
    j += "]},";
    return j;
}

// UI thread (JNI): the geometry, when the snapshot's map.rev changed.
extern "C" int ff7_areamap_geometry(char *out, int cap) {
    std::lock_guard<std::mutex> lk(g_lock);
    if ((int)g_geo.size() >= cap) return -(int)g_geo.size() - 1;
    std::memcpy(out, g_geo.c_str(), g_geo.size() + 1);
    return (int)g_geo.size();
}
