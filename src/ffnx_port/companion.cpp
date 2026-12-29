// FF7_IOS_BASED_MEMORY: guest addresses go through G2H (tools/based_memory_port.py)
extern "C" {
#include "recomp_types.h"
}
// companion.cpp - live game state for the Thor's bottom screen (docs/ROADMAP.md M7), and the
// commands its touch buttons send.
//
// The bottom screen is an Android view (android/.../CompanionView.java) that polls
// ff7_companion_json() a few times a second from the UI thread. The snapshot is built on the
// game thread (ff7_companion_frame, once per frame from ffnx_recomp::step_code): reading the
// mode calls into the game, which only that thread may do. The UI thread copies the last one.
// Commands go the other way through a mailbox the game thread drains in the same call
// (FFNx's toggles draw popups; save states run there).
#include <chrono>
#include <mutex>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "common.h"
#include "globals.h"
#include "gamehacks.h"
#include "log.h"
#include "ff7_text_utf8.h"
#include "shown_hp.h"
#include <algorithm>
#include "ff7.h"
#include "ff7_savestate.h"

extern "C" void ff7_ss_location(char *out, unsigned n, uint32_t *play_seconds);   // savestate_ffnx.cpp
std::string ffnx_companion_layout_json();                                          // companion_render.cpp
std::string ff7_bm_json();                                                         // battle_menu.cpp
unsigned ff7_bm_target_mask();                                                     // battle_menu.cpp
extern "C" void ff7_bm_tick();

namespace {

std::mutex g_command_lock;
std::vector<int> g_commands;                   // the panel's, in order, until the next frame
std::mutex g_snap_lock;
std::string g_snap = "{\"ready\":0}";

// FF7 text to JSON-safe UTF-8 (accented letters kept, #111; control bytes dropped).
std::string ff7_name(const char *s, size_t n) { return ff7text::to_utf8(s, n); }

const char *mode_name(int m) {
    switch (m) {
    case MODE_FIELD: return "field";
    case MODE_BATTLE: return "battle";
    case MODE_WORLDMAP: return "world";
    case MODE_MENU: return "menu";
    default: return "other";
    }
}

// Each actor's ATB gauge in battle (0..0xFFFF), 0x44 bytes apart (1.02 US).
constexpr uint32_t k_atb = 0x9A8B14, k_atb_stride = 0x44;
// The save record of whoever is in the party as `id`; null for an empty place. 0-8 are their own.
// The guests of the Kalm flashback, Young Cloud (9) and Sephiroth (10), borrow a record that then
// carries their number, and is found by it as the game finds a name (0x419DDC). Cait Sith's (6) and
// Vincent's (7) are the two lent, the answer should no record carry it.
const savemap_char *party_record(const savemap *sm, unsigned id) {
    if (id < 9) return &sm->chars[id];
    if (id > 10) return nullptr;
    for (int i = 0; i < 9; i++) if ((unsigned char)sm->chars[i].id == id) return &sm->chars[i];
    return &sm->chars[id - 3];
}

// The party's Barrier and MBarrier gauges as the status window draws them (0x6DD73F, 0x6DD77D):
// two words in the battle menu's record of each slot, 254 for a full bar, 0 without one.
constexpr uint32_t k_barrier = 0xDBA498 + 0x1C, k_barrier_stride = 0x440;
// The battle scene's enemy type records (name, level, ..., HP at +0xA4), 1.02 US.
constexpr uint32_t k_scene_enemies = 0x9A8E9C;
// The field script's UC flag (opcode 0x33, handler 0x614155): non-zero while the script has
// taken the player's control away (cutscenes). The handler stores it at field global +0x32 and
// mirrors it here (1.02 US).
constexpr uint32_t k_field_uc = 0xCC040C;

// A cutscene: a movie playing, or a field scene running with the player's control taken.
bool cinematic(int mode) {
    if (ff7_externals.movie_object && ff7_externals.movie_object->is_playing) return true;
    return mode == MODE_FIELD && *(const volatile uint8_t *)G2H(k_field_uc) != 0;
}

}  // namespace

// ---- the bottom screen's tabs (CompanionView): names from the game's own text --------------
// kernel2.bin's text sections, loaded by FFNx (ff7/kernel.cpp): kernel sections 10..27 at
// index section - 10. Each is a table of u16 offsets, then FF7 text.
extern char *kernel2_sections[20];
extern uint32_t kernel2_section_counter;

namespace {

constexpr int k_txt_items = 10, k_txt_weapons = 11, k_txt_armor = 12, k_txt_acc = 13,
              k_txt_materia = 14, k_txt_keys = 15;

std::string ktext(int sec, unsigned i, int max = 40) {
    if ((uint32_t)sec >= kernel2_section_counter || !kernel2_sections[sec]) return "";
    const char *s = kernel2_sections[sec];
    const uint16_t *off = (const uint16_t *)s;
    if (i >= off[0] / 2u) return "";
    return ff7_name(s + off[i], max);
}

// An inventory or enemy item number: 0-127 items, 128-255 weapons, 256-287 armor, 288-319
// accessories (checked against scene.bin: Guard Scorpion drops the Assault Gun, 0x80+x).
std::string item_name(unsigned id) {
    if (id < 128) return ktext(k_txt_items, id);
    if (id < 256) return ktext(k_txt_weapons, id - 128);
    if (id < 288) return ktext(k_txt_armor, id - 256);
    if (id < 320) return ktext(k_txt_acc, id - 288);
    return "";
}

void json_list(std::string &j, const char *key, const std::string *v, int n) {
    j += "\""; j += key; j += "\":[";
    for (int i = 0; i < n; i++) { if (i) j += ","; j += "\""; j += v[i]; j += "\""; }
    j += "],";
}

const char *const k_elements[16] = { "Fire", "Ice", "Lightning", "Earth", "Poison", "Gravity", "Water", "Wind",
                                      "Holy", "Restorative", "Cut", "Hit", "Punch", "Shoot", "Shout", "Hidden" };
const char *const k_statuses[32] = { "Death", "Near-death", "Sleep", "Poison", "Sadness", "Fury", "Confu", "Silence",
                                     "Haste", "Slow", "Stop", "Frog", "Mini", "Slow-numb", "Petrify", "Regen",
                                     "Barrier", "MBarrier", "Reflect", "Dual", "Shield", "D.Sentence", "Manipulate",
                                     "Berserk", "Peerless", "Paralyzed", "Darkness", "Dual-Drain", "DeathForce",
                                     "Resist", "Lucky Girl", "Imprisoned" };
// statuses worth naming as immunities (what a player would try to inflict)
constexpr uint32_t k_inflictable = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) |
                                   (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 14) | (1u << 21) |
                                   (1u << 22) | (1u << 23) | (1u << 25) | (1u << 26);
