// battle_menu.cpp - the touch battle menu on the bottom screen (CompanionView "bm").
//
// The game's battle menu, read from its own memory (1.02 US), so mods that change commands,
// spells, items or Limits show what they changed; the bottom screen draws it its own way.
// A tap is never a command of its own: the game thread presses the D-pad toward what was
// tapped, one step at a time, measuring the game's cursor after every step, then presses OK.
// The real pad keeps working throughout (the presses are added to it), and the bottom screen
// highlights wherever the game's cursor is, whoever moved it.
//
// The menu (found in sub_006DB0EE, the battle menu's frame function, and its handlers):
//   0x91EF9C  s16  the open window: -1 none (nobody choosing), 0 choosing a target, 1 the
//                  command menu, 2 Change, 3 Defend, 4 E.Skill, 5 Item, 6 Magic, 7 Summon,
//                  0x18 Limit (others: the slot reels, W-commands' second pick, ...)
//   0xDC3C7C  u8   the party slot choosing
//   0xDBA498 + 0x440 * slot  the slot's battle record: +0x4C 16 commands of 6 bytes (id first,
//                  0xFF empty; column c row r at (c * 4 + r)), +0x21 columns; +0xAC the Limits
//                  (attack - 0x80, 0x7F ends); +0x108 56 spells, +0x2C8 16 summons, +0x348
//                  24 enemy skills, 8 bytes each (attack index first, 0xFF empty; MP cost +1)
//   0xDC20A0 + 0x700 * slot  the slot's cursors, 0x38 bytes each: +0 commands, +0x38 Item,
//                  +0x70 Magic, +0xA8 Summon, +0xE0 E.Skill, +0x118 Limit; in each +0 column,
//                  +4 row (on screen), +8 columns, +0xC rows shown, +0x14 first row shown
//   0x9AC354  320 battle items of 6 bytes: id (u16), count, target flags, restrictions
//                  (bit 1: not usable in battle), -
//   targets:  0xDC3C9C u8 the actor the hand is on (0-2 party, 4-9 enemies), 0xDC3C90 u8 the
//             targeting mode, 0xDC3C60 u16 the actors that can be chosen
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include "common.h"
#include "globals.h"
#include "ff7.h"

extern char *kernel2_sections[20];
extern uint32_t kernel2_section_counter;
extern "C" void ff7_platform_pad_inject(unsigned short buttons);   // src/android

namespace {

constexpr uint32_t k_state = 0x91EF9C, k_slot = 0xDC3C7C;
constexpr uint32_t k_rec = 0xDBA498, k_rec_stride = 0x440;
constexpr uint32_t k_cur = 0xDC20A0, k_cur_stride = 0x700;
constexpr uint32_t k_items = 0x9AC354;
constexpr uint32_t k_tgt_actor = 0xDC3C9C, k_tgt_mode = 0xDC3C90, k_tgt_mask = 0xDC3C60;

template <class T> T rd(uint32_t a) { T v; std::memcpy(&v, (const void *)(uintptr_t)a, sizeof v); return v; }

// FF7 text to JSON-safe ASCII (control bytes dropped)
std::string ff7_text(const char *s, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0xFF) break;
        if (c > 0x5E) continue;
        char a = (char)(c + 0x20);
        if (a == '"' || a == '\\') continue;
        out += a;
    }
    return out;
}

// kernel2 text: 8 command names, 9 attack names (spells, summons 0x38+, E.Skill 0x48+,
// Limits 0x80+), 10.. item, weapon, armor, accessory names
std::string ktext(int sec, unsigned i) {
    if ((uint32_t)sec >= kernel2_section_counter || !kernel2_sections[sec]) return "";
    const char *s = kernel2_sections[sec];
    const uint16_t *off = (const uint16_t *)s;
    if (i >= off[0] / 2u) return "";
    return ff7_text(s + off[i], 40);
}

std::string item_name(unsigned id) {
    if (id < 128) return ktext(10, id);
    if (id < 256) return ktext(11, id - 128);
    if (id < 288) return ktext(12, id - 256);
    if (id < 320) return ktext(13, id - 288);
    return "";
}

