// FF7_IOS_BASED_MEMORY: guest addresses go through G2H (tools/based_memory_port.py)
extern "C" {
#include "recomp_types.h"
}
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
//                  +4 row (on screen), +8 columns, +0xC rows shown, +0x14 first row shown,
//                  +0x1C rows in all, +0x24 the scroll's pixel offset, +0x30 a scroll playing
//                  (1 up, 2 down; OK waits for 0). The menus' one cursor routine (0x6F4DB2)
//                  moves only these, and OK reads them as they are: the entry is
//                  (first row + row) * columns + column (Magic, 0x6D9C37); commands col, row.
//   0x9AC354  320 battle items of 6 bytes: id (u16), count, target flags, restrictions
//                  (bit 1: not usable in battle), -
//   targets:  0xDC3C9C u8 the actor the hand is on (0-2 party, 4-9 enemies), 0xDC3C90 u8 the
//             targeting mode, 0xDC3C60 u16 the actors that can be chosen. The hand itself is
//             0xDC3C94 (where the set-up, 0x6E5DC0, starts it) and 0xDC3C98 (what the game's
//             moves change, 0x6E6913-0x6E6AF6), each copied to 0xDC3C9C; a move writes nothing
//             else. Modes 0-2 are one target: 0 anyone, 1 the party only, 2 the enemies only
//             (Limits); with 4 it is several: 4 everyone, 5 the party, 6 the enemies.
//             0xDC3C84 is the action's target flags: 8 L1 / R1 switch one / all, 0x10 the hand
//             keeps to its side, 0x40 it stays where it is. (As FF7Recomp for Android sets the
//             hand for its D-pad.)
//   the other windows: 0x1A Cait Sith's slots and 0x1B Tifa's reels (opened by the Limit command,
//             0x6D9721), 0x13 a manipulated enemy's attacks (0x6D8DC6; k_slot keeps the last member)
//   0x7C2AD0  16 bytes, the members whose ATB is full in the order they get the menu (0xFF ends),
//             the one choosing first. Triangle (0x6DB1DB) moves the first to the end (0x43758A:
//             0x437481 takes it out, 0x437420 adds it back) and closes the menu; the next one in
//             line gets it (0x6D8D72).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "common.h"
#include "globals.h"
#include "ff7.h"
#include "log.h"
#include "ff7_text_utf8.h"
#include "ff7_savestate.h"

extern char *kernel2_sections[20];
extern uint32_t kernel2_section_counter;
extern "C" void ff7_platform_pad_inject(unsigned short buttons);   // src/android
extern "C" { int ff7_booster_auto = 0; }   // auto battle on (boosters.cpp switches it; off at each start)
extern "C" { int ff7_booster_stance = 0; } // ... and how it fights (auto_stance.h): 0 attack only, 1 aggressive, 2 balanced, 3 defensive, 4 auto
extern "C" { int ff7_booster_items = 1; }      // ... when it may use items (auto_items.h): 0 never, 1 against bosses and mini-bosses, 2 in any fight
extern "C" { int ff7_booster_items_keep = 3; } // ... and how many of each it leaves
extern "C" { int ff7_booster_stance_of[9] = { -1, -1, -1, -1, -1, -1, -1, -1, -1 }; } // ... a character's own (0 Cloud .. 8 Cid); -1: the party's