// shown as an enemy's current status (not the internal ones)
constexpr uint32_t k_visible_status = 0x3FFFFFFEu & ~(1u << 19) & ~(1u << 27) & ~(1u << 28) & ~(1u << 30) & ~(1u << 31);

// The scene's enemy record (scene.bin layout, 0xB8 bytes) as Sense would tell it.
void enemy_details(std::string &j, const uint8_t *r, uint32_t status_now) {
    std::string weak[8], absorb[8], voids[8], half[8];
    int nw = 0, na = 0, nv = 0, nh = 0;
    for (int k = 0; k < 8; k++) {
        const unsigned el = r[0x28 + k], rate = r[0x30 + k];
        if (el > 15 || rate == 0xFF) continue;
        const std::string e = k_elements[el];
        switch (rate) {
        case 0x00: weak[nw++] = e + " (KO)"; break;
        case 0x02: weak[nw++] = e; break;
        case 0x04: half[nh++] = e; break;
        case 0x05: voids[nv++] = e; break;
        case 0x06: case 0x07: absorb[na++] = e; break;
        default: break;
        }
    }
    json_list(j, "weak", weak, nw);
    json_list(j, "absorb", absorb, na);
    json_list(j, "void", voids, nv);
    json_list(j, "half", half, nh);
    std::string steal[4], drop[4];
    int ns = 0, nd = 0;
    for (int k = 0; k < 4; k++) {
        const unsigned rate = r[0x88 + k], id = *(const uint16_t *)(r + 0x8C + 2 * k);
        if (id == 0xFFFF) continue;
        std::string n = item_name(id);
        if (n.empty()) continue;
        if (rate >= 0x80) steal[ns++] = n; else drop[nd++] = n;
    }
    json_list(j, "steal", steal, ns);
    json_list(j, "drop", drop, nd);
    const unsigned morph = *(const uint16_t *)(r + 0xA0);
    j += "\"morph\":\"" + (morph == 0xFFFF ? std::string() : item_name(morph)) + "\",";
    // the mask holds the statuses that can be inflicted: a clear bit is an immunity (bosses
    // clear Death, Sleep, Confu, Stop...; ordinary enemies have FFFFFFFF)
    const uint32_t can = *(const uint32_t *)(r + 0xB0);
    std::string imm[32], now[32];
    int ni = 0, nn = 0;
    for (int b = 0; b < 32; b++) {
        if ((k_inflictable >> b & 1) && !(can >> b & 1)) imm[ni++] = k_statuses[b];
        if ((k_visible_status >> b & 1) && (status_now >> b & 1)) now[nn++] = k_statuses[b];
    }
    json_list(j, "immune", imm, ni);
    json_list(j, "status", now, nn);
    // Enemy Skills (attacks 0x48-0x5F; E.Skill materia learns them when its holder is hit):
    // those in the enemy's attack list (+0x48, 16 u16) and those only on its Manipulate list
    // (+0x94, 3 u16), as skill numbers 0-23
    unsigned use = 0, manip = 0;
    for (int k = 0; k < 16; k++) {
        const unsigned at = *(const uint16_t *)(r + 0x48 + 2 * k);
        if (at >= 0x48 && at < 0x60) use |= 1u << (at - 0x48);
    }
    for (int k = 0; k < 3; k++) {
        const unsigned at = *(const uint16_t *)(r + 0x94 + 2 * k);
        if (at >= 0x48 && at < 0x60 && !(use >> (at - 0x48) & 1)) manip |= 1u << (at - 0x48);
    }
    char b[48];
    snprintf(b, sizeof b, "\"esk\":%u,\"eskm\":%u,", use, manip);
    j += b;
}

// Enemy Skill materia (id 0x2C): its three AP bytes are the skills it has learned, one bit
// each (bit 0 Frog Song .. bit 23 Pandora's Box; FFFFFF all of them). For the panel's tracker
// and the battle alert: every E.Skill materia the player has, equipped (with whose, and whether
// that one is in the party) or in the stock, and the skills' names from the game's text.
constexpr unsigned k_eskill_materia = 0x2C;
constexpr int k_txt_magic = 9, k_txt_materia_help = 6;
void eskill_json(std::string &j, const savemap *sm) {
    j += "\"esk\":{\"n\":[";
    for (int i = 0; i < 24; i++) { j += i ? ",\"" : "\""; j += ktext(k_txt_magic, 0x48 + i); j += "\""; }
    j += "],\"m\":[";
    bool first = true;
    char b[128];
    auto put = [&](const std::string &who, int party, uint32_t m) {
        if ((m & 0xFF) != k_eskill_materia || m == 0xFFFFFFFFu) return;
        snprintf(b, sizeof b, "%s[\"%s\",%d,%u]", first ? "" : ",", who.c_str(), party, (m >> 8) & 0xFFFFFF);
        j += b;
        first = false;
    };
    for (int c = 0; c < 9; c++) {
        int party = 0;
        for (int s = 0; s < 3; s++) if ((unsigned char)sm->party_members[s] == c) party = 1;
        const std::string who = ff7_name(sm->chars[c].name, sizeof sm->chars[0].name);
        for (int s = 0; s < 16; s++) put(who, party, sm->chars[c].equipped_materia[s]);
    }
    for (int i = 0; i < 200; i++) put("", 0, sm->materia[i]);
    j += "]},";
}

// What a materia is, by its type byte (kernel.bin section 9, +0x0D): the colour the menu draws it in.
// 0 independent, 1 command, 2 support, 3 magic, 4 summon.
int materia_kind(unsigned type) {
    switch (type & 15) {
    case 2: case 3: case 6: case 7: case 8: return 1;
    case 5: return 2;
    case 9: case 10: return 3;
    case 11: case 12: return 4;
    default: return 0;
    }
}