// an attack's elements (kernel.bin section 2, 28 bytes each, element mask at +0x18), or 0
unsigned attack_elements(unsigned attack) {
    if (attack >= 128 || !ff7_externals.kernel_1to9_sections) return 0;
    const char *sec = ff7_externals.kernel_1to9_sections[1];
    if (!sec) return 0;
    return rd<uint16_t>((uint32_t)(uintptr_t)(sec + 28 * attack + 0x18));
}

void esc_append(std::string &j, const std::string &s) { j += '"'; j += s; j += '"'; }

struct Cursor { uint32_t col, row, cols, shown, top; };
Cursor cursor(int slot, uint32_t block) {
    const uint32_t b = k_cur + k_cur_stride * (uint32_t)slot + block;
    return { rd<uint32_t>(b), rd<uint32_t>(b + 4), rd<uint32_t>(b + 8), rd<uint32_t>(b + 0xC), rd<uint32_t>(b + 0x14) };
}

// the open list's cursor block and columns
bool list_block(int st, uint32_t *block) {
    switch (st) {
    case 4: *block = 0xE0; return true;    // E.Skill
    case 5: *block = 0x38; return true;    // Item
    case 6: *block = 0x70; return true;    // Magic
    case 7: *block = 0xA8; return true;    // Summon
    case 0x18: *block = 0x118; return true; // Limit
    default: return false;
    }
}

// ---- steering ---------------------------------------------------------------------------
constexpr unsigned short PAD_UP = 0x0001, PAD_DOWN = 0x0002, PAD_LEFT = 0x0004, PAD_RIGHT = 0x0008;
constexpr unsigned short PAD_OK = 0x2000, PAD_CANCEL = 0x1000;
constexpr int k_hold = 4, k_gap = 7, k_max_steps = 60;   // as companion_render.cpp's tested steering

enum Goal { G_NONE, G_CMD, G_CHANGE, G_DEFEND, G_LIST, G_TARGET, G_BACK };
struct Steer {
    Goal goal = G_NONE;
    int a = 0, b = 0;          // G_CMD: column, row; G_LIST: index; G_TARGET: actor
    int state = 0;             // the window the goal is in (G_LIST)
    int phase = 0, timer = 0, steps = 0;
    bool final_press = false;
    int target_side_tries = 0, target_last = -1, target_loop = 0, same = 0, turns = 0;
    unsigned short dir = 0;
} g;

void press(unsigned short b, bool fin) { ff7_platform_pad_inject(b); g.phase = 1; g.timer = k_hold; g.final_press = fin; }

}  // namespace

// From CompanionView (any thread): kind 1 command (a column, b row), 2 Change, 3 Defend,
// 4 list entry (a index, b the window it was tapped in), 5 target (a actor), 6 Back.
extern "C" void ff7_bm_tap(int kind, int a, int b) {
    Steer s;
    s.goal = (Goal)kind; s.a = a; s.b = b; s.state = b;
    g = s;
}

