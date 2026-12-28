// battle_menu_test.cpp - battle_menu.cpp as it is, driving a stand-in for the game's battle menu
// (tests/battle_menu/run.sh): one member's turn at a time, commands, the Limit list, one target or
// a side, Tifa's reels, the Magic, Enemy Skill and Item lists. The stand-in takes a button only when it was up the frame before, as the game does.
#include "../../src/ffnx_port/battle_menu.cpp"

uint8_t g_guest[0x1000000];
static savemap g_save;
static test_battle_context g_ctx;
test_ff7_externals ff7_externals{ &g_save, &g_ctx, nullptr };
char *kernel2_sections[20];
uint32_t kernel2_section_counter;
static game_mode g_mode{ MODE_BATTLE };
struct game_mode *getmode_cached() { return &g_mode; }
static unsigned short g_pad;
extern "C" void ff7_platform_pad_inject(unsigned short b) { g_pad = b; }
static const ff7_savestate_hook *g_hook;
extern "C" void ff7_savestate_register(const ff7_savestate_hook *h) { g_hook = h; }

static int g_failed = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); g_failed += !ok; }

// ---- the stand-in ----
static int st() { return rd<int16_t>(k_state); }
static void st(int v) { wr<int16_t>(k_state, (int16_t)v); }
struct Game {
    unsigned short prev = 0;
    bool deaf = false;                 // an attack plays: presses are ignored
    int cmd = -1, limit = -1, target = -1, mode = -1, reels = 0, turns = 0, oks = 0;
    int next = 0;                      // the target window the chosen command opens: 0 one enemy, else the mode
    int start = 4;                     // where the hand starts
    int list = 0, entry = -1;          // the last entry chosen from a list, and the list
    bool defended = false;
    bool stubborn = false;             // the list says no to every entry (a buzz)
    int from = 1;                      // the window Cancel goes back to from the targets
    void aim_spell(unsigned flags) {   // as 0x6E5C52 does
        st(0);
        wr<uint16_t>(k_tgt_flags, (uint16_t)flags);
        const int side = flags & 2 ? 2 : 1, first = flags & 2 ? 4 : rd<uint8_t>(k_slot);
        wr<uint8_t>(k_tgt_mode, (uint8_t)(flags & 4 ? side | 4 : flags & 0x10 ? side : 0));
        for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, (uint8_t)first);
    }
    void frame() {
        const unsigned short now = deaf ? 0 : (unsigned short)(g_pad & ~prev);
        prev = g_pad;
        const int slot = rd<uint8_t>(k_slot);
        const uint32_t cur = k_cur + k_cur_stride * (uint32_t)slot;
        if (now & PAD_OK) oks++;
        const auto aim = [&] {
            st(0); from = 1;
            wr<uint16_t>(k_tgt_flags, 0);
            wr<uint8_t>(k_tgt_mode, (uint8_t)next);
            for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, (uint8_t)start);
        };
        if (st() == 1) {
            if (now & PAD_DOWN) wr<uint32_t>(cur + 4, (rd<uint32_t>(cur + 4) + 1) & 3);
            if (now & PAD_RIGHT) { st(3); return; }
            if (now & PAD_OK) {
                cmd = rd<uint8_t>(k_rec + k_rec_stride * slot + 0x4C + 6 * (rd<uint32_t>(cur) * 4 + rd<uint32_t>(cur + 4)));
                if (cmd == 0x14) { if (reels) st(0x1B); else st(0x18); }
                else if (cmd == 2 || cmd == 4 || cmd == 0x0D) {
                    if (!command_blocked(slot, rd<uint32_t>(cur) * 4 + rd<uint32_t>(cur + 4))) st(cmd == 2 ? 6 : cmd == 4 ? 5 : 4);
                }
                else aim();
            }
        } else if (st() == 3) {
            if (now & PAD_LEFT) st(1);
            if (now & PAD_OK) { defended = true; turns++; st(-1); }
        } else if (st() == 0x18) {
            if (now & PAD_CANCEL) st(1);
            else if (now & PAD_OK) { limit = rd<uint32_t>(cur + 0x118) + rd<uint32_t>(cur + 0x118 + 4); aim(); from = 0x18; }
        } else if (st() == 0x1B) {
            if ((now & PAD_OK) && --reels == 0) { turns++; st(-1); }   // the game aims by itself (0x6DA823)
        } else if (st() == 0) {
            if (now & PAD_CANCEL) st(from);
            if ((now & PAD_R1) && (rd<uint16_t>(k_tgt_flags) & 8)) wr<uint8_t>(k_tgt_mode, rd<uint8_t>(k_tgt_mode) ^ 4);
            if (now & PAD_OK) { target = rd<uint8_t>(k_tgt_actor); mode = rd<uint8_t>(k_tgt_mode); turns++; st(-1); }
        } else if (st() >= 4 && st() <= 6) {
            uint32_t block; list_block(st(), &block);
            const Cursor c = cursor(slot, block);
            const int i = (int)((c.top + c.row) * c.cols + c.col);
            if (now & PAD_CANCEL) st(1);
            else if ((now & PAD_OK) && !stubborn) {
                const uint32_t e = st() == 5 ? k_items + 6 * i : k_rec + k_rec_stride * slot + (st() == 6 ? 0x108 : 0x348) + 8 * i;
                if (rd<uint8_t>(e) == 0xFF || (rd<uint8_t>(e + (st() == 5 ? 4 : 6)) & 2)) return;
                list = st(); entry = i; from = st();
                aim_spell(rd<uint8_t>(e + (st() == 5 ? 3 : 5)));
            }
        }
    }
};

static void command(int i, int id) { wr<uint8_t>(k_rec + 0x4C + 6 * i, (uint8_t)id); }
static void item_row(int id, int target, int formula, int power, int chance, uint32_t status, int elements, int special, int restrict_ = 0) {
    const uint32_t r = k_item_rows + 0x1C * id;
    wr<uint16_t>(r + 0xA, (uint16_t)restrict_); wr<uint8_t>(r + 0xC, (uint8_t)target); wr<uint8_t>(r + 0xE, (uint8_t)formula); wr<uint8_t>(r + 0xF, (uint8_t)power);
    wr<uint8_t>(r + 0x11, (uint8_t)chance); wr<uint32_t>(r + 0x14, status); wr<uint16_t>(r + 0x18, (uint16_t)elements); wr<uint16_t>(r + 0x1A, (uint16_t)special);
}
enum { POTION = 0, HI_POTION, X_POTION, ETHER, TURBO_ETHER, ELIXIR, MEGALIXIR, PHOENIX, ANTIDOTE, SOFT, ECHO = 0xC, HYPER, REMEDY = 0xF, EYE_DROP = 0x34, GREENS = 0x3E, TENT = 0x46 };
// the game's own (KERNEL.BIN)
static void item_rows() {
    std::memset(g_guest + k_item_rows, 0xFF, 0x1C * 128);
    item_row(POTION, 1, 0x26, 5, 0xFF, ~0u, 0x200, 0xFFFF); item_row(HI_POTION, 1, 0x26, 25, 0xFF, ~0u, 0x200, 0xFFFF); item_row(X_POTION, 1, 0x24, 32, 0xFF, ~0u, 0x200, 0xFFFF);
    item_row(ETHER, 1, 0x26, 5, 0xFF, ~0u, 0x200, 0xFFFE); item_row(TURBO_ETHER, 1, 0x24, 32, 0xFF, ~0u, 0x200, 0xFFFE);
    item_row(ELIXIR, 1, 8, 32, 0xFF, ~0u, 0x200, 0xFFFF); item_row(MEGALIXIR, 5, 8, 32, 0xFF, ~0u, 0x200, 0xFFFE); item_row(PHOENIX, 1, 0x24, 8, 0x7F, 1, 0x200, 0xFEFF);
    item_row(ANTIDOTE, 1, 0x47, 0, 0x7F, 8, 0xFFFF, 0xFFFF); item_row(SOFT, 1, 0x47, 0, 0x7F, 0x6000, 0xFFFF, 0xFFFF); item_row(ECHO, 1, 0x47, 0, 0x7F, 0x80, 0xFFFF, 0xFFFF);
    item_row(HYPER, 0x11, 0x47, 0, 0x3F, 0x20, 0xFFFF, 0xFFFF); item_row(REMEDY, 1, 0x47, 0, 0x7F, 0x068078FC, 0xFFFF, 0xFFFF); item_row(EYE_DROP, 1, 0x47, 0, 0x7F, 1u << 26, 0xFFFF, 0xFFFF);
    item_row(GREENS, 3, 0x26, 5, 0xFF, ~0u, 0x200, 0xFFFF); item_row(TENT, 1, 0x26, 25, 0xFF, ~0u, 0x200, 0xFFFF, 2);
}
static Game fresh(int first) {
    std::memset(g_guest + 0xDB0000, 0, 0x20000);
    std::memset(g_guest + 0x9A8000, 0, 0x6000);
    ff7_booster_stance = STANCE_ATTACK; ff7_booster_items = 2; ff7_booster_items_keep = 3; item_rows(); auto_forget();
    for (int i = 0; i < 3; i++) { g_sent[i] = Sent{}; g_guarded[i] = false; }
    g = Steer{}; g_tap_new = false; g_held = false; g_up = 1000; g_auto_own = -1; g_auto_timer = g_auto_closed = 0; g_loaded_ms = 0;
    g_pad = 0; g_mode.driver_mode = MODE_BATTLE;
    for (int i = 0; i < 16; i++) command(i, 0xFF);
    command(0, first); command(1, 2); command(2, 5);
    for (int i = 0; i < 8; i++) wr<uint8_t>(k_rec + 0xAC + i, i < 2 ? (uint8_t)i : 0x7F);
    wr<uint32_t>(k_cur + 0x118 + 8, 1); wr<uint32_t>(k_cur + 0x118 + 0xC, 3); wr<uint32_t>(k_cur + 0x118 + 0x1C, 3);
    wr<uint16_t>(k_tgt_mask, 0x0037);  // the party and two enemies, 4 and 5
    wr<uint8_t>(k_slot, 0);
    st(1);
    g_save.party_members[0] = 0; g_save.chars[0] = { 0x0003, 1 };
    g_player_ms = -1000000;
    ff7_booster_auto = 1;
    return Game{};
}
// ---- a party with spells, for the stances ----
enum { CURE = 0, CURE2 = 1, REGEN = 3, LIFE = 7, LIFE2 = 8, BARRIER = 15, MBARRIER = 16, WALL = 18, FIRE = 27, FIRE3 = 29, ICE = 30, BOLT = 33,
       WHITE_WIND = 0x4B - 0x48, BIG_GUARD = 0x4C - 0x48, MATRA_MAGIC = 0x52 - 0x48, ROULETTE = 0x5D - 0x48 };