// Equipped materia: name, AP, AP for the next level (kernel.bin section 9: four u16 level
// thresholds in hundreds of AP, FFFF past the last level). nx -1: mastered; -2: no levels.
// pv: the AP its level began at; s: its slot (0-7 weapon, 8-15 armor); k: materia_kind; sp: the
// spells it teaches, [name, learned]; h: its description. ws / as: the weapon's and the armor's
// slots (kernel.bin sections 6 and 7: 0 none, 1 and 5 single, 2 and 6 linked to the next one,
// 3 and 7 to the one before; 1-3 are the slots where materia doesn't grow).
void materia_json(std::string &j, const savemap_char &c) {
    const uint8_t *mdata = (const uint8_t *)(char *)ff7_externals.kernel_1to9_sections[8];
    for (int k = 0; k < 2; k++) {
        const uint8_t *sec = (const uint8_t *)(char *)ff7_externals.kernel_1to9_sections[k ? 6 : 5];
        const unsigned id = (unsigned char)(k ? c.equipped_armor : c.equipped_weapon);
        const uint8_t *slots = !sec || id >= (k ? 32u : 128u) ? nullptr : sec + (k ? 36 * id + 9 : 44 * id + 0x1C);
        j += k ? ",\"as\":[" : ",\"ws\":[";
        for (int s = 0; s < 8; s++) {
            if (s) j += ",";
            j += std::to_string(slots ? (unsigned)slots[s] : 0u);
        }
        j += "]";
    }
    j += ",\"mat\":[";
    bool first = true;
    for (int s = 0; s < 16; s++) {
        const uint32_t m = c.equipped_materia[s];
        const unsigned id = m & 0xFF, ap = m >> 8;
        if (id == 0xFF || m == 0xFFFFFFFFu) continue;
        std::string name = ktext(k_txt_materia, id);
        if (name.empty()) continue;
        long nx = -2, pv = 0;
        int lv = 1, levels = 1;
        if (mdata && id < 96) {
            const uint16_t *th = (const uint16_t *)(mdata + 0x14 * id);
            for (int k = 0; k < 4 && th[k] != 0xFFFF; k++) {
                levels++;
                if (ap >= th[k] * 100u) { lv++; pv = th[k] * 100L; }
                else if (nx < 0) nx = th[k] * 100L;
            }
            if (levels > 1 && (nx < 0 || ap == 0xFFFFFF)) nx = -1;
        }
        const uint8_t *md = mdata && id < 96 ? mdata + 0x14 * id : nullptr;
        const int kind = md ? materia_kind(md[0x0D]) : 0;
        j += (first ? "{\"n\":\"" : ",{\"n\":\"") + name;
        char b[160];
        snprintf(b, sizeof b, "\",\"ap\":%u,\"nx\":%ld,\"lv\":%d,\"lvs\":%d,\"arm\":%d,\"s\":%d,\"k\":%d,\"pv\":%ld,\"sp\":[",
                 ap == 0xFFFFFF ? 0 : ap, nx, lv, levels, s >= 8 ? 1 : 0, s, kind, pv);
        j += b;
        // the six attribute bytes of a magic materia are its spells, one a level (0xFF: none then)
        if (kind == 3) {
            bool f = true;
            for (int k = 0; k < 6; k++) {
                if (md[0x0E + k] == 0xFF) continue;
                const std::string sp = ktext(k_txt_magic, md[0x0E + k]);
                if (sp.empty()) continue;
                j += (f ? "[\"" : ",[\"") + sp + (k < lv ? "\",1]" : "\",0]");
                f = false;
            }
        }
        j += "],\"h\":\"" + ktext(k_txt_materia_help, id, 90) + "\"}";
        first = false;
    }
    j += "]";
}

// Places on the world map this game has been to: bits only that place's own scripts set (an item
// taken, someone talked to), as byte * 8 + bit from the savemap's +0xBA4. Found in the field
// scripts and checked against saves of a whole game (the Android port's NOTES.md, world map). The
// app adds what the story's progress says and the places entered while it was looking.
struct Been { const char *key; std::vector<uint16_t> bits; };
const std::vector<Been> &been_table() {
    static const std::vector<Been> t = {
        {"bone", {539, 541, 1851, 8477, 8497, 8498}},
        {"c5", {392}},
        {"c6", {393}},
        {"c7", {394}},
        {"c8", {395}},
        {"condor", {1444, 1432}},
        {"corelv", {8459, 8460, 8461, 8471, 8479, 8488, 8489}},
        {"farm", {388, 1009, 2560, 2566, 2784, 2785, 2786, 2787, 2788, 2789, 5159, 5322}},
        {"forest", {8490, 8491, 8492, 8493, 8494, 8495, 8496}},
        {"gongaga", {3077, 3078, 3079, 3080, 3081, 3082, 3083, 3084, 3106, 3110, 3708, 8839, 8842, 8865}},
        {"icicle", {556, 562, 1040, 1041, 1042, 1043, 1044, 1045, 1046, 1047, 1073, 8202, 8203, 8205}},
        {"kalm", {2945, 2946, 3074, 3075, 3076, 3096, 3101, 3147, 3148, 3149, 3150, 3151, 4984, 8840, 8871, 8873, 8875, 8876, 8879, 8888, 8889, 8890, 8891, 8892}},
        {"nibel", {540, 1853, 1854, 1856, 1857, 1868, 2208, 2210, 2211, 2249, 2250, 2251, 2252, 2260, 2261, 6152, 6154, 6876, 8464, 8465, 8468, 8469, 8473, 8474, 8475, 8476}},
        {"oldman", {391, 407, 561, 5155}},
        {"sage", {414, 415, 5153, 5157, 5158}},
        {"temple", {3888, 3889, 3890, 3891, 3892, 3893, 3894, 3895, 3912, 3913, 3914, 3915, 3916, 3917, 3918, 3919, 3921, 3922, 3924, 3925, 3926, 3927, 3960, 3961, 3962, 3963, 3964, 9088, 9089, 9090, 9091, 9092, 9093, 9094, 9095, 9096, 9097, 9098, 9099, 9100, 9102}},
        {"water", {412}},
        {"weapon", {408, 409, 2736, 5152, 5156}},
        {"wutai", {469, 470, 471, 474, 475, 3560, 3561, 3562, 3563, 3564, 3565, 3566, 3569, 3570, 3571, 3572, 3573, 3574, 3575, 3576, 3577, 3578, 3579, 3580, 3605, 3606, 3607, 3710, 4945, 4946, 4947, 4948, 4949, 4950, 4951, 6790, 9280, 9281, 9282, 9283, 9284, 9285, 9286, 9287, 9288, 9289, 9290, 9291, 9292, 9304, 9305, 9306, 9307, 9308, 9309, 9310, 9311, 9314, 9315, 9316, 9317, 9318, 9321, 9323, 9329, 9331, 9440, 9441, 9442, 9443}},
    };
    return t;
}
void been_json(std::string &j, const uint8_t *vars) {
    j += "\"been\":[";
    bool first = true;
    for (const Been &p : been_table())
        for (uint16_t x : p.bits) if (vars[x >> 3] >> (x & 7) & 1) {
            j += first ? "\"" : ",\""; j += p.key; j += "\"";
            first = false;
            break;
        }
    j += "],";
}