// The menu for the panels' snapshot (companion.cpp): "bm":{...}, or nothing outside a menu.
std::string ff7_bm_json() {
    struct game_mode *m = getmode_cached();
    if (!m || m->driver_mode != MODE_BATTLE) return "";
    const int st = rd<int16_t>(k_state);
    const int slot = rd<uint8_t>(k_slot);
    std::string j = "\"bm\":{";
    char b[256];
    snprintf(b, sizeof b, "\"st\":%d,\"who\":%d", st, slot < 3 ? slot : -1);
    j += b;
    // the battle's Limit gauges as drawn (the record's +0x1B; the savemap's is the last battle's)
    // and the party's "Limit ready" bits (0x9A889E, set by 0x4375CE: 1 << slot)
    snprintf(b, sizeof b, ",\"lim\":[%u,%u,%u],\"ready\":%u", rd<uint8_t>(k_rec + 0x1B), rd<uint8_t>(k_rec + k_rec_stride + 0x1B),
             rd<uint8_t>(k_rec + 2 * k_rec_stride + 0x1B), rd<uint16_t>(0x9A889E) & 7u);
    j += b;
    if (st < 0 || slot >= 3) return j + "},";
    const uint32_t rec = k_rec + k_rec_stride * (uint32_t)slot;
    // the commands, column by column (4 rows each)
    const Cursor cc = cursor(slot, 0);
    snprintf(b, sizeof b, ",\"cc\":[%u,%u],\"cmds\":[", cc.col, cc.row);
    j += b;
    bool first = true;
    for (int i = 0; i < 16; i++) {
        const uint8_t id = rd<uint8_t>(rec + 0x4C + 6 * i);
        if (id == 0xFF) continue;
        snprintf(b, sizeof b, "%s{\"id\":%u,\"c\":%d,\"r\":%d,\"n\":", first ? "" : ",", id, i / 4, i % 4);
        j += b;
        esc_append(j, ktext(8, id));
        j += "}";
        first = false;
    }
    j += "]";
    uint32_t block;
    if (list_block(st, &block)) {
        const Cursor lc = cursor(slot, block);
        snprintf(b, sizeof b, ",\"list\":{\"cols\":%u,\"col\":%u,\"row\":%u,\"top\":%u,\"shown\":%u,\"items\":[",
                 lc.cols ? lc.cols : 1, lc.col, lc.row, lc.top, lc.shown);
        j += b;
        const int mp = ff7_externals.battle_context ? ff7_externals.battle_context->actor_vars[slot].currentMP : 0;
        auto entry = [&](bool sep, const std::string &name, const char *cost, bool grey, unsigned elem) {
            snprintf(b, sizeof b, "%s{\"n\":", sep ? "," : "");
            j += b;
            esc_append(j, name);
            snprintf(b, sizeof b, ",\"c\":\"%s\",\"g\":%d,\"e\":%u}", cost, grey ? 1 : 0, elem);
            j += b;
        };
        if (st == 5) {                        // Item: the battle inventory, in order
            int last = -1;
            for (int i = 0; i < 320; i++) if (rd<uint16_t>(k_items + 6 * i) != 0xFFFF) last = i;
            for (int i = 0; i <= last; i++) {
                const uint32_t e = k_items + 6 * i;
                const uint16_t id = rd<uint16_t>(e);
                char cnt[16] = "";
                if (id != 0xFFFF) snprintf(cnt, sizeof cnt, "%u", (unsigned)rd<uint8_t>(e + 2));
                entry(i > 0, id == 0xFFFF ? "" : item_name(id), cnt, id == 0xFFFF || (rd<uint8_t>(e + 4) & 2), 0);
            }
        } else if (st == 0x18) {              // Limit
            for (int i = 0; i < 8; i++) {
                const uint8_t l = rd<uint8_t>(rec + 0xAC + i);
                if (l == 0x7F || l == 0xFF) break;
                entry(i > 0, ktext(9, 0x80u + l), "", false, 0);
            }
        } else {                              // Magic, Summon, E.Skill: fixed places
            const uint32_t base = st == 6 ? 0x108 : st == 7 ? 0x2C8 : 0x348;
            const int n = st == 6 ? 56 : st == 7 ? 16 : 24;
            const unsigned first_attack = st == 6 ? 0 : st == 7 ? 0x38 : 0x48;
            for (int i = 0; i < n; i++) {
                const uint32_t e = rec + base + 8 * i;
                const uint8_t idx = rd<uint8_t>(e);
                if (idx == 0xFF) { entry(i > 0, "", "", true, 0); continue; }
                const unsigned cost = rd<uint8_t>(e + 1);
                char c[16];
                snprintf(c, sizeof c, "%u", cost);
                entry(i > 0, ktext(9, first_attack + idx), c, (int)cost > mp, attack_elements(first_attack + idx));
            }
        }
        j += "]}";
    }
    if (st == 0) {
        snprintf(b, sizeof b, ",\"tgt\":{\"cur\":%u,\"mode\":%u,\"mask\":%u}", rd<uint8_t>(k_tgt_actor), rd<uint8_t>(k_tgt_mode),
                 rd<uint16_t>(k_tgt_mask));
        j += b;
    }
    if (g.goal != G_NONE) j += ",\"busy\":1";
    return j + "},";
}