static void attack(int i, int cost, int flags, int formula, int power, int restores, int chance, uint32_t status, int elements, int special) {
    const uint32_t a = k_attacks + 0x1C * i;
    wr<uint8_t>(a, 100);                       // hit rate
    wr<uint16_t>(a + 4, (uint16_t)cost); wr<uint8_t>(a + 0xC, (uint8_t)flags); wr<uint8_t>(a + 0xE, (uint8_t)formula);
    wr<uint8_t>(a + 0xF, (uint8_t)power); wr<uint8_t>(a + 0x10, (uint8_t)restores); wr<uint8_t>(a + 0x11, (uint8_t)chance);
    wr<uint32_t>(a + 0x14, status); wr<uint16_t>(a + 0x18, (uint16_t)elements); wr<uint16_t>(a + 0x1A, (uint16_t)special);
}
static uint32_t entry_of(int slot, int window, int i) { return k_rec + k_rec_stride * slot + (window == 6 ? 0x108 : 0x348) + 8 * i; }
// spell i of Magic (window 6) or Enemy Skill (4); all: uses left with All
static void learn(int slot, int window, int i, int all = 0) {
    const int attack = i + (window == 6 ? 0 : 0x48);
    const uint32_t e = entry_of(slot, window, i);
    unsigned flags = attack_data(attack).target;
    if (window == 6 && !all) flags &= ~0xCu;
    wr<uint8_t>(e, (uint8_t)i); wr<uint8_t>(e + 1, (uint8_t)attack_data(attack).cost); wr<uint8_t>(e + 2, (uint8_t)all);
    wr<uint8_t>(e + 5, (uint8_t)flags); wr<uint8_t>(e + 6, 0);
}
// entry i of the item list
static void ethers(int i, int id, int count) {
    wr<uint16_t>(k_items + 6 * i, (uint16_t)id); wr<uint8_t>(k_items + 6 * i + 2, (uint8_t)count);
    wr<uint8_t>(k_items + 6 * i + 3, 1); wr<uint8_t>(k_items + 6 * i + 4, 0);
}
// a Limit of a member's, as the exe has it (0x91F6D4)
static void limit_row(int slot, int i, int id, int flags, int formula, int power, int chance = 0xFF, uint32_t status = ~0u, int effect = 0xFF, int number = 0xFF,
                      int elements = 0xFFFF, int special = 0xFFFF) {
    const uint32_t l = k_limits + k_rec_stride * slot + 0x1C * i;
    wr<uint8_t>(k_rec + k_rec_stride * slot + 0xAC + i, (uint8_t)id);
    wr<uint8_t>(l, 255); wr<uint8_t>(l + 0xC, (uint8_t)flags); wr<uint8_t>(l + 0xE, (uint8_t)formula); wr<uint8_t>(l + 0xF, (uint8_t)power);
    wr<uint8_t>(l + 0x11, (uint8_t)chance); wr<uint8_t>(l + 0x12, (uint8_t)effect); wr<uint8_t>(l + 0x13, (uint8_t)number); wr<uint32_t>(l + 0x14, status);
    wr<uint16_t>(l + 0x18, (uint16_t)elements); wr<uint16_t>(l + 0x1A, (uint16_t)special);
}
// Strength and Magic, and what the weapon adds to them
static void stats(int slot, int str, int mag, int weapon_mag = 0) {
    const uint32_t rec = k_rec + k_rec_stride * slot;
    wr<uint8_t>(rec + 2, (uint8_t)str); wr<uint8_t>(rec + 4, (uint8_t)(mag + weapon_mag));
    for (int k = 0; k < 4; k++) wr<uint8_t>(rec + 0x41C + k, 0xFF);
    if (weapon_mag) { wr<uint8_t>(rec + 0x41C, 2); wr<uint8_t>(rec + 0x420, (uint8_t)weapon_mag); }
}
// as a boss: no running, immune to Death and Slow-numb
static void boss() {
    wr<uint16_t>(0x9A8754, 9);
    wr<uint32_t>(k_actor2 + k_actor2_stride * 4 + 0x34, 0x2001);
}
static Game party(int stance, int first = 1) {
    Game m = fresh(first);
    ff7_booster_stance = stance;
    // the game's own numbers (kernel.bin)
    attack(CURE, 5, 0x0D, 0x25, 5, 0, 0xFF, ~0u, 0x200, 0xFDFF);
    attack(CURE2, 24, 0x0D, 0x25, 35, 0, 0xFF, ~0u, 0x200, 0xFDFF);
    attack(REGEN, 30, 0x0D, 0x22, 0, 0, 0x3F, S_REGEN, 0, 0xFDFF);
    attack(LIFE, 34, 0x0D, 0x24, 8, 0xFF, 0x7F, 1, 0x200, 0xFCFD);
    attack(LIFE2, 100, 0x0D, 0x24, 32, 0xFF, 0x7F, 1, 0x200, 0xFCFD);
    attack(BARRIER, 16, 0x0D, 0x50, 0, 0xFF, 0x3F, 1u << 16, 0, 0xFDFF);
    attack(MBARRIER, 24, 0x0D, 0x50, 0, 0xFF, 0x3F, 1u << 17, 0, 0xFDFF);
    attack(WALL, 58, 0x0D, 0x50, 0, 0xFF, 0x3F, 3u << 16, 0, 0xFDFF);
    attack(FIRE, 4, 0x0F, 0x22, 8, 0xFF, 0xFF, ~0u, 1, 0xFDFF);
    attack(FIRE3, 52, 0x0F, 0x22, 64, 0xFF, 0xFF, ~0u, 1, 0xFDFD);
    attack(ICE, 4, 0x0F, 0x22, 8, 0xFF, 0xFF, ~0u, 2, 0xFDFF);
    attack(BOLT, 4, 0x0F, 0x22, 8, 0xFF, 0xFF, ~0u, 4, 0xFDFF);
    attack(0x4B, 34, 0x05, 0x60, 255, 0, 0x7F, 0x36807ECC, 0x200, 0xFFFD);
    attack(0x4C, 56, 0x05, 0x22, 0, 0xFF, 0x3F, 0x30100, 0, 0xFFFD);
    attack(0x52, 8, 0x07, 0x22, 11, 0xFF, 0xFF, ~0u, 0, 0xFDFF);
    attack(0x5D, 6, 0xC7, 0x22, 0, 0xFF, 0x3F, 1, 0, 0xFFFF);
    for (int s = 0; s < 3; s++) {
        g_save.party_members[s] = (char)s;
        g_ctx.actor_vars[s] = { 0, 0, 30, 50, 400, 400, 1000, 1000 };
        for (int i = 0; i < 56; i++) wr<uint8_t>(entry_of(s, 6, i), 0xFF);
        for (int i = 0; i < 24; i++) wr<uint8_t>(entry_of(s, 4, i), 0xFF);
        for (int i = 0; i < 16; i++) wr<uint8_t>(k_rec + k_rec_stride * s + 0x4C + 6 * i, 0xFF);
        limit_row(s, 0, 0, 0x13, 0x11, 48); limit_row(s, 1, 1, 0x13, 0x11, 52, 0x3F, 0x02000000);      // Braver, Cross-slash
        stats(s, 40, 40);
        const uint8_t commands[4] = { (uint8_t)first, 2, 4, 0x0D };
        for (int i = 0; i < 4; i++) wr<uint8_t>(k_rec + k_rec_stride * s + 0x4C + 6 * i, commands[i]);
        for (int i = 2; i < 8; i++) wr<uint8_t>(k_rec + k_rec_stride * s + 0xAC + i, 0x7F);
        const struct { uint32_t block, cols, rows; } lists[4] = { { 0x38, 1, 320 }, { 0x70, 3, 18 }, { 0xE0, 2, 12 }, { 0x118, 1, 3 } };
        for (const auto &l : lists) {
            const uint32_t b = k_cur + k_cur_stride * s + l.block;
            wr<uint32_t>(b + 8, l.cols); wr<uint32_t>(b + 0xC, 3); wr<uint32_t>(b + 0x1C, l.rows);
        }
    }
    for (int i = 3; i < 10; i++) g_ctx.actor_vars[i] = {};
    for (int i = 0; i < 320; i++) wr<uint16_t>(k_items + 6 * i, 0xFFFF);
    for (int i = 4; i < 6; i++) { g_ctx.actor_vars[i] = { 0, 0, 10, 10, 0, 0, 500, 500 }; g_ctx.actor_vars[i].index = (uint8_t)(i - 4); }
    for (int t = 0; t < 3; t++) std::memset(g_guest + k_scene_types + 0xB8 * t + 0x28, 0xFF, 16);
    wr<uint16_t>(k_selectable, 0x0037);
    return m;
}
static void takes(int type, int element, int rate) {
    wr<uint8_t>(k_scene_types + 0xB8 * type + 0x28, (uint8_t)element); wr<uint8_t>(k_scene_types + 0xB8 * type + 0x30, (uint8_t)rate);
}
// a side attack: slots 0 and 2 together, 1 alone
static void side_attack() {
    wr<uint8_t>(k_layout, 3);
    wr<uint16_t>(k_groups, 5); wr<uint16_t>(k_groups + 2, 0x3F0); wr<uint16_t>(k_groups + 4, 2);
}
// ---- reach: the weapon's kind, the enemies' rows, the Limits' own kind ----
enum { CUT = 0x400, PUNCH = 0x1000, SHOOT = 0x2000 };
static void weapon(int slot, int elements) { wr<uint16_t>(k_weapons + k_weapon_stride * slot + 0xE, (uint16_t)elements); }
static void away(int enemy, int row = 16) { wr<uint8_t>(k_actors + k_actor_stride * enemy + 0x4E, (uint8_t)row); }
static void limit_is(int slot, int i, int flags, int elements) {
    const uint32_t l = k_limits + k_rec_stride * slot + 0x1C * i;
    wr<uint8_t>(l + 0xC, (uint8_t)flags); wr<uint16_t>(l + 0x18, (uint16_t)elements);
}
static bool told_far(unsigned far) { return ff7_bm_json().find(",\"far\":" + std::to_string(far) + "}") != std::string::npos; }
static void live(int enemy, int offset, int elements) { wr<uint16_t>(k_actors + k_actor_stride * enemy + offset, (uint16_t)elements); }
static void turn(Game &m, int slot) { m.cmd = m.entry = m.target = m.mode = -1; m.list = 0; wr<uint8_t>(k_slot, (uint8_t)slot); st(1); }
static bool cast(const Game &m, int window, int i, int target, bool all) {
    return m.turns >= 1 && m.list == window && m.entry == i && ((m.mode & 4) != 0) == all && (all || m.target == target);
}
static bool ended_in_attack(const Game &m) { return m.turns == 1 && m.cmd == 1 && m.target >= 4; }   // after a list, too
static bool attacked(const Game &m) { return m.turns >= 1 && m.cmd == 1 && m.target >= 4 && m.list == 0; }
// kernel2's names, each its section and number: "8.1" is the command Attack
static void names() {
    static char text[14][8192];
    for (int sec = 8; sec < 14; sec++) {
        uint16_t *off = (uint16_t *)text[sec];
        int at = 512;
        for (int i = 0; i < 256; i++) {
            char n[12]; const int len = snprintf(n, sizeof n, "%d.%d", sec, i);
            off[i] = (uint16_t)at;
            for (int k = 0; k < len; k++) text[sec][at++] = (char)(n[k] - 0x20);
            text[sec][at++] = (char)0xFF;
        }
        kernel2_sections[sec] = text[sec];
    }
    kernel2_section_counter = 14;
}
static bool no_pick(int slot) { return !g_picks[slot].told; }
static bool picked(int slot, const char *name, int to) {
    return !no_pick(slot) && action_name(slot, g_picks[slot].a) == name && action_target(slot, g_picks[slot].a) == to;
}
// an action as the game keeps it; priority 0xFF takes it out
static void waiting(uint32_t at, int priority, int who, int command = 1, int attack = 0, int targets = 0x10, int order = 0) {
    wr<uint8_t>(at, (uint8_t)priority); wr<uint8_t>(at + 1, (uint8_t)order); wr<uint8_t>(at + 2, (uint8_t)who); wr<uint8_t>(at + 3, (uint8_t)command);
    wr<uint16_t>(at + 4, (uint16_t)attack); wr<uint16_t>(at + 6, (uint16_t)targets);
}
// as 0x432AA2 takes a chosen action
static void choose(int who, int command, int attack = 0, int targets = 0x10) {
    const uint32_t in = rd<uint32_t>(k_ring_in);
    waiting(k_ring + 8 * in, command == 0x14 ? 5 : 6, who, command, attack, targets);
    wr<uint32_t>(k_ring_in, (in + 1) & 15);
}
static void ring_empties() { wr<uint32_t>(k_ring_out, rd<uint32_t>(k_ring_in)); }   // on to the queue, or started
static void run(Game &m, int frames) { while (frames--) { ff7_bm_tick(); m.frame(); } }
static void until(Game &m, int state) { for (int i = 0; i < 1000 && st() != state; i++) run(m, 1); check(st() == state, "(the window opened)"); }
static void pause_over() { g_player_ms = now_ms() - k_auto_wait_ms - 1; }

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    // ---- a new goal while a button is down ----
    {
        Game m = fresh(1); ff7_booster_auto = 0;
        m.deaf = true;
        ff7_bm_tap(G_BACK, 0, 0);
        run(m, 2);
        check(g_pad == PAD_CANCEL, "a tap holds its button");
        ff7_bm_tap(77, 0, 0);          // a goal that does nothing replaces it mid-press
        run(m, 1);
        check(g_pad == 0, "a new tap lets go of the old one's button");
        run(m, 60);
        check(g_pad == 0 && g.goal == G_NONE, "and nothing stays held");
    }
    {
        Game m = fresh(1); ff7_booster_auto = 0;
        ff7_bm_tap(G_CMD, 0, 0); run(m, 40);
        check(m.cmd == 1 && st() == 0, "a tapped command opens its targets");
        ff7_bm_tap(G_TARGET, 5, 0); run(m, 40);
        check(m.target == 5 && m.turns == 1 && g_pad == 0, "a tapped enemy is the target");
    }
    // ---- auto battle ----
    {
        Game m = fresh(1); ff7_booster_auto = 0; run(m, 400);
        check(m.oks == 0, "off: it does nothing");
    }
    {
        Game m = fresh(1); run(m, 60);
        check(m.cmd == 1 && m.target == 4 && m.turns == 1, "it attacks the enemy the game aims at");
        check(m.oks == 2 && g_pad == 0, "with one OK for the command and one for the target");
    }
    {
        Game m = fresh(1); m.start = 1; run(m, 80);
        check(m.target == 4, "a hand on the party goes to an enemy");
    }
    {
        Game m = fresh(1); m.start = 1; wr<uint16_t>(k_tgt_mask, 0x0007); run(m, 400);
        check(m.turns == 0, "with no enemy to choose it never attacks the party");
    }
    {
        Game m = fresh(1); m.next = 6; run(m, 60);
        check(m.turns == 1 && m.mode == 6, "all enemies at once: just OK");
        m = fresh(1); m.next = 5; run(m, 400);
        check(m.turns == 0, "the whole party aimed at: left to the player");
    }
    {
        Game m = fresh(0x14); m.next = 5; m.start = 0; run(m, 120);
        check(m.cmd == 0x14 && m.limit == 1 && m.turns == 1, "a full gauge: the last Limit, where the game aims it");
        m = fresh(0x14); g_save.chars[0].learned_limit_break = 1; run(m, 120);
        check(m.limit == 0 && m.turns == 1, "only a learned Limit");
        m = fresh(0x14); m.reels = 3; run(m, 300);
        check(m.reels == 0 && m.turns == 1, "OK stops each reel");
    }
    // the gauge fills while OK on Attack isn't taken: that OK opens the Limits instead
    for (int mode : { 5, 1, 0 }) {     // for the party, for one of them, for an enemy
        Game m = fresh(1); m.next = mode; if (mode) m.start = 0;
        if (mode == 1) wr<uint16_t>(k_tgt_mask, 0x0007);
        m.deaf = true; run(m, 10); command(0, 0x14); m.deaf = false; run(m, 400);
        check(m.cmd == 0x14 && m.limit == 1 && m.turns == 1 && m.target == (mode ? 0 : 4), "a Limit that got ready while it chose Attack is used");
    }
    {
        Game m = fresh(1); m.reels = 3; m.next = 5; m.start = 0;
        m.deaf = true; run(m, 10); command(0, 0x14); m.deaf = false; run(m, 400);
        check(m.reels == 0 && m.turns == 1, "so are the reels");
        // the player's own Limit list is still the player's
        m = fresh(0x14); ff7_bm_tap(G_CMD, 0, 0); run(m, 40); pause_over(); run(m, 400);
        check(st() == 0x18 && m.turns == 0, "the player's own Limit list is left alone");
    }
    {
        Game m = fresh(1); ff7_bm_player_input(); run(m, 400);
        check(m.oks == 0, "it waits after the player's button");
        pause_over(); run(m, 60);
        check(m.turns == 1, "and goes on 3 seconds later");
    }
    {
        Game m = fresh(1); m.deaf = true; run(m, 2); check(g_pad == PAD_OK, "(a press is held)");
        ff7_bm_player_input(); run(m, 1);
        check(g_pad == 0 && g.goal == G_NONE, "the player's button ends its move at once");
    }
    {
        Game m = fresh(1);
        until(m, 0);   // its own attack, choosing the target
        ff7_bm_player_input(); run(m, 5);
        st(1); run(m, 3);              // the player goes back ...
        st(0); pause_over(); const int t = m.turns; run(m, 400);   // ... and picks another command
        check(m.turns == t, "a target the player's own command asks for is left alone");
        st(6); run(m, 400);
        check(st() == 6 && m.turns == t, "so is a list the player opened");
    }
    {
        Game m = fresh(1); until(m, 0);
        ff7_bm_tap(G_BACK, 0, 0); run(m, 1);
        until(m, 1);
        ff7_bm_tap(G_CMD, 0, 2); run(m, 60);
        check(m.cmd == 5 && st() == 0, "a tapped command after its own");
        pause_over(); run(m, 400);
        check(m.turns == 0, "stays the player's");
    }
    {
        Game m = fresh(1); until(m, 0);
        run(m, 20); st(0x13); const int o = m.oks; run(m, 400);
        check(m.oks == o, "a manipulated enemy's attacks are left to the player");
    }
    for (int gap : { 1, 8, 10, 30 }) {     // its window opens soon after a member's turn, the slot byte still theirs
        Game m = fresh(1); until(m, 0);
        for (int i = 0; i < 1000 && !m.turns; i++) run(m, 1);
        check(m.turns == 1, "(auto battle took a turn)");
        run(m, gap); st(0x13); run(m, 30);
        wr<uint8_t>(k_tgt_mode, 0);
        for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, 1);
        st(0); pause_over(); run(m, 400);
        check(m.turns == 1 && rd<uint8_t>(k_tgt_actor) == 1, "a manipulated enemy's target is left to the player");
    }
    {
        Game m = fresh(1); m.deaf = true; run(m, 2); check(g_pad == PAD_OK, "(a press is held)");
        g_mode.driver_mode = MODE_FIELD; run(m, 1);
        check(g_pad == 0 && g.goal == G_NONE, "the battle's end lets go of everything");
        run(m, 100);
        check(g_pad == 0, "outside battle it presses nothing");
    }
    {
        Game m = fresh(1); m.deaf = true; run(m, 2); check(g_pad == PAD_OK, "(a press is held)"); ff7_booster_auto = 0; run(m, 1);
        check(g_pad == 0 && g.goal == G_NONE, "switched off mid-press it lets go");
    }
    {
        wr<uint8_t>(k_slot, 0);
        bool drawn = true, own = true;
        for (int s : { -1, 0, 1, 2, 3, 4, 5, 6, 7, 0x18 }) { st(s); drawn &= !ff7_bm_undrawn_window(); }
        for (int s : { 0x13, 0x1A, 0x1B }) { st(s); own &= ff7_bm_undrawn_window() != 0; }
        check(drawn, "nobody choosing, the commands, targets and lists can do without the game's windows");
        check(own, "the reels and a manipulated enemy's attacks need the game's own");
        wr<uint8_t>(k_slot, 3); check(!ff7_bm_undrawn_window(), "not with nobody's turn"); st(-1);
    }
    // ---- an empty place in the party: the panels' numbers leave it out ----
    {
        const auto has = [](const char *what) { return ff7_bm_json().find(what) != std::string::npos; };
        const auto party = [](int a, int b, int c) { const int p[3] = { a, b, c }; for (int i = 0; i < 3; i++) g_save.party_members[i] = (char)p[i]; };
        const auto start = [&](int a, int b, int c) {
            Game m = fresh(1); ff7_booster_auto = 0; party(a, b, c);
            for (int i = 0; i < 3; i++) wr<uint8_t>(k_rec + k_rec_stride * i + 0x1B, (uint8_t)(10 + i));
            wr<uint16_t>(0x9A889E, 4); wr<uint8_t>(k_slot, 2); return m;
        };
        Game m = start(0, 3, 2);
        check(has("\"who\":2") && has("\"lim\":[10,11,12],\"ready\":4"), "a full party: the game's own numbers");
        m = start(0xFF, 3, 2);         // Cloud blown away
        check(has("\"who\":1") && has("\"lim\":[11,12,0],\"ready\":2"), "the first gone: the others move up");
        st(0); wr<uint8_t>(k_tgt_mode, 0); wr<uint16_t>(k_tgt_mask, 0x0036); wr<uint8_t>(k_tgt_actor, 1);
        check(has("\"cur\":0,\"mode\":0,\"mask\":51"), "so do the targets");
        wr<uint8_t>(k_tgt_actor, 4); check(has("\"cur\":4"), "the enemies keep theirs");
        m = start(0, 0xFF, 2); check(has("\"who\":1") && has("\"lim\":[10,12,0]"), "a gap in the middle");
        m = start(0xFF, 3, 2); wr<uint8_t>(k_slot, 1); check(has("\"who\":0"), "the second place is the first there");
        const auto to = [](int kind, int a) { Steer s; s.goal = (Goal)kind; s.a = a; s = tapped(s); return s.goal == G_NONE ? -1 : s.a; };
        check(to(G_TARGET, 0) == 1 && to(G_TARGET, 1) == 2 && to(G_TARGET, 2) == -1 && to(G_TARGET, 5) == 5, "a tapped target is who was tapped");
        check(to(G_SWITCH, 0) == 1 && to(G_SWITCH, 1) == 2 && to(G_CMD, 0) == 0 && to(G_LIST, 2) == 2, "a switch too, and nothing else changes");
        // what each is going to do
        m = start(0xFF, 3, 2); st(-1);
        for (int i = 0; i < 3; i++) g_picks[i] = Pick{};
        g_picks[1].told = g_picks[2].told = true; g_picks[1].a.command = 2; g_picks[1].a.targets = 1 << 4; g_picks[2].a.command = 4; g_picks[2].a.targets = 1 << 1;
        check(has("\"pick\":[{\"who\":0,\"to\":4,") && has("{\"who\":1,\"to\":0,"), "an action by its member's name, and for whom");
        g_picks[0].told = true; g_picks[2].a.targets = 1; check(has("\"pick\":[{\"who\":0,") && has("{\"who\":1,\"to\":-4,"), "none of, or for, one who is gone");
        for (Pick &p : g_picks) p = Pick{};
        party(0, 3, 2); check(to(G_TARGET, 0) == 0 && to(G_SWITCH, 2) == 2, "a full party: as before");
        // the flashback in Kalm: Young Cloud and Sephiroth are listed like anyone else
        m = start(9, 10, 0xFF); wr<uint8_t>(k_slot, 0); check(has("\"who\":0") && to(G_TARGET, 1) == 1, "a guest chooses, and the other is tapped");
        m = start(9, 2, 0xFF); wr<uint8_t>(k_slot, 0); check(has("\"who\":0") && to(G_TARGET, 0) == 0 && to(G_TARGET, 1) == 1, "a guest keeps their place");
        m = start(0, 0xFF, 10); wr<uint8_t>(k_slot, 2); check(has("\"who\":1") && to(G_TARGET, 1) == 2, "a guest after a gap");
        st(-1); party(0, 0, 0);
    }
    // ---- stances ----
    auto &who = g_ctx.actor_vars;
    {
        Game m = party(STANCE_ATTACK); learn(0, 6, CURE); learn(0, 6, FIRE3); who[1].currentHP = 10; run(m, 120);
        check(attacked(m), "attack only: no spells, whoever is hurt");
        m = party(STANCE_BALANCED); run(m, 120);
        check(attacked(m), "a stance without materia for it attacks");
    }
    {   // Aggressive
        Game m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, FIRE3); learn(0, 6, CURE); who[1].currentHP = 10; run(m, 200);
        check(cast(m, 6, FIRE3, 4, false), "aggressive: the strongest spell, and no healing");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, ICE); takes(1, 1, 2); run(m, 200);
        check(cast(m, 6, ICE, 5, false), "the element an enemy is weak to, on that enemy");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3); learn(0, 6, BOLT); takes(0, 0, 6); takes(1, 0, 4); run(m, 200);
        check(cast(m, 6, BOLT, 4, false), "not one they absorb or halve, however strong");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3); takes(0, 0, 5); takes(1, 0, 6); run(m, 200);
        check(attacked(m), "nothing that works on them: Attack");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3, 1); run(m, 200);
        check(cast(m, 6, FIRE3, 0, true) && (m.mode & 3) == 2, "with All, every enemy");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3, 1); takes(1, 0, 6); run(m, 200);
        check(cast(m, 6, FIRE3, 4, false), "with All, only one when another absorbs it");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].statusMask = S_REFLECT; run(m, 200);
        check(cast(m, 6, FIRE, 5, false), "not one with Reflect");
        m = party(STANCE_AGGRESSIVE); learn(0, 4, MATRA_MAGIC); learn(0, 4, ROULETTE); run(m, 200);
        check(cast(m, 4, MATRA_MAGIC, 0, true), "Enemy Skills too, but not Roulette");
        m = party(STANCE_AGGRESSIVE, 0x14); learn(0, 6, FIRE3); g_save.chars[0] = { 0x0003, 1 }; run(m, 200);
        check(m.cmd == 0x14 && m.limit == 1, "a ready Limit first");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[0].currentMP = 99; run(m, 200);
        check(attacked(m), "MP under a quarter and no Ether: Attack");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[0].statusMask = S_SILENCE; run(m, 200);
        check(attacked(m), "silenced: Attack");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); wr<uint8_t>(k_rec + 0x4C + 6 + 3, 2); run(m, 200);
        check(attacked(m), "Magic sealed: Attack");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); wr<uint8_t>(k_rec + 0x4C + 6, 0x15); run(m, 200);
        check(attacked(m), "W-Magic is left alone");
    }
    {   // Balanced
        Game m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, CURE2); learn(0, 6, FIRE3); run(m, 200);
        check(attacked(m), "balanced: everyone well, Attack, no attack magic");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, CURE2); who[2].currentHP = 499; run(m, 200);
        check(cast(m, 6, CURE, 2, false), "under half: the cheapest spell that is enough");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, CURE2); who[2].currentHP = 100; who[2].maxHP = 3000; run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "far down: the stronger one");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2, 1); for (int i = 0; i < 3; i++) who[i].currentHP = 200; run(m, 200);
        check(cast(m, 6, CURE2, 0, true) && (m.mode & 3) == 1, "several hurt, with All: the whole party");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2, 1); who[1].currentHP = 200; run(m, 200);
        check(cast(m, 6, CURE2, 1, false), "one hurt, with All: that one alone");
        m = party(STANCE_BALANCED); learn(0, 4, WHITE_WIND); who[1].currentHP = 200; run(m, 200);
        check(cast(m, 4, WHITE_WIND, 0, true), "White Wind heals too");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, LIFE); learn(0, 6, LIFE2); who[1].currentHP = 0; who[2].currentHP = 100; run(m, 200);
        check(cast(m, 6, LIFE, 1, false), "the fallen first");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].currentHP = 200; who[1].statusMask = S_REFLECT; run(m, 200);
        check(attacked(m), "no cure that Reflect would send to the enemy");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].currentHP = 200; who[1].statusMask = S_PETRIFY; run(m, 200);
        check(attacked(m), "nor for someone petrified");
        m = party(STANCE_BALANCED, 0x14); learn(0, 6, CURE); who[1].currentHP = 200; run(m, 200);
        check(cast(m, 6, CURE, 1, false), "healing before a ready Limit");
        m = party(STANCE_BALANCED); g_save.party_members[2] = (char)0xFF; who[2].currentHP = 0; learn(0, 6, LIFE); run(m, 200);
        check(attacked(m), "an empty place in the party is nobody to revive");
    }
    {   // two members, one hurt
        Game m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[2].currentHP = 300; run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "the first one heals");
        turn(m, 1); run(m, 200);
        check(attacked(m), "the second doesn't heal the same one again");
        turn(m, 0); run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "at the healer's next turn it counts for nothing any more");
        who[0].currentHP = 0; turn(m, 1); run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "nor when the healer fell first");
        // the cure happens: MP goes down, then HP up
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[2].currentHP = 300; run(m, 200);
        who[0].currentMP -= 24; run(m, 5); turn(m, 1); run(m, 200);
        check(attacked(m), "nor while it is being cast");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[2].currentHP = 300; run(m, 200);
        who[0].currentMP -= 24; run(m, 5); who[2].currentHP = 1000; run(m, 5); who[2].currentHP = 50; turn(m, 1); run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "healed and hit again: the next one heals");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[2].currentHP = 300; run(m, 200);
        who[0].statusMask = 1u << 2; turn(m, 1); run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "the healer put to sleep first: too");
        m = party(STANCE_BALANCED); learn(0, 6, LIFE); learn(1, 6, LIFE); who[2].currentHP = 0; run(m, 200);
        check(g_hook && g_hook->after_load, "(a save state hook)");
        g_hook->after_load(nullptr); turn(m, 1); run(m, 200);
        check(cast(m, 6, LIFE, 2, false), "a loaded state: nothing chosen before it counts");
    }
    {
        Game m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[0].currentMP = 60; who[2].currentHP = 300; run(m, 200);
        who[0].currentMP = 160; run(m, 5); who[0].currentMP = 136; who[2].currentHP = 1000; run(m, 5); who[2].currentHP = 450; turn(m, 1); run(m, 200);
        check(cast(m, 6, CURE2, 2, false), "an Ether for the healer in between: still seen when it is cast");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(1, 6, CURE2); who[1].currentHP = 100; who[2].currentHP = 450; until(m, 0);
        m.deaf = true; run(m, 30); check(g_sent[0].plan.members == 2, "(it aims at the worst hurt)");
        ff7_bm_tap(G_TARGET, 2, 0); run(m, 5); m.deaf = false; run(m, 100);
        check(m.target == 2 && g_sent[0].plan.kind == Plan::NONE, "a tap on another target: the others don't count on its plan");
        m = party(STANCE_DEFENSIVE); learn(0, 6, WALL); until(m, 0); m.deaf = true; run(m, 30); ff7_bm_player_input(); run(m, 5); m.deaf = false;
        g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 400);
        check(m.turns == 1 && m.list == 6 && m.entry == WALL && m.cmd == 2, "barriers the player interrupted don't count as cast");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(0, 6, LIFE); who[1].currentHP = 300; who[2].currentHP = 400;
        wr<uint16_t>(k_selectable, 0x35); wr<uint16_t>(k_tgt_mask, 0x35); run(m, 300);
        check(cast(m, 6, CURE2, 2, false), "one blown out of the battle is nobody to heal, the others are");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); learn(0, 6, LIFE); who[1].currentHP = 0; who[2].currentHP = 400;
        wr<uint16_t>(k_selectable, 0x35); wr<uint16_t>(k_tgt_mask, 0x35); run(m, 300);
        check(cast(m, 6, CURE2, 2, false), "nor to revive");
        m = party(STANCE_BALANCED); learn(0, 6, LIFE); wr<uint8_t>(entry_of(0, 6, LIFE) + 4, 3); wr<uint8_t>(entry_of(0, 6, LIFE) + 5, 5); who[1].currentHP = 0; run(m, 200);
        check(cast(m, 6, LIFE, 1, true), "Life with Quadra Magic: on the side");
        m = party(STANCE_BALANCED); side_attack(); learn(0, 6, LIFE); wr<uint8_t>(entry_of(0, 6, LIFE) + 4, 3); wr<uint8_t>(entry_of(0, 6, LIFE) + 5, 5);
        who[1].currentHP = who[2].currentHP = 0; run(m, 200);
        check(cast(m, 6, LIFE, 0, true) && g_sent[0].plan.members == 4, "of two fallen, for the one on the caster's side");
        m = party(STANCE_BALANCED); side_attack(); learn(0, 6, LIFE); wr<uint8_t>(entry_of(0, 6, LIFE) + 4, 3); wr<uint8_t>(entry_of(0, 6, LIFE) + 5, 5);
        who[1].currentHP = 0; run(m, 200);
        check(attacked(m), "not when the only one is out of its reach");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].maxHP = 9999; who[1].currentHP = 700; run(m, 200);
        check(cast(m, 6, CURE, 1, false), "a weak Cure for one nearly down, whatever their most HP");
        for (bool all : { false, true }) {     // while an enemy's attack plays the game takes no presses
            m = party(STANCE_BALANCED); learn(0, 6, CURE2, all); who[1].currentHP = 100; if (all) who[2].currentHP = 200;
            until(m, 0); m.deaf = true; run(m, 80); who[1].currentHP = 0; if (all) who[2].currentHP = 1000; run(m, 20); m.deaf = false; run(m, 400);
            check(ended_in_attack(m), all ? "nor All, when the worst of them fell" : "the one to heal fell while OK was ignored: no cure for them");
        }
        m = party(STANCE_BALANCED); learn(0, 6, LIFE); who[1].currentHP = 0; until(m, 0); m.deaf = true; run(m, 80); who[1].currentHP = 500; run(m, 20);
        m.deaf = false; run(m, 400);
        check(ended_in_attack(m), "the fallen one stood up meanwhile: no Life");
        m = party(STANCE_BALANCED, 0x14); learn(0, 4, WHITE_WIND); who[0].maxHP = 3000; who[0].currentHP = 40; run(m, 200);
        check(m.cmd == 0x14, "no White Wind for next to nothing");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); takes(0, 0, 6); until(m, 0); wr<uint16_t>(k_tgt_mask, 0x0017); wr<uint16_t>(k_selectable, 0x0017); run(m, 400);
        check(ended_in_attack(m) && m.target == 4, "its enemy fell and the other absorbs it: Attack");
    }
    for (int gap : { 1, 5, 8, 12 }) {      // the player took over, then a manipulated enemy's window
        Game m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].currentHP = 100; until(m, 0); ff7_bm_player_input(); run(m, 3);
        st(-1); run(m, gap); st(0x13); run(m, 3); st(0);
        wr<uint8_t>(k_tgt_mode, 0); for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, 5);
        m.from = 0x13; g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 400);
        check(st() == 0 && m.turns == 0, "a manipulated enemy's target is never cancelled");
    }
    {   // side and pincer attacks: "all" is one group
        Game m = party(STANCE_BALANCED); side_attack(); learn(1, 6, CURE2, 1); who[0].currentHP = who[2].currentHP = 100; turn(m, 1); run(m, 200);
        check(m.list == 6 && !(m.mode & 4) && m.target != 1, "side attack: no All that reaches only the healthy caster");
        m = party(STANCE_BALANCED); side_attack(); learn(1, 4, WHITE_WIND); who[0].currentHP = 100; turn(m, 1); run(m, 200);
        check(attacked(m), "nor White Wind");
        m = party(STANCE_BALANCED); side_attack(); learn(0, 6, CURE2, 1); who[0].currentHP = who[2].currentHP = 100; turn(m, 0); run(m, 200);
        check(cast(m, 6, CURE2, 0, true) && g_sent[0].plan.members == 5, "All for the two who stand together");
        m = party(STANCE_DEFENSIVE); side_attack(); learn(1, 4, BIG_GUARD); who[1].statusMask = 3u << 16; turn(m, 1); run(m, 200);
        check(attacked(m), "no Big Guard for a caster who has it, out of the others' reach");
    }
    {   // what doesn't work on someone
        Game m = party(STANCE_BALANCED); learn(0, 6, CURE2, 1); who[0].currentHP = who[1].currentHP = 300; who[2].statusMask = S_REFLECT; run(m, 200);
        check(m.list == 6 && !(m.mode & 4), "no All with Reflect on one of them");
        m = party(STANCE_DEFENSIVE); learn(0, 6, WALL, 1); who[2].statusMask = S_REFLECT; run(m, 200);
        check(cast(m, 6, WALL, 0, false), "nor barriers");
        m = party(STANCE_DEFENSIVE); learn(0, 6, WALL, 1); for (int i = 0; i < 3; i++) who[i].statusMask = S_RESIST; run(m, 200);
        check(attacked(m), "no barriers for those with Resist");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].currentHP = 100; who[1].statusMask = S_SHIELD; run(m, 200);
        check(attacked(m), "no cure for one with Shield");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3); learn(0, 6, ICE); live(4, 0x26, 0x800D); live(5, 0x26, 0x800D); run(m, 200);
        check(cast(m, 6, ICE, 4, false), "not what an enemy has begun to absorb");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE3); live(4, 0x54, 1); who[5].statusMask = S_SHIELD; run(m, 200);
        check(attacked(m), "nor what has stopped working on them");
        m = party(STANCE_BALANCED); g_save.party_members[1] = 9; learn(0, 6, CURE); who[1].currentHP = 100; run(m, 200);
        check(cast(m, 6, CURE, 1, false), "a guest (young Cloud, Sephiroth) is healed too");
    }
    {   // Defensive
        Game m = party(STANCE_DEFENSIVE); learn(0, 6, CURE); learn(0, 6, WALL); who[1].currentHP = 650; run(m, 200);
        check(cast(m, 6, CURE, 1, false), "defensive: heals under 70 %, before barriers");
        m = party(STANCE_DEFENSIVE); learn(0, 6, BARRIER); learn(0, 6, WALL); learn(0, 6, REGEN); who[0].statusMask = 3u << 16; run(m, 200);
        check(cast(m, 6, WALL, 1, false), "the spell that adds most, on someone without it");
        turn(m, 0); run(m, 200);
        check(attacked(m), "then an attack, not barriers again");
        turn(m, 0); run(m, 200);
        check(m.list == 6 && m.entry == WALL, "and barriers the turn after");
        m = party(STANCE_DEFENSIVE); learn(0, 6, WALL); learn(0, 4, BIG_GUARD); run(m, 200);
        check(cast(m, 4, BIG_GUARD, 0, true), "Big Guard covers everyone");
        turn(m, 1); learn(1, 6, WALL); run(m, 200);
        check(attacked(m), "the next one doesn't add to it");
        m = party(STANCE_DEFENSIVE); learn(0, 6, REGEN, 1); for (int i = 0; i < 3; i++) who[i].statusMask = 3u << 16; run(m, 200);
        check(cast(m, 6, REGEN, 0, true), "Regen once the barriers are up");
        m = party(STANCE_DEFENSIVE); learn(0, 6, WALL); who[0].currentMP = 90; run(m, 200);
        check(attacked(m), "no barriers with little MP");
        who[1].currentHP = 100; learn(0, 6, CURE); turn(m, 0); run(m, 200);
        check(cast(m, 6, CURE, 1, false), "but still healing");
    }
    {   // Ether
        Game m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 99; run(m, 200);
        check(cast(m, 5, 7, 0, false), "MP under a quarter: an Ether on oneself");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 100; run(m, 200);
        check(m.list == 6, "not at a quarter");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, CURE); ethers(7, 3, 9); who[0].currentMP = 9; run(m, 200);
        check(attacked(m), "nor for someone without a spell the stance uses");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 4, 2); ethers(8, 5, 2); ethers(9, 0, 9); who[0].currentMP = 9; run(m, 200);
        check(attacked(m), "Turbo Ethers, Elixirs and Potions are kept");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 9; wr<uint8_t>(k_rec + 0x4C + 6 + 3, 2); run(m, 200);
        check(attacked(m), "nor with Magic sealed");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); ethers(7, 3, 9); who[0].currentMP = 20; who[0].maxMP = 60; who[1].currentHP = 100; run(m, 200);
        check(cast(m, 5, 7, 0, false), "someone needs a cure that can't be paid: an Ether");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, LIFE); ethers(7, 3, 9); who[0].currentMP = who[0].maxMP = 30; who[1].currentHP = 0; run(m, 200);
        check(attacked(m), "not for a spell no Ether could pay for");
        m = party(STANCE_BALANCED); learn(0, 6, CURE2); ethers(7, 3, 9); who[0].currentMP = 20; who[0].maxMP = 70; who[1].currentHP = 300; who[1].statusMask = S_REFLECT; run(m, 200);
        check(attacked(m), "nor for a cure Reflect would send away");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 999; who[0].maxMP = 8000; run(m, 200);
        check(m.list == 6, "nor with 999 MP of 8000");
        m = party(STANCE_ATTACK); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 9; run(m, 200);
        check(attacked(m), "attack only never uses one");
    }
    {   // what can go wrong
        Game m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); wr<uint8_t>(entry_of(0, 6, FIRE) + 6, 2); run(m, 600);
        check(attacked(m), "a spell the open list blocks: back out and attack");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); m.stubborn = true; run(m, 6000);
        check(attacked(m), "a list that takes nothing: the same in the end");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 6); wr<uint8_t>(entry_of(0, 6, FIRE), 0xFF); run(m, 600);
        check(attacked(m), "a spell gone from the list: the same");
        m = party(STANCE_BALANCED); learn(0, 6, CURE); who[1].currentHP = 100; until(m, 0); who[1].currentHP = 0; run(m, 600);
        check(ended_in_attack(m), "the one to heal fell meanwhile: the same");
        m = party(STANCE_BALANCED); learn(0, 6, LIFE); who[1].currentHP = 0; wr<uint16_t>(k_tgt_mask, 0x0035); run(m, 600);
        check(ended_in_attack(m), "the game won't let the fallen one be aimed at: the same");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); takes(0, 0, 2); until(m, 0); wr<uint16_t>(k_tgt_mask, 0x0027); run(m, 300);
        check(cast(m, 6, FIRE, 5, false), "the enemy it was for fell: another");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); wr<uint8_t>(k_stale, 3); run(m, 30);
        check(m.oks == 0, "it waits while the menu isn't up to date");
        wr<uint8_t>(k_stale, 0); run(m, 200);
        check(cast(m, 6, FIRE, 4, false), "and goes on when it is");
    }
    {   // the player first
        Game m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 6); ff7_bm_player_input(); run(m, 60);
        check(st() == 6 && g_pad == 0 && m.turns == 0, "the player's button stops a spell in its list");
        st(1); run(m, 3); st(6); pause_over(); run(m, 400);
        check(st() == 6 && m.turns == 0, "a list the player opened stays theirs");
        // another spell picked in the list auto battle opened, another target than its own
        m = party(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, LIFE); who[1].currentHP = 100; who[2].currentHP = 0; wr<uint8_t>(entry_of(0, 6, LIFE), 0xFF);
        until(m, 6); learn(0, 6, LIFE); ff7_bm_player_input(); run(m, 5);
        m.list = 6; m.entry = LIFE; m.from = 6; m.aim_spell(attack_data(LIFE).target & ~0xCu);
        for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, 2);
        pause_over(); run(m, 400);
        check(m.turns == 0 && st() == 0 && rd<uint8_t>(k_tgt_actor) == 2, "a spell the player picks in its list stays theirs");
        g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 600);
        check(m.turns == 1, "left alone for long, it backs out and goes on");
        m = party(STANCE_BALANCED); learn(0, 6, LIFE); who[1].currentHP = 0;
        for (int i = 0; i < 4; i++) { ff7_bm_player_input(); run(m, 20); pause_over(); run(m, 8); }
        g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 300);
        check(cast(m, 6, LIFE, 1, false), "touched again and again, it still revives in the end");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 6); ff7_bm_tap(G_CMD, 0, 0); run(m, 30);
        check(st() == 6 && m.turns == 0, "a command tapped just as its list opened does nothing");
        g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 400);
        check(m.turns == 1, "and it goes on when nobody chooses");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, ICE); until(m, 6); ff7_bm_tap(G_LIST, ICE, 6); run(m, 60);
        check(m.entry == ICE && st() == 0, "an entry tapped in its list is chosen");
        ff7_bm_tap(G_TARGET, 5, 0); run(m, 60);
        check(cast(m, 6, ICE, 5, false), "and so is the target");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 6); ff7_bm_tap(G_BACK, 0, 0); run(m, 30);
        check(st() == 1 && m.turns == 0, "a tapped Back out of its list is obeyed");
        m = party(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 6); ff7_booster_auto = 0; run(m, 400);
        check(st() == 6 && g_pad == 0 && m.turns == 0, "switched off in a list it stops");
    }
    {   // a caster (Aerith's stats at level 27): magic wherever another would Attack, but not in Attack only
        const auto aerith = [&](int stance, int first = 1) { Game m = party(stance, first); stats(0, 37, 50); return m; };
        for (int stance = STANCE_AGGRESSIVE; stance < STANCE_COUNT; stance++) {
            Game m = aerith(stance); learn(0, 6, FIRE); learn(0, 6, FIRE3); run(m, 300);
            check(cast(m, 6, FIRE3, 4, false), "a caster casts their best attack spell");
            m = aerith(stance); learn(0, 6, FIRE); learn(0, 6, FIRE3); who[0].currentMP = 10; run(m, 300);
            check(cast(m, 6, FIRE, 4, false), "with little MP left, the one she can still pay");
            m = aerith(stance); learn(0, 6, FIRE); takes(0, 0, 4); takes(1, 0, 4); run(m, 300);
            check(m.list == 6 && m.entry == FIRE, "one the enemies half resist, too");
            m = aerith(stance); learn(0, 6, FIRE); takes(0, 0, 4); takes(1, 0, 4); learn(0, 6, ICE); run(m, 300);
            check(m.entry == ICE, "but not when another isn't resisted");
            m = aerith(stance); learn(0, 6, FIRE); takes(0, 0, 6); takes(1, 0, 6); g_ctx.actor_vars[5].index = 0; run(m, 300);
            check(attacked(m), "Attack when they absorb all she has");
            m = aerith(stance); learn(0, 6, FIRE); who[0].currentMP = 3; run(m, 300);
            check(attacked(m), "when she can pay for none");
            m = aerith(stance); learn(0, 6, FIRE); who[0].statusMask = S_SILENCE; run(m, 300);
            check(attacked(m), "when she is silenced");
            m = aerith(stance); run(m, 300);
            check(attacked(m), "when she has no spells");
            m = aerith(stance, 0x14); learn(0, 6, FIRE); run(m, 300);
            check(m.turns == 1 && m.cmd == 0x14, "a ready Limit comes first");
            m = aerith(stance); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 9; run(m, 300);
            check(m.list == 5, "low on MP an Ether first");
        }
        Game m = aerith(STANCE_BALANCED); learn(0, 6, CURE); learn(0, 6, FIRE); who[1].currentHP = 100; run(m, 300);
        check(cast(m, 6, CURE, 1, false), "she still heals first");
        m = aerith(STANCE_DEFENSIVE); learn(0, 6, WALL); learn(0, 6, FIRE); run(m, 300);
        check(cast(m, 6, WALL, 0, false), "and guards first");
        turn(m, 0); m.turns = 0; run(m, 300);
        check(cast(m, 6, FIRE, 4, false), "with a spell in between");
        m = aerith(STANCE_ATTACK); learn(0, 6, FIRE); learn(0, 6, FIRE3); run(m, 300);
        check(attacked(m), "Attack only is just that, for a caster too");
        m = aerith(STANCE_BALANCED); learn(1, 6, FIRE); turn(m, 1); run(m, 300);
        check(attacked(m), "the others Attack as before");
        // who is one
        const auto casts = [&](int str, int mag, int weapon_mag = 0, int spell = FIRE3) { aerith(STANCE_BALANCED); learn(0, 6, spell); stats(0, str, mag, weapon_mag); return casts_first(0); };
        check(casts(10, 13) && casts(16, 21) && casts(37, 50) && casts(73, 102), "Aerith at every level");
        check(!casts(20, 19) && !casts(46, 40) && !casts(43, 44) && !casts(50, 50) && !casts(100, 100), "the others by nature not");
        check(casts(44, 57), "anyone equipped for it");
        check(!casts(100, 100, 51), "not by the Magic a weapon adds");
        check(!casts(0, 0), "nor with no stats at all");
        aerith(STANCE_BALANCED); check(!casts_first(0), "nor without an attack spell");
        wr<uint8_t>(at(0, 0xD), 200); learn(0, 6, FIRE); check(!casts_first(0), "nor with one a weapon does twice as much as");
    }
    {   // the actions that wait, for the panels
        names();
        const auto quiet = [] {                // nobody's turn, nothing waiting, auto battle off
            Game m = party(STANCE_ATTACK); ff7_booster_auto = 0; st(-1);
            for (uint32_t i = 0; i < 64; i++) waiting(k_queue + 8 * i, 0xFF, 0);
            for (uint32_t i = 0; i < 3; i++) waiting(k_parked + 8 * i, 0xFF, 0);
            std::memset(g_guest + k_ring_in, 0, k_ring + 8 * 16 - k_ring_in);
            picks_reset(); run(m, 1);
            return m;
        };
        const auto later = [](Game &m) { for (Pick &p : g_picks) p.at -= k_pick_ms; run(m, 2); };
        Game m = quiet();
        check(ff7_bm_json().find("pick") == std::string::npos, "nothing waits, nothing is told");
        choose(0, 1); run(m, 1);
        check(picked(0, "8.1", 4), "the player's own Attack, auto battle off, and on whom");
        check(ff7_bm_json().find(",\"pick\":[{\"who\":0,\"to\":4,\"n\":\"8.1\"}]}") != std::string::npos, "in the snapshot, with the menu closed");
        later(m); later(m);
        check(picked(0, "8.1", 4), "all the time it is on its way to the queue");
        ring_empties(); waiting(k_queue + 8 * 63, 6, 0); later(m); later(m);
        check(picked(0, "8.1", 4), "and waits in it");
        waiting(k_queue + 8 * 63, 0xFF, 0); waiting(k_parked, 6, 0); later(m);
        check(picked(0, "8.1", 4), "and while its member can't move");
        waiting(k_parked, 0xFF, 0); run(m, 1);
        check(no_pick(0), "until it starts");
        m = quiet(); choose(0, 1); ring_empties(); run(m, 1);
        check(picked(0, "8.1", 4), "one that started in the same frame is told");
        run(m, 5); check(picked(0, "8.1", 4), "to be read");
        later(m); check(no_pick(0), "for two seconds");
        run(m, 5); check(no_pick(0), "and once");
        m = quiet(); choose(0, 1); ring_empties(); run(m, 1); choose(0, 2, FIRE, 0x20); run(m, 1);
        check(picked(0, "9.27", 5), "the member's next choice takes its place at once");
        m = quiet(); choose(0, 1); ring_empties(); waiting(k_queue, 6, 0); run(m, 1); waiting(k_queue, 6, 0xFF); later(m);
        check(no_pick(0), "one called off is no longer told");
        m = quiet(); waiting(k_queue, 3, 0); waiting(k_queue + 8, 6, 4); choose(0, 0xFF, 0, 0); run(m, 2);
        check(no_pick(0) && no_pick(1) && no_pick(2), "no counterattacks, enemies or turns without an action");
        m = quiet(); choose(0, 1); run(m, 1); who[0].currentHP = 0; run(m, 1);
        check(no_pick(0), "a member who falls does nothing more");
        m = quiet(); choose(0, 1); choose(1, 2, CURE, 1); choose(2, 0x0D, MATRA_MAGIC, 0x30); run(m, 1);
        const std::string j = ff7_bm_json();
        check(j.find("\"pick\":[{\"who\":0,\"to\":4,\"n\":\"8.1\"},{\"who\":1,\"to\":0,\"n\":\"9.0\"},{\"who\":2,\"to\":-2,\"n\":\"9.82\"}]") != std::string::npos,
              "all three at once");
        const auto told = [&](int command, int attack, int targets, const char *name, int to, const char *what) {
            Game m2 = quiet(); choose(0, command, attack, targets); run(m2, 1); check(picked(0, name, to), what);
        };
        told(2, CURE, 7, "9.0", -1, "a spell on the party");
        told(3, 2, 0x30, "9.58", -2, "a summon");
        told(3, 2, 0x37, "9.58", -3, "something on everyone");
        told(4, 3, 1, "10.3", 0, "an item on oneself");
        told(8, 130, 0x10, "11.2", 4, "a weapon thrown");
        told(0x14, 1, 0x10, "9.129", 4, "a Limit by its name");
        told(0x13, 0, 1, "8.19", -4, "Defend, for nobody");
        told(0x20, 0, 1, "8.11", 0, "a manipulated enemy's attack: Manipulate");
        told(1, 0, 0, "8.1", -4, "an attack without a target yet");
        m = quiet(); g_save.party_members[0] = 2; choose(0, 0x14, 0, 0x30); run(m, 1);
        check(picked(0, "8.20", -4), "Tifa's reels: Limit");
        g_save.party_members[0] = 0;
        // W-Magic: two actions, one after the other
        m = quiet(); choose(0, 0x15, FIRE, 0x10); choose(0, 0x15, ICE, 0x20); run(m, 1);
        check(picked(0, "9.27", 4), "of two spells the first");
        ring_empties(); waiting(k_queue, 6, 0, 0x15, ICE, 0x20, 0); waiting(k_queue + 8, 6, 0, 0x15, FIRE, 0x10, 255); later(m);
        check(picked(0, "9.27", 4), "also when the game's count starts over");
        waiting(k_queue + 8, 0xFF, 0); later(m);
        check(picked(0, "9.30", 5), "then the second");
        waiting(k_queue, 0xFF, 0); later(m); later(m);
        check(no_pick(0), "then nothing");
        // the ring's end, a loaded state, the end of the battle
        m = quiet(); wr<uint32_t>(k_ring_in, 15); ring_empties(); run(m, 1); check(no_pick(0), "nothing old from the ring");
        choose(0, 1); choose(1, 1); run(m, 1);
        check(rd<uint32_t>(k_ring_in) == 1 && picked(0, "8.1", 4) && picked(1, "8.1", 4), "round the ring's end");
        auto_after_load(nullptr); ring_empties(); waiting(k_queue, 6, 2, 2, BOLT); run(m, 1);
        check(no_pick(0) && no_pick(1) && picked(2, "9.33", 4), "a loaded state: what waits in it, nothing else");
        g_mode.driver_mode = MODE_BATTLE + 1; run(m, 1); g_mode.driver_mode = MODE_BATTLE;
        check(no_pick(2), "nothing after the battle");
        m = quiet(); ff7_booster_auto = 1; choose(0, 1); run(m, 1); ff7_booster_auto = 0; run(m, 2);
        check(picked(0, "8.1", 4), "and auto battle going off changes nothing");
    }
    // ---- enemies out of reach ----
    for (int stance = STANCE_ATTACK; stance < STANCE_COUNT; stance++) {
        const auto start = [&](int kind, int first = 1) { Game m = party(stance, first); weapon(0, kind); return m; };
        Game m = start(CUT); away(4); run(m, 80);
        check(attacked(m) && m.target == 5, "a sword goes for the enemy in reach");
        m = start(CUT); away(4, 15); run(m, 80);
        check(attacked(m) && m.target == 4, "a row below 16 is in reach");
        m = start(SHOOT); away(4); away(5); run(m, 80);
        check(attacked(m) && m.target == 4, "a gun reaches everyone");
        m = start(CUT); away(4); away(5); wr<uint8_t>(k_rec + 0x23, 4); run(m, 80);
        check(attacked(m) && m.target == 4, "so does Long Range");
        m = start(0); wr<uint16_t>(k_rec + 0x3C, PUNCH); away(4); away(5); run(m, 200);
        check(m.defended && m.turns == 1 && m.cmd == -1, "nobody in reach and no magic: Defend, by the member's own kind too");
        m = start(CUT); learn(0, 6, FIRE); away(4); away(5); run(m, 200);
        check(cast(m, 6, FIRE, 4, false) && !m.defended, "nobody in reach: an attack spell in every stance");
        m = start(CUT); learn(0, 6, FIRE); takes(0, 0, 4); takes(1, 0, 4); away(4); away(5); run(m, 200);
        check(cast(m, 6, FIRE, 4, false), "also one they half resist");
        m = start(CUT); learn(0, 6, FIRE); g_ctx.actor_vars[0].currentMP = 3; away(4); away(5); run(m, 200);
        check(m.defended && m.turns == 1, "without the MP: Defend");
        m = start(CUT); learn(0, 6, FIRE); m.stubborn = true; away(4); away(5); run(m, 6000);
        check(m.defended && m.turns == 1, "a spell the game won't take: Defend, not a lost attack");
        m = start(CUT); away(4); g_ctx.actor_vars[5].currentHP = 0; run(m, 200);
        check(m.defended, "a fallen enemy is nobody to reach");
        m = start(CUT, 0x18); m.next = 6; away(4); run(m, 80);
        check(m.turns == 1 && m.cmd == 0x18, "Slash-All with one of them in reach");
        m = start(CUT, 0x18); m.next = 6; away(4); away(5); run(m, 200);
        check(m.defended, "and with none");
        // Limits
        m = start(CUT, 0x14); limit_is(0, 0, 3, CUT); limit_is(0, 1, 3, CUT); m.next = 2; away(4); run(m, 200);
        check(m.limit == 1 && m.target == 5 && m.turns == 1, "a Limit goes for the enemy in reach");
        m = start(CUT, 0x14); limit_is(0, 0, 3, 0xFFFF); limit_is(0, 1, 3, CUT); m.next = 2; away(4); away(5); run(m, 200);
        check(m.limit == 0 && m.target == 4 && m.turns == 1, "the Limit that reaches, before the last one learned");
        m = start(CUT, 0x14); limit_is(0, 0, 3, CUT); limit_is(0, 1, 3, CUT); away(4); away(5); run(m, 200);
        check(m.defended && m.limit == -1, "no Limit that reaches: it is kept");
        m = start(CUT, 0x14); limit_is(0, 0, 3, CUT); limit_is(0, 1, 3, CUT); learn(0, 6, FIRE); away(4); away(5); run(m, 200);
        check(cast(m, 6, FIRE, 4, false), "... and a spell cast meanwhile");
        m = start(CUT, 0x14); limit_is(0, 0, 5, CUT); limit_is(0, 1, 5, CUT); m.next = 5; m.start = 0; away(4); away(5); run(m, 200);
        check(m.limit == 1 && m.turns == 1, "a Limit for the party isn't held back");
    }
    {   // told to the panels
        Game m = party(STANCE_ATTACK); ff7_booster_auto = 0; weapon(0, CUT); away(5); command(1, 5); command(2, 2);
        ff7_bm_tap(G_CMD, 0, 0); run(m, 40);
        check(st() == 0 && told_far(1u << 5), "the panels hear who Attack doesn't get to");
        away(5, 1); check(told_far(0), "and when it is back in reach");
        away(5); weapon(0, SHOOT); check(told_far(0), "nobody with a gun");
        m = party(STANCE_ATTACK); ff7_booster_auto = 0; weapon(0, SHOOT); away(5); command(1, 5);
        ff7_bm_tap(G_CMD, 0, 1); run(m, 40);
        check(m.cmd == 5 && told_far(1u << 5), "Steal is always by hand");
        m = party(STANCE_ATTACK); ff7_booster_auto = 0; weapon(0, CUT); learn(0, 6, FIRE); away(5);
        ff7_bm_tap(G_CMD, 0, 1); run(m, 40); ff7_bm_tap(G_LIST, FIRE, 6); run(m, 40);
        check(st() == 0 && told_far(0), "magic gets to everyone");
    }
    // ---- damage, whom to aim at, cures, Auto ----
    const auto arms = [](int slot, int attack, int hit = 255, int target = 0) {
        const uint32_t w = k_weapons + k_weapon_stride * slot;
        wr<uint8_t>(w, (uint8_t)target); wr<uint8_t>(w + 2, 0x11); wr<uint8_t>(w + 3, (uint8_t)hit); wr<uint16_t>(w + 0x12, 0xFFFF);
        wr<uint8_t>(at(slot, 0xD), (uint8_t)attack);
    };
    const auto fight = [&](int stance, int first = 1) {
        Game m = party(stance, first);
        auto_reset();
        attack(4, 3, 0x0D, 0x22, 0, 2, 0x7F, S_POISON, 0, 0xFDFF);              // Poisona
        attack(5, 15, 0x0D, 0x22, 0, 2, 0x7F, 0x068078FC, 0, 0xFDFF);           // Esuna
        for (uint32_t i = 0; i < 64; i++) waiting(k_queue + 8 * i, 0xFF, 0);
        for (uint32_t i = 0; i < 3; i++) waiting(k_parked + 8 * i, 0xFF, 0);
        std::memset(g_guest + k_ring_in, 0, k_ring + 8 * 16 - k_ring_in);
        std::memset(g_guest + k_ready, 0xFF, 16);
        for (int s = 0; s < 3; s++) arms(s, 40);
        for (int e = 4; e < 10; e++) wr<uint8_t>(at(e, 0x12), 8);
        return m;
    };
    enum { POISONA = 4, ESUNA = 5 };
    {
        fight(STANCE_ATTACK);
        // (40 + 70/32 * (40*30/32)) * 512 * 16 / 8192 = 114, the lowest roll 106
        check(weapon_damage(0, 4).hp == 106 && weapon_damage(0, 4).sure, "the game's damage, at its lowest");
        wr<uint16_t>(at(4, 0x20), 256); check(weapon_damage(0, 4).hp == 53, "defence");
        wr<uint16_t>(at(4, 0x20), 0); who[4].statusMask = 1u << 16; check(weapon_damage(0, 4).hp == 53, "Barrier");
        who[4].statusMask = 0; arms(0, 40, 255, 0x20); wr<uint32_t>(at(4, 4), 0x40); check(weapon_damage(0, 4).hp == 53, "a sword and the back row");
        arms(0, 40, 80); check(!weapon_damage(0, 4).sure, "one that may miss is not counted on");
        weapon(0, CUT); takes(0, 10, 6); check(weapon_damage(0, 4).hp == 0, "one that absorbs it");
        // magic: 6 * (50 + 30) * 512 * 8 / 8192 = 240
        check(magic_damage(0, FIRE, 4, false, false).hp == 225 && magic_damage(0, FIRE, 4, true, false).hp == 150, "a spell, at one and shared");
        check(magic_damage(0, FIRE, 5, false, true).hp == 112, "one of Quadra Magic's four");
    }
    {   // whom to attack
        Game m = fight(STANCE_ATTACK); run(m, 80); check(attacked(m) && m.target == 4, "enemies alike: where the hand is");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; run(m, 80); check(attacked(m) && m.target == 5, "the enemy nearest to falling");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; choose(1, 1, 0, 0x20); run(m, 80);
        check(attacked(m) && m.target == 4, "not one a waiting Attack fells");
        m = fight(STANCE_ATTACK); who[5].currentHP = 200; choose(1, 1, 0, 0x20); run(m, 80);
        check(attacked(m) && m.target == 5, "but one it leaves nearly down");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; choose(1, 1, 0, 0x20); who[1].statusMask = 1u << 2; run(m, 80);
        check(attacked(m) && m.target == 5, "a sleeping member's action isn't counted on");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; arms(1, 40, 60); choose(1, 1, 0, 0x20); run(m, 80);
        check(attacked(m) && m.target == 5, "nor one that may miss");
        m = fight(STANCE_ATTACK); who[4].currentHP = 200; who[5].currentHP = 210; choose(1, 2, FIRE, 0x30); run(m, 80);
        check(attacked(m) && m.target == 4, "a shared spell leaves both");
        m = fight(STANCE_ATTACK); who[4].currentHP = who[5].currentHP = 90; choose(1, 2, FIRE, 0x30); run(m, 80);
        check(attacked(m), "all as good as felled: somebody all the same");
        m = fight(STANCE_ATTACK); who[4].currentHP = 150; who[5].currentHP = 210; wr<uint16_t>(at(4, 0x20), 400); run(m, 80);
        check(attacked(m) && m.target == 5, "by the hits it takes, not the HP");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; weapon(0, CUT); away(5); run(m, 80);
        check(attacked(m) && m.target == 4, "and never one out of reach");
    }
    {   // what a spell is spent on
        Game m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, FIRE3); who[4].currentHP = who[5].currentHP = 9000; run(m, 200);
        check(cast(m, 6, FIRE3, 4, false), "the strong spell on strong enemies");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, FIRE3); who[4].currentHP = who[5].currentHP = 200; run(m, 200);
        check(cast(m, 6, FIRE, 4, false), "the cheap one for those nearly down");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 100; run(m, 200);
        check(attacked(m), "an Attack when it fells them as well");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].currentHP = 100; choose(1, 1, 0, 0x10); run(m, 200);
        check(cast(m, 6, FIRE, 5, false), "no spell on one that falls anyway");
        m = fight(STANCE_AGGRESSIVE); stats(0, 37, 50); learn(0, 6, FIRE); learn(0, 6, FIRE3); who[4].currentHP = who[5].currentHP = 100; run(m, 200);
        check(cast(m, 6, FIRE, 4, false), "a caster casts, a cheap one");
    }
    {   // Aggressive: what does the most, Attack (114 a hit with 40, 1069 with 160) or a spell (225 for Fire)
        const auto on = [&](int strength, int hp, int stance = STANCE_AGGRESSIVE) { Game m = fight(stance); arms(0, strength); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = hp; return m; };
        Game m = on(160, 9000); const int hit = weapon_damage(0, 4).hp; check(hit > 250 && hit < 1800, "(a strong arm)"); run(m, 200);
        check(attacked(m), "aggressive: Attack, when it does more than the spell");
        m = on(40, 9000); run(m, 200); check(cast(m, 6, FIRE, 4, false), "the spell, when that does more");
        m = on(160, 9000); learn(0, 6, FIRE3); run(m, 200); check(cast(m, 6, FIRE3, 4, false), "the stronger of two, when only that one does");
        // a weakness, and every enemy with All, count
        const auto between = [&] { int a = 40; while (a < 250) { arms(0, a); if (weapon_damage(0, 4).hp > 260) break; a++; } return a; };
        m = on(40, 9000); const int arm = between();
        m = on(arm, 9000); run(m, 200); check(attacked(m), "(Fire alone does less)");
        m = on(arm, 9000); takes(1, 0, 2); run(m, 200); check(cast(m, 6, FIRE, 5, false), "but more on one that is weak to it");
        m = on(arm - 5, 9000); learn(0, 6, FIRE, 1); const int both = 2 * magic_damage(0, FIRE, 4, true, false).hp; const bool more = both > weapon_damage(0, 4).hp / 0.9; run(m, 200);
        check(more && cast(m, 6, FIRE, 0, true), "or on all of them together");
        m = on(arm, 9000); who[0].statusMask = S_DARKNESS; arms(0, arm, 80); run(m, 200); check(cast(m, 6, FIRE, 4, false), "an Attack that misses half the time is worth half");
        m = on(arm, 9000); who[0].statusMask = S_FURY; run(m, 200); check(attacked(m), "Fury's misses are the spell's as well");
        // a cheaper spell isn't taken for the stronger one when only that beats the Attack
        m = on(arm, 9000); attack(28, 22, 0x0F, 0x22, 10, 0xFF, 0xFF, ~0u, 1, 0xFDFF); attack(29, 52, 0x0F, 0x22, 12, 0xFF, 0xFF, ~0u, 1, 0xFDFF); learn(0, 6, 28); learn(0, 6, 29); run(m, 200);
        check(cast(m, 6, 29, 4, false), "not a cheaper spell that an Attack does as much as");
        m = on(arm, 9000); stats(0, 37, 50); run(m, 200); check(cast(m, 6, FIRE, 4, false), "a caster still casts");
        m = on(160, 9000); ethers(7, 3, 9); who[0].currentMP = 9; run(m, 200); check(attacked(m), "no Ether for a spell that wouldn't be cast");
        m = on(40, 9000); ethers(7, 3, 9); who[0].currentMP = 9; run(m, 200); check(m.list == 5, "but for one that would");
        // Flash fells half of the time
        m = on(40, 9000); wr<uint8_t>(k_rec + 0x4C, 0x1A); check(first_command_does(0, false) > 8000, "Flash counts as Death on all, at half the hit rate");
        for (int e = 4; e < 6; e++) wr<uint32_t>(k_actor2 + k_actor2_stride * e + 0x34, 1); check(first_command_does(0, false) == 0, "and as nothing on those immune");
        for (int e = 4; e < 6; e++) wr<uint32_t>(k_actor2 + k_actor2_stride * e + 0x34, 0);
    }
    {   // Balanced and Defensive, when the fight is as good as won
        Game m = fight(STANCE_DEFENSIVE); learn(0, 6, WALL); who[4].currentHP = who[5].currentHP = 9000; run(m, 200); check(m.list == 6 && m.entry == WALL, "barriers in a fight that goes on");
        m = fight(STANCE_DEFENSIVE); learn(0, 6, WALL); who[4].currentHP = who[5].currentHP = 90; run(m, 200); check(attacked(m), "none when a round fells them all");
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE }) {
            const auto last = [&](uint32_t status) { Game n = fight(stance); learn(0, 6, POISONA); learn(0, 6, ESUNA); who[1].statusMask = status; who[4].currentHP = 90; who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); return n; };
            m = last(S_POISON); run(m, 200); check(attacked(m), "no Poisona when one Attack ends the fight");
            m = last(S_CONFUSED); run(m, 200); check(attacked(m), "nor Esuna");
            m = last(S_PETRIFY); run(m, 200); check(cast(m, 6, ESUNA, 1, false), "but for one turned to stone");
            m = last(S_POISON); who[4].currentHP = 900; run(m, 200); check(cast(m, 6, POISONA, 1, false), "Poisona when it doesn't");
        }
    }
    {   // ... and what the review of these found
        Game m = fight(STANCE_AGGRESSIVE); arms(0, 160); learn(0, 6, FIRE); who[4].currentHP = 50; who[5].currentHP = 9000; run(m, 200);
        check(attacked(m), "no weak spell on the strong enemy because the other is nearly down");
        m = fight(STANCE_AGGRESSIVE, 0x18); { int a = 40; do arms(0, a++); while (weapon_damage(0, 4, true).hp < 150); } learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 9000;
        const int each = weapon_damage(0, 4, true).hp; const bool more = each * 2 > 225 && each < 200; run(m, 200); check(more && m.cmd == 0x18 && !m.list, "Slash-All, when both together are more than the spell");
        m = fight(STANCE_AGGRESSIVE, 0x18); { int a = 40; do arms(0, a++); while (weapon_damage(0, 4, true).hp < 150); } learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 9000;
        wr<uint8_t>(k_layout, 4); wr<uint16_t>(k_groups, 0x10); wr<uint16_t>(k_groups + 2, 0x20); wr<uint16_t>(k_groups + 4, 7); run(m, 200);
        check(m.list == 6 && m.entry == FIRE, "but not in a pincer attack, where it gets to one");
        wr<uint8_t>(k_layout, 0);
        m = fight(STANCE_AGGRESSIVE); arms(0, 160); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 9000; wr<uint8_t>(k_weapons + 2, 0xA8); run(m, 200);
        check(attacked(m), "a last weapon counts as any other, not as the least it can do");
        // barriers: by what the party will do, not by spells nobody casts
        m = fight(STANCE_DEFENSIVE); for (int i = 0; i < 3; i++) learn(i, 6, FIRE3); learn(0, 6, WALL); who[4].currentHP = 3000; who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); run(m, 200);
        check(m.list == 6 && m.entry == WALL, "barriers, when only spells they don't cast would end it");
        m = fight(STANCE_DEFENSIVE); for (int i = 0; i < 3; i++) arms(i, 160); learn(0, 6, WALL); who[4].currentHP = 90; who[5].currentHP = 1200; wr<uint16_t>(at(5, 0x20), 460); run(m, 200);
        check(m.list == 6 && m.entry == WALL, "and when one of them is armoured");
        m = fight(STANCE_DEFENSIVE, 0x18); arms(0, 200); learn(0, 6, WALL); for (int e = 4; e < 10; e++) { g_ctx.actor_vars[e] = { 0, 0, 10, 10, 0, 0, 300, 300 }; } wr<uint16_t>(k_selectable, 0x03F7); run(m, 200);
        check(m.cmd == 0x18 && !m.list, "none when one Slash-All fells all six");
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_AUTO }) {
            const auto last = [&](uint32_t status, int first = 1) { Game n = fight(stance, first); learn(0, 6, POISONA); learn(0, 6, ESUNA); who[1].statusMask = status; who[4].currentHP = 90; who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); return n; };
            m = last(S_CONFUSED | S_POISON); run(m, 200); check(attacked(m), "two light statuses aren't stone");
            m = last(S_SLOWNUMB); who[2].currentHP = 0; run(m, 200); check(attacked(m), "nearly alone, but the Attack ends it");
            m = last(S_POISON, 0x14); run(m, 200); check(m.cmd == 0x14, "a sure Limit ends it as well");
            m = last(S_CONFUSED); stats(0, 37, 50); learn(0, 6, FIRE); run(m, 200); check(cast(m, 6, FIRE, 4, false), "and so does a caster's spell");
            m = last(S_PETRIFY); who[2].currentHP = 400; ethers(0, HI_POTION, 9); run(m, 200); check(cast(m, 6, ESUNA, 1, false), "the stone one first, also when a Potion could help another");
        }
    }
    for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_AUTO }) {   // a turn that ends the fight is the turn that is taken
        const auto one = [&](int hp, int first = 1) { Game n = fight(stance, first); who[4].currentHP = hp; who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); return n; };
        Game m = one(200); weapon(0, CUT); away(4); learn(0, 6, FIRE); who[1].currentHP = 300; ethers(0, HI_POTION, 9); run(m, 300);
        check(cast(m, 6, FIRE, 4, false) && !m.defended, "out of reach: the spell that ends it, not Defend, though someone is hurt"); away(4, 0);
        m = one(200); stats(0, 37, 50); learn(0, 6, FIRE); who[1].currentHP = 300; ethers(0, HI_POTION, 9); run(m, 300);
        check(cast(m, 6, FIRE, 4, false), "a caster: the spell that ends it, not an Attack that doesn't");
        m = one(245, 0x14); learn(0, 6, FIRE); learn(0, 6, ESUNA); who[1].statusMask = S_CONFUSED; run(m, 300);
        check(m.cmd == 0x14, "the Limit that ends it isn't saved for a spell that doesn't");
        m = one(100); stats(0, 37, 50); learn(0, 6, FIRE); learn(0, 6, ESUNA); who[4].statusMask = 1u << 17; takes(0, 0, 4); who[1].statusMask = S_CONFUSED; run(m, 300);
        check(cast(m, 6, ESUNA, 1, false), "a caster's halved spell doesn't end it: the cure"); takes(0, 0xFF, 0xFF);
        m = one(1200, 0x14); limit_row(0, 0, 0, 0x03, 0x11, 255); limit_row(0, 1, 1, 0x03, 0x11, 255); arms(0, 100); learn(0, 6, WALL); learn(0, 6, ESUNA); who[1].statusMask = S_CONFUSED; boss(); run(m, 300);
        check(m.cmd == 0x14, "nor barriers before the Limit that ends it");
        wr<uint16_t>(0x9A8754, 0); wr<uint32_t>(k_actor2 + k_actor2_stride * 4 + 0x34, 0);
        m = fight(stance, 0x14); limit_row(0, 0, 0x02, 0x03, 0x11, 64, 0xFF, ~0u, 0x1A); limit_row(0, 1, 0x7F, 0, 0, 0); learn(0, 6, ESUNA); who[1].statusMask = S_CONFUSED; who[4].currentHP = 90; choose(1, 1, 0, 0x10);
        who[1].statusMask = 0; who[2].statusMask = S_CONFUSED; who[5].currentHP = limit_damage(0, 5, 64, 0, 0xFFFF, false).hp + 10; const double worth = limit_pick(0).worth; const bool beside = worth >= who[5].currentHP; run(m, 300);
        check(beside && cast(m, 6, ESUNA, 2, false), "Blade Beam's sparks aren't counted on");
    }
    {
        Game m = fight(STANCE_AGGRESSIVE, 0x18); arms(0, 160); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 9000; wr<uint8_t>(k_weapons + 2, 0xA8); run(m, 200);
        check(m.cmd == 0x18 && !m.list, "a last weapon's Slash-All counts as any other's");
        m = fight(STANCE_AGGRESSIVE); arms(0, 160); learn(0, 6, FIRE); who[4].currentHP = 300; who[5].currentHP = 9000; wr<uint16_t>(at(4, 0x20), 460); check(weapon_target(0, 0x30, -1) == 4 && weapon_damage(0, 4).hp < 225, "(the armoured one is nearest)"); run(m, 200);
        check(m.list == 6 && m.entry == FIRE, "an Attack counts by the enemy it goes to, unless that one falls");
    }
    {   // a caster who heals keeps the MP for one heal: Cure2 24, Fire 4
        const auto mage = [&](int stance, int mp, int hp = 9000) { Game n = fight(stance); stats(0, 37, 50); learn(0, 6, FIRE); learn(0, 6, FIRE3); learn(0, 6, CURE2); who[0].maxMP = 100; who[0].currentMP = mp; who[4].currentHP = who[5].currentHP = hp; return n; };
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE }) {
            Game m = mage(stance, 100); run(m, 300); check(cast(m, 6, FIRE3, 4, false), "MP to spare: the strong spell");
            m = mage(stance, 60); run(m, 300); check(cast(m, 6, FIRE, 4, false), "a cheap one, when the strong one would take the heal's MP");
            m = mage(stance, 28); run(m, 300); check(cast(m, 6, FIRE, 4, false), "down to a heal's worth");
            m = mage(stance, 27); run(m, 300); check(attacked(m), "then an Attack");
            m = mage(stance, 27); who[1].currentHP = 200; run(m, 300); check(cast(m, 6, CURE2, 1, false), "and the heal when it is needed");
            m = mage(stance, 23); run(m, 300); check(cast(m, 6, FIRE, 4, false), "nothing to keep, when it can't pay for the heal any more");
            m = mage(stance, 27, 200); who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); run(m, 300); check(cast(m, 6, FIRE, 4, false), "the spell that ends the fight may take it");
            m = mage(stance, 27); weapon(0, CUT); away(4); away(5); run(m, 300); check(cast(m, 6, FIRE, 4, false) && !m.defended, "and so may one where an Attack can't reach"); away(4, 0); away(5, 0);
            m = mage(stance, 10); wr<uint8_t>(entry_of(0, 6, CURE2), 0xFF); run(m, 300); check(cast(m, 6, FIRE, 4, false), "one without a heal casts to the last");
            m = mage(stance, 27); for (int e : { 4, 5 }) wr<uint16_t>(at(e, 0x20), 510); run(m, 300); check(cast(m, 6, FIRE, 4, false), "and one whose Attack does as good as nothing");
            m = mage(stance, 60); for (int e : { 4, 5 }) wr<uint16_t>(at(e, 0x20), 510); run(m, 300); check(cast(m, 6, FIRE, 4, false), "who still casts a cheap one first");
        }
        Game m = mage(STANCE_AGGRESSIVE, 27); run(m, 300); check(cast(m, 6, FIRE, 4, false), "Aggressive casts to the last");
        m = mage(STANCE_AUTO, 27); run(m, 300); check(attacked(m), "on Auto the healer keeps it as well");
        // the Attack is sure to end it and Fire is not: planned and checked by the same stance
        m = mage(STANCE_AGGRESSIVE, 24, 90); who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); wr<uint8_t>(at(4, 0x4D), 10); attack(FIRE, 4, 0x0F, 0x22, 8, 100, 0xFF, ~0u, 1, 0xFDFF); ethers(7, 3, 9);
        check(weapon_fells(0) == 90 && !turn_ends_it(0, STANCE_AGGRESSIVE) && turn_ends_it(0, STANCE_BALANCED), "(only one stance ends it)");
        run(m, 300); check(m.list == 5, "an Ether planned in Aggressive isn't given up for what Balanced does");
        // out of reach the MP isn't kept, so the fight is as good as won
        m = mage(STANCE_DEFENSIVE, 60, 1860); learn(0, 6, BARRIER); who[5].currentHP = 0; wr<uint16_t>(k_selectable, 0x0017); weapon(0, CUT); weapon(2, CUT); away(4);
        check(nearly_won(0), "nearly won, with the spell a caster out of reach does cast"); run(m, 300); check(cast(m, 6, FIRE3, 4, false), "so no Barrier"); away(4, 0);
        m = mage(STANCE_AUTO, 27); learn(1, 6, CURE2); ff7_booster_stance_of[1] = STANCE_BALANCED; run(m, 300); check(cast(m, 6, FIRE, 4, false), "but not when somebody else is the healer"); ff7_booster_stance_of[1] = -1;
    }
    {   // Quadra Magic, a Limit, an enemy that falls meanwhile
        const auto quadra = [](int i) { wr<uint8_t>(entry_of(0, 6, i) + 4, 3); wr<uint8_t>(entry_of(0, 6, i) + 5, 7); };
        attack(20, 4, 0x0F, 0x22, 20, 0xFF, 0xFF, ~0u, 0, 0xFDFF);
        Game m = fight(STANCE_AGGRESSIVE); attack(20, 4, 0x0F, 0x22, 20, 0xFF, 0xFF, ~0u, 0, 0xFDFF);
        learn(0, 6, 20); quadra(20); learn(0, 6, FIRE3); who[4].currentHP = who[5].currentHP = 5000; run(m, 200);
        check(cast(m, 6, FIRE3, 4, false), "Quadra Magic's casts go to one of them each, not to all");
        m = fight(STANCE_ATTACK, 0x14); m.next = 2; g_save.chars[0] = { 0x0003, 1 }; who[4].currentHP = 90; who[5].currentHP = 9000; choose(1, 1, 0, 0x10); run(m, 200);
        check(m.limit >= 0 && m.target == 5, "no Limit on one that falls anyway");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 0); m.deaf = true; run(m, 10); who[4].currentHP = 0; m.deaf = false; run(m, 300);
        check(cast(m, 6, FIRE, 5, false), "an enemy that falls meanwhile: another, though it can still be aimed at");
    }
    {   // cures
        const auto ill = [&](int stance, uint32_t status) { Game m = fight(stance); learn(0, 6, POISONA); learn(0, 6, ESUNA); who[1].statusMask = status; return m; };
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE }) {
            Game m = ill(stance, S_POISON); run(m, 200); check(cast(m, 6, POISONA, 1, false), "Poisona for poison, not Esuna");
            m = ill(stance, S_SLOWNUMB | S_POISON); run(m, 200); check(cast(m, 6, ESUNA, 1, false), "Esuna for the grave one");
            m = ill(stance, S_POISON); who[2].statusMask = S_CONFUSED; run(m, 200); check(cast(m, 6, ESUNA, 2, false), "the gravest first");
            m = ill(stance, S_PETRIFY); run(m, 200); check(cast(m, 6, ESUNA, 1, false), "also one turned to stone");
            m = ill(stance, S_POISON); learn(0, 6, CURE2); who[2].currentHP = 200; run(m, 200); check(cast(m, 6, CURE2, 2, false), "the badly hurt before the poisoned");
            m = ill(stance, S_SLOWNUMB); learn(0, 6, CURE2); who[0].currentHP = 200; who[2].currentHP = 0; run(m, 200);
            check(cast(m, 6, ESUNA, 1, false), "nearly alone: the one turning to stone first");
            m = ill(stance, S_FURY | S_SADNESS); run(m, 200); check(ended_in_attack(m), "not for Fury and Sadness");
            m = ill(stance, S_POISON); wr<uint32_t>(k_actor2 + k_actor2_stride + 0x34, S_POISON); run(m, 200); check(ended_in_attack(m), "not one that stays, their equipment's");
            m = ill(stance, S_POISON | S_RESIST); run(m, 200); check(ended_in_attack(m), "nor through Resist");
            m = ill(stance, S_POISON | S_REFLECT); run(m, 200); check(ended_in_attack(m), "nor off Reflect");
            m = ill(stance, S_SILENCE); run(m, 200); check(ended_in_attack(m), "nor silence, for one with no magic");
            m = ill(stance, S_SILENCE); learn(1, 6, FIRE); run(m, 200); check(cast(m, 6, ESUNA, 1, false), "but for one with magic");
            m = ill(stance, S_POISON); choose(2, 2, POISONA, 2); run(m, 200); check(ended_in_attack(m), "nobody cures what a waiting cure does");
            m = ill(stance, S_PETRIFY); choose(2, 4, 9, 2); run(m, 200); check(ended_in_attack(m), "nor what a waiting Soft does");
            m = ill(stance, S_POISON); until(m, 0); who[1].statusMask = 0; run(m, 300); check(ended_in_attack(m), "well again meanwhile: given up");
            m = fight(stance); learn(0, 4, WHITE_WIND); who[1].statusMask = S_CONFUSED; run(m, 200); check(m.list == 4 && m.entry == WHITE_WIND, "White Wind cures as well");
            m = fight(stance); learn(0, 4, WHITE_WIND); who[1].statusMask = S_CONFUSED; who[2].statusMask = S_RESIST; run(m, 200); check(ended_in_attack(m), "not when it takes Resist away");
        }
        Game m = ill(STANCE_AGGRESSIVE, S_POISON); run(m, 200); check(ended_in_attack(m), "no cures in Aggressive");
    }
    {   // Auto
        const auto big = [](int hp) { who[4].currentHP = who[5].currentHP = who[4].maxHP = who[5].maxHP = hp; };
        const auto now = [](int slot) { return ff7_bm_stance_now(slot); };
        Game m = fight(STANCE_AUTO); big(500); run(m, 200);
        check(attacked(m) && now(0) == STANCE_ATTACK, "Auto: no magic, Attack only");
        check(now(1) == -1, "... and nothing told of one whose turn hasn't come");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, FIRE); run(m, 200);
        check(cast(m, 6, FIRE, 4, false) && now(0) == STANCE_AGGRESSIVE, "good magic and nobody in need: Aggressive");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, FIRE); who[0].currentMP = 90; run(m, 200);
        check(attacked(m) && now(0) == STANCE_ATTACK, "little MP: it is kept");
        m = fight(STANCE_AUTO); big(150); learn(0, 6, FIRE); run(m, 200);
        check(attacked(m) && now(0) == STANCE_ATTACK, "an easy fight: no MP spent");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE2); who[1].currentHP = 300; run(m, 200);
        check(cast(m, 6, CURE2, 1, false) && now(0) == STANCE_BALANCED, "someone badly hurt: Balanced");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE2); who[1].currentHP = 650; run(m, 200);
        check(attacked(m) && now(0) == STANCE_ATTACK, "a scratch is left");
        m = fight(STANCE_AUTO); big(9000); learn(0, 6, CURE2); who[1].currentHP = 650; run(m, 200);
        check(cast(m, 6, CURE2, 1, false) && now(0) == STANCE_DEFENSIVE, "but not in a long fight: Defensive");
        m = fight(STANCE_AUTO); big(9000); learn(0, 6, CURE); learn(1, 6, WALL); turn(m, 1); run(m, 200);
        check(cast(m, 6, WALL, 0, false) && now(1) == STANCE_DEFENSIVE, "whoever has Barrier gives it, healer or not");
        // losing HP
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE2); st(-1); run(m, 1); for (int i = 0; i < 3; i++) who[i].currentHP -= 320; turn(m, 0); run(m, 200);
        check(cast(m, 6, CURE2, 0, false) && now(0) == STANCE_DEFENSIVE, "losing a lot of HP: Defensive");
        for (int k = 0; k < 5; k++) { for (int i = 0; i < 3; i++) who[i].currentHP = 1000; choose(1, 1); run(m, 1); }
        ring_empties(); turn(m, 0); run(m, 200);
        check(now(0) == STANCE_ATTACK, "and out of it once that is over");
        // one healer
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 400; run(m, 200);
        check(attacked(m), "the better healer is left to it");
        turn(m, 1); run(m, 200); check(cast(m, 6, CURE2, 2, false) && now(1) == STANCE_BALANCED, "... who heals");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 100; run(m, 200);
        check(cast(m, 6, CURE, 2, false), "nearly down, and the healer not up yet: whoever can");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 100; wr<uint8_t>(k_ready, 1); wr<uint8_t>(k_ready + 1, 0xFF); run(m, 200);
        check(attacked(m), "but the healer when they are up");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 400; who[1].statusMask = S_SILENCE; run(m, 200);
        check(cast(m, 6, CURE, 2, false), "a silenced healer is none");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 400; who[1].currentMP = 3; run(m, 200);
        check(cast(m, 6, CURE, 2, false), "nor one out of MP");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, LIFE); learn(1, 6, CURE2); who[2].currentHP = 0; run(m, 200);
        check(cast(m, 6, LIFE, 2, false), "the one who can revive does");
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE2); learn(1, 6, CURE); ff7_booster_stance_of[1] = STANCE_BALANCED; who[2].currentHP = 400; run(m, 200);
        check(attacked(m), "one set to Balanced is the healer");
        check(now(1) == -1, "and no Auto to tell of");
        ff7_booster_stance_of[1] = STANCE_ATTACK; m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); who[2].currentHP = 400; run(m, 200);
        check(cast(m, 6, CURE, 2, false), "one set to Attack only isn't");
        ff7_booster_stance_of[1] = -1;
        m = fight(STANCE_AUTO); big(9000); learn(0, 6, POISONA); learn(1, 6, CURE2); ff7_booster_stance_of[0] = STANCE_BALANCED; for (int i = 0; i < 3; i++) who[i].currentHP = 600;
        turn(m, 1); run(m, 200); check(m.list == 6 && m.entry == CURE2 && now(1) == STANCE_DEFENSIVE, "one set to Balanced who can't heal isn't in the healer's place");
        m = fight(STANCE_AUTO); big(9000); learn(0, 6, CURE); learn(0, 6, WALL); learn(1, 6, WALL); turn(m, 1); run(m, 200);
        check(m.list == 6 && m.entry == WALL, "Barrier from another when the healer's stance has none");
        ff7_booster_stance_of[0] = -1;
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE); learn(1, 6, CURE2); learn(1, 6, LIFE); who[0].currentHP = 80; who[2].currentHP = 0; wr<uint8_t>(k_ready, 1); run(m, 200);
        check(cast(m, 6, CURE, 0, false), "two in need: the healer can't do both");
        // weapons that do nothing, or several hits
        for (int own : { (int)STANCE_AUTO, (int)STANCE_BALANCED, (int)STANCE_DEFENSIVE, (int)STANCE_ATTACK }) {
            m = fight(own); big(9000); learn(0, 6, CURE); learn(0, 6, FIRE3); for (int e : { 4, 5 }) wr<uint32_t>(at(e, 4), 0x100); run(m, 200);
            check(cast(m, 6, FIRE3, 4, false), "enemies no weapon hurts: a spell in every stance");
        }
        m = fight(STANCE_ATTACK); wr<uint32_t>(at(4, 4), 0x100); run(m, 80); check(attacked(m) && m.target == 5, "and the one it hurts, if there is one");
        m = fight(STANCE_AUTO); big(9000); learn(0, 6, BOLT); ethers(7, 3, 9); who[0].currentMP = 2; for (int s = 0; s < 3; s++) weapon(s, CUT); away(4); away(5); run(m, 200);
        check(m.list == 5, "nobody in reach and no MP: an Ether");
        m = fight(STANCE_AUTO, 0x1B); big(4000); learn(0, 6, FIRE); run(m, 200);
        check(m.cmd == 0x1B && now(0) == STANCE_ATTACK, "4x-Cut before a weaker spell");
        // an Ether, a Limit, Aerith, a loaded state
        m = fight(STANCE_AUTO); big(500); learn(0, 6, CURE2); ethers(7, 3, 9); who[0].currentMP = 30; run(m, 200);
        check(m.list == 5 && now(0) == STANCE_BALANCED, "a healer low on MP drinks an Ether");
        m = fight(STANCE_AUTO, 0x14); big(500); learn(0, 6, FIRE); g_save.chars[0] = { 0x0003, 1 }; run(m, 200);
        check(m.cmd == 0x14, "a Limit all the same");
        m = fight(STANCE_AUTO); big(150); stats(0, 37, 50); learn(0, 6, FIRE); run(m, 200);
        check(cast(m, 6, FIRE, 4, false) && now(0) == STANCE_AGGRESSIVE, "a caster casts on Auto too");
        g_hook->after_load(nullptr); check(now(0) == -1, "a loaded state starts over");
        m = fight(STANCE_AUTO); big(500); run(m, 200); ff7_booster_auto = 0; run(m, 2);
        check(now(0) == -1, "nothing told with auto battle off");
    }
    {   // Items: the player's setting, and never the last ones, by Ethers
        const auto low = [&](int setting, int count, bool is_boss) {
            Game m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[0].currentMP = 9; ethers(7, 3, count); ff7_booster_items = setting; if (is_boss) boss(); return m;
        };
        Game m = low(2, 4, false); run(m, 200); check(m.list == 5, "any fight: an Ether when there are more than three");
        m = low(2, 3, false); run(m, 200); check(attacked(m), "but not the last three");
        m = low(2, 2, false); ethers(9, 3, 2); run(m, 200); check(m.list == 5, "counted over all their places");
        m = low(2, 4, false); choose(1, 4, 3, 2); run(m, 200); check(m.list == 5, "one another is about to drink is gone from the list already");
        m = low(1, 9, false); run(m, 200); check(attacked(m), "boss fights: none in an ordinary one");
        m = low(1, 9, true); run(m, 200); check(m.list == 5, "but against a boss");
        m = low(1, 3, true); run(m, 200); check(attacked(m), "three are kept there, too");
        m = low(0, 99, true); run(m, 200); check(attacked(m), "never: none at all");
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[0].currentMP = 9; who[1].currentHP = 100; ethers(7, 3, 9); ff7_booster_items = 1; run(m, 200);
        check(attacked(m), "nor for a cure that can't be paid");
    }
    {   // the other items
        const auto item = [&](const Game &m, int i, int to) { return cast(m, 5, i, to, false); };
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_AUTO }) {
            Game m = fight(stance); ethers(0, HI_POTION, 9); ethers(2, POTION, 9); who[1].maxHP = 200; who[1].currentHP = 90; run(m, 200);
            check(item(m, 2, 1), "no healing spell: a Potion where that is enough");
            m = fight(stance); ethers(0, POTION, 9); ethers(2, HI_POTION, 9); who[1].currentHP = 250; run(m, 200); check(item(m, 2, 1), "a Hi-Potion where it isn't");
            m = fight(stance); ethers(0, X_POTION, 9); ethers(1, ELIXIR, 9); ethers(2, MEGALIXIR, 9); ethers(3, GREENS, 9); ethers(4, TENT, 9); wr<uint8_t>(k_items + 6 * 4 + 4, 2); who[1].currentHP = 100; run(m, 200);
            check(attacked(m), "never one that restores everything, one for the enemies, or one for the camp");
            m = fight(stance); ethers(0, POTION, 9); learn(0, 6, CURE2); who[1].currentHP = 250; run(m, 200); check(cast(m, 6, CURE2, 1, false), "a spell before an item");
            m = fight(stance); ethers(0, HI_POTION, 9); ethers(1, ETHER, 9); learn(0, 6, CURE2); who[0].currentMP = 3; who[1].currentHP = 250; run(m, 200); check(item(m, 0, 1), "no MP for it: the item, not an Ether for the next turn");
            m = fight(stance); ethers(0, HI_POTION, 9); learn(0, 6, CURE2); who[0].statusMask = S_SILENCE; who[1].currentHP = 250; run(m, 200); check(item(m, 0, 1), "nor a silence stops an item");
            m = fight(stance); ethers(3, PHOENIX, 9); ethers(0, HI_POTION, 9); who[1].currentHP = 0; who[2].currentHP = 200; run(m, 200); check(item(m, 3, 1), "Phoenix Down for the fallen first");
            m = fight(stance); ethers(3, PHOENIX, 9); learn(0, 6, CURE2); who[1].currentHP = 0; who[2].currentHP = 200; run(m, 200); check(item(m, 3, 1), "also from who only has a Cure");
            m = fight(stance); ethers(3, PHOENIX, 9); learn(0, 6, LIFE); who[1].currentHP = 0; run(m, 200); check(cast(m, 6, LIFE, 1, false), "Life before a Phoenix Down");
            m = fight(stance); ethers(3, PHOENIX, 9); who[1].currentHP = 200; run(m, 200); check(attacked(m), "no Phoenix Down on who is up");
            m = fight(stance); ethers(3, PHOENIX, 3); who[1].currentHP = 0; run(m, 200); check(attacked(m), "the last three of each are kept");
            m = fight(stance); ethers(3, PHOENIX, 1); ff7_booster_items_keep = 0; who[1].currentHP = 0; run(m, 200); check(item(m, 3, 1), "none, when the player says so");
            m = fight(stance); ethers(3, PHOENIX, 20); ff7_booster_items_keep = 20; who[1].currentHP = 0; run(m, 200); check(attacked(m), "or twenty");
            m = fight(stance); ethers(3, PHOENIX, 21); ff7_booster_items_keep = 20; who[1].currentHP = 0; run(m, 200); check(item(m, 3, 1), "and what is over them is used");
            m = fight(stance); ethers(3, PHOENIX, 9); ff7_booster_items = 0; who[1].currentHP = 0; run(m, 200); check(attacked(m), "never");
            m = fight(stance); ethers(3, PHOENIX, 9); ff7_booster_items = 1; who[1].currentHP = 0; run(m, 200); check(attacked(m), "not in an ordinary fight");
            m = fight(stance); ethers(3, PHOENIX, 9); ff7_booster_items = 1; boss(); who[1].currentHP = 0; run(m, 200); check(item(m, 3, 1), "but against a boss");
            // statuses
            m = fight(stance); ethers(0, REMEDY, 9); ethers(1, SOFT, 9); who[1].statusMask = S_SLOWNUMB; run(m, 200); check(item(m, 1, 1), "Soft for Slow-numb, not a Remedy");
            m = fight(stance); ethers(0, REMEDY, 9); who[1].statusMask = S_SLOWNUMB; run(m, 200); check(item(m, 0, 1), "a Remedy without one");
            m = fight(stance); ethers(1, SOFT, 9); who[2].statusMask = S_PETRIFY; run(m, 200); check(item(m, 1, 2), "Soft for one turned to stone");
            m = fight(stance); ethers(1, SOFT, 9); learn(0, 6, ESUNA); who[1].statusMask = S_SLOWNUMB; run(m, 200); check(cast(m, 6, ESUNA, 1, false), "Esuna before it");
            m = fight(stance); ethers(0, REMEDY, 9); ethers(2, HYPER, 9); who[1].statusMask = S_POISON; run(m, 200); check(attacked(m), "no Remedy for a Poison");
            m = fight(stance); ethers(0, REMEDY, 9); ethers(4, ANTIDOTE, 9); who[1].statusMask = S_POISON | S_REFLECT; run(m, 200); check(item(m, 4, 1), "an Antidote, and Reflect doesn't matter");
            m = fight(stance); ethers(4, ANTIDOTE, 9); who[1].statusMask = S_POISON | S_RESIST; run(m, 200); check(attacked(m), "none through Resist");
            m = fight(stance); ethers(4, EYE_DROP, 9); who[1].statusMask = S_BLIND; run(m, 200); check(item(m, 4, 1), "Eye drop for Darkness");
            m = fight(stance); ethers(0, HI_POTION, 9); who[1].currentHP = 200; who[1].statusMask = S_SHIELD; run(m, 200); check(attacked(m), "no Potion through a Shield");
            // the graver first, if only an item can help there
            m = fight(stance); ethers(1, SOFT, 9); learn(0, 6, POISONA); who[1].statusMask = S_SLOWNUMB; who[2].statusMask = S_POISON; run(m, 200); check(item(m, 1, 1), "Soft for Slow-numb before Poisona for another");
            m = fight(stance); ethers(1, SOFT, 9); learn(0, 6, POISONA); who[1].statusMask = S_SLOWNUMB | S_POISON; run(m, 200); check(item(m, 1, 1), "and for the same one");
            m = fight(stance); ethers(4, EYE_DROP, 9); learn(0, 6, POISONA); who[1].statusMask = S_BLIND; who[2].statusMask = S_POISON; run(m, 200); check(cast(m, 6, POISONA, 2, false), "else the spell");
            m = fight(stance); ethers(0, HI_POTION, 9); learn(0, 6, CURE2); who[1].currentHP = 50; who[1].statusMask = S_REFLECT; who[2].currentHP = 400; run(m, 200); check(item(m, 0, 1), "a Hi-Potion for one nearly down whom Cure2 would bounce off");
            m = fight(stance); ethers(0, HI_POTION, 9); learn(0, 6, CURE2); who[1].currentHP = 400; who[1].statusMask = S_REFLECT; who[2].currentHP = 350; run(m, 200); check(cast(m, 6, CURE2, 2, false), "not when they are only hurt");
            // the last blow
            m = fight(stance); ethers(0, HI_POTION, 9); who[4].currentHP = 50; who[5].currentHP = 0; who[1].currentHP = 400; run(m, 200); check(attacked(m), "no Potion when an Attack ends the fight");
            m = fight(stance); ethers(0, HI_POTION, 9); who[4].currentHP = who[5].currentHP = 50; who[1].currentHP = 400; run(m, 200); check(item(m, 0, 1), "one more enemy: it doesn't");
            const auto end = [&] { m = fight(stance); ethers(0, HI_POTION, 9); ethers(1, ETHER, 9); who[4].currentHP = 50; who[5].currentHP = 0; who[1].currentHP = 50; };
            end(); learn(0, 6, CURE2); who[0].currentMP = 3; run(m, 200); check(attacked(m), "nor an Ether then");
            end(); learn(0, 6, WALL); run(m, 200); check(attacked(m), "nor a barrier");
            end(); learn(0, 6, FIRE); stats(0, 37, 50); check(casts_first(0), "(a caster)"); run(m, 200); check(cast(m, 6, FIRE, 4, false), "a caster ends it with a spell");
            // the worst hurt first
            m = fight(stance); ethers(0, POTION, 9); learn(0, 6, CURE2); who[0].currentMP = who[0].maxMP = 300; who[1].maxHP = 2100; who[1].currentHP = 300; who[2].maxHP = 2000; who[2].currentHP = 590; run(m, 200);
            check(cast(m, 6, CURE2, 1, false), "Cure2 for the worst hurt, not a Potion for another");
            for (int items : { 0, 2 }) {
                m = fight(stance); ff7_booster_items = items; ethers(0, HI_POTION, 9); learn(0, 6, CURE2, 3); who[0].currentMP = who[0].maxMP = 300; for (int i = 0; i < 3; i++) { who[i].maxHP = 3000; who[i].currentHP = i == 1 ? 800 : 1300; } side_attack(); run(m, 200);
                check(cast(m, 6, CURE2, 1, false), "a side attack: Cure2 for the one apart and nearly down, not an item or the others");
            }
            m = fight(stance); ethers(3, PHOENIX, 9); who[4].currentHP = 50; who[5].currentHP = 0; who[1].currentHP = 0; run(m, 200); check(item(m, 3, 1), "but the fallen first");
            // what is on its way
            m = fight(stance); ethers(0, HI_POTION, 9); who[1].currentHP = 200; choose(2, 4, HI_POTION, 2); run(m, 200); check(attacked(m), "not a second for the same one, be it the player's");
            m = fight(stance); ethers(0, HI_POTION, 9); who[1].currentHP = 200; who[2].statusMask = S_CONFUSED; choose(2, 4, HI_POTION, 2); run(m, 200); check(item(m, 0, 1), "but don't count on one from the confused");
            m = fight(stance); ethers(3, PHOENIX, 9); who[1].currentHP = 0; choose(2, 4, PHOENIX, 2); run(m, 200); check(attacked(m), "nor a second Phoenix Down");
            for (uint32_t held : { S_PETRIFY, 1u << 2, 1u << 10, 1u << 25 }) {     // one who can't act keeps it: stone, asleep, stopped, paralysed
                m = fight(stance); ethers(3, PHOENIX, 9); who[1].currentHP = 0; who[2].statusMask = held; waiting(k_parked + 8 * 2, 6, 2, 4, PHOENIX, 2); run(m, 200); check(item(m, 3, 1), "but don't wait for one who can't act to revive them");
                m = fight(stance); ethers(0, HI_POTION, 9); who[1].currentHP = 200; who[2].statusMask = held; waiting(k_parked + 8 * 2, 6, 2, 4, HI_POTION, 2); run(m, 200); check(item(m, 0, 1), "nor to heal them");
            }
            m = fight(stance); ethers(3, PHOENIX, 9); who[0].currentHP = 0; run(m, 300); check(m.cmd < 0 && !m.list && st() == 1, "one who is down, though it isn't seen yet, chooses nothing");
            who[0].currentHP = 900; who[1].currentHP = 0; run(m, 200); check(item(m, 3, 1), "until they are up again");
            // who can be helped, when the worst hurt can't
            m = fight(stance); ethers(0, POTION, 9); who[1].maxHP = 1500; who[1].currentHP = 600; who[2].maxHP = 950; who[2].currentHP = 427; run(m, 200); check(item(m, 0, 2), "a Potion for the one it is enough for");
            m = fight(stance); ethers(1, SOFT, 9); who[1].statusMask = S_SLOWNUMB; choose(2, 4, SOFT, 2); run(m, 200); check(attacked(m), "nor a second Soft");
            // the list changes while it is open: given back to another place, or stolen
            m = fight(stance); ethers(5, PHOENIX, 9); who[1].currentHP = 0; until(m, 5); ethers(5, 0xFFFF, 0); ethers(2, PHOENIX, 9); run(m, 300); check(m.entry == 2 && m.target == 1, "found where it is now");
            m = fight(stance); ethers(5, PHOENIX, 4); who[1].currentHP = 0; until(m, 5); ethers(5, PHOENIX, 3); run(m, 600); check(ended_in_attack(m), "one stolen: the last three stay");
            m = fight(stance); ethers(5, PHOENIX, 9); who[1].currentHP = 0; until(m, 0); who[1].currentHP = 300; run(m, 600); check(m.target != 1, "up again meanwhile: not used");
            m = fight(stance); ethers(0, HI_POTION, 9); wr<uint8_t>(k_rec + 0x4C + 6 + 3, 0); m.cmd = -1; for (int i = 0; i < 16; i++) if (rd<uint8_t>(k_rec + 0x4C + 6 * i) == 4) wr<uint8_t>(k_rec + 0x4C + 6 * i, 0x17);
            who[1].currentHP = 100; run(m, 200); check(attacked(m), "W-Item is the player's");
        }
        for (int stance : { STANCE_ATTACK, STANCE_AGGRESSIVE }) {
            Game m = fight(stance); ethers(0, HI_POTION, 9); ethers(1, PHOENIX, 9); who[1].currentHP = 100; who[2].currentHP = 0; run(m, 200); check(attacked(m), "Attack only and Aggressive don't");
        }
        // on Auto who can cast is still the one to heal
        Game m = fight(STANCE_AUTO); ethers(0, HI_POTION, 9); learn(1, 6, CURE2); who[2].currentHP = 400; wr<uint8_t>(k_ready, 1); wr<uint8_t>(k_ready + 1, 0xFF); run(m, 200);
        check(attacked(m), "the healer is up and will see to it");
        m = fight(STANCE_AUTO); ethers(0, HI_POTION, 9); learn(1, 6, CURE2); who[1].currentHP = 0; who[2].currentHP = 200; run(m, 200); check(item(m, 0, 2), "the healer down: an item from the others");
        // ... but not with an item where another has the spell
        const auto ready = [&](int who_) { wr<uint8_t>(k_ready, (uint8_t)who_); wr<uint8_t>(k_ready + 1, 0xFF); };
        for (int healer_up : { 0, 1 }) {
            m = fight(STANCE_AUTO); ethers(3, PHOENIX, 9); learn(0, 6, LIFE); learn(1, 6, CURE2); who[2].currentHP = 0; if (healer_up) ready(1); run(m, 200); check(cast(m, 6, LIFE, 2, false), "Life before the healer's Phoenix Down");
            m = fight(STANCE_AUTO); ethers(3, PHOENIX, 9); learn(0, 6, LIFE); learn(1, 6, CURE2); who[2].currentHP = 0; who[1].currentHP = 400; if (healer_up) ready(1); run(m, 200); check(cast(m, 6, LIFE, 2, false), "also when the healer has someone to heal besides");
            m = fight(STANCE_AUTO); ethers(1, SOFT, 9); learn(0, 6, ESUNA); learn(1, 6, CURE2); who[2].statusMask = S_SLOWNUMB; if (healer_up) ready(1); run(m, 200); check(cast(m, 6, ESUNA, 2, false), "Esuna before the healer's Soft");
        }
        // barriers go on while the healer heals, whatever is in the bag
        m = fight(STANCE_AUTO); boss(); ethers(0, HI_POTION, 9); learn(0, 6, WALL); learn(1, 6, CURE2); who[2].currentHP = 400; ready(1); run(m, 200); check(m.list == 6 && m.entry == WALL, "Wall, and the healer heals");
        m = fight(STANCE_AUTO); boss(); ethers(4, ANTIDOTE, 9); learn(0, 6, WALL); learn(1, 6, ESUNA); who[2].statusMask = S_POISON; ready(1); run(m, 200); check(m.list == 6 && m.entry == WALL, "Wall, and the healer cures");
        // a mod's: Phoenix Down for all, a Potion that hurts
        m = fight(STANCE_BALANCED); ethers(0, HI_POTION, 9); item_row(HI_POTION, 1, 0x26, 25, 0xFF, ~0u, 0xFFFF, 0xFFFF); who[1].currentHP = 100; run(m, 200); check(attacked(m), "an item that does something else in a mod");
        fight(STANCE_BALANCED); wr<uint16_t>(k_rec + k_rec_stride + 0x42, 0x200); check(item_does(POTION, 0, 1).hp == 0, "nor on who absorbs healing");
        wr<uint16_t>(k_rec + k_rec_stride + 0x42, 0); check(item_does(POTION, 0, 1).hp == 100 && item_does(HI_POTION, 0, 1).hp == 500 && item_does(ETHER, 0, 1).mp == 100, "the amounts");
        // the smallest Ether that does
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); item_row(TURBO_ETHER, 1, 0x26, 25, 0xFF, ~0u, 0x200, 0xFFFE); ethers(0, TURBO_ETHER, 9); ethers(1, ETHER, 9); who[0].currentMP = 9; who[0].maxMP = 100; run(m, 200); check(m.list == 5 && m.entry == 1, "the smaller one when it is enough");
    }
    {   // a boss
        fight(STANCE_AUTO); check(!boss_fight(), "an ordinary fight");
        boss(); check(boss_fight(), "no running, and immune to Death and Slow-numb: a boss");
        wr<uint16_t>(0x9A8754, 1); check(!boss_fight(), "one that can be run from isn't");
        fight(STANCE_AUTO); wr<uint16_t>(0x9A8754, 9); wr<uint32_t>(k_actor2 + k_actor2_stride * 4 + 0x34, 1); check(!boss_fight(), "nor one only immune to Death");
        who[4].maxHP = 800000; wr<uint16_t>(0x9A8754, 1); check(boss_fight(), "unless with as much HP as the Weapons");
        const auto mini = [](int level, int hp, uint32_t immune) { who[4].level = level; who[4].maxHP = who[4].currentHP = hp; wr<uint32_t>(k_actor2 + k_actor2_stride * 4 + 0x34, immune); return boss_fight(); };
        check(mini(26, 4000, 0x2E07CC1) && mini(32, 3500, 1) && mini(45, 7000, 1) && mini(25, 15000, 0x2001), "mini-bosses: Midgar Zolom, Dragon, Behemoth, Tonberry");
        check(!mini(27, 1200, 1) && !mini(18, 800, 1) && !mini(36, 360, 0x2001) && !mini(42, 2400, 0x2001), "not Zuu, Harpy, a Chocobo, the Mystery Ninja");
        check(!mini(22, 1500, 0) && !mini(41, 10000, 0), "nor one that can be killed at a stroke");
        mini(26, 4000, 1); who[4].currentHP = 0; check(!boss_fight(), "nor a mini-boss that has fallen");
        mini(59, 800000, 0x2001);
        wr<uint16_t>(0x9A88A6, 0x40); check(!boss_fight(), "but not in the arena");
        wr<uint16_t>(0x9A88A6, 0); wr<uint8_t>(at(4, 8), 0xFF); check(!boss_fight(), "an empty place is nobody");
        const auto now = [](int slot) { return ff7_bm_stance_now(slot); };
        const auto hp = [](int n) { who[4].currentHP = who[5].currentHP = who[4].maxHP = who[5].maxHP = n; };
        Game m = fight(STANCE_AUTO); hp(700); learn(0, 6, CURE); learn(0, 6, WALL); run(m, 200);
        check(attacked(m), "Auto: no barriers in an ordinary fight");
        m = fight(STANCE_AUTO); hp(700); boss(); learn(0, 6, CURE); learn(0, 6, WALL); run(m, 200);
        check(cast(m, 6, WALL, 0, false) && now(0) == STANCE_DEFENSIVE, "at once against a boss");
        m = fight(STANCE_AUTO); hp(500); learn(0, 6, FIRE); who[0].currentMP = 90; run(m, 200); check(attacked(m), "MP kept in an ordinary fight");
        m = fight(STANCE_AUTO); hp(500); boss(); learn(0, 6, FIRE); who[0].currentMP = 110; run(m, 200); check(cast(m, 6, FIRE, 4, false), "and spent on a boss");
    }
    {   // which Limit, and when
        const auto ready = [&](int stance) { Game m = fight(stance, 0x14); m.next = 2; for (int e : { 4, 5 }) who[e].currentHP = who[e].maxHP = 9000; return m; };
        const auto healing_wind = [](int i) { limit_row(0, i, 0x0E, 0x15, 0x24, 16, 0xFF, ~0u, 0xFF, 0xFF, 0x200); };
        const auto seal_evil = [](int i) { limit_row(0, i, 0x0F, 0x17, 0x22, 0, 0x3F, 0x480); };
        const auto none = [](int i) { wr<uint8_t>(k_rec + 0xAC + i, 0x7F); };
        Game m = ready(STANCE_ATTACK); run(m, 200); check(m.limit == 1, "the stronger one");
        m = ready(STANCE_ATTACK); limit_row(0, 1, 9, 0x13, 0x23, 32, 0xFF, ~0u, 0xFF, 0xFF, 0x20, 0xFFFE); run(m, 200); check(m.limit == 0, "Big Shot, not Mindblow");
        const auto barret = [&] { limit_row(0, 0, 8, 0x17, 0x11, 54); limit_row(0, 1, 0x0A, 0x13, 0x11, 0, 0x3F, 1); };
        m = ready(STANCE_ATTACK); barret(); m.next = 6; run(m, 200); check(m.limit == 1, "Hammerblow on a strong enemy it kills");
        m = ready(STANCE_ATTACK); barret(); m.next = 6; for (int e : { 4, 5 }) wr<uint32_t>(k_actor2 + k_actor2_stride * e + 0x34, 1); run(m, 200);
        check(m.limit == 0, "not on those immune to Death: Grenade Bomb");
        m = ready(STANCE_ATTACK); limit_row(0, 0, 4, 0x97, 0x11, 26, 0xFF, ~0u, 0, 6); limit_row(0, 1, 5, 0x17, 0x11, 0, 0x3F, 1); m.next = 6; run(m, 200);
        check(m.limit == 1, "Finishing Touch where it kills them all");
        m = ready(STANCE_ATTACK); limit_row(0, 0, 4, 0x97, 0x11, 26, 0xFF, ~0u, 0, 6); limit_row(0, 1, 5, 0x17, 0x11, 0, 0x3F, 1); m.next = 6;
        for (int e : { 4, 5 }) wr<uint32_t>(k_actor2 + k_actor2_stride * e + 0x34, 1); run(m, 200);
        check(m.limit == 0, "Meteorain where it doesn't");
        // the damage: 114 * 48 / 16, the lowest roll
        ready(STANCE_ATTACK); check(limit_worth(0, 0).worth == 320, "as strong as it is");
        choose(1, 0x14, 0, 0x10); check(enemies_after(0).left[4] == 9000 - 320, "and counted on once chosen");
        limit_row(1, 0, 4, 0x97, 0x11, 26, 0xFF, ~0u, 0, 6); wr<uint16_t>(k_ring + 4, 4); check(enemies_after(0).left[4] == 9000, "not one that hits anybody");
        // Aerith's
        for (int stance = 0; stance < STANCE_COUNT; stance++) {
            m = ready(stance); healing_wind(0); seal_evil(1); m.next = 5; m.start = 0; for (int i = 0; i < 3; i++) who[i].currentHP = 600; run(m, 200);
            check(m.limit == 0, "Healing Wind when the party is hurt");
            m = ready(stance); healing_wind(0); seal_evil(1); m.next = 6; run(m, 200); check(m.limit == 1, "Seal Evil when not");
            m = ready(stance); healing_wind(0); none(1); learn(0, 6, FIRE); m.next = 5; m.start = 0; run(m, 200);
            check(stance == STANCE_ATTACK ? m.limit == 0 : cast(m, 6, FIRE, 4, false) && m.limit == -1, "only Healing Wind and nobody hurt: kept, and a spell cast");
            m = ready(stance); healing_wind(0); none(1); m.next = 5; m.start = 0; run(m, 200); check(m.limit == 0, "without a spell it is used all the same");
        }
        m = ready(STANCE_BALANCED); healing_wind(0); none(1); learn(0, 6, CURE2); m.next = 5; m.start = 0; who[1].currentHP = 100; run(m, 200);
        check(m.limit == 0 && g_sent[0].plan.members == 7, "the Limit before a Cure");
        check(ally(1, 2).hp == 600, "and the others count on it");
        m = ready(STANCE_BALANCED); healing_wind(0); none(1); learn(0, 6, LIFE); m.next = 5; who[1].currentHP = 0; run(m, 200); check(cast(m, 6, LIFE, 1, false), "but Life for the fallen");
        m = ready(STANCE_BALANCED); limit_row(0, 0, 0x13, 0x15, 0x08, 32, 0x7F, 1, 0xFF, 0xFF, 0x200, 0xF7FF); none(1); learn(0, 6, LIFE); m.next = 5; m.start = 0; who[1].currentHP = 0; run(m, 200);
        check(m.limit == 0, "unless Pulse of Life does it");
        // kept for later
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); run(m, 200); check(m.limit == 1, "healthy enemies: used");
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 100; run(m, 200); check(cast(m, 6, FIRE, 4, false), "enemies nearly down: a spell will do");
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 100; boss(); run(m, 200); check(m.limit == 1, "never kept against a boss");
        const auto behemoth = [](int hp) {
            who[4].level = 45; who[4].maxHP = 7000; who[4].currentHP = hp; who[5].currentHP = 0;
            wr<uint32_t>(k_actor2 + k_actor2_stride * 4 + 0x34, 1);
        };
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); behemoth(31); run(m, 200); check(cast(m, 6, FIRE, 4, false), "but against a mini-boss that is nearly down");
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); behemoth(7000); run(m, 200); check(m.limit == 1, "not one still going strong");
        m = ready(STANCE_AGGRESSIVE); who[4].currentHP = who[5].currentHP = 100; run(m, 200); check(m.limit == 1, "nor with nothing else to do");
        m = ready(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 100; who[0].currentMP = 20; run(m, 200); check(m.limit == 1, "nor with little MP");
        m = ready(STANCE_ATTACK); who[4].currentHP = 100; run(m, 200); check(m.limit == 1 && m.target == 5, "a big one on the healthy enemy");
        // Vincent's take him out of the player's hands
        const auto beast = [&] { limit_row(0, 0, 0x2D, 0, 0, 0, 0xFF, ~0u, 3, 0); none(1); };
        m = ready(STANCE_AUTO); beast(); learn(0, 6, FIRE); learn(1, 6, CURE); m.next = 0; m.start = 0; run(m, 200); check(m.limit == 0, "a transformation in a long fight");
        m = ready(STANCE_AUTO); beast(); learn(0, 6, FIRE); learn(0, 6, CURE); m.next = 0; m.start = 0; run(m, 200); check(m.limit == -1, "not the healer's");
        for (int stance : { STANCE_BALANCED, STANCE_DEFENSIVE }) {
            m = ready(stance); beast(); learn(0, 6, FIRE); learn(0, 6, CURE); m.next = 0; m.start = 0; run(m, 200); check(m.limit == -1, "nor in a stance set by hand");
        }
        const auto hp = [](int n) { who[4].currentHP = who[5].currentHP = who[4].maxHP = who[5].maxHP = n; };
        m = ready(STANCE_AUTO); hp(100); beast(); learn(0, 6, FIRE); learn(0, 6, CURE); m.next = 0; m.start = 0; run(m, 200); check(m.limit == -1, "nor in an easy fight");
        // Omnislash
        for (int stance : { STANCE_AGGRESSIVE, STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_AUTO }) {
            const auto omni = [&](int n) { m = ready(stance); hp(n); limit_row(0, 0, 6, 0x97, 0x11, 12, 0xFF, ~0u, 0, 15, 0xFFFF, 0xDFFF); none(1); learn(0, 6, FIRE); m.next = 6; };
            omni(100); run(m, 200); check(stance == STANCE_BALANCED || stance == STANCE_DEFENSIVE ? m.cmd == 0x14 : cast(m, 6, FIRE, 4, false), "Omnislash is kept from enemies nearly down, but not for MP that is for healing");
            omni(9000); run(m, 200); check(m.limit == 0, "and used on healthy ones");
            omni(100); boss(); run(m, 200); check(m.limit == 0, "and on a boss");
        }
        // Aerith's, further
        const auto aerith = [&](int stance) { m = ready(stance); stats(0, 37, 50); healing_wind(0); none(1); learn(0, 6, FIRE); m.next = 5; m.start = 0; };
        for (int stance : { STANCE_AGGRESSIVE, STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_AUTO }) {
            aerith(stance); who[0].currentMP = 90; run(m, 200); check(cast(m, 6, FIRE, 4, false), "low on MP a caster still keeps a Healing Wind nobody needs");
            aerith(stance); takes(0, 0, 4); takes(1, 0, 4); run(m, 200); check(m.list == 6 && m.entry == FIRE, "and with a spell they half resist");
            aerith(stance); who[0].currentMP = 9; ethers(7, 3, 9); run(m, 200); check(m.list == 5, "or drinks an Ether");
            const bool keeps = stance != STANCE_AGGRESSIVE;    // Auto: the healer
            const auto heals = [&](int mp) { aerith(stance); learn(0, 6, FIRE3); learn(0, 6, CURE2); who[0].maxMP = 100; who[0].currentMP = mp; };
            heals(60); run(m, 300); check(cast(m, 6, keeps ? FIRE : FIRE3, 4, false), "with a Healing Wind kept too, the MP for a Cure stays");
            heals(27); run(m, 300); check(keeps ? m.limit == 0 : cast(m, 6, FIRE, 4, false), "rather than spend it, the Limit");
            aerith(stance); seal_evil(1); hp(30); run(m, 200); check(cast(m, 6, FIRE, 4, false), "no Seal Evil on enemies about to fall");
        }
        const auto gospel = [&](int left) { m = ready(STANCE_AGGRESSIVE); limit_row(0, 0, 0x14, 0x15, 0x08, 32, 0x3F, 1u << 24, 0xFF, 0xFF, 0x200, 0xF6FF); none(1); learn(0, 6, FIRE); m.next = 5; m.start = 0; for (int i = 0; i < 3; i++) who[i].currentHP = left; };
        gospel(800); run(m, 200); check(m.limit == -1, "a scratch is no reason for Great Gospel");
        gospel(500); run(m, 200); check(m.limit == 0, "but half their HP is");
        m = ready(STANCE_ATTACK); limit_row(0, 1, 0x32, 0x15, 0x24, 16, 0xFF, ~0u, 0xFF, 0xFF, 0x200); boss(); for (int i = 0; i < 3; i++) who[i].currentHP = 800; run(m, 200);
        check(m.limit == 0, "Greased Lightning before Clear Tranquil for a scratch");
        m = ready(STANCE_BALANCED); healing_wind(0); none(1); m.next = 5; m.start = 0; for (int i = 0; i < 3; i++) who[i].currentHP = 400; run(m, 200); who[0].statusMask = S_SILENCE; run(m, 2);
        check(ally(1, 2).hp == 900, "a silenced member's Limit still counts");
        // Regen, or a Potion, while it waits
        const auto wind = [&] { m = ready(STANCE_BALANCED); healing_wind(0); none(1); m.next = 5; m.start = 0; for (int i = 0; i < 3; i++) who[i].currentHP = 400; until(m, 0); while (st() == 0) run(m, 1); choose(0, 0x14, 0, 7); };
        wind(); run(m, 2); who[2].currentHP += 20; run(m, 2); check(ally(1, 2).hp == 900, "a waiting Limit still counts when Regen heals");
        waiting(k_queue, 5, 0, 0x14, 0, 7); ring_empties(); who[2].currentHP += 20; run(m, 2); check(ally(1, 2).hp == 900, "and in the queue");
        waiting(k_queue, 0xFF, 0); who[2].currentHP += 400; run(m, 1); check(ally(1, 2).hp == 400 && g_sent[0].plan.kind == Plan::NONE, "until it lands");
        wind(); for (int i = 0; i < 3; i++) who[i].currentHP = 1000; run(m, 2); ring_empties(); run(m, 1); g_sent[0].until -= k_land_ms + 1; run(m, 1);
        check(g_sent[0].plan.kind == Plan::NONE, "nor for long after it did nothing");
        // the player takes another of the list with the controller, and leaves the targets
        m = ready(STANCE_ATTACK); healing_wind(0); seal_evil(1); m.next = 5; m.start = 0; for (int i = 0; i < 3; i++) who[i].currentHP = 600; until(m, 0x18);
        while (g_auto_limit_pick < 0 || g.goal == G_NONE) run(m, 1);
        ff7_bm_player_input(); set_goal(Steer{}); g_pad = 0; run(m, 2); wr<uint32_t>(k_cur + 0x118 + 4, 1); m.limit = 1; m.next = 6; m.start = 4; m.aim_spell(6); pause_over(); run(m, 200);
        check(m.turns == 0 && g_sent[0].plan.kind == Plan::NONE && g_why[0].empty(), "a Limit the player chose is theirs to aim");
        g_player_ms = now_ms() - k_auto_lent_ms - 1; run(m, 400); check(m.turns == 1, "until they walk away from it");
        ready(STANCE_BALANCED); stats(0, 37, 50); learn(0, 6, FIRE); check(illness(0, S_BLIND) == 0, "Darkness doesn't matter to a caster");
        ff7_booster_stance_of[0] = STANCE_ATTACK; check(illness(0, S_BLIND) > 0, "but does in Attack only"); ff7_booster_stance_of[0] = -1;
        g_save.party_members[0] = 7; check(!reels(0), "Vincent has no reels"); g_save.party_members[0] = 6; check(reels(0), "Cait Sith does"); g_save.party_members[0] = 0;
    }
    {   // why, for the panels
        names();
        const auto told = [&](Game &m, int command, int attack, int targets, const char *why, const char *what) {
            picks_reset(); run(m, 200); choose(0, command, attack, targets); run(m, 1);
            const std::string j = ff7_bm_json();
            check(*why ? j.find(std::string(",\"why\":\"") + why + "\"}") != std::string::npos : j.find("\"n\"") != std::string::npos && j.find("why") == std::string::npos, what);
        };
        Game m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 380; told(m, 2, CURE2, 2, "38% HP", "a cure, and how badly off they are");
        m = fight(STANCE_BALANCED); learn(0, 6, ESUNA); who[1].statusMask = S_SLOWNUMB | S_POISON; told(m, 2, ESUNA, 2, "Slow-numb", "the gravest status");
        m = fight(STANCE_ATTACK); weapon(0, CUT); away(4); away(5); told(m, 0x13, 0, 1, "can't reach", "Defend, for want of reach");
        m = fight(STANCE_ATTACK); for (int e : { 4, 5 }) wr<uint32_t>(at(e, 4), 0x100); told(m, 0x13, 0, 1, "can't hurt them", "or because no weapon hurts them");
        m = fight(STANCE_ATTACK); weapon(0, CUT); away(4); away(5); learn(0, 6, FIRE); told(m, 2, FIRE, 0x10, "can't reach", "a spell instead of an Attack");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); takes(0, 0, 2); told(m, 2, FIRE, 0x10, "weak to it", "a weakness");
        m = fight(STANCE_ATTACK); who[5].currentHP = 90; told(m, 1, 0, 0x20, "finishes it", "an Attack that fells one");
        m = fight(STANCE_ATTACK); told(m, 1, 0, 0x10, "", "nothing for an ordinary one");
        m = fight(STANCE_AUTO); learn(0, 6, FIRE); who[4].currentHP = who[5].currentHP = 150; told(m, 1, 0, 0x10, "easy fight", "Auto in an easy fight");
        m = fight(STANCE_AUTO); learn(0, 6, FIRE); who[0].currentMP = 90; told(m, 1, 0, 0x10, "saves MP", "Auto saving MP");
        m = fight(STANCE_AGGRESSIVE, 0x14); m.next = 2; boss(); told(m, 0x14, 1, 0x10, "boss", "a Limit for a boss");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); ethers(7, 3, 9); who[0].currentMP = 9; told(m, 4, 3, 1, "low MP", "an Ether");
        m = fight(STANCE_BALANCED); ethers(7, HI_POTION, 9); who[1].currentHP = 380; told(m, 4, HI_POTION, 2, "38% HP", "a Potion");
        m = fight(STANCE_BALANCED); ethers(7, PHOENIX, 9); who[1].currentHP = 0; told(m, 4, PHOENIX, 2, "fallen", "a Phoenix Down");
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 380; until(m, 0); ff7_bm_player_input(); m.turns++; st(-1); told(m, 2, CURE2, 2, "", "never for the player's own choice");
        for (uint32_t gone : { (uint32_t)S_CONFUSED, (uint32_t)S_BERSERK }) {
            m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 380; until(m, 6); st(-1); who[0].statusMask = gone; choose(0, 1, 0, 0x10); run(m, 1);
            check(!no_pick(0) && g_picks[0].why.empty(), "not beside what a confused or berserk member does");
            who[0].statusMask = 0; ring_empties(); choose(0, 1, 0, 0x10); run(m, 1); check(g_picks[0].why.empty(), "nor beside the next");
        }
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 380; run(m, 200); ff7_bm_player_input(); told(m, 2, CURE2, 2, "", "nor while they are playing");
    }
    {   // what changes while it chooses
        const auto cure = [&](int window) { Game m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 250; until(m, window); return m; };
        Game m = cure(0); who[1].currentHP = 1000; run(m, 200); check(ended_in_attack(m), "no cure for one who is well again");
        m = cure(0); who[1].statusMask = S_REFLECT; run(m, 200); check(ended_in_attack(m), "nor one that would bounce off now");
        m = cure(6); ff7_booster_stance = STANCE_ATTACK; run(m, 200); check(ended_in_attack(m), "nor after a change to Attack only");
        m = fight(STANCE_BALANCED); ethers(0, HI_POTION, 9); who[1].currentHP = 250; until(m, 0); ff7_booster_items = 0; run(m, 200); check(ended_in_attack(m), "nor an item once they are switched off");
        m = cure(0); m.deaf = true; run(m, 10); ff7_booster_stance = STANCE_ATTACK; m.deaf = false; run(m, 200); check(ended_in_attack(m), "nor while its OK wasn't taken yet");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 0); who[4].statusMask = who[5].statusMask = S_REFLECT; run(m, 200); check(ended_in_attack(m), "nor an attack spell that would come back");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[0].currentMP = 9; ethers(7, ETHER, 9); until(m, 0); who[0].currentMP = who[0].maxMP; run(m, 200); check(cast(m, 6, FIRE, 4, false), "nor an Ether with full MP");
        // a state loaded with its list open
        m = cure(6); auto_after_load(nullptr); run(m, 100); check(st() == 6, "a loaded state: a moment for the player");
        g_loaded_ms = now_ms() - k_auto_wait_ms - 1; run(m, 300); check(cast(m, 6, CURE2, 1, false), "then it goes on by itself");
        m = fight(STANCE_ATTACK, 0x14); m.reels = 3; until(m, 0x1B); auto_after_load(nullptr); run(m, 100); check(m.reels == 3, "a moment for the reels as well");
        m = cure(6); auto_after_load(nullptr); g_loaded_ms -= 10; g_player_ms = now_ms() - 5; run(m, 1); pause_over(); run(m, 300); check(st() == 6, "but not when they touched it");
        for (int window : { 6, 0 }) {
            m = cure(window); ff7_booster_auto = 0; run(m, 10); ff7_booster_auto = 1; run(m, 100); const bool waits = st() == window;
            if (g_loaded_ms) g_loaded_ms -= k_auto_wait_ms; run(m, 300); check(waits && cast(m, 6, CURE2, 1, false), "switched off and on again with its window open: the same");
        }
    }
    {   // what the others count on
        Game m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[2].currentHP = 200; choose(1, 2, CURE2, 1 << 2); run(m, 200); check(attacked(m), "a Cure2 the player chose counts");
        m = fight(STANCE_BALANCED); item_row(X_POTION, 1, 0x26, 25, 0xFF, ~0u, 0x200, 0xFFFF); ethers(0, X_POTION, 9); who[1].currentHP = 250; run(m, 200); check(attacked(m), "an X-Potion is the player's, whatever it does");
        m = fight(STANCE_BALANCED); weapon(1, CUT); wr<uint8_t>(k_weapons + k_weapon_stride, 0x20); wr<uint32_t>(at(1, 4), 0x40); who[4].currentHP = 5000; choose(1, 0x19, 0, 1 << 4);
        const Damage d = weapon_damage(1, 4); check(enemies_after(0).left[4] == 5000 - (d.sure ? 2 * d.hp : 0), "2x-Cut: two Attacks, by the rows");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); wr<uint16_t>(at(4, 0x22), 512);
        const int before = magic_damage(0, FIRE, 4, false, false).hp; attack(FIRE, 4, 0x0F, 0x22, 8, 0xFF, 0xFF, ~0u, 1, 0xF9FF);
        check(before <= 1 && magic_damage(0, FIRE, 4, false, false).hp > 100, "Ultima goes through magic defense");
        m = fight(STANCE_AUTO); boss(); for (int e : { 4, 5 }) who[e].currentHP = who[e].maxHP = 9999; learn(0, 6, FIRE3); who[0].maxMP = 200; who[0].currentMP = 48; ethers(7, ETHER, 9); run(m, 200);
        check(m.list == 5, "Auto against a boss: an Ether for a spell that can't be paid any more");
        m = fight(STANCE_AUTO); boss(); for (int e : { 4, 5 }) who[e].currentHP = who[e].maxHP = 9999; learn(0, 6, FIRE3); wr<uint8_t>(entry_of(0, 6, FIRE3) + 1, 130); who[0].maxMP = 160; who[0].currentMP = 0; ethers(7, ETHER, 9); run(m, 200);
        check(attacked(m), "but not when it would still be too little");
        m = fight(STANCE_AUTO); boss(); for (int e : { 4, 5 }) who[e].currentHP = who[e].maxHP = 9999; learn(0, 6, FIRE3); who[0].maxMP = 300; who[0].currentMP = 60; run(m, 200);
        check(cast(m, 6, FIRE3, 4, false), "with none left the last MP is spent on the boss");
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); limit_row(1, 0, 0x11, 0x05, 0x04, 16, 0xFF, ~0u, 0xFF, 0xFF, 0x200); for (int i = 0; i < 3; i++) who[i].currentHP = 400; choose(1, 0x14, 0x11, 7); run(m, 200);
        check(attacked(m), "a healing Limit the player chose counts");
        m = fight(STANCE_BALANCED, 0x14); for (int e : { 4, 5 }) wr<uint32_t>(at(e, 4), 0x100); run(m, 200); check(m.defended, "no Limit on enemies that take nothing from it");
        m = fight(STANCE_BALANCED); attack(0x52, 8, 0x07, 0x22, 99, 0xFF, 0xFF, ~0u, 0, 0xFDFF); wr<uint8_t>(k_attacks + 0x1C * 0x52, 255); choose(1, 0x0D, 0x52 - 0x48, 1 << 4); const bool fells = enemies_after(0).left[4] < 500;
        who[1].statusMask = S_SILENCE; check(fells && enemies_after(0).left[4] == 500, "a silenced one's Enemy Skill does nothing");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); learn(0, 6, FIRE3); who[0].maxMP = 200; who[0].currentMP = 48; ethers(7, ETHER, 9); wr<uint8_t>(k_rec + 0x4C + 6 + 3, 2);
        check(plan_ether(0, STANCE_AGGRESSIVE, false).kind == Plan::NONE, "no Ether while Magic is sealed");
        m = fight(STANCE_BALANCED); side_attack(); learn(0, 4, WHITE_WIND); who[1].statusMask = S_CONFUSED; who[2].statusMask = S_SLEEP; bool dry = false;
        const Plan p = plan_cure(0, 1, &dry); check(p.kind == Plan::CURE && p.target == 2, "a side attack: a cure for those it reaches");
        m = fight(STANCE_BALANCED, 0x14); limit_row(0, 0, 0x02, 0x03, 0x11, 32, 0xFF, ~0u, 0x1A); who[4].currentHP = 100; who[5].currentHP = 400; wr<uint8_t>(k_attacks + 0x1C * FIRE3, 255); choose(1, 2, FIRE3, 1 << 4);
        check(enemies_after(0).left[4] < -400 && limit_worth(0, 0).kind == LimitPick::DAMAGE, "Blade Beam beside one who is as good as felled");
        // the gauge fills while OK on Attack isn't taken: that OK opens the Limits
        for (int mode : { 5, 1, 0 }) {
            m = fight(STANCE_ATTACK); m.next = mode; if (mode) limit_row(0, 0, 0x11, mode, 0x04, 16, 0xFF, ~0u, 0xFF, 0xFF, 0x200); wr<uint8_t>(k_rec + 0xAC + 1, 0x7F); if (mode) m.start = 0;
            m.deaf = true; run(m, 10); wr<uint8_t>(k_rec + 0x4C, 0x14); m.deaf = false; run(m, 600); check(m.turns == 1 && m.limit == 0, "a Limit that got ready while it chose Attack");
        }
        // a third round of these
        m = fight(STANCE_BALANCED); learn(0, 6, ESUNA); who[2].statusMask = S_SLEEP; limit_row(1, 0, 0x11, 0x05, 0x04, 16, 0x7F, S_CURED, 0xFF, 0xFF, 0x200); choose(1, 0x14, 0x11, 7);
        check(!still_ill(2, 0), "a waiting Limit's cure counts");
        m = fight(STANCE_BALANCED); who[2].statusMask = S_SLEEP; choose(1, 2, ESUNA, 1 << 2); const bool cured = !still_ill(2, 0); who[1].statusMask = S_SILENCE; check(cured && still_ill(2, 0), "a silenced one's cure doesn't");
        m = fight(STANCE_BALANCED, 0x14); wr<uint8_t>(k_rec + 0xAC + 1, 0x7F); limit_row(0, 0, 0, 0x13, 0x11, 48, 0xFF, ~0u, 0xFF, 0xFF, CUT); away(4); wr<uint32_t>(at(5, 4), 0x100); run(m, 200);
        check(m.defended, "one out of reach, the other takes nothing: no Limit");
        m = fight(STANCE_BALANCED, 0x14); m.start = 4; wr<uint32_t>(at(4, 4), 0x100); who[5].currentHP = 60; attack(MATRA_MAGIC + 0x48, 8, 0x07, 0x22, 99, 0xFF, 0xFF, ~0u, 0, 0xFDFF); wr<uint8_t>(k_attacks + 0x1C * 0x52, 255); choose(1, 0x0D, MATRA_MAGIC, 1 << 5); run(m, 200);
        check(!(enemies_after(0).standing >> 5 & 1u) && m.target == 5, "a Limit at one who falls anyway rather than at one it can't hurt");
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 250; who[1].statusMask = S_PEERLESS; run(m, 200); check(attacked(m), "no cure works through Peerless");
        const auto ether = [&](int mp, int most, int count) { Game n = fight(STANCE_AUTO); boss(); for (int e : { 4, 5 }) who[e].currentHP = who[e].maxHP = 9999; learn(0, 6, FIRE3); who[0].currentMP = mp; who[0].maxMP = most; ethers(7, ETHER, count); return n; };
        m = ether(40, 500, 9); run(m, 200); const bool drunk = m.list == 5; who[0].currentMP = 140; turn(m, 0); run(m, 200); check(drunk && cast(m, 6, FIRE3, 4, false), "Auto casts after its Ether, and doesn't save the MP");
        m = ether(4, 700, 4); run(m, 200); check(attacked(m), "nor drinks one that would still leave it saving");
        m = fight(STANCE_BALANCED); learn(0, 6, CURE2); who[1].currentHP = 250; run(m, 200); sent_update(); const bool sent = g_sent[0].plan.kind == Plan::HEAL; who[0].statusMask = S_BERSERK; sent_update();
        check(sent && g_sent[0].plan.kind == Plan::NONE, "a heal nobody waits for once its caster is Berserk");
        m = ether(0, 500, 4); wr<uint8_t>(entry_of(0, 6, FIRE3) + 1, 130); run(m, 200); check(attacked(m), "no last spare Ether when one is too little");
        m = ether(48, 200, 9); ff7_booster_stance = STANCE_AGGRESSIVE; for (int e : { 4, 5 }) who[e].statusMask = S_REFLECT; run(m, 200); check(attacked(m), "nor one for a spell that would come back");
        m = ether(48, 200, 9); learn(0, 6, FIRE); learn(0, 4, MATRA_MAGIC); wr<uint8_t>(k_attacks + 0x1C * 0x52 + 0xF, 1); wr<uint8_t>(k_rec + 0x4C + 6 + 3, 2); wr<uint8_t>(k_rec + 0x4C + 18 + 3, 0); wr<uint8_t>(entry_of(0, 4, MATRA_MAGIC) + 1, 60); run(m, 200);
        check(attacked(m), "nor for a spell of a sealed command");
        m = fight(STANCE_ATTACK); learn(0, 6, FIRE3); until(m, 0); m.deaf = true; run(m, 10); ff7_booster_stance = STANCE_AGGRESSIVE; m.deaf = false; run(m, 300); check(cast(m, 6, FIRE3, 4, false), "a new stance while the Attack's OK wasn't taken: the turn anew");
        m = fight(STANCE_AGGRESSIVE); wr<uint8_t>(k_layout, 4); wr<uint16_t>(k_groups, 7); wr<uint16_t>(k_groups + 2, 1 << 4); wr<uint16_t>(k_groups + 4, 1 << 5);
        Plan all; all.kind = Plan::OFFENSE; all.window = 6; all.id = FIRE; all.target = 4; all.all = true; who[5].statusMask = S_REFLECT; st(0); wr<uint8_t>(k_tgt_actor, 4); const bool fine = plan_target_ok(all);
        wr<uint8_t>(k_tgt_actor, 5); check(fine && !plan_target_ok(all), "a pincer attack: the group the hand is in"); st(-1);
        for (int stance : { STANCE_AGGRESSIVE, STANCE_BALANCED }) {
            m = fight(stance); learn(0, 6, FIRE); learn(0, 6, CURE2); who[0].currentMP = 60; ethers(7, ETHER, 9); who[5].currentHP = 0; who[4].currentHP = 20; run(m, 200); check(attacked(m), "no Ether when one sure Attack ends it");
        }
        m = fight(STANCE_ATTACK, 0x14); g_save.party_members[0] = 2; m.reels = 3; learn(0, 6, FIRE); for (int e : { 4, 5 }) wr<uint32_t>(at(e, 4), 0x100); run(m, 300);
        check(m.reels == 3 && cast(m, 6, FIRE, 4, false), "nor Tifa's reels on enemies that take no blow"); g_save.party_members[0] = 0;
        m = fight(STANCE_ATTACK); weapon(0, CUT); away(4); away(5); learn(0, 6, CURE2); who[1].currentHP = 250; until(m, 3); m.deaf = true; run(m, 10); ff7_booster_stance = STANCE_BALANCED; m.deaf = false; run(m, 300);
        check(!m.defended && cast(m, 6, CURE2, 1, false), "nor a Defend after another stance was set");
        m = fight(STANCE_ATTACK); weapon(0, CUT); away(4); wr<uint32_t>(at(4, 4), 0x100); until(m, 0); who[5].currentHP = 0; wr<uint16_t>(k_tgt_mask, 0x0017); wr<uint16_t>(k_selectable, 0x0017); run(m, 300);
        check(m.defended, "the last one in reach falls while it aims: the turn anew, not a wait");
        const auto falls = [&](int first, int all = 0) {   // 5, the only one in reach, falls while OK isn't taken; the hand goes to 4
            m = fight(STANCE_BALANCED, first); m.start = 5; m.next = all; learn(0, 6, FIRE); weapon(0, CUT); away(4); for (int i : { 0, 1 }) limit_is(0, i, all ? 7 : 0x13, CUT);
            until(m, 0); m.deaf = true; run(m, 10); who[5].currentHP = 0; wr<uint16_t>(k_tgt_mask, 0x0017); wr<uint16_t>(k_selectable, 0x0017); wr<uint8_t>(k_tgt_actor, 4); m.deaf = false; run(m, 400);
            return cast(m, 6, FIRE, 4, false);
        };
        check(falls(1) && falls(0x14), "the same for a Limit, also while its OK isn't taken");
        check(falls(0x18, 6) && falls(0x14, 6), "and for those at all of them");
        const auto flash = [&](uint32_t immune) { m = fight(STANCE_ATTACK, 0x1A); m.next = 6; learn(0, 6, FIRE); for (int e : { 4, 5 }) wr<uint32_t>(k_actor2 + k_actor2_stride * e + 0x34, immune); run(m, 200); };
        flash(0); check(m.cmd == 0x1A, "Flash on those Death gets to"); flash(1); check(cast(m, 6, FIRE, 4, false), "a spell on those it doesn't");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); who[0].currentMP = 0; who[0].maxMP = 200; ethers(7, ETHER, 9); for (int e : { 4, 5 }) who[e].currentHP = 100; run(m, 200);
        check(attacked(m), "no Ether for a spell an Attack does as well as");
        m = fight(STANCE_AGGRESSIVE); learn(0, 6, FIRE); until(m, 0); m.deaf = true; run(m, 10); for (int t : { 0, 1 }) takes(t, 0, 7); m.deaf = false; run(m, 300); check(ended_in_attack(m), "nor a spell they absorb by now");
    }
    printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