// Items, key items, counters, vehicles: the savemap (offsets checked against a mid-game save).
void savemap_json(std::string &j, const savemap *sm, bool world) {
    const uint8_t *s = (const uint8_t *)sm;
    j += "\"inv\":[";
    bool first = true;
    for (int i = 0; i < 320; i++) {
        const uint16_t w = sm->items[i];
        if (w == 0xFFFF) continue;
        const unsigned id = w & 0x1FF, qty = w >> 9;
        std::string n = item_name(id);
        if (n.empty() || !qty) continue;
        char b[96];
        snprintf(b, sizeof b, "%s[\"%s\",%u,%d]", first ? "" : ",", n.c_str(), qty, id < 128 ? 0 : 1);
        j += b;
        first = false;
    }
    j += "],\"keys\":[";
    first = true;
    for (int i = 0; i < 64; i++) {                      // 0x0BE4: one bit per key item
        if (!(s[0x0BE4 + i / 8] >> (i % 8) & 1)) continue;
        std::string n = ktext(k_txt_keys, i);
        if (n.empty()) continue;
        j += first ? "\"" : ",\""; j += n; j += "\"";
        first = false;
    }
    j += "],";
    // The Key to the Ancients, by its number and not its name (that is in the game's language): 24 in
    // every language's kernel2.bin, and the bit subin_1a's script sets with the message about it.
    constexpr int k_key_ancients = 24;
    j += s[0x0BE4 + k_key_ancients / 8] >> (k_key_ancients % 8) & 1 ? "\"akey\":1," : "\"akey\":0,";
    unsigned kills = 0;
    for (int c = 0; c < 9; c++) kills += sm->chars[c].num_kills;
    unsigned races = 0;
    for (int c = 0; c < 4; c++) races += (unsigned char)sm->chocobo_slots_first[c].n_races_won;
    for (int c = 0; c < 2; c++) races += (unsigned char)sm->chocobo_slots_last[c].n_races_won;
    char b[256];
    snprintf(b, sizeof b, "\"stats\":{\"battles\":%u,\"escapes\":%u,\"kills\":%u,\"races\":%u,\"countdown\":%u},",
             *(const uint16_t *)(s + 0x0BBC), *(const uint16_t *)(s + 0x0BBE), kills, races, sm->countdown_timer);
    j += b;
    // The windows' colors as the game draws them now (0x91EFC8, FFNx's dword_91EFC8): blue, green, red
    // and a fourth byte for the upper left, lower left, upper right and lower right corners. The
    // savemap's own at +0x48 are only written on saving, so a new game has none there. Sent as
    // 0xRRGGBB each: upper left, upper right, lower left, lower right.
    const uint32_t *w = (const uint32_t *)G2H(0x91EFC8);
    snprintf(b, sizeof b, "\"wc\":[%u,%u,%u,%u],", w[0] & 0xFFFFFF, w[2] & 0xFFFFFF, w[1] & 0xFFFFFF, w[3] & 0xFFFFFF);
    j += b;
    // Date (love) points, 0x0BA7..0x0BAA (the field scripts' bank 1, 3..6; md1stin starts them
    // at 50, 30, 10, 0): Aerith, Tifa, Yuffie, Barret (#71). The highest one
    // decides who asks Cloud out at the Gold Saucer. Names as the player chose them.
    static const int love_char[4] = { 3, 2, 5, 1 };
    j += "\"love\":[";
    for (int i = 0; i < 4; i++) {
        snprintf(b, sizeof b, "%s[\"%s\",%u]", i ? "," : "",
                 ff7_name(sm->chars[love_char[i]].name, sizeof sm->chars[0].name).c_str(), (unsigned)s[0x0BA7 + i]);
        j += b;
    }
    j += "],";
    // world map: x in the low 19 bits of the first word, the model in the 5 above, z in the low 18
    // of the second (leader 0x0F5C, wild chocobo 0x0F64, Tiny Bronco / chocobo 0x0F6C, buggy /
    // Highwind 0x0F74, submarine 0x0F7C, the weapons 0x0F84); which vehicles exist: 0x0C23
    // (1 buggy, 4 Tiny Bronco, 0x10 Highwind)
    bool f = true;
    unsigned shown = 0;                                  // kinds listed, by model bit
    auto put = [&](const char *kind, unsigned x, unsigned z) {
        snprintf(b, sizeof b, "%s[\"%s\",%u,%u]", f ? "" : ",", kind, x, z);
        j += b;
        f = false;
    };
    j += "\"veh\":[";
    // On the world map the game writes those only when it leaves it (a battle, a town): the live
    // ones are its list of map objects (0xE39A00, up to 16 of 0xC0 bytes from 0xE39BC8; #79). The
    // underwater map has its own coordinates.
    if (world && ff7_externals.world_map_type_E045E8 && *ff7_externals.world_map_type_E045E8 == 0) {
        constexpr uint32_t k_list = 0xE39A00, k_pool = 0xE39BC8, k_obj = 0xC0, k_max = 16;
        uint32_t e = *(const uint32_t *)G2H(k_list);
        for (uint32_t n = 0; n < k_max && e >= k_pool && e < k_pool + k_obj * k_max && (e - k_pool) % k_obj == 0; n++) {
            const world_event_data &o = *(const world_event_data *)G2H(e);
            const char *kind = nullptr;
            switch (o.model_id) {
            case 3: kind = "highwind"; break;
            case 5: kind = "bronco"; break;
            case 6: kind = "buggy"; break;
            case 11: kind = "ultima"; break;
            case 13: kind = "submarine"; break;
            case 19: kind = "chocobo"; break;
            default: break;
            }
            if (kind && !(shown >> o.model_id & 1) && o.position.x > 0 && o.position.x < 9 * 4 * 8192 &&
                o.position.z > 0 && o.position.z < 7 * 4 * 8192) {
                put(kind, (unsigned)o.position.x, (unsigned)o.position.z);
                shown |= 1u << o.model_id;
            }
            e = *(const uint32_t *)G2H(e);         // next_ptr
        }
    }
    auto pos = [&](unsigned off, const char *kind, unsigned model) {
        const uint32_t a = *(const uint32_t *)(s + off), z = *(const uint32_t *)(s + off + 4);
        if ((!a && !z) || (shown >> model & 1)) return;
        put(kind, a & 0x7FFFF, z & 0x3FFFF);
    };
    const unsigned veh = s[0x0C23];
    if (veh & 0x10) pos(0x0F74, "highwind", 3);
    else if (veh & 0x01) pos(0x0F74, "buggy", 6);
    if (veh & 0x04) pos(0x0F6C, "bronco", 5);
    if (s[0x0C22] & 0x01) pos(0x0F64, "chocobo", 19);
    j += "],";
    been_json(j, s + 0xBA4);
    const uint32_t lx = *(const uint32_t *)(s + 0x0F5C), lz = *(const uint32_t *)(s + 0x0F60);
    if (lx || lz) { snprintf(b, sizeof b, "\"wlead\":[%u,%u],", lx & 0x7FFFF, lz & 0x3FFFF); j += b; }
}

}  // namespace