// Once per frame on the game thread (companion.cpp): one step toward the tapped goal.
extern "C" void ff7_bm_tick() {
    Steer &s = g;
    if (s.goal == G_NONE) return;
    if (s.phase == 1) {                       // holding a button
        if (--s.timer > 0) return;
        ff7_platform_pad_inject(0);
        if (s.final_press) { s.goal = G_NONE; return; }
        s.phase = 2; s.timer = k_gap;
        return;
    }
    if (s.phase == 2 && --s.timer > 0) return;
    s.phase = 0;
    struct game_mode *m = getmode_cached();
    if (!m || m->driver_mode != MODE_BATTLE || ++s.steps > k_max_steps) { s.goal = G_NONE; return; }
    const int st = rd<int16_t>(k_state);
    const int slot = rd<uint8_t>(k_slot);
    if (s.goal == G_BACK) { press(PAD_CANCEL, true); return; }
    if (st < 0 || slot >= 3) { s.goal = G_NONE; return; }
    switch (s.goal) {
    case G_CMD: {
        if (st != 1) { s.goal = G_NONE; return; }
        const Cursor c = cursor(slot, 0);
        if ((int)c.col < s.a) { press(PAD_RIGHT, false); return; }
        if ((int)c.col > s.a) { press(PAD_LEFT, false); return; }
        if ((int)c.row < s.b) { press(PAD_DOWN, false); return; }
        if ((int)c.row > s.b) { press(PAD_UP, false); return; }
        press(PAD_OK, true);
        return;
    }
    case G_CHANGE: case G_DEFEND: {
        const int want = s.goal == G_CHANGE ? 2 : 3;
        if (st == want) { press(PAD_OK, true); return; }
        if (st != 1 && st != 2 && st != 3) { s.goal = G_NONE; return; }
        // Change is past the first column's left, Defend past the last column's right
        press(s.goal == G_CHANGE ? PAD_LEFT : PAD_RIGHT, false);
        return;
    }
    case G_LIST: {
        uint32_t block;
        if (st != s.state || !list_block(st, &block)) { s.goal = G_NONE; return; }
        const Cursor c = cursor(slot, block);
        const int cols = c.cols ? (int)c.cols : 1;
        const int want_row = s.a / cols, want_col = s.a % cols;
        const int row = (int)(c.top + c.row);
        if (row < want_row) { press(PAD_DOWN, false); return; }
        if (row > want_row) { press(PAD_UP, false); return; }
        if ((int)c.col < want_col) { press(PAD_RIGHT, false); return; }
        if ((int)c.col > want_col) { press(PAD_LEFT, false); return; }
        press(PAD_OK, true);
        return;
    }
    case G_TARGET: {
        // The hand moves by where the actors stand (Up/Down within a side, stopping at the ends;
        // Right to the other side), and the game ignores presses while an attack plays. So every
        // step is measured: a press that changed nothing is tried once more, then the other way.
        if (st != 0) { s.goal = G_NONE; return; }
        const int cur = rd<uint8_t>(k_tgt_actor);
        if (cur == s.a) { press(PAD_OK, true); return; }
        const bool want_party = s.a < 4, on_party = cur < 4;
        if (want_party != on_party) {
            if (++s.target_side_tries > 6) { s.goal = G_NONE; return; }
            s.target_last = -1;
            press(PAD_RIGHT, false);
            return;
        }
        if (s.dir == 0) s.dir = s.a > cur ? PAD_DOWN : PAD_UP;
        if (cur == s.target_last) {                    // the last press did nothing
            if (++s.same > 1) {                        // twice: the end of the line, turn round
                s.same = 0;
                s.dir = s.dir == PAD_DOWN ? PAD_UP : PAD_DOWN;
                if (++s.turns > 3) { s.goal = G_NONE; return; }
            }
        } else s.same = 0;
        s.target_last = cur;
        if (++s.target_loop > 24) { s.goal = G_NONE; return; }
        press(s.dir, false);
        return;
    }
    default:
        s.goal = G_NONE;
    }
}