namespace {

constexpr uint32_t k_state = 0x91EF9C, k_slot = 0xDC3C7C;
constexpr uint32_t k_rec = 0xDBA498, k_rec_stride = 0x440;
constexpr uint32_t k_cur = 0xDC20A0, k_cur_stride = 0x700;
constexpr uint32_t k_items = 0x9AC354;
constexpr uint32_t k_ready = 0x7C2AD0;   // the ready line, 16 bytes
// The actions waiting to be carried out, 8 bytes each: priority (0xFF: none), order, actor (0xFF: called
// off), command, attack, targets. A member's chosen action (0x432AA2; priority 5 a Limit, 6 any other)
// goes to a ring of 16, from there to the queue of 64 (0x43258A), and leaves it as it starts (0x4358A8),
// or for the member's own place while they can't move (0x435A05). Counterattacks have other priorities.
constexpr uint32_t k_queue = 0x9A988C, k_parked = 0x9A9A8C, k_ring = 0x9AE188, k_ring_in = 0x9AE178, k_ring_out = 0x9AE184;
constexpr uint32_t k_tgt_actor = 0xDC3C9C, k_tgt_mode = 0xDC3C90, k_tgt_mask = 0xDC3C60;
constexpr uint32_t k_layout = 0x9A8762, k_groups = 0x9A88AA, k_tgt_group = 0xDC3C58;   // where the sides stand
constexpr uint32_t k_tgt_start = 0xDC3C94, k_tgt_index = 0xDC3C98, k_tgt_flags = 0xDC3C84;

template <class T> T rd(uint32_t a) { T v; std::memcpy(&v, (const void *)G2H(a), sizeof v); return v; }
template <class T> void wr(uint32_t a, T v) { std::memcpy((void *)G2H(a), &v, sizeof v); }

// FF7 text to JSON-safe UTF-8 (accented letters kept, #111; control bytes dropped)
std::string ff7_text(const char *s, size_t n) { return ff7text::to_utf8(s, n); }

// kernel2 text: 8 command names, 9 attack names (spells, summons 0x38+, E.Skill 0x48+,
// Limits 0x80+), 10.. item, weapon, armor, accessory names
std::string ktext(int sec, unsigned i) {
    if ((uint32_t)sec >= kernel2_section_counter || !kernel2_sections[sec]) return "";
    const char *s = kernel2_sections[sec];
    const uint16_t *off = (const uint16_t *)s;
    if (i >= off[0] / 2u) return "";
    return ff7_text(s + off[i], 40);
}

// a Limit's name: kernel2 starts these with a glyph the game draws as an icon (the font's 0xA0,
// "¿" in UTF-8), sometimes after a space or a control code; the list shows the name alone
std::string limit_name(unsigned attack) {
    std::string n = ktext(9, attack);
    for (;;) {
        if (!n.empty() && n[0] == ' ') { n.erase(0, 1); continue; }
        if (n.compare(0, 2, "\xC2\xBF") == 0) { n.erase(0, 2); continue; }   // "¿"
        break;
    }
    return n;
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

// A Limit of the open list the character has learned. The record lists every Limit of the current
// level; the game shows only the learned ones (the character's learned_limit_break: 3 bits a
// level, the level's Limits in order).
bool limit_learned(int slot, int i) {
    if (!ff7_externals.savemap) return true;
    const unsigned id = (unsigned char)ff7_externals.savemap->party_members[slot];
    if (id >= 9) return true;
    const savemap_char &c = ff7_externals.savemap->chars[id];
    const unsigned learned = c.learned_limit_break, lvl = (unsigned char)c.current_limit_level;
    return lvl < 1 || lvl > 4 || i > 2 || (learned & (1u << ((lvl - 1) * 3 + i)));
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
constexpr unsigned short PAD_OK = 0x2000, PAD_CANCEL = 0x1000, PAD_TRIANGLE = 0x8000, PAD_R1 = 0x0200;
// A press is held up to k_hold frames, then released for k_gap before the next step. As soon as
// the press shows (the window, the slot, a cursor or the hand moved) it is let go, and the gap
// is only k_gap_moved: the release the game needs to see the next press as new. So a step takes
// about 3 frames when the game takes it straight away, and 11 when it doesn't.
constexpr int k_hold = 4, k_gap = 7, k_gap_moved = 2, k_max_steps = 90;   // ~16 s at most
// The game ignores presses while an attack plays, so the last press (OK or Cancel) is checked:
// it is done once the window changes; if it hasn't k_settle frames later it is pressed again,
// for about 4 seconds.
constexpr int k_settle = 20, k_final_tries = 12;

enum Goal { G_NONE, G_CMD, G_CHANGE, G_DEFEND, G_LIST, G_TARGET, G_BACK, G_SWITCH = 8, G_CONFIRM = 9,
            G_REEL = 100 };        // auto battle's own: OK once
struct Steer {
    Goal goal = G_NONE;
    int a = 0, b = 0;          // G_CMD: column, row; G_LIST: index; G_TARGET: actor
    int state = 0;             // the window the goal is in (G_LIST)
    int phase = 0, timer = 0, steps = 0;
    bool final_press = false;
    int slot0 = -1;            // whose turn the tap was for; another's turn ends it
    int fin_st = 0, fin_slot = 0, fin_tries = 0;
    int pend_from = -1, pend_dir = -1, target_presses = 0;   // G_TARGET: the press awaiting its result
    bool forgot = false;       // G_TARGET: the dead ends were forgotten once
    bool jumped = false;       // G_TARGET: the hand was put on the target directly
    int toggles = 0;           // G_TARGET: R1 presses from all to one
    uint32_t sig = 0;          // the menu as it was when the held press began
    bool moved = false;        // the held press showed before its hold ran out
    bool by_auto = false;      // auto battle's move, not a tap
} g;                           // game thread only

// Taps come from the app's thread: the newest waits here until the game thread takes it.
std::mutex g_tap_lock;
Steer g_tap;
bool g_tap_new;

bool g_held;                   // a button of press() is down for the game
int g_up = 1000;               // frames since it was let go

// What each press of each direction did from each actor (-1: not tried yet), learned as the hand
// moves and kept while the same actors can be chosen (the hand skips the others, so a fallen
// enemy, a part that appears, or an action for the other side changes the moves); a move that
// turns out different is relearned on the spot.
struct HandMap {
    int8_t edge[10][4];
    uint8_t nothing[10][4];
    bool used = false;
    unsigned mask = 0;         // the actors that could be chosen when it was learned
    void clear() { std::memset(edge, -1, sizeof edge); std::memset(nothing, 0, sizeof nothing); used = false; mask = 0; }
    HandMap() { clear(); }
} g_hand;

// what a press can change: the window, whose turn, the cursors of the commands and of the open
// list, and the target hand
uint32_t menu_sig() {
    const int st = rd<int16_t>(k_state);
    const int slot = rd<uint8_t>(k_slot);
    uint32_t h = (uint32_t)(uint16_t)st * 31u + (uint32_t)slot;
    if (st >= 0 && slot < 3) {
        const uint32_t b = k_cur + k_cur_stride * (uint32_t)slot;
        auto mix = [&](uint32_t v) { h = h * 16777619u ^ v; };
        mix(rd<uint32_t>(b)); mix(rd<uint32_t>(b + 4));
        uint32_t block;
        if (list_block(st, &block)) { mix(rd<uint32_t>(b + block)); mix(rd<uint32_t>(b + block + 4)); mix(rd<uint32_t>(b + block + 0x14)); }
        if (st == 0) mix(rd<uint8_t>(k_tgt_actor));
    }
    return h;
}

void press(unsigned short b, bool fin) {
    ff7_platform_pad_inject(b); g_held = true; g.phase = 1; g.timer = k_hold; g.final_press = fin;
    g.sig = menu_sig(); g.moved = false;
    if (fin) { g.fin_st = rd<int16_t>(k_state); g.fin_slot = rd<uint8_t>(k_slot); }
}

void release() {
    ff7_platform_pad_inject(0); g_held = false; g_up = 0;
}

// A new goal takes over. One tapped while a button of the old one was down left that button held
// for good: the hand ran by itself through the rest of the battle, the rewards screen and the
// field. It is let go here, and the game sees it up before the next press.
void set_goal(Steer s) {
    if (g_held) { release(); s.phase = 2; s.timer = k_gap; }
    else if (g_up < k_gap_moved) { s.phase = 2; s.timer = k_gap_moved - g_up + 1; }
    g = s;
}

// Put a cursor block straight on a column and row: row is on screen (the commands), or
// list_row is a row of the whole list, scrolled into view as little as it takes. Not while a
// scroll plays (OK waits for it anyway) or with a row that isn't there. Sets g.jumped.
bool jump_cursor(int slot, uint32_t block, int col, int row, int list_row) {
    const uint32_t b = k_cur + k_cur_stride * (uint32_t)slot + block;
    if (rd<uint32_t>(b + 0x30) != 0) return false;
    uint32_t top = rd<uint32_t>(b + 0x14);
    if (list_row >= 0) {
        const int shown = (int)rd<uint32_t>(b + 0xC), all = (int)rd<uint32_t>(b + 0x1C);
        const int cols = (int)rd<uint32_t>(b + 8);
        if (shown <= 0 || shown > 16 || list_row >= all || cols <= 0 || col >= cols) return false;
        int t = (int)top;
        if (list_row < t) t = list_row;
        else if (list_row >= t + shown) t = list_row - shown + 1;
        t = std::max(0, std::min(t, std::max(0, all - shown)));
        top = (uint32_t)t;
        row = list_row - t;
        if (row < 0 || row >= shown) return false;
    }
    g.jumped = true;
    wr<uint32_t>(b, (uint32_t)col);
    wr<uint32_t>(b + 4, (uint32_t)row);
    wr<uint32_t>(b + 0x14, top);
    wr<uint32_t>(b + 0x24, 0);
    ffnx_info("battle menu: cursor %X to column %d, row %d (first row %u) directly\n", block, col, row, top);
    return true;
}

// ---- Auto battle ------------------------------------------------------------------------
// While it is on, whoever's command menu opens attacks by itself: the menu's first command (Attack,
// or what a materia put in its place) on an enemy; with the Limit gauge full the game has Limit
// there, and the last learned one of the list is used. It sets the goals a tap sets, so it is the
// game's own menu that is used. The player comes first: any button, stick or tap ends its move, it
// waits k_auto_wait_ms after the last one, and it never touches a choice it didn't start.
// With a stance (auto_stance.h) a turn may go to a spell or an Ether instead: a Plan, made when the
// commands open, checked again in its list and on its target, and given up (back to the commands,
// after k_auto_plans of them the plain attack) when it can't be done any more.
// It aims at an enemy the attack gets to, the one nearest to falling (auto_damage.h); with nobody in reach it casts, or defends (auto_stance.h).
constexpr long long k_auto_wait_ms = 3000;
constexpr int k_auto_delay = 6;                // frames between two of its moves: the windows open and close
constexpr int k_auto_reel = 20;                // ... and between two reels
std::atomic<long long> g_player_ms{ -1000000 };
int g_auto_own = -1;                           // the party slot whose command it chose, until the turn is over
bool g_auto_limit;                             // ... and that command was Limit
int g_auto_limit_pick;                         // ... and which one of its list
int g_auto_timer, g_auto_closed;
constexpr int k_auto_plans = 2, k_auto_steps = 6, k_auto_stale = 60;
constexpr long long k_sent_ms = 60000;         // a chosen action has happened by then, whatever is seen of it
constexpr long long k_land_ms = 4000;          // ... and this long after its MP was paid
constexpr long long k_auto_lent_ms = 10000;    // a list of its own the player took over and left: back to the commands
int g_auto_turn = -1, g_auto_tries, g_auto_waited;   // whose turn it is, the plans made for it, frames waited for the menu
int g_auto_lent = -1, g_auto_lent_list;        // the slot whose list or targets the player took over from a plan, and the list

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool player_busy() { return now_ms() - g_player_ms.load() < k_auto_wait_ms; }

// Tifa's and Cait Sith's Limits are made up by their reels: no one name.
bool reels(int slot) {
    const int c = ff7_externals.savemap ? (unsigned char)ff7_externals.savemap->party_members[slot] : -1;
    return c == 2 || c == 6;
}

// ---- the actions that wait ----
// What each member is going to do, whoever chose it (the player or auto battle), for the panels ("pick"
// in the snapshot): read where the game keeps it, from the OK until the action starts or is called off.
constexpr long long k_pick_ms = 2000;          // one that starts at once is told this long, to be read
struct Action {
    uint8_t command = 0xFF;
    uint16_t attack = 0, targets = 0;          // the entry in its own list (0x38 + it for a summon, ...) or the item; a bit an actor
    bool operator==(const Action &) const = default;
};
struct Pick { Action a; long long at = 0; bool told = false; std::string why; } g_picks[3];
std::string g_why[3];                          // why auto battle makes the choice it is making for a member; empty: no reason told
int g_ring_seen = -1;                          // the ring up to here has been looked at (-1: not in this battle yet)

void picks_reset() { for (Pick &p : g_picks) p = Pick{}; g_ring_seen = -1; }
// Is this entry a member's chosen action (their counterattacks have other priorities)?
bool chosen_by(uint32_t e, int slot) {
    return (rd<uint8_t>(e) == 5 || rd<uint8_t>(e) == 6) && rd<uint8_t>(e + 2) == slot && rd<uint8_t>(e + 3) != 0xFF;
}
Action action_at(uint32_t e) { return { rd<uint8_t>(e + 3), rd<uint16_t>(e + 4), rd<uint16_t>(e + 6) }; }
// The member's actions that have not started, first to last (W-Magic and its kind: two).
int actions_waiting(int slot, Action *out, int most) {
    int n = 0;
    if (chosen_by(k_parked + 8 * (uint32_t)slot, slot)) out[n++] = action_at(k_parked + 8 * (uint32_t)slot);
    uint32_t in_queue[64];
    int q = 0;
    for (uint32_t i = 0; i < 64; i++) if (chosen_by(k_queue + 8 * i, slot)) in_queue[q++] = k_queue + 8 * i;
    std::sort(in_queue, in_queue + q, [](uint32_t a, uint32_t b) {
        if (rd<uint8_t>(a) != rd<uint8_t>(b)) return rd<uint8_t>(a) < rd<uint8_t>(b);
        return (int8_t)(rd<uint8_t>(a + 1) - rd<uint8_t>(b + 1)) < 0;   // the order runs on past 255 to 0
    });
    for (int i = 0; i < q && n < most; i++) out[n++] = action_at(in_queue[i]);
    for (uint32_t i = rd<uint32_t>(k_ring_out) & 15, end = rd<uint32_t>(k_ring_in) & 15; i != end && n < most; i = (i + 1) & 15)
        if (chosen_by(k_ring + 8 * i, slot)) out[n++] = action_at(k_ring + 8 * i);
    return n;
}
void picks_tick(bool battle) {
    if (!battle) { picks_reset(); return; }
    // every chosen action goes through the ring; one that has left it and started already is still in its place there
    const int in = (int)(rd<uint32_t>(k_ring_in) & 15);
    Action fresh[3];
    if (g_ring_seen >= 0)
        for (int i = g_ring_seen; i != in; i = (i + 1) & 15)
            for (int s = 0; s < 3; s++) if (fresh[s].command == 0xFF && chosen_by(k_ring + 8 * (uint32_t)i, s)) fresh[s] = action_at(k_ring + 8 * (uint32_t)i);
    g_ring_seen = in;
    const long long now = now_ms();
    for (int s = 0; s < 3; s++) {
        Pick &p = g_picks[s];
        if (ff7_externals.battle_context && ff7_externals.battle_context->actor_vars[s].currentHP <= 0) { p = Pick{}; continue; }
        Action w[4];
        const int n = actions_waiting(s, w, 4);
        const bool waits = p.told && std::find(w, w + n, p.a) != w + n;
        if (waits) continue;
        const Action next = fresh[s].command != 0xFF ? fresh[s] : n && (!p.told || now - p.at >= k_pick_ms) ? w[0] : Action{};
        if (next.command != 0xFF) {
            p = Pick{ next, now, true };
            // auto battle's reason, not for one the player has a hand in, nor for what a confused or
            // berserk member does unasked (0x434859 puts that in the ring the same way)
            if (fresh[s].command != 0xFF) {
                const bool themselves = ff7_externals.battle_context && (ff7_externals.battle_context->actor_vars[s].statusMask & (1u << 6 | 1u << 23));
                if (!player_busy() && !themselves) p.why.swap(g_why[s]);
                g_why[s].clear();
            }
        }
        else if (p.told && now - p.at >= k_pick_ms) p = Pick{};
    }
}
// Its name, as the menus have it.
std::string action_name(int slot, const Action &a) {
    switch (a.command) {
    case 0x02: case 0x15: return ktext(9, a.attack);                       // Magic, W-Magic
    case 0x03: case 0x16: return ktext(9, 0x38u + a.attack);               // Summon, W-Summon
    case 0x0D: return ktext(9, 0x48u + a.attack);
    case 0x04: case 0x08: case 0x17: return item_name(a.attack);           // Item, Throw, W-Item
    case 0x20: return ktext(8, 0x0B);                                      // a manipulated enemy's attack
    case 0x14: return reels(slot) ? ktext(8, 0x14) : limit_name(0x80u + a.attack);
    default: return a.command < 0x20 ? ktext(8, a.command) : "";
    }
}
// Whom it is for: an actor, -1 the party, -2 the enemies, -3 everyone, -4 not known (or nobody to name).
int action_target(int slot, const Action &a) {
    const unsigned t = a.targets & 0x3F7u;
    if (!t || a.command == 0x0C || a.command == 0x12 || a.command == 0x13) return -4;   // Mime, Change, Defend
    if (!(t & (t - 1))) { int i = 0; while (!(t >> i & 1u)) i++; return i; }
    if (a.command == 0x14 && reels(slot)) return -4;
    return !(t & 0x3F0) ? -1 : !(t & 7) ? -2 : -3;
}

#include "auto_stance.h"
#include "auto_roles.h"
Plan g_plan;                                   // this turn's, while it is being carried out
int g_plan_stance = -1;                        // ... and the stance set when it was made
long long g_loaded_ms = 0;                     // when a state was loaded or auto battle switched on, until the commands are open again

void auto_forget() {
    g_auto_own = g_auto_turn = g_auto_lent = -1;
    g_plan = Plan{};
}
void auto_reset() {
    for (std::string &w : g_why) w.clear();
    auto_forget();
    for (int i = 0; i < 3; i++) { g_sent[i] = Sent{}; g_guarded[i] = false; }
    g_roles = Roles{};
}
// The player touched something while a plan's spell or item was being chosen: what they choose now is
// theirs (it may be another spell, or another target), until the commands are open again.
void auto_hand_over(int st, int slot) {
    if (slot >= 3 || g_auto_own != slot || g_plan.kind == Plan::NONE || (st != 0 && st != g_plan.window)) return;
    g_auto_own = -1;
    g_auto_lent = slot; g_auto_lent_list = g_plan.window;
    g_plan = Plan{};
    sent_undo(slot);
}
// The game has not brought these entries up to date yet; not for ever, should a mod never do it.
bool auto_wait_for(int slot, unsigned bit) { return stale(slot, bit) && ++g_auto_waited < k_auto_stale; }

// The plan's next step in the window that is open (its list, or the targets).
Steer plan_step(int st, int slot) {
    Steer s;
    s.by_auto = true;
    if (!g_plan.cancel) {
        if (++g_plan.steps > k_auto_steps || !plan_target_ok(g_plan)) g_plan.cancel = true;
        else if (st != 0) {
            // one given back to the list, or stolen from it, can leave another place
            if (g_plan.window == k_win_item) if (const int at_now = stock_of(g_plan.id).index; at_now >= 0) g_plan.index = at_now;
            g_plan.cancel = !plan_entry_ok(slot, g_plan);
        }
    }
    if (!g_plan.cancel && st != 0) { s.goal = G_LIST; s.a = g_plan.index; s.state = st; return s; }
    if (!g_plan.cancel) {
        const unsigned mode = rd<uint8_t>(k_tgt_mode), mask = rd<uint16_t>(k_tgt_mask), flags = rd<uint16_t>(k_tgt_flags);
        const bool enemies = g_plan.kind == Plan::OFFENSE;
        const unsigned side = enemies ? 2 : 1;
        int to = g_plan.target;
        if (enemies && g_plan.all && !(mask >> to & 1u)) {   // it fell; for one enemy: a new plan (the next may absorb it)
            to = -1;
            for (int a = 4; a < 10 && to < 0; a++) if (mask >> a & 1u) to = a;
        }
        if (to < 0 || !(mask >> to & 1u) || ((mode & 3) ? (mode & 3) != side : (mode & 4) != 0)) g_plan.cancel = true;
        else {
            const bool several = mode & 4;
            if (several && (g_plan.all || !(flags & 8))) s.goal = G_CONFIRM;
            else { s.goal = G_TARGET; s.a = to; }
            Sent &o = g_sent[slot];            // the others count on it from here
            const bool guarded = o.plan.kind == Plan::NONE ? g_guarded[slot] : o.guarded;   // again, when OK wasn't taken
            o = Sent{};
            o.guarded = guarded;
            o.plan = g_plan; o.until = now_ms() + k_sent_ms; o.mp = actor(slot).currentMP;
            for (int i = 0; i < 3; i++) o.hp[i] = actor(i).currentHP;
            if (!several) o.plan.members &= 1u << to;
            if (o.plan.window == k_win_item) o.plan.members = 0;   // counted from the line of actions (ally())
            g_guarded[slot] = g_plan.kind == Plan::SUPPORT;
            return s;
        }
    }
    s.goal = G_BACK;
    return s;
}

// The Attack or Limit being aimed gets to, or hurts, nobody any more: the last one it could fell meanwhile.
bool aim_is_lost(int slot) {
    return g_auto_limit ? g_auto_limit_pick < 3 && !limit_usable(slot, g_auto_limit_pick) : first_is_lost(slot, first_command(slot));
}

// Its move must not go on: switched off, the player took over, the battle ended, the enemy it was
// going to can't be chosen any more (it fell), or the one to heal fell (or the fallen one is up again)
// while the game took no presses.
bool auto_stop(bool battle) {
    if (!ff7_booster_auto || !battle || player_busy()) return true;
    const int slot = rd<uint8_t>(k_slot);
    if (g_auto_own == slot && g_plan_stance != stance_of(slot) && g.goal != G_BACK && g.goal != G_REEL) return true;
    if ((g.goal != G_TARGET && g.goal != G_CONFIRM) || rd<int16_t>(k_state) != 0) return false;
    if (g.goal == G_TARGET && (!(rd<uint16_t>(k_tgt_mask) >> g.a & 1u) || (g.a >= 4 && g.a < 10 && ff7_externals.battle_context && actor(g.a).currentHP <= 0))) return true;
    return g_auto_own == slot && (g_plan.kind != Plan::NONE ? !plan_target_ok(g_plan) : aim_is_lost(slot));
}

void auto_tick(bool battle) {
    if (!ff7_booster_auto || !battle) { auto_reset(); g_loaded_ms = now_ms(); return; }   // switched on: a window that is open is as a loaded state's
    sent_update();
    roles_tick();
    const int st = rd<int16_t>(k_state), slot = rd<uint8_t>(k_slot);
    // nobody choosing; not at once, a window may close for a few frames before the next opens (the reels)
    if (st < 0 || slot >= 3) { g_auto_lent = -1; if (++g_auto_closed > 10) auto_forget(); return; }
    g_auto_closed = 0;
    // a window its own choices never open (a manipulated enemy's attacks, a list): what follows is the player's
    const bool own_list = g_auto_own == slot && g_plan.kind != Plan::NONE && st == g_plan.window;
    if (st >= 4 && st != 0x18 && st != 0x1A && st != 0x1B && !own_list) g_auto_own = -1;
    if (st != 0 && st != g_auto_lent_list) g_auto_lent = -1;   // the commands again, or a window no plan opened
    if (player_busy()) {
        auto_hand_over(st, slot);
        g_why[slot].clear();
        if (g_sent[slot].plan.kind != Plan::NONE && !g_sent[slot].plan.window && g_auto_turn == slot) sent_undo(slot);   // a Limit's
    }
    if (g.goal != G_NONE) return;
    const bool commands = st >= 1 && st <= 3;  // the command menu (2, 3: the hand on Change, Defend)
    if (commands || g_player_ms.load() > g_loaded_ms) g_loaded_ms = 0;
    // the reels of a loaded state: they have to be stopped, whoever started them
    if (g_loaded_ms && (st == 0x1A || st == 0x1B) && now_ms() - g_loaded_ms >= k_auto_wait_ms) { g_auto_own = slot; g_plan_stance = stance_of(slot); }
    if (commands) {                            // the turn is open (again): what comes next is the player's until it chooses
        g_auto_own = -1;
        g_plan = Plan{};
        if (g_auto_turn == slot) sent_undo(slot); else g_sent[slot] = Sent{};
        if (g_auto_turn != slot) { g_auto_turn = slot; g_auto_tries = g_auto_waited = 0; }
        else if (g_plan_stance != stance_of(slot)) g_auto_tries = 0;
    }
    if (player_busy()) { g_auto_timer = k_auto_delay; g_auto_tries = 0; return; }
    // already down, with the blow still to be seen: the game is about to close their window
    if (in_party(slot) && actor(slot).currentHP <= 0) return;
    if (--g_auto_timer > 0) return;
    g_auto_timer = k_auto_delay;
    Steer s;
    s.by_auto = true;
    if (commands) {
        const uint32_t cmds = k_rec + k_rec_stride * (uint32_t)slot + 0x4C;
        int i = 0;
        while (i < 16 && rd<uint8_t>(cmds + 6 * i) == 0xFF) i++;
        if (i == 16) return;
        const unsigned first = rd<uint8_t>(cmds + 6 * i);
        if ((stance_of(slot) != STANCE_ATTACK || first_is_lost(slot, first)) && g_auto_tries < k_auto_plans) {
            if (auto_wait_for(slot, 1)) { g_auto_timer = 1; return; }
            const int stance = stance_for_turn(slot);
            g_plan = plan_turn(slot, stance, first);
            g_auto_tries++;
        }
        g_auto_own = slot;
        g_plan_stance = stance_of(slot);
        g_auto_waited = 0;
        g_why[slot] = g_plan.why;
        if (g_plan.kind != Plan::NONE) {
            g_auto_limit = false;
            s.goal = G_CMD; s.a = g_plan.command / 4; s.b = g_plan.command % 4;
            ffnx_info("auto battle: slot %d, plan %d: window %d entry %d (%d), target %d%s (%s)\n", slot, (int)g_plan.kind, g_plan.window,
                      g_plan.index, g_plan.id, g_plan.target, g_plan.all ? " and all" : "", g_plan.why.c_str());
            set_goal(s);
            return;
        }
        g_guarded[slot] = false;
        g_auto_limit = first == 0x14;
        if (weapon_command(first) && g_why[slot].empty()) g_why[slot] = why_no_magic(slot);
        const unsigned far = weapon_command(first) ? out_of_reach(slot, weapon_elements(slot)) : 0;
        if (first_is_lost(slot, first)) {
            s.goal = G_DEFEND;
            g_why[slot] = !reaches_nobody(slot, weapon_command(first) ? weapon_elements(slot) : limit_elements(slot, 0)) ? "can't hurt them" : "can't reach";
            ffnx_info("auto battle: slot %d defends, command %u reaches nobody\n", slot, first);
        } else {
            s.goal = G_CMD; s.a = i / 4; s.b = i % 4;
            if (far) ffnx_info("auto battle: slot %d attacks, out of reach: %x\n", slot, far);
        }
    } else if (g_auto_own != slot) {
        // the player's own choice; but a window that a loaded state came with, and nobody touched since, is in the way
        uint32_t block;
        const bool loaded = g_loaded_ms && (st == 0 || list_block(st, &block)) && now_ms() - g_loaded_ms >= k_auto_wait_ms;
        if (!loaded && (g_auto_lent != slot || now_ms() - g_player_ms.load() < k_auto_lent_ms)) return;
        s.goal = G_BACK;
    } else if (g_plan_stance != stance_of(slot) && st != 0x1A && st != 0x1B) {
        s.goal = G_BACK;                       // another stance: the turn anew
    } else if (g_plan.kind != Plan::NONE && (st == 0 || st == g_plan.window)) {
        if (st != 0 && auto_wait_for(slot, st == k_win_magic ? 2 : st == k_win_eskill ? 8 : 0)) { g_auto_timer = 1; return; }
        s = plan_step(st, slot);
        if (g_plan.cancel) ffnx_info("auto battle: slot %d gives plan %d up in window %d\n", slot, (int)g_plan.kind, st);
    } else if (st == 0x18 && (!g_auto_limit || first_is_lost(slot, 0x14))) {
        s.goal = G_BACK;                       // the gauge filled while it chose Attack: the turn anew
    } else if (st == 0x18) {
        int last = -1;
        for (int i = 0; i < 8; i++) {
            const uint8_t l = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0xAC + i);
            if (l == 0x7F || l == 0xFF) break;
            if (limit_learned(slot, i)) last = i;
        }
        if (last < 0) return;
        const int reaching = limit_choice(slot);
        if (reaching >= 0) last = reaching;
        g_auto_limit_pick = last;
        s.goal = G_LIST; s.a = last; s.state = st;
    } else if (st == 0 && !g_auto_limit && aim_is_lost(slot)) {
        s.goal = G_BACK;
    } else if (st == 0 && g_auto_limit) {
        const Cursor chosen = cursor(slot, 0x118);
        if ((int)(chosen.top + chosen.row) != g_auto_limit_pick) {   // the player took another with the controller
            g_auto_own = -1;
            g_auto_lent = slot; g_auto_lent_list = 0x18;   // theirs, until they walk away
            g_why[slot].clear();
            return;
        }
        // where the game aims it (Healing Wind: the party), unless that is one enemy it doesn't get to or
        // does nothing to, or one that falls anyway: then the strongest of the others
        const unsigned mode = rd<uint8_t>(k_tgt_mode), mask = rd<uint16_t>(k_tgt_mask) & 0x3F0u;
        const unsigned near = mask & ~out_of_reach(slot, limit_elements(slot, g_auto_limit_pick));
        const int cur = rd<uint8_t>(k_tgt_actor);
        s.goal = aim_is_lost(slot) ? G_BACK : G_CONFIRM;
        if (s.goal == G_CONFIRM) {
            const LimitPick p = limit_pick(slot);
            if (p.i == g_auto_limit_pick) {
                g_why[slot] = p.kind == LimitPick::HEAL ? p.revives ? "fallen" : "party hurt" : p.kind == LimitPick::CURE ? ill_name(p.cures)
                            : p.kind == LimitPick::DAMAGE && boss_fight() ? "boss" : "";
                if (p.kind == LimitPick::HEAL) {   // the others needn't
                    Sent &o = g_sent[slot];
                    o = Sent{};
                    o.guarded = g_guarded[slot];
                    o.plan.kind = p.revives ? Plan::REVIVE : Plan::HEAL; o.plan.members = p.members; o.plan.amount = (int)p.whole;
                    o.until = now_ms() + k_sent_ms; o.cast = true;
                    for (int i = 0; i < 3; i++) o.hp[i] = actor(i).currentHP;
                }
            }
        }
        if (!(mode & 4) && (mode & 3) != 1 && cur >= 4 && cur < 10 && near && s.goal == G_CONFIRM) {
            const Enemies f = enemies_after(slot);
            const unsigned kind = g_auto_limit_pick < 3 ? rd<uint8_t>(k_limits + k_rec_stride * (uint32_t)slot + 0x1C * (uint32_t)g_auto_limit_pick + 0xE) & 0xFu : 0;
            const uint32_t immune = kind == 1 ? 0x4100 : kind == 2 ? 0x200 : 0;   // takes no physical / magic
            unsigned hurt = 0;
            for (int e = 4; e < 10; e++) if (near >> e & 1u && !(rd<uint32_t>(at(e, 4)) & immune) && takes_elements(limit_elements(slot, g_auto_limit_pick), e) > 0) hurt |= 1u << e;
            const unsigned good = hurt & f.standing ? hurt & f.standing : hurt ? hurt : near;
            if (!(good >> cur & 1u)) {
                s.goal = G_TARGET; s.a = -1;
                for (int e = 4; e < 10; e++) if ((good >> e & 1u) && (s.a < 0 || f.left[e] > f.left[s.a])) s.a = e;
            }
            if (g_auto_limit_pick < 3) {       // where it takes off the most: not a big one on an enemy nearly down
                const Limit l = limit_at(slot, g_auto_limit_pick);
                const auto off = [&](int e) { return std::min(limit_does(slot, l, e, f.left[e], 1), (double)f.left[e]); };
                int to = s.goal == G_TARGET ? s.a : cur;
                for (int e = 4; e < 10; e++) if ((good >> e & 1u) && off(e) > off(to) * 1.001) to = e;
                s.goal = G_TARGET; s.a = to;   // not just OK: should it fall, auto_stop has to know
            }
        }
    } else if (st == 0) {
        const unsigned mode = rd<uint8_t>(k_tgt_mode), mask = rd<uint16_t>(k_tgt_mask);
        if (mode & 4) {                        // several at once: only when they are the enemies
            if ((mode & 3) != 2) return;
            s.goal = G_CONFIRM;
        } else {
            const int cur = rd<uint8_t>(k_tgt_actor);
            const unsigned near = mask & 0x3F0u & ~out_of_reach(slot, weapon_elements(slot)), to = near ? near : mask & 0x3F0u;
            s.goal = G_TARGET; s.a = weapon_target(slot, to, cur);
            if (s.a < 0) return;               // no enemy to choose: never the party's own side
            const Damage d = weapon_damage(slot, s.a);
            if (d.sure && d.hp >= (int)actor(s.a).currentHP) g_why[slot] = "finishes it";
        }
    } else if (st == 0x1A || st == 0x1B) {     // Cait Sith's slots, Tifa's reels: OK stops each
        g_auto_timer = k_auto_reel;
        s.goal = G_REEL;
    } else {
        return;                                // no other window comes from its choices
    }
    set_goal(s);
}

// A loaded state: nothing chosen before it counts.
void auto_after_load(void *) { auto_reset(); picks_reset(); set_goal(Steer{}); g_loaded_ms = now_ms(); }
const ff7_savestate_hook g_auto_hook = { "auto-battle", nullptr, nullptr, nullptr, nullptr, auto_after_load };
struct AutoRegister { AutoRegister() { ff7_savestate_register(&g_auto_hook); } } g_auto_register;

// The panels number the party as the snapshot's list has it, which leaves out the empty places (a gap in the party,
// one Midgar Zolom has blown out of the battle); the game by its three places, the empty ones too. Those who are there but
// not in the list (Young Cloud and Sephiroth, 9 and 10) come after it, so their turn still shows. Both ways, -1: nobody.
int panel_place(int slot) {
    const auto *sm = ff7_externals.savemap;
    if (slot < 0 || slot >= 3) return -1;
    if (!sm) return slot;
    const auto who = [&](int i) { return (unsigned char)sm->party_members[i]; };
    if (who(slot) == 0xFF) return -1;
    const bool listed = who(slot) < 9;
    int n = 0;
    for (int i = 0; i < 3; i++) n += who(i) < 9 ? i < slot || !listed : who(i) != 0xFF && !listed && i < slot;
    return n;
}
int from_panel(int place) {
    for (int s = 0; s < 3; s++) if (place >= 0 && panel_place(s) == place) return s;
    return -1;
}
// A tap's own numbers to the game's; one for somebody who is not there does nothing.
Steer tapped(Steer s) {
    if (s.goal == G_SWITCH || (s.goal == G_TARGET && s.a < 3)) {
        s.a = from_panel(s.a);
        if (s.a < 0) s.goal = G_NONE;
    }
    return s;
}

}  // namespace

// The player pressed something: a button or the stick (the app's pad source), or a tap on the
// panel's battle menu. Any thread.
extern "C" void ff7_bm_player_input() { g_player_ms.store(now_ms()); }

// The stance Auto has a member in now (companion.cpp), or -1.
extern "C" int ff7_bm_stance_now(int slot) { return stance_of(slot) == STANCE_AUTO ? g_roles.now[slot] : -1; }

// From CompanionView (any thread): kind 1 command (a column, b row), 2 Change, 3 Defend,
// 4 list entry (a index, b the window it was tapped in), 5 target (a actor), 6 Back,
// 8 switch to party slot a (Triangle, once per ready member in between), 9 OK on the targets
// as they are aimed (one, a whole side or everyone). The party's by their places in the snapshot's list.
extern "C" void ff7_bm_tap(int kind, int a, int b) {
    Steer s;
    s.goal = (Goal)kind; s.a = a; s.b = b; s.state = b;
    ff7_bm_player_input();
    std::lock_guard<std::mutex> lk(g_tap_lock);
    g_tap = s;
    g_tap_new = true;
}

// Someone is choosing in a window the snapshot has no list for (the slot reels, a W- command's
// second pick, a manipulated enemy's attacks): only the game's own shows it (companion_render.cpp).
extern "C" int ff7_bm_undrawn_window() {
    uint32_t block;
    const int st = rd<int16_t>(k_state);
    return st > 3 && rd<uint8_t>(k_slot) < 3 && !list_block(st, &block);
}

// The enemies that what is being aimed at the targets doesn't get to (auto_stance.h), a bit an actor: by the
// command the cursor was left on, and the entry of its list.
static unsigned aimed_out_of_reach(int slot) {
    const Cursor c = cursor(slot, 0);
    if (c.col > 3 || c.row > 3) return 0;
    const uint32_t rec = k_rec + k_rec_stride * (uint32_t)slot;
    const unsigned id = rd<uint8_t>(rec + 0x4C + 6 * (c.col * 4 + c.row));
    if (id == 5) return out_of_reach(slot, k_melee);                   // Steal
    if (weapon_command(id)) return out_of_reach(slot, weapon_elements(slot));
    const uint32_t block = id == 0x14 ? 0x118 : id == 2 ? 0x70 : id == 0x0D ? 0xE0 : 0;
    if (!block) return 0;
    const Cursor l = cursor(slot, block);
    const uint32_t i = (l.top + l.row) * (l.cols ? l.cols : 1) + l.col;
    if (id == 0x14) return out_of_reach(slot, limit_elements(slot, (int)std::min(i, 3u)));
    if (i >= (id == 2 ? 56u : 24u)) return 0;
    const unsigned spell = rd<uint8_t>(rec + (id == 2 ? 0x108 : 0x348) + 8 * i);
    return spell >= (id == 2 ? 0x48u : 0x38u) ? 0 : out_of_reach(slot, attack_data((id == 2 ? 0 : 0x48) + spell).elements);
}

// The menu for the panels' snapshot (companion.cpp): "bm":{...}, or nothing outside a menu.
std::string ff7_bm_json() {
    struct game_mode *m = getmode_cached();
    if (!m || m->driver_mode != MODE_BATTLE) return "";
    const int st = rd<int16_t>(k_state);
    const int slot = rd<uint8_t>(k_slot);
    std::string j = "\"bm\":{";
    char b[256];
    snprintf(b, sizeof b, "\"st\":%d,\"who\":%d", st, panel_place(slot));
    j += b;
    // the battle's Limit gauges as drawn (the record's +0x1B; the savemap's is the last battle's)
    // and the party's "Limit ready" bits (0x9A889E, set by 0x4375CE: 1 << slot)
    unsigned lim[3] = {}, ready = 0;
    for (int s = 0; s < 3; s++) {
        const int p = panel_place(s);
        if (p < 0) continue;
        lim[p] = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)s + 0x1B);
        ready |= (rd<uint16_t>(0x9A889E) >> s & 1u) << p;
    }
    snprintf(b, sizeof b, ",\"lim\":[%u,%u,%u],\"ready\":%u", lim[0], lim[1], lim[2], ready);
    j += b;
    // what each member is going to do (Pick)
    bool some = false;
    for (int i = 0; i < 3; i++) {
        if (!g_picks[i].told || panel_place(i) < 0) continue;
        int to = action_target(i, g_picks[i].a);
        if (to >= 0 && to < 3 && (to = panel_place(to)) < 0) to = -4;
        snprintf(b, sizeof b, "%s{\"who\":%d,\"to\":%d,\"n\":", some ? "," : ",\"pick\":[", panel_place(i), to);
        j += b;
        esc_append(j, action_name(i, g_picks[i].a));
        if (!g_picks[i].why.empty()) { j += ",\"why\":"; esc_append(j, g_picks[i].why); }
        j += "}";
        some = true;
    }
    if (some) j += "]";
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
    // the most commands past the first column any party member has, so the panel can keep
    // every character's buttons in the same places (Barret without Magic, Cloud with Steal);
    // Android 2.0.30's layout
    int xmax = 0;
    for (int s2 = 0; s2 < 3; s2++) {
        const uint32_t r2 = k_rec + k_rec_stride * (uint32_t)s2;
        int x = 0;
        for (int i = 4; i < 16; i++) if (rd<uint8_t>(r2 + 0x4C + 6 * i) != 0xFF) x++;
        xmax = std::max(xmax, std::min(x, 8));
    }
    snprintf(b, sizeof b, ",\"xmax\":%d", xmax);
    j += b;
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
            // An unlearned one stays as a blank, so the indexes still match the game's list.
            for (int i = 0; i < 8; i++) {
                const uint8_t l = rd<uint8_t>(rec + 0xAC + i);
                if (l == 0x7F || l == 0xFF) break;
                const bool known = limit_learned(slot, i);
                entry(i > 0, known ? limit_name(0x80u + l) : "", "", !known, 0);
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
        const unsigned aimed = rd<uint8_t>(k_tgt_actor), can = rd<uint16_t>(k_tgt_mask);
        const int cur = aimed < 3 ? panel_place((int)aimed) : (int)aimed;
        unsigned mask = can & ~7u;
        for (int s = 0; s < 3; s++) if ((can >> s & 1u) && panel_place(s) >= 0) mask |= 1u << panel_place(s);
        snprintf(b, sizeof b, ",\"tgt\":{\"cur\":%d,\"mode\":%u,\"mask\":%u,\"flags\":%u,\"far\":%u}", cur, rd<uint8_t>(k_tgt_mode), mask, rd<uint16_t>(k_tgt_flags),
                 aimed_out_of_reach(slot));
        j += b;
    }
    if (g.goal != G_NONE && !g.by_auto) j += ",\"busy\":1";
    return j + "},";
}