// for the area map (areamap.cpp): what a field's script hands over
std::string ff7_companion_item_name(unsigned id) { return item_name(id); }
std::string ff7_companion_materia_name(unsigned id) { return ktext(k_txt_materia, id); }
extern "C" void ff7_areamap_tick();
std::string ff7_areamap_live();

extern "C" void ff7_companion_command(int cmd) {
    std::lock_guard<std::mutex> lk(g_command_lock);
    g_commands.push_back(cmd);
}
// Settings > Display > Screen filter while the game runs (FFNx's screen_filter, cfg.cpp: read
// from FFNx.toml at boot, used by the post shaders each frame): 0 off, 1 CRT, 2 scanlines, 3 LCD
extern int screen_filter;
extern "C" void ff7_set_screen_filter(int f) { screen_filter = f < 0 ? 0 : f > 3 ? 3 : f; }
// Settings > Display > Sharpen while the game runs (FFNx's sharpen, 0 off .. 10; Android 2.0.37)
extern int sharpen;
extern "C" void ff7_set_sharpen(int level) { sharpen = level < 0 ? 0 : level > 10 ? 10 : level; }
extern "C" void ff7_companion_battle_tick();                    // companion_render.cpp
extern "C" void ff7_boosters_frame();                           // boosters.cpp
extern "C" void ff7_achievements_frame();                       // achievements.cpp
extern "C" unsigned ff7_achievements_last(char *title, unsigned size, unsigned *points);
extern "C" void ff7_boosters_command(int cmd);
extern "C" int ff7_booster_speed();
extern "C" double ff7_booster_speed_x();
extern "C" int ff7_booster_slow();
extern "C" int ff7_booster_no_encounters();
extern "C" int ff7_booster_battle;
extern "C" int ff7_booster_auto;
extern "C" int ff7_booster_stance;
extern "C" int ff7_booster_items;
extern "C" int ff7_booster_stance_of[9];
extern "C" int ff7_bm_stance_now(int slot);   // battle_menu.cpp

// The 2x button: 2x on, or back to normal speed. FFNx's own toggle switches the speed hack on
// at its current speed, which is 1x unless the launcher's 2x option set a minimum.
void GameHacks::companionToggleSpeedhack() {
    if (speedhack_enabled && speedhack_current_speed > 1.0) speedhack_enabled = false;
    else { speedhack_current_speed = std::max(speedhack_current_speed, 2.0); speedhack_enabled = true; }
    show_popup_msg(TEXTCOLOR_LIGHT_BLUE, "Speed: %2.1lfx", speedhack_enabled ? speedhack_current_speed : 1.0);
    std::fprintf(stderr, "[companion] speed: enabled %d, %.2fx (now %.2fx)\n", (int)speedhack_enabled, speedhack_current_speed, getCurrentSpeedhack());
}

