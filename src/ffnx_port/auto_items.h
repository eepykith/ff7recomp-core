// auto_items.h - the items auto battle uses: which there are to spare, and what each does (battle_menu.cpp includes
// this inside its namespace, from auto_stance.h).
//
//   (with no spell for it, or only one for somebody much less in need)
//   someone fallen, and no spell to revive them        Phoenix Down
//   under half their HP, and no spell that heals       the smallest Potion that does it
//   a status, and no spell that cures it               the item that cures the least besides (Remedy not for a trifle)
//   MP low, or missing for what a stance would cast    Ether, on oneself
//
// Not to heal when a sure Attack ends the fight.
// In a stance that does the same with magic: Balanced and Defensive (and Auto in either); Aggressive only drinks Ethers.
// When, and how many of each are left, is the player's to say (ff7_booster_items, ff7_booster_items_keep). Never one that
// restores everything (X-Potion, Turbo Ether, Elixir, Megalixir), one for a whole side, or W-Item, which wants two.
//
// The battle's items: k_items, 6 bytes each: +0 u16 the item (0xFFFF none), +2 u8 how many, less those on their way (it goes
// down with the OK on the target and up again when the user falls first: 0x6DB5C4, 0x4331AC), +3 target flags, +4 bit 2
// not in battle. An entry keeps its place. What they do: KERNEL.BIN's rows, 0x1C bytes from 0xDBD160 (0x5C9B6C):
// +0xA bit 2 not in battle, +0xC target flags, +0xE formula, +0xF power, +0x11 status chance, +0x14 statuses, +0x18 elements,
// +0x1A special, inverted (1 MP, 0x100 the fallen alone). The user's stats don't matter, nor do Reflect and MBarrier.
#pragma once

constexpr uint32_t k_item_rows = 0xDBD160;
bool boss_fight();                             // auto_limits.h
int find_command(int slot, unsigned id);       // auto_stance.h
bool command_blocked(int slot, int i);

// For the time being, no items: what is there without them.
bool g_spells_only = false;
struct SpellsOnly {
    const bool was = g_spells_only;
    explicit SpellsOnly(bool on = true) { g_spells_only |= on; }
    ~SpellsOnly() { g_spells_only = was; }
};
bool g_support_turn[3] = {};                   // Auto gave this turn for barriers: the healer sees to the rest (auto_roles.h)

bool item_command(unsigned id) { return id == 4 || id == 0x17; }

// The statuses an item cures without fail (1: death).
uint32_t item_cures(unsigned id) {
    if (id >= 128) return 0;
    const uint32_t p = k_item_rows + 0x1C * id;
    const unsigned chance = rd<uint8_t>(p + 0x11);
    return !(rd<uint8_t>(p + 0xC) & 2) && (chance & 0xC0) == 0x40 && (chance & 0x3F) * 4 >= 100 ? rd<uint32_t>(p + 0x14) : 0;
}

struct ItemDoes {
    int hp = 0, mp = 0;                        // what it gives one who is up
    uint32_t cures = 0;
    bool revives = false, all = false;
    bool full = false;                         // restores everything: the player's to use
};
ItemDoes item_does(unsigned id, int user, int to) {
    ItemDoes d;
    if (id >= 128) return d;
    const uint32_t p = k_item_rows + 0x1C * id;
    const unsigned target = rd<uint8_t>(p + 0xC), formula = rd<uint8_t>(p + 0xE), power = rd<uint8_t>(p + 0xF), special = rd<uint16_t>(p + 0x1A), high = formula >> 4;
    const unsigned e = rd<uint16_t>(p + 0x18), elements = e == 0xFFFF ? 0 : e;
    if ((target & 2) || (rd<uint16_t>(p + 0xA) & 2) || !(high <= 5 || high == 8 || high == 9)) return d;   // the other kinds work otherwise
    const uint32_t rec = k_rec + k_rec_stride * (uint32_t)to, act = k_actors + k_actor_stride * (uint32_t)to;
    if (elements & (rd<uint16_t>(rec + 0x42) | rd<uint16_t>(act + 0x26))) return d;   // absorbed, it would hurt
    const auto &t = actor(to);
    d.all = (target & 0xC) == 4;
    d.cures = item_cures(id);
    d.revives = d.cures & 1;
    const bool fallen = !(special & 0x100), mp = !(special & 1);
    if (fallen) { d.cures = 0; return d; }     // it misses who is up
    const int most = mp ? t.maxMP : t.maxHP;
    int n = 0;
    switch (power ? formula & 0xF : 0) {
    case 8: d.full = true; d.hp = t.maxHP; d.mp = t.maxMP; return d;
    case 6: n = (int)power * 20; break;
    case 5: n = (6 * ((int)actor(user).magAtk + (int)actor(user).level) + 22 * (int)power) * 15 / 16; break;
    case 4: n = (int)((long long)most * power / 32); d.full = power >= 32; break;
    }
    if (!(elements & 0x200) || (elements & (rd<uint16_t>(rec + 0x40) | rd<uint16_t>(act + 0x54))) || (t.statusMask & (S_SHIELD | S_PETRIFY | S_PEERLESS))) n = 0;
    else if (elements & rd<uint16_t>(rec + 0x3E)) n = (n + 1) / 2;
    (mp ? d.mp : d.hp) = n;
    return d;
}

// How many of an item there are, and where in the list (-1: none to be had).
struct Stock { int count = 0, index = -1; };
Stock stock_of(int id) {
    Stock s;
    for (int i = 0; i < 320; i++) {
        const uint32_t e = k_items + 6 * (uint32_t)i;
        if (rd<uint16_t>(e) != id || !rd<uint8_t>(e + 2) || (rd<uint8_t>(e + 4) & 2)) continue;
        s.count += rd<uint8_t>(e + 2);
        if (s.index < 0) s.index = i;
    }
    return s;
}
bool to_spare(const Stock &s) { return s.index >= 0 && s.count > ff7_booster_items_keep; }

// By the player's setting, in this fight.
bool items_allowed() { return ff7_booster_items > 1 || (ff7_booster_items == 1 && boss_fight()); }
// X-Potion, Turbo Ether, Elixir, Megalixir: the player's, also when a mod has them do less.
bool kept_for_player(int id) { return id == 2 || (id >= 4 && id <= 6); }

// f(item number, its place in the list) for each this member may use now, by the player's setting.
template <class F> void each_item(int slot, F f) {
    if (g_spells_only || !items_allowed()) return;
    const int command = find_command(slot, 4);
    if (command < 0 || command_blocked(slot, command)) return;
    uint16_t count[128] = {};
    int16_t place[128];
    for (int i = 0; i < 320; i++) {
        const uint32_t e = k_items + 6 * (uint32_t)i;
        const unsigned id = rd<uint16_t>(e);
        if (id >= 128 || !rd<uint8_t>(e + 2) || (rd<uint8_t>(e + 4) & 2)) continue;
        if (!count[id]) place[id] = (int16_t)i;
        count[id] += rd<uint8_t>(e + 2);
    }
    for (int id = 0; id < 128; id++) if (count[id] && !kept_for_player(id) && to_spare({ count[id], place[id] })) f(id, (int)place[id]);
}
Plan item_plan(int slot, Plan::Kind kind, int id, int index, int target) {
    Plan p;
    p.kind = kind; p.window = k_win_item; p.id = id; p.index = index; p.command = find_command(slot, 4); p.target = target;
    p.members = 1u << target;
    return p;
}
