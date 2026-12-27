// battle_menu_test.cpp - battle_menu.cpp as it is, driving a stand-in for the game's battle menu
// (tests/battle_menu/run.sh): one member's turn at a time, commands, the Limit list, one target or
// a side, Tifa's reels. The stand-in takes a button only when it was up the frame before, as the game does.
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
    void frame() {
        const unsigned short now = deaf ? 0 : (unsigned short)(g_pad & ~prev);
        prev = g_pad;
        const int slot = rd<uint8_t>(k_slot);
        const uint32_t cur = k_cur + k_cur_stride * (uint32_t)slot;
        if (now & PAD_OK) oks++;
        const auto aim = [&] {
            st(0);
            wr<uint8_t>(k_tgt_mode, (uint8_t)next);
            for (uint32_t a : { k_tgt_start, k_tgt_index, k_tgt_actor }) wr<uint8_t>(a, (uint8_t)start);
        };
        if (st() == 1) {
            if (now & PAD_DOWN) wr<uint32_t>(cur + 4, (rd<uint32_t>(cur + 4) + 1) & 3);
            if (now & PAD_OK) {
                cmd = rd<uint8_t>(k_rec + k_rec_stride * slot + 0x4C + 6 * (rd<uint32_t>(cur) * 4 + rd<uint32_t>(cur + 4)));
                if (cmd == 0x14) { if (reels) st(0x1B); else st(0x18); }
                else if (cmd == 2) st(6);
                else aim();
            }
        } else if (st() == 0x18) {
            if (now & PAD_OK) { limit = rd<uint32_t>(cur + 0x118) + rd<uint32_t>(cur + 0x118 + 4); aim(); }
        } else if (st() == 0x1B) {
            if ((now & PAD_OK) && --reels == 0) aim();
        } else if (st() == 0) {
            if (now & PAD_CANCEL) st(1);
            if (now & PAD_OK) { target = rd<uint8_t>(k_tgt_actor); mode = rd<uint8_t>(k_tgt_mode); turns++; st(-1); }
        } else if (st() == 6) {
            if (now & PAD_CANCEL) st(1);
        }
    }
};

static void command(int i, int id) { wr<uint8_t>(k_rec + 0x4C + 6 * i, (uint8_t)id); }
static Game fresh(int first) {
    std::memset(g_guest + 0xDB0000, 0, 0x20000);
    g = Steer{}; g_tap_new = false; g_held = false; g_up = 1000; g_auto_own = -1; g_auto_timer = g_auto_closed = 0;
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
        party(0, 3, 2); check(to(G_TARGET, 0) == 0 && to(G_SWITCH, 2) == 2, "a full party: as before");
        // the flashback in Kalm: Young Cloud and Sephiroth are in no list, but have their turns
        m = start(9, 10, 0xFF); wr<uint8_t>(k_slot, 0); check(has("\"who\":0") && to(G_TARGET, 1) == 1, "somebody the list leaves out still chooses");
        m = start(9, 2, 0xFF); wr<uint8_t>(k_slot, 0); check(has("\"who\":1") && to(G_TARGET, 0) == 1, "after those who are in it");
        st(-1);
    }
    printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