namespace {
// HP as the battle screen tells it, so the panel's numbers and bars move when the damage number
// comes up, not when the action starts (the battle context's HP drops seconds before).
//   party    the game's own shown HP (0x44-byte records at 0x9A8B14, HP at +0x38; the battle
//            window draws from them): it follows the number within a few frames.
//   enemies  that record trails the number by about 1.7 s (rumble.cpp), so each damage number
//            (display_battle_damage, 0x5BB410, entering FFNx's effect60 queue: field_10 the
//            target, field_E the amount) moves the HP shown here by its amount; once the game's
//            record has caught up, it is the real HP again.
constexpr uint32_t k_shown_hp = 0x9A8B14 + 0x38, k_shown_stride = 0x44;
int g_hold[10];               // enemy HP as shown on the panel; -1: not tracking
unsigned g_hold_key[10];      // formation << 8 | type, + 1, of the enemy it belongs to
bool g_hold_number[60];       // display_battle_damage in that effect60 slot last frame

int game_shown_hp(int i, int cur, int max) {
    const int v = ff7_whole_shown_hp(*(const uint16_t *)G2H((k_shown_hp + k_shown_stride * i)), cur, max);
    return v <= max ? v : cur;   // a record not set up for this battle: the real HP
}

// A party member's MP the same way: the record's next field, set with the HP as the number comes up (0x437299).
int shown_mp(int i, int cur, int max) {
    const int v = *(const uint16_t *)G2H((k_shown_hp + 2 + k_shown_stride * i));
    return v <= max ? v : cur;
}

// once per frame on the game thread
void hp_hold_frame(bool battle) {
    if (!battle || !ff7_externals.battle_context) {
        for (int i = 0; i < 10; i++) g_hold[i] = -1;
        for (int k = 0; k < 60; k++) g_hold_number[k] = false;
        return;
    }
    const battle_ai_context *bc = ff7_externals.battle_context;
    for (int i = 4; i < 10; i++) {
        const battle_actor_vars &a = bc->actor_vars[i];
        const unsigned key = ((unsigned)a.formationID << 8 | a.index) + 1;
        const int cur = a.currentHP > 0 ? a.currentHP : 0;
        if (g_hold[i] < 0 || g_hold_key[i] != key || a.maxHP <= 0) { g_hold[i] = cur; g_hold_key[i] = key; continue; }
        if (game_shown_hp(i, cur, a.maxHP) == cur) g_hold[i] = cur;   // the game's record caught up
    }
    for (int k = 0; k < 60; k++) {
        const bool is = ff7_externals.effect60_array_fn[k] == ff7_externals.display_battle_damage_5BB410;
        const bool fresh = is && !g_hold_number[k];
        g_hold_number[k] = is;
        if (!fresh) continue;
        const effect60_data &d = ff7_externals.effect60_array_data[k];
        const int t = d.field_10;
        if (t < 4 || t >= 10 || g_hold[t] < 0) continue;
        const int cur = bc->actor_vars[t].currentHP > 0 ? bc->actor_vars[t].currentHP : 0;
        const int amount = d.field_E > 0 ? d.field_E : 0;
        // toward the real HP by the number's amount (a heal's number goes up); a number that
        // shows no amount (a miss) changes nothing
        if (g_hold[t] > cur) g_hold[t] = std::max(cur, g_hold[t] - amount);
        else if (g_hold[t] < cur) g_hold[t] = std::min(cur, g_hold[t] + amount);
    }
}

int shown_hp(int i, int cur, int max) {
    if (cur < 0) cur = 0;
    if (i < 3) return game_shown_hp(i, cur, max);
    return i >= 4 && i < 10 && g_hold[i] >= 0 && g_hold[i] <= max ? g_hold[i] : cur;
}

std::string build_snapshot() {
    if (!ff7_externals.savemap) return "{\"ready\":0}";
    struct game_mode *gm = getmode_cached();
    const int mode = gm ? (int)gm->driver_mode : -1;
    savemap *sm = ff7_externals.savemap;
    // Nothing to show until a game is under way: at the title and its save screen the savemap
    // holds whatever was there (a play time of 1193046 hours). A game starts at its first field,
    // battle or world map, and ends back at the title or the credits.
    static bool in_game = false;
    if (mode == MODE_FIELD || mode == MODE_BATTLE || mode == MODE_WORLDMAP) in_game = true;
    else if (mode == MODE_MAIN_MENU || mode == MODE_CREDITS || mode == MODE_GAMEOVER) in_game = false;
    if (!in_game) {   // FF7_IOS_ACH_BANNER: the latest unlock reaches the banner here too
        char at[96], b[192];
        unsigned pts = 0;
        const unsigned seq = ff7_achievements_last(at, sizeof at, &pts);
        for (char *q = at; *q; q++) if (*q == '"' || *q == '\\' || (unsigned char)*q < 0x20) *q = ' ';
        snprintf(b, sizeof b, "{\"ready\":0,\"achseq\":%u,\"ach\":\"%s\",\"achpts\":%u}", seq, at, pts);
        return b;
    }

    char loc[64] = "";
    uint32_t seconds = 0;
    ff7_ss_location(loc, sizeof loc, &seconds);
    // The Game Moment (story progress: field bank 1 word 0, savemap +0xBA4) for the missable
    // warnings (Missables.java). FF7_TEST_GM=n in env.txt makes the panels think the story is at n.
    uint16_t moment;
    std::memcpy(&moment, reinterpret_cast<const uint8_t *>(sm) + 0xBA4, 2);
    static const int test_gm = std::getenv("FF7_TEST_GM") ? std::atoi(std::getenv("FF7_TEST_GM")) : -1;
    const int gm_now = test_gm >= 0 ? test_gm : (int)moment;
    for (char *p = loc; *p; p++) if (*p == '"' || *p == '\\') *p = ' ';

    std::string j;
    j.reserve(2048);
    char b[512];
    snprintf(b, sizeof b, "{\"ready\":1,\"mode\":\"%s\",\"loc\":\"%s\",\"gil\":%u,\"time\":%u,\"speed2x\":%d,"
             "\"speed\":%d,\"speedx\":\"%g\",\"gm\":%d,\"slow\":%d,\"noenc\":%d,\"bplus\":%d,\"auto\":%d,\"stance\":%d,\"items\":%d,\"cine\":%d,\"party\":[",
             mode_name(mode), loc, sm->gil, seconds, gamehacks.getCurrentSpeedhack() > 1.0 ? 1 : 0,
             ff7_booster_speed(), ff7_booster_speed_x(), gm_now, ff7_booster_slow(), ff7_booster_no_encounters(), ff7_booster_battle, ff7_booster_auto, ff7_booster_stance, ff7_booster_items, cinematic(mode) ? 1 : 0);
    j += b;
    {
        char at[96];
        unsigned pts = 0;
        const unsigned seq = ff7_achievements_last(at, sizeof at, &pts);
        for (char *p = at; *p; p++) if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) *p = ' ';
        snprintf(b, sizeof b, "\"achseq\":%u,\"ach\":\"%s\",\"achpts\":%u,", seq, at, pts);
        j.insert(j.size() - std::strlen("\"party\":["), b);
    }
    // the world map panel (CompanionView): the party's position on the world map, live while
    // there; wsave: the savemap's two words at 0x0F5C (where the game keeps it between visits)
    {
        if (mode == MODE_WORLDMAP && ff7_externals.world_player_pos_E04918) {
            const vector4<int> &p = *ff7_externals.world_player_pos_E04918;
            // wt: which map (0 the surface, 2 under water, 3 the snowstorm)
            const int wt = ff7_externals.world_map_type_E045E8 ? *ff7_externals.world_map_type_E045E8 : 0;
            snprintf(b, sizeof b, "\"wx\":%d,\"wz\":%d,\"wt\":%d,", p.x, p.z, wt);
            j.insert(j.size() - std::strlen("\"party\":["), b);
        }
        const uint32_t *ws = (const uint32_t *)((const uint8_t *)sm + 0x0F5C);
        snprintf(b, sizeof b, "\"wsave\":[%u,%u],", ws[0], ws[1]);
        j.insert(j.size() - std::strlen("\"party\":["), b);
    }