// The actors the game's hand may go to (bit per actor), while a party member is choosing a
// target; 0 otherwise (the mask stays in memory from the last choice).
unsigned ff7_bm_target_mask() {
    struct game_mode *m = getmode_cached();
    if (!m || m->driver_mode != MODE_BATTLE) return 0;
    if (rd<int16_t>(k_state) != 0 || rd<uint8_t>(k_slot) >= 3) return 0;
    return rd<uint16_t>(k_tgt_mask);
}

// Once per frame on the game thread (companion.cpp): one step toward the tapped goal.
extern "C" void ff7_bm_tick() {
    Steer &s = g;
    if (g_up < 1000) ++g_up;
    {
        struct game_mode *bm = getmode_cached();
        const bool battle = bm && bm->driver_mode == MODE_BATTLE;
        picks_tick(battle);
        if (g_hand.used && !battle) g_hand.clear();   // a new battle, a new layout
        {
            std::lock_guard<std::mutex> lk(g_tap_lock);
            if (g_tap_new) {                      // the turn is the player's now
                g_tap_new = false;
                auto_hand_over(rd<int16_t>(k_state), rd<uint8_t>(k_slot));
                set_goal(tapped(g_tap));
                g_auto_own = -1;
            }
        }
        if (s.goal != G_NONE && !s.by_auto) ff7_bm_player_input();   // the 3 s count from when a tap is done
        else if (s.goal != G_NONE && auto_stop(battle)) set_goal(Steer{});
        auto_tick(battle);
    }
    if (s.goal == G_NONE) return;
    if (s.phase == 1) {                       // holding a button
        s.moved = menu_sig() != s.sig;
        if (--s.timer > 0 && !s.moved) return;
        release();
        if (s.final_press) { s.phase = 3; s.timer = k_settle; return; }
        s.phase = 2; s.timer = s.moved ? k_gap_moved : k_gap;
        return;
    }
    if (s.phase == 2 && --s.timer > 0) return;
    if (s.phase == 3) {                       // after the last press: did the game take it?
        const bool taken = rd<int16_t>(k_state) != s.fin_st || rd<uint8_t>(k_slot) != s.fin_slot;
        if (taken || ++s.fin_tries > k_final_tries * k_settle) { s.goal = G_NONE; return; }
        if (--s.timer > 0) return;
        ffnx_info("battle menu: the game ignored the press (an attack playing?), pressing again (%d)\n", s.fin_tries / k_settle);
    }
    s.phase = 0;
    struct game_mode *m = getmode_cached();
    if (!m || m->driver_mode != MODE_BATTLE || ++s.steps > k_max_steps) { s.goal = G_NONE; return; }
    const int st = rd<int16_t>(k_state);
    const int slot = rd<uint8_t>(k_slot);
    if (s.goal == G_BACK) { press(PAD_CANCEL, true); return; }
    if (s.goal == G_CONFIRM) { if (st == 0) press(PAD_OK, true); else s.goal = G_NONE; return; }
    if (s.goal == G_SWITCH) {
        // Triangle hands the menu to the next member whose ATB is full; one press at a time, each
        // waited for (the slot changes, or k_hold + k_gap frames), until it is the tapped one.
        // While the menu is between members (the window closed) nothing is pressed yet.
        if (st < 0 || slot >= 3) { --s.steps; if (++s.fin_tries > 120) s.goal = G_NONE; return; }   // ~2 s
        if (slot == s.a) {
            if (s.target_presses > 0) ffnx_info("battle menu: switched to slot %d after %d presses\n", s.a, s.target_presses);
            s.goal = G_NONE;
            return;
        }
        if (++s.target_presses > 4) { ffnx_info("battle menu: slot %d didn't come up\n", s.a); s.goal = G_NONE; return; }
        // Straight there: put the tapped member second in the ready line, so the one Triangle
        // press (the game's own, with its sound) hands it the menu. Only a member already in
        // the line (ATB full) and only once; otherwise Triangle goes round as before.
        if (!s.jumped) {
            uint8_t line[16];
            std::memcpy(line, (const void *)G2H(k_ready), sizeof line);
            int at = -1, n = 0;
            while (n < 16 && line[n] != 0xFF) { if (line[n] == s.a) at = n; ++n; }
            if (at > 1 && line[0] == slot) {
                const uint8_t who = line[at];
                std::memmove(line + 2, line + 1, (size_t)(at - 1));
                line[1] = who;
                std::memcpy((void *)G2H(k_ready), line, sizeof line);
                s.jumped = true;
                ffnx_info("battle menu: slot %d moved up the ready line (from %d)\n", s.a, at);
            } else if (at == 1) s.jumped = true;
            else if (at < 0) {
                // not in the line (ATB not full): Triangle would only hand the menu round the
                // others, so nothing is pressed (slot 2 tapped three times while filling, 2026-12-10)
                ffnx_info("battle menu: slot %d isn't ready yet\n", s.a);
                s.goal = G_NONE;
                return;
            }
        }
        press(PAD_TRIANGLE, false);
        return;
    }
    if (st < 0 || slot >= 3) { s.goal = G_NONE; return; }
    if (s.slot0 < 0) s.slot0 = slot;
    else if (slot != s.slot0) { s.goal = G_NONE; return; }   // someone else's turn now
    switch (s.goal) {
    case G_CMD: {
        // the cursor on Change row (left of the commands) or Defend (right of them): back in first
        if (st == 2) { press(PAD_RIGHT, false); return; }
        if (st == 3) { press(PAD_LEFT, false); return; }
        if (st != 1) { s.goal = G_NONE; return; }
        const Cursor c = cursor(slot, 0);
        // straight there, as the cursor routine would set it; OK next frame if it stayed
        if (!s.jumped && ((int)c.col != s.a || (int)c.row != s.b) && jump_cursor(slot, 0, s.a, s.b, -1)) return;
        if ((int)c.col < s.a) { press(PAD_RIGHT, false); return; }
        if ((int)c.col > s.a) { press(PAD_LEFT, false); return; }
        if ((int)c.row < s.b) { press(PAD_DOWN, false); return; }
        if ((int)c.row > s.b) { press(PAD_UP, false); return; }
        press(PAD_OK, true);
        return;
    }
    case G_REEL:
        if (s.steps > 1) { s.goal = G_NONE; return; }
        press(PAD_OK, false);
        return;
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
        if (!s.jumped && (row != want_row || (int)c.col != want_col) && jump_cursor(slot, block, want_col, -1, want_row)) return;
        if (row < want_row) { press(PAD_DOWN, false); return; }
        if (row > want_row) { press(PAD_UP, false); return; }
        if ((int)c.col < want_col) { press(PAD_RIGHT, false); return; }
        if ((int)c.col > want_col) { press(PAD_LEFT, false); return; }
        press(PAD_OK, true);
        return;
    }
    case G_TARGET: {
        // Where a direction takes the hand depends on where everyone stands (Up/Down within a
        // side, Left/Right across, a back attack mirrors it, a boss's parts can sit in a grid
        // and the hand can wrap around), so nothing is assumed: each press teaches what that
        // direction does from that actor, and the hand follows the shortest known way to the
        // target, or else goes to the nearest actor with a direction not tried yet and tries it.
        // A press that moves nothing counts only when it happens twice (the game ignores presses
        // while an attack plays, and the quick steps can land before it sees the release).
        if (st != 0) { s.goal = G_NONE; return; }
        const int cur = rd<uint8_t>(k_tgt_actor);
        if (cur >= 10 || s.a < 0 || s.a >= 10) { s.goal = G_NONE; return; }
        const unsigned mask = rd<uint16_t>(k_tgt_mask);
        if (mask != g_hand.mask) { g_hand.clear(); g_hand.mask = mask; s.pend_from = -1; }
        if (s.pend_from >= 0) {
            const int f = s.pend_from, d = s.pend_dir;
            g_hand.used = true;
            if (cur != f) { g_hand.edge[f][d] = (int8_t)cur; g_hand.nothing[f][d] = 0; }
            else if (++g_hand.nothing[f][d] >= 2) g_hand.edge[f][d] = (int8_t)f;   // twice: a dead end (or blocked)
            s.pend_from = s.pend_dir = -1;
        }
        const unsigned mode = rd<uint8_t>(k_tgt_mode), flags = rd<uint16_t>(k_tgt_flags);
        // an action that keeps to one side (a Limit), and a target on the other
        if ((flags & 0x10) && (mode & 3) && ((mode & 3) == 1) != (s.a < 4)) {
            ffnx_info("battle menu: target %d is on the side this action can't reach\n", s.a);
            s.goal = G_NONE;
            return;
        }
        // aimed at several, and the action can switch (an All-linked spell starts that way):
        // R1 to one target first
        if ((mode & 4) && (flags & 8) && !(flags & 0x40)) {
            if (++s.toggles > 6) { s.goal = G_NONE; return; }
            press(PAD_R1, false);
            return;
        }
        // aimed at several for good (Omnislash, Meteorain), the target among them: the hand only
        // flashes over them, so OK as it is
        unsigned aimed = !(mode & 4) ? 0 : (mode & 3) == 0 ? mask : mask & ((mode & 3) == 1 ? 0xFu : 0x3F0u);
        // split groups (a pincer or side attack): only the group it is on
        const uint8_t layout = rd<uint8_t>(k_layout);
        if ((mode & 3) && layout >= 3 && layout <= 7) aimed &= rd<uint16_t>(k_groups + 2 * rd<uint8_t>(k_tgt_group));
        if (aimed >> s.a & 1u) {
            ffnx_info("battle menu: target %d is among those aimed at\n", s.a);
            press(PAD_OK, true);
            return;
        }
        // One target, one the game lets you choose, and a hand that may move: put the hand there
        // as the game's moves do, then OK on the next frame if it stayed. If the game put it
        // back, walk there as below.
        if (!s.jumped && cur != s.a && !(mode & 4) && (mask >> s.a & 1u) && !(flags & 0x40)) {
            s.jumped = true;
            wr<uint8_t>(k_tgt_start, (uint8_t)s.a);
            wr<uint8_t>(k_tgt_index, (uint8_t)s.a);
            wr<uint8_t>(k_tgt_actor, (uint8_t)s.a);
            return;
        }
        if (cur == s.a) {
            if (s.target_presses > 0) ffnx_info("battle menu: on target %d after %d presses\n", s.a, s.target_presses);
            else if (s.jumped) ffnx_info("battle menu: on target %d directly\n", s.a);
            press(PAD_OK, true);
            return;
        }
        if (++s.target_presses > 80) {
            ffnx_info("battle menu: no way found to target %d (the hand is on %d)\n", s.a, cur);
            s.goal = G_NONE;
            return;
        }
        static const unsigned short pad[4] = { PAD_DOWN, PAD_UP, PAD_RIGHT, PAD_LEFT };
        // breadth-first over the known moves from the hand: the first step toward the target, or
        // toward the nearest actor with an untried direction (and that direction)
        int prev[10], pdir[10], queue[10], qh = 0, qt = 0;
        for (int i = 0; i < 10; i++) prev[i] = -2;
        prev[cur] = -1; pdir[cur] = -1; queue[qt++] = cur;
        int explore_at = -1, explore_dir = -1;
        bool found = false;
        while (qh < qt && !found) {
            const int n = queue[qh++];
            const bool same_side = (n < 4) == (s.a < 4);
            const int order[4] = { same_side ? (s.a > n ? 0 : 1) : 2, same_side ? (s.a > n ? 1 : 0) : 3,
                                   same_side ? 3 : 0, same_side ? 2 : 1 };   // Right usually crosses sides
            for (int k = 0; k < 4; k++) {
                const int d = order[k], to = g_hand.edge[n][d];
                if (to < 0) {
                    // the nearest untried direction, from an actor on the target's side if any
                    if (explore_at < 0 || (same_side && (explore_at < 4) != (s.a < 4))) { explore_at = n; explore_dir = d; }
                    continue;
                }
                if (prev[to] != -2) continue;
                prev[to] = n; pdir[to] = d; queue[qt++] = to;
                if (to == s.a) { found = true; break; }
            }
        }
        int goal_node = found ? s.a : explore_at;
        if (goal_node < 0) {
            // every known way is tried: forget the dead ends (a press the game ignored twice
            // while an attack played looks like one) and look again, once
            bool forgot = false;
            for (int n = 0; n < 10; n++)
                for (int k = 0; k < 4; k++)
                    if (g_hand.edge[n][k] == n) { g_hand.edge[n][k] = -1; g_hand.nothing[n][k] = 0; forgot = true; }
            if (forgot && !s.forgot) { s.forgot = true; return; }
            ffnx_info("battle menu: target %d can't be reached from %d\n", s.a, cur);
            s.goal = G_NONE;
            return;
        }
        int d = found ? -1 : explore_dir;
        if (goal_node != cur) {                     // walk back to the first step from the hand
            int n = goal_node;
            while (prev[n] != cur) n = prev[n];
            d = pdir[n];
        }
        s.pend_from = cur; s.pend_dir = d;
        press(pad[d], false);
        return;
    }
    default:
        s.goal = G_NONE;
    }
}