    const bool battle = mode == MODE_BATTLE && ff7_externals.battle_context;
    bool first = true;
    for (int slot = 0; slot < 3; slot++) {
        const unsigned id = (unsigned char)sm->party_members[slot];
        const savemap_char *record = party_record(sm, id);
        if (!record) continue;   // an empty place
        const savemap_char &c = *record;
        unsigned hp = c.hp, mhp = c.max_hp, mp = c.mp, mmp = c.max_mp;
        // max_hp/max_mp are the game's last stat calculation (menu, battle); a member who
        // joined since has stale ones: the base values are the best guess until then
        if (hp > mhp) mhp = c.base_hp;
        if (mp > mmp) mmp = c.base_mp;
        int atb = -1;
        bool queued = false;
        if (battle) {
            const battle_actor_vars &a = ff7_externals.battle_context->actor_vars[slot];
            if (a.maxHP > 0) { hp = (unsigned)shown_hp(slot, a.currentHP, a.maxHP); mhp = (unsigned)a.maxHP; mp = (unsigned)shown_mp(slot, a.currentMP, a.maxMP); mmp = a.maxMP; }
            atb = *(const uint16_t *)G2H((k_atb + k_atb_stride * slot));
            // Queued: ATB full, but out of the ready line (0x7C2AD0, battle_menu.cpp), so a
            // command is chosen and waits its turn; the bar stays full until the action plays.
            if (atb >= 0xFF00 && a.currentHP > 0) {
                const uint8_t *line = (const uint8_t *)G2H(0x7C2AD0u);
                bool in_line = false;
                for (int k = 0; k < 16 && line[k] != 0xFF; k++) if (line[k] == slot) in_line = true;
                queued = !in_line;
            }
        }
        snprintf(b, sizeof b, "%s{\"name\":\"%s\",\"id\":%u,\"lv\":%d,\"hp\":%u,\"mhp\":%u,\"mp\":%u,\"mmp\":%u,\"limit\":%u,\"limlv\":%d,\"atb\":%d",
                 first ? "" : ",", ff7_name(c.name, sizeof c.name).c_str(), id, (int)(unsigned char)c.level,
                 hp, mhp, mp, mmp, (unsigned)c.current_limit_bar, (int)c.current_limit_level, atb);
        j += b;
        snprintf(b, sizeof b, ",\"own\":%d", id < 9 ? ff7_booster_stance_of[id] : -1);   // their own stance, -1 the party's (a guest has none)
        j += b;
        if (queued) j += ",\"queued\":1";
        if (battle) {
            const int now = ff7_bm_stance_now(slot);   // what Auto has them in
            if (now >= 0) { snprintf(b, sizeof b, ",\"now\":%d", now); j += b; }
            const uint16_t *g = (const uint16_t *)G2H((k_barrier + k_barrier_stride * slot));
            if (g[0] || g[1]) {
                snprintf(b, sizeof b, ",\"bar\":%u,\"mbar\":%u", (unsigned)g[0], (unsigned)g[1]);
                j += b;
            }
        }
        const unsigned acc = (unsigned char)c.field_1E;
        j += ",\"wpn\":\"" + ktext(k_txt_weapons, (unsigned char)c.equipped_weapon) + "\",\"arm\":\"" +
             ktext(k_txt_armor, (unsigned char)c.equipped_armor) + "\",\"acc\":\"" +
             (acc < 32 ? ktext(k_txt_acc, acc) : std::string()) + "\"";
        materia_json(j, c);
        j += "}";
        first = false;
    }
    j += "],";
    savemap_json(j, sm, mode == MODE_WORLDMAP);
    eskill_json(j, sm);
    // the area map (areamap.cpp): a new field's map once it has loaded, the player's position
    if (mode == MODE_FIELD) { ff7_areamap_tick(); j += ff7_areamap_live(); }
    j += "\"enemies\":[";
    if (battle) {
        const battle_ai_context *ctx = ff7_externals.battle_context;
        first = true;
        // While a target is chosen, the game's own target mask also counts: an enemy that
        // takes a fallen one's place (the elevator's Heli Gunner after the Hundred Gunner, in
        // the same actor) can be aimable before its "shown" flag says so.
        const unsigned aim = ff7_bm_target_mask();
        // And an enemy the game let anyone aim at earlier in this battle stays listed outside
        // target choosing (the Auto tab) while it is still that enemy: remembered per actor by
        // its formation and type, so a new battle or a swapped-in enemy starts unknown.
        static unsigned seen_aim[10];        // formation << 8 | type, + 1; 0: never aimed at
        for (int i = 4; i < 10; i++) {
            const battle_actor_vars &a = ctx->actor_vars[i];
            const unsigned key = ((unsigned)a.formationID << 8 | a.index) + 1;
            if (seen_aim[i] && seen_aim[i] != key) seen_aim[i] = 0;
            if (aim & (1u << i)) seen_aim[i] = key;
        }
        // One line whenever an enemy actor comes in, falls or is swapped (not on HP or
        // aiming), so a boss that changes form leaves a record of what decides its listing.
        {
            static std::string last_sig;
            std::string sig;
            char e[96];
            for (int i = 4; i < 10; i++) {
                const battle_actor_vars &a = ctx->actor_vars[i];
                if (!(ctx->enemyActorsMask & (1u << i)) && a.maxHP <= 0) continue;
                snprintf(e, sizeof e, " %d:m%d,%s,max%d,f%02X,t%d", i, (ctx->enemyActorsMask >> i) & 1,
                         a.currentHP > 0 ? "up" : "down", a.maxHP, (unsigned)a.stateFlags & 0xFF, (int)a.index);
                sig += e;
            }
            if (sig != last_sig) {
                last_sig = sig;
                std::fprintf(stderr, "[companion] enemy actors (mask bit, HP, max, flags, type):%s\n", sig.c_str());
            }
        }
        for (int i = 4; i < 10; i++) {
            // enemyActorsMask is every enemy the formation loaded, including ones not on the
            // screen: hidden until a script brings them in, and the defeated. Those shown
            // (actor flag 0x01, the formation's "visible") with HP left match the battle screen,
            // but not all of them: the Heli Gunner, swapped into the Hundred Gunner's actor, is
            // on screen with flags 0x9C (seen 2026-12-08), so the game's own aiming counts too.
            // allActorsMask is no guide: when a script swaps one enemy for another, it can lag a
            // whole turn behind.
            const bool aimable = (aim & (1u << i)) || seen_aim[i] != 0;
            if (!aimable && !(ctx->enemyActorsMask & (1u << i))) continue;
            const battle_actor_vars &a = ctx->actor_vars[i];
            // A fallen enemy stays listed (0 HP: dimmed, not offered as a target) until its death
            // animation ends: flags 0x18 stay set through the dissolve and clear when it is gone
            // (0x1D -> 0x05, 0x9D -> 0x85, 0xDD -> 0xC5, seen 2026-12-09). Without this the
            // panel cleared it the moment its HP hit 0, before the dissolve began.
            const bool dissolving = a.currentHP <= 0 && (a.stateFlags & 0x18);
            if (a.maxHP <= 0 || (a.currentHP <= 0 && !dissolving) || !(aimable || (a.stateFlags & 0x01))) continue;
            // An enemy that ran away (the Prowler) keeps its HP, but every bit of the shown ones
            // (0x01, 0x04, 0x08, 0x10) clears: 0x5D -> 0x40, 0x1D -> 0x00 (seen 2026-12-10). It
            // is gone from the screen and the game no longer lets anyone aim at it, so it goes
            // from the panel too, however it was aimed at before. (The swapped-in Heli Gunner
            // keeps 0x1C.)
            if (a.currentHP > 0 && !(a.stateFlags & 0x1D) && !(aim & (1u << i))) continue;
            // the scene's enemy types (up to 3, 0xB8 bytes each, name first); the actor's
            // index is its type (1.02 US)
            std::string name = a.index < 3 ? ff7_name((const char *)G2H((k_scene_enemies + 0xB8u * a.index)), 32) : "";
            // a scripted stand-in: no name, 1 HP, never offered as a target (the Rufus fight's
            // actors 6 and 7, seen 2026-12-09, flags 0x85 / 0x84, type 2)
            if (!aimable && name.empty() && a.maxHP <= 1) continue;
            snprintf(b, sizeof b, "%s{\"slot\":%d,\"name\":\"%s\",\"hp\":%d,\"mhp\":%d,\"mp\":%d,\"mmp\":%d,\"lv\":%d,", first ? "" : ",", i - 3,
                     name.c_str(), shown_hp(i, a.currentHP, a.maxHP), a.maxHP, (int)a.currentMP, (int)a.maxMP, (int)a.level);
            j += b;
            if (a.index < 3) enemy_details(j, (const uint8_t *)G2H((k_scene_enemies + 0xB8u * a.index)), a.statusMask);
            j.back() = '}';
            first = false;
        }
    }
    j += "],";
    j += ff7_bm_json();                  // the touch battle menu (battle_menu.cpp)
    j += "\"layout\":";
    j += ffnx_companion_layout_json();
    j += "}";
    return j;
}
}  // namespace

// Commands: 1 speed 1x/2x/3x, 2 save state (current slot), 3 load it, 4 random battles on/off,
// 5 battle enhancement on/off, 6 slow motion off/0.5x/0.25x, 7 auto battle on/off,
// 10-14 its stance: attack only, aggressive, balanced, defensive, auto; 20-22 its items: never, bosses, any fight; 100-171 a character's own stance, 200-299 how many of each item it leaves (boosters.cpp).
extern "C" void ff7_platform_pad_frame(void) __attribute__((weak));   // FF7_IOS_PAD_FRAME
extern "C" void ff7_companion_frame() {
    if (ff7_platform_pad_frame) ff7_platform_pad_frame();
    ff7_companion_battle_tick();
    ff7_bm_tick();
    {
        struct game_mode *m = getmode_cached();
        hp_hold_frame(m && m->driver_mode == MODE_BATTLE);
    }
    ff7_boosters_frame();
    ff7_achievements_frame();
    std::vector<int> commands;
    {
        std::lock_guard<std::mutex> lk(g_command_lock);
        commands.swap(g_commands);
    }
    for (const int cmd : commands) switch (cmd) {
    case 1: case 4: case 5: case 6: case 7: case 10: case 11: case 12: case 13: case 14: case 20: case 21: case 22: ff7_boosters_command(cmd); break;
    case 2: ff7_savestate_request(0, "current"); break;
    case 3: ff7_savestate_request(1, "current"); break;
    default: if ((cmd >= 100 && cmd < 172) || (cmd >= 200 && cmd <= 299)) ff7_boosters_command(cmd); break;
    }
    // a fresh snapshot ten times a second is plenty for the panels; twenty in battle, so the
    // touch battle menu follows the game's cursor closely
    static auto last = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    struct game_mode *gm = getmode_cached();
    const bool battle = gm && gm->driver_mode == MODE_BATTLE;
    if (now - last < std::chrono::milliseconds(battle ? 50 : 100)) return;
    last = now;
    std::string snap = build_snapshot();
    std::lock_guard<std::mutex> lk(g_snap_lock);
    g_snap.swap(snap);
}

extern "C" int ff7_companion_json(char *out, int cap) {
    std::lock_guard<std::mutex> lk(g_snap_lock);
    if ((int)g_snap.size() >= cap) return snprintf(out, cap, "{\"ready\":0}");
    std::memcpy(out, g_snap.c_str(), g_snap.size() + 1);
    return (int)g_snap.size();
}
